#include "Overlay.h"
#include "Keymap.h"
#include <cstdlib>
#include <limits>
#include "I18n.h"
#include "Paths.h"
#include "tolga/AirPlayApi.h"
#include "MpvPlayer.h"
#include "OpenSubtitles.h"
#include "MediaUtils.h"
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
using namespace ovl;

bool Overlay::glassBehind(int slot, float radius, bool thick, float alpha, bool measure) {
    const ImVec2 p0 = ImGui::GetWindowPos(), sz = ImGui::GetWindowSize();
    return glassAt(ImGui::GetWindowDrawList(), p0, {p0.x + sz.x, p0.y + sz.y}, slot, radius, thick, alpha, measure);
}

bool Overlay::glassAt(ImDrawList* dl, ImVec2 p0, ImVec2 p1, int slot, float radius, bool thick, float alpha, bool measure) {
    if (!glassOn() || alpha <= 0.0f) return false;
    dl->PushClipRect(p0, p1, false);  // (the callback gets the rectangle as its clip rectangle)
    dl->AddCallback(m_glassCallback, RenderThread::glassData(alpha, g_light, radius, slot, thick, measure));
    dl->AddCallback(ImGui::GetPlatformIO().DrawCallback_ResetRenderState, nullptr);
    dl->PopClipRect();
    return true;
}

bool Overlay::setGlassLuma(float luma) {
    if (!m_glassCallback || luma < 0.0f) return false;
    // the glass as it comes out: the video's brightness through the look's tint (GlassGl's shader)
    const float glassLuma = g_light ? luma * 0.64f + 0.96f * 0.36f : luma * 0.70f + 0.05f * 0.30f + 0.045f;
    // dark ink above 0.60, light below 0.48, as it was in between (no flicker on a scene near the line)
    const int ink = glassLuma > 0.60f ? 1 : glassLuma < 0.48f ? 0 : (m_glassInk < 0 ? (g_light ? 1 : 0) : m_glassInk);
    const bool changed = ink != m_glassInk;
    m_glassInk = ink;
    return changed;
}

