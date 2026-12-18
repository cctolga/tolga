#include "Overlay.h"
#include "Keymap.h"
#include <cstdarg>
#include <cstdlib>
#include <limits>
#include "I18n.h"
#include "Paths.h"
#include "tolga/AirPlayApi.h"
#include "MpvPlayer.h"
#include "OpenSubtitles.h"
#include "Thumbnailer.h"
#include "RenderThread.h"
#include "RemoteServer.h"  // newRemoteToken
#include "GivenTitles.h"
#include "qrcodegen.hpp"


#include <imgui.h>
#include <imgui_internal.h>  // BringWindowToDisplayFront
#include <imgui_impl_sdl3.h>

#include <algorithm>
#include <cctype>
#include <sstream>
#include <cmath>
#include <functional>
#include <array>
#include <filesystem>
#include <iterator>
#include <map>
#include <cstdio>
#include <fstream>
#include <cstring>
#include <string>
#include <vector>
#include "OverlayInternal.h"

namespace ovl {



// The light appearance turns the greys around: white text and lines become near-black,
// the dark panels become light. Colours with a hue (turquoise, red) stay as they are.
// TV/TC stand for ImVec4/IM_COL32 throughout this file so every colour follows the theme.
bool g_light = false;

ImVec4 TV(float r, float g, float b, float a) {
    if (!g_light) return ImVec4(r, g, b, a);
    if (std::max({r, g, b}) - std::min({r, g, b}) > 0.07f) {
        // bright accents (turquoise text, the coral error) get darker to read on light grey
        const float lum = 0.2126f * r + 0.7152f * g + 0.0722f * b;
        return lum > 0.55f ? ImVec4(r * 0.78f, g * 0.78f, b * 0.78f, a) : ImVec4(r, g, b, a);
    }
    const float v = (r + g + b) / 3.0f;
    const float l = v >= 0.5f ? 1.0f - v * 0.96f : 1.0f - v * 0.35f;  // white -> ink, black -> paper
    // Text and other ink meant to be read (not the faint fills of cards and tracks, under 0.4)
    // goes stronger: through the clear glass, greyed text didn't stand out from the picture.
    if (v >= 0.5f && a >= 0.4f) a = a + (1.0f - a) * 0.6f;
    return ImVec4(l, l, l, a);
}

ImU32 TC(int r, int g, int b, int a) {
    return ImGui::ColorConvertFloat4ToU32(TV(r / 255.0f, g / 255.0f, b / 255.0f, a / 255.0f));
}

void dimSince(ImVec2 from, float w) {
    const float y = ImGui::GetCursorScreenPos().y;
    if (y <= from.y) return;
    ImGui::GetWindowDrawList()->AddRectFilled(from, {from.x + w, y}, TC(30, 30, 35, 165), 10.0f);
}

// Colours are always multiplied by the overlay alpha so everything fades together.
ImU32 col(float r, float g, float b, float a, float alpha) {
    return ImGui::GetColorU32(TV(r, g, b, a * alpha));
}

void tooltip(const char* fmt, ...) {
    const ImVec2 r0 = ImGui::GetItemRectMin(), r1 = ImGui::GetItemRectMax();
    // above it, but below for what is near the top (the panels' tab icons): there the window's
    // title bar hid it
    const bool above = r0.y > ImGui::GetMainViewport()->Pos.y + ImGui::GetMainViewport()->Size.y * 0.3f;
    ImGui::SetNextWindowPos({(r0.x + r1.x) * 0.5f, above ? r0.y - 8.0f : r1.y + 8.0f}, ImGuiCond_Always,
                            {0.5f, above ? 1.0f : 0.0f});
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, {9, 5});
    ImGui::PushStyleVar(ImGuiStyleVar_PopupRounding, 7.0f);
    ImGui::PushStyleVar(ImGuiStyleVar_PopupBorderSize, 0.0f);
    ImGui::PushStyleColor(ImGuiCol_PopupBg, TV(0.10f, 0.10f, 0.12f, 0.92f));
    ImGui::PushStyleColor(ImGuiCol_Text, TV(1, 1, 1, 0.92f));
    va_list args;
    va_start(args, fmt);
    ImGui::SetTooltipV(fmt, args);
    va_end(args);
    ImGui::PopStyleColor(2);
    ImGui::PopStyleVar(3);
}

std::string formatTime(double t) {
    if (!(t >= 0.0)) t = 0.0;
    int s = int(t);
    int h = s / 3600, m = (s / 60) % 60, sec = s % 60;
    char buf[32];
    if (h > 0) std::snprintf(buf, sizeof buf, "%d:%02d:%02d", h, m, sec);
    else       std::snprintf(buf, sizeof buf, "%d:%02d", m, sec);
    return buf;
}

// ------------------------------------------------------------- icons
// All icons are drawn as vector shapes so they stay sharp on any display.

void iconPlay(ImDrawList* dl, ImVec2 c, float s, ImU32 color) {
    const float h = s * 0.5f;
    dl->AddTriangleFilled({c.x - h * 0.7f, c.y - h}, {c.x - h * 0.7f, c.y + h}, {c.x + h * 0.95f, c.y}, color);
}

void iconPause(ImDrawList* dl, ImVec2 c, float s, ImU32 color) {
    const float h = s * 0.46f, w = s * 0.27f, gap = s * 0.11f;
    dl->AddRectFilled({c.x - gap - w, c.y - h}, {c.x - gap, c.y + h}, color, w * 0.35f);
    dl->AddRectFilled({c.x + gap, c.y - h}, {c.x + gap + w, c.y + h}, color, w * 0.35f);
}

void iconSkip(ImDrawList* dl, ImVec2 c, float s, ImU32 color, bool forward) {
    const float h = s * 0.32f, w = s * 0.42f;
    const float dir = forward ? 1.0f : -1.0f;
    for (int i = 0; i < 2; ++i) {
        float x0 = c.x + dir * (i == 0 ? -w : 0.0f);
        dl->AddTriangleFilled({x0, c.y - h}, {x0, c.y + h}, {x0 + dir * w, c.y}, color);
    }
}

void iconVolume(ImDrawList* dl, ImVec2 c, float s, ImU32 color, double volume, bool muted) {
    const float h = s * 0.5f;
    const float bx = c.x - h * 0.9f;
    // speaker body + cone
    dl->AddRectFilled({bx, c.y - h * 0.32f}, {bx + h * 0.42f, c.y + h * 0.32f}, color, 1.5f);
    dl->AddTriangleFilled({bx + h * 0.30f, c.y}, {bx + h * 0.95f, c.y - h * 0.85f}, {bx + h * 0.95f, c.y + h * 0.85f}, color);
    const float wx = bx + h * 1.15f;
    if (muted || volume <= 0.0) {
        const float r = h * 0.38f, cx = wx + r;
        dl->AddLine({cx - r, c.y - r}, {cx + r, c.y + r}, color, 1.8f);
        dl->AddLine({cx - r, c.y + r}, {cx + r, c.y - r}, color, 1.8f);
        return;
    }
    const int waves = volume > 66 ? 3 : volume > 33 ? 2 : 1;
    for (int i = 0; i < waves; ++i) {
        float r = h * (0.35f + 0.32f * i);
        dl->PathArcTo({wx - h * 0.2f, c.y}, r, -0.9f, 0.9f, 12);
        dl->PathStroke(color, 0, 1.6f);
    }
}

// picture in picture: a screen with a small picture in its bottom right corner (filled when on)
void iconPip(ImDrawList* dl, ImVec2 c, float s, ImU32 col, bool on) {
    const float w = s * 0.56f, h = s * 0.42f;
    dl->AddRect({c.x - w, c.y - h}, {c.x + w, c.y + h}, col, 2.5f, 0, 1.6f);
    const ImVec2 q0{c.x + w * 0.05f, c.y + h * 0.05f}, q1{c.x + w - 3.0f, c.y + h - 3.0f};
    if (on) dl->AddRectFilled(q0, q1, col, 1.5f);
    else    dl->AddRect(q0, q1, col, 1.5f, 0, 1.4f);
}

void iconFullscreen(ImDrawList* dl, ImVec2 c, float s, ImU32 color, bool exit) {
    const float h = s * 0.42f, l = s * 0.26f, t = 1.8f;
    // four corner brackets; when `exit` they point inwards
    for (int sx = -1; sx <= 1; sx += 2)
        for (int sy = -1; sy <= 1; sy += 2) {
            ImVec2 corner = exit ? ImVec2(c.x + sx * h * 0.35f, c.y + sy * h * 0.35f)
                                 : ImVec2(c.x + sx * h, c.y + sy * h);
            float dx = (exit ? sx : -sx) * l, dy = (exit ? sy : -sy) * l;
            dl->AddLine(corner, {corner.x + dx, corner.y}, color, t);
            dl->AddLine(corner, {corner.x, corner.y + dy}, color, t);
        }
}

