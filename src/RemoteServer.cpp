#include "RemoteServer.h"

#include "Paths.h"   // utf8Path

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <random>
#include <nlohmann/json.hpp>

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
// (Linux: a peer gone mid-send must not end the program with SIGPIPE; macOS/iOS: SO_NOSIGPIPE)
#ifdef MSG_NOSIGNAL
constexpr int kSendFlags = MSG_NOSIGNAL;
#else
constexpr int kSendFlags = 0;
#endif

#include "RemotePage.inc"  // kRemotePage: the page the phone shows (HTML, CSS and script in one)

uint64_t nowMs() {
    return uint64_t(std::chrono::duration_cast<std::chrono::milliseconds>(
                        std::chrono::steady_clock::now().time_since_epoch()).count());
}

void sendAll(socket_t s, const std::string& data) {
    size_t sent = 0;
    while (sent < data.size()) {
        const int n = int(::send(s, data.data() + sent, int(data.size() - sent), kSendFlags));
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
    {   // (a device waiting for a change is answered now)
        std::lock_guard<std::mutex> lock(m_mutex);
    }
    m_stateCv.notify_all();
    if (m_thread.joinable()) m_thread.join();
    // the connections still being answered see m_quit within a moment (a film being streamed
    // stops between two pieces) and end; they use this object, so it waits for them. Their
    // sockets are cut first, so one waiting on a phone that stopped reading ends at once.
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        for (intptr_t c : m_open) {
#ifdef _WIN32
            ::shutdown(socket_t(c), SD_BOTH);
#else
            ::shutdown(socket_t(c), SHUT_RDWR);
#endif
        }
    }
    // (their sockets are shut: only a moment's work of theirs can be left, a poster being made
    // say. Each is joined, however long it takes: they use this object and the app's callbacks,
    // and freed under them the app would crash on quitting)
    const auto started = std::chrono::steady_clock::now();
    for (int i = 0; i < 500 && m_active > 0; ++i) std::this_thread::sleep_for(std::chrono::milliseconds(10));
    if (m_active > 0)
        std::fprintf(stderr, "[remote] %d connection(s) still open after 5 s: waiting for them to end\n", int(m_active));
    const size_t count = m_connections.size();
    for (Connection& k : m_connections)
        if (k.thread.joinable()) k.thread.join();
    m_connections.clear();
    const long long ms = (long long)std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - started).count();
    if (ms >= 1000) std::fprintf(stderr, "[remote] %zu connection thread(s) ended after %lld ms\n", count, ms);
    closeSocket(socket_t(m_listen));
    m_listen = -1;
    m_running = false;
    std::fprintf(stderr, "[remote] stopped\n");
}

namespace {
// the state without its "pos" (the playing time), to tell a change from time going on
std::string withoutTime(const std::string& json) {
    const size_t at = json.find("\"pos\":");
    if (at == std::string::npos) return json;
    size_t end = at + 6;
    while (end < json.size() && json[end] != ',' && json[end] != '}') ++end;
    return json.substr(0, at) + json.substr(end);
}
}  // namespace

void RemoteServer::setState(std::string json) {
    bool changed = false;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        std::string key = withoutTime(json);
        if (key != m_stateKey) {
            m_stateKey = std::move(key);
            ++m_stateVer;
            m_stateChangedMs = nowMs();
            changed = true;
        }
        m_state = std::move(json);
    }
    if (changed) m_stateCv.notify_all();
}

void RemoteServer::setInfo(std::string json) {
    std::lock_guard<std::mutex> lock(m_mutex);
    m_info = std::move(json);
}

void RemoteServer::setLicenseKey(std::string key) {
    std::lock_guard<std::mutex> lock(m_mutex);
    m_licenseKey = std::move(key);
}

