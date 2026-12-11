// verpixeld receiver: shows the RGB frames a verpixeld host sends over the network on a HUB75 wall.
// It can also play the host's sound and hand it the picture of a USB camera. Everything else happens on the host. GPL-3.0-or-later.

#include <ifaddrs.h>
#include <net/if.h>
#include <poll.h>
#include <pwd.h>
#include <sys/stat.h>

#include <atomic>
#include <chrono>
#include <csignal>
#include <mutex>
#include <thread>

#include "audio.h"
#include "camera.h"
#include "config.h"
#include "graphics.h"
#include "led-matrix.h"
#include "page.h"
#include "stream.h"
#include "web.h"

#define VERSION "1.1"

namespace {

using Clock = std::chrono::steady_clock;

constexpr uint16_t StreamPort = 7777, DiscoveryPort = 7778, WebPort = 5000;
constexpr uint8_t Probe = 0x01, Announce = 0x02, NeedKey = 0x03, Shown = 0x04;
constexpr uint8_t RgbBits = 24;  // tells the host to send RGB frames instead of panel bit planes
const char *const DropUser = "daemon";

std::atomic<bool> g_run{true};
void stop(int) { g_run = false; }

struct Shared {
    std::mutex lock;
    Config config;
    std::string configPath, from, wrong, test;
    Clock::time_point testUntil;
    std::atomic<int> brightness{100};
    std::atomic<uint64_t> good{0}, drop{0};
    std::atomic<float> fps{0};
    int width = 0, height = 0;
    Audio *audio = nullptr;
    Camera *camera = nullptr;
};

struct Identity {
    std::string ip = "0.0.0.0", mac = "00:00:00:00:00:00", id = "0000000000000000", host;
    uint8_t macBytes[6]{}, idBytes[8]{};
    in_addr addr{};
};

std::string readText(const std::string &path) {
    std::ifstream in(path);
    std::string s;
    std::getline(in, s, '\0');
    while (!s.empty() && (s.back() == '\n' || s.back() == '\r')) s.pop_back();
    return s;
}

// The first real network interface that is up, and the Pi's serial number as the id that stays.
Identity identify() {
    Identity me;
    ifaddrs *list = nullptr;
    if (getifaddrs(&list) == 0) {
        for (const ifaddrs *i = list; i; i = i->ifa_next) {
            if (!i->ifa_addr || i->ifa_addr->sa_family != AF_INET) continue;
            if ((i->ifa_flags & IFF_LOOPBACK) || !(i->ifa_flags & IFF_RUNNING)) continue;
            me.addr = reinterpret_cast<const sockaddr_in *>(i->ifa_addr)->sin_addr;
            char text[INET_ADDRSTRLEN];
            me.ip = inet_ntop(AF_INET, &me.addr, text, sizeof text);
            me.mac = readText(std::string("/sys/class/net/") + i->ifa_name + "/address");
            break;
        }
        freeifaddrs(list);
    }
    unsigned m[6] = {};
    if (std::sscanf(me.mac.c_str(), "%x:%x:%x:%x:%x:%x", &m[0], &m[1], &m[2], &m[3], &m[4], &m[5]) == 6)
        for (int k = 0; k < 6; k++) me.macBytes[k] = uint8_t(m[k]);
    const std::string serial = readText("/proc/device-tree/serial-number");
    if (serial.size() == 16 && serial.find_first_not_of("0123456789abcdef") == std::string::npos) me.id = serial;
    for (int k = 0; k < 8; k++) me.idBytes[k] = uint8_t(std::stoi(me.id.substr(size_t(k) * 2, 2), nullptr, 16));
    char name[64] = {};
    gethostname(name, sizeof name - 1);
    me.host = name;
    return me;
}

int bindUdp(uint16_t port, int receiveBuffer) {
    const int s = socket(AF_INET, SOCK_DGRAM | SOCK_CLOEXEC, 0);
    if (s < 0) return -1;
    const int on = 1;
    setsockopt(s, SOL_SOCKET, SO_BROADCAST, &on, sizeof on);
    if (receiveBuffer && setsockopt(s, SOL_SOCKET, SO_RCVBUFFORCE, &receiveBuffer, sizeof receiveBuffer) < 0)
        setsockopt(s, SOL_SOCKET, SO_RCVBUF, &receiveBuffer, sizeof receiveBuffer);
    sockaddr_in a{};
    a.sin_family = AF_INET;
    a.sin_port = htons(port);
    if (bind(s, reinterpret_cast<sockaddr *>(&a), sizeof a) < 0) {
        close(s);
        return -1;
    }
    return s;
}

// Same announcement as the RP2350 panels: magic, type, mac, ip, ports, size, colour depth, name, version, id.
std::vector<uint8_t> announcement(const Shared &s, const Identity &me, const std::string &name) {
    std::vector<uint8_t> p = {'V', 'P', 'X', 'D', Announce};
    const auto u16 = [&p](int v) { p.push_back(uint8_t(v >> 8)); p.push_back(uint8_t(v)); };
    const auto text = [&p](const std::string &t, size_t n) {
        for (size_t k = 0; k < n; k++) p.push_back(k < t.size() && k + 1 < n ? uint8_t(t[k]) : 0);
    };
    p.insert(p.end(), me.macBytes, me.macBytes + 6);
    const auto *ip = reinterpret_cast<const uint8_t *>(&me.addr);
    p.insert(p.end(), ip, ip + 4);
    u16(StreamPort);
    u16(WebPort);
    u16(s.width);
    u16(s.height);
    p.push_back(RgbBits);
    text(name, 16);
    text(VERSION, 8);
    p.insert(p.end(), me.idBytes, me.idBytes + 8);
    return p;
}

void discoveryLoop(Shared &s, int sock) {
    auto next = Clock::now();
    while (g_run) {
        pollfd fd{sock, POLLIN, 0};
        const bool asked = poll(&fd, 1, 500) > 0;
        sockaddr_in to{};
        socklen_t len = sizeof to;
        uint8_t buf[64];
        const ssize_t n = asked ? recvfrom(sock, buf, sizeof buf, 0, reinterpret_cast<sockaddr *>(&to), &len) : 0;
        const bool probe = n >= 5 && std::memcmp(buf, "VPXD", 4) == 0 && buf[4] == Probe;
        const bool due = Clock::now() >= next;
        if (!probe && !due) continue;
        std::string name;
        {
            std::lock_guard<std::mutex> hold(s.lock);
            name = s.config.name;
        }
        const auto p = announcement(s, identify(), name);
        if (probe) sendto(sock, p.data(), p.size(), 0, reinterpret_cast<sockaddr *>(&to), len);
        if (due) {
            next = Clock::now() + std::chrono::seconds(3);
            sockaddr_in all{};
            all.sin_family = AF_INET;
            all.sin_port = htons(DiscoveryPort);
            all.sin_addr.s_addr = INADDR_BROADCAST;
            sendto(sock, p.data(), p.size(), 0, reinterpret_cast<sockaddr *>(&all), sizeof all);
        }
    }
}

Response fail(int status, const std::string &why) {
    return {status, "application/json", "{\"ok\":0,\"error\":\"" + why + "\"}"};
}

Response statusJson(Shared &s, Clock::time_point started) {
    const Identity me = identify();
    const double temp = std::atof(readText("/sys/class/thermal/thermal_zone0/temp").c_str()) / 1000.0;
    const long up = std::chrono::duration_cast<std::chrono::seconds>(Clock::now() - started).count();
    std::string cameraName;
    const bool haveCamera = !findCamera(&cameraName).empty();
    const std::string sound = s.audio ? ",\"audio\":" + s.audio->json() : "";
    std::lock_guard<std::mutex> hold(s.lock);
    char b[1024];
    std::snprintf(b, sizeof b,
                  "{\"kind\":\"verpixeld-panel\",\"board\":\"pi\",\"format\":\"rgb\",\"ip\":\"%s\",\"mac\":\"%s\",\"id\":\"%s\","
                  "\"name\":\"%s\",\"host\":\"%s\",\"ver\":\"" VERSION "\",\"w\":%d,\"h\":%d,\"bits\":%d,\"udp\":%d,\"web\":%d,"
                  "\"good\":%llu,\"drop\":%llu,\"fps\":%.1f,\"up\":%ld,\"temp\":%.1f,\"brightness\":%d,\"from\":\"%s\",\"wrong\":\"%s\","
                  "\"camera\":%d,\"cameraName\":\"%s\",\"cameraOn\":%d",
                  me.ip.c_str(), me.mac.c_str(), me.id.c_str(), s.config.name.c_str(), me.host.c_str(), s.width, s.height,
                  RgbBits, StreamPort, WebPort, (unsigned long long)s.good, (unsigned long long)s.drop, double(s.fps), up, temp,
                  int(s.brightness), s.from.c_str(), s.wrong.c_str(), haveCamera && s.config.camera ? 1 : 0, cameraName.c_str(),
                  s.camera->busy() ? 1 : 0);
    return {200, "application/json", b + sound + "}"};
}

Response handle(Shared &s, Clock::time_point started, const Request &q) {
    if (q.path == "/" || q.path == "/index.html") return {200, "text/html; charset=utf-8", PAGE};
    if (q.path == "/status") return statusJson(s, started);

    if (q.path == "/config" && q.method == "GET") {
        std::lock_guard<std::mutex> hold(s.lock);
        return {200, "application/json", s.config.json()};
    }

    // Only for the host that drives the wall, and only if it was allowed on the page.
    if (q.path == "/camera") {
        const auto number = [&q](const char *key, int otherwise, int lo, int hi) {
            const auto v = q.query.find(key);
            return v == q.query.end() ? otherwise : std::clamp(std::atoi(v->second.c_str()), lo, hi);
        };
        const auto allowed = [&s, peer = q.peer] {
            std::lock_guard<std::mutex> hold(s.lock);
            return s.config.camera != 0 && s.from == peer;
        };
        if (!allowed()) return fail(403, "the camera is off or this is not the host of the wall");
        const std::string device = findCamera();
        if (device.empty()) return fail(404, "no camera");
        Response r;
        r.takeOver = [&s, allowed, device, w = number("w", 640, 160, 1920), h = number("h", 480, 90, 1080),
                      fps = number("fps", 15, 1, 30)](int sock) { s.camera->serve(sock, device, w, h, fps, allowed); };
        return r;
    }

    // The host's "identify" comes as the RP2350 panels' test commands; everything else of theirs is ignored.
    if (q.path == "/cmd") {
        const auto c = q.query.find("c");
        if (c != q.query.end() && c->second.rfind("t ", 0) == 0) {
            std::lock_guard<std::mutex> hold(s.lock);
            s.test = c->second == "t n" ? "" : "white";
            s.testUntil = Clock::now() + std::chrono::seconds(3);
        }
        return {};
    }

    if (q.method != "POST") return fail(404, "not found");
    if (!q.fromPage) return fail(403, "X-Receiver header missing");
    const auto form = parseForm(q.body);

    if (q.path == "/test") {
        const auto p = form.find("p");
        static const std::string known[] = {"red", "green", "blue", "white", "gradient", "grid", "off"};
        if (p == form.end() || std::find(std::begin(known), std::end(known), p->second) == std::end(known))
            return fail(400, "unknown test");
        std::lock_guard<std::mutex> hold(s.lock);
        s.test = p->second == "off" ? "" : p->second;
        s.testUntil = Clock::now() + std::chrono::seconds(30);
        return {};
    }

    if (q.path != "/brightness" && q.path != "/config") return fail(404, "not found");
    std::lock_guard<std::mutex> hold(s.lock);
    Config next = s.config;
    if (q.path == "/brightness") {
        const auto v = form.find("v");
        if (v == form.end() || !next.set("brightness", v->second)) return fail(400, "brightness must be 1 to 100");
    } else {
        for (const auto &kv : form) {
            if (next.set(kv.first, kv.second)) continue;
            const bool plain = std::all_of(kv.first.begin(), kv.first.end(), [](unsigned char c) { return isalnum(c) || c == '_'; });
            return fail(400, "invalid value for " + (plain ? kv.first : std::string("?")));
        }
    }
    if (!next.save(s.configPath)) return fail(400, "could not write the settings file");
    s.config = next;
    s.brightness = next.brightness;
    if (q.path == "/config") g_run = false;  // the matrix takes its geometry only at start: systemd restarts us
    return {};
}

void drawTest(rgb_matrix::FrameCanvas *c, const std::string &what) {
    const int w = c->width(), h = c->height();
    if (what == "red") return c->Fill(255, 0, 0);
    if (what == "green") return c->Fill(0, 255, 0);
    if (what == "blue") return c->Fill(0, 0, 255);
    if (what == "white") return c->Fill(255, 255, 255);
    for (int y = 0; y < h; y++)
        for (int x = 0; x < w; x++) {
            if (what == "grid") {
                const uint8_t v = x % 32 == 0 || y % 32 == 0 || x == w - 1 || y == h - 1 ? 255 : 0;
                c->SetPixel(x, y, v, v, v);
            } else {
                const auto v = uint8_t(x * 255 / std::max(1, w - 1));
                const int band = y * 4 / h;  // red, green, blue, grey
                c->SetPixel(x, y, band == 0 || band == 3 ? v : 0, band == 1 || band == 3 ? v : 0, band >= 2 ? v : 0);
            }
        }
}

// Dim text that moves every ten seconds, so it does not wear the same LEDs. Black after ten minutes.
void drawIdle(rgb_matrix::FrameCanvas *c, const rgb_matrix::Font *font, const std::string &name, long seconds) {
    c->Clear();
    if (!font || seconds > 600) return;
    const std::string lines[] = {name, identify().ip, "waiting for verpixeld"};
    const int step = int(seconds / 10), line = font->height() + 2, room = std::max(1, c->height() - 3 * line);
    const int x = 4 + step * 7 % std::max(1, c->width() - 155), y = step * 11 % room;
    const rgb_matrix::Color dim(0, 60, 70);
    for (int k = 0; k < 3; k++)
        rgb_matrix::DrawText(c, *font, x, y + k * line + font->baseline(), dim, nullptr, lines[k].c_str());
}

void reply(int sock, const sockaddr_in &to, uint8_t type, uint16_t frame) {
    const uint8_t p[] = {'V', 'P', 'X', 'D', type, uint8_t(frame >> 8), uint8_t(frame)};
    sendto(sock, p, sizeof p, 0, reinterpret_cast<const sockaddr *>(&to), sizeof to);
}

rgb_matrix::RGBMatrix *createMatrix(const Config &c) {
    rgb_matrix::RGBMatrix::Options o;
    o.hardware_mapping = c.mapping.c_str();
    o.rows = c.rows;
    o.cols = c.cols;
    o.chain_length = c.chain;
    o.parallel = c.parallel;
    o.pwm_bits = c.pwm_bits;
    o.pwm_lsb_nanoseconds = c.pwm_lsb_ns;
    o.pwm_dither_bits = c.dither_bits;
    o.brightness = c.brightness;
    o.scan_mode = c.scan;
    o.row_address_type = c.row_addr;
    o.multiplexing = c.multiplexing;
    o.disable_hardware_pulsing = c.no_pulse != 0;
    o.inverse_colors = c.inverse != 0;
    o.led_rgb_sequence = c.rgb.c_str();
    o.pixel_mapper_config = c.mapper.empty() ? nullptr : c.mapper.c_str();
    o.panel_type = c.panel_type.empty() ? nullptr : c.panel_type.c_str();
    o.limit_refresh_rate_hz = c.limit_hz;
    rgb_matrix::RuntimeOptions rt;
    rt.gpio_slowdown = c.slowdown;
    rt.drop_priv_user = rt.drop_priv_group = DropUser;
    return rgb_matrix::RGBMatrix::CreateFromOptions(o, rt);
}

// The frames: receive, put on the wall, confirm. Runs until the service stops or restarts.
void streamLoop(Shared &s, const Config &c, int sock, rgb_matrix::RGBMatrix *matrix, const rgb_matrix::Font *font) {
    using std::chrono::milliseconds;
    using std::chrono::seconds;

    FrameAssembler frames(s.width, s.height);
    rgb_matrix::FrameCanvas *back = matrix ? matrix->CreateFrameCanvas() : nullptr;
    std::vector<rgb_matrix::Color> pixels(size_t(s.width) * size_t(s.height));

    sockaddr_in sender{};
    bool haveSender = false, open = false, painted = false;
    const auto started = Clock::now();
    auto lastPacket = started, lastKeyAsk = started, fpsFrom = started;
    uint64_t fpsCount = 0;
    long idleStep = -1;
    std::string shownTest;
    int brightness = c.brightness;

    const auto swap = [&] { back = matrix->SwapOnVSync(back); };
    const auto present = [&] {
        if (!matrix) return;
        back->SetPixels(0, 0, s.width, s.height, pixels.data());
        swap();
    };

    while (g_run) {
        uint8_t buf[2048];
        sockaddr_in from{};
        socklen_t len = sizeof from;
        pollfd fd{sock, POLLIN, 0};
        const ssize_t n = poll(&fd, 1, 50) > 0 ? recvfrom(sock, buf, sizeof buf, 0, reinterpret_cast<sockaddr *>(&from), &len) : -1;
        const auto now = Clock::now();

        if (brightness != s.brightness && matrix) {
            brightness = s.brightness;
            matrix->SetBrightness(uint8_t(brightness));
            back->SetBrightness(uint8_t(brightness));
            idleStep = -1;
            if (painted && shownTest.empty()) present();  // pixels keep the brightness they were drawn with
        }

        std::string test;
        {
            std::lock_guard<std::mutex> hold(s.lock);
            if (!s.test.empty() && now >= s.testUntil) s.test.clear();
            test = s.test;
        }
        if (test != shownTest) {
            shownTest = test;
            idleStep = -1;
            if (matrix && !test.empty()) {
                drawTest(back, test);
                swap();
            } else if (painted) present();
        }

        if (n > 0) {
            // One sender at a time: a second one is ignored until the first has been silent for two seconds.
            if (!haveSender || from.sin_addr.s_addr != sender.sin_addr.s_addr || from.sin_port != sender.sin_port) {
                if (n < 4 || std::memcmp(buf, "VPXR", 4) != 0) continue;
                if (haveSender && now - lastPacket < seconds(2)) continue;
                sender = from;
                haveSender = true;
                open = false;
                frames.reset();
                char text[INET_ADDRSTRLEN];
                std::lock_guard<std::mutex> hold(s.lock);
                s.from = inet_ntop(AF_INET, &from.sin_addr, text, sizeof text);
                s.wrong.clear();
            }
            bool lost = false;
            const auto r = frames.add(buf, size_t(n), &lost);
            if (r == FrameAssembler::Result::WrongSize) {
                std::lock_guard<std::mutex> hold(s.lock);
                s.wrong = std::to_string(buf[10] << 8 | buf[11]) + " x " + std::to_string(buf[12] << 8 | buf[13]);
            } else if (r != FrameAssembler::Result::Ignored) {
                lastPacket = now;
                open = r == FrameAssembler::Result::Partial;
                if (lost) {
                    s.drop++;
                    reply(sock, sender, NeedKey, frames.frame());
                    lastKeyAsk = now;
                }
                if (!open) {
                    const auto &px = frames.pixels();
                    for (size_t k = 0; k < pixels.size(); k++) pixels[k] = rgb_matrix::Color(px[k * 3], px[k * 3 + 1], px[k * 3 + 2]);
                    painted = true;
                    idleStep = -1;
                    if (shownTest.empty()) present();
                    reply(sock, sender, Shown, frames.frame());
                    s.good++;
                    fpsCount++;
                }
            }
        } else if (open && now - lastPacket > milliseconds(60) && now - lastKeyAsk > milliseconds(200)) {
            // The end of a frame is missing and nothing follows.
            reply(sock, sender, NeedKey, frames.frame());
            lastKeyAsk = now;
        }

        if (now - fpsFrom >= seconds(2)) {
            s.fps = float(fpsCount) / std::chrono::duration<float>(now - fpsFrom).count();
            fpsCount = 0;
            fpsFrom = now;
        }

        // An unchanged picture still comes as a key frame every second, so silence means nobody is there.
        const long silent = std::chrono::duration_cast<seconds>(now - lastPacket).count();
        if (haveSender && silent >= c.idle_sec) {
            haveSender = false;
            std::lock_guard<std::mutex> hold(s.lock);
            s.from.clear();
            s.wrong.clear();
        }
        if (haveSender || !matrix || !shownTest.empty() || (c.idle == "hold" && painted)) continue;
        if (silent / 10 == idleStep) continue;
        idleStep = silent / 10;
        painted = false;
        std::string name;
        {
            std::lock_guard<std::mutex> hold(s.lock);
            name = s.config.name;
        }
        drawIdle(back, c.idle == "info" ? font : nullptr, name, silent);
        swap();
    }
}

}  // namespace

