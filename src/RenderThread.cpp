#include "RenderThread.h"

#include "MacWindow.h"
#include "MpvPlayer.h"
#include "WindowChrome.h"

#include <SDL3/SDL_opengl.h>
#include <imgui_impl_opengl3.h>

#include <chrono>
#include <cstdio>
#include <cstring>

namespace {

void* getProcAddress(void*, const char* name) { return reinterpret_cast<void*>(SDL_GL_GetProcAddress(name)); }

// (not in every system's OpenGL library: Windows has only OpenGL 1.1 there)
using BindFramebufferFn = void (*)(unsigned target, unsigned framebuffer);
BindFramebufferFn g_bindFramebuffer = nullptr;

template <class T>
bool sameBytes(const std::vector<T>& a, const std::vector<T>& b) {
    return a.size() == b.size() && (a.empty() || std::memcmp(a.data(), b.data(), a.size() * sizeof(T)) == 0);
}

// a vector seen as an ImVector, without copying (detach() before the ImVector goes away)
template <class T>
void borrow(ImVector<T>& v, std::vector<T>& from) {
    v.Data = from.data();
    v.Size = v.Capacity = int(from.size());
}
template <class T>
void detach(ImVector<T>& v) {
    v.Data = nullptr;
    v.Size = v.Capacity = 0;
}

}  // namespace

bool RenderThread::Frame::sameAs(const Frame& o) const {
    if (fbw != o.fbw || fbh != o.fbh || video != o.video || roundCorners != o.roundCorners ||
        pixelsPerPoint != o.pixelsPerPoint || displayPos.x != o.displayPos.x || displayPos.y != o.displayPos.y ||
        displaySize.x != o.displaySize.x || displaySize.y != o.displaySize.y || fbScale.x != o.fbScale.x ||
        fbScale.y != o.fbScale.y || lists.size() != o.lists.size())
        return false;
    for (size_t i = 0; i < lists.size(); ++i) {
        const List& a = lists[i];
        const List& b = o.lists[i];
        if (a.flags != b.flags || a.cmds.size() != b.cmds.size() || !sameBytes(a.vtx, b.vtx) || !sameBytes(a.idx, b.idx))
            return false;
        for (size_t c = 0; c < a.cmds.size(); ++c) {
            const ImDrawCmd& x = a.cmds[c];
            const ImDrawCmd& y = b.cmds[c];
            if (x.ClipRect.x != y.ClipRect.x || x.ClipRect.y != y.ClipRect.y || x.ClipRect.z != y.ClipRect.z ||
                x.ClipRect.w != y.ClipRect.w || x.TexRef._TexID != y.TexRef._TexID || x.VtxOffset != y.VtxOffset ||
                x.IdxOffset != y.IdxOffset || x.ElemCount != y.ElemCount || x.UserCallback != y.UserCallback)
                return false;
        }
    }
    return true;
}

