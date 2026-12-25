// Tolga — a small, good-looking video player.
// libmpv does the playback, SDL3 gives us a window + GL context, Dear ImGui draws the controls.
#include "App.h"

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
#include "MediaUtils.h"
#include "SingleInstance.h"
#include "RemoteServer.h"
#include "RemoteState.h"
#include "LinkHost.h"
#include "GivenTitles.h"
#include <nlohmann/json.hpp>

#include <SDL3/SDL.h>
#include <SDL3/SDL_opengl.h>
#ifdef _WIN32
#endif

#include <algorithm>
#include <iterator>
#include <filesystem>
#include <regex>
#include <cmath>
#include <cstdarg>
#include <cstdint>
#include <cstdlib>
#include <cstdio>
#include <cstring>
#include <sstream>
#include <tuple>
#include <cctype>
#include <chrono>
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
#include "AppInternal.h"

// The music screen's sphere: 24 frames a second. Each frame is what costs (measured on a Mac:
// 30 a second about 20% of a core), and 15 or 20 looked jerky. TOLGA_SPHERE_FPS: another rate.
int appint::sphereFrameMs() {
    static const int ms = [] {
        const char* v = std::getenv("TOLGA_SPHERE_FPS");
        const int fps = v ? std::atoi(v) : 0;
        return fps >= 5 && fps <= 120 ? 1000 / fps : 1000 / 24;
    }();
    return ms;
}
using namespace appint;

App::App(std::string cfg)
    : configDir(std::move(cfg)),
      online(configDir, pushWake),
      updater(configDir, pushWake),
      dlna(pushWake),
      recent(configDir, pushWake),
      positions(configDir),
      videoSettings(configDir),
      durations(pushWake),
      thumbnails(pushWake),
      subtitleOcr(pushWake) {
    phones = std::make_unique<LinkClient>(configDir, pushWake, "link-phones.json");
}

void App::followAudioDevice(const PlayerState& st, bool force) {
    if (st.audioDevices.empty()) {  // (not listed yet)
        if (force) player.setAudioDevice(audioApplied = overlay.audioDevice());
        return;
    }
    const std::string want = overlay.audioDevice().empty() ? std::string("auto") : overlay.audioDevice();
    bool listed = false;
    for (const auto& d : st.audioDevices) listed |= d.first == want;
#ifdef __linux__
    // An ALSA output offered beside PipeWire (Linux: see the Output list in OverlayControls) is
    // PipeWire's again once the system's settings switch the card to it: PipeWire holds it then
    // and opening it directly fails, so the system's (which is that output now) is used.
    for (const auto& d : st.audioDevices) {
        const bool pw = d.first.rfind("pipewire/", 0) == 0 || d.first.rfind("pulse/", 0) == 0;
        if (pw && want.rfind("alsa/hdmi:", 0) == 0 && d.first.find(".hdmi-") != std::string::npos) listed = false;
        if (pw && want.rfind("alsa/sysdefault:", 0) == 0 && d.first.find(".analog-") != std::string::npos) listed = false;
    }
#endif
    // The picked device coming back (an HDMI TV after the Mac's lid was opened) is listed a
    // moment before it works, and goes away once more meanwhile: opened at once, it failed and
    // the sound dropped again. So until it has stayed listed for 3 seconds the system's is used
    // (unless it is the one in use, or was just picked in the settings).
    const Uint64 now = SDL_GetTicks();
    if (!listed) audioListedSince = 0;
    else if (!audioListedSince) audioListedSince = now;
    std::string use = "auto";
    if (want != "auto" && listed &&
        (audioApplied == want || audioApplied.empty() || now - audioListedSince >= 3000))
        use = want;
    if (use == audioApplied && !force) return;
    if (use != audioApplied && !audioApplied.empty())
        std::fprintf(stderr, "[audio] sound device: %s\n",
                     use == want ? ("the picked one, " + use).c_str()
                                 : (listed ? "the system's until the picked one settles" : "the system's, the picked one went away"));
    audioApplied = use;
    player.setAudioDevice(use);
    player.reloadAudio();
}

