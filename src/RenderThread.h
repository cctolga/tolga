#pragma once

// Draws the window on its own thread: the video (mpv) and the controls (a copy of what ImGui
// built on the main thread), then shows it. The main thread only handles the user and the
// system and builds the controls; when the system holds it up (macOS: while its brightness /
// volume indicator fades, the main thread waited ~120 ms at a time) the video keeps going.

#include <SDL3/SDL.h>
#include <imgui.h>

#include <condition_variable>
#include <cstdint>
#include <functional>
#include <memory>
#include <algorithm>
#include <atomic>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "SphereGl.h"
#include "GlassGl.h"

class MpvPlayer;

class RenderThread {
public:
    // Stands for the seek bar's preview picture in the controls (see setThumbnail).
    static constexpr ImTextureID kThumbnail = ImTextureID(0x7f000001);
    // Stands for a sound file's cover in the music view (see setCover).
    static constexpr ImTextureID kCover = ImTextureID(0x7f000002);
    // Stands for the music view's sphere (see setSphere).
    static constexpr ImTextureID kSphere = ImTextureID(0x7f000003);
    // Stand for the home screen's pictures of the recent films: kPoster + slot (see setPoster).
    static constexpr ImTextureID kPoster = ImTextureID(0x7f001000);
    static constexpr int kPosterSlots = 64;

    using TraceFn = void (*)(const char* fmt, ...);

    // Takes the OpenGL context over (the main thread must not have it current any more) and
    // sets up mpv's and ImGui's drawing there. Waits until that is done; false (with `error`)
    // if it failed.
    bool start(SDL_Window* window, SDL_GLContext gl, MpvPlayer& player, const char* glslVersion,
               int swapInterval, TraceFn trace, std::string& error);
    // Frees everything on the render thread and ends it (before ImGui and mpv are shut down).
    void stop();

    // Main thread, after ImGui::Render(): the controls as they are now, drawn over the video
    // (`video`: there is a video to draw) on the next frame.
    void submit(ImDrawData* dd, int fbw, int fbh, bool video, bool roundCorners, float pixelsPerPoint);
    // Main thread: waits (at most `ms`) until the controls last submitted are on the screen.
    bool waitShown(int ms);
    // The seek bar's preview picture (RGBA), shown where the controls use kThumbnail.
    void setThumbnail(int w, int h, const std::vector<uint8_t>& rgba);
    // The cover (RGBA; empty: none), shown where the controls use kCover. Waits for the render thread.
    void setCover(int w, int h, const std::vector<uint8_t>& rgba);
    // A home screen picture (RGBA) in its slot, shown where the controls use kPoster + slot.
    // Waits for the render thread.
    void setPoster(int slot, int w, int h, const std::vector<uint8_t>& rgba);
    // The music view's sphere (RGBA, straight alpha), drawn anew about 30 times a second and
    // shown where the controls use kSphere. Doesn't wait: uploaded with the next frame.
    void setSphere(int w, int h, const std::vector<uint8_t>& rgba);
    // The sphere on the GPU (see SphereGl): ready after start() on OpenGL 3 and newer. Then
    // the controls put sphereCallback into their draw list (and ImGui's ResetRenderState after
    // it), and send the sphere's place and movement for each frame here; a change redraws.
    bool sphereOnGpu() const { return m_sphereGpuOk; }
    const std::string& sphereGpuError() const { return m_sphereGpuWhy; }  // why not (set by start())
    void setSphereParams(const SphereParams& p);
    static void sphereCallback(const ImDrawList*, const ImDrawCmd* cmd);
    // The glass behind the control bar, the panels and menus (see GlassGl): ready after start()
    // on OpenGL 3 and newer. The overlay puts glassCallback into a window's draw list with the
    // window's rectangle as the command's clip rectangle and glassData(...) as its data
    // (ResetRenderState after it).
    bool glassOnGpu() const { return m_glassOk; }
    float glassLuminance() const { return m_glassGl.luminance(); }  // (any thread; -1: not yet)
    bool glassSettling() const { return m_glassGl.settling(); }       // (any thread: draw again soon)
    // with no video, the background starts see-through (macOS: the idle screen's window)
    void setSeeThrough(bool on) { m_seeThrough = on; }
    static void glassCallback(const ImDrawList*, const ImDrawCmd* cmd);
    // packed into the pointer itself: alpha (thousandths + 1), light, thick, measure, slot, radius
    static void* glassData(float alpha, bool light, float radius, int slot, bool thick, bool measure) {
        const uint64_t a = uint64_t(std::clamp(int(alpha * 1000.0f), 0, 1000) + 1);
        const uint64_t r = uint64_t(std::clamp(int(radius + 0.5f), 0, 255));
        return reinterpret_cast<void*>(uintptr_t(a | (light ? 1u << 11 : 0) | (thick ? 1u << 12 : 0) |
                                                 (measure ? 1u << 13 : 0) | (uint64_t(slot & 7) << 14) | (r << 17)));
    }

