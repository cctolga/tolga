#include "RemoteState.h"

#include "RemoteServer.h"   // RemoteServer, localNetworkAddress
#include "Overlay.h"        // Overlay, phoneTrackName, playlistEntryName
#include "MpvPlayer.h"      // MpvPlayer, PlayerState, Track
#include "I18n.h"           // T, TF, i18n::language

#include <nlohmann/json.hpp>
#include <SDL3/SDL.h>

#include <cmath>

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
            ip = localNetworkAddress();
            ipAt = SDL_GetTicks();
        }
        if (remote.running() && !ip.empty())
            url = "http://" + ip + ":" + std::to_string(remote.port()) + "/" + overlay.remoteToken() + "/";
        std::string problem = remoteProblem;
        if (remote.running() && url.empty())
            problem = "This computer isn't on a network the phone could reach. Connect it to Wi-Fi or a cable.";
        overlay.setRemoteInfo(url, problem, remote.phoneConnected());
    }

    // ---- the state for the page (a few times a second; the page moves the time on itself between)
    static uint64_t statedAt = 0;
    if (!remote.running() || SDL_GetTicks() - statedAt < 300) return;
    statedAt = SDL_GetTicks();
    const PlayerState& ps = player.state();
    const bool tv = castActive;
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
    {  // speed (this computer only: the TV plays at its own) and the sleep timer
        char sp[16];
        std::snprintf(sp, sizeof sp, "%gx", std::round(ps.speed * 100.0) / 100.0);
        j["speed"] = {{"v", ps.speed}, {"t", sp}};
        const int sc = overlay.sleepChoice();
        std::string label = T("Off");
        if (sc == Overlay::kSleepEndOfVideo) label = T("End of video");
        else if (sc > 0) label = TF("{} min left", {std::to_string(std::max(1, (overlay.sleepLeft() + 59) / 60))});
        nlohmann::json opts = nlohmann::json::array();
        for (int i = 0; i < 6; ++i)
            opts.push_back(i == 0 ? std::string(T("Off"))
                           : i == Overlay::kSleepEndOfVideo ? std::string(T("End of video"))
                           : TF("{} min", {std::to_string(Overlay::kSleepMinutes[i])}));
        j["sleep"] = {{"c", sc}, {"t", label}, {"opts", opts}};
    }
    for (size_t i = 0; i < ps.playlist.size() && i < 500; ++i)
        list.push_back({{"t", playlistEntryName(ps.playlist[i])}, {"c", int(i) == ps.playlistPos}});
    j["list"] = list;
    j["toast"] = {{"id", overlay.toastSerial()}, {"t", overlay.currentToast()}};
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
                              "Can't reach Tolga Player. Is it open, and is this phone on the same network?"})
            tx[w] = T(w);
    }
    j["tx"] = tx;
    j["lang"] = i18n::language();
    remote.setState(j.dump(-1, ' ', false, nlohmann::json::error_handler_t::replace));
}
