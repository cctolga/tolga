#include "LinkClient.h"

#include "Paths.h"   // utf8Path

#include <nlohmann/json.hpp>

#include <algorithm>
#include <cctype>
#include <filesystem>
#include <stdexcept>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <map>

#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
using socket_t = SOCKET;
static void closeSocket(socket_t s) { closesocket(s); }
static const socket_t kNoSocket = INVALID_SOCKET;
#else
#include <arpa/inet.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <unistd.h>
using socket_t = int;
static void closeSocket(socket_t s) { close(s); }
static const socket_t kNoSocket = -1;
#endif
#ifdef __APPLE__
#include <dns_sd.h>
#endif

namespace {
// (Linux: a peer gone mid-send must not end the program with SIGPIPE; macOS/iOS: SO_NOSIGPIPE)
#ifdef MSG_NOSIGNAL
constexpr int kSendFlags = MSG_NOSIGNAL;
#else
constexpr int kSendFlags = 0;
#endif
uint64_t nowMs() {
    return uint64_t(std::chrono::duration_cast<std::chrono::milliseconds>(
                        std::chrono::steady_clock::now().time_since_epoch()).count());
}

std::string urlDecode(const std::string& v) {
    std::string out;
    for (size_t i = 0; i < v.size(); ++i) {
        if (v[i] == '%' && i + 2 < v.size() && std::isxdigit((unsigned char)v[i + 1]) && std::isxdigit((unsigned char)v[i + 2])) {
            out += char(std::strtol(v.substr(i + 1, 2).c_str(), nullptr, 16));
            i += 2;
        } else {
            out += v[i] == '+' ? ' ' : v[i];
        }
    }
    return out;
}

std::string urlEncode(const std::string& v) {
    std::string out;
    static const char* hex = "0123456789ABCDEF";
    for (unsigned char ch : v) {
        if (std::isalnum(ch) || ch == '-' || ch == '_' || ch == '.' || ch == '~') out += char(ch);
        else { out += '%'; out += hex[ch >> 4]; out += hex[ch & 15]; }
    }
    return out;
}

bool isIpv4(const std::string& s) {
    in_addr a{};
    return inet_pton(AF_INET, s.c_str(), &a) == 1;
}

bool isToken(const std::string& t) {
    if (t.size() < 16 || t.size() > 64) return false;
    for (char ch : t)
        if (!std::isxdigit(static_cast<unsigned char>(ch))) return false;
    return true;
}

#ifdef _WIN32
void netInit() {
    static bool done = false;
    if (done) return;
    WSADATA wsa;
    WSAStartup(MAKEWORD(2, 2), &wsa);
    done = true;
}
void setBlocking(socket_t s, bool on) {
    u_long nb = on ? 0 : 1;
    ioctlsocket(s, FIONBIO, &nb);
}
#else
void netInit() {}
void setBlocking(socket_t s, bool on) {
    const int f = fcntl(s, F_GETFL, 0);
    fcntl(s, F_SETFL, on ? (f & ~O_NONBLOCK) : (f | O_NONBLOCK));
}
#endif
}  // namespace

// why the last linkHttp of this thread failed ("" it didn't): for the logs
thread_local std::string t_httpError;
constexpr int kUsualPort = 7480;   // the remote server's (RemoteServer::start(7480, ...) here and on the phone)

bool linkHttp(const std::string& host, int port, const std::string& method, const std::string& path,
              const std::string& body, int timeoutMs, int& status, std::string& reply,
              const std::function<void(intptr_t)>& onSocket) {
    status = 0;
    reply.clear();
    t_httpError.clear();
    netInit();
    sockaddr_in to{};
    to.sin_family = AF_INET;
    to.sin_port = htons(uint16_t(port));
    if (inet_pton(AF_INET, host.c_str(), &to.sin_addr) != 1) {
        t_httpError = "not an address: " + host;
        return false;
    }
    const socket_t s = ::socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (s == kNoSocket) {
        t_httpError = "no socket: " + std::string(std::strerror(errno));
        return false;
    }
    // (the caller may cut it from another thread: told of it now, and before it is closed)
    if (onSocket) onSocket(intptr_t(s));
    auto closeSocket = [&onSocket](socket_t sock) {
        if (onSocket) onSocket(-1);
        ::closeSocket(sock);
    };
#ifdef SO_NOSIGPIPE
    int one = 1;
    setsockopt(s, SOL_SOCKET, SO_NOSIGPIPE, &one, sizeof one);
#endif
    // connect with a deadline (a computer gone from the network must not hold the app up)
    setBlocking(s, false);
    const int c = ::connect(s, reinterpret_cast<sockaddr*>(&to), sizeof to);
    if (c != 0) {
        fd_set w;
        FD_ZERO(&w);
        FD_SET(s, &w);
        timeval tv{timeoutMs / 1000, (timeoutMs % 1000) * 1000};
        int err = 0;
        socklen_t len = sizeof err;
        const int sel = ::select(int(s) + 1, nullptr, &w, nullptr, &tv);
        if (sel <= 0 || getsockopt(s, SOL_SOCKET, SO_ERROR, reinterpret_cast<char*>(&err), &len) != 0 || err != 0) {
            t_httpError = sel == 0 ? "no answer to connect in " + std::to_string(timeoutMs) + " ms"
                                   : "connect: " + std::string(std::strerror(err ? err : errno));
            closeSocket(s);
            return false;
        }
    }
    setBlocking(s, true);
#ifdef _WIN32
    DWORD ms = DWORD(timeoutMs);
    setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&ms), sizeof ms);
    setsockopt(s, SOL_SOCKET, SO_SNDTIMEO, reinterpret_cast<const char*>(&ms), sizeof ms);
#else
    timeval tv{timeoutMs / 1000, (timeoutMs % 1000) * 1000};
    setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
    setsockopt(s, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof tv);
#endif
    std::string req = method + " " + path + " HTTP/1.1\r\nHost: " + host + ":" + std::to_string(port) +
                      "\r\nUser-Agent: TolgaPlayer\r\nConnection: close\r\n";
    if (method == "POST")
        req += "Content-Type: application/x-www-form-urlencoded\r\nContent-Length: " + std::to_string(body.size()) + "\r\n";
    req += "\r\n" + body;
    size_t sent = 0;
    while (sent < req.size()) {
        const int n = int(::send(s, req.data() + sent, int(req.size() - sent), kSendFlags));
        if (n <= 0) {
            t_httpError = "send: " + std::string(std::strerror(errno));
            closeSocket(s);
            return false;
        }
        sent += size_t(n);
    }
    std::string all;
    char buf[8192];
    for (;;) {
        const int n = int(::recv(s, buf, sizeof buf, 0));
        if (n <= 0) break;
        all.append(buf, size_t(n));
        if (all.size() > 8 * 1024 * 1024) break;   // (the library of a big playlist is far less)
    }
    closeSocket(s);
    const size_t headEnd = all.find("\r\n\r\n");
    if (all.rfind("HTTP/1.", 0) != 0 || headEnd == std::string::npos) {
        t_httpError = all.empty() ? "connected, no reply" : "not an HTTP reply (" + std::to_string(all.size()) + " bytes)";
        return false;
    }
    status = std::atoi(all.c_str() + 9);
    reply = all.substr(headEnd + 4);
    return status > 0;
}

