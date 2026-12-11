// Game controllers at the Pi (USB or Bluetooth): their buttons go to the host that drives the wall, which
// turns them into the keys of the game on it. Read straight from the kernel's input devices.
#pragma once

#include <dirent.h>
#include <fcntl.h>
#include <linux/input.h>
#include <poll.h>
#include <sys/ioctl.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <cstring>
#include <functional>
#include <map>
#include <mutex>
#include <string>
#include <vector>

// The buttons in the order of the packet's bit mask; the host knows them as PadA, PadB, ...
enum PadButton : int { PadA, PadB, PadX, PadY, PadLB, PadRB, PadLT, PadRT, PadBack, PadStart, PadUp, PadDown, PadLeft, PadRight };

// Pure mapping from kernel events to the button mask, kept apart so the tests can feed it events.
struct PadState {
    struct Axis { int lo = -32768, hi = 32767; };
    std::map<int, Axis> axes;
    uint16_t keys = 0;     // from buttons
    uint16_t sticks = 0;   // from the stick, the d-pad hat and analogue triggers
    int x = 0, y = 0, hatX = 0, hatY = 0;

    uint16_t mask() const { return keys | sticks; }

    static int buttonOf(int code) {
        switch (code) {
            case BTN_SOUTH: return PadA;
            case BTN_EAST: return PadB;
            case BTN_WEST: return PadX;
            case BTN_NORTH: return PadY;
            case BTN_TL: return PadLB;
            case BTN_TR: return PadRB;
            case BTN_TL2: return PadLT;
            case BTN_TR2: return PadRT;
            case BTN_SELECT: return PadBack;
            case BTN_START: case BTN_MODE: return PadStart;
            case BTN_DPAD_UP: return PadUp;
            case BTN_DPAD_DOWN: return PadDown;
            case BTN_DPAD_LEFT: return PadLeft;
            case BTN_DPAD_RIGHT: return PadRight;
            default: break;
        }
        // Simple HID pads that call themselves a joystick: trigger, thumb, ... in the usual order.
        static const int joystick[] = {PadA, PadB, PadX, PadY, PadLB, PadRB, PadLT, PadRT, PadBack, PadStart};
        if (code >= BTN_JOYSTICK && code < BTN_JOYSTICK + 10) return joystick[code - BTN_JOYSTICK];
        return -1;
    }

    // Position of an axis from -1000 to 1000 (triggers from 0).
    int scaled(int code, int value) const {
        const auto a = axes.find(code);
        const Axis r = a == axes.end() ? Axis{} : a->second;
        if (r.hi <= r.lo) return 0;
        return int((long long)(value - r.lo) * 2000 / (r.hi - r.lo)) - 1000;
    }

    void apply(const input_event &e) {
        if (e.type == EV_KEY) {
            const int b = buttonOf(e.code);
            if (b >= 0) keys = e.value ? uint16_t(keys | 1u << b) : uint16_t(keys & ~(1u << b));
            return;
        }
        if (e.type != EV_ABS) return;
        const auto bit = [this](int b, bool on) { sticks = on ? uint16_t(sticks | 1u << b) : uint16_t(sticks & ~(1u << b)); };
        const auto held = [this](int b) { return (sticks >> b & 1) != 0; };
        switch (e.code) {
            case ABS_X: x = scaled(e.code, e.value); break;
            case ABS_Y: y = scaled(e.code, e.value); break;
            case ABS_HAT0X: hatX = e.value; break;
            case ABS_HAT0Y: hatY = e.value; break;
            // Analogue triggers: Xbox pads report them as Z / RZ, Android pads as brake / gas.
            case ABS_Z: case ABS_BRAKE: bit(PadLT, scaled(e.code, e.value) > 0); return;
            case ABS_RZ: case ABS_GAS: bit(PadRT, scaled(e.code, e.value) > 0); return;
            default: return;
        }
        // Like the Studio: some hysteresis, and up / down need a firmer push so steering does not brake.
        bit(PadLeft, hatX < 0 || x < -(held(PadLeft) ? 350 : 500));
        bit(PadRight, hatX > 0 || x > (held(PadRight) ? 350 : 500));
        bit(PadUp, hatY < 0 || y < -(held(PadUp) ? 550 : 750));
        bit(PadDown, hatY > 0 || y > (held(PadDown) ? 550 : 750));
    }
};

class Pads {
public:
    using Send = std::function<void(int pad, uint16_t buttons)>;

    Pads(const std::atomic<bool> &run, Send send) : run_(run), send_(std::move(send)) {}

    ~Pads() {
        for (auto &d : devices_) close(d.fd);
    }

    // The names of the controllers that are connected now, for the status.
    std::string names() {
        std::lock_guard<std::mutex> hold(lock_);
        std::string all;
        for (const auto &d : devices_) all += (all.empty() ? "" : ", ") + d.name;
        return all;
    }

