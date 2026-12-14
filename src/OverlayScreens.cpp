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

namespace {

// A codec's name as people know it ("hevc" -> "HEVC", "eac3" -> "Dolby Digital Plus")
std::string codecName(const std::string& c) {
    static const std::map<std::string, std::string> names = {
        {"h264", "H.264"}, {"hevc", "HEVC"}, {"av1", "AV1"}, {"vp9", "VP9"}, {"vp8", "VP8"},
        {"mpeg2video", "MPEG-2"}, {"mpeg4", "MPEG-4"}, {"vc1", "VC-1"}, {"aac", "AAC"},
        {"ac3", "Dolby Digital"}, {"eac3", "Dolby Digital Plus"}, {"dts", "DTS"}, {"truehd", "Dolby TrueHD"},
        {"flac", "FLAC"}, {"alac", "ALAC"}, {"mp3", "MP3"}, {"opus", "Opus"}, {"vorbis", "Vorbis"},
        {"m4a", "AAC"}, {"wav", "WAV"}};
    if (const auto it = names.find(c); it != names.end()) return it->second;
    if (c.rfind("pcm", 0) == 0) return "PCM";
    std::string up = c;
    for (char& ch : up) ch = char(std::toupper(static_cast<unsigned char>(ch)));
    return up;
}

std::string channelsName(int ch) {
    switch (ch) {
    case 1: return T("mono");
    case 2: return T("stereo");
    case 6: return "5.1";
    case 8: return "7.1";
    default: return ch > 0 ? std::to_string(ch) + " ch" : "";
    }
}

std::string soundName(const std::string& codec, int ch) {
    const std::string c = channelsName(ch);
    return c.empty() ? codecName(codec) : codecName(codec) + " " + c;
}

}  // namespace

// How the video goes to the TV (CastRoute), under the title: a label with the way it goes and
// a line each for the picture and the sound ("why stereo?", "why 1080p?" answered there).
// Returns the height it took (0: nothing known yet).
float Overlay::drawCastRoute(const CastRoute& r, float cx, float y) {
    using M = CastRoute::Mode;
    if (r.mode == M::Unknown) return 0.0f;
    ImDrawList* bg = ImGui::GetBackgroundDrawList();
    ImFont* font = ImGui::GetFont();
    const char* label = r.mode == M::Direct ? T("Direct play")
                      : r.mode == M::Remux  ? T("Repackaged, nothing converted")
                                            : T("Converted for the TV");
    // the label: green when nothing is converted, amber when something is
    const bool converted = r.mode == M::Convert;
    const ImU32 fill = converted ? TC(255, 176, 64, 40) : TC(46, 204, 150, 38);
    const ImU32 edge = converted ? TC(255, 190, 90, 140) : TC(70, 215, 165, 130);
    const ImU32 ink = converted ? TC(255, 222, 160, 240) : TC(170, 240, 210, 240);
    const float ls = 14.0f, padX = 10.0f, padY = 4.0f;
    const ImVec2 lsz = font->CalcTextSizeA(ls, FLT_MAX, 0, label);
    const ImVec2 p0{cx - lsz.x * 0.5f - padX, y};
    const ImVec2 p1{cx + lsz.x * 0.5f + padX, y + lsz.y + padY * 2};
    bg->AddRectFilled(p0, p1, fill, (p1.y - p0.y) * 0.5f);
    bg->AddRect(p0, p1, edge, (p1.y - p0.y) * 0.5f, 0, 1.0f);
    bg->AddText(font, ls, {p0.x + padX, p0.y + padY}, ink, label);
    float yy = p1.y + 8.0f;

    std::vector<std::string> lines;
    if (r.stillPicture) {
        // (a sound file: the picture is its cover, nothing to say about it)
    } else if (!r.videoCodec.empty()) {
        const std::string from = codecName(r.videoCodec) + (r.hdrToSdr ? " HDR" : "");
        if (!r.videoConverted)
            lines.push_back(TF("Picture: {}", {TF("{}, as it is", {from})}));
        else
            lines.push_back(TF("Picture: {}", {TF("{} → {}, up to {}p", {from, r.hdrToSdr ? "H.264 SDR" : "H.264",
                                                                        std::to_string(r.videoHeight)})}));
    }
    if (!r.audioCodec.empty()) {
        const std::string from = soundName(r.audioCodec, r.audioChannels);
        if (r.audioOutCodec.empty())
            lines.push_back(TF("Sound: {}", {TF("{}, as it is", {from})}));
        else
            lines.push_back(TF("Sound: {}", {from + " → " + soundName(r.audioOutCodec, r.audioOutChannels)}));
    }
    const float ts = 14.0f;
    for (const std::string& l : lines) {
        const float w = font->CalcTextSizeA(ts, FLT_MAX, 0, l.c_str()).x;
        bg->AddText(font, ts, {cx - w * 0.5f, yy}, TC(255, 255, 255, 150), l.c_str());
        yy += ts + 6.0f;
    }
    return yy - y;
}

void Overlay::drawCastScreen(const PlayerState& st, const CastStatus& cast) {
    const ImVec2 size = ImGui::GetIO().DisplaySize;
    ImDrawList* bg = ImGui::GetBackgroundDrawList();
    bg->AddRectFilledMultiColor({0, 0}, size,
        TC(24, 26, 34, 255), TC(24, 26, 34, 255),
        TC(10, 10, 13, 255), TC(10, 10, 13, 255));

    using P = CastStatus::Phase;
    const ImVec2 c{size.x * 0.5f, size.y * 0.5f - 46.0f};
    // While the movie goes to the TV the icon breathes: it grows a little and lifts (its shadow
    // drops and spreads), a turquoise glow swells behind it, and a pulse runs out through the
    // waves from the corner. main.cpp redraws this screen about 30 times a second meanwhile.
    const bool sending = cast.phase != P::Paused && cast.phase != P::Ended && cast.phase != P::NeedPin;
    const float pi2 = 6.2831853f;
    const float tm = float(ImGui::GetTime());
    const float breath = sending ? 0.5f - 0.5f * std::cos(pi2 * tm / 2.4f) : 0.0f;  // 0..1..0
    const float iconSize = 76.0f * (1.0f + 0.045f * breath);
    const ImVec2 ic{c.x, c.y - 4.0f * breath};
    // glow: stacked translucent discs make a soft radial gradient (no blur in ImGui)
    const ImVec4 teal = TV(0.18f, 0.80f, 0.76f, 1.0f);
    constexpr int kGlow = 36;
    for (int i = 0; i < kGlow; ++i) {
        const float f = float(i) / float(kGlow - 1);  // 0 outside .. 1 inside
        const float r = iconSize * (1.08f - 0.70f * std::sqrt(f)) * (0.94f + 0.10f * breath);
        // faint at the rim, so the glow fades out instead of ending in a step
        const float a = (0.004f + 0.010f * breath + 0.010f * f) * (sending ? 1.0f : 0.6f);
        bg->AddCircleFilled(ic, r, ImGui::GetColorU32({teal.x, teal.y, teal.z, a}), 64);
    }
    // shadow under the icon: softer, wider and lower while it is lifted
    for (int i = 0; i < 8; ++i) {
        const float f = float(i) / 7.0f;
        const ImVec2 rad{iconSize * (0.62f - 0.30f * f) * (1.0f + 0.12f * breath), iconSize * (0.10f - 0.05f * f)};
        bg->AddEllipseFilled({c.x, c.y + iconSize * 0.52f + 3.0f * breath}, rad, TC(0, 0, 0, int(14.0f - 6.0f * breath)), 0.0f, 32);
    }
    float waves[3] = {1.0f, 1.0f, 1.0f};
    if (sending) {
        const float p = std::fmod(tm / 1.6f, 1.0f);
        for (int i = 0; i < 3; ++i) {
            const float d = p - float(i) * 0.16f;
            waves[i] = 0.30f + 0.70f * (0.5f + 0.5f * std::cos(pi2 * d));
        }
    }
    iconCast(bg, ic, iconSize, TC(255, 255, 255, 215), true, waves);

    const int dots = int(ImGui::GetTime() * 3.0) % 4;
    std::string line;
    switch (cast.phase) {
    case P::Preparing: {
        char pct[16];
        std::snprintf(pct, sizeof pct, " %d%%", int(cast.progress * 100.0));
        line = TF("Preparing for {}...", {cast.deviceName}) + pct;
        break;
    }
    case P::Connecting: line = TF("Connecting to {}", {cast.deviceName}) + std::string(dots, '.'); break;
    case P::NeedPin:
    case P::Pairing:    line = TF("Pairing with {}", {cast.deviceName}); break;
    case P::Loading:    line = TF("Loading on {}", {cast.deviceName}) + std::string(dots, '.'); break;
    case P::Paused:     line = TF("Paused on {}", {cast.deviceName}); break;
    case P::Ended:      line = TF("Finished on {}", {cast.deviceName}); break;
    default:            line = TF("Playing on {}", {cast.deviceName}); break;
    }
    ImFont* font = ImGui::GetFont();
    // keep the text centred while the dots animate
    const bool animated = cast.phase == P::Connecting || cast.phase == P::Loading;
    const std::string widest = animated ? line.substr(0, line.size() - dots) + "..." : line;
    const float ls = 22.0f;
    const float lw = font->CalcTextSizeA(ls, FLT_MAX, 0, widest.c_str()).x;
    bg->AddText(font, ls, {c.x - lw * 0.5f, c.y + 52}, TC(255, 255, 255, 235), line.c_str());

    if (!st.title.empty()) {
        const float ts = 15.0f;
        ImVec2 tw = font->CalcTextSizeA(ts, FLT_MAX, 0, st.title.c_str());
        bg->AddText(font, ts, {c.x - tw.x * 0.5f, c.y + 84}, TC(255, 255, 255, 120), st.title.c_str());
    }
    float below = c.y + 116;  // (what comes under the title)
    if (const float h = drawCastRoute(cast.route, c.x, below); h > 0.0f) below += h + 10.0f;
    if (!cast.notice.empty()) {
        // e.g. the TV can't show HDR, so the video is converted: a framed note that stays
        // under the title for the whole cast
        const char* text = T(cast.notice.c_str());
        const float ns = 18.0f, padX = 18.0f, padY = 12.0f;
        const float wrap = std::min(560.0f, size.x - 80.0f);
        const ImVec2 tsz = font->CalcTextSizeA(ns, FLT_MAX, wrap, text);
        const ImVec2 b0{c.x - tsz.x * 0.5f - padX, below};
        const ImVec2 b1{c.x + tsz.x * 0.5f + padX, b0.y + tsz.y + padY * 2};
        bg->AddRectFilled(b0, b1, TC(255, 176, 64, 46), 10.0f);
        bg->AddRect(b0, b1, TC(255, 190, 90, 150), 10.0f, 0, 1.5f);
        bg->AddText(font, ns, {b0.x + padX, b0.y + padY}, TC(255, 222, 160, 245), text, nullptr, wrap);
    }
}

