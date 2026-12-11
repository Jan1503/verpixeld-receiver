// Sound: the receiver is an audio board without a screen for the host (PixTone protocol, UDP 7779).
#pragma once

#include <alsa/asoundlib.h>
#include <arpa/inet.h>
#include <poll.h>
#include <sys/socket.h>

#include <atomic>
#include <chrono>
#include <fstream>
#include <mutex>
#include <string>
#include <thread>

#include "pcm.h"

// "auto" is the first sound card that can play and is not an HDMI socket.
inline std::string findSoundCard() {
    std::ifstream in("/proc/asound/cards");
    std::string line;
    while (std::getline(in, line)) {
        const size_t a = line.find('['), b = line.find(']');
        if (a == std::string::npos || b == std::string::npos || b < a) continue;
        std::string id = line.substr(a + 1, b - a - 1);
        id.erase(id.find_last_not_of(' ') + 1);
        if (id.rfind("vc4hdmi", 0) == 0 || !std::ifstream("/proc/asound/" + id + "/pcm0p/info")) continue;
        return "plughw:CARD=" + id + ",DEV=0";
    }
    return "";
}

class Audio {
public:
    static constexpr uint16_t Port = 7779;
    std::atomic<int> volume{70};
    std::atomic<bool> muted{false};

    Audio(std::string device, const std::atomic<bool> &run) : device_(std::move(device)), run_(run) {}

    const std::string &device() const { return device_; }

    std::string json() {
        std::lock_guard<std::mutex> hold(lock_);
        char b[320];
        std::snprintf(b, sizeof b,
                      "{\"udp\":%d,\"screen\":0,\"vol\":%d,\"mute\":%d,\"live\":%d,\"lat\":%d,\"fill\":%zu,\"packets\":%llu,"
                      "\"lost\":%llu,\"underrun\":%llu,\"overrun\":%llu,\"out\":\"%s\",\"error\":\"%s\"}",
                      Port, int(volume), muted ? 1 : 0, live() ? 1 : 0, cushionMs_ + DeviceMs, queue_.frames(),
                      (unsigned long long)queue_.packets, (unsigned long long)queue_.lost, (unsigned long long)underruns_,
                      (unsigned long long)queue_.overruns, device_.c_str(), error_.c_str());
        return b;
    }

    // Takes the datagrams of the host.
    void receive(int sock) {
        sockaddr_in source{};
        while (run_) {
            pollfd fd{sock, POLLIN, 0};
            if (poll(&fd, 1, 500) <= 0) continue;
            uint8_t buf[2048];
            sockaddr_in from{};
            socklen_t len = sizeof from;
            const ssize_t n = recvfrom(sock, buf, sizeof buf, 0, reinterpret_cast<sockaddr *>(&from), &len);
            if (n == 6 && std::memcmp(buf, "VVOL", 4) == 0) {
                volume = std::min<int>(buf[4], 100);
                muted = buf[5] != 0;
            }
            if (n <= 0 || !PcmQueue::isSound(buf, size_t(n))) continue;
            std::lock_guard<std::mutex> hold(lock_);
            // One stream at a time: another one takes over when it begins, or when the old one is silent.
            const bool same = from.sin_addr.s_addr == source.sin_addr.s_addr && from.sin_port == source.sin_port;
            if (!same && !PcmQueue::startsStream(buf) && live()) continue;
            source = from;
            queue_.push(buf, size_t(n));
            last_ = Clock::now();
        }
    }