bool RenderThread::start(SDL_Window* window, SDL_GLContext gl, MpvPlayer& player, const char* glslVersion,
                         int swapInterval, TraceFn trace, std::string& error) {
    m_window = window;
    m_gl = gl;
    m_player = &player;
    m_trace = trace;
    SDL_GL_MakeCurrent(window, nullptr);  // the context moves to the render thread
    macSetGLContext(gl);                  // (macOS: see MacWindow.mm)
    m_metal = macMetalActive();

    std::mutex readyMutex;
    std::condition_variable readyCv;
    bool ready = false, ok = false;
    std::string why;
    const std::string glsl = glslVersion;
    m_thread = std::thread([&, glsl] {
        auto done = [&](bool success, std::string message) {
            std::lock_guard<std::mutex> lock(readyMutex);
            ok = success;
            why = std::move(message);
            ready = true;
            readyCv.notify_all();
        };
#ifdef __APPLE__
        // (not through SDL: its context update would come from the main thread unlocked)
        if (!macGLMakeCurrent(swapInterval)) {
            done(false, "the OpenGL context can't be used on the render thread");
            return;
        }
#else
        if (!SDL_GL_MakeCurrent(m_window, m_gl)) {
            done(false, std::string("SDL_GL_MakeCurrent failed: ") + SDL_GetError());
            return;
        }
        SDL_GL_SetSwapInterval(swapInterval);
#endif
        macGLLock();
        if (m_metal) macMetalBindFirst();
        if (!m_player->initRender(getProcAddress, [this] { wakeVideo(); })) {
            const std::string e = m_player->initError();
            macGLUnlock();
            SDL_GL_MakeCurrent(m_window, nullptr);
            done(false, e);
            return;
        }
        if (!ImGui_ImplOpenGL3_Init(glsl.c_str())) {
            m_player->freeRender();
            macGLUnlock();
            SDL_GL_MakeCurrent(m_window, nullptr);
            done(false, "the controls can't be drawn with this OpenGL");
            return;
        }
        ImGui_ImplOpenGL3_NewFrame();  // its shaders, made now (not while the main thread uses ImGui)
        g_bindFramebuffer = reinterpret_cast<BindFramebufferFn>(SDL_GL_GetProcAddress("glBindFramebuffer"));
        {
            // the music view's sphere on the GPU (if this OpenGL can't: on the CPU, see Overlay)
            m_sphereGpuOk = m_sphereGl.init(glsl.c_str(), m_sphereGpuWhy);
            if (!m_sphereGpuOk && m_trace) m_trace("sphere on the CPU: %s", m_sphereGpuWhy.c_str());
            std::string why;
            m_glassOk = m_glassGl.init(glsl.c_str(), why);
            if (!m_glassOk && m_trace) m_trace("no glass behind the controls: %s", why.c_str());
            // (always in the log, as the sphere's line: the trace isn't on yet for everyone)
            std::fprintf(stderr, m_glassOk ? "[glass] on (%s)\n" : "[glass] off: %s\n",
                         m_glassOk ? glsl.c_str() : why.c_str());
        }
        macGLUnlock();
        done(true, {});
        run();
#ifdef __APPLE__
        macGLDone();
#else
        SDL_GL_MakeCurrent(m_window, nullptr);
#endif
    });
    std::unique_lock<std::mutex> lock(readyMutex);
    readyCv.wait(lock, [&] { return ready; });
    if (!ok) {
        lock.unlock();
        m_thread.join();
        SDL_GL_MakeCurrent(window, gl);  // (back, for the error message's window)
        error = why;
        return false;
    }
    if (m_trace) m_trace("render thread started");
    return true;
}

void RenderThread::stop() {
    if (!m_thread.joinable()) return;
    runThere([this] {
        if (m_thumbTex) {
            GLuint tex = m_thumbTex;
            glDeleteTextures(1, &tex);
            m_thumbTex = 0;
        }
        if (m_coverTex) {
            GLuint tex = m_coverTex;
            glDeleteTextures(1, &tex);
            m_coverTex = 0;
        }
        for (unsigned& t : m_posterTex)
            if (t) {
                GLuint tex = t;
                glDeleteTextures(1, &tex);
                t = 0;
            }
        if (m_sphereTex) {
            GLuint tex = m_sphereTex;
            glDeleteTextures(1, &tex);
            m_sphereTex = 0;
        }
        m_sphereGl.free();
        m_glassGl.free();
        m_player->freeRender();          // before mpv is shut down, with the context current
        macMetalFree();                  // (macOS: the surfaces)
        ImGui_ImplOpenGL3_Shutdown();   // (its textures too: they are real ones of this context)
        m_closing = true;               // nothing is drawn any more (the loop ends right after)
    });
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_quit = true;
    }
    m_cv.notify_all();
    m_thread.join();
}

void RenderThread::runThere(const std::function<void()>& job) {
    std::unique_lock<std::mutex> lock(m_mutex);
    m_job = job;
    const uint64_t mine = ++m_jobSerial;
    m_cv.notify_all();
    m_done.wait(lock, [&] { return m_jobDone >= mine; });
    m_job = nullptr;
}

void RenderThread::wakeVideo() {
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_videoWake = true;
    }
    m_cv.notify_all();
}