void Overlay::drawPinDialog(const CastStatus& cast, OverlayActions& out) {
    const ImVec2 size = ImGui::GetIO().DisplaySize;
    const bool checking = cast.phase == CastStatus::Phase::Pairing;
    if (!m_pinOpen || (!checking && m_pinChecking)) std::memset(m_pinBuf, 0, sizeof m_pinBuf);
    const bool firstFrame = !m_pinOpen || (!checking && m_pinChecking);
    m_pinOpen = true;
    m_pinChecking = checking;

    // dim everything behind the dialog (and block clicks on the panel)
    ImGui::SetNextWindowPos({0, 0});
    ImGui::SetNextWindowSize(size);
    ImGui::PushStyleColor(ImGuiCol_WindowBg, TV(0, 0, 0, 0.45f));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 0.0f);
    ImGui::Begin("##pin_dim", nullptr, ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove |
                 ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoFocusOnAppearing);
    ImGui::End();
    ImGui::PopStyleVar();
    ImGui::PopStyleColor();

    const ImVec2 dlg{340, 200};
    ImGui::SetNextWindowPos({(size.x - dlg.x) * 0.5f, (size.y - dlg.y) * 0.5f});
    ImGui::SetNextWindowSize(dlg);
    ImGui::SetNextWindowFocus();
    ImGui::PushStyleColor(ImGuiCol_WindowBg, TV(0.10f, 0.10f, 0.12f, 0.97f));
    ImGui::PushStyleColor(ImGuiCol_Border, TV(1, 1, 1, 0.10f));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 1.0f);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, {22, 20});
    ImGui::Begin("##pin", nullptr, ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove |
                 ImGuiWindowFlags_NoSavedSettings);
    m_hoveringPanel = true;

    ImDrawList* dl = ImGui::GetWindowDrawList();
    const std::string title = TF("Pair with {}", {cast.deviceName});
    dl->AddText(ImGui::GetFont(), 19.0f, ImGui::GetCursorScreenPos(), TC(255, 255, 255, 245), title.c_str());
    ImGui::Dummy({0, 28});
    if (cast.pinRejected)
        ImGui::TextColored({1.0f, 0.55f, 0.5f, 1.0f}, "%s", T("That code didn't work. Enter the new one."));
    else
        ImGui::TextDisabled("%s", T("Enter the code shown on your TV."));
    ImGui::Dummy({0, 6});

    // big centred digits field
    const float fieldW = 150.0f;
    ImGui::SetCursorPosX((dlg.x - fieldW) * 0.5f);
    ImGui::PushItemWidth(fieldW);
    ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, {12, 8});
    ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, 8.0f);
    ImGui::PushStyleColor(ImGuiCol_FrameBg, TV(1, 1, 1, 0.07f));
    if (firstFrame) ImGui::SetKeyboardFocusHere();
    ImGui::BeginDisabled(checking);
    const bool enter = ImGui::InputText("##pinfield", m_pinBuf, 5,
        ImGuiInputTextFlags_CharsDecimal | ImGuiInputTextFlags_EnterReturnsTrue);
    ImGui::EndDisabled();
    ImGui::PopStyleColor();
    ImGui::PopStyleVar(2);
    ImGui::PopItemWidth();

    ImGui::Dummy({0, 10});
    const ImVec2 bsz{100, 30};
    ImGui::SetCursorPosX(dlg.x - 22 - bsz.x * 2 - 10);
    ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, 15.0f);
    ImGui::PushStyleColor(ImGuiCol_Button, TV(1, 1, 1, 0.08f));
    ImGui::PushStyleColor(ImGuiCol_ButtonHovered, TV(1, 1, 1, 0.14f));
    ImGui::PushStyleColor(ImGuiCol_ButtonActive, TV(1, 1, 1, 0.20f));
    if (ImGui::Button(T("Cancel"), bsz) || ImGui::IsKeyPressed(ImGuiKey_Escape)) out.cancelPin = true;
    ImGui::PopStyleColor(3);
    ImGui::SameLine(0, 10);
    const bool ready = std::strlen(m_pinBuf) == 4 && !checking;
    ImGui::PushStyleColor(ImGuiCol_Button, TV(0.07f, 0.62f, 0.60f, 1.0f));
    ImGui::PushStyleColor(ImGuiCol_ButtonHovered, TV(0.11f, 0.70f, 0.67f, 1.0f));
    ImGui::PushStyleColor(ImGuiCol_ButtonActive, TV(0.05f, 0.52f, 0.51f, 1.0f));
    ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1, 1, 1, 1));  // white on turquoise in both themes
    ImGui::BeginDisabled(!ready);
    if ((ImGui::Button(checking ? T("Checking...") : T("Pair"), bsz) || enter) && ready) {
        out.submitPin = true;
        out.pin = m_pinBuf;
    }
    ImGui::EndDisabled();
    ImGui::PopStyleColor(4);
    ImGui::PopStyleVar();

    ImGui::End();
    ImGui::PopStyleVar(2);
    ImGui::PopStyleColor(2);
}

void Overlay::drawAbout(const AirPlayView& airplay, OverlayActions& out) {
    const ImVec2 size = ImGui::GetIO().DisplaySize;
    // dim the video; a click outside closes
    ImGui::SetNextWindowPos({0, 0});
    ImGui::SetNextWindowSize(size);
    ImGui::PushStyleColor(ImGuiCol_WindowBg, TV(0, 0, 0, 0.45f));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 0.0f);
    ImGui::Begin("##about_dim", nullptr, ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove |
                 ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoFocusOnAppearing);
    if (ImGui::IsWindowHovered() && ImGui::IsMouseClicked(ImGuiMouseButton_Left)) m_aboutOpen = false;
    ImGui::End();
    ImGui::PopStyleVar();
    ImGui::PopStyleColor();
    if (ImGui::IsKeyPressed(ImGuiKey_Escape)) m_aboutOpen = false;
    if (!m_aboutOpen) return;

    const ImVec2 dlg{std::min(720.0f, size.x - 40.0f), std::min(430.0f, size.y - 24.0f)};
    const bool small = dlg.y < 400.0f;  // short window: smaller icon, tighter column
    ImGui::SetNextWindowPos({(size.x - dlg.x) * 0.5f, (size.y - dlg.y) * 0.5f});
    ImGui::SetNextWindowSize(dlg);
    ImGui::SetNextWindowFocus();
    ImGui::PushStyleColor(ImGuiCol_WindowBg, TV(0.10f, 0.10f, 0.12f, 0.97f));
    ImGui::PushStyleColor(ImGuiCol_Border, TV(1, 1, 1, 0.10f));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 1.0f);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, {0, 0});
    ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 12.0f);
    ImGui::Begin("##about", nullptr, ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove |
                 ImGuiWindowFlags_NoSavedSettings);
    m_hoveringPanel = true;
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const ImVec2 wp = ImGui::GetWindowPos();
    const float leftW = std::min(250.0f, dlg.x * 0.38f);
    ImFont* font = ImGui::GetFont();
    auto centered = [&](const std::string& text, float y, float px, ImU32 color) {
        const ImVec2 ts = font->CalcTextSizeA(px, FLT_MAX, 0, text.c_str());
        dl->AddText(font, px, {wp.x + (leftW - ts.x) * 0.5f, wp.y + y}, color, text.c_str());
    };

    // ---- left: icon, name, versions, the buttons
    const float iconS = small ? 60.0f : 96.0f;
    const float y0 = small ? 18.0f : 30.0f;
    drawAppIcon(dl, {wp.x + (leftW - iconS) * 0.5f, wp.y + y0}, iconS);
    float ty = y0 + iconS + (small ? 8.0f : 14.0f);
    centered("Tolga Player", ty, small ? 21.0f : 26.0f, TC(255, 255, 255, 245));
    ty += small ? 28.0f : 36.0f;
    centered(m_about.version.empty() ? std::string() : TF("Version {}", {m_about.version}), ty, 15.0f, TC(255, 255, 255, 190));
    ty += 22.0f;
    std::string libs = m_about.mpvVersion;
    if (!m_about.ffmpegVersion.empty()) libs += (libs.empty() ? "" : "   ") + std::string("FFmpeg ") + m_about.ffmpegVersion;
    centered(libs, ty, 12.5f, TC(255, 255, 255, 120));
    ty += 22.0f;
    centered("\xC2\xA9 2026 Tolga \xC3\x87.", ty, 12.5f, TC(255, 255, 255, 120));  // © 2026 Tolga Ç.
    ty += 22.0f;
    if (const LicenseInfo* lic = airplay.license) {
        std::string line;
        using S = LicenseInfo::State;
        if (lic->state == S::Licensed) line = TF("Licensed to {}", {lic->email});
        else if (lic->state == S::Trial) line = lic->trialDaysLeft == 1 ? std::string(T("AirPlay trial: 1 day left"))
                                                                     : TF("AirPlay trial: {} days left", {std::to_string(lic->trialDaysLeft)});
        else if (lic->state == S::Expired) line = T("AirPlay trial ended");
        if (!line.empty()) centered(line, ty, 12.5f, TC(47, 211, 198, 230));
    }
    ty += 30.0f;

    const ImVec2 bsz{leftW - 70.0f, small ? 26.0f : 30.0f};
    const char* labels[] = {T("License"), T("Credits"), T("Website")};
    const float by = std::max(ty, dlg.y - 3 * (bsz.y + 8) - 18);
    for (int i = 0; i < 3; ++i) {
        ImGui::SetCursorPos({35.0f, by + i * (bsz.y + 8)});
        const bool active = i == m_aboutTab;
        ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, 7.0f);
        ImGui::PushStyleColor(ImGuiCol_Button, active ? TV(0.07f, 0.62f, 0.60f, 1.0f) : TV(1, 1, 1, 0.0f));
        ImGui::PushStyleColor(ImGuiCol_ButtonHovered, active ? TV(0.11f, 0.70f, 0.67f, 1.0f) : TV(1, 1, 1, 0.08f));
        ImGui::PushStyleColor(ImGuiCol_ButtonActive, TV(0.05f, 0.52f, 0.51f, 1.0f));
        ImGui::PushStyleColor(ImGuiCol_Text, active ? ImVec4(1, 1, 1, 1) : ImGui::GetStyleColorVec4(ImGuiCol_Text));  // white on turquoise in both themes
        if (ImGui::Button(labels[i], bsz)) {
            if (i == 2) out.openWebsite = true;
            else m_aboutTab = i;
        }
        ImGui::PopStyleColor(4);
        ImGui::PopStyleVar();
    }

    // ---- right: the text, scrolling
    dl->AddLine({wp.x + leftW, wp.y + 16}, {wp.x + leftW, wp.y + dlg.y - 16}, TC(255, 255, 255, 20));
    ImGui::SetCursorPos({leftW + 20.0f, 20.0f});
    ImGui::PushStyleVar(ImGuiStyleVar_ScrollbarSize, 8.0f);
    ImGui::PushStyleColor(ImGuiCol_ScrollbarBg, TV(0, 0, 0, 0));
    ImGui::BeginChild(m_aboutTab == 0 ? "##about_license" : "##about_credits", {dlg.x - leftW - 36.0f, dlg.y - 40.0f});
    const std::string& text = m_aboutTab == 0 ? m_licenseReflowed : m_creditsReflowed;
    ImGui::PushStyleColor(ImGuiCol_Text, TV(1, 1, 1, 0.78f));
    ImGui::PushTextWrapPos(0.0f);
    if (text.empty()) ImGui::TextUnformatted(m_aboutTab == 0 ? T("Tolga Player is licensed under the Apache License 2.0.")
                                                             : T("The licenses of the libraries Tolga Player uses are in the app bundle."));
    else ImGui::TextUnformatted(text.c_str(), text.c_str() + text.size());
    ImGui::PopTextWrapPos();
    ImGui::PopStyleColor();
    ImGui::EndChild();
    ImGui::PopStyleColor();
    ImGui::PopStyleVar();

    ImGui::End();
    ImGui::PopStyleVar(3);
    ImGui::PopStyleColor(2);
}