void iconSubtitles(ImDrawList* dl, ImVec2 c, float s, ImU32 color, bool on) {
    const float w = s * 0.55f, h = s * 0.40f;
    dl->AddRect({c.x - w, c.y - h}, {c.x + w, c.y + h}, color, 3.0f, 0, 1.6f);
    // two "text lines" inside the box
    dl->AddLine({c.x - w * 0.6f, c.y - h * 0.05f}, {c.x + w * 0.15f, c.y - h * 0.05f}, color, 1.6f);
    dl->AddLine({c.x + w * 0.35f, c.y - h * 0.05f}, {c.x + w * 0.6f, c.y - h * 0.05f}, color, 1.6f);
    dl->AddLine({c.x - w * 0.6f, c.y + h * 0.42f}, {c.x - w * 0.25f, c.y + h * 0.42f}, color, 1.6f);
    dl->AddLine({c.x - w * 0.05f, c.y + h * 0.42f}, {c.x + w * 0.6f, c.y + h * 0.42f}, color, 1.6f);
    if (!on)  // subtitles hidden: strike through
        dl->AddLine({c.x - w - 2, c.y + h + 2}, {c.x + w + 2, c.y - h - 2}, color, 1.8f);
}

// Filled triangle with softly rounded corners (as in Apple's glyphs).
void roundedTriangle(ImDrawList* dl, ImVec2 a, ImVec2 b, ImVec2 c, float r, ImU32 color) {
    const ImVec2 pts[3] = {a, b, c};
    for (int i = 0; i < 3; ++i) {
        const ImVec2 p = pts[i], prev = pts[(i + 2) % 3], next = pts[(i + 1) % 3];
        auto norm = [](ImVec2 v) {
            const float l = std::sqrt(v.x * v.x + v.y * v.y);
            return ImVec2(v.x / l, v.y / l);
        };
        const ImVec2 d1 = norm({prev.x - p.x, prev.y - p.y}), d2 = norm({next.x - p.x, next.y - p.y});
        dl->PathLineTo({p.x + d1.x * r, p.y + d1.y * r});
        dl->PathBezierQuadraticCurveTo(p, {p.x + d2.x * r, p.y + d2.y * r}, 6);
    }
    dl->PathFillConvex(color);
}

// The cast glyph (Material Symbols "cast" / "cast_connected", Apache License 2.0): a screen open
// at the lower left, where waves rise from the corner. Drawn on its 24-unit grid; `active`
// (sending to a TV) colours it and fills the screen, as "cast_connected" does. `waveAlpha`
// (optional, 3 values 0..1) dims the corner dot and the two rings one by one.
void iconCast(ImDrawList* dl, ImVec2 c, float s, ImU32 color, bool active, const float* waveAlpha) {
    const ImU32 col = active ? ImGui::GetColorU32(TV(0.18f, 0.80f, 0.76f, 1.0f)) : color;
    const float k = s / 24.0f;
    auto P = [&](float x, float y) { return ImVec2{c.x + (x - 12.0f) * k, c.y + (y - 12.0f) * k}; };
    const float pi = 3.14159265f, t = 2.0f * k;
    // the screen: open on the left below y 8 and at the bottom left of x 14
    dl->PathLineTo(P(2, 8));
    dl->PathArcTo(P(3, 5), 1.0f * k, pi, pi * 1.5f, 4);
    dl->PathArcTo(P(21, 5), 1.0f * k, pi * 1.5f, pi * 2.0f, 4);
    dl->PathArcTo(P(21, 19), 1.0f * k, 0.0f, pi * 0.5f, 4);
    dl->PathLineTo(P(14, 20));
    dl->PathStroke(col, 0, t);
    // waves from the corner (1, 21): a quarter dot and two rings
    auto wave = [&](int i) {  // the colour of wave i (0 = the dot)
        if (!waveAlpha) return col;
        ImVec4 v = ImGui::ColorConvertU32ToFloat4(col);
        v.w *= std::clamp(waveAlpha[i], 0.0f, 1.0f);
        return ImGui::ColorConvertFloat4ToU32(v);
    };
    const ImVec2 o = P(1, 21);
    dl->PathLineTo(o);
    dl->PathArcTo(o, 3.0f * k, -pi * 0.5f, 0.0f, 8);
    dl->PathFillConvex(wave(0));
    dl->PathArcTo(o, 6.0f * k, -pi * 0.5f, 0.0f, 12);
    dl->PathStroke(wave(1), 0, t);
    dl->PathArcTo(o, 10.0f * k, -pi * 0.5f, 0.0f, 16);
    dl->PathStroke(wave(2), 0, t);
    if (active) {  // the screen filled, minus the waves' corner
        dl->PathLineTo(P(5, 7));
        dl->PathLineTo(P(19, 7));
        dl->PathLineTo(P(19, 17));
        dl->PathArcTo(o, 13.0f * k, std::atan2(-4.0f, 12.37f), std::atan2(-12.37f, 4.0f), 12);
        dl->PathFillConcave(col);
    }
}

void iconGear(ImDrawList* dl, ImVec2 c, float s, ImU32 color, bool active) {
    const ImU32 col = active ? ImGui::GetColorU32(TV(0.18f, 0.80f, 0.76f, 1.0f)) : color;
    const float r = s * 0.36f, tooth = s * 0.13f;
    for (int i = 0; i < 8; ++i) {  // eight teeth
        const float ang = i * 3.14159265f / 4.0f;
        const ImVec2 d{std::cos(ang), std::sin(ang)};
        dl->AddLine({c.x + d.x * r, c.y + d.y * r}, {c.x + d.x * (r + tooth), c.y + d.y * (r + tooth)}, col, 2.6f);
    }
    dl->AddCircle(c, r, col, 24, 2.0f);
    dl->AddCircle(c, r * 0.42f, col, 16, 1.6f);
}

void iconPlaylist(ImDrawList* dl, ImVec2 c, float s, ImU32 color, bool active) {
    const ImU32 col = active ? ImGui::GetColorU32(TV(0.18f, 0.80f, 0.76f, 1.0f)) : color;
    const float w = s * 0.5f;
    for (int i = 0; i < 3; ++i) {
        const float y = c.y - s * 0.28f + i * s * 0.28f;
        dl->AddCircleFilled({c.x - w + 1.5f, y}, 1.6f, col);
        dl->AddLine({c.x - w + 5.5f, y}, {c.x + w, y}, col, 1.7f);
    }
}

void iconFolder(ImDrawList* dl, ImVec2 c, float s, ImU32 color, bool active) {
    const ImU32 col = active ? ImGui::GetColorU32(TV(0.18f, 0.80f, 0.76f, 1.0f)) : color;
    const float w = s * 0.5f, h = s * 0.36f;
    // the tab, then the body
    dl->PathLineTo({c.x - w, c.y + h});
    dl->PathLineTo({c.x - w, c.y - h - 2.0f});
    dl->PathLineTo({c.x - w * 0.25f, c.y - h - 2.0f});
    dl->PathLineTo({c.x, c.y - h + 1.0f});
    dl->PathLineTo({c.x + w, c.y - h + 1.0f});
    dl->PathLineTo({c.x + w, c.y + h});
    dl->PathStroke(col, ImDrawFlags_Closed, 1.7f);
}

// Round hit area with a soft hover highlight. Returns true when clicked.
uint64_t g_uiAnimUntil = 0;

float animateTo(ImGuiID key, float target, float rate, bool snapFirst) {
    ImGuiStorage* st = ImGui::GetStateStorage();
    float* v = st->GetFloatRef(key, snapFirst ? -1e9f : 0.0f);
    if (*v == -1e9f) *v = target;  // (first time: where it belongs, no slide in)
    const float k = std::min(1.0f, ImGui::GetIO().DeltaTime * rate);
    *v += (target - *v) * k;
    if (std::fabs(target - *v) < 0.002f * std::max(1.0f, std::fabs(target))) *v = target;
    else g_uiAnimUntil = SDL_GetTicks() + 60;
    return *v;
}

void glassBlob(ImDrawList* dl, ImVec2 a, ImVec2 b, float r, ImU32 fill, float alpha) {
    if (alpha <= 0.01f) return;
    const auto white = [&](float o) { return IM_COL32(255, 255, 255, int(std::clamp(o * alpha, 0.0f, 1.0f) * 255.0f)); };
    dl->AddRectFilled(a, b, fill, r);
    // light from above: the upper half a little brighter
    dl->AddRectFilled({a.x + 1, a.y + 1}, {b.x - 1, (a.y + b.y) * 0.5f}, white(0.10f), r, ImDrawFlags_RoundCornersTop);
    dl->AddRect(a, b, white(0.55f), r, 0, 1.0f);                            // the rim
    dl->AddRect({a.x + 1.5f, a.y + 1.5f}, {b.x - 1.5f, b.y - 1.5f}, white(0.12f), std::max(0.0f, r - 1.5f), 0, 1.0f);
    dl->AddLine({a.x + r * 0.7f, a.y + 2.0f}, {b.x - r * 0.7f, a.y + 2.0f}, white(0.45f), 1.0f);  // sheen
}

bool iconButton(const char* id, ImVec2 center, float radius, float alpha) {
    ImGui::SetCursorScreenPos({center.x - radius, center.y - radius});
    bool clicked = ImGui::InvisibleButton(id, {radius * 2, radius * 2});
    // a drop of glass under the icon: swells in on hover, a little more while pressed
    const ImGuiID key = ImGui::GetItemID();
    const bool hov = ImGui::IsItemHovered() || ImGui::IsItemActive();
    const float h = animateTo(key ^ 0x6A11u, hov ? 1.0f : 0.0f, 16.0f);
    const float p = animateTo(key ^ 0x6A12u, ImGui::IsItemActive() ? 1.0f : 0.0f, 20.0f);
    if (h > 0.01f) {
        const float r = radius * (0.80f + 0.20f * h + 0.08f * p);
        glassBlob(ImGui::GetWindowDrawList(), {center.x - r, center.y - r}, {center.x + r, center.y + r}, r,
                  col(1, 1, 1, 0.07f + 0.10f * p, alpha * h), alpha * h);
    }
    return clicked;
}

