#pragma once

#include "tolga/AirPlayApi.h"
#include "MpvPlayer.h"
#include "Overlay.h"
#include "RenderThread.h"
#include "OpenSubtitles.h"
#include "Updater.h"
#include "SubtitleOcr.h"
#include "DurationCache.h"
#include "Thumbnailer.h"
#include "RecentFiles.h"
#include "ResumePositions.h"
#include "VideoSettings.h"
#include "Dlna.h"
#include "RemoteServer.h"

#include <SDL3/SDL.h>
#include <memory>
#include <string>

// The whole player: window, playback, casting and the UI event loop. main() constructs one and
// calls run(). The long-lived subsystems and window are members; the rest of run()'s state is
// still local for now and moves to members as the loop is split into methods.
struct App {
    explicit App(std::string configDir);
    int run(int argc, char** argv);

    std::string configDir;
    MpvPlayer player;
    Overlay overlay;
    RenderThread renderer;
    std::unique_ptr<AirPlay> airplay;
    bool hasAirPlay = false;
    std::string audioApplied;
    SDL_Window* window = nullptr;
    SDL_GLContext gl = nullptr;
    OpenSubtitles online;
    Updater updater;
    Dlna dlna;
    RecentFiles recent;
    ResumePositions positions;
    VideoSettings videoSettings;
    DurationCache durations;
    Thumbnailer thumbnails;
    SubtitleOcr subtitleOcr;
    RemoteServer remote;
};