int main(int argc, char **argv) {
    Shared s;
    s.configPath = argc > 1 ? argv[1] : "/var/lib/verpixeld-receiver/config";
    const std::string fontPath = argc > 2 ? argv[2] : "/usr/local/share/verpixeld-receiver/font.bdf";
    if (!s.config.load(s.configPath)) {
        std::fprintf(stderr, "no settings in %s yet, starting with the defaults\n", s.configPath.c_str());
        s.config.save(s.configPath);
    }
    const Config c = s.config;
    s.brightness = c.brightness;

    // While still root: the ports, the large receive buffer, and the settings folder for the user we become.
    const int stream = bindUdp(StreamPort, 8 << 20), discovery = bindUdp(DiscoveryPort, 0), web = listenTcp(WebPort);
    if (stream < 0 || discovery < 0 || web < 0) {
        std::fprintf(stderr, "port %d is in use (is verpixeld running on this Pi?)\n",
                     stream < 0 ? StreamPort : discovery < 0 ? DiscoveryPort : WebPort);
        return 1;
    }
    if (const passwd *user = getpwnam(DropUser)) {
        const std::string dir = s.configPath.substr(0, s.configPath.rfind('/'));
        if (chown(dir.c_str(), user->pw_uid, user->pw_gid) != 0 || chown(s.configPath.c_str(), user->pw_uid, user->pw_gid) != 0)
            std::perror("settings folder");
    }
    rgb_matrix::Font font;
    const bool haveFont = font.LoadFont(fontPath.c_str());

    rgb_matrix::RGBMatrix *matrix = createMatrix(c);
    // Wrong settings must not lock the user out of the page that corrects them.
    if (!matrix) std::fprintf(stderr, "the matrix did not start with these settings; only the web page is available\n");
    s.width = matrix ? matrix->width() : c.cols * c.chain;
    s.height = matrix ? matrix->height() : c.rows * c.parallel;

    std::signal(SIGINT, stop);
    std::signal(SIGTERM, stop);
    const auto started = Clock::now();
    std::string card = c.sound == "off" ? "" : c.sound == "auto" ? findSoundCard() : c.sound;
    const int sound = card.empty() ? -1 : bindUdp(Audio::Port, 1 << 18);
    if (!card.empty() && sound < 0) {
        std::fprintf(stderr, "no sound: port %d is in use\n", Audio::Port);
        card.clear();
    }
    Audio audio(card, g_run);
    Camera camera(g_run);
    s.camera = &camera;
    std::thread hear, play;
    if (!card.empty()) {
        s.audio = &audio;
        hear = std::thread([&] { audio.receive(sound); });
        play = std::thread([&] { audio.play(); });
    }
    std::thread discover([&] { discoveryLoop(s, discovery); });
    std::thread pages([&] {
        while (g_run) serveOne(web, [&](const Request &q) { return handle(s, started, q); });
    });
    std::printf("verpixeld receiver " VERSION ", %dx%d, page on port %d, sound %s\n", s.width, s.height, WebPort,
                card.empty() ? "off" : card.c_str());
    std::fflush(stdout);

    streamLoop(s, c, stream, matrix, haveFont ? &font : nullptr);

    pages.join();
    if (hear.joinable()) hear.join();
    if (play.joinable()) play.join();
    discover.join();
    if (matrix) {
        matrix->Clear();
        delete matrix;
    }
    return 0;
}
