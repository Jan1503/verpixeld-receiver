// The wall's picture on an HDMI port: a TV or monitor, or the sending card of a large LED wall. Straight
// through the kernel's display driver (DRM/KMS); the display hardware scales the small picture up, so this
// costs next to no CPU.
#pragma once

#include <drm/drm.h>
#include <drm/drm_mode.h>
#include <fcntl.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <cstdio>
#include <atomic>
#include <condition_variable>
#include <cstring>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

// Where the picture goes on the screen. "fit": as large as it fits in whole multiples, centred (a picture
// larger than the screen is shrunk). "pixel": one LED one screen pixel, top left, as sending cards want it.
struct HdmiPlace { int x, y, w, h; };

inline HdmiPlace hdmiPlace(const std::string &how, int w, int h, int screenW, int screenH) {
    if (how == "pixel") return {0, 0, std::min(w, screenW), std::min(h, screenH)};
    const int whole = std::min(screenW / w, screenH / h);
    int pw, ph;
    if (whole >= 1) {
        pw = w * whole;
        ph = h * whole;
    } else if (long(screenW) * h <= long(screenH) * w) {
        pw = screenW;
        ph = std::max(1, int(long(h) * screenW / w));
    } else {
        ph = screenH;
        pw = std::max(1, int(long(w) * screenH / h));
    }
    return {(screenW - pw) / 2, (screenH - ph) / 2, pw, ph};
}

class Hdmi {
public:
    // Opened while still root: the first program that opens the display card becomes its master.
    Hdmi(const std::string &how, const std::string &mode, int width, int height)
        : how_(how), wantMode_(mode), w_(width), h_(height) {
        for (int k = 0; k < 4 && fd_ < 0; k++) {
            const std::string path = "/dev/dri/card" + std::to_string(k);
            const int fd = open(path.c_str(), O_RDWR | O_CLOEXEC);
            if (fd < 0) continue;
            drm_mode_card_res res{};
            if (ioctl(fd, DRM_IOCTL_MODE_GETRESOURCES, &res) == 0 && res.count_connectors > 0 && res.count_crtcs > 0)
                fd_ = fd;
            else
                close(fd);
        }
        if (fd_ < 0) state("no display hardware");
    }

    ~Hdmi() {
        stop();
        if (fd_ >= 0) close(fd_);
    }

    void start(const std::atomic<bool> &run) {
        if (fd_ < 0) return;
        worker_ = std::thread([this, &run] { loop(run); });
    }

    void stop() {
        {
            std::lock_guard<std::mutex> hold(lock_);
            stop_ = true;
        }
        wake_.notify_all();
        if (worker_.joinable()) worker_.join();
    }

    // Takes the newest picture (RGB, w x h); the HDMI thread shows it at its next chance.
    void show(const uint8_t *rgb, int brightness) {
        std::lock_guard<std::mutex> hold(lock_);
        inbox_.assign(rgb, rgb + size_t(w_) * size_t(h_) * 3);
        brightness_ = brightness;
        fresh_ = true;
        wake_.notify_one();
    }

    std::string status() {
        std::lock_guard<std::mutex> hold(lock_);
        return state_;
    }

private:
    struct Buffer {
        uint32_t handle = 0, fb = 0, pitch = 0;
        uint8_t *map = nullptr;
        size_t size = 0;
    };

    void state(const std::string &s) {
        std::lock_guard<std::mutex> hold(lock_);
        state_ = s;
    }

    template <typename T>
    static uint64_t ptr(std::vector<T> &v) { return reinterpret_cast<uint64_t>(v.data()); }

    bool makeBuffer(Buffer &b, int w, int h) {
        drm_mode_create_dumb c{};
        c.width = uint32_t(w);
        c.height = uint32_t(h);
        c.bpp = 32;
        if (ioctl(fd_, DRM_IOCTL_MODE_CREATE_DUMB, &c) != 0) return false;
        b.handle = c.handle;
        b.pitch = c.pitch;
        b.size = c.size;
        drm_mode_fb_cmd f{};
        f.width = uint32_t(w);
        f.height = uint32_t(h);
        f.pitch = c.pitch;
        f.bpp = 32;
        f.depth = 24;
        f.handle = c.handle;
        if (ioctl(fd_, DRM_IOCTL_MODE_ADDFB, &f) != 0) return false;
        b.fb = f.fb_id;
        drm_mode_map_dumb m{};
        m.handle = c.handle;
        if (ioctl(fd_, DRM_IOCTL_MODE_MAP_DUMB, &m) != 0) return false;
        void *at = mmap(nullptr, b.size, PROT_READ | PROT_WRITE, MAP_SHARED, fd_, off_t(m.offset));
        if (at == MAP_FAILED) return false;
        b.map = static_cast<uint8_t *>(at);
        std::memset(b.map, 0, b.size);
        return true;
    }

