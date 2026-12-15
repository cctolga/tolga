# Tolga Player for iPhone and iPad: makes an Xcode project.
#
#   scripts/build-ios-deps.sh                     (once: libmpv, FFmpeg... as frameworks)
#   cmake -S ios -B build-ios -G Xcode -DTOLGA_TEAM=<your Team ID>
#   open build-ios/TolgaIOS.xcodeproj             (pick your iPhone or a simulator, then Run)
#
# The Team ID is on developer.apple.com > Account > Membership (10 letters/digits).
cmake_minimum_required(VERSION 3.28)   # links and embeds .xcframework folders

set(CMAKE_SYSTEM_NAME iOS)
set(CMAKE_OSX_DEPLOYMENT_TARGET 16.0 CACHE STRING "")
set(CMAKE_OSX_ARCHITECTURES arm64 CACHE STRING "")
set(CMAKE_OSX_SYSROOT iphoneos CACHE STRING "")

# the version is the desktop app's
file(STRINGS ${CMAKE_CURRENT_SOURCE_DIR}/../CMakeLists.txt _proj REGEX "^project\\(Tolga VERSION")
string(REGEX REPLACE ".*VERSION ([0-9.]+).*" "\\1" TOLGA_VERSION "${_proj}")
project(TolgaIOS VERSION ${TOLGA_VERSION} LANGUAGES C CXX OBJC OBJCXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
get_filename_component(TOLGA_ROOT ${CMAKE_CURRENT_SOURCE_DIR}/.. ABSOLUTE)
set(TOLGA_IOS_DEPS ${TOLGA_ROOT}/deps/ios)
set(TOLGA_TEAM "" CACHE STRING "Apple Developer Team ID, for signing")
set(TOLGA_BUNDLE_ID "app.tolga.player" CACHE STRING "The app's bundle identifier")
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
set(_lang_inc "")
foreach(_f ${_lang_files})
  get_filename_component(_code ${_f} NAME_WE)
  file(READ ${_f} _json)
  string(APPEND _lang_inc "    {\"${_code}\", R\"TOLGALANG(${_json})TOLGALANG\"},\n")
endforeach()
file(WRITE ${CMAKE_BINARY_DIR}/lang/Languages.inc.new "${_lang_inc}")
configure_file(${CMAKE_BINARY_DIR}/lang/Languages.inc.new ${CMAKE_BINARY_DIR}/lang/Languages.inc COPYONLY)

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
  ${TOLGA_AIRPLAY_NONE})
target_include_directories(tolga_ios PRIVATE ${TOLGA_ROOT}/src ${TOLGA_ROOT}/include ${TOLGA_IOS_DEPS}/include ${CMAKE_BINARY_DIR}/lang)
target_link_libraries(tolga_ios PRIVATE imgui SDL3::SDL3 nlohmann_json::nlohmann_json ${TOLGA_XCFRAMEWORKS} ${TOLGA_AIRPLAY_LIB}
  "-framework UIKit" "-framework AVFoundation" "-framework AudioToolbox" "-framework CoreMedia"
  "-framework CoreVideo" "-framework VideoToolbox" "-framework CoreText" "-framework CoreGraphics"
  "-framework QuartzCore" "-framework OpenGLES" "-framework UniformTypeIdentifiers" "-framework Security" "-framework MediaPlayer"
  iconv z)
target_compile_definitions(tolga_ios PRIVATE TOLGA_VERSION="${TOLGA_VERSION}" GLES_SILENCE_DEPRECATION)
set_source_files_properties(TolgaIOS.mm PROPERTIES COMPILE_OPTIONS -fobjc-arc)
configure_file(Info.plist.in ${CMAKE_BINARY_DIR}/Info.plist @ONLY)
set_target_properties(tolga_ios PROPERTIES
  OUTPUT_NAME "Tolga"
  MACOSX_BUNDLE_INFO_PLIST ${CMAKE_BINARY_DIR}/Info.plist
  XCODE_GENERATE_SCHEME ON
  XCODE_ATTRIBUTE_PRODUCT_BUNDLE_IDENTIFIER ${TOLGA_BUNDLE_ID}
  XCODE_ATTRIBUTE_DEVELOPMENT_TEAM "${TOLGA_TEAM}"
  XCODE_ATTRIBUTE_CODE_SIGN_STYLE Automatic
  XCODE_ATTRIBUTE_CODE_SIGN_IDENTITY "Apple Development"
  XCODE_ATTRIBUTE_TARGETED_DEVICE_FAMILY "1,2"              # iPhone and iPad
  XCODE_ATTRIBUTE_IPHONEOS_DEPLOYMENT_TARGET ${CMAKE_OSX_DEPLOYMENT_TARGET}
  XCODE_ATTRIBUTE_SUPPORTED_PLATFORMS "iphoneos iphonesimulator"
  XCODE_ATTRIBUTE_SUPPORTS_MACCATALYST NO
  XCODE_ATTRIBUTE_LD_RUNPATH_SEARCH_PATHS "@executable_path/Frameworks"
  XCODE_ATTRIBUTE_ENABLE_BITCODE NO
  # the app icon (ios-icon.svg drawn at 1024 px, in Assets.xcassets)
  RESOURCE "Assets.xcassets"
  XCODE_ATTRIBUTE_ASSETCATALOG_COMPILER_APPICON_NAME AppIcon
  # each LGPL library as its own framework inside the app (replaceable, as on the desktop)
  XCODE_EMBED_FRAMEWORKS "${TOLGA_XCFRAMEWORKS}"
  XCODE_EMBED_FRAMEWORKS_CODE_SIGN_ON_COPY ON
  XCODE_EMBED_FRAMEWORKS_REMOVE_HEADERS_ON_COPY ON)
