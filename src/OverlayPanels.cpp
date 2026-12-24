#include "Overlay.h"
#include "Keymap.h"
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
using namespace ovl;

void Overlay::drawAccountForm(const OnlineView& online, float inner, OverlayActions& out) {
    // With a key built into the app only the (optional) login is shown here.
    const bool builtIn = online.settings && online.settings->builtInKey;
    if (backHeader(T("OpenSubtitles Account"))) m_accountOpen = false;
    ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + inner);
    if (builtIn)
        label(T("Optional: log in with your opensubtitles.com account to raise the daily download limit."));
    else
        label(T("Searching needs a free API key. Create one at opensubtitles.com/en/consumers "
                "and paste it below. An account is optional; logging in raises the daily download limit."));
    ImGui::PopTextWrapPos();
    ImGui::Dummy({0, 10});

    if (!builtIn) {
        label(T("API Key"));
        textField("##key", m_keyBuf, sizeof m_keyBuf, inner);
        ImGui::Dummy({0, 6});
    }
    label(builtIn ? T("User Name") : T("User Name (optional)"));
    textField("##user", m_userBuf, sizeof m_userBuf, inner);
    ImGui::Dummy({0, 6});
    label(builtIn ? T("Password") : T("Password (optional)"));
    const bool enter = textField("##pass", m_passBuf, sizeof m_passBuf, inner, ImGuiInputTextFlags_Password);
    ImGui::Dummy({0, 14});

    const ImVec2 bp = ImGui::GetCursorScreenPos();
    if (pillButton(T("Save"), bp) || enter) {
        out.onlineSaveSettings = true;
        out.onlineApiKey = m_keyBuf;
        out.onlineUser = m_userBuf;
        out.onlinePassword = m_passBuf;
        m_accountOpen = false;
    }
    ImGui::Dummy({0, 40});
    ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + inner);
    ImGui::TextDisabled("%s", T("Stored on this computer, readable only by your user account."));
    ImGui::PopTextWrapPos();
}

bool Overlay::delayCard(const char* id, double value, float inner, double& changed) {
    ImGui::PushID(id);
    const float h = 118.0f;
    const float top = m_bareCards ? kBareTop : 0.0f;  // (in a group, whose header names it)
    ImVec2 p = card(inner, h - top);
    p.y -= top;
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const ImU32 white = TC(255, 255, 255, 240), grey = TC(255, 255, 255, 140);
    if (!m_bareCards) {
        iconClock(dl, {p.x + 24, p.y + 24}, white);
        dl->AddText(ImGui::GetFont(), 16.0f, {p.x + 42, p.y + 15}, white, T("Delay"));
    }

    bool edited = false;
    const float fieldW = 72.0f;
    const float x0 = p.x + 22, x1 = p.x + inner - fieldW - 34;
    const float ty = p.y + 70;
    const float range = 5.0f;
    // ticks every 0.5 s
    for (int i = 0; i <= 20; ++i) {
        const float x = x0 + (x1 - x0) * i / 20.0f;
        dl->AddCircleFilled({x, ty + 9}, i % 10 == 0 ? 1.4f : 0.9f, TC(255, 255, 255, 70));
    }
    dl->AddLine({x0, ty}, {x1, ty}, TC(255, 255, 255, 45), 3.0f);

    ImGui::SetCursorScreenPos({x0 - 8, ty - 14});
    ImGui::InvisibleButton("##track", {x1 - x0 + 16, 28});
    const ImGuiID knobId = ImGui::GetItemID();
    const bool held = ImGui::IsItemActive();
    if (ImGui::IsItemActive()) {
        double v = (ImGui::GetIO().MousePos.x - x0) / (x1 - x0) * 2 * range - range;
        v = std::clamp(v, -double(range), double(range));
        v = std::round(v * 10.0) / 10.0;
        if (std::abs(v) < 0.15) v = 0.0;  // easy to get back to 0
        if (v != value) { changed = v; edited = true; }
    }
    if (ImGui::IsItemHovered() && ImGui::IsMouseDoubleClicked(0)) { changed = 0.0; edited = true; }
    const double shown = edited ? changed : value;
    const float kx = x0 + (x1 - x0) * float((std::clamp(shown, -double(range), double(range)) + range) / (2 * range));
    {
        const ImU32 accent = ImGui::GetColorU32(ImGuiCol_SliderGrab);
        const float mid = (x0 + x1) * 0.5f;
        dl->AddLine({std::min(mid, kx), ty}, {std::max(mid, kx), ty}, accent, 3.0f);
        liquidKnob(dl, {kx, ty}, knobId, true, held, 1.0f, {x0, ty}, {x1, ty}, 3.0f, TC(255, 255, 255, 45), mid, kx, accent);
    }

    char buf[32];
    std::snprintf(buf, sizeof buf, "%gs", std::round(shown * 10.0) / 10.0);
    const ImVec2 vs = ImGui::CalcTextSize(buf);
    dl->AddText({kx - vs.x * 0.5f, ty - 30}, grey, buf);
    const char* labels[] = {"-5s", "0s", "+5s"};
    const float lx[] = {x0, (x0 + x1) * 0.5f, x1};
    for (int i = 0; i < 3; ++i) {
        const ImVec2 ls = ImGui::CalcTextSize(labels[i]);
        dl->AddText({lx[i] - ls.x * 0.5f, ty + 18}, grey, labels[i]);
    }

    // exact value
    ImGui::SetCursorScreenPos({p.x + inner - fieldW - 18, ty - 16});
    ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, {8, 7});
    ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, 7.0f);
    ImGui::PushStyleColor(ImGuiCol_FrameBg, TV(1, 1, 1, 0.07f));
    ImGui::SetNextItemWidth(fieldW);
    double fieldValue = shown;
    if (ImGui::InputDouble("##value", &fieldValue, 0, 0, "%.1f", ImGuiInputTextFlags_EnterReturnsTrue)) {
        changed = std::clamp(fieldValue, -60.0, 60.0);
        edited = true;
    }
    ImGui::PopStyleColor();
    ImGui::PopStyleVar(2);

    ImGui::SetCursorScreenPos({p.x, p.y + h});
    ImGui::Dummy({inner, 0});
    ImGui::PopID();
    return edited;
}