    void dropBuffer(Buffer &b) {
        if (b.map) munmap(b.map, b.size);
        if (b.fb) ioctl(fd_, DRM_IOCTL_MODE_RMFB, &b.fb);
        if (b.handle) {
            drm_mode_destroy_dumb d{};
            d.handle = b.handle;
            ioctl(fd_, DRM_IOCTL_MODE_DESTROY_DUMB, &d);
        }
        b = Buffer{};
    }

    // CEA timings for a screen that tells us nothing (a sending card without EDID, or nothing plugged in).
    static bool builtInMode(const std::string &name, drm_mode_modeinfo &m) {
        m = drm_mode_modeinfo{};
        if (name == "1920x1080") {
            m.clock = 148500;
            m.hdisplay = 1920, m.hsync_start = 2008, m.hsync_end = 2052, m.htotal = 2200;
            m.vdisplay = 1080, m.vsync_start = 1084, m.vsync_end = 1089, m.vtotal = 1125;
        } else if (name == "1280x720") {
            m.clock = 74250;
            m.hdisplay = 1280, m.hsync_start = 1390, m.hsync_end = 1430, m.htotal = 1650;
            m.vdisplay = 720, m.vsync_start = 725, m.vsync_end = 730, m.vtotal = 750;
        } else {
            return false;
        }
        m.vrefresh = 60;
        m.flags = DRM_MODE_FLAG_PHSYNC | DRM_MODE_FLAG_PVSYNC;
        m.type = DRM_MODE_TYPE_DRIVER;
        std::snprintf(m.name, sizeof m.name, "%s", name.c_str());
        return true;
    }

    // An HDMI connector with a screen (or, with a fixed mode, any HDMI connector), its mode and a CRTC.
    bool pickOutput(uint32_t &connector, uint32_t &crtc, int &crtcIndex, drm_mode_modeinfo &mode, std::string &label) {
        drm_mode_card_res res{};
        if (ioctl(fd_, DRM_IOCTL_MODE_GETRESOURCES, &res) != 0) return false;
        std::vector<uint32_t> conns(res.count_connectors), crtcs(res.count_crtcs), encs(res.count_encoders), fbs(res.count_fbs);
        res.connector_id_ptr = ptr(conns);
        res.crtc_id_ptr = ptr(crtcs);
        res.encoder_id_ptr = ptr(encs);
        res.fb_id_ptr = ptr(fbs);
        if (ioctl(fd_, DRM_IOCTL_MODE_GETRESOURCES, &res) != 0) return false;
        drm_mode_modeinfo fixed{};
        const bool haveFixed = builtInMode(wantMode_, fixed);
        for (const uint32_t id : conns) {
            drm_mode_get_connector c{};
            c.connector_id = id;
            if (ioctl(fd_, DRM_IOCTL_MODE_GETCONNECTOR, &c) != 0) continue;  // also asks the screen again
            if (c.connector_type != DRM_MODE_CONNECTOR_HDMIA && c.connector_type != DRM_MODE_CONNECTOR_HDMIB) continue;
            std::vector<drm_mode_modeinfo> modes(c.count_modes);
            std::vector<uint32_t> cencs(c.count_encoders);
            std::vector<uint32_t> props(c.count_props);
            std::vector<uint64_t> values(c.count_props);
            c.modes_ptr = ptr(modes);
            c.encoders_ptr = ptr(cencs);
            c.props_ptr = ptr(props);
            c.prop_values_ptr = ptr(values);
            if (ioctl(fd_, DRM_IOCTL_MODE_GETCONNECTOR, &c) != 0) continue;
            modes.resize(c.count_modes);
            const bool connected = c.connection == 1;
            if (!connected && !haveFixed) continue;
            if (haveFixed) {
                mode = fixed;
            } else if (modes.empty()) {
                continue;
            } else {
                // The screen's preferred mode, or the one asked for if it offers it.
                mode = modes[0];
                for (const auto &m : modes)
                    if (m.type & DRM_MODE_TYPE_PREFERRED) { mode = m; break; }
                for (const auto &m : modes)
                    if (wantMode_ == std::to_string(m.hdisplay) + "x" + std::to_string(m.vdisplay)) { mode = m; break; }
            }
            for (const uint32_t e : cencs) {
                drm_mode_get_encoder enc{};
                enc.encoder_id = e;
                if (ioctl(fd_, DRM_IOCTL_MODE_GETENCODER, &enc) != 0) continue;
                for (int k = 0; k < int(crtcs.size()); k++) {
                    if (!(enc.possible_crtcs & (1u << k))) continue;
                    connector = id;
                    crtc = crtcs[size_t(k)];
                    crtcIndex = k;
                    label = std::to_string(mode.hdisplay) + "x" + std::to_string(mode.vdisplay) + " " + how_ +
                            (connected ? "" : ", no screen answers");
                    return true;
                }
            }
        }
        return false;
    }