void liquidKnob(ImDrawList* dl, ImVec2 c, ImGuiID id, bool shown, bool held, float alpha, ImVec2 trackA,
                ImVec2 trackB, float thick, ImU32 back, float fillA, float fillB, ImU32 fill) {
    const auto fade = [](ImU32 cc, float f) {
        const float a = float((cc >> IM_COL32_A_SHIFT) & 0xFF) * std::clamp(f, 0.0f, 1.0f);
        return (cc & ~IM_COL32_A_MASK) | (ImU32(a + 0.5f) << IM_COL32_A_SHIFT);
    };
    const float s = animateTo(id ^ 0x5A17C3u, shown || held ? 1.0f : 0.0f, 14.0f);
    const float pr = animateTo(id ^ 0x91E36Bu, held ? 1.0f : 0.0f, 12.0f);
    if (s <= 0.01f) return;
    const float e = pr * pr * (3.0f - 2.0f * pr);
    const float grow = 0.7f + 0.3f * s;
    const float w = (24.0f + 14.0f * e) * grow, h = (15.0f + 9.0f * e) * grow, r = h * 0.5f;
    const ImVec2 p0{c.x - w * 0.5f, c.y - h * 0.5f}, p1{c.x + w * 0.5f, c.y + h * 0.5f};
    const float a = alpha * s;
    // a soft shadow under it, deeper when lifted
    for (int i = 3; i >= 1; --i) {
        const float g = float(i) * (1.2f + 1.6f * e);
        dl->AddRectFilled({p0.x - g * 0.5f, p0.y - g * 0.3f + 1.5f + e}, {p1.x + g * 0.5f, p1.y + g * 0.6f + 1.5f + e},
                          IM_COL32(0, 0, 0, int(a * (14.0f + 8.0f * e) * float(4 - i))), r + g * 0.5f);
    }
    // the pill: white, going clear as it is held
    dl->AddRectFilled(p0, p1, IM_COL32(255, 255, 255, int(a * 255.0f * (1.0f - 0.92f * e))), r);
    if (e <= 0.01f) return;
    // through the lens: the track, magnified (and its fill), within the pill
    const bool level = std::fabs(trackB.x - trackA.x) >= std::fabs(trackB.y - trackA.y);
    const float mag = 1.0f + 0.7f * e, bh = thick * mag * 0.5f;
    auto magnify = [&](float v, float at) { return at + (v - at) * mag; };
    ImVec2 q0, q1;
    float f0 = 0.0f, f1 = 0.0f;
    if (level) {
        const float ins = r - std::sqrt(std::max(0.0f, r * r - bh * bh)) + 1.0f;
        q0 = {std::max(p0.x + ins, magnify(std::min(trackA.x, trackB.x), c.x)), c.y - bh};
        q1 = {std::min(p1.x - ins, magnify(std::max(trackA.x, trackB.x), c.x)), c.y + bh};
        f0 = std::max(q0.x, magnify(std::min(fillA, fillB), c.x));
        f1 = std::min(q1.x, magnify(std::max(fillA, fillB), c.x));
    } else {
        q0 = {c.x - bh, std::max(p0.y + 1.0f, magnify(std::min(trackA.y, trackB.y), c.y))};
        q1 = {c.x + bh, std::min(p1.y - 1.0f, magnify(std::max(trackA.y, trackB.y), c.y))};
        f0 = std::max(q0.y, magnify(std::min(fillA, fillB), c.y));
        f1 = std::min(q1.y, magnify(std::max(fillA, fillB), c.y));
    }
    if (q1.x > q0.x && q1.y > q0.y) {
        dl->AddRectFilled(q0, q1, fade(back, e * s), bh);
        if (fillA != fillB && f1 > f0)
            dl->AddRectFilled(level ? ImVec2{f0, q0.y} : ImVec2{q0.x, f0}, level ? ImVec2{f1, q1.y} : ImVec2{q1.x, f1},
                              fade(fill, e * s), bh);
    }
    // the glass: a faint body, a bright rim, a fainter one inside, light along the top
    dl->AddRectFilled(p0, p1, IM_COL32(255, 255, 255, int(a * 22.0f * e)), r);
    dl->AddRect(p0, p1, IM_COL32(255, 255, 255, int(a * 230.0f * e)), r, 0, 1.0f);
    dl->AddRect({p0.x + 1.5f, p0.y + 1.5f}, {p1.x - 1.5f, p1.y - 1.5f}, IM_COL32(255, 255, 255, int(a * 55.0f * e)),
                std::max(0.0f, r - 1.5f), 0, 1.0f);
    dl->AddLine({p0.x + r, p0.y + 2.5f}, {p1.x - r, p0.y + 2.5f}, IM_COL32(255, 255, 255, int(a * 130.0f * e)), 1.0f);
}

// Horizontal slider drawn as a thin rounded track that thickens on hover.
// `value` is in [0,1]. Returns true while the user is changing it.
bool thinSlider(const char* id, ImVec2 pos, float width, float& value, float alpha,
                bool* released, float* hoverValue) {
    const float hitH = 18.0f;
    ImGui::SetCursorScreenPos({pos.x, pos.y - hitH * 0.5f});
    ImGui::InvisibleButton(id, {width, hitH});
    const ImGuiID itemId = ImGui::GetItemID();
    const bool hovered = ImGui::IsItemHovered();
    const bool active = ImGui::IsItemActive();
    if (released) *released = ImGui::IsItemDeactivated();

    const float mx = ImGui::GetIO().MousePos.x;
    const float t = std::clamp((mx - pos.x) / width, 0.0f, 1.0f);
    if (hoverValue) *hoverValue = (hovered || active) ? t : -1.0f;
    if (active) value = t;

    ImDrawList* dl = ImGui::GetWindowDrawList();
    const float th = (hovered || active) ? 5.0f : 3.0f;
    const ImVec2 a{pos.x, pos.y - th * 0.5f}, b{pos.x + width, pos.y + th * 0.5f};
    dl->AddRectFilled(a, b, col(1, 1, 1, 0.22f, alpha), th);
    dl->AddRectFilled(a, {pos.x + width * value, b.y}, col(1, 1, 1, 0.95f, alpha), th);
    liquidKnob(dl, {pos.x + width * value, pos.y}, itemId, hovered || active, active, alpha, pos, {pos.x + width, pos.y},
               th, col(1, 1, 1, 0.22f, alpha), pos.x, pos.x + width * value, col(1, 1, 1, 0.95f, alpha));
    return active;
}

const char* findSystemFont() {
    static const char* candidates[] = {
        "/System/Library/Fonts/SFNS.ttf",                       // macOS San Francisco
        "/System/Library/Fonts/Helvetica.ttc",
        "C:\\Windows\\Fonts\\segoeui.ttf",                      // Windows
        "/usr/share/fonts/truetype/inter/Inter-Regular.ttf",    // Linux
        "/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf",
    };
    for (const char* p : candidates)
        if (FILE* f = std::fopen(p, "rb")) { std::fclose(f); return p; }
    return nullptr;
}

// Fonts for the characters the main font lacks (Japanese, Chinese, Korean): in the menus of
// those languages and in file and track names. Glyphs are loaded only when a text needs them.
// Han characters look different in Chinese and Japanese, so the user's language goes first.
std::vector<const char*> findFallbackFonts() {
    const char* const japanese[] = {
        "/System/Library/Fonts/\xE3\x83\x92\xE3\x83\xA9\xE3\x82\xAE\xE3\x83\x8E\xE8\xA7\x92\xE3\x82\xB4\xE3\x82\xB7\xE3\x83\x83\xE3\x82\xAF W3.ttc",  // Hiragino Kaku Gothic
        "C:\\Windows\\Fonts\\YuGothM.ttc", "C:\\Windows\\Fonts\\meiryo.ttc"};
    const char* const chinese[] = {
        "/System/Library/Fonts/Hiragino Sans GB.ttc", "C:\\Windows\\Fonts\\msyh.ttc"};
    const char* const korean[] = {
        "/System/Library/Fonts/AppleSDGothicNeo.ttc", "C:\\Windows\\Fonts\\malgun.ttf"};
    const char* const noto[] = {  // Noto Sans CJK has all three
        "/usr/share/fonts/opentype/noto/NotoSansCJK-Regular.ttc", "/usr/share/fonts/noto-cjk/NotoSansCJK-Regular.ttc",
        "/usr/share/fonts/google-noto-cjk/NotoSansCJK-Regular.ttc"};
    std::vector<const char*> order;
    auto add = [&](const auto& list) { for (const char* p : list) order.push_back(p); };
    const std::string& lang = i18n::language();
    if (lang == "zh")      { add(chinese); add(japanese); add(korean); }
    else if (lang == "ko") { add(korean); add(japanese); add(chinese); }
    else                   { add(japanese); add(chinese); add(korean); }
    add(noto);
    std::vector<const char*> found;
    for (const char* p : order)
        if (FILE* f = std::fopen(p, "rb")) { std::fclose(f); found.push_back(p); }
    return found;
}


