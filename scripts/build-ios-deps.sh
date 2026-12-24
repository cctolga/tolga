#!/usr/bin/env bash
# Builds Tolga's playback libraries for iPhone and iPad, in LGPL mode, as dynamic frameworks:
#   libmpv (-Dgpl=false), FFmpeg (no --enable-gpl / --enable-nonfree) and their dependencies.
# The same versions as scripts/build-deps.sh (read from it). Each library is its own
# .framework, so every LGPL part stays replaceable (dynamic linking, as on the other systems).
#
# Usage:   scripts/build-ios-deps.sh              iPhone/iPad and the simulator (Apple Silicon)
#          scripts/build-ios-deps.sh device       iPhone/iPad only
#          scripts/build-ios-deps.sh simulator    simulator only
# Needs:   Xcode, and: brew install meson ninja nasm pkg-config cmake
# Output:  deps/ios/xcframeworks/*.xcframework   (what the Xcode project links and embeds)
#          deps/ios/include                      (headers)
#          deps/ios-arm64/, deps/iossim-arm64/   (each build: prefix/, Frameworks/, licenses/)
#          deps/ios/openssl-<slice>/             (static libcrypto, for AirPlay later)
# Logs:    deps/ios/logs/<slice>-<library>.log   (a failing step prints its log's end)
set -eo pipefail

ROOT="$(cd "$(dirname "$0")/.." && pwd)"
. "$ROOT/scripts/ffmpeg-encoders.sh"   # FF_ENCODER_OPTS, FF_MARK: only the encoders used
# the versions the desktop builds use
eval "$(grep -E '^(FFMPEG|MPV|PLACEBO|LIBASS|HARFBUZZ|FRIBIDI|DAV1D|UCHARDET|OPENSSL)_VER=|^FREETYPE_TAG=' "$ROOT/scripts/build-deps.sh")"
IOS_MIN="${IOS_MIN:-16.0}"
LIBSMB2_VER=6.0.0   # shared folders (SMB), iOS only: the desktop goes through the system's own
SRC="$ROOT/deps/src-ios"   # its own sources: FFmpeg won't build out of a tree configured in place
IOS="$ROOT/deps/ios"
LOGS="$IOS/logs"
JOBS="$(sysctl -n hw.ncpu)"
mkdir -p "$SRC" "$IOS" "$LOGS"

[ "$(uname -s)" = Darwin ] || { echo "iOS libraries are built on a Mac"; exit 1; }
xcrun --sdk iphoneos --show-sdk-path >/dev/null 2>&1 ||
    { echo "Xcode's iOS SDK was not found: install Xcode, then: sudo xcode-select -s /Applications/Xcode.app"; exit 1; }
for tool in meson ninja pkg-config cmake curl git; do
    command -v "$tool" >/dev/null || { echo "missing: $tool  (brew install meson ninja nasm pkg-config cmake)"; exit 1; }
done

case "${1:-all}" in
    all)       SLICES=(device simulator) ;;
    device)    SLICES=(device) ;;
    simulator) SLICES=(simulator) ;;
    *) echo "usage: $0 [all|device|simulator]"; exit 1 ;;
esac

log() { printf '\n\033[1m==> %s\033[0m\n' "$*"; }
# run <name> <command...>: the output goes to the step's log; on failure its end is shown
run() {
    local name="$1"; shift
    local file="$LOGS/$SLICE-$name.log"
    if ! "$@" >"$file" 2>&1; then
        echo "---- $name failed, end of $file:"; tail -40 "$file"; exit 1
    fi
}
fetch_git() {  # fetch_git <name> <repo> <tag> [--recursive]
    if [ ! -d "$SRC/$1" ]; then
        log "download $1 $3"
        local sub=()
        [ "${4:-}" = --recursive ] && sub=(--recursive --shallow-submodules)
        git -c advice.detachedHead=false clone --depth 1 ${sub[@]+"${sub[@]}"} -b "$3" "$2" "$SRC/$1"
    fi
}
fetch() {  # fetch <name> <url>
    if [ ! -d "$SRC/$1" ]; then
        log "download $1"
        curl -fL --retry 3 -o "$SRC/$1.tar" "$2"
        mkdir -p "$SRC/$1" && tar -xf "$SRC/$1.tar" -C "$SRC/$1" --strip-components=1 && rm -f "$SRC/$1.tar"
    fi
}

