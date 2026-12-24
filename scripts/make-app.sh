#!/usr/bin/env bash
# Builds "Tolga Player.app" and a .dmg for macOS, with the LGPL libraries from scripts/build-deps.sh inside.
#
#   scripts/build-deps.sh                 # once (takes a while)
#   scripts/make-app.sh                   # -> dist/Tolga Player.app, dist/Tolga-Player-Mac.dmg
#                                         #    (and, built for both: -AppleSilicon.dmg, -Intel.dmg)
#
# Universal app (Apple Silicon + Intel): on an Apple Silicon Mac also build the Intel libraries
# once with  TOLGA_ARCH=x86_64 scripts/build-deps.sh . When deps/darwin-x86_64 exists, the app
# is built for both and the two are joined into one (lipo). TOLGA_ARCHS="arm64" forces one.
#
# AirPlay comes from the closed-source module: built from ../tolga-airplay (or
# TOLGA_AIRPLAY_DIR) if that folder exists, otherwise the prebuilt library that CMake
# downloads (cmake/AirPlayPrebuilt.cmake). Without either the app has no AirPlay.
#
# Signing / notarization (optional, needs an Apple Developer account):
#   TOLGA_SIGN_ID="Developer ID Application: Your Name (TEAMID)" \
#   TOLGA_NOTARY_PROFILE=tolga-notary scripts/make-app.sh
# Create the notary profile once with:
#   xcrun notarytool store-credentials tolga-notary --apple-id you@example.com --team-id TEAMID
# Without TOLGA_SIGN_ID the app is signed ad hoc: it runs on this Mac, but other Macs
# will refuse it (Gatekeeper) until it is signed with a Developer ID and notarized.
set -eo pipefail   # (no -u: macOS bash 3.2 treats empty arrays as unset)

[ "$(uname -s)" = Darwin ] || { echo "make-app.sh runs on macOS"; exit 1; }

ROOT="$(cd "$(dirname "$0")/.." && pwd)"
HOST_ARCH="$(uname -m)"
if [ -n "${TOLGA_ARCHS:-}" ]; then
    read -r -a ARCHS <<< "$TOLGA_ARCHS"
else
    ARCHS=("$HOST_ARCH")
    for a in arm64 x86_64; do
        [ "$a" != "$HOST_ARCH" ] && [ -f "$ROOT/deps/darwin-$a/prefix/lib/libmpv.dylib" ] && ARCHS+=("$a")
    done
fi
DIST="$ROOT/dist"
APP="$DIST/Tolga Player.app"
BUNDLE_ID="${TOLGA_BUNDLE_ID:-app.tolga.player}"
SIGN_ID="${TOLGA_SIGN_ID:-}"
NOTARY="${TOLGA_NOTARY_PROFILE:-}"
MIN_MACOS="${MACOSX_DEPLOYMENT_TARGET:-12.0}"
VERSION="$(sed -nE 's/^project\(Tolga VERSION ([0-9.]+).*/\1/p' "$ROOT/CMakeLists.txt")"
BUILD_NO="${TOLGA_BUILD_NUMBER:-$(date +%Y%m%d%H%M)}"
AIRPLAY_DIR="${TOLGA_AIRPLAY_DIR:-$ROOT/../tolga-airplay}"
if [ -f "$AIRPLAY_DIR/CMakeLists.txt" ]; then
    AIRPLAY_DIR="$(cd "$AIRPLAY_DIR" && pwd)"
else
    AIRPLAY_DIR=""
fi

log() { printf '\n\033[1m==> %s\033[0m\n' "$*"; }
die() { printf '\033[31merror:\033[0m %s\n' "$*"; exit 1; }

