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
#include "CleanTitle.h"
#include "LinkHost.h"
#include <filesystem>
#include <fstream>
#include <iterator>
#include <thread>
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
#include <cctype>
#include <set>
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

void App::startCast(const std::string& deviceId, double startAt) {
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
        // and its two HLS streams, for a TV that isn't an Apple TV (packaged by the module; one
        // that doesn't know these track types skips them)
        if (const auto streams = g_pageAudioFor.find(st.path); streams != g_pageAudioFor.end()) {
            tracks.push_back({0, "page-video", -1, "h264", "", st.title, st.path, false});
            tracks.push_back({0, "page-audio", -1, "aac", "", "", streams->second, false});
        }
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
}

void App::stopCast(bool resume) {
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
}

bool App::castActive() {
 return castStatus.active(); 
}

void App::holdWhileCasting() {
    if (castStatus.active() || !castTarget.empty()) player.setPause(true);
}

void App::updateTextVersions(const PlayerState& st) {
    const std::string key = st.path + "#" + std::to_string(st.tracks.size());
    if (key == textVersionsKey) return;
    textVersionsKey = key;
    textVersions.clear();
    if (st.idle || configDir.empty()) return;
    for (const Track& t : st.tracks)
        if (t.type == "sub" && !isTextSubtitle(t) && t.ffIndex >= 0)
            textVersions[t.id] = SubtitleOcr::cachePath(configDir, st.path, t.ffIndex);
}

int64_t App::loadedTextVersion(const PlayerState& st, int64_t fromTrack) {
    const auto it = textVersions.find(fromTrack);
    if (it == textVersions.end()) return -1;
    // (by file name: it is unique, and mpv may spell the folder differently)
    const std::string name = it->second.substr(it->second.find_last_of("/\\") + 1);
    for (const Track& t : st.tracks)
        if (t.type == "sub" && t.external && t.externalFile.size() >= name.size() &&
            t.externalFile.compare(t.externalFile.size() - name.size(), name.size(), name) == 0)
            return t.id;
    return -1;
}

void App::addTextSubtitle(const std::string& srt, int64_t fromTrack) {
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
}

void App::applyRemote() {
    linkAdvertiser.stop();
    remote.stop();
    remoteProblem.clear();
    if (!overlay.remoteOn() || overlay.remoteToken().empty()) return;
    std::string error;
    if (!remote.start(7480, overlay.remoteToken(), pushWake, error)) {
        remoteProblem = "The phone remote couldn't start: this computer doesn't let it use the network.";
        std::fprintf(stderr, "[remote] %s\n", error.c_str());
        return;
    }
    // Tolga Player on a phone or tablet (docs/ecosystem.md): which computer this is, and this
    // computer on the home network, so the app finds it again when its address changes
    const std::string id = tolgalink::computerId(configDir), name = tolgalink::computerName();
#if defined(__APPLE__)
    const char* os = "macOS";
#elif defined(_WIN32)
    const char* os = "Windows";
#else
    const char* os = "Linux";
#endif
    nlohmann::json info = {{"api", tolgalink::kApi}, {"id", id}, {"name", name}, {"app", "Tolga Player"},
                           {"version", TOLGA_VERSION}, {"os", os}};
    remote.setInfo(info.dump(-1, ' ', false, nlohmann::json::error_handler_t::replace));
    // the folders the phone may look into: the user's films, music and downloads
    {
        std::vector<std::pair<std::string, std::string>> roots;
        auto add = [&](SDL_Folder which, const char* name) {
            const char* p = SDL_GetUserFolder(which);
            if (!p || !*p) return;
            std::string path = p;
            while (path.size() > 1 && (path.back() == '/' || path.back() == '\\')) path.pop_back();
            roots.push_back({name, path});   // (in English: each phone says it in its own language)
        };
#ifdef __APPLE__
        add(SDL_FOLDER_VIDEOS, "Movies");
#else
        add(SDL_FOLDER_VIDEOS, "Videos");
#endif
        add(SDL_FOLDER_MUSIC, "Music");
        add(SDL_FOLDER_DOWNLOADS, "Downloads");
        remote.setSharedFolders(roots);
    }
    // the seeking preview on the phone: the seek bar's pictures (of the film playing here)
    remote.setThumbs([this](double at) {
        std::vector<uint8_t> pixels, jpeg;
        int w = 0, h = 0;
        if (thumbnails.frameAt(at, pixels, w, h) < 0 || w <= 0 || h <= 0) return std::string();
        if (!encodeJpeg(pixels.data(), w, h, 80, jpeg)) return std::string();
        return std::string(jpeg.begin(), jpeg.end());
    });
    // the pictures of its films for the phones' lists (made with ffmpeg the first time)
    startPosterMaker();
    remote.setPosters([this](const std::string& key, const std::string& path, std::string& jpeg) {
        return int(posterMaker->poster(key, path, jpeg));
    });
    linkAdvertiser.start(name, id, remote.port());
}

