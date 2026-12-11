// Settings of the receiver: a key=value file, written by the web page.
#pragma once

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <string>
#include <vector>

struct Config {
    std::string name = "LED wall";
    int rows = 64, cols = 64, chain = 1, parallel = 1;
    int slowdown = 4, pwm_bits = 11, pwm_lsb_ns = 130, dither_bits = 0, brightness = 100;
    int row_addr = 0, scan = 0, multiplexing = 0, limit_hz = 0, inverse = 0, no_pulse = 0;
    std::string rgb = "RGB", mapper, panel_type, mapping = "regular";
    std::string idle = "info";  // info | black | hold
    int idle_sec = 10;
    std::string sound = "auto";  // auto | off | an ALSA device
    int camera = 0;              // the USB camera may be used by the host
    int hub75 = 1;               // drive the HUB75 panels on the GPIO pins
    std::string hdmi = "off";    // off | fit | pixel: the picture on the HDMI port as well (or instead)
    std::string hdmi_mode = "auto";  // auto (what the screen prefers) or WxH, e.g. 1920x1080
    int pads = 1;                // game controllers at the Pi play the games on the host

    struct Int { const char *key; int Config::*v; int lo, hi; };
    struct Str { const char *key; std::string Config::*v; size_t max; };

    static const std::vector<Int> &ints() {
        static const std::vector<Int> k = {
            {"rows", &Config::rows, 8, 64},        {"cols", &Config::cols, 16, 256},
            {"chain", &Config::chain, 1, 24},      {"parallel", &Config::parallel, 1, 3},
            {"slowdown", &Config::slowdown, 0, 10}, {"pwm_bits", &Config::pwm_bits, 1, 11},
            {"pwm_lsb_ns", &Config::pwm_lsb_ns, 50, 3000}, {"dither_bits", &Config::dither_bits, 0, 2},
            {"brightness", &Config::brightness, 1, 100},   {"row_addr", &Config::row_addr, 0, 5},
            {"scan", &Config::scan, 0, 1},         {"multiplexing", &Config::multiplexing, 0, 22},
            {"limit_hz", &Config::limit_hz, 0, 400}, {"inverse", &Config::inverse, 0, 1},
            {"no_pulse", &Config::no_pulse, 0, 1}, {"idle_sec", &Config::idle_sec, 1, 3600},
            {"camera", &Config::camera, 0, 1},     {"hub75", &Config::hub75, 0, 1},
            {"pads", &Config::pads, 0, 1}};
        return k;
    }

    static const std::vector<Str> &strings() {
        static const std::vector<Str> k = {
            {"name", &Config::name, 15},       {"rgb", &Config::rgb, 3},
            {"mapper", &Config::mapper, 80},   {"panel_type", &Config::panel_type, 16},
            {"mapping", &Config::mapping, 24}, {"idle", &Config::idle, 5},
            {"sound", &Config::sound, 64},     {"hdmi", &Config::hdmi, 5},
            {"hdmi_mode", &Config::hdmi_mode, 9}};
        return k;
    }

    // Only cards by name or number: other ALSA names can write files and start programs.
    static bool isSoundDevice(const std::string &v) {
        if (v == "auto" || v == "off" || v == "default") return true;
        if (v.rfind("hw:", 0) != 0 && v.rfind("plughw:", 0) != 0) return false;
        return std::all_of(v.begin(), v.end(), [](unsigned char c) { return isalnum(c) || c == ':' || c == '=' || c == ',' || c == '_'; });
    }

    // "auto" or width x height, e.g. 1920x1080.
    static bool isScreenMode(const std::string &v) {
        if (v == "auto") return true;
        const auto x = v.find('x');
        if (x == std::string::npos || x == 0 || x + 1 == v.size()) return false;
        return std::all_of(v.begin(), v.end(), [](unsigned char c) { return isdigit(c) || c == 'x'; }) && v.find('x', x + 1) == std::string::npos;
    }

    // Takes a value if it is valid. The text ends up in JSON, HTML and the config file, so anything that
    // would need escaping there is refused.
    bool set(const std::string &key, const std::string &value) {
        for (const auto &i : ints()) {
            if (key != i.key) continue;
            char *end = nullptr;
            const long v = std::strtol(value.c_str(), &end, 10);
            if (value.empty() || *end || v < i.lo || v > i.hi) return false;
            this->*i.v = static_cast<int>(v);
            return true;
        }
        for (const auto &s : strings()) {
            if (key != s.key) continue;
            if (value.size() > s.max) return false;
            for (const unsigned char c : value)
                if (c < 0x20 || c > 0x7e || c == '"' || c == '\\' || c == '<' || c == '>' || c == '&') return false;
            if (key == "idle" && value != "info" && value != "black" && value != "hold") return false;
            if (key == "sound" && !isSoundDevice(value)) return false;
            if (key == "hdmi" && value != "off" && value != "fit" && value != "pixel") return false;
            if (key == "hdmi_mode" && !isScreenMode(value)) return false;
            if (key == "rgb") {
                std::string sorted = value;
                std::sort(sorted.begin(), sorted.end());
                if (sorted != "BGR") return false;
            }
            this->*s.v = value;
            return true;
        }
        return false;
    }

    bool load(const std::string &path) {
        std::ifstream in(path);
        if (!in) return false;
        std::string line;
        while (std::getline(in, line)) {
            if (!line.empty() && line.back() == '\r') line.pop_back();
            const auto eq = line.find('=');
            if (line.empty() || line[0] == '#' || eq == std::string::npos) continue;
            if (!set(line.substr(0, eq), line.substr(eq + 1)))
                std::fprintf(stderr, "config: ignored \"%s\"\n", line.c_str());
        }
        return true;
    }

    // Written next to the file first, so a power cut never leaves half a config.
    bool save(const std::string &path) const {
        const std::string tmp = path + ".new";
        {
            std::ofstream out(tmp, std::ios::trunc);
            for (const auto &s : strings()) out << s.key << '=' << this->*s.v << '\n';
            for (const auto &i : ints()) out << i.key << '=' << this->*i.v << '\n';
            out.flush();
            if (!out) return false;
        }
        return std::rename(tmp.c_str(), path.c_str()) == 0;
    }

    std::string json() const {
        std::string o = "{";
        for (const auto &s : strings()) o += std::string("\"") + s.key + "\":\"" + this->*s.v + "\",";
        for (const auto &i : ints()) o += std::string("\"") + i.key + "\":" + std::to_string(this->*i.v) + ",";
        o.back() = '}';
        return o;
    }
};
