// Tolga — a small, good-looking video player. Entry point only; the app lives in App::run.
#include "App.h"

#include <SDL3/SDL.h>
#include <SDL3/SDL_main.h>  // WinMain -> main, with UTF-8 arguments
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
    App app(configDir);
    return app.run(argc, argv);
}
