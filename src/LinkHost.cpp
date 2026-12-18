#include "LinkHost.h"

#include "Paths.h"         // utf8Path
#include "RemoteServer.h"  // localNetworkAddress

#include <atomic>
#include <cctype>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <mutex>
#include <random>
#include <thread>
#include <vector>

#ifdef __APPLE__
#include <SystemConfiguration/SystemConfiguration.h>
#include <arpa/inet.h>
#include <dns_sd.h>
#include <sys/select.h>
#include <unistd.h>
#else
#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#else
#include <arpa/inet.h>
#include <ifaddrs.h>
#include <net/if.h>
#include <sys/select.h>
#include <unistd.h>
#endif
#include "mdns.h"
#endif

namespace tolgalink {

std::string computerId(const std::string& configDir) {
    const std::string file = configDir.empty() ? std::string() : configDir + "link-id.txt";
    if (!file.empty()) {
        std::ifstream in(utf8Path(file));
        std::string id;
        if (in >> id && id.size() == 32) return id;
    }
    std::random_device rd;
    std::string id;
    static const char* const hex = "0123456789abcdef";
    for (int i = 0; i < 32; ++i) id += hex[rd() & 15];
    if (!file.empty()) {
        std::ofstream out(utf8Path(file), std::ios::trunc);
        out << id << '\n';
    }
    return id;
}

std::string computerName() {
#ifdef __APPLE__
    // System Settings > General > Sharing: "Tolga's MacBook Pro"
    if (CFStringRef name = SCDynamicStoreCopyComputerName(nullptr, nullptr)) {
        char buf[256] = {};
        const bool ok = CFStringGetCString(name, buf, sizeof buf, kCFStringEncodingUTF8);
        CFRelease(name);
        if (ok && buf[0]) return buf;
    }
#elif defined(_WIN32)
    wchar_t w[256] = {};
    DWORD n = 256;
    if (GetComputerNameExW(ComputerNamePhysicalDnsHostname, w, &n) && n > 0) {
        const int len = WideCharToMultiByte(CP_UTF8, 0, w, int(n), nullptr, 0, nullptr, nullptr);
        std::string s(size_t(len), '\0');
        WideCharToMultiByte(CP_UTF8, 0, w, int(n), s.data(), len, nullptr, nullptr);
        if (!s.empty()) return s;
    }
#endif
    char host[256] = {};
    if (gethostname(host, sizeof host - 1) == 0 && host[0]) {
        std::string s = host;
        if (const size_t dot = s.find('.'); dot != std::string::npos) s.erase(dot);   // ("x.local", "x.lan")
        return s;
    }
    return "Computer";
}

std::string fileKey(const std::string& path) {
    uint64_t h = 1469598103934665603ull;   // FNV-1a, 64 bits
    for (unsigned char ch : path) {
        h ^= ch;
        h *= 1099511628211ull;
    }
    char out[17];
    std::snprintf(out, sizeof out, "%016llx", (unsigned long long)h);
    return out;
}

#ifdef __APPLE__
// ---------------------------------------------------------------- macOS: the system's Bonjour

struct Advertiser::Impl {
    DNSServiceRef ref = nullptr;
    std::thread thread;
    std::atomic<bool> quit{false};
};

namespace {
void registered(DNSServiceRef, DNSServiceFlags, DNSServiceErrorType error, const char* name, const char* type,
                const char*, void*) {
    if (error == kDNSServiceErr_NoError) std::fprintf(stderr, "[link] on the network as \"%s\" (%s)\n", name, type);
    else std::fprintf(stderr, "[link] Bonjour refused the announcement: %d\n", int(error));
}
}  // namespace

Advertiser::Advertiser() : m(std::make_unique<Impl>()) {}
Advertiser::~Advertiser() { stop(); }
bool Advertiser::running() const { return m->ref != nullptr; }

void Advertiser::start(const std::string& name, const std::string& id, int port) {
    stop();
    TXTRecordRef txt;
    TXTRecordCreate(&txt, 0, nullptr);
    TXTRecordSetValue(&txt, "id", uint8_t(id.size()), id.data());
    const std::string v = std::to_string(kApi);
    TXTRecordSetValue(&txt, "v", uint8_t(v.size()), v.data());
    const DNSServiceErrorType e =
        DNSServiceRegister(&m->ref, 0, kDNSServiceInterfaceIndexAny, name.c_str(), kService, nullptr, nullptr,
                           htons(uint16_t(port)), TXTRecordGetLength(&txt), TXTRecordGetBytesPtr(&txt), registered, nullptr);
    TXTRecordDeallocate(&txt);
    if (e != kDNSServiceErr_NoError) {
        std::fprintf(stderr, "[link] can't announce this computer on the network: %d\n", int(e));
        m->ref = nullptr;
        return;
    }
    // (the answer, and any later conflict, come on the reference's socket)
    m->quit = false;
    DNSServiceRef ref = m->ref;
    Impl* impl = m.get();
    m->thread = std::thread([impl, ref] {
        const int fd = DNSServiceRefSockFD(ref);
        while (!impl->quit && fd >= 0) {
            fd_set set;
            FD_ZERO(&set);
            FD_SET(fd, &set);
            timeval tv{0, 250000};
            if (select(fd + 1, &set, nullptr, nullptr, &tv) > 0 && DNSServiceProcessResult(ref) != kDNSServiceErr_NoError)
                break;
        }
    });
}

void Advertiser::stop() {
    if (!m->ref) return;
    m->quit = true;
    if (m->thread.joinable()) m->thread.join();
    DNSServiceRefDeallocate(m->ref);   // (Bonjour says goodbye on the network)
    m->ref = nullptr;
    std::fprintf(stderr, "[link] off the network\n");
}

#else
// ---------------------------------------------------------------- Linux, Windows: a small mDNS responder
// It answers the questions a phone's Bonjour asks on the network (RFC 6762/6763): which
// services there are, who offers "_tolga._tcp", that one's port and TXT, and its address.

struct Advertiser::Impl {
    std::thread thread;
    std::atomic<bool> quit{false};
    std::atomic<bool> on{false};
    // the records (their names are kept here: the records point into these strings)
    std::string serviceName = std::string(kService) + ".local.";   // "_tolga._tcp.local."
    std::string instanceName;                                      // "Name._tolga._tcp.local."
    std::string hostName;                                          // "tolga-1a2b3c4d.local."
    std::string txtId, txtV;
    uint16_t port = 0;
    sockaddr_in address{};
    mdns_record_t ptr{}, srv{}, a{}, txt[2]{};