void RemoteServer::setLibrary(std::string json, std::map<std::string, std::string> files) {
    std::lock_guard<std::mutex> lock(m_mutex);
    // its recent list alone too: the paired devices ask for it often, to show it with their own
    // (the whole library can hold thousands of songs)
    nlohmann::json r = nlohmann::json::object();
    const nlohmann::json j = nlohmann::json::parse(json, nullptr, false);
    r["recent"] = j.is_object() && j.contains("recent") && j["recent"].is_array() ? j["recent"] : nlohmann::json::array();
    m_recent = r.dump(-1, ' ', false, nlohmann::json::error_handler_t::replace);
    if (j.is_object() && (j.contains("photos") || j.contains("music"))) {
        nlohmann::json lite = j;
        lite.erase("photos");
        lite.erase("music");
        m_libraryLite = lite.dump(-1, ' ', false, nlohmann::json::error_handler_t::replace);
    } else {
        m_libraryLite = json;
    }
    if (json != m_library) {   // (its number in the state changes: a device watching reads it again)
        ++m_libraryVer;
        m_stateChangedMs = nowMs();
        ++m_stateVer;
        m_stateCv.notify_all();
    }
    m_library = std::move(json);
    m_files = std::move(files);
}

void RemoteServer::setResolver(std::function<std::string(const std::string&)> resolve) {
    std::lock_guard<std::mutex> lock(m_mutex);
    m_resolve = std::move(resolve);
}

std::string RemoteServer::libraryPath(const std::string& key) const {
    std::string path;
    if (!listedPath(key, path)) {
        std::fprintf(stderr, "[remote] a listed file leads out of its folder now: refused\n");
        return {};
    }
    return path;
}

void RemoteServer::offerFile(const std::string& key, const std::string& path) {
    std::lock_guard<std::mutex> lock(m_mutex);
    m_browseFiles[key] = path;
    m_checkInside.erase(key);   // (the app's own choice: not one of a listing)
}

void RemoteServer::setPosters(std::function<int(const std::string&, const std::string&, std::string&)> poster) {
    std::lock_guard<std::mutex> lock(m_mutex);
    m_posters = std::move(poster);
}

void RemoteServer::setThumbs(std::function<std::string(double)> picture) {
    std::lock_guard<std::mutex> lock(m_mutex);
    m_thumbs = std::move(picture);
}

void RemoteServer::setSharedFolders(std::vector<std::pair<std::string, std::string>> roots) {
    std::lock_guard<std::mutex> lock(m_mutex);
    m_roots = std::move(roots);
    m_folderKeys.clear();
    m_browseFiles.clear();
    m_checkInside.clear();
}

namespace {
std::string pathKey(const std::string& path) {   // as tolgalink::fileKey: FNV-1a, 64 bits
    uint64_t h = 1469598103934665603ull;
    for (unsigned char ch : path) {
        h ^= ch;
        h *= 1099511628211ull;
    }
    char out[17];
    std::snprintf(out, sizeof out, "%016llx", (unsigned long long)h);
    return out;
}
// 1 a video, 2 a song, 0 something else (by its extension)
int mediaOf(const std::string& name) {
    const size_t dot = name.find_last_of('.');
    if (dot == std::string::npos) return 0;
    std::string e = name.substr(dot + 1);
    for (char& ch : e) ch = char(std::tolower(static_cast<unsigned char>(ch)));
    static const char* video[] = {"mkv", "mp4", "m4v", "mov", "avi", "webm", "wmv", "flv", "ts", "m2ts", "mts", "mpg",
                                  "mpeg", "vob", "ogv", "3gp", "divx", "rmvb", "asf", "y4m"};
    static const char* sound[] = {"mp3", "m4a", "aac", "flac", "wav", "ogg", "opus", "alac", "aiff", "aif", "wma", "ape", "mka", "dsf"};
    for (const char* v : video) if (e == v) return 1;
    for (const char* v : sound) if (e == v) return 2;
    return 0;
}
// "Episode 2" before "Episode 10", case left aside
// Whether a link (a symlink) found in a listing leads somewhere inside one
// of `within` (canonical paths). One leading out of the folders the phone may look into, to the
// rest of the disk, is left out of the listing; plain files and folders are always fine.
// Whether `target` (a canonical path) is one of `within` or inside one.
bool insideOf(const std::filesystem::path& target, const std::vector<std::filesystem::path>& within) {
    for (const std::filesystem::path& root : within) {
        auto t = target.begin();
        bool inside = true;
        for (auto r = root.begin(); r != root.end(); ++r, ++t) {
            if (r->empty()) continue;   // (a trailing separator)
            if (t == target.end() || *t != *r) {
                inside = false;
                break;
            }
        }
        if (inside) return true;
    }
    return false;
}

bool linkStaysInside(const std::filesystem::path& entry, const std::vector<std::filesystem::path>& within) {
    namespace fs = std::filesystem;
    std::error_code ec;
    if (!fs::is_symlink(entry, ec)) return true;
    const fs::path target = fs::canonical(entry, ec);
    if (ec) return false;   // (a broken link: nothing to show)
    return insideOf(target, within);
}

// The same once more as a listed file or folder is opened: where it leads now is inside. A link
// put in its place since the listing (to somewhere else on the disk) is refused. Left between
// this and the opening is a moment only, and changing a link there needs the right to write in
// the user's own folders.
bool stillInside(const std::string& path, const std::vector<std::filesystem::path>& within) {
    std::error_code ec;
    const std::filesystem::path now = std::filesystem::canonical(utf8Path(path), ec);
    return !ec && insideOf(now, within);
}

std::vector<std::filesystem::path> canonicalOf(const std::vector<std::string>& paths) {
    std::vector<std::filesystem::path> out;
    for (const std::string& p : paths) {
        std::error_code ec;
        const std::filesystem::path c = std::filesystem::canonical(utf8Path(p), ec);
        if (!ec) out.push_back(c);
    }
    return out;
}

bool naturalLess(const std::string& a, const std::string& b) {
    size_t i = 0, j = 0;
    while (i < a.size() && j < b.size()) {
        const unsigned char x = a[i], y = b[j];
        if (std::isdigit(x) && std::isdigit(y)) {
            size_t ie = i, je = j;
            while (ie < a.size() && std::isdigit(static_cast<unsigned char>(a[ie]))) ++ie;
            while (je < b.size() && std::isdigit(static_cast<unsigned char>(b[je]))) ++je;
            const std::string na = a.substr(i, ie - i), nb = b.substr(j, je - j);
            const std::string ta = na.substr(std::min(na.find_first_not_of('0'), na.size())),
                              tb = nb.substr(std::min(nb.find_first_not_of('0'), nb.size()));
            if (ta.size() != tb.size()) return ta.size() < tb.size();
            if (ta != tb) return ta < tb;
            i = ie;
            j = je;
            continue;
        }
        const int lx = std::tolower(x), ly = std::tolower(y);
        if (lx != ly) return lx < ly;
        ++i;
        ++j;
    }
    return a.size() - i < b.size() - j;
}
}  // namespace

