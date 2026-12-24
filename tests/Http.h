#pragma once
// Raw HTTP to 127.0.0.1 for the tests: whole requests, and ones cut short on purpose.
#include <string>

#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>

// Sends `request` as it is, then (`closeWrite`) ends the sending side, and reads the answer.
// The status code of the answer (0 none); its body in `body`.
inline int rawHttp(int port, const std::string& request, std::string* body = nullptr, bool closeWrite = false) {
    const int s = ::socket(AF_INET, SOCK_STREAM, 0);
    if (s < 0) return 0;
    timeval tv{5, 0};
    setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
    sockaddr_in a{};
    a.sin_family = AF_INET;
    a.sin_port = htons(uint16_t(port));
    a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    if (::connect(s, reinterpret_cast<sockaddr*>(&a), sizeof a) != 0) {
        ::close(s);
        return 0;
    }
    size_t sent = 0;
    while (sent < request.size()) {
        const ssize_t n = ::send(s, request.data() + sent, request.size() - sent, 0);
        if (n <= 0) break;
        sent += size_t(n);
    }
    if (closeWrite) ::shutdown(s, SHUT_WR);
    std::string reply;
    char buf[4096];
    for (;;) {
        const ssize_t n = ::recv(s, buf, sizeof buf, 0);
        if (n <= 0) break;
        reply.append(buf, size_t(n));
    }
    ::close(s);
    if (reply.rfind("HTTP/1.", 0) != 0 || reply.size() < 12) return 0;
    if (body) {
        const size_t at = reply.find("\r\n\r\n");
        *body = at == std::string::npos ? std::string() : reply.substr(at + 4);
    }
    return std::atoi(reply.c_str() + 9);
}

inline int httpGet(int port, const std::string& path, std::string* body = nullptr) {
    return rawHttp(port, "GET " + path + " HTTP/1.1\r\nHost: 127.0.0.1\r\nConnection: close\r\n\r\n", body);
}

inline int httpPost(int port, const std::string& path, const std::string& form) {
    return rawHttp(port, "POST " + path + " HTTP/1.1\r\nHost: 127.0.0.1\r\nConnection: close\r\n"
                         "Content-Type: application/x-www-form-urlencoded\r\nContent-Length: " +
                             std::to_string(form.size()) + "\r\n\r\n" + form);
}