void Overlay::drawControls(const PlayerState& st, bool fullscreen, const AirPlayView& airplay, OverlayActions& out) {
    ImVec2 size = ImGui::GetIO().DisplaySize;
    size.x -= m_panelVisibleW + m_leftVisibleW;  // keep the bar between the playlist and the side panel
    const float a = m_alpha;

    // A fixed width, like IINA and QuickTime: the bar keeps its size while the window is
    // resized and only gets narrower when the window itself is too narrow for it.
    // It stops getting narrower where the volume slider would no longer fit beside the playlist
    // button, the speaker and the transport (kBarMinW): the window can't be made narrower than
    // that either (App: SDL_SetWindowMinimumSize), so nothing is dropped from the bar.
    constexpr float kBarW = 540.0f;
    const float panelW = std::max(kBarMinW, std::min(kBarW, size.x - 32.0f));
    const float panelH = kPanelH;
    const ImVec2 p0{m_leftVisibleW + (size.x - panelW) * 0.5f, size.y - panelH - kPanelBottom};
    const ImVec2 p1{p0.x + panelW, p0.y + panelH};

    ImGui::SetNextWindowPos(p0);
    ImGui::SetNextWindowSize({panelW, panelH});
    // with the glass (GPU) the bar's background is the blurred video itself, drawn first below
    const ImDrawCallback reset = ImGui::GetPlatformIO().DrawCallback_ResetRenderState;
    const bool glass = m_glassCallback && reset;
    ImGui::PushStyleColor(ImGuiCol_WindowBg, glass ? TV(0, 0, 0, 0) : TV(0.07f, 0.07f, 0.09f, (g_light ? 0.86f : 0.72f) * a));  // light: less of the video through
    ImGui::Begin("##controls", nullptr,
                 ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove |
                 ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoScrollWithMouse);
    ImGui::PopStyleColor();
    ImDrawList* dl = ImGui::GetWindowDrawList();
    // the bar's ink follows the glass, not the look (g_light, as TV() reads it, swapped for the bar
    // and put back at the end)
    struct InkBack { bool was; ~InkBack() { g_light = was; } } inkBack{g_light};
    if (glass) {
        glassBehind(0, 16.0f, false, a, true);
        if (m_glassInk >= 0) g_light = m_glassInk == 1;
    } else {
        // hairline border gives the "glass" panel some definition
        dl->AddRect(p0, p1, col(1, 1, 1, 0.08f, a), 16.0f, 0, 1.0f);
    }

    m_hoveringPanel = ImGui::IsWindowHovered(ImGuiHoveredFlags_AllowWhenBlockedByActiveItem);

    // While casting the panel is a remote for the Apple TV: time comes from the TV.
    // Volume stays with the TV's own remote, so that slider is disabled.
    const CastStatus* cast = airplay.cast && airplay.cast->active() ? airplay.cast : nullptr;
    const double timePos  = cast ? cast->position : st.timePos;
    const double duration = cast ? cast->duration : st.duration;
    const bool   paused   = cast ? cast->phase == CastStatus::Phase::Paused ||
                                   cast->phase == CastStatus::Phase::Ended
                                 : st.paused;

    // IINA-style layout:
    //   row 1: playlist + volume on the left, transport in the middle, AirPlay / fullscreen / settings on the right
    //   row 2: elapsed time | seek bar | duration
    const float pad = 20.0f;
    const float row1 = p0.y + 32.0f;
    const float rowY = p0.y + 70.0f;
    const ImU32 white = col(1, 1, 1, 0.95f, a);
    const ImU32 dimmed = col(1, 1, 1, cast ? 0.30f : 0.95f, a);

    // ---- right cluster (from the right edge): settings, fullscreen, AirPlay
    const float step = 38.0f;
    const ImVec2 gearC{p1.x - pad - 10, row1};
    if (iconButton("##settings", gearC, 15, a)) togglePanel(m_panelTab);
    iconGear(dl, gearC, 18, white, m_panelOpen);
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayNormal)) tooltip("%s", T("Settings"));

    const ImVec2 fsC{gearC.x - step, row1};
    if (iconButton("##fs", fsC, 15, a)) out.toggleFullscreen = true;
    iconFullscreen(dl, fsC, 18, white, fullscreen);

    const ImVec2 pipC{fsC.x - step, row1};
    if (iconButton("##pip", pipC, 15, a)) out.togglePip = true;
    iconPip(dl, pipC, 18, white, m_pip);
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayNormal))
        tooltip("%s", (std::string(T("Picture in Picture")) + "  " + keys::text(keys::get(keys::PictureInPicture))).c_str());

    const ImVec2 apC{pipC.x - step, row1};
    if (iconButton("##airplay", apC, 15, a)) {
        ImGui::OpenPopup("##airplay_menu");
        out.airplayMenuOpened = true;
    }
    iconCast(dl, apC, 20, white, !airplay.castTarget.empty());
    ImGui::SetNextWindowPos({apC.x + 14, p0.y - 8}, ImGuiCond_Always, {1.0f, 1.0f});
    drawAirPlayMenu(airplay, out);

    // ---- transport in the middle (moves left when the bar is narrow)
    const float rightEdge = apC.x - 16;
    float midX = (p0.x + p1.x) * 0.5f;
    if (midX + 56 + 18 > rightEdge) midX = rightEdge - 56 - 18;
    const ImVec2 mid{midX, row1};
    if (iconButton("##back", {mid.x - 56, row1}, 17, a)) out.seekRelative = -10;
    iconSkip(dl, {mid.x - 56, row1}, 22, white, false);
    if (iconButton("##play", mid, 22, a)) out.togglePause = true;
    if (paused) iconPlay(dl, {mid.x + 1, mid.y}, 24, white);
    else        iconPause(dl, mid, 24, white);
    if (iconButton("##fwd", {mid.x + 56, row1}, 17, a)) out.seekRelative = 10;
    iconSkip(dl, {mid.x + 56, row1}, 22, white, true);

    // ---- "playing" bars (as in Control Center), left of AirPlay when there is room: they move
    // while the sound plays and rest low when paused. Not the sound's real level: a calm,
    // made-up motion, drawn about 20 times a second (see barsTick).
    m_barsShown = false;
    if (const float bx = rightEdge - 14; bx - 12 > mid.x + 56 + 26) {
        // (sound actually going out: a device open for it, not muted, not stopped waiting for
        // data or at the end; a video without sound, or with its sound off, rests too)
        const bool playing = !paused && !st.waiting && !st.ended &&
                             (cast || (st.soundOut && !st.muted && st.volume > 0));
        const double t = ImGui::GetTime();
        const float w = 3.0f, gap = 2.5f, hMax = 16.0f, hMin = 3.0f;
        const float left = bx - (4 * w + 3 * gap) * 0.5f, base = row1 + hMax * 0.5f;
        static const float kSpeed[4] = {5.1f, 7.3f, 4.2f, 6.4f}, kPhase[4] = {0.0f, 1.7f, 3.1f, 4.6f};
        for (int i = 0; i < 4; ++i) {
            float k = 0.0f;
            if (playing) {
                const double v = 0.5 + 0.30 * std::sin(t * kSpeed[i] + kPhase[i]) +
                                 0.20 * std::sin(t * kSpeed[i] * 2.3 + kPhase[i] * 1.9);
                k = float(std::clamp(v, 0.0, 1.0));
            }
            const float h = hMin + (hMax - hMin) * k;
            const float x = left + i * (w + gap);
            dl->AddRectFilled({x, base - h}, {x + w, base}, col(1, 1, 1, playing ? 0.85f : 0.40f, a), w * 0.5f);
        }
        m_barsShown = playing;
    }

    // ---- playlist, then volume, on the left
    const ImVec2 listC{p0.x + pad + 10, row1};
    if (iconButton("##playlist", listC, 15, a)) togglePlaylist();
    iconPlaylist(dl, listC, 18, white, m_playlistOpen);
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayNormal)) tooltip("%s", T("Playlist"));

    // Files: this computer's, the phones', the network's (another one plays from there)
    const ImVec2 filesC{listC.x + step, row1};
    if (iconButton("##files", filesC, 15, a)) out.openNetwork = true;
    iconFolder(dl, filesC, 18, white, false);
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayNormal)) tooltip("%s", T("Files"));

    // (by the room there is before the transport: the speaker almost always, its slider when
    // at least 50 points fit)
    const ImVec2 spk{filesC.x + step, row1};
    if (spk.x + 15 < mid.x - 56 - 20) {
        ImGui::BeginDisabled(cast != nullptr);  // the TV's own remote sets the volume
        if (iconButton("##mute", spk, 15, a)) out.toggleMute = true;
        const float volX = spk.x + 22;
        const float volW = std::min(90.0f, mid.x - 56 - 32 - volX);  // keep clear of the transport
        float vol = st.muted ? 0.0f : float(st.volume / 100.0);
        if (volW >= 50 && thinSlider("##vol", {volX, row1}, volW, vol, a)) {
            out.setVolume = true;
            out.volume = vol * 100.0;
        }
        ImGui::EndDisabled();
        iconVolume(dl, spk, 18, dimmed, st.volume, st.muted);
    }

    // ---- row 2: elapsed | seek bar | duration
    const double shownTime = m_dragging ? m_dragPos : timePos;
    const std::string cur = formatTime(shownTime);
    const std::string dur = formatTime(duration);
    const float labelW = std::max(ImGui::CalcTextSize("00:00:00").x, 44.0f);
    const float lh = ImGui::GetTextLineHeight();
    const ImVec2 cs = ImGui::CalcTextSize(cur.c_str());
    dl->AddText({p0.x + pad + labelW - cs.x, rowY - lh * 0.5f}, col(1, 1, 1, 0.85f, a), cur.c_str());
    dl->AddText({p1.x - pad - labelW, rowY - lh * 0.5f}, col(1, 1, 1, 0.55f, a), dur.c_str());

    const float barX = p0.x + pad + labelW + 14.0f;
    const float barW = (p1.x - pad - labelW - 14.0f) - barX;
    float frac = duration > 0 ? float(shownTime / duration) : 0.0f;
    bool released = false;
    float hoverFrac = -1.0f;
    const bool active = thinSlider("##seek", {barX, rowY}, barW, frac, a, &released, &hoverFrac);
    // the chapters: a small gap in the bar where each one starts (not the first, at 0:00)
    if (duration > 0)
        for (const Chapter& ch : st.chapters) {
            if (ch.time <= 0.5 || ch.time >= duration - 0.5) continue;
            const float x = barX + barW * float(ch.time / duration);
            dl->AddRectFilled({x - 1.0f, rowY - 4.0f}, {x + 1.0f, rowY + 4.0f}, col(0.07f, 0.07f, 0.09f, 0.9f, a));
        }
    // the A-B loop: its points as small marks on the bar, the part between them tinted
    if (!cast && duration > 0 && st.abA >= 0) {
        const ImU32 teal = col(0.18f, 0.83f, 0.78f, 1.0f, a);
        const float xa = barX + barW * float(std::clamp(st.abA / duration, 0.0, 1.0));
        if (st.abB >= 0) {
            const float xb = barX + barW * float(std::clamp(st.abB / duration, 0.0, 1.0));
            dl->AddRectFilled({std::min(xa, xb), rowY - 2.5f}, {std::max(xa, xb), rowY + 2.5f}, col(0.18f, 0.83f, 0.78f, 0.45f, a), 2.0f);
            dl->AddRectFilled({xb - 1.0f, rowY - 7}, {xb + 1.0f, rowY + 7}, teal, 1.0f);
        }
        dl->AddRectFilled({xa - 1.0f, rowY - 7}, {xa + 1.0f, rowY + 7}, teal, 1.0f);
    }

    if (active && duration > 0) {
        m_dragging = true;
        m_dragPos = frac * duration;
        // live scrubbing on keyframes, throttled so we don't flood mpv
        const uint64_t now = SDL_GetTicks();
        if (std::abs(m_dragPos - m_lastSentSeek) > 0.2 && now - m_lastSeekTime > 60) {
            out.seekAbsolute = true;
            out.seekExact = false;
            out.seekTo = m_dragPos;
            m_lastSentSeek = m_dragPos;
            m_lastSeekTime = now;
        }
    }
    if (released && m_dragging) {
        out.seekAbsolute = true;
        out.seekExact = true;   // land exactly where the user let go
        out.seekTo = m_dragPos;
        m_dragging = false;
        m_lastSentSeek = -1.0;
    }
    if (hoverFrac >= 0.0f && duration > 0) {
        // preview picture above the bar (IINA style), then the time bubble on its lower edge
        const double hoverTime = hoverFrac * duration;
        ImDrawList* fg = ImGui::GetForegroundDrawList();
        float bubbleY = rowY - 24.0f;
        int tw = 0, th = 0;
        uint64_t gen = 0;
        const int idx = m_thumbs ? m_thumbs->frameAt(hoverTime, m_thumbPixels, tw, th, &gen) : -1;
        if (idx >= 0 && tw > 0 && th > 0) {
            if (idx != m_thumbIndex || gen != m_thumbGen) {  // the render thread puts it in its texture
                if (m_thumbSink) m_thumbSink(tw, th, m_thumbPixels);
                m_thumbIndex = idx;
                m_thumbGen = gen;
            }
            const float iw = 200.0f, ih = iw * th / tw;
            const float cx = std::clamp(barX + barW * hoverFrac, p0.x + iw * 0.5f + 6, p1.x - iw * 0.5f - 6);
            const ImVec2 i1{cx - iw * 0.5f, rowY - 30.0f - ih}, i2{cx + iw * 0.5f, rowY - 30.0f};
            fg->AddRectFilled({i1.x - 2, i1.y - 2}, {i2.x + 2, i2.y + 2}, col(0.05f, 0.05f, 0.06f, 0.95f, a), 8.0f);
            fg->AddImageRounded(ImTextureRef(RenderThread::kThumbnail), i1, i2, {0, 0}, {1, 1},
                                IM_COL32(255, 255, 255, int(255 * a)), 6.0f);  // the picture itself, untinted
            fg->AddRect({i1.x - 2, i1.y - 2}, {i2.x + 2, i2.y + 2}, col(1, 1, 1, 0.18f, a), 8.0f);
            bubbleY = i2.y - 2.0f;
        }
        std::string t = formatTime(hoverTime);
        // the chapter there, by its name (over the time)
        for (auto it = st.chapters.rbegin(); it != st.chapters.rend(); ++it)
            if (it->time <= hoverTime) {
                if (!it->title.empty()) t = it->title + "\n" + t;
                break;
            }
        ImVec2 ts = ImGui::CalcTextSize(t.c_str());
        ImVec2 c{barX + barW * hoverFrac, bubbleY};
        fg->AddRectFilled({c.x - ts.x * 0.5f - 8, c.y - ts.y * 0.5f - 4},
                          {c.x + ts.x * 0.5f + 8, c.y + ts.y * 0.5f + 4}, col(0.05f, 0.05f, 0.06f, 0.9f, a), 6.0f);
        fg->AddText({c.x - ts.x * 0.5f, c.y - ts.y * 0.5f}, col(1, 1, 1, 1, a), t.c_str());
    }

    ImGui::End();
}