void RenderThread::setCover(int w, int h, const std::vector<uint8_t>& rgba) {
    if (!m_thread.joinable()) return;
    runThere([&] {
        if (w <= 0 || h <= 0 || rgba.size() < size_t(w) * size_t(h) * 4) return;
        if (!m_coverTex) {
            GLuint tex = 0;
            glGenTextures(1, &tex);
            glBindTexture(GL_TEXTURE_2D, tex);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
            m_coverTex = tex;
        }
        glBindTexture(GL_TEXTURE_2D, m_coverTex);
        glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, w, h, 0, GL_RGBA, GL_UNSIGNED_BYTE, rgba.data());
        glBindTexture(GL_TEXTURE_2D, 0);
    });
}

void RenderThread::setPoster(int slot, int w, int h, const std::vector<uint8_t>& rgba) {
    if (!m_thread.joinable() || slot < 0 || slot >= kPosterSlots) return;
    runThere([&] {
        if (w <= 0 || h <= 0 || rgba.size() < size_t(w) * size_t(h) * 4) return;
        if (!m_posterTex[slot]) {
            GLuint tex = 0;
            glGenTextures(1, &tex);
            glBindTexture(GL_TEXTURE_2D, tex);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
            m_posterTex[slot] = tex;
        }
        glBindTexture(GL_TEXTURE_2D, m_posterTex[slot]);
        glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, w, h, 0, GL_RGBA, GL_UNSIGNED_BYTE, rgba.data());
        glBindTexture(GL_TEXTURE_2D, 0);
    });
}

void RenderThread::setThumbnail(int w, int h, const std::vector<uint8_t>& rgba) {
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_thumbW = w;
        m_thumbH = h;
        m_thumbPixels = rgba;
        m_thumbNew = true;
    }
    m_cv.notify_all();
}

void RenderThread::setSphere(int w, int h, const std::vector<uint8_t>& rgba) {
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_sphereW = w;
        m_sphereH = h;
        m_spherePixels.assign(rgba.begin(), rgba.end());  // (keeps its capacity: no new memory each time)
        m_sphereNew = true;
    }
    m_cv.notify_all();
}

void RenderThread::setSphereParams(const SphereParams& p) {
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        if (p == m_sphereParams) return;  // (paused: nothing moves, nothing to redraw)
        m_sphereParams = p;
        m_sphereParamsNew = true;
    }
    m_cv.notify_all();
}

void RenderThread::sphereCallback(const ImDrawList*, const ImDrawCmd* cmd) {
    // (UserCallbackData: this render thread, put in by drawContent)
    auto* self = static_cast<RenderThread*>(cmd->UserCallbackData);
    if (!self || !self->m_drawing) return;
    const Frame& f = *self->m_drawing;
    self->m_sphereGl.draw(self->m_sphereDraw, f.displayPos, f.displaySize, f.fbScale);
}

void RenderThread::glassCallback(const ImDrawList*, const ImDrawCmd* cmd) {
    // (UserCallbackData: a GlassCmd, put in by drawContent)
    auto* g = static_cast<const GlassCmd*>(cmd->UserCallbackData);
    if (!g || !g->self || !g->self->m_drawing) return;
    const Frame& f = *g->self->m_drawing;
    g->self->m_glassGl.draw(cmd->ClipRect, g->radius, g->alpha, g->light, g->thick, g->measure, g->slot,
                            f.displayPos, f.fbScale, f.fbw, f.fbh);
}