bool RemoteServer::listedPath(const std::string& key, std::string& path) const {
    std::vector<std::string> rootPaths;
    std::string folder;
    bool check = false;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        path.clear();
        if (const auto it = m_files.find(key); it != m_files.end()) {
            path = it->second;
            return true;
        }
        const auto b = m_browseFiles.find(key);   // (a file of a shared folder)
        if (b == m_browseFiles.end()) return true;
        path = b->second;
        if (const auto ci = m_checkInside.find(key); ci != m_checkInside.end()) {
            check = true;
            folder = ci->second;
            if (folder.empty())
                for (const auto& r : m_roots) rootPaths.push_back(r.second);
        }
    }
    if (!check) return true;
    // (on the disk, outside the lock)
    const std::vector<std::filesystem::path> within =
        folder.empty() ? canonicalOf(rootPaths) : std::vector<std::filesystem::path>{std::filesystem::path(utf8Path(folder))};
    if (stillInside(path, within)) return true;
    path.clear();
    return false;
}

// {"name":..., "entries":[{"k","n","d":true (a folder),"m":1 video / 2 sound}]}; "" = no such folder
std::string RemoteServer::browse(const std::string& key) {
    namespace fs = std::filesystem;
    std::string path, name;
    std::vector<std::pair<std::string, std::string>> roots;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        roots = m_roots;
        if (!key.empty()) {
            const auto it = m_folderKeys.find(key);
            if (it != m_folderKeys.end()) path = it->second;
        }
    }
    if (!key.empty() && path.empty()) {
        // A key from an earlier run (the phone keeps them; this side knows only what it listed
        // since it started): one of the shared folders themselves is found by its key again
        // (it is made from the path). A folder inside them has to be opened from above again.
        for (const auto& [n, p] : roots)
            if (pathKey(p) == key) path = p;
        if (path.empty()) {
            std::fprintf(stderr, "[remote] a folder asked for that wasn't listed since this started (an older key): not found\n");
            return {};
        }
        std::fprintf(stderr, "[remote] a shared folder asked for by its key from before: %s\n", path.c_str());
    }
    nlohmann::json entries = nlohmann::json::array();
    std::map<std::string, std::string> folders, files;
    if (key.empty()) {   // the shared folders themselves
        for (const auto& [n, p] : roots) {
            std::error_code ec;
            if (!fs::is_directory(utf8Path(p), ec)) continue;
            const std::string k = pathKey(p);
            folders[k] = p;
            entries.push_back({{"k", k}, {"n", n}, {"d", true}});
        }
    } else {
        // (inside a shared folder only: its key was made from a listing of one)
        std::vector<std::string> rootPaths0;
        for (const auto& r : roots) rootPaths0.push_back(r.second);
        if (!stillInside(path, canonicalOf(rootPaths0))) {
            std::fprintf(stderr, "[remote] a listed folder leads out of the shared folders now: refused\n");
            return {};
        }
        struct E { std::string name, path; bool dir; int kind; };
        std::vector<E> list;
        std::vector<std::string> rootPaths;
        for (const auto& r : roots) rootPaths.push_back(r.second);
        const std::vector<fs::path> within = canonicalOf(rootPaths);
        int linksOut = 0;
        std::error_code ec;
        for (fs::directory_iterator it(utf8Path(path), fs::directory_options::skip_permission_denied, ec), end;
             !ec && it != end; it.increment(ec)) {
            const fs::path p = it->path();
#ifdef _WIN32
            const std::string n = p.filename().u8string(), full = p.u8string();
#else
            const std::string n = p.filename().string(), full = p.string();
#endif
            if (n.empty() || n[0] == '.') continue;   // (hidden)
            if (!linkStaysInside(p, within)) {
                ++linksOut;
                continue;
            }
            std::error_code e2;
            const bool dir = it->is_directory(e2);
            const int kind = dir ? 0 : mediaOf(n);
            if (!dir && kind == 0) continue;
            if (dir && (n.size() > 7 && n.substr(n.size() - 7) == ".photoslibrary")) continue;   // (Photos' own)
            list.push_back({n, full, dir, kind});
            if (list.size() >= 5000) break;
        }
        if (linksOut > 0)
            std::fprintf(stderr, "[remote] a listing: %d link(s) leading out of the shared folders left out\n", linksOut);
        std::sort(list.begin(), list.end(), [](const E& a, const E& b) {
            if (a.dir != b.dir) return a.dir;
            return naturalLess(a.name, b.name);
        });
        for (const E& e : list) {
            const std::string k = pathKey(e.path);
            if (e.dir) {
                folders[k] = e.path;
                entries.push_back({{"k", k}, {"n", e.name}, {"d", true}});
            } else {
                files[k] = e.path;
                entries.push_back({{"k", k}, {"n", e.name}, {"m", e.kind}});
            }
        }
        const size_t slash = path.find_last_of("/\\");
        name = slash == std::string::npos ? path : path.substr(slash + 1);
        for (const auto& [n, p] : roots)
            if (p == path) name = n;
    }
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        if (m_folderKeys.size() > 20000) m_folderKeys.clear();
        if (m_browseFiles.size() > 50000) {
            m_browseFiles.clear();
            m_checkInside.clear();
        }
        m_folderKeys.insert(folders.begin(), folders.end());
        m_browseFiles.insert(files.begin(), files.end());
        for (const auto& f : files) m_checkInside[f.first] = "";   // (inside the shared folders)
    }
    return nlohmann::json{{"name", name}, {"entries", entries}}.dump(-1, ' ', false, nlohmann::json::error_handler_t::replace);
}

