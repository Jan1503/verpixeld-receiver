// Small web server for the settings page: one request per connection, one thread.
#pragma once

#include <arpa/inet.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>

#include <cstring>
#include <functional>
#include <map>
#include <string>

struct Request {
    std::string method, path, body;
    std::map<std::string, std::string> query;
    std::string peer;       // the address it came from
    bool fromPage = false;  // carries our own header, which a form on a foreign web page cannot send
};

struct Response {
    int status = 200;
    std::string type = "application/json", body = "{\"ok\":1}";
    std::function<void(int)> takeOver = nullptr;  // answers by itself and closes the connection
};

inline std::string urlDecode(const std::string &s) {
    std::string o;
    for (size_t i = 0; i < s.size(); i++) {
        if (s[i] == '+') o += ' ';
        else if (s[i] == '%' && i + 2 < s.size() && isxdigit((unsigned char)s[i + 1]) && isxdigit((unsigned char)s[i + 2])) {
            o += static_cast<char>(std::stoi(s.substr(i + 1, 2), nullptr, 16));
            i += 2;
        } else o += s[i];
    }
    return o;
}

inline std::map<std::string, std::string> parseForm(const std::string &s) {
    std::map<std::string, std::string> m;
    size_t at = 0;
    while (at < s.size()) {
        size_t end = s.find('&', at);
        if (end == std::string::npos) end = s.size();
        const std::string part = s.substr(at, end - at);
        const size_t eq = part.find('=');
        if (eq != std::string::npos) m[urlDecode(part.substr(0, eq))] = urlDecode(part.substr(eq + 1));
        at = end + 1;
    }
    return m;
}

inline int listenTcp(uint16_t port) {
    const int s = socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0);
    const int on = 1;
    setsockopt(s, SOL_SOCKET, SO_REUSEADDR, &on, sizeof on);
    sockaddr_in a{};
    a.sin_family = AF_INET;
    a.sin_port = htons(port);
    if (s < 0 || bind(s, reinterpret_cast<sockaddr *>(&a), sizeof a) < 0 || listen(s, 8) < 0) {
        if (s >= 0) close(s);
        return -1;
    }
    return s;
}

// Serves one connection of the listening socket; returns after a second without one.
inline void serveOne(int listener, const std::function<Response(const Request &)> &handle) {
    timeval wait{1, 0};
    setsockopt(listener, SOL_SOCKET, SO_RCVTIMEO, &wait, sizeof wait);
    sockaddr_in from{};
    socklen_t fromLen = sizeof from;
    const int c = accept4(listener, reinterpret_cast<sockaddr *>(&from), &fromLen, SOCK_CLOEXEC);
    if (c < 0) return;
    timeval limit{2, 0};
    setsockopt(c, SOL_SOCKET, SO_RCVTIMEO, &limit, sizeof limit);
    setsockopt(c, SOL_SOCKET, SO_SNDTIMEO, &limit, sizeof limit);

    std::string in;
    char buf[2048];
    size_t head = std::string::npos, need = 0;
    while (in.size() < 16384) {
        const ssize_t n = recv(c, buf, sizeof buf, 0);
        if (n <= 0) break;
        in.append(buf, size_t(n));
        if (head == std::string::npos && (head = in.find("\r\n\r\n")) != std::string::npos) {
            std::string h = in.substr(0, head);
            for (char &ch : h) ch = static_cast<char>(tolower((unsigned char)ch));
            const size_t l = h.find("\r\ncontent-length:");
            if (l != std::string::npos) need = std::strtoul(h.c_str() + l + 17, nullptr, 10);
            if (need > 8192) break;
        }
        if (head != std::string::npos && in.size() >= head + 4 + need) break;
    }

    Response r;
    const size_t a = in.find(' '), b = a == std::string::npos ? a : in.find(' ', a + 1);
    if (head == std::string::npos || b == std::string::npos || b > head || in.size() < head + 4 + need) {
        r.status = 400;
    } else {
        Request q;
        q.method = in.substr(0, a);
        q.path = in.substr(a + 1, b - a - 1);
        const size_t mark = q.path.find('?');
        if (mark != std::string::npos) {
            q.query = parseForm(q.path.substr(mark + 1));
            q.path.resize(mark);
        }
        q.body = in.substr(head + 4, need);
        q.fromPage = in.substr(0, head).find("X-Receiver:") != std::string::npos;
        char peer[INET_ADDRSTRLEN];
        q.peer = inet_ntop(AF_INET, &from.sin_addr, peer, sizeof peer);
        r = handle(q);
        if (r.takeOver) return r.takeOver(c);
    }

    const char *text = r.status == 200 ? "OK" : r.status == 400 ? "Bad Request" : r.status == 403 ? "Forbidden" : "Not Found";
    const std::string out = "HTTP/1.1 " + std::to_string(r.status) + " " + text + "\r\nContent-Type: " + r.type +
                            "\r\nContent-Length: " + std::to_string(r.body.size()) +
                            "\r\nCache-Control: no-store\r\nConnection: close\r\n\r\n" + r.body;
    size_t sent = 0;
    while (sent < out.size()) {
        const ssize_t n = send(c, out.data() + sent, out.size() - sent, MSG_NOSIGNAL);
        if (n <= 0) break;
        sent += size_t(n);
    }
    close(c);
}
