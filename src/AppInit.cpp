// App::init: the window, OpenGL, mpv, the overlay, the phone link and the rest, as Tolga starts.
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
using namespace appint;

std::optional<int> App::init(int argc, char** argv) {
    g_traceStart = SDL_GetTicksNS();
    if (const char* t = std::getenv("TOLGA_TRACE"); t && *t && *t != '0') {
        g_trace = std::fopen(utf8String(std::filesystem::temp_directory_path() / "tolga-trace.log").c_str(), "w");
        trace("main, %d argument(s)%s%s", argc - 1, argc > 1 ? ": " : "", argc > 1 ? argv[1] : "");
    }
#ifndef _WIN32
    // A TV closing its connection mid-write must not kill the app.
    std::signal(SIGPIPE, SIG_IGN);
#endif
    // name + id for the desktop: on Linux the id is the Wayland app id / X11 window class,
    // which ties the window to app.tolga.player.desktop (icon, name in the dock)
    i18n::init();  // the language of the user interface, from the system
    trace("SDL_Init done");
    g_wakeEvent = SDL_RegisterEvents(4);
    g_openEvent = g_wakeEvent + 1;
    g_aboutEvent = g_wakeEvent + 2;
    g_mediaEvent = g_wakeEvent + 3;
    g_waker.start();
#ifndef __APPLE__
    // One Tolga Player at a time (a Mac's system does this itself): a video opened from the file
    // manager while one runs goes to that one, which comes to the front
    {
        std::vector<std::string> files;
        for (int i = 1; i < argc; ++i) {
            std::string a = argv[i];
            if (a.empty() || a[0] == '-') continue;
            if (a.find("://") == std::string::npos) {
                std::error_code ec;
                const std::filesystem::path abs = std::filesystem::absolute(utf8Path(a), ec);
                if (!ec) a = utf8String(abs);
            }
            files.push_back(a);
        }
        if (single::forwardToRunning(files)) {
            trace("handed %zu file(s) to the Tolga Player that runs", files.size());
            SDL_Quit();
            return 0;
        }
        single::listen([](const std::vector<std::string>& got) {
            for (size_t i = 0; i < got.size(); ++i) {
                SDL_Event e{};
                e.type = g_openEvent;
                e.user.code = i == 0 ? 0 : 2;  // the first plays, the others join the playlist
                e.user.data1 = SDL_strdup(got[i].c_str());
                SDL_PushEvent(&e);
            }
            SDL_Event front{};
            front.type = g_openEvent;
            front.user.code = 3;  // then the window to the front
            SDL_PushEvent(&front);
        });
    }
#endif

    // OpenGL: the newest of these that the graphics driver gives us. macOS only gives a modern GL
    // with a 3.2+ core, forward-compatible profile; older PCs (e.g. Intel graphics before 2011)
    // only have OpenGL 2.1, which mpv and the controls can use too.
    struct GlVersion { int major, minor, profile, flags; const char* glsl; };
#ifdef __APPLE__
    const GlVersion glVersions[] = {
        {3, 2, SDL_GL_CONTEXT_PROFILE_CORE, SDL_GL_CONTEXT_FORWARD_COMPATIBLE_FLAG, "#version 150"}};
#else
    const GlVersion glVersions[] = {{3, 2, SDL_GL_CONTEXT_PROFILE_CORE, 0, "#version 150"},
                                    {3, 0, 0, 0, "#version 130"},
                                    {2, 1, 0, 0, "#version 120"}};
#endif
    const char* glslVersion = nullptr;
    std::string glError;
    // Linux draws its own frame; a transparent window lets it round the corners. The idle screen
    // is solid; TOLGA_SEE_THROUGH=1: a little see-through (macOS does it through Metal). If
    // no GL config with alpha is there, the same again without (square corners, opaque).
#ifdef _WIN32
    const bool wantTransparent = std::getenv("TOLGA_SEE_THROUGH") && *std::getenv("TOLGA_SEE_THROUGH") == '1';   // (solid by default)
#else
    const bool wantTransparent = chrome::customFrame();
#endif
    for (int pass = 0; pass < 2 && !gl; ++pass) {
    const bool transparent = wantTransparent && pass == 0;
    if (pass == 1 && !wantTransparent) break;
    for (const GlVersion& v : glVersions) {
        SDL_GL_ResetAttributes();
        SDL_GL_SetAttribute(SDL_GL_CONTEXT_MAJOR_VERSION, v.major);
        SDL_GL_SetAttribute(SDL_GL_CONTEXT_MINOR_VERSION, v.minor);
        SDL_GL_SetAttribute(SDL_GL_CONTEXT_PROFILE_MASK, v.profile);
        SDL_GL_SetAttribute(SDL_GL_CONTEXT_FLAGS, v.flags);
        SDL_GL_SetAttribute(SDL_GL_DOUBLEBUFFER, 1);
        if (transparent) SDL_GL_SetAttribute(SDL_GL_ALPHA_SIZE, 8);
        // a new window each time: on EGL the window's config is tied to the context type
        window = SDL_CreateWindow("Tolga Player", 960, 540,
            SDL_WINDOW_OPENGL | SDL_WINDOW_RESIZABLE | SDL_WINDOW_HIGH_PIXEL_DENSITY | SDL_WINDOW_HIDDEN |
                chrome::windowFlags(transparent));
        if (!window) {
            std::fprintf(stderr, "SDL_CreateWindow failed: %s\n", SDL_GetError());
            return 1;
        }
        gl = SDL_GL_CreateContext(window);
        if (gl) {
            glslVersion = v.glsl;
            if (const float ui = uiScale(window); ui > 1.01f)  // the first size in points, as on macOS
                SDL_SetWindowSize(window, int(960 * ui), int(540 * ui));
            break;
        }
        glError += "\n  OpenGL " + std::to_string(v.major) + "." + std::to_string(v.minor) + ": " + SDL_GetError();
        SDL_DestroyWindow(window);
        window = nullptr;
    }
    }
#ifndef __APPLE__
    // the window's own icon (Windows / Linux taskbars): the one built in, not whatever the system
    // kept from an older version
    if (window) {
        static const uint8_t kIcon[] = {
#include "AppIcon.inc"
        };
        std::vector<uint8_t> px;
        int iw = 0, ih = 0;
        if (decodeImage(kIcon, sizeof kIcon, px, iw, ih)) {
            if (SDL_Surface* icon = SDL_CreateSurfaceFrom(iw, ih, SDL_PIXELFORMAT_RGBA32, px.data(), iw * 4)) {
                SDL_SetWindowIcon(window, icon);
                SDL_DestroySurface(icon);
            }
        }
    }
#endif
    if (!gl) {
        std::fprintf(stderr, "Could not create an OpenGL context (Tolga Player needs OpenGL 2.1 or newer):%s\n",
                     glError.c_str());
        SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_ERROR, "Tolga Player",
            oldGraphicsMessage().c_str(),
            nullptr);
        return 1;
    }
    SDL_GL_MakeCurrent(window, gl);
    // What the driver really gave: on Windows SDL hands back an old-style context, without an
    // error, when the driver can't make the 3.x one asked for (Intel graphics before 2011 have
    // OpenGL 2.1 there). The shaders of the controls must then be GLSL 1.20.
    {
        const char* version = reinterpret_cast<const char*>(glGetString(GL_VERSION));
        const char* renderer = reinterpret_cast<const char*>(glGetString(GL_RENDERER));
        trace("OpenGL %s, %s", version ? version : "?", renderer ? renderer : "?");
        int major = 0, minor = 0;
        if (version) std::sscanf(version, "%d.%d", &major, &minor);
        const int got = major * 10 + minor;
        if (got > 0 && got < 21) {
            std::fprintf(stderr, "OpenGL %s is too old (Tolga Player needs 2.1 or newer)\n", version);
            SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_ERROR, "Tolga Player",
                oldGraphicsMessage().c_str(),
                window);
            return 1;
        }
        if (got > 0 && got < 30) glslVersion = "#version 120";
        else if (got > 0 && got < 32 && std::strcmp(glslVersion, "#version 150") == 0) glslVersion = "#version 130";
    }
    chrome::setup(window, Overlay::kChromeH, 3 * Overlay::kChromeButtonW + 4);  // + the gap at the right edge
    trace("window + OpenGL context ready (%s)", glslVersion);
    {   // (in UI units: pixels on Windows / X11 at 150 %, 200 % are that much more)
        const float ui = uiScale(window);
        SDL_SetWindowMinimumSize(window, int(Overlay::kWindowMinW * ui), int(270 * ui));
    }
    macSetupWindow(window);  // transparent title bar over the video (macOS only)
    static App* fsApp = nullptr;  // (macOS' full screen animation: see fullscreenTransition)
    fsApp = this;
    macOnFullscreenTransition(window, [](bool starting) {
        if (fsApp) fsApp->fullscreenTransition(starting);
    });
    macHookAboutMenu([] {
        SDL_Event ev{};
        ev.type = g_aboutEvent;
        SDL_PushEvent(&ev);
    });
    macMediaStart([](int command, double value) {
        SDL_Event ev{};
        ev.type = g_mediaEvent;
        ev.user.code = command;
        ev.user.data1 = reinterpret_cast<void*>(intptr_t(std::llround(value * 1000.0)));
        if (g_mediaHandler) g_mediaHandler(command, value);  // (on the main thread: right away)
        else SDL_PushEvent(&ev);
        g_waker.wake();  // the controls drawn again (once the loop runs)
    });

    SDL_ShowWindow(window);
    macBringToFront(window);
    trace("SDL_ShowWindow");

    if (!player.init(pushWake)) {
        // say so instead of vanishing (a windowed app on Windows has no terminal for stderr)
        trace("mpv failed: %s", player.initError().c_str());
        const std::string msg = oldGraphicsMessage() +
                                "\n\n" + player.initError();
        SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_ERROR, "Tolga Player", msg.c_str(), window);
        return 1;
    }
    if (std::strcmp(glslVersion, "#version 120") == 0) {
        player.useLightRendering();
        // Graphics this old decode in hardware, but mpv must copy every picture back for
        // OpenGL 2.1, and that copy is the slow part: films stuttered with it (tested twice on
        // an Intel HD of 2010 with Windows 10) and played smoothly decoded by the processor. The
        // switch in the Video panel still turns it on. (Linux on the same laptop plays well with
        // VA-API, so only Windows.)
#ifdef _WIN32
        player.setHardwareDecoding(false);
#endif
        trace("OpenGL 2.1: mpv's fast profile");
    }
    trace("mpv ready");

    if (!overlay.init(window, gl, glslVersion)) {
        trace("controls failed (%s)", glslVersion);
        SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_ERROR, "Tolga Player",
            oldGraphicsMessage().c_str(),
            window);
        return 1;
    }
    trace("overlay ready");
    // the sound's device and passthrough, as chosen last time
    player.setPassthrough(overlay.passthrough());
    player.setAudioDevice(overlay.audioDevice());
    // The device the sound goes to: the one picked in Settings while it is there. When it goes
    // away (AirPods back in their case, headphones unplugged) mpv stayed on it, silent, until
    // the next file: the system's device takes over, and the picked one again when it is back.
    audioApplied = overlay.audioDevice();
    applySubStyle();

    // The window is drawn on its own thread from here on (the OpenGL context goes there):
    // this one handles the user and the system and builds the controls.
    macMetalAttach(window, gl);            // (macOS: shown through Metal)
    {
        std::string why;
        if (!renderer.start(window, gl, player, glslVersion, 1, trace, why)) {
            trace("render thread failed: %s", why.c_str());
            const std::string msg = oldGraphicsMessage() + "\n\n" + why;
            SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_ERROR, "Tolga Player", msg.c_str(), window);
            return 1;
        }
    }
    overlay.setThumbnailSink([this](int w, int h, const std::vector<uint8_t>& rgba) { renderer.setThumbnail(w, h, rgba); });
    overlay.setSphereSink([this](int w, int h, const std::vector<uint8_t>& rgba) { renderer.setSphere(w, h, rgba); });
    // the music view's sphere: on the GPU where OpenGL can (TOLGA_SPHERE_CPU=1: on the CPU, to compare)
    overlay.setSphereFrameTime(float(sphereFrameMs()) / 1000.0f);
    // the control bar's glass (TOLGA_GLASS_OFF=1: its plain background, to compare)
    if (renderer.glassOnGpu() && !std::getenv("TOLGA_GLASS_OFF")) overlay.setGlass(RenderThread::glassCallback);
    if (renderer.sphereOnGpu() && !std::getenv("TOLGA_SPHERE_CPU")) {
        overlay.setSphereGpu(RenderThread::sphereCallback, [this](const SphereParams& p) { renderer.setSphereParams(p); });
        std::fprintf(stderr, "[sphere] on the GPU (%s)\n", glslVersion);
    } else {
        std::fprintf(stderr, "[sphere] on the CPU: %s\n",
                     renderer.sphereOnGpu() ? "TOLGA_SPHERE_CPU is set" : renderer.sphereGpuError().c_str());
    }

    keys::load(configDir.empty() ? std::string() : configDir + "keys.txt");  // the keyboard shortcuts as set

    // AirPlay comes from the AirPlay module of the official app (see include/tolga/AirPlayApi.h).
    // Receivers are discovered in the background from the start, so the list is already
    // filled when the user opens the menu. Without the module the menu points to the app.
    airplay = createAirPlay(configDir, pushWake);
    hasAirPlay = airplay != nullptr;
    if (!airplay) airplay = std::make_unique<NoAirPlay>();
    airplay->start();
    trace("AirPlay module %s, started", hasAirPlay ? "loaded" : "absent");
    // (worked out on a thread: for a file on a media server it asks the server, which takes a while)
    // (running: checks still asking the AirPlay module, which must outlive them: see the end)

    if (!configDir.empty()) loadGivenTitles(configDir + "given-titles.txt");
    // Putting a video's settings back once it is loaded (its tracks known). Its settings are
    // noted again only after that (else the defaults of the first moments would overwrite them).
    // the video whose settings were put back: only its settings are noted (mpv reports a new
    // file's tracks before it says the file is loaded; noted then, the defaults of that moment
    // overwrote what was remembered for it)
    // subtitles found on their own (Subtitles panel > Download Automatically): once per video
    // A file opened while casting goes to the TV once mpv has listed its tracks: at "file
    // loaded" the list can still be empty, and with no video track in it the module took the
    // file for sound only ("Apple TV can't play this file type").
    // "Make Tolga Player your default video player" on the idle screen, until it is
    defaultapp::refresh();  // Linux: a default entry left pointing at a deleted AppImage
    trace("OpenSubtitles ready");

    {   // About window: versions, license and third-party notices (from the app bundle)
        Overlay::AboutInfo about;
        about.version = TOLGA_VERSION;
        // "mpv v0.42.0-dirty" / "n9.0.2" -> "mpv 0.42.0" / "9.0.2"
        auto plain = [](std::string v) {
            const size_t d = v.find_first_of("0123456789");
            if (d == std::string::npos) return v;
            v = v.substr(d);
            const size_t end = v.find_first_not_of("0123456789.");
            return end == std::string::npos ? v : v.substr(0, end);
        };
        const std::string mpvVer = plain(player.propertyString("mpv-version"));
        about.mpvVersion = mpvVer.empty() ? std::string() : "mpv " + mpvVer;
        about.ffmpegVersion = plain(player.propertyString("ffmpeg-version"));
        std::string base;
        if (const char* b = SDL_GetBasePath()) base = b;  // .../Tolga Player.app/Contents/Resources/
#if defined(__linux__)
        base += "../share/tolga-player/";  // AppImage / install layout: usr/bin + usr/share/tolga-player
#endif
        about.licenseText = readTextFile(base + "Licenses/Tolga/LICENSE");
        if (about.licenseText.empty()) about.licenseText = readTextFile(std::string(TOLGA_SOURCE_DIR) + "/LICENSE");
        about.creditsText = readTextFile(base + "THIRD_PARTY_NOTICES.txt");
        overlay.setAbout(std::move(about));
    }
    trace("About info ready");
    if (!configDir.empty()) thumbnails.setCacheDir(configDir + "thumbs");
    overlay.setThumbnails(&thumbnails);

    // Track bookkeeping while casting: which tracks the cast was started with (a new
    // subtitle file means packaging again), and what was last sent to / heard from the TV.

    // Starts casting what is loaded locally, from the current position.
    // startAt < 0: from where the local player is
    // Adds the text version of the picture subtitle `fromTrack` and shows it.
    // Where the text version of each picture subtitle of the open file is kept (by mpv track
    // ID), worked out once per file and track list. A picture subtitle whose text version is
    // loaded already isn't offered for converting again.
    // the loaded text version of picture subtitle `fromTrack` (-1: not loaded)
    // Back to this computer, continuing where the TV was.

    // ---- the phone remote (Settings > General > Phone Remote): a page on the phone that sends
    // what is tapped here, where it is done as if it was clicked (see the drawn frame below)
    applyRemote();
    // Opening another video starts it right away in mpv. While casting it must stay paused
    // here until it has been sent to the TV (or turned out not to be sendable).

    // A video opened on its own: the ones after it in its folder join the playlist once it
    // has loaded (Settings > Next Episode). Not for a playlist being opened.
    // the next-episode card was closed for this video: it stays on its last picture at the end

    // tolga a.mp4 b.mp4 ...: the first plays, the others go into the playlist
    // the last playlist: offered on the idle screen (not when a file was opened with Tolga)
    lastPlaylist = configDir.empty() ? LastPlaylist{} : loadLastPlaylist(configDir);
    if (argc > 1) player.load(argv[1]);
    folderNext = argc == 2;
    for (int i = 2; i < argc; ++i) player.append(argv[i]);



    // moving the window by dragging anywhere on the video (like IINA)

    // Picture in picture (the control bar, Cmd/Ctrl+Shift+P): a small window over the others in
    // the screen's bottom right corner; leaving it puts the window back where it was.

    // Draws one frame: video first, controls on top. Also called while the window is being
    // resized, when macOS holds the main loop and only an event watch gets to run.
    // Control Center's picture: the seek bar's preview nearest to `at` (sent when it changes)

    // the media keys, Control Center, headphones (macOS): handled right where they come (on the
    // main thread, but while it waits for events: an event pushed from there was handled only
    // after Control Center closed, as the main thread wasn't woken while it was open)
    g_mediaHandler = [&](int code, double value) {
        // the keyboard's media keys, Control Center, headphones (macOS)
        const PlayerState& pst = player.state();
        const bool tv = castStatus.active();
        trace("media command %d (%.1f)", code, value);
        if (!pst.idle) switch (code) {
        case MediaTogglePause:
            if (tv) airplay->setPaused(castStatus.phase != CastStatus::Phase::Paused);
            else    player.togglePause();
            break;
        case MediaPlay:
            if (tv) airplay->setPaused(false);
            else    player.setPause(false);
            break;
        case MediaPause:
            if (tv) airplay->setPaused(true);
            else    player.setPause(true);
            break;
        // the next / previous video of the playlist; without one, 10 seconds on / back
        case MediaNext:
            if (pst.playlistPos >= 0 && pst.playlistPos + 1 < int(pst.playlist.size())) {
                player.playIndex(pst.playlistPos + 1);
                holdWhileCasting();
            } else if (tv) {
                airplay->seek(castStatus.position + 10);
            } else {
                player.seekRelative(10);
            }
            break;
        case MediaPrevious:
            if (pst.playlistPos > 0) {
                player.playIndex(pst.playlistPos - 1);
                holdWhileCasting();
            } else if (tv) {
                airplay->seek(castStatus.position - 10);
            } else {
                player.seekRelative(-10);
            }
            break;
        case MediaSeekTo:
            if (tv) airplay->seek(value);
            else    player.seekAbsolute(value, true);
            break;
        case MediaSkipBy:
            if (tv) airplay->seek(castStatus.position + value);
            else    player.seekRelative(value);
            break;
        default:
            break;
        }
        // Control Center told the new state right away: while it is open the loop doesn't run
        // (and with it the usual update), and it kept showing the pause button after pausing
        if (!pst.idle) {
            bool playing = tv ? castStatus.phase == CastStatus::Phase::Playing : !pst.paused;
            double pos = tv ? castStatus.position : pst.timePos;
            if (code == MediaTogglePause) playing = !playing;
            else if (code == MediaPlay) playing = true;
            else if (code == MediaPause) playing = false;
            else if (code == MediaSeekTo) pos = value;
            else if (code == MediaSkipBy) pos += value;
            const bool nextVideo = (code == MediaNext && pst.playlistPos >= 0 && pst.playlistPos + 1 < int(pst.playlist.size())) ||
                                   (code == MediaPrevious && pst.playlistPos > 0);
            if (code == MediaNext && !nextVideo) pos += 10;
            if (code == MediaPrevious && !nextVideo) pos -= 10;
            if (!nextVideo) {  // (another video: told once it is loaded)
                macMediaUpdate(true, pst.title.empty() ? pst.path : pst.title, pst.duration, std::max(0.0, pos), playing);
                artworkAt(std::max(0.0, pos));  // (its picture too, at the new time)
                // the window's controls drawn now, at the new time (the loop may not get its turn
                // while Control Center is open; mpv's own time follows once the seek is done)
                // the play / pause button too, as it will be (mpv's own state follows)
                if (code == MediaTogglePause || code == MediaPlay || code == MediaPause) {
                    if (!tv) player.notePaused(!playing);
                    else if (castStatus.phase == CastStatus::Phase::Playing || castStatus.phase == CastStatus::Phase::Paused)
                        castStatus.phase = playing ? CastStatus::Phase::Playing : CastStatus::Phase::Paused;
                }
                if (!tv && code != MediaTogglePause && code != MediaPlay && code != MediaPause)
                    player.noteTimePos(pst.duration > 0 ? std::min(std::max(0.0, pos), pst.duration) : std::max(0.0, pos));
            }
        }
        overlay.poke();
        redrawFrames = std::max(redrawFrames, 2);
        drawFrame();
    };

    liveDraw = [this] { drawFrame(); };
    SDL_AddEventWatch(liveResizeWatch, &liveDraw);
    trace("main loop starts");
    lastIter = SDL_GetTicksNS();

    // The picture now (with its subtitles) as a JPEG in Pictures/Tolga Player:
    // "<name> 00.12.34.jpg". Not while casting (the picture here is not the TV's).
    // ---- Open URL: a video's address goes straight to mpv; a page (YouTube...) to yt-dlp first

    // ---- a shared folder (SMB): the system connects to it (and asks for the name and password),
    // then the open dialog shows it. (mpv can't read smb:// itself without a GPL library.)


    return std::nullopt;
}
