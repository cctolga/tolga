#include "MediaUtils.h"

#include "Paths.h"      // utf8Path, utf8String
#if !TOLGA_IOS  // (no programs to start on the iPhone/iPad: no ffmpeg, no yt-dlp)
#include "Ffmpeg.h"     // findFfmpeg
#include "Subprocess.h" // tolga_sub::Process
#endif

#include <SDL3/SDL.h>   // SDL_tolower

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cctype>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <regex>
#include <sstream>

// These are plain helpers moved out of main.cpp: file/folder listing, media kinds, track and
// subtitle queries, the cover palette and embedded cover, yt-dlp lookup, the last playlist.
// No window, player-instance or global state of main.cpp is touched here.

// ---- the next episodes: the other videos (or songs) of a folder, in name order
// "Show 2" before "Show 10": runs of digits are compared as numbers, letters without case
bool naturalLess(const std::string& a, const std::string& b) {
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
int mediaKind(const std::string& path) {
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
std::vector<std::string> laterInFolder(const std::string& path) {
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
    const std::string myKey = seriesKey(myName);  // only the same series, not the whole folder
    bool after = false;
    for (const auto& f : files) {
        if (after) { if (!myKey.empty() && seriesKey(f.first) == myKey) out.push_back(f.second); }
        else if (f.first == myName) after = true;
        if (out.size() >= 300) break;
    }
    return out;
}

// ---- subtitles found on their own: does the video already have some in this language?
// ("tr" as OpenSubtitles writes it; a file's own tracks say "tur", the bibliographic "ger"...)
bool hasSubtitleIn(const PlayerState& st, const std::string& lang) {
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
#if TOLGA_IOS
std::string embeddedCover(const std::string&) { return {}; }
std::string findYtDlp() { return {}; }
#else
std::string embeddedCover(const std::string& path) {
    const std::string ffmpeg = findFfmpeg();
    if (ffmpeg.empty()) return {};
    tolga_sub::Process proc;
    if (!proc.start({ffmpeg, "-nostdin", "-hide_banner", "-loglevel", "error", "-i", path, "-map", "0:v:0",
                     "-frames:v", "1", "-vf", "scale='min(800,iw)':-2", "-c:v", "mjpeg", "-q:v", "2", "-f", "image2pipe",
                     "-"}))
        return {};
    std::string jpeg;
    char buf[65536];
    int idle = 0;
    for (;;) {
        const long n = proc.read(buf, sizeof buf, 5000);
        if (n == 0) break;
        if (n > 0) { jpeg.append(buf, size_t(n)); idle = 0; }
        else if (!proc.running() || ++idle > 6) { proc.terminate(); break; }  // exited or stuck
    }
    return proc.wait() == 0 ? jpeg : std::string();
}

// ---- web pages with a video (YouTube...): yt-dlp, when it is installed, finds the streams
// (mpv's own way to it needs Lua, which our libmpv is built without)
std::string findYtDlp() {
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
#endif

// a page, not a video file: its address is given to yt-dlp
bool isVideoPage(const std::string& url) {
    std::string u = url;
    for (char& c : u) c = char(std::tolower(static_cast<unsigned char>(c)));
    for (const char* site : {"youtube.com/", "youtu.be/", "vimeo.com/", "dailymotion.com/", "twitch.tv/", "x.com/",
                             "twitter.com/", "instagram.com/", "tiktok.com/", "facebook.com/", "soundcloud.com/"})
        if (u.find(site) != std::string::npos) return true;
    return false;
}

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
    if (out.paths.empty()) out = {};  // (a single file is kept too: "Continue" is what played last)
    return out;
}

void saveLastPlaylist(const std::string& configDir, const LastPlaylist& l) {
    std::ofstream out(utf8Path(configDir + "last-playlist.txt"), std::ios::trunc);
    out << l.pos << '\n';
    for (const std::string& p : l.paths) out << p << '\n';
}

bool isSubtitleFile(const std::string& path) {
    const auto dot = path.find_last_of('.');
    if (dot == std::string::npos) return false;
    std::string ext = path.substr(dot + 1);
    for (char& c : ext) c = char(SDL_tolower(c));
    return ext == "srt" || ext == "ass" || ext == "ssa" || ext == "vtt" || ext == "sub" || ext == "sup";
}

// "audio:1 audio:2 sub:3 ..." - changes when tracks are added (e.g. a subtitle file)
std::string trackSignature(const PlayerState& st) {
    std::string sig;
    // (with the file: mpv may give a subtitle added after another was taken off the same ID)
    for (const Track& t : st.tracks) sig += t.type + ":" + std::to_string(t.id) + ":" + t.externalFile + " ";
    return sig;
}

int64_t selectedTrack(const PlayerState& st, const char* type) {
    // a hidden primary subtitle counts as "off" (that is what the TV should show)
    if (std::strcmp(type, "sub") == 0 && !st.subVisible) return -1;
    for (const Track& t : st.tracks)
        if (t.type == type && t.selected) return t.id;
    return -1;
}

// What the TV shows for the subtitle `sid` chosen here. The Apple TV shows only text subtitles:
// a picture one (DVD, Blu-ray PGS) stands for a text one in the same language when the file has
// one (forced for forced), and for none otherwise.
int64_t tvSubtitleFor(const PlayerState& st, int64_t sid) {
    const Track* chosen = nullptr;
    for (const Track& t : st.tracks)
        if (t.type == "sub" && t.id == sid) chosen = &t;
    if (!chosen || isTextSubtitle(*chosen)) return sid;
    if (chosen->lang.empty()) return -1;
    for (const Track& t : st.tracks)
        if (t.type == "sub" && isTextSubtitle(t) && t.lang == chosen->lang && t.forced == chosen->forced) return t.id;
    return -1;
}

std::string seriesKey(const std::string& title) {
    std::string k;
    for (size_t i = 0; i < title.size(); ++i) {
        const unsigned char c = static_cast<unsigned char>(title[i]);
        if (std::isdigit(c)) break;
        if ((c == 's' || c == 'S' || c == 'e' || c == 'E') && i + 1 < title.size() &&
            std::isdigit(static_cast<unsigned char>(title[i + 1])) && (i == 0 || !std::isalpha(static_cast<unsigned char>(title[i - 1]))))
            break;  // "S07E05", "E12"
        if (c >= 0x80 || std::isalpha(c)) k += char(c < 0x80 ? std::tolower(c) : c);
    }
    return k;
}