    // A plane above the black background that can show our picture scaled, with sharp pixels if it can.
    uint32_t pickPlane(int crtcIndex) {
        drm_mode_get_plane_res pr{};
        if (ioctl(fd_, DRM_IOCTL_MODE_GETPLANERESOURCES, &pr) != 0) return 0;
        std::vector<uint32_t> planes(pr.count_planes);
        pr.plane_id_ptr = ptr(planes);
        if (ioctl(fd_, DRM_IOCTL_MODE_GETPLANERESOURCES, &pr) != 0) return 0;
        for (const uint32_t id : planes) {
            drm_mode_get_plane p{};
            p.plane_id = id;
            if (ioctl(fd_, DRM_IOCTL_MODE_GETPLANE, &p) != 0 || !(p.possible_crtcs & (1u << crtcIndex))) continue;
            std::vector<uint32_t> formats(p.count_format_types);
            p.format_type_ptr = ptr(formats);
            if (ioctl(fd_, DRM_IOCTL_MODE_GETPLANE, &p) != 0) continue;
            const uint32_t xrgb = 'X' | 'R' << 8 | '2' << 16 | '4' << 24;
            if (std::find(formats.begin(), formats.end(), xrgb) == formats.end()) continue;
            if (!busyPlane(id)) return id;
        }
        return 0;
    }

    // Cursor planes do not scale; skip them. Sets "Nearest Neighbor" scaling where the driver offers it.
    bool busyPlane(uint32_t plane) {
        drm_mode_obj_get_properties op{};
        op.obj_id = plane;
        op.obj_type = DRM_MODE_OBJECT_PLANE;
        if (ioctl(fd_, DRM_IOCTL_MODE_OBJ_GETPROPERTIES, &op) != 0) return false;
        std::vector<uint32_t> ids(op.count_props);
        std::vector<uint64_t> values(op.count_props);
        op.props_ptr = ptr(ids);
        op.prop_values_ptr = ptr(values);
        if (ioctl(fd_, DRM_IOCTL_MODE_OBJ_GETPROPERTIES, &op) != 0) return false;
        bool cursor = false;
        for (size_t k = 0; k < ids.size(); k++) {
            drm_mode_get_property gp{};
            gp.prop_id = ids[k];
            if (ioctl(fd_, DRM_IOCTL_MODE_GETPROPERTY, &gp) != 0) continue;
            std::vector<drm_mode_property_enum> enums(gp.count_enum_blobs);
            std::vector<uint64_t> vals(gp.count_values);
            gp.enum_blob_ptr = ptr(enums);
            gp.values_ptr = ptr(vals);
            if (ioctl(fd_, DRM_IOCTL_MODE_GETPROPERTY, &gp) != 0) continue;
            const std::string name = gp.name;
            if (name == "type") {
                for (const auto &e : enums)
                    if (e.value == values[k] && std::strcmp(e.name, "Cursor") == 0) cursor = true;
            } else if (name == "SCALING_FILTER") {
                for (const auto &e : enums) {
                    if (std::strcmp(e.name, "Nearest Neighbor") != 0) continue;
                    drm_mode_obj_set_property sp{};
                    sp.value = e.value;
                    sp.prop_id = ids[k];
                    sp.obj_id = plane;
                    sp.obj_type = DRM_MODE_OBJECT_PLANE;
                    sharp_ = ioctl(fd_, DRM_IOCTL_MODE_OBJ_SETPROPERTY, &sp) == 0;
                }
            }
        }
        return cursor;
    }