// ---------------------------------------------------------------- Bonjour (Apple)

#ifdef __APPLE__
struct LinkClient::Browser {
    LinkClient* owner = nullptr;
    DNSServiceRef conn = nullptr, browse = nullptr;
    std::thread thread;
    std::atomic<bool> quit{false};
    struct Lookup {                 // one computer being looked up: its port and ID, then its address
        Browser* browser = nullptr;
        std::string instance, name, id;
        int port = 0;
        uint32_t iface = 0;
        DNSServiceRef resolve = nullptr, addr = nullptr;
        bool done = false;
    };
    std::vector<std::unique_ptr<Lookup>> lookups;
    std::map<std::string, std::string> idOf;   // instance name -> ID

    static void addressCb(DNSServiceRef, DNSServiceFlags flags, uint32_t, DNSServiceErrorType err, const char*,
                          const sockaddr* address, uint32_t, void* ctx) {
        auto* l = static_cast<Lookup*>(ctx);
        if (err != kDNSServiceErr_NoError || !address || address->sa_family != AF_INET || l->done) return;
        char ip[INET_ADDRSTRLEN] = {};
        inet_ntop(AF_INET, &reinterpret_cast<const sockaddr_in*>(address)->sin_addr, ip, sizeof ip);
        l->done = true;
        (void)flags;
        if (!l->id.empty()) {
            l->browser->idOf[l->instance] = l->id;
            l->browser->owner->found(l->id, l->name, ip, l->port);
        }
    }
    static void resolveCb(DNSServiceRef, DNSServiceFlags, uint32_t iface, DNSServiceErrorType err, const char*,
                          const char* host, uint16_t portNet, uint16_t txtLen, const unsigned char* txt, void* ctx) {
        auto* l = static_cast<Lookup*>(ctx);
        if (err != kDNSServiceErr_NoError || l->addr) return;
        uint8_t len = 0;
        if (const void* v = TXTRecordGetValuePtr(txtLen, txt, "id", &len)) l->id.assign(static_cast<const char*>(v), len);
        l->port = ntohs(portNet);
        l->addr = l->browser->conn;
        if (DNSServiceGetAddrInfo(&l->addr, kDNSServiceFlagsShareConnection, iface, kDNSServiceProtocol_IPv4, host,
                                  addressCb, l) != kDNSServiceErr_NoError)
            l->addr = nullptr;
    }
    static void browseCb(DNSServiceRef, DNSServiceFlags flags, uint32_t iface, DNSServiceErrorType err, const char* name,
                         const char* type, const char* domain, void* ctx) {
        auto* b = static_cast<Browser*>(ctx);
        if (err != kDNSServiceErr_NoError) return;
        if (!(flags & kDNSServiceFlagsAdd)) {   // gone from the network
            const auto it = b->idOf.find(name);
            if (it != b->idOf.end()) b->owner->lost(it->second);
            return;
        }
        auto l = std::make_unique<Lookup>();
        l->browser = b;
        l->instance = l->name = name;
        l->iface = iface;
        l->resolve = b->conn;
        if (DNSServiceResolve(&l->resolve, kDNSServiceFlagsShareConnection, iface, name, type, domain, resolveCb,
                              l.get()) != kDNSServiceErr_NoError)
            return;
        b->lookups.push_back(std::move(l));
    }

    void start() {
        if (DNSServiceCreateConnection(&conn) != kDNSServiceErr_NoError) {
            conn = nullptr;
            std::fprintf(stderr, "[link] no Bonjour here\n");
            return;
        }
        browse = conn;
        if (DNSServiceBrowse(&browse, kDNSServiceFlagsShareConnection, 0, "_tolga._tcp", nullptr, browseCb, this) !=
            kDNSServiceErr_NoError) {
            std::fprintf(stderr, "[link] can't look for computers (Bonjour)\n");
            browse = nullptr;
        }
        thread = std::thread([this] {
            const int fd = DNSServiceRefSockFD(conn);
            while (!quit && fd >= 0) {
                fd_set set;
                FD_ZERO(&set);
                FD_SET(fd, &set);
                timeval tv{0, 250000};
                if (select(fd + 1, &set, nullptr, nullptr, &tv) > 0 && DNSServiceProcessResult(conn) != kDNSServiceErr_NoError)
                    break;
                // the lookups that are over: their references go (not inside their own callbacks)
                for (auto it = lookups.begin(); it != lookups.end();) {
                    if ((*it)->done) {
                        if ((*it)->addr) DNSServiceRefDeallocate((*it)->addr);
                        if ((*it)->resolve) DNSServiceRefDeallocate((*it)->resolve);
                        it = lookups.erase(it);
                    } else {
                        ++it;
                    }
                }
            }
        });
    }
    ~Browser() {
        quit = true;
        if (thread.joinable()) thread.join();
        for (auto& l : lookups) {
            if (l->addr) DNSServiceRefDeallocate(l->addr);
            if (l->resolve) DNSServiceRefDeallocate(l->resolve);
        }
        if (browse) DNSServiceRefDeallocate(browse);
        if (conn) DNSServiceRefDeallocate(conn);
    }
};
#else
struct LinkClient::Browser {   // (not yet: the address from the pairing link is used)
    LinkClient* owner = nullptr;
    void start() {}
};
#endif

// ---------------------------------------------------------------- the client

LinkClient::LinkClient(std::string configDir, std::function<void()> wake, const std::string& file) : m_wake(std::move(wake)) {
    if (!configDir.empty()) m_file = configDir + file;
    load();
    m_thread = std::thread([this] { worker(); });
    m_waitThread = std::thread([this] { waiter(); });
    m_sendThread = std::thread([this] { sender(); });
    m_browser = std::make_unique<Browser>();
    m_browser->owner = this;
    m_browser->start();
}

LinkClient::~LinkClient() {
    m_browser.reset();
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_quit = true;
    }
    m_cv.notify_all();
    m_waitCv.notify_all();
    m_sendCv.notify_all();
    cutWaiting();
    if (m_thread.joinable()) m_thread.join();
    if (m_waitThread.joinable()) m_waitThread.join();
    if (m_sendThread.joinable()) m_sendThread.join();
}

