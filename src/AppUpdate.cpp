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

void App::perFrameUpdates() {
    sleepTimerTick();
    // the control bar's ink follows the glass under it (light / dark): drawn again when it turns
    if (renderer.glassSettling()) redrawFrames = std::max(redrawFrames, 1);  // (the glass after a size change)
    if (overlay.setGlassLuma(renderer.glassLuminance()) && overlay.controlsAlpha() > 0.0f)
        redrawFrames = std::max(redrawFrames, 1);
    {   // the system refused to start the sound device (macOS: afplay fails the same way): said once
        // in a while, with the device's name, instead of a video playing on without sound
        static uint64_t seenFailures = 0, toldAt = 0;
        const PlayerState& ps = player.state();
        if (ps.soundStartFailed != seenFailures) {
            seenFailures = ps.soundStartFailed;
            if (toldAt == 0 || SDL_GetTicks() - toldAt > 30000) {
                toldAt = SDL_GetTicks();
                std::string name;
                for (const auto& [id, desc] : ps.audioDevices)
                    if (id == ps.audioDevice) name = desc;
                if (name.empty() || ps.audioDevice == "auto") name = T("the system's sound output");
                overlay.showToast(TF("The system can't start the sound output ({}). Pick another one in the Audio panel, "
                                     "or restart the computer.", {name}));
                trace("sound: the system can't start %s", name.c_str());
                redrawFrames = std::max(redrawFrames, 2);
            }
        }
    }
    // The recent files are checked again every few seconds while the idle screen shows (a NAS
    // or a disk mounted after the app started), from here: the screen itself is drawn only
    // when something changes. When an answer changes the list (the checks run on threads of
    // their own), it is drawn again: at start-up the files on a NAS showed up only at the next
    // mouse move.
    if (player.state().idle) recent.existing();
    if (recent.takeChanged()) redrawFrames = std::max(redrawFrames, 2);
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
                trace("yt-dlp: %s (%s HLS for the TV, %s streams)", pageJob->title.c_str(),
                      pageJob->manifest.empty() ? "no" : "with", pageJob->hls ? "HLS" : "plain");
                if (!pageJob->manifest.empty()) {
                    if (g_castUrlFor.size() > 64) g_castUrlFor.clear();  // don't grow without bound
                    g_castUrlFor[pageJob->video] = pageJob->manifest;
                }
                if (pageJob->hls) {
                    if (g_pageAudioFor.size() > 64) g_pageAudioFor.clear();
                    g_pageAudioFor[pageJob->video] = pageJob->audio;
                }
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
            if (autoSubs.forced) setPhoneSubtitleNote(online.status().message, false);   // ("Added ...")
            autoSubs.downloading = false;
            autoSubs.forced = false;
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
            if (!s.busy && s.downloadingId == 0 && s.error) {
                autoSubs.downloading = false;
                if (autoSubs.forced) setPhoneSubtitleNote(s.message, false);   // (the daily limit...)
                autoSubs.forced = false;
            }
        }
    }

    // ---- a phone's search through this computer: its results sent to it (as its own list shows
    // them), and taken back when another video plays
    {
        const PlayerState& pst = player.state();
        if (!phoneSubs.path.empty() && (pst.idle || pst.path != phoneSubs.path)) {
            phoneSubs = {};
            setPhoneSubtitleResults("");
        }
        if (phoneSubs.searching) {
            const OpenSubtitlesStatus s = online.status();
            if (!s.searching && (s.resultsSerial != phoneSubs.serial || s.error)) {
                phoneSubs.searching = false;
                nlohmann::json list = nlohmann::json::array();
                for (const OnlineSubtitle& r : s.results) {
                    if (list.size() >= 40) break;
                    list.push_back({{"id", r.fileId}, {"lang", r.language}, {"name", r.release.empty() ? r.fileName : r.release},
                                    {"dl", r.downloads}, {"match", r.hashMatch}, {"done", !r.localPath.empty()}});
                }
                std::fprintf(stderr, "[remote] the phone's search: %zu result(s)%s\n", s.results.size(), s.error ? " (an error)" : "");
                setPhoneSubtitleResults(list.dump());
                setPhoneSubtitleNote(s.error ? s.message : s.results.empty() ? std::string(T("No subtitles found.")) : s.message, false);
            }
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
                    online.findMusicCover(term, byAlbum, [gen, path, ownPicture, this](std::string image, std::string file) {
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
        // (once a second: plugging in or out shows within a second; the check asks the system
        // for its power sources, well under a millisecond)
        if (lastPowerCheck == 0 || SDL_GetTicks() - lastPowerCheck >= 1000) {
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

    // ---- the glow (Settings > While Music Plays): cover colors breathing with the sound
    updateMusicGlow(player, overlay, renderer, castStatus);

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
    updateNextEpisodeCard(player, overlay, castStatus, castPath, nextCancelledFor, nextShown, redrawFrames);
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
            std::fprintf(stderr, "[cast] failed at %.1f s: %s\n", castStatus.position, castStatus.error.c_str());
            overlay.showToast(T(castStatus.error.c_str()));  // the module's English, translated when known
            stopCast(false);
        } else if (castStatus.phase == P::Ended) {
            std::fprintf(stderr, "[cast] ended at %.1f s of %.1f s\n", castStatus.position, castStatus.duration);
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
}
