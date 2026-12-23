#pragma once
// The music view's sphere (Settings > While Music Plays): a thin, crumpled membrane of
// particles. Where it is seen edge-on (its folds, the rim) the particles pile up and draw fine
// lines; where it faces the viewer it stays a pale haze; a little dust floats around it.
// Drawn on the CPU into an RGBA picture (too many particles for ImGui's 16-bit draw lists),
// which the render thread shows as a texture (RenderThread::kSphere).
#include <cstdint>
#include <vector>

// What the GPU needs to draw the sphere for a frame (RenderThread::setSphereParams), in the
// controls' points
struct SphereParams {
    float flow = 0, rot = 0, level = 0;  // see MusicSphere::render
    float cx = 0, cy = 0, radius = 0;    // the sphere's middle and radius
    float r = 0, g = 0, b = 0;           // the membrane's color
    float alpha = 0.11f;                 // each particle's (more on a dark page: the iPhone's)
    bool operator==(const SphereParams& o) const {
        return flow == o.flow && rot == o.rot && level == o.level && cx == o.cx && cy == o.cy &&
               radius == o.radius && r == o.r && g == o.g && b == o.b && alpha == o.alpha;
    }
};

class MusicSphere {
public:
    struct Particle {
        float x, y, z;  // on the unit sphere
        float th;       // the membrane's thickness: a little in or out
        float dr;       // dust: its distance from the center (0: not dust)
    };
    struct Wave {      // one of the folds: |sin| along a direction
        float x, y, z, f, p, w, a;
    };
    static constexpr int kWaves = 9;

    // `particles`: how many (the same seed: the same sphere, the first ones the same whatever
    // the count)
    explicit MusicSphere(int particles = 30000);
    const std::vector<Particle>& particles() const { return m_p; }
    const Wave* waves() const { return m_wave; }
    // Draws the sphere into a square picture of `size` pixels (straight alpha). `flow`: time
    // that drives the folds (s, faster with livelier music); `rot`: turn (rad); `level`: the
    // loudness now (0..1, swells on a beat); r, g, b: the particles' color (0..1).
    void render(int size, float flow, float rot, float level, float r, float g, float b);
    const std::vector<uint8_t>& pixels() const { return m_rgba; }
    int size() const { return m_size; }
    // The sphere's radius as a part of the picture's half size (the rest is room for the
    // folds and the dust)
    static constexpr float kRadius = 1.0f / 1.45f;

private:
    std::vector<Particle> m_p;
    Wave m_wave[kWaves];
    std::vector<float> m_dens, m_dust;
    std::vector<uint8_t> m_rgba;
    int m_size = 0;
    float m_lutMembrane[1024], m_lutDust[1024];
};
