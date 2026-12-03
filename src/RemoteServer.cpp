#include "RemoteServer.h"

#include <chrono>
#include <cstdio>
#include <cstring>
#include <random>

#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
using socket_t = SOCKET;
static void closeSocket(socket_t s) { closesocket(s); }
static const socket_t kNoSocket = INVALID_SOCKET;
#else
#include <arpa/inet.h>
#include <ifaddrs.h>
#include <net/if.h>
#include <netinet/in.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <unistd.h>
using socket_t = int;
static void closeSocket(socket_t s) { close(s); }
static const socket_t kNoSocket = -1;
#endif

namespace {

#include "RemotePage.inc"  // kRemotePage: the page the phone shows (HTML, CSS and script in one)

uint64_t nowMs() {
    return uint64_t(std::chrono::duration_cast<std::chrono::milliseconds>(
                        std::chrono::steady_clock::now().time_since_epoch()).count());
}

void sendAll(socket_t s, const std::string& data) {
    size_t sent = 0;
    while (sent < data.size()) {
        const int n = int(::send(s, data.data() + sent, int(data.size() - sent), 0));
        if (n <= 0) return;
        sent += size_t(n);
    }
}

void reply(socket_t s, int status, const char* reason, const char* type, const std::string& body,
           const char* extra = "") {
    char head[512];
    std::snprintf(head, sizeof head,
                  "HTTP/1.1 %d %s\r\nContent-Type: %s\r\nContent-Length: %zu\r\nCache-Control: no-store\r\n"
                  "X-Content-Type-Options: nosniff\r\nReferrer-Policy: no-referrer\r\n%sConnection: close\r\n\r\n",
                  status, reason, type, body.size(), extra);
    sendAll(s, head + body);
}

// "%20" and "+" in a form's values
std::string formDecode(const std::string& v) {
    std::string out;
    for (size_t i = 0; i < v.size(); ++i) {
        if (v[i] == '+') out += ' ';
        else if (v[i] == '%' && i + 2 < v.size() &&
                 std::isxdigit((unsigned char)v[i + 1]) && std::isxdigit((unsigned char)v[i + 2])) {
            out += char(std::strtol(v.substr(i + 1, 2).c_str(), nullptr, 16));
            i += 2;
        } else out += v[i];
    }
    return out;
}

std::string formField(const std::string& body, const std::string& key) {
    size_t at = 0;
    while (at < body.size()) {
        size_t end = body.find('&', at);
        if (end == std::string::npos) end = body.size();
        const std::string pair = body.substr(at, end - at);
        const size_t eq = pair.find('=');
        if (pair.substr(0, eq) == key) return eq == std::string::npos ? std::string() : formDecode(pair.substr(eq + 1));
        at = end + 1;
    }
    return {};
}

// the same length and every character the same, without stopping at the first difference
bool sameSecret(const std::string& a, const std::string& b) {
    if (a.size() != b.size() || a.empty()) return false;
    unsigned char d = 0;
    for (size_t i = 0; i < a.size(); ++i) d |= static_cast<unsigned char>(a[i] ^ b[i]);
    return d == 0;
}

// text for HTML and JSON: the characters that would end a tag or a string, escaped
std::string escapeHtml(const std::string& t) {
    std::string o;
    for (char ch : t) {
        if (ch == '<') o += "&lt;";
        else if (ch == '>') o += "&gt;";
        else if (ch == '&') o += "&amp;";
        else if (ch == '"') o += "&quot;";
        else o += ch;
    }
    return o;
}
std::string escapeJson(const std::string& t) {
    std::string o;
    for (char ch : t) {
        if (ch == '"' || ch == '\\') { o += '\\'; o += ch; }
        else if (static_cast<unsigned char>(ch) >= 0x20) o += ch;
    }
    return o;
}

std::string stalePage(const std::string& appName, const std::string& text) {
    return "<!DOCTYPE html><html><head><meta charset=utf-8><meta name=viewport content=\"width=device-width,initial-scale=1\">"
           "<title>" + escapeHtml(appName) + "</title><style>body{font:17px/1.5 system-ui,sans-serif;background:#0e1114;color:#eee;"
           "display:grid;place-items:center;min-height:90vh;margin:0;padding:24px;text-align:center}"
           "p{max-width:320px}</style></head><body><p>" + escapeHtml(text) + "</p></body></html>";
}

std::string manifest(const std::string& appName) {
    return "{\"name\":\"" + escapeJson(appName) + "\",\"short_name\":\"" + escapeJson(appName) +
           "\",\"display\":\"standalone\",\"background_color\":\"#0e1114\",\"theme_color\":\"#0e1114\",\"start_url\":\"./\"}";
}

bool isPrivate(uint32_t hostOrder) {
    const uint8_t a = uint8_t(hostOrder >> 24), b = uint8_t(hostOrder >> 16);
    return a == 10 || (a == 172 && b >= 16 && b <= 31) || (a == 192 && b == 168);
}

std::string ipText(uint32_t hostOrder) {
    char b[32];
    std::snprintf(b, sizeof b, "%u.%u.%u.%u", hostOrder >> 24, (hostOrder >> 16) & 255, (hostOrder >> 8) & 255,
                  hostOrder & 255);
    return b;
}

#ifdef _WIN32
void netInit() {
    static bool done = false;
    if (done) return;
    WSADATA wsa;
    WSAStartup(MAKEWORD(2, 2), &wsa);
    done = true;
}
#else
void netInit() {}
#endif

}  // namespace