void RemoteServer::setTexts(const std::string& appName, const std::string& staleLink) {
    std::lock_guard<std::mutex> lock(m_mutex);
    m_appName = appName;
    m_staleLink = staleLink;
}

void RemoteServer::closing(int ms) {
    if (!m_running) return;
    const bool waiting = m_waiting > 0;   // (one waiting for a change hears of it at once)
    const uint64_t seen = m_lastSeenMs;
    const uint64_t since = nowMs();
    // A device that asks every second or so (an older Tolga Player) asked within the last
    // second; one gone from the network didn't ask since: no use waiting for it.
    const bool watching = waiting || (seen != 0 && since - seen < 1200);
    setState("{\"closed\":true}");
    if (!watching) {
        if (phoneConnected())
            std::fprintf(stderr, "[remote] closing: the phone asked %llu ms ago, not waiting for it\n",
                         (unsigned long long)(since - seen));
        return;
    }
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
    if (m_waiting > 0) return true;   // (one is waiting for the state to change)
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
        // each connection on a thread of its own, with short deadlines: the remote's requests
        // are tiny, a film streamed to the app is long, and neither must hold the other up
        // (a connection that sends nothing ends after 3 s; a phone that stops reading, after 30)
#ifdef _WIN32
        DWORD rms = 3000, sms = 30000;
        setsockopt(c, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&rms), sizeof rms);
        setsockopt(c, SOL_SOCKET, SO_SNDTIMEO, reinterpret_cast<const char*>(&sms), sizeof sms);
