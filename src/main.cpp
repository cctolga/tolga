// Tolga — a small, good-looking video player. Entry point only; the app lives in App::run.
#include "App.h"

#include <SDL3/SDL.h>
#include <SDL3/SDL_main.h>  // WinMain -> main, with UTF-8 arguments

int main(int argc, char** argv) {
    App app;
    return app.run(argc, argv);
}
