#pragma once
// A file name made readable: "Troy.2004.Directors.Cut.1080p.BluRay.x264-SPARKS.mkv" is
// "Troy" from 2004, "Shogun.2024.S01E04.720p.WEB.h264.mkv" is "Shogun", season 1, episode 4.
// The title is what comes before the year, the episode number or the first release tag
// (1080p, BluRay, x264, AAC...); dots and underscores between words become spaces. A name
// with nothing to clean comes back as it was (without its extension).

#include <cctype>
#include <cstdlib>
#include <string>
#include <vector>

struct CleanTitle {
    std::string title;
    int year = 0;
    int season = 0, episode = 0;   // 0: not an episode
};

namespace cleantitle_detail {

inline std::string lower(std::string s) {
    for (char& c : s) c = char(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

inline bool allDigits(const std::string& s, size_t from, size_t to) {
    if (from >= to) return false;
    for (size_t i = from; i < to; ++i)
        if (!std::isdigit(static_cast<unsigned char>(s[i]))) return false;
    return true;
}

// "S01E04", "s1e4", "S01E04E05", "s02ep4", "1x04": season and episode
inline bool episode(const std::string& t, int& season, int& ep) {
    const std::string l = lower(t);
    if (l.size() >= 4 && l[0] == 's') {
        const size_t e = l.find('e', 1);
        if (e != std::string::npos && e > 1 && e <= 3 && allDigits(l, 1, e)) {
            const size_t from = e + 1 < l.size() && l[e + 1] == 'p' ? e + 2 : e + 1;   // ("ep4")
            size_t end = from;
            while (end < l.size() && std::isdigit(static_cast<unsigned char>(l[end]))) ++end;
            if (end > from && end - from <= 3) {
                season = std::atoi(l.substr(1, e - 1).c_str());
                ep = std::atoi(l.substr(from, end - from).c_str());
                return true;
            }
        }
    }
    const size_t x = l.find('x');
    if (x != std::string::npos && x >= 1 && x <= 2 && allDigits(l, 0, x) && l.size() - x - 1 >= 2 &&
        l.size() - x - 1 <= 3 && allDigits(l, x + 1, l.size())) {
        season = std::atoi(l.substr(0, x).c_str());
        ep = std::atoi(l.substr(x + 1).c_str());
        return true;
    }
    return false;
}

// "2004", "(2004)", "[2004]"
inline int year(const std::string& t) {
    std::string s = t;
    if (s.size() == 6 && (s[0] == '(' || s[0] == '[') && (s[5] == ')' || s[5] == ']')) s = s.substr(1, 4);
    if (s.size() != 4 || !allDigits(s, 0, 4)) return 0;
    const int y = std::atoi(s.c_str());
    return y >= 1900 && y <= 2099 ? y : 0;
}

// `strong`: only what is surely a release tag (a resolution, a source), for names a person typed
// with spaces ("TV test VP9" keeps its VP9)
inline bool releaseTag(const std::string& t, bool strong = false) {
    static const char* tags[] = {
        "2160p", "1080p", "1080i", "720p", "576p", "480p", "4k", "uhd", "bluray", "blu-ray", "brrip", "bdrip",
        "bdremux", "remux", "webrip", "web-dl", "webdl", "web", "hdtv", "hdrip", "dvdrip", "dvdscr", "dvd",
        "x264", "x265", "h264", "h265", "h.264", "h.265", "hevc", "avc", "xvid", "divx", "av1", "vp9", "aac",
        "aac2", "ac3", "eac3", "dts", "dts-hd", "truehd", "atmos", "ddp", "ddp5", "dd5", "dd+", "flac", "mp3",
        "hdr", "hdr10", "hdr10+", "dv", "dovi", "sdr", "10bit", "8bit", "proper", "repack", "extended",
        "unrated", "uncut", "remastered", "imax", "multi", "dual", "dubbed", "subbed", "nf", "amzn", "dsnp",
        "hmax", "atvp", "hulu", "internal", "limited", "complete", "yts", "rarbg"};
    std::string l = lower(t);
    while (!l.empty() && (l.back() == ')' || l.back() == ']')) l.pop_back();
    while (!l.empty() && (l.front() == '(' || l.front() == '[')) l.erase(0, 1);
    const size_t dash = l.find('-');   // "x264-SPARKS": the tag, then the group
    if (dash != std::string::npos && dash > 0 && l.substr(0, dash) != "web" && l.substr(0, dash) != "blu" &&
        l.substr(0, dash) != "dts")
        l = l.substr(0, dash);
    static const char* strongTags[] = {"2160p", "1080p", "1080i", "720p", "576p", "480p", "4k", "uhd", "bluray",
                                       "blu-ray", "brrip", "bdrip", "remux", "webrip", "web-dl", "webdl", "hdtv",
                                       "hdrip", "dvdrip", "x264", "x265", "yts", "rarbg"};
    if (strong) {
        for (const char* tag : strongTags)
            if (l == tag) return true;
        return false;
    }
    for (const char* tag : tags)
        if (l == tag) return true;
    // "5.1", "7.1", "2.0" (sound channels)
    if (l.size() == 3 && std::isdigit(static_cast<unsigned char>(l[0])) && l[1] == '.' &&
        std::isdigit(static_cast<unsigned char>(l[2])))
        return true;
    return false;
}

}  // namespace cleantitle_detail

inline CleanTitle cleanTitle(const std::string& fileName) {
    using namespace cleantitle_detail;
    std::string name = fileName;
    // the extension
    const size_t dot = name.find_last_of('.');
    if (dot != std::string::npos && dot > 0 && name.size() - dot <= 5) {
        bool alnum = true;
        for (size_t i = dot + 1; i < name.size(); ++i)
            if (!std::isalnum(static_cast<unsigned char>(name[i]))) alnum = false;
        if (alnum) name.erase(dot);
    }
    const std::string plain = name;
    // words: split on spaces, dots and underscores ("Mr. Robot" keeps its dot only when the
    // name has spaces of its own and few dots)
    size_t dots = 0, spaces = 0;
    for (char c : name) {
        if (c == '.') ++dots;
        if (c == ' ') ++spaces;
    }
    const bool dotsSplit = spaces == 0 || dots >= 3;
    std::vector<std::string> words;
    std::string cur;
    for (size_t i = 0; i < name.size(); ++i) {
        char c = name[i];
        // "5.1" and "h.264" stay one word
        const bool keepDot = c == '.' && i > 0 && i + 1 < name.size() &&
                             std::isdigit(static_cast<unsigned char>(name[i + 1])) &&
                             (std::isdigit(static_cast<unsigned char>(name[i - 1])) || name[i - 1] == 'h' || name[i - 1] == 'H') &&
                             (i + 2 >= name.size() || !std::isdigit(static_cast<unsigned char>(name[i + 2])) ||
                              name[i - 1] == 'h' || name[i - 1] == 'H');
        if (c == ' ' || c == '_' || (c == '.' && dotsSplit && !keepDot)) {
            if (!cur.empty()) words.push_back(cur);
            cur.clear();
        } else {
            cur += c;
        }
    }
    if (!cur.empty()) words.push_back(cur);
    // a release group in brackets before the title: "[YTS.MX] Troy (2004)"
    while (!words.empty() && words.front().size() > 1 && words.front().front() == '[') {
        const size_t close = words.front().find(']');
        if (close == std::string::npos) {
            // "[YTS" "MX]": up to the word that closes it
            size_t k = 0;
            while (k < words.size() && words[k].find(']') == std::string::npos) ++k;
            if (k == words.size()) break;
            words.erase(words.begin(), words.begin() + long(k) + 1);
        } else if (close + 1 < words.front().size()) {
            words.front() = words.front().substr(close + 1);
        } else {
            words.erase(words.begin());
        }
    }

    CleanTitle r;
    const bool typed = !dotsSplit && name.find('_') == std::string::npos;   // a name with spaces
    auto tagAt = [&](size_t i) {
        const std::string& w = words[i];
        const bool bracketed = !w.empty() && (w.front() == '[' || w.front() == '(');
        return releaseTag(w, typed && !bracketed);
    };
    size_t end = words.size();
    bool stopped = false;
    for (size_t i = 0; i < words.size(); ++i) {
        int s = 0, e = 0;
        if (episode(words[i], s, e)) {
            r.season = s;
            r.episode = e;
            if (!stopped) end = i;
            break;
        }
        if (stopped) {
            if (tagAt(i)) break;
            continue;
        }
        // "Blade Runner 2049 2017": the last year is the year, the one before it is in the title
        if (i > 0 && year(words[i]) && !(i + 1 < words.size() && year(words[i + 1]))) {
            r.year = year(words[i]);
            end = i;
            stopped = true;   // (an episode number may still follow: "Show 2019 S01E02")
            continue;
        }
        if (i > 0 && tagAt(i)) {
            end = i;
            break;
        }
    }
    std::string title;
    for (size_t i = 0; i < end; ++i) {
        if (!title.empty()) title += ' ';
        title += words[i];
    }
    // what is left at its end: "-", "(", "[" and spaces
    while (!title.empty() && (title.back() == ' ' || title.back() == '-' || title.back() == '(' ||
                              title.back() == '[' || title.back() == '.'))
        title.pop_back();
    if (title.empty()) {
        r = CleanTitle();
        r.title = plain;
        return r;
    }
    r.title = title;
    return r;
}