// "Skip Intro" (or "Skip Recap") in the lower right while the chapter playing is named so (a
// series' MKV often marks them): to the start of the next chapter. Shown with the controls
// hidden too, like a streaming service's.
const char* Overlay::skipIntroLabel(const PlayerState& st, double timePos, double* next) {
    if (st.chapters.size() < 2) return nullptr;
    int cur = -1;
    for (int i = 0; i < int(st.chapters.size()); ++i)
        if (st.chapters[size_t(i)].time <= timePos + 0.05) cur = i;
    if (cur < 0 || cur + 1 >= int(st.chapters.size())) return nullptr;
    const double to = st.chapters[size_t(cur) + 1].time;
    if (to - timePos < 2.0) return nullptr;  // (almost there)
    std::string name = st.chapters[size_t(cur)].title;
    for (char& c : name) c = char(std::tolower(static_cast<unsigned char>(c)));
    auto has = [&](const char* w) { return name.find(w) != std::string::npos; };
    if (next) *next = to;
    if (has("intro") || has("opening") || name == "op" || has("giriş") || has("jenerik başı")) return T("Skip Intro");
    if (has("recap") || has("previously") || has("özet")) return T("Skip Recap");
    return nullptr;
}

void Overlay::drawSkipIntro(const PlayerState& st, double timePos, OverlayActions& out) {
    double next = 0.0;
    const char* label = skipIntroLabel(st, timePos, &next);
    if (!label) return;

    const ImVec2 size = ImGui::GetIO().DisplaySize;
    const ImVec2 ts = ImGui::CalcTextSize(label);
    const ImVec2 bs{ts.x + 36.0f, ts.y + 20.0f};
    const float right = size.x - m_panelVisibleW - 28.0f;
    const float bottom = size.y - 28.0f - (kPanelH + kPanelBottom) * m_alpha;  // above the controls while they show
    ImGui::SetNextWindowPos({right - bs.x, bottom - bs.y});
    ImGui::SetNextWindowSize(bs);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, {0, 0});
    ImGui::PushStyleColor(ImGuiCol_WindowBg, TV(0, 0, 0, 0));
    ImGui::Begin("##skipintro", nullptr,
                 ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings |
                 ImGuiWindowFlags_NoScrollWithMouse | ImGuiWindowFlags_NoFocusOnAppearing);
    ImGui::PopStyleColor();
    ImGui::PopStyleVar();
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const ImVec2 p0 = ImGui::GetCursorScreenPos();
    const bool clicked = ImGui::InvisibleButton("##skip", bs);
    const bool hov = ImGui::IsItemHovered();
    if (hov) m_hoveringPanel = true;
    dl->AddRectFilled(p0, {p0.x + bs.x, p0.y + bs.y}, hov ? TC(255, 255, 255, 245) : TC(20, 22, 26, 215), 10.0f);
    dl->AddRect(p0, {p0.x + bs.x, p0.y + bs.y}, TC(255, 255, 255, hov ? 255 : 110), 10.0f, 0, 1.5f);
    dl->AddText({p0.x + 18.0f, p0.y + 10.0f}, hov ? TC(15, 16, 20, 255) : TC(255, 255, 255, 240), label);
    ImGui::End();
    if (clicked) {
        out.seekAbsolute = true;
        out.seekExact = true;
        out.seekTo = next;
    }
}

