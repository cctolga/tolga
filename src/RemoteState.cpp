#include "RemoteState.h"

#include "RemoteServer.h"   // RemoteServer, localNetworkAddress
#include "Overlay.h"        // Overlay, phoneTrackName, playlistEntryName
#include "MpvPlayer.h"      // MpvPlayer, PlayerState, Track
#include "I18n.h"           // T, TF, i18n::language
#include "LinkHost.h"       // tolgalink::fileKey
#include "RecentFiles.h"
#include "ResumePositions.h"
#include "DurationCache.h"
#include "PlayStyle.h"

#include <nlohmann/json.hpp>
#include <SDL3/SDL.h>

#include <cctype>
#include <cstdio>
#include <cmath>
#include <map>

std::string styleForPhones(RemoteServer& remote, Overlay& overlay, const PlayerState& ps) {
    static std::string ip;   // (asked again every 5 s: the Wi-Fi can change)
    static uint64_t ipAt = 0;
    if (remote.running() && (ipAt == 0 || SDL_GetTicks() - ipAt > 5000)) {
        ip = localNetworkAddress();
        ipAt = SDL_GetTicks();
    }
    const std::string base = remote.running() && !ip.empty()
                                 ? "http://" + ip + ":" + std::to_string(remote.port()) + "/" + overlay.remoteToken() + "/"
                                 : std::string();
    return playStyleOf(ps, [&](const Track& t) -> std::string {
        if (t.externalFile.find("://") != std::string::npos) return t.externalFile;   // (one the phone reads too)
        if (base.empty() || t.externalFile.empty()) return {};
        const std::string key = tolgalink::fileKey(t.externalFile);
        remote.offerFile(key, t.externalFile);
        std::string file = t.externalFile.substr(t.externalFile.find_last_of("/\\") + 1), enc;
        static const char* hex = "0123456789ABCDEF";
        for (unsigned char ch : file) {
            if (std::isalnum(ch) || ch == '-' || ch == '_' || ch == '.' || ch == '~') enc += char(ch);
            else { enc += '%'; enc += hex[ch >> 4]; enc += hex[ch & 15]; }
        }
        return base + "file/" + key + "/" + enc;
    });
}

namespace {
std::string g_subNote;
bool g_subNoteBusy = false;
uint64_t g_subNoteAt = 0;
std::string g_subResults;   // (a JSON array, or "")
}  // namespace

void setPhoneSubtitleResults(const std::string& json) {
    g_subResults = json;
}

void setPhoneSubtitleNote(const std::string& text, bool busy) {
    g_subNote = text;
    g_subNoteBusy = busy;
    g_subNoteAt = SDL_GetTicks();
    std::fprintf(stderr, "[remote] subtitles for the phone: %s%s\n", text.c_str(), busy ? " (busy)" : "");
}

