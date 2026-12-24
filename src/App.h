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
#include "LinkHost.h"
#include "PlayStyle.h"
#include "PosterMaker.h"
#include "RecentFiles.h"
#include "ResumePositions.h"
#include "VideoSettings.h"
#include "Dlna.h"
#include "RemoteServer.h"
#include "LinkClient.h"
#include <array>
#include <atomic>
#include <deque>
#include "DefaultApp.h"
#include "MediaUtils.h"

#include <SDL3/SDL.h>
#include <atomic>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <vector>

// A page's two streams being packaged into one HLS for the Apple TV (on a worker thread).
struct PageStreams {
    std::mutex m;
    bool done = false;
    std::string page, title, video, audio, error;
    std::string manifest;  // the page's HLS (picture and sound together): what the Apple TV is sent
    bool hls = false;      // video and audio are HLS playlists (other TVs get them packaged)
};

// Whether the open video can go to an Apple TV, worked out on a worker thread.
struct CastCheck { std::mutex m; std::string key, reason; bool done = false; std::atomic<int> running{0}; };

// The next files in a folder being listed on a worker thread.
struct FolderJob { std::mutex m; std::string path; std::vector<std::string> files; bool done = false; };

// The whole player: window, playback, casting and the UI event loop. main() constructs one and
// calls run(). The long-lived subsystems, the window and the loop's own state live as members;
// run() still holds the body for now and is split into methods in a later phase.
struct App {
    explicit App(std::string configDir);
    std::optional<int> init(int argc, char** argv);
    int run(int argc, char** argv);

    // helpers lifted out of run() (former in-loop lambdas)
    void followAudioDevice(const PlayerState& st, bool force);
    // mpv drops the audio track when the sound device fails (a Mac's lid closed with the TV on
    // HDMI: the device goes away while asleep); the track the user had is selected again.
    void keepAudioTrack(const PlayerState& st);
    void applySubStyle();
    void startCast(const std::string& deviceId, double startAt = -1.0);
    void updateTextVersions(const PlayerState& st);
    int64_t loadedTextVersion(const PlayerState& st, int64_t fromTrack);
    void addTextSubtitle(const std::string& srt, int64_t fromTrack);
    void stopCast(bool resume);
    bool castActive();
    void applyRemote();
    void holdWhileCasting();
    void leavePip();
    void toggleFullscreen();
    // macOS: its full screen animation starts (true) / has ended (false); see Overlay::setTransition
    void fullscreenTransition(bool starting);
    // the sleep timer (Overlay::kSleepMinutes): when it pauses (SDL_GetTicks; 0 = at the end of the video)
    int sleepChoice = 0;
    uint64_t sleepAt = 0;
    void sleepTimerTick();
    // the window's size and place before full screen, given back after it (macOS: SDL made it the
    // title bar's height, 32 points, smaller each time, and narrower with it by the video's shape)
    // Noted while the window is a window and settled (when the full screen animation starts, SDL
    // already gives the screen's size); not for half a second after leaving full screen.
    int windowedX = 0, windowedY = 0, windowedW = 0, windowedH = 0;
    uint64_t windowedNoteAfter = 0;  // (SDL_GetTicks)
    void togglePip();
    OverlayActions drawFrame();
    void artworkAt(double at);
    void openUrlDialog();
    void openUrl(std::string url);
    void connectShare(std::string u);
    void takeScreenshot();
    void perFrameUpdates();
    void applyActions(const OverlayActions& act, const PlayerState& st);
    bool handleEvent(const SDL_Event& e);

    // --- long-lived subsystems and the window (built in the constructor / run) ---
    std::string configDir;
    MpvPlayer player;
    Overlay overlay;
    RenderThread renderer;
    std::unique_ptr<AirPlay> airplay;
    bool hasAirPlay = false;
    std::string audioApplied;
    int64_t audioKept = 0;        // the audio track playing (-1: the user picked none, 0: not known)
    std::string audioKeptFor;     // ... in this file
    Uint64 audioRetryAt = 0;      // when to select it again (0: nothing dropped)
    int audioRetries = 0;
    Uint64 audioListedSince = 0;  // since when the picked sound device is listed (0: it isn't)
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
    tolgalink::Advertiser linkAdvertiser;   // the remote's server on the home network (Bonjour), for the app
    // Tolga Player on the user's phones (docs/ecosystem.md): a phone tells this computer where it
    // is ("phone"), and its videos and music are listed in Network and played from it
    std::unique_ptr<LinkClient> phones;
    std::map<std::string, Uint64> phoneOffered;   // a phone's address it offered: when it was asked who it is
    std::string linkStartPath;        // a film sent over from a phone (its address here): where it goes on
    double linkStartAt = -1.0;
    std::unique_ptr<PosterMaker> posterMaker;   // the films' pictures for the phones' lists
    bool startPosterMaker();
    PendingStyle pendingStyle;    // how a film handed over from a phone played there (applied once it is loaded)
    std::string styleForPhones(const PlayerState& st);   // how it plays here, for a phone taking it over
    std::string phonesToldPath;   // the file the phones were told plays here (they become its remote)
    std::string phoneStreamId, phoneStreamKey;   // one of a phone's files playing here (where it is goes back to it)
    double phoneStreamPos = -1.0, phoneStreamDur = -1.0;
    Uint64 phoneReportAt = 0;
    void tickPhones(const OverlayActions& act);   // (AppCast.cpp)
    // The home screen (AppCast.cpp): a picture of each film played (where it was left, every
    // minute while it plays; <config>/posters/), on the GPU in RenderThread's poster slots when shown
    struct PosterShared {
        std::mutex mutex;
        std::vector<std::string> done;   // pictures made since (read again)
        std::atomic<bool> busy{false};
    };
    std::shared_ptr<PosterShared> posterShared = std::make_shared<PosterShared>();
    // a phone's films' pictures (GET poster/<key> of it), by "phone:<id>:<key>": 1 asked, 2 here,
    // 3 none, 4 asked again at phonePosterAgain; fetched one at a time
    std::map<std::string, int> phonePosterState;
    std::map<std::string, Uint64> phonePosterAgain;
    std::deque<std::pair<std::string, std::string>> phonePosterQueue;   // id, key
    std::atomic<bool> phonePosterBusy{false};
    std::shared_ptr<std::pair<std::string, int>> phonePosterResult;   // (its answer; under posterShared->mutex)
    std::string posterFor;
    Uint64 posterAt = 0;
    std::map<std::string, std::array<int, 3>> posterSlots;   // path: slot, width, height (slot -1: none)
    std::map<std::string, Uint64> posterMissingAt;
    std::vector<std::string> posterSlotOf = std::vector<std::string>(RenderThread::kPosterSlots);
    int posterNext = 0;
    void tickPosters();
    Overlay::HomeView homeView();

