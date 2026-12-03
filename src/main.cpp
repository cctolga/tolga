// Tolga — a small, good-looking video player.
// libmpv does the playback, SDL3 gives us a window + GL context, Dear ImGui draws the controls.

#include "tolga/AirPlayApi.h"
#include "MpvPlayer.h"
#include "RenderThread.h"
#include "OpenSubtitles.h"
#include "Updater.h"
#include "SubtitleOcr.h"
#include "DurationCache.h"
#include "Thumbnailer.h"
#include "RecentFiles.h"
#include "ResumePositions.h"
#include "VideoSettings.h"
#include "MacWindow.h"
#include "ImageCodec.h"
#include "Subprocess.h"
#include "Ffmpeg.h"
#include "WindowChrome.h"

#include <imgui.h>
#include "DefaultApp.h"
#include "I18n.h"
#include "Overlay.h"
#include "Paths.h"
#include "Keymap.h"
#include "Dlna.h"
#include "SingleInstance.h"
#include "RemoteServer.h"
#include "GivenTitles.h"
#include <nlohmann/json.hpp>

#include <SDL3/SDL.h>
#include <SDL3/SDL_opengl.h>
#ifdef _WIN32
#include <SDL3/SDL_main.h>  // WinMain -> main, with UTF-8 arguments
#endif

#include <algorithm>
#include <iterator>
#include <filesystem>
#include <regex>
#include <cmath>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <sstream>
#include <tuple>
#include <fstream>
#include <functional>
#include <string>
#include <map>
#include <vector>
#include <atomic>
#include <condition_variable>
#include <mutex>
#include <thread>
#include <memory>
#ifdef __linux__
#include <unistd.h>  // (getuid: where GVfs puts a shared folder)
#include <spawn.h>
#include <sys/wait.h>
extern char** environ;
#endif

#ifndef _WIN32
#include <csignal>
#endif

namespace {

// TOLGA_TRACE=1: timing of the start-up and slow frames, written to /tmp/tolga-trace.log
// (for "the window appears late" kind of problems; macOS: open --env TOLGA_TRACE=1 -a ...)
FILE* g_trace = nullptr;
Uint64 g_traceStart = 0;
void trace(const char* fmt, ...) {
    if (!g_trace) return;
    char msg[256];
    va_list ap;
    va_start(ap, fmt);
    std::vsnprintf(msg, sizeof msg, fmt, ap);
    va_end(ap);
    std::fprintf(g_trace, "%9.1f ms  %s\n", (SDL_GetTicksNS() - g_traceStart) / 1e6, msg);
    std::fflush(g_trace);
}

// When the graphics driver can't give OpenGL 2.1. The Microsoft Store version can't run on
// Intel graphics from before 2012 even where the installer's copy does: Windows treats a
// packaged app as a Windows 10 one, and those old drivers refuse to load into such programs.
std::string oldGraphicsMessage() {
    std::string msg = T("Tolga Player needs OpenGL 2.1 or newer, and the graphics driver of this computer doesn't provide it.");
    if (defaultapp::packaged())
        msg = msg + "\n\n" + T("This Microsoft Store version can't use older graphics drivers like this one. The installer from cctolga.github.io/tolga works on this computer.");
    return msg;
}

std::string readTextFile(const std::string& path) {
    std::ifstream f(utf8Path(path), std::ios::binary);
    if (!f) return {};
    std::stringstream ss;
    ss << f.rdbuf();
    return ss.str();
}

// Redraws during a live window resize: macOS runs its own loop then, and SDL reports the new
// size only through event watchers (SDL_EVENT_WINDOW_EXPOSED with data1 = 1).
bool SDLCALL liveResizeWatch(void* userdata, SDL_Event* event) {
    if (event->type == SDL_EVENT_WINDOW_EXPOSED && event->window.data1 == 1)
        (*static_cast<std::function<void()>*>(userdata))();
    return true;
}

// Stands in for the AirPlay module in builds without it: no receivers, never casting.
class NoAirPlay final : public AirPlay {
public:
    void start() override {}
    void refresh() override {}
    std::vector<AirPlayTarget> devices() const override { return {}; }
    bool searching() const override { return false; }
    bool canCast(const std::string&, const std::vector<CastTrack>&, std::string& reason) const override {
        reason = T("AirPlay is part of the official Tolga Player app.");
        return false;
    }
    void startCast(const std::string&, const std::string&, double, double, const std::vector<CastTrack>&,
                   double) override {}
    double stopCast() override { return 0.0; }
    void submitPin(const std::string&) override {}
    void setPaused(bool) override {}
    void seek(double) override {}
    void selectAudio(int64_t) override {}
    void selectSubtitle(int64_t) override {}
    CastStatus status() const override { return {}; }
    LicenseInfo license() const override { return {}; }
    bool castingAllowed() const override { return false; }
    bool activate(const std::string&, std::string& error) override {
        error = T("This build has no AirPlay.");
        return false;
    }
    void shutdown() override {}
};

Uint32 g_wakeEvent = 0;  // pushed by mpv threads (new frame / new events)
Uint32 g_aboutEvent = 0;  // "About Tolga Player" in the macOS app menu
std::atomic<uint64_t> g_coverGen{0}, g_coverShown{~0ull};  // Control Center's poster: for which video
// a sound file's cover found online (iTunes): the picture the TV shows when the file has none
struct MusicCover { std::string forPath, file, codec; std::string askedFor; bool answered = false; };
std::mutex g_musicCoverMutex;
MusicCover g_musicCover;
std::function<void(int, double)> g_mediaHandler;  // (set in main, where the player is)
Uint32 g_mediaEvent = 0;  // a media key / Now Playing command (macOS): code = MediaCommand, data1 = ms
Uint32 g_openEvent = 0;  // pushed by the file dialog callback (data1 = strdup'ed path,
                         // code 0 = open video, 1 = subtitle, 2 = add to the playlist)

// Wakes the main loop. Called from other threads (mpv's video thread, AirPlay, downloads).
// They must not push the SDL event themselves: SDL_PushEvent takes SDL's event-watch lock,
// and while the window is being resized the main thread holds that lock while it waits in
// mpv_render_context_render for mpv's video thread. If that video thread then pushed the
// event itself, each would wait for the other forever (sound kept playing, picture and app
// hung). So callers only raise a flag, and this small thread does the pushing; if it has to
// wait for the lock, nobody else does.
class Waker {
public:
    void start() { m_thread = std::thread([this] { run(); }); }
    void stop() {
        if (!m_thread.joinable()) return;
        {
            std::lock_guard<std::mutex> lock(m_mutex);
            m_quit = true;
        }
        m_cv.notify_one();
        if (m_thread.joinable()) m_thread.join();
    }
    ~Waker() { stop(); }
    void wake() {
        if (m_pending.exchange(true)) return;  // a wake-up is already on its way
        { std::lock_guard<std::mutex> lock(m_mutex); }  // the thread is waiting or will see the flag
        m_cv.notify_one();
    }

private:
    void run() {
        std::unique_lock<std::mutex> lock(m_mutex);
        while (!m_quit) {
            m_cv.wait(lock, [this] { return m_quit || m_pending.load(); });
            if (m_quit) break;
            m_pending = false;  // cleared first: a wake during the push sends another event
            lock.unlock();
            SDL_Event e{};
            e.type = g_wakeEvent;
            SDL_PushEvent(&e);
            macWakeMain();  // (macOS: the main thread waits in its run loop, see macWaitForEvents)
            lock.lock();
        }
    }
    std::thread m_thread;
    std::mutex m_mutex;
    std::condition_variable m_cv;
    std::atomic<bool> m_pending{false};
    bool m_quit = false;
};
// Never destroyed: a thread still running as the program ends (a cover being read, a check of
// a file on the network) may wake it then; stop() is called at the end of main.
Waker& g_waker = *new Waker;

void pushWake() {
    g_waker.wake();
}

void onFileDialog(void* kind, const char* const* files, int) {
    if (!files || !files[0]) return;  // cancelled or error
    const int code = int(reinterpret_cast<intptr_t>(kind));
    for (int i = 0; files[i]; ++i) {
        SDL_Event e{};
        e.type = g_openEvent;
        // several videos picked with "Open": the first replaces what plays, the rest are added
        e.user.code = (code == 0 && i > 0) ? 2 : code;
        e.user.data1 = SDL_strdup(files[i]);
        SDL_PushEvent(&e);
        if (code == 1) break;
    }
    macWakeMain();
}

bool isSoundFile(const PlayerState& st);
// A sound file whose cover is still being looked up: sending it to the TV waits a little (the
// cover is given only when casting starts; sent at once, the TV went without it now and then).
bool musicCoverPending(const PlayerState& st) {
    if (st.idle || !isSoundFile(st)) return false;
    bool own = false;
    for (const Track& t : st.tracks) own |= t.type == "video";
    if (own) return false;  // its own picture goes to the TV
    std::lock_guard<std::mutex> lock(g_musicCoverMutex);
    return !(g_musicCover.askedFor == st.path && g_musicCover.answered);
}

// ---- the next episodes: the other videos (or songs) of a folder, in name order
// "Show 2" before "Show 10": runs of digits are compared as numbers, letters without case
static bool naturalLess(const std::string& a, const std::string& b) {
    size_t i = 0, j = 0;
    auto digit = [](char c) { return c >= '0' && c <= '9'; };
    while (i < a.size() && j < b.size()) {
        if (digit(a[i]) && digit(b[j])) {
            size_t ie = i, je = j;
            while (ie < a.size() && digit(a[ie])) ++ie;
            while (je < b.size() && digit(b[je])) ++je;
            size_t is = i, js = j;  // (leading zeros don't count: 02 = 2)
            while (is + 1 < ie && a[is] == '0') ++is;
            while (js + 1 < je && b[js] == '0') ++js;
            if (ie - is != je - js) return ie - is < je - js;
            if (const int c = a.compare(is, ie - is, b, js, je - js)) return c < 0;
            i = ie;
            j = je;
        } else {
            const int ca = std::tolower(static_cast<unsigned char>(a[i]));
            const int cb = std::tolower(static_cast<unsigned char>(b[j]));
            if (ca != cb) return ca < cb;
            ++i;
            ++j;
        }
    }
    return a.size() - i < b.size() - j;
}

// 1 = a video, 2 = a sound file, 0 = something else (by the name's extension)
static int mediaKind(const std::string& path) {
    const size_t dot = path.find_last_of('.');
    const size_t slash = path.find_last_of("/\\");
    if (dot == std::string::npos || (slash != std::string::npos && slash > dot)) return 0;
    std::string ext = path.substr(dot + 1);
    for (char& c : ext) c = char(std::tolower(static_cast<unsigned char>(c)));
    static const char* const videos[] = {"mkv", "mp4", "m4v", "avi", "mov", "wmv", "webm", "flv", "ts", "m2ts",
                                         "mts", "mpg", "mpeg", "vob", "ogv", "3gp", "rmvb", "divx", "asf"};
    static const char* const sounds[] = {"mp3", "flac", "m4a", "aac", "wav", "ogg", "opus", "wma", "aiff", "aif",
                                         "ape", "wv", "mka", "alac"};
    for (const char* v : videos) if (ext == v) return 1;
    for (const char* v : sounds) if (ext == v) return 2;
    return 0;
}

// The files of the same kind that come after this one in its folder (name order)
static std::vector<std::string> laterInFolder(const std::string& path) {
    std::vector<std::string> out;
    const int kind = mediaKind(path);
    if (kind == 0 || path.find("://") != std::string::npos) return out;
    const std::filesystem::path me = utf8Path(path);
    std::vector<std::pair<std::string, std::string>> files;  // name, path
    std::error_code ec;
    for (auto it = std::filesystem::directory_iterator(me.parent_path(), ec);
         !ec && it != std::filesystem::directory_iterator(); it.increment(ec)) {
        std::error_code fe;
        if (!it->is_regular_file(fe)) continue;
        const std::string name = utf8String(it->path().filename());
        if (name.empty() || name[0] == '.') continue;  // (hidden, and the Mac's "._" files on other disks)
        if (mediaKind(name) != kind) continue;
        files.emplace_back(name, utf8String(it->path()));
        if (files.size() >= 3000) break;
    }
    std::sort(files.begin(), files.end(), [](const auto& x, const auto& y) { return naturalLess(x.first, y.first); });
    const std::string myName = utf8String(me.filename());
    bool after = false;
    for (const auto& f : files) {
        if (after) out.push_back(f.second);
        else if (f.first == myName) after = true;
        if (out.size() >= 300) break;
    }
    return out;
}

// ---- subtitles found on their own: does the video already have some in this language?
// ("tr" as OpenSubtitles writes it; a file's own tracks say "tur", the bibliographic "ger"...)
static bool hasSubtitleIn(const PlayerState& st, const std::string& lang) {
    static const std::map<std::string, std::vector<std::string>> kThree = {
        {"tr", {"tur"}}, {"en", {"eng"}}, {"de", {"ger", "deu"}}, {"fr", {"fre", "fra"}}, {"es", {"spa"}},
        {"it", {"ita"}}, {"ru", {"rus"}}, {"pt", {"por"}}, {"nl", {"dut", "nld"}}, {"pl", {"pol"}},
        {"ja", {"jpn"}}, {"ko", {"kor"}}, {"zh", {"chi", "zho"}}, {"ar", {"ara"}}, {"el", {"gre", "ell"}},
        {"sv", {"swe"}}, {"da", {"dan"}}, {"fi", {"fin"}}, {"no", {"nor", "nob"}}, {"cs", {"cze", "ces"}},
        {"hu", {"hun"}}, {"ro", {"rum", "ron"}}, {"bg", {"bul"}}, {"he", {"heb"}}, {"fa", {"per", "fas"}},
        {"uk", {"ukr"}}, {"az", {"aze"}}};
    std::string want = lang.substr(0, lang.find('-'));  // "pt-br" -> "pt"
    for (char& c : want) c = char(std::tolower(static_cast<unsigned char>(c)));
    for (const Track& t : st.tracks) {
        if (t.type != "sub") continue;
        std::string l = t.lang.substr(0, t.lang.find('-'));
        for (char& c : l) c = char(std::tolower(static_cast<unsigned char>(c)));
        if (l.empty()) return true;  // a subtitle in a language it doesn't say: take it as wanted
        if (l == want) return true;
        if (auto it = kThree.find(want); it != kThree.end())
            for (const std::string& three : it->second)
                if (l == three) return true;
    }
    return false;
}

// no moving picture: only sound (perhaps with a cover picture)
bool isSoundFile(const PlayerState& st) {
    for (const Track& t : st.tracks)
        if (t.type == "video" && t.codec != "mjpeg" && t.codec != "png" && t.codec != "bmp" && t.codec != "gif" &&
            t.codec != "webp")
            return false;
    return std::any_of(st.tracks.begin(), st.tracks.end(), [](const Track& t) { return t.type == "audio"; });
}

// A sound file's own lyrics, when they carry their times ("[01:23.45] ..." lines, as an .lrc):
// written to a .lrc in the temporary folder and added as a subtitle, so they scroll with the
// song here and on the TV. Not when an .lrc file next to it was loaded already. Lyrics without
// times aren't shown (there is no telling when each line is sung).
void addEmbeddedLyrics(MpvPlayer& player, const PlayerState& st) {
    for (const Track& t : st.tracks)
        if (t.type == "sub") return;  // its own .lrc (or other subtitles) already
    static const std::regex timed(R"(\[\d{1,3}:\d{2}([.:]\d{1,3})?\])");
    for (const auto& [key, value] : player.metadata()) {
        std::string k = key;
        for (char& c : k) c = char(std::tolower((unsigned char)c));
        const bool lyrics = k.rfind("lyrics", 0) == 0 || k == "unsyncedlyrics" || k == "uslt" || k == "syncedlyrics";
        if (!lyrics || !std::regex_search(value, timed)) continue;
        uint64_t h = 1469598103934665603ull;  // FNV-1a of the file's path
        for (const unsigned char c : st.path) h = (h ^ c) * 1099511628211ull;
        char name[48];
        std::snprintf(name, sizeof name, "tolga-lyrics-%016llx.lrc", (unsigned long long)h);
        const std::filesystem::path file = std::filesystem::temp_directory_path() / name;
        {
            std::ofstream out(file, std::ios::binary | std::ios::trunc);
            out << value;
            if (!out) return;
        }
        player.addSubtitle(utf8String(file), T("Lyrics"));
        return;
    }
}

// The glow's colors from a cover: the most colorful of its areas (a 6 x 6 grid), lifted a
// little, those too alike dropped; at most 4.
std::vector<ImVec4> coverPalette(const std::vector<uint8_t>& rgba, int w, int h) {
    struct C { float r, g, b, score; };
    std::vector<C> cells;
    const int n = 6;
    for (int gy = 0; gy < n; ++gy)
        for (int gx = 0; gx < n; ++gx) {
            double r = 0, g = 0, b = 0;
            int k = 0;
            for (int y = gy * h / n; y < (gy + 1) * h / n; y += 2)
                for (int x = gx * w / n; x < (gx + 1) * w / n; x += 2) {
                    const uint8_t* p = &rgba[(size_t(y) * w + x) * 4];
                    r += p[0]; g += p[1]; b += p[2];
                    ++k;
                }
            if (!k) continue;
            C c{float(r / k / 255), float(g / k / 255), float(b / k / 255), 0};
            const float mx = std::max({c.r, c.g, c.b}), mn = std::min({c.r, c.g, c.b});
            c.score = (mx - mn) * (0.3f + mx);  // colorful and not dark
            cells.push_back(c);
        }
    std::sort(cells.begin(), cells.end(), [](const C& a, const C& b) { return a.score > b.score; });
    std::vector<ImVec4> out;
    for (const C& c : cells) {
        bool alike = false;
        for (const ImVec4& o : out)
            alike |= std::abs(o.x - c.r) + std::abs(o.y - c.g) + std::abs(o.z - c.b) < 0.35f;
        if (alike) continue;
        const float mx = std::max({c.r, c.g, c.b, 0.01f}), lift = std::min(1.0f / mx, 1.6f);
        out.push_back({std::min(1.0f, c.r * lift), std::min(1.0f, c.g * lift), std::min(1.0f, c.b * lift), 1});
        if (out.size() == 4) break;
    }
    return out;
}

// A sound file's own cover, as a JPEG from ffmpeg ("" if none); on the caller's thread. (JPEG:
// the Windows ffmpeg we ship has no zlib, so no PNG.)
std::string embeddedCover(const std::string& path) {
    const std::string ffmpeg = findFfmpeg();
    if (ffmpeg.empty()) return {};
    tolga_sub::Process proc;
    if (!proc.start({ffmpeg, "-nostdin", "-hide_banner", "-loglevel", "error", "-i", path, "-map", "0:v:0",
                     "-frames:v", "1", "-vf", "scale='min(800,iw)':-2", "-c:v", "mjpeg", "-q:v", "2", "-f", "image2pipe",
                     "-"}))
        return {};
    std::string png;
    char buf[65536];
    for (;;) {
        const long n = proc.read(buf, sizeof buf, 5000);
        if (n == 0) break;
        if (n > 0) png.append(buf, size_t(n));
    }
    return proc.wait() == 0 ? png : std::string();
}

// ---- web pages with a video (YouTube...): yt-dlp, when it is installed, finds the streams
// (mpv's own way to it needs Lua, which our libmpv is built without)
static std::string findYtDlp() {
#ifdef _WIN32
    const char* names[] = {"yt-dlp.exe"};
    const char sep = ';';
#else
    const char* names[] = {"yt-dlp"};
    const char sep = ':';
#endif
    std::vector<std::string> dirs;
    if (const char* path = std::getenv("PATH")) {
        std::stringstream ss(path);
        for (std::string d; std::getline(ss, d, sep);) if (!d.empty()) dirs.push_back(d);
    }
    // (an app started from the Dock or Finder gets a short PATH)
    for (const char* d : {"/opt/homebrew/bin", "/usr/local/bin", "/usr/bin"}) dirs.push_back(d);
#ifdef _WIN32
    if (const char* home = std::getenv("LOCALAPPDATA")) dirs.push_back(std::string(home) + "\\Microsoft\\WinGet\\Links");
#else
    if (const char* home = std::getenv("HOME")) dirs.push_back(std::string(home) + "/.local/bin");
#endif
    for (const std::string& d : dirs)
        for (const char* n : names) {
            std::error_code ec;
            const std::filesystem::path p = utf8Path(d) / n;
            if (std::filesystem::is_regular_file(p, ec)) return utf8String(p);
        }
    return {};
}

// a page, not a video file: its address is given to yt-dlp
static bool isVideoPage(const std::string& url) {
    std::string u = url;
    for (char& c : u) c = char(std::tolower(static_cast<unsigned char>(c)));
    for (const char* site : {"youtube.com/", "youtu.be/", "vimeo.com/", "dailymotion.com/", "twitch.tv/", "x.com/",
                             "twitter.com/", "instagram.com/", "tiktok.com/", "facebook.com/", "soundcloud.com/"})
        if (u.find(site) != std::string::npos) return true;
    return false;
}

struct PageStreams {
    std::mutex m;
    bool done = false;
    std::string page, title, video, audio, error;
    std::string manifest;  // the page's HLS (picture and sound together): what the Apple TV is sent
};
// the HLS address to send to the TV instead of a page video's two streams (by the video stream's address)
std::map<std::string, std::string> g_castUrlFor;

// The last playlist (2 videos or more), kept so the idle screen can offer to continue it:
// last-playlist.txt in the config folder, the index it was at, then a path per line.
struct LastPlaylist {
    int pos = -1;
    std::vector<std::string> paths;
};
LastPlaylist loadLastPlaylist(const std::string& configDir) {
    LastPlaylist out;
    std::ifstream in(utf8Path(configDir + "last-playlist.txt"));
    std::string line;
    if (!std::getline(in, line)) return out;
    out.pos = std::atoi(line.c_str());
    while (std::getline(in, line))
        if (!line.empty()) out.paths.push_back(line);
    // files gone since (deleted, moved, a disk not plugged in) are left out
    int pos = out.pos;
    std::vector<std::string> kept;
    for (size_t i = 0; i < out.paths.size(); ++i) {
        std::error_code ec;
        const bool url = out.paths[i].find("://") != std::string::npos;
        if (url || std::filesystem::exists(utf8Path(out.paths[i]), ec)) kept.push_back(out.paths[i]);
        else if (int(i) < out.pos) --pos;
    }
    out.paths = kept;
    out.pos = out.paths.empty() ? -1 : std::clamp(pos, 0, int(out.paths.size()) - 1);
    if (out.paths.size() < 2) out = {};
    return out;
}
void saveLastPlaylist(const std::string& configDir, const LastPlaylist& l) {
    std::ofstream out(utf8Path(configDir + "last-playlist.txt"), std::ios::trunc);
    out << l.pos << '\n';
    for (const std::string& p : l.paths) out << p << '\n';
}

// The tracks as the AirPlay module gets them. A sound file without a picture of its own gets the
// cover found online as an extra picture "track" (a file of its own), for the TV to show.
std::vector<CastTrack> castTracksOf(const PlayerState& st) {
    std::vector<CastTrack> tracks;
    bool picture = false;
    for (const Track& t : st.tracks) {
        tracks.push_back({t.id, t.type, t.ffIndex, t.codec, t.lang, t.title, t.externalFile, t.selected});
        tracks.back().channels = t.channels;
        picture |= t.type == "video";
    }
    if (!picture && isSoundFile(st)) {
        std::lock_guard<std::mutex> lock(g_musicCoverMutex);
        if (g_musicCover.forPath == st.path && !g_musicCover.file.empty())
            tracks.push_back({0, "video", -1, g_musicCover.codec, "", "", g_musicCover.file, false});
    }
    return tracks;
}

bool isSubtitleFile(const std::string& path) {
    const auto dot = path.find_last_of('.');
    if (dot == std::string::npos) return false;
    std::string ext = path.substr(dot + 1);
    for (char& c : ext) c = char(SDL_tolower(c));
    return ext == "srt" || ext == "ass" || ext == "ssa" || ext == "vtt" || ext == "sub" || ext == "sup";
}

void showSubtitleDialog(SDL_Window* window) {
    static const SDL_DialogFileFilter filters[] = {
        {T("Subtitles"), "srt;ass;ssa;vtt;sub;sup"},
        {T("All files"), "*"},
    };
    SDL_ShowOpenFileDialog(onFileDialog, reinterpret_cast<void*>(intptr_t(1)), window, filters, 2, nullptr, false);
}

void showOpenDialog(SDL_Window* window, bool add = false, const char* folder = nullptr) {
    static const SDL_DialogFileFilter filters[] = {
        {T("Videos, music and playlists"),
         "mkv;mp4;m4v;mov;avi;webm;wmv;flv;ts;m2ts;mts;mpg;mpeg;vob;ogv;3gp;"
         "mp3;flac;m4a;aac;wav;ogg;opus;wma;aiff;aif;ape;wv;mka;"
         "m3u;m3u8;pls;cue"},
        {T("All files"), "*"},
    };
    SDL_ShowOpenFileDialog(onFileDialog, reinterpret_cast<void*>(intptr_t(add ? 2 : 0)), window, filters, 2,
                           folder, true);
}

// Resize the window to the video's aspect ratio, fitting within 75% of the screen.
// How much bigger the controls are drawn than at 100 %: Windows and X11 report window sizes in
// pixels and leave scaling to the app (150 %, 200 % in the display settings). macOS and Wayland
// already work in points, so there it is 1.
float uiScale(SDL_Window* window) {
#ifdef __APPLE__
    (void)window;
    return 1.0f;
#else
    const float display = SDL_GetWindowDisplayScale(window), density = SDL_GetWindowPixelDensity(window);
    if (display <= 0 || density <= 0) return 1.0f;
    return std::clamp(display / density, 1.0f, 4.0f);
#endif
}

void fitWindowToVideo(SDL_Window* window, int vw, int vh) {
    if (vw <= 0 || vh <= 0) return;
    if (SDL_GetWindowFlags(window) & SDL_WINDOW_FULLSCREEN) return;
    SDL_Rect usable;
    if (!SDL_GetDisplayUsableBounds(SDL_GetDisplayForWindow(window), &usable)) return;

    // dwidth/dheight are in video pixels; on Retina one window point is several pixels,
    // so we just fit by aspect ratio within the usable area.
    // (Windows at 200 %: a video pixel is two screen pixels, as on a Retina Mac)
    const float ui = uiScale(window);
    const float maxW = usable.w * 0.75f, maxH = usable.h * 0.75f;
    const float scale = std::min({maxW / (vw * ui), maxH / (vh * ui), 1.0f}) * ui;
    const int w = std::max(int(480 * ui), int(vw * scale));
    const int h = std::max(int(270 * ui), int(w * float(vh) / vw));

    SDL_SetWindowSize(window, w, h);
    chrome::keepAspect(window, float(vw) / vh);
    SDL_SetWindowPosition(window, usable.x + (usable.w - w) / 2, usable.y + (usable.h - h) / 2);
}

}  // namespace

