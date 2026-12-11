// The sound packets of a verpixeld host: 'PTON', sequence, sample index, flags, then 48 kHz stereo s16le.
#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <deque>
#include <vector>

struct PcmQueue {
    static constexpr size_t Rate = 48000, Header = 16, MaxFrames = Rate / 2;
    static constexpr uint16_t Discontinuity = 1;

    uint64_t packets = 0, lost = 0, overruns = 0;

    static uint32_t u32(const uint8_t *p) { return uint32_t(p[0]) | uint32_t(p[1]) << 8 | uint32_t(p[2]) << 16 | uint32_t(p[3]) << 24; }
    static bool isSound(const uint8_t *p, size_t n) { return n >= Header + 4 && std::memcmp(p, "PTON", 4) == 0; }
    static bool startsStream(const uint8_t *p) { return (p[12] | p[13] << 8) & Discontinuity; }

    // A new stream, or a jump that is no lost packet, drops what still waits. A small gap is filled with
    // silence, so that sound and picture stay together. Late copies are ignored.
    void push(const uint8_t *p, size_t n) {
        const uint32_t index = u32(p + 8);
        const auto ahead = int32_t(index - next_);
        if (!started_ || startsStream(p) || ahead > int32_t(MaxFrames) || ahead < -int32_t(MaxFrames)) {
            samples_.clear();
        } else if (ahead < 0) {
            return;
        } else if (ahead > 0) {
            lost++;
            samples_.insert(samples_.end(), size_t(ahead) * 2, int16_t(0));
        }
        started_ = true;
        const size_t frames = (n - Header) / 4;
        next_ = index + uint32_t(frames);
        for (size_t k = 0; k < frames * 2; k++)
            samples_.push_back(int16_t(uint16_t(p[Header + k * 2] | p[Header + k * 2 + 1] << 8)));
        packets++;
        if (this->frames() > MaxFrames) {
            overruns++;
            drop(this->frames() - MaxFrames);
        }
    }

    size_t frames() const { return samples_.size() / 2; }

    void drop(size_t frames) {
        const size_t k = std::min(frames * 2, samples_.size());
        samples_.erase(samples_.begin(), samples_.begin() + std::ptrdiff_t(k));
    }

    size_t take(int16_t *out, size_t frames) {
        const size_t k = std::min(frames * 2, samples_.size());
        std::copy_n(samples_.begin(), k, out);
        drop(k / 2);
        return k / 2;
    }

private:
    std::deque<int16_t> samples_;
    uint32_t next_ = 0;
    bool started_ = false;
};