bool RemoteServer::start(int port, const std::string& token, std::function<void()> wake, std::string& error) {
    stop();
    netInit();
    m_token = token;
    m_wake = std::move(wake);
    socket_t s = ::socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (s == kNoSocket) {
        error = "socket";
        return false;
    }
    int yes = 1;
#ifndef _WIN32
    setsockopt(s, SOL_SOCKET, SO_REUSEADDR, reinterpret_cast<const char*>(&yes), sizeof yes);
#else
    (void)yes;  // (Windows: SO_REUSEADDR would let another program take the port too)
#endif
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_ANY);
    bool bound = false;
    for (int p : {port, 0}) {
        addr.sin_port = htons(uint16_t(p));
        if (::bind(s, reinterpret_cast<sockaddr*>(&addr), sizeof addr) == 0) {
            bound = true;
            break;
        }
    }
    if (!bound || ::listen(s, 8) != 0) {
        closeSocket(s);
        error = "can't listen on the network";
        return false;
    }
    socklen_t len = sizeof addr;
    getsockname(s, reinterpret_cast<sockaddr*>(&addr), &len);
    m_port = ntohs(addr.sin_port);
    m_listen = intptr_t(s);
    m_quit = false;
    m_running = true;
    m_thread = std::thread([this] { serve(); });
    std::fprintf(stderr, "[remote] listening on port %d\n", m_port);
    return true;
}

void RemoteServer::stop() {
    if (!m_running) return;
    m_quit = true;
    if (m_thread.joinable()) m_thread.join();
    closeSocket(socket_t(m_listen));
    m_listen = -1;
    m_running = false;
    std::fprintf(stderr, "[remote] stopped\n");
}

void RemoteServer::setState(std::string json) {
    std::lock_guard<std::mutex> lock(m_mutex);
    m_state = std::move(json);
}

void RemoteServer::setTexts(const std::string& appName, const std::string& staleLink) {
    std::lock_guard<std::mutex> lock(m_mutex);
    m_appName = appName;
    m_staleLink = staleLink;
}

void RemoteServer::closing(int ms) {
    if (!m_running) return;
    const bool watching = phoneConnected();
    const uint64_t since = nowMs();
    setState("{\"closed\":true}");
    if (!watching) return;
    while (nowMs() - since < uint64_t(ms) && m_lastSeenMs < since)
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
}

std::vector<RemoteCommand> RemoteServer::takeCommands() {
    std::lock_guard<std::mutex> lock(m_mutex);
    std::vector<RemoteCommand> out;
    out.swap(m_commands);
    return out;
}

bool RemoteServer::phoneConnected() const {
    const uint64_t seen = m_lastSeenMs;
    return seen != 0 && nowMs() - seen < 5000;
}

void RemoteServer::serve() {
    const socket_t ls = socket_t(m_listen);
    while (!m_quit) {
        // (a short wait, so stop() is answered within a fraction of a second)
        fd_set set;
        FD_ZERO(&set);
        FD_SET(ls, &set);
        timeval tv{0, 200000};
        if (::select(int(ls) + 1, &set, nullptr, nullptr, &tv) <= 0) continue;
        const socket_t c = ::accept(ls, nullptr, nullptr);
        if (c == kNoSocket) continue;
        // one request at a time, each with a short deadline: the phone's requests are tiny,
        // and a connection that sends nothing must not hold the others up
#ifdef _WIN32
        DWORD ms = 3000;
        setsockopt(c, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&ms), sizeof ms);
#else
        timeval rt{3, 0};
        setsockopt(c, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&rt), sizeof rt);
#endif
        handle(intptr_t(c));
        closeSocket(c);
    }
}