void Overlay::drawLicenseDialog(const AirPlayView& airplay, OverlayActions& out) {
    const LicenseInfo* lic = airplay.license;
    if (!lic) { m_licenseOpen = false; return; }
    using S = LicenseInfo::State;
    const bool licensed = lic->state == S::Licensed || lic->state == S::Community;
    const bool first = m_licenseFirstFrame;
    m_licenseFirstFrame = false;
    if (first) std::memset(m_licenseBuf, 0, sizeof m_licenseBuf);

    const ImVec2 size = ImGui::GetIO().DisplaySize;
    ImGui::SetNextWindowPos({0, 0});
    ImGui::SetNextWindowSize(size);
    ImGui::PushStyleColor(ImGuiCol_WindowBg, TV(0, 0, 0, 0.45f));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 0.0f);
    ImGui::Begin("##license_dim", nullptr, ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove |
                 ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoFocusOnAppearing);
    if (ImGui::IsWindowHovered() && ImGui::IsMouseClicked(ImGuiMouseButton_Left)) out.closeLicense = true;
    ImGui::End();
    ImGui::PopStyleVar();
    ImGui::PopStyleColor();

    const ImVec2 dlg{std::min(460.0f, size.x - 40.0f), licensed ? 170.0f : 262.0f};
    ImGui::SetNextWindowPos({(size.x - dlg.x) * 0.5f, (size.y - dlg.y) * 0.5f});
    ImGui::SetNextWindowSize(dlg);
    ImGui::SetNextWindowFocus();
    ImGui::PushStyleColor(ImGuiCol_WindowBg, TV(0.10f, 0.10f, 0.12f, 0.97f));
    ImGui::PushStyleColor(ImGuiCol_Border, TV(1, 1, 1, 0.10f));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 1.0f);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, {22, 20});
    ImGui::Begin("##license", nullptr, ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove |
                 ImGuiWindowFlags_NoSavedSettings);
    m_hoveringPanel = true;

    ImDrawList* dl = ImGui::GetWindowDrawList();
    dl->AddText(ImGui::GetFont(), 19.0f, ImGui::GetCursorScreenPos(), TC(255, 255, 255, 245), T("Tolga Player License"));
    ImGui::Dummy({0, 28});
    const float wrap = dlg.x - 44.0f;
    ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + wrap);
    if (licensed) {
        if (lic->state == S::Licensed) ImGui::TextUnformatted(TF("Licensed to {}. Thank you for supporting Tolga!", {lic->email}).c_str());
        else ImGui::TextUnformatted(T("This is a community build of Tolga. Everything is unlocked."));
    } else if (lic->state == S::Trial) {
        const std::string text = lic->trialDaysLeft == 1
            ? std::string(T("AirPlay is free to try for 1 more day. A license unlocks it for good; "
                            "playing on this computer is always free."))
            : TF("AirPlay is free to try for {} more days. A license unlocks it for good; "
                 "playing on this computer is always free.", {std::to_string(lic->trialDaysLeft)});
        ImGui::TextUnformatted(text.c_str());
    } else {
        ImGui::TextUnformatted(T("The AirPlay trial has ended. Playing on this computer stays free; "
                                 "a license unlocks AirPlay again."));
    }
    ImGui::PopTextWrapPos();

    bool enter = false;
    if (!licensed) {
        ImGui::Dummy({0, 8});
        ImGui::PushItemWidth(wrap);
        ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, {10, 7});
        ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, 8.0f);
        ImGui::PushStyleColor(ImGuiCol_FrameBg, TV(1, 1, 1, 0.07f));
        if (first) ImGui::SetKeyboardFocusHere();
        enter = ImGui::InputTextWithHint("##licensekey", T("Paste your license key (TOLGA1-...)"), m_licenseBuf,
                                         sizeof m_licenseBuf, ImGuiInputTextFlags_EnterReturnsTrue);
        ImGui::PopStyleColor();
        ImGui::PopStyleVar(2);
        ImGui::PopItemWidth();
        if (!airplay.licenseError.empty()) {
            ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + wrap);
            ImGui::TextColored({1.0f, 0.55f, 0.5f, 1.0f}, "%s", airplay.licenseError.c_str());
            ImGui::PopTextWrapPos();
        }
    }

    // buttons at the bottom right
    const ImVec2 bsz{110, 30};
    const int count = licensed ? 1 : (lic->buyUrl.empty() ? 2 : 3);
    ImGui::SetCursorPos({dlg.x - 22 - bsz.x * count - 10.0f * (count - 1), dlg.y - 20 - bsz.y});
    ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, 15.0f);
    ImGui::PushStyleColor(ImGuiCol_Button, TV(1, 1, 1, 0.08f));
    ImGui::PushStyleColor(ImGuiCol_ButtonHovered, TV(1, 1, 1, 0.14f));
    ImGui::PushStyleColor(ImGuiCol_ButtonActive, TV(1, 1, 1, 0.20f));
    if (!licensed && !lic->buyUrl.empty()) {
        if (ImGui::Button(T("Buy License"), bsz)) out.openBuyPage = true;
        ImGui::SameLine(0, 10);
    }
    if (ImGui::Button(licensed ? T("Close") : T("Not Now"), bsz) || ImGui::IsKeyPressed(ImGuiKey_Escape))
        out.closeLicense = true;
    ImGui::PopStyleColor(3);
    if (!licensed) {
        ImGui::SameLine(0, 10);
        const bool ready = m_licenseBuf[0] != 0;
        ImGui::PushStyleColor(ImGuiCol_Button, TV(0.07f, 0.62f, 0.60f, 1.0f));
        ImGui::PushStyleColor(ImGuiCol_ButtonHovered, TV(0.11f, 0.70f, 0.67f, 1.0f));
        ImGui::PushStyleColor(ImGuiCol_ButtonActive, TV(0.05f, 0.52f, 0.51f, 1.0f));
        ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1, 1, 1, 1));  // white on turquoise in both themes
        ImGui::BeginDisabled(!ready);
        if ((ImGui::Button(T("Activate"), bsz) || enter) && ready) {
            out.activateLicense = true;
            out.licenseKey = m_licenseBuf;
        }
        ImGui::EndDisabled();
        ImGui::PopStyleColor(4);
    }
    ImGui::PopStyleVar();

    ImGui::End();
    ImGui::PopStyleVar(2);
    ImGui::PopStyleColor(2);
}

