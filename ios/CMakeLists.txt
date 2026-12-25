# Tolga Player for iPhone and iPad: makes an Xcode project.
#
#   scripts/build-ios-deps.sh                     (once: libmpv, FFmpeg... as frameworks)
#   cmake -S ios -B build-ios -G Xcode -DTOLGA_TEAM=<your Team ID>
#   open build-ios/TolgaIOS.xcodeproj             (pick your iPhone or a simulator, then Run)
#
# The Team ID is on developer.apple.com > Account > Membership (10 letters/digits).
cmake_minimum_required(VERSION 3.28)   # links and embeds .xcframework folders

set(CMAKE_SYSTEM_NAME iOS)
set(CMAKE_OSX_DEPLOYMENT_TARGET 16.1 CACHE STRING "")
if(CMAKE_OSX_DEPLOYMENT_TARGET VERSION_LESS 16.1)   # (ActivityKit: the Live Activity)
  set(CMAKE_OSX_DEPLOYMENT_TARGET 16.1 CACHE STRING "" FORCE)
endif()
set(CMAKE_OSX_ARCHITECTURES arm64 CACHE STRING "")
set(CMAKE_OSX_SYSROOT iphoneos CACHE STRING "")

# the version is the desktop app's
file(STRINGS ${CMAKE_CURRENT_SOURCE_DIR}/../CMakeLists.txt _proj REGEX "^project\\(Tolga VERSION")
string(REGEX REPLACE ".*VERSION ([0-9.]+).*" "\\1" TOLGA_VERSION "${_proj}")
project(TolgaIOS VERSION ${TOLGA_VERSION} LANGUAGES C CXX OBJC OBJCXX Swift)

# Product > Archive: only the app goes into the archive (an App Store "iOS App Archive"); every
# other target (the static libraries) stays out of it, or the archive is a "Generic Xcode Archive"
set(CMAKE_XCODE_ATTRIBUTE_SKIP_INSTALL YES)
# ... and with the app's debug symbols (dSYM), for App Store crash reports
set(CMAKE_XCODE_ATTRIBUTE_DEBUG_INFORMATION_FORMAT "dwarf-with-dsym")

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
get_filename_component(TOLGA_ROOT ${CMAKE_CURRENT_SOURCE_DIR}/.. ABSOLUTE)
set(TOLGA_IOS_DEPS ${TOLGA_ROOT}/deps/ios)
set(TOLGA_TEAM "" CACHE STRING "Apple Developer Team ID, for signing")
set(TOLGA_BUNDLE_ID "app.tolga.player" CACHE STRING "The app's bundle identifier")
# The App Store version of the iPhone app (its own numbering; the code still reports the desktop's
# TOLGA_VERSION to the computers it talks to). Raise TOLGA_BUILD for every upload of the same version.
set(TOLGA_IOS_VERSION "1.0.1" CACHE STRING "App Store version (CFBundleShortVersionString)")
set(TOLGA_BUILD "1" CACHE STRING "Build number (CFBundleVersion)")

if(NOT EXISTS ${TOLGA_IOS_DEPS}/xcframeworks/mpv.xcframework)
  message(FATAL_ERROR "The iOS libraries are missing: run scripts/build-ios-deps.sh first")
endif()
if(TOLGA_TEAM STREQUAL "")
  message(WARNING "No -DTOLGA_TEAM=<Team ID>: pick your team in Xcode (Signing & Capabilities) before running on an iPhone")
endif()

include(FetchContent)

# ---------------------------------------------------------------- SDL3 (static, zlib license)
set(SDL_SHARED OFF CACHE BOOL "" FORCE)
set(SDL_STATIC ON CACHE BOOL "" FORCE)
set(SDL_TEST_LIBRARY OFF CACHE BOOL "" FORCE)
set(SDL_EXAMPLES OFF CACHE BOOL "" FORCE)
FetchContent_Declare(SDL3
  GIT_REPOSITORY https://github.com/libsdl-org/SDL.git
  GIT_TAG        release-3.4.20
  GIT_SHALLOW    TRUE)
FetchContent_MakeAvailable(SDL3)

