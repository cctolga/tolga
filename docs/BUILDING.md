# Building Tolga Player

libmpv (playback) + SDL3 (window, GL context, file dialog) + Dear ImGui (controls). For what the
app does, see the [README](../README.md); for the iPhone and iPad app, [ios/README.md](../ios/README.md).

## Build on macOS

```sh
brew install mpv pkg-config cmake sdl3     # sdl3 is optional; CMake fetches it if missing
cmake -S . -B build
cmake --build build -j
./build/tolga ~/Movies/some-video.mkv
```

## Build on Linux

```sh
# Debian/Ubuntu (other distributions: the same packages under their names)
sudo apt install build-essential cmake ninja-build pkg-config libmpv-dev libcurl4-openssl-dev \
     libx11-dev libxext-dev libxrandr-dev libxcursor-dev libxi-dev libxss-dev libxkbcommon-dev \
     libwayland-dev wayland-protocols libdecor-0-dev libegl-dev libasound2-dev libpulse-dev
cmake -S . -B build
cmake --build build -j
./build/tolga ~/Videos/some-video.mkv
```

The distribution's mpv is a GPL build: fine for your own use, but a build you give to others
uses the LGPL libraries below (`scripts/make-appimage.sh`).

## Build for Windows

Windows builds are cross-compiled on Linux (or WSL) with MinGW-w64; see
[Windows installer](#windows-installer) below. The result runs on 64-bit Windows 10 and 11.

## The casting module

Casting (AirPlay and Google Cast) is a separate, closed-source module; the player only talks to
it through `include/tolga/AirPlayApi.h`. On macOS, Windows x86_64 and Linux x86_64, CMake
downloads the prebuilt module (`libtolga_airplay.dylib`, Apple Silicon + Intel;
`tolga_airplay.dll`; `libtolga_airplay.so`) from this repository's releases and checks it
against the SHA-256 in `cmake/AirPlayPrebuilt.cmake`. Casting then works for 14 days and
afterwards needs a Tolga license (https://cctolga.github.io/tolga/).

- `-DTOLGA_AIRPLAY_PREBUILT=OFF` builds without casting (also on other systems, e.g. Linux on
  ARM); the cast menu then points to the official app.
- The download happens once per build folder; offline, the build continues without casting.

## OpenSubtitles key

Official builds have Tolga's own OpenSubtitles API key built in. The key is never in the
source: it comes from an `opensubtitles.key` file next to `CMakeLists.txt` (in `.gitignore`) or
`cmake -DTOLGA_OPENSUBTITLES_KEY=...`. Builds without it ask for the user's own free key.

Building needs libcurl (included with macOS; on Linux `libcurl4-openssl-dev`, or the static
one from `scripts/build-deps.sh`, which on Windows uses the system's TLS, Schannel).

## Release build (Tolga Player.app + .dmg)

The development build above uses Homebrew's mpv and ffmpeg. Those are GPL builds, so they
must not be shipped together with the closed-source casting module. A release uses LGPL builds
made from source:

```sh
brew install meson ninja nasm pkg-config cmake
scripts/build-deps.sh      # once: FFmpeg (LGPL), libmpv (-Dgpl=false), libplacebo, libass, ... (~20-30 min)
scripts/make-app.sh        # dist/Tolga Player.app and dist/Tolga-Player-Mac.dmg
```

`build-deps.sh` puts everything in `deps/darwin-<arch>/` and stops with an error if FFmpeg or
libmpv came out as GPL. `make-app.sh` copies only those libraries (plus `ffmpeg`/`ffprobe`
for seek previews and casting) into the bundle, rewrites their load paths, fails if anything
from Homebrew would be loaded, adds the license texts (`Contents/Resources/Licenses`,
`THIRD_PARTY_NOTICES.txt`) and builds the disk image. OpenSSL and SDL are linked statically.

Without a Developer ID the app is signed ad hoc, which is enough on your own Mac. To give it
to others it has to be signed and notarized (Apple Developer Program):

```sh
xcrun notarytool store-credentials tolga-notary --apple-id you@example.com --team-id TEAMID
TOLGA_SIGN_ID="Developer ID Application: Your Name (TEAMID)" \
TOLGA_NOTARY_PROFILE=tolga-notary scripts/make-app.sh
```

Each release also carries a signed list of checksums (`SHA512SUMS`), which the app's updater
checks downloads against: see [release-signing.md](release-signing.md).

### Linux AppImage

```sh
# Ubuntu 22.04 or newer, plus the packages listed at the top of scripts/build-deps.sh
scripts/build-deps.sh      # once: the same LGPL libraries, plus a static curl (HTTPS only)
scripts/make-appimage.sh   # dist/Tolga-Player-Linux.AppImage
```

The AppImage carries its libraries in `usr/lib`; only what must match the user's system
(C/C++ runtime, graphics drivers, X11/Wayland, ALSA/PulseAudio, fontconfig) comes from
the distribution. It runs on distributions with the same or a newer glibc than the build
machine, so release builds are made on Ubuntu 22.04 by `.github/workflows/linux.yml`:
a tag `v*` attaches `Tolga-Player-Linux.AppImage` to that release. Release files keep the
same name in every version (`Tolga-Player-Mac.dmg`, `Tolga-Player-Mac-AppleSilicon.dmg`,
`Tolga-Player-Mac-Intel.dmg`, `Tolga-Player-Win.exe`, `Tolga-Player-Linux.AppImage`), so the
website's `releases/latest/download/...` links always point to the newest one.

### Windows installer

Cross-compiled on Linux with MinGW-w64 (no Windows machine needed for the build):

```sh
sudo apt install g++-mingw-w64-x86-64-posix mingw-w64-tools nsis zip meson ninja-build nasm cmake
TOLGA_TARGET=windows scripts/build-deps.sh   # once: the LGPL libraries as Windows DLLs
scripts/make-windows.sh                      # dist/Tolga-Player-Win.exe (installer) and .zip
```

The installer (NSIS) installs for the current user only, into
`%LOCALAPPDATA%\Programs\Tolga Player`, without administrator rights, and adds Tolga Player to
the Start menu and to "Open with" for video files. `.github/workflows/windows.yml` builds it
on every tag `v*` and attaches `Tolga-Player-Win.exe` and `Tolga-Player-Win.zip` to that release.
`scripts/make-msix.ps1` packages the Microsoft Store build.

Other knobs: `TOLGA_BUY_URL` (shop page behind "Buy Tolga"), `TOLGA_SOURCE_URL` (where the
source is, for the notices), `TOLGA_BUNDLE_ID` (default `app.tolga.player`), `MACOSX_DEPLOYMENT_TARGET`
(default 12.0; set it before `build-deps.sh` too), `TOLGA_BUILD_NUMBER`.

## Troubleshooting

- `TOLGA_MPV_LOG=v ./build/tolga file.mkv` prints verbose mpv logs.
- `TOLGA_TRACE=1` writes every step that took 40 ms or more to the trace (`src/SlowTrace.h`).

## Layout

- `src/main.cpp`, `src/App*.cpp`  the app: start-up, the frame loop, casting, updates
- `src/MpvPlayer.*`  wrapper around libmpv and its OpenGL render API
- `src/RenderThread.*`, `src/GlassGl.*`  drawing on its own thread; the control bar's glass
- `src/Overlay*.*`  ImGui controls: control bar, home screen, side panel, playlist, dialogs, settings
- `src/MacWindow.*`, `src/WindowChrome.*`  the window's look on macOS and on the other systems
- `src/OpenSubtitles.*`, `src/SubtitleOcr*.*`  subtitle search and download; picture subtitles into text
- `src/Dlna.*`  DLNA/UPnP discovery (SSDP) and ContentDirectory browsing
- `src/RemoteServer.*`, `src/RemoteState.*`, `src/LinkHost.*`, `src/LinkClient.*`, `src/PlayStyle.*`,
  `src/PosterMaker.*`  the phone remote and the link with the iPhone app ([ecosystem.md](ecosystem.md))
- `src/RecentFiles.*`, `src/ResumePositions.*`, `src/VideoSettings.*`  what is remembered for each file
- `src/CleanTitle.*`, `src/GivenTitles.*`  readable titles from file names and media servers
- `src/Thumbnailer.*`, `src/DurationCache.*`, `src/Ffmpeg.*`, `src/ImageCodec.*`  seek previews and file lengths
- `src/MusicSphere.*`, `src/SphereGl.*`  the view while music plays
- `src/Keymap.*`  keyboard shortcuts and their settings file
- `src/I18n.*`, `resources/lang/`  translations (the English text is the key)
- `src/SingleInstance.*`  files opened from outside go to the running window (Windows, Linux)
- `src/DefaultApp*.*`  making Tolga the default video player
- `src/Updater.*`, `src/ReleaseCheck.*`  update check, download, signature check and install
- `src/Subprocess.h`, `src/Paths.h`  running ffmpeg/ffprobe and UTF-8 paths on every system
- `include/tolga/AirPlayApi.h`  interface to the casting module
- `cmake/AirPlayPrebuilt.cmake`  version, URL and SHA-256 of the prebuilt casting module
- `src/AirPlayNone.cpp`  stand-in when the build has no casting module
- `ios/`  the iPhone and iPad app ([ios/README.md](../ios/README.md))
- `site/`  the website (cctolga.github.io/tolga)
- `resources/windows/`  icon, manifest, version info and installer (NSIS) for Windows
- `scripts/`  release builds: `build-deps.sh`, `make-app.sh`, `make-windows.sh`, `make-appimage.sh`,
  `make-msix.ps1`, `sign-release.sh`; `build-ios-deps.sh` for the iPhone app
- `tests/`  unit tests; `tests/fake/fake_opensubtitles.py`  fake OpenSubtitles API for testing