void Overlay::drawToast() {
    const uint64_t now = SDL_GetTicks();
    if (m_toast.empty() || now >= m_toastUntil) return;
    const float left = float(m_toastUntil - now) / 1000.0f;
    const float a = std::min(1.0f, left / 0.3f);  // fade out in the last 0.3 s
    ImVec2 size = ImGui::GetIO().DisplaySize;
    size.x -= m_panelVisibleW;  // centre over the video, not under the side panel
    ImDrawList* fg = ImGui::GetForegroundDrawList();
    ImFont* font = ImGui::GetFont();
    // below the title bar (macOS draws its buttons over the video there; Windows and Linux have
    // theirs), large enough to read from the couch, with a light edge and a shadow so it stands
    // out on a bright picture too
    const float fs = 17.0f;
    const float maxW = std::min(620.0f, size.x - 72.0f);
    ImVec2 ts = font->CalcTextSizeA(fs, FLT_MAX, maxW, m_toast.c_str());
    const ImVec2 p0{(size.x - ts.x) * 0.5f - 22, 52};
    const ImVec2 p1{p0.x + ts.x + 44, p0.y + ts.y + 28};
    // glass, as the controls (its own slot: it can show with the panels open); without it, the
    // plain dark box with a light edge and a shadow (not under the glass: it would show through)
    if (!glassAt(fg, p0, p1, 4, 14.0f, true, a)) {
        for (int i = 3; i >= 1; --i)
            fg->AddRectFilled({p0.x - i * 2.0f, p0.y - i * 1.0f}, {p1.x + i * 2.0f, p1.y + i * 3.0f}, col(0, 0, 0, 0.10f, a), 16.0f + i * 2);
        fg->AddRectFilled(p0, p1, col(0.11f, 0.12f, 0.14f, 0.97f, a), 14.0f);
        fg->AddRect(p0, p1, col(1, 1, 1, 0.22f, a), 14.0f, 0, 1.5f);
    }
    fg->AddText(font, fs, {p0.x + 22, p0.y + 14}, col(1, 1, 1, 1.0f, a), m_toast.c_str(), nullptr, maxW);
}

void Overlay::drawIdleScreen(OverlayActions& out) {
    const ImVec2 size = ImGui::GetIO().DisplaySize;
    ImDrawList* bg = ImGui::GetBackgroundDrawList();

    // soft vertical gradient instead of flat black
    // (see-through: the desktop shows a little through the background; the glass panes on it
    // still bend only what is drawn here)
    const int bgA = m_seeThrough ? 205 : 255;
    bg->AddRectFilledMultiColor({0, 0}, size,
        TC(28, 29, 36, bgA), TC(28, 29, 36, bgA),
        TC(12, 12, 15, bgA), TC(12, 12, 15, bgA));
    const bool glass = glassOn();
    ImFont* font = ImGui::GetFont();

    // recently opened files under the button, as many as fit
    constexpr float kRowH = 34.0f, kListGap = 36.0f, kHeaderH = 26.0f, kClearH = 40.0f;
    size_t rows = m_recent ? m_recent->size() : 0;
    constexpr float kContinueH = 66.0f;  // "Continue" row under the button, with its gap
    const float continueH = m_continueName.empty() ? 0.0f : kContinueH;
    // The block (title 70 above c, the buttons 58 below it, then the list) is centred when it
    // fits; when it doesn't, it moves up under the title bar and uses the room below too, before
    // rows are left out. (It was always centred, and kept 280 points free for that: a window
    // 540 high showed 2 recent files of 6, with empty room above and below.)
    using US = UpdateStatus::State;
    const bool updateLine = m_update.state == US::Available || m_update.state == US::Downloading ||
                            m_update.state == US::Ready;
    const bool defaultLine = !m_defaultNote.empty() || m_offerDefault;
    const float top = topInset() + 24.0f;                                     // under the title bar
    const float bottom = updateLine ? 96.0f : defaultLine ? 52.0f : 20.0f;  // the lines at the bottom
    constexpr float kAbove = 70.0f, kButtons = 58.0f;
    const float room = size.y - top - bottom - kAbove - kButtons - continueH;
    while (rows > 0 && kListGap + kHeaderH + rows * kRowH + kClearH > room) --rows;
    const float listH = continueH + (rows ? kListGap + kHeaderH + rows * kRowH + kClearH : 0.0f);
    float cy = size.y * 0.5f - listH * 0.5f;                  // centred
    cy = std::min(cy, size.y - bottom - kButtons - listH);    // clear of the lines at the bottom
    cy = std::max(cy, top + kAbove);                          // and of the title bar
    const ImVec2 c{size.x * 0.5f, cy};

    const char* title = "Tolga Player";
    const float titleSize = 40.0f;
    ImVec2 ts = font->CalcTextSizeA(titleSize, FLT_MAX, 0, title);
    bg->AddText(font, titleSize, {c.x - ts.x * 0.5f, c.y - 70}, TC(255, 255, 255, 235), title);

    const char* hint = T("Drop a video here, or");
    ImVec2 hs = font->CalcTextSizeA(15.0f, FLT_MAX, 0, hint);
    bg->AddText(font, 15.0f, {c.x - hs.x * 0.5f, c.y - 12}, TC(255, 255, 255, 120), hint);

    // "Open File…" pill button
    ImGui::SetNextWindowPos({0, 0});
    ImGui::SetNextWindowSize(size);
    ImGui::Begin("##idle", nullptr,
                 ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoBackground |
                 ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings |
                 ImGuiWindowFlags_NoBringToFrontOnFocus);
    // "Open File…" and "Open URL…", side by side
    const char* label = T("Open File...");
    const char* urlLabel = T("Open URL...");
    const char* netLabel = T("Network...");
    ImVec2 ls = ImGui::CalcTextSize(label);
    const ImVec2 us = ImGui::CalcTextSize(urlLabel);
    const ImVec2 ns = ImGui::CalcTextSize(netLabel);
    ImVec2 bsize{ls.x + 40, 36};
    const ImVec2 usize{us.x + 40, 36};
    const ImVec2 nsize{ns.x + 40, 36};
    const float pair = bsize.x + 10 + usize.x + 10 + nsize.x;
    ImVec2 bpos{c.x - pair * 0.5f, c.y + 22};
    ImDrawList* dl = ImGui::GetWindowDrawList();
    auto pill = [&](const char* id, const char* text, ImVec2 pos, ImVec2 sz, ImVec2 tsz) {
        ImGui::SetCursorScreenPos(pos);
        const bool clicked = ImGui::InvisibleButton(id, sz);
        const bool hov = ImGui::IsItemHovered();
        if (glass && glassAt(dl, pos, {pos.x + sz.x, pos.y + sz.y}, 5, sz.y * 0.5f, false, 1.0f)) {
            if (hov) dl->AddRectFilled(pos, {pos.x + sz.x, pos.y + sz.y}, TC(255, 255, 255, 22), sz.y * 0.5f);
        } else {
            dl->AddRectFilled(pos, {pos.x + sz.x, pos.y + sz.y}, hov ? TC(255, 255, 255, 46) : TC(255, 255, 255, 26), sz.y * 0.5f);
        }
        dl->AddText({pos.x + 20, pos.y + (sz.y - tsz.y) * 0.5f}, TC(255, 255, 255, 235), text);
        if (hov) ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
        return clicked;
    };
    if (pill("##open", label, bpos, bsize, ls)) out.openFile = true;
    if (pill("##openurl", urlLabel, {bpos.x + bsize.x + 10, bpos.y}, usize, us)) out.openUrlDialog = true;
    if (pill("##network", netLabel, {bpos.x + bsize.x + 10 + usize.x + 10, bpos.y}, nsize, ns)) out.openNetwork = true;

    // the last playlist: "Continue: <the video it was at>   3 / 10"
    float listTop = bpos.y + bsize.y;
    if (!m_continueName.empty()) {
        const float w = std::min(460.0f, size.x - 60.0f);
        const float x0 = c.x - w * 0.5f, y = bpos.y + bsize.y + 22.0f, h = 44.0f;
        const ImVec2 r0{x0, y}, r1{x0 + w, y + h};
        ImGui::SetCursorScreenPos(r0);
        if (ImGui::InvisibleButton("##continue", {w, h})) out.continuePlaylist = true;
        const bool ch = ImGui::IsItemHovered();
        if (ch) ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
        if (glass && glassAt(dl, r0, r1, 6, 12.0f, false, 1.0f))
            dl->AddRectFilled(r0, r1, TC(92, 225, 214, ch ? 40 : 24), 12.0f);  // (its color, over the glass)
        else
            dl->AddRectFilled(r0, r1, TC(92, 225, 214, ch ? 54 : 34), 12.0f);
        // play triangle
        const float px = x0 + 20, py = y + h * 0.5f;
        dl->AddTriangleFilled({px - 5, py - 7}, {px - 5, py + 7}, {px + 7, py}, TC(92, 225, 214, 255));
        const float cw = m_continueCount.empty() ? 0.0f : font->CalcTextSizeA(14.0f, FLT_MAX, 0, m_continueCount.c_str()).x;
        const float textMax = w - 44 - (cw > 0 ? cw + 18 : 0);
        std::string text = TF("Continue: {}", {m_continueName});
        if (font->CalcTextSizeA(15.0f, FLT_MAX, 0, text.c_str()).x > textMax) {
            while (!text.empty() && font->CalcTextSizeA(15.0f, FLT_MAX, 0, (text + "...").c_str()).x > textMax) {
                text.pop_back();
                while (!text.empty() && (static_cast<unsigned char>(text.back()) & 0xC0) == 0x80) text.pop_back();
            }
            text += "...";
        }
        dl->AddText(font, 15.0f, {x0 + 36, y + (h - 15.0f) * 0.5f}, TC(255, 255, 255, ch ? 250 : 225), text.c_str());
        if (cw > 0)
            dl->AddText(font, 14.0f, {x0 + w - 14 - cw, y + (h - 14.0f) * 0.5f}, TC(255, 255, 255, 120),
                        m_continueCount.c_str());
        listTop = y + h;
    }

    if (rows > 0) {
        const float w = std::min(460.0f, size.x - 60.0f);
        const float x0 = c.x - w * 0.5f;
        float y = listTop + kListGap;
        // the list on a pane of glass of its own (the header and the rows)
        const ImVec2 card0{x0 - 8, y - 10}, card1{x0 + w + 8, y + kHeaderH + float(rows) * kRowH + 8};
        if (glass)
            glassAt(dl, card0, card1, 7, 14.0f, true, 1.0f);
        dl->AddText(font, 14.0f, {x0 + 12, y}, TC(255, 255, 255, 110), T("Recent"));
        y += kHeaderH;
        for (size_t i = 0; i < rows; ++i) {
            const std::string& path = (*m_recent)[i];
            const size_t slash = path.find_last_of("/\\");
            const std::string given = givenTitle(path);  // (a media server's file: its name there)
            const std::string name = !given.empty() ? given : slash == std::string::npos ? path : path.substr(slash + 1);
            std::string folder;
            if (slash != std::string::npos && slash > 0) {
                const size_t s2 = path.find_last_of("/\\", slash - 1);
                folder = path.substr(s2 == std::string::npos ? 0 : s2 + 1, slash - (s2 == std::string::npos ? 0 : s2 + 1));
            }
            const ImVec2 r0{x0, y}, r1{x0 + w, y + kRowH - 2};
            ImGui::PushID(int(i));
            ImGui::SetCursorScreenPos(r0);
            if (ImGui::InvisibleButton("##recent", {w, kRowH - 2})) out.openPath = path;
            const bool rh = ImGui::IsItemHovered();
            ImGui::PopID();
            if (rh) {
                dl->AddRectFilled(r0, r1, TC(255, 255, 255, 22), 8.0f);
                ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
            }
            // folder on the right (dim), the file name takes the rest and is cut with "..."
            const float fw = folder.empty() ? 0.0f : std::min(140.0f, font->CalcTextSizeA(14.0f, FLT_MAX, 0, folder.c_str()).x);
            const float nameMax = w - 24 - (fw > 0 ? fw + 16 : 0);
            std::string shown = name;
            if (font->CalcTextSizeA(15.0f, FLT_MAX, 0, shown.c_str()).x > nameMax) {
                while (!shown.empty() && font->CalcTextSizeA(15.0f, FLT_MAX, 0, (shown + "...").c_str()).x > nameMax) {
                    shown.pop_back();
                    while (!shown.empty() && (static_cast<unsigned char>(shown.back()) & 0xC0) == 0x80) shown.pop_back();
                }
                shown += "...";
            }
            const float ty = y + (kRowH - 2 - 15.0f) * 0.5f;
            dl->AddText(font, 15.0f, {x0 + 12, ty}, TC(255, 255, 255, rh ? 245 : 215), shown.c_str());
            if (fw > 0) {
                dl->PushClipRect({x0 + w - 12 - fw, y}, {x0 + w - 12, y + kRowH}, true);
                dl->AddText(font, 14.0f, {x0 + w - 12 - fw, ty + 1}, TC(255, 255, 255, 90), folder.c_str());
                dl->PopClipRect();
            }
            y += kRowH;
        }
        // "Clear Recent"
        const char* clearLabel = T("Clear Recent");
        const ImVec2 cs = font->CalcTextSizeA(14.0f, FLT_MAX, 0, clearLabel);
        const ImVec2 cpos{c.x - cs.x * 0.5f, y + 14};
        ImGui::SetCursorScreenPos({cpos.x - 8, cpos.y - 5});
        if (ImGui::InvisibleButton("##clearRecent", {cs.x + 16, cs.y + 10})) out.clearRecent = true;
        const bool ch = ImGui::IsItemHovered();
        if (ch) ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
        dl->AddText(font, 14.0f, cpos, TC(255, 255, 255, ch ? 200 : 100), clearLabel);
    }

    // above it: a newer Tolga Player
    {
        using S = UpdateStatus::State;
        std::string text;
        bool clickable = false;
        if (m_update.state == S::Available) {
            text = TF("Tolga Player {} is available. Update", {m_update.version});
            clickable = true;
        } else if (m_update.state == S::Downloading) {
            text = TF("Downloading Tolga Player {}... {}%", {m_update.version, std::to_string(int(m_update.progress * 100))});
        } else if (m_update.state == S::Ready) {
            text = TF("Tolga Player {} is ready. Restart", {m_update.version});
            clickable = true;
        }
        if (!text.empty()) {
            const ImVec2 us = font->CalcTextSizeA(14.0f, FLT_MAX, 0, text.c_str());
            const ImVec2 upos{c.x - us.x * 0.5f, size.y - 60 - us.y};
            bool uh = false;
            if (clickable) {
                ImGui::SetCursorScreenPos({upos.x - 12, upos.y - 7});
                if (ImGui::InvisibleButton("##update", {us.x + 24, us.y + 14})) {
                    if (m_update.state == S::Ready) out.updateRestart = true;
                    else out.updateNow = true;
                }
                uh = ImGui::IsItemHovered();
                if (uh) ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
            }
            dl->AddRectFilled({upos.x - 12, upos.y - 7}, {upos.x + us.x + 12, upos.y + us.y + 7},
                              TC(92, 225, 214, uh ? 54 : 30), (us.y + 14) * 0.5f);
            dl->AddText(font, 14.0f, upos, TC(255, 255, 255, 230), text.c_str());
        }
    }

    // at the bottom: "Make Tolga Player your default video player", or what came of it
    if (!m_defaultNote.empty()) {
        const float w = std::min(560.0f, size.x - 40.0f);
        const ImVec2 ns = font->CalcTextSizeA(14.0f, FLT_MAX, w, m_defaultNote.c_str());
        dl->AddText(font, 14.0f, {c.x - ns.x * 0.5f, size.y - 26 - ns.y}, TC(255, 255, 255, 140),
                    m_defaultNote.c_str(), nullptr, w);
    } else if (m_offerDefault) {
        const char* label = T("Make Tolga Player your default video player");
        const ImVec2 ds = font->CalcTextSizeA(14.0f, FLT_MAX, 0, label);
        const ImVec2 dpos{c.x - ds.x * 0.5f, size.y - 26 - ds.y};
        ImGui::SetCursorScreenPos({dpos.x - 8, dpos.y - 5});
        if (ImGui::InvisibleButton("##makeDefault", {ds.x + 16, ds.y + 10})) out.makeDefaultPlayer = true;
        const bool dh = ImGui::IsItemHovered();
        if (dh) ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
        dl->AddText(font, 14.0f, dpos, TC(255, 255, 255, dh ? 210 : 105), label);
    }

    ImGui::End();
}