void RenderThread::submit(ImDrawData* dd, int fbw, int fbh, bool video, bool roundCorners, float pixelsPerPoint) {
    if (!dd) return;
    // Textures ImGui wants made or changed (new letters in the font atlas: rare): on the
    // render thread, while this one waits, so ImGui's own data is never used by both at once.
    bool textures = false;
    for (ImTextureData* tex : ImGui::GetPlatformIO().Textures)
        if (tex->Status == ImTextureStatus_WantCreate || tex->Status == ImTextureStatus_WantUpdates ||
            (tex->Status == ImTextureStatus_WantDestroy && tex->UnusedFrames > 0))
            textures = true;
    if (textures)
        runThere([] {
            for (ImTextureData* tex : ImGui::GetPlatformIO().Textures)
                if (tex->Status != ImTextureStatus_OK) ImGui_ImplOpenGL3_UpdateTexture(tex);
        });

    auto f = std::make_unique<Frame>();
    f->fbw = fbw;
    f->fbh = fbh;
    f->video = video;
    f->roundCorners = roundCorners;
    f->pixelsPerPoint = pixelsPerPoint;
    f->displayPos = dd->DisplayPos;
    f->displaySize = dd->DisplaySize;
    f->fbScale = dd->FramebufferScale;
    f->totalVtx = dd->TotalVtxCount;
    f->totalIdx = dd->TotalIdxCount;
    f->lists.resize(size_t(dd->CmdListsCount));
    for (int i = 0; i < dd->CmdListsCount; ++i) {
        const ImDrawList* src = dd->CmdLists[i];
        List& l = f->lists[size_t(i)];
        l.flags = src->Flags;
        l.vtx.assign(src->VtxBuffer.begin(), src->VtxBuffer.end());
        l.idx.assign(src->IdxBuffer.begin(), src->IdxBuffer.end());
        l.cmds.assign(src->CmdBuffer.begin(), src->CmdBuffer.end());
        for (ImDrawCmd& c : l.cmds) {
            if (c.UserCallback) continue;
            c.TexRef = ImTextureRef(c.GetTexID());  // the texture itself, not ImGui's data about it
        }
    }
    // the same controls as last time (playing with the controls hidden): nothing to send
    if (m_lastSent && f->sameAs(*m_lastSent)) return;
    // A new size (the window being resized): wait until this frame is on the screen. macOS shows
    // the window at its new size right after this returns, with whatever was drawn last; a
    // frame of the old size there made the picture jump back and forth while resizing.
    const bool newSize = !m_lastSent || m_lastSent->fbw != fbw || m_lastSent->fbh != fbh;
    m_lastSent = std::make_unique<Frame>(*f);
    std::unique_lock<std::mutex> lock(m_mutex);
    f->serial = ++m_frameSerial;
    const uint64_t mine = f->serial;
    m_next = std::move(f);
    m_cv.notify_all();
    if (newSize && m_thread.joinable()) {
        const uint64_t t0 = SDL_GetTicksNS();
        const bool drawn =
            m_done.wait_for(lock, std::chrono::milliseconds(100), [&] { return m_frameDrawn >= mine; });
        if (m_trace)
            m_trace("new size %dx%d: drawn after %.0f ms%s", fbw, fbh, (SDL_GetTicksNS() - t0) / 1e6,
                    drawn ? "" : " (not yet: gave up waiting)");
    }
}

bool RenderThread::waitShown(int ms) {
    if (!m_thread.joinable()) return false;
    std::unique_lock<std::mutex> lock(m_mutex);
    const uint64_t mine = m_frameSerial;
    return m_done.wait_for(lock, std::chrono::milliseconds(ms), [&] { return m_frameDrawn >= mine; });
}