void Overlay::drawAirPlayMenu(const AirPlayView& airplay, OverlayActions& out) {
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, {10, 10});
    ImGui::SetNextWindowSizeConstraints({260, 0}, {420, 480});
    if (glassOn()) ImGui::PushStyleColor(ImGuiCol_PopupBg, TV(0, 0, 0, 0));
    const bool open = ImGui::BeginPopup("##airplay_menu");
    if (glassOn()) ImGui::PopStyleColor();
    if (open) glassBehind(3, ImGui::GetStyle().PopupRounding, true, 1.0f);
    if (!open) {
        ImGui::PopStyleVar();
        return;
    }
    m_menuOpen = true;
    if (ImGui::IsWindowHovered()) m_hoveringPanel = true;

    {  // the heading centered over the list (the menu sizes itself to its widest row)
        const float hw = ImGui::CalcTextSize("AIRPLAY").x;
        ImGui::SetCursorPosX(std::max(ImGui::GetCursorPosX(), (ImGui::GetWindowWidth() - hw) * 0.5f));
        ImGui::TextDisabled("AIRPLAY");
    }
    // Tolga Player on the user's phones that are on: the film goes on there, from here
    auto phones = [&] {
        for (const auto& [id, name] : airplay.phones) {
            ImGui::PushID(id.c_str());
            if (ImGui::MenuItem(name.c_str(), "Tolga Player")) out.sendToPhone = id;
            ImGui::PopID();
        }
    };
    if (!airplay.available) {
        // built from source without the AirPlay module
        ImGui::MenuItem(T("This Computer"), nullptr, true);
        phones();
        ImGui::Separator();
        ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + 250);
        ImGui::TextDisabled("%s", T("Playing on an Apple TV is part of the official Tolga Player app."));
        ImGui::PopTextWrapPos();
        if (ImGui::MenuItem(T("Get Tolga Player..."))) out.openBuyPage = true;
        ImGui::EndPopup();
        ImGui::PopStyleVar();
        return;
    }
    if (ImGui::MenuItem(T("This Computer"), nullptr, airplay.castTarget.empty())) {
        out.selectCastTarget = true;
        out.castTarget.clear();
    }
    phones();

    const size_t count = airplay.devices ? airplay.devices->size() : 0;
    // AirPlay receivers first, then Google Cast ones under their own heading (the module gives
    // those ids starting with "gcast:"; a TV with both shows in each list)
    auto isCast = [](const AirPlayTarget& d) { return d.deviceId.rfind("gcast:", 0) == 0; };
    bool castHeading = false;
    for (int pass = 0; pass < 2; ++pass)
    for (size_t i = 0; i < count; ++i) {
        const AirPlayTarget& d = (*airplay.devices)[i];
        if (isCast(d) != (pass == 1)) continue;
        if (pass == 1 && !castHeading) {
            castHeading = true;
            ImGui::Separator();
            const float hw = ImGui::CalcTextSize("GOOGLE CAST").x;
            ImGui::SetCursorPosX(std::max(ImGui::GetCursorPosX(), (ImGui::GetWindowWidth() - hw) * 0.5f));
            ImGui::TextDisabled("GOOGLE CAST");
        }
        ImGui::PushID(int(i));
        const bool selected = !d.deviceId.empty() && d.deviceId == airplay.castTarget;
        const bool video = d.video;
        // name on the left, model in grey on the right; greyed out when this video can't go to a TV
        if (ImGui::MenuItem(d.name.c_str(), d.model.c_str(), selected, video && airplay.castBlocked.empty())) {
            out.selectCastTarget = true;
            out.castTarget = d.deviceId;
        }
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled | ImGuiHoveredFlags_DelayNormal)) {
            const std::string tip = video ? d.details : d.details + "\n" + T("Audio only - can't play video");
            tooltip("%s", tip.c_str());
        }
        ImGui::PopID();
    }

    if (!airplay.castBlocked.empty() && count > 0) {
        ImGui::Spacing();
        ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + 250);
        ImGui::TextDisabled("%s", airplay.castBlocked.c_str());
        ImGui::PopTextWrapPos();
    }

    if (airplay.searching || count == 0) {
        // animated dots while the network is being scanned
        const int dots = int(ImGui::GetTime() * 3.0) % 4;
        std::string text = airplay.searching ? T("Searching") + std::string(dots, '.') : T("No AirPlay devices found");
        ImGui::Spacing();
        ImGui::TextDisabled("%s", text.c_str());
    }

    // official builds: trial / license
    if (const LicenseInfo* lic = airplay.license) {
        using S = LicenseInfo::State;
        if (lic->state == S::Trial || lic->state == S::Expired) {
            ImGui::Separator();
            if (lic->state == S::Trial)
                ImGui::TextDisabled("%s", lic->trialDaysLeft == 1 ? T("Free trial: 1 day left")
                                     : TF("Free trial: {} days left", {std::to_string(lic->trialDaysLeft)}).c_str());
            else
                ImGui::TextDisabled("%s", T("The AirPlay trial has ended"));
            if (ImGui::MenuItem(lic->state == S::Trial ? T("Enter License...") : T("Unlock AirPlay...")))
                out.openLicense = true;
        }
    }
    ImGui::EndPopup();
    ImGui::PopStyleVar();
}