void updatePhoneRemote(RemoteServer& remote, Overlay& overlay, MpvPlayer& player,
                       const std::vector<AirPlayTarget>& airplayDevices, const CastStatus& castStatus,
                       bool castActive, const std::string& castTarget, const std::string& castBlocked,
                       bool hasAirPlay, const std::string& remoteProblem) {
    // ---- its address for the QR code (asked again now and then: the Wi-Fi can change)
    {
        std::string url;
        static std::string ip;
        static uint64_t ipAt = 0;
        if (remote.running() && (ipAt == 0 || SDL_GetTicks() - ipAt > 5000)) {
            const std::string was = ip;
            ip = localNetworkAddress();
            ipAt = SDL_GetTicks();
            if (ip != was) std::fprintf(stderr, "[link] this computer's address: %s\n", ip.empty() ? "(none)" : ip.c_str());
        }
        if (remote.running() && !ip.empty())
            url = "http://" + ip + ":" + std::to_string(remote.port()) + "/" + overlay.remoteToken() + "/";
        std::string problem = remoteProblem;
        if (remote.running() && url.empty())
            problem = "This computer isn't on a network the phone could reach. Connect it to Wi-Fi or a cable.";
        overlay.setRemoteInfo(url, problem, remote.phoneConnected());
    }

    // ---- the state for the page (ten times a second; the page moves the time on itself between).
    // A paired device waiting for it hears of a change at once (RemoteServer: GET state?w=), the
    // time going on aside: a jump in it (a seek) is a change, "seek" counts them.
    static uint64_t statedAt = 0;
    if (!remote.running() || SDL_GetTicks() - statedAt < 100) return;
    const uint64_t sinceLast = statedAt ? SDL_GetTicks() - statedAt : 0;
    statedAt = SDL_GetTicks();
    const PlayerState& ps = player.state();
    const bool tv = castActive;
    nlohmann::json j;
    j["idle"] = ps.idle;
    j["title"] = ps.title;
    const double pos = tv ? castStatus.position : ps.timePos;
    j["pos"] = pos;
    {
        static double lastPos = -1.0;
        static int64_t seeks = 0;
        static bool lastPlaying = false;
        const double expected = lastPos + (lastPlaying ? double(sinceLast) / 1000.0 * (tv ? 1.0 : ps.speed) : 0.0);
        if (lastPos >= 0.0 && std::fabs(pos - expected) > (tv ? 2.5 : 1.5)) ++seeks;
        lastPos = pos;
        lastPlaying = tv ? castStatus.phase == CastStatus::Phase::Playing : !ps.paused && !ps.idle;
        j["seek"] = seeks;
    }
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
    j["subDelay"] = ps.subDelay;   // (the phone's ruler on its Subtitles page)
    if (!tv) {   // how they look here: size, color, outline or box, how high (a TV has its own)
        const Overlay::SubStyle& s = overlay.subStyle();
        j["subStyle"] = {s.size, s.color, s.box, s.pos};
    }
    j["subFind"] = nlohmann::json::object();   // (an empty one: this computer can be asked)
    if (!g_subNote.empty() && (g_subNoteBusy || SDL_GetTicks() - g_subNoteAt < 20000))
        j["subFind"] = {{"t", g_subNote}, {"busy", g_subNoteBusy}};
    if (!g_subResults.empty()) j["subFind"]["r"] = nlohmann::json::parse(g_subResults, nullptr, false);
    // (how it plays, for "Continue on This iPhone": its sound, subtitles, delays)
    if (!ps.idle && !tv) j["style"] = styleForPhones(remote, overlay, ps);
    {  // speed (this computer only: the TV plays at its own) and the sleep timer
        char sp[16];
        std::snprintf(sp, sizeof sp, "%gx", std::round(ps.speed * 100.0) / 100.0);
        j["speed"] = {{"v", ps.speed}, {"t", sp}};
        const int sc = overlay.sleepChoice();
        std::string label = T("Off");
        if (sc == Overlay::kSleepEndOfVideo) label = T("End of video");
        else if (sc > 0) label = TF("{} min left", {std::to_string(std::max(1, (overlay.sleepLeft() + 59) / 60))});
        nlohmann::json opts = nlohmann::json::array(), mins = nlohmann::json::array();
        for (int i = 0; i < 6; ++i) {
            opts.push_back(i == 0 ? std::string(T("Off"))
                           : i == Overlay::kSleepEndOfVideo ? std::string(T("End of video"))
                           : TF("{} min", {std::to_string(Overlay::kSleepMinutes[i])}));
            mins.push_back(i == 0 ? 0 : i == Overlay::kSleepEndOfVideo ? -1 : Overlay::kSleepMinutes[i]);
        }
        // (and as numbers, for a phone to say them in its own language: "m" each choice's minutes,
        // 0 off, -1 the end of the video; "left" the seconds left)
        j["sleep"] = {{"c", sc}, {"t", label}, {"opts", opts}, {"m", mins}, {"left", sc > 0 ? overlay.sleepLeft() : 0}};
    }
    for (size_t i = 0; i < ps.playlist.size() && i < 500; ++i)
        list.push_back({{"t", playlistEntryName(ps.playlist[i])}, {"c", int(i) == ps.playlistPos}});
    j["list"] = list;
    j["toast"] = {{"id", overlay.toastSerial()}, {"t", overlay.currentToast()}};
    // the next-episode card (a video's last 10 seconds): the phone shows it too, its "Play Now"
    // and "Cancel" are "nextnow" and "nextcancel" here
    if (overlay.nextUpSecs() >= 0 && !ps.idle) j["nextUp"] = {{"t", overlay.nextUpName()}, {"s", overlay.nextUpSecs()}};
    {  // the AirPlay list: the Apple TVs found, and why this video can't go (if it can't)
        nlohmann::json devices = nlohmann::json::array();
        // AirPlay ones first, then Google Cast (as in the player's menu); a TV with both is there
        // twice by the same name, so each says which it is ("k", under the name)
        for (int pass = 0; pass < 2; ++pass)
            for (const AirPlayTarget& d : airplayDevices) {
                const bool gcast = d.deviceId.rfind("gcast:", 0) == 0;
                if (gcast != (pass == 1)) continue;
                devices.push_back({{"id", d.deviceId}, {"n", d.name}, {"k", gcast ? "Google Cast" : "AirPlay"}, {"v", d.video}});
            }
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
                              "Speed", "Sleep Timer",
                              "This Computer", "Looking for Apple TVs...", "Tolga Player was closed.",
                              "This page comes back by itself when Tolga Player opens again.",
                              "The TV's volume is set with its own remote.",
                              "Can't reach Tolga Player. Is it open, and is this phone on the same network?",
                              "Open in the Tolga Player app"})
            tx[w] = T(w);
    }
    j["tx"] = tx;
    j["lang"] = i18n::language();
    remote.setState(j.dump(-1, ' ', false, nlohmann::json::error_handler_t::replace));
}