    // --- casting state ---
    std::vector<AirPlayTarget> airplayDevices;
    std::string castTarget;     // selected AirPlay device ID, empty = this computer
    std::string castBlocked;    // why the open video can't be sent to an Apple TV ("" = it can)
    std::string castCheckKey;   // file + track count castBlocked was worked out for
    std::shared_ptr<CastCheck> castCheck = std::make_shared<CastCheck>();
    LicenseInfo licenseInfo;
    int licenseShared = -1;   // (the license state the phone remote was last given the key for)
    std::string licenseError;
    std::string castPath;       // the file the TV was given (its position is the TV's)
    std::string castAfterLoad;
    Uint64 castAfterLoadSince = 0;
    double castAfterLoadFrom = -1;  // where the TV resumes a file opened while casting
    uint64_t castTrackHoldUntil = 0;
    CastStatus castStatus;
    CastStatus::Phase lastCastPhase = CastStatus::Phase::Idle;
    std::string lastCastNotice;
    uint64_t lastCastRedraw = 0;
    std::string castTrackSig;
    double pendingSubDelay = 0.0;
    uint64_t subDelayChangedAt = 0;
    int64_t castSentAudio = -1, castSentSub = -1;
    uint64_t castSeenSerial = 0;
    int64_t castWantAudio = -1;        // the sound picked here, held on the TV for a moment after
    uint64_t castWantAudioUntil = 0;   // the start (the Apple TV may switch to its own language)
    Uint64 castMirrorUntil = 0;        // a selection from the TV is being applied here

    // --- online subtitles, OCR, video-settings restore ---
    OpenSubtitlesStatus onlineStatus;
    OpenSubtitlesSettings onlineSettings = online.settings();
    struct {
        std::string path;   // being restored ("" = done)
        VideoSetup setup;
        bool remembered = false, basicsDone = false, subAdded = false, secondaryAdded = false;
        Uint64 until = 0, lastTry = 0;
    } restore;
    Uint64 noteSettingsFrom = 0, lastNoted = 0;
    std::string settingsOf;
    // (forced: a download a phone picked from the results of its search: how it goes is told to it)
    struct { std::string doneFor; bool searching = false, downloading = false, forced = false; uint64_t serial = 0; Uint64 since = 0; } autoSubs;
    // a phone's "Search Online..." through this computer: for which video, the results it was sent
    struct { std::string path; uint64_t serial = 0; bool searching = false; } phoneSubs;
    int ocrPartialSeen = 0;        // the first part of a conversion already added
    std::string ocrPartialShown;   // ... its file (a later part replaces it)
    std::map<int64_t, std::string> textVersions;
    std::string textVersionsKey;

    // --- the default-app offer, media servers, remote ---
    const bool defaultAvailable = defaultapp::available();
    bool offerDefault = defaultAvailable && !defaultapp::isDefault();
    std::string defaultNote;
    std::string remoteProblem;
    std::map<std::string, float> watched;  // how far each file was watched this session (0..1)

    // --- playlist / folder / next-up ---
    bool folderNext = false;
    std::string nextCancelledFor;
    int nextShown = -1;   // the seconds the card shows (-1: no card)
    int idleDrops = 0;    // files dropped (or opened from Finder) while nothing was playing
    std::shared_ptr<FolderJob> folderJob;
    LastPlaylist lastPlaylist;
    std::shared_ptr<PageStreams> pageJob;
    std::string pendingShare;        // the folder it will appear as, once connected
    Uint64 pendingShareSince = 0;

    // --- window / loop bookkeeping ---
    bool running = true;
    Uint64 quitAskedAt = 0;   // (SDL_GetTicks when quitting was asked for: [quit] in the log)
    bool fullscreen = false;
    int redrawFrames = 2;
    int fittedW = 0, fittedH = 0;   // video size the window was last fitted to
    int subPos = 100;               // current mpv sub-pos
    bool fullscreenOnRelease = false;  // a double-click on the video: toggled when the button comes up
    struct { bool armed = false, moving = false; float mouseX = 0, mouseY = 0; int winX = 0, winY = 0; } winDrag;
    struct { bool on = false; int x = 0, y = 0, w = 0, h = 0; } pip;
    int artIndex = -1;
    std::function<void()> liveDraw;
    Uint64 lastIter = 0;
    Uint64 tAfterDraw = 0;
};