#else
        timeval rt{3, 0}, st{30, 0};
        setsockopt(c, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&rt), sizeof rt);
        setsockopt(c, SOL_SOCKET, SO_SNDTIMEO, reinterpret_cast<const char*>(&st), sizeof st);
#ifdef SO_NOSIGPIPE
        int one = 1;   // (macOS: a phone gone mid-film must not end Tolga Player with SIGPIPE)
        setsockopt(c, SOL_SOCKET, SO_NOSIGPIPE, &one, sizeof one);
#endif
#endif
        if (m_active >= 16) {   // (more than a phone or two would ever open)
            reply(c, 503, "Busy", "text/plain", "");
            closeSocket(c);
            continue;
        }
        ++m_active;
        {
            std::lock_guard<std::mutex> lock(m_mutex);
            m_open.push_back(intptr_t(c));
        }
        auto done = std::make_shared<std::atomic<bool>>(false);
        m_connections.push_back({std::thread([this, c, done] {
                                     handle(intptr_t(c));
                                     {
                                         std::lock_guard<std::mutex> lock(m_mutex);
                                         m_open.erase(std::remove(m_open.begin(), m_open.end(), intptr_t(c)), m_open.end());
                                     }
                                     closeSocket(c);
                                     --m_active;
                                     *done = true;
                                 }),
                                 done});
        joinFinished();
    }
}