# ---------------------------------------------------------------- build one architecture
# build_arch <arch> <app path>: compiles Tolga for <arch> and assembles a complete bundle there.
# Sets DEPS, PREFIX, BUILD, PREBUILT_LIB and HAS_AIRPLAY for that architecture.
build_arch() {
ARCH="$1"
APP="$2"
DEPS="${TOLGA_DEPS:-$ROOT/deps/darwin-$ARCH}"
[ ${#ARCHS[@]} -gt 1 ] && DEPS="$ROOT/deps/darwin-$ARCH"
PREFIX="$DEPS/prefix"
BUILD="$ROOT/build-release"
[ "$ARCH" = "$HOST_ARCH" ] || BUILD="$ROOT/build-release-$ARCH"

[ -f "$PREFIX/lib/libmpv.dylib" ] || die "LGPL libraries not found in $PREFIX - run scripts/build-deps.sh first"
[ -x "$PREFIX/bin/ffmpeg" ] || die "$PREFIX/bin/ffmpeg missing - run scripts/build-deps.sh first"
[ -f "$PREFIX/lib/libcrypto.a" ] || die "static OpenSSL missing - run scripts/build-deps.sh again"

# ---------------------------------------------------------------- 0. folder moved?
# pkg-config files remember where build-deps.sh installed the libraries; point them here
moved=""
for pc in "$PREFIX"/lib/pkgconfig/*.pc "$PREFIX"/share/pkgconfig/*.pc; do
    [ -f "$pc" ] || continue
    if grep -Eo '/[^ :"=]*/deps/[A-Za-z0-9_-]+/prefix' "$pc" | grep -qvx "$PREFIX"; then
        sed -E -i '' "s#/[^ :\"=]*/deps/[A-Za-z0-9_-]+/prefix#$PREFIX#g" "$pc"
        moved=1
    fi
done
if [ -n "$moved" ]; then
    echo "project folder moved: library paths updated, starting a clean build"
    rm -rf "$BUILD"
fi

# ---------------------------------------------------------------- 1. compile
log "build Tolga $VERSION ($ARCH, macOS $MIN_MACOS+)"
SDK="$(xcrun --show-sdk-path)"
GEN=(); command -v ninja >/dev/null && GEN=(-G Ninja)
PKG_CONFIG_LIBDIR="$PREFIX/lib/pkgconfig" PKG_CONFIG_PATH="" \
cmake -S "$ROOT" -B "$BUILD" ${GEN[@]+"${GEN[@]}"} \
    -DCMAKE_BUILD_TYPE=Release \
    -DCMAKE_OSX_DEPLOYMENT_TARGET="$MIN_MACOS" \
    -DCMAKE_OSX_ARCHITECTURES="$ARCH" \
    -DCMAKE_EXE_LINKER_FLAGS="-Wl,-headerpad_max_install_names" \
    -DTOLGA_SYSTEM_SDL=OFF \
    -DOPENSSL_ROOT_DIR="$PREFIX" -DOPENSSL_USE_STATIC_LIBS=TRUE \
    -DTOLGA_AIRPLAY_DIR="$AIRPLAY_DIR" \
    ${TOLGA_BUY_URL:+-DTOLGA_BUY_URL="$TOLGA_BUY_URL"} \
    -DCURL_NO_CURL_CMAKE=ON -DCURL_INCLUDE_DIR="$SDK/usr/include" -DCURL_LIBRARY="$SDK/usr/lib/libcurl.tbd"
cmake --build "$BUILD" --target tolga -j"$(sysctl -n hw.ncpu)"
PREBUILT_LIB=""
if [ -z "$AIRPLAY_DIR" ] && otool -L "$BUILD/tolga" | grep -q 'libtolga_airplay\.dylib'; then
    PREBUILT_LIB="$(sed -n 's/^TOLGA_AIRPLAY_PREBUILT_DIR:INTERNAL=//p' "$BUILD/CMakeCache.txt")/lib"
    [ -f "$PREBUILT_LIB/libtolga_airplay.dylib" ] || die "the prebuilt AirPlay library is missing ($PREBUILT_LIB)"
fi
HAS_AIRPLAY=""; [ -n "$AIRPLAY_DIR$PREBUILT_LIB" ] && HAS_AIRPLAY=1
if [ -n "$PREBUILT_LIB" ]; then
    echo "AirPlay from the prebuilt module (14-day trial, then a license)"
elif [ -z "$AIRPLAY_DIR" ]; then
    echo "built without AirPlay (no ../tolga-airplay and no prebuilt module)"
elif [ -f "$AIRPLAY_DIR/license-public.key" ]; then
    echo "official build with AirPlay: a license is needed after the 14-day trial"
else
    echo "AirPlay unlocked: no license-public.key in $AIRPLAY_DIR (do not publish this build)"
fi

# ---------------------------------------------------------------- 2. bundle layout
log "assemble $APP"
rm -rf "$APP"
mkdir -p "$APP/Contents/MacOS" "$APP/Contents/Frameworks" "$APP/Contents/Resources/Licenses"
cp "$BUILD/tolga" "$APP/Contents/MacOS/Tolga"
cp "$PREFIX/bin/ffmpeg" "$PREFIX/bin/ffprobe" "$APP/Contents/MacOS/"   # used for AirPlay HLS + seek previews
cp "$ROOT/resources/macos/Tolga.icns" "$APP/Contents/Resources/"
sed -e "s/@BUNDLE_ID@/$BUNDLE_ID/" -e "s/@VERSION@/$VERSION/" -e "s/@BUILD@/$BUILD_NO/" \
    -e "s/@MIN_MACOS@/$MIN_MACOS/" -e "s/@YEAR@/$(date +%Y)/" \
    "$ROOT/resources/macos/Info.plist.in" > "$APP/Contents/Info.plist"
plutil -lint "$APP/Contents/Info.plist" >/dev/null
printf 'APPL????' > "$APP/Contents/PkgInfo"

# ---------------------------------------------------------------- 3. copy dylibs, rewrite load paths
# Every non-system library a binary loads is copied into Contents/Frameworks and referenced
# as @rpath/<name>; executables look in ../Frameworks, libraries next to themselves.
FW="$APP/Contents/Frameworks"
is_system() { case "$1" in /usr/lib/*|/System/*) return 0 ;; *) return 1 ;; esac; }

resolve() {  # resolve <reference> <file that has it> -> path on this machine
    local ref="$1" from="$2"
    case "$ref" in
        @rpath/*|@loader_path/*|@executable_path/*)
            local name="${ref##*/}"
            for d in "$PREFIX/lib" "$(dirname "$from")" ${PREBUILT_LIB:+"$PREBUILT_LIB"}; do
                [ -f "$d/$name" ] && { echo "$d/$name"; return; }
            done ;;
        *)  [ -f "$ref" ] && { echo "$ref"; return; }
            # the project folder was moved after build-deps.sh: same library, new place
            [ -f "$PREFIX/lib/${ref##*/}" ] && { echo "$PREFIX/lib/${ref##*/}"; return; } ;;
    esac
    return 1
}

clean_rpaths() {  # drop rpaths that point into the build machine
    local f="$1"
    otool -l "$f" | awk '/cmd LC_RPATH/{getline; getline; print $2}' | while read -r rp; do
        case "$rp" in @*) ;; *) install_name_tool -delete_rpath "$rp" "$f" 2>/dev/null || true ;; esac
    done
}