void LinkClient::load() {
    if (m_file.empty()) return;
    std::ifstream in(utf8Path(m_file));
    if (!in) return;
    try {
        const nlohmann::json j = nlohmann::json::parse(in);
        for (const auto& c : j.value("computers", nlohmann::json::array())) {
            LinkComputer k;
            k.id = c.value("id", "");
            k.name = c.value("name", "");
            k.os = c.value("os", "");
            k.version = c.value("version", "");
            k.token = c.value("token", "");
            k.host = c.value("host", "");
            k.port = c.value("port", 0);
            if (!k.id.empty() && isToken(k.token)) m_computers.push_back(k);
        }
        for (const auto& c : j.value("forgotten", nlohmann::json::array())) {
            LinkComputer k;
            k.id = c.value("id", "");
            k.name = c.value("name", "");
            k.token = c.value("token", "");
            k.host = c.value("host", "");
            k.port = c.value("port", 0);
            if (!k.id.empty() && isToken(k.token)) m_forgotten.push_back({k, c.value("self", "")});
        }
    } catch (...) {
    }
}

void LinkClient::save() const {
    if (m_file.empty()) return;
    nlohmann::json list = nlohmann::json::array();
    for (const LinkComputer& c : m_computers)
        list.push_back({{"id", c.id}, {"name", c.name}, {"os", c.os}, {"version", c.version}, {"token", c.token},
                        {"host", c.host}, {"port", c.port}});
    nlohmann::json gone = nlohmann::json::array();
    for (const auto& [c, self] : m_forgotten)
        gone.push_back({{"id", c.id}, {"name", c.name}, {"token", c.token}, {"host", c.host}, {"port", c.port}, {"self", self}});
    const std::string tmp = m_file + ".tmp";
    {
        std::ofstream out(utf8Path(tmp), std::ios::trunc);
        out << nlohmann::json{{"computers", list}, {"forgotten", gone}}.dump(1);
        if (!out) return;
    }
    std::error_code ec;
    std::filesystem::rename(utf8Path(tmp), utf8Path(m_file), ec);
}

void LinkClient::pair(const std::string& appUrl, bool automatic) {
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_pair = {};
        Job j{Job::Pair, appUrl, "", "", ""};
        j.automatic = automatic;
        m_jobs.push_back(j);
    }
    m_cv.notify_all();
}

void LinkClient::unpair(const std::string& id, const std::string& selfId) {
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        Job j{Job::Unpair, "", id, "", selfId};
        m_jobs.push_back(j);
    }
    m_cv.notify_all();
}

void LinkClient::clearForgotten() {
    std::lock_guard<std::mutex> lock(m_mutex);
    if (m_forgotten.empty()) return;
    std::fprintf(stderr, "[link] %zu unpaired one(s) not told: let go (added again on purpose)\n", m_forgotten.size());
    m_forgotten.clear();
    save();
}

bool LinkClient::tellUnpaired(const LinkComputer& c, const std::string& selfId) {
    if (c.host.empty() || c.port <= 0) return false;
    int status = 0;
    std::string reply;
    return linkHttp(c.host, c.port, "POST", "/" + c.token + "/cmd", "c=unpair&v=" + urlEncode(selfId), 2000, status, reply) &&
           status == 204;
}

LinkClient::PairResult LinkClient::pairingResult() const {
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_pair;
}

std::vector<LinkComputer> LinkClient::computers() const {
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_computers;
}

void LinkClient::forget(const std::string& id) {
    std::lock_guard<std::mutex> lock(m_mutex);
    m_computers.erase(std::remove_if(m_computers.begin(), m_computers.end(), [&](const LinkComputer& c) { return c.id == id; }),
                      m_computers.end());
    if (m_watch == id) m_watch.clear();
    m_recents.erase(id);
    save();
}

void LinkClient::watch(const std::string& id, bool slow) {
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        if (m_watch == id && m_watchSlow == slow) return;
        if (m_watch == id) {   // only how often (its page opened: read at once)
            if (!slow) m_watchChanged = true;
            m_watchSlow = slow;
        } else {
            m_watch = id;
            m_watchSlow = slow;
            m_watchChanged = true;
            m_fullLibraryAt = 0;
            m_state = {};
            m_library = {};
            m_waitWorks = false;
        }
    }
    // (waiting on the one before: cut first, then the waiter asks the new one; cut after, it
    // could cut the new one's first request)
    cutWaiting();
    m_cv.notify_all();
    m_waitCv.notify_all();
}

LinkState LinkClient::state() const {
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_state;
}

LinkLibrary LinkClient::library() const {
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_library;
}

void LinkClient::commandNow(const std::string& id, const std::string& name, const std::string& value) {
    std::string host, token;
    int port = 0;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        for (const LinkComputer& c : m_computers)
            if (c.id == id) {
                host = c.host;
                port = c.port;
                token = c.token;
            }
    }
    if (host.empty()) {
        std::fprintf(stderr, "[link] %s to %s: no address known for it\n", name.c_str(), id.substr(0, 8).c_str());
        return;
    }
    std::thread([host, port, token, name, value, label = id.substr(0, 8)] {
        const uint64_t t0 = nowMs();
        int status = 0;
        std::string reply;
        const bool ok = linkHttp(host, port, "POST", "/" + token + "/cmd", "c=" + urlEncode(name) + "&v=" + urlEncode(value),
                                 1500, status, reply) && status == 204;
        const std::string why = ok ? "" : " (" + (t_httpError.empty() ? "status " + std::to_string(status) : t_httpError) + ")";
        std::fprintf(stderr, "[link] %s to %s at %s:%d: %s in %llu ms%s\n", name.c_str(), label.c_str(), host.c_str(), port,
                     ok ? "delivered" : "not delivered", static_cast<unsigned long long>(nowMs() - t0), why.c_str());
    }).detach();
}

void LinkClient::keepAlive(const std::string& id) {
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        if (m_alive == id) return;
        m_alive = id;
        m_aliveMissed = 0;
    }
    m_cv.notify_all();
}

bool LinkClient::gone(const std::string& id) const {
    std::lock_guard<std::mutex> lock(m_mutex);
    return !id.empty() && m_alive == id && m_aliveMissed >= 2;
}

bool LinkClient::get(const std::string& id, const std::string& path, int timeoutMs, int& status, std::string& body) const {
    std::string host, token;
    int port = 0;
    if (!target(id, host, port, token)) return false;
    return linkHttp(host, port, "GET", "/" + token + "/" + path, "", timeoutMs, status, body);
}

void LinkClient::heard(const std::string& id, bool on) {
    setOnline(id, on, on ? "" : "Not on this network now.");
    if (on) checkSoon();   // (its license and lists, as a check does)
}

void LinkClient::checkSoon() {
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_checkSoon = true;
    }
    m_cv.notify_all();
}

void LinkClient::command(const std::string& id, const std::string& name, const std::string& value, double pos, double dur,
                         const std::string& style) {
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        Job j{Job::Command, "", id, name, value, style};
        j.pos = pos;
        j.dur = dur;
        // a volume, seek or subtitle delay to the same one not sent yet: this one in its place
        const bool latestOnly = name == "volume" || name == "seekto" || name == "subdelay";
        bool replaced = false;
        if (latestOnly)
            for (Job& q : m_commands)
                if (q.id == id && q.name == name) {
                    q = j;
                    replaced = true;
                }
        if (!replaced) m_commands.push_back(j);
    }
    m_sendCv.notify_all();
}