    void build(const std::string& name, const std::string& id, int p, const std::string& ip) {
        // (a label is at most 63 bytes; dots in a name would make it look like more labels)
        std::string label = name;
        for (char& ch : label)
            if (ch == '.') ch = ' ';
        if (label.size() > 60) label.resize(60);
        instanceName = label + "." + serviceName;
        hostName = "tolga-" + id.substr(0, 8) + ".local.";
        txtId = id;
        txtV = std::to_string(kApi);
        port = uint16_t(p);
        address = {};
        address.sin_family = AF_INET;
        inet_pton(AF_INET, ip.c_str(), &address.sin_addr);

        ptr = {};
        ptr.name = {serviceName.c_str(), serviceName.size()};
        ptr.type = MDNS_RECORDTYPE_PTR;
        ptr.data.ptr.name = {instanceName.c_str(), instanceName.size()};
        ptr.rclass = 0;
        ptr.ttl = 4500;

        srv = {};
        srv.name = {instanceName.c_str(), instanceName.size()};
        srv.type = MDNS_RECORDTYPE_SRV;
        srv.data.srv.name = {hostName.c_str(), hostName.size()};
        srv.data.srv.port = port;
        srv.rclass = MDNS_CACHE_FLUSH;
        srv.ttl = 120;

        a = {};
        a.name = {hostName.c_str(), hostName.size()};
        a.type = MDNS_RECORDTYPE_A;
        a.data.a.addr = address;
        a.rclass = MDNS_CACHE_FLUSH;
        a.ttl = 120;

        static const char kId[] = "id", kV[] = "v";
        for (int i = 0; i < 2; ++i) {
            txt[i] = {};
            txt[i].name = {instanceName.c_str(), instanceName.size()};
            txt[i].type = MDNS_RECORDTYPE_TXT;
            txt[i].rclass = MDNS_CACHE_FLUSH;
            txt[i].ttl = 4500;
        }
        txt[0].data.txt.key = {kId, 2};
        txt[0].data.txt.value = {txtId.c_str(), txtId.size()};
        txt[1].data.txt.key = {kV, 1};
        txt[1].data.txt.value = {txtV.c_str(), txtV.size()};
    }
};

namespace {
bool sameName(const mdns_string_t& asked, const std::string& ours) {
    if (asked.length != ours.size()) return false;
    for (size_t i = 0; i < ours.size(); ++i)
        if (std::tolower(static_cast<unsigned char>(asked.str[i])) != std::tolower(static_cast<unsigned char>(ours[i])))
            return false;
    return true;
}

int answerQuestion(int sock, const sockaddr* from, size_t addrlen, mdns_entry_type_t entry, uint16_t queryId,
                   uint16_t rtype, uint16_t rclass, uint32_t, const void* data, size_t size, size_t nameOffset, size_t,
                   size_t, size_t, void* user) {
    if (entry != MDNS_ENTRYTYPE_QUESTION) return 0;
    auto* m = static_cast<Advertiser::Impl*>(user);
    char nameBuf[256];
    size_t offset = nameOffset;
    const mdns_string_t name = mdns_string_extract(data, size, &offset, nameBuf, sizeof nameBuf);
    alignas(4) char out[1024];
    const bool unicast = (rclass & MDNS_UNICAST_RESPONSE) != 0;
    auto send = [&](const mdns_record_t& answer, const mdns_record_t* extra, size_t count) {
        if (unicast)
            mdns_query_answer_unicast(sock, from, addrlen, out, sizeof out, queryId, mdns_record_type_t(rtype), name.str,
                                      name.length, answer, nullptr, 0, extra, count);
        else
            mdns_query_answer_multicast(sock, out, sizeof out, answer, nullptr, 0, extra, count);
    };
    static const std::string kServices = "_services._dns-sd._udp.local.";
    const bool any = rtype == MDNS_RECORDTYPE_ANY;
    if (sameName(name, kServices) && (rtype == MDNS_RECORDTYPE_PTR || any)) {
        // which services there are: ours
        mdns_record_t answer{};
        answer.name = name;
        answer.type = MDNS_RECORDTYPE_PTR;
        answer.data.ptr.name = {m->serviceName.c_str(), m->serviceName.size()};
        answer.ttl = 4500;
        send(answer, nullptr, 0);
    } else if (sameName(name, m->serviceName) && (rtype == MDNS_RECORDTYPE_PTR || any)) {
        // who offers it: this computer, with all a phone needs to connect at once
        const mdns_record_t extra[] = {m->srv, m->a, m->txt[0], m->txt[1]};
        send(m->ptr, extra, 4);
    } else if (sameName(name, m->instanceName) && (rtype == MDNS_RECORDTYPE_SRV || any)) {
        const mdns_record_t extra[] = {m->a, m->txt[0], m->txt[1]};
        send(m->srv, extra, 3);
    } else if (sameName(name, m->instanceName) && rtype == MDNS_RECORDTYPE_TXT) {
        const mdns_record_t extra[] = {m->txt[1]};
        send(m->txt[0], extra, 1);
    } else if (sameName(name, m->hostName) && (rtype == MDNS_RECORDTYPE_A || any)) {
        send(m->a, nullptr, 0);
    }
    return 0;
}

#ifdef _WIN32
void netStart() {
    static bool done = false;
    if (done) return;
    WSADATA wsa;
    WSAStartup(MAKEWORD(2, 2), &wsa);
    done = true;
}
#else
void netStart() {}
#endif
}  // namespace

Advertiser::Advertiser() : m(std::make_unique<Impl>()) {}
Advertiser::~Advertiser() { stop(); }
bool Advertiser::running() const { return m->on; }

void Advertiser::start(const std::string& name, const std::string& id, int port) {
    stop();
    netStart();
    std::string ip = localNetworkAddress();
#ifndef _WIN32
    if (ip.empty()) {   // (not 192.168/10/172.16: a network with other addresses still has one)
        ifaddrs* list = nullptr;
        if (getifaddrs(&list) == 0) {
            for (ifaddrs* i = list; i && ip.empty(); i = i->ifa_next)
                if (i->ifa_addr && i->ifa_addr->sa_family == AF_INET && (i->ifa_flags & IFF_UP) && !(i->ifa_flags & IFF_LOOPBACK)) {
                    char b[INET_ADDRSTRLEN] = {};
                    inet_ntop(AF_INET, &reinterpret_cast<sockaddr_in*>(i->ifa_addr)->sin_addr, b, sizeof b);
                    ip = b;
                }
            freeifaddrs(list);
        }
    }
#endif
    if (ip.empty()) {
        std::fprintf(stderr, "[link] no home network: not announced\n");
        return;
    }
    m->build(name, id, port, ip);
    sockaddr_in bindTo{};
    bindTo.sin_family = AF_INET;
    bindTo.sin_addr.s_addr = INADDR_ANY;
    bindTo.sin_port = htons(MDNS_PORT);   // (shared with the system's own: SO_REUSEADDR/PORT in mdns.h)
    const int sock = mdns_socket_open_ipv4(&bindTo);
    if (sock < 0) {
        std::fprintf(stderr, "[link] can't listen for mDNS questions: not announced\n");
        return;
    }
    m->quit = false;
    m->on = true;
    Impl* impl = m.get();
    m->thread = std::thread([impl, sock] {
        alignas(4) char buf[2048];
        const mdns_record_t extra[] = {impl->srv, impl->a, impl->txt[0], impl->txt[1]};
        // said three times at the start (RFC 6762 8.3: at least twice, a second apart)
        for (int i = 0; i < 3 && !impl->quit; ++i) {
            mdns_announce_multicast(sock, buf, sizeof buf, impl->ptr, nullptr, 0, extra, 4);
            for (int t = 0; t < 10 && !impl->quit; ++t) std::this_thread::sleep_for(std::chrono::milliseconds(100));
        }
        std::fprintf(stderr, "[link] on the network as \"%s\" (%s, port %u)\n", impl->instanceName.c_str(),
                     impl->hostName.c_str(), unsigned(impl->port));
        while (!impl->quit) {
            fd_set set;
            FD_ZERO(&set);
            FD_SET(sock, &set);
            timeval tv{0, 250000};
            if (select(sock + 1, &set, nullptr, nullptr, &tv) > 0)
                mdns_socket_listen(sock, buf, sizeof buf, answerQuestion, impl);
        }
        mdns_goodbye_multicast(sock, buf, sizeof buf, impl->ptr, nullptr, 0, extra, 4);
        mdns_socket_close(sock);
    });
}

void Advertiser::stop() {
    if (!m->on) return;
    m->quit = true;
    if (m->thread.joinable()) m->thread.join();
    m->on = false;
    std::fprintf(stderr, "[link] off the network\n");
}
#endif

}  // namespace tolgalink