# ---------------------------------------------------------------- Dear ImGui, on OpenGL ES 3
FetchContent_Declare(imgui
  GIT_REPOSITORY https://github.com/ocornut/imgui.git
  GIT_TAG        v1.92.9b
  GIT_SHALLOW    TRUE)
FetchContent_MakeAvailable(imgui)
add_library(imgui STATIC
  ${imgui_SOURCE_DIR}/imgui.cpp
  ${imgui_SOURCE_DIR}/imgui_draw.cpp
  ${imgui_SOURCE_DIR}/imgui_tables.cpp
  ${imgui_SOURCE_DIR}/imgui_widgets.cpp
  ${imgui_SOURCE_DIR}/backends/imgui_impl_sdl3.cpp
  ${imgui_SOURCE_DIR}/backends/imgui_impl_opengl3.cpp)
target_include_directories(imgui PUBLIC ${imgui_SOURCE_DIR} ${imgui_SOURCE_DIR}/backends)
target_compile_definitions(imgui PUBLIC IMGUI_IMPL_OPENGL_ES3 GLES_SILENCE_DEPRECATION)
target_link_libraries(imgui PUBLIC SDL3::SDL3 "-framework OpenGLES")

FetchContent_Declare(json
  URL https://github.com/nlohmann/json/releases/download/v3.12.0/json.tar.xz
  DOWNLOAD_EXTRACT_TIMESTAMP TRUE)
FetchContent_MakeAvailable(json)

