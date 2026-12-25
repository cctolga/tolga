// Tolga — a small, good-looking video player.
// libmpv does the playback, SDL3 gives us a window + GL context, Dear ImGui draws the controls.
#include "SlowTrace.h"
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
#include "AppInternal.h"
using namespace appint;

bool App::handleEvent(const SDL_Event& e) {
    bool frame = false;
    if (g_trace) {
        static std::map<Uint32, int> seen;
        if (seen[e.type]++ < 2 && e.type != g_wakeEvent && e.type != SDL_EVENT_MOUSE_MOTION)
            trace("event 0x%x%s", unsigned(e.type), e.type == SDL_EVENT_WINDOW_EXPOSED ? " (window exposed: visible on screen)" : "");
    }
    if (e.type == g_wakeEvent) {
        bool fileLoaded = false;
        if (!player.processEvents(fileLoaded)) running = false;
        frame = true;  // (the state the controls show may have changed)
        const PlayerState& st = player.state();
        // opened before: continue where it was left
        double resumeAt = -1;
        if (fileLoaded) {
            // a media server's file opened again (the recent list, the last playlist):
            // its name there, not the number in its address
            if (const std::string given = givenTitle(st.path); !given.empty() && st.title != given)
                player.setFileTitle(given);
            resumeAt = positions.get(st.path);
            if (!linkStartPath.empty() && st.path == linkStartPath) {   // (sent over from a phone: from there)
                resumeAt = linkStartAt;
                linkStartPath.clear();
            }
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
        // dwidth/dheight can arrive a little after FILE_LOADED (and are cleared to 0 there, so
        // the previous file's size can't leak in). Fit once per file to its own size — a music
        // cover fits the window to the cover, a film to the film. Aspect / crop / rotation
        // changes afterwards keep the window and letterbox instead.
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
        else if (e.user.code == 4) overlay.showToast(path);  // (a note, e.g. a subtitle saved)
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
            if (!quitAskedAt) quitAskedAt = SDL_GetTicks();
            break;
        case SDL_EVENT_WINDOW_LEAVE_FULLSCREEN:
            fullscreen = false;
            macSetupWindow(window);  // SDL rebuilds the window style after fullscreen
#ifdef __APPLE__
            if (windowedW > 0 && windowedH > 0 && !pip.on) {  // the size and place it had before
                int w = 0, h = 0;  // (normally given back already: macOnFullscreenTransition)
                SDL_GetWindowSize(window, &w, &h);
                if (w != windowedW || h != windowedH) SDL_SetWindowSize(window, windowedW, windowedH);
                SDL_SetWindowPosition(window, windowedX, windowedY);
            }
            windowedNoteAfter = SDL_GetTicks() + 500;
#endif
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
            if (!e.drop.data) break;  // begin/complete markers carry no path
            trace("drop/open file: %s", e.drop.data);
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
            // a double-click on the video: full screen when the button comes up again, as with the
            // control bar's button (Windows, old Intel OpenGL driver: switching while the button
            // was still down crashed in the driver, ig4icd64.dll)
            if (e.button.button == SDL_BUTTON_LEFT && e.button.clicks == 2 && !overlay.wantsMouse() &&
                !overlay.overPanel(e.button.x, e.button.y) && !player.state().idle)
                fullscreenOnRelease = true;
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
            if (e.button.button == SDL_BUTTON_LEFT && fullscreenOnRelease) {
                fullscreenOnRelease = false;
                toggleFullscreen();
            }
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
            case keys::SubtitlesToggle: if (!isSoundFile(player.state())) player.toggleSubVisibility(); break;
            case keys::SubtitleCycle:   if (!isSoundFile(player.state())) player.cycleSubtitle(); break;
            case keys::OpenFile:        showOpenDialog(window); break;
            case keys::OpenUrl:         openUrlDialog(); break;
            case keys::Network:         overlay.openNetworkDialog(); dlna.discover(); break;
            case keys::Quit:            running = false; if (!quitAskedAt) quitAskedAt = SDL_GetTicks(); break;
            case keys::Screenshot:      if (!isSoundFile(player.state())) takeScreenshot(); break;
            case keys::SubtitlesPanel:  // (a song has none: the key does nothing)
                if (!isSoundFile(player.state())) overlay.togglePanel(Overlay::PanelTab::Subtitles);
                break;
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
    return frame;
}

// The sleep timer: pauses the video (on the TV too, while casting) when its time comes, or at
// the end of the video (before the playlist's next one starts), then switches itself off.
void App::sleepTimerTick() {
    int left = 0;
    if (sleepChoice > 0) {
        bool due = false;
        const uint64_t now = SDL_GetTicks();
        if (sleepAt > 0) {
            due = now >= sleepAt;
            left = due ? 0 : int((sleepAt - now + 999) / 1000);
        } else if (sleepChoice == Overlay::kSleepEndOfVideo) {
            const bool tv = castActive();
            const PlayerState& pst = player.state();
            const double pos = tv ? castStatus.position : pst.timePos;
            const double dur = tv ? castStatus.duration : pst.duration;
            due = !pst.idle && dur > 0 && pos >= dur - 1.5;
        }
        if (due) {
            if (castActive()) airplay->setPaused(true);
            else              player.setPause(true);
            sleepChoice = 0;
            sleepAt = 0;
            overlay.showToast(T("Sleep timer: paused"));
            overlay.poke();
            redrawFrames = std::max(redrawFrames, 2);
            trace("sleep timer: paused");
        }
    }
    overlay.setSleepState(sleepChoice, left);

    // "Skip Intro" comes and goes with the chapter, the controls hidden too: drawn then
    static const char* lastSkip = nullptr;
    const PlayerState& pst = player.state();
    const char* skip = pst.idle ? nullptr : Overlay::skipIntroLabel(pst, castActive() ? castStatus.position : pst.timePos);
    if (skip != lastSkip) {
        lastSkip = skip;
        redrawFrames = std::max(redrawFrames, 2);
    }
}

void App::fullscreenTransition(bool starting) {
    overlay.setTransition(starting);
    if (starting) {
        // the controls off the screen before macOS takes the window's picture for its animation
        drawFrame();
        renderer.waitShown(100);
    } else {
        overlay.poke();          // the controls fade in again
        overlay.holdTitlebar();  // the title bar only when the mouse moves
        redrawFrames = std::max(redrawFrames, 2);
    }
}

OverlayActions App::drawFrame() {
#ifdef __APPLE__
    // the window's size and place as a window (given back after full screen; see App.h)
    if (!fullscreen && !pip.on && !overlay.inTransition() &&
        SDL_GetTicks() >= windowedNoteAfter &&
        !(SDL_GetWindowFlags(window) & (SDL_WINDOW_FULLSCREEN | SDL_WINDOW_MAXIMIZED | SDL_WINDOW_MINIMIZED))) {
        SDL_GetWindowPosition(window, &windowedX, &windowedY);
        SDL_GetWindowSize(window, &windowedW, &windowedH);
        macNoteWindowedFrame(window);
    }
#endif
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
    keepAudioTrack(st);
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
    if (remote.running())   // (a phone streams the film from this computer's server)
        for (const LinkComputer& ph : phones->computers())
            if (ph.online) apView.phones.push_back({ph.id, ph.name});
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
        // the last file's previews go at once: a song (no previews), or a video whose own
        // aren't started yet, showed the previous film's pictures on the seek bar
        thumbnails.clear();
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
    {
        SlowTrace t("recent files checked");
        overlay.setRecentFiles(st.idle ? &recent.existing() : nullptr);
        if (st.idle) overlay.setHome(homeView());
    }
    // ---- the playlist kept: written when it (or where it is) changes; offered when idle. A
    // single file counts too: "Continue" is always what played last (a file opened on its own
    // after a playlist was offered the old playlist before)
    {
        static std::string savedSig;
        if (!st.idle && !st.playlist.empty() && st.playlistPos >= 0 && !configDir.empty()) {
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
            if (lastPlaylist.paths.size() >= 2)  // (a single file: no "1 / 1")
                count = std::to_string(lastPlaylist.pos + 1) + " / " + std::to_string(lastPlaylist.paths.size());
        }
        overlay.setContinue(name, count);
    }
    {
        SlowTrace t("default player, update, network, title bar");
        overlay.setDefaultPlayer(defaultAvailable, offerDefault, defaultNote);
        overlay.setUpdate(updater.status(), updater.automatic(), Updater::storeBuild());
        if (overlay.networkOpen()) {
            Overlay::NetworkView nv{dlna.servers(), dlna.searching(), dlna.listing()};
            nv.phones = phones->computers();
            nv.phoneState = phones->state();
            nv.phoneLibrary = phones->library();
            nv.phoneFolder = phones->folder();
            overlay.setNetwork(std::move(nv));
        }
        overlay.setCustomChrome(chrome::customFrame(), (SDL_GetWindowFlags(window) & SDL_WINDOW_MAXIMIZED) != 0);
    }
    // the idle screen solid (what is behind the window showing through looked like smudges);
    // TOLGA_SEE_THROUGH=1: a little see-through again (macOS through Metal; Windows and Linux
    // where the window was made with alpha)
    static const bool seeThroughOn = [] { const char* v = std::getenv("TOLGA_SEE_THROUGH"); return v && *v == '1'; }();
    const bool seeThrough = st.idle && seeThroughOn &&
                            (macMetalActive() || (SDL_GetWindowFlags(window) & SDL_WINDOW_TRANSPARENT) != 0);
    overlay.setSeeThrough(seeThrough);
    renderer.setSeeThrough(seeThrough);
    macSetSeeThrough(window, seeThrough);
    OverlayActions act;
    {
        SlowTrace t("overlay.draw");
        act = overlay.draw(st, fullscreen, apView, onlineView, playlistView);
    }
    int winW = 0, winH = 0;
    SDL_GetWindowSize(window, &winW, &winH);
    if (const float uiW = ImGui::GetIO().DisplaySize.x; uiW > 0 && winW > 0)
        chrome::update(window, float(winW) / uiW, fullscreen);
    chrome::setDarkTitlebar(window, !overlay.lightTheme());
    tfDraw = SDL_GetTicksNS() - tfBeforeDraw;
    // the title bar buttons fade together with the controls
    macSetTitlebarAlpha(window, overlay.titlebarHeld() ? 0.0f : overlay.controlsAlpha());
    macSetAppearance(window, overlay.lightTheme());
    const Uint64 tfBeforeImgui = SDL_GetTicksNS();
    // (the music screen's sphere covers mpv's picture, the cover as a one-frame video: mpv isn't
    // asked to draw it 30 times a second for nothing. TOLGA_SPHERE_MPV=1: it is, to compare.)
    static const bool mpvUnderSphere = [] { const char* v = std::getenv("TOLGA_SPHERE_MPV"); return v && *v == '1'; }();
    const bool drawVideo = !st.idle && (mpvUnderSphere || !overlay.glowTick());
    renderer.submit(overlay.finish(), fbw, fbh, drawVideo, chrome::wantsRoundCorners(window, fullscreen),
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
}

void App::applyActions(const OverlayActions& act, const PlayerState& st) {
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
    if (act.closeFile) {   // the "x" over the video: stopped (its place kept), the home screen
        const PlayerState& pst = player.state();
        std::fprintf(stderr, "[player] closed with the x at %.1f s of %.1f (%s)%s\n", pst.timePos, pst.duration, pst.title.c_str(),
                     castActive() ? ", casting stopped" : "");
        if (castActive() || !castTarget.empty()) stopCast(false);   // (its place: the TV's, kept above each frame)
        else if (!pst.idle && pst.duration > 0) positions.update(pst.path, pst.timePos, pst.duration);
        positions.flush();
        player.stop();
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
    if (!act.forgetRecent.empty()) recent.remove(act.forgetRecent);
    if (!act.forgetRemoteKey.empty()) {   // (one list: the phone takes it off its own)
        std::fprintf(stderr, "[recent] taking %s off %s's list\n", act.forgetRemoteKey.c_str(), act.forgetRemoteId.c_str());
        phones->command(act.forgetRemoteId, "forget", act.forgetRemoteKey);
        phones->readRecentsSoon();
    }
    if (act.clearRecentEverywhere)
        for (const LinkComputer& ph : phones->computers())
            if (ph.online) {
                std::fprintf(stderr, "[recent] clearing %s's list too\n", ph.name.c_str());
                phones->command(ph.id, "clearrecent", "");
                phones->readRecentsSoon();
            }
    if (act.clearRecent) {
        recent.clear();
        lastPlaylist = LastPlaylist{};  // also drop the "Continue" card
        if (!configDir.empty()) saveLastPlaylist(configDir, lastPlaylist);
        overlay.setContinue("", "");
    }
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
        else              player.seekRelative(act.seekRelative, act.seekRelativeExact);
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
    if (act.selectAudio) {
        player.selectAudio(act.audioId);
        audioKept = act.audioId < 0 ? -1 : act.audioId;  // (none on purpose: left alone)
        audioRetryAt = 0;
    }
    if (act.selectSecondarySub)  player.selectSecondarySubtitle(act.secondarySubId);
    if (act.setSubVisible)       player.setSubVisibility(act.subVisible);
    if (act.setSecondaryVisible) player.setSecondarySubVisibility(act.secondaryVisible);
    if (act.selectVideo)         player.selectVideo(act.videoId);
    if (act.setAudioDelay)       player.setAudioDelay(act.audioDelay);
    if (act.setSpeed)            player.setSpeed(act.speed);
    if (act.setSleep) {
        sleepChoice = act.sleepChoice;
        const int minutes = Overlay::kSleepMinutes[std::clamp(sleepChoice, 0, 5)];
        sleepAt = minutes > 0 ? SDL_GetTicks() + uint64_t(minutes) * 60000 : 0;
        sleepTimerTick();
    }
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
    // save a downloaded one as a file: offered beside the video as "<video>.<language>.srt"
    if (act.onlineSave >= 0 && act.onlineSave < int(onlineStatus.results.size())) {
        const OnlineSubtitle& r = onlineStatus.results[size_t(act.onlineSave)];
        const std::string kept = r.localPath.empty() ? online.localFile(r.fileId) : r.localPath;
        if (!kept.empty()) {
            std::string suggested;
            if (st.path.find("://") == std::string::npos && !st.path.empty()) {
                std::filesystem::path v = utf8Path(st.path);
                std::string name = utf8String(v.stem());
                if (!r.language.empty()) name += "." + r.language;
                name += utf8String(utf8Path(kept).extension());
                suggested = utf8String(v.parent_path() / utf8Path(name));
            }
            showSaveSubtitleDialog(window, kept, suggested);
        }
    }

    // Lift subtitles above the control bar while it is shown, like IINA does.
    int wantPos = 100;
    if (overlay.controlsShown() && !st.idle) {
        int winW = 0, winH = 0;
        SDL_GetWindowSize(window, &winW, &winH);
        if (winH > 0)
            // (plus room above the bar: its glass bends in what lies up to 38 points beyond its
            // edge, and a subtitle line right above it showed squeezed into the rim)
            wantPos = std::clamp(100 - int(100.0f * (Overlay::controlsHeight() + 40.0f) * uiScale(window) / winH), 45, 100);
    }
    if (wantPos != subPos) {
        player.setSubPos(wantPos);
        subPos = wantPos;
    }
    if (act.setVolume) {
        player.setVolume(act.volume);
        if (st.muted) player.setMute(false);
    }
}