void App::keepAudioTrack(const PlayerState& st) {
    if (st.idle || st.tracks.empty()) return;
    if (st.path != audioKeptFor) {
        audioKeptFor = st.path;
        audioKept = 0;
        audioRetryAt = 0;
        audioRetries = 0;
    }
    int64_t selected = 0;
    bool any = false;
    for (const Track& t : st.tracks)
        if (t.type == "audio") {
            any = true;
            if (t.selected) selected = t.id;
        }
    if (!any) return;
    if (selected > 0) {
        if (audioRetryAt)
            std::fprintf(stderr, "[audio] track %lld plays again (device %s, after %d tries)\n",
                         (long long)selected, st.audioDevice.c_str(), audioRetries);
        audioKept = selected;
        audioRetryAt = 0;
        audioRetries = 0;
        return;
    }
    if (audioKept <= 0) return;  // none picked by the user, or none playing yet
    const Uint64 now = SDL_GetTicks();
    if (!audioRetryAt) {
        std::string devices;
        for (const auto& d : st.audioDevices) devices += (devices.empty() ? "" : ", ") + d.first;
        std::fprintf(stderr, "[audio] track %lld was dropped (device %s, sound out: %s; devices: %s)\n",
                     (long long)audioKept, st.audioDevice.c_str(), st.soundOut ? "yes" : "no", devices.c_str());
        audioRetryAt = now + 500;  // (give the device list a moment to settle)
        return;
    }
    if (now < audioRetryAt) return;
    ++audioRetries;
    // the picked device, or the system's while that one is away; then the track again
    if (audioRetries == 1 || audioRetries % 10 == 0)
        std::fprintf(stderr, "[audio] selecting track %lld again (try %d)\n", (long long)audioKept, audioRetries);
    followAudioDevice(st, true);
    player.selectAudio(audioKept);
    audioRetryAt = now + (audioRetries < 5 ? 1000 : 3000);
}

void App::applySubStyle() {
    const Overlay::SubStyle& s = overlay.subStyle();
    player.setSubStyle(Overlay::subScale(s.size), Overlay::subColor(s.color), s.box != 0, Overlay::subMarginY(s.pos));
}

void App::toggleFullscreen() {
    leavePip();
    fullscreen = !fullscreen;
    trace("fullscreen: %s", fullscreen ? "on" : "off");
    SDL_SetWindowFullscreen(window, fullscreen);
    trace("fullscreen: asked");
}

void App::leavePip() {
    if (!pip.on) return;
    pip.on = false;
    SDL_SetWindowAlwaysOnTop(window, false);
    SDL_SetWindowSize(window, pip.w, pip.h);
    SDL_SetWindowPosition(window, pip.x, pip.y);
    overlay.setPip(false);
}

void App::togglePip() {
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
    // a quarter of the screen's width, at least the smallest window (Overlay::kWindowMinW x 270)
    int w = std::clamp(area.w / 4, int(Overlay::kWindowMinW * ui), int(720 * ui));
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
}

void App::takeScreenshot() {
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
}

int App::run(int argc, char** argv) {
    if (auto code = init(argc, argv)) return *code;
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
                                  : (castScreen ? 33 : glowing ? sphereFrameMs() : barsMoving ? 50 : 100);
            if (wait > 0) {
                macWaitForEvents(wait);
                gotEvent = SDL_PollEvent(&e);
            }
            lastBusyTurn = SDL_GetTicks();
        }
#else
        bool gotEvent = busy ? SDL_PollEvent(&e)
                             : SDL_WaitEventTimeout(&e, castScreen ? 33 : glowing ? sphereFrameMs() : barsMoving ? 50 : 100);