# ---------------------------------------------------------------- translations (as the desktop app)
file(GLOB _lang_files CONFIGURE_DEPENDS ${TOLGA_ROOT}/resources/lang/*.json)
# (an edited translation builds them in again: CMake runs again when one of them changes)
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS ${_lang_files})
set(_lang_inc "")
foreach(_f ${_lang_files})
  get_filename_component(_code ${_f} NAME_WE)
  file(READ ${_f} _json)
  string(APPEND _lang_inc "    {\"${_code}\", R\"TOLGALANG(${_json})TOLGALANG\"},\n")
endforeach()
file(WRITE ${CMAKE_BINARY_DIR}/lang/Languages.inc.new "${_lang_inc}")
configure_file(${CMAKE_BINARY_DIR}/lang/Languages.inc.new ${CMAKE_BINARY_DIR}/lang/Languages.inc COPYONLY)

# iPhone only (1.0). -D TOLGA_IPAD=ON: the iPad too, its own layout (a test build, e.g. in the
# iPad simulator; not for the App Store yet)
option(TOLGA_IPAD "Also the iPad (test builds)" OFF)
if(TOLGA_IPAD)
  set(TOLGA_DEVICE_FAMILY "1,2")
  message(STATUS "Devices: iPhone and iPad (TOLGA_IPAD: a test build)")
else()
  set(TOLGA_DEVICE_FAMILY "1")
endif()

# ---------------------------------------------------------------- AirPlay / Google Cast (closed module)
# From its private folder next to this repository, with OpenSSL as build-ios-deps.sh made it
# for the iPhone/iPad (not yet for the simulator). Without it the app builds with no AirPlay.
get_filename_component(_airplay_default ${TOLGA_ROOT}/../tolga-airplay ABSOLUTE)
set(TOLGA_AIRPLAY_DIR "${_airplay_default}" CACHE PATH "The AirPlay module's source folder")
set(TOLGA_IOS_OPENSSL ${TOLGA_IOS_DEPS}/openssl-device)
set(TOLGA_AIRPLAY_LIB "")
set(TOLGA_AIRPLAY_NONE "")
if(EXISTS ${TOLGA_AIRPLAY_DIR}/CMakeLists.txt AND EXISTS ${TOLGA_IOS_OPENSSL}/lib/libcrypto.a)
  set(OPENSSL_ROOT_DIR ${TOLGA_IOS_OPENSSL} CACHE PATH "" FORCE)
  set(OPENSSL_INCLUDE_DIR ${TOLGA_IOS_OPENSSL}/include CACHE PATH "" FORCE)
  set(OPENSSL_CRYPTO_LIBRARY ${TOLGA_IOS_OPENSSL}/lib/libcrypto.a CACHE FILEPATH "" FORCE)
  set(OPENSSL_SSL_LIBRARY ${TOLGA_IOS_OPENSSL}/lib/libssl.a CACHE FILEPATH "" FORCE)
  set(OPENSSL_USE_STATIC_LIBS TRUE)
  set(TOLGA_API_INCLUDE ${TOLGA_ROOT}/include)
  add_subdirectory(${TOLGA_AIRPLAY_DIR} airplay EXCLUDE_FROM_ALL)
  # iOS can't start the ffmpeg program: the module packages HLS with the app's own FFmpeg
  # libraries instead (src/airplay/InProcessFfmpeg.cpp; the frameworks are linked by the app)
  target_sources(tolga_airplay PRIVATE ${TOLGA_AIRPLAY_DIR}/src/airplay/InProcessFfmpeg.cpp)
  target_compile_definitions(tolga_airplay PRIVATE TOLGA_INPROCESS_FFMPEG=1)
  # (CastController, in the module's other library, decides what can be cast: it has to know too)
  target_compile_definitions(tolga_airplay_module PRIVATE TOLGA_INPROCESS_FFMPEG=1)
  target_include_directories(tolga_airplay PRIVATE ${TOLGA_IOS_DEPS}/include)
  set(TOLGA_AIRPLAY_LIB tolga_airplay_module)
  message(STATUS "AirPlay module: ${TOLGA_AIRPLAY_DIR} (iPhone/iPad; not the simulator yet)")
else()
  set(TOLGA_AIRPLAY_NONE ${TOLGA_ROOT}/src/AirPlayNone.cpp)
  message(STATUS "AirPlay module: not found (${TOLGA_AIRPLAY_DIR}), built without AirPlay")
endif()

# ---------------------------------------------------------------- the app
file(GLOB TOLGA_XCFRAMEWORKS LIST_DIRECTORIES true ${TOLGA_IOS_DEPS}/xcframeworks/*.xcframework)
add_executable(tolga_ios MACOSX_BUNDLE
  TolgaIOS.mm
  Assets.xcassets
  ${TOLGA_ROOT}/src/MpvPlayer.cpp
  ${TOLGA_ROOT}/src/I18n.cpp
  ${TOLGA_ROOT}/src/OpenSubtitles.cpp
  ${TOLGA_ROOT}/src/MediaUtils.cpp
  ${TOLGA_ROOT}/src/ResumePositions.cpp
  ${TOLGA_ROOT}/src/VideoSettings.cpp
  ${TOLGA_ROOT}/src/Dlna.cpp
  ${TOLGA_ROOT}/src/SubtitleOcr.cpp
  ${TOLGA_ROOT}/src/SubtitleOcrMac.mm
  IosLibrary.mm
  IosThumbs.cpp
  IosCtFont.mm
  IosProbe.cpp
  ${TOLGA_ROOT}/src/DurationCache.cpp
  ${TOLGA_ROOT}/src/ImageCodec.cpp
  ${TOLGA_ROOT}/src/MusicSphere.cpp
  ${TOLGA_ROOT}/src/SphereGl.cpp
  ${TOLGA_ROOT}/src/LinkClient.cpp
  ${TOLGA_ROOT}/src/RemoteServer.cpp
  PhoneShare.mm
  IosDownloads.mm
  CurlShim.mm
  LiveActivity/TolgaLiveShared.swift
  LiveActivity/TolgaLiveActivity.swift
  TolgaStore.swift
  ${TOLGA_AIRPLAY_NONE})
# the system texts (InfoPlist.strings) in each language, into <lang>.lproj in the app
file(GLOB _lproj_strings ${CMAKE_CURRENT_SOURCE_DIR}/lproj/*.lproj/InfoPlist.strings)
foreach(_f ${_lproj_strings})
  get_filename_component(_dir ${_f} DIRECTORY)
  get_filename_component(_lproj ${_dir} NAME)
  target_sources(tolga_ios PRIVATE ${_f})
  set_source_files_properties(${_f} PROPERTIES MACOSX_PACKAGE_LOCATION ${_lproj})
endforeach()

# shared folders (SMB): with libsmb2, once build-ios-deps.sh has made it (else built without)
if(EXISTS ${TOLGA_IOS_DEPS}/xcframeworks/smb2.xcframework)
  target_sources(tolga_ios PRIVATE IosSmb.cpp)
  target_compile_definitions(tolga_ios PRIVATE TOLGA_SMB=1)
  message(STATUS "SMB: libsmb2")
else()
  message(STATUS "SMB: libsmb2 not built yet (scripts/build-ios-deps.sh), built without shared folders")
endif()

# curlshim first: OpenSubtitles.cpp's <curl/curl.h> is NSURLSession here (CurlShim.mm)
target_include_directories(tolga_ios PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/curlshim ${TOLGA_ROOT}/src ${TOLGA_ROOT}/include ${TOLGA_IOS_DEPS}/include ${CMAKE_BINARY_DIR}/lang)
target_link_libraries(tolga_ios PRIVATE imgui SDL3::SDL3 nlohmann_json::nlohmann_json ${TOLGA_XCFRAMEWORKS} ${TOLGA_AIRPLAY_LIB}
  "-framework UIKit" "-framework AVFoundation" "-framework AudioToolbox" "-framework CoreMedia"
  "-framework CoreVideo" "-framework VideoToolbox" "-framework CoreText" "-framework CoreGraphics"
  "-framework QuartzCore" "-framework OpenGLES" "-framework UniformTypeIdentifiers" "-framework Security" "-framework MediaPlayer" "-framework Vision" "-framework Photos" "-framework PhotosUI" "-framework StoreKit"
  iconv z)
target_compile_definitions(tolga_ios PRIVATE TOLGA_VERSION="${TOLGA_VERSION}" TOLGA_IOS=1)
set_source_files_properties(TolgaIOS.mm CurlShim.mm IosLibrary.mm PhoneShare.mm IosDownloads.mm ${TOLGA_ROOT}/src/SubtitleOcrMac.mm PROPERTIES COMPILE_OPTIONS -fobjc-arc)

# The OpenSubtitles API key built in, as the desktop app has it (opensubtitles.key in the
# repository's root, kept out of git, or -DTOLGA_OPENSUBTITLES_KEY=...)
set(TOLGA_OPENSUBTITLES_KEY "" CACHE STRING "OpenSubtitles.com API key built into the app")
set(_os_key "${TOLGA_OPENSUBTITLES_KEY}")
if(_os_key STREQUAL "" AND EXISTS "${TOLGA_ROOT}/opensubtitles.key")
  file(READ "${TOLGA_ROOT}/opensubtitles.key" _os_key)
  string(STRIP "${_os_key}" _os_key)
  set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${TOLGA_ROOT}/opensubtitles.key")
endif()
if(_os_key STREQUAL "")
  message(STATUS "OpenSubtitles: no built-in API key")
else()
  message(STATUS "OpenSubtitles: built-in API key from the build")
endif()
target_compile_definitions(tolga_ios PRIVATE TOLGA_OPENSUBTITLES_KEY="${_os_key}")
configure_file(Info.plist.in ${CMAKE_BINARY_DIR}/Info.plist @ONLY)
set_target_properties(tolga_ios PROPERTIES
  OUTPUT_NAME "Tolga"
  MACOSX_BUNDLE_INFO_PLIST ${CMAKE_BINARY_DIR}/Info.plist
  XCODE_GENERATE_SCHEME ON
  XCODE_ATTRIBUTE_PRODUCT_BUNDLE_IDENTIFIER ${TOLGA_BUNDLE_ID}
  XCODE_ATTRIBUTE_DEVELOPMENT_TEAM "${TOLGA_TEAM}"
  XCODE_ATTRIBUTE_CODE_SIGN_STYLE Automatic
  XCODE_ATTRIBUTE_CODE_SIGN_IDENTITY "Apple Development"
  XCODE_ATTRIBUTE_TARGETED_DEVICE_FAMILY "${TOLGA_DEVICE_FAMILY}"   # iPhone (1.0; on an iPad it opens as the iPhone app)
  XCODE_ATTRIBUTE_IPHONEOS_DEPLOYMENT_TARGET ${CMAKE_OSX_DEPLOYMENT_TARGET}
  XCODE_ATTRIBUTE_SUPPORTED_PLATFORMS "iphoneos iphonesimulator"
  XCODE_ATTRIBUTE_SUPPORTS_MACCATALYST NO
  XCODE_ATTRIBUTE_SKIP_INSTALL NO                           # (Archive: the app is installed into it,
  XCODE_ATTRIBUTE_INSTALL_PATH "$(LOCAL_APPS_DIR)"          #  under Products/Applications)
  XCODE_ATTRIBUTE_LD_RUNPATH_SEARCH_PATHS "@executable_path/Frameworks"
  XCODE_ATTRIBUTE_ENABLE_BITCODE NO
  # the app icon (ios-icon.svg drawn at 1024 px, in Assets.xcassets)
  RESOURCE "Assets.xcassets"
  XCODE_ATTRIBUTE_ASSETCATALOG_COMPILER_APPICON_NAME AppIcon
  # each LGPL library as its own framework inside the app (replaceable, as on the desktop)
  XCODE_EMBED_FRAMEWORKS "${TOLGA_XCFRAMEWORKS}"
  XCODE_EMBED_FRAMEWORKS_CODE_SIGN_ON_COPY ON
  XCODE_EMBED_FRAMEWORKS_REMOVE_HEADERS_ON_COPY ON
  XCODE_ATTRIBUTE_SWIFT_VERSION 5.0
  # the Live Activity's widget, inside the app (PlugIns)
  XCODE_EMBED_APP_EXTENSIONS tolga_live
  XCODE_EMBED_APP_EXTENSIONS_CODE_SIGN_ON_COPY ON
  XCODE_EMBED_APP_EXTENSIONS_REMOVE_HEADERS_ON_COPY ON)

# ---------------------------------------------------------------- the Live Activity's widget
# The computer's film on the lock screen and in the Dynamic Island, with its buttons (iOS 17).
# A widget extension of the app (app.tolga.player.live), in Swift (LiveActivity/).
configure_file(LiveActivity/Info.plist.in ${CMAKE_BINARY_DIR}/LiveInfo.plist @ONLY)
add_executable(tolga_live MACOSX_BUNDLE
  LiveActivity/TolgaLiveShared.swift
  LiveActivity/TolgaLiveWidget.swift)
set_target_properties(tolga_live PROPERTIES
  OUTPUT_NAME "TolgaLive"
  BUNDLE_EXTENSION appex
  XCODE_PRODUCT_TYPE com.apple.product-type.app-extension
  MACOSX_BUNDLE_INFO_PLIST ${CMAKE_BINARY_DIR}/LiveInfo.plist
  XCODE_ATTRIBUTE_PRODUCT_BUNDLE_IDENTIFIER ${TOLGA_BUNDLE_ID}.live
  XCODE_ATTRIBUTE_DEVELOPMENT_TEAM "${TOLGA_TEAM}"
  XCODE_ATTRIBUTE_CODE_SIGN_STYLE Automatic
  XCODE_ATTRIBUTE_CODE_SIGN_IDENTITY "Apple Development"
  XCODE_ATTRIBUTE_TARGETED_DEVICE_FAMILY "${TOLGA_DEVICE_FAMILY}"
  XCODE_ATTRIBUTE_IPHONEOS_DEPLOYMENT_TARGET 17.0
  XCODE_ATTRIBUTE_SUPPORTED_PLATFORMS "iphoneos iphonesimulator"
  XCODE_ATTRIBUTE_SWIFT_VERSION 5.0
  XCODE_ATTRIBUTE_APPLICATION_EXTENSION_API_ONLY YES
  XCODE_ATTRIBUTE_SKIP_INSTALL YES
  XCODE_ATTRIBUTE_LD_RUNPATH_SEARCH_PATHS "@executable_path/Frameworks @executable_path/../../Frameworks")
target_link_libraries(tolga_live PRIVATE "-framework WidgetKit" "-framework SwiftUI" "-framework ActivityKit" "-framework AppIntents")
add_dependencies(tolga_ios tolga_live)