// ImGui's own colours (text, popups, separators...) for the current appearance.
void applyThemeColors() {
    ImGuiStyle& style = ImGui::GetStyle();
    style.Colors[ImGuiCol_Text] = TV(1, 1, 1, 0.95f);
    style.Colors[ImGuiCol_PopupBg] = TV(0.09f, 0.09f, 0.11f, 0.94f);
    style.Colors[ImGuiCol_Border] = TV(1, 1, 1, 0.08f);
    style.Colors[ImGuiCol_Header] = TV(1, 1, 1, 0.08f);
    style.Colors[ImGuiCol_HeaderHovered] = TV(1, 1, 1, 0.12f);
    style.Colors[ImGuiCol_HeaderActive] = TV(1, 1, 1, 0.18f);
    style.Colors[ImGuiCol_Separator] = TV(1, 1, 1, 0.10f);
    style.Colors[ImGuiCol_TextDisabled] = TV(1, 1, 1, 0.45f);
    style.Colors[ImGuiCol_CheckMark] = TV(1, 1, 1, 0.95f);
    // Tolga Player's turquoise instead of ImGui's default blue
    style.Colors[ImGuiCol_SliderGrab] = TV(0.18f, 0.80f, 0.76f, 1.0f);
    style.Colors[ImGuiCol_SliderGrabActive] = TV(0.30f, 0.88f, 0.84f, 1.0f);
    style.Colors[ImGuiCol_TextSelectedBg] = TV(0.18f, 0.80f, 0.76f, 0.35f);
    style.Colors[ImGuiCol_NavHighlight] = TV(0.18f, 0.80f, 0.76f, 1.0f);
}

std::string settingFile(const char* name) {
    std::string path;
    if (char* pref = SDL_GetPrefPath("", "Tolga")) {
        path = std::string(pref) + name;
        SDL_free(pref);
    }
    return path;
}
std::string themeFile() { return settingFile("theme.txt"); }
std::string qualityFile() { return settingFile("video-quality.txt"); }
std::string musicViewFile() { return settingFile("music-view.txt"); }
std::string nextEpisodeFile() { return settingFile("next-episode.txt"); }
std::string subStyleFile() { return settingFile("subtitle-style.txt"); }
std::string autoSubsFile() { return settingFile("auto-subtitles.txt"); }
std::string audioOutputFile() { return settingFile("audio-output.txt"); }
std::string remoteFile() { return settingFile("phone-remote.txt"); }

// The app icon, drawn: a turquoise tile with a white screen, the play mark and cast waves on
// both sides of it (same artwork as resources/macos/icon.svg).
void drawAppIcon(ImDrawList* dl, ImVec2 o, float s) {
    auto P = [&](float x, float y) { return ImVec2{o.x + (x - 100.0f) / 824.0f * s, o.y + (y - 100.0f) / 824.0f * s}; };
    const ImU32 top = IM_COL32(94, 240, 220, 255), bottom = IM_COL32(15, 149, 160, 255);
    const float r = s * 0.225f;
    // vertical gradient inside the rounded tile: draw thin rounded bands
    const int bands = 24;
    for (int i = 0; i < bands; ++i) {
        const float t0 = float(i) / bands, t1 = float(i + 1) / bands;
        const ImVec4 a = ImGui::ColorConvertU32ToFloat4(top), b = ImGui::ColorConvertU32ToFloat4(bottom);
        const float t = (t0 + t1) * 0.5f;
        const ImU32 c = ImGui::GetColorU32(ImVec4(a.x + (b.x - a.x) * t, a.y + (b.y - a.y) * t, a.z + (b.z - a.z) * t, 1));
        ImDrawFlags fl = ImDrawFlags_RoundCornersNone;
        if (i == 0) fl = ImDrawFlags_RoundCornersTop;
        if (i == bands - 1) fl = ImDrawFlags_RoundCornersBottom;
        const float y0 = o.y + s * t0, y1 = o.y + s * t1 + (i == bands - 1 ? 0.0f : 1.0f);
        dl->AddRectFilled({o.x, y0}, {o.x + s, y1}, c, (i == 0 || i == bands - 1) ? r : 0.0f, fl);
    }
    const ImU32 white = IM_COL32(255, 255, 255, 255), teal = IM_COL32(18, 164, 170, 255), coral = IM_COL32(232, 72, 63, 255);
    const float k = s / 824.0f;
    dl->AddRectFilled(P(230, 292), P(794, 712), white, 64.0f * k);
    dl->AddTriangleFilled(P(468, 432), P(588, 502), P(468, 572), teal);
    const ImVec2 c = P(512, 502);
    const float a40 = 40.0f * 3.14159265f / 180.0f, pi = 3.14159265f;
    for (const float wave : {150.0f, 210.0f}) {
        dl->PathArcTo(c, wave * k, -a40, a40, 16);
        dl->PathStroke(coral, 0, 30.0f * k);
        dl->PathArcTo(c, wave * k, pi - a40, pi + a40, 16);
        dl->PathStroke(coral, 0, 30.0f * k);
    }
}
// Text files are wrapped at ~80 columns; join the lines of each paragraph so the text wraps
// to the dialog. Paragraphs (blank-line separated) stay apart. `license`: a numbered clause
// or "(a)" item starts a new paragraph. Otherwise table rows (two spaces inside the line) and
// indented commands keep their own lines, as does the line after one ending in ':'.
std::string reflowText(const std::string& text, bool license) {
    std::string out, block;
    bool lineBreak = false;  // next line goes on a new line of the same block
    auto flush = [&] {
        if (block.empty()) return;
        if (!out.empty()) out += "\n\n";
        out += block;
        block.clear();
    };
    std::istringstream in(text);
    std::string line;
    while (std::getline(in, line)) {
        const size_t b = line.find_first_not_of(" \t\r");
        if (b == std::string::npos) { flush(); lineBreak = false; continue; }
        const size_t e = line.find_last_not_of(" \t\r");
        const std::string t = line.substr(b, e - b + 1);
        if (license) {
            if (!block.empty() && (std::isdigit((unsigned char)t[0]) || t[0] == '(')) flush();
            if (!block.empty()) block += ' ';
            block += t;
            continue;
        }
        const bool row = t.find("  ") != std::string::npos || b >= 4;
        std::string r = t;
        if (row) {  // columns padded for a fixed-width font: two spaces between them is enough here
            r.clear();
            for (char ch : t)
                if (!(ch == ' ' && r.size() >= 2 && r[r.size() - 1] == ' ' && r[r.size() - 2] == ' ')) r += ch;
        }
        if (block.empty())               block = r;
        else if (row || lineBreak)       block += "\n" + r;
        else                             block += ' ' + r;
        lineBreak = row || t.back() == ':';
    }
    flush();
    return out;
}

constexpr ImU32 kAccent = IM_COL32(34, 196, 186, 255);

// ISO 639-2 codes (what files and mpv use) -> English names for the language badges.
std::string languageName(const std::string& code) {
    static const std::pair<const char*, const char*> names[] = {
        {"tur", "Turkish"}, {"tr", "Turkish"}, {"eng", "English"}, {"en", "English"}, {"ger", "German"},
        {"deu", "German"}, {"de", "German"}, {"fre", "French"}, {"fra", "French"}, {"fr", "French"},
        {"spa", "Spanish"}, {"es", "Spanish"}, {"ita", "Italian"}, {"it", "Italian"}, {"rus", "Russian"},
        {"ru", "Russian"}, {"jpn", "Japanese"}, {"ja", "Japanese"}, {"chi", "Chinese"}, {"zho", "Chinese"},
        {"zh", "Chinese"}, {"kor", "Korean"}, {"ko", "Korean"}, {"ara", "Arabic"}, {"ar", "Arabic"},
        {"por", "Portuguese"}, {"pt", "Portuguese"}, {"dut", "Dutch"}, {"nld", "Dutch"}, {"nl", "Dutch"},
        {"pol", "Polish"}, {"pl", "Polish"}, {"swe", "Swedish"}, {"sv", "Swedish"}, {"gre", "Greek"},
        {"ell", "Greek"}, {"el", "Greek"}, {"aze", "Azerbaijani"}, {"az", "Azerbaijani"}, {"per", "Persian"},
        {"fas", "Persian"}, {"heb", "Hebrew"}, {"hin", "Hindi"}, {"ukr", "Ukrainian"}, {"dan", "Danish"},
        {"fin", "Finnish"}, {"nor", "Norwegian"}, {"cze", "Czech"}, {"ces", "Czech"}, {"hun", "Hungarian"},
        {"rum", "Romanian"}, {"ron", "Romanian"}, {"bul", "Bulgarian"}, {"tha", "Thai"}, {"th", "Thai"},
        {"vie", "Vietnamese"}, {"vi", "Vietnamese"}, {"ind", "Indonesian"}, {"id", "Indonesian"},
        {"may", "Malay"}, {"msa", "Malay"}, {"ms", "Malay"}, {"hrv", "Croatian"}, {"hr", "Croatian"},
        {"srp", "Serbian"}, {"sr", "Serbian"}, {"slo", "Slovak"}, {"slk", "Slovak"}, {"sk", "Slovak"},
        {"cat", "Catalan"}, {"ca", "Catalan"}, {"he", "Hebrew"}, {"hi", "Hindi"}, {"uk", "Ukrainian"},
        {"da", "Danish"}, {"fi", "Finnish"}, {"no", "Norwegian"}, {"nb", "Norwegian"}, {"nob", "Norwegian"},
        {"cs", "Czech"}, {"hu", "Hungarian"}, {"ro", "Romanian"}, {"bg", "Bulgarian"}, {"fil", "Filipino"},
        {"tl", "Filipino"}, {"est", "Estonian"}, {"et", "Estonian"}, {"lav", "Latvian"}, {"lv", "Latvian"},
        {"lit", "Lithuanian"}, {"lt", "Lithuanian"}, {"slv", "Slovenian"}, {"sl", "Slovenian"},
        {"ice", "Icelandic"}, {"isl", "Icelandic"}, {"is", "Icelandic"}, {"fa", "Persian"},
    };
    // "es-419", "en_GB", "pt-BR", "zh-Hans": the language, then where (or which writing) in brackets
    static const std::pair<const char*, const char*> regions[] = {
        {"419", "Latin America"}, {"gb", "UK"}, {"uk", "UK"}, {"us", "US"}, {"br", "Brazil"},
        {"pt", "Portugal"}, {"es", "Spain"}, {"mx", "Mexico"}, {"ca", "Canada"}, {"fr", "France"},
        {"be", "Belgium"}, {"ch", "Switzerland"}, {"at", "Austria"}, {"de", "Germany"}, {"au", "Australia"},
        {"in", "India"}, {"cn", "China"}, {"tw", "Taiwan"}, {"hk", "Hong Kong"}, {"hans", "Simplified"},
        {"hant", "Traditional"}, {"ar", "Argentina"}, {"nl", "Netherlands"}};
    std::string l = code;
    for (char& c : l) c = char(std::tolower(static_cast<unsigned char>(c)));
    std::string where;
    if (const size_t cut = l.find_first_of("-_"); cut != std::string::npos && cut > 0) {
        const std::string r = l.substr(cut + 1);
        l.erase(cut);
        for (const auto& [k, n] : regions)
            if (r == k) where = T(n);
        if (where.empty() && !r.empty()) {
            where = code.substr(cut + 1);
            for (char& c : where) c = char(std::toupper(static_cast<unsigned char>(c)));
        }
    }
    for (const auto& [k, n] : names)
        if (l == k) return where.empty() ? std::string(T(n)) : std::string(T(n)) + " (" + where + ")";
    if (l.empty() || l == "und") return {};
    return code;
}