void App::artworkAt(double at) {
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
}

void App::openUrl(std::string url) {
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
        // takes it as it is), from the page's HLS when it has it: its addresses work without the
        // "n" signature yt-dlp has to work out for the plain ones (which got 403 when the yt-dlp
        // here was too old for YouTube's latest player), and a TV other than an Apple TV gets
        // these two streams packaged by the AirPlay module. Then whatever is best.
        // -j: everything about it as JSON (the chosen streams, and the page's HLS manifest)
        // --encoding utf-8: on Windows its output would otherwise be in the system's code page,
        // which isn't valid JSON text for anything outside it (Turkish titles...)
        const std::string errFile = utf8String(std::filesystem::temp_directory_path() / "tolga-yt-dlp.log");
        const bool ok = proc.start({ytdlp, "--no-playlist", "--no-warnings", "--encoding", "utf-8", "-f",
                                    "bv*[height<=1080][vcodec^=avc1][protocol^=m3u8]+ba[protocol^=m3u8]/"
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
        bool hls = false;  // both streams are HLS playlists
        if (code == 0 && j.is_object()) {
            title = j.value("title", std::string());
            if (j.contains("requested_formats") && j["requested_formats"].is_array()) {
                hls = true;
                for (const auto& f : j["requested_formats"]) {
                    const std::string u = f.value("url", std::string());
                    if (f.value("vcodec", std::string("none")) != "none") video = u;
                    else audio = u;
                    hls &= f.value("protocol", std::string()).rfind("m3u8", 0) == 0;
                }
                hls &= !video.empty() && !audio.empty();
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
            job->hls = hls;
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
}

void App::openUrlDialog() {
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
}

void App::connectShare(std::string u) {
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
}

// Tolga Player on the user's phones (docs/ecosystem.md): the page of one in Network kept fresh,
// one of its files played here (where it is goes back to it now and then, and when it ends
// here), and the film sent over to one from the cast menu (it pauses here).
// How the film plays here (its sound, subtitles, delays), for a phone taking it over: a subtitle
// file loaded here is offered to it by the remote's server.
std::string App::styleForPhones(const PlayerState& st) {
    return ::styleForPhones(remote, overlay, st);
}

void App::tickPhones(const OverlayActions& act) {
    const PlayerState& st = player.state();
    const Uint64 now = SDL_GetTicks();
    pendingStyle.tick(player, st, now);
    phones->watch(overlay.networkOpen() ? overlay.phonePage() : std::string());
    if (!act.phoneForget.empty()) phones->unpair(act.phoneForget, tolgalink::computerId(configDir));   // (the phone told too)
    if (act.phoneAddOpened) phones->clearForgotten();   // (adding one on purpose: one taken off may come back)
    if (!act.phoneBrowse.empty() && !overlay.phonePage().empty()) {   // (a folder of the phone's, in Files)
        std::fprintf(stderr, "[phones] listing a folder of the phone's: %s\n", act.phoneBrowse.c_str());
        phones->browse(overlay.phonePage(), act.phoneBrowse == "/" ? std::string() : act.phoneBrowse);
    }
    // one of its files, here: from where it was left there
    if (!act.phonePlay.key.empty()) {
        const std::string url = phones->fileUrl(act.phonePlayFrom, act.phonePlay.key, act.phonePlay.name);
        std::fprintf(stderr, "[phones] playing %s from the phone (from %.1f s)\n", act.phonePlay.name.c_str(), act.phonePlay.pos);
        if (!url.empty()) {
            setGivenTitle(url, act.phonePlay.title);
            linkStartPath = url;
            linkStartAt = act.phonePlay.pos;
            player.load(url, act.phonePlay.title);
            holdWhileCasting();
        }
    }
    // something starts playing here (wherever its file is: here, a phone's, the network's): the
    // phones that are on become its remote at once
    if (!st.idle && !st.path.empty() && st.path != phonesToldPath) {
        phonesToldPath = st.path;
        static const std::string self = tolgalink::computerId(configDir);
        // (at once, on a thread each; to one marked off too: it may have just come on)
        if (phones->computers().empty()) std::fprintf(stderr, "[phones] playing here: no phone paired to tell\n");
        for (const LinkComputer& ph : phones->computers()) {
            std::fprintf(stderr, "[phones] playing here: %s becomes the remote%s\n", ph.name.c_str(), ph.online ? "" : " (if it is on)");
            phones->commandNow(ph.id, "remote", self + "|" + (st.title.empty() ? st.path.substr(st.path.find_last_of("/\\") + 1) : st.title));
        }
    } else if (st.idle) {
        phonesToldPath.clear();
    }
    // a phone's file playing here
    std::string id, key;
    const bool phoneFile = !st.idle && phones->parseFileUrl(st.path, id, key);
    auto report = [&] {
        if (!phoneStreamKey.empty() && phoneStreamPos > 0)
            phones->command(phoneStreamId, "resume", phoneStreamKey, phoneStreamPos, phoneStreamDur);
    };
    // ... while it plays (or waits at its end before that), the phone is asked whether it is still
    // there: gone (Tolga closed there, the phone locked or off the network), the film stops, it
    // is said why, and the home screen shows
    const bool endedThere = st.ended && st.duration > 0 && st.timePos >= st.duration - 5;
    phones->keepAlive(phoneFile && !endedThere ? id : std::string());
    if (phoneFile && !endedThere && phones->gone(id)) {
        std::string name = "iPhone";
        for (const LinkComputer& ph : phones->computers())
            if (ph.id == id) name = ph.name;
        std::fprintf(stderr, "[phones] %s is gone while its file played (at %.1f s): stopped\n", name.c_str(), st.timePos);
        phones->keepAlive("");
        phoneStreamKey.clear();   // (its place can't reach it now)
        player.stop();
        overlay.showToast(TF("Lost the connection to {}. Tolga Player has to stay open on it.", {name}));
        return;
    }
    if (phoneFile) {
        if (key != phoneStreamKey) {
            report();
            phoneStreamId = id;
            phoneStreamKey = key;
            phoneStreamPos = -1.0;
            phoneReportAt = now;
        }
        if (st.timePos > 0) phoneStreamPos = st.timePos;
        if (st.duration > 0) phoneStreamDur = st.duration;
        if (!st.paused && now - phoneReportAt > 15000) {
            phoneReportAt = now;
            report();
        }
    } else if (!phoneStreamKey.empty()) {
        report();
        phoneStreamKey.clear();
    }
    // the cast menu: the film goes on on a phone, from here
    if (!act.sendToPhone.empty() && !st.idle) {
        std::string name = "iPhone";
        for (const LinkComputer& ph : phones->computers())
            if (ph.id == act.sendToPhone) name = ph.name;
        const double pos = castActive() ? castStatus.position : st.timePos;
        if (phoneFile && id == act.sendToPhone) {   // its own file: back to it
            std::fprintf(stderr, "[phones] %s goes back to %s at %.1f s\n", key.c_str(), name.c_str(), pos);
            phones->command(id, "playkey", key, pos, st.duration, styleForPhones(st));
            phoneStreamKey.clear();   // (the phone has it from here)
        } else if (st.path.find("://") == std::string::npos && remote.running()) {
            // a file of this computer: the phone streams it from the remote's server (it is in its
            // library while it plays)
            std::string file = st.path.substr(st.path.find_last_of("/\\") + 1), enc;
            static const char* hex = "0123456789ABCDEF";
            for (unsigned char ch : file) {
                if (std::isalnum(ch) || ch == '-' || ch == '_' || ch == '.' || ch == '~') enc += char(ch);
                else { enc += '%'; enc += hex[ch >> 4]; enc += hex[ch & 15]; }
            }
            const std::string url = "http://" + localNetworkAddress() + ":" + std::to_string(remote.port()) + "/" +
                                    overlay.remoteToken() + "/file/" + tolgalink::fileKey(st.path) + "/" + enc;
            std::fprintf(stderr, "[phones] %s goes on on %s at %.1f s: %s\n", file.c_str(), name.c_str(), pos, url.c_str());
            if (st.duration > 0) positions.update(st.path, pos, st.duration);
            phones->command(act.sendToPhone, "playurl", url, pos, st.duration, styleForPhones(st));
        } else {
            overlay.showToast(T("Only a file on this computer can go on on the phone."));
            return;
        }
        player.setPause(true);
        overlay.showToast(TF("Continuing on {}.", {name}));
    }
}

// ---------------------------------------------------------------- the home screen
// The maker of the films' pictures (for the phones; and lighter ones for the home screen's dark
// ones, read again when made). False with no config folder.
bool App::startPosterMaker() {
    if (posterMaker) return true;
    if (configDir.empty()) return false;
    posterMaker = std::make_unique<PosterMaker>(configDir);
    posterMaker->onBetter([shared = posterShared](const std::string& path) {
        std::lock_guard<std::mutex> lock(shared->mutex);
        shared->done.push_back(path);
    });
    return true;
}

namespace {
std::string posterFileOf(const std::string& configDir, const std::string& path) {
    return configDir + "posters/" + tolgalink::fileKey(path) + ".jpg";
}
std::string lengthText(double s) {
    const long t = long(s + 0.5);
    if (t < 60) return TF("{} s", {std::to_string(std::max(0L, t))});
    const long m = (t + 30) / 60;
    if (m < 60) return TF("{} min", {std::to_string(m)});
    return TF("{0} h {1} min", {std::to_string(m / 60), std::to_string(m % 60)});
}
std::string clockText(double s) {
    const long t = long(std::max(0.0, s));
    char b[32];
    if (t >= 3600) std::snprintf(b, sizeof b, "%ld:%02ld:%02ld", t / 3600, t / 60 % 60, t % 60);
    else std::snprintf(b, sizeof b, "%ld:%02ld", t / 60, t % 60);
    return b;
}
}  // namespace

// While a film plays: its picture where it is now (a minute in, then every minute), from
// mpv's snapshot, made 800 wide on a thread.
void App::tickPosters() {
    const PlayerState& st = player.state();
    if (configDir.empty() || st.idle || st.path.find("://") != std::string::npos || !(st.duration > 30.0) ||
        st.videoW <= 0 || isSoundFile(st))
        return;
    const Uint64 now = SDL_GetTicks();
    const bool first = st.path != posterFor;
    if (first) {
        if (st.timePos < std::min(60.0, st.duration * 0.1)) return;   // (a film's first minute: a logo, black)
    } else if (st.paused || now - posterAt < 60000) {
        return;
    }
    if (posterShared->busy.exchange(true)) return;
    posterFor = st.path;
    posterAt = now;
    std::error_code ec;
    std::filesystem::create_directories(utf8Path(configDir + "posters"), ec);
    const std::string shot = configDir + "posters/snapshot.jpg", out = posterFileOf(configDir, st.path);
    std::filesystem::remove(utf8Path(shot), ec);
    player.snapshot(shot);
    std::thread([shared = posterShared, shot, out, path = st.path, at = st.timePos] {
        // (mpv writes it in a moment: waited for, its size settled)
        std::vector<uint8_t> data;
        for (int i = 0; i < 40 && data.empty(); ++i) {
            std::this_thread::sleep_for(std::chrono::milliseconds(100));
            std::error_code e;
            const auto n1 = std::filesystem::file_size(utf8Path(shot), e);
            if (e || n1 == 0) continue;
            std::this_thread::sleep_for(std::chrono::milliseconds(100));
            const auto n2 = std::filesystem::file_size(utf8Path(shot), e);
            if (e || n2 != n1) continue;
            std::ifstream in(utf8Path(shot), std::ios::binary);
            data.assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
        }
        std::vector<uint8_t> rgba, small, jpeg;
        int w = 0, h = 0;
        bool ok = !data.empty() && decodeImage(data.data(), data.size(), rgba, w, h);
        if (ok) {   // (nearly) black, where the picture it has is lighter: that one kept
            const float light = pictureLight(rgba.data(), w, h);
            if (light < kDarkPicture) {
                std::ifstream in(utf8Path(out), std::ios::binary);
                const std::vector<uint8_t> old((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
                std::vector<uint8_t> o;
                int ow = 0, oh = 0;
                if (!old.empty() && decodeImage(old.data(), old.size(), o, ow, oh) && pictureLight(o.data(), ow, oh) > light) {
                    std::fprintf(stderr, "[home] picture at %.0f s: too dark (%.0f), the old one kept\n", at, light);
                    ok = false;
                }
            }
        }
        if (ok) {   // 800 wide at most (a box filter by a whole factor)
            const int f = std::max(1, (w + 799) / 800), sw = w / f, sh = h / f;
            small.assign(size_t(sw) * sh * 4, 0);
            for (int y = 0; y < sh; ++y)
                for (int x = 0; x < sw; ++x)
                    for (int ch = 0; ch < 4; ++ch) {
                        unsigned sum = 0;
                        for (int dy = 0; dy < f; ++dy)
                            for (int dx = 0; dx < f; ++dx) sum += rgba[(size_t(y * f + dy) * w + size_t(x * f + dx)) * 4 + ch];
                        small[(size_t(y) * sw + x) * 4 + ch] = uint8_t(sum / unsigned(f * f));
                    }
            ok = encodeJpeg(small.data(), sw, sh, 82, jpeg);
            if (ok) {
                {
                    std::ofstream o(utf8Path(out + ".part"), std::ios::binary | std::ios::trunc);
                    o.write(reinterpret_cast<const char*>(jpeg.data()), std::streamsize(jpeg.size()));
                }
                std::error_code e;
                std::filesystem::rename(utf8Path(out + ".part"), utf8Path(out), e);
                ok = !e;
            }
            w = sw;
            h = sh;
        }
        std::fprintf(stderr, "[home] picture at %.0f s: %s (%dx%d, %zu bytes)\n", at, ok ? "made" : "not made", w, h, jpeg.size());
        std::error_code e;
        std::filesystem::remove(utf8Path(shot), e);
        if (ok) {
            std::lock_guard<std::mutex> lock(shared->mutex);
            shared->done.push_back(path);
        }
        shared->busy = false;
    }).detach();
}

// What the home screen shows: the recent files (their pictures loaded into the render thread's
// slots when first shown), the first one left halfway on top, the phones that are on.
Overlay::HomeView App::homeView() {
    Overlay::HomeView v;
    {
        std::lock_guard<std::mutex> lock(posterShared->mutex);
        for (const std::string& p : posterShared->done) {
            posterSlots.erase(p);
            posterMissingAt.erase(p);
        }
        posterShared->done.clear();
        if (phonePosterResult && phonePosterResult->second != 0) {   // (the last phone picture's answer)
            const int r = phonePosterResult->second;
            phonePosterState[phonePosterResult->first] = r == 5 ? 4 : r;
            if (r >= 4) phonePosterAgain[phonePosterResult->first] = SDL_GetTicks() + (r == 5 ? 2500 : 15000);
            phonePosterResult.reset();
        }
    }
    const Uint64 now = SDL_GetTicks();
    auto slotFor = [&](const std::string& path, int& w, int& h) {
        const auto it = posterSlots.find(path);
        if (it != posterSlots.end() && posterSlotOf[size_t(std::max(0, it->second[0]))] == path) {
            w = it->second[1];
            h = it->second[2];
            return it->second[0];
        }
        const auto miss = posterMissingAt.find(path);
        if (miss != posterMissingAt.end() && now - miss->second < 15000) return -1;
        std::ifstream in(utf8Path(posterFileOf(configDir, path)), std::ios::binary);
        const std::vector<uint8_t> data((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
        std::vector<uint8_t> rgba;
        if (data.empty() || !decodeImage(data.data(), data.size(), rgba, w, h)) {
            posterMissingAt[path] = now;
            return -1;
        }
        // (nearly) black: a lighter frame of the film looked for, put in its place when found
        const float light = pictureLight(rgba.data(), w, h);
        if (light < kDarkPicture && path.rfind("phone:", 0) != 0 && startPosterMaker())
            posterMaker->brighten(tolgalink::fileKey(path), path, light);
        // a slot: its old picture's, or the next one round (the oldest)
        int slot = it != posterSlots.end() && it->second[0] >= 0 && posterSlotOf[size_t(it->second[0])] == path ? it->second[0] : -1;
        if (slot < 0) {
            slot = posterNext;
            posterNext = (posterNext + 1) % RenderThread::kPosterSlots;
            if (!posterSlotOf[size_t(slot)].empty()) posterSlots.erase(posterSlotOf[size_t(slot)]);
            posterSlotOf[size_t(slot)] = path;
        }
        renderer.setPoster(slot, w, h, rgba);
        posterSlots[path] = {slot, w, h};
        return slot;
    };
    for (const std::string& path : recent.existing()) {
        Overlay::HomeItem it;
        it.path = path;
        it.sound = mediaKind(path) == 2;
        const std::string given = givenTitle(path);
        const std::string file = path.substr(path.find_last_of("/\\") + 1);
        if (!given.empty()) {
            it.title = given;
        } else {
            const CleanTitle c = cleanTitle(file);
            it.title = c.season > 0 ? c.title + " · " + TF("Season {0}, Episode {1}", {std::to_string(c.season), std::to_string(c.episode)})
                     : c.year > 0 ? c.title + " (" + std::to_string(c.year) + ")" : c.title;
        }
        const double at = positions.get(path);
        double len = positions.duration(path);   // (as it was when it played; else the probe's)
        if (!(len > 0)) len = durations.get(path);
        if (at > 0 && len > 0) it.progress = float(at / len);
        it.meta = at > 0 ? (len > 0 ? clockText(at) + "  ·  " + TF("{} left", {lengthText(len - at)}) : TF("Continue: {}", {clockText(at)}))
                         : len > 0 ? lengthText(len) : std::string();
        if (!it.sound) it.poster = slotFor(path, it.posterW, it.posterH);
        it.when = recent.when(path);
        v.recent.push_back(std::move(it));
    }
    // a phone's film's picture: on the disk (fetched before), else asked of the phone
    auto phoneSlot = [&](const std::string& id, const std::string& key, int& w, int& h) {
        const std::string name = "phone:" + id + ":" + key;
        const int slot = slotFor(name, w, h);
        if (slot >= 0) return slot;
        int& st = phonePosterState[name];
        if (st == 4 && now >= phonePosterAgain[name]) st = 0;
        if (st == 0) {
            st = 1;
            phonePosterQueue.emplace_back(id, key);
        }
        return -1;
    };
    std::map<std::string, std::string> names;   // the phones that are on: ID -> name
    for (const LinkComputer& ph : phones->computers())
        if (ph.online) {
            v.phones.push_back({ph.id, ph.name});
            names[ph.id] = ph.name;
        } else {
            v.phonesOff.push_back({ph.id, ph.name});   // (listed too: it can be removed there)
        }
    // the recent files of the phones paired (one user: one list), each streamed from there
    for (const auto& [id, list] : phones->recents()) {
        const auto name = names.find(id);
        if (name == names.end()) continue;
        for (const LinkFile& f : list) {
            Overlay::HomeItem it;
            it.device = id;
            it.deviceName = name->second;
            it.file = f;
            it.path = id + ":" + f.key;   // (its picture's tint; what it is called on this list)
            it.sound = mediaKind(f.name) == 2;
            if (!f.title.empty()) {
                it.title = f.title;
            } else {
                const CleanTitle c = cleanTitle(f.name);
                it.title = c.season > 0 ? c.title + " · " + TF("Season {0}, Episode {1}", {std::to_string(c.season), std::to_string(c.episode)})
                         : c.year > 0 ? c.title + " (" + std::to_string(c.year) + ")" : c.title;
            }
            const double at = f.pos, len = f.dur;
            if (at > 0 && len > 0) it.progress = float(at / len);
            it.meta = at > 0 ? (len > 0 ? clockText(at) + "  ·  " + TF("{} left", {lengthText(len - at)}) : TF("Continue: {}", {clockText(at)}))
                             : len > 0 ? lengthText(len) : std::string();
            it.meta = it.meta.empty() ? name->second : it.meta + "  ·  " + name->second;
            it.when = f.when;
            if (!it.sound) it.poster = phoneSlot(id, f.key, it.posterW, it.posterH);
            v.recent.push_back(std::move(it));
        }
    }
    // the next phone picture asked for: fetched on a thread (read from the disk on a later frame)
    if (!phonePosterQueue.empty() && !phonePosterBusy.exchange(true)) {
        const auto [id, key] = phonePosterQueue.front();
        phonePosterQueue.pop_front();
        const std::string name = "phone:" + id + ":" + key, file = posterFileOf(configDir, name);
        LinkClient* link = phones.get();
        auto shared = posterShared;
        auto result = std::make_shared<std::pair<std::string, int>>(name, 0);
        phonePosterResult = result;
        std::filesystem::create_directories(utf8Path(configDir + "posters"));
        // (detached, and waited for as the app quits: App::run ends only once phonePosterBusy
        // is false again, before `phones` and this App go away)
        std::thread([link, shared, result, id = id, key = key, file, this] {
            int status = 0;
            std::string jpeg;
            const bool ok = link->get(id, "poster/" + key, 15000, status, jpeg);
            int now;   // 2 here, 3 none, 4 again later
            if (ok && status == 200 && !jpeg.empty()) {
                {
                    std::ofstream o(utf8Path(file + ".part"), std::ios::binary | std::ios::trunc);
                    o.write(jpeg.data(), std::streamsize(jpeg.size()));
                }
                std::error_code e;
                std::filesystem::rename(utf8Path(file + ".part"), utf8Path(file), e);
                now = e ? 4 : 2;
            } else {
                now = ok && (status == 410 || status == 404) ? 3 : 4;
            }
            std::fprintf(stderr, "[home] the phone's picture of %s: %s (status %d)\n", key.c_str(),
                         now == 2 ? "here" : now == 3 ? "none" : ok && status == 202 ? "being made" : "no answer", status);
            {
                std::lock_guard<std::mutex> lock(shared->mutex);
                result->second = ok && status == 202 ? 5 : now;   // (5: being made there: again soon)
                if (now == 2) shared->done.push_back(result->first);
            }
            phonePosterBusy = false;
        }).detach();
    }
    // newest first; a file on both (the same name) once: the one opened last
    std::stable_sort(v.recent.begin(), v.recent.end(),
                     [](const Overlay::HomeItem& a, const Overlay::HomeItem& b) { return a.when > b.when; });
    std::set<std::string> seen;
    v.recent.erase(std::remove_if(v.recent.begin(), v.recent.end(),
                                  [&](const Overlay::HomeItem& it) {
                                      std::string n = it.device.empty() ? it.path.substr(it.path.find_last_of("/\\") + 1) : it.file.name;
                                      for (char& ch : n) ch = char(std::tolower(static_cast<unsigned char>(ch)));
                                      return !seen.insert(n).second;
                                  }),
                   v.recent.end());
    if (v.recent.size() > 24) v.recent.resize(24);
    // (the list has a phone's files: this computer's say where they are too)
    bool mixed = false;
    for (const Overlay::HomeItem& it : v.recent) mixed |= !it.device.empty();
    if (mixed)
        for (Overlay::HomeItem& it : v.recent)
            if (it.device.empty()) it.meta = it.meta.empty() ? std::string(T("This Computer")) : it.meta + "  ·  " + T("This Computer");
    for (size_t i = 0; i < v.recent.size() && v.hero < 0; ++i)
        if (v.recent[i].progress > 0 && !v.recent[i].sound) v.hero = int(i);
    return v;
}