void Overlay::equalizerCard(float inner, OverlayActions& out) {
    const float h = 316.0f;
    const float bare = m_bareCards ? kBareTop : 0.0f;
    ImVec2 p = card(inner, h - bare);
    p.y -= bare;
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const ImU32 white = TC(255, 255, 255, 240), grey = TC(255, 255, 255, 140);
    if (!m_bareCards) {
        iconSliders(dl, {p.x + 24, p.y + 24}, white);
        dl->AddText(ImGui::GetFont(), 16.0f, {p.x + 42, p.y + 15}, white, T("Equalizer"));
    }

    bool changed = false;
    // ---- preset menu
    ImGui::SetCursorScreenPos({p.x + 18, p.y + 46});
    ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, {10, 7});
    ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, 7.0f);
    ImGui::PushStyleVar(ImGuiStyleVar_PopupRounding, 8.0f);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, {6, 6});
    ImGui::PushStyleColor(ImGuiCol_FrameBg, TV(1, 1, 1, 0.09f));
    ImGui::PushStyleColor(ImGuiCol_FrameBgHovered, TV(1, 1, 1, 0.13f));
    ImGui::PushStyleColor(ImGuiCol_Button, TV(1, 1, 1, 0.0f));
    ImGui::SetNextItemWidth(inner - 36 - 70);
    if (glassOn()) ImGui::PushStyleColor(ImGuiCol_PopupBg, TV(0, 0, 0, 0));
    const bool presetOpen = ImGui::BeginCombo("##preset", T(kEqPresets[m_eqPreset].name), ImGuiComboFlags_HeightLargest);
    if (glassOn()) ImGui::PopStyleColor();
    if (presetOpen) {
        glassBehind(3, 8.0f, true, 1.0f);
        m_menuOpen = true;
        for (int i = 1; i < int(std::size(kEqPresets)); ++i) {
            if (ImGui::Selectable(T(kEqPresets[i].name), i == m_eqPreset)) {
                m_eqPreset = i;
                std::copy(std::begin(kEqPresets[i].gains), std::end(kEqPresets[i].gains), m_eqGains);
                changed = true;
            }
        }
        ImGui::EndCombo();
    }
    ImGui::PopStyleColor(3);
    ImGui::PopStyleVar(4);
    // reset
    ImGui::SameLine(0, 10);
    ImGui::SetCursorScreenPos({p.x + inner - 18 - 60, p.y + 46});
    ImGui::PushID("eqreset");
    if (ImGui::InvisibleButton("##reset", {60, 31})) {
        std::fill(std::begin(m_eqGains), std::end(m_eqGains), 0.0f);
        m_eqPreset = 1;  // Flat
        changed = true;
    }
    const bool rh = ImGui::IsItemHovered();
    ImGui::PopID();
    const ImVec2 rs = ImGui::CalcTextSize(T("Reset"));
    dl->AddText({p.x + inner - 18 - 30 - rs.x * 0.5f, p.y + 46 + (31 - rs.y) * 0.5f},
                TC(255, 255, 255, rh ? 230 : 140), T("Reset"));

    // ---- 10 vertical band sliders, -12..+12 dB
    const float top = p.y + 104, bottom = p.y + 266;
    const float labelW = 70.0f;
    const float x0 = p.x + 30, x1 = p.x + inner - labelW - 10;
    const float step = (x1 - x0) / 9.0f;
    const float zeroY = (top + bottom) * 0.5f;
    bool dragging = false;
    for (int b = 0; b < 10; ++b) {
        const float x = x0 + b * step;
        for (int t = 0; t <= 8; ++t)  // dots every 3 dB
            dl->AddCircleFilled({x + 7, top + (bottom - top) * t / 8.0f}, 0.9f, TC(255, 255, 255, 70));
        dl->AddLine({x, top}, {x, bottom}, TC(255, 255, 255, 45), 3.0f);
        ImGui::SetCursorScreenPos({x - 12, top - 8});
        ImGui::PushID(b);
        ImGui::InvisibleButton("##band", {24, bottom - top + 16});
        const ImGuiID knobId = ImGui::GetItemID();
        const bool held = ImGui::IsItemActive();
        if (ImGui::IsItemActive()) {
            dragging = true;
            float g = (zeroY - ImGui::GetIO().MousePos.y) / ((bottom - top) * 0.5f) * 12.0f;
            g = std::clamp(std::round(g * 2.0f) / 2.0f, -12.0f, 12.0f);  // 0.5 dB steps
            if (std::abs(g) < 0.6f) g = 0.0f;
            if (g != m_eqGains[b]) {
                m_eqGains[b] = g;
                m_eqPreset = 0;  // Manual
                changed = true;
            }
        }
        if (ImGui::IsItemHovered()) {
            if (ImGui::IsMouseDoubleClicked(0)) { m_eqGains[b] = 0; m_eqPreset = 0; changed = true; }
            tooltip("%s Hz: %+.1f dB",
                              b < 5 ? std::to_string(int(MpvPlayer::kEqFrequencies[b])).c_str()
                                    : (std::to_string(int(MpvPlayer::kEqFrequencies[b] / 1000)) + "k").c_str(),
                              m_eqGains[b]);
        }
        ImGui::PopID();
        const float ky = zeroY - m_eqGains[b] / 12.0f * (bottom - top) * 0.5f;
        {
            const ImU32 accent = ImGui::GetColorU32(ImGuiCol_SliderGrab);
            dl->AddLine({x, std::min(zeroY, ky)}, {x, std::max(zeroY, ky)}, accent, 3.0f);
            liquidKnob(dl, {x, ky}, knobId, true, held, 1.0f, {x, top}, {x, bottom}, 3.0f, TC(255, 255, 255, 45), zeroY, ky, accent);
        }
        // frequency label
        const float f = MpvPlayer::kEqFrequencies[b];
        const std::string fl = f < 1000 ? std::to_string(int(f)) : std::to_string(int(f / 1000)) + "k";
        const ImVec2 fs = ImGui::GetFont()->CalcTextSizeA(13.0f, FLT_MAX, 0, fl.c_str());
        dl->AddText(ImGui::GetFont(), 13.0f, {x - fs.x * 0.5f, bottom + 14}, grey, fl.c_str());
    }
    const char* dbl[] = {"+12 dB", "0 dB", "-12 dB"};
    const float dby[] = {top, zeroY, bottom};
    for (int i = 0; i < 3; ++i) {
        const ImVec2 ds = ImGui::CalcTextSize(dbl[i]);
        dl->AddText({p.x + inner - 16 - ds.x, dby[i] - ds.y * 0.5f}, grey, dbl[i]);
    }

    // Rebuilding the filter is not free: while dragging send at most ~7 times a second,
    // and always once more when the drag ends.
    const uint64_t now = SDL_GetTicks();
    const bool released = m_eqDragging && !dragging;
    m_eqDragging = dragging;
    if ((changed && (!dragging || now - m_lastEqSent > 140)) || released) {
        out.setEqualizer = true;
        std::copy(std::begin(m_eqGains), std::end(m_eqGains), out.eqGains);
        m_lastEqSent = now;
    }

    ImGui::SetCursorScreenPos({p.x, p.y + h});
    ImGui::Dummy({inner, 0});
}