    void loop() {
        using Clock = std::chrono::steady_clock;
        auto nextScan = Clock::now();
        while (run_) {
            if (Clock::now() >= nextScan) {
                scan();
                nextScan = Clock::now() + std::chrono::seconds(2);
            }
            std::vector<pollfd> fds;
            for (const auto &d : devices_) fds.push_back({d.fd, POLLIN, 0});
            if (fds.empty()) {
                usleep(200 * 1000);
                continue;
            }
            poll(fds.data(), fds.size(), 100);
            const auto now = Clock::now();
            bool gone = false;
            for (size_t k = 0; k < devices_.size(); k++) {
                auto &d = devices_[k];
                if (fds[k].revents & (POLLERR | POLLHUP | POLLNVAL)) {
                    d.gone = gone = true;
                    continue;
                }
                if (fds[k].revents & POLLIN) {
                    input_event ev[32];
                    const ssize_t n = read(d.fd, ev, sizeof ev);
                    if (n < 0 && errno != EAGAIN) {
                        d.gone = gone = true;
                        continue;
                    }
                    for (ssize_t i = 0; i < n / ssize_t(sizeof(input_event)); i++) d.state.apply(ev[i]);
                }
                // Sent when it changes, then again every 100 ms while a button is held or shortly after a
                // change: a lost packet must not leave a key pressed on the host.
                const uint16_t m = d.state.mask();
                const bool changed = m != d.sent;
                const bool repeat = now - d.lastSend >= std::chrono::milliseconds(100) &&
                                    (m != 0 || now - d.lastChange < std::chrono::milliseconds(500));
                if (changed) d.lastChange = now;
                if (changed || repeat) {
                    send_(d.slot, m);
                    d.sent = m;
                    d.lastSend = now;
                }
            }
            if (gone) {
                std::lock_guard<std::mutex> hold(lock_);
                for (size_t k = 0; k < devices_.size(); k++)
                    if (devices_[k].gone && devices_[k].sent) send_(devices_[k].slot, 0);
                devices_.erase(std::remove_if(devices_.begin(), devices_.end(), [](const Device &d) {
                                   if (d.gone) close(d.fd);
                                   return d.gone;
                               }),
                               devices_.end());
            }
        }
        for (size_t k = 0; k < devices_.size(); k++)
            if (devices_[k].sent) send_(devices_[k].slot, 0);
    }

private:
    struct Device {
        int fd = -1, slot = 0;  // the controller's number stays while it is connected
        std::string path, name;
        PadState state;
        uint16_t sent = 0;
        bool gone = false;
        std::chrono::steady_clock::time_point lastSend{}, lastChange{};
    };

    static bool has(const unsigned long *bits, int bit) {
        return (bits[bit / (8 * sizeof(long))] >> (bit % (8 * sizeof(long)))) & 1;
    }

    // Input devices that look like a game controller: gamepad or joystick buttons and a stick or a hat.
    void scan() {
        std::vector<std::string> paths;
        if (DIR *dir = opendir("/dev/input")) {
            while (const dirent *e = readdir(dir))
                if (std::strncmp(e->d_name, "event", 5) == 0) paths.push_back(std::string("/dev/input/") + e->d_name);
            closedir(dir);
        }
        std::sort(paths.begin(), paths.end());
        for (const auto &path : paths) {
            if (std::any_of(devices_.begin(), devices_.end(), [&](const Device &d) { return d.path == path; })) continue;
            const int fd = open(path.c_str(), O_RDONLY | O_NONBLOCK | O_CLOEXEC);
            if (fd < 0) continue;
            unsigned long keys[(KEY_MAX + 1) / (8 * sizeof(long)) + 1] = {}, abs[(ABS_MAX + 1) / (8 * sizeof(long)) + 1] = {};
            ioctl(fd, EVIOCGBIT(EV_KEY, sizeof keys), keys);
            ioctl(fd, EVIOCGBIT(EV_ABS, sizeof abs), abs);
            const bool buttons = has(keys, BTN_SOUTH) || has(keys, BTN_JOYSTICK);
            const bool stick = (has(abs, ABS_X) && has(abs, ABS_Y)) || has(abs, ABS_HAT0X);
            if (!buttons || !stick) {
                close(fd);
                continue;
            }
            Device d;
            d.fd = fd;
            while (std::any_of(devices_.begin(), devices_.end(), [&d](const Device &o) { return o.slot == d.slot; })) d.slot++;
            d.path = path;
            char name[64] = {};
            ioctl(fd, EVIOCGNAME(sizeof name - 1), name);
            for (char *c = name; *c; c++)
                if (*c < 0x20 || *c > 0x7e || *c == '"' || *c == '\\' || *c == '<' || *c == '>' || *c == '&') *c = ' ';
            d.name = *name ? name : "controller";
            for (const int code : {ABS_X, ABS_Y, ABS_Z, ABS_RZ, ABS_BRAKE, ABS_GAS}) {
                input_absinfo info{};
                if (has(abs, code) && ioctl(fd, EVIOCGABS(code), &info) == 0) {
                    d.state.axes[code] = {info.minimum, info.maximum};
                    input_event e{};
                    e.type = EV_ABS;
                    e.code = uint16_t(code);
                    e.value = info.value;
                    d.state.apply(e);
                }
            }
            std::lock_guard<std::mutex> hold(lock_);
            devices_.push_back(std::move(d));
        }
    }

    const std::atomic<bool> &run_;
    Send send_;
    std::mutex lock_;
    std::vector<Device> devices_;
};