fetch_git openssl    https://github.com/openssl/openssl.git    "openssl-$OPENSSL_VER"
fetch_git dav1d      https://github.com/videolan/dav1d.git     "$DAV1D_VER"
fetch_git freetype   https://github.com/freetype/freetype.git  "$FREETYPE_TAG"
fetch_git fribidi    https://github.com/fribidi/fribidi.git    "v$FRIBIDI_VER"
fetch_git harfbuzz   https://github.com/harfbuzz/harfbuzz.git  "$HARFBUZZ_VER"
fetch_git libass     https://github.com/libass/libass.git      "$LIBASS_VER"
fetch     uchardet   "https://www.freedesktop.org/software/uchardet/releases/uchardet-$UCHARDET_VER.tar.xz"
fetch_git ffmpeg     https://github.com/FFmpeg/FFmpeg.git      "n$FFMPEG_VER"
fetch_git libplacebo https://github.com/haasn/libplacebo.git   "v$PLACEBO_VER" --recursive
fetch_git mpv        https://github.com/mpv-player/mpv.git     "v$MPV_VER"
fetch_git libsmb2    https://github.com/sahlberg/libsmb2.git   "v$LIBSMB2_VER"

build_slice() {
    SLICE="$1"
    if [ "$SLICE" = device ]; then
        SDK=iphoneos TARGET="arm64-apple-ios$IOS_MIN" SUBSYSTEM=ios OUT="$ROOT/deps/ios-arm64"
        PLATFORM=iPhoneOS OSSL=ios64-xcrun MINFLAG="-miphoneos-version-min=$IOS_MIN"
    else
        SDK=iphonesimulator TARGET="arm64-apple-ios$IOS_MIN-simulator" SUBSYSTEM=ios-simulator OUT="$ROOT/deps/iossim-arm64"
        PLATFORM=iPhoneSimulator OSSL=iossimulator-arm64-xcrun MINFLAG="-mios-simulator-version-min=$IOS_MIN"
    fi
    PREFIX="$OUT/prefix" LIC="$OUT/licenses" B="_build-$SLICE"
    mkdir -p "$PREFIX/lib" "$PREFIX/include" "$LIC"
    SYSROOT="$(xcrun --sdk $SDK --show-sdk-path)"
    CC="$(xcrun --sdk $SDK -f clang)" CXX="$(xcrun --sdk $SDK -f clang++)"
    done_mark() { [ -f "$OUT/.done-$1" ]; }
    mark() { touch "$OUT/.done-$1"; }

    # only our own prefix: nothing from Homebrew or the Mac gets linked in
    export PKG_CONFIG_LIBDIR="$PREFIX/lib/pkgconfig" PKG_CONFIG_PATH="$PREFIX/lib/pkgconfig"
    # the iOS version goes in -target; an exported IPHONEOS_DEPLOYMENT_TARGET would also turn the
    # Mac's own cc to iOS, and meson needs that one for tools run during the build (fribidi)
    unset IPHONEOS_DEPLOYMENT_TARGET MACOSX_DEPLOYMENT_TARGET CFLAGS CXXFLAGS LDFLAGS CPPFLAGS
    export -n CC CXX 2>/dev/null || true   # ours are for iOS: not for tools that read $CC

    cat > "$OUT/cross.meson" <<EOF
[binaries]
c = ['$CC', '-target', '$TARGET', '-isysroot', '$SYSROOT']
cpp = ['$CXX', '-target', '$TARGET', '-isysroot', '$SYSROOT']
objc = ['$CC', '-target', '$TARGET', '-isysroot', '$SYSROOT']
objcpp = ['$CXX', '-target', '$TARGET', '-isysroot', '$SYSROOT']
ar = '$(xcrun --sdk $SDK -f ar)'
strip = '$(xcrun --sdk $SDK -f strip)'
pkg-config = 'pkg-config'
[properties]
needs_exe_wrapper = true
pkg_config_libdir = '$PREFIX/lib/pkgconfig'
[built-in options]
c_args = ['-I$PREFIX/include']
cpp_args = ['-I$PREFIX/include']
objc_args = ['-I$PREFIX/include']
c_link_args = ['-L$PREFIX/lib', '-Wl,-headerpad_max_install_names']
cpp_link_args = ['-L$PREFIX/lib', '-Wl,-headerpad_max_install_names']
objc_link_args = ['-L$PREFIX/lib', '-Wl,-headerpad_max_install_names']
[host_machine]
system = 'darwin'
subsystem = '$SUBSYSTEM'
kernel = 'xnu'
cpu_family = 'aarch64'
cpu = 'arm64'
endian = 'little'
EOF
    # the Mac's own compiler, for programs the builds run on the Mac itself
    local MACSDK; MACSDK="$(xcrun --sdk macosx --show-sdk-path)"
    cat > "$OUT/native.meson" <<EOF
[binaries]
c = ['$(xcrun --sdk macosx -f clang)', '-isysroot', '$MACSDK']
cpp = ['$(xcrun --sdk macosx -f clang++)', '-isysroot', '$MACSDK']
objc = ['$(xcrun --sdk macosx -f clang)', '-isysroot', '$MACSDK']
pkg-config = 'pkg-config'
EOF
    meson_build() {  # meson_build <name> <options...>
        local name="$1"; shift
        log "$SLICE: $name"
        (cd "$SRC/$name" && rm -rf "$B" &&
         run "$name" meson setup "$B" --prefix="$PREFIX" --libdir=lib --buildtype=release \
             -Ddefault_library=shared --wrap-mode=nodownload --cross-file="$OUT/cross.meson" --native-file="$OUT/native.meson" "$@" &&
         run "$name-build" ninja -C "$B" -j"$JOBS" && run "$name-install" ninja -C "$B" install) || exit 1
        mark "$name"
    }
    CMAKE_IOS=(-G Ninja -DCMAKE_SYSTEM_NAME=iOS -DCMAKE_OSX_SYSROOT="$SDK" -DCMAKE_OSX_ARCHITECTURES=arm64
               -DCMAKE_OSX_DEPLOYMENT_TARGET="$IOS_MIN" -DCMAKE_BUILD_TYPE=Release -DCMAKE_INSTALL_PREFIX="$PREFIX"
               -DCMAKE_INSTALL_LIBDIR=lib -DCMAKE_INSTALL_NAME_DIR="$PREFIX/lib")

    # -------------------------------------------------- OpenSSL libcrypto (Apache-2.0), static: AirPlay pairing
    if ! done_mark openssl; then
        log "$SLICE: openssl"
        local ob="$SRC/openssl/$B"
        rm -rf "$ob" && mkdir -p "$ob"
        (cd "$ob" && run openssl "$SRC/openssl/Configure" "$OSSL" "$MINFLAG" no-shared no-tests no-docs no-module \
             no-apps --prefix="$IOS/openssl-$SLICE" --libdir=lib &&
         run openssl-build make -j"$JOBS" build_libs && run openssl-install make install_dev) || exit 1
        mark openssl
    fi

    done_mark dav1d    || meson_build dav1d -Denable_tools=false -Denable_tests=false
    done_mark freetype || meson_build freetype -Dharfbuzz=disabled -Dpng=disabled -Dbrotli=disabled \
                              -Dbzip2=disabled -Dzlib=internal -Dtests=disabled
    done_mark fribidi  || meson_build fribidi -Ddocs=false -Dtests=false -Dbin=false
    done_mark harfbuzz || meson_build harfbuzz -Dglib=disabled -Dgobject=disabled -Dcairo=disabled -Dicu=disabled \
                              -Dfreetype=enabled -Dtests=disabled -Ddocs=disabled -Dutilities=disabled \
                              -Dintrospection=disabled -Dcoretext=disabled
    # fonts: CoreText finds the system's (and the app's own) fonts
    done_mark libass   || meson_build libass -Dfontconfig=disabled -Dcoretext=enabled \
                              -Drequire-system-font-provider=false -Dtest=disabled

    if ! done_mark uchardet; then
        log "$SLICE: uchardet"
        (cd "$SRC/uchardet" && rm -rf "$B" &&
         run uchardet cmake -S . -B "$B" "${CMAKE_IOS[@]}" -DBUILD_BINARY=OFF -DBUILD_STATIC=OFF \
             -DCMAKE_POLICY_VERSION_MINIMUM=3.5 &&
         run uchardet-build cmake --build "$B" -j"$JOBS" && run uchardet-install cmake --install "$B") || exit 1
        mark uchardet
    fi

    # -------------------------------------------------- FFmpeg (LGPL-2.1 build)
    if ! done_mark "$FF_MARK"; then
        log "$SLICE: ffmpeg (takes a while)"
        local fb="$SRC/ffmpeg/$B"
        rm -rf "$fb" && mkdir -p "$fb"
        (cd "$fb" && run ffmpeg "$SRC/ffmpeg/configure" --prefix="$PREFIX" \
             --enable-cross-compile --target-os=darwin --arch=aarch64 \
             --cc="$CC -target $TARGET -isysroot $SYSROOT" --cxx="$CXX -target $TARGET -isysroot $SYSROOT" \
             --objcc="$CC -target $TARGET -isysroot $SYSROOT" --as="$CC -target $TARGET -isysroot $SYSROOT" \
             --pkg-config=pkg-config --install-name-dir="$PREFIX/lib" \
             --extra-cflags="-I$PREFIX/include" --extra-ldflags="-L$PREFIX/lib -Wl,-headerpad_max_install_names" \
             --extra-libs=-liconv \
             --enable-shared --disable-static --disable-programs --disable-doc --disable-debug \
             --disable-avdevice --enable-pic --disable-autodetect \
             --enable-libdav1d --enable-zlib --enable-iconv --enable-pthreads \
             --enable-videotoolbox --enable-audiotoolbox "${FF_ENCODER_OPTS[@]}" &&
         run ffmpeg-build make -j"$JOBS" && run ffmpeg-install make install) || exit 1
        mark "$FF_MARK"
    fi
    # refuse to go on with a GPL FFmpeg
    grep -q '^#define CONFIG_GPL 0' "$SRC/ffmpeg/$B/config.h" && grep -q '^#define CONFIG_NONFREE 0' "$SRC/ffmpeg/$B/config.h" ||
        { echo "FFmpeg was configured with --enable-gpl/--enable-nonfree: not shippable"; exit 1; }

    done_mark libplacebo || meson_build libplacebo -Dvulkan=disabled -Dopengl=enabled -Dd3d11=disabled \
        -Dshaderc=disabled -Dglslang=disabled -Dlcms=disabled -Ddovi=disabled -Dlibdovi=disabled \
        -Dxxhash=disabled -Dunwind=disabled -Ddemos=false -Dtests=false

    # -------------------------------------------------- libmpv (LGPL-2.1, -Dgpl=false)
    # Drawn by the app through the render API on SDL's OpenGL ES context; VideoToolbox frames go
    # to OpenGL ES through ios-gl; sound through AudioUnit (iOS's own audio session).
    # mpv adds the macOS SDK (-isysroot MacOSX.sdk -L/usr/lib) to every Apple build's link line:
    # only on the Mac itself here (the rest of that block, Objective-C included, stays)
    python3 - "$SRC/mpv/meson.build" <<'PY' || { echo "could not patch mpv's meson.build"; exit 1; }
import sys
p = sys.argv[1]
s = open(p).read()
# an earlier, wider patch of this script: undone
s = s.replace("if darwin and macos_sdk_version_py.found() and host_machine.subsystem() == 'macos'",
              "if darwin and macos_sdk_version_py.found()")
old = "    add_project_link_arguments(objc_link_flags, language: ['c', 'objc'])\n"
new = ("    if host_machine.subsystem() == 'macos'\n"
       "        add_project_link_arguments(objc_link_flags, language: ['c', 'objc'])\n"
       "    endif\n")
if new not in s:
    if s.count(old) != 1:
        sys.exit("mpv's meson.build changed: the macOS SDK link line was not found")
    s = s.replace(old, new)
open(p, "w").write(s)
PY
    done_mark mpv || meson_build mpv -Dgpl=false -Dlibmpv=true -Dcplayer=false -Dtests=false \
        -Dlua=disabled -Djavascript=disabled -Dlibarchive=disabled -Dlibbluray=disabled -Ddvdnav=disabled \
        -Dcdda=disabled -Drubberband=disabled -Dzimg=disabled -Djpeg=disabled -Dlcms2=disabled \
        -Dvapoursynth=disabled -Dsdl2-audio=disabled -Dsdl2-video=disabled -Dsdl2-gamepad=disabled \
        -Dvulkan=disabled -Dshaderc=disabled -Dspirv-cross=disabled -Dlibavdevice=disabled \
        -Dmanpage-build=disabled -Dhtml-build=disabled -Dpdf-build=disabled -Duchardet=enabled \
        -Dswift-build=disabled -Dcocoa=disabled -Dmacos-cocoa-cb=disabled -Dmacos-media-player=disabled \
        -Dgl-cocoa=disabled -Dvideotoolbox-gl=disabled -Dvideotoolbox-pl=disabled -Dios-gl=enabled \
        -Dcoreaudio=disabled -Davfoundation=disabled -Daudiounit=enabled -Dgl=enabled -Dplain-gl=enabled \
        -Dmacos-touchbar=disabled -Dmacos-10-15-4-features=disabled -Dmacos-11-features=disabled \
        -Dmacos-11-3-features=disabled -Dmacos-12-features=disabled
    grep -q "^#define HAVE_GPL 0" "$SRC/mpv/$B/config.h" || { echo "libmpv was not built in LGPL mode"; exit 1; }

    # -------------------------------------------------- libsmb2 (LGPL-2.1): shared folders, read as they play
    # (no Kerberos: a user name and password, as the Files app asks for)
    if ! done_mark libsmb2; then
        log "$SLICE: libsmb2"
        (cd "$SRC/libsmb2" && rm -rf "$B" &&
         run libsmb2 cmake -S . -B "$B" "${CMAKE_IOS[@]}" -DBUILD_SHARED_LIBS=ON -DENABLE_EXAMPLES=OFF \
             -DCMAKE_DISABLE_FIND_PACKAGE_GSSAPI=TRUE -DCMAKE_DISABLE_FIND_PACKAGE_LibKrb5=TRUE \
             -DCMAKE_POLICY_VERSION_MINIMUM=3.5 &&
         run libsmb2-build cmake --build "$B" -j"$JOBS" && run libsmb2-install cmake --install "$B") || exit 1
        mark libsmb2
    fi

    # -------------------------------------------------- the libraries as frameworks
    # iOS apps can only carry dynamic libraries inside .framework bundles. Starting from
    # libmpv, every library of ours it needs (directly or not) becomes <name>.framework,
    # and each one's references to the others point into the app's Frameworks folder.
    log "$SLICE: frameworks"
    local fw="$OUT/Frameworks"
    rm -rf "$fw" && mkdir -p "$fw"
    local seen=" " files=() queue=()
    queue=("$(python3 -c 'import os,sys;print(os.path.realpath(sys.argv[1]))' "$PREFIX/lib/libmpv.dylib")"
           "$(python3 -c 'import os,sys;print(os.path.realpath(sys.argv[1]))' "$PREFIX/lib/libsmb2.dylib")")
    while [ ${#queue[@]} -gt 0 ]; do
        local f="${queue[0]}"; queue=("${queue[@]:1}")
        case "$seen" in *" $f "*) continue ;; esac
        seen="$seen$f "
        files+=("$f")
        for dep in $(otool -L "$f" | tail -n +2 | awk '{print $1}'); do
            local b; b="$(basename "$dep")"
            [ -e "$PREFIX/lib/$b" ] || continue
            queue+=("$(python3 -c 'import os,sys;print(os.path.realpath(sys.argv[1]))' "$PREFIX/lib/$b")")
        done
    done
    fwname() { basename "$1" | sed -E 's/^lib//; s/\..*$//'; }
    for f in "${files[@]}"; do
        local n; n="$(fwname "$f")"
        mkdir -p "$fw/$n.framework"
        cp "$f" "$fw/$n.framework/$n"
        chmod u+w "$fw/$n.framework/$n"
        install_name_tool -id "@rpath/$n.framework/$n" "$fw/$n.framework/$n" 2>/dev/null
        for dep in $(otool -L "$f" | tail -n +2 | awk '{print $1}'); do
            local b; b="$(basename "$dep")"
            [ -e "$PREFIX/lib/$b" ] || continue
            local dn; dn="$(fwname "$(python3 -c 'import os,sys;print(os.path.realpath(sys.argv[1]))' "$PREFIX/lib/$b")")"
            install_name_tool -change "$dep" "@rpath/$dn.framework/$dn" "$fw/$n.framework/$n" 2>/dev/null
        done
        for rp in $(otool -l "$fw/$n.framework/$n" | awk '/cmd LC_RPATH/{getline;getline;print $2}'); do
            install_name_tool -delete_rpath "$rp" "$fw/$n.framework/$n" 2>/dev/null || true
        done
        cat > "$fw/$n.framework/Info.plist" <<EOF
<?xml version="1.0" encoding="UTF-8"?>
<!DOCTYPE plist PUBLIC "-//Apple//DTD PLIST 1.0//EN" "http://www.apple.com/DTDs/PropertyList-1.0.dtd">
<plist version="1.0"><dict>
  <key>CFBundleDevelopmentRegion</key><string>en</string>
  <key>CFBundleExecutable</key><string>$n</string>
  <key>CFBundleIdentifier</key><string>app.tolga.lib.$n</string>
  <key>CFBundleInfoDictionaryVersion</key><string>6.0</string>
  <key>CFBundleName</key><string>$n</string>
  <key>CFBundlePackageType</key><string>FMWK</string>
  <key>CFBundleShortVersionString</key><string>1.0</string>
  <key>CFBundleVersion</key><string>1</string>
  <key>CFBundleSupportedPlatforms</key><array><string>$PLATFORM</string></array>
  <key>MinimumOSVersion</key><string>$IOS_MIN</string>
</dict></plist>
EOF
        codesign -f -s - "$fw/$n.framework/$n" >/dev/null 2>&1   # Xcode signs them again when it embeds them
        echo "  $n.framework  <- $(basename "$f")"
    done

    # licenses (part of the LGPL notices, as on the other systems)
    for p in "openssl LICENSE.txt" "dav1d COPYING" "freetype LICENSE.TXT" "fribidi COPYING" "harfbuzz COPYING" \
             "libass COPYING" "uchardet COPYING" "ffmpeg COPYING.LGPLv2.1" "ffmpeg LICENSE.md" \
             "libplacebo LICENSE" "mpv LICENSE.LGPL" "mpv Copyright" "libsmb2 LICENCE-LGPL-2.1.txt"; do
        set -- $p; mkdir -p "$LIC/$1"; cp "$SRC/$1/$2" "$LIC/$1/"
    done
}

for s in "${SLICES[@]}"; do build_slice "$s"; done

# -------------------------------------------------- one .xcframework per library: Xcode picks the slice
log "xcframeworks"
rm -rf "$IOS/xcframeworks" && mkdir -p "$IOS/xcframeworks"
first="$ROOT/deps/ios-arm64"; [ -d "$first/Frameworks" ] || first="$ROOT/deps/iossim-arm64"
for f in "$first"/Frameworks/*.framework; do
    n="$(basename "$f" .framework)"
    args=()
    for d in "$ROOT/deps/ios-arm64" "$ROOT/deps/iossim-arm64"; do
        [ -d "$d/Frameworks/$n.framework" ] && args+=(-framework "$d/Frameworks/$n.framework")
    done
    xcodebuild -create-xcframework "${args[@]}" -output "$IOS/xcframeworks/$n.xcframework" >/dev/null
    echo "  $n.xcframework"
done
rm -rf "$IOS/include" && cp -R "$first/prefix/include" "$IOS/include"
cp "$0" "$first/licenses/build-ios-deps.sh"

log "done: $IOS/xcframeworks"