void RemoteServer::joinFinished() {
    for (auto it = m_connections.begin(); it != m_connections.end();) {
        if (*it->done) {
            if (it->thread.joinable()) it->thread.join();
            it = m_connections.erase(it);
        } else {
            ++it;
        }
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
    std::string query;
    if (const size_t q = path.find('?'); q != std::string::npos) {
        query = path.substr(q + 1);
        path.erase(q);
    }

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
    if (method == "GET" && rest == "/info") {
        std::string info;
        {
            std::lock_guard<std::mutex> lock(m_mutex);
            info = m_info;
        }
        reply(c, 200, "OK", "application/json", info);
        return;
    }
    // the license key, for a paired iPhone or iPad (it checks the key's signature itself)
    if (method == "GET" && rest == "/license") {
        std::string key;
        {
            std::lock_guard<std::mutex> lock(m_mutex);
            key = m_licenseKey;
        }
        if (key.empty()) reply(c, 404, "Not Found", "application/json", "{}");
        else reply(c, 200, "OK", "application/json", nlohmann::json{{"key", key}}.dump());
        return;
    }
    // the picture at a time of the film playing (the app's seeking preview)
    if (method == "GET" && rest.rfind("/thumb/", 0) == 0) {
        std::function<std::string(double)> picture;
        {
            std::lock_guard<std::mutex> lock(m_mutex);
            picture = m_thumbs;
        }
        const std::string jpeg = picture ? picture(std::atof(rest.substr(7).c_str())) : std::string();
        if (jpeg.empty()) reply(c, 404, "Not Found", "text/plain", "");
        else reply(c, 200, "OK", "image/jpeg", jpeg);
        return;
    }
    // a film's picture for the phones' lists (made on a thread the first time: 202, ask again)
    if (method == "GET" && rest.rfind("/poster/", 0) == 0) {
        const std::string key = rest.substr(8), path = libraryPath(key);
        std::function<int(const std::string&, const std::string&, std::string&)> poster;
        {
            std::lock_guard<std::mutex> lock(m_mutex);
            poster = m_posters;
        }
        std::string jpeg;
        const int status = path.empty() || path.find("://") != std::string::npos || !poster ? 404 : poster(key, path, jpeg);
        if (status == 200) reply(c, 200, "OK", "image/jpeg", jpeg);
        else if (status == 202) reply(c, 202, "Accepted", "text/plain", "");
        else reply(c, status == 410 ? 410 : 404, status == 410 ? "Gone" : "Not Found", "text/plain", "");
        return;
    }
    // the subtitle files beside one of its films (its name, then "." and anything: "Film.tr.srt"),
    // for a phone downloading it: {"subs":[{"k","n"}]}, each then served as a file
    if (method == "GET" && rest.rfind("/subs/", 0) == 0) {
        const std::string film = libraryPath(rest.substr(6));
        if (film.empty() || film.find("://") != std::string::npos) {
            reply(c, 404, "Not Found", "text/plain", "");
            return;
        }
        nlohmann::json list = nlohmann::json::array();
        std::error_code ec;
        const std::filesystem::path fp = utf8Path(film);
        const std::string stem = fp.stem().u8string();
        // (a subtitle beside the film: one that is a link to somewhere else on the disk isn't one)
        const std::vector<std::filesystem::path> beside = canonicalOf({utf8String(fp.parent_path())});
        for (const auto& e : std::filesystem::directory_iterator(fp.parent_path(), ec)) {
            if (!e.is_regular_file(ec)) continue;
            if (!linkStaysInside(e.path(), beside)) continue;
            const std::string n = e.path().filename().u8string();
            std::string ext = e.path().extension().u8string();
            for (char& ch : ext) ch = char(std::tolower(static_cast<unsigned char>(ch)));
            if (ext != ".srt" && ext != ".ass" && ext != ".ssa" && ext != ".vtt") continue;
            if (n.size() <= stem.size() || n.compare(0, stem.size(), stem) != 0 || n[stem.size()] != '.') continue;
            const std::string path = e.path().u8string(), key = pathKey(path);
            {
                std::lock_guard<std::mutex> lock(m_mutex);
                m_browseFiles[key] = path;
                if (!beside.empty()) m_checkInside[key] = beside.front().u8string();   // (beside the film)
            }
            list.push_back({{"k", key}, {"n", n}});
        }
        std::fprintf(stderr, "[remote] subtitle files beside %s: %zu\n", fp.filename().u8string().c_str(), list.size());
        reply(c, 200, "OK", "application/json", nlohmann::json{{"subs", list}}.dump(-1, ' ', false, nlohmann::json::error_handler_t::replace));
        return;
    }
    // a shared folder (".../browse": the shared ones; ".../browse/<key>": one of them, or in one)
    if (method == "GET" && (rest == "/browse" || rest.rfind("/browse/", 0) == 0)) {
        m_lastSeenMs = nowMs();
        const std::string json = browse(rest.size() > 8 ? rest.substr(8) : std::string());
        if (json.empty()) reply(c, 404, "Not Found", "text/plain", "");
        else reply(c, 200, "OK", "application/json", json);
        return;
    }
    if (method == "GET" && (rest == "/library" || rest == "/library/lite")) {
        m_lastSeenMs = nowMs();
        std::string library;
        {
            std::lock_guard<std::mutex> lock(m_mutex);
            library = rest == "/library" ? m_library : m_libraryLite;
        }
        reply(c, 200, "OK", "application/json", library);
        return;
    }
    if (method == "GET" && rest == "/recent") {   // (asked by the paired devices every few seconds)
        std::string recent;
        {
            std::lock_guard<std::mutex> lock(m_mutex);
            recent = m_recent;
        }
        reply(c, 200, "OK", "application/json", recent);
        return;
    }
    // "/file/<key>" or "/file/<key>/<its name>" (the name only for the player's title)
    if ((method == "GET" || method == "HEAD") && rest.rfind("/file/", 0) == 0) {
        std::string key = rest.substr(6);
        if (const size_t sl = key.find('/'); sl != std::string::npos) key.erase(sl);
        std::string path;
        if (!listedPath(key, path)) {
            std::fprintf(stderr, "[remote] a listed file leads out of its folder now: refused\n");
            reply(c, 404, "Not Found", "text/plain", "");
            return;
        }
        std::function<std::string(const std::string&)> resolve;
        {
            std::lock_guard<std::mutex> lock(m_mutex);
            resolve = m_resolve;
        }
        if (!path.empty() && resolve) path = resolve(path);
        if (path.empty()) {
            reply(c, 404, "Not Found", "text/plain", "");
            return;
        }
        sendFile(client, path, req.substr(0, headEnd), method == "GET");
        return;
    }
    if (method == "GET" && rest == "/manifest.webmanifest") {
        reply(c, 200, "OK", "application/manifest+json", manifest(appName));
        return;
    }
    if (method == "GET" && rest == "/state") {
        m_lastSeenMs = nowMs();
        // "w=<n>": the number of the state the device has; answered when there is a newer one
        // (at once if there is), or after 10 s with the same. Without it: at once, as before.
        uint64_t has = 0;
        bool wait = false;
        if (const size_t at = ("&" + query).find("&w="); at != std::string::npos) {
            has = std::strtoull(query.c_str() + at + 2, nullptr, 10);
            wait = true;
        }
        std::string state;
        uint64_t ver = 0, libVer = 0, changedMs = 0, waited = 0;
        bool woke = false;
        {
            std::unique_lock<std::mutex> lock(m_mutex);
            if (wait && has == m_stateVer && !m_quit) {
                const uint64_t t0 = nowMs();
                ++m_waiting;
                m_stateCv.wait_for(lock, std::chrono::seconds(10), [&] { return m_quit || m_stateVer != has; });
                --m_waiting;
                waited = nowMs() - t0;
                woke = m_stateVer != has;
            }
            state = m_state;
            ver = m_stateVer;
            libVer = m_libraryVer;
            changedMs = m_stateChangedMs;
        }
        m_lastSeenMs = nowMs();
        // its number, the library's, how long ago it changed ("age", ms) and how long the request
        // waited here ("wt", ms): for the device's logs
        const uint64_t now = nowMs();
        const std::string head = "\"sv\":" + std::to_string(ver) + ",\"lv\":" + std::to_string(libVer) +
                                 ",\"age\":" + std::to_string(changedMs && now > changedMs ? now - changedMs : 0) +
                                 ",\"wt\":" + std::to_string(waited);
        if (state.size() >= 2 && state[0] == '{')
            state = "{" + head + (state.size() > 2 ? "," : "") + state.substr(1);
        if (woke && std::getenv("TOLGA_LINK_DEBUG"))
            std::fprintf(stderr, "[remote] state %llu to a waiting device %llu ms after the change (it waited %llu ms)\n",
                         (unsigned long long)ver, (unsigned long long)(now - changedMs), (unsigned long long)waited);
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
        if (body.size() < length) {   // (the connection ended before the whole command came)
            reply(c, 400, "Bad Request", "text/plain", "");
            return;
        }
        body.resize(length);
        RemoteCommand cmd{formField(body, "c"), formField(body, "v"), formField(body, "p"), formField(body, "d"), formField(body, "o")};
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

namespace {
const char* mediaType(const std::string& path) {
    std::string ext = path.substr(path.find_last_of('.') == std::string::npos ? path.size() : path.find_last_of('.') + 1);
    for (char& ch : ext) ch = char(std::tolower(static_cast<unsigned char>(ch)));
    static const std::pair<const char*, const char*> types[] = {
        {"mp4", "video/mp4"}, {"m4v", "video/mp4"}, {"mov", "video/quicktime"}, {"mkv", "video/x-matroska"},
        {"webm", "video/webm"}, {"avi", "video/x-msvideo"}, {"ts", "video/mp2t"}, {"m2ts", "video/mp2t"},
        {"mpg", "video/mpeg"}, {"mpeg", "video/mpeg"}, {"wmv", "video/x-ms-wmv"}, {"flv", "video/x-flv"},
        {"mp3", "audio/mpeg"}, {"m4a", "audio/mp4"}, {"aac", "audio/aac"}, {"flac", "audio/flac"},
        {"wav", "audio/wav"}, {"ogg", "audio/ogg"}, {"opus", "audio/ogg"},
        {"srt", "text/plain; charset=utf-8"}, {"ass", "text/plain; charset=utf-8"}, {"vtt", "text/vtt"}};
    for (const auto& t : types)
        if (ext == t.first) return t.second;
    return "application/octet-stream";
}

// "Range: bytes=a-b" (also "a-" and "-n") of a file of `size` bytes: false if the header has none
bool parseRange(const std::string& head, uint64_t size, uint64_t& from, uint64_t& to, bool& bad) {
    std::string h = head;
    for (char& ch : h) ch = char(std::tolower(static_cast<unsigned char>(ch)));
    const size_t at = h.find("\r\nrange:");
    bad = false;
    if (at == std::string::npos) return false;
    size_t i = h.find("bytes=", at);
    const size_t eol = h.find("\r\n", at + 2);
    if (i == std::string::npos || (eol != std::string::npos && i > eol)) return false;
    i += 6;
    const std::string spec = h.substr(i, (eol == std::string::npos ? h.size() : eol) - i);
    const size_t dash = spec.find('-');
    if (dash == std::string::npos || spec.find(',') != std::string::npos) return false;   // (several ranges: the whole file)
    const std::string a = spec.substr(0, dash), b = spec.substr(dash + 1);
    if (a.empty()) {   // the last n bytes
        const uint64_t n = std::strtoull(b.c_str(), nullptr, 10);
        if (n == 0) { bad = true; return true; }
        from = n >= size ? 0 : size - n;
        to = size - 1;
    } else {
        from = std::strtoull(a.c_str(), nullptr, 10);
        to = b.empty() ? size - 1 : std::min<uint64_t>(std::strtoull(b.c_str(), nullptr, 10), size - 1);
    }
    bad = size == 0 || from >= size || to < from;
    return true;
}
}  // namespace

void RemoteServer::sendFile(intptr_t client, const std::string& path, const std::string& head, bool body) {
    const socket_t c = socket_t(client);
    std::error_code ec;
    const auto fsPath = utf8Path(path);
    const uint64_t size = std::filesystem::file_size(fsPath, ec);
    std::ifstream in(fsPath, std::ios::binary);
    if (ec || !in) {
        reply(c, 404, "Not Found", "text/plain", "");
        return;
    }
    uint64_t from = 0, to = size ? size - 1 : 0;
    bool bad = false;
    const bool ranged = parseRange(head, size, from, to, bad);
    if (bad) {
        const std::string extra = "Content-Range: bytes */" + std::to_string(size) + "\r\n";
        reply(c, 416, "Range Not Satisfiable", "text/plain", "", extra.c_str());
        return;
    }
    const uint64_t length = size ? to - from + 1 : 0;
    char h[640];
    std::snprintf(h, sizeof h,
                  "HTTP/1.1 %s\r\nContent-Type: %s\r\nContent-Length: %llu\r\nAccept-Ranges: bytes\r\n%s"
                  "Cache-Control: no-store\r\nX-Content-Type-Options: nosniff\r\nConnection: close\r\n\r\n",
                  ranged ? "206 Partial Content" : "200 OK", mediaType(path), (unsigned long long)length,
                  ranged ? ("Content-Range: bytes " + std::to_string(from) + "-" + std::to_string(to) + "/" +
                            std::to_string(size) + "\r\n").c_str()
                         : "");
    sendAll(c, h);
    if (!body || length == 0) return;
    // TOLGA_LINK_DEBUG=1: each piece of a file a device reads, when it began, what it got and how long
    static const bool debug = std::getenv("TOLGA_LINK_DEBUG") != nullptr;
    const uint64_t t0 = nowMs();
    uint64_t left = length;
    struct Note {
        bool on;
        uint64_t t0, from, length;
        const uint64_t& left;
        ~Note() {
            if (on)
                std::fprintf(stderr, "[remote] file bytes %llu+%llu: %llu KB sent in %llu ms%s\n", (unsigned long long)from,
                             (unsigned long long)length, (unsigned long long)((length - left) / 1024),
                             (unsigned long long)(nowMs() - t0), left ? " (the device stopped reading)" : "");
        }
    } note{debug, t0, from, length, left};
    if (debug) std::fprintf(stderr, "[remote] file bytes %llu+%llu: asked\n", (unsigned long long)from, (unsigned long long)length);
    in.seekg(std::streamoff(from));
    std::vector<char> buf(256 * 1024);
    while (left > 0 && !m_quit) {
        in.read(buf.data(), std::streamsize(std::min<uint64_t>(left, buf.size())));
        const std::streamsize got = in.gcount();
        if (got <= 0) break;
        size_t sent = 0;
        while (sent < size_t(got)) {
            const int n = int(::send(c, buf.data() + sent, int(size_t(got) - sent), kSendFlags));
            if (n <= 0) return;   // the phone stopped reading (a seek: it asks again from elsewhere)
            sent += size_t(n);
        }
        left -= uint64_t(got);
        m_lastSeenMs = nowMs();
    }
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