void Overlay::drawGlow(const PlayerState& st, float dt) {
    ImDrawList* dl = ImGui::GetBackgroundDrawList();
    const ImGuiIO& io = ImGui::GetIO();
    const ImVec2 size = io.DisplaySize;
    // Everything here moves on in steps of m_sphereEvery (24 a second): the loop also turns
    // for mpv's news (the time, about 20 times a second), and a frame that changed every time
    // was drawn every time. In between, the same frame: the render thread doesn't draw it.
    // (on an even grid: a step moves by whole steps and the rest waits for the next, so the
    // motion between two shown frames is always the same, whenever the loop happened to turn)
    m_sphereAccum += dt;
    const bool step = m_sphereAccum >= m_sphereEvery;
    float stepDt = 0.0f;
    if (step) {
        stepDt = m_sphereEvery * std::floor(m_sphereAccum / m_sphereEvery);
        m_sphereAccum = std::min(m_sphereAccum - stepDt, m_sphereEvery);
        stepDt = std::min(stepDt, 0.5f);
        // the loudness followed quickly up and slowly down (a beat swells, then settles); and a
        // slower one for the overall mood
        const float up = 1.0f - std::exp(-stepDt / 0.03f), down = 1.0f - std::exp(-stepDt / 0.20f);
        m_glowLevel += (m_glowTarget - m_glowLevel) * (m_glowTarget > m_glowLevel ? up : down);
        m_glowSlow += (m_glowTarget - m_glowSlow) * (1.0f - std::exp(-stepDt / 2.0f));
    }
    const float l = st.paused ? 0.0f : m_glowLevel, slow = st.paused ? 0.0f : m_glowSlow;

    // a light page, a little greyer at the top
    dl->AddRectFilledMultiColor({0, 0}, size, IM_COL32(226, 228, 232, 255), IM_COL32(226, 228, 232, 255),
                                IM_COL32(250, 250, 252, 255), IM_COL32(250, 250, 252, 255));

    // the sphere's color: always the same blue, whatever the cover
    const ImVec4 c(40 / 255.0f, 120 / 255.0f, 225 / 255.0f, 1.0f);

    // The sphere: its folds flow while the music plays (faster when it is livelier) and rest
    // when it is paused; a beat makes it swell a little.
    if (!st.paused && step) {
        m_sphereFlow += stepDt * (0.6f + 0.9f * slow) * (1.0f + 0.5f * l);
        m_sphereRot += stepDt * 0.07f;
    }
    const float radius = std::min(size.x, size.y) * 0.36f;
    const ImVec2 center{size.x * 0.5f, size.y * 0.47f};
    const ImDrawCallback reset = ImGui::GetPlatformIO().DrawCallback_ResetRenderState;
    if (m_sphereCallback && m_sphereParamsSink && reset) {
        // on the GPU: drawn by the render thread at this point of the list, as points
        SphereParams sp;
        sp.flow = m_sphereFlow;
        sp.rot = m_sphereRot;
        sp.level = l;
        sp.cx = center.x;
        sp.cy = center.y;
        sp.radius = radius * (1.0f + 0.04f * l);
        sp.r = c.x;
        sp.g = c.y;
        sp.b = c.z;
        m_sphereParamsSink(sp);
        dl->AddCallback(m_sphereCallback, nullptr);
        dl->AddCallback(reset, nullptr);  // ImGui's own drawing state back for what follows
    } else {
        // on the CPU: drawn into a picture at the screen's own resolution (at most 768 pixels)
        const float half = radius / MusicSphere::kRadius;  // the picture's half size, in points
        const float fbScale = io.DisplayFramebufferScale.x > 0.0f ? io.DisplayFramebufferScale.x : 1.0f;
        const int px = std::clamp(int(2.0f * half * fbScale), 64, 768);
        static float lastFlow = -1.0f, lastLevel = -1.0f;
        static int lastPx = 0;
        if (m_sphereFlow != lastFlow || l != lastLevel || px != lastPx) {  // (paused: drawn once)
            m_sphere.render(px, m_sphereFlow, m_sphereRot, l, c.x, c.y, c.z);
            if (m_sphereSink) m_sphereSink(px, px, m_sphere.pixels());
            lastFlow = m_sphereFlow;
            lastLevel = l;
            lastPx = px;
        }
        const float shown = half * (1.0f + 0.04f * l);
        dl->AddImage(ImTextureRef(RenderThread::kSphere), {center.x - shown, center.y - shown},
                     {center.x + shown, center.y + shown});
    }

    // The cover: small, in the lower right corner, breathing with the sound (a beat makes it a
    // little bigger, around its own middle), the title under it; lifted above the controls
    // while they show.
    constexpr float kMargin = 28.0f, kGap = 10.0f, kTitleSize = 15.0f;
    const float base = std::clamp(std::min(size.x, size.y) * 0.15f, 64.0f, 140.0f);
    const float bottom = size.y - kMargin - controlsHeight() * m_alpha;
    const float right = size.x - kMargin;
    // the title, shortened to fit (at most about half the window)
    ImFont* font = ImGui::GetFont();
    std::string text = st.title;
    ImVec2 ts{0, 0};
    if (!text.empty()) {
        const float room = std::max(base, size.x * 0.45f);
        ts = font->CalcTextSizeA(kTitleSize, FLT_MAX, 0, text.c_str());
        while (ts.x > room && text.size() > 4) {  // too long: shortened
            text.resize(text.size() - 4);
            text += "...";
            ts = font->CalcTextSizeA(kTitleSize, FLT_MAX, 0, text.c_str());
        }
    }
    const float titleH = text.empty() ? 0.0f : ts.y + kGap;
    const ImVec2 mid{right - base * 0.5f, bottom - titleH - base * 0.5f};
    if (m_glowHasCover) {
        const float side = base * (1.0f + 0.06f * l);
        const float w = m_glowAspect >= 1.0f ? side : side * m_glowAspect;
        const float h = m_glowAspect >= 1.0f ? side / m_glowAspect : side;
        const ImVec2 p0{mid.x - w * 0.5f, mid.y - h * 0.5f}, p1{mid.x + w * 0.5f, mid.y + h * 0.5f};
        for (int k = 5; k > 0; --k) {  // a soft shadow under it (faint: the page is light)
            const float g = float(k) * 1.6f;
            dl->AddRectFilled({p0.x - g, p0.y - g + 4}, {p1.x + g, p1.y + g + 4}, IM_COL32(0, 0, 0, 5), 8.0f + g);
        }
        dl->AddImageRounded(ImTextureRef(RenderThread::kCover), p0, p1, {0, 0}, {1, 1}, IM_COL32_WHITE, 8.0f);
    }
    if (!text.empty()) {
        // centered under the cover; a title wider than it ends at the cover's right edge
        const float x = ts.x <= base ? mid.x - ts.x * 0.5f : right - ts.x;
        const float y = m_glowHasCover ? mid.y + base * 0.5f + kGap : bottom - ts.y;
        dl->AddText(font, kTitleSize, {x, y}, IM_COL32(28, 30, 36, 225), text.c_str());
    }
}

