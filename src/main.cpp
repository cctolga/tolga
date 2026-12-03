// Tolga — a small, good-looking video player. Entry point only; the app lives in App::run.
#include "App.h"

#include <SDL3/SDL.h>
#include <SDL3/SDL_main.h>  // WinMain -> main, with UTF-8 arguments
#include <curl/curl.h>
#include <cstdio>
#include <string>

int main(int argc, char** argv) {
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
