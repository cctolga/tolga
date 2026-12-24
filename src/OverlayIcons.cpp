// The overlay's icons, drawn as shapes (play, pause, the cast and gear icons and the rest).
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

}  // namespace ovl