#endif
        if (g_trace && SDL_GetTicksNS() - tWait > 120000000ull)
            trace("waiting for an event took %.0f ms", (SDL_GetTicksNS() - tWait) / 1e6);

        bool newFrame = false;
        Uint64 tEvent = SDL_GetTicksNS();
        while (gotEvent) {
            if (handleEvent(e)) newFrame = true;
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

        perFrameUpdates();
        // keep the time label ticking while the TV plays (a few times per second is plenty);
        // about 30 times a second while the cast screen shows, for its animation
        const Uint64 castEvery = player.state().idle ? 250 : 33;
        if (castStatus.active() && !windowHidden && SDL_GetTicks() - lastCastRedraw >= castEvery) {
            lastCastRedraw = SDL_GetTicks();
            redrawFrames = std::max(redrawFrames, 1);
        }
        // the control bar's playing bars, about 20 times a second while they show
        static Uint64 lastBarsRedraw = 0;
        static Uint64 lastBlink = 0;  // (a dialog's text cursor: about twice a second)
        if (overlay.wantsBlink() && SDL_GetTicks() - lastBlink >= 500) {
            lastBlink = SDL_GetTicks();
            redrawFrames = std::max(redrawFrames, 1);
        }
        if ((barsMoving && SDL_GetTicks() - lastBarsRedraw >= 50) ||
            (glowing && SDL_GetTicks() - lastBarsRedraw >= Uint64(sphereFrameMs()))) {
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
                if (c.name == "log") {   // a paired device's log line, for measuring (TOLGA_LINK_DEBUG=1)
                    if (std::getenv("TOLGA_LINK_DEBUG")) std::fprintf(stderr, "%s [from the phone] %s\n", linkClock().c_str(), c.value.substr(0, 400).c_str());
                }
                else if (c.name == "toggle")     act.togglePause = !act.togglePause;
                else if (c.name == "seek")       { act.seekRelative += v; act.seekRelativeExact = true; }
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
                else if (c.name == "speed")      { act.setSpeed = true; act.speed = std::clamp(v, 0.25, 4.0); }
                else if (c.name == "subsearch") {   // a phone's "Search Online...": this computer looks (its hash, its account)
                    const PlayerState& pst = player.state();
                    const OpenSubtitlesSettings os = online.settings();
                    std::fprintf(stderr, "[remote] subtitles searched for by the phone (%s)\n", pst.title.c_str());
                    setPhoneSubtitleResults("");
                    if (pst.idle) setPhoneSubtitleNote(T("Nothing is playing."), false);
                    else if (!os.hasApiKey()) setPhoneSubtitleNote(T("This build has no OpenSubtitles API key. Add one under Account..."), false);
                    else if (online.status().busy) setPhoneSubtitleNote(T("Searching..."), true);
                    else {
                        const bool local = pst.path.find("://") == std::string::npos;
                        phoneSubs.path = pst.path;
                        phoneSubs.serial = online.status().resultsSerial;
                        phoneSubs.searching = true;
                        online.search(local ? pst.path : std::string(), OpenSubtitles::queryFromFileName(pst.path), os.languages);
                        setPhoneSubtitleNote(T("Searching..."), true);
                    }
                }
                else if (c.name == "subdl") {   // one of those results, picked on the phone: downloaded here and shown
                    const int64_t fileId = int64_t(v);
                    const OpenSubtitlesStatus os = online.status();
                    const auto r = std::find_if(os.results.begin(), os.results.end(), [&](const OnlineSubtitle& x) { return x.fileId == fileId; });
                    std::fprintf(stderr, "[remote] subtitle %lld picked on the phone%s\n", (long long)fileId, r == os.results.end() ? ": not in the results" : "");
                    if (r == os.results.end() || player.state().path != phoneSubs.path) {
                        setPhoneSubtitleNote(T("Search again: the results are old."), false);
                    } else if (!os.busy) {
                        autoSubs.forced = true;
                        autoSubs.downloading = true;
                        online.download(*r);
                        setPhoneSubtitleNote(T("Downloading..."), true);
                    }
                }
                else if (c.name == "substyle") {   // the phone's Style rows: "size,color,box,pos"
                    Overlay::SubStyle s = overlay.subStyle();
                    if (std::sscanf(c.value.c_str(), "%d,%d,%d,%d", &s.size, &s.color, &s.box, &s.pos) == 4) {
                        overlay.setSubStyle(s);
                        act.setSubStyle = true;
                        std::fprintf(stderr, "[remote] subtitle style from the phone: %s\n", c.value.c_str());
                    }
                }
                else if (c.name == "subdelay") {   // the phone's ruler (seconds, + later)
                    const double d = std::clamp(v, -60.0, 60.0);
                    std::fprintf(stderr, "[remote] subtitle delay %+.2f s (from the phone)\n", d);
                    player.setSubDelay(d);
                }
                else if (c.name == "nextnow") {   // the next-episode card's buttons, on the phone
                    std::fprintf(stderr, "[remote] next episode: Play Now (from the phone)\n");
                    act.nextPlayNow = true;
                }
                else if (c.name == "nextcancel") {
                    std::fprintf(stderr, "[remote] next episode: Cancel (from the phone)\n");
                    act.nextCancel = true;
                }
                else if (c.name == "sleep")      { act.setSleep = true; act.sleepChoice = std::clamp(int(v), 0, 5); }
                else if (c.name == "castmenu")   act.airplayMenuOpened = true;  // (the list found again)
                else if (c.name == "cast" && hasAirPlay) {  // an Apple TV's ID, or "" for this computer
                    act.selectCastTarget = true;
                    act.castTarget = c.value;
                }
                // from Tolga Player on a phone or tablet (docs/ecosystem.md): a file of this
                // computer's library played here, from where the phone was ("continue on the
                // computer"); and where the phone left one, so it continues there next time here
                // a phone offering its files: where it is (paired once, or again when it moved)
                else if (c.name == "phone") {
                    bool known = false, on = false;
                    std::string phoneId, phoneName;
                    for (const LinkComputer& ph : phones->computers())
                        if (phones->address(ph.id) == c.value) {
                            known = true;
                            on = ph.online;
                            phoneId = ph.id;
                            phoneName = ph.name;
                        }
                    static std::string lastAnnounce;   // (each new one logged, not every 15 s)
                    if (c.value != lastAnnounce) {
                        lastAnnounce = c.value;
                        std::fprintf(stderr, "[phones] a phone says it is at %s (%s)\n", c.value.c_str(),
                                     !known ? "not paired at that address" : on ? "paired, on" : "paired, taken as off");
                    }
                    if (known && !on) {   // (it has just come on: it says so itself, so on at once)
                        std::fprintf(stderr, "%s [phones] \"%s\" is back at %s: on now (it said so itself)\n", linkClock().c_str(),
                                     phoneName.c_str(), c.value.c_str());
                        phones->heard(phoneId, true);
                    }
                    Uint64& askedAt = phoneOffered[c.value];
                    if (!known && (askedAt == 0 || SDL_GetTicks() - askedAt > 30000)) {
                        askedAt = SDL_GetTicks() | 1;
                        std::fprintf(stderr, "[phones] a phone offers its files at %s\n", c.value.c_str());
                        phones->pair(c.value, true);
                    }
                }
                // a paired phone leaving (its app went off the screen or ended): off at once
                else if (c.name == "phoneoff") {
                    bool known = false;
                    for (const LinkComputer& ph : phones->computers())
                        if (phones->address(ph.id) == c.value) {
                            known = true;
                            std::fprintf(stderr, "%s [phones] \"%s\" says it is leaving: off now\n", linkClock().c_str(), ph.name.c_str());
                            phones->heard(ph.id, false);
                        }
                    if (!known) std::fprintf(stderr, "[phones] a phone not known at %s says it is leaving\n", c.value.c_str());
                }
                // a paired device showing our recent files with its own: one taken off its list
                // (it is one list: taken off here too), or all of them
                else if (c.name == "forget") {
                    std::string gone;
                    for (const std::string& path : recent.existing())
                        if (tolgalink::fileKey(path) == c.value) gone = path;
                    std::fprintf(stderr, "[recent] a paired device took %s off the list%s\n", c.value.c_str(),
                                 gone.empty() ? " (not one of ours now)" : "");
                    if (!gone.empty()) act.forgetRecent = gone;
                }
                // a phone took this computer off its list: it is taken off here too (`value`: the phone's ID)
                else if (c.name == "unpair") {
                    std::string name;
                    for (const LinkComputer& ph : phones->computers())
                        if (ph.id == c.value) name = ph.name;
                    std::fprintf(stderr, "[phones] %s took this computer off its list: taken off here too\n",
                                 name.empty() ? c.value.substr(0, 8).c_str() : name.c_str());
                    if (!name.empty()) phones->forget(c.value);
                }
                else if (c.name == "clearrecent") {
                    std::fprintf(stderr, "[recent] a paired device cleared the list\n");
                    act.clearRecent = true;
                }
                // a phone's film, on here from where it was there (it stopped there)
                else if (c.name == "playurl") {
                    std::string id, key;
                    if (!phones->parseFileUrl(c.value, id, key)) {
                        std::fprintf(stderr, "[phones] playurl from a phone not known: %s\n", c.value.c_str());
                        continue;
                    }
                    std::string name = c.value.substr(c.value.find_last_of('/') + 1);
                    std::string decoded;
                    for (size_t i = 0; i < name.size(); ++i) {
                        if (name[i] == '%' && i + 2 < name.size()) { decoded += char(std::strtol(name.substr(i + 1, 2).c_str(), nullptr, 16)); i += 2; }
                        else decoded += name[i];
                    }
                    if (const size_t dot = decoded.find_last_of('.'); dot != std::string::npos && dot > 0) decoded.erase(dot);
                    setGivenTitle(c.value, decoded);
                    linkStartPath = c.value;
                    linkStartAt = c.pos.empty() ? -1.0 : std::atof(c.pos.c_str());
                    std::fprintf(stderr, "[phones] continuing %s here at %.1f s\n", decoded.c_str(), linkStartAt);
                    act.openPath = c.value;
                    overlay.showToast(TF("Continuing here: {}", {decoded}));
                    if (!c.style.empty()) {   // (its sound, subtitles, delays as they were there)
                        const std::string url = c.value;
                        pendingStyle.set(parsePlayStyle(c.style), [url](const std::string& p) { return p == url; }, SDL_GetTicks());
                    }
                }
                else if (c.name == "open" || c.name == "resume") {
                    const std::string path = remote.libraryPath(c.value);
                    const double pos = c.pos.empty() ? -1.0 : std::atof(c.pos.c_str());
                    double dur = c.dur.empty() ? -1.0 : std::atof(c.dur.c_str());
                    if (path.empty()) {
                        std::fprintf(stderr, "[link] %s: no file %s in the library\n", c.name.c_str(), c.value.c_str());
                        continue;
                    }
                    if (dur <= 0) dur = path == rs.path && rs.duration > 0 ? rs.duration : durations.get(path);
                    if (c.name == "open" && !c.style.empty())   // (its sound, subtitles, delays as they were there)
                        pendingStyle.set(parsePlayStyle(c.style), [path](const std::string& p) { return p == path; }, SDL_GetTicks());
                    std::fprintf(stderr, "[link] %s %s at %.1f s (of %.1f)\n", c.name.c_str(), path.c_str(), pos, dur);
                    if (pos >= 0 && dur > 0) positions.update(path, pos, dur);
                    if (c.name == "resume") {
                        positions.flush();
                        // The film still open here, paused (it went on on the phone): it moves to
                        // where the phone is, so a play here goes on from there, not from where it
                        // was left here. (Playing here, or on a TV: left as it is.)
                        if (path == rs.path && !rs.idle && rs.paused && !castActive() && pos >= 0 &&
                            std::fabs(pos - rs.timePos) > 1.0) {
                            std::fprintf(stderr, "[link] %s is open here, paused at %.1f s: moved to %.1f s, where the phone is\n",
                                         path.c_str(), rs.timePos, pos);
                            act.seekAbsolute = true;
                            act.seekExact = true;
                            act.seekTo = pos;
                        }
                    } else if (path == rs.path && !rs.idle) {
                        if (pos >= 0) { act.seekAbsolute = true; act.seekExact = true; act.seekTo = pos; }
                        if (rs.paused) act.togglePause = !act.togglePause;
                    } else {
                        act.openPath = path;   // (opening it continues where positions has it)
                    }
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

        applyActions(act, st);

        // A paired iPhone or iPad takes this computer's license key (GET .../license) and unlocks
        // casting there with it: given to the server when the license changes
        if (int(licenseInfo.state) != licenseShared) {
            licenseShared = int(licenseInfo.state);
            std::string key;
            if (licenseInfo.state == LicenseInfo::State::Licensed && !configDir.empty()) {
                std::ifstream f(configDir + "license.txt");
                std::getline(f, key);
                while (!key.empty() && std::isspace(static_cast<unsigned char>(key.back()))) key.pop_back();
                if (key.rfind("TOLGA1-", 0) != 0) key.clear();
            }
            remote.setLicenseKey(key);
            std::fprintf(stderr, "[license] paired phones and tablets %s this computer's license\n",
                         key.empty() ? "can't take" : "can take");
        }
        // the phone remote: QR address, and the page state a few times a second (RemoteState.cpp)
        updatePhoneRemote(remote, overlay, player, airplayDevices, castStatus, castActive(), castTarget,
                          castBlocked, hasAirPlay, remoteProblem);
        publishLibrary(remote, player, recent, positions, durations, castActive(), castStatus);
        tickPhones(act);
        tickPosters();
    }

    // how long quitting takes, step by step (a step of 50 ms or more is named)
    const auto quitStart = std::chrono::steady_clock::now();
    if (quitAskedAt)
        std::fprintf(stderr, "[quit] asked for %llu ms ago (the last frame)\n", (unsigned long long)(SDL_GetTicks() - quitAskedAt));
    auto quitLast = quitStart;
    auto quitStep = [&](const char* what) {
        const auto now = std::chrono::steady_clock::now();
        const long long ms = (long long)std::chrono::duration_cast<std::chrono::milliseconds>(now - quitLast).count();
        if (ms >= 50) std::fprintf(stderr, "[quit] %s: %lld ms\n", what, ms);
        quitLast = now;
    };
    // Gone from the screen and silent at once: what is left (telling the phone, up to 1.5 s, and
    // closing the rest) goes on behind, so quitting feels instant.
    player.setPause(true);
    SDL_HideWindow(window);
    SDL_PumpEvents();   // (the window goes now, not when the loop would draw again)
    quitStep("hiding the window");
    remote.closing(1500);  // (the phone's page says Tolga Player was closed)
    quitStep("telling the phone");
    // a check still asking the AirPlay module (a file on the network can take seconds): it ends
    // before the module goes away with `airplay`, or it would ask a module that is gone
    while (castCheck->running > 0) SDL_Delay(5);  // a fast local check; let it finish before airplay is torn down
    quitStep("the AirPlay check");
    // a phone's picture still being fetched: its thread uses `phones` and this App, so it ends
    // first (it gives up on its own within 15 s; a phone that answers, in a moment)
    {
        const Uint64 since = SDL_GetTicks();
        bool said = false;
        while (phonePosterBusy) {
            if (!said && SDL_GetTicks() - since >= 1000) {
                std::fprintf(stderr, "[home] waiting for a phone's picture still being fetched\n");
                said = true;
            }
            SDL_Delay(5);
        }
        if (said) std::fprintf(stderr, "[home] it ended after %llu ms\n", (unsigned long long)(SDL_GetTicks() - since));
    }
    quitStep("the phone's picture");
    linkAdvertiser.stop();   // (a goodbye on the network: the phone's list drops this computer at once)
    quitStep("the goodbye on the network");
    remote.stop();
    quitStep("the remote server");
    SDL_RemoveEventWatch(liveResizeWatch, &liveDraw);
    positions.flush();
    quitStep("saving positions");
    if (updater.finishOnQuit()) std::fprintf(stderr, "[update] it is put in place now; Tolga Player starts again\n");
    quitStep("the update");
    airplay->shutdown();
    quitStep("AirPlay");
    renderer.stop();    // first: mpv's drawing and the textures go with the OpenGL context's thread
    quitStep("the drawing thread");
    overlay.shutdown();
    quitStep("the overlay");
    player.shutdown();
    quitStep("mpv");
    g_waker.stop();
    SDL_GL_DestroyContext(gl);
    SDL_DestroyWindow(window);
    g_mediaHandler = nullptr;
    SDL_Quit();
    quitStep("SDL");
    std::fprintf(stderr, "[quit] the app's own steps: %lld ms in all\n",
                 (long long)std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - quitStart).count());
    return 0;
}
