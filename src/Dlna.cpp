#include "Dlna.h"

#include <curl/curl.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <set>
#include <thread>

#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
using socket_t = SOCKET;
static void closeSocket(socket_t s) { closesocket(s); }
static const socket_t kNoSocket = INVALID_SOCKET;
#else
#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <unistd.h>
#if TOLGA_IOS
#include <ifaddrs.h>
#include <net/if.h>
#endif
using socket_t = int;
static void closeSocket(socket_t s) { close(s); }
static const socket_t kNoSocket = -1;
#endif

struct Dlna::State {
    std::function<void()> wake;
    mutable std::mutex mutex;
    std::vector<DlnaServer> servers;
    bool searching = false;
    uint64_t searchGen = 0;
    DlnaListing listing;
    uint64_t browseGen = 0;
    std::atomic<bool> quit{false};
};

namespace {

// ---- small XML helpers (enough for UPnP descriptions and DIDL-Lite)

std::string lower(std::string s) {
    for (char& c : s) c = char(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

std::string unescapeXml(const std::string& s) {
    std::string out;
    out.reserve(s.size());
    for (size_t i = 0; i < s.size();) {
        if (s[i] != '&') { out += s[i++]; continue; }
        const size_t semi = s.find(';', i);
        if (semi == std::string::npos || semi - i > 10) { out += s[i++]; continue; }
        const std::string e = s.substr(i + 1, semi - i - 1);
        if (e == "lt") out += '<';
        else if (e == "gt") out += '>';
        else if (e == "amp") out += '&';
        else if (e == "quot") out += '"';
        else if (e == "apos") out += '\'';
        else if (!e.empty() && e[0] == '#') {
            const unsigned long cp = e.size() > 1 && (e[1] == 'x' || e[1] == 'X') ? std::strtoul(e.c_str() + 2, nullptr, 16)
                                                                                 : std::strtoul(e.c_str() + 1, nullptr, 10);
            if (cp < 0x80) out += char(cp);
            else if (cp < 0x800) { out += char(0xC0 | (cp >> 6)); out += char(0x80 | (cp & 0x3F)); }
            else if (cp < 0x10000) { out += char(0xE0 | (cp >> 12)); out += char(0x80 | ((cp >> 6) & 0x3F)); out += char(0x80 | (cp & 0x3F)); }
            else { out += char(0xF0 | (cp >> 18)); out += char(0x80 | ((cp >> 12) & 0x3F)); out += char(0x80 | ((cp >> 6) & 0x3F)); out += char(0x80 | (cp & 0x3F)); }
        } else {
            out += s.substr(i, semi - i + 1);
        }
        i = semi + 1;
    }
    return out;
}

std::string escapeXml(const std::string& s) {
    std::string out;
    for (char c : s) {
        if (c == '<') out += "&lt;";
        else if (c == '>') out += "&gt;";
        else if (c == '&') out += "&amp;";
        else if (c == '"') out += "&quot;";
        else out += c;
    }
    return out;
}

// The element `name` (with any namespace prefix: "title" finds <dc:title>) from `from` on:
// its attributes and its content (raw). False when there is none.
bool element(const std::string& xml, const std::string& name, size_t& from, std::string* attrs, std::string* content) {
    for (size_t p = xml.find('<', from); p != std::string::npos; p = xml.find('<', p + 1)) {
        size_t n = p + 1;
        if (n < xml.size() && (xml[n] == '/' || xml[n] == '?' || xml[n] == '!')) continue;
        size_t e = n;
        while (e < xml.size() && !std::isspace(static_cast<unsigned char>(xml[e])) && xml[e] != '>' && xml[e] != '/') ++e;
        std::string tag = xml.substr(n, e - n);
        const std::string full = tag;
        if (const size_t colon = tag.find(':'); colon != std::string::npos) tag = tag.substr(colon + 1);
        if (lower(tag) != lower(name)) continue;
        const size_t close = xml.find('>', e);
        if (close == std::string::npos) return false;
        const bool selfClosing = close > 0 && xml[close - 1] == '/';
        if (attrs) *attrs = xml.substr(e, close - e - (selfClosing ? 1 : 0));
        if (selfClosing) {
            if (content) content->clear();
            from = close + 1;
            return true;
        }
        const std::string end = "</" + full + ">";
        const size_t endAt = xml.find(end, close + 1);
        if (endAt == std::string::npos) return false;
        if (content) *content = xml.substr(close + 1, endAt - close - 1);
        from = endAt + end.size();
        return true;
    }
    return false;
}

std::string text(const std::string& xml, const std::string& name) {
    size_t from = 0;
    std::string c;
    return element(xml, name, from, nullptr, &c) ? unescapeXml(c) : std::string();
}

std::string attr(const std::string& attrs, const std::string& name) {
    const std::string l = lower(attrs);
    for (size_t p = l.find(lower(name) + "="); p != std::string::npos; p = l.find(lower(name) + "=", p + 1)) {
        if (p > 0 && !std::isspace(static_cast<unsigned char>(l[p - 1]))) continue;  // (not the end of another name)
        size_t v = p + name.size() + 1;
        if (v >= attrs.size()) return {};
        const char q = attrs[v];
        if (q != '"' && q != '\'') return {};
        const size_t end = attrs.find(q, v + 1);
        return end == std::string::npos ? std::string() : unescapeXml(attrs.substr(v + 1, end - v - 1));
    }
    return {};
}

// ---- HTTP

size_t collect(char* p, size_t size, size_t n, void* out) {
    static_cast<std::string*>(out)->append(p, size * n);
    return size * n;
}

bool http(const std::string& url, const std::string& soapAction, const std::string& body, std::string& out) {
    CURL* c = curl_easy_init();
    if (!c) return false;
    curl_slist* headers = nullptr;
    if (!soapAction.empty()) {
        headers = curl_slist_append(headers, "Content-Type: text/xml; charset=\"utf-8\"");
        headers = curl_slist_append(headers, ("SOAPAction: \"" + soapAction + "\"").c_str());
        curl_easy_setopt(c, CURLOPT_POST, 1L);
        curl_easy_setopt(c, CURLOPT_POSTFIELDS, body.c_str());
        curl_easy_setopt(c, CURLOPT_POSTFIELDSIZE, long(body.size()));
    }
    curl_easy_setopt(c, CURLOPT_URL, url.c_str());
    if (headers) curl_easy_setopt(c, CURLOPT_HTTPHEADER, headers);
    curl_easy_setopt(c, CURLOPT_USERAGENT, "Tolga Player DLNA");
    curl_easy_setopt(c, CURLOPT_FOLLOWLOCATION, 1L);
    curl_easy_setopt(c, CURLOPT_CONNECTTIMEOUT, 4L);
    curl_easy_setopt(c, CURLOPT_TIMEOUT, 20L);
    curl_easy_setopt(c, CURLOPT_NOSIGNAL, 1L);
    curl_easy_setopt(c, CURLOPT_WRITEFUNCTION, collect);
    curl_easy_setopt(c, CURLOPT_WRITEDATA, &out);
    const CURLcode rc = curl_easy_perform(c);
    long code = 0;
    curl_easy_getinfo(c, CURLINFO_RESPONSE_CODE, &code);
    if (headers) curl_slist_free_all(headers);
    curl_easy_cleanup(c);
    return rc == CURLE_OK && code >= 200 && code < 300;
}

// "http://host:port" of an address
std::string origin(const std::string& url) {
    const size_t s = url.find("://");
    if (s == std::string::npos) return {};
    const size_t slash = url.find('/', s + 3);
    return slash == std::string::npos ? url : url.substr(0, slash);
}

std::string resolve(const std::string& base, const std::string& ref) {
    if (ref.find("://") != std::string::npos) return ref;
    if (!ref.empty() && ref[0] == '/') return origin(base) + ref;
    const size_t slash = base.rfind('/');
    return (slash != std::string::npos && slash > base.find("://") + 2 ? base.substr(0, slash + 1) : base + "/") + ref;
}

// ---- SSDP: the LOCATION of each media server that answers
std::vector<std::string> ssdpSearch(const std::atomic<bool>& quit) {
    std::vector<std::string> found;
#ifdef _WIN32
    static const bool started = [] { WSADATA d; return WSAStartup(MAKEWORD(2, 2), &d) == 0; }();
    if (!started) return found;
#endif
    const socket_t s = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (s == kNoSocket) return found;
    const unsigned char ttl = 2;
    setsockopt(s, IPPROTO_IP, IP_MULTICAST_TTL, reinterpret_cast<const char*>(&ttl), sizeof ttl);
    sockaddr_in to{};
    to.sin_family = AF_INET;
    to.sin_port = htons(1900);
    inet_pton(AF_INET, "239.255.255.250", &to.sin_addr);
    // MediaServer devices; some only answer "ssdp:all" or the service type
    const char* targets[] = {"urn:schemas-upnp-org:device:MediaServer:1", "urn:schemas-upnp-org:service:ContentDirectory:1"};
    auto send = [&] {
        for (const char* st : targets) {
            const std::string msg = std::string("M-SEARCH * HTTP/1.1\r\nHOST: 239.255.255.250:1900\r\nMAN: \"ssdp:discover\"\r\nMX: 2\r\nST: ") +
                                    st + "\r\nUSER-AGENT: Tolga Player UPnP/1.1\r\n\r\n";
            sendto(s, msg.data(), int(msg.size()), 0, reinterpret_cast<const sockaddr*>(&to), sizeof to);
        }
    };
    send();
#if TOLGA_IOS
    // iOS lets an app send to a multicast address only with an entitlement from Apple; without
    // it the search above goes nowhere. Asking every address of the home network directly
    // (UPnP devices answer an M-SEARCH sent to them) needs no entitlement.
    {
        int asked = 0;
        ifaddrs* list = nullptr;
        if (getifaddrs(&list) == 0) {
            for (ifaddrs* i = list; i; i = i->ifa_next) {
                if (!i->ifa_addr || i->ifa_addr->sa_family != AF_INET || !i->ifa_netmask) continue;
                if ((i->ifa_flags & IFF_LOOPBACK) || !(i->ifa_flags & IFF_UP)) continue;
                const std::string name = i->ifa_name ? i->ifa_name : "";
                if (name.rfind("en", 0) != 0) continue;   // Wi-Fi / Ethernet, not the phone network
                const uint32_t addr = ntohl(reinterpret_cast<sockaddr_in*>(i->ifa_addr)->sin_addr.s_addr);
                uint32_t mask = ntohl(reinterpret_cast<sockaddr_in*>(i->ifa_netmask)->sin_addr.s_addr);
                if (mask < 0xFFFFFC00u) mask = 0xFFFFFC00u;   // at most 1022 addresses
                const uint32_t net = addr & mask, last = net | ~mask;
                for (uint32_t a = net + 1; a < last; ++a) {
                    if (a == addr) continue;
                    sockaddr_in one{};
                    one.sin_family = AF_INET;
                    one.sin_port = htons(1900);
                    one.sin_addr.s_addr = htonl(a);
                    // (a unicast search, as UPnP 1.1 has it: HOST is the device, no MX)
                    char host[32];
                    std::snprintf(host, sizeof host, "%u.%u.%u.%u:1900", a >> 24, (a >> 16) & 255, (a >> 8) & 255, a & 255);
                    const std::string msg = std::string("M-SEARCH * HTTP/1.1\r\nHOST: ") + host +
                                            "\r\nMAN: \"ssdp:discover\"\r\nST: " + targets[0] +
                                            "\r\nUSER-AGENT: Tolga Player UPnP/1.1\r\n\r\n";
                    sendto(s, msg.data(), int(msg.size()), 0, reinterpret_cast<const sockaddr*>(&one), sizeof one);
                    ++asked;
                }
            }
            freeifaddrs(list);
        }
        std::fprintf(stderr, "[dlna] asked %d addresses one by one\n", asked);
    }
#endif
    std::set<std::string> seen;
    const auto start = std::chrono::steady_clock::now();
    bool sentAgain = false;
    for (;;) {
        const double t = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
        if (t > 3.5 || quit) break;
        if (!sentAgain && t > 1.0) { send(); sentAgain = true; }  // (UDP: a packet can be lost)
        fd_set fds;
        FD_ZERO(&fds);
        FD_SET(s, &fds);
        timeval tv{0, 200000};
        if (select(int(s) + 1, &fds, nullptr, nullptr, &tv) <= 0) continue;
        char buf[4096];
        const int n = int(recvfrom(s, buf, sizeof buf - 1, 0, nullptr, nullptr));
        if (n <= 0) continue;
        buf[n] = 0;
        const std::string reply(buf);
        const std::string l = lower(reply);
        const size_t p = l.find("\nlocation:");
        if (p == std::string::npos) continue;
        size_t v = p + 10;
        while (v < reply.size() && reply[v] == ' ') ++v;
        const size_t end = reply.find_first_of("\r\n", v);
        const std::string loc = reply.substr(v, end == std::string::npos ? std::string::npos : end - v);
        if (!loc.empty() && seen.insert(loc).second) found.push_back(loc);
    }
    closeSocket(s);
    return found;
}

bool describe(const std::string& location, DlnaServer& out) {
    std::string xml;
    if (!http(location, "", "", xml)) return false;
    out.name = text(xml, "friendlyName");
    out.id = text(xml, "UDN");
    std::string base = text(xml, "URLBase");
    if (base.empty()) base = location;
    size_t from = 0;
    std::string svc;
    while (element(xml, "service", from, nullptr, &svc)) {
        const std::string type = text(svc, "serviceType");
        if (type.find("ContentDirectory") == std::string::npos) continue;
        out.service = type;
        out.control = resolve(base, text(svc, "controlURL"));
        return !out.control.empty();
    }
    return false;
}

std::string kindOf(const std::string& upnpClass, const std::string& protocolInfo) {
    const std::string c = lower(upnpClass), p = lower(protocolInfo);
    if (c.find("videoitem") != std::string::npos || p.find("video/") != std::string::npos) return "video";
    if (c.find("audioitem") != std::string::npos || p.find("audio/") != std::string::npos) return "audio";
    if (c.find("imageitem") != std::string::npos || p.find("image/") != std::string::npos) return "image";
    return {};
}

}  // namespace

Dlna::Dlna(std::function<void()> wake) : m(std::make_shared<State>()) { m->wake = std::move(wake); }

Dlna::~Dlna() { m->quit = true; }  // (the threads hold the state; they end on their own)

void Dlna::discover() {
    uint64_t gen;
    {
        std::lock_guard<std::mutex> lock(m->mutex);
        if (m->searching) return;
        m->searching = true;
        gen = ++m->searchGen;
    }
    std::thread([s = m, gen] {
        const std::vector<std::string> locations = ssdpSearch(s->quit);
        std::vector<DlnaServer> found;
        std::set<std::string> ids;
        for (const std::string& loc : locations) {
            if (s->quit) return;
            DlnaServer d;
            if (describe(loc, d) && ids.insert(d.id.empty() ? loc : d.id).second) {
                if (d.name.empty()) d.name = origin(loc);
                found.push_back(d);
            }
        }
        std::sort(found.begin(), found.end(), [](const DlnaServer& a, const DlnaServer& b) { return lower(a.name) < lower(b.name); });
        {
            std::lock_guard<std::mutex> lock(s->mutex);
            if (gen != s->searchGen) return;
            s->servers = found;
            s->searching = false;
        }
        if (s->wake) s->wake();
    }).detach();
}

bool Dlna::searching() const {
    std::lock_guard<std::mutex> lock(m->mutex);
    return m->searching;
}

std::vector<DlnaServer> Dlna::servers() const {
    std::lock_guard<std::mutex> lock(m->mutex);
    return m->servers;
}

DlnaListing Dlna::listing() const {
    std::lock_guard<std::mutex> lock(m->mutex);
    return m->listing;
}

void Dlna::browse(const DlnaServer& server, const std::string& objectId) {
    uint64_t gen;
    {
        std::lock_guard<std::mutex> lock(m->mutex);
        gen = ++m->browseGen;
        m->listing.serverId = server.id;
        m->listing.objectId = objectId;
        m->listing.busy = true;
        m->listing.error.clear();
        m->listing.entries.clear();
        ++m->listing.serial;
    }
    if (m->wake) m->wake();
    std::thread([s = m, server, objectId, gen] {
        std::vector<DlnaEntry> entries;
        std::string error;
        const std::string service = server.service.empty() ? "urn:schemas-upnp-org:service:ContentDirectory:1" : server.service;
        for (int start = 0; start < 5000 && !s->quit;) {
            const std::string body =
                "<?xml version=\"1.0\" encoding=\"utf-8\"?>"
                "<s:Envelope xmlns:s=\"http://schemas.xmlsoap.org/soap/envelope/\" "
                "s:encodingStyle=\"http://schemas.xmlsoap.org/soap/encoding/\"><s:Body>"
                "<u:Browse xmlns:u=\"" + service + "\">"
                "<ObjectID>" + escapeXml(objectId) + "</ObjectID><BrowseFlag>BrowseDirectChildren</BrowseFlag>"
                "<Filter>*</Filter><StartingIndex>" + std::to_string(start) + "</StartingIndex>"
                "<RequestedCount>200</RequestedCount><SortCriteria></SortCriteria></u:Browse></s:Body></s:Envelope>";
            std::string reply;
            if (!http(server.control, service + "#Browse", body, reply)) {
                error = "The media server didn't answer.";
                break;
            }
            const std::string didl = text(reply, "Result");  // (escaped inside the SOAP reply)
            const int returned = std::atoi(text(reply, "NumberReturned").c_str());
            const int total = std::atoi(text(reply, "TotalMatches").c_str());
            for (const char* kind : {"container", "item"}) {
                size_t from = 0;
                std::string attrs, content;
                while (element(didl, kind, from, &attrs, &content)) {
                    DlnaEntry e;
                    e.id = attr(attrs, "id");
                    e.title = text(content, "title");
                    e.folder = kind[0] == 'c';
                    if (!e.folder) {
                        size_t rf = 0;
                        std::string ra, rc;
                        if (element(content, "res", rf, &ra, &rc)) {
                            e.url = unescapeXml(rc);
                            e.url.erase(0, e.url.find_first_not_of(" \t\r\n"));
                            e.url.erase(e.url.find_last_not_of(" \t\r\n") + 1);
                            e.duration = attr(ra, "duration");
                            e.kind = kindOf(text(content, "class"), attr(ra, "protocolInfo"));
                        }
                    }
                    if (!e.id.empty() && (e.folder || !e.url.empty())) entries.push_back(std::move(e));
                }
            }
            start += returned;
            if (returned <= 0 || (total > 0 && start >= total)) break;
        }
        {
            std::lock_guard<std::mutex> lock(s->mutex);
            if (gen != s->browseGen) return;
            s->listing.busy = false;
            s->listing.error = entries.empty() ? error : std::string();
            s->listing.entries = std::move(entries);
            ++s->listing.serial;
        }
        if (s->wake) s->wake();
    }).detach();
}