void LinkClient::browse(const std::string& id, const std::string& key) {
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_folder = {};
        m_folder.id = id;
        m_folder.key = key;
        Job j{Job::Browse, "", id, "", key};
        m_jobs.push_back(j);
    }
    m_cv.notify_all();
}

void LinkClient::askThumbnail(const std::string& id, double seconds) {
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        const bool queued = m_thumbWant >= 0.0;
        m_thumbId = id;
        m_thumbWant = seconds;
        if (!queued) m_jobs.push_back({Job::Thumb, "", id, "", ""});   // (one at a time: it takes the latest)
    }
    m_cv.notify_all();
}

bool LinkClient::thumbnail(std::string& jpeg, double& seconds, uint64_t& serial) const {
    std::lock_guard<std::mutex> lock(m_mutex);
    if (m_thumbJpeg.empty()) return false;
    jpeg = m_thumbJpeg;
    seconds = m_thumbAt;
    serial = m_thumbSerial;
    return true;
}

LinkFolder LinkClient::folder() const {
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_folder;
}

std::string LinkClient::address(const std::string& id) const {
    std::string host, token;
    int port = 0;
    if (!target(id, host, port, token)) return {};
    return "http://" + host + ":" + std::to_string(port) + "/" + token + "/";
}

std::string LinkClient::fileUrl(const std::string& id, const std::string& key, const std::string& name) const {
    std::string host, token;
    int port = 0;
    if (!target(id, host, port, token)) return {};
    return "http://" + host + ":" + std::to_string(port) + "/" + token + "/file/" + key + "/" + urlEncode(name);
}

bool LinkClient::parseFileUrl(const std::string& url, std::string& id, std::string& key) const {
    // http://<host>:<port>/<token>/file/<key>/<name>
    if (url.rfind("http://", 0) != 0) return false;
    const size_t slash = url.find('/', 7);
    if (slash == std::string::npos) return false;
    const size_t t2 = url.find('/', slash + 1);
    if (t2 == std::string::npos || url.compare(t2, 6, "/file/") != 0) return false;
    const std::string token = url.substr(slash + 1, t2 - slash - 1);
    const size_t k2 = url.find('/', t2 + 6);
    key = url.substr(t2 + 6, k2 == std::string::npos ? std::string::npos : k2 - t2 - 6);
    std::lock_guard<std::mutex> lock(m_mutex);
    for (const LinkComputer& c : m_computers)
        if (c.token == token) {
            id = c.id;
            return !key.empty();
        }
    return false;
}

void LinkClient::found(const std::string& id, const std::string& name, const std::string& host, int port) {
    bool known = false;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        for (LinkComputer& c : m_computers)
            if (c.id == id) {
                known = true;
                const bool moved = c.host != host || c.port != port;
                c.found = true;
                if (moved) {
                    std::fprintf(stderr, "[link] %s is at %s:%d now (was %s:%d)\n", c.name.c_str(), host.c_str(), port,
                                 c.host.c_str(), c.port);
                    c.host = host;
                    c.port = port;
                    save();
                }
            }
    }
    std::fprintf(stderr, "%s [link] Bonjour: \"%s\" at %s:%d%s\n", linkClock().c_str(), name.c_str(), host.c_str(), port, known ? "" : " (not paired)");
    if (known) {
        {
            std::lock_guard<std::mutex> lock(m_mutex);
            m_checkSoon = true;
        }
        m_cv.notify_all();   // (checked again at once)
    }
    if (m_wake) m_wake();
}

void LinkClient::lost(const std::string& id) {
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        for (LinkComputer& c : m_computers)
            if (c.id == id) c.found = false;
    }
    if (m_wake) m_wake();
}

bool LinkClient::target(const std::string& id, std::string& host, int& port, std::string& token) const {
    std::lock_guard<std::mutex> lock(m_mutex);
    for (const LinkComputer& c : m_computers)
        if (c.id == id && !c.host.empty() && c.port > 0) {
            host = c.host;
            port = c.port;
            token = c.token;
            return true;
        }
    return false;
}

void LinkClient::setOnline(const std::string& id, bool online, const std::string& problem) {
    bool changed = false;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        for (LinkComputer& c : m_computers)
            if (c.id == id && (c.online != online || c.problem != problem)) {
                if (!online) m_recents.erase(id);   // (its files can't be played now)
                c.online = online;
                c.problem = problem;
                changed = true;
            }
    }
    if (changed && m_wake) m_wake();
}

namespace {
LinkFile parseFile(const nlohmann::json& e) {
    LinkFile f;
    f.key = e.value("k", "");
    f.name = e.value("n", "");
    f.pos = e.value("pos", -1.0);
    f.dur = e.value("dur", -1.0);
    f.current = e.value("c", false);
    f.title = e.value("t", "");
    f.sub = e.value("a", "");
    f.when = e.value("w", int64_t(0));
    f.url = e.value("u", "");
    return f;
}
}  // namespace

namespace {
// A computer's state (GET state) read into `st`; false: not one
bool parseLinkState(const std::string& body, LinkState& st) {
    try {
        const nlohmann::json j = nlohmann::json::parse(body);
        st.ok = true;
        st.closed = j.value("closed", false);
        st.idle = j.value("idle", true);
        st.paused = j.value("paused", false);
        st.muted = j.value("muted", false);
        st.title = j.value("title", "");
        st.tv = j.value("tv", "");
        st.style = j.value("style", "");
        st.hasSubDelay = j.contains("subDelay") && j["subDelay"].is_number();
        st.subDelay = st.hasSubDelay ? j["subDelay"].get<double>() : 0.0;
        st.hasSubStyle = j.contains("subStyle") && j["subStyle"].is_array() && j["subStyle"].size() == 4;
        for (int i = 0; st.hasSubStyle && i < 4; ++i)
            st.subStyle[i] = j["subStyle"][size_t(i)].is_number_integer() ? j["subStyle"][size_t(i)].get<int>() : st.subStyle[i];
        st.hasSubFind = j.contains("subFind") && j["subFind"].is_object();
        st.subFindText = st.hasSubFind ? j["subFind"].value("t", "") : "";
        st.subFindBusy = st.hasSubFind && j["subFind"].value("busy", false);
        st.subResults.clear();
        if (st.hasSubFind && j["subFind"].contains("r") && j["subFind"]["r"].is_array())
            for (const auto& r : j["subFind"]["r"]) {
                LinkState::SubResult x;
                x.id = r.value("id", int64_t(0));
                x.lang = r.value("lang", "");
                x.name = r.value("name", "");
                x.downloads = r.value("dl", int64_t(0));
                x.match = r.value("match", false);
                x.done = r.value("done", false);
                if (x.id) st.subResults.push_back(x);
            }
        if (j.contains("nextUp") && j["nextUp"].is_object()) {
            st.nextUp = j["nextUp"].value("t", "");
            st.nextUpSecs = j["nextUp"].value("s", -1);
        }
        if (j.contains("speed") && j["speed"].is_object()) {
            st.speed = j["speed"].value("v", 1.0);
            st.speedText = j["speed"].value("t", "");
        }
        if (j.contains("sleep") && j["sleep"].is_object()) {
            st.sleep = j["sleep"].value("c", -1);
            st.sleepText = j["sleep"].value("t", "");
            for (const auto& o : j["sleep"].value("opts", nlohmann::json::array()))
                if (o.is_string()) st.sleepChoices.push_back(o.get<std::string>());
            for (const auto& m : j["sleep"].value("m", nlohmann::json::array()))
                if (m.is_number_integer()) st.sleepMinutes.push_back(m.get<int>());
            st.sleepLeft = j["sleep"].value("left", 0);
            if (st.sleepMinutes.size() != st.sleepChoices.size()) st.sleepMinutes.clear();
        }
        st.pos = j.value("pos", 0.0);
        st.dur = j.value("dur", 0.0);
        st.volume = j.value("vol", 100);
        for (const char* kind : {"audio", "subs"})
            for (const auto& t : j.value(kind, nlohmann::json::array()))
                (std::string(kind) == "audio" ? st.audio : st.subs)
                    .push_back({t.value("id", int64_t(0)), t.value("t", ""), t.value("s", false)});
        st.atMs = nowMs();
    } catch (...) {
        st.ok = false;
    }
    return st.ok;
}
}  // namespace