std::string fileName(const std::string& path) {
    const size_t slash = path.find_last_of("/\\");
    return slash == std::string::npos ? path : path.substr(slash + 1);
}

// Whether the controls can show `text` properly: every character is in the font, and none
// belongs to a script that needs shaping or right-to-left layout (Arabic, Hebrew, Persian,
// Indic, Thai...), which ImGui draws as separate, reversed letters.
bool displayable(const std::string& text) {
    ImFont* font = ImGui::GetFont();
    const auto* p = reinterpret_cast<const unsigned char*>(text.c_str());
    const auto* end = p + text.size();
    while (p < end) {
        unsigned int c = *p;
        int n = c < 0x80 ? 1 : (c >> 5) == 0x6 ? 2 : (c >> 4) == 0xE ? 3 : (c >> 3) == 0x1E ? 4 : 0;
        if (n == 0 || p + n > end) return false;  // not UTF-8
        if (n > 1) c &= 0xFFu >> (n + 1);
        for (int i = 1; i < n; ++i) {
            if ((p[i] & 0xC0) != 0x80) return false;
            c = (c << 6) | (p[i] & 0x3F);
        }
        p += n;
        if (c > 0xFFFF && sizeof(ImWchar) == 2) return false;  // beyond what this ImGui build stores
        if ((c >= 0x0590 && c <= 0x0DFF) || (c >= 0x0E00 && c <= 0x0EFF) ||
            (c >= 0xFB1D && c <= 0xFDFF) || (c >= 0xFE70 && c <= 0xFEFF))
            return false;
        if (c > 0x7F && font && !font->IsGlyphInFont(ImWchar(c)))
            return false;
    }
    return true;
}

// "No Title (mov_text, Default)" / "Turkish.srt (subrip, External)" / "English (aac, 5.1, Default)"
std::string trackText(const Track& t) {
    std::string name = !t.title.empty() ? t.title : t.external ? fileName(t.externalFile) : T("No Title");
    if (!displayable(name)) {  // e.g. an Arabic title: show "Arabic" from the language code instead
        const std::string lang = languageName(t.lang);
        name = !lang.empty() ? lang : TF("Track {}", {std::to_string(t.id)});
    }
    std::vector<std::string> info;
    if (!t.codec.empty()) info.push_back(t.codec);
    if (t.type == "audio" && t.channels > 0)
        info.push_back(t.channels == 6 ? "5.1" : t.channels == 8 ? "7.1" : t.channels == 2 ? T("Stereo")
                                                                    : t.channels == 1 ? T("Mono")
                                                                    : TF("{} ch", {std::to_string(t.channels)}));
    if (t.type == "video" && t.width > 0) info.push_back(std::to_string(t.width) + "x" + std::to_string(t.height));
    if (t.type == "video" && t.fps > 0) {
        char f[24];
        std::snprintf(f, sizeof f, "%.3gfps", t.fps);
        info.push_back(f);
    }
    if (t.isDefault) info.push_back(T("Default"));
    if (t.forced) info.push_back(T("Forced"));
    if (t.external) info.push_back(T("External"));
    std::string out = name;
    if (!info.empty()) {
        out += " (";
        for (size_t i = 0; i < info.size(); ++i) out += (i ? ", " : "") + info[i];
        out += ")";
    }
    return out;
}

// iOS-style switch; returns true when clicked.
bool toggleSwitch(const char* id, ImVec2 pos, bool on) {
    const ImVec2 size{44, 24};
    ImGui::SetCursorScreenPos(pos);
    const bool clicked = ImGui::InvisibleButton(id, size);
    ImDrawList* dl = ImGui::GetWindowDrawList();
    dl->AddRectFilled(pos, {pos.x + size.x, pos.y + size.y}, on ? kAccent : TC(255, 255, 255, 45), size.y * 0.5f);
    const float kx = on ? pos.x + size.x - size.y * 0.5f : pos.x + size.y * 0.5f;
    dl->AddCircleFilled({kx, pos.y + size.y * 0.5f}, size.y * 0.5f - 3, TC(255, 255, 255, 250), 24);
    if (ImGui::IsItemHovered()) ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
    return clicked;
}

// Pill button with text; returns true when clicked.
bool pillButton(const char* label, ImVec2 pos, float height) {
    const ImVec2 ts = ImGui::CalcTextSize(label);
    const ImVec2 size{ts.x + 40, height};
    ImGui::SetCursorScreenPos(pos);
    ImGui::PushID(label);
    const bool clicked = ImGui::InvisibleButton("##pill", size);
    ImGui::PopID();
    const bool hov = ImGui::IsItemHovered();
    ImDrawList* dl = ImGui::GetWindowDrawList();
    dl->AddRectFilled(pos, {pos.x + size.x, pos.y + size.y}, TC(255, 255, 255, hov ? 40 : 26), 8.0f);
    dl->AddText({pos.x + 20, pos.y + (size.y - ts.y) * 0.5f}, TC(255, 255, 255, 240), label);
    if (hov) ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
    return clicked;
}

// Small tab icons
void iconPicture(ImDrawList* dl, ImVec2 c, ImU32 col) {
    dl->AddRect({c.x - 9, c.y - 7}, {c.x + 9, c.y + 7}, col, 2.5f, 0, 1.6f);
    dl->AddTriangleFilled({c.x - 6, c.y + 4}, {c.x - 1, c.y - 2}, {c.x + 3, c.y + 4}, col);
    dl->AddTriangleFilled({c.x + 1, c.y + 4}, {c.x + 4, c.y}, {c.x + 7, c.y + 4}, col);
    dl->AddCircleFilled({c.x + 4, c.y - 3}, 1.6f, col);
}

void iconWaveform(ImDrawList* dl, ImVec2 c, ImU32 col) {
    const float h[] = {4, 9, 13, 7, 11, 5, 3};
    for (int i = 0; i < 7; ++i) {
        const float x = c.x - 9 + i * 3.0f;
        dl->AddLine({x, c.y - h[i] * 0.5f}, {x, c.y + h[i] * 0.5f}, col, 1.6f);
    }
}

void iconBubble(ImDrawList* dl, ImVec2 c, ImU32 col) {
    dl->AddRectFilled({c.x - 9, c.y - 7}, {c.x + 9, c.y + 5}, col, 3.0f);
    dl->AddTriangleFilled({c.x - 6, c.y + 4}, {c.x - 6, c.y + 9}, {c.x - 1, c.y + 4}, col);
    const ImU32 hole = TC(40, 40, 46, 255);
    dl->AddLine({c.x - 5, c.y - 3}, {c.x + 2, c.y - 3}, hole, 1.5f);
    dl->AddLine({c.x + 4, c.y - 3}, {c.x + 5, c.y - 3}, hole, 1.5f);
    dl->AddLine({c.x - 5, c.y + 1}, {c.x - 2, c.y + 1}, hole, 1.5f);
    dl->AddLine({c.x, c.y + 1}, {c.x + 5, c.y + 1}, hole, 1.5f);
}

// A rounded list of tracks with "<None>" on top. `selected` is the chosen track ID (-1 = none).
// Returns true and sets `picked` when a row was clicked.
// `notHere`: rows it says yes to are dimmed and marked with `notHereLabel` (still clickable).
// A dimmed row can offer an action on a line of its own (`RowAction`, e.g. "Convert to text");
// while it runs for one row, that row shows its progress.

