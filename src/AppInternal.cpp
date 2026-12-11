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

namespace appint {

// TOLGA_TRACE=1: timing of the start-up and slow frames, written to /tmp/tolga-trace.log
// (for "the window appears late" kind of problems; macOS: open --env TOLGA_TRACE=1 -a ...)
FILE* g_trace = nullptr;
Uint64 g_traceStart = 0;
void trace(const char* fmt, ...) {
    if (!g_trace) return;
    char msg[256];
    va_list ap;
    va_start(ap, fmt);
    std::vsnprintf(msg, sizeof msg, fmt, ap);
    va_end(ap);
    std::fprintf(g_trace, "%9.1f ms  %s\n", (SDL_GetTicksNS() - g_traceStart) / 1e6, msg);
    std::fflush(g_trace);
}

// When the graphics driver can't give OpenGL 2.1. The Microsoft Store version can't run on
// Intel graphics from before 2012 even where the installer's copy does: Windows treats a
// packaged app as a Windows 10 one, and those old drivers refuse to load into such programs.
std::string oldGraphicsMessage() {
    std::string msg = T("Tolga Player needs OpenGL 2.1 or newer, and the graphics driver of this computer doesn't provide it.");
    if (defaultapp::packaged())
        msg = msg + "\n\n" + T("This Microsoft Store version can't use older graphics drivers like this one. The installer from cctolga.github.io/tolga works on this computer.");
    return msg;
}

std::string readTextFile(const std::string& path) {
    std::ifstream f(utf8Path(path), std::ios::binary);
    if (!f) return {};
    std::stringstream ss;
    ss << f.rdbuf();
    return ss.str();
}

// Redraws during a live window resize: macOS runs its own loop then, and SDL reports the new
// size only through event watchers (SDL_EVENT_WINDOW_EXPOSED with data1 = 1).
bool SDLCALL liveResizeWatch(void* userdata, SDL_Event* event) {
    if (event->type == SDL_EVENT_WINDOW_EXPOSED && event->window.data1 == 1)
        (*static_cast<std::function<void()>*>(userdata))();
    return true;
}

// Stands in for the AirPlay module in builds without it: no receivers, never casting.

Uint32 g_wakeEvent = 0;  // pushed by mpv threads (new frame / new events)
Uint32 g_aboutEvent = 0;  // "About Tolga Player" in the macOS app menu
std::atomic<uint64_t> g_coverGen{0}, g_coverShown{~0ull};  // Control Center's poster: for which video
// a sound file's cover found online (iTunes): the picture the TV shows when the file has none
std::mutex g_musicCoverMutex;
MusicCover g_musicCover;
std::function<void(int, double)> g_mediaHandler;  // (set in main, where the player is)
Uint32 g_mediaEvent = 0;  // a media key / Now Playing command (macOS): code = MediaCommand, data1 = ms
Uint32 g_openEvent = 0;  // pushed by the file dialog callback (data1 = strdup'ed path,
                         // code 0 = open video, 1 = subtitle, 2 = add to the playlist)

// Wakes the main loop. Called from other threads (mpv's video thread, AirPlay, downloads).
// They must not push the SDL event themselves: SDL_PushEvent takes SDL's event-watch lock,
// and while the window is being resized the main thread holds that lock while it waits in
// mpv_render_context_render for mpv's video thread. If that video thread then pushed the
// event itself, each would wait for the other forever (sound kept playing, picture and app
// hung). So callers only raise a flag, and this small thread does the pushing; if it has to
// wait for the lock, nobody else does.
// Never destroyed: a thread still running as the program ends (a cover being read, a check of
// a file on the network) may wake it then; stop() is called at the end of main.
Waker& g_waker = *new Waker;

void pushWake() {
    g_waker.wake();
}

void onFileDialog(void* kind, const char* const* files, int) {
    if (!files || !files[0]) return;  // cancelled or error
    const int code = int(reinterpret_cast<intptr_t>(kind));
    for (int i = 0; files[i]; ++i) {
        SDL_Event e{};
        e.type = g_openEvent;
        // several videos picked with "Open": the first replaces what plays, the rest are added
        e.user.code = (code == 0 && i > 0) ? 2 : code;
        e.user.data1 = SDL_strdup(files[i]);
        SDL_PushEvent(&e);
        if (code == 1) break;
    }
    macWakeMain();
}

// A sound file whose cover is still being looked up: sending it to the TV waits a little (the
// cover is given only when casting starts; sent at once, the TV went without it now and then).
bool musicCoverPending(const PlayerState& st) {
    if (st.idle || !isSoundFile(st)) return false;
    bool own = false;
    for (const Track& t : st.tracks) own |= t.type == "video";
    if (own) return false;  // its own picture goes to the TV
    std::lock_guard<std::mutex> lock(g_musicCoverMutex);
    return !(g_musicCover.askedFor == st.path && g_musicCover.answered);
}






// A sound file's own lyrics, when they carry their times ("[01:23.45] ..." lines, as an .lrc):
// written to a .lrc in the temporary folder and added as a subtitle, so they scroll with the
// song here and on the TV. Not when an .lrc file next to it was loaded already. Lyrics without
// times aren't shown (there is no telling when each line is sung).
void addEmbeddedLyrics(MpvPlayer& player, const PlayerState& st) {
    for (const Track& t : st.tracks)
        if (t.type == "sub") return;  // its own .lrc (or other subtitles) already
    static const std::regex timed(R"(\[\d{1,3}:\d{2}([.:]\d{1,3})?\])");
    for (const auto& [key, value] : player.metadata()) {
        std::string k = key;
        for (char& c : k) c = char(std::tolower((unsigned char)c));
        const bool lyrics = k.rfind("lyrics", 0) == 0 || k == "unsyncedlyrics" || k == "uslt" || k == "syncedlyrics";
        if (!lyrics || !std::regex_search(value, timed)) continue;
        uint64_t h = 1469598103934665603ull;  // FNV-1a of the file's path
        for (const unsigned char c : st.path) h = (h ^ c) * 1099511628211ull;
        char name[48];
        std::snprintf(name, sizeof name, "tolga-lyrics-%016llx.lrc", (unsigned long long)h);
        const std::filesystem::path file = std::filesystem::temp_directory_path() / name;
        {
            std::ofstream out(file, std::ios::binary | std::ios::trunc);
            out << value;
            if (!out) return;
        }
        player.addSubtitle(utf8String(file), T("Lyrics"));
        return;
    }
}





// the HLS address to send to the TV instead of a page video's two streams (by the video stream's address)
std::map<std::string, std::string> g_castUrlFor;
std::map<std::string, std::string> g_pageAudioFor;


// The tracks as the AirPlay module gets them. A sound file without a picture of its own gets the
// cover found online as an extra picture "track" (a file of its own), for the TV to show.
std::vector<CastTrack> castTracksOf(const PlayerState& st) {
    std::vector<CastTrack> tracks;
    bool picture = false;
    for (const Track& t : st.tracks) {
        tracks.push_back({t.id, t.type, t.ffIndex, t.codec, t.lang, t.title, t.externalFile, t.selected});
        tracks.back().channels = t.channels;
        picture |= t.type == "video";
    }
    if (!picture && isSoundFile(st)) {
        std::lock_guard<std::mutex> lock(g_musicCoverMutex);
        if (g_musicCover.forPath == st.path && !g_musicCover.file.empty())
            tracks.push_back({0, "video", -1, g_musicCover.codec, "", "", g_musicCover.file, false});
    }
    return tracks;
}


void showSubtitleDialog(SDL_Window* window) {
    static const SDL_DialogFileFilter filters[] = {
        {T("Subtitles"), "srt;ass;ssa;vtt;sub;sup"},
        {T("All files"), "*"},
    };
    SDL_ShowOpenFileDialog(onFileDialog, reinterpret_cast<void*>(intptr_t(1)), window, filters, 2, nullptr, false);
}

namespace {
void onSaveSubtitle(void* user, const char* const* files, int) {
    std::unique_ptr<std::string> from(static_cast<std::string*>(user));
    if (!files || !files[0]) return;  // cancelled or error
    namespace fs = std::filesystem;
    fs::path to = utf8Path(files[0]);
    if (!to.has_extension()) to += utf8Path(*from).extension();
    std::error_code ec;
    fs::copy_file(utf8Path(*from), to, fs::copy_options::overwrite_existing, ec);
    const std::string note = ec ? TF("Couldn't save the subtitle: {}", {ec.message()})
                                : TF("Saved {}", {utf8String(to.filename())});
    SDL_Event e{};
    e.type = g_openEvent;
    e.user.code = 4;  // a note to show
    e.user.data1 = SDL_strdup(note.c_str());
    SDL_PushEvent(&e);
    macWakeMain();
}
}  // namespace

void showSaveSubtitleDialog(SDL_Window* window, const std::string& file, const std::string& suggested) {
    static const SDL_DialogFileFilter filters[] = {
        {T("Subtitles"), "srt;ass;ssa;vtt;sub"},
        {T("All files"), "*"},
    };
    SDL_ShowSaveFileDialog(onSaveSubtitle, new std::string(file), window, filters, 2,
                           suggested.empty() ? nullptr : suggested.c_str());
}

void showOpenDialog(SDL_Window* window, bool add, const char* folder) {
    static const SDL_DialogFileFilter filters[] = {
        {T("Videos, music and playlists"),
         "mkv;mp4;m4v;mov;avi;webm;wmv;flv;ts;m2ts;mts;mpg;mpeg;vob;ogv;3gp;"
         "mp3;flac;m4a;aac;wav;ogg;opus;wma;aiff;aif;ape;wv;mka;"
         "m3u;m3u8;pls;cue"},
        {T("All files"), "*"},
    };
    SDL_ShowOpenFileDialog(onFileDialog, reinterpret_cast<void*>(intptr_t(add ? 2 : 0)), window, filters, 2,
                           folder, true);
}

// Resize the window to the video's aspect ratio, fitting within 75% of the screen.
// How much bigger the controls are drawn than at 100 %: Windows and X11 report window sizes in
// pixels and leave scaling to the app (150 %, 200 % in the display settings). macOS and Wayland
// already work in points, so there it is 1.
float uiScale(SDL_Window* window) {
#ifdef __APPLE__
    (void)window;
    return 1.0f;
#else
    const float display = SDL_GetWindowDisplayScale(window), density = SDL_GetWindowPixelDensity(window);
    if (display <= 0 || density <= 0) return 1.0f;
    return std::clamp(display / density, 1.0f, 4.0f);
#endif
}

void fitWindowToVideo(SDL_Window* window, int vw, int vh) {
    if (vw <= 0 || vh <= 0) return;
    if (SDL_GetWindowFlags(window) & SDL_WINDOW_FULLSCREEN) return;
    SDL_Rect usable;
    if (!SDL_GetDisplayUsableBounds(SDL_GetDisplayForWindow(window), &usable)) return;

    // dwidth/dheight are in video pixels; on Retina one window point is several pixels,
    // so we just fit by aspect ratio within the usable area.
    // (Windows at 200 %: a video pixel is two screen pixels, as on a Retina Mac)
    const float ui = uiScale(window);
    const float maxW = usable.w * 0.75f, maxH = usable.h * 0.75f;
    const float scale = std::min({maxW / (vw * ui), maxH / (vh * ui), 1.0f}) * ui;
    const int w = std::max(int(480 * ui), int(vw * scale));
    const int h = std::max(int(270 * ui), int(w * float(vh) / vw));

    // Clear any aspect-ratio constraint left from the previous file first: with a stale
    // constraint active the OS clamps SetWindowSize back to the old shape (a film opened
    // after a square cover would stay square). Resize, then pin the new shape.
    SDL_SetWindowAspectRatio(window, 0.0f, 0.0f);
    SDL_SetWindowSize(window, w, h);
    SDL_SetWindowPosition(window, usable.x + (usable.w - w) / 2, usable.y + (usable.h - h) / 2);
    chrome::keepAspect(window, float(vw) / vh);
}





// The next-episode card: in a video's last 10 seconds, offer the next one. Sets the card on
// the overlay (or clears it) and asks for a redraw when it changes.
void updateNextEpisodeCard(MpvPlayer& player, Overlay& overlay, const CastStatus& castStatus,
                                  const std::string& castPath, const std::string& nextCancelledFor,
                                  int& nextShown, int& redrawFrames) {
        const PlayerState& pst = player.state();
        int secs = -1;
        std::string nextName;
        const bool hasNext = pst.playlistPos >= 0 &&
                             (pst.playlistPos + 1 < int(pst.playlist.size()) || (pst.loopPlaylist && pst.playlist.size() > 1));
        if (!pst.idle && hasNext && !pst.loopFile && overlay.nextEpisodes() && nextCancelledFor != pst.path &&
            !isSoundFile(pst)) {
            const bool tv = castStatus.active() && pst.path == castPath;
            const double pos = tv ? castStatus.position : pst.timePos;
            const double dur = tv ? castStatus.duration : pst.duration;
            const double left = dur - pos;
            if (dur > 90 && left > 0.3 && left <= 10.0) {
                secs = int(std::ceil(left));
                const size_t ni = pst.playlistPos + 1 < int(pst.playlist.size()) ? size_t(pst.playlistPos + 1) : 0;
                const PlaylistEntry& ne = pst.playlist[ni];
                const std::string given = givenTitle(ne.path);  // (a media server's file: its name there)
                nextName = !ne.title.empty() ? ne.title : !given.empty() ? given : ne.path.substr(ne.path.find_last_of("/\\") + 1);
                if (ne.title.empty() && given.empty()) {
                    const size_t dot = nextName.find_last_of('.');
                    if (dot != std::string::npos && dot > 0) nextName.erase(dot);
                }
            }
        }
        if (secs != nextShown) {
            nextShown = secs;
            overlay.setNextUp(nextName, secs);
            redrawFrames = std::max(redrawFrames, 1);
        }
}

// The glow (Settings > While Music Plays): lights in the cover's colors that breathe with the
// sound. Its loudness comes from a meter mpv runs on the sound; the cover is the file's own
// (from ffmpeg, on a thread) or the one found online.
void updateMusicGlow(MpvPlayer& player, Overlay& overlay, RenderThread& renderer,
                            const CastStatus& castStatus) {
            const PlayerState& pst = player.state();
            // The music screen goes by its own setting, not the video quality: Automatic shows
            // the sphere plugged in and the cover on battery; Sphere and Cover are what they say.
            const Overlay::MusicView mv = overlay.musicView();
            const bool wantGlow = mv == Overlay::MusicView::Glow ? true
                                : mv == Overlay::MusicView::Automatic ? !overlay.onBattery()
                                                                      : false;
            const bool glow = !pst.idle && wantGlow && !castStatus.active() && isSoundFile(pst);
            if (!pst.idle && isSoundFile(pst)) {  // (what the music screen shows, and why: on a change)
                static std::string said;
                const char* view = mv == Overlay::MusicView::Glow ? "sphere" : mv == Overlay::MusicView::Cover ? "cover" : "automatic";
                const std::string now = std::string(glow ? "sphere" : "cover") + " (setting: " + view + ", " +
                                        (overlay.onBattery() ? "on battery" : "plugged in") +
                                        (castStatus.active() ? ", casting" : "") + ")";
                if (now != said) {
                    said = now;
                    std::fprintf(stderr, "[music] %s\n", now.c_str());
                }
            }
            overlay.setGlow(glow);
            player.setLevelMeter(glow);
            if (glow) {
                // The loudness against the song's own: mastered music sits around -10..-16 dB
                // the whole time, so the level is how far above its recent average the sound is
                // now (a beat, a chorus), not the plain dB.
                const double db = player.loudnessDb();
                static double avg = -20.0;
                if (db > -90.0) avg += (db - avg) * 0.02;  // (about 1.5 s at 30 frames a second)
                overlay.setGlowLevel(db > -90.0 ? float(std::clamp((db - avg + 4.0) / 9.0, 0.0, 1.0)) : 0.0f);
            }
            static std::string glowCoverFor;
            static std::mutex glowMutex;
            static std::string glowPendingFor, glowPendingImage;
            static std::string glowWanted;  // the file whose cover is being read now (glowMutex)
            auto useCover = [&](const std::string& image) {
                std::vector<uint8_t> px;
                int w = 0, h = 0;
                if (!image.empty() &&
                    decodeImage(reinterpret_cast<const uint8_t*>(image.data()), image.size(), px, w, h)) {
                    renderer.setCover(w, h, px);
                    overlay.setGlowCover(true, float(w) / float(h), coverPalette(px, w, h));
                } else {
                    overlay.setGlowCover(false, 1.0f, {});
                }
            };
            if (glow && glowCoverFor != pst.path) {
                bool own = false;
                for (const Track& t : pst.tracks) own |= t.type == "video" && t.externalFile.empty();
                std::string online;
                {
                    std::lock_guard<std::mutex> lock(g_musicCoverMutex);
                    if (g_musicCover.forPath == pst.path) online = g_musicCover.file;
                }
                if (own) {
                    glowCoverFor = pst.path;
                    overlay.setGlowCover(false, 1.0f, {});
                    const std::string path = pst.path;
                    {
                        std::lock_guard<std::mutex> lock(glowMutex);
                        glowWanted = path;
                    }
                    std::thread([path] {
                        std::string png = embeddedCover(path);
                        std::lock_guard<std::mutex> lock(glowMutex);
                        // (a song skipped quickly: its cover, read after the next one's, must not
                        // take the place of the one now wanted)
                        if (path != glowWanted) return;
                        glowPendingFor = path;
                        glowPendingImage = std::move(png);
                        pushWake();
                    }).detach();
                } else if (!online.empty()) {
                    glowCoverFor = pst.path;
                    std::ifstream in(utf8Path(online), std::ios::binary);
                    useCover(std::string((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>()));
                } else {
                    overlay.setGlowCover(false, 1.0f, {});  // (none yet: the online one may still come)
                }
            }
            {
                std::string image;
                bool ready = false;
                {
                    std::lock_guard<std::mutex> lock(glowMutex);
                    if (!glowPendingFor.empty()) {
                        ready = glowPendingFor == pst.path;
                        image.swap(glowPendingImage);
                        glowPendingFor.clear();
                    }
                }
                if (ready) useCover(image);
            }
}
}  // namespace appint
