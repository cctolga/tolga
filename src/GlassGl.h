#pragma once
// "Liquid glass" behind the control bar: the video under it, blurred, a little more saturated,
// bent inwards near the edges like a lens, with a light rim. Drawn by the render thread where
// the controls put glassCallback into their draw list (RenderThread), before the bar's own
// contents. Render thread only, with its OpenGL context current.
#include <imgui.h>
#include <atomic>
#include <cstdint>
#include <string>
#include <vector>

class GlassGl {
public:
    // Makes the shaders (`glslVersion`: as for ImGui, "#version 130" or newer). false (with
    // `error`) if this OpenGL can't: the bar keeps its plain tinted background then.
    bool init(const char* glslVersion, std::string& error);
    void free();
    bool ready() const { return m_blur != 0; }
    // how bright the (blurred) video under the bar is, 0..1, as last measured (-1: not yet); the
    // controls pick light or dark ink by it (any thread)
    float luminance() const { return m_luma.load(); }
    // waiting out a size change (see m_fragileResize): the window has to be drawn again after it
    bool settling() const;
    // Draws the glass for `rect` (display points, ImGui's x0 y0 x1 y1) with corners of
    // `radius` points into the bound framebuffer (fbW x fbH pixels), over what is there.
    // `slot`: which window (0..kSlots-1, each keeps its own textures: they differ in size);
    // `thick`: a panel with text in the look's own colors (its tint follows the brightness behind it); `measure`: this one's
    // brightness is what luminance() tells (the control bar).
    static constexpr int kSlots = 8;
    void draw(ImVec4 rect, float radius, float alpha, bool light, bool thick, bool measure, int slot,
              ImVec2 displayPos, ImVec2 fbScale, int fbW, int fbH);

private:
    struct Slot {
        unsigned copy = 0;            // the video under the window, copied
        unsigned tex[2] = {}, fbo[2] = {};
        int copyW = 0, copyH = 0, w = 0, h = 0;
    };
    bool targets(Slot& s, int w, int h);  // its two small blur targets, (re)made for this size
    void freeSlot(Slot& s);
    unsigned m_blur = 0, m_glass = 0, m_vao = 0, m_vbo = 0;  // (m_vbo: OpenGL 2.1)
    Slot m_slots[kSlots];
    std::atomic<float> m_luma{-1.0f};
    // Windows with Intel graphics: their OpenGL driver (ig4icd64.dll, 2012) crashed copying the
    // window's picture while it changed size (going full screen). The glass waits a moment
    // after each new size there.
    bool m_fragileResize = false;
    int m_lastFbW = 0, m_lastFbH = 0;
    std::atomic<uint64_t> m_settleUntil{0};
    unsigned m_drawn = 0;            // (the brightness is read every few frames)
    std::vector<unsigned char> m_pixels;
    int m_uBlurTex = -1, m_uBlurStep = -1;
    int m_uSharp = -1;
    int m_uThick = -1;
    int m_uTex = -1, m_uRect = -1, m_uRadius = -1, m_uArea = -1, m_uAlpha = -1, m_uLight = -1, m_uScale = -1;
};