void Overlay::videoCards(const PlayerState& st, float inner, OverlayActions& out, bool sound) {
    const ImU32 white = TC(255, 255, 255, 240), grey = TC(255, 255, 255, 140);
    // A song: its picture is the cover the music screen draws itself, so shape, decoding and
    // picture settings change nothing. They stay in view, dimmed, closed; speed still works.
    if (sound && (m_panelFold == "shape" || m_panelFold == "adjust")) m_panelFold.clear();

    // ---- aspect / crop / rotation
    const int rotNow = ((st.rotate % 360) + 360) % 360 / 90;
    std::string shape = m_aspectIdx == 0 && m_cropIdx == 0 && rotNow == 0 ? std::string(T("Original")) : std::string();
    if (shape.empty()) {
        auto add = [&](const std::string& t) { shape += (shape.empty() ? "" : ", ") + t; };
        if (m_aspectIdx != 0) add(kAspects[m_aspectIdx]);
        if (m_cropIdx != 0) add(TF("crop {}", {kCrops[m_cropIdx]}));
        if (rotNow != 0) add(kRotations[rotNow]);
    }
    const ImVec2 shapeAt = ImGui::GetCursorScreenPos();
    ImGui::BeginDisabled(sound);
    const bool shapeOpen = panelGroup("shape", T("Picture Shape"), shape, inner);
    ImGui::EndDisabled();
    if (sound) dimSince(shapeAt, inner);
    if (shapeOpen) {
        // (aspect, crop and rotation each keep their name inside the group)
        const float h = 236.0f;
        const ImVec2 p = card(inner, h);
        ImDrawList* dl = ImGui::GetWindowDrawList();
        const float segW = inner - 36;
        iconAspect(dl, {p.x + 26, p.y + 24}, white);
        dl->AddText(ImGui::GetFont(), 16.0f, {p.x + 44, p.y + 15}, white, T("Aspect Ratio"));
        int c = segmented("aspect", kAspects, 6, m_aspectIdx, {p.x + 18, p.y + 46}, segW);
        if (c >= 0) { m_aspectIdx = c; out.setAspect = true; out.aspect = c == 0 ? "" : kAspects[c]; }

        iconCrop(dl, {p.x + 26, p.y + 100}, white);
        dl->AddText(ImGui::GetFont(), 16.0f, {p.x + 44, p.y + 91}, white, T("Crop"));
        c = segmented("crop", kCrops, 6, m_cropIdx, {p.x + 18, p.y + 122}, segW);
        if (c >= 0) { m_cropIdx = c; out.setCrop = true; out.crop = c == 0 ? "" : kCrops[c]; }

        iconRotate(dl, {p.x + 26, p.y + 176}, white);
        dl->AddText(ImGui::GetFont(), 16.0f, {p.x + 44, p.y + 167}, white, T("Rotation"));
        c = segmented("rot", kRotations, 4, rotNow, {p.x + 18, p.y + 196}, segW * 0.6f);
        if (c >= 0) { out.setRotate = true; out.rotate = c * 90; }
        ImGui::SetCursorScreenPos({p.x, p.y + h});
        ImGui::Dummy({inner, 0});
        endGroup();
    }

    // ---- speed: log scale 0.25x .. 16x (1x at one third, like IINA)
    char speedText[32];
    std::snprintf(speedText, sizeof speedText, "%gx", std::round(st.speed * 100.0) / 100.0);
    if (panelGroup("speed", T("Speed"), speedText, inner)) {
        const float h = 118.0f;
        ImVec2 p = card(inner, h - kBareTop);
        p.y -= kBareTop;
        ImDrawList* dl = ImGui::GetWindowDrawList();
        const float fieldW = 72.0f;
        const float x0 = p.x + 22, x1 = p.x + inner - fieldW - 34;
        const float ty = p.y + 70;
        auto toX = [&](double sp) { return x0 + (x1 - x0) * float((std::log2(sp) + 2.0) / 6.0); };
        for (int i = 0; i <= 24; ++i)
            dl->AddCircleFilled({x0 + (x1 - x0) * i / 24.0f, ty + 9}, i % 8 == 0 ? 1.4f : 0.9f, TC(255, 255, 255, 70));
        dl->AddLine({x0, ty}, {x1, ty}, TC(255, 255, 255, 45), 3.0f);
        ImGui::SetCursorScreenPos({x0 - 8, ty - 14});
        ImGui::InvisibleButton("##speed", {x1 - x0 + 16, 28});
        const ImGuiID knobId = ImGui::GetItemID();
        const bool held = ImGui::IsItemActive();
        double shown = st.speed;
        if (ImGui::IsItemActive()) {
            const double f = std::clamp(double((ImGui::GetIO().MousePos.x - x0) / (x1 - x0)), 0.0, 1.0);
            double sp = std::pow(2.0, f * 6.0 - 2.0);
            sp = sp < 2.0 ? std::round(sp * 20.0) / 20.0 : std::round(sp * 4.0) / 4.0;
            for (double snap : {0.5, 1.0, 1.5, 2.0, 4.0})
                if (std::abs(sp - snap) < snap * 0.04) sp = snap;
            if (std::abs(sp - st.speed) > 1e-6) { out.setSpeed = true; out.speed = sp; }
            shown = sp;
        }
        if (ImGui::IsItemHovered() && ImGui::IsMouseDoubleClicked(0)) { out.setSpeed = true; out.speed = 1.0; }
        const float kx = toX(std::clamp(shown, 0.25, 16.0));
        {
            const ImU32 accent = ImGui::GetColorU32(ImGuiCol_SliderGrab);
            dl->AddLine({x0, ty}, {kx, ty}, accent, 3.0f);
            liquidKnob(dl, {kx, ty}, knobId, true, held, 1.0f, {x0, ty}, {x1, ty}, 3.0f, TC(255, 255, 255, 45), x0, kx, accent);
        }
        char buf[32];
        std::snprintf(buf, sizeof buf, "%gx", std::round(shown * 100.0) / 100.0);
        const ImVec2 vs = ImGui::CalcTextSize(buf);
        dl->AddText({kx - vs.x * 0.5f, ty - 30}, grey, buf);
        const char* labels[] = {"0.25x", "1x", "4x", "16x"};
        const double at[] = {0.25, 1.0, 4.0, 16.0};
        for (int i = 0; i < 4; ++i) {
            const ImVec2 ls = ImGui::CalcTextSize(labels[i]);
            const float lx = std::clamp(toX(at[i]) - ls.x * 0.5f, x0 - 6, x1 - ls.x + 6);
            dl->AddText({lx, ty + 18}, grey, labels[i]);
        }
        ImGui::SetCursorScreenPos({p.x + inner - fieldW - 18, ty - 16});
        ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, {8, 7});
        ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, 7.0f);
        ImGui::PushStyleColor(ImGuiCol_FrameBg, TV(1, 1, 1, 0.07f));
        ImGui::SetNextItemWidth(fieldW);
        double field = shown;
        if (ImGui::InputDouble("##speedv", &field, 0, 0, "%.2f", ImGuiInputTextFlags_EnterReturnsTrue)) {
            out.setSpeed = true;
            out.speed = std::clamp(field, 0.01, 100.0);
        }
        ImGui::PopStyleColor();
        ImGui::PopStyleVar(2);
        ImGui::SetCursorScreenPos({p.x, p.y + h});
        ImGui::Dummy({inner, 0});
        endGroup();
    }

    // ---- sleep timer: the video (and the TV) pauses after a while, or at the end of the video
    {
        std::string value = T("Off");
        if (m_sleepChoice == kSleepEndOfVideo) value = T("End of video");
        else if (m_sleepChoice > 0) value = TF("{} min left", {std::to_string(std::max(1, (m_sleepLeft + 59) / 60))});
        if (panelGroup("sleep", T("Sleep Timer"), value, inner)) {
            const float h = 96.0f;
            ImVec2 p = card(inner, h - kBareTop);
            p.y -= kBareTop;  // (the card's first kBareTop points are the header's, as for Speed)
            const char* labels[6] = {"Off", "15", "30", "60", "90", "End"};  // (segmented translates them)
            const int c = segmented("sleep", labels, 6, m_sleepChoice, {p.x + 18, p.y + kBareTop + 15}, inner - 36);
            if (c >= 0 && c != m_sleepChoice) {
                out.setSleep = true;
                out.sleepChoice = c;
            }
            ImGui::SetCursorScreenPos({p.x, p.y + h});
            ImGui::Dummy({inner, 0});
            endGroup();
        }
    }

    // ---- hardware decoding
    {
        const ImVec2 hwAt = ImGui::GetCursorScreenPos();
        ImGui::BeginDisabled(sound);
        const float h = 52.0f;
        const ImVec2 p = card(inner, h);
        ImDrawList* dl = ImGui::GetWindowDrawList();
        iconChip(dl, {p.x + 26, p.y + 26}, white);
        dl->AddText(ImGui::GetFont(), 16.0f, {p.x + 44, p.y + 17}, white, T("Hardware Decoding"));
        if (toggleSwitch("##hwdec", {p.x + inner - 18 - 44, p.y + 14}, st.hwdec)) {
            out.setHwdec = true;
            out.hwdec = !st.hwdec;
        }
        ImGui::SetCursorScreenPos({p.x, p.y + h});
        ImGui::Dummy({inner, 0});
        ImGui::EndDisabled();
        if (sound) dimSince(hwAt, inner);
    }
    ImGui::Dummy({0, 8});

    // ---- picture adjustments, -100..100 with a reset button each
    const bool adjusted = st.brightness || st.contrast || st.saturation || st.gamma || st.hue;
    const ImVec2 adjustAt = ImGui::GetCursorScreenPos();
    ImGui::BeginDisabled(sound);
    const bool adjustOpen = panelGroup("adjust", T("Picture Adjustments"), adjusted ? T("Changed") : T("Default"), inner);
    ImGui::EndDisabled();
    if (sound) dimSince(adjustAt, inner);
    if (adjustOpen) {
        struct Row { const char* label; const char* prop; int value; };
        const Row rows[] = {{T("Brightness"), "brightness", st.brightness}, {T("Contrast"), "contrast", st.contrast},
                            {T("Saturation"), "saturation", st.saturation}, {T("Gamma"), "gamma", st.gamma},
                            {T("Hue"), "hue", st.hue}};
        const float rowH = 34.0f;
        const float h = 14 + rowH * 5 + 8;
        const ImVec2 p = card(inner, h);
        ImDrawList* dl = ImGui::GetWindowDrawList();
        const float labelW = 92.0f;
        const float x0 = p.x + 18 + labelW, x1 = p.x + inner - 52;
        for (int i = 0; i < 5; ++i) {
            const Row& r = rows[i];
            const float cy = p.y + 14 + rowH * i + rowH * 0.5f;
            dl->AddText({p.x + 18, cy - ImGui::GetTextLineHeight() * 0.5f}, white, r.label);
            dl->AddLine({x0, cy}, {x1, cy}, TC(255, 255, 255, 45), 3.0f);
            ImGui::SetCursorScreenPos({x0 - 8, cy - 12});
            ImGui::PushID(r.prop);
            ImGui::InvisibleButton("##pic", {x1 - x0 + 16, 24});
            const ImGuiID knobId = ImGui::GetItemID();
            const bool held = ImGui::IsItemActive();
            int v = r.value;
            if (ImGui::IsItemActive()) {
                v = int(std::round((ImGui::GetIO().MousePos.x - x0) / (x1 - x0) * 200.0f - 100.0f));
                v = std::clamp(v, -100, 100);
                if (std::abs(v) <= 2) v = 0;
                if (v != r.value) { out.pictureProperty = r.prop; out.pictureValue = v; }
            }
            if (ImGui::IsItemHovered()) {
                tooltip("%d", v);
                if (ImGui::IsMouseDoubleClicked(0)) { out.pictureProperty = r.prop; out.pictureValue = 0; }
            }
            const float kx = x0 + (x1 - x0) * (v + 100) / 200.0f;
            {
                const ImU32 accent = ImGui::GetColorU32(ImGuiCol_SliderGrab);
                const float mid = (x0 + x1) * 0.5f;
                dl->AddLine({std::min(mid, kx), cy}, {std::max(mid, kx), cy}, accent, 3.0f);
                liquidKnob(dl, {kx, cy}, knobId, true, held, 1.0f, {x0, cy}, {x1, cy}, 3.0f, TC(255, 255, 255, 45), mid, kx, accent);
            }
            // reset button
            const ImVec2 rc{p.x + inner - 26, cy};
            ImGui::SetCursorScreenPos({rc.x - 11, rc.y - 11});
            if (ImGui::InvisibleButton("##reset", {22, 22})) { out.pictureProperty = r.prop; out.pictureValue = 0; }
            const ImU32 rcol = TC(255, 255, 255, ImGui::IsItemHovered() ? 230 : (v != 0 ? 170 : 90));
            dl->AddCircleFilled(rc, 9.0f, TC(255, 255, 255, 25), 20);
            dl->PathArcTo(rc, 5.0f, 0.6f, 5.6f, 14);
            dl->PathStroke(rcol, 0, 1.4f);
            dl->AddTriangleFilled({rc.x + 3.5f, rc.y - 5.5f}, {rc.x + 6.5f, rc.y - 1.0f}, {rc.x + 1.5f, rc.y - 1.0f}, rcol);
            ImGui::PopID();
        }
        ImGui::SetCursorScreenPos({p.x, p.y + h});
        ImGui::Dummy({inner, 0});
        endGroup();
    }
}