// The computer's state and library, read now (the one whose page is open)
void LinkClient::refresh(const std::string& id) {
    std::string host, token;
    int port = 0;
    if (!target(id, host, port, token)) return;
    int status = 0;
    std::string body;
    LinkState st;
    if (linkHttp(host, port, "GET", "/" + token + "/state", "", 2000, status, body) && status == 200) {
        parseLinkState(body, st);
    }
    LinkLibrary lib;
    // the whole library (a phone's Photos and Music: thousands of entries) when the page opens and
    // every 30 s; else without them (kept from before)
    bool full;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        full = m_fullLibraryAt == 0 || nowMs() - m_fullLibraryAt > 30000;
    }
    if (st.ok && !st.closed &&
        linkHttp(host, port, "GET", "/" + token + (full ? "/library" : "/library/lite"), "", 3000, status, body) && status == 200) {
        try {
            const nlohmann::json j = nlohmann::json::parse(body);
            lib.ok = true;
            for (const auto& e : j.value("recent", nlohmann::json::array())) lib.recent.push_back(parseFile(e));
            for (const auto& e : j.value("playlist", nlohmann::json::array())) lib.playlist.push_back(parseFile(e));
            for (const auto& e : j.value("photos", nlohmann::json::array())) lib.photos.push_back(parseFile(e));
            for (const auto& e : j.value("music", nlohmann::json::array())) lib.music.push_back(parseFile(e));
            if (j.contains("now") && j["now"].is_object()) {
                lib.hasNow = true;
                lib.now = parseFile(j["now"]);
                lib.nowTitle = j["now"].value("title", "");
                lib.nowTv = j["now"].value("tv", "");
                lib.nowPaused = j["now"].value("paused", false);
            }
        } catch (...) {
            lib.ok = false;
        }
    }
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        if (m_watch == id) {
            m_state = st;
            if (lib.ok && !full) {   // (the lists read before stay)
                lib.photos = std::move(m_library.photos);
                lib.music = std::move(m_library.music);
            }
            if (lib.ok && full) m_fullLibraryAt = nowMs();
            if (lib.ok || !st.ok) m_library = lib;
        }
    }
    setOnline(id, st.ok && !st.closed,
              status == 403 ? "This computer's remote link changed. Open its remote page on this phone again."
              : st.closed   ? "Tolga Player isn't open on this computer."
              : st.ok       ? ""
                            : "Not on this network now.");
    if (m_wake) m_wake();
}

// Whether each computer answers (every 15 s, and when Bonjour sees one come)
void LinkClient::checkAll() {
    // the ones taken off but not told: told now if they answer
    std::vector<std::pair<LinkComputer, std::string>> gone;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        gone = m_forgotten;
    }
    for (const auto& [c, self] : gone)
        if (tellUnpaired(c, self)) {
            std::fprintf(stderr, "[link] \"%s\" told now that it was taken off\n", c.name.c_str());
            std::lock_guard<std::mutex> lock(m_mutex);
            m_forgotten.erase(std::remove_if(m_forgotten.begin(), m_forgotten.end(), [&](const auto& f) { return f.first.id == c.id; }),
                              m_forgotten.end());
            save();
        }
    std::vector<LinkComputer> list = computers();
    if (!m_listed) {   // (the paired ones, once: where they were last)
        m_listed = true;
        std::fprintf(stderr, "[link] %zu paired:\n", list.size());
        for (const LinkComputer& c : list)
            std::fprintf(stderr, "[link]   \"%s\" %s at %s:%d\n", c.name.c_str(), c.id.substr(0, 8).c_str(),
                         c.host.empty() ? "(no address)" : c.host.c_str(), c.port);
    }
    for (const LinkComputer& c : list) {
        if (c.host.empty()) {
            std::fprintf(stderr, "[link] check \"%s\": no address known (Bonjour hasn't seen it)\n", c.name.c_str());
            continue;
        }
        int status = 0;
        std::string body;
        const uint64_t t0 = nowMs();
        bool ok = linkHttp(c.host, c.port, "GET", "/" + c.token + "/info", "", 1500, status, body) && status == 200;
        // Refused where it was: Tolga Player there may have opened again on its usual port (it
        // takes another only while that one is busy). Tried there too, so it is found even when
        // Bonjour can't say where it went.
        if (!ok && c.port != kUsualPort && t_httpError.find("refused") != std::string::npos) {
            int s2 = 0;
            std::string b2;
            if (linkHttp(c.host, kUsualPort, "GET", "/" + c.token + "/info", "", 1500, s2, b2) && s2 == 200) {
                std::fprintf(stderr, "[link] \"%s\" moved to %s:%d (was port %d)\n", c.name.c_str(), c.host.c_str(), kUsualPort, c.port);
                {
                    std::lock_guard<std::mutex> lock(m_mutex);
                    for (LinkComputer& k : m_computers)
                        if (k.id == c.id) k.port = kUsualPort;
                    save();
                }
                ok = true;
                status = s2;
            }
        }
        if (!ok || !c.online) {   // (each miss, and its coming back)
            const std::string why = ok ? "" : " (" + (t_httpError.empty() ? "status " + std::to_string(status) : t_httpError) + ")";
            std::fprintf(stderr, "%s [link] check \"%s\" at %s:%d: %s in %llu ms%s\n", linkClock().c_str(), c.name.c_str(), c.host.c_str(), c.port,
                         ok ? "answers" : "no", static_cast<unsigned long long>(nowMs() - t0), why.c_str());
        }
        if (ok) askLicense(c);
        setOnline(c.id, ok,
                  ok              ? ""
                  : status == 403 ? "This computer's remote link changed. Open its remote page on this phone again."
                  : c.found       ? "Turn on Phone Remote in Tolga Player on this computer: Settings > General."
                                  : "Not on this network now.");
        std::lock_guard<std::mutex> lock(m_mutex);
        if (m_quit) return;
    }
}