    // Writes to the sound card, which sets the pace. The clocks of host and card differ a little, so the total
    // delay is held by dropping or repeating one frame now and then. Between streams it plays silence for a few
    // seconds (no pops at every pause), then it closes the card.
    void play() {
        snd_pcm_t *pcm = nullptr;
        bool playing = false;
        Clock::time_point since, dry, calm = Clock::now();
        int16_t block[(Block + 1) * 2];
        while (run_) {
            const auto now = Clock::now();
            size_t queued, frames = 0;
            bool isLive;
            Clock::time_point last;
            {
                std::lock_guard<std::mutex> hold(lock_);
                const size_t cushion = ms(cushionMs_);
                if (!playing && queue_.frames() >= cushion && live()) {
                    queue_.drop(queue_.frames() - cushion);  // what piled up meanwhile would only add delay
                    playing = true;
                    since = now;
                    // The stream goes on after the card ran empty: a dropout (its end looks the same until then).
                    if (now - dry < std::chrono::milliseconds(400)) {
                        underruns_++;
                        cushionMs_ = std::min(300, cushionMs_ + 30);
                        calm = now;
                    }
                }
                if (playing && (queue_.frames() >= Block || !live())) frames = queue_.take(block, Block);
                queued = queue_.frames();
                isLive = live();
                last = last_;
            }

            if (frames == 0) {
                if (!pcm) {
                    playing = false;
                    nap(isLive ? 2 : 20);
                    continue;
                }
                const size_t delay = delayOf(pcm);
                if (playing) {
                    if (delay > ms(8)) {
                        nap(2);  // the next packet is on its way and the card still has sound
                        continue;
                    }
                    if (isLive && now - since > std::chrono::seconds(3)) dry = now;
                    playing = false;
                }
                if (now - last > std::chrono::seconds(8)) {
                    snd_pcm_close(pcm);
                    pcm = nullptr;
                } else if (delay < ms(16)) {
                    std::fill_n(block, Block * 2, int16_t(0));
                    write(pcm, block, Block);
                } else nap(2);
                continue;
            }

            if (!pcm && !(pcm = open())) {
                playing = false;
                nap(1000);
                continue;
            }
            const size_t total = delayOf(pcm) + queued + frames, target = ms(cushionMs_ + DeviceMs);
            if (total > target + ms(50)) continue;  // far too late after a stall
            if (total > target + ms(15)) frames--;
            else if (total + ms(15) < target) {
                std::copy_n(block + (frames - 1) * 2, 2, block + frames * 2);
                frames++;
            }
            const float v = muted ? 0.f : float(volume) / 100.f, gain = v * v;
            for (size_t k = 0; k < frames * 2; k++) block[k] = int16_t(float(block[k]) * gain);
            write(pcm, block, frames);
            if (cushionMs_ > MinCushionMs && now - calm > std::chrono::minutes(1)) {
                std::lock_guard<std::mutex> hold(lock_);
                cushionMs_ = std::max(MinCushionMs, cushionMs_ - 10);
                calm = now;
            }
        }
        if (pcm) snd_pcm_close(pcm);
    }

private:
    using Clock = std::chrono::steady_clock;
    static constexpr size_t Block = 360;  // one packet, 7.5 ms
    static constexpr int DeviceMs = 35, MinCushionMs = 30;

    static size_t ms(int v) { return PcmQueue::Rate * size_t(v) / 1000; }
    static void nap(int v) { std::this_thread::sleep_for(std::chrono::milliseconds(v)); }
    bool live() const { return Clock::now() - last_ < std::chrono::milliseconds(250); }

    static size_t delayOf(snd_pcm_t *pcm) {
        snd_pcm_sframes_t d = 0;
        return snd_pcm_delay(pcm, &d) == 0 && d > 0 ? size_t(d) : 0;
    }

    snd_pcm_t *open() {
        snd_pcm_t *pcm = nullptr;
        int rc = snd_pcm_open(&pcm, device_.c_str(), SND_PCM_STREAM_PLAYBACK, 0);
        if (rc >= 0) {
            rc = snd_pcm_set_params(pcm, SND_PCM_FORMAT_S16_LE, SND_PCM_ACCESS_RW_INTERLEAVED, 2, PcmQueue::Rate, 1, 40000);
            if (rc < 0) {
                snd_pcm_close(pcm);
                pcm = nullptr;
            }
        }
        std::lock_guard<std::mutex> hold(lock_);
        error_ = rc < 0 ? snd_strerror(rc) : "";
        return pcm;
    }

    void write(snd_pcm_t *&pcm, const int16_t *data, size_t frames) {
        while (frames > 0 && run_) {
            const snd_pcm_sframes_t n = snd_pcm_writei(pcm, data, frames);
            if (n >= 0) {
                data += n * 2;
                frames -= size_t(n);
            } else if (snd_pcm_recover(pcm, int(n), 1) < 0) {  // the card is gone (unplugged)
                snd_pcm_close(pcm);
                pcm = nullptr;
                return;
            }
        }
    }

    const std::string device_;
    const std::atomic<bool> &run_;
    std::mutex lock_;
    PcmQueue queue_;
    Clock::time_point last_{};
    uint64_t underruns_ = 0;
    std::string error_;
    int cushionMs_ = MinCushionMs;
};
