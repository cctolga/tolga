#include "VideoSettings.h"

#include "MpvPlayer.h"
#include "Paths.h"

#include <SDL3/SDL.h>
#include <nlohmann/json.hpp>

#include <algorithm>
#include <cmath>
#include <filesystem>
#include <fstream>

namespace {
constexpr unsigned long long kSaveEvery = 5000;  // ms

// (and a shared folder's file on the iPhone/iPad, "smb2://": it is there again next time too)
bool localFile(const std::string& path) {
    return !path.empty() && (path.find("://") == std::string::npos || path.rfind("smb2://", 0) == 0);
}

std::string baseName(const std::string& path) {
    const size_t slash = path.find_last_of("/\\");
    return slash == std::string::npos ? path : path.substr(slash + 1);
}

nlohmann::json toJson(const TrackRef& t) {
    if (t.off) return nullptr;
    nlohmann::json j = {{"lang", t.lang}, {"title", t.title}, {"codec", t.codec}};
    if (t.external) j["file"] = t.file;
    else j["stream"] = t.ffIndex;
    return j;
}

TrackRef trackFrom(const nlohmann::json& j) {
    TrackRef t;
    if (!j.is_object()) return t;
    t.off = false;
    t.lang = j.value("lang", "");
    t.title = j.value("title", "");
    t.codec = j.value("codec", "");
    if (j.contains("file")) {
        t.external = true;
        t.file = j.value("file", "");
    } else {
        t.ffIndex = j.value("stream", int64_t(-1));
    }
    return t;
}
}  // namespace

TrackRef TrackRef::of(const Track& t) {
    TrackRef r;
    r.off = false;
    r.external = t.external;
    r.file = t.external ? t.externalFile : std::string();
    r.ffIndex = t.external ? -1 : t.ffIndex;
    r.lang = t.lang;
    r.title = t.title;
    r.codec = t.codec;
    return r;
}

int64_t TrackRef::find(const PlayerState& st, const char* type) const {
    if (off) return -1;
    // the same one: the same file (by name: the folder may be spelled differently), or the
    // same stream of the video
    for (const Track& t : st.tracks) {
        if (t.type != type || t.external != external) continue;
        if (external ? (!file.empty() && baseName(t.externalFile) == baseName(file))
                     : (t.ffIndex == ffIndex && t.lang == lang && t.codec == codec))
            return t.id;
    }
    // else one with the same language, title and format
    for (const Track& t : st.tracks)
        if (t.type == type && t.lang == lang && t.title == title && t.codec == codec) return t.id;
    return -1;
}

bool TrackRef::operator==(const TrackRef& o) const {
    if (off || o.off) return off == o.off;
    return external == o.external && file == o.file && ffIndex == o.ffIndex && lang == o.lang && title == o.title &&
           codec == o.codec;
}

bool VideoSetup::operator==(const VideoSetup& o) const {
    return audio == o.audio && sub == o.sub && secondary == o.secondary && subVisible == o.subVisible &&
           secondaryVisible == o.secondaryVisible && std::abs(subDelay - o.subDelay) < 0.001 &&
           std::abs(audioDelay - o.audioDelay) < 0.001 && brightness == o.brightness && contrast == o.contrast &&
           saturation == o.saturation && gamma == o.gamma && hue == o.hue && rotate == o.rotate &&
           aspect == o.aspect && crop == o.crop && std::equal(std::begin(eq), std::end(eq), std::begin(o.eq)) &&
           eqPreset == o.eqPreset;
}

VideoSettings::VideoSettings(std::string configDir) {
    if (!configDir.empty()) m_file = configDir + "video-settings.json";
    load();
}

void VideoSettings::load() {
    m_entries.clear();
    if (m_file.empty()) return;
    std::ifstream in(utf8Path(m_file));
    if (!in) return;
    const nlohmann::json all = nlohmann::json::parse(in, nullptr, false);
    if (!all.is_array()) return;
    for (const auto& j : all) {
        if (!j.is_object() || !j.contains("path")) continue;
        // (an entry with a value of the wrong type, the file edited by hand or half written, is
        // left out: value() and get() throw then, and that would stop Tolga Player as it starts)
        try {
        VideoSetup s;
        s.audio = trackFrom(j.value("audio", nlohmann::json()));
        s.sub = trackFrom(j.value("sub", nlohmann::json()));
        s.secondary = trackFrom(j.value("secondary", nlohmann::json()));
        s.subVisible = j.value("subVisible", true);
        s.secondaryVisible = j.value("secondaryVisible", true);
        s.subDelay = j.value("subDelay", 0.0);
        s.audioDelay = j.value("audioDelay", 0.0);
        s.brightness = j.value("brightness", 0);
        s.contrast = j.value("contrast", 0);
        s.saturation = j.value("saturation", 0);
        s.gamma = j.value("gamma", 0);
        s.hue = j.value("hue", 0);
        s.rotate = j.value("rotate", 0);
        s.aspect = j.value("aspect", 0);
        s.crop = j.value("crop", 0);
        s.eqPreset = j.value("eqPreset", 0);
        if (const auto eq = j.find("eq"); eq != j.end() && eq->is_array())
            for (size_t i = 0; i < eq->size() && i < 10; ++i) s.eq[i] = (*eq)[i].get<float>();
        m_entries.emplace_back(j.value("path", ""), s);
        } catch (const nlohmann::json::exception&) {
            continue;
        }
        if (m_entries.size() >= kMax) break;
    }
}

void VideoSettings::save() {
    m_savedAt = SDL_GetTicks();
    m_dirty = false;
    if (m_file.empty()) return;
    nlohmann::json all = nlohmann::json::array();
    for (const auto& [path, s] : m_entries) {
        nlohmann::json j = {{"path", path}, {"audio", toJson(s.audio)}, {"sub", toJson(s.sub)},
                            {"secondary", toJson(s.secondary)}, {"subVisible", s.subVisible},
                            {"secondaryVisible", s.secondaryVisible}, {"subDelay", s.subDelay},
                            {"audioDelay", s.audioDelay}, {"brightness", s.brightness}, {"contrast", s.contrast},
                            {"saturation", s.saturation}, {"gamma", s.gamma}, {"hue", s.hue}, {"rotate", s.rotate},
                            {"aspect", s.aspect}, {"crop", s.crop}, {"eqPreset", s.eqPreset},
                            {"eq", std::vector<float>(std::begin(s.eq), std::end(s.eq))}};
        all.push_back(std::move(j));
    }
    const std::string tmp = m_file + ".tmp";
    {
        std::ofstream out(utf8Path(tmp), std::ios::trunc);
        out << all.dump(1) << '\n';
        if (!out) return;
    }
    std::error_code ec;
    std::filesystem::rename(utf8Path(tmp), utf8Path(m_file), ec);
}

void VideoSettings::flush() {
    if (m_dirty) save();
}

bool VideoSettings::get(const std::string& path, VideoSetup& out) const {
    for (const auto& [p, s] : m_entries)
        if (p == path) {
            out = s;
            return true;
        }
    return false;
}

void VideoSettings::put(const std::string& path, const VideoSetup& setup) {
    if (!localFile(path)) return;
    auto it = std::find_if(m_entries.begin(), m_entries.end(), [&](const auto& e) { return e.first == path; });
    if (it != m_entries.end() && it->second == setup && it == m_entries.begin()) return;
    if (it != m_entries.end()) m_entries.erase(it);
    m_entries.insert(m_entries.begin(), {path, setup});
    if (m_entries.size() > kMax) m_entries.resize(kMax);
    m_dirty = true;
    if (SDL_GetTicks() - m_savedAt > kSaveEvery) save();
}