// "audio:1 audio:2 sub:3 ..." - changes when tracks are added (e.g. a subtitle file)
static std::string trackSignature(const PlayerState& st) {
    std::string sig;
    // (with the file: mpv may give a subtitle added after another was taken off the same ID)
    for (const Track& t : st.tracks) sig += t.type + ":" + std::to_string(t.id) + ":" + t.externalFile + " ";
    return sig;
}

static int64_t selectedTrack(const PlayerState& st, const char* type) {
    // a hidden primary subtitle counts as "off" (that is what the TV should show)
    if (std::strcmp(type, "sub") == 0 && !st.subVisible) return -1;
    for (const Track& t : st.tracks)
        if (t.type == type && t.selected) return t.id;
    return -1;
}

// What the TV shows for the subtitle `sid` chosen here. The Apple TV shows only text subtitles:
// a picture one (DVD, Blu-ray PGS) stands for a text one in the same language when the file has
// one (forced for forced), and for none otherwise.
static int64_t tvSubtitleFor(const PlayerState& st, int64_t sid) {
    const Track* chosen = nullptr;
    for (const Track& t : st.tracks)
        if (t.type == "sub" && t.id == sid) chosen = &t;
    if (!chosen || isTextSubtitle(*chosen)) return sid;
    if (chosen->lang.empty()) return -1;
    for (const Track& t : st.tracks)
        if (t.type == "sub" && isTextSubtitle(t) && t.lang == chosen->lang && t.forced == chosen->forced) return t.id;
    return -1;
}