void Overlay::drawTitleBar(const PlayerState& st) {
    const ImVec2 size = ImGui::GetIO().DisplaySize;
    ImDrawList* dl = ImGui::GetForegroundDrawList();
    const float a = m_alpha;
    // (over the video: real black and white, not the theme's colors: in the light theme col()
    // turns black into paper, a whitish haze over the picture)
    const auto raw = [](float v, float alpha) { return ImGui::GetColorU32(ImVec4(v, v, v, alpha)); };
    // over the video only, between the playlist and the side panel (it was drawn over the playlist)
    const float x0 = m_leftVisibleW, x1 = size.x - m_panelVisibleW;
    if (x1 - x0 < 60.0f) return;
    dl->AddRectFilledMultiColor({x0, 0}, {x1, 90}, raw(0, 0.55f * a), raw(0, 0.55f * a), raw(0, 0), raw(0, 0));
    dl->PushClipRect({x0, 0}, {x1 - 24.0f, 90}, true);
    dl->AddText(ImGui::GetFont(), 17.0f, {x0 + 24, 20}, raw(1, 0.92f * a), st.title.c_str());
    dl->PopClipRect();
}

void Overlay::drawWindowChrome(const PlayerState& st, OverlayActions& out) {
    const float a = st.idle ? 1.0f : m_alpha;
    if (a <= 0.01f) return;
    const ImVec2 size = ImGui::GetIO().DisplaySize;
    const float h = kChromeH, bw = kChromeButtonW;
    ImDrawList* dl = ImGui::GetForegroundDrawList();
    if (!st.idle) {
        // Like the Mac's (and IINA's): a title bar of its own over the top of the video, in the
        // theme's grey with a clean lower edge, fading with the controls. (No blur: ImGui has
        // none, so it is a little more opaque instead.) Drawn behind everything else.
        ImDrawList* bg = ImGui::GetBackgroundDrawList();
        const ImVec4 bar = g_light ? ImVec4(0.92f, 0.92f, 0.93f, 0.90f * a) : ImVec4(0.16f, 0.16f, 0.18f, 0.88f * a);
        bg->AddRectFilled({0, 0}, {size.x, h}, ImGui::GetColorU32(bar));
        bg->AddLine({0, h - 0.5f}, {size.x, h - 0.5f}, ImGui::GetColorU32(ImVec4(0, 0, 0, (g_light ? 0.10f : 0.35f) * a)));
    }
    if (!st.idle && !st.title.empty()) {
        const float maxW = size.x - 3 * bw - 32.0f;
        dl->PushClipRect({14, 0}, {14 + std::max(0.0f, maxW), h}, true);
        dl->AddText(ImGui::GetFont(), 14.0f, {14, (h - 14.0f) * 0.5f}, col(1, 1, 1, 0.88f, a), st.title.c_str());
        dl->PopClipRect();
    }

    ImGui::SetNextWindowPos({size.x - 3 * bw - 4.0f, 0});
    ImGui::SetNextWindowSize({3 * bw, h});
    ImGui::Begin("##chrome", nullptr, ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoBackground |
                 ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoFocusOnAppearing);
    // above the side panels (they reach the top of the window): else they take the clicks and the
    // buttons can't be pressed while Settings or the playlist is open (keyboard focus stays where it is)
    ImGui::BringWindowToDisplayFront(ImGui::GetCurrentWindow());
    // Like GNOME / Ubuntu (Yaru): grey round buttons with thin symbolic icons; close is no
    // different from the others, hovering and pressing only brighten the circle.
    for (int i = 0; i < 3; ++i) {
        const ImVec2 p0{size.x - (3 - i) * bw - 4.0f, 0}, p1{p0.x + bw, h};
        ImGui::SetCursorScreenPos(p0);
        ImGui::PushID(i);
        const bool clicked = ImGui::InvisibleButton("##winbtn", {bw, h});
        const bool hov = ImGui::IsItemHovered();
        const bool held = ImGui::IsItemActive();
        ImGui::PopID();
        if (hov) m_hoveringPanel = true;
        const ImVec2 m{(p0.x + p1.x) * 0.5f, h * 0.5f};
        dl->AddCircleFilled(m, 12.0f, col(1, 1, 1, held ? 0.34f : hov ? 0.26f : 0.16f, a), 32);
        const ImU32 c = col(1, 1, 1, 0.95f, a);
        const float r = 4.5f, t = 1.6f;
        if (i == 0) {
            dl->AddLine({m.x - r, m.y + 0.5f}, {m.x + r, m.y + 0.5f}, c, t);
        } else if (i == 1 && !m_maximized) {
            dl->AddRect({m.x - r, m.y - r}, {m.x + r, m.y + r}, c, 1.5f, 0, t);
        } else if (i == 1) {  // restore: a smaller square with another one peeking out behind it
            dl->AddRect({m.x - r, m.y - r + 2.5f}, {m.x + r - 2.5f, m.y + r}, c, 1.2f, 0, t);
            dl->PathLineTo({m.x - r + 2.5f, m.y - r + 2.5f});
            dl->PathLineTo({m.x - r + 2.5f, m.y - r});
            dl->PathLineTo({m.x + r, m.y - r});
            dl->PathLineTo({m.x + r, m.y + r - 2.5f});
            dl->PathLineTo({m.x + r - 2.5f, m.y + r - 2.5f});
            dl->PathStroke(c, 0, t);
        } else {
            dl->AddLine({m.x - r, m.y - r}, {m.x + r, m.y + r}, c, t);
            dl->AddLine({m.x - r, m.y + r}, {m.x + r, m.y - r}, c, t);
        }
        if (clicked) {
            if (i == 0) out.minimizeWindow = true;
            if (i == 1) out.toggleMaximize = true;
            if (i == 2) out.closeWindow = true;
        }
    }
    ImGui::End();
}