void Overlay::drawPlaylist(const PlayerState& st, const PlaylistView& pl, OverlayActions& out) {
    // a pane of its own: kSidePanelGap from the window's edges and below the title bar, round corners
    // (`size.y` is its bottom here)
    const float g = kSidePanelGap, y0 = topInset() + g;
    const ImVec2 size{ImGui::GetIO().DisplaySize.x, ImGui::GetIO().DisplaySize.y - g};
    const float w = panelWidth(size.x) - 2.0f * g;
    const float x = m_leftVisibleW - panelWidth(size.x) + g;

    ImGui::SetNextWindowPos({x, y0});
    ImGui::SetNextWindowSize({w, size.y - y0});
    ImGui::PushStyleColor(ImGuiCol_WindowBg, glassOn() ? TV(0, 0, 0, 0) : TV(0.12f, 0.12f, 0.14f, 0.99f));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, kSidePanelRadius);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, {0, 0});
    ImGui::Begin("##playlist", nullptr, ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove |
                 ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoScrollWithMouse);
    ImGui::PopStyleVar(2);
    ImGui::PopStyleColor();
    const bool listGlass = glassBehind(2, kSidePanelRadius, true, 1.0f);
    m_menuOpen = true;
    const bool hovered = ImGui::IsWindowHovered(ImGuiHoveredFlags_ChildWindows);
    if (hovered) m_hoveringPanel = true;
    ImDrawList* dl = ImGui::GetWindowDrawList();
    if (!listGlass)  // (the glass has its own rim)
        dl->AddRect({x, y0}, {x + w, size.y}, TC(255, 255, 255, 26), kSidePanelRadius);
    const ImU32 white = TC(255, 255, 255, 235);

    // ---- header: [playlist | chapters] tabs, close button on the right
    const float hy = y0 + 14.0f;
    const ImVec2 t0{x + 20, hy};
    dl->AddRectFilled(t0, {t0.x + 96, t0.y + 36}, TC(255, 255, 255, 18), 18.0f);
    for (int i = 0; i < 2; ++i) {
        const ImVec2 a{t0.x + 4 + i * 44.0f, t0.y + 4};
        ImGui::SetCursorScreenPos(a);
        ImGui::PushID(i);
        if (ImGui::InvisibleButton("##pltab", {44, 28})) m_chaptersTab = i == 1;
        const bool hov = ImGui::IsItemHovered();
        ImGui::PopID();
        const bool sel = (i == 1) == m_chaptersTab;
        if (sel) {  // a capsule of glass that slides to the selected tab
            const float ax = animateTo(ImGui::GetID("##plpill"), m_chaptersTab ? 44.0f : 0.0f, 18.0f, true);
            glassBlob(dl, {t0.x + 4 + ax, a.y}, {t0.x + 4 + ax + 44, a.y + 28}, 14.0f, TC(255, 255, 255, 34), 1.0f);
        } else if (hov) dl->AddRectFilled(a, {a.x + 44, a.y + 28}, TC(255, 255, 255, 16), 14.0f);
        const ImVec2 ic{a.x + 22, a.y + 14};
        if (i == 0) iconPlaylist(dl, ic, 18, white, false);
        else        iconChapters(dl, ic, white);
    }
    const ImVec2 closeC{x + w - 38, hy + 18};
    ImGui::SetCursorScreenPos({closeC.x - 18, closeC.y - 18});
    if (ImGui::InvisibleButton("##plclose", {36, 36})) m_playlistOpen = false;
    dl->AddCircleFilled(closeC, 18, TC(255, 255, 255, ImGui::IsItemHovered() ? 36 : 22), 32);
    dl->AddLine({closeC.x + 3, closeC.y - 6}, {closeC.x - 3, closeC.y}, white, 2.0f);
    dl->AddLine({closeC.x - 3, closeC.y}, {closeC.x + 3, closeC.y + 6}, white, 2.0f);

    const float listTop = hy + 54;
    const float footerH = 52.0f;
    const float listH = size.y - listTop - footerH;
    const float rowH = 54.0f;

    ImGui::SetCursorScreenPos({x, listTop});
    ImGui::PushStyleVar(ImGuiStyleVar_ScrollbarSize, 6.0f);
    ImGui::BeginChild("##pllist", {w - 1, listH}, ImGuiChildFlags_None);
    ImGui::PopStyleVar();
    ImDrawList* ld = ImGui::GetWindowDrawList();
    const float rw = ImGui::GetContentRegionAvail().x;

    if (!m_chaptersTab) {
        const int n = int(st.playlist.size());
        int dropAt = -1;
        for (int i = 0; i < n; ++i) {
            const PlaylistEntry& e = st.playlist[size_t(i)];
            const ImVec2 a = ImGui::GetCursorScreenPos();
            const ImVec2 b{a.x + rw, a.y + rowH};
            ImGui::PushID(i);
            ImGui::InvisibleButton("##row", {rw, rowH});
            const bool hov = ImGui::IsItemHovered();
            if (ImGui::IsItemClicked()) m_playlistSelected = i;
            if (hov && ImGui::IsMouseDoubleClicked(0)) out.playlistPlay = i;
            if (ImGui::IsItemActive() && ImGui::IsMouseDragging(0, 6.0f)) m_dragFrom = i;
            ImGui::PopID();
            const bool sel = m_playlistSelected == i;
            if (sel)      ld->AddRectFilled(a, b, TC(34, 196, 186, 70));
            else if (hov) ld->AddRectFilled(a, b, TC(255, 255, 255, 12));
            ld->AddLine({a.x, b.y - 0.5f}, {b.x, b.y - 0.5f}, TC(255, 255, 255, 14));

            const float ty = a.y + (rowH - ImGui::GetTextLineHeight()) * 0.5f - 2;
            if (e.current) iconPlay(ld, {a.x + 22, a.y + rowH * 0.5f - 2}, 11, white);
            const double dur = i < int(pl.durations.size()) ? pl.durations[size_t(i)] : -1;
            const std::string d = dur > 0 ? clockText(dur) : "";
            const ImVec2 ds = ImGui::CalcTextSize(d.c_str());
            ld->AddText({b.x - 16 - ds.x, ty}, TC(255, 255, 255, 130), d.c_str());
            const std::string name = displayName(e);
            ld->PushClipRect({a.x + 40, a.y}, {b.x - 26 - ds.x, b.y}, true);
            ld->AddText({a.x + 40, ty}, TC(255, 255, 255, e.current ? 255 : 220), name.c_str());
            ld->PopClipRect();

            // watched so far (IINA draws it under the row)
            const float prog = i < int(pl.progress.size()) ? pl.progress[size_t(i)] : 0.0f;
            if (prog > 0.0f)
                ld->AddRectFilled({a.x, b.y - 3}, {a.x + rw * std::min(prog, 1.0f), b.y - 1}, TC(34, 196, 186, 255));

            // where a dragged row would land
            if (m_dragFrom >= 0) {
                const float my = ImGui::GetIO().MousePos.y;
                if (my >= a.y && my < b.y) dropAt = my < (a.y + b.y) * 0.5f ? i : i + 1;
            }
        }
        if (m_dragFrom >= 0) {
            const float my = ImGui::GetIO().MousePos.y;
            if (dropAt < 0) dropAt = my < ImGui::GetWindowPos().y + 4 ? 0 : n;
            const float ly = ImGui::GetWindowPos().y + dropAt * rowH - ImGui::GetScrollY();
            ld->AddLine({ImGui::GetWindowPos().x + 8, ly}, {ImGui::GetWindowPos().x + rw - 8, ly},
                        TC(34, 196, 186, 255), 2.0f);
            if (!ImGui::IsMouseDown(0)) {
                if (dropAt != m_dragFrom && dropAt != m_dragFrom + 1) {
                    out.playlistMoveFrom = m_dragFrom;
                    out.playlistMoveTo = dropAt;
                    m_playlistSelected = dropAt > m_dragFrom ? dropAt - 1 : dropAt;
                }
                m_dragFrom = -1;
            }
        }
        if (n == 0) {
            ImGui::SetCursorPos({20, 20});
            ImGui::TextDisabled("%s", T("Drop videos here or press + to add them."));
        }
    } else {
        for (int i = 0; i < int(st.chapters.size()); ++i) {
            const Chapter& c = st.chapters[size_t(i)];
            const ImVec2 a = ImGui::GetCursorScreenPos();
            const ImVec2 b{a.x + rw, a.y + rowH};
            ImGui::PushID(i);
            if (ImGui::InvisibleButton("##ch", {rw, rowH})) out.seekChapter = i;
            const bool hov = ImGui::IsItemHovered();
            ImGui::PopID();
            if (hov) ld->AddRectFilled(a, b, TC(255, 255, 255, 12));
            ld->AddLine({a.x, b.y - 0.5f}, {b.x, b.y - 0.5f}, TC(255, 255, 255, 14));
            const float ty = a.y + (rowH - ImGui::GetTextLineHeight()) * 0.5f;
            if (i == st.chapter) iconPlay(ld, {a.x + 22, a.y + rowH * 0.5f}, 11, white);
            const std::string t = clockText(c.time);
            const ImVec2 ts = ImGui::CalcTextSize(t.c_str());
            ld->AddText({b.x - 16 - ts.x, ty}, TC(255, 255, 255, 130), t.c_str());
            ld->PushClipRect({a.x + 40, a.y}, {b.x - 26 - ts.x, b.y}, true);
            ld->AddText({a.x + 40, ty}, TC(255, 255, 255, 230), c.title.c_str());
            ld->PopClipRect();
        }
        if (st.chapters.empty()) {
            ImGui::SetCursorPos({20, 20});
            ImGui::TextDisabled("%s", T("This video has no chapters."));
        }
    }
    ImGui::EndChild();

    // ---- footer: repeat, shuffle, sort | total | add, remove, clear
    const float fy = size.y - footerH * 0.5f;
    dl->AddLine({x, size.y - footerH}, {x + w, size.y - footerH}, TC(255, 255, 255, 20));
    if (footerButton("##repeat", {x + 30, fy}, st.loopFile || st.loopPlaylist,
                     st.loopFile ? +[](ImDrawList* d, ImVec2 c, ImU32 col) { iconRepeat(d, c, col, true); }
                                 : +[](ImDrawList* d, ImVec2 c, ImU32 col) { iconRepeat(d, c, col, false); }))
        out.cycleRepeat = true;
    if (ImGui::IsItemHovered())
        tooltip("%s", st.loopFile ? T("Repeat: this video") : st.loopPlaylist ? T("Repeat: playlist") : T("Repeat: off"));
    if (footerButton("##shuffle", {x + 62, fy}, st.shuffled, iconShuffle)) out.toggleShuffle = true;
    if (ImGui::IsItemHovered()) tooltip("%s", T("Shuffle"));
    if (footerButton("##sort", {x + 94, fy}, false, iconSort)) out.playlistSort = true;
    if (ImGui::IsItemHovered()) tooltip("%s", T("Sort by name"));

    double total = 0;
    for (size_t i = 0; i < st.playlist.size() && i < pl.durations.size(); ++i)
        if (pl.durations[i] > 0) total += pl.durations[i];
    const std::string tt = total > 0 && w >= 360 ? TF("{} in total", {clockText(total)}) : "";
    const ImVec2 ts = ImGui::CalcTextSize(tt.c_str());
    dl->AddText({x + w * 0.5f - ts.x * 0.5f + 20, fy - ts.y * 0.5f}, TC(255, 255, 255, 130), tt.c_str());

    if (footerButton("##add", {x + w - 94, fy}, false, [](ImDrawList* d, ImVec2 c, ImU32 col) {
            d->AddLine({c.x - 7, c.y}, {c.x + 7, c.y}, col, 1.6f);
            d->AddLine({c.x, c.y - 7}, {c.x, c.y + 7}, col, 1.6f);
        }))
        out.playlistAdd = true;
    if (ImGui::IsItemHovered()) tooltip("%s", T("Add files..."));
    if (footerButton("##remove", {x + w - 62, fy}, false, [](ImDrawList* d, ImVec2 c, ImU32 col) {
            d->AddLine({c.x - 7, c.y}, {c.x + 7, c.y}, col, 1.6f);
        }) && m_playlistSelected >= 0 && m_playlistSelected < int(st.playlist.size())) {
        out.playlistRemove = m_playlistSelected;
        m_playlistSelected = -1;
    }
    if (ImGui::IsItemHovered()) tooltip("%s", T("Remove selected"));
    if (footerButton("##clear", {x + w - 30, fy}, false, iconTrash)) out.playlistClear = true;
    if (ImGui::IsItemHovered()) tooltip("%s", T("Clear playlist (keeps the playing video)"));

    ImGui::End();

    // A click on the video (right of the playlist, not on the control bar or the side panel)
    // closes it, as it does the side panel.
    const ImVec2 mp = ImGui::GetIO().MousePos;
    if (m_playlistOpen && ImGui::IsMouseClicked(0) && !hovered && !m_hoveringPanel && mp.x > x + w &&
        mp.x < size.x - m_panelVisibleW && mp.y > topInset())
        m_playlistOpen = false;
}

