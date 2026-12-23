#pragma once
// The music view's sphere on the GPU (see MusicSphere for what it looks like): the particles
// stay in a vertex buffer, the vertex shader folds, turns and places them, and they are drawn
// as small translucent points (piled up where the membrane is seen edge-on). Render thread
// only, with its OpenGL context current.
#include "MusicSphere.h"
#include <imgui.h>
#include <string>

class SphereGl {
public:
    // Makes the shaders and the particles' buffer (`glslVersion`: as for ImGui, "#version 130"
    // or newer). false (with `error`) if this OpenGL can't: the CPU draws the sphere then.
    bool init(const char* glslVersion, std::string& error);
    void free();
    bool ready() const { return m_prog != 0; }
    // Draws into the bound framebuffer, over what is there (ImGui's blending)
    void draw(const SphereParams& p, ImVec2 displayPos, ImVec2 displaySize, ImVec2 fbScale);

private:
    unsigned m_prog = 0, m_vao = 0, m_vbo = 0;
    bool m_es = false;
    int m_count = 0;
    int m_uFlow = -1, m_uRot = -1, m_uLevel = -1, m_uCenter = -1, m_uRadius = -1, m_uDisplay = -1,
        m_uColor = -1, m_uPointSize = -1, m_uAlpha = -1, m_uDustAlpha = -1, m_uWaveA = -1, m_uWaveB = -1;
    float m_waveA[MusicSphere::kWaves * 4] = {}, m_waveB[MusicSphere::kWaves * 3] = {};
};
