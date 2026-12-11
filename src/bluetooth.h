// Pairing a Bluetooth controller from the receiver's page, through BlueZ's bluetoothctl. The receiver runs as
// the user "daemon"; bluetooth.conf (installed with it) lets that user talk to BlueZ.
#pragma once

#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <sys/wait.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstring>
#include <mutex>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

// "AA:BB:CC:DD:EE:FF" and nothing else: it ends up on a command line.
inline bool isBluetoothAddress(const std::string &a) {
    if (a.size() != 17) return false;
    for (size_t k = 0; k < a.size(); k++)
        if (k % 3 == 2 ? a[k] != ':' : !isxdigit(static_cast<unsigned char>(a[k]))) return false;
    return true;
}

class Bluetooth {
public:
    explicit Bluetooth(const std::atomic<bool> &run) : run_(run) {}

    ~Bluetooth() {
        if (worker_.joinable()) worker_.join();
    }

    bool available() const { return access(Tool, X_OK) == 0; }

    // Starts a search or a pairing in the background; false while one is still running.
    bool search() {
        return start("searching", [this] { ctl({"--timeout", "20", "scan", "on"}, 25); });
    }

    bool pair(const std::string &address) {
        if (!isBluetoothAddress(address)) return false;
        return start("pairing", [this, address] {
            ctl({"scan", "off"}, 5);
            const std::string out = ctl({"--agent", "NoInputNoOutput", "--timeout", "30", "pair", address}, 35);
            ctl({"trust", address}, 10);
            const std::string on = ctl({"--timeout", "15", "connect", address}, 20);
            std::lock_guard<std::mutex> hold(lock_);
            result_ = on.find("Connection successful") != std::string::npos ? "connected"
                      : out.find("Pairing successful") != std::string::npos || out.find("AlreadyExists") != std::string::npos
                          ? "paired, not connected: press a button on the controller"
                          : "pairing failed: put the controller into pairing mode and try again";
        });
    }

    bool forget(const std::string &address) {
        if (!isBluetoothAddress(address)) return false;
        return start("removing", [this, address] { ctl({"remove", address}, 10); });
    }

    // {"busy":"searching","result":"...","devices":[{"mac":..,"name":..,"pad":1,"paired":1,"connected":0},...]}
    std::string json() {
        std::string busy, result;
        {
            std::lock_guard<std::mutex> hold(lock_);
            busy = busy_;
            result = result_;
        }
        std::string list;
        int shown = 0;
        std::istringstream lines(ctl({"devices"}, 5));
        for (std::string line; std::getline(lines, line) && shown < 24;) {
            const auto at = line.find("Device ");
            if (at == std::string::npos || line.size() < at + 24) continue;
            const std::string mac = line.substr(at + 7, 17);
            if (!isBluetoothAddress(mac)) continue;
            std::string name = line.substr(at + 25);
            const std::string info = ctl({"info", mac}, 5);
            const auto yes = [&info](const char *key) { return info.find(std::string(key) + ": yes") != std::string::npos; };
            const bool pad = info.find("Icon: input-gaming") != std::string::npos;
            // Phones, TVs and speakers nearby are of no use here; nameless devices could still be a pad.
            if (!pad && info.find("Icon: ") != std::string::npos && !yes("Paired")) continue;
            // Devices that only send their address (BLE beacons, phones nearby) are no controller to pair.
            std::string dashed = mac;
            std::replace(dashed.begin(), dashed.end(), ':', '-');
            if (!pad && !yes("Paired") && clean(name) == dashed) continue;
            list += std::string(list.empty() ? "" : ",") + "{\"mac\":\"" + mac + "\",\"name\":\"" + clean(name) + "\",\"pad\":" +
                    (pad ? "1" : "0") + ",\"paired\":" + (yes("Paired") ? "1" : "0") + ",\"connected\":" +
                    (yes("Connected") ? "1" : "0") + "}";
            shown++;
        }
        return "{\"busy\":\"" + busy + "\",\"result\":\"" + clean(result) + "\",\"devices\":[" + list + "]}";
    }

private:
    static constexpr const char *Tool = "/usr/bin/bluetoothctl";

    template <typename F>
    bool start(const char *what, F job) {
        std::lock_guard<std::mutex> hold(lock_);
        if (!busy_.empty()) return false;
        if (worker_.joinable()) worker_.join();
        busy_ = what;
        result_.clear();
        worker_ = std::thread([this, job] {
            job();
            std::lock_guard<std::mutex> again(lock_);
            busy_.clear();
        });
        return true;
    }

    static std::string clean(std::string s) {
        std::string out;
        for (size_t k = 0; k < s.size(); k++) {
            if (s[k] == 0x1b) {  // colour codes of bluetoothctl
                while (k < s.size() && !isalpha(static_cast<unsigned char>(s[k]))) k++;
                continue;
            }
            const unsigned char c = static_cast<unsigned char>(s[k]);
            out += c < 0x20 || c > 0x7e || c == '"' || c == '\\' || c == '<' || c == '>' || c == '&' ? ' ' : char(c);
        }
        while (!out.empty() && out.back() == ' ') out.pop_back();
        return out.substr(0, 48);
    }

    // Runs bluetoothctl without a shell and returns what it printed; stopped after `limit` seconds.
    std::string ctl(std::vector<std::string> args, int limit) {
        int pipe_[2];
        if (pipe(pipe_) != 0) return "";
        const pid_t pid = fork();
        if (pid == 0) {
            dup2(pipe_[1], 1);
            dup2(pipe_[1], 2);
            const int nul = open("/dev/null", O_RDONLY);
            if (nul >= 0) dup2(nul, 0);
            for (int fd = 3; fd < 1024; fd++) close(fd);
            std::vector<char *> argv{const_cast<char *>(Tool)};
            for (auto &a : args) argv.push_back(a.data());
            argv.push_back(nullptr);
            execv(Tool, argv.data());
            _exit(127);
        }
        close(pipe_[1]);
        if (pid < 0) {
            close(pipe_[0]);
            return "";
        }
        std::string out;
        const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(limit);
        while (true) {
            pollfd fd{pipe_[0], POLLIN, 0};
            const bool late = std::chrono::steady_clock::now() >= until || !run_;
            if (late) kill(pid, SIGTERM);
            if (poll(&fd, 1, 200) > 0) {
                char buf[1024];
                const ssize_t n = read(pipe_[0], buf, sizeof buf);
                if (n <= 0) break;
                if (out.size() < 65536) out.append(buf, size_t(n));
            } else if (late) {
                break;
            }
        }
        close(pipe_[0]);
        int status = 0;
        if (waitpid(pid, &status, WNOHANG) == 0) {
            kill(pid, SIGKILL);
            waitpid(pid, &status, 0);
        }
        return out;
    }

    const std::atomic<bool> &run_;
    std::mutex lock_;
    std::thread worker_;
    std::string busy_, result_;
};