bool trackList(const char* id, const std::vector<const Track*>& tracks, int64_t selected, bool withNone,
               float width, int64_t& picked, bool (*notHere)(const Track&),
               const char* notHereLabel, RowAction* action) {
    const float rowH = 38.0f, actionH = 30.0f;
    const int rows = int(tracks.size()) + (withNone ? 1 : 0);
    auto rowTrack = [&](int r) -> const Track* {
        return withNone ? (r == 0 ? nullptr : tracks[size_t(r - 1)]) : tracks[size_t(r)];
    };
    auto hasAction = [&](const Track* t) {
        return t && action && action->label && notHere && notHere(*t) &&
               (action->busyId < 0 || action->busyId == t->id) &&
               !(action->done && std::find(action->done->begin(), action->done->end(), t->id) != action->done->end());
    };
    float total = 0;
    for (int r = 0; r < rows; ++r) total += rowH + (hasAction(rowTrack(r)) ? actionH : 0);
    const ImVec2 p0 = ImGui::GetCursorScreenPos();
    const ImVec2 p1{p0.x + width, p0.y + std::max(total, rowH) + 8};
    ImDrawList* dl = ImGui::GetWindowDrawList();
    dl->AddRectFilled(p0, p1, TC(255, 255, 255, 10), 10.0f);
    dl->AddRect(p0, p1, TC(255, 255, 255, 22), 10.0f);

    bool clicked = false;
    ImGui::PushID(id);
    float rowY = p0.y + 4;
    for (int r = 0; r < rows; ++r) {
        const Track* t = rowTrack(r);
        const int64_t tid = t ? t->id : -1;
        const bool withAction = hasAction(t);
        const ImVec2 a{p0.x + 4, rowY};
        const ImVec2 b{p1.x - 4, a.y + rowH};
        rowY += rowH + (withAction ? actionH : 0);
        if (withAction && action->busyId == tid) {
            // the work in progress: the row fills up in the accent colour, with a bar at its foot
            const float f = std::clamp(action->progress, 0.0f, 1.0f);
            const float x1 = a.x + (b.x - a.x) * f;
            dl->AddRectFilled(a, {x1, b.y + actionH}, (kAccent & 0x00FFFFFF) | (40u << 24), 7.0f);
            dl->AddRectFilled({a.x + 10, b.y + actionH - 5}, {b.x - 10, b.y + actionH - 2}, TC(255, 255, 255, 20), 1.5f);
            dl->AddRectFilled({a.x + 10, b.y + actionH - 5}, {a.x + 10 + (b.x - a.x - 20) * f, b.y + actionH - 2},
                              kAccent, 1.5f);
        }
        ImGui::SetCursorScreenPos(a);
        ImGui::PushID(r);
        if (ImGui::InvisibleButton("##row", {b.x - a.x, rowH})) {
            picked = tid;
            clicked = true;
        }
        const bool hov = ImGui::IsItemHovered();
        ImGui::PopID();
        if (hov) dl->AddRectFilled(a, b, TC(255, 255, 255, 14), 7.0f);
        if (r > 0) dl->AddLine({a.x + 10, a.y}, {b.x - 10, a.y}, TC(255, 255, 255, 18));
        if (tid == selected) dl->AddRectFilled({a.x + 8, a.y + 9}, {a.x + 11, b.y - 9}, kAccent, 1.5f);

        const float ty = a.y + (rowH - ImGui::GetTextLineHeight()) * 0.5f;
        float right = b.x - 10;
        if (t) {
            const bool dim = notHere && notHere(*t);
            auto badge = [&](const std::string& label, ImU32 fill, ImU32 ink) {
                const ImVec2 ls = ImGui::CalcTextSize(label.c_str());
                const ImVec2 ba{right - ls.x - 12, a.y + 8}, bb{right, b.y - 8};
                dl->AddRectFilled(ba, bb, fill, 5.0f);
                dl->AddText({ba.x + 6, ty}, ink, label.c_str());
                right = ba.x - 8;
            };
            if (dim && notHereLabel) badge(notHereLabel, TC(255, 255, 255, 16), TC(255, 255, 255, 140));
            const std::string lang = languageName(t->lang);
            if (!lang.empty()) badge(lang, TC(255, 255, 255, dim ? 20 : 34), TC(255, 255, 255, dim ? 120 : 220));
            const std::string text = trackText(*t);
            dl->PushClipRect({a.x + 20, a.y}, {right, b.y}, true);
            dl->AddText({a.x + 22, ty}, TC(255, 255, 255, dim ? 110 : 240), text.c_str());
            dl->PopClipRect();
        } else {
            dl->AddText({a.x + 22, ty}, TC(255, 255, 255, 110), T("<None>"));
        }
        if (withAction) {
            // its own line under the row (below the row's hover box, not on it): a link, or the
            // progress while it runs
            const float ly = b.y + 4;
            if (action->busyId == tid) {
                dl->AddText({a.x + 22, ly}, kAccent, action->busyLabel.c_str());
            } else {
                const ImVec2 ls = ImGui::CalcTextSize(action->label);
                const ImVec2 la{a.x + 16, ly - 3}, lb{a.x + 28 + ls.x, ly + ls.y + 3};
                ImGui::SetCursorScreenPos(la);
                ImGui::PushID(int(r + 10000));
                if (ImGui::InvisibleButton("##action", {lb.x - la.x, lb.y - la.y})) action->clicked = tid;
                const bool ahov = ImGui::IsItemHovered();
                ImGui::PopID();
                if (ahov) {
                    dl->AddRectFilled(la, lb, (kAccent & 0x00FFFFFF) | (36u << 24), 5.0f);
                    ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
                }
                dl->AddText({a.x + 22, ly}, kAccent, action->label);
            }
        }
    }
    ImGui::PopID();
    ImGui::SetCursorScreenPos({p0.x, p1.y});
    ImGui::Dummy({width, 0});
    return clicked;
}

// A rounded list of choices like trackList's; returns true and sets `picked` when a row was clicked.
bool choiceList(const char* id, const std::vector<std::string>& labels, int selected, float width, int& picked) {
    const float rowH = 38.0f;
    const ImVec2 p0 = ImGui::GetCursorScreenPos();
    const ImVec2 p1{p0.x + width, p0.y + std::max<int>(int(labels.size()), 1) * rowH + 8};
    ImDrawList* dl = ImGui::GetWindowDrawList();
    dl->AddRectFilled(p0, p1, TC(255, 255, 255, 10), 10.0f);
    dl->AddRect(p0, p1, TC(255, 255, 255, 22), 10.0f);
    bool clicked = false;
    ImGui::PushID(id);
    for (int r = 0; r < int(labels.size()); ++r) {
        const ImVec2 a{p0.x + 4, p0.y + 4 + r * rowH};
        const ImVec2 b{p1.x - 4, a.y + rowH};
        ImGui::SetCursorScreenPos(a);
        ImGui::PushID(r);
        if (ImGui::InvisibleButton("##row", {b.x - a.x, rowH})) {
            picked = r;
            clicked = true;
        }
        const bool hov = ImGui::IsItemHovered();
        ImGui::PopID();
        if (hov) dl->AddRectFilled(a, b, TC(255, 255, 255, 14), 7.0f);
        if (r > 0) dl->AddLine({a.x + 10, a.y}, {b.x - 10, a.y}, TC(255, 255, 255, 18));
        if (r == selected) dl->AddRectFilled({a.x + 8, a.y + 9}, {a.x + 11, b.y - 9}, kAccent, 1.5f);
        const float ty = a.y + (rowH - ImGui::GetTextLineHeight()) * 0.5f;
        dl->PushClipRect({a.x + 20, a.y}, {b.x - 10, b.y}, true);
        dl->AddText({a.x + 22, ty}, TC(255, 255, 255, 240), labels[size_t(r)].c_str());
        dl->PopClipRect();
    }
    ImGui::PopID();
    ImGui::SetCursorScreenPos({p0.x, p1.y});
    ImGui::Dummy({width, 0});
    return clicked;
}