    void loop(const std::atomic<bool> &run) {
        Buffer back{}, pics[2]{};
        uint32_t crtc = 0, connector = 0, plane = 0;
        int crtcIndex = 0, next = 0;
        drm_mode_modeinfo mode{};
        bool up = false;
        std::vector<uint8_t> rgb;
        int brightness = 100;
        auto lastCheck = std::chrono::steady_clock::now() - std::chrono::seconds(10);

        const auto down = [&] {
            if (plane) {
                drm_mode_set_plane off{};
                off.plane_id = plane;
                ioctl(fd_, DRM_IOCTL_MODE_SETPLANE, &off);
            }
            if (crtc) {
                drm_mode_crtc off{};
                off.crtc_id = crtc;
                ioctl(fd_, DRM_IOCTL_MODE_SETCRTC, &off);
            }
            dropBuffer(back);
            dropBuffer(pics[0]);
            dropBuffer(pics[1]);
            up = false;
            plane = 0;
        };

        while (run) {
            {
                std::unique_lock<std::mutex> hold(lock_);
                wake_.wait_for(hold, std::chrono::milliseconds(500), [this] { return fresh_ || stop_; });
                if (stop_) break;
                if (fresh_) {
                    rgb.swap(inbox_);
                    brightness = brightness_;
                    fresh_ = false;
                }
            }
            // A screen plugged in later is found within two seconds.
            const auto now = std::chrono::steady_clock::now();
            if (!up && now - lastCheck > std::chrono::seconds(2)) {
                lastCheck = now;
                std::string label;
                if (!pickOutput(connector, crtc, crtcIndex, mode, label)) {
                    state("no screen");
                    continue;
                }
                if (!makeBuffer(back, mode.hdisplay, mode.vdisplay) || !makeBuffer(pics[0], w_, h_) || !makeBuffer(pics[1], w_, h_)) {
                    state("out of video memory");
                    down();
                    continue;
                }
                drm_mode_crtc set{};
                set.crtc_id = crtc;
                set.fb_id = back.fb;
                set.set_connectors_ptr = reinterpret_cast<uint64_t>(&connector);
                set.count_connectors = 1;
                set.mode = mode;
                set.mode_valid = 1;
                if (ioctl(fd_, DRM_IOCTL_MODE_SETCRTC, &set) != 0) {
                    state(std::string("the screen refused the mode: ") + std::strerror(errno));
                    down();
                    continue;
                }
                sharp_ = false;
                plane = pickPlane(crtcIndex);
                if (!plane) {
                    state("no display plane free");
                    down();
                    continue;
                }
                state(label + (sharp_ ? "" : ", soft scaling"));
                up = true;
            }
            if (!up || rgb.size() != size_t(w_) * size_t(h_) * 3) continue;

            Buffer &b = pics[next];
            next ^= 1;
            for (int y = 0; y < h_; y++) {
                const uint8_t *s = rgb.data() + size_t(y) * size_t(w_) * 3;
                auto *d = reinterpret_cast<uint32_t *>(b.map + size_t(y) * b.pitch);
                for (int x = 0; x < w_; x++, s += 3)
                    d[x] = uint32_t(s[0] * brightness / 100) << 16 | uint32_t(s[1] * brightness / 100) << 8 |
                           uint32_t(s[2] * brightness / 100);
            }
            const HdmiPlace at = hdmiPlace(how_, w_, h_, mode.hdisplay, mode.vdisplay);
            drm_mode_set_plane p{};
            p.plane_id = plane;
            p.crtc_id = crtc;
            p.fb_id = b.fb;
            p.crtc_x = at.x;
            p.crtc_y = at.y;
            p.crtc_w = uint32_t(at.w);
            p.crtc_h = uint32_t(at.h);
            const int srcW = how_ == "pixel" ? at.w : w_, srcH = how_ == "pixel" ? at.h : h_;
            p.src_w = uint32_t(srcW) << 16;
            p.src_h = uint32_t(srcH) << 16;
            if (ioctl(fd_, DRM_IOCTL_MODE_SETPLANE, &p) != 0) {
                // Unplugged, or the mode is gone: start over.
                state(std::string("lost the screen: ") + std::strerror(errno));
                down();
            }
        }
        down();
    }

    const std::string how_, wantMode_;
    const int w_, h_;
    int fd_ = -1;
    bool sharp_ = false;
    std::mutex lock_;
    std::condition_variable wake_;
    std::thread worker_;
    std::vector<uint8_t> inbox_;
    int brightness_ = 100;
    bool fresh_ = false, stop_ = false;
    std::string state_ = "starting";
};
