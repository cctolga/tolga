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

# ---------------------------------------------------------------- the app
file(GLOB TOLGA_XCFRAMEWORKS LIST_DIRECTORIES true ${TOLGA_IOS_DEPS}/xcframeworks/*.xcframework)
add_executable(tolga_ios MACOSX_BUNDLE
  TolgaIOS.mm
  ${TOLGA_ROOT}/src/MpvPlayer.cpp
  ${TOLGA_ROOT}/src/I18n.cpp)
target_include_directories(tolga_ios PRIVATE ${TOLGA_ROOT}/src ${TOLGA_IOS_DEPS}/include ${CMAKE_BINARY_DIR}/lang)
target_link_libraries(tolga_ios PRIVATE imgui SDL3::SDL3 nlohmann_json::nlohmann_json ${TOLGA_XCFRAMEWORKS}
  "-framework UIKit" "-framework AVFoundation" "-framework AudioToolbox" "-framework CoreMedia"
  "-framework CoreVideo" "-framework VideoToolbox" "-framework CoreText" "-framework CoreGraphics"
  "-framework QuartzCore" "-framework OpenGLES" "-framework UniformTypeIdentifiers" "-framework Security"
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
  # each LGPL library as its own framework inside the app (replaceable, as on the desktop)
  XCODE_EMBED_FRAMEWORKS "${TOLGA_XCFRAMEWORKS}"
  XCODE_EMBED_FRAMEWORKS_CODE_SIGN_ON_COPY ON
  XCODE_EMBED_FRAMEWORKS_REMOVE_HEADERS_ON_COPY ON)