void Overlay::drawNextUp(OverlayActions& out) {
    const ImVec2 size = ImGui::GetIO().DisplaySize;
    const float w = std::min(330.0f, size.x - m_panelVisibleW - m_leftVisibleW - 44.0f);
    if (w < 210.0f) return;
    const float h = 116.0f;
    const ImVec2 p0{size.x - m_panelVisibleW - w - 22.0f, size.y - kPanelH - kPanelBottom - h - 14.0f};
    const ImVec2 p1{p0.x + w, p0.y + h};
    ImGui::SetNextWindowPos(p0);
    ImGui::SetNextWindowSize({w, h});
    ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 14.0f);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.0f);
    ImGui::PushStyleColor(ImGuiCol_WindowBg, TV(0.07f, 0.07f, 0.09f, g_light ? 0.92f : 0.86f));
    ImGui::Begin("##nextup", nullptr, ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove |
                 ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoFocusOnAppearing |
                 ImGuiWindowFlags_NoNav | ImGuiWindowFlags_NoScrollWithMouse);
    ImGui::PopStyleColor();
    ImGui::PopStyleVar(2);
    ImDrawList* dl = ImGui::GetWindowDrawList();
    dl->AddRect(p0, p1, TC(255, 255, 255, 26), 14.0f);
    ImFont* font = ImGui::GetFont();
    const std::string head = TF("Next episode in {} s", {std::to_string(m_nextSecs)});
    dl->AddText(font, 13.0f, {p0.x + 16, p0.y + 13}, TC(255, 255, 255, 150), head.c_str());
    // its name, cut to the card's width
    const float maxW = w - 32.0f;
    std::string name = m_nextName;
    auto width = [&](const std::string& s) { return font->CalcTextSizeA(16.0f, FLT_MAX, 0.0f, s.c_str()).x; };
    if (width(name) > maxW) {
        while (!name.empty() && width(name + "...") > maxW) {
            size_t n = name.size();  // one whole UTF-8 character off the end
            do { --n; } while (n > 0 && (static_cast<unsigned char>(name[n]) & 0xC0) == 0x80);
            name.resize(n);
        }
        name += "...";
    }
    dl->AddText(font, 16.0f, {p0.x + 16, p0.y + 33}, TC(255, 255, 255, 240), name.c_str());
    // the seconds left as a thin line that runs out
    const float frac = std::clamp(float(m_nextSecs) / 10.0f, 0.0f, 1.0f);
    dl->AddRectFilled({p0.x + 16, p0.y + 60}, {p1.x - 16, p0.y + 62}, TC(255, 255, 255, 30), 1.0f);
    dl->AddRectFilled({p0.x + 16, p0.y + 60}, {p0.x + 16 + (w - 32) * frac, p0.y + 62}, TC(46, 204, 194, 230), 1.0f);
    if (pillButton(T("Play Now"), {p0.x + 16, p1.y - 44}, 32.0f)) out.nextPlayNow = true;
    const float playW = ImGui::CalcTextSize(T("Play Now")).x + 40.0f;
    if (pillButton(T("Cancel"), {p0.x + 16 + playW + 10, p1.y - 44}, 32.0f)) out.nextCancel = true;
    if (ImGui::IsWindowHovered()) m_hoveringPanel = true;
    ImGui::End();
}

void Overlay::drawUrlDialog(OverlayActions& out) {
    const ImVec2 size = ImGui::GetIO().DisplaySize;
    ImGui::SetNextWindowPos({0, 0});
    ImGui::SetNextWindowSize(size);
    ImGui::PushStyleColor(ImGuiCol_WindowBg, TV(0, 0, 0, 0.45f));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 0.0f);
    ImGui::Begin("##url_dim", nullptr, ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove |
                 ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoFocusOnAppearing);
    ImGui::End();
    ImGui::PopStyleVar();
    ImGui::PopStyleColor();

    const bool install = !m_ytdlpCommand.empty();
    const ImVec2 dlg{std::min(560.0f, size.x - 40.0f), install ? 330.0f : 196.0f};
    ImGui::SetNextWindowPos({(size.x - dlg.x) * 0.5f, (size.y - dlg.y) * 0.5f});
    ImGui::SetNextWindowSize(dlg);
    ImGui::SetNextWindowFocus();
    ImGui::PushStyleColor(ImGuiCol_WindowBg, TV(0.10f, 0.10f, 0.12f, 0.97f));
    ImGui::PushStyleColor(ImGuiCol_Border, TV(1, 1, 1, 0.10f));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 1.0f);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, {22, 20});
    ImGui::Begin("##url", nullptr, ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings);
    m_hoveringPanel = true;
    ImDrawList* dl = ImGui::GetWindowDrawList();
    dl->AddText(ImGui::GetFont(), 19.0f, ImGui::GetCursorScreenPos(), TC(255, 255, 255, 245), T("Open URL"));
    ImGui::Dummy({0, 28});
    ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + dlg.x - 44);
    ImGui::TextDisabled("%s", T("A link to a video or a live stream (.m3u8), or a YouTube page."));
    ImGui::PopTextWrapPos();
    ImGui::Dummy({0, 6});
    if (m_urlFirst) ImGui::SetKeyboardFocusHere();
    m_urlFirst = false;
    const bool enter = textField("##urlfield", m_urlBuf, sizeof m_urlBuf, dlg.x - 44, ImGuiInputTextFlags_AutoSelectAll,
                                 "https://");
    if (install) {
        // yt-dlp is missing: how to install it here, with a button that copies the command
        ImGui::Dummy({0, 10});
        ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + dlg.x - 44);
        ImGui::TextColored({1.0f, 0.78f, 0.45f, 1.0f}, "%s",
                           T("Videos on web pages like YouTube need yt-dlp. Install it with this command in a terminal, then press Open again:"));
        ImGui::PopTextWrapPos();
        ImGui::Dummy({0, 4});
        const float copyW = 90.0f;
        const ImVec2 c0 = ImGui::GetCursorScreenPos();
        const ImVec2 c1{c0.x + dlg.x - 44 - copyW - 8, c0.y + 34};
        dl->AddRectFilled(c0, c1, TC(255, 255, 255, 14), 7.0f);
        dl->PushClipRect({c0.x + 8, c0.y}, {c1.x - 8, c1.y}, true);
        dl->AddText({c0.x + 10, c0.y + (34 - ImGui::GetFontSize()) * 0.5f}, TC(255, 255, 255, 230), m_ytdlpCommand.c_str());
        dl->PopClipRect();
        const bool copied = SDL_GetTicks() - m_copiedAt < 2000 && m_copiedAt != 0;
        if (pillButton(copied ? T("Copied") : T("Copy"), {c1.x + 8, c0.y}, 34.0f)) {
            SDL_SetClipboardText(m_ytdlpCommand.c_str());
            m_copiedAt = SDL_GetTicks();
        }
        ImGui::SetCursorScreenPos({c0.x, c1.y});
        ImGui::Dummy({0, 0});
    }
    ImGui::Dummy({0, 10});
    const ImVec2 bsz{100, 30};
    ImGui::SetCursorPosX(dlg.x - 22 - bsz.x * 2 - 10);
    ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, 15.0f);
    ImGui::PushStyleColor(ImGuiCol_Button, TV(1, 1, 1, 0.08f));
    ImGui::PushStyleColor(ImGuiCol_ButtonHovered, TV(1, 1, 1, 0.14f));
    ImGui::PushStyleColor(ImGuiCol_ButtonActive, TV(1, 1, 1, 0.20f));
    if (ImGui::Button(T("Cancel"), bsz) || ImGui::IsKeyPressed(ImGuiKey_Escape)) m_urlOpen = false;
    ImGui::PopStyleColor(3);
    ImGui::SameLine(0, 10);
    std::string url = m_urlBuf;
    url.erase(0, url.find_first_not_of(" \t\r\n"));
    url.erase(url.find_last_not_of(" \t\r\n") + 1);
    const bool ready = !url.empty();
    ImGui::PushStyleColor(ImGuiCol_Button, TV(0.07f, 0.62f, 0.60f, 1.0f));
    ImGui::PushStyleColor(ImGuiCol_ButtonHovered, TV(0.11f, 0.70f, 0.67f, 1.0f));
    ImGui::PushStyleColor(ImGuiCol_ButtonActive, TV(0.05f, 0.52f, 0.51f, 1.0f));
    ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1, 1, 1, 1));
    ImGui::BeginDisabled(!ready);
    if ((ImGui::Button(T("Open"), bsz) || enter) && ready && m_urlOpen) {
        out.openUrl = url;
        m_urlOpen = false;
    }
    ImGui::EndDisabled();
    ImGui::PopStyleColor(4);
    ImGui::PopStyleVar();
    ImGui::End();
    ImGui::PopStyleVar(2);
    ImGui::PopStyleColor(2);
}