void RemoteServer::handle(intptr_t client) {
    const socket_t c = socket_t(client);
    std::string req;
    char buf[4096];
    size_t headEnd = std::string::npos;
    while (headEnd == std::string::npos && req.size() < 16384) {
        const int n = int(::recv(c, buf, sizeof buf, 0));
        if (n <= 0) return;
        req.append(buf, size_t(n));
        headEnd = req.find("\r\n\r\n");
    }
    if (headEnd == std::string::npos) return;
    const size_t sp1 = req.find(' '), sp2 = req.find(' ', sp1 + 1);
    if (sp1 == std::string::npos || sp2 == std::string::npos) return;
    const std::string method = req.substr(0, sp1);
    std::string path = req.substr(sp1 + 1, sp2 - sp1 - 1);
    if (const size_t q = path.find('?'); q != std::string::npos) path.erase(q);

    // "/<token>", "/<token>/", "/<token>/state", "/<token>/cmd"
    const size_t slash = path.find('/', 1);
    const std::string secret = path.substr(1, slash == std::string::npos ? std::string::npos : slash - 1);
    const std::string rest = slash == std::string::npos ? std::string() : path.substr(slash);
    std::string appName, staleLink;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        appName = m_appName;
        staleLink = m_staleLink;
    }
    if (!sameSecret(secret, m_token)) {
        reply(c, 403, "Forbidden", "text/html; charset=utf-8", stalePage(appName, staleLink));
        return;
    }
    if (rest.empty()) {  // (the page's own addresses are relative to ".../")
        const std::string to = "Location: /" + m_token + "/\r\n";
        reply(c, 302, "Found", "text/plain", "", to.c_str());
        return;
    }
    if (method == "GET" && rest == "/") {
        reply(c, 200, "OK", "text/html; charset=utf-8", kRemotePage);
        return;
    }
    if (method == "GET" && rest == "/manifest.webmanifest") {
        reply(c, 200, "OK", "application/manifest+json", manifest(appName));
        return;
    }
    if (method == "GET" && rest == "/state") {
        m_lastSeenMs = nowMs();
        std::string state;
        {
            std::lock_guard<std::mutex> lock(m_mutex);
            state = m_state;
        }
        reply(c, 200, "OK", "application/json", state);
        return;
    }
    if (method == "POST" && rest == "/cmd") {
        size_t length = 0;
        {
            std::string head = req.substr(0, headEnd);
            for (char& ch : head) ch = char(std::tolower(static_cast<unsigned char>(ch)));
            const size_t at = head.find("\r\ncontent-length:");
            if (at != std::string::npos) length = size_t(std::strtoul(head.c_str() + at + 17, nullptr, 10));
        }
        if (length > 4096) {
            reply(c, 413, "Too Large", "text/plain", "");
            return;
        }
        std::string body = req.substr(headEnd + 4);
        while (body.size() < length) {
            const int n = int(::recv(c, buf, sizeof buf, 0));
            if (n <= 0) break;
            body.append(buf, size_t(n));
        }
        RemoteCommand cmd{formField(body, "c"), formField(body, "v")};
        if (cmd.name.empty()) {
            reply(c, 400, "Bad Request", "text/plain", "");
            return;
        }
        m_lastSeenMs = nowMs();
        {
            std::lock_guard<std::mutex> lock(m_mutex);
            if (m_commands.size() < 64) m_commands.push_back(std::move(cmd));
        }
        if (m_wake) m_wake();
        reply(c, 204, "No Content", "text/plain", "");
        return;
    }
    reply(c, 404, "Not Found", "text/plain", "");
}

std::string localNetworkAddress() {
    netInit();
    // The address the system would use to reach the internet: the one on the home network.
    // (A UDP "connection" sends nothing; it only picks the route.)
    socket_t s = ::socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (s != kNoSocket) {
        sockaddr_in to{};
        to.sin_family = AF_INET;
        to.sin_port = htons(53);
        inet_pton(AF_INET, "8.8.8.8", &to.sin_addr);
        sockaddr_in me{};
        socklen_t len = sizeof me;
        const bool ok = ::connect(s, reinterpret_cast<sockaddr*>(&to), sizeof to) == 0 &&
                        getsockname(s, reinterpret_cast<sockaddr*>(&me), &len) == 0;
        closeSocket(s);
        if (ok && isPrivate(ntohl(me.sin_addr.s_addr))) return ipText(ntohl(me.sin_addr.s_addr));
    }
    // no route out (a home network without internet): the first private address of an interface
#ifdef _WIN32
    char host[256] = {};
    if (gethostname(host, sizeof host) == 0) {
        addrinfo hints{}, *res = nullptr;
        hints.ai_family = AF_INET;
        if (getaddrinfo(host, nullptr, &hints, &res) == 0) {
            std::string found;
            for (addrinfo* a = res; a && found.empty(); a = a->ai_next) {
                const uint32_t ip = ntohl(reinterpret_cast<sockaddr_in*>(a->ai_addr)->sin_addr.s_addr);
                if (isPrivate(ip)) found = ipText(ip);
            }
            freeaddrinfo(res);
            if (!found.empty()) return found;
        }
    }
#else
    ifaddrs* list = nullptr;
    if (getifaddrs(&list) == 0) {
        std::string found;
        for (ifaddrs* i = list; i && found.empty(); i = i->ifa_next) {
            if (!i->ifa_addr || i->ifa_addr->sa_family != AF_INET || !(i->ifa_flags & IFF_UP) || (i->ifa_flags & IFF_LOOPBACK))
                continue;
            const uint32_t ip = ntohl(reinterpret_cast<sockaddr_in*>(i->ifa_addr)->sin_addr.s_addr);
            if (isPrivate(ip)) found = ipText(ip);
        }
        freeifaddrs(list);
        if (!found.empty()) return found;
    }
#endif
    return {};
}

std::string newRemoteToken() {
    std::random_device rd;  // (the system's random source: /dev/urandom, BCryptGenRandom)
    std::string t;
    static const char* const hex = "0123456789abcdef";
    for (int i = 0; i < 24; ++i) t += hex[rd() & 15];
    return t;
}