void LinkClient::wantLicense(bool want) {
    std::lock_guard<std::mutex> lock(m_mutex);
    m_wantLicense = want;
}

bool LinkClient::takeLicense(std::string& key, std::string& from) {
    std::lock_guard<std::mutex> lock(m_mutex);
    if (m_licenseKey.empty()) return false;
    key = m_licenseKey;
    from = m_licenseFrom;
    m_licenseKey.clear();
    m_licenseFrom.clear();
    return true;
}

// (on the checking thread, for a computer that answers) its license key, while one is wanted:
// each computer at most every 10 minutes
void LinkClient::askLicense(const LinkComputer& c) {
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        if (!m_wantLicense || !m_licenseKey.empty()) return;
        const uint64_t now = nowMs(), last = m_licenseAsked.count(c.id) ? m_licenseAsked[c.id] : 0;
        if (last && now - last < 10 * 60 * 1000) return;
        m_licenseAsked[c.id] = now;
    }
    int status = 0;
    std::string body;
    if (!linkHttp(c.host, c.port, "GET", "/" + c.token + "/license", "", 1500, status, body)) {
        std::fprintf(stderr, "[license] \"%s\" asked for its license: no answer (%s)\n", c.name.c_str(), t_httpError.c_str());
        return;
    }
    if (status != 200) {   // (404: it has none; an older version: no such address)
        std::fprintf(stderr, "[license] \"%s\" has no license to give (status %d)\n", c.name.c_str(), status);
        return;
    }
    std::string key;
    try {
        key = nlohmann::json::parse(body).value("key", "");
    } catch (...) {
    }
    std::fprintf(stderr, "[license] \"%s\" gave %s\n", c.name.c_str(), key.empty() ? "an empty answer" : "its license key");
    if (key.empty()) return;
    std::lock_guard<std::mutex> lock(m_mutex);
    m_licenseKey = key;
    m_licenseFrom = c.name;
}

void LinkClient::readRecents() {
    std::map<std::string, std::vector<LinkFile>> all;
    for (const LinkComputer& c : computers()) {
        if (!c.online || c.host.empty()) continue;
        int status = 0;
        std::string body;
        if (!linkHttp(c.host, c.port, "GET", "/" + c.token + "/recent", "", 1500, status, body) || status != 200) continue;
        try {
            const nlohmann::json j = nlohmann::json::parse(body);
            std::vector<LinkFile> list;
            for (const auto& e : j.value("recent", nlohmann::json::array())) list.push_back(parseFile(e));
            all[c.id] = std::move(list);
        } catch (...) {
        }
        std::lock_guard<std::mutex> lock(m_mutex);
        if (m_quit) return;
    }
    bool changed;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        auto same = [](const std::vector<LinkFile>& a, const std::vector<LinkFile>& b) {
            if (a.size() != b.size()) return false;
            for (size_t i = 0; i < a.size(); ++i)
                if (a[i].key != b[i].key || a[i].when != b[i].when || a[i].pos != b[i].pos || a[i].dur != b[i].dur) return false;
            return true;
        };
        changed = all.size() != m_recents.size();
        for (const auto& [id, list] : all) {
            auto it = m_recents.find(id);
            if (it == m_recents.end() || !same(it->second, list)) changed = true;
        }
        if (changed) {
            size_t n = 0;
            for (const auto& [id, list] : all) n += list.size();
            std::fprintf(stderr, "[link] recent files of %zu paired device(s): %zu\n", all.size(), n);
        }
        m_recents = std::move(all);
    }
    if (changed && m_wake) m_wake();
}

std::map<std::string, std::vector<LinkFile>> LinkClient::recents() const {
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_recents;
}

void LinkClient::readRecentsSoon() {
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_recentsSoon = true;
    }
    m_cv.notify_all();
}

namespace {
void shutSocket(intptr_t s) {
#ifdef _WIN32
    ::shutdown(socket_t(s), SD_BOTH);
#else
    ::shutdown(socket_t(s), SHUT_RDWR);
#endif
}
}  // namespace

void LinkClient::cutWaiting() {
    std::lock_guard<std::mutex> lock(m_waitSockMutex);
    if (m_waitSock >= 0) shutSocket(m_waitSock);
}

void LinkClient::waiter() {
    uint64_t has = 0, libHas = 0;
    std::string from, lastKey;
    for (;;) {
        std::string id;
        {
            std::unique_lock<std::mutex> lock(m_mutex);
            m_waitCv.wait(lock, [&] { return m_quit || (!m_watch.empty() && !m_noWaiting.count(m_watch)); });
            if (m_quit) return;
            id = m_watch;
        }
        if (id != from) {
            from = id;
            has = libHas = 0;
            lastKey.clear();
        }
        std::string host, token;
        int port = 0;
        if (!target(id, host, port, token)) {
            std::unique_lock<std::mutex> lock(m_mutex);
            m_waitCv.wait_for(lock, std::chrono::seconds(1), [&] { return m_quit || m_watch != id; });
            continue;
        }
        const uint64_t t0 = nowMs();
        int status = 0;
        std::string body;
        const bool ok = linkHttp(host, port, "GET", "/" + token + "/state?w=" + std::to_string(has), "", 15000, status, body,
                                 [this, &id](intptr_t sock) {
                                     {
                                         std::lock_guard<std::mutex> lock(m_waitSockMutex);
                                         m_waitSock = sock;
                                     }
                                     bool stale = false;   // (quitting, or another one watched, since)
                                     if (sock >= 0) {
                                         std::lock_guard<std::mutex> lock(m_mutex);
                                         stale = m_quit || m_watch != id;
                                     }
                                     if (stale) shutSocket(sock);
                                 });
        const uint64_t took = nowMs() - t0;
        uint64_t ver = 0, libVer = 0, age = 0, waited = 0;
        LinkState st;
        if (ok && status == 200 && parseLinkState(body, st)) {
            try {
                const nlohmann::json j = nlohmann::json::parse(body);
                ver = j.value("sv", uint64_t(0));
                libVer = j.value("lv", uint64_t(0));
                age = j.value("age", uint64_t(0));
                waited = j.value("wt", uint64_t(0));
            } catch (...) {
            }
        }
        if (!ok || status != 200 || !st.ok) {   // (the worker says whether it is there)
            std::unique_lock<std::mutex> lock(m_mutex);
            if (m_waitingOn == id) m_waitWorks = false;
            m_waitCv.wait_for(lock, std::chrono::seconds(1), [&] { return m_quit || m_watch != id; });
            continue;
        }
        if (ver == 0) {   // an older Tolga Player there: the worker reads it every 850 ms, as before
            std::fprintf(stderr, "[link] %s answers the state at once (an older Tolga Player): read every 850 ms\n",
                         id.substr(0, 8).c_str());
            std::lock_guard<std::mutex> lock(m_mutex);
            m_noWaiting.insert(id);
            m_waitWorks = false;
            continue;
        }
        bool libraryChanged = false;
        {
            std::lock_guard<std::mutex> lock(m_mutex);
            if (m_watch != id) continue;
            st.atMs = nowMs();
            m_state = st;
            m_waitingOn = id;
            m_waitWorks = true;
            if (libHas != 0 && libVer != libHas) libraryChanged = m_libraryChanged = true;
        }
        // what changed, how long after it changed there (the time going on and the lists aside)
        std::string key = body;
        for (const char* field : {"\"age\":", "\"wt\":", "\"pos\":", "\"sv\":", "\"lv\":"}) {
            const size_t at = key.find(field);
            if (at == std::string::npos) continue;
            size_t end = at + std::strlen(field);
            while (end < key.size() && key[end] != ',' && key[end] != '}') ++end;
            if (end < key.size() && key[end] == ',') ++end;
            key.erase(at, end - at);
        }
        // (the way there and back: what the request took less what it waited there)
        const uint64_t net = took > waited ? took - waited : 0;
        if (has != 0 && key != lastKey)
            std::fprintf(stderr, "[link] %s's state changed: here about %llu ms after it changed there (network %llu ms there and back)\n",
                         id.substr(0, 8).c_str(), (unsigned long long)(age + net / 2), (unsigned long long)net);
        lastKey = std::move(key);
        has = ver;
        libHas = libVer;
        if (libraryChanged) m_cv.notify_all();
        if (m_wake) m_wake();
    }
}

