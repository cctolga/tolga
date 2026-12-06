#include "MusicSphere.h"
#include <algorithm>
#include <cmath>
#include <cstring>

namespace {
constexpr float kDustShare = 0.035f;
constexpr float kLutMax = 24.0f;  // densities above this look the same

// sin(x), within about 0.001: enough for folds, and several times faster than std::sin
inline float fastSin(float x) {
    constexpr float kTwoPi = 6.28318531f, kPi = 3.14159265f;
    x -= kTwoPi * std::floor((x + kPi) / kTwoPi);  // -> [-pi, pi)
    float y = (4.0f / kPi) * x - (4.0f / (kPi * kPi)) * x * std::fabs(x);
    return 0.225f * (y * std::fabs(y) - y) + y;
}

struct Rng {  // small and seeded: the same sphere every time
    uint32_t s;
    float next() { s = s * 1664525u + 1013904223u; return float(s >> 8) / 16777216.0f; }
    float gauss() {
        float u = next(), v = next();
        if (u < 1e-7f) u = 1e-7f;
        return std::sqrt(-2.0f * std::log(u)) * std::cos(6.2831853f * v);
    }
};
}  // namespace

MusicSphere::MusicSphere(int particles) {
    Rng rng{7};
    for (int i = 0; i < kWaves; ++i) {
        float x = rng.gauss(), y = rng.gauss(), z = rng.gauss();
        const float m = std::sqrt(x * x + y * y + z * z);
        m_wave[i] = {x / m, y / m, z / m, 3.0f + rng.next() * 6.0f, rng.next() * 6.28f,
                     (rng.next() - 0.5f) * 0.6f, 1.0f / (1.0f + float(i) * 0.35f)};
    }
    m_p.reserve(size_t(particles));
    for (int i = 0; i < particles; ++i) {
        float x = rng.gauss(), y = rng.gauss(), z = rng.gauss();
        const float m = std::max(1e-6f, std::sqrt(x * x + y * y + z * z));
        const bool dust = rng.next() < kDustShare;
        m_p.push_back({x / m, y / m, z / m, rng.gauss() * 0.012f,
                       dust ? 1.02f + std::fabs(rng.gauss()) * 0.12f : 0.0f});
    }
}

