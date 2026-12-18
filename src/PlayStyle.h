// How a film plays on one device, carried with it when it goes on on another (the Mac and the
// iPhone): its sound track, its subtitles (off, one in the file, or a subtitle file the other
// device reads over the network), and the subtitle and sound delays.
//
// Sent as a small JSON in the command that hands the film over ("o"). A track in the file is
// found again by its ID when that one has the same language (the same file: the same IDs), else
// by language and title, else by language.
#pragma once

#include <cmath>
#include <cstdio>
#include <functional>
#include <string>

#include <nlohmann/json.hpp>

#include "MpvPlayer.h"

struct PlayStyle {
    bool ok = false;           // there was one
    int64_t aid = -1;          // its sound track (-1 not known)
    std::string alang, atitle;
    bool subOff = false;       // its subtitles were off
    int64_t sid = -1;          // its subtitle track in the file (-1 none, not known)
    std::string slang, stitle;
    std::string subUrl;        // ... or a subtitle file, read from there
    double subDelay = 0.0, audioDelay = 0.0;
};

// `subUrl`: the address the other device reads an external subtitle file at ("" can't)
inline std::string playStyleOf(const PlayerState& ps, const std::function<std::string(const Track&)>& subUrl) {
    nlohmann::json j = nlohmann::json::object();
    bool subOn = false;
    for (const Track& t : ps.tracks) {
        if (!t.selected) continue;
        if (t.type == "audio") {
            j["a"] = t.id;
            j["al"] = t.lang;
            j["at"] = t.title;
        } else if (t.type == "sub" && ps.subVisible) {
            const std::string url = t.external && subUrl ? subUrl(t) : std::string();
            if (t.external && url.empty()) continue;   // (one the other can't read: its own choice there)
            subOn = true;
            j["s"] = t.external ? int64_t(-1) : t.id;
            j["sl"] = t.lang;
            j["st"] = t.title;
            if (!url.empty()) j["su"] = url;
        }
    }
    if (!subOn) j["so"] = true;
    j["sd"] = ps.subDelay;
    j["ad"] = ps.audioDelay;
    return j.dump(-1, ' ', false, nlohmann::json::error_handler_t::replace);
}

inline PlayStyle parsePlayStyle(const std::string& text) {
    PlayStyle s;
    if (text.empty()) return s;
    const nlohmann::json j = nlohmann::json::parse(text, nullptr, false);
    if (!j.is_object()) return s;
    s.ok = true;
    s.aid = j.value("a", int64_t(-1));
    s.alang = j.value("al", "");
    s.atitle = j.value("at", "");
    s.subOff = j.value("so", false);
    s.sid = j.value("s", int64_t(-1));
    s.slang = j.value("sl", "");
    s.stitle = j.value("st", "");
    s.subUrl = j.value("su", "");
    s.subDelay = j.value("sd", 0.0);
    s.audioDelay = j.value("ad", 0.0);
    return s;
}

// Applied once the film's tracks are known here (after the player's own choices of language).
inline void applyPlayStyle(MpvPlayer& player, const PlayerState& ps, const PlayStyle& s) {
    if (!s.ok) return;
    // a track of the type: by ID with the same language, else language and title, else language
    auto find = [&](const char* type, int64_t id, const std::string& lang, const std::string& title) -> int64_t {
        for (const Track& t : ps.tracks)
            if (t.type == type && !t.external && t.id == id && t.lang == lang) return t.id;
        for (const Track& t : ps.tracks)
            if (t.type == type && !t.external && !lang.empty() && t.lang == lang && t.title == title) return t.id;
        for (const Track& t : ps.tracks)
            if (t.type == type && !t.external && !lang.empty() && t.lang == lang) return t.id;
        return -1;
    };
    std::string done;
    if (s.aid >= 0) {
        const int64_t a = find("audio", s.aid, s.alang, s.atitle);
        if (a >= 0) {
            player.selectAudio(a);
            done += " sound " + std::to_string(a);
        } else {
            done += " sound (" + s.alang + " not here)";
        }
    }
    if (s.subOff) {
        player.selectSubtitle(-1);
        done += ", subtitles off";
    } else if (!s.subUrl.empty()) {
        player.addSubtitle(s.subUrl, s.stitle, s.slang);
        player.setSubVisibility(true);
        done += ", subtitle file " + s.subUrl;
    } else if (s.sid >= 0) {
        const int64_t id = find("sub", s.sid, s.slang, s.stitle);
        if (id >= 0) {
            player.selectSubtitle(id);
            player.setSubVisibility(true);
            done += ", subtitles " + std::to_string(id);
        } else {
            done += ", subtitles (" + s.slang + " not here)";
        }
    }
    if (std::fabs(s.subDelay - ps.subDelay) > 0.001) player.setSubDelay(s.subDelay);
    if (std::fabs(s.audioDelay - ps.audioDelay) > 0.001) player.setAudioDelay(s.audioDelay);
    std::fprintf(stderr, "[style] as it played there:%s, subtitle delay %.2f s, sound delay %.2f s\n", done.c_str(), s.subDelay,
                 s.audioDelay);
}

// Waits for the film it came with to be loaded here (its tracks known), then applies it once.
class PendingStyle {
public:
    // `isIt`: whether a path is the film's (the address or file it is loaded from)
    void set(PlayStyle style, std::function<bool(const std::string&)> isIt, uint64_t nowMs) {
        m_style = std::move(style);
        m_isIt = std::move(isIt);
        m_since = 0;
        m_until = nowMs + 30000;
    }
    void tick(MpvPlayer& player, const PlayerState& ps, uint64_t nowMs) {
        if (!m_style.ok) return;
        if (nowMs > m_until) {
            std::fprintf(stderr, "[style] the film didn't come: not applied\n");
            m_style = {};
            return;
        }
        bool tracks = false;
        for (const Track& t : ps.tracks) tracks |= t.type == "audio" || t.type == "video";
        if (ps.idle || !tracks || !m_isIt || !m_isIt(ps.path)) {
            m_since = 0;
            return;
        }
        // (a moment after its tracks are known: the player's own picks come first)
        if (m_since == 0) m_since = nowMs;
        if (nowMs - m_since < 400) return;
        applyPlayStyle(player, ps, m_style);
        m_style = {};
    }

private:
    PlayStyle m_style;
    std::function<bool(const std::string&)> m_isIt;
    uint64_t m_since = 0, m_until = 0;
};