void LinkClient::sender() {
    for (;;) {
        Job job;
        size_t behind = 0;
        {
            std::unique_lock<std::mutex> lock(m_mutex);
            m_sendCv.wait(lock, [&] { return m_quit || !m_commands.empty(); });
            if (m_quit) return;
            job = m_commands.front();
            m_commands.pop_front();
            behind = m_commands.size();
        }
        std::string host, token;
        int port = 0;
        if (!target(job.id, host, port, token)) continue;
        std::string body = "c=" + urlEncode(job.name) + "&v=" + urlEncode(job.value);
        char num[64];
        if (job.pos >= 0) { std::snprintf(num, sizeof num, "%.3f", job.pos); body += "&p=" + std::string(num); }
        if (job.dur > 0) { std::snprintf(num, sizeof num, "%.3f", job.dur); body += "&d=" + std::string(num); }
        if (!job.style.empty()) body += "&o=" + urlEncode(job.style);
        const uint64_t t0 = nowMs();
        int status = 0;
        std::string reply;
        const bool ok = linkHttp(host, port, "POST", "/" + token + "/cmd", body, 3000, status, reply) && status == 204;
        std::fprintf(stderr, "[link] %s %s: %s in %llu ms%s\n", job.name.c_str(), job.value.c_str(),
                     ok ? "delivered" : "not delivered", (unsigned long long)(nowMs() - t0),
                     behind ? (" (" + std::to_string(behind) + " more waiting)").c_str() : "");
    }
}