    // mpv has a frame to draw (any thread).
    void wakeVideo();

private:
    struct List {
        std::vector<ImDrawCmd> cmds;
        std::vector<ImDrawVert> vtx;
        std::vector<ImDrawIdx> idx;
        ImDrawListFlags flags = 0;
    };
    struct Frame {
        int fbw = 0, fbh = 0;
        bool video = false, roundCorners = false;
        float pixelsPerPoint = 1;
        ImVec2 displayPos, displaySize, fbScale;
        int totalVtx = 0, totalIdx = 0;
        uint64_t serial = 0;
        std::vector<List> lists;
        bool sameAs(const Frame& o) const;
    };

    void run();
    void draw(const Frame& f, bool newVideoFrame);
    void drawContent(const Frame& f, int fbo, int w, int h);  // video and controls into `fbo`
    // runs `job` on the render thread and waits for it
    void runThere(const std::function<void()>& job);

    SDL_Window* m_window = nullptr;
    SDL_GLContext m_gl = nullptr;
    bool m_metal = false;  // macOS: shown through Metal (macMetalAttach)
    MpvPlayer* m_player = nullptr;
    TraceFn m_trace = nullptr;
    std::thread m_thread;

    std::mutex m_mutex;
    std::condition_variable m_cv, m_done;
    bool m_quit = false;
    bool m_videoWake = false;
    std::unique_ptr<Frame> m_next;     // the newest controls, not drawn yet
    std::unique_ptr<Frame> m_lastSent; // (main thread) to skip sending the same controls again
    std::function<void()> m_job;       // runThere()
    uint64_t m_jobSerial = 0, m_jobDone = 0;
    uint64_t m_frameSerial = 0, m_frameDrawn = 0;  // controls sent / drawn (submit waits on a new size)
    // the preview picture waiting to be uploaded
    bool m_thumbNew = false;
    int m_thumbW = 0, m_thumbH = 0;
    std::vector<uint8_t> m_thumbPixels;
    // the sphere's picture waiting to be uploaded
    bool m_sphereNew = false;
    int m_sphereW = 0, m_sphereH = 0;
    std::vector<uint8_t> m_spherePixels;
    // the sphere on the GPU: its newest place and movement
    bool m_sphereParamsNew = false;
    SphereParams m_sphereParams;
    std::atomic<bool> m_sphereGpuOk{false};
    GlassGl m_glassGl;
    std::atomic<bool> m_glassOk{false};
    struct GlassCmd { RenderThread* self; float alpha, radius; bool light, thick, measure; int slot; };
    std::vector<GlassCmd> m_glassCmds;
    std::atomic<bool> m_seeThrough{false};  // (drawContent: what glassCallback gets, per command)
    std::string m_sphereGpuWhy;

    // render thread only
    std::unique_ptr<Frame> m_current;
    unsigned m_thumbTex = 0;
    unsigned m_coverTex = 0;
    unsigned m_posterTex[kPosterSlots] = {};
    unsigned m_sphereTex = 0;
    SphereGl m_sphereGl;
    SphereParams m_sphereDraw;          // the parameters the frame being drawn uses
    const Frame* m_drawing = nullptr;  // (for sphereCallback: the frame's display)
    int m_sphereTexW = 0, m_sphereTexH = 0;
    std::vector<uint8_t> m_sphereUpload;  // (swapped with m_spherePixels: both keep their memory)
    uint64_t m_lastVideoAt = 0;  // ms, when the last video frame came
    bool m_closing = false;      // stop() freed what draws: the loop ends
};