namespace {
bool isLocalPath(const std::string& p) { return !p.empty() && p.find("://") == std::string::npos; }
std::string baseName(const std::string& p) {
    const size_t slash = p.find_last_of("/\\");
    return slash == std::string::npos ? p : p.substr(slash + 1);
}
}  // namespace

void publishLibrary(RemoteServer& remote, MpvPlayer& player, RecentFiles& recent, ResumePositions& positions,
                    DurationCache& durations, bool castActive, const CastStatus& castStatus) {
    static uint64_t publishedAt = 0;
    if (!remote.running() || SDL_GetTicks() - publishedAt < 1000) return;
    publishedAt = SDL_GetTicks();
    const PlayerState& ps = player.state();
    std::map<std::string, std::string> files;   // key -> path
    auto entry = [&](const std::string& path) {
        const std::string key = tolgalink::fileKey(path);
        files[key] = path;
        double dur = path == ps.path && ps.duration > 0 ? ps.duration : durations.get(path);
        nlohmann::json e = {{"k", key}, {"n", baseName(path)}, {"pos", positions.get(path)}, {"dur", dur > 0 ? dur : -1.0}};
        return e;
    };
    nlohmann::json j;
    nlohmann::json rec = nlohmann::json::array(), list = nlohmann::json::array();
    for (const std::string& path : recent.existing())
        if (isLocalPath(path)) {
            nlohmann::json e = entry(path);
            e["w"] = recent.when(path);   // (the paired devices list it with theirs, by this)
            rec.push_back(e);
        }
    for (size_t i = 0; i < ps.playlist.size() && i < 300; ++i)
        if (isLocalPath(ps.playlist[i].path)) {
            nlohmann::json e = entry(ps.playlist[i].path);
            e["c"] = int(i) == ps.playlistPos;
            list.push_back(e);
        }
    j["recent"] = rec;
    j["playlist"] = list;
    if (!ps.idle && !ps.path.empty()) {
        // a stream (a phone's file, the network's) has no key here: its address instead, so the
        // phone it comes from knows it as its own (and the remote shows it plays, not "nothing")
        nlohmann::json now = isLocalPath(ps.path) ? entry(ps.path)
                                                  : nlohmann::json{{"k", ""}, {"n", baseName(ps.path)}, {"u", ps.path},
                                                                   {"pos", -1.0}, {"dur", ps.duration > 0 ? ps.duration : -1.0}};
        now["title"] = ps.title;
        now["pos"] = castActive ? castStatus.position : ps.timePos;   // (where it is now, not where it was left)
        now["paused"] = castActive ? castStatus.phase != CastStatus::Phase::Playing : ps.paused;
        now["tv"] = castActive ? castStatus.deviceName : std::string();
        j["now"] = now;
    } else {
        j["now"] = nullptr;
    }
    remote.setLibrary(j.dump(-1, ' ', false, nlohmann::json::error_handler_t::replace), std::move(files));
}