void Overlay::drawResultsDialog(const OnlineView& online, OverlayActions& out) {
    const OpenSubtitlesStatus* st = online.status;
    const ImVec2 size = ImGui::GetIO().DisplaySize;
    const float areaW = size.x - m_panelVisibleW;  // the video area left of the side panel
    const float w = std::min(760.0f, areaW - 32.0f);
    // keep clear of the control bar at the bottom
    const float free = size.y - controlsHeight() - 24.0f;
    const float h = std::max(260.0f, std::min(600.0f, free - 24.0f));
    const ImVec2 pos{(areaW - w) * 0.5f, std::max(16.0f, (free - h) * 0.5f)};

    ImGui::SetNextWindowPos(pos);
    ImGui::SetNextWindowSize({w, h});
    ImGui::PushStyleColor(ImGuiCol_WindowBg, TV(0.13f, 0.14f, 0.17f, 0.97f));
    ImGui::PushStyleColor(ImGuiCol_Border, TV(1, 1, 1, 0.12f));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 14.0f);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 1.0f);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, {26, 20});
    ImGui::Begin("##subresults", nullptr, ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove |
                 ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoScrollbar);
    ImGui::PopStyleVar(3);
    ImGui::PopStyleColor(2);
    m_menuOpen = true;
    if (ImGui::IsWindowHovered(ImGuiHoveredFlags_ChildWindows)) m_hoveringPanel = true;

    ImDrawList* dl = ImGui::GetWindowDrawList();
    const float inner = w - 52.0f;
    const bool searching = st && st->searching;
    const bool downloading = st && st->downloadingId != 0;
    const bool hasResults = st && !st->results.empty();

    // ---- title + hint
    ImVec2 p = ImGui::GetCursorScreenPos();
    const std::string title = searching ? T("Searching...") : (st && !st->message.empty() && !downloading && hasResults)
                                                              ? st->message
                                                          : (st && !st->results.empty()) ? TF("{} subtitles found.", {std::to_string(st->results.size())})
                                                          : (st ? st->message : std::string());
    // the daily-limit note is two sentences: smaller and wrapped, the rest stays one big line
    const bool longNote = st && st->limitReached;
    const float titleSize = longNote ? 17.0f : 24.0f;
    const float titleH = longNote ? ImGui::GetFont()->CalcTextSizeA(titleSize, FLT_MAX, inner, title.c_str()).y : 24.0f;
    dl->AddText(ImGui::GetFont(), titleSize, p, st && st->error ? TC(255, 140, 128, 255) : TC(255, 255, 255, 245),
                title.c_str(), nullptr, longNote ? inner : 0.0f);
    if (hasResults)
        dl->AddText(ImGui::GetFont(), 15.0f, {p.x, p.y + titleH + 8}, TC(255, 255, 255, 110),
                    downloading ? T("Downloading the selected subtitle...") : T("Please click to select subtitles to download:"));
    ImGui::SetCursorScreenPos({p.x, p.y + titleH + 34});

    // ---- refine: title + languages + search (in case the file name guess is off)
    const float searchW = ImGui::CalcTextSize(T("Search")).x + 40;
    const float langW = 110.0f;
    bool go = textField("##q", m_queryBuf, sizeof m_queryBuf, inner - langW - searchW - 20, 0, T("Movie or episode name"));
    ImGui::SameLine(0, 10);
    go |= textField("##l", m_langBuf, sizeof m_langBuf, langW, 0, "tr,en");
    ImGui::SameLine(0, 10);
    const ImVec2 sp = ImGui::GetCursorScreenPos();
    ImGui::BeginDisabled(searching || downloading);
    go |= pillButton(T("Search"), sp, 35.0f);
    ImGui::EndDisabled();
    if (go && !searching && !downloading) {
        out.onlineSearch = true;
        out.onlineQuery = m_queryBuf;
        out.onlineLanguages = m_langBuf;
        m_selectedResult = -1;
    }
    ImGui::SetCursorScreenPos({p.x, sp.y + 48});

    // ---- results
    const float footerH = 44.0f;
    const float listH = std::max(80.0f, ImGui::GetContentRegionAvail().y - footerH);
    ImGui::PushStyleColor(ImGuiCol_ChildBg, TV(1, 1, 1, 0.05f));
    ImGui::PushStyleVar(ImGuiStyleVar_ChildRounding, 10.0f);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, {0, 6});
    ImGui::PushStyleVar(ImGuiStyleVar_ScrollbarSize, 6.0f);
    ImGui::BeginChild("##list", {inner, listH}, ImGuiChildFlags_AlwaysUseWindowPadding);
    ImGui::PopStyleVar(3);
    ImGui::PopStyleColor();
    if (hasResults) {
        ImDrawList* ld = ImGui::GetWindowDrawList();
        const float rw = ImGui::GetContentRegionAvail().x;
        const float rowH = 66.0f;
        for (size_t i = 0; i < st->results.size(); ++i) {
            const OnlineSubtitle& r = st->results[i];
            const ImVec2 a = ImGui::GetCursorScreenPos();
            const ImVec2 b{a.x + rw, a.y + rowH};
            ImGui::PushID(int(i));
            if (ImGui::InvisibleButton("##row", {rw, rowH}) && !downloading) m_selectedResult = int(i);
            const bool hov = ImGui::IsItemHovered();
            if (hov && ImGui::IsMouseDoubleClicked(0) && !downloading) {
                m_selectedResult = int(i);
                out.onlineDownload = int(i);
            }
            ImGui::PopID();
            const bool sel = m_selectedResult == int(i);
            if (sel)      ld->AddRectFilled({a.x + 6, a.y}, {b.x - 6, b.y}, TC(34, 196, 186, 90), 8.0f);
            else if (hov) ld->AddRectFilled({a.x + 6, a.y}, {b.x - 6, b.y}, TC(255, 255, 255, 12), 8.0f);

            // line 1 (small, grey): language (year) fps  [down-arrow] downloads ... date
            float x = a.x + 24;
            const float y1 = a.y + 12;
            const ImU32 grey = TC(255, 255, 255, 150);
            auto small = [&](const std::string& t) {
                ld->AddText(ImGui::GetFont(), 14.0f, {x, y1}, grey, t.c_str());
                x += ImGui::GetFont()->CalcTextSizeA(14.0f, FLT_MAX, 0, t.c_str()).x + 12;
            };
            small(r.language);
            if (r.year > 0) small("(" + std::to_string(r.year) + ")");
            if (r.fps > 0) {
                char f[16];
                std::snprintf(f, sizeof f, "%.2f fps", r.fps);
                small(f);
            }
            // download count with a small arrow icon
            ld->AddLine({x + 4, y1 + 2}, {x + 4, y1 + 12}, grey, 1.6f);
            ld->AddTriangleFilled({x, y1 + 9}, {x + 8, y1 + 9}, {x + 4, y1 + 14}, grey);
            x += 11;
            small(std::to_string(r.downloads));
            if (r.hashMatch) {
                const ImVec2 ts = ImGui::GetFont()->CalcTextSizeA(13.0f, FLT_MAX, 0, T("Exact match"));
                ld->AddRectFilled({x, y1 - 1}, {x + ts.x + 10, y1 + 16}, TC(52, 168, 83, 210), 4.0f);
                ld->AddText(ImGui::GetFont(), 13.0f, {x + 5, y1}, TC(255, 255, 255, 255), T("Exact match"));
                x += ts.x + 18;
            }
            if (!r.localPath.empty()) {  // downloaded before: added again without a download
                const ImVec2 ts = ImGui::GetFont()->CalcTextSizeA(13.0f, FLT_MAX, 0, T("Downloaded"));
                ld->AddRectFilled({x, y1 - 1}, {x + ts.x + 10, y1 + 16}, TC(34, 150, 142, 220), 4.0f);
                ld->AddText(ImGui::GetFont(), 13.0f, {x + 5, y1}, TC(255, 255, 255, 255), T("Downloaded"));
                x += ts.x + 18;
            }
            if (r.hearingImpaired) small("HI");
            const std::string date = st->downloadingId == r.fileId ? T("Downloading...") : prettyDate(r.uploadDate);
            const float dw = ImGui::GetFont()->CalcTextSizeA(14.0f, FLT_MAX, 0, date.c_str()).x;
            ld->AddText(ImGui::GetFont(), 14.0f, {b.x - 24 - dw, y1}, TC(255, 255, 255, 110), date.c_str());

            // line 2: release name
            ld->PushClipRect({a.x + 20, a.y}, {b.x - 20, b.y}, true);
            ld->AddText(ImGui::GetFont(), 17.0f, {a.x + 24, a.y + 34}, TC(255, 255, 255, 245), r.release.c_str());
            ld->PopClipRect();
        }
    } else if (!searching && st && !st->message.empty() && !st->error) {
        ImGui::SetCursorPos({24, 16});
        ImGui::TextDisabled("%s", T("Try another title or language."));
    }
    ImGui::EndChild();

    // ---- footer: Account... on the left, SAVE... / CANCEL / DOWNLOAD on the right
    // (one downloaded before: ADD, as it comes from the copy kept here, and SAVE... to keep it
    // as a file of your own)
    const ImVec2 f{p.x, ImGui::GetCursorScreenPos().y + 14};
    float tw = 0;
    const bool picked = m_selectedResult >= 0 && hasResults && size_t(m_selectedResult) < st->results.size();
    const bool kept = picked && !st->results[size_t(m_selectedResult)].localPath.empty();
    const bool canDownload = picked && !downloading && !searching;
    if (textButton(downloading ? T("DOWNLOADING...") : kept ? T("ADD") : T("DOWNLOAD"), {f.x + inner, f.y},
                   TC(110, 165, 255, 255), canDownload, &tw))
        out.onlineDownload = m_selectedResult;
    float cw = 0;
    if (textButton(T("CANCEL"), {f.x + inner - tw - 28, f.y}, TC(255, 255, 255, 190), true, &cw) ||
        ImGui::IsKeyPressed(ImGuiKey_Escape))
        m_resultsOpen = false;
    if (kept) {
        float sw = 0;
        if (textButton(T("SAVE..."), {f.x + inner - tw - 28 - cw - 28, f.y}, TC(255, 255, 255, 190), !downloading, &sw))
            out.onlineSave = m_selectedResult;
    }
    // After the daily limit without an account, the way out stands out: logging in gives more
    const bool loginForMore = st && st->limitReached && online.settings && online.settings->username.empty();
    const char* acct = loginForMore ? T("Log in for more...") : T("Account...");
    ImGui::SetCursorScreenPos({f.x - 6, f.y - 6});
    if (ImGui::InvisibleButton("##acct", {ImGui::CalcTextSize(acct).x + 12, 30})) openAccountForm(online);
    const bool acctHover = ImGui::IsItemHovered();
    dl->AddText({f.x, f.y}, loginForMore ? TC(110, 165, 255, acctHover ? 255 : 220) : TC(255, 255, 255, acctHover ? 220 : 120), acct);
    ImGui::End();
}

