// Tolga — a small, good-looking video player. Entry point only; the app lives in App::run.
#include "App.h"

#include <SDL3/SDL.h>
#include <SDL3/SDL_main.h>  // WinMain -> main, with UTF-8 arguments
#include <curl/curl.h>
#include <cstdio>
#include <cstdlib>
#include <string>

int main(int argc, char** argv) {
#ifdef _WIN32
    // Windows: a windowed program has nowhere to print; TOLGA_LOG=<file> (or TOLGA_TRACE=1:
    // %USERPROFILE%\tolga-stderr.log) sends what it prints there; TOLGA_TRACE also writes %TEMP%\tolga-trace.log
    {
        const char* file = std::getenv("TOLGA_LOG");
        std::string path = file && *file ? file : "";
        if (path.empty() && std::getenv("TOLGA_TRACE") && std::getenv("USERPROFILE"))
            path = std::string(std::getenv("USERPROFILE")) + "\\tolga-stderr.log";
        if (!path.empty() && std::freopen(path.c_str(), "w", stderr)) setvbuf(stderr, nullptr, _IONBF, 0);
    }
#endif
    SDL_SetAppMetadata("Tolga Player", TOLGA_VERSION, "app.tolga.player");
    if (!SDL_Init(SDL_INIT_VIDEO)) {
        std::fprintf(stderr, "SDL_Init failed: %s\n", SDL_GetError());
        return 1;
    }
    std::string configDir;
    if (char* pref = SDL_GetPrefPath("", "Tolga")) {
        configDir = pref;
        SDL_free(pref);
    }
    curl_global_init(CURL_GLOBAL_DEFAULT);  // once, before any subsystem uses libcurl
    App app(configDir);
    const int rc = app.run(argc, argv);
    curl_global_cleanup();
    return rc;
}