void RenderThread::run() {
    using namespace std::chrono_literals;
    std::unique_lock<std::mutex> lock(m_mutex);
    for (;;) {
        m_cv.wait(lock, [&] {
            return m_quit || m_videoWake || m_next || m_thumbNew || m_sphereNew || m_sphereParamsNew ||
                   m_jobSerial != m_jobDone;
        });
        if (m_jobSerial != m_jobDone) {
            const std::function<void()> job = m_job;
            const uint64_t serial = m_jobSerial;
            lock.unlock();
            macGLLock();
            if (job) job();
            macGLUnlock();
            lock.lock();
            m_jobDone = serial;
            m_done.notify_all();
            if (m_closing) break;
            continue;
        }
        if (m_quit) break;
        // Only the controls changed while a video plays: they wait for its next frame (at most
        // a moment), so the two go to the screen together instead of the video frame waiting
        // for the screen's next refresh behind them.
        const bool playing = m_current && m_current->video && SDL_GetTicks() - m_lastVideoAt < 200;
        const bool resized = m_next && m_current && (m_next->fbw != m_current->fbw || m_next->fbh != m_current->fbh);
        if (!m_videoWake && playing && !resized && (m_next || m_thumbNew)) {
            // (new controls of another size end it too: the main thread waits for those while the
            // window changes size, and this wait held it up to a video frame's time each step)
            m_cv.wait_for(lock, 50ms, [&] {
                return m_quit || m_videoWake || m_jobSerial != m_jobDone ||
                       (m_next && m_current && (m_next->fbw != m_current->fbw || m_next->fbh != m_current->fbh));
            });
            if (m_quit) break;
            if (m_jobSerial != m_jobDone) continue;
        }
        const bool videoWake = m_videoWake;
        m_videoWake = false;
        bool controls = m_next != nullptr;
        if (m_next) m_current = std::move(m_next);
        const bool thumb = m_thumbNew;
        std::vector<uint8_t> pixels;
        int tw = 0, th = 0;
        if (thumb) {
            pixels.swap(m_thumbPixels);
            tw = m_thumbW;
            th = m_thumbH;
            m_thumbNew = false;
        }
        const bool sphereMoved = m_sphereParamsNew;
        if (sphereMoved) {
            m_sphereDraw = m_sphereParams;
            m_sphereParamsNew = false;
        }
        const bool sphere = m_sphereNew;
        int sw0 = 0, sh0 = 0;
        if (sphere) {
            m_sphereUpload.swap(m_spherePixels);
            sw0 = m_sphereW;
            sh0 = m_sphereH;
            m_sphereNew = false;
        }
        lock.unlock();

        const bool frame = videoWake && m_player->hasNewFrame();  // (also tells mpv we looked)
        if (frame) {
            // Until the frame is due: waited here, without the context (mpv's own wait in its
            // render call held it, and the main thread couldn't follow a window being resized
            // meanwhile). New controls of another size end the wait: drawn at once.
            // Not for controls of a new size: the main thread waits for those to be drawn (sending
            // no newer ones meanwhile), so this wait held each step of a resize up to a video
            // frame's time (~40 ms). The frame goes up that much early instead, unseen while it moves.
            const int64_t dueUs = m_player->frameDueInUs();
            if (dueUs > 1000 && dueUs < 250000 && !resized) {
                lock.lock();
                m_cv.wait_for(lock, std::chrono::microseconds(dueUs), [&] {
                    return m_quit || m_jobSerial != m_jobDone ||
                           (m_next && m_current && (m_next->fbw != m_current->fbw || m_next->fbh != m_current->fbh));
                });
                if (m_next) {
                    m_current = std::move(m_next);
                    controls = true;
                }
                lock.unlock();
            }
        }
        macGLLock();  // (macOS: the main thread doesn't update the context meanwhile)
        if (frame) {
            const uint64_t now = SDL_GetTicks();
            if (m_trace && now - m_lastVideoAt > 50 && now - m_lastVideoAt < 1000)
                m_trace("render: a video frame %llu ms after the last", (unsigned long long)(now - m_lastVideoAt));
            m_lastVideoAt = now;
        }
        if (thumb && tw > 0 && th > 0 && !pixels.empty()) {
            if (!m_thumbTex) {
                GLuint tex = 0;
                glGenTextures(1, &tex);
                glBindTexture(GL_TEXTURE_2D, tex);
                glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
                glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
                glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
                glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
                m_thumbTex = tex;
            }
            glBindTexture(GL_TEXTURE_2D, m_thumbTex);
            glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
            glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, tw, th, 0, GL_RGBA, GL_UNSIGNED_BYTE, pixels.data());
            glBindTexture(GL_TEXTURE_2D, 0);
        }
        if (sphere && sw0 > 0 && sh0 > 0 && m_sphereUpload.size() >= size_t(sw0) * size_t(sh0) * 4) {
            if (!m_sphereTex) {
                GLuint tex = 0;
                glGenTextures(1, &tex);
                glBindTexture(GL_TEXTURE_2D, tex);
                glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
                glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
                glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
                glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
                m_sphereTex = tex;
            }
            glBindTexture(GL_TEXTURE_2D, m_sphereTex);
            glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
            if (sw0 == m_sphereTexW && sh0 == m_sphereTexH) {
                glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, sw0, sh0, GL_RGBA, GL_UNSIGNED_BYTE, m_sphereUpload.data());
            } else {
                glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, sw0, sh0, 0, GL_RGBA, GL_UNSIGNED_BYTE, m_sphereUpload.data());
                m_sphereTexW = sw0;
                m_sphereTexH = sh0;
            }
            glBindTexture(GL_TEXTURE_2D, 0);
        }
        // (macOS: a frame of another size than the surface has now is not drawn: the window is
        // being resized and the main thread sends the frame of the new size right away; drawn,
        // it showed the picture at the old size for a moment)
        int sw = 0, sh = 0;
        const bool stale = m_current && macSurfaceSize(&sw, &sh) && (sw != m_current->fbw || sh != m_current->fbh);
        if (m_current && !stale && (frame || controls || thumb || sphere || sphereMoved)) draw(*m_current, frame);
        macGLUnlock();
        lock.lock();
        if (m_current && m_current->serial > m_frameDrawn) {
            m_frameDrawn = m_current->serial;
            m_done.notify_all();
        }
    }
}