void Overlay::drawSidePanel(const PlayerState& st, const AirPlayView& airplay, const OnlineView& online,
                            OverlayActions& out) {
    (void)airplay;
    const ImVec2 size = ImGui::GetIO().DisplaySize;
    // a pane of its own: kSidePanelGap from the window's edges and below the title bar, round corners
    const float g = kSidePanelGap, y0 = topInset() + g;
    const float w = panelWidth(size.x) - 2.0f * g;
    const float x = size.x - m_panelVisibleW + g;

    ImGui::SetNextWindowPos({x, y0});
    ImGui::SetNextWindowSize({w, size.y - y0 - g});
    ImGui::PushStyleColor(ImGuiCol_WindowBg, glassOn() ? TV(0, 0, 0, 0) : TV(0.12f, 0.12f, 0.14f, 0.99f));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, kSidePanelRadius);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, {20, 14});
    ImGui::PushStyleVar(ImGuiStyleVar_ScrollbarSize, 6.0f);
    ImGui::Begin("##sidepanel", nullptr, ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove |
                 ImGuiWindowFlags_NoSavedSettings);
    ImGui::PopStyleVar(3);
    ImGui::PopStyleColor();
    const bool sideGlass = glassBehind(1, kSidePanelRadius, true, 1.0f);
    m_menuOpen = true;
    const bool hovered = ImGui::IsWindowHovered(ImGuiHoveredFlags_ChildWindows);
    if (hovered) m_hoveringPanel = true;

    ImDrawList* dl = ImGui::GetWindowDrawList();
    if (!sideGlass)  // (the glass has its own rim)
        dl->AddRect({x, y0}, {x + w, size.y - g}, TC(255, 255, 255, 26), kSidePanelRadius);
    const float inner = w - 40.0f;
    const ImVec2 top = ImGui::GetCursorScreenPos();
    // what scrolls stops short of the round lower corners (ImGui clips at the window's edge)
    ImGui::PushClipRect({x, y0}, {x + w, size.y - g - 12.0f}, true);

    // ---- header: close button on the left, tabs on the right
    const ImVec2 closeC{top.x + 18, top.y + 18};
    ImGui::SetCursorScreenPos({closeC.x - 18, closeC.y - 18});
    if (ImGui::InvisibleButton("##close", {36, 36})) m_panelOpen = false;
    dl->AddCircleFilled(closeC, 18, TC(255, 255, 255, ImGui::IsItemHovered() ? 36 : 22), 32);
    dl->AddLine({closeC.x - 3, closeC.y - 6}, {closeC.x + 3, closeC.y}, TC(255, 255, 255, 230), 2.0f);
    dl->AddLine({closeC.x + 3, closeC.y}, {closeC.x - 3, closeC.y + 6}, TC(255, 255, 255, 230), 2.0f);
#ifndef __APPLE__
    // About Tolga Player (macOS has it in the app menu)
    {
        const ImVec2 c{closeC.x + 44, closeC.y};
        ImGui::SetCursorScreenPos({c.x - 18, c.y - 18});
        if (ImGui::InvisibleButton("##about", {36, 36})) openAbout();
        const bool hov = ImGui::IsItemHovered();
        dl->AddCircleFilled(c, 18, TC(255, 255, 255, hov ? 36 : 22), 32);
        dl->AddCircleFilled({c.x, c.y - 6.0f}, 1.8f, TC(255, 255, 255, 230), 12);
        dl->AddLine({c.x, c.y - 1.5f}, {c.x, c.y + 7.0f}, TC(255, 255, 255, 230), 2.2f);
    }
#endif

    // A song has no subtitles: their tab is dimmed and can't be picked (open on it: Audio instead)
    const bool sound = !st.idle && isSoundFile(st);
    if (sound && m_panelTab == PanelTab::Subtitles) {
        m_panelTab = PanelTab::Audio;
        m_accountOpen = false;
        m_resultsOpen = false;
    }

    struct Tab { PanelTab tab; const char* label; };
    const Tab tabs[] = {{PanelTab::Video, T("Video")}, {PanelTab::Audio, T("Audio")}, {PanelTab::Subtitles, T("Subtitles")},
                         {PanelTab::General, T("General")}};
    // In a narrow panel the tabs give up the selected one's label, then get narrower, so
    // they stay clear of the buttons on the left.
#ifdef __APPLE__
    const float leftEnd = closeC.x + 18 + 10;
#else
    const float leftEnd = closeC.x + 44 + 18 + 10;
