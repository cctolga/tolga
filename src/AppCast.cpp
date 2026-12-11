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
    remote.stop();
    remoteProblem.clear();
    if (!overlay.remoteOn() || overlay.remoteToken().empty()) return;
    std::string error;
    if (!remote.start(7480, overlay.remoteToken(), pushWake, error)) {
        remoteProblem = "The phone remote couldn't start: this computer doesn't let it use the network.";
        std::fprintf(stderr, "[remote] %s\n", error.c_str());
    }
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