void Overlay::drawNetworkDialog(OverlayActions& out) {
    const ImVec2 size = ImGui::GetIO().DisplaySize;
    ImGui::SetNextWindowPos({0, 0});
    ImGui::SetNextWindowSize(size);
    ImGui::PushStyleColor(ImGuiCol_WindowBg, TV(0, 0, 0, 0.45f));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 0.0f);
    ImGui::Begin("##net_dim", nullptr, ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove |
                 ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoFocusOnAppearing);
    const bool clickedOutside = ImGui::IsWindowHovered() && ImGui::IsMouseClicked(0);
    ImGui::End();
    ImGui::PopStyleVar();
    ImGui::PopStyleColor();

    const ImVec2 dlg{std::min(600.0f, size.x - 40.0f), std::min(500.0f, size.y - 60.0f)};
    const ImVec2 d0{(size.x - dlg.x) * 0.5f, (size.y - dlg.y) * 0.5f};
    ImGui::SetNextWindowPos(d0);
    ImGui::SetNextWindowSize(dlg);
    ImGui::PushStyleColor(ImGuiCol_WindowBg, TV(0.10f, 0.10f, 0.12f, 0.97f));
    ImGui::PushStyleColor(ImGuiCol_Border, TV(1, 1, 1, 0.10f));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 1.0f);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, {22, 20});
    ImGui::Begin("##net", nullptr, ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings);
    m_hoveringPanel = true;
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const float inner = dlg.x - 44;
    const ImU32 white = TC(255, 255, 255, 235), dim = TC(255, 255, 255, 120);
    const float rowH = 36.0f;

    // a list row: an icon (folder, play, or a server), the name, something dim on the right
    auto row = [&](const char* id, int icon, const std::string& name, const std::string& right) {
        const ImVec2 a = ImGui::GetCursorScreenPos();
        const float w = ImGui::GetContentRegionAvail().x;
        const bool clicked = ImGui::InvisibleButton(id, {w, rowH});
        const bool hov = ImGui::IsItemHovered();
        ImDrawList* d = ImGui::GetWindowDrawList();
        if (hov) {
            d->AddRectFilled(a, {a.x + w, a.y + rowH}, TC(255, 255, 255, 16), 8.0f);
            ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
        }
        const ImVec2 c{a.x + 18, a.y + rowH * 0.5f};
        if (icon == 0) {  // folder
            d->AddRectFilled({c.x - 8, c.y - 5}, {c.x + 8, c.y + 6}, TC(92, 225, 214, 200), 2.0f);
            d->AddRectFilled({c.x - 8, c.y - 7}, {c.x - 1, c.y - 4}, TC(92, 225, 214, 200), 1.5f);
        } else if (icon == 1) {  // something to play
            d->AddTriangleFilled({c.x - 4, c.y - 6}, {c.x - 4, c.y + 6}, {c.x + 6, c.y}, white);
        } else {  // a server
            d->AddRect({c.x - 8, c.y - 7}, {c.x + 8, c.y + 7}, white, 2.5f, 0, 1.5f);
            d->AddLine({c.x - 5, c.y - 2}, {c.x + 5, c.y - 2}, white, 1.4f);
            d->AddLine({c.x - 5, c.y + 3}, {c.x + 5, c.y + 3}, white, 1.4f);
        }
        const float ty = a.y + (rowH - ImGui::GetTextLineHeight()) * 0.5f;
        const ImVec2 rs = ImGui::CalcTextSize(right.c_str());
        d->PushClipRect({a.x + 36, a.y}, {a.x + w - rs.x - 20, a.y + rowH}, true);
        d->AddText({a.x + 36, ty}, white, name.c_str());
        d->PopClipRect();
        if (!right.empty()) d->AddText({a.x + w - rs.x - 10, ty}, dim, right.c_str());
        return clicked;
    };

    // ---- header: title (or back + the folder's name), close on the right
    const ImVec2 h0 = ImGui::GetCursorScreenPos();
    float titleX = h0.x;
    if (!m_netServer.empty()) {
        ImGui::SetCursorScreenPos(h0);
        if (ImGui::InvisibleButton("##netback", {28, 28})) {
            if (!m_netPath.empty()) m_netPath.pop_back();
            if (m_netPath.empty()) m_netServer.clear();
            else { out.netServer = m_netServer; out.netObject = m_netPath.back().first; }
        }
        const bool hov = ImGui::IsItemHovered();
        dl->AddRectFilled(h0, {h0.x + 28, h0.y + 28}, TC(255, 255, 255, hov ? 34 : 18), 14.0f);
        dl->AddLine({h0.x + 16, h0.y + 8}, {h0.x + 10, h0.y + 14}, white, 1.8f);
        dl->AddLine({h0.x + 10, h0.y + 14}, {h0.x + 16, h0.y + 20}, white, 1.8f);
        titleX += 40;
    }
    const std::string title = m_netServer.empty() || m_netPath.empty() ? std::string(T("Network")) : m_netPath.back().second;
    dl->PushClipRect({titleX, h0.y}, {h0.x + inner - 40, h0.y + 30}, true);
    dl->AddText(ImGui::GetFont(), 19.0f, {titleX, h0.y + 3}, TC(255, 255, 255, 245), title.c_str());
    dl->PopClipRect();
    ImGui::SetCursorScreenPos({h0.x + inner - 28, h0.y});
    if (ImGui::InvisibleButton("##netclose", {28, 28}) || ImGui::IsKeyPressed(ImGuiKey_Escape) || clickedOutside) m_netOpen = false;
    {
        const bool hov = ImGui::IsItemHovered();
        const ImVec2 c{h0.x + inner - 14, h0.y + 14};
        dl->AddRectFilled({c.x - 14, c.y - 14}, {c.x + 14, c.y + 14}, TC(255, 255, 255, hov ? 34 : 18), 14.0f);
        dl->AddLine({c.x - 5, c.y - 5}, {c.x + 5, c.y + 5}, white, 1.6f);
        dl->AddLine({c.x + 5, c.y - 5}, {c.x - 5, c.y + 5}, white, 1.6f);
    }
    ImGui::SetCursorScreenPos({h0.x, h0.y + 44});

    if (m_netServer.empty()) {
        // ---- the media servers found
        label(T("Media Servers (DLNA)"));
        ImGui::Dummy({0, 4});
        // (as tall as the servers need, at most what the dialog has room for)
        const float listH = m_net.servers.empty() ? 76.0f
                                                  : std::min(std::max(80.0f, dlg.y - 44 - 40 - 170), 12.0f + rowH * float(m_net.servers.size()));
        ImGui::BeginChild("##servers", {inner, listH}, ImGuiChildFlags_None);
        if (m_net.servers.empty()) {
            ImGui::Dummy({0, 8});
            ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + inner - 10);
            ImGui::TextDisabled("%s", m_net.searching ? T("Looking for media servers on this network...")
                                                      : T("No media servers found. Plex, Jellyfin, Emby, Kodi and most NAS boxes can share videos this way; turn on DLNA in their settings."));
            ImGui::PopTextWrapPos();
        }
        for (size_t i = 0; i < m_net.servers.size(); ++i) {
            ImGui::PushID(int(i));
            if (row("##srv", 2, m_net.servers[i].name, "")) {
                m_netServer = m_net.servers[i].id;
                m_netPath = {{"0", m_net.servers[i].name}};
                out.netServer = m_netServer;
                out.netObject = "0";
            }
            ImGui::PopID();
        }
        ImGui::EndChild();
        ImGui::Dummy({0, 4});
        ImGui::BeginDisabled(m_net.searching);
        if (pillButton(m_net.searching ? T("Searching...") : T("Search Again"), ImGui::GetCursorScreenPos(), 30.0f)) out.netSearch = true;
        ImGui::EndDisabled();
        ImGui::Dummy({0, 40});

        // ---- a shared folder, connected by the system (it asks for the name and password)
        label(T("Shared Folder (SMB)"));
        ImGui::Dummy({0, 4});
        const float btnW = 100.0f;
        const bool enter = textField("##smb", m_smbBuf, sizeof m_smbBuf, inner - btnW - 10, 0, "smb://nas/Movies");
        ImGui::SameLine(0, 10);
        ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, 8.0f);
        ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, {10, 8});
        ImGui::PushStyleColor(ImGuiCol_Button, TV(0.07f, 0.62f, 0.60f, 1.0f));
        ImGui::PushStyleColor(ImGuiCol_ButtonHovered, TV(0.11f, 0.70f, 0.67f, 1.0f));
        ImGui::PushStyleColor(ImGuiCol_ButtonActive, TV(0.05f, 0.52f, 0.51f, 1.0f));
        ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1, 1, 1, 1));
        const bool connect = ImGui::Button(T("Connect"), {btnW, 0});
        ImGui::PopStyleColor(4);
        ImGui::PopStyleVar(2);
        if ((connect || enter) && m_smbBuf[0]) {
            out.smbConnect = m_smbBuf;
            m_netOpen = false;
        }
        ImGui::Dummy({0, 4});
        ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + inner);
        ImGui::TextDisabled("%s", T("The system connects to it and asks for the name and password; then pick a video in it."));
        ImGui::PopTextWrapPos();
    } else {
        // ---- a folder of the server
        const DlnaListing& l = m_net.listing;
        const bool here = l.serverId == m_netServer && !m_netPath.empty() && l.objectId == m_netPath.back().first;
        ImGui::BeginChild("##entries", {inner, ImGui::GetContentRegionAvail().y}, ImGuiChildFlags_None);
        if (!here || l.busy) {
            ImGui::Dummy({0, 8});
            ImGui::TextDisabled("%s", T("Loading..."));
        } else if (!l.error.empty()) {
            ImGui::Dummy({0, 8});
            ImGui::TextDisabled("%s", T(l.error.c_str()));
        } else if (l.entries.empty()) {
            ImGui::Dummy({0, 8});
            ImGui::TextDisabled("%s", T("This folder is empty."));
        } else {
            for (size_t i = 0; i < l.entries.size(); ++i) {
                const DlnaEntry& e = l.entries[i];
                if (!e.folder && e.kind != "video" && e.kind != "audio") continue;  // (pictures, other files)
                std::string right;
                if (!e.folder && !e.duration.empty()) {
                    right = e.duration.substr(0, e.duration.find('.'));
                    if (right.rfind("0:", 0) == 0) right.erase(0, 2);  // "0:03:45" -> "03:45"
                }
                ImGui::PushID(int(i));
                if (row("##ent", e.folder ? 0 : 1, e.title, right)) {
                    if (e.folder) {
                        m_netPath.push_back({e.id, e.title});
                        out.netServer = m_netServer;
                        out.netObject = e.id;
                    } else {
                        // this one, then the others of its kind after it: an album's songs, a
                        // series' next episodes. Of videos only those of the same series: servers
                        // also have folders of everything ("All Videos"), where one click put the
                        // whole collection in the playlist.
                        const std::string key = seriesKey(e.title);
                        for (size_t j = i; j < l.entries.size(); ++j) {
                            const DlnaEntry& n = l.entries[j];
                            if (n.folder || n.kind != e.kind) continue;
                            if (j != i && e.kind != "audio" && (key.size() < 3 || seriesKey(n.title) != key)) continue;
                            out.netOpen.push_back(n.url);
                            out.netTitles.push_back(n.title);
                            setGivenTitle(n.url, n.title);
                        }
                        m_netOpen = false;
                    }
                }
                ImGui::PopID();
            }
        }
        ImGui::EndChild();
    }
    ImGui::End();
    ImGui::PopStyleVar(2);
    ImGui::PopStyleColor(2);
}