#endif
    const float avail = top.x + inner - leftEnd;
    const float selLabelW = ImGui::CalcTextSize(
        std::find_if(std::begin(tabs), std::end(tabs), [&](const Tab& t) { return t.tab == m_panelTab; })->label).x + 8;
    const float n = float(std::size(tabs));
    const bool withLabel = 8 + n * 44 + selLabelW <= avail;
    const float tabW = withLabel || 8 + n * 44 <= avail ? 44.0f : 36.0f;
    const float tabsW = 8 + n * tabW + (withLabel ? selLabelW : 0.0f);
    float tx = top.x + inner - tabsW;
    const ImVec2 t0{tx, top.y}, t1{tx + tabsW, top.y + 36};
    dl->AddRectFilled(t0, t1, TC(255, 255, 255, 18), 18.0f);
    tx += 4;
    {
        // the selected tab: a capsule of glass that slides to it (and stretches for its label)
        float sx = tx, sw = tabW;
        for (const Tab& t : tabs) {
            const bool sel = t.tab == m_panelTab;
            const float tw = sel && withLabel ? tabW + selLabelW : tabW;
            if (sel) { sw = tw; break; }
            sx += tw;
        }
        const ImGuiID key = ImGui::GetID("##tabpill");
        const float ax = animateTo(key, sx - tx, 18.0f, true) + tx;
        const float aw = animateTo(key + 1, sw, 18.0f, true);
        glassBlob(dl, {ax, top.y + 4}, {ax + aw, top.y + 32}, 14.0f, TC(255, 255, 255, 34), 1.0f);
    }
    for (const Tab& t : tabs) {
        const bool sel = t.tab == m_panelTab;
        const bool off = sound && t.tab == PanelTab::Subtitles;
        const float tw = sel && withLabel ? tabW + selLabelW : tabW;
        ImGui::SetCursorScreenPos({tx, top.y + 4});
        ImGui::PushID(t.label);
        if (ImGui::InvisibleButton("##tab", {tw, 28}) && !off) m_panelTab = t.tab;
        const bool hov = ImGui::IsItemHovered();
        ImGui::PopID();
        if (!sel && hov && !off) dl->AddRectFilled({tx, top.y + 4}, {tx + tw, top.y + 32}, TC(255, 255, 255, 16), 14.0f);
        const ImVec2 ic{tx + tabW * 0.5f, top.y + 18};
        const ImU32 c = TC(255, 255, 255, off ? 70 : 235);
        if (t.tab == PanelTab::Video)      iconPicture(dl, ic, c);
        else if (t.tab == PanelTab::Audio) iconWaveform(dl, ic, c);
        else if (t.tab == PanelTab::General) iconGear(dl, ic, 15.0f, c, false);
        else                               iconBubble(dl, ic, c);
        if (sel && withLabel) dl->AddText({tx + 38, top.y + 18 - ImGui::GetTextLineHeight() * 0.5f}, c, t.label);
        if (off && hov) tooltip("%s", T("Music has no subtitles"));
        else if (!(sel && withLabel) && hov) tooltip("%s", t.label);
        tx += tw;
    }
    ImGui::SetCursorScreenPos({top.x, top.y + 58});

    // ---- tracks by type
    std::vector<const Track*> videos, audios, subs;
    int64_t vid = -1, aid = -1, sid = -1;
    for (const Track& t : st.tracks) {
        if (t.type == "video") { videos.push_back(&t); if (t.selected) vid = t.id; }
        if (t.type == "audio") { audios.push_back(&t); if (t.selected) aid = t.id; }
        if (t.type == "sub")   { subs.push_back(&t);   if (t.selected) sid = t.id; }
    }
    int64_t picked = 0;

    // While casting, what the Apple TV can't do is greyed out. Track switching needs the
    // file to be sent as HLS (several tracks or subtitles); delay/equalizer are local only.
    const bool casting = airplay.cast && airplay.cast->active();
    const bool castHls = casting && airplay.cast->hls;
    const std::string tvName = casting ? airplay.cast->deviceName : std::string();
    // Draws `body` and, when `off`, disables it and covers it with a dimmed note.
    auto section = [&](bool off, const char* note, const std::function<void()>& body) {
        const ImVec2 a = ImGui::GetCursorScreenPos();
        ImGui::BeginDisabled(off);
        body();
        ImGui::EndDisabled();
        if (!off) return;
        const ImVec2 b{a.x + inner, ImGui::GetCursorScreenPos().y};
        dl->AddRectFilled(a, b, TC(30, 30, 35, 190), 10.0f);
        const std::string text = note;
        const ImVec2 ts = ImGui::CalcTextSize(text.c_str(), nullptr, false, inner - 40);
        dl->AddText(ImGui::GetFont(), ImGui::GetFontSize(), {a.x + (inner - ts.x) * 0.5f, (a.y + b.y - ts.y) * 0.5f},
                    TC(255, 255, 255, 200), text.c_str(), nullptr, inner - 40);
    };
    const std::string notOnTv = TF("Not available while playing on {}", {tvName});
    auto secs = [](double v) {  // a delay as the group shows it
        if (std::fabs(v) < 0.0005) return std::string("0 s");
        char b[32];
        std::snprintf(b, sizeof b, "%+.2f s", v);
        return std::string(b);
    };

    if (m_panelTab == PanelTab::General) {
        drawGeneralTab(inner, out);
    } else if (m_panelTab == PanelTab::Subtitles && m_accountOpen) {
        drawAccountForm(online, inner, out);
    } else if (m_panelTab == PanelTab::Subtitles) {
        const bool subsOff = casting && !castHls;  // the TV got the plain file: no subtitles there
        const std::string subsNote = TF("Load a subtitle file or search online to show subtitles on {}", {tvName});
        section(subsOff, subsNote.c_str(), [&] {
            bool visibleOn = st.subVisible;
            if (sectionHeader(nullptr, T("Subtitle Track"), inner, &visibleOn)) {
                out.setSubVisible = true;
                out.subVisible = !st.subVisible;
            }
            // On the Apple TV only text subtitles exist (see isTextSubtitle): picture ones are dimmed
            const bool anyPictures = castHls && std::any_of(subs.begin(), subs.end(),
                                                            [](const Track* t) { return !isTextSubtitle(*t); });
            const std::string notOnTvBadge = T("Not on TV");
            // picture rows offer to be read as text (the user decides); the one being read shows its progress
            RowAction convert;
            const std::string convertLabel = T("Convert from pictures to text");
            if (airplay.canConvertSubs) {
                convert.label = convertLabel.c_str();
                convert.busyId = airplay.convertingSub;
                convert.done = &airplay.convertedSubs;
                convert.progress = airplay.convertProgress;
                convert.busyLabel = TF(airplay.convertDownloading ? "Downloading the reading model... {}%" : "Converting to text... {}%",
                                       {std::to_string(int(airplay.convertProgress * 100))});
            }
            const bool rowClicked = trackList("##subs", subs, sid, true, inner, picked,
                          anyPictures ? +[](const Track& t) { return !isTextSubtitle(t); } : nullptr,
                          notOnTvBadge.c_str(), &convert);
            if (convert.clicked >= 0) {
                out.convertSub = true;
                out.convertSubId = convert.clicked;
            }
            if (rowClicked) {
                out.selectSub = true;
                out.subId = picked;
                if (anyPictures)
                    for (const Track* t : subs)
                        if (t->id == picked && !isTextSubtitle(*t))
                            showToast(airplay.canConvertSubs
                                ? TF("{} shows only text subtitles, and this one is stored as pictures. Convert it to text in the Subtitles panel, or search online for a text one.", {tvName})
                                : TF("{} shows only text subtitles, and this one is stored as pictures. Search online for a text one.",
                                     {tvName}));
            }
            if (anyPictures) {
                ImGui::Dummy({0, 4});
                ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + inner);
                ImGui::TextDisabled("%s", airplay.canConvertSubs
                    ? TF("{} shows only text subtitles; the dimmed ones are stored as pictures. Convert one to text, or search online for a text one.",
                         {tvName}).c_str()
                    : TF("{} shows only text subtitles; the dimmed ones are stored as pictures. Search online for a text one.",
                         {tvName}).c_str());
                ImGui::PopTextWrapPos();
            }
        });
        ImGui::Dummy({0, 18});
        section(subsOff, notOnTv.c_str(), [&] {
            if (panelGroup("sub-delay", T("Delay"), secs(st.subDelay), inner)) {
                double d = 0;
                if (delayCard("subs", st.subDelay, inner, d)) { out.setSubDelay = true; out.subDelay = d; }
                endGroup();
            }
        });
        // ---- how they look: size, color, outline or a box, how high
        static const char* const kSubSizes[] = {"80%", "100%", "125%", "150%"};
        static const char* const kSubColors[] = {"White", "Yellow"};
        if (panelGroup("sub-style", T("Style"),
                       std::string(kSubSizes[std::clamp(m_subStyle.size, 0, 3)]) + ", " + T(kSubColors[std::clamp(m_subStyle.color, 0, 1)]),
                       inner)) {
            static const char* const sizes[] = {"80%", "100%", "125%", "150%"};
            static const char* const colors[] = {"White", "Yellow"};
            static const char* const backs[] = {"Outline", "Box"};
            static const char* const places[] = {"Bottom", "Higher"};
            struct Row { const char* title; const char* const* labels; int count; int* value; };
            Row rows[] = {{"Size", sizes, 4, &m_subStyle.size}, {"Color", colors, 2, &m_subStyle.color},
                          {"Background", backs, 2, &m_subStyle.box}, {"Position", places, 2, &m_subStyle.pos}};
            const float rowH = 70.0f;
            const float h = 44.0f + rowH * 4;
            ImVec2 p = card(inner, h - kBareTop);  // (the group's header names it)
            p.y -= kBareTop;
            ImDrawList* dl = ImGui::GetWindowDrawList();
            for (int i = 0; i < 4; ++i) {
                const float y = p.y + 46 + rowH * i;
                dl->AddText({p.x + 18, y}, TC(255, 255, 255, 150), T(rows[i].title));
                const int c = segmented(rows[i].title, rows[i].labels, rows[i].count, *rows[i].value, {p.x + 18, y + 24},
                                        inner - 36);
                if (c >= 0 && c != *rows[i].value) {
                    *rows[i].value = c;
                    saveSubStyle();
                    out.setSubStyle = true;
                }
            }
            ImGui::SetCursorScreenPos({p.x, p.y + h});
            ImGui::Dummy({inner, 0});
            if (casting) {
                ImGui::Dummy({0, 6});
                ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + inner);
                ImGui::TextDisabled("%s", TF("{} shows subtitles in the style set in its Settings > Accessibility > Subtitles and Captioning.",
                                             {tvName}).c_str());
                ImGui::PopTextWrapPos();
            }
            endGroup();
        }
        if (castHls) {
            ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + inner);
            ImGui::TextDisabled("%s", TF("Changes reach {} after a short pause.", {tvName}).c_str());
            ImGui::PopTextWrapPos();
        }
        ImGui::Dummy({0, 18});
        const ImVec2 bp = ImGui::GetCursorScreenPos();
        if (pillButton(T("Load Subtitle..."), bp)) out.loadSubFile = true;
        const float loadW = ImGui::CalcTextSize(T("Load Subtitle...")).x + 40 + 10;
        if (pillButton(T("Search Online..."), {bp.x + loadW, bp.y})) {
            if (m_queryFor != online.defaultQuery) {
                // new file: start with its title and the saved languages
                m_queryFor = online.defaultQuery;
                std::snprintf(m_queryBuf, sizeof m_queryBuf, "%s", online.defaultQuery.c_str());
            }
            if (online.settings && !m_langBuf[0])
                std::snprintf(m_langBuf, sizeof m_langBuf, "%s", online.settings->languages.c_str());
            if (online.settings && !online.settings->hasApiKey()) {
                openAccountForm(online);
            } else {
                // search right away with the file's title, like IINA, and show the results dialog
                out.onlineSearch = true;
                out.onlineQuery = m_queryBuf;
                out.onlineLanguages = m_langBuf;
                m_resultsOpen = true;
                m_selectedResult = -1;
            }
        }
        ImGui::Dummy({0, 40});
        // ---- found on their own, for the next videos
        {
            const bool on = m_autoSubs;
            if (sectionHeader(nullptr, T("Download Automatically"), inner, &on)) setAutoSubtitles(!m_autoSubs);
            std::string first = online.settings ? online.settings->languages : std::string("tr");
            first = first.substr(0, first.find(','));
            first.erase(std::remove(first.begin(), first.end(), ' '), first.end());
            ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + inner);
            ImGui::TextColored(TV(1, 1, 1, 0.55f), "%s",
                               TF("When a video has no subtitles in {}, the best match is downloaded from OpenSubtitles "
                                  "when it opens (the language is the first one of the search).", {first}).c_str());
            ImGui::PopTextWrapPos();
        }
        ImGui::Dummy({0, 24});
    } else if (m_panelTab == PanelTab::Audio) {
        section(casting && !castHls, notOnTv.c_str(), [&] {
            sectionHeader(nullptr, T("Audio Track"), inner, nullptr);
            if (trackList("##audio", audios, aid, true, inner, picked)) { out.selectAudio = true; out.audioId = picked; }
        });
        ImGui::Dummy({0, 18});
        section(casting, notOnTv.c_str(), [&] {
            if (panelGroup("audio-delay", T("Delay"), secs(st.audioDelay), inner)) {
                double d = 0;
                if (delayCard("audio", st.audioDelay, inner, d)) { out.setAudioDelay = true; out.audioDelay = d; }
                endGroup();
            }
        });
        section(casting, notOnTv.c_str(), [&] {
            if (panelGroup("eq", T("Equalizer"), T(kEqPresets[m_eqPreset].name), inner)) {
                equalizerCard(inner, out);
                endGroup();
            }
        });
        ImGui::Dummy({0, 10});
        section(casting, notOnTv.c_str(), [&] {
            const bool on = m_nightMode;
            if (sectionHeader(nullptr, T("Night Mode"), inner, &on)) {
                m_nightMode = !m_nightMode;
                out.setNightMode = true;
                out.nightMode = m_nightMode;
            }
            ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + inner);
            ImGui::TextColored(TV(1, 1, 1, 0.55f), "%s", T("Loud scenes get softer and quiet voices louder, for watching late at night."));
            ImGui::PopTextWrapPos();
        });
        ImGui::Dummy({0, 18});
        // ---- where the sound goes, and Dolby / DTS untouched to a receiver
        section(casting, notOnTv.c_str(), [&] {
            // the devices of one kind of output (mpv lists every kind it has: Core Audio and its
            // exclusive mode, PipeWire, PulseAudio and ALSA...): the kind the first one is
            std::string kind;
            for (const auto& d : st.audioDevices)
                if (d.first != "auto") { kind = d.first.substr(0, d.first.find('/')); break; }
            std::vector<std::string> names{"auto"}, labels{T("System Default")};
            for (const auto& d : st.audioDevices)
                if (d.first != "auto" && d.first.compare(0, kind.size() + 1, kind + "/") == 0) {
                    names.push_back(d.first);
                    labels.push_back(d.second);
                }
#ifdef __linux__
            // PipeWire offers one profile of a sound card at a time: with the laptop's speakers on,
            // its HDMI output isn't listed at all, and with HDMI on, the speakers aren't (the
            // system's settings switch the profile). ALSA still has both, so what PipeWire leaves
            // out is offered from there, opened directly past PipeWire (what a receiver needs for
            // Dolby / DTS too). mpv's ALSA names: "alsa/hdmi:CARD=MID,DEV=0" described as
            // "HDA Intel MID, DELL S2725DSM/HDMI Audio Output" (the screen on it; an empty one is
            // just "HDMI 1"), and "alsa/sysdefault:CARD=MID" as "HDA Intel MID, ALC269VB Analog/...".
            if (kind != "alsa") {
                bool pwHdmi = false, pwAnalog = false;  // what PipeWire / Pulse lists now
                for (const std::string& n : names) {
                    pwHdmi |= n.find(".hdmi-") != std::string::npos;
                    pwAnalog |= n.find(".analog-") != std::string::npos;
                }
                auto part = [](const std::string& desc) {  // "DELL S2725DSM" from the description
                    std::string first = desc.substr(0, desc.find_first_of("\n/"));
                    const auto comma = first.find(", ");
                    return comma == std::string::npos ? first : first.substr(comma + 2);
                };
                for (const auto& d : st.audioDevices) {
                    if (!pwHdmi && d.first.rfind("alsa/hdmi:", 0) == 0) {
                        const std::string screen = part(d.second);
                        const bool empty = screen.size() >= 6 && screen.compare(0, 5, "HDMI ") == 0 &&
                                           std::isdigit(static_cast<unsigned char>(screen[5]));
                        if (empty || screen.empty()) continue;
                        names.push_back(d.first);
                        labels.push_back("HDMI - " + screen);
                    } else if (!pwAnalog && d.first.rfind("alsa/sysdefault:", 0) == 0 &&
                               d.second.find("Analog") != std::string::npos) {
                        names.push_back(d.first);
                        labels.push_back(std::string(T("Speakers")) + " - " + part(d.second));
                    }
                }
            }
#endif
            int selected = 0;
            for (size_t i = 0; i < names.size(); ++i)
                if (names[i] == m_audioDevice) selected = int(i);
            if (!panelGroup("output", T("Output"), labels[size_t(selected)], inner)) return;
            int picked = -1;
            // (the picked device gone, AirPods put away: the list shows the system's, which is
            // where the sound goes now; choosing it makes that the choice)
            if (choiceList("##audiodev", labels, selected, inner, picked) &&
                (picked != selected || names[size_t(picked)] != m_audioDevice)) {
                m_audioDevice = names[size_t(picked)];
                saveAudioOutput();
                out.setAudioOutput = true;
            }
#ifndef __APPLE__  // (see MpvPlayer::setPassthrough: a Mac sends the receiver PCM)
            ImGui::Dummy({0, 14});
            const bool on = m_passthrough;
            if (sectionHeader(nullptr, T("Passthrough (Dolby, DTS)"), inner, &on)) {
                m_passthrough = !m_passthrough;
                saveAudioOutput();
                out.setAudioOutput = true;
            }
            ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + inner);
            ImGui::TextColored(TV(1, 1, 1, 0.55f), "%s",
                               T("Dolby Digital, DTS and TrueHD go untouched to a receiver or soundbar (HDMI, optical), "
                                 "which decodes them. Only for a device that can: otherwise there is no sound. "
                                 "The volume is then set on the receiver."));
            ImGui::PopTextWrapPos();
#endif
            endGroup();
        });
        ImGui::Dummy({0, 24});
    } else {
        // a song: the cover is its only "video", and the music screen draws it: dimmed
        section(casting, notOnTv.c_str(), [&] {
            const ImVec2 at = ImGui::GetCursorScreenPos();
            ImGui::BeginDisabled(sound);
            sectionHeader(nullptr, T("Video Track"), inner, nullptr);
            if (trackList("##video", videos, vid, true, inner, picked)) { out.selectVideo = true; out.videoId = picked; }
            ImGui::EndDisabled();
            if (sound) dimSince(at, inner);
        });
        ImGui::Dummy({0, 18});
        section(casting, notOnTv.c_str(), [&] { videoCards(st, inner, out, sound); });
        ImGui::Dummy({0, 18});
        if (!casting) {
            const ImVec2 bp = ImGui::GetCursorScreenPos();
            ImGui::BeginDisabled(sound);
            if (pillButton(T("Take Screenshot"), bp)) out.screenshot = true;
            ImGui::EndDisabled();
            // its keys, next to it
            const float bw = ImGui::CalcTextSize(T("Take Screenshot")).x + 40.0f;
            const std::string shot = keys::text(keys::get(keys::Screenshot));
            ImGui::GetWindowDrawList()->AddText({bp.x + bw + 12, bp.y + (34 - ImGui::GetFontSize()) * 0.5f},
                                                TC(255, 255, 255, 120), shot.c_str());
            if (sound)  // (the button and its keys, dimmed)
                ImGui::GetWindowDrawList()->AddRectFilled({bp.x - 2, bp.y - 2}, {bp.x + inner, bp.y + 36},
                                                          TC(30, 30, 35, 165), 10.0f);
            ImGui::Dummy({0, 40});
        }
        ImGui::Dummy({0, 24});
    }

    ImGui::PopClipRect();
    ImGui::End();

    // A click on the video (outside the panel and the control bar) closes the panel.
    if (m_panelOpen && !m_resultsOpen && ImGui::IsMouseClicked(0) && !hovered && !m_hoveringPanel &&
        ImGui::GetIO().MousePos.x < x)
        m_panelOpen = false;
}