void Overlay::drawGeneralTab(float inner, OverlayActions& out) {
    ImDrawList* dl = ImGui::GetWindowDrawList();

    // Every group closed but one at most: a click on a group's name opens it (and closes the
    // one open), with what it is set to shown beside the name while closed. Shown all open,
    // the tab ran several screens long.
    auto fold = [&](const char* id, const char* title, const std::string& value) {
        const bool open = m_generalOpen == id;
        if (foldHeader(id, title, value, inner, open)) {
            m_generalOpen = open ? std::string() : std::string(id);
            m_captureKey = -1;
        }
        return m_generalOpen == id;
    };
    auto done = [&] { m_generalOpen.clear(); };  // a choice made: the group closes

    // ---- language: the system's, or one of ours (each in its own name)
    {
        const auto& langs = i18n::languages();
        const std::string& chosen = i18n::choice();
        std::string current = "English";
        for (const auto& l : langs) if (l.code == i18n::language()) current = l.name;
        std::vector<std::string> labels{chosen.empty() ? TF("System language ({})", {current})
                                                       : std::string(T("System language"))};
        int selected = 0;
        for (size_t i = 0; i < langs.size(); ++i) {
            labels.push_back(langs[i].name);
            if (!chosen.empty() && langs[i].code == chosen) selected = int(i) + 1;
        }
        if (fold("language", T("Language"), selected == 0 ? current : labels[size_t(selected)])) {
            int picked = -1;
            if (choiceList("##language", labels, selected, inner, picked) && picked != selected) {
                i18n::choose(picked == 0 ? std::string() : langs[size_t(picked - 1)].code);
                done();
            }
            ImGui::Dummy({0, 12});
        }
    }

    // ---- appearance: dark, light or the system's
    {
        const std::vector<std::string> labels{T("System"), T("Dark"), T("Light")};
        const Theme themes[] = {Theme::System, Theme::Dark, Theme::Light};
        int selected = 0;
        for (int i = 0; i < 3; ++i) if (themes[i] == m_theme) selected = i;
        if (fold("appearance", T("Appearance"), labels[size_t(selected)])) {
            int picked = -1;
            if (choiceList("##appearance", labels, selected, inner, picked) && picked != selected) {
                setTheme(themes[picked]);
                done();
            }
            ImGui::Dummy({0, 12});
        }
    }

    // ---- video quality: the best picture or the battery's sake (automatic: by the power source)
    {
        // Automatic says what it does right now
        const std::vector<std::string> labels{
            m_quality != VideoQuality::Automatic ? std::string(T("Automatic"))
            : m_onBattery ? std::string(T("Automatic (now: battery saver, on battery)"))
                          : std::string(T("Automatic (now: best quality, plugged in)")),
            T("Battery Saver"), T("Best Quality")};
        const VideoQuality qs[] = {VideoQuality::Automatic, VideoQuality::BatterySaver, VideoQuality::Best};
        int selected = 0;
        for (int i = 0; i < 3; ++i) if (qs[i] == m_quality) selected = i;
        const char* const shortName[] = {"Automatic", "Battery Saver", "Best Quality"};
        if (fold("quality", T("Video Quality"), T(shortName[selected]))) {
            int picked = -1;
            if (choiceList("##quality", labels, selected, inner, picked) && picked != selected) {
                setVideoQuality(qs[picked]);
                done();
            }
            ImGui::Dummy({0, 6});
            ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + inner);
            ImGui::TextColored(TV(1, 1, 1, 0.55f), "%s",
                               T("Automatic: the best picture when plugged in, the battery saver on battery."));
            ImGui::PopTextWrapPos();
            ImGui::Dummy({0, 12});
        }
    }

    // ---- while music plays: the cover, or a picture of the sound
    {
        const std::vector<std::string> labels{
            m_onBattery ? std::string(T("Automatic (now: cover, on battery)")) : std::string(T("Automatic (now: sphere, plugged in)")),
            T("Cover"), T("Sphere")};
        const MusicView views[] = {MusicView::Automatic, MusicView::Cover, MusicView::Glow};
        int selected = 0;
        for (int i = 0; i < 3; ++i) if (views[i] == m_musicView) selected = i;
        const char* const shortName[] = {"Automatic", "Cover", "Sphere"};
        if (fold("music", T("Music Screen"), T(shortName[selected]))) {
            int picked = -1;
            if (choiceList("##musicview", labels, selected, inner, picked) && picked != selected) {
                setMusicView(views[picked]);
                done();
            }
            ImGui::Dummy({0, 6});
            ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + inner);
            ImGui::TextColored(TV(1, 1, 1, 0.55f), "%s",
                               T("Automatic: the sphere, which moves with the music, when plugged in; the cover on battery. The Apple TV shows the cover."));
            ImGui::PopTextWrapPos();
            ImGui::Dummy({0, 12});
        }
    }

    // ---- the keyboard: every shortcut, so they can be found
    if (fold("keys", T("Keyboard Shortcuts"), keys::isDefault() ? std::string() : std::string(T("Changed")))) {
        // every action with its keys; a click on the keys waits for new ones
        const float rowH = 30.0f;
        const int n = keys::Count + 1;  // (+ Escape, which can't be changed)
        const ImVec2 p = card(inner, 12.0f + rowH * n);
        ImDrawList* dl = ImGui::GetWindowDrawList();
        ImFont* font = ImGui::GetFont();
        const float fs = ImGui::GetFontSize();
        for (int i = 0; i < n; ++i) {
            const bool fixed = i == keys::Count;
            const float y = p.y + 6 + rowH * i;
            const char* what = fixed ? "Close the panel, leave full screen or picture in picture" : keys::label(keys::Action(i));
            const bool waiting = !fixed && m_captureKey == i;
            const std::string k = fixed ? std::string("Esc") : waiting ? std::string(T("Press keys...")) : keys::text(keys::get(keys::Action(i)));
            dl->AddText(font, fs, {p.x + 18, y + (rowH - fs) * 0.5f}, TC(255, 255, 255, 210), T(what));
            // the keys in a small key cap on the right; clicking it waits for new keys
            const ImVec2 ks = font->CalcTextSizeA(fs, FLT_MAX, 0.0f, k.c_str());
            const ImVec2 k1{p.x + inner - 18, y + rowH * 0.5f + 11};
            const ImVec2 k0{k1.x - std::max(ks.x + 16, 34.0f), y + rowH * 0.5f - 11};
            bool hov = false;
            if (!fixed) {
                ImGui::SetCursorScreenPos(k0);
                ImGui::PushID(i);
                if (ImGui::InvisibleButton("##key", {k1.x - k0.x, k1.y - k0.y})) m_captureKey = waiting ? -1 : i;
                hov = ImGui::IsItemHovered();
                ImGui::PopID();
                if (hov) ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
            }
            dl->AddRectFilled(k0, k1, waiting ? TC(34, 196, 186, 255) : TC(255, 255, 255, hov ? 40 : 18), 5.0f);
            dl->AddText(font, fs, {k0.x + (k1.x - k0.x - ks.x) * 0.5f, y + (rowH - fs) * 0.5f},
                        waiting ? TC(255, 255, 255, 255) : TC(255, 255, 255, fixed ? 120 : 200), k.c_str());
        }
        ImGui::SetCursorScreenPos({p.x, p.y + 12.0f + rowH * n});
        ImGui::Dummy({inner, 0});
        ImGui::Dummy({0, 6});
        ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + inner);
        ImGui::TextColored(TV(1, 1, 1, 0.55f), "%s",
                           T("Click a key to change it, then press the new keys. Backspace leaves an action without a key, Esc cancels."));
        ImGui::PopTextWrapPos();
        if (!keys::isDefault()) {
            ImGui::Dummy({0, 8});
            if (pillButton(T("Reset to Defaults"), ImGui::GetCursorScreenPos(), 30.0f)) {
                keys::resetAll();
                m_captureKey = -1;
            }
            ImGui::Dummy({0, 34});
        }
        ImGui::Dummy({0, 12});
    }

    // ---- the next episode: the ones after it in its folder, and the card at the end
    {
        const std::vector<std::string> labels{T("Play the next ones from the folder"), T("Only what I open")};
        const int selected = m_nextEpisodes ? 0 : 1;
        if (fold("next", T("Next Episode"), m_nextEpisodes ? T("From the folder") : T("Only what I open"))) {
            int picked = -1;
            if (choiceList("##nextepisode", labels, selected, inner, picked) && picked != selected) {
                setNextEpisodes(picked == 0);
                done();
            }
            ImGui::Dummy({0, 6});
            ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + inner);
            ImGui::TextColored(TV(1, 1, 1, 0.55f), "%s",
                               T("A video opened on its own brings the ones after it in its folder into the playlist. "
                                 "In its last 10 seconds you can start the next one or stay."));
            ImGui::PopTextWrapPos();
            ImGui::Dummy({0, 12});
        }
    }

    // ---- the phone remote: a page on the phone, found with the QR code
    if (fold("remote", T("Phone Remote"), m_remoteOn ? T("On") : T("Off"))) {
        ImFont* font = ImGui::GetFont();
        const float fs = ImGui::GetFontSize();
        const float wrap = inner - 36.0f;
        auto note = [&](const std::string& text, float alpha) {
            ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + inner);
            ImGui::TextColored(TV(1, 1, 1, alpha), "%s", text.c_str());
            ImGui::PopTextWrapPos();
        };
        {
            const float rowH = 52.0f;
            const ImVec2 p = card(inner, rowH);
            dl->AddText(font, fs, {p.x + 18, p.y + (rowH - fs) * 0.5f}, TC(255, 255, 255, 220), T("Use a phone as the remote"));
            if (toggleSwitch("##remote", {p.x + inner - 18 - 44, p.y + (rowH - 24) * 0.5f}, m_remoteOn)) {
                m_remoteOn = !m_remoteOn;
                if (m_remoteToken.empty()) m_remoteToken = newRemoteToken();
                saveRemote();
                out.remoteChanged = true;
            }
            ImGui::SetCursorScreenPos({p.x, p.y + rowH});
            ImGui::Dummy({inner, 0});
        }
        ImGui::Dummy({0, 8});
        if (!m_remoteOn) {
            note(T("A page on your phone becomes the remote: play, pause, seek, volume, audio and subtitles, here and on the Apple TV. "
                   "Nothing to install."), 0.55f);
        } else if (!m_remoteProblem.empty()) {
            note(T(m_remoteProblem.c_str()), 0.75f);
        } else if (m_qrSize > 0) {
            // the code, black on white with its quiet border, as large as the panel allows
            const float side = std::min(wrap, 240.0f);
            const ImVec2 c0 = ImGui::GetCursorScreenPos();
            const ImVec2 q0{c0.x + (inner - side) * 0.5f, c0.y};
            dl->AddRectFilled(q0, {q0.x + side, q0.y + side}, IM_COL32(255, 255, 255, 255), 12.0f);
            const float cell = std::floor(side / float(m_qrSize + 8) * 4.0f) / 4.0f;
            const float o = (side - cell * m_qrSize) * 0.5f;
            for (int y = 0; y < m_qrSize; ++y)
                for (int x = 0; x < m_qrSize; ++x)
                    if (m_qr[size_t(y * m_qrSize + x)])
                        dl->AddRectFilled({q0.x + o + x * cell, q0.y + o + y * cell},
                                          {q0.x + o + (x + 1) * cell, q0.y + o + (y + 1) * cell}, IM_COL32(0, 0, 0, 255));
            ImGui::SetCursorScreenPos({c0.x, c0.y + side + 12});
            ImGui::Dummy({inner, 0});
            note(T("Scan the code with the phone's camera. The phone has to be on the same network as this computer."), 0.6f);
            ImGui::Dummy({0, 4});
            note(T("With Tolga Player on an iPhone or iPad, tap \"Open in the Tolga Player app\" on that page: the app "
                   "finds this computer from then on, and plays its videos on the phone too."), 0.6f);
            ImGui::Dummy({0, 4});
            note(m_remoteUrl, 0.4f);
            ImGui::Dummy({0, 6});
            if (m_remotePhone) {
                const ImVec2 d = ImGui::GetCursorScreenPos();
                dl->AddCircleFilled({d.x + 6, d.y + fs * 0.5f + 1}, 4.5f, TC(34, 196, 186, 255));
                ImGui::SetCursorScreenPos({d.x + 18, d.y});
                note(T("A phone is connected."), 0.85f);
                ImGui::Dummy({0, 6});
            }
            if (pillButton(T("New Link"), ImGui::GetCursorScreenPos(), 30.0f)) {
                m_remoteToken = newRemoteToken();
                saveRemote();
                out.remoteChanged = true;
            }
            ImGui::Dummy({0, 36});
            note(T("A new link stops the old one: phones that had it scan the code again."), 0.45f);
        }
        ImGui::Dummy({0, 12});
    }

    // ---- default player: where double-clicking a video goes
    if (m_defaultAvailable &&
        fold("default", T("Default Player"), m_offerDefault ? std::string(T("Another app")) : std::string("Tolga Player"))) {
        const std::string text = !m_defaultNote.empty() ? m_defaultNote
                               : m_offerDefault ? std::string(T("Double-clicking a video opens it in another app."))
                                                : std::string(T("Double-clicking a video opens Tolga Player."));
        const float wrap = inner - 36.0f;
        ImFont* font = ImGui::GetFont();
        const ImVec2 ts = font->CalcTextSizeA(ImGui::GetFontSize(), FLT_MAX, wrap, text.c_str());
        const float btnH = 32.0f;
        const float h = 16 + ts.y + (m_offerDefault ? 14 + btnH : 0) + 16;
        const ImVec2 p = card(inner, h);
        dl->AddText(font, ImGui::GetFontSize(), {p.x + 18, p.y + 16}, TC(255, 255, 255, 200), text.c_str(),
                    nullptr, wrap);
        if (m_offerDefault) {
            ImGui::SetCursorScreenPos({p.x + 18, p.y + 16 + ts.y + 14});
            ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, 7.0f);
            ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, {14, 7});
            ImGui::PushStyleColor(ImGuiCol_Button, TV(0.07f, 0.62f, 0.60f, 1.0f));
            ImGui::PushStyleColor(ImGuiCol_ButtonHovered, TV(0.11f, 0.70f, 0.67f, 1.0f));
            ImGui::PushStyleColor(ImGuiCol_ButtonActive, TV(0.05f, 0.52f, 0.51f, 1.0f));
            ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1, 1, 1, 1));  // white on turquoise in both themes
            if (ImGui::Button(T("Make Default"), {0, btnH})) out.makeDefaultPlayer = true;
            ImGui::PopStyleColor(4);
            ImGui::PopStyleVar(2);
        }
        ImGui::SetCursorScreenPos({p.x, p.y + h});
        ImGui::Dummy({inner, 0});
        ImGui::Dummy({0, 12});
    }

    // ---- updates (not in the Store's copy: the Store updates it)
    if (!m_updateStore &&
        fold("updates", T("Updates"),
             m_update.state == UpdateStatus::State::Available || m_update.state == UpdateStatus::State::Ready
                 ? TF("{} is available", {m_update.version})
                 : std::string(TOLGA_VERSION))) {
        using S = UpdateStatus::State;
        std::string text, button;
        switch (m_update.state) {
        case S::Checking:    text = T("Checking..."); break;
        case S::Available:
            text = TF("Tolga Player {} is available.", {m_update.version});
            button = m_update.canInstall ? T("Update") : T("Open Download Page");
            break;
        case S::Downloading:
            text = TF("Downloading Tolga Player {}... {}%", {m_update.version, std::to_string(int(m_update.progress * 100))});
            break;
        case S::Ready:
            text = T("Downloaded. It is put in place when Tolga Player quits.");
            button = T("Restart Now");
            break;
        case S::Failed:
            text = m_update.error == "signature"
                       ? T("The download didn't match the release's signature, so it wasn't installed. Get the new version from the website.")
                       : T("Couldn't reach the update server. Check the internet connection.");
            button = T("Try Again");
            break;
        default:
            text = TF("Tolga Player {} is up to date.", {TOLGA_VERSION});
            button = T("Check Now");
            break;
        }
        const float wrap = inner - 36.0f;
        ImFont* font = ImGui::GetFont();
        const ImVec2 ts = font->CalcTextSizeA(ImGui::GetFontSize(), FLT_MAX, wrap, text.c_str());
        const float btnH = 32.0f, rowH = 30.0f;
        const float h = 16 + ts.y + (button.empty() ? 0 : 14 + btnH) + 16 + rowH + 10;
        const ImVec2 p = card(inner, h);
        dl->AddText(font, ImGui::GetFontSize(), {p.x + 18, p.y + 16}, TC(255, 255, 255, 200), text.c_str(), nullptr, wrap);
        float y = p.y + 16 + ts.y;
        if (!button.empty()) {
            ImGui::SetCursorScreenPos({p.x + 18, y + 14});
            ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, 7.0f);
            ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, {14, 7});
            ImGui::PushStyleColor(ImGuiCol_Button, TV(0.07f, 0.62f, 0.60f, 1.0f));
            ImGui::PushStyleColor(ImGuiCol_ButtonHovered, TV(0.11f, 0.70f, 0.67f, 1.0f));
            ImGui::PushStyleColor(ImGuiCol_ButtonActive, TV(0.05f, 0.52f, 0.51f, 1.0f));
            ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1, 1, 1, 1));
            if (ImGui::Button(button.c_str(), {0, btnH})) {
                if (m_update.state == S::Available) out.updateNow = true;
                else if (m_update.state == S::Ready) out.updateRestart = true;
                else out.updateCheck = true;
            }
            ImGui::PopStyleColor(4);
            ImGui::PopStyleVar(2);
            y += 14 + btnH;
        }
        // "Check automatically" with a switch on the right
        y += 16;
        dl->AddText(font, ImGui::GetFontSize(), {p.x + 18, y + (rowH - ImGui::GetFontSize()) * 0.5f}, TC(255, 255, 255, 200),
                    T("Check for updates automatically"));
        if (toggleSwitch("##autoupdate", {p.x + inner - 18 - 44, y + (rowH - 24) * 0.5f}, m_updateAuto))
            out.updateAutomatic = true;
        ImGui::SetCursorScreenPos({p.x, p.y + h});
        ImGui::Dummy({inner, 0});
        ImGui::Dummy({0, 24});
    }
}
