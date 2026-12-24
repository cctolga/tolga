#pragma once

// Shared internals for the App translation units (App.cpp, AppCast.cpp, AppFrame.cpp):
// globals, the wake thread, small free helpers. Each App_*.cpp does `using namespace appint;`.

#include "tolga/AirPlayApi.h"
#include "MpvPlayer.h"
#include "Overlay.h"
#include "RenderThread.h"
#include "I18n.h"
#include "MacWindow.h"

#include <SDL3/SDL.h>
#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <functional>
#include <map>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace appint {

// the music screen's sphere: ms between two of its frames (App.cpp; TOLGA_SPHERE_FPS)
int sphereFrameMs();

extern FILE* g_trace;
extern Uint64 g_traceStart;
extern Uint32 g_wakeEvent, g_aboutEvent, g_mediaEvent, g_openEvent;
extern std::atomic<uint64_t> g_coverGen, g_coverShown;
extern std::mutex g_musicCoverMutex;
extern std::function<void(int, double)> g_mediaHandler;
extern std::map<std::string, std::string> g_castUrlFor;
// A page's HLS video (the loaded path) -> its HLS sound, for TVs other than an Apple TV
extern std::map<std::string, std::string> g_pageAudioFor;

struct MusicCover { std::string forPath, file, codec; std::string askedFor; bool answered = false; };
extern MusicCover g_musicCover;

class NoAirPlay final : public AirPlay {
public:
    void start() override {}
    void refresh() override {}
    std::vector<AirPlayTarget> devices() const override { return {}; }
    bool searching() const override { return false; }
    bool canCast(const std::string&, const std::vector<CastTrack>&, std::string& reason) const override {
        reason = T("AirPlay is part of the official Tolga Player app.");
        return false;
    }
    void startCast(const std::string&, const std::string&, double, double, const std::vector<CastTrack>&,
                   double) override {}
    double stopCast() override { return 0.0; }
    void submitPin(const std::string&) override {}
    void setPaused(bool) override {}
    void seek(double) override {}
    void selectAudio(int64_t) override {}
    void selectSubtitle(int64_t) override {}
    void setVolume(double) override {}
    CastStatus status() const override { return {}; }
    LicenseInfo license() const override { return {}; }
    bool castingAllowed() const override { return false; }
    bool activate(const std::string&, std::string& error) override {
        error = T("This build has no AirPlay.");
        return false;
    }
    void setStorePurchase(bool) override {}
    void shutdown() override {}
};

class Waker {
public:
    void start() { m_thread = std::thread([this] { run(); }); }
    void stop() {
        if (!m_thread.joinable()) return;
        {
            std::lock_guard<std::mutex> lock(m_mutex);
            m_quit = true;
        }
        m_cv.notify_one();
        if (m_thread.joinable()) m_thread.join();
    }
    ~Waker() { stop(); }
    void wake() {
        if (m_pending.exchange(true)) return;  // a wake-up is already on its way
        { std::lock_guard<std::mutex> lock(m_mutex); }  // the thread is waiting or will see the flag
        m_cv.notify_one();
    }

private:
    void run() {
        std::unique_lock<std::mutex> lock(m_mutex);
        while (!m_quit) {
            m_cv.wait(lock, [this] { return m_quit || m_pending.load(); });
            if (m_quit) break;
            m_pending = false;  // cleared first: a wake during the push sends another event
            lock.unlock();
            SDL_Event e{};
            e.type = g_wakeEvent;
            SDL_PushEvent(&e);
            macWakeMain();  // (macOS: the main thread waits in its run loop, see macWaitForEvents)
            lock.lock();
        }
    }
    std::thread m_thread;
    std::mutex m_mutex;
    std::condition_variable m_cv;
    std::atomic<bool> m_pending{false};
    bool m_quit = false;
};
extern Waker& g_waker;

void trace(const char* fmt, ...);
std::string oldGraphicsMessage();
std::string readTextFile(const std::string& path);
bool SDLCALL liveResizeWatch(void* userdata, SDL_Event* event);
void pushWake();
void onFileDialog(void* kind, const char* const* files, int);
bool musicCoverPending(const PlayerState& st);
void addEmbeddedLyrics(MpvPlayer& player, const PlayerState& st);
std::vector<CastTrack> castTracksOf(const PlayerState& st);
void showSubtitleDialog(SDL_Window* window);
// "Save As" for a subtitle downloaded from OpenSubtitles: `file` is the copy kept in the config
// folder, `suggested` the path offered (beside the video, "" for none). Done with a toast.
void showSaveSubtitleDialog(SDL_Window* window, const std::string& file, const std::string& suggested);
void showOpenDialog(SDL_Window* window, bool add = false, const char* folder = nullptr);
float uiScale(SDL_Window* window);
void fitWindowToVideo(SDL_Window* window, int vw, int vh);
void updateNextEpisodeCard(MpvPlayer& player, Overlay& overlay, const CastStatus& castStatus,
                           const std::string& castPath, const std::string& nextCancelledFor,
                           int& nextShown, int& redrawFrames);
void updateMusicGlow(MpvPlayer& player, Overlay& overlay, RenderThread& renderer, const CastStatus& castStatus);

}  // namespace appint