void RenderThread::draw(const Frame& f, bool newVideoFrame) {
    (void)newVideoFrame;
    const uint64_t t0 = SDL_GetTicksNS();
    if (m_metal) {
        // macOS: into a surface, shown through Metal (see MacWindow.mm)
        const int fbo = macMetalBegin(f.fbw, f.fbh);
        if (fbo) {
            drawContent(f, fbo, f.fbw, f.fbh);
            const uint64_t t1 = SDL_GetTicksNS();
            macMetalPresent();
            m_player->reportSwap();
            const uint64_t t2 = SDL_GetTicksNS();
            if (m_trace && t2 - t0 > 30000000ull)
                m_trace("render: %.0f ms (drawing %.0f, showing %.0f)", (t2 - t0) / 1e6, (t1 - t0) / 1e6, (t2 - t1) / 1e6);
            return;
        }
    }
    drawContent(f, 0, f.fbw, f.fbh);
    const uint64_t t1 = SDL_GetTicksNS();
#ifdef __APPLE__
    macGLFlush();
#else
    SDL_GL_SwapWindow(m_window);
#endif
    m_player->reportSwap();
    const uint64_t t2 = SDL_GetTicksNS();
    if (m_trace && t2 - t0 > 30000000ull)
        m_trace("render: %.0f ms (drawing %.0f, swap %.0f)", (t2 - t0) / 1e6, (t1 - t0) / 1e6, (t2 - t1) / 1e6);
}