// A group of settings that opens with a click (Settings > General): its name, what it is set to
// now (dim, on the right) and a chevron. Returns true when clicked.
bool foldHeader(const char* id, const char* title, const std::string& value, float width, bool open) {
    const ImVec2 p = ImGui::GetCursorScreenPos();
    const float h = 48.0f;
    ImGui::PushID(id);
    const bool clicked = ImGui::InvisibleButton("##fold", {width, h});
    const bool hov = ImGui::IsItemHovered();
    ImGui::PopID();
    if (hov) ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
    ImDrawList* dl = ImGui::GetWindowDrawList();
    ImFont* font = ImGui::GetFont();
    dl->AddRectFilled(p, {p.x + width, p.y + h}, TC(255, 255, 255, open ? 16 : hov ? 16 : 9), 10.0f);
    const float fs = 16.0f;
    const ImVec2 ts = font->CalcTextSizeA(fs, FLT_MAX, 0.0f, title);
    dl->AddText(font, fs, {p.x + 16, p.y + (h - fs) * 0.5f}, TC(255, 255, 255, 240), title);
    // the chevron: right when closed, down when open
    const ImVec2 c{p.x + width - 22, p.y + h * 0.5f};
    const ImU32 cc = TC(255, 255, 255, 150);
    if (open) dl->AddPolyline(std::array<ImVec2, 3>{ImVec2{c.x - 5, c.y - 2.5f}, ImVec2{c.x, c.y + 2.5f}, ImVec2{c.x + 5, c.y - 2.5f}}.data(), 3, cc, 0, 1.8f);
    else      dl->AddPolyline(std::array<ImVec2, 3>{ImVec2{c.x - 2.5f, c.y - 5}, ImVec2{c.x + 2.5f, c.y}, ImVec2{c.x - 2.5f, c.y + 5}}.data(), 3, cc, 0, 1.8f);
    if (!value.empty() && !open) {
        const float vfs = ImGui::GetFontSize();
        const float left = p.x + 16 + ts.x + 18, right = c.x - 16;
        // (too long for the room left: cut, with an ellipsis, never in the middle of a letter)
        std::string v = value;
        auto width = [&](const std::string& t) { return font->CalcTextSizeA(vfs, FLT_MAX, 0.0f, t.c_str()).x; };
        if (right > left && width(v) > right - left) {
            while (!v.empty() && width(v + "\xE2\x80\xA6") > right - left) {
                v.pop_back();
                while (!v.empty() && (static_cast<unsigned char>(v.back()) & 0xC0) == 0x80) v.pop_back();
            }
            v += "\xE2\x80\xA6";
        }
        if (right > left)
            dl->AddText(font, vfs, {right - width(v), p.y + (h - vfs) * 0.5f}, TC(255, 255, 255, 120), v.c_str());
    }
    ImGui::SetCursorScreenPos({p.x, p.y + h + (open ? 10.0f : 8.0f)});
    ImGui::Dummy({width, 0});
    return clicked;
}

// "1  Primary ............ [switch]" section header; returns true if the switch was clicked.
bool sectionHeader(const char* number, const char* title, float width, const bool* toggle) {
    const ImVec2 p = ImGui::GetCursorScreenPos();
    ImDrawList* dl = ImGui::GetWindowDrawList();
    float x = p.x;
    if (number) {
        dl->AddRectFilled({x, p.y + 4}, {x + 18, p.y + 22}, TC(255, 255, 255, 60), 4.0f);
        const ImVec2 ns = ImGui::CalcTextSize(number);
        dl->AddText({x + 9 - ns.x * 0.5f, p.y + 13 - ns.y * 0.5f}, TC(20, 20, 24, 255), number);
        x += 28;
    }
    dl->AddText(ImGui::GetFont(), 17.0f, {x, p.y + 3}, TC(255, 255, 255, 245), title);
    bool clicked = false;
    if (toggle) {
        ImGui::PushID(title);
        clicked = toggleSwitch("##sw", {p.x + width - 44, p.y + 1}, *toggle);
        ImGui::PopID();
    }
    ImGui::SetCursorScreenPos({p.x, p.y + 36});
    ImGui::Dummy({width, 0});
    return clicked;
}


// Rounded text field; returns true when Enter was pressed.
bool textField(const char* id, char* buf, size_t size, float width, ImGuiInputTextFlags flags,
               const char* hint) {
    ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, {10, 8});
    ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, 8.0f);
    ImGui::PushStyleColor(ImGuiCol_FrameBg, TV(1, 1, 1, 0.07f));
    ImGui::PushStyleColor(ImGuiCol_FrameBgHovered, TV(1, 1, 1, 0.10f));
    ImGui::PushStyleColor(ImGuiCol_FrameBgActive, TV(1, 1, 1, 0.12f));
    ImGui::SetNextItemWidth(width);
    const bool enter = hint ? ImGui::InputTextWithHint(id, hint, buf, size, flags | ImGuiInputTextFlags_EnterReturnsTrue)
                            : ImGui::InputText(id, buf, size, flags | ImGuiInputTextFlags_EnterReturnsTrue);
    ImGui::PopStyleColor(3);
    ImGui::PopStyleVar(2);
    return enter;
}

void label(const char* text) {
    ImGui::PushStyleColor(ImGuiCol_Text, TV(1, 1, 1, 0.55f));
    ImGui::TextUnformatted(text);
    ImGui::PopStyleColor();
}

// "‹ Title" header row; returns true when the back button was clicked.
bool backHeader(const char* title) {
    const ImVec2 p = ImGui::GetCursorScreenPos();
    ImGui::SetCursorScreenPos(p);
    const bool back = ImGui::InvisibleButton("##back", {30, 28});
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const ImVec2 c{p.x + 10, p.y + 14};
    dl->AddLine({c.x + 4, c.y - 7}, {c.x - 3, c.y}, TC(255, 255, 255, 230), 2.0f);
    dl->AddLine({c.x - 3, c.y}, {c.x + 4, c.y + 7}, TC(255, 255, 255, 230), 2.0f);
    if (ImGui::IsItemHovered()) ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
    dl->AddText(ImGui::GetFont(), 17.0f, {p.x + 30, p.y + 4}, TC(255, 255, 255, 245), title);
    ImGui::SetCursorScreenPos({p.x, p.y + 40});
    return back;
}


void iconClock(ImDrawList* dl, ImVec2 c, ImU32 col) {
    dl->AddCircle(c, 7.5f, col, 24, 1.6f);
    dl->AddLine(c, {c.x, c.y - 4.5f}, col, 1.6f);
    dl->AddLine(c, {c.x + 3.5f, c.y + 1.5f}, col, 1.6f);
}

void iconSliders(ImDrawList* dl, ImVec2 c, ImU32 col) {
    const float ys[] = {-2.5f, 3.0f, -4.0f};
    for (int i = 0; i < 3; ++i) {
        const float x = c.x - 5 + i * 5.0f;
        dl->AddLine({x, c.y - 7}, {x, c.y + 7}, col, 1.4f);
        dl->AddRectFilled({x - 2.2f, c.y + ys[i] - 1.6f}, {x + 2.2f, c.y + ys[i] + 1.6f}, col, 1.0f);
    }
}

// Rounded card background from the cursor down to `height`; returns its top-left corner.
// What a card's own title row takes; left out in a group (panelGroup), whose header names it.

ImVec2 card(float width, float height) {
    const ImVec2 p = ImGui::GetCursorScreenPos();
    ImDrawList* dl = ImGui::GetWindowDrawList();
    dl->AddRectFilled(p, {p.x + width, p.y + height}, TC(255, 255, 255, 10), 10.0f);
    dl->AddRect(p, {p.x + width, p.y + height}, TC(255, 255, 255, 22), 10.0f);
    return p;
}



void iconAspect(ImDrawList* dl, ImVec2 c, ImU32 col) {
    dl->AddRect({c.x - 8, c.y - 6}, {c.x + 8, c.y + 6}, col, 2.0f, 0, 1.5f);
    dl->AddLine({c.x - 4, c.y - 6}, {c.x - 4, c.y + 6}, col, 1.2f);
    dl->AddLine({c.x - 8, c.y}, {c.x - 4, c.y}, col, 1.2f);
}
void iconCrop(ImDrawList* dl, ImVec2 c, ImU32 col) {
    dl->AddLine({c.x - 4, c.y - 8}, {c.x - 4, c.y + 4}, col, 1.6f);
    dl->AddLine({c.x - 8, c.y + 4}, {c.x + 6, c.y + 4}, col, 1.6f);
    dl->AddLine({c.x - 8, c.y - 4}, {c.x + 4, c.y - 4}, col, 1.6f);
    dl->AddLine({c.x + 4, c.y - 4}, {c.x + 4, c.y + 8}, col, 1.6f);
}
void iconRotate(ImDrawList* dl, ImVec2 c, ImU32 col) {
    dl->AddRect({c.x - 7, c.y - 3}, {c.x + 4, c.y + 8}, col, 1.5f, 0, 1.5f);
    dl->PathArcTo({c.x - 1, c.y - 2}, 6.0f, 3.6f, 5.6f, 10);
    dl->PathStroke(col, 0, 1.4f);
    dl->AddTriangleFilled({c.x + 4, c.y - 9}, {c.x + 6, c.y - 4}, {c.x + 1, c.y - 5}, col);
}
void iconSpeed(ImDrawList* dl, ImVec2 c, ImU32 col) {
    for (float dx : {-5.0f, 1.0f}) {
        dl->AddLine({c.x + dx - 2, c.y - 6}, {c.x + dx + 3, c.y}, col, 1.6f);
        dl->AddLine({c.x + dx + 3, c.y}, {c.x + dx - 2, c.y + 6}, col, 1.6f);
    }
}
void iconChip(ImDrawList* dl, ImVec2 c, ImU32 col) {
    dl->AddRect({c.x - 6, c.y - 6}, {c.x + 6, c.y + 6}, col, 2.0f, 0, 1.4f);
    dl->AddRect({c.x - 2.5f, c.y - 2.5f}, {c.x + 2.5f, c.y + 2.5f}, col, 0.5f, 0, 1.2f);
    for (int i = -1; i <= 1; ++i) {
        const float o = i * 3.5f;
        dl->AddLine({c.x + o, c.y - 9}, {c.x + o, c.y - 6}, col, 1.2f);
        dl->AddLine({c.x + o, c.y + 6}, {c.x + o, c.y + 9}, col, 1.2f);
        dl->AddLine({c.x - 9, c.y + o}, {c.x - 6, c.y + o}, col, 1.2f);
        dl->AddLine({c.x + 6, c.y + o}, {c.x + 9, c.y + o}, col, 1.2f);
    }
}