int main(int argc, char** argv) {
    g_traceStart = SDL_GetTicksNS();
    if (const char* t = std::getenv("TOLGA_TRACE"); t && *t && *t != '0') {
        g_trace = std::fopen(utf8String(std::filesystem::temp_directory_path() / "tolga-trace.log").c_str(), "w");
        trace("main, %d argument(s)%s%s", argc - 1, argc > 1 ? ": " : "", argc > 1 ? argv[1] : "");
    }
#ifndef _WIN32
    // A TV closing its connection mid-write must not kill the app.
    std::signal(SIGPIPE, SIG_IGN);
#endif
    // name + id for the desktop: on Linux the id is the Wayland app id / X11 window class,
    // which ties the window to app.tolga.player.desktop (icon, name in the dock)
    SDL_SetAppMetadata("Tolga Player", TOLGA_VERSION, "app.tolga.player");
    if (!SDL_Init(SDL_INIT_VIDEO)) {
        std::fprintf(stderr, "SDL_Init failed: %s\n", SDL_GetError());
        return 1;
    }
    i18n::init();  // the language of the user interface, from the system
    trace("SDL_Init done");
    g_wakeEvent = SDL_RegisterEvents(4);
    g_openEvent = g_wakeEvent + 1;
    g_aboutEvent = g_wakeEvent + 2;
    g_mediaEvent = g_wakeEvent + 3;
    g_waker.start();
#ifndef __APPLE__
    // One Tolga Player at a time (a Mac's system does this itself): a video opened from the file
    // manager while one runs goes to that one, which comes to the front
    {
        std::vector<std::string> files;
        for (int i = 1; i < argc; ++i) {
            std::string a = argv[i];
            if (a.empty() || a[0] == '-') continue;
            if (a.find("://") == std::string::npos) {
                std::error_code ec;
                const std::filesystem::path abs = std::filesystem::absolute(utf8Path(a), ec);
                if (!ec) a = utf8String(abs);
            }
            files.push_back(a);
        }
        if (single::forwardToRunning(files)) {
            trace("handed %zu file(s) to the Tolga Player that runs", files.size());
            SDL_Quit();
            return 0;
        }
        single::listen([](const std::vector<std::string>& got) {
            for (size_t i = 0; i < got.size(); ++i) {
                SDL_Event e{};
                e.type = g_openEvent;
                e.user.code = i == 0 ? 0 : 2;  // the first plays, the others join the playlist
                e.user.data1 = SDL_strdup(got[i].c_str());
                SDL_PushEvent(&e);
            }
            SDL_Event front{};
            front.type = g_openEvent;
            front.user.code = 3;  // then the window to the front
            SDL_PushEvent(&front);
        });
    }
#endif

    // OpenGL: the newest of these that the graphics driver gives us. macOS only gives a modern GL
    // with a 3.2+ core, forward-compatible profile; older PCs (e.g. Intel graphics before 2011)
    // only have OpenGL 2.1, which mpv and the controls can use too.
    struct GlVersion { int major, minor, profile, flags; const char* glsl; };
#ifdef __APPLE__
    const GlVersion glVersions[] = {
        {3, 2, SDL_GL_CONTEXT_PROFILE_CORE, SDL_GL_CONTEXT_FORWARD_COMPATIBLE_FLAG, "#version 150"}};
#else
    const GlVersion glVersions[] = {{3, 2, SDL_GL_CONTEXT_PROFILE_CORE, 0, "#version 150"},
                                    {3, 0, 0, 0, "#version 130"},
                                    {2, 1, 0, 0, "#version 120"}};
#endif
    SDL_Window* window = nullptr;
    SDL_GLContext gl = nullptr;
    const char* glslVersion = nullptr;
    std::string glError;
    // Linux draws its own frame; a transparent window lets it round the corners. If no GL
    // config with alpha is there, the same again without (square corners).
    for (int pass = 0; pass < 2 && !gl; ++pass) {
    const bool transparent = chrome::customFrame() && pass == 0;
    if (pass == 1 && !chrome::customFrame()) break;
    for (const GlVersion& v : glVersions) {
        SDL_GL_ResetAttributes();
        SDL_GL_SetAttribute(SDL_GL_CONTEXT_MAJOR_VERSION, v.major);
        SDL_GL_SetAttribute(SDL_GL_CONTEXT_MINOR_VERSION, v.minor);
        SDL_GL_SetAttribute(SDL_GL_CONTEXT_PROFILE_MASK, v.profile);
        SDL_GL_SetAttribute(SDL_GL_CONTEXT_FLAGS, v.flags);
        SDL_GL_SetAttribute(SDL_GL_DOUBLEBUFFER, 1);
        if (transparent) SDL_GL_SetAttribute(SDL_GL_ALPHA_SIZE, 8);
        // a new window each time: on EGL the window's config is tied to the context type
        window = SDL_CreateWindow("Tolga Player", 960, 540,
            SDL_WINDOW_OPENGL | SDL_WINDOW_RESIZABLE | SDL_WINDOW_HIGH_PIXEL_DENSITY | SDL_WINDOW_HIDDEN |
                chrome::windowFlags(transparent));
        if (!window) {
            std::fprintf(stderr, "SDL_CreateWindow failed: %s\n", SDL_GetError());
            return 1;
        }
        gl = SDL_GL_CreateContext(window);
        if (gl) {
            glslVersion = v.glsl;
            if (const float ui = uiScale(window); ui > 1.01f)  // the first size in points, as on macOS
                SDL_SetWindowSize(window, int(960 * ui), int(540 * ui));
            break;
        }
        glError += "\n  OpenGL " + std::to_string(v.major) + "." + std::to_string(v.minor) + ": " + SDL_GetError();
        SDL_DestroyWindow(window);
        window = nullptr;
    }
    }
#ifndef __APPLE__
    // the window's own icon (Windows / Linux taskbars): the one built in, not whatever the system
    // kept from an older version
    if (window) {
        static const uint8_t kIcon[] = {
#include "AppIcon.inc"
        };
        std::vector<uint8_t> px;
        int iw = 0, ih = 0;
        if (decodeImage(kIcon, sizeof kIcon, px, iw, ih)) {
            if (SDL_Surface* icon = SDL_CreateSurfaceFrom(iw, ih, SDL_PIXELFORMAT_RGBA32, px.data(), iw * 4)) {
                SDL_SetWindowIcon(window, icon);
                SDL_DestroySurface(icon);
            }
        }
    }
#endif
    if (!gl) {
        std::fprintf(stderr, "Could not create an OpenGL context (Tolga Player needs OpenGL 2.1 or newer):%s\n",
                     glError.c_str());
        SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_ERROR, "Tolga Player",
            oldGraphicsMessage().c_str(),
            nullptr);
        return 1;
    }
    SDL_GL_MakeCurrent(window, gl);
    // What the driver really gave: on Windows SDL hands back an old-style context, without an
    // error, when the driver can't make the 3.x one asked for (Intel graphics before 2011 have
    // OpenGL 2.1 there). The shaders of the controls must then be GLSL 1.20.
    {
        const char* version = reinterpret_cast<const char*>(glGetString(GL_VERSION));
        const char* renderer = reinterpret_cast<const char*>(glGetString(GL_RENDERER));
        trace("OpenGL %s, %s", version ? version : "?", renderer ? renderer : "?");
        int major = 0, minor = 0;
        if (version) std::sscanf(version, "%d.%d", &major, &minor);
        const int got = major * 10 + minor;
        if (got > 0 && got < 21) {
            std::fprintf(stderr, "OpenGL %s is too old (Tolga Player needs 2.1 or newer)\n", version);
            SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_ERROR, "Tolga Player",
                oldGraphicsMessage().c_str(),
                window);
            return 1;
        }
        if (got > 0 && got < 30) glslVersion = "#version 120";
        else if (got > 0 && got < 32 && std::strcmp(glslVersion, "#version 150") == 0) glslVersion = "#version 130";
    }
    chrome::setup(window, Overlay::kChromeH, 3 * Overlay::kChromeButtonW + 4);  // + the gap at the right edge
    trace("window + OpenGL context ready (%s)", glslVersion);
    SDL_SetWindowMinimumSize(window, 480, 270);
    macSetupWindow(window);  // transparent title bar over the video (macOS only)
    macHookAboutMenu([] {
        SDL_Event ev{};
        ev.type = g_aboutEvent;
        SDL_PushEvent(&ev);
    });
    macMediaStart([](int command, double value) {
        SDL_Event ev{};
        ev.type = g_mediaEvent;
        ev.user.code = command;
        ev.user.data1 = reinterpret_cast<void*>(intptr_t(std::llround(value * 1000.0)));
        if (g_mediaHandler) g_mediaHandler(command, value);  // (on the main thread: right away)
        else SDL_PushEvent(&ev);
        g_waker.wake();  // the controls drawn again (once the loop runs)
    });

    SDL_ShowWindow(window);
    macBringToFront(window);
    trace("SDL_ShowWindow");

    MpvPlayer player;
    if (!player.init(pushWake)) {
        // say so instead of vanishing (a windowed app on Windows has no terminal for stderr)
        trace("mpv failed: %s", player.initError().c_str());
        const std::string msg = oldGraphicsMessage() +
                                "\n\n" + player.initError();
        SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_ERROR, "Tolga Player", msg.c_str(), window);
        return 1;
    }
    if (std::strcmp(glslVersion, "#version 120") == 0) {
        player.useLightRendering();
        // Graphics this old decode in hardware, but mpv must copy every picture back for
        // OpenGL 2.1, and that copy is the slow part: films stuttered with it (tested twice on
        // an Intel HD of 2010 with Windows 10) and played smoothly decoded by the processor. The
        // switch in the Video panel still turns it on. (Linux on the same laptop plays well with
        // VA-API, so only Windows.)
#ifdef _WIN32
        player.setHardwareDecoding(false);
#endif
        trace("OpenGL 2.1: mpv's fast profile");
    }
    trace("mpv ready");

    Overlay overlay;
    if (!overlay.init(window, gl, glslVersion)) {
        trace("controls failed (%s)", glslVersion);
        SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_ERROR, "Tolga Player",
            oldGraphicsMessage().c_str(),
            window);
        return 1;
    }
    trace("overlay ready");
    // the sound's device and passthrough, as chosen last time
    player.setPassthrough(overlay.passthrough());
    player.setAudioDevice(overlay.audioDevice());
    // The device the sound goes to: the one picked in Settings while it is there. When it goes
    // away (AirPods back in their case, headphones unplugged) mpv stayed on it, silent, until
    // the next file: the system's device takes over, and the picked one again when it is back.
    std::string audioApplied = overlay.audioDevice();
    auto followAudioDevice = [&](const PlayerState& st, bool force) {
        if (st.audioDevices.empty()) {  // (not listed yet)
            if (force) player.setAudioDevice(audioApplied = overlay.audioDevice());
            return;
        }
        const std::string& want = overlay.audioDevice();
        bool there = want == "auto" || want.empty();
        for (const auto& d : st.audioDevices) there |= d.first == want;
        const std::string use = there ? want : std::string("auto");
        if (use == audioApplied && !force) return;
        if (use != audioApplied)
            trace("sound device: %s", there ? "the picked one is back" : "the picked one went away, the system's");
        audioApplied = use;
        player.setAudioDevice(use);
        player.reloadAudio();
    };
    auto applySubStyle = [&] {
        const Overlay::SubStyle& s = overlay.subStyle();
        player.setSubStyle(Overlay::subScale(s.size), Overlay::subColor(s.color), s.box != 0, Overlay::subMarginY(s.pos));
    };
    applySubStyle();

    // The window is drawn on its own thread from here on (the OpenGL context goes there):
    // this one handles the user and the system and builds the controls.
    RenderThread renderer;
    macMetalAttach(window, gl);            // (macOS: shown through Metal)
    {
        std::string why;
        if (!renderer.start(window, gl, player, glslVersion, 1, trace, why)) {
            trace("render thread failed: %s", why.c_str());
            const std::string msg = oldGraphicsMessage() + "\n\n" + why;
            SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_ERROR, "Tolga Player", msg.c_str(), window);
            return 1;
        }
    }
    overlay.setThumbnailSink([&renderer](int w, int h, const std::vector<uint8_t>& rgba) { renderer.setThumbnail(w, h, rgba); });

    // Settings live in the per-user app data folder (~/Library/Application Support/Tolga on
    // macOS, ~/.local/share/Tolga on Linux, %APPDATA%\Tolga on Windows).
    std::string configDir;
    if (char* pref = SDL_GetPrefPath("", "Tolga")) {
        configDir = pref;
        SDL_free(pref);
    }
    keys::load(configDir.empty() ? std::string() : configDir + "keys.txt");  // the keyboard shortcuts as set

    // AirPlay comes from the AirPlay module of the official app (see include/tolga/AirPlayApi.h).
    // Receivers are discovered in the background from the start, so the list is already
    // filled when the user opens the menu. Without the module the menu points to the app.
    std::unique_ptr<AirPlay> airplay = createAirPlay(configDir, pushWake);
    const bool hasAirPlay = airplay != nullptr;
    if (!airplay) airplay = std::make_unique<NoAirPlay>();
    airplay->start();
    trace("AirPlay module %s, started", hasAirPlay ? "loaded" : "absent");
    std::vector<AirPlayTarget> airplayDevices;
    std::string castTarget;  // selected AirPlay device ID, empty = this computer
    std::string castBlocked;   // why the open video can't be sent to an Apple TV ("" = it can)
    std::string castCheckKey;  // file + track count castBlocked was worked out for
    // (worked out on a thread: for a file on a media server it asks the server, which takes a while)
    // (running: checks still asking the AirPlay module, which must outlive them: see the end)
    struct CastCheck { std::mutex m; std::string key, reason; bool done = false; std::atomic<int> running{0}; };
    auto castCheck = std::make_shared<CastCheck>();
    LicenseInfo licenseInfo;
    std::string licenseError;

    OpenSubtitles online(configDir, pushWake);
    Updater updater(configDir, pushWake);
    Dlna dlna(pushWake);  // media servers on the home network (the Network dialog)  // a newer Tolga Player (see Updater.h)
    RecentFiles recent(configDir);
    if (!configDir.empty()) loadGivenTitles(configDir + "given-titles.txt");
    ResumePositions positions(configDir);  // where each video was left
    VideoSettings videoSettings(configDir); // tracks, delays, equalizer, picture: per video
    // Putting a video's settings back once it is loaded (its tracks known). Its settings are
    // noted again only after that (else the defaults of the first moments would overwrite them).
    struct {
        std::string path;   // being restored ("" = done)
        VideoSetup setup;
        bool remembered = false, basicsDone = false, subAdded = false, secondaryAdded = false;
        Uint64 until = 0, lastTry = 0;
    } restore;
    Uint64 noteSettingsFrom = 0, lastNoted = 0;
    // the video whose settings were put back: only its settings are noted (mpv reports a new
    // file's tracks before it says the file is loaded; noted then, the defaults of that moment
    // overwrote what was remembered for it)
    std::string settingsOf;
    // subtitles found on their own (Subtitles panel > Download Automatically): once per video
    struct { std::string doneFor; bool searching = false, downloading = false; uint64_t serial = 0; Uint64 since = 0; } autoSubs;
    SubtitleOcr subtitleOcr(pushWake);     // picture subtitles read as text, for the Apple TV
    int ocrPartialSeen = 0;                // the first part of a conversion already added
    std::string ocrPartialShown;           // ... its file (a later part replaces it)
    uint64_t castTrackHoldUntil = 0;       // track list changes wait until then (a swap in two steps)
    std::string castPath;                  // the file the TV was given (its position is the TV's)
    // A file opened while casting goes to the TV once mpv has listed its tracks: at "file
    // loaded" the list can still be empty, and with no video track in it the module took the
    // file for sound only ("Apple TV can't play this file type").
    std::string castAfterLoad;
    double castAfterLoadFrom = -1;
    Uint64 castAfterLoadSince = 0;
    // "Make Tolga Player your default video player" on the idle screen, until it is
    defaultapp::refresh();  // Linux: a default entry left pointing at a deleted AppImage
    const bool defaultAvailable = defaultapp::available();
    bool offerDefault = defaultAvailable && !defaultapp::isDefault();
    std::string defaultNote;
    trace("OpenSubtitles ready");

    {   // About window: versions, license and third-party notices (from the app bundle)
        Overlay::AboutInfo about;
        about.version = TOLGA_VERSION;
        // "mpv v0.42.0-dirty" / "n9.0.2" -> "mpv 0.42.0" / "9.0.2"
        auto plain = [](std::string v) {
            const size_t d = v.find_first_of("0123456789");
            if (d == std::string::npos) return v;
            v = v.substr(d);
            const size_t end = v.find_first_not_of("0123456789.");
            return end == std::string::npos ? v : v.substr(0, end);
        };
        const std::string mpvVer = plain(player.propertyString("mpv-version"));
        about.mpvVersion = mpvVer.empty() ? std::string() : "mpv " + mpvVer;
        about.ffmpegVersion = plain(player.propertyString("ffmpeg-version"));
        std::string base;
        if (const char* b = SDL_GetBasePath()) base = b;  // .../Tolga Player.app/Contents/Resources/
#if defined(__linux__)
        base += "../share/tolga-player/";  // AppImage / install layout: usr/bin + usr/share/tolga-player
#endif
        about.licenseText = readTextFile(base + "Licenses/Tolga/LICENSE");
        if (about.licenseText.empty()) about.licenseText = readTextFile(std::string(TOLGA_SOURCE_DIR) + "/LICENSE");
        about.creditsText = readTextFile(base + "THIRD_PARTY_NOTICES.txt");
        overlay.setAbout(std::move(about));
    }
    trace("About info ready");
    OpenSubtitlesStatus onlineStatus;
    OpenSubtitlesSettings onlineSettings = online.settings();
    DurationCache durations(pushWake);
    Thumbnailer thumbnails(pushWake);
    if (!configDir.empty()) thumbnails.setCacheDir(configDir + "thumbs");
    overlay.setThumbnails(&thumbnails);
    std::map<std::string, float> watched;  // how far each file was watched this session (0..1)
    CastStatus castStatus;
    CastStatus::Phase lastCastPhase = CastStatus::Phase::Idle;
    std::string lastCastNotice;
    uint64_t lastCastRedraw = 0;

    // Track bookkeeping while casting: which tracks the cast was started with (a new
    // subtitle file means packaging again), and what was last sent to / heard from the TV.
    std::string castTrackSig;
    double   pendingSubDelay = 0.0;       // subtitle delay waiting to be sent to the TV
    uint64_t subDelayChangedAt = 0;
    int64_t  castSentAudio = -1, castSentSub = -1;
    uint64_t castSeenSerial = 0;
    int64_t castWantAudio = -1;            // the sound picked here, held on the TV for a moment after
    uint64_t castWantAudioUntil = 0;       // the start (the Apple TV may switch to its own language)
    Uint64   castMirrorUntil = 0;  // a selection from the TV is being applied here (see below)

    // Starts casting what is loaded locally, from the current position.
    // startAt < 0: from where the local player is
    auto startCast = [&](const std::string& deviceId, double startAt = -1.0) {
        const PlayerState& st = player.state();
        if (!hasAirPlay) return;
        if (!airplay->castingAllowed()) {  // official build after the trial: AirPlay needs a license
            castTarget.clear();
            licenseError.clear();
            overlay.openLicenseDialog();
            return;
        }
        std::vector<CastTrack> tracks = castTracksOf(st);
        for (const AirPlayTarget& d : airplayDevices) {
            if (d.deviceId != deviceId) continue;
            std::string reason;
            // a page's video (YouTube...): the TV gets the page's HLS, picture and sound together
            // (the two separate streams played here would reach it without the sound)
            const auto page = g_castUrlFor.find(st.path);
            const std::string media = page != g_castUrlFor.end() ? page->second : st.path;
            // (the answer worked out on a thread when the file opened, when it is there; asking
            // again here would hold the window while a file on a network share is read)
            bool castable = true;
            bool known = false;
            if (media == st.path) {
                std::lock_guard<std::mutex> lock(castCheck->m);
                if (castCheck->done && castCheck->key == castCheckKey) {
                    known = true;
                    castable = castCheck->reason.empty();
                    reason = castCheck->reason;
                }
            }
            const bool local = media.find("://") == std::string::npos;
            if (!known && !local) castable = airplay->canCast(media, tracks, reason);  // (a link: answered at once)
            if (!castable) {
                reason = T(reason.c_str());  // the module's English, translated when known
                if (castStatus.active() || castStatus.phase == CastStatus::Phase::Ended) {
                    // another video was picked while casting and the TV can't play it: end the
                    // TV session and keep the new video here, paused, instead of leaving the TV
                    // hanging and the computer playing on its own
                    airplay->stopCast();
                    castStatus = CastStatus{};
                    player.setPause(true);
                    reason += std::string(" ") + T("It stays on this computer, paused.");
                }
                overlay.showToast(reason);
                castTarget.clear();
                return;
            }
            castTarget = deviceId;
            std::fprintf(stderr, "[airplay] casting to %s\n", d.name.c_str());
            player.setPause(true);
            castTrackSig = trackSignature(st);
            castSentAudio = selectedTrack(st, "audio");
            castSentSub = tvSubtitleFor(st, selectedTrack(st, "sub"));
            if (castSentSub != selectedTrack(st, "sub")) {
                std::fprintf(stderr, "[sync] sub %lld is stored as pictures; the TV gets %lld\n",
                             (long long)selectedTrack(st, "sub"), (long long)castSentSub);
                if (castSentSub < 0)
                    overlay.showToast(ocrAvailable()
                        ? TF("{} shows only text subtitles, and this one is stored as pictures. Convert it to text in the Subtitles panel, or search online for a text one.", {d.name})
                        : TF("{} shows only text subtitles, and this one is stored as pictures. Search online for a text one.",
                             {d.name}));
            }
            castSeenSerial = 0;
            castPath = st.path;
            std::fprintf(stderr, "[sync] cast starts with audio %lld sub %lld (visible %d)\n", (long long)castSentAudio,
                         (long long)castSentSub, int(st.subVisible));
            airplay->startCast(d.deviceId, media, startAt >= 0 ? startAt : st.timePos, st.duration, tracks, st.subDelay);
            return;
        }
    };
    // Adds the text version of the picture subtitle `fromTrack` and shows it.
    // Where the text version of each picture subtitle of the open file is kept (by mpv track
    // ID), worked out once per file and track list. A picture subtitle whose text version is
    // loaded already isn't offered for converting again.
    std::map<int64_t, std::string> textVersions;
    std::string textVersionsKey;
    auto updateTextVersions = [&](const PlayerState& st) {
        const std::string key = st.path + "#" + std::to_string(st.tracks.size());
        if (key == textVersionsKey) return;
        textVersionsKey = key;
        textVersions.clear();
        if (st.idle || configDir.empty()) return;
        for (const Track& t : st.tracks)
            if (t.type == "sub" && !isTextSubtitle(t) && t.ffIndex >= 0)
                textVersions[t.id] = SubtitleOcr::cachePath(configDir, st.path, t.ffIndex);
    };
    // the loaded text version of picture subtitle `fromTrack` (-1: not loaded)
    auto loadedTextVersion = [&](const PlayerState& st, int64_t fromTrack) -> int64_t {
        const auto it = textVersions.find(fromTrack);
        if (it == textVersions.end()) return -1;
        // (by file name: it is unique, and mpv may spell the folder differently)
        const std::string name = it->second.substr(it->second.find_last_of("/\\") + 1);
        for (const Track& t : st.tracks)
            if (t.type == "sub" && t.external && t.externalFile.size() >= name.size() &&
                t.externalFile.compare(t.externalFile.size() - name.size(), name.size(), name) == 0)
                return t.id;
        return -1;
    };
    auto addTextSubtitle = [&](const std::string& srt, int64_t fromTrack) {
        const PlayerState& st = player.state();
        if (const int64_t loaded = loadedTextVersion(st, fromTrack); loaded >= 0) {
            player.selectSubtitle(loaded);  // there already
            player.setSubVisibility(true);
            return;
        }
        // named after the picture subtitle ("Forced", "Commentary"), so they can be told apart
        std::string title = TF("{} (converted from pictures)", {T("Subtitles")}), lang;
        for (const Track& t : st.tracks)
            if (t.type == "sub" && t.id == fromTrack) {
                lang = t.lang;
                if (!t.title.empty()) title = TF("{} (converted from pictures)", {t.title});
            }
        std::fprintf(stderr, "[ocr] adding %s\n", srt.c_str());
        player.addSubtitle(srt, title, lang);
        player.setSubVisibility(true);
    };
    // Back to this computer, continuing where the TV was.
    auto stopCast = [&](bool resume) {
        if (!castStatus.active() && castTarget.empty()) return;
        const double pos = airplay->stopCast();
        {
            const PlayerState& pst = player.state();
            std::fprintf(stderr, "[sync] back to this computer: sub %lld (visible %d)\n",
                         (long long)selectedTrack(pst, "sub"), int(pst.subVisible));
        }
        castTarget.clear();
        castStatus = CastStatus{};
        if (!player.state().idle) {
            player.seekAbsolute(pos, true);
            player.setPause(!resume);
        }
    };
    auto castActive = [&] { return castStatus.active(); };

    // ---- the phone remote (Settings > General > Phone Remote): a page on the phone that sends
    // what is tapped here, where it is done as if it was clicked (see the drawn frame below)
    RemoteServer remote;
    std::string remoteProblem;
    uint64_t remoteStatedAt = 0;
    auto applyRemote = [&] {
        remote.stop();
        remoteProblem.clear();
        if (!overlay.remoteOn() || overlay.remoteToken().empty()) return;
        std::string error;
        if (!remote.start(7480, overlay.remoteToken(), pushWake, error)) {
            remoteProblem = "The phone remote couldn't start: this computer doesn't let it use the network.";
            std::fprintf(stderr, "[remote] %s\n", error.c_str());
        }
    };
    applyRemote();
    // Opening another video starts it right away in mpv. While casting it must stay paused
    // here until it has been sent to the TV (or turned out not to be sendable).
    auto holdWhileCasting = [&] {
        if (castStatus.active() || !castTarget.empty()) player.setPause(true);
    };

    // A video opened on its own: the ones after it in its folder join the playlist once it
    // has loaded (Settings > Next Episode). Not for a playlist being opened.
    bool folderNext = false;
    // the next-episode card was closed for this video: it stays on its last picture at the end
    std::string nextCancelledFor;
    int nextShown = -1;  // the seconds the card shows (-1: no card)
    int idleDrops = 0;   // files dropped (or opened from Finder) while nothing was playing
    struct FolderJob { std::mutex m; std::string path; std::vector<std::string> files; bool done = false; };
    std::shared_ptr<FolderJob> folderJob;  // the folder's next files being listed

    // tolga a.mp4 b.mp4 ...: the first plays, the others go into the playlist
    // the last playlist: offered on the idle screen (not when a file was opened with Tolga)
    LastPlaylist lastPlaylist = configDir.empty() ? LastPlaylist{} : loadLastPlaylist(configDir);
    if (argc > 1) player.load(argv[1]);
    folderNext = argc == 2;
    for (int i = 2; i < argc; ++i) player.append(argv[i]);

    bool running = true;
    bool fullscreen = false;
    int  redrawFrames = 2;
    int  fittedW = 0, fittedH = 0;  // video size the window was last fitted to
    int  subPos = 100;              // current mpv sub-pos  // ImGui needs a couple of frames to settle after input


    // moving the window by dragging anywhere on the video (like IINA)
    struct { bool armed = false, moving = false; float mouseX = 0, mouseY = 0; int winX = 0, winY = 0; } winDrag;

    // Picture in picture (the control bar, Cmd/Ctrl+Shift+P): a small window over the others in
    // the screen's bottom right corner; leaving it puts the window back where it was.
    struct { bool on = false; int x = 0, y = 0, w = 0, h = 0; } pip;
    auto leavePip = [&] {
        if (!pip.on) return;
        pip.on = false;
        SDL_SetWindowAlwaysOnTop(window, false);
        SDL_SetWindowSize(window, pip.w, pip.h);
        SDL_SetWindowPosition(window, pip.x, pip.y);
        overlay.setPip(false);
    };
    auto toggleFullscreen = [&] {
        leavePip();
        fullscreen = !fullscreen;
        SDL_SetWindowFullscreen(window, fullscreen);
    };
    auto togglePip = [&] {
        if (pip.on) { leavePip(); return; }
        const PlayerState& pst = player.state();
        if (pst.idle) return;
        if (fullscreen) {
            fullscreen = false;
            SDL_SetWindowFullscreen(window, false);
            SDL_SyncWindow(window);
        }
        SDL_GetWindowPosition(window, &pip.x, &pip.y);
        SDL_GetWindowSize(window, &pip.w, &pip.h);
        SDL_Rect area;
        if (!SDL_GetDisplayUsableBounds(SDL_GetDisplayForWindow(window), &area)) return;
        const float ui = uiScale(window);
        const float aspect = pst.videoW > 0 && pst.videoH > 0 ? float(pst.videoW) / pst.videoH : 16.0f / 9.0f;
        // a quarter of the screen's width, at least the smallest window (480 x 270)
        int w = std::clamp(area.w / 4, int(480 * ui), int(720 * ui));
        int h = int(w / aspect);
        if (h < int(270 * ui)) { h = int(270 * ui); w = int(h * aspect); }
        pip.on = true;
        SDL_SetWindowSize(window, w, h);
        chrome::keepAspect(window, aspect);
        const int margin = int(20 * ui);
        SDL_SetWindowPosition(window, area.x + area.w - w - margin, area.y + area.h - h - margin);
        // (Wayland lets no app put itself over the others: the compositor's window menu can)
        if (!SDL_SetWindowAlwaysOnTop(window, true) ||
            SDL_strcmp(SDL_GetCurrentVideoDriver() ? SDL_GetCurrentVideoDriver() : "", "wayland") == 0)
            overlay.showToast(T("To keep it over the other windows, press Alt+Space and choose Always on Top."));
        overlay.setPip(true);
    };

    // Draws one frame: video first, controls on top. Also called while the window is being
    // resized, when macOS holds the main loop and only an event watch gets to run.
    auto drawFrame = [&]() -> OverlayActions {
        const Uint64 tf0 = SDL_GetTicksNS();
        Uint64 tfDraw = 0, tfImgui = 0;
        int fbw = 0, fbh = 0;
        float pixelScale = 1.0f;
        if (!macDrawableSize(window, &fbw, &fbh, &pixelScale)) {
            SDL_GetWindowSizeInPixels(window, &fbw, &fbh);
            pixelScale = SDL_GetWindowPixelDensity(window);
        }
        overlay.setFramebuffer(fbw, fbh, pixelScale, uiScale(window));
        // (the video is drawn by the render thread, with the controls built here on top)
        const PlayerState& st = player.state();
        followAudioDevice(st, false);
        // Dolby Vision profile 5 has no HDR10 picture underneath: shown here without its Dolby
        // Vision step (libmpv's render API draws with mpv's older renderer, which can't apply
        // it), it comes out green. Said once per file; on the Apple TV it is right.
        {
            static std::string dvWarned;
            if (!st.idle && st.path != dvWarned && castTarget.empty())
                for (const Track& t : st.tracks)
                    if (t.type == "video" && t.selected && t.dvProfile == 5) {
                        dvWarned = st.path;
                        overlay.showToast(T("This video is in Dolby Vision profile 5, whose colors can't be shown right on this computer yet. "
                                            "An Apple TV with an HDR TV shows it correctly."));
                        break;
                    }
        }

        airplayDevices = airplay->devices();
        licenseInfo = airplay->license();
        AirPlayView apView{&airplayDevices, airplay->searching(), castTarget, &castStatus};
        apView.available = hasAirPlay;
        apView.license = hasAirPlay ? &licenseInfo : nullptr;
        apView.licenseError = licenseError;
        // grey out the Apple TVs in the AirPlay menu when this video can't be sent (e.g. AV1);
        // checked again only when the file or its tracks change
        if (hasAirPlay && !st.idle && !st.tracks.empty() && !castStatus.active()) {
            const std::string key = st.path + "#" + std::to_string(st.tracks.size());
            if (key != castCheckKey) {
                castCheckKey = key;
                castBlocked.clear();
                {
                    std::lock_guard<std::mutex> lock(castCheck->m);
                    castCheck->key = key;
                    castCheck->done = false;
                }
                ++castCheck->running;
                std::thread([check = castCheck, ap = airplay.get(), path = st.path, tracks = castTracksOf(st), key] {
                    std::string reason;
                    if (ap->canCast(path, tracks, reason)) reason.clear();
                    bool current;
                    {
                        std::lock_guard<std::mutex> lock(check->m);
                        current = check->key == key;  // (else another file meanwhile)
                        if (current) {
                            check->reason = reason;
                            check->done = true;
                        }
                    }
                    if (current) pushWake();
                    --check->running;
                }).detach();
            }
            {
                std::lock_guard<std::mutex> lock(castCheck->m);
                if (castCheck->done && castCheck->key == castCheckKey) castBlocked = castCheck->reason;
            }
            apView.castBlocked = castBlocked;
        } else if (st.idle) {
            castCheckKey.clear();
        }
        apView.canConvertSubs = ocrAvailable() && !configDir.empty();
        apView.convertedSubs.clear();
        if (apView.canConvertSubs) {
            updateTextVersions(st);
            for (const auto& [id, path] : textVersions)
                if (loadedTextVersion(st, id) >= 0) apView.convertedSubs.push_back(id);
        }
        {
            const SubtitleOcr::Status ocr = subtitleOcr.status();
            apView.convertingSub = ocr.state == SubtitleOcr::State::Running ? ocr.trackId : -1;
            apView.convertProgress = ocr.progress;
            apView.convertDownloading = ocr.downloading;
        }
        onlineStatus = online.status();
        OnlineView onlineView{&onlineStatus, &onlineSettings, OpenSubtitles::queryFromFileName(st.path)};
        // While a video goes to the Apple TV the previews wait: on a slow computer they
        // would hold up the packaging, and the seek bar previews aren't needed right then.
        // A video from the network: the previews read it over the same connection as the playing
        // video, and on an older laptop on Wi-Fi the video stopped and went on all the time. They
        // are made only while they could be wanted: the controls showing, or the video paused.
        const bool fromNetwork = st.path.find("://") != std::string::npos || st.path.rfind("\\\\", 0) == 0 ||
                                 st.path.rfind("//", 0) == 0 || st.path.find("/gvfs/") != std::string::npos;
        thumbnails.pause(castStatus.active() || !castTarget.empty() ||
                         (fromNetwork && !st.idle && !st.paused && overlay.controlsHidden()));
        // seek-bar previews: start once the file's length and picture size are known
        // (shown 200 points wide: on a Retina / HiDPI screen 400 pixels, else 240)
        // (not for sound files: their only "video" is a cover picture)
        const bool moving = std::any_of(st.tracks.begin(), st.tracks.end(), [](const Track& t) {
            return t.type == "video" && t.codec != "mjpeg" && t.codec != "png" && t.codec != "bmp" && t.codec != "gif" &&
                   t.codec != "webp";
        });
        // A video from the network (a media server, a shared folder): the previews wait ~12 s,
        // so their reading doesn't hold up the start of the video on the same connection
        static std::string thumbsFor;
        static Uint64 openedAt = 0;
        if (st.path != thumbsFor) {
            thumbsFor = st.path;
            openedAt = SDL_GetTicks();
        }
        const bool network = st.path.find("://") != std::string::npos || st.path.rfind("\\\\", 0) == 0 ||
                             st.path.rfind("//", 0) == 0 || st.path.find("/gvfs/") != std::string::npos;
        const bool previewsMayStart = !network || SDL_GetTicks() - openedAt > 12000;
        if (!st.idle && st.duration > 0 && st.videoW > 0 && moving && previewsMayStart)
            thumbnails.start(st.path, st.duration, st.videoW, st.videoH, pixelScale > 1.5f ? 400 : 240);
        else if (st.idle) thumbnails.clear();

        PlaylistView playlistView;
        if (!st.idle && st.duration > 0) {
            durations.set(st.path, st.duration);
            const double pos = castStatus.active() ? castStatus.position : st.timePos;
            watched[st.path] = float(std::clamp(pos / st.duration, 0.0, 1.0));
        }
        for (const PlaylistEntry& e : st.playlist) {
            playlistView.durations.push_back(durations.get(e.path));
            auto w = watched.find(e.path);
            playlistView.progress.push_back(w == watched.end() ? 0.0f : w->second);
        }
#ifdef __APPLE__
        overlay.setTitlebarOverlay(true, fullscreen);
#endif
        const Uint64 tfBeforeDraw = SDL_GetTicksNS();
        overlay.setRecentFiles(st.idle ? &recent.existing() : nullptr);
        // ---- the playlist kept: written when it (or where it is) changes; offered when idle
        {
            static std::string savedSig;
            if (!st.idle && st.playlist.size() >= 2 && st.playlistPos >= 0 && !configDir.empty()) {
                LastPlaylist now;
                now.pos = st.playlistPos;
                std::string sig = std::to_string(now.pos);
                for (const PlaylistEntry& e : st.playlist) {
                    now.paths.push_back(e.path);
                    sig += "\n" + e.path;
                }
                if (sig != savedSig) {
                    savedSig = sig;
                    saveLastPlaylist(configDir, now);
                    lastPlaylist = now;
                }
            }
            std::string name, count;
            if (st.idle && lastPlaylist.pos >= 0) {
                const std::string& cur = lastPlaylist.paths[size_t(lastPlaylist.pos)];
                const size_t slash = cur.find_last_of("/\\");
                name = givenTitle(cur);
                if (name.empty()) name = slash == std::string::npos ? cur : cur.substr(slash + 1);
                count = std::to_string(lastPlaylist.pos + 1) + " / " + std::to_string(lastPlaylist.paths.size());
            }
            overlay.setContinue(name, count);
        }
        overlay.setDefaultPlayer(defaultAvailable, offerDefault, defaultNote);
        overlay.setUpdate(updater.status(), updater.automatic(), Updater::storeBuild());
        if (overlay.networkOpen()) overlay.setNetwork({dlna.servers(), dlna.searching(), dlna.listing()});
        overlay.setCustomChrome(chrome::customFrame(), (SDL_GetWindowFlags(window) & SDL_WINDOW_MAXIMIZED) != 0);
        OverlayActions act = overlay.draw(st, fullscreen, apView, onlineView, playlistView);
        int winW = 0, winH = 0;
        SDL_GetWindowSize(window, &winW, &winH);
        if (const float uiW = ImGui::GetIO().DisplaySize.x; uiW > 0 && winW > 0)
            chrome::update(window, float(winW) / uiW, fullscreen);
        chrome::setDarkTitlebar(window, !overlay.lightTheme());
        tfDraw = SDL_GetTicksNS() - tfBeforeDraw;
        // the title bar buttons fade together with the controls
        macSetTitlebarAlpha(window, overlay.controlsAlpha());
        macSetAppearance(window, overlay.lightTheme());
        const Uint64 tfBeforeImgui = SDL_GetTicksNS();
        renderer.submit(overlay.finish(), fbw, fbh, !st.idle, chrome::wantsRoundCorners(window, fullscreen),
                        winW > 0 ? float(fbw) / float(winW) : 1.0f);
        tfImgui = SDL_GetTicksNS() - tfBeforeImgui;
        {
            static int frames = 0;
            const double total = (SDL_GetTicksNS() - tf0) / 1e6;
            if (g_trace && (frames < 15 || total > 30)) {
                ++frames;
                trace("controls %d: %.0f ms (built %.0f, handed over %.0f) %dx%d px, video %s", frames, total,
                      tfDraw / 1e6, tfImgui / 1e6, fbw, fbh, st.idle ? "idle" : "loaded");
            }
        }
        return act;
    };
    // Control Center's picture: the seek bar's preview nearest to `at` (sent when it changes)
    int artIndex = -1;
    auto artworkAt = [&](double at) {
#ifdef __APPLE__
        if (g_coverShown.load() == g_coverGen.load()) return;  // the poster found online shows
        static std::vector<uint8_t> pixels;
        int w = 0, h = 0;
        const int index = thumbnails.frameAt(at, pixels, w, h);
        if (index >= 0 && index != artIndex && w > 0 && h > 0) {
            artIndex = index;
            macMediaSetArtwork(pixels.data(), w, h);
        }
#else
        (void)at;
        (void)artIndex;
#endif
    };

    // the media keys, Control Center, headphones (macOS): handled right where they come (on the
    // main thread, but while it waits for events: an event pushed from there was handled only
    // after Control Center closed, as the main thread wasn't woken while it was open)
    g_mediaHandler = [&](int code, double value) {
        // the keyboard's media keys, Control Center, headphones (macOS)
        const PlayerState& pst = player.state();
        const bool tv = castStatus.active();
        trace("media command %d (%.1f)", code, value);
        if (!pst.idle) switch (code) {
        case MediaTogglePause:
            if (tv) airplay->setPaused(castStatus.phase != CastStatus::Phase::Paused);
            else    player.togglePause();
            break;
        case MediaPlay:
            if (tv) airplay->setPaused(false);
            else    player.setPause(false);
            break;
        case MediaPause:
            if (tv) airplay->setPaused(true);
            else    player.setPause(true);
            break;
        // the next / previous video of the playlist; without one, 10 seconds on / back
        case MediaNext:
            if (pst.playlistPos >= 0 && pst.playlistPos + 1 < int(pst.playlist.size())) {
                player.playIndex(pst.playlistPos + 1);
                holdWhileCasting();
            } else if (tv) {
                airplay->seek(castStatus.position + 10);
            } else {
                player.seekRelative(10);
            }
            break;
        case MediaPrevious:
            if (pst.playlistPos > 0) {
                player.playIndex(pst.playlistPos - 1);
                holdWhileCasting();
            } else if (tv) {
                airplay->seek(castStatus.position - 10);
            } else {
                player.seekRelative(-10);
            }
            break;
        case MediaSeekTo:
            if (tv) airplay->seek(value);
            else    player.seekAbsolute(value, true);
            break;
        case MediaSkipBy:
            if (tv) airplay->seek(castStatus.position + value);
            else    player.seekRelative(value);
            break;
        default:
            break;
        }
        // Control Center told the new state right away: while it is open the loop doesn't run
        // (and with it the usual update), and it kept showing the pause button after pausing
        if (!pst.idle) {
            bool playing = tv ? castStatus.phase == CastStatus::Phase::Playing : !pst.paused;
            double pos = tv ? castStatus.position : pst.timePos;
            if (code == MediaTogglePause) playing = !playing;
            else if (code == MediaPlay) playing = true;
            else if (code == MediaPause) playing = false;
            else if (code == MediaSeekTo) pos = value;
            else if (code == MediaSkipBy) pos += value;
            const bool nextVideo = (code == MediaNext && pst.playlistPos >= 0 && pst.playlistPos + 1 < int(pst.playlist.size())) ||
                                   (code == MediaPrevious && pst.playlistPos > 0);
            if (code == MediaNext && !nextVideo) pos += 10;
            if (code == MediaPrevious && !nextVideo) pos -= 10;
            if (!nextVideo) {  // (another video: told once it is loaded)
                macMediaUpdate(true, pst.title.empty() ? pst.path : pst.title, pst.duration, std::max(0.0, pos), playing);
                artworkAt(std::max(0.0, pos));  // (its picture too, at the new time)
                // the window's controls drawn now, at the new time (the loop may not get its turn
                // while Control Center is open; mpv's own time follows once the seek is done)
                // the play / pause button too, as it will be (mpv's own state follows)
                if (code == MediaTogglePause || code == MediaPlay || code == MediaPause) {
                    if (!tv) player.notePaused(!playing);
                    else if (castStatus.phase == CastStatus::Phase::Playing || castStatus.phase == CastStatus::Phase::Paused)
                        castStatus.phase = playing ? CastStatus::Phase::Playing : CastStatus::Phase::Paused;
                }
                if (!tv && code != MediaTogglePause && code != MediaPlay && code != MediaPause)
                    player.noteTimePos(pst.duration > 0 ? std::min(std::max(0.0, pos), pst.duration) : std::max(0.0, pos));
            }
        }
        overlay.poke();
        redrawFrames = std::max(redrawFrames, 2);
        drawFrame();
    };
    struct MediaHandlerOff { ~MediaHandlerOff() { g_mediaHandler = nullptr; } } mediaHandlerOff;  // (before what it uses goes)

    std::function<void()> liveDraw = [&] { drawFrame(); };
    SDL_AddEventWatch(liveResizeWatch, &liveDraw);
    trace("main loop starts");
    Uint64 lastIter = SDL_GetTicksNS();

    Uint64 tAfterDraw = 0;
    // The picture now (with its subtitles) as a JPEG in Pictures/Tolga Player:
    // "<name> 00.12.34.jpg". Not while casting (the picture here is not the TV's).
    // ---- Open URL: a video's address goes straight to mpv; a page (YouTube...) to yt-dlp first
    std::shared_ptr<PageStreams> pageJob;
    auto openUrlDialog = [&] {
        std::string clip;
        if (char* c = SDL_GetClipboardText()) {
            clip = c;
            SDL_free(c);
        }
        clip.erase(0, clip.find_first_not_of(" \t\r\n"));
        clip.erase(clip.find_last_not_of(" \t\r\n") + 1);
        const bool isUrl = clip.find("://") != std::string::npos && clip.find_first_of(" \n") == std::string::npos;
        overlay.openUrlDialog(isUrl ? clip : std::string());
        redrawFrames = std::max(redrawFrames, 2);
    };
    auto openUrl = [&](std::string url) {
        if (url.find("://") == std::string::npos) url = "https://" + url;  // "youtu.be/..." typed without it
        if (!isVideoPage(url)) {
            player.load(url);
            holdWhileCasting();
            return;
        }
        const std::string ytdlp = findYtDlp();
        if (ytdlp.empty()) {
            // how to install it on this system (the Linux distributions' own packages are often
            // too old for YouTube: the latest one, from yt-dlp itself)
#if defined(__APPLE__)
            const char* command = "brew install yt-dlp";
#elif defined(_WIN32)
            const char* command = "winget install yt-dlp";
#else
            const char* command = "sudo curl -L https://github.com/yt-dlp/yt-dlp/releases/latest/download/yt-dlp -o /usr/local/bin/yt-dlp && sudo chmod a+rx /usr/local/bin/yt-dlp";
#endif
            overlay.showYtDlpNeeded(url, command);
            redrawFrames = std::max(redrawFrames, 2);
            return;
        }
        overlay.showToast(T("Looking up the video..."));
        auto job = std::make_shared<PageStreams>();
        job->page = url;
        pageJob = job;
        std::thread([job, ytdlp, url, wake = pushWake] {
            tolga_sub::Process proc;
            // H.264 up to 1080p first (decoded by the graphics chip everywhere, and the Apple TV
            // takes it as it is), then whatever is best
            // -j: everything about it as JSON (the chosen streams, and the page's HLS manifest)
            // --encoding utf-8: on Windows its output would otherwise be in the system's code page,
            // which isn't valid JSON text for anything outside it (Turkish titles...)
            const std::string errFile = utf8String(std::filesystem::temp_directory_path() / "tolga-yt-dlp.log");
            const bool ok = proc.start({ytdlp, "--no-playlist", "--no-warnings", "--encoding", "utf-8", "-f",
                                        "bv*[height<=1080][vcodec^=avc1]+ba[ext=m4a]/bv*[height<=1080]+ba/b[height<=1080]/b",
                                        "-j", url},
                                       errFile);
            std::string out;
            if (ok) {
                char buf[16384];
                for (;;) {
                    const long n = proc.read(buf, sizeof buf, 60000);
                    if (n <= 0) break;
                    out.append(buf, size_t(n));
                }
            }
            const int code = ok ? proc.wait() : -1;
            const nlohmann::json j = nlohmann::json::parse(out, nullptr, false);
            std::string title, video, audio, manifest;
            if (code == 0 && j.is_object()) {
                title = j.value("title", std::string());
                if (j.contains("requested_formats") && j["requested_formats"].is_array()) {
                    for (const auto& f : j["requested_formats"]) {
                        const std::string u = f.value("url", std::string());
                        if (f.value("vcodec", std::string("none")) != "none") video = u;
                        else audio = u;
                    }
                } else {
                    video = j.value("url", std::string());
                }
                // the HLS master playlist (video and audio renditions), when the page has one
                if (j.contains("formats") && j["formats"].is_array())
                    for (const auto& f : j["formats"]) {
                        const std::string m = f.value("manifest_url", std::string());
                        if (f.value("protocol", std::string()).rfind("m3u8", 0) == 0 && !m.empty()) {
                            manifest = m;
                            break;
                        }
                    }
            }
            std::lock_guard<std::mutex> lock(job->m);
            if (!video.empty()) {
                job->title = title;
                job->video = video;
                job->audio = audio;
                job->manifest = manifest;
            } else {
                // yt-dlp's own reason, its last line ("ERROR: ... Sign in to confirm ...")
                std::ifstream ef(utf8Path(errFile));
                std::string line, last;
                while (std::getline(ef, line))
                    if (!line.empty() && line != "\r") last = line;
                if (!last.empty() && last.back() == '\r') last.pop_back();
                job->error = !ok ? "yt-dlp couldn't be started" : last.empty() ? "no answer" : last;
                std::fprintf(stderr, "[yt-dlp] failed (exit %d): %s\n", code, job->error.c_str());
            }
            job->done = true;
            wake();
        }).detach();
    };

    // ---- a shared folder (SMB): the system connects to it (and asks for the name and password),
    // then the open dialog shows it. (mpv can't read smb:// itself without a GPL library.)
    std::string pendingShare;  // the folder it will appear as, once connected
    Uint64 pendingShareSince = 0;
    auto connectShare = [&](std::string u) {
        u.erase(0, u.find_first_not_of(" \t\r\n"));
        u.erase(u.find_last_not_of(" \t\r\n") + 1);
        for (char& c : u) if (c == '\\') c = '/';
        if (u.size() > 6 && SDL_strncasecmp(u.c_str(), "smb://", 6) == 0) u.erase(0, 6);
        u.erase(0, u.find_first_not_of('/'));
        const size_t slash = u.find('/');
        const std::string host = u.substr(0, slash);
        std::string share = slash == std::string::npos ? std::string() : u.substr(slash + 1);
        share = share.substr(0, share.find('/'));
        if (host.empty()) {
            overlay.showToast(T("Type the shared folder as smb://computer/folder."));
            return;
        }
#ifdef _WIN32
        // Windows opens \\computer\folder itself (and asks for the password when it must)
        const std::string unc = "\\\\" + host + (share.empty() ? std::string() : "\\" + share);
        showOpenDialog(window, false, unc.c_str());
#else
        const std::string smbUrl = "smb://" + host + (share.empty() ? std::string() : "/" + share);
#ifdef __APPLE__
        // Finder connects (it asks for the name and password, and keeps them in the Keychain)
        SDL_OpenURL(smbUrl.c_str());
#else
        // the file manager connects through GVfs and asks for the password itself (smb:// has no
        // handler of its own on most desktops: xdg-open only offers to look for one). The address
        // goes as an argument of its own, never through a shell command line.
        {
            static const char* script =
                "for fm in nautilus nemo caja thunar pcmanfm-qt pcmanfm dolphin; do "
                "if command -v \"$fm\" >/dev/null 2>&1; then \"$fm\" \"$0\" >/dev/null 2>&1 & exit 0; fi; done; exit 1";
            std::vector<char*> argv = {const_cast<char*>("/bin/sh"), const_cast<char*>("-c"), const_cast<char*>(script),
                                       const_cast<char*>(smbUrl.c_str()), nullptr};
            pid_t pid = 0;
            int status = 1;
            if (posix_spawn(&pid, "/bin/sh", nullptr, nullptr, argv.data(), environ) == 0) waitpid(pid, &status, 0);
            if (!WIFEXITED(status) || WEXITSTATUS(status) != 0) {
                overlay.showToast(TF("No file manager was found to connect to {}. Connect to it in your file manager, then open the video from there.", {smbUrl}));
                return;
            }
        }
#endif
        if (share.empty()) return;  // (the list of its shared folders is in the file manager's window)
#ifdef __APPLE__
        pendingShare = "/Volumes/" + share;
#else
        pendingShare = "/run/user/" + std::to_string(getuid()) + "/gvfs/smb-share:server=" + host + ",share=" + share;
#endif
        pendingShareSince = SDL_GetTicks();
        overlay.showToast(TF("Connecting to {}...", {share}));
#endif
    };

    auto takeScreenshot = [&] {
        const PlayerState& pst = player.state();
        if (pst.idle || castStatus.active()) return;
        const char* pictures = SDL_GetUserFolder(SDL_FOLDER_PICTURES);
        if (!pictures) {
            overlay.showToast(T("Couldn't find the Pictures folder."));
            return;
        }
        const std::filesystem::path dir = utf8Path(pictures) / "Tolga Player";
        std::error_code ec;
        std::filesystem::create_directories(dir, ec);
        std::string name;
        if (pst.path.find("://") == std::string::npos) name = utf8String(utf8Path(pst.path).stem());
        if (name.empty()) name = pst.title.empty() ? "Tolga Player" : pst.title;
        for (char& c : name)
            if (std::strchr("\\/:*?\"<>|", c) || static_cast<unsigned char>(c) < 32) c = '_';
        if (name.size() > 120) name.resize(120);  // (may cut a UTF-8 character: fixed below)
        while (!name.empty() && (static_cast<unsigned char>(name.back()) & 0xC0) == 0x80) name.pop_back();
        if (!name.empty() && (static_cast<unsigned char>(name.back()) & 0x80)) name.pop_back();
        const int t = int(std::max(0.0, pst.timePos));
        char at[32];
        std::snprintf(at, sizeof at, " %02d.%02d.%02d", t / 3600, t / 60 % 60, t % 60);
        std::filesystem::path file = dir / utf8Path(name + at + ".jpg");
        for (int n = 2; std::filesystem::exists(file, ec) && n < 100; ++n)
            file = dir / utf8Path(name + at + " (" + std::to_string(n) + ").jpg");
        player.screenshot(utf8String(file));
        overlay.showToast(T("Screenshot saved to Pictures > Tolga Player."));
        redrawFrames = std::max(redrawFrames, 1);
    };

    while (running) {
        if (g_trace) {
            const Uint64 now = SDL_GetTicksNS();
            if (tAfterDraw && now - tAfterDraw > 30000000ull)
                trace("after drawing (what the user did): %.0f ms", (now - tAfterDraw) / 1e6);
            tAfterDraw = 0;
            if (now - lastIter > 150000000ull) trace("main loop was busy %.0f ms", (now - lastIter) / 1e6);
            // mpv's counts once a second, while a video plays
            static Uint64 lastCounters = 0;
            static std::string lastCountersText;
            if (now - lastCounters > 1000000000ull && !player.state().idle && !player.state().paused) {
                lastCounters = now;
                const std::string c = player.frameCounters();
                if (c != lastCountersText) trace("mpv: %s", c.c_str());
                lastCountersText = c;
            }
            lastIter = now;
        }
        // Sleep until something happens. While the controls are fading, or ImGui
        // still needs frames, poll instead so animations stay smooth (vsync paces us).
        chrome::tick(window, !player.state().idle);  // Linux: the video's shape after a resize
        SDL_Event e;
        const bool busy = overlay.isAnimating() || redrawFrames > 0;
        // the cast screen breathes (Overlay::drawCastScreen): wake up for its next frame, unless
        // nobody can see it (window minimized or covered: a 2-hour film would keep the
        // graphics card drawing 30 frames a second for nothing)
        const bool windowHidden =
            (SDL_GetWindowFlags(window) & (SDL_WINDOW_MINIMIZED | SDL_WINDOW_OCCLUDED | SDL_WINDOW_HIDDEN)) != 0;
        const bool castScreen = castStatus.active() && !player.state().idle && !windowHidden;
        const bool barsMoving = overlay.barsTick() && !windowHidden;  // (the control bar's playing bars)
        const bool glowing = overlay.glowTick() && !windowHidden;     // (the music glow)
        const Uint64 tWait = SDL_GetTicksNS();
#ifdef __APPLE__
        // macOS: not SDL's wait. While Control Center (or the volume / brightness indicator) was
        // on the screen, SDL's wait (AppKit's nextEvent) didn't return for seconds: neither for
        // its time limit nor for events pushed from other threads, and the controls stood still.
        // The run loop waited in directly returns on time and when woken (macWakeMain).
        // While animating, a turn about every 8 ms (the screen's pace; with the picture shown
        // through Metal nothing slowed the loop down any more: thousands of turns a second).
        bool gotEvent = SDL_PollEvent(&e);
        if (!gotEvent) {
            static Uint64 lastBusyTurn = 0;
            const Uint64 nowMs = SDL_GetTicks();
            const int wait = busy ? int(std::max<Sint64>(0, 8 - Sint64(nowMs - lastBusyTurn)))
                                  : (castScreen || glowing ? 33 : barsMoving ? 50 : 100);
            if (wait > 0) {
                macWaitForEvents(wait);
                gotEvent = SDL_PollEvent(&e);
            }
            lastBusyTurn = SDL_GetTicks();
        }
#else
        bool gotEvent = busy ? SDL_PollEvent(&e) : SDL_WaitEventTimeout(&e, castScreen || glowing ? 33 : barsMoving ? 50 : 100);
#endif
        if (g_trace && SDL_GetTicksNS() - tWait > 120000000ull)
            trace("waiting for an event took %.0f ms", (SDL_GetTicksNS() - tWait) / 1e6);

        bool newFrame = false;
        Uint64 tEvent = SDL_GetTicksNS();
        while (gotEvent) {
            if (g_trace) {
                static std::map<Uint32, int> seen;
                if (seen[e.type]++ < 2 && e.type != g_wakeEvent && e.type != SDL_EVENT_MOUSE_MOTION)
                    trace("event 0x%x%s", unsigned(e.type), e.type == SDL_EVENT_WINDOW_EXPOSED ? " (window exposed: visible on screen)" : "");
            }
            if (e.type == g_wakeEvent) {
                bool fileLoaded = false;
                if (!player.processEvents(fileLoaded)) running = false;
                newFrame = true;  // (the state the controls show may have changed)
                const PlayerState& st = player.state();
                // opened before: continue where it was left
                double resumeAt = -1;
                if (fileLoaded) {
                    // a media server's file opened again (the recent list, the last playlist):
                    // its name there, not the number in its address
                    if (const std::string given = givenTitle(st.path); !given.empty() && st.title != given)
                        player.setFileTitle(given);
                    resumeAt = positions.get(st.path);
                    if (resumeAt > 0 && (st.duration <= 0 || resumeAt < st.duration - 5)) {
                        player.seekAbsolute(resumeAt, true);
                        int t = int(resumeAt);
                        char at[32];
                        if (t >= 3600) std::snprintf(at, sizeof at, "%d:%02d:%02d", t / 3600, t / 60 % 60, t % 60);
                        else           std::snprintf(at, sizeof at, "%d:%02d", t / 60, t % 60);
                        overlay.showToast(TF("Continuing from {}, where you left off.", {at}));
                    } else {
                        resumeAt = -1;
                    }
                }
                if (fileLoaded && !castTarget.empty()) {
                    // a new file was opened while casting: send it to the TV too (from where
                    // it was left: the jump above hasn't landed yet), once its tracks are known
                    player.setPause(true);
                    castAfterLoad = castTarget;
                    castAfterLoadFrom = resumeAt;
                    castAfterLoadSince = SDL_GetTicks();
                }
                if (fileLoaded) {
                    // the next episodes from its folder (a video opened on its own)
                    // (listed on a thread: a folder shared over the network takes seconds to list)
                    if (folderNext && overlay.nextEpisodes() && st.playlist.size() <= 1) {
                        auto job = std::make_shared<FolderJob>();
                        job->path = st.path;
                        folderJob = job;
                        std::thread([job] {
                            std::vector<std::string> found = laterInFolder(job->path);
                            std::lock_guard<std::mutex> lock(job->m);
                            job->files = std::move(found);
                            job->done = true;
                            pushWake();
                        }).detach();
                    }
                    folderNext = false;
                    idleDrops = 0;
                    if (!nextCancelledFor.empty()) player.setStopAtEnd(false);
                    nextCancelledFor.clear();
                }
                if (fileLoaded) {
                    trace("mpv: file loaded");
                    recent.add(st.path);
                    player.resetVideoSettings();  // aspect, crop, rotation... start fresh per file
                    overlay.resetVideoSettings();
                    // ... then this video's own, once its tracks are known (see below)
                    restore = {};
                    restore.path = st.path;
                    settingsOf.clear();
                    restore.remembered = videoSettings.get(st.path, restore.setup);
                    restore.until = SDL_GetTicks() + 4000;
                    noteSettingsFrom = restore.until;
                    fittedW = fittedH = 0;  // new file: fit again once its size is known
                }
                // dwidth/dheight can arrive a little after FILE_LOADED. Fit once per file only:
                // aspect / crop / rotation changes keep the window and letterbox instead.
                if (st.videoW > 0 && st.videoH > 0 && fittedW == 0) {
                    trace("video size %dx%d known, fitting the window", st.videoW, st.videoH);
                    if (!pip.on) fitWindowToVideo(window, st.videoW, st.videoH);  // (a small window stays small)
                    else chrome::keepAspect(window, float(st.videoW) / st.videoH);
                    fittedW = st.videoW;
                    fittedH = st.videoH;
                }
                // the window's title: the video's (it can come a moment after the file has loaded,
                // when it was opened from Finder), "Tolga Player" when nothing plays
                {
                    static std::string shownTitle = "\x01";
                    const std::string want = st.idle || st.title.empty() ? std::string("Tolga Player") : st.title;
                    if (want != shownTitle) {
                        shownTitle = want;
                        SDL_SetWindowTitle(window, want.c_str());
                    }
                }
                redrawFrames = std::max(redrawFrames, 1);  // time label etc.
            } else if (e.type == g_mediaEvent) {
                // (the keys of other systems; see g_mediaHandler)
                if (g_mediaHandler) g_mediaHandler(e.user.code, double(reinterpret_cast<intptr_t>(e.user.data1)) / 1000.0);
            } else if (e.type == g_aboutEvent) {
                overlay.openAbout();
                redrawFrames = std::max(redrawFrames, 2);
            } else if (e.type == g_openEvent) {
                char* path = static_cast<char*>(e.user.data1);
                if (e.user.code == 3) {  // (another launch handed us files: to the front)
                    if (SDL_GetWindowFlags(window) & SDL_WINDOW_MINIMIZED) SDL_RestoreWindow(window);
                    SDL_RaiseWindow(window);
                }
                else if (e.user.code == 1) player.addSubtitle(path);
                else if (e.user.code == 2) player.append(path);
                else                       { player.load(path); holdWhileCasting(); folderNext = true; }
                SDL_free(path);
            } else {
                overlay.processEvent(e);
                redrawFrames = 2;

                switch (e.type) {
                case SDL_EVENT_QUIT:
                    running = false;
                    break;
                case SDL_EVENT_WINDOW_LEAVE_FULLSCREEN:
                    fullscreen = false;
                    macSetupWindow(window);  // SDL rebuilds the window style after fullscreen
                    break;
                case SDL_EVENT_WINDOW_ENTER_FULLSCREEN:
                    fullscreen = true;
                    break;
                case SDL_EVENT_WINDOW_FOCUS_GAINED:
                    // The default may have changed meanwhile: in Windows' settings after the
                    // button, or in Finder / the system settings for another player.
                    if (defaultAvailable) {
                        const bool isDef = defaultapp::isDefault();
                        if (isDef && offerDefault && !defaultNote.empty())
                            defaultNote = T("Done: double-clicking a video now opens Tolga Player.");
                        else if (!isDef && !offerDefault)
                            defaultNote.clear();  // another player took over: offer it again
                        offerDefault = !isDef;
                    }
                    break;
                case SDL_EVENT_WINDOW_MOUSE_ENTER:
                case SDL_EVENT_WINDOW_MOUSE_LEAVE:
                    redrawFrames = std::max(redrawFrames, 1);  // (picture in picture: the controls fade in / out)
                    break;
                case SDL_EVENT_WINDOW_RESIZED:
                    chrome::resized(window);
                    [[fallthrough]];
                case SDL_EVENT_WINDOW_PIXEL_SIZE_CHANGED:
                    redrawFrames = std::max(redrawFrames, 2);  // draw again once the size has settled
                    break;
                case SDL_EVENT_DROP_FILE:
                    trace("drop/open file: %s", e.drop.data ? e.drop.data : "");
                    macBringToFront(window);  // opened from Finder: show the window now, not seconds later
                    // dropping an .srt onto a playing video adds it as a subtitle
                    if (isSubtitleFile(e.drop.data) && !player.state().idle)
                        player.addSubtitle(e.drop.data);
                    else {
                        // one video opened (from Finder, or dropped while nothing plays): its
                        // folder's next ones follow; several dropped at once: just those
                        if (player.state().idle && player.state().playlist.empty()) folderNext = ++idleDrops == 1;
                        player.append(e.drop.data);  // dropped videos join the playlist (and play if idle)
                    }
                    break;
                case SDL_EVENT_MOUSE_BUTTON_DOWN:
                    if (e.button.button == SDL_BUTTON_LEFT && e.button.clicks == 2 && !overlay.wantsMouse() &&
                        !overlay.overPanel(e.button.x, e.button.y) && !player.state().idle)
                        toggleFullscreen();
                    // pressing on the video (not on controls) may start moving the window
                    if (e.button.button == SDL_BUTTON_LEFT && e.button.clicks == 1 && !overlay.wantsMouse() &&
                        !overlay.overPanel(e.button.x, e.button.y) && !fullscreen) {
                        winDrag.armed = true;
                        winDrag.moving = false;
                        SDL_GetGlobalMouseState(&winDrag.mouseX, &winDrag.mouseY);
                        SDL_GetWindowPosition(window, &winDrag.winX, &winDrag.winY);
                    }
                    break;
                case SDL_EVENT_MOUSE_MOTION:
                    if (winDrag.armed && (e.motion.state & SDL_BUTTON_LMASK)) {
                        float mx = 0, my = 0;
                        SDL_GetGlobalMouseState(&mx, &my);
                        const float dx = mx - winDrag.mouseX, dy = my - winDrag.mouseY;
                        // a few pixels of slack so a plain click (or double-click) stays a click
                        if (!winDrag.moving && dx * dx + dy * dy > 16.0f) winDrag.moving = true;
                        if (winDrag.moving)
                            SDL_SetWindowPosition(window, winDrag.winX + int(std::lround(dx)),
                                                  winDrag.winY + int(std::lround(dy)));
                    }
                    break;
                case SDL_EVENT_MOUSE_BUTTON_UP:
                    if (e.button.button == SDL_BUTTON_LEFT) {
                        if (winDrag.moving) {  // land exactly where the mouse let go
                            float mx = 0, my = 0;
                            SDL_GetGlobalMouseState(&mx, &my);
                            SDL_SetWindowPosition(window, winDrag.winX + int(std::lround(mx - winDrag.mouseX)),
                                                  winDrag.winY + int(std::lround(my - winDrag.mouseY)));
                        }
                        winDrag.armed = winDrag.moving = false;
                    }
                    break;
                case SDL_EVENT_KEY_DOWN: {
                    if (overlay.wantsKeyboard()) break;
                    overlay.poke();
                    // Settings > Keyboard Shortcuts is waiting for new keys for an action
                    if (const int capturing = overlay.capturingKey(); capturing >= 0) {
                        const SDL_Keycode k = e.key.key;
                        const bool modifierOnly = k == SDLK_LSHIFT || k == SDLK_RSHIFT || k == SDLK_LCTRL || k == SDLK_RCTRL ||
                                                  k == SDLK_LALT || k == SDLK_RALT || k == SDLK_LGUI || k == SDLK_RGUI;
                        if (modifierOnly) break;
                        if (k == SDLK_ESCAPE) {
                            overlay.stopCapture();
                        } else {
                            const keys::Combo c = k == SDLK_BACKSPACE || k == SDLK_DELETE ? keys::Combo{} : keys::fromEvent(e.key);
                            const keys::Action lost = keys::set(keys::Action(capturing), c);
                            if (lost != keys::None)
                                overlay.showToast(TF("\"{}\" no longer has a key.", {T(keys::label(lost))}));
                            overlay.stopCapture();
                        }
                        redrawFrames = std::max(redrawFrames, 2);
                        break;
                    }
                    if (e.key.key == SDLK_ESCAPE) {
                        if (overlay.networkOpen())       overlay.closeNetwork();
                        else if (overlay.licenseOpen())  overlay.closeLicenseDialog();
                        else if (overlay.resultsOpen())  overlay.closeResults();
                        else if (overlay.panelOpen())    overlay.closePanel();
                        else if (overlay.playlistOpen()) overlay.closePlaylist();
                        else if (pip.on)                 leavePip();
                        else if (fullscreen)     toggleFullscreen();
                        break;
                    }
#ifndef __APPLE__
                    // the keyboard's media keys (on macOS they come through Now Playing instead)
                    if (e.key.key == SDLK_MEDIA_PLAY_PAUSE || e.key.key == SDLK_MEDIA_PLAY || e.key.key == SDLK_MEDIA_PAUSE ||
                        e.key.key == SDLK_MEDIA_NEXT_TRACK || e.key.key == SDLK_MEDIA_PREVIOUS_TRACK) {
                        SDL_Event ev{};
                        ev.type = g_mediaEvent;
                        ev.user.code = e.key.key == SDLK_MEDIA_PLAY_PAUSE ? MediaTogglePause
                                     : e.key.key == SDLK_MEDIA_PLAY       ? MediaPlay
                                     : e.key.key == SDLK_MEDIA_PAUSE      ? MediaPause
                                     : e.key.key == SDLK_MEDIA_NEXT_TRACK ? MediaNext
                                                                          : MediaPrevious;
                        SDL_PushEvent(&ev);
                        break;
                    }
#endif
                    // the rest as set in Settings > Keyboard Shortcuts (see Keymap.h)
                    switch (keys::find(e.key)) {
                    case keys::PlayPause:
                        if (castActive()) airplay->setPaused(castStatus.phase != CastStatus::Phase::Paused);
                        else              player.togglePause();
                        break;
                    case keys::SeekBack:
                        if (castActive()) airplay->seek(castStatus.position - 5);
                        else              player.seekRelative(-5);
                        break;
                    case keys::SeekForward:
                        if (castActive()) airplay->seek(castStatus.position + 5);
                        else              player.seekRelative(5);
                        break;
                    case keys::VolumeUp:        player.setVolume(std::min(100.0, player.state().volume + 5)); break;
                    case keys::VolumeDown:      player.setVolume(std::max(0.0, player.state().volume - 5)); break;
                    case keys::Mute:            player.toggleMute(); break;
                    case keys::FullScreen:      toggleFullscreen(); break;
                    case keys::SubtitlesToggle: player.toggleSubVisibility(); break;
                    case keys::SubtitleCycle:   player.cycleSubtitle(); break;
                    case keys::OpenFile:        showOpenDialog(window); break;
                    case keys::OpenUrl:         openUrlDialog(); break;
                    case keys::Network:         overlay.openNetworkDialog(); dlna.discover(); break;
                    case keys::Quit:            running = false; break;
                    case keys::Screenshot:      takeScreenshot(); break;
                    case keys::SubtitlesPanel:  overlay.togglePanel(Overlay::PanelTab::Subtitles); break;
                    case keys::AudioPanel:      overlay.togglePanel(Overlay::PanelTab::Audio); break;
                    case keys::PictureInPicture: togglePip(); break;
                    case keys::Playlist:        overlay.togglePlaylist(); break;
                    case keys::Next:            player.playNext(); holdWhileCasting(); break;
                    case keys::AbLoop:
                        if (!castActive()) {
                            player.cycleAbLoop();
                            const PlayerState& pst = player.state();  // (the state before this press)
                            overlay.showToast(pst.abA < 0 ? T("Loop start set. Press L again at its end.")
                                              : pst.abB < 0 ? T("Looping between the two points. Press L to stop.")
                                                            : T("Loop off."));
                        }
                        break;
                    case keys::FrameForward: if (!castActive()) player.frameStep(false); break;
                    case keys::FrameBack:    if (!castActive()) player.frameStep(true); break;
                    default: break;
                    }
                    break;
                }
                default:
                    break;
                }
            }
            if (g_trace && SDL_GetTicksNS() - tEvent > 30000000ull)
                trace("event 0x%x took %.0f ms", unsigned(e.type), (SDL_GetTicksNS() - tEvent) / 1e6);
            tEvent = SDL_GetTicksNS();
            gotEvent = SDL_PollEvent(&e);
            if (g_trace && SDL_GetTicksNS() - tEvent > 30000000ull)
                trace("getting the next event took %.0f ms", (SDL_GetTicksNS() - tEvent) / 1e6);
            tEvent = SDL_GetTicksNS();
        }
        const Uint64 tAfterEvents = SDL_GetTicksNS();

        if (!running) break;

        // ---- the folder's next files, once listed: into the playlist (if that video still plays)
        if (folderJob) {
            std::vector<std::string> files;
            bool done = false;
            {
                std::lock_guard<std::mutex> lock(folderJob->m);
                done = folderJob->done;
                if (done) files = std::move(folderJob->files);
            }
            if (done) {
                const PlayerState& pst = player.state();
                if (!pst.idle && pst.path == folderJob->path && pst.playlist.size() <= 1)
                    for (const std::string& f : files) player.append(f);
                folderJob.reset();
            }
        }

        // ---- a shared folder being connected: the open dialog in it, once it is there
        if (!pendingShare.empty()) {
            std::error_code ec;
            if (std::filesystem::is_directory(utf8Path(pendingShare), ec)) {
                macBringToFront(window);
                showOpenDialog(window, false, pendingShare.c_str());
                pendingShare.clear();
            } else if (SDL_GetTicks() - pendingShareSince > 120000) {
                pendingShare.clear();  // (not connected: cancelled, or a wrong name)
            }
        }

        // ---- a web page's video found by yt-dlp: play it
        if (pageJob) {
            bool finished = false;
            {
            std::lock_guard<std::mutex> lock(pageJob->m);
            finished = pageJob->done;
            if (pageJob->done) {
                if (pageJob->error.empty()) {
                    trace("yt-dlp: %s (%s HLS for the TV)", pageJob->title.c_str(), pageJob->manifest.empty() ? "no" : "with");
                    if (!pageJob->manifest.empty()) g_castUrlFor[pageJob->video] = pageJob->manifest;
                    player.loadStreams(pageJob->video, pageJob->audio, pageJob->title);
                    holdWhileCasting();
                } else {
                    overlay.showToast(std::string(T("Couldn't find a video on that page.")) + "\n" + pageJob->error);
                }
                redrawFrames = std::max(redrawFrames, 1);
            }
            }
            if (finished) pageJob.reset();
        }

        // ---- a subtitle downloaded from OpenSubtitles: add it and show it
        {
            std::string lang;
            const std::string sub = online.takeDownloaded(&lang);
            if (!sub.empty() && !player.state().idle) {
                std::string name = sub.substr(sub.find_last_of("/\\") + 1);
                player.addSubtitle(sub, name, lang);
                player.setSubVisibility(true);
                overlay.showToast(online.status().message);
                if (!autoSubs.downloading) overlay.showSubtitleList();  // (found on its own: just shown)
                autoSubs.downloading = false;
                redrawFrames = std::max(redrawFrames, 2);
            }
        }

        // ---- subtitles from OpenSubtitles on their own: once this video's own settings are back
        // (a subtitle downloaded last time comes back with them), if none is in the languages
        // chosen for the search, the best one is downloaded: made for exactly this file first,
        // then the most downloaded, in the first language that has one
        {
            const PlayerState& pst = player.state();
            if (overlay.autoSubtitles() && !pst.idle && pst.path == settingsOf && restore.path.empty() &&
                autoSubs.doneFor != pst.path && !pst.tracks.empty() && SDL_GetTicks() > noteSettingsFrom + 1500) {
                autoSubs.doneFor = pst.path;
                const OpenSubtitlesSettings os = online.settings();
                const bool local = pst.path.find("://") == std::string::npos;
                bool wanted = false;  // a language of the list the video has no subtitle in
                std::stringstream ls(os.languages);
                for (std::string l; std::getline(ls, l, ',');) {
                    l.erase(std::remove(l.begin(), l.end(), ' '), l.end());
                    if (!l.empty() && !hasSubtitleIn(pst, l)) wanted = true;
                    break;  // (only the first language decides: the one the user reads best)
                }
                if (local && wanted && os.hasApiKey() && !isSoundFile(pst) && !online.status().busy) {
                    trace("subtitles: none in %s here, looking online", os.languages.c_str());
                    autoSubs.searching = true;
                    autoSubs.serial = online.status().resultsSerial;
                    autoSubs.since = SDL_GetTicks();
                    online.search(pst.path, OpenSubtitles::queryFromFileName(pst.path), os.languages);
                }
            }
            if (autoSubs.searching) {
                const OpenSubtitlesStatus s = online.status();
                if (pst.idle || pst.path != autoSubs.doneFor || SDL_GetTicks() - autoSubs.since > 60000) {
                    autoSubs.searching = false;  // another video, or no answer
                } else if (!s.searching && (s.resultsSerial != autoSubs.serial || s.error)) {
                    autoSubs.searching = false;
                    const OnlineSubtitle* best = nullptr;
                    std::stringstream ls(online.settings().languages);
                    for (std::string l; !best && std::getline(ls, l, ',');) {
                        l.erase(std::remove(l.begin(), l.end(), ' '), l.end());
                        if (l.empty() || hasSubtitleIn(pst, l)) continue;
                        for (const OnlineSubtitle& r : s.results) {
                            std::string rl = r.language;
                            for (char& c : rl) c = char(std::tolower(static_cast<unsigned char>(c)));
                            for (char& c : l) c = char(std::tolower(static_cast<unsigned char>(c)));
                            if (rl.substr(0, rl.find('-')) != l.substr(0, l.find('-'))) continue;
                            auto rank = [](const OnlineSubtitle& x) {
                                return std::make_tuple(x.hashMatch, !x.hearingImpaired, x.downloads);
                            };
                            if (!best || rank(r) > rank(*best)) best = &r;
                        }
                    }
                    if (best) {
                        trace("subtitles: downloading %s (%s)", best->fileName.c_str(), best->language.c_str());
                        autoSubs.downloading = true;
                        online.download(*best);
                    } else {
                        trace("subtitles: nothing online for this video");
                    }
                }
            }
            // a download that failed (the daily limit...): a later one by hand opens the list again
            if (autoSubs.downloading) {
                const OpenSubtitlesStatus s = online.status();
                if (!s.busy && s.downloadingId == 0 && s.error) autoSubs.downloading = false;
            }
        }

        // ---- this video's settings: put back after opening, noted while it plays
        {
            const PlayerState& pst = player.state();
            if (!restore.path.empty() && (pst.idle || pst.path != restore.path || SDL_GetTicks() > restore.until)) {
                if (!pst.idle && pst.path == restore.path) {
                    trace("settings: not all of this video's could be put back");
                    settingsOf = restore.path;
                }
                restore.path.clear();
                noteSettingsFrom = SDL_GetTicks() + 500;
            } else if (!restore.path.empty() && !pst.tracks.empty() && SDL_GetTicks() - restore.lastTry > 250) {
                restore.lastTry = SDL_GetTicks();
                const VideoSetup& s = restore.setup;
                if (!restore.basicsDone) {
                    // remembered, or the defaults (a video opened for the first time)
                    restore.basicsDone = true;
                    overlay.restoreVideoSettings(s.aspect, s.crop, s.eq, s.eqPreset);
                    player.setEqualizer(s.eq);
                    player.setAspect(Overlay::aspectValue(s.aspect));
                    player.setCrop(Overlay::cropValue(s.crop));
                    player.setRotate(s.rotate);
                    player.setPicture("brightness", s.brightness);
                    player.setPicture("contrast", s.contrast);
                    player.setPicture("saturation", s.saturation);
                    player.setPicture("gamma", s.gamma);
                    player.setPicture("hue", s.hue);
                    player.setAudioDelay(s.audioDelay);
                    player.setSubDelay(s.subDelay);
                    if (restore.remembered) {
                        player.setSubVisibility(s.subVisible);
                        player.setSecondarySubVisibility(s.secondaryVisible);
                    }
                    trace("settings: %s", restore.remembered ? "this video's put back" : "the defaults (a new video)");
                }
                bool done = true;
                if (restore.remembered) {
                    auto selected = [&](const char* type, int64_t id) {
                        for (const Track& t : pst.tracks)
                            if (t.type == type && t.id == id) return t.selected;
                        return false;
                    };
                    // an external subtitle (downloaded, converted from pictures) that isn't loaded: load it
                    auto load = [&](const TrackRef& r, bool& added) {
                        std::error_code ec;
                        if (r.external && !added && !r.file.empty() && std::filesystem::exists(utf8Path(r.file), ec)) {
                            added = true;
                            player.addSubtitle(r.file, r.title, r.lang);
                        }
                    };
                    // sound
                    if (!s.audio.off) {
                        const int64_t id = s.audio.find(pst, "audio");
                        if (id >= 0 && !selected("audio", id)) { player.selectAudio(id); done = false; }
                    }
                    // the second subtitle first: loading a file selects it as the first one
                    if (s.secondary.off) {
                        if (pst.secondarySid >= 0) { player.selectSecondarySubtitle(-1); done = false; }
                    } else {
                        const int64_t id = s.secondary.find(pst, "sub");
                        if (id < 0) { load(s.secondary, restore.secondaryAdded); done = !restore.secondaryAdded ? done : false; }
                        else if (pst.secondarySid != id) { player.selectSecondarySubtitle(id); done = false; }
                    }
                    if (s.sub.off) {
                        bool any = false;
                        for (const Track& t : pst.tracks)
                            if (t.type == "sub" && t.selected && t.id != pst.secondarySid) any = true;
                        if (any) { player.selectSubtitle(-1); done = false; }
                    } else {
                        const int64_t id = s.sub.find(pst, "sub");
                        if (id < 0) { load(s.sub, restore.subAdded); done = !restore.subAdded ? done : false; }
                        else if (!selected("sub", id)) { player.selectSubtitle(id); done = false; }
                    }
                }
                if (done) {
                    settingsOf = restore.path;
                    restore.path.clear();
                    noteSettingsFrom = SDL_GetTicks() + 500;
                }
            }
            // noted once a second while it plays (written to disk now and then)
            if (restore.path.empty() && !pst.idle && pst.path == settingsOf && SDL_GetTicks() > noteSettingsFrom &&
                SDL_GetTicks() - lastNoted > 1000 && !pst.tracks.empty()) {
                lastNoted = SDL_GetTicks();
                VideoSetup s;
                for (const Track& t : pst.tracks) {
                    if (!t.selected) continue;
                    if (t.type == "audio") s.audio = TrackRef::of(t);
                    else if (t.type == "sub" && t.id != pst.secondarySid) s.sub = TrackRef::of(t);
                    else if (t.type == "sub") s.secondary = TrackRef::of(t);
                }
                s.subVisible = pst.subVisible;
                s.secondaryVisible = pst.secondarySubVisible;
                s.subDelay = pst.subDelay;
                s.audioDelay = pst.audioDelay;
                s.brightness = pst.brightness;
                s.contrast = pst.contrast;
                s.saturation = pst.saturation;
                s.gamma = pst.gamma;
                s.hue = pst.hue;
                s.rotate = pst.rotate;
                s.aspect = overlay.aspectIndex();
                s.crop = overlay.cropIndex();
                std::copy(overlay.eqGains(), overlay.eqGains() + 10, s.eq);
                s.eqPreset = overlay.eqPreset();
                videoSettings.put(pst.path, s);
            }
        }

        // ---- Now Playing (macOS Control Center): when something changes, not every frame (the
        // system moves the time on by itself while it plays)
        {
            const PlayerState& pst = player.state();
#ifdef __APPLE__
            // its picture: the seek bar's preview nearest to where the video is (a new one as it
            // moves on to the next preview's time)
            {
                static std::string artPath;
                static Uint64 artChecked = 0;
                if (pst.path != artPath) {
                    artPath = pst.path;
                    if (artIndex >= 0 || g_coverShown.load() == g_coverGen.load()) macMediaSetArtwork(nullptr, 0, 0);
                    artIndex = -1;
                }
                if (!pst.idle && SDL_GetTicks() - artChecked > 500) {
                    artChecked = SDL_GetTicks();
                    artworkAt(castStatus.active() ? castStatus.position : pst.timePos);
                }
            }
#endif
            // ---- the cover, once the file's tracks are known: a movie's poster (OpenSubtitles), or a
            // song's / album's cover (iTunes search) for a sound file. Shown in Control Center
            // (macOS); a sound file without a picture of its own takes it to the TV too.
            {
                static std::string coverPath;
                static bool coverAsked = false;
                static Uint64 coverSince = 0;
                if (pst.path != coverPath) {
                    coverPath = pst.path;
                    coverAsked = false;
                    coverSince = SDL_GetTicks();
                    ++g_coverGen;
                }
                if (!coverAsked && !pst.idle && !pst.path.empty() && !pst.tracks.empty() &&
                    SDL_GetTicks() - coverSince > 100) {
                    coverAsked = true;
                    const uint64_t gen = g_coverGen.load();
                    if (isSoundFile(pst)) {
                        addEmbeddedLyrics(player, pst);  // (the file's own, timed; a .lrc beside it mpv loads itself)
                        const std::string artist = player.propertyString("metadata/by-key/artist");
                        const std::string album = player.propertyString("metadata/by-key/album");
                        const std::string title = player.propertyString("metadata/by-key/title");
                        const bool byAlbum = !artist.empty() && !album.empty();
                        std::string term = byAlbum            ? artist + " " + album
                                           : !artist.empty() && !title.empty() ? artist + " " + title
                                                                               : OpenSubtitles::queryFromFileName(pst.path);
                        const std::string path = pst.path;
                        bool ownPicture = false;
                        for (const Track& t : pst.tracks) ownPicture |= t.type == "video";
                        {
                            std::lock_guard<std::mutex> lock(g_musicCoverMutex);
                            g_musicCover.askedFor = path;
                            g_musicCover.answered = false;
                        }
                        online.findMusicCover(term, byAlbum, [gen, path, ownPicture, &player](std::string image, std::string file) {
                            if (gen != g_coverGen.load()) return;  // another file by now
                            const bool jpeg = image.size() > 2 && (unsigned char)image[0] == 0xFF;
                            {
                                std::lock_guard<std::mutex> lock(g_musicCoverMutex);
                                if (!image.empty()) {
                                    g_musicCover.forPath = path;
                                    g_musicCover.file = file;
                                    g_musicCover.codec = jpeg ? "mjpeg" : "png";
                                }
                                if (g_musicCover.askedFor == path) g_musicCover.answered = true;
                            }
                            pushWake();  // (a cast waiting for it goes on)
                            if (image.empty()) return;
                            g_coverShown = gen;
                            macMediaSetArtworkImage(image);
                            // shown in the window too, as a file's own cover is
                            if (!ownPicture) player.addCoverPicture(file);
                        });
                    } else {
#ifdef __APPLE__  // (a movie's poster is only for Control Center)
                        const bool stream = pst.path.find("://") != std::string::npos;  // (by the title then; files: hash, name)
                        online.findCover(stream ? std::string() : pst.path, stream ? pst.title : std::string(),
                                         [gen](std::string image) {
                                             if (gen != g_coverGen.load()) return;  // another video by now
                                             g_coverShown = gen;
                                             macMediaSetArtworkImage(image);
                                         });
#endif
                    }
                }
            }
            const bool tv = castStatus.active();
            const bool active = !pst.idle;
            const double pos = tv ? castStatus.position : pst.timePos;
            const bool playing = tv ? castStatus.phase == CastStatus::Phase::Playing : !pst.paused;
            static bool shownActive = false, shownPlaying = false;
            static std::string shownTitle;
            static double shownPos = 0, shownDuration = 0;
            static Uint64 shownAt = 0;
            const double expected = shownPos + (shownPlaying ? (SDL_GetTicks() - shownAt) / 1000.0 : 0.0);
            if (active != shownActive || playing != shownPlaying || pst.title != shownTitle ||
                std::abs(pst.duration - shownDuration) > 0.5 || (active && std::abs(pos - expected) > 2.0)) {
                macMediaUpdate(active, pst.title.empty() ? pst.path : pst.title, pst.duration, pos, playing);
                shownActive = active;
                shownPlaying = playing;
                shownTitle = pst.title;
                shownPos = pos;
                shownDuration = pst.duration;
                shownAt = SDL_GetTicks();
            }
        }

        // ---- video quality: the battery saver on battery (Automatic) or as chosen
        {
            static Uint64 lastPowerCheck = 0;
            static bool onBattery = false;
            if (lastPowerCheck == 0 || SDL_GetTicks() - lastPowerCheck > 5000) {
                lastPowerCheck = SDL_GetTicks();
                onBattery = SDL_GetPowerInfo(nullptr, nullptr) == SDL_POWERSTATE_ON_BATTERY;
            }
            overlay.setOnBattery(onBattery);
            const Overlay::VideoQuality q = overlay.videoQuality();
            const bool saver = q == Overlay::VideoQuality::BatterySaver ||
                               (q == Overlay::VideoQuality::Automatic && onBattery);
            static int applied = -1;
            if (int(saver) != applied) {
                applied = int(saver);
                player.setBatterySaver(saver);
                trace("video quality: %s%s", saver ? "battery saver" : "best",
                      q == Overlay::VideoQuality::Automatic ? (onBattery ? " (on battery)" : " (plugged in)") : "");
            }
        }

        // ---- the glow (Settings > While Music Plays): lights in the cover's colors that breathe
        // with the sound. Its loudness comes from a meter mpv runs on the sound; the cover is
        // the file's own (from ffmpeg, on a thread) or the one found online.
        {
            const PlayerState& pst = player.state();
            const Overlay::VideoQuality q = overlay.videoQuality();
            const bool saver = q == Overlay::VideoQuality::BatterySaver ||
                               (q == Overlay::VideoQuality::Automatic && overlay.onBattery());
            // (Automatic: the glow plugged in, the cover on battery; the battery saver chosen by
            // hand shows the cover too)
            const Overlay::MusicView mv = overlay.musicView();
            const bool wantGlow = mv == Overlay::MusicView::Glow ? q != Overlay::VideoQuality::BatterySaver
                                : mv == Overlay::MusicView::Automatic ? !saver && !overlay.onBattery()
                                                                      : false;
            const bool glow = !pst.idle && wantGlow && !castStatus.active() && isSoundFile(pst);
            overlay.setGlow(glow);
            player.setLevelMeter(glow);
            if (glow) {
                // The loudness against the song's own: mastered music sits around -10..-16 dB
                // the whole time, so the level is how far above its recent average the sound is
                // now (a beat, a chorus), not the plain dB.
                const double db = player.loudnessDb();
                static double avg = -20.0;
                if (db > -90.0) avg += (db - avg) * 0.02;  // (about 1.5 s at 30 frames a second)
                overlay.setGlowLevel(db > -90.0 ? float(std::clamp((db - avg + 4.0) / 9.0, 0.0, 1.0)) : 0.0f);
            }
            static std::string glowCoverFor;
            static std::mutex glowMutex;
            static std::string glowPendingFor, glowPendingImage;
            static std::string glowWanted;  // the file whose cover is being read now (glowMutex)
            auto useCover = [&](const std::string& image) {
                std::vector<uint8_t> px;
                int w = 0, h = 0;
                if (!image.empty() &&
                    decodeImage(reinterpret_cast<const uint8_t*>(image.data()), image.size(), px, w, h)) {
                    renderer.setCover(w, h, px);
                    overlay.setGlowCover(true, float(w) / float(h), coverPalette(px, w, h));
                } else {
                    overlay.setGlowCover(false, 1.0f, {});
                }
            };
            if (glow && glowCoverFor != pst.path) {
                bool own = false;
                for (const Track& t : pst.tracks) own |= t.type == "video" && t.externalFile.empty();
                std::string online;
                {
                    std::lock_guard<std::mutex> lock(g_musicCoverMutex);
                    if (g_musicCover.forPath == pst.path) online = g_musicCover.file;
                }
                if (own) {
                    glowCoverFor = pst.path;
                    overlay.setGlowCover(false, 1.0f, {});
                    const std::string path = pst.path;
                    {
                        std::lock_guard<std::mutex> lock(glowMutex);
                        glowWanted = path;
                    }
                    std::thread([path] {
                        std::string png = embeddedCover(path);
                        std::lock_guard<std::mutex> lock(glowMutex);
                        // (a song skipped quickly: its cover, read after the next one's, must not
                        // take the place of the one now wanted)
                        if (path != glowWanted) return;
                        glowPendingFor = path;
                        glowPendingImage = std::move(png);
                        pushWake();
                    }).detach();
                } else if (!online.empty()) {
                    glowCoverFor = pst.path;
                    std::ifstream in(utf8Path(online), std::ios::binary);
                    useCover(std::string((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>()));
                } else {
                    overlay.setGlowCover(false, 1.0f, {});  // (none yet: the online one may still come)
                }
            }
            {
                std::string image;
                bool ready = false;
                {
                    std::lock_guard<std::mutex> lock(glowMutex);
                    if (!glowPendingFor.empty()) {
                        ready = glowPendingFor == pst.path;
                        image.swap(glowPendingImage);
                        glowPendingFor.clear();
                    }
                }
                if (ready) useCover(image);
            }
        }

        // ---- a picture subtitle read as text: add it and show it (it then goes to the TV)
        {
            const SubtitleOcr::Status ocr = subtitleOcr.status();
            const PlayerState& pst = player.state();
            // the track added from a file (by its name: mpv may spell the folder differently)
            auto trackOfFile = [&](const std::string& file) -> int64_t {
                if (file.empty()) return -1;
                const std::string name = file.substr(file.find_last_of("/\\") + 1);
                for (const Track& t : pst.tracks)
                    if (t.type == "sub" && t.external && t.externalFile.size() >= name.size() &&
                        t.externalFile.compare(t.externalFile.size() - name.size(), name.size(), name) == 0)
                        return t.id;
                return -1;
            };
            // where the movie is (a jump there is read first); on the TV only while it plays: while
            // it loads, the position means nothing
            if (ocr.state == SubtitleOcr::State::Running && !pst.idle && pst.path == ocr.video) {
                if (!castStatus.active())
                    subtitleOcr.watch(pst.timePos);
                else if (castStatus.phase == CastStatus::Phase::Playing || castStatus.phase == CastStatus::Phase::Paused)
                    subtitleOcr.watch(castStatus.position);
            }
            if (ocr.state == SubtitleOcr::State::Running && (pst.idle || pst.path != ocr.video)) {
                subtitleOcr.cancel();  // another video was opened
            } else if (ocr.state == SubtitleOcr::State::Running && ocr.partialSerial != ocrPartialSeen &&
                       !ocr.partial.empty()) {
                // the next minutes from where the movie is: shown (and sent to the TV) already;
                // after a jump, a newer part takes the place of the one before
                ocrPartialSeen = ocr.partialSerial;
                const int64_t before = ocr.partial != ocrPartialShown ? trackOfFile(ocrPartialShown) : -1;
                ocrPartialShown = ocr.partial;
                if (before >= 0) castTrackHoldUntil = SDL_GetTicks() + 1500;
                addTextSubtitle(ocr.partial, ocr.trackId);
                if (before >= 0) player.removeSubtitle(before);
                overlay.showToast(T("The subtitles for the next minutes are ready; the rest follow."));
                redrawFrames = std::max(redrawFrames, 2);
            } else if (ocr.state == SubtitleOcr::State::Done || ocr.state == SubtitleOcr::State::Failed) {
                subtitleOcr.acknowledge();
                ocrPartialSeen = 0;
                // the first part's track, if it was added (it gives way to the whole film's)
                const int64_t partialId = trackOfFile(ocrPartialShown);
                ocrPartialShown.clear();
                if (ocr.state == SubtitleOcr::State::Done && !pst.idle && pst.path == ocr.video) {
                    // adding one and removing the other is one change for the TV, not two
                    castTrackHoldUntil = SDL_GetTicks() + 1500;
                    addTextSubtitle(ocr.output, ocr.trackId);
                    if (partialId >= 0) player.removeSubtitle(partialId);
                    overlay.showToast(T("Subtitles converted to text."));
                } else if (ocr.state == SubtitleOcr::State::Failed) {
                    overlay.showToast(ocr.error.empty() ? T("Couldn't read text from these subtitles.") : T(ocr.error.c_str()));
                }
                redrawFrames = std::max(redrawFrames, 2);
            }
        }

        // ---- casting status (updated from the network thread, polled here)
        if (!castAfterLoad.empty()) {
            const PlayerState& pst = player.state();
            if (castTarget != castAfterLoad || pst.idle) {
                castAfterLoad.clear();  // the cast ended meanwhile
            } else if ((!pst.tracks.empty() && !musicCoverPending(pst)) || SDL_GetTicks() - castAfterLoadSince > 3000) {
                const std::string target = castAfterLoad;
                castAfterLoad.clear();
                startCast(target, castAfterLoadFrom);
            }
        }
        // a newer Tolga Player: the daily check when due; drawn again when its state changes
        // (the check and the download run on a thread of their own: nothing else redraws then)
        {
            updater.poll();
            const UpdateStatus us = updater.status();
            static std::string shown;
            const std::string now = std::to_string(int(us.state)) + us.version + std::to_string(int(us.progress * 100));
            if (now != shown) {
                shown = now;
                redrawFrames = std::max(redrawFrames, 1);
            }
        }
        castStatus = airplay->status();
        // ---- the next episode: a card in the last 10 seconds of a video ("Play Now" / "Cancel")
        {
            const PlayerState& pst = player.state();
            int secs = -1;
            std::string nextName;
            const bool hasNext = pst.playlistPos >= 0 &&
                                 (pst.playlistPos + 1 < int(pst.playlist.size()) || (pst.loopPlaylist && pst.playlist.size() > 1));
            if (!pst.idle && hasNext && !pst.loopFile && overlay.nextEpisodes() && nextCancelledFor != pst.path &&
                !isSoundFile(pst)) {
                const bool tv = castStatus.active() && pst.path == castPath;
                const double pos = tv ? castStatus.position : pst.timePos;
                const double dur = tv ? castStatus.duration : pst.duration;
                const double left = dur - pos;
                if (dur > 90 && left > 0.3 && left <= 10.0) {
                    secs = int(std::ceil(left));
                    const size_t ni = pst.playlistPos + 1 < int(pst.playlist.size()) ? size_t(pst.playlistPos + 1) : 0;
                    const PlaylistEntry& ne = pst.playlist[ni];
                    const std::string given = givenTitle(ne.path);  // (a media server's file: its name there)
                    nextName = !ne.title.empty() ? ne.title : !given.empty() ? given : ne.path.substr(ne.path.find_last_of("/\\") + 1);
                    if (ne.title.empty() && given.empty()) {
                        const size_t dot = nextName.find_last_of('.');
                        if (dot != std::string::npos && dot > 0) nextName.erase(dot);
                    }
                }
            }
            if (secs != nextShown) {
                nextShown = secs;
                overlay.setNextUp(nextName, secs);
                redrawFrames = std::max(redrawFrames, 1);
            }
        }
        // where the video is now (on the TV while casting), to continue from there next time
        if (const PlayerState& pst = player.state(); !pst.idle && pst.duration > 0) {
            if (!castStatus.active()) positions.update(pst.path, pst.timePos, pst.duration);
            else if (pst.path == castPath) positions.update(pst.path, castStatus.position, pst.duration);
        }
        if (castStatus.notice != lastCastNotice) {
            if (!castStatus.notice.empty()) overlay.showToast(T(castStatus.notice.c_str()));
            lastCastNotice = castStatus.notice;
        }
        if (castStatus.phase != lastCastPhase) {
            using P = CastStatus::Phase;
            if (castStatus.phase == P::Failed) {
                overlay.showToast(T(castStatus.error.c_str()));  // the module's English, translated when known
                stopCast(false);
            } else if (castStatus.phase == P::Ended) {
                const std::string name = castStatus.deviceName;
                if (nextCancelledFor != castPath && player.playNext()) {
                    player.setPause(true);  // the file-loaded handler sends it to the TV
                    // next video of the playlist: keep casting (the file-loaded handler sends it)
                    overlay.showToast(TF("Playing the next video on {}.", {name}));
                    watched[player.state().path] = 1.0f;
                } else {
                    overlay.showToast(TF("Finished playing on {}.", {name}));
                    airplay->stopCast();
                    castTarget.clear();
                    castStatus = CastStatus{};
                    if (!player.state().idle) player.seekAbsolute(0, true);  // stay paused at the start
                }
            }
            lastCastPhase = castStatus.phase;
            redrawFrames = std::max(redrawFrames, 1);
        }
        // ---- keep audio/subtitle tracks in step between Tolga and the TV
        if (castStatus.active() && !castTarget.empty()) {
            const PlayerState& pst = player.state();
            using P = CastStatus::Phase;
            const bool live = castStatus.phase == P::Playing || castStatus.phase == P::Paused;
            // (only for the file on the TV: another one being opened empties the track list
            // first, which isn't a change of this file's tracks; that one goes with castAfterLoad)
            const bool sameFile = pst.path == castPath && castAfterLoad.empty() && !pst.tracks.empty();
            if (!pst.idle && sameFile && trackSignature(pst) != castTrackSig && (live || castStatus.phase == P::Loading) &&
                SDL_GetTicks() >= castTrackHoldUntil) {
                // a subtitle file was added: package again and continue on the TV where it is
                std::fprintf(stderr, "[airplay] tracks changed, sending the video again\n");
                const double pos = castStatus.position;
                const std::string target = castTarget;
                player.seekAbsolute(pos, true);
                startCast(target, pos);
            } else if (castStatus.hls && live && std::abs(pst.subDelay - castStatus.subtitleDelay) > 0.05) {
                // Subtitle delay on the TV: its subtitles are rewritten with the new timing and
                // the video is sent again from where it is. Wait until the slider rests first.
                if (std::abs(pst.subDelay - pendingSubDelay) > 0.001) {
                    pendingSubDelay = pst.subDelay;
                    subDelayChangedAt = SDL_GetTicks();
                } else if (SDL_GetTicks() - subDelayChangedAt > 700) {
                    std::fprintf(stderr, "[airplay] subtitle delay %.1f s, sending the video again\n", pst.subDelay);
                    const double pos = castStatus.position;
                    const std::string target = castTarget;
                    player.seekAbsolute(pos, true);
                    overlay.showToast(TF("Updating subtitle timing on {}...", {castStatus.deviceName}));
                    startCast(target, pos);
                }
                redrawFrames = std::max(redrawFrames, 1);
            } else if (castStatus.hls && live && sameFile) {
                if (castStatus.selectionSerial != castSeenSerial) {
                    // the TV reports its tracks (e.g. changed with the Siri remote): mirror them here
                    const bool firstReport = castSeenSerial == 0;
                    castSeenSerial = castStatus.selectionSerial;
                    // The sound picked here wins too: the Apple TV may start with the file's default
                    // (or one in its own language). Only a TrueHD / DTS one may have been swapped by
                    // the module for the same language in Dolby Digital (Plus): that one stays.
                    if (firstReport) {
                        castWantAudio = castSentAudio;
                        castWantAudioUntil = SDL_GetTicks() + 10000;
                    }
                    const bool holding = SDL_GetTicks() < castWantAudioUntil;
                    const int64_t pickedAudio = holding ? castWantAudio : castSentAudio;
                    bool keepAudio = false;
                    if (holding && pickedAudio >= 0 && castStatus.tvAudio >= 0 && castStatus.tvAudio != pickedAudio) {
                        const Track* mine = nullptr;
                        const Track* tv = nullptr;
                        for (const Track& t : pst.tracks)
                            if (t.type == "audio") {
                                if (t.id == pickedAudio) mine = &t;
                                if (t.id == castStatus.tvAudio) tv = &t;
                            }
                        const bool swappable = mine && mine->codec != "eac3" && mine->codec != "ac3" &&
                                               mine->codec != "aac" && mine->channels > 2;
                        const bool swapped = swappable && tv && (tv->codec == "eac3" || tv->codec == "ac3") &&
                                             tv->lang == mine->lang;
                        keepAudio = mine && !swapped;
                        if (!keepAudio) castWantAudioUntil = 0;  // the TV's one stays
                    }
                    castSentAudio = castStatus.tvAudio;
                    if (keepAudio) {
                        std::fprintf(stderr, "[sync] the TV took audio %lld, sending audio %lld chosen here\n",
                                     (long long)castStatus.tvAudio, (long long)pickedAudio);
                        airplay->selectAudio(pickedAudio);
                        castSentAudio = pickedAudio;
                    }
                    // The TV's first report after the start: the Apple TV picks subtitles by its own
                    // settings and languages, not always the one marked as the default (e.g. not
                    // a downloaded Turkish one). The subtitle chosen here wins: sent to the TV
                    // instead of being turned off here. (The sound: see above.)
                    const bool keepSub = firstReport && castStatus.tvSub != castSentSub;
                    if (keepSub) {
                        std::fprintf(stderr, "[sync] the TV started with sub %lld, sending sub %lld chosen here\n",
                                     (long long)castStatus.tvSub, (long long)castSentSub);
                        airplay->selectSubtitle(castSentSub);
                    } else {
                        castSentSub = castStatus.tvSub;
                    }
                    // mpv takes a moment to switch: until it has, the old tracks it still reports
                    // must not be sent back to the TV as if the user had picked them (that sent
                    // the TV back and forth, and could leave the subtitle off on one side)
                    castMirrorUntil = SDL_GetTicks() + 2000;
                    std::fprintf(stderr, "[sync] TV has audio %lld sub %lld; here audio %lld sub %lld (visible %d)\n",
                                 (long long)castStatus.tvAudio, (long long)castStatus.tvSub,
                                 (long long)selectedTrack(pst, "audio"), (long long)selectedTrack(pst, "sub"), int(pst.subVisible));
                    if (!keepAudio && castStatus.tvAudio >= 0 && castStatus.tvAudio != selectedTrack(pst, "audio"))
                        player.selectAudio(castStatus.tvAudio);
                    // (a picture subtitle here stays when the TV shows its text counterpart)
                    if (!keepSub && castStatus.tvSub != selectedTrack(pst, "sub") &&
                        castStatus.tvSub != tvSubtitleFor(pst, selectedTrack(pst, "sub"))) {
                        player.selectSubtitle(castStatus.tvSub);
                        if (castStatus.tvSub >= 0 && !pst.subVisible) player.setSubVisibility(true);
                    }
                } else {
                    const int64_t aid = selectedTrack(pst, "audio");
                    const int64_t sid = tvSubtitleFor(pst, selectedTrack(pst, "sub"));  // what the TV can show
                    const bool caughtUp = (aid == castSentAudio || castSentAudio < 0) && sid == castSentSub;
                    if (caughtUp) castMirrorUntil = 0;
                    if (SDL_GetTicks() >= castMirrorUntil) {
                        if (aid != castSentAudio && aid >= 0) {
                            std::fprintf(stderr, "[sync] audio %lld picked here -> TV\n", (long long)aid);
                            airplay->selectAudio(aid);
                            castSentAudio = aid;
                            castWantAudio = aid;
                        }
                        if (sid != castSentSub) {
                            std::fprintf(stderr, "[sync] sub %lld picked here -> TV\n", (long long)sid);
                            airplay->selectSubtitle(sid);
                            castSentSub = sid;
                        }
                    }
                }
            }
        }

        // keep the time label ticking while the TV plays (a few times per second is plenty);
        // about 30 times a second while the cast screen shows, for its animation
        const Uint64 castEvery = player.state().idle ? 250 : 33;
        if (castStatus.active() && !windowHidden && SDL_GetTicks() - lastCastRedraw >= castEvery) {
            lastCastRedraw = SDL_GetTicks();
            redrawFrames = std::max(redrawFrames, 1);
        }
        // the control bar's playing bars, about 20 times a second while they show
        static Uint64 lastBarsRedraw = 0;
        if ((barsMoving && SDL_GetTicks() - lastBarsRedraw >= 50) || (glowing && SDL_GetTicks() - lastBarsRedraw >= 33)) {
            lastBarsRedraw = SDL_GetTicks();
            redrawFrames = std::max(redrawFrames, 1);
        }

        if (!newFrame && redrawFrames <= 0 && !overlay.isAnimating()) continue;
        if (redrawFrames > 0) --redrawFrames;

        // ---- render
        if (g_trace && SDL_GetTicksNS() - tAfterEvents > 30000000ull)
            trace("between the events and drawing: %.0f ms", (SDL_GetTicksNS() - tAfterEvents) / 1e6);
        const Uint64 tDrawCall = SDL_GetTicksNS();
        OverlayActions act = drawFrame();
        // what the phone remote asked for, done like the same click here (on the TV while casting)
        if (remote.running()) {
            const PlayerState& rs = player.state();
            for (const RemoteCommand& c : remote.takeCommands()) {
                const double v = std::atof(c.value.c_str());
                if (c.name == "toggle")          act.togglePause = !act.togglePause;
                else if (c.name == "seek")       act.seekRelative += v;
                else if (c.name == "seekto")     { act.seekAbsolute = true; act.seekExact = true; act.seekTo = std::max(0.0, v); }
                else if (c.name == "volume")     { act.setVolume = true; act.volume = std::clamp(v, 0.0, 100.0); }
                else if (c.name == "mute")       act.toggleMute = true;
                else if (c.name == "audio")      { act.selectAudio = true; act.audioId = int64_t(v); }
                else if (c.name == "sub") {
                    act.selectSub = true;
                    act.subId = int64_t(v);
                    if (v >= 0) { act.setSubVisible = true; act.subVisible = true; }  // (hidden with V before)
                }
                else if (c.name == "play")       act.playlistPlay = int(v);
                else if (c.name == "next" && rs.playlistPos + 1 < int(rs.playlist.size())) act.playlistPlay = rs.playlistPos + 1;
                else if (c.name == "prev")       act.playlistPlay = std::max(0, rs.playlistPos - 1);
                else if (c.name == "fullscreen") act.toggleFullscreen = true;
                else if (c.name == "castmenu")   act.airplayMenuOpened = true;  // (the list found again)
                else if (c.name == "cast" && hasAirPlay) {  // an Apple TV's ID, or "" for this computer
                    act.selectCastTarget = true;
                    act.castTarget = c.value;
                }
            }
        }
        if (act.remoteChanged) applyRemote();
        if (g_trace && SDL_GetTicksNS() - tDrawCall > 30000000ull)
            trace("drawing took %.0f ms", (SDL_GetTicksNS() - tDrawCall) / 1e6);
        tAfterDraw = SDL_GetTicksNS();
        const PlayerState& st = player.state();
        if (act.openLicense) { licenseError.clear(); overlay.openLicenseDialog(); }
        if (act.closeLicense) overlay.closeLicenseDialog();
        if (act.openWebsite) SDL_OpenURL(TOLGA_WEBSITE);
        if (act.openBuyPage) {
            const std::string url = hasAirPlay ? licenseInfo.buyUrl : std::string(TOLGA_WEBSITE);
            if (!url.empty()) SDL_OpenURL(url.c_str());
        }
        if (act.activateLicense) {
            if (airplay->activate(act.licenseKey, licenseError)) {
                overlay.closeLicenseDialog();
                overlay.showToast(TF("Thank you! Tolga is licensed to {}.", {airplay->license().email}));
            }
        }

        // hide the mouse cursor together with the controls during playback
        if (overlay.controlsHidden() && !st.idle) SDL_HideCursor();
        else                                      SDL_ShowCursor();

        // ---- apply what the user did in the overlay
        if (act.togglePause) {
            if (castActive()) airplay->setPaused(castStatus.phase != CastStatus::Phase::Paused);
            else              player.togglePause();
        }
        if (act.toggleMute)        player.toggleMute();
        if (act.toggleFullscreen)  toggleFullscreen();
        if (act.minimizeWindow)    SDL_MinimizeWindow(window);
        if (act.toggleMaximize) {
            if (SDL_GetWindowFlags(window) & SDL_WINDOW_MAXIMIZED) SDL_RestoreWindow(window);
            else                                                   SDL_MaximizeWindow(window);
        }
        if (act.closeWindow) {
            SDL_Event quit{};
            quit.type = SDL_EVENT_QUIT;
            SDL_PushEvent(&quit);
        }
        if (act.openFile)          showOpenDialog(window);
        if (act.openUrlDialog)     openUrlDialog();
        if (act.openNetwork)       { overlay.openNetworkDialog(); dlna.discover(); }
        if (act.netSearch)         dlna.discover();
        if (!act.netServer.empty()) {
            for (const DlnaServer& s : dlna.servers())
                if (s.id == act.netServer) dlna.browse(s, act.netObject);
        }
        if (!act.netOpen.empty()) {
            player.load(act.netOpen[0], act.netTitles[0]);
            for (size_t i = 1; i < act.netOpen.size(); ++i) player.append(act.netOpen[i], act.netTitles[i]);
            holdWhileCasting();
        }
        if (!act.smbConnect.empty()) connectShare(act.smbConnect);
        if (!act.openUrl.empty())  openUrl(act.openUrl);
        if (!act.openPath.empty()) { player.load(act.openPath.c_str()); holdWhileCasting(); folderNext = true; }
        if (act.nextPlayNow) {
            const PlayerState& pst = player.state();
            if (pst.playlistPos >= 0 && pst.playlistPos + 1 < int(pst.playlist.size())) {
                player.playIndex(pst.playlistPos + 1);
                holdWhileCasting();
            } else if (pst.loopPlaylist && !pst.playlist.empty()) {
                player.playIndex(0);
                holdWhileCasting();
            }
        }
        if (act.nextCancel) {
            nextCancelledFor = player.state().path;
            player.setStopAtEnd(true);
        }
        if (act.continuePlaylist && lastPlaylist.pos >= 0) {
            // the video it was at first (it plays at once, from where it was left), the others
            // after it, then it is moved back to its place in the list
            const LastPlaylist l = lastPlaylist;
            player.load(l.paths[size_t(l.pos)]);
            for (size_t i = 0; i < l.paths.size(); ++i)
                if (int(i) != l.pos) player.append(l.paths[i]);
            if (l.pos > 0) player.movePlaylistEntry(0, l.pos + 1);
            holdWhileCasting();
        }
        if (act.clearRecent)       recent.clear();
        if (act.updateNow) updater.update();
        if (act.updateCheck) updater.checkNow();
        if (act.updateAutomatic) updater.setAutomatic(!updater.automatic());
        if (act.updateRestart) running = false;  // (put in place as Tolga quits, then started again)
        if (act.makeDefaultPlayer) {
            defaultNote = defaultapp::makeDefault();
            offerDefault = !defaultapp::isDefault();
        }
        if (act.seekRelative != 0) {
            if (castActive()) airplay->seek(castStatus.position + act.seekRelative);
            else              player.seekRelative(act.seekRelative);
        }
        if (act.seekAbsolute) {
            // the TV gets one seek when the bar is released, not a stream while dragging
            if (castActive()) { if (act.seekExact) airplay->seek(act.seekTo); }
            else              player.seekAbsolute(act.seekTo, act.seekExact);
        }
        if (act.airplayMenuOpened) airplay->refresh();
        if (act.selectCastTarget) {
            if (act.castTarget.empty())               stopCast(true);
            else if (act.castTarget != castTarget || !castActive()) {
                if (musicCoverPending(player.state())) {
                    // a sound file just opened: its cover first (at most 3 s, see castAfterLoad)
                    castTarget = act.castTarget;
                    player.setPause(true);
                    castAfterLoad = castTarget;
                    castAfterLoadFrom = -1;
                    castAfterLoadSince = SDL_GetTicks();
                } else {
                    startCast(act.castTarget);
                }
            }
        }
        if (act.submitPin) airplay->submitPin(act.pin);
        if (act.cancelPin) stopCast(false);
        if (act.loadSubFile)       showSubtitleDialog(window);
        if (act.selectSub)         player.selectSubtitle(act.subId);
        if (act.convertSub && !st.idle) {
            for (const Track& t : st.tracks)
                if (t.type == "sub" && t.id == act.convertSubId && t.ffIndex >= 0) {
                    const std::string srt = SubtitleOcr::cachePath(configDir, st.path, t.ffIndex);
                    std::error_code ec;
                    if (std::filesystem::exists(utf8Path(srt), ec)) {
                        addTextSubtitle(srt, t.id);  // converted before
                    } else {
                        std::fprintf(stderr, "[ocr] reading subtitle %lld (stream %lld, %s) as text\n",
                                     (long long)t.id, (long long)t.ffIndex, t.lang.c_str());
                        // from where the movie is (on the TV, if it plays there): that part comes first
                        const double at = castStatus.active() ? castStatus.position : st.timePos;
                        ocrPartialSeen = 0;
                        ocrPartialShown.clear();
                        subtitleOcr.start(st.path, t.id, t.ffIndex, t.lang, srt, at);
                    }
                }
        }
        if (act.selectAudio)       player.selectAudio(act.audioId);
        if (act.selectSecondarySub)  player.selectSecondarySubtitle(act.secondarySubId);
        if (act.setSubVisible)       player.setSubVisibility(act.subVisible);
        if (act.setSecondaryVisible) player.setSecondarySubVisibility(act.secondaryVisible);
        if (act.selectVideo)         player.selectVideo(act.videoId);
        if (act.setAudioDelay)       player.setAudioDelay(act.audioDelay);
        if (act.setSpeed)            player.setSpeed(act.speed);
        if (act.setAspect)           player.setAspect(act.aspect);
        if (act.setCrop)             player.setCrop(act.crop);
        if (act.setRotate)           player.setRotate(act.rotate);
        if (act.setHwdec)            player.setHardwareDecoding(act.hwdec);
        if (act.pictureProperty)     player.setPicture(act.pictureProperty, act.pictureValue);
        if (act.setSubDelay)         player.setSubDelay(act.subDelay);
        if (act.setSubStyle)         applySubStyle();
        if (act.setNightMode)        player.setNightMode(act.nightMode);
        if (act.setAudioOutput) {
            player.setPassthrough(overlay.passthrough());
            audioApplied.clear();
            followAudioDevice(player.state(), true);
        }
        if (act.screenshot)          takeScreenshot();
        if (act.togglePip)           togglePip();
        if (act.setEqualizer)        player.setEqualizer(act.eqGains);
        if (act.playlistPlay >= 0)   { player.playIndex(act.playlistPlay); holdWhileCasting(); }
        if (act.playlistRemove >= 0) player.removeIndex(act.playlistRemove);
        if (act.playlistClear)       player.clearPlaylist();
        if (act.playlistAdd)         showOpenDialog(window, true);
        if (act.playlistMoveFrom >= 0) player.movePlaylistEntry(act.playlistMoveFrom, act.playlistMoveTo);
        if (act.playlistSort)        player.sortPlaylistByName();
        if (act.toggleShuffle)       player.setShuffle(!st.shuffled);
        if (act.cycleRepeat) {
            // off -> whole playlist -> this video -> off
            if (!st.loopFile && !st.loopPlaylist) player.setRepeat(false, true);
            else if (st.loopPlaylist)             player.setRepeat(true, false);
            else                                  player.setRepeat(false, false);
        }
        if (act.seekChapter >= 0) {
            if (castActive() && act.seekChapter < int(st.chapters.size())) airplay->seek(st.chapters[size_t(act.seekChapter)].time);
            else                                                            player.seekChapter(act.seekChapter);
        }
        if (act.onlineSaveSettings) {
            onlineSettings.apiKey = act.onlineApiKey;
            onlineSettings.username = act.onlineUser;
            onlineSettings.password = act.onlinePassword;
            online.saveSettings(onlineSettings);
        }
        if (act.onlineSearch) {
            onlineSettings.languages = act.onlineLanguages;  // remembered for next time
            online.saveSettings(onlineSettings);
            // the hash only works for local files
            const bool local = st.path.find("://") == std::string::npos;
            online.search(local ? st.path : std::string(), act.onlineQuery, act.onlineLanguages);
        }
        if (act.onlineDownload >= 0 && act.onlineDownload < int(onlineStatus.results.size()))
            online.download(onlineStatus.results[size_t(act.onlineDownload)]);

        // Lift subtitles above the control bar while it is shown, like IINA does.
        int wantPos = 100;
        if (overlay.controlsShown() && !st.idle) {
            int winW = 0, winH = 0;
            SDL_GetWindowSize(window, &winW, &winH);
            if (winH > 0)
                wantPos = std::clamp(100 - int(100.0f * Overlay::controlsHeight() * uiScale(window) / winH), 50, 100);
        }
        if (wantPos != subPos) {
            player.setSubPos(wantPos);
            subPos = wantPos;
        }
        if (act.setVolume) {
            player.setVolume(act.volume);
            if (st.muted) player.setMute(false);
        }

        // ---- the phone remote: its address for the QR code, and the state for its page (a few
        // times a second at most; the page moves the time on by itself in between)
        {
            std::string url;
            static std::string ip;
            static uint64_t ipAt = 0;
            if (remote.running() && (ipAt == 0 || SDL_GetTicks() - ipAt > 5000)) {  // (Wi-Fi changes: asked again now and then)
                ip = localNetworkAddress();
                ipAt = SDL_GetTicks();
            }
            if (remote.running()) {
                if (!ip.empty())
                    url = "http://" + ip + ":" + std::to_string(remote.port()) + "/" + overlay.remoteToken() + "/";
            }
            std::string problem = remoteProblem;
            if (remote.running() && url.empty())
                problem = "This computer isn't on a network the phone could reach. Connect it to Wi-Fi or a cable.";
            overlay.setRemoteInfo(url, problem, remote.phoneConnected());
        }
        if (remote.running() && SDL_GetTicks() - remoteStatedAt >= 300) {
            remoteStatedAt = SDL_GetTicks();
            const PlayerState& ps = player.state();
            const bool tv = castActive();
            nlohmann::json j;
            j["idle"] = ps.idle;
            j["title"] = ps.title;
            j["pos"] = tv ? castStatus.position : ps.timePos;
            j["dur"] = tv ? (castStatus.duration > 0 ? castStatus.duration : ps.duration) : ps.duration;
            j["paused"] = tv ? castStatus.phase != CastStatus::Phase::Playing : ps.paused;
            j["vol"] = int(std::lround(ps.volume));
            j["muted"] = ps.muted;
            j["tv"] = tv ? castStatus.deviceName : std::string();
            j["where"] = tv ? TF("On {}", {castStatus.deviceName}) : std::string(T("On this computer"));
            nlohmann::json audio = nlohmann::json::array(), subs = nlohmann::json::array(), list = nlohmann::json::array();
            for (const Track& t : ps.tracks) {
                if (t.type != "audio" && t.type != "sub") continue;
                (t.type == "audio" ? audio : subs).push_back({{"id", t.id}, {"t", phoneTrackName(t)}, {"s", t.selected && (t.type == "audio" || ps.subVisible)}});
            }
            j["audio"] = audio;
            j["subs"] = subs;
            for (size_t i = 0; i < ps.playlist.size() && i < 500; ++i)
                list.push_back({{"t", playlistEntryName(ps.playlist[i])}, {"c", int(i) == ps.playlistPos}});
            j["list"] = list;
            j["toast"] = {{"id", overlay.toastSerial()}, {"t", overlay.currentToast()}};
            {  // the AirPlay list: the Apple TVs found, and why this video can't go (if it can't)
                nlohmann::json devices = nlohmann::json::array();
                for (const AirPlayTarget& d : airplayDevices)
                    devices.push_back({{"id", d.deviceId}, {"n", d.name}, {"v", d.video}});
                j["cast"] = {{"avail", hasAirPlay && !ps.idle},
                             {"blocked", castBlocked.empty() ? std::string() : std::string(T(castBlocked.c_str()))},
                             {"devices", devices},
                             {"cur", tv ? castTarget : std::string()}};
            }
            static nlohmann::json tx;
            static std::string txLanguage;
            if (tx.is_null() || txLanguage != i18n::language()) {  // the page's words, in the player's language
                txLanguage = i18n::language();
                tx = nlohmann::json::object();
                remote.setTexts(T("Tolga Player Remote"),
                                T("This remote link no longer works. Scan the code in Tolga Player again: Settings > General > Phone Remote."));
                for (const char* w : {"Tolga Player Remote", "Nothing is playing", "Audio", "Subtitles", "Off", "Playlist", "Screen", "Full Screen",
                                      "This Computer", "Looking for Apple TVs...", "Tolga Player was closed.",
                                      "This page comes back by itself when Tolga Player opens again.",
                                      "The TV's volume is set with its own remote.",
                                      "Can't reach Tolga Player. Is it open, and is this phone on the same network?"})
                    tx[w] = T(w);
            }
            j["tx"] = tx;
            j["lang"] = i18n::language();
            remote.setState(j.dump(-1, ' ', false, nlohmann::json::error_handler_t::replace));
        }
    }

    remote.closing(1500);  // (the phone's page says Tolga Player was closed)
    // a check still asking the AirPlay module (a file on the network can take seconds): it ends
    // before the module goes away with `airplay`, or it would ask a module that is gone
    for (int i = 0; i < 60 && castCheck->running > 0; ++i) SDL_Delay(50);
    remote.stop();
    SDL_RemoveEventWatch(liveResizeWatch, &liveDraw);
    positions.flush();
    if (updater.finishOnQuit()) std::fprintf(stderr, "[update] it is put in place now; Tolga Player starts again\n");
    airplay->shutdown();
    renderer.stop();    // first: mpv's drawing and the textures go with the OpenGL context's thread
    overlay.shutdown();
    player.shutdown();
    g_waker.stop();
    SDL_GL_DestroyContext(gl);
    SDL_DestroyWindow(window);
    SDL_Quit();
    return 0;
}