void MusicSphere::render(int size, float flow, float rot, float level, float r, float g, float b) {
    size = std::clamp(size, 64, 1024);
    if (size != m_size) {
        m_size = size;
        // How opaque a texel is for the particles piled on it: each covers a little, like
        // translucent dots drawn over each other (1 - (1-a)^n). The same particles spread over
        // more texels in a bigger picture: each one counts for more there, so the sphere keeps
        // its tone at any size (tuned at 480 pixels).
        const float scale = (float(size) / 480.0f) * (float(size) / 480.0f);
        for (int i = 0; i < 1024; ++i) {
            const float d = float(i) / 1023.0f * kLutMax;
            m_lutMembrane[i] = 1.0f - std::exp(-0.22f * scale * d);
            m_lutDust[i] = 1.0f - std::exp(-0.40f * scale * d);
        }
        m_dens.assign(size_t(size) * size, 0.0f);
        m_dust.assign(size_t(size) * size, 0.0f);
        m_rgba.assign(size_t(size) * size * 4, 0);
    } else {
        std::fill(m_dens.begin(), m_dens.end(), 0.0f);
        std::fill(m_dust.begin(), m_dust.end(), 0.0f);
    }
    const float half = size * 0.5f, rad = half * kRadius;
    const float cr = std::cos(rot), sr = std::sin(rot);
    constexpr float kTilt = 0.35f;
    const float ct = std::cos(kTilt), st = std::sin(kTilt);
    const float t = flow;
    const float amp = 0.07f * (1.0f + 0.5f * level);  // the folds deepen on a beat
    const float k = 0.30f * (1.0f + 0.2f * level);    // and swirl more

    auto splat = [&](std::vector<float>& buf, float px, float py) {
        // bilinear: smooth when the picture is scaled
        const float fx = px - 0.5f, fy = py - 0.5f;
        const int ix = int(std::floor(fx)), iy = int(std::floor(fy));
        if (ix < 0 || iy < 0 || ix + 1 >= size || iy + 1 >= size) return;
        const float ax = fx - float(ix), ay = fy - float(iy);
        float* row = &buf[size_t(iy) * size + ix];
        row[0] += (1 - ax) * (1 - ay);
        row[1] += ax * (1 - ay);
        row[size] += (1 - ax) * ay;
        row[size + 1] += ax * ay;
    };

    for (const Particle& p : m_p) {
        float x = p.x, y = p.y, z = p.z, rr;
        if (p.dr > 0.0f) {
            rr = p.dr;
        } else {
            // swirl along the surface (the particles bunch into lines), then crumple it
            const float wx = fastSin(y * 3.1f + t * 0.21f) + fastSin(z * 5.7f - t * 0.17f) * 0.5f;
            const float wy = fastSin(z * 2.9f - t * 0.19f) + fastSin(x * 6.1f + t * 0.23f) * 0.5f;
            const float wz = fastSin(x * 3.3f + t * 0.20f) + fastSin(y * 5.3f - t * 0.15f) * 0.5f;
            const float vx = fastSin(y * 7.3f + z * 2.1f + t * 0.31f);
            const float vy = fastSin(z * 6.7f + x * 1.7f - t * 0.27f);
            const float vz = fastSin(x * 7.9f + y * 2.3f + t * 0.29f);
            x += (wx + vx * 0.45f) * k;
            y += (wy + vy * 0.45f) * k;
            z += (wz + vz * 0.45f) * k;
            const float m = 1.0f / std::sqrt(x * x + y * y + z * z);
            x *= m; y *= m; z *= m;
            float h = 0.0f;  // |sin| folds: sharp creases instead of smooth bumps
            for (const Wave& w : m_wave)
                h += w.a * (0.5f - std::fabs(fastSin((w.x * x + w.y * y + w.z * z) * w.f + w.p + w.w * t)));
            rr = 1.0f + amp * h + p.th;
        }
        x *= rr; y *= rr; z *= rr;
        const float x2 = x * cr + z * sr, z2 = -x * sr + z * cr, y2 = y * ct - z2 * st;
        splat(p.dr > 0.0f ? m_dust : m_dens, half + x2 * rad, half + y2 * rad);
    }

    // densities -> colors: the membrane in the given color, the dust a soft grey over it
    constexpr float kDustR = 90 / 255.0f, kDustG = 100 / 255.0f, kDustB = 115 / 255.0f;
    constexpr float kScale = 1023.0f / kLutMax;
    const size_t n = size_t(size) * size;
    uint8_t* out = m_rgba.data();
    for (size_t i = 0; i < n; ++i, out += 4) {
        const float dm = m_dens[i], dd = m_dust[i];
        if (dm == 0.0f && dd == 0.0f) {
            out[0] = out[1] = out[2] = out[3] = 0;
            continue;
        }
        const float am = m_lutMembrane[std::min(1023, int(dm * kScale))];
        const float ad = m_lutDust[std::min(1023, int(dd * kScale))];
        const float a = 1.0f - (1.0f - am) * (1.0f - ad);
        const float wm = am * (1.0f - ad) / a, wd = ad / a;
        out[0] = uint8_t(std::min(255.0f, (r * wm + kDustR * wd) * 255.0f + 0.5f));
        out[1] = uint8_t(std::min(255.0f, (g * wm + kDustG * wd) * 255.0f + 0.5f));
        out[2] = uint8_t(std::min(255.0f, (b * wm + kDustB * wd) * 255.0f + 0.5f));
        out[3] = uint8_t(std::min(255.0f, a * 255.0f + 0.5f));
    }
}
