# Tests of the parts that work without a window or a player: the phone remote's server, the
# phone's link to the computer, and the updater's check of a download. Their own project, so
# they build without SDL, mpv or FFmpeg (CI: .github/workflows/tests.yml).
#
#   cmake -S tests -B build-tests && cmake --build build-tests && ctest --test-dir build-tests --output-on-failure
cmake_minimum_required(VERSION 3.20)
project(tolga_tests C CXX)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

include(FetchContent)
FetchContent_Declare(json
  URL https://github.com/nlohmann/json/releases/download/v3.12.0/json.tar.xz
  DOWNLOAD_EXTRACT_TIMESTAMP TRUE)
FetchContent_MakeAvailable(json)
find_package(Threads REQUIRED)

set(ROOT ${CMAKE_CURRENT_SOURCE_DIR}/..)
enable_testing()

add_library(monocypher STATIC ${ROOT}/third_party/monocypher/monocypher.c
                              ${ROOT}/third_party/monocypher/monocypher-ed25519.c)
target_include_directories(monocypher PUBLIC ${ROOT}/third_party/monocypher)

add_library(tolga_net STATIC ${ROOT}/src/RemoteServer.cpp ${ROOT}/src/LinkClient.cpp)
target_include_directories(tolga_net PUBLIC ${ROOT}/src ${ROOT}/include ${ROOT}/third_party/mdns)
target_link_libraries(tolga_net PUBLIC nlohmann_json::nlohmann_json Threads::Threads)

add_executable(test_remote test_remote.cpp)
target_link_libraries(test_remote tolga_net)
add_test(NAME remote COMMAND test_remote)

add_executable(test_link test_link.cpp)
target_link_libraries(test_link tolga_net)
add_test(NAME link COMMAND test_link)
set_tests_properties(link PROPERTIES TIMEOUT 120)

add_executable(test_releasecheck test_releasecheck.cpp ${ROOT}/src/ReleaseCheck.cpp)
target_include_directories(test_releasecheck PRIVATE ${ROOT}/src)
target_link_libraries(test_releasecheck monocypher)
add_test(NAME releasecheck COMMAND test_releasecheck)