// Segmented control (IINA style): returns the clicked index or -1.
int segmented(const char* id, const char* const* labels, int count, int selected, ImVec2 pos, float maxW) {
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const float padX = 12.0f, h = 30.0f;
    float total = 0;
    std::vector<float> widths;
    for (int i = 0; i < count; ++i) {
        widths.push_back(ImGui::CalcTextSize(T(labels[i])).x + padX * 2);
        total += widths.back();
    }
    const float scale = total > maxW ? maxW / total : 1.0f;  // squeeze when the panel is narrow
    dl->AddRectFilled(pos, {pos.x + total * scale, pos.y + h}, TC(255, 255, 255, 22), 7.0f);
    int clicked = -1;
    float x = pos.x;
    ImGui::PushID(id);
    // the selected one: a capsule of glass that slides to it
    if (selected >= 0 && selected < count) {
        float sx = pos.x;
        for (int i = 0; i < selected; ++i) sx += widths[size_t(i)] * scale;
        const float sw = widths[size_t(selected)] * scale;
        const ImGuiID key = ImGui::GetID("##segpill");
        const float ax = animateTo(key, sx - pos.x, 18.0f, true) + pos.x;
        const float aw = animateTo(key + 1, sw, 18.0f, true);
        glassBlob(dl, {ax, pos.y}, {ax + aw, pos.y + h}, 7.0f, TC(34, 196, 186, 255), 1.0f);
    }
    for (int i = 0; i < count; ++i) {
        const float w = widths[size_t(i)] * scale;
        ImGui::SetCursorScreenPos({x, pos.y});
        ImGui::PushID(i);
        if (ImGui::InvisibleButton("##seg", {w, h})) clicked = i;
        const bool hov = ImGui::IsItemHovered();
        ImGui::PopID();
        if (i != selected && hov) dl->AddRectFilled({x, pos.y}, {x + w, pos.y + h}, TC(255, 255, 255, 18), 7.0f);
        if (i > 0 && i != selected && i - 1 != selected)
            dl->AddLine({x, pos.y + 8}, {x, pos.y + h - 8}, TC(255, 255, 255, 50));
        const ImVec2 ts = ImGui::CalcTextSize(T(labels[i]));
        dl->AddText({x + (w - ts.x) * 0.5f, pos.y + (h - ts.y) * 0.5f}, TC(255, 255, 255, 240), T(labels[i]));
        x += w;
    }
    ImGui::PopID();
    return clicked;
}



std::string clockText(double t) {
    if (!(t >= 0)) return "--:--";
    const int s = int(t + 0.5), h = s / 3600, m = (s / 60) % 60, sec = s % 60;
    char b[32];
    if (h > 0) std::snprintf(b, sizeof b, "%d:%02d:%02d", h, m, sec);
    else       std::snprintf(b, sizeof b, "%02d:%02d", m, sec);
    return b;
}

void iconRepeat(ImDrawList* dl, ImVec2 c, ImU32 col, bool one) {
    dl->AddLine({c.x - 7, c.y + 1}, {c.x - 7, c.y - 3}, col, 1.5f);
    dl->AddLine({c.x - 7, c.y - 3}, {c.x + 6, c.y - 3}, col, 1.5f);
    dl->AddTriangleFilled({c.x + 4, c.y - 6}, {c.x + 8, c.y - 3}, {c.x + 4, c.y}, col);
    dl->AddLine({c.x + 7, c.y - 1}, {c.x + 7, c.y + 3}, col, 1.5f);
    dl->AddLine({c.x + 7, c.y + 3}, {c.x - 6, c.y + 3}, col, 1.5f);
    dl->AddTriangleFilled({c.x - 4, c.y}, {c.x - 8, c.y + 3}, {c.x - 4, c.y + 6}, col);
    if (one) dl->AddText(ImGui::GetFont(), 10.0f, {c.x + 6, c.y - 13}, col, "1");
}

void iconShuffle(ImDrawList* dl, ImVec2 c, ImU32 col) {
    dl->AddBezierCubic({c.x - 8, c.y - 4}, {c.x - 1, c.y - 4}, {c.x - 1, c.y + 4}, {c.x + 6, c.y + 4}, col, 1.5f);
    dl->AddBezierCubic({c.x - 8, c.y + 4}, {c.x - 1, c.y + 4}, {c.x - 1, c.y - 4}, {c.x + 6, c.y - 4}, col, 1.5f);
    dl->AddTriangleFilled({c.x + 5, c.y - 7}, {c.x + 9, c.y - 4}, {c.x + 5, c.y - 1}, col);
    dl->AddTriangleFilled({c.x + 5, c.y + 1}, {c.x + 9, c.y + 4}, {c.x + 5, c.y + 7}, col);
}

void iconSort(ImDrawList* dl, ImVec2 c, ImU32 col) {
    dl->AddLine({c.x - 4, c.y + 7}, {c.x - 4, c.y - 6}, col, 1.5f);
    dl->AddTriangleFilled({c.x - 8, c.y - 3}, {c.x - 4, c.y - 8}, {c.x, c.y - 3}, col);
    dl->AddLine({c.x + 4, c.y - 7}, {c.x + 4, c.y + 6}, col, 1.5f);
    dl->AddTriangleFilled({c.x, c.y + 3}, {c.x + 4, c.y + 8}, {c.x + 8, c.y + 3}, col);
}

void iconTrash(ImDrawList* dl, ImVec2 c, ImU32 col) {
    dl->AddLine({c.x - 7, c.y - 5}, {c.x + 7, c.y - 5}, col, 1.5f);
    dl->AddLine({c.x - 2, c.y - 7}, {c.x + 2, c.y - 7}, col, 1.5f);
    dl->AddRect({c.x - 5, c.y - 5}, {c.x + 5, c.y + 7}, col, 1.5f, 0, 1.5f);
    dl->AddLine({c.x - 1.5f, c.y - 2}, {c.x - 1.5f, c.y + 4}, col, 1.2f);
    dl->AddLine({c.x + 1.5f, c.y - 2}, {c.x + 1.5f, c.y + 4}, col, 1.2f);
}

void iconChapters(ImDrawList* dl, ImVec2 c, ImU32 col) {
    dl->AddRect({c.x - 8, c.y - 7}, {c.x + 8, c.y + 7}, col, 2.0f, 0, 1.4f);
    for (int i = 0; i < 3; ++i) {
        const float y = c.y - 3.5f + i * 3.5f;
        dl->AddLine({c.x - 5, y}, {c.x - 2, y}, col, 1.2f);
        dl->AddLine({c.x, y}, {c.x + 5, y}, col, 1.2f);
    }
}

// Footer icon button; returns true when clicked.
bool footerButton(const char* id, ImVec2 c, bool active, void (*draw)(ImDrawList*, ImVec2, ImU32)) {
    ImGui::SetCursorScreenPos({c.x - 13, c.y - 13});
    const bool clicked = ImGui::InvisibleButton(id, {26, 26});
    const bool hov = ImGui::IsItemHovered();
    ImDrawList* dl = ImGui::GetWindowDrawList();
    if (hov) dl->AddCircleFilled(c, 13, TC(255, 255, 255, 20), 20);
    draw(dl, c, active ? TC(110, 165, 255, 255) : TC(255, 255, 255, hov ? 235 : 170));
    return clicked;
}


// What a media server calls a series: the title up to its first digit (an episode number,
// "S01E02", a year), letters only, lower case. "Young Sheldon S07E05" and "Young.Sheldon.7x06"
// are both "youngsheldon". Empty for a title that starts with a digit.

std::string displayName(const PlaylistEntry& e) {
    if (!e.title.empty()) return e.title;
    if (std::string given = givenTitle(e.path); !given.empty()) return given;
    const size_t slash = e.path.find_last_of("/\\");
    return slash == std::string::npos ? e.path : e.path.substr(slash + 1);
}


// "2016-07-09" -> "9 Jul 2016"
std::string prettyDate(const std::string& iso) {
    static const char* months[] = {"Jan", "Feb", "Mar", "Apr", "May", "Jun",
                                   "Jul", "Aug", "Sep", "Oct", "Nov", "Dec"};
    if (iso.size() < 10) return iso;
    const int y = std::atoi(iso.substr(0, 4).c_str()), m = std::atoi(iso.substr(5, 2).c_str()),
              d = std::atoi(iso.substr(8, 2).c_str());
    if (m < 1 || m > 12) return iso;
    // day, month, year; a language can reorder them ("{2}年{1}{0}日")
    return TF("{0} {1} {2}", {std::to_string(d), T(months[m - 1]), std::to_string(y)});
}

// Upper-case text button (dialog footer); returns true when clicked.
bool textButton(const char* label, ImVec2 rightEdge, ImU32 color, bool enabled, float* widthOut) {
    const ImVec2 ts = ImGui::CalcTextSize(label);
    const ImVec2 pos{rightEdge.x - ts.x, rightEdge.y};
    if (widthOut) *widthOut = ts.x;
    ImGui::SetCursorScreenPos({pos.x - 6, pos.y - 6});
    ImGui::PushID(label);
    const bool clicked = ImGui::InvisibleButton("##tb", {ts.x + 12, ts.y + 12}) && enabled;
    const bool hov = ImGui::IsItemHovered() && enabled;
    ImGui::PopID();
    const ImU32 c = enabled ? (hov ? TC(255, 255, 255, 255) : color) : TC(255, 255, 255, 70);
    ImGui::GetWindowDrawList()->AddText(pos, c, label);
    if (hov) ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
    return clicked;
}


}  // namespace ovl