void RenderThread::drawContent(const Frame& f, int fbo, int w, int h) {
    // The surface this frame goes to, bound before it is cleared: without it the clear went to
    // the one bound last (the frame before's surface; after the surfaces were made again for a
    // new size, framebuffer 0, which has nothing to draw into on macOS with Metal: an
    // INVALID_FRAMEBUFFER_OPERATION, that mpv reported as its own as it made its textures)
    if (g_bindFramebuffer) g_bindFramebuffer(0x8D40 /* GL_FRAMEBUFFER */, unsigned(fbo));
    glViewport(0, 0, w, h);
    glClearColor(0, 0, 0, !f.video && m_seeThrough ? 0.0f : 1.0f);
    glClear(GL_COLOR_BUFFER_BIT);
    {   // (an OpenGL error here, in the few frames after the size changed: said, with the
        // framebuffer it was in. Not asked every frame: asking can make the driver wait.)
        static int told = 0, lastW = 0, lastH = 0, sinceResize = 0;
        if (w != lastW || h != lastH) {
            lastW = w;
            lastH = h;
            sinceResize = 0;
        }
        const GLenum e = told < 3 && sinceResize++ < 5 ? glGetError() : GL_NO_ERROR;
        if (e != GL_NO_ERROR) {
            ++told;
            std::fprintf(stderr, "[render] OpenGL error 0x%x clearing the frame (framebuffer %d, %dx%d)\n", unsigned(e), fbo, w, h);
        }
    }
    if (f.video) m_player->render(fbo, w, h, false);  // (its time waited for already, in run())
    if (g_bindFramebuffer) g_bindFramebuffer(0x8D40 /* GL_FRAMEBUFFER */, unsigned(fbo));  // the controls go there too
    glViewport(0, 0, w, h);

    // ImGui's draw data over the copies (nothing allocated: ImGui's allocator counts in its
    // context, which the main thread uses meanwhile)
    std::vector<ImDrawList*> lists;
    std::vector<List> copies = f.lists;  // (the preview's texture put in; the frame may be drawn again)
    m_glassCmds.clear();
    for (const List& l : copies)
        for (const ImDrawCmd& c : l.cmds)
            if (c.UserCallback == glassCallback) m_glassCmds.push_back({});
    size_t glassAt = 0;  // (reserved above: the pointers into it stay valid)
    for (List& l : copies) {
        for (ImDrawCmd& c : l.cmds)
            if (!c.UserCallback && c.TexRef._TexID == kThumbnail) c.TexRef = ImTextureRef(ImTextureID(m_thumbTex));
            else if (!c.UserCallback && c.TexRef._TexID == kCover) c.TexRef = ImTextureRef(ImTextureID(m_coverTex));
            else if (!c.UserCallback && c.TexRef._TexID == kSphere) c.TexRef = ImTextureRef(ImTextureID(m_sphereTex));
            else if (!c.UserCallback && c.TexRef._TexID >= kPoster && c.TexRef._TexID < kPoster + kPosterSlots)
                c.TexRef = ImTextureRef(ImTextureID(m_posterTex[c.TexRef._TexID - kPoster]));
            else if (c.UserCallback == sphereCallback) c.UserCallbackData = this;
            else if (c.UserCallback == glassCallback) {
                const uint64_t v = uint64_t(reinterpret_cast<uintptr_t>(c.UserCallbackData));
                GlassCmd& g = m_glassCmds[glassAt];
                g.self = m_glassOk ? this : nullptr;
                g.alpha = float(int(v & 0x7FF) - 1) / 1000.0f;
                g.light = (v >> 11) & 1;
                g.thick = (v >> 12) & 1;
                g.measure = (v >> 13) & 1;
                g.slot = int((v >> 14) & 7);
                g.radius = float((v >> 17) & 0xFF);
                c.UserCallbackData = &m_glassCmds[glassAt++];
            }
        auto* dl = new ImDrawList(nullptr);
        borrow(dl->CmdBuffer, l.cmds);
        borrow(dl->VtxBuffer, l.vtx);
        borrow(dl->IdxBuffer, l.idx);
        dl->Flags = l.flags;
        lists.push_back(dl);
    }
    ImDrawData dd;
    dd.Valid = true;
    dd.CmdListsCount = int(lists.size());
    dd.TotalVtxCount = f.totalVtx;
    dd.TotalIdxCount = f.totalIdx;
    dd.DisplayPos = f.displayPos;
    dd.DisplaySize = f.displaySize;
    dd.FramebufferScale = f.fbScale;
    dd.Textures = nullptr;  // (made on this thread already, see submit())
    borrow(dd.CmdLists, lists);
    ImGui_ImplOpenGL3_NewFrame();
    m_drawing = &f;
    ImGui_ImplOpenGL3_RenderDrawData(&dd);
    m_drawing = nullptr;
    detach(dd.CmdLists);
    for (ImDrawList* dl : lists) {
        detach(dl->CmdBuffer);
        detach(dl->VtxBuffer);
        detach(dl->IdxBuffer);
        delete dl;
    }
    if (f.roundCorners) chrome::clearCorners(w, h, f.pixelsPerPoint);
}
