// A USB camera, passed on as the MJPEG it delivers: nothing is decoded or encoded here.
#pragma once

#include <dirent.h>
#include <fcntl.h>
#include <linux/videodev2.h>
#include <poll.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <cstring>
#include <functional>
#include <string>
#include <thread>
#include <vector>

// The first device that captures MJPEG; the Pi's own codec devices do not.
inline std::string findCamera(std::string *name = nullptr) {
    std::vector<std::string> nodes;
    if (DIR *d = opendir("/dev")) {
        while (const dirent *e = readdir(d))
            if (std::strncmp(e->d_name, "video", 5) == 0) nodes.push_back(std::string("/dev/") + e->d_name);
        closedir(d);
    }
    std::sort(nodes.begin(), nodes.end());
    for (const auto &path : nodes) {
        const int fd = open(path.c_str(), O_RDWR | O_NONBLOCK | O_CLOEXEC);
        if (fd < 0) continue;
        v4l2_capability cap{};
        bool ok = ioctl(fd, VIDIOC_QUERYCAP, &cap) == 0 && std::strcmp(reinterpret_cast<char *>(cap.driver), "uvcvideo") == 0 &&
                  (cap.device_caps & V4L2_CAP_VIDEO_CAPTURE);
        if (ok) {
            ok = false;
            v4l2_fmtdesc f{};
            f.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
            for (; !ok && ioctl(fd, VIDIOC_ENUM_FMT, &f) == 0; f.index++) ok = f.pixelformat == V4L2_PIX_FMT_MJPEG;
        }
        close(fd);
        if (!ok) continue;
        if (name) {
            *name = reinterpret_cast<char *>(cap.card);
            name->resize(std::min(name->size(), name->find(':')));  // "Camera 510: Camera 5"
            for (char &c : *name)
                if (c < 0x20 || c > 0x7e || c == '"' || c == '\\' || c == '<' || c == '>' || c == '&') c = ' ';
        }
        return path;
    }
    return "";
}

// One viewer at a time; a new one takes over from the old one. The camera is only on while somebody watches.
class Camera {
public:
    explicit Camera(const std::atomic<bool> &run) : run_(run) {}
    ~Camera() { end(); }

    bool busy() const { return busy_; }

    // Takes over the connection and closes it at the end.
    void serve(int sock, std::string device, int width, int height, int fps, std::function<bool()> allowed) {
        end();
        stop_ = false;
        busy_ = true;
        worker_ = std::thread([=, this] {
            stream(sock, device, width, height, fps, allowed);
            close(sock);
            busy_ = false;
        });
    }

private:
    void end() {
        stop_ = true;
        if (worker_.joinable()) worker_.join();
    }

    static bool sendAll(int sock, const void *data, size_t n) {
        const char *p = static_cast<const char *>(data);
        while (n > 0) {
            const ssize_t k = send(sock, p, n, MSG_NOSIGNAL);
            if (k <= 0) return false;
            p += k;
            n -= size_t(k);
        }
        return true;
    }

    void stream(int sock, const std::string &device, int width, int height, int fps, const std::function<bool()> &allowed) {
        struct Map { void *at; size_t size; };
        std::vector<Map> maps;
        const int fd = open(device.c_str(), O_RDWR | O_NONBLOCK | O_CLOEXEC);
        auto type = v4l2_buf_type(V4L2_BUF_TYPE_VIDEO_CAPTURE);
        bool on = false;
        if (fd >= 0) {
            v4l2_format f{};
            f.type = type;
            f.fmt.pix.width = uint32_t(width);
            f.fmt.pix.height = uint32_t(height);
            f.fmt.pix.pixelformat = V4L2_PIX_FMT_MJPEG;
            v4l2_streamparm rate{};
            rate.type = type;
            rate.parm.capture.timeperframe = {1, uint32_t(fps)};
            v4l2_requestbuffers want{};
            want.count = 4;
            want.type = type;
            want.memory = V4L2_MEMORY_MMAP;
            on = ioctl(fd, VIDIOC_S_FMT, &f) == 0 && f.fmt.pix.pixelformat == V4L2_PIX_FMT_MJPEG;
            if (on) ioctl(fd, VIDIOC_S_PARM, &rate);
            on = on && ioctl(fd, VIDIOC_REQBUFS, &want) == 0 && want.count >= 2;
            for (uint32_t i = 0; on && i < want.count; i++) {
                v4l2_buffer b = buffer(i);
                on = ioctl(fd, VIDIOC_QUERYBUF, &b) == 0;
                if (!on) break;
                void *at = mmap(nullptr, b.length, PROT_READ | PROT_WRITE, MAP_SHARED, fd, off_t(b.m.offset));
                on = at != MAP_FAILED;
                if (!on) break;
                maps.push_back({at, b.length});
                on = ioctl(fd, VIDIOC_QBUF, &b) == 0;
            }
            on = on && ioctl(fd, VIDIOC_STREAMON, &type) == 0;
        }

        static const char no[] = "HTTP/1.1 503 Service Unavailable\r\nContent-Length: 0\r\nConnection: close\r\n\r\n";
        static const char yes[] = "HTTP/1.1 200 OK\r\nContent-Type: multipart/x-mixed-replace; boundary=frame\r\n"
                                  "Cache-Control: no-store\r\nConnection: close\r\n\r\n";
        bool ok = on ? sendAll(sock, yes, sizeof yes - 1) : sendAll(sock, no, sizeof no - 1) && false;
        while (ok && run_ && !stop_ && allowed()) {
            pollfd p{fd, POLLIN, 0};
            if (poll(&p, 1, 3000) <= 0 || (p.revents & (POLLERR | POLLHUP))) break;  // unplugged or stuck
            v4l2_buffer b = buffer(0);
            if (ioctl(fd, VIDIOC_DQBUF, &b) != 0) {
                if (errno == EAGAIN) continue;
                break;
            }
            // After a slow moment several pictures wait: only the newest counts.
            for (v4l2_buffer newer = buffer(0); ioctl(fd, VIDIOC_DQBUF, &newer) == 0; newer = buffer(0)) {
                ioctl(fd, VIDIOC_QBUF, &b);
                b = newer;
            }
            if (b.index < maps.size() && b.bytesused > 2 && !(b.flags & V4L2_BUF_FLAG_ERROR)) {
                const std::string head = "--frame\r\nContent-Type: image/jpeg\r\nContent-Length: " + std::to_string(b.bytesused) + "\r\n\r\n";
                ok = sendAll(sock, head.data(), head.size()) && sendAll(sock, maps[b.index].at, b.bytesused) && sendAll(sock, "\r\n", 2);
            }
            ioctl(fd, VIDIOC_QBUF, &b);
        }
        if (on) ioctl(fd, VIDIOC_STREAMOFF, &type);
        for (const auto &m : maps) munmap(m.at, m.size);
        if (fd >= 0) close(fd);
    }

    static v4l2_buffer buffer(uint32_t index) {
        v4l2_buffer b{};
        b.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
        b.memory = V4L2_MEMORY_MMAP;
        b.index = index;
        return b;
    }

    const std::atomic<bool> &run_;
    std::atomic<bool> stop_{false}, busy_{false};
    std::thread worker_;
};