void LinkClient::worker() {
    uint64_t lastRefresh = 0, lastCheck = 0, lastRecents = 0, watchEvery = 850, lastAlive = 0;
    std::string alive;
    for (;;) {
        Job job;
        bool haveJob = false;
        std::string watching;
        {
            std::unique_lock<std::mutex> lock(m_mutex);
            m_cv.wait_for(lock, std::chrono::milliseconds(!m_alive.empty() ? 500 : m_watch.empty() || m_watchSlow ? 3000 : 900),
                          [&] { return m_quit || !m_jobs.empty() || m_checkSoon || m_watchChanged || m_recentsSoon || m_libraryChanged; });
            if (m_quit) return;
            if (m_watchChanged) {
                m_watchChanged = false;
                lastRefresh = 0;
            }
            if (m_checkSoon) {
                m_checkSoon = false;
                lastCheck = 0;
            }
            if (m_recentsSoon) {
                m_recentsSoon = false;
                lastRecents = 0;
            }
            if (!m_jobs.empty()) {
                job = m_jobs.front();
                m_jobs.pop_front();
                haveJob = true;
            }
            watching = m_watch;
            // (the waiter has its state as it changes: read here for its lists and whether it
            // answers, less often; at once when its lists changed)
            const bool waits = m_waitWorks && m_waitingOn == m_watch;
            watchEvery = m_watchSlow ? 5000 : waits ? 3000 : 850;
            if (m_libraryChanged) {
                m_libraryChanged = false;
                if (lastRefresh + 400 < nowMs()) lastRefresh = 0;
                if (lastRecents + 1500 < nowMs()) lastRecents = 0;
            }
            alive = m_alive;
        }
        if (haveJob && job.kind == Job::Pair) {
            // "tolgaplayer://link?u=http%3A%2F%2F192.168.1.20%3A7480%2F<secret>%2F"
            PairResult r;
            r.done = true;
            // or the remote's own address, as the computer's QR code has it (scanned in the app)
            std::string u;
            if (job.url.rfind("http://", 0) == 0) {
                u = job.url;
            } else {
                if (const size_t q = job.url.find("u="); q != std::string::npos) u = urlDecode(job.url.substr(q + 2));
                if (const size_t amp = u.find('&'); amp != std::string::npos) u.erase(amp);
            }
            std::string host, token;
            int port = 0;
            if (u.rfind("http://", 0) == 0) {
                const size_t slash = u.find('/', 7), colon = u.find(':', 7);
                if (slash != std::string::npos && colon != std::string::npos && colon < slash) {
                    host = u.substr(7, colon - 7);
                    port = std::atoi(u.substr(colon + 1, slash - colon - 1).c_str());
                    token = u.substr(slash + 1);
                    if (!token.empty() && token.back() == '/') token.pop_back();
                }
            }
            int status = 0;
            std::string body;
            if (!isIpv4(host) || port <= 0 || !isToken(token)) {
                r.text = "This link isn't one of Tolga Player's.";
            } else if (!linkHttp(host, port, "GET", "/" + token + "/info", "", 4000, status, body) || status != 200) {
                r.text = status == 403 ? "This link is old: the computer made a new one. Scan its code again."
                                       : "Can't reach the computer. Is this phone on the same network?";
            } else {
                try {
                    const nlohmann::json j = nlohmann::json::parse(body);
                    LinkComputer k;
                    k.id = j.value("id", "");
                    k.name = j.value("name", "Computer");
                    k.os = j.value("os", "");
                    k.version = j.value("version", "");
                    k.token = token;
                    k.host = host;
                    k.port = port;
                    k.online = true;
                    if (k.id.empty()) throw std::runtime_error("no id");
                    std::lock_guard<std::mutex> lock(m_mutex);
                    const auto gone = std::find_if(m_forgotten.begin(), m_forgotten.end(),
                                                   [&](const auto& f) { return f.first.id == k.id; });
                    if (gone != m_forgotten.end()) {
                        if (job.automatic) {   // (taken off here, not told yet: not taken back by its announcing)
                            std::fprintf(stderr, "[link] \"%s\" announced itself, but it was taken off here: not paired\n", k.name.c_str());
                            gone->first.host = host;   // (where to tell it)
                            gone->first.port = port;
                            m_checkSoon = true;
                            throw std::logic_error("unpaired");
                        }
                        m_forgotten.erase(gone);   // (paired again on purpose)
                    }
                    bool replaced = false;
                    for (LinkComputer& c : m_computers)
                        if (c.id == k.id) {
                            k.found = c.found;
                            c = k;
                            replaced = true;
                        }
                    if (!replaced) m_computers.push_back(k);
                    save();
                    r.ok = true;
                    r.text = k.name;
                    r.id = k.id;
                    std::fprintf(stderr, "[link] paired with \"%s\" (%s %s) at %s:%d\n", k.name.c_str(), k.os.c_str(),
                                 k.version.c_str(), host.c_str(), port);
                } catch (const std::logic_error&) {
                    r.text = "This one was taken off here.";
                } catch (...) {
                    r.text = "This computer's Tolga Player is too old to play here. Update it first.";
                }
            }
            if (!r.ok) std::fprintf(stderr, "[link] pairing failed: %s\n", r.text.c_str());
            {
                std::lock_guard<std::mutex> lock(m_mutex);
                m_pair = r;
            }
            if (m_wake) m_wake();
            continue;
        }
        if (haveJob && job.kind == Job::Thumb) {
            std::string id;
            double at;
            {
                std::lock_guard<std::mutex> lock(m_mutex);
                id = m_thumbId;
                at = m_thumbWant;
                m_thumbWant = -1.0;
            }
            std::string host, token, body;
            int port = 0, status = 0;
            char t[32];
            std::snprintf(t, sizeof t, "%.1f", at);
            if (at >= 0.0 && target(id, host, port, token) &&
                linkHttp(host, port, "GET", "/" + token + "/thumb/" + t, "", 2000, status, body) && status == 200 && !body.empty()) {
                {
                    std::lock_guard<std::mutex> lock(m_mutex);
                    m_thumbJpeg = body;
                    m_thumbAt = at;
                    ++m_thumbSerial;
                }
                if (m_wake) m_wake();
            }
            continue;
        }
        if (haveJob && job.kind == Job::Browse) {
            LinkFolder f;
            f.id = job.id;
            f.key = job.value;
            f.done = true;
            std::string host, token, body;
            int port = 0, status = 0;
            if (target(job.id, host, port, token) &&
                linkHttp(host, port, "GET", "/" + token + "/browse" + (job.value.empty() ? "" : "/" + job.value), "", 6000,
                         status, body) && status == 200) {
                try {
                    const nlohmann::json j = nlohmann::json::parse(body);
                    f.name = j.value("name", "");
                    for (const auto& e : j.value("entries", nlohmann::json::array()))
                        f.entries.push_back({e.value("k", ""), e.value("n", ""), e.value("d", false), e.value("m", 0)});
                    f.ok = true;
                } catch (...) {
                }
            }
            std::fprintf(stderr, "[link] folder %s: %s (%zu)\n", job.value.empty() ? "(shared)" : job.value.c_str(),
                         f.ok ? "listed" : status == 404 ? "not shared" : "not reached", f.entries.size());
            {
                std::lock_guard<std::mutex> lock(m_mutex);
                if (m_folder.id == f.id && m_folder.key == f.key) m_folder = f;   // (not one asked for after it)
            }
            if (m_wake) m_wake();
            continue;
        }
        if (haveJob && job.kind == Job::Unpair) {
            LinkComputer c;
            {
                std::lock_guard<std::mutex> lock(m_mutex);
                for (const LinkComputer& k : m_computers)
                    if (k.id == job.id) c = k;
            }
            if (c.id.empty()) continue;
            const bool told = tellUnpaired(c, job.value);
            std::fprintf(stderr, "[link] \"%s\" taken off; told: %s\n", c.name.c_str(), told ? "yes" : "no, it is told when it answers");
            {
                std::lock_guard<std::mutex> lock(m_mutex);
                m_computers.erase(std::remove_if(m_computers.begin(), m_computers.end(), [&](const LinkComputer& k) { return k.id == c.id; }),
                                  m_computers.end());
                if (m_watch == c.id) m_watch.clear();
                m_recents.erase(c.id);
                if (!told) m_forgotten.push_back({c, job.value});
                save();
            }
            if (m_wake) m_wake();
            continue;
        }
        if (haveJob && job.kind == Job::Command) {
            std::string host, token;
            int port = 0;
            if (target(job.id, host, port, token)) {
                std::string body = "c=" + urlEncode(job.name) + "&v=" + urlEncode(job.value);
                char num[64];
                if (job.pos >= 0) { std::snprintf(num, sizeof num, "%.3f", job.pos); body += "&p=" + std::string(num); }
                if (job.dur > 0) { std::snprintf(num, sizeof num, "%.3f", job.dur); body += "&d=" + std::string(num); }
                if (!job.style.empty()) body += "&o=" + urlEncode(job.style);
                int status = 0;
                std::string reply;
                const bool ok = linkHttp(host, port, "POST", "/" + token + "/cmd", body, 3000, status, reply) && status == 204;
                std::fprintf(stderr, "[link] %s %s%s\n", job.name.c_str(), job.value.c_str(), ok ? "" : " (not delivered)");
                if (job.id == watching) lastRefresh = 0;   // (its effect shows at once)
            }
            continue;
        }
        const uint64_t now = nowMs();
        // the one whose file plays here: does it still answer?
        if (!alive.empty() && now - lastAlive >= 1500) {
            lastAlive = now;
            std::string host, token, body;
            int port = 0, status = 0;
            bool known = false;
            {
                std::lock_guard<std::mutex> lock(m_mutex);
                for (const LinkComputer& c : m_computers)
                    if (c.id == alive) {
                        known = true;
                        host = c.host;
                        port = c.port;
                        token = c.token;
                    }
            }
            if (known && !host.empty()) {
                const bool ok = linkHttp(host, port, "GET", "/" + token + "/info", "", 1200, status, body) && status == 200;
                int missed;
                {
                    std::lock_guard<std::mutex> lock(m_mutex);
                    missed = m_aliveMissed = ok ? 0 : (m_alive == alive ? m_aliveMissed + 1 : 0);
                }
                if (!ok) std::fprintf(stderr, "[link] %s didn't answer (%d in a row, status %d)\n", alive.substr(0, 8).c_str(), missed, status);
                if (ok) setOnline(alive, true, "");
                else if (missed >= 2) setOnline(alive, false, "Not on this network now.");
            }
        }
        if (!watching.empty() && now - lastRefresh >= watchEvery) {
            lastRefresh = now;
            refresh(watching);
        }
        if (now - lastCheck >= 15000) {
            lastCheck = now;
            checkAll();
            lastRecents = 0;   // (one may have come on)
        }
        if (now - lastRecents >= 5000) {
            lastRecents = now;
            readRecents();
        }
    }
}