queue=()
fix_file() {
    local f="$1" own refs
    own="$(otool -D "$f" | sed -n 2p)"
    refs="$(otool -L "$f" | tail -n +2 | awk '{print $1}')"
    for ref in $refs; do
        [ "$ref" = "$own" ] && continue
        is_system "$ref" && continue
        local name="${ref##*/}" src
        src="$(resolve "$ref" "$f")" || die "$(basename "$f") needs $ref, which was not found"
        case "$src" in /opt/homebrew/*|/usr/local/*) die "$(basename "$f") links $src from Homebrew (would not be on users' Macs; may be GPL)";; esac
        if [ ! -f "$FW/$name" ]; then
            cp -L "$src" "$FW/$name"
            chmod u+w "$FW/$name"
            install_name_tool -id "@rpath/$name" "$FW/$name"
            queue+=("$FW/$name")
        fi
        [ "$ref" = "@rpath/$name" ] || install_name_tool -change "$ref" "@rpath/$name" "$f"
    done
}

for exe in "$APP/Contents/MacOS/"*; do
    chmod u+w "$exe"
    fix_file "$exe"
    clean_rpaths "$exe"
    install_name_tool -add_rpath "@executable_path/../Frameworks" "$exe"
done
while [ ${#queue[@]} -gt 0 ]; do
    lib="${queue[0]}"; queue=("${queue[@]:1}")
    fix_file "$lib"
    clean_rpaths "$lib"
    install_name_tool -add_rpath "@loader_path" "$lib" 2>/dev/null || true
done

# verify: only system libraries and our own bundled ones may be referenced
for f in "$APP/Contents/MacOS/"* "$FW/"*.dylib; do
    for ref in $(otool -L "$f" | tail -n +2 | awk '{print $1}'); do
        is_system "$ref" && continue
        case "$ref" in
            @rpath/*) [ -f "$FW/${ref#@rpath/}" ] || die "$(basename "$f"): $ref is not in Frameworks" ;;
            *) die "$(basename "$f") still references $ref" ;;
        esac
    done
done
echo "bundled libraries ($ARCH):"; ls "$FW" | sed 's/^/  /'
}

# ---------------------------------------------------------------- build every architecture, join them
FINAL_APP="$DIST/Tolga Player.app"
if [ ${#ARCHS[@]} -eq 1 ]; then
    build_arch "${ARCHS[0]}" "$FINAL_APP"
else
    log "universal app: ${ARCHS[*]}"
    THIN="$DIST/thin"
    rm -rf "$THIN"
    # the last one built is the reference for licenses and notices (all use the same versions)
    for a in "${ARCHS[@]}"; do build_arch "$a" "$THIN/$a/Tolga Player.app"; done
    log "join ${ARCHS[*]} (lipo)"
    rm -rf "$FINAL_APP"
    cp -R "$THIN/${ARCHS[0]}/Tolga Player.app" "$FINAL_APP"
    # every architecture must bring the same programs and libraries
    for a in "${ARCHS[@]}"; do
        (cd "$THIN/$a/Tolga Player.app/Contents" && ls MacOS Frameworks) > "$THIN/$a.files"
        cmp -s "$THIN/${ARCHS[0]}.files" "$THIN/$a.files" ||
            die "${ARCHS[0]} and $a bundle different files: $(diff "$THIN/${ARCHS[0]}.files" "$THIN/$a.files" | tr '\n' ' ')"
    done
    for f in "$FINAL_APP/Contents/MacOS/"* "$FINAL_APP/Contents/Frameworks/"*.dylib; do
        rel="${f#"$FINAL_APP"/}"
        parts=()
        for a in "${ARCHS[@]}"; do parts+=("$THIN/$a/Tolga Player.app/$rel"); done
        lipo -create "${parts[@]}" -output "$f"
    done
    lipo -info "$FINAL_APP/Contents/MacOS/Tolga"
    # the single-architecture copies are apps too: Spotlight and "Open With" would list them
    rm -rf "$THIN"
fi
APP="$FINAL_APP"
FW="$APP/Contents/Frameworks"

# ---------------------------------------------------------------- 4. license notices
log "license notices"
LIC="$APP/Contents/Resources/Licenses"
cp -R "$DEPS/licenses/." "$LIC/"
mkdir -p "$LIC/Tolga" && cp "$ROOT/LICENSE" "$ROOT/NOTICE" "$LIC/Tolga/"
D="$BUILD/_deps"
mkdir -p "$LIC/SDL3" "$LIC/imgui" "$LIC/nlohmann_json"
cp "$D/sdl3-src/LICENSE.txt"   "$LIC/SDL3/"          2>/dev/null || die "SDL3 license not found (was SDL fetched?)"
cp "$D/imgui-src/LICENSE.txt"  "$LIC/imgui/"
cp "$D/json-src/LICENSE.MIT"   "$LIC/nlohmann_json/"
mkdir -p "$LIC/qrcodegen" && cp "$ROOT/third_party/qrcodegen/LICENSE.txt" "$LIC/qrcodegen/"
if [ -n "$AIRPLAY_DIR" ]; then
    mkdir -p "$LIC/mdns" && cp "$D/mdns-src/LICENSE" "$LIC/mdns/"
elif [ -n "$PREBUILT_LIB" ]; then
    mkdir -p "$LIC/mdns" "$LIC/openssl"
    cp "$PREBUILT_LIB/../licenses/mdns-LICENSE" "$LIC/mdns/LICENSE"
    cp "$PREBUILT_LIB/../licenses/OpenSSL-LICENSE.txt" "$LIC/openssl/LICENSE.txt"
fi
NOTICES="$APP/Contents/Resources/THIRD_PARTY_NOTICES.txt"
AIRPLAY_NOTE=""
[ -n "$HAS_AIRPLAY" ] && AIRPLAY_NOTE="
The AirPlay module of the official app is proprietary software, (c) $(date +%Y) Tolga Ç..
It is not covered by the Apache License; its source code is not published."
{
cat <<EOF
Tolga Player $VERSION

Tolga Player is open source under the Apache License, Version 2.0
(Licenses/Tolga/LICENSE and Licenses/Tolga/NOTICE).
Source code: ${TOLGA_SOURCE_URL:-https://github.com/cctolga/tolga}
${AIRPLAY_NOTE}

Third-party software

Tolga Player uses the open-source libraries listed below. Their license texts are in
Tolga Player.app/Contents/Resources/Licenses/.

LGPL components (libmpv, FFmpeg, libplacebo, fribidi$( [ -d "$LIC/uchardet" ] && echo ", uchardet")):
  These libraries are licensed under the GNU Lesser General Public License v2.1 or later.
  They are included unmodified, as separate dynamic libraries in Tolga Player.app/Contents/Frameworks
  (and the ffmpeg/ffprobe programs in Tolga Player.app/Contents/MacOS). You may replace them with
  your own builds of the same libraries; afterwards re-sign the app with
      codesign --force --deep -s - "Tolga Player.app"
  The source code of these libraries is available from the addresses below; the exact build
  configuration is in Licenses/build-deps.sh. On request we also provide the source code on a
  data medium, or by download, for at least three years from the date you received Tolga Player.
  FFmpeg is built without --enable-gpl and --enable-nonfree; libmpv is built with -Dgpl=false.

Components and versions:
EOF
sed 's/^/  /' "$DEPS/versions.txt"
cat <<EOF
  SDL3                 zlib License   https://libsdl.org
  Dear ImGui           MIT            https://github.com/ocornut/imgui
  Material Symbols     Apache-2.0     https://github.com/google/material-design-icons (the cast icon)
  nlohmann/json        MIT            https://github.com/nlohmann/json
  QR Code generator    MIT            https://www.nayuki.io/page/qr-code-generator-library (Project Nayuki; notice in its source)
  stb_image            Public domain  https://github.com/nothings/stb (the seek bar previews kept on disk)
EOF
if [ -n "$HAS_AIRPLAY" ]; then
cat <<EOF
  mdns                 Public domain  https://github.com/mjansson/mdns
  OpenSSL (libcrypto)  Apache-2.0     https://openssl.org
EOF
fi
} > "$NOTICES"

# ---------------------------------------------------------------- 5. symbols out (a smaller download)
# The programs' symbol tables (names for crash reports, ~2.7 MB an architecture in the app
# alone) are taken out; the app's are kept beside it, for reading a crash report later:
#   atos -o dist/symbols/<version>/Tolga -arch arm64 -l <load address> <addresses>
log "symbols out"
SYMS="$DIST/symbols/$VERSION"
mkdir -p "$SYMS"
cp "$APP/Contents/MacOS/Tolga" "$SYMS/Tolga"
before=$(du -sk "$APP" | cut -f1)
strip "$APP/Contents/MacOS/Tolga"                                   # (a program: all of them)
strip -x "$APP/Contents/MacOS/ffmpeg" "$APP/Contents/MacOS/ffprobe"
for f in "$FW/"*.dylib; do strip -x "$f"; done                         # (libraries: their own names stay)
echo "  the app: $((before / 1024)) MB -> $(( $(du -sk "$APP" | cut -f1) / 1024 )) MB (unstripped Tolga kept in $SYMS)"

# ---------------------------------------------------------------- 6. sign
if [ -n "$SIGN_ID" ]; then
    log "sign with: $SIGN_ID"
    SIGN=(codesign --force --timestamp --options runtime -s "$SIGN_ID")
else
    log "sign ad hoc (runs on this Mac only; set TOLGA_SIGN_ID to distribute)"
    SIGN=(codesign --force -s -)
fi
for f in "$FW/"*.dylib "$APP/Contents/MacOS/ffmpeg" "$APP/Contents/MacOS/ffprobe"; do "${SIGN[@]}" "$f"; done
"${SIGN[@]}" "$APP"
codesign --verify --deep --strict "$APP"

# ---------------------------------------------------------------- 7. smoke test: the bundle starts its own libs
"$APP/Contents/MacOS/ffmpeg" -hide_banner -version | head -1
for a in "${ARCHS[@]}"; do
    [ "$a" = "$HOST_ARCH" ] && continue
    if arch -"$a" /usr/bin/true 2>/dev/null; then
        arch -"$a" "$APP/Contents/MacOS/ffmpeg" -hide_banner -version | head -1 | sed "s/^/$a: /"
    else
        echo "($a: cannot run here to check it; Rosetta not installed)"
    fi
done
if "$APP/Contents/MacOS/ffmpeg" -hide_banner -buildconf | grep -Eq -- '--enable-(gpl|nonfree)'; then
    die "bundled ffmpeg is a GPL build"
fi

# ---------------------------------------------------------------- 8. dmg
# A disk image of an app: LZMA (ULMO, macOS 10.15 and later; the app needs 12), a smaller
# download than zlib (UDZO); signed and notarized like the app when that is set up.
make_dmg() {   # app, dmg
    local app="$1" dmg="$2" stage
    log "disk image $dmg"
    stage="$(mktemp -d)"
    cp -R "$app" "$stage/"
    ln -s /Applications "$stage/Applications"
    cp "$NOTICES" "$stage/Third-Party Notices.txt"
    rm -f "$dmg"
    hdiutil create -quiet -volname "Tolga Player $VERSION" -srcfolder "$stage" -fs HFS+ -format ULMO "$dmg"
    rm -rf "$stage"
    echo "  $(du -h "$dmg" | cut -f1) $dmg"
    [ -n "$SIGN_ID" ] && codesign --force --timestamp -s "$SIGN_ID" "$dmg"
    if [ -n "$NOTARY" ]; then
        [ -n "$SIGN_ID" ] || die "notarization needs TOLGA_SIGN_ID"
        log "notarize $(basename "$dmg") (a few minutes)"
        xcrun notarytool submit "$dmg" --keychain-profile "$NOTARY" --wait
        xcrun stapler staple "$dmg"
        spctl -a -t open --context context:primary-signature -v "$dmg"
    fi
    return 0
}
# the app for both (same name every version: releases/latest/download/... stays valid; the
# updaters of 0.1.37 and before download this one)
DMG="$DIST/Tolga-Player-Mac.dmg"
make_dmg "$APP" "$DMG"

# ---------------------------------------------------------------- 9. one architecture each
# Smaller downloads: the app with only Apple Silicon's code, and only Intel's (the site offers
# the one that fits; the updater takes the one that fits this Mac). Made from the app for both:
# each program and library cut down to the one architecture (lipo -thin), signed again.
THIN_DMGS=()
if [ ${#ARCHS[@]} -gt 1 ]; then
    for a in "${ARCHS[@]}"; do
        case "$a" in arm64) name=AppleSilicon ;; x86_64) name=Intel ;; *) name="$a" ;; esac
        log "$name only ($a)"
        T="$DIST/thin-$a/Tolga Player.app"
        rm -rf "$DIST/thin-$a" && mkdir -p "$DIST/thin-$a"
        cp -R "$APP" "$T"
        for f in "$T/Contents/MacOS/"* "$T/Contents/Frameworks/"*.dylib; do
            lipo -thin "$a" "$f" -output "$f.thin" && mv "$f.thin" "$f"
        done
        for f in "$T/Contents/Frameworks/"*.dylib "$T/Contents/MacOS/ffmpeg" "$T/Contents/MacOS/ffprobe"; do "${SIGN[@]}" "$f"; done
        "${SIGN[@]}" "$T"
        codesign --verify --deep --strict "$T"
        echo "  $(lipo -archs "$T/Contents/MacOS/Tolga"): $(du -sh "$T" | cut -f1)"
        make_dmg "$T" "$DIST/Tolga-Player-Mac-$name.dmg"
        THIN_DMGS+=("$DIST/Tolga-Player-Mac-$name.dmg")
        # (a second copy of the app would be listed by Spotlight and "Open With")
        rm -rf "$DIST/thin-$a"
    done
fi

log "done"
echo "  app: $APP"
echo "  dmg: $DMG  ($(du -h "$DMG" | cut -f1))"
for d in "${THIN_DMGS[@]}"; do echo "  dmg: $d  ($(du -h "$d" | cut -f1))"; done
