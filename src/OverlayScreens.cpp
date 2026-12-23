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
#include "CleanTitle.h"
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
    ImGui::PushStyleColor(ImGuiCol_WindowBg, TV(0.105f, 0.105f, 0.12f, 1.0f));
    ImGui::PushStyleColor(ImGuiCol_Border, TV(1, 1, 1, 0.10f));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 1.0f);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, {22, 20});
    ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 18.0f);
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
    ImGui::PopStyleVar(3);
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

// The volume, big in the middle of the picture for a moment when it changes, however it was
// changed: the speaker (its waves as loud as it is, crossed out when muted), a bar and the
// number. Not when a file opens (its own volume coming back) or nothing plays.
void Overlay::drawVolumeHud(const PlayerState& st) {
    const uint64_t now = SDL_GetTicks();
    if (st.idle) {
        m_volSeen = -1.0;
        m_volUntil = 0;
        return;
    }
    if (st.path != m_volPath) {   // another file: what it opens with is not a change
        m_volPath = st.path;
        m_volPathAt = now;
        m_volSeen = -1.0;
    }
    const bool changed = m_volSeen >= 0.0 && (std::fabs(st.volume - m_volSeen) > 0.01 || st.muted != m_muteSeen);
    if (m_volSeen < 0.0 || now < m_volPathAt + 1500) m_volShown = float(st.volume);   // (no slide from the old)
    if (changed && now >= m_volPathAt + 1500) {
        if (now >= m_volUntil) m_volShown = float(m_volSeen);   // (shown again: slides from where it was)
        m_volUntil = now + 1300;
        std::fprintf(stderr, "[volume] %.0f%s\n", st.volume, st.muted ? " (muted)" : "");
    }
    m_volSeen = st.volume;
    m_muteSeen = st.muted;
    if (now >= m_volUntil) return;

    const float a = std::min(1.0f, float(m_volUntil - now) / 300.0f);   // (fades out in its last 0.3 s)
    const float target = st.muted ? 0.0f : float(st.volume);
    m_volShown += (target - m_volShown) * std::min(1.0f, ImGui::GetIO().DeltaTime * 14.0f);   // (the bar slides)
    if (std::fabs(target - m_volShown) < 0.2f) m_volShown = target;

    ImVec2 size = ImGui::GetIO().DisplaySize;
    const float x0 = m_leftVisibleW, x1 = size.x - m_panelVisibleW;
    const ImVec2 c{(x0 + x1) * 0.5f, size.y * 0.5f};
    const float w = 190.0f, h = 172.0f;
    const ImVec2 p0{c.x - w * 0.5f, c.y - h * 0.5f}, p1{c.x + w * 0.5f, c.y + h * 0.5f};
    ImDrawList* fg = ImGui::GetForegroundDrawList();
    // glass, as the notices (its own slot); without it the dark box with a light edge
    if (!glassAt(fg, p0, p1, 6, 26.0f, true, a)) {
        fg->AddRectFilled(p0, p1, col(0.11f, 0.12f, 0.14f, 0.92f, a), 26.0f);
        fg->AddRect(p0, p1, col(1, 1, 1, 0.18f, a), 26.0f, 0, 1.5f);
    }
    iconVolume(fg, {c.x, p0.y + 58.0f}, 52.0f, col(1, 1, 1, 0.95f, a), st.volume, st.muted);
    // the bar: a track, the level in white
    const float bx0 = p0.x + 26.0f, bx1 = p1.x - 26.0f, by = p0.y + 112.0f;
    fg->AddRectFilled({bx0, by - 3.0f}, {bx1, by + 3.0f}, col(1, 1, 1, 0.22f, a), 3.0f);
    const float f = std::clamp(m_volShown / 100.0f, 0.0f, 1.0f);
    if (f > 0.0f) fg->AddRectFilled({bx0, by - 3.0f}, {bx0 + (bx1 - bx0) * f, by + 3.0f}, col(1, 1, 1, 0.95f, a), 3.0f);
    char num[16];
    std::snprintf(num, sizeof num, "%d", st.muted ? 0 : int(std::lround(st.volume)));
    const std::string label = st.muted ? std::string(T("Muted")) : std::string(num);
    ImFont* font = ImGui::GetFont();
    const ImVec2 ts = font->CalcTextSizeA(17.0f, FLT_MAX, 0.0f, label.c_str());
    fg->AddText(font, 17.0f, {c.x - ts.x * 0.5f, by + 16.0f}, col(1, 1, 1, 0.9f, a), label.c_str());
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
    ImFont* font = ImGui::GetFont();
    if (m_netOpen) return;   // (Files over it: the page under it would show through and take clicks)

    // ---- the home screen, as the iPhone's: the name, Files and + at the top; the film left
    // halfway big (its picture, how far it is); the playlist left; the phones that are on;
    // the recent files with their pictures
    using US = UpdateStatus::State;
    const bool updateLine = m_update.state == US::Available || m_update.state == US::Downloading ||
                            m_update.state == US::Ready;
    const bool defaultLine = !m_defaultNote.empty() || m_offerDefault;
    const float bottom = updateLine ? 96.0f : defaultLine ? 52.0f : 16.0f;   // the lines at the bottom
    const float W = std::min(760.0f, size.x - 64.0f), L = (size.x - W) * 0.5f, R = L + W;
    const ImVec2 c{size.x * 0.5f, size.y * 0.5f};
    const ImU32 teal = TC(43, 212, 205, 255), tealInk = TC(0, 22, 21, 255), grey = TC(152, 152, 160, 255),
                card = TC(255, 255, 255, 14), cardHi = TC(255, 255, 255, 26);
    auto bold = [&](ImDrawList* d, float sz, ImVec2 p, ImU32 col, const char* text) {
        d->AddText(font, sz, p, col, text);
        d->AddText(font, sz, {p.x + 0.6f, p.y}, col, text);   // (one font: a little heavier)
    };
    auto fit = [&](std::string t, float sz, float maxW) {
        if (font->CalcTextSizeA(sz, FLT_MAX, 0, t.c_str()).x <= maxW) return t;
        while (!t.empty() && font->CalcTextSizeA(sz, FLT_MAX, 0, (t + "...").c_str()).x > maxW) {
            t.pop_back();
            while (!t.empty() && (static_cast<unsigned char>(t.back()) & 0xC0) == 0x80) t.pop_back();
        }
        return t + "...";
    };
    // a picture filling its box (cut to its shape), or a calm tint with a play mark / a note
    auto picture = [&](ImDrawList* d, const HomeItem& it, ImVec2 a, ImVec2 b, float r, ImDrawFlags fl) {
        if (it.poster >= 0 && it.posterW > 0 && it.posterH > 0) {
            const float boxAr = (b.x - a.x) / std::max(1.0f, b.y - a.y), picAr = float(it.posterW) / float(it.posterH);
            ImVec2 uv0{0, 0}, uv1{1, 1};
            if (picAr > boxAr) { uv0.x = (1 - boxAr / picAr) * 0.5f; uv1.x = 1 - uv0.x; }
            else { uv0.y = (1 - picAr / boxAr) * 0.5f; uv1.y = 1 - uv0.y; }
            d->AddImageRounded(ImTextureRef(RenderThread::kPoster + ImTextureID(it.poster)), a, b, uv0, uv1, IM_COL32_WHITE, r, fl);
            return;
        }
        static const ImU32 tints[] = {IM_COL32(38, 50, 58, 255), IM_COL32(46, 42, 36, 255), IM_COL32(38, 43, 54, 255),
                                      IM_COL32(51, 38, 41, 255), IM_COL32(30, 43, 42, 255), IM_COL32(44, 40, 52, 255)};
        uint32_t h = 2166136261u;
        for (unsigned char ch : it.path) h = (h ^ ch) * 16777619u;
        d->AddRectFilled(a, b, tints[h % 6], r, fl);
        const ImVec2 m{(a.x + b.x) * 0.5f, (a.y + b.y) * 0.5f};
        const float k = std::min(b.x - a.x, b.y - a.y) * 0.22f;
        const ImU32 ink = IM_COL32(255, 255, 255, 70);
        if (it.sound) {
            d->AddLine({m.x + k * 0.35f, m.y - k}, {m.x + k * 0.35f, m.y + k * 0.6f}, ink, 1.8f);
            d->AddLine({m.x + k * 0.35f, m.y - k}, {m.x + k, m.y - k * 0.75f}, ink, 1.8f);
            d->AddCircleFilled({m.x - k * 0.05f, m.y + k * 0.65f}, k * 0.42f, ink, 16);
        } else {
            d->AddTriangleFilled({m.x - k * 0.5f, m.y - k * 0.65f}, {m.x - k * 0.5f, m.y + k * 0.65f}, {m.x + k * 0.65f, m.y}, ink);
        }
    };

    // a file of the list played: one of ours opened; a phone's streamed from it (from where it was)
    auto play = [&](const HomeItem& it) {
        if (it.device.empty()) {
            out.openPath = it.path;
            return;
        }
        out.phonePlay = it.file;
        out.phonePlay.title = it.title;
        out.phonePlayFrom = it.device;
    };
    // a phone's file: a small phone in its picture's corner
    auto phoneMark = [&](ImDrawList* d, const HomeItem& it, ImVec2 b) {
        if (it.device.empty()) return;
        const ImVec2 m{b.x - 13, b.y - 15};
        d->AddRectFilled({m.x - 9, m.y - 11}, {m.x + 9, m.y + 11}, TC(0, 0, 0, 150), 6.0f);
        d->AddRect({m.x - 4.5f, m.y - 7.5f}, {m.x + 4.5f, m.y + 7.5f}, TC(255, 255, 255, 220), 2.0f, 0, 1.4f);
        d->AddLine({m.x - 1.5f, m.y + 4.5f}, {m.x + 1.5f, m.y + 4.5f}, TC(255, 255, 255, 220), 1.4f);
    };

    ImGui::SetNextWindowPos({0, 0});
    ImGui::SetNextWindowSize(size);
    ImGui::Begin("##idle", nullptr,
                 ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoBackground |
                 ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings |
                 ImGuiWindowFlags_NoBringToFrontOnFocus);
    ImDrawList* dl = ImGui::GetWindowDrawList();

    // ---- the top: the name, Files (this computer's, the phones', the network's) and +
    const float barY = topInset() + 10.0f;
    bold(dl, 30.0f, {L, barY + 6}, TC(255, 255, 255, 240), "Tolga Player");
    // (one button: Files, where a file, an address, the phones' and the network's files are) as
    // a turquoise pill with a folder and its name
    {
        const char* label = T("Files");
        const float lw = font->CalcTextSizeA(15.0f, FLT_MAX, 0, label).x;
        const float bw = 18 + 20 + 8 + lw + 18, bh = 38;
        const ImVec2 ba{R - bw, barY + 22 - bh * 0.5f}, bb{R, ba.y + bh};
        ImGui::SetCursorScreenPos(ba);
        if (ImGui::InvisibleButton("##homefiles", {bw, bh})) out.openNetwork = true;
        const bool hov = ImGui::IsItemHovered();
        if (hov) ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
        dl->AddRectFilled(ba, bb, hov ? TC(70, 225, 218, 255) : teal, bh * 0.5f);
        iconFolder(dl, {ba.x + 18 + 10, ba.y + bh * 0.5f}, 18, tealInk, false);
        bold(dl, 15.0f, {ba.x + 18 + 20 + 8, ba.y + (bh - 15.0f) * 0.5f - 1}, tealInk, label);
    }

    // ---- the page (it scrolls)
    const float pageTop = barY + 58.0f, pageH = std::max(60.0f, size.y - bottom - pageTop);
    ImGui::SetCursorScreenPos({0, pageTop});
    ImGui::BeginChild("##home", {size.x, pageH}, ImGuiChildFlags_None,
                      ImGuiWindowFlags_NoBackground | ImGuiWindowFlags_NoScrollbar);
    ImDrawList* pd = ImGui::GetWindowDrawList();
    const float y0 = ImGui::GetCursorScreenPos().y;
    float y = y0 + 4.0f;
    const std::vector<HomeItem>& items = m_home.recent;
    const bool empty = items.empty() && m_continueName.empty() && m_home.phones.empty();

    if (empty) {   // nothing yet: how files come in
        const float cy = std::max(y + 60.0f, pageTop + pageH * 0.36f) - pageTop + y0;
        const char* hint = T("Drop a video here, or");
        const ImVec2 hs = font->CalcTextSizeA(15.0f, FLT_MAX, 0, hint);
        pd->AddText(font, 15.0f, {c.x - hs.x * 0.5f, cy - 34}, TC(255, 255, 255, 130), hint);
        const char* label = T("Open File...");
        const float bw = font->CalcTextSizeA(16.0f, FLT_MAX, 0, label).x + 56.0f;
        const ImVec2 ba{c.x - bw * 0.5f, cy}, bb{ba.x + bw, cy + 46};
        ImGui::SetCursorScreenPos(ba);
        if (ImGui::InvisibleButton("##homeopen", {bw, 46})) out.openFile = true;
        const bool h = ImGui::IsItemHovered();
        if (h) ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
        pd->AddRectFilled(ba, bb, h ? TC(70, 225, 218, 255) : teal, 23.0f);
        const ImVec2 lsz = font->CalcTextSizeA(16.0f, FLT_MAX, 0, label);
        bold(pd, 16.0f, {c.x - lsz.x * 0.5f, cy + (46 - lsz.y) * 0.5f}, tealInk, label);
        y = cy + 80.0f;
    }

    // ---- the film left halfway: its picture beside what it is (a narrow window: above it)
    if (m_home.hero >= 0 && m_home.hero < int(items.size())) {
        const HomeItem& it = items[size_t(m_home.hero)];
        const bool side = W >= 560.0f;
        const float imgH = side ? std::clamp(pageH * 0.30f, 150.0f, 230.0f) : std::min(W * 9.0f / 16.0f, std::max(150.0f, pageH * 0.40f));
        const float imgW = side ? imgH * 16.0f / 9.0f : W;
        const ImVec2 ca{L, y}, cb{R, y + (side ? imgH : imgH + 4 + 80)};
        ImGui::SetCursorScreenPos(ca);
        if (ImGui::InvisibleButton("##hero", {W, cb.y - ca.y})) play(it);
        const bool h = ImGui::IsItemHovered();
        if (h) ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
        pd->AddRectFilled(ca, cb, h ? cardHi : card, 18.0f);
        picture(pd, it, ca, {L + imgW, y + imgH}, 18.0f, side ? ImDrawFlags_RoundCornersLeft : ImDrawFlags_RoundCornersTop);
        phoneMark(pd, it, {L + imgW - 4, y + imgH - 4});
        // the text: beside the picture (its middle), or under it
        const float tx = side ? L + imgW + 24 : L + 18;
        const ImVec2 pc{R - 18 - 26, side ? y + imgH * 0.5f : y + imgH + 4 + 40};
        const float ty = side ? y + imgH * 0.5f - 44 : y + imgH + 4 + 13;
        const float textW = pc.x - 40 - tx;
        pd->AddText(font, 13.0f, {tx, ty}, teal, T("Pick up where you left off"));
        bold(pd, side ? 22.0f : 20.0f, {tx, ty + 18}, TC(255, 255, 255, 245), fit(it.title, side ? 22.0f : 20.0f, textW).c_str());
        pd->AddText(font, 14.0f, {tx, ty + (side ? 48 : 43)}, grey, fit(it.meta, 14.0f, textW).c_str());
        // how far it was watched: a line under the text (beside), or along the picture's foot
        const ImVec2 la = side ? ImVec2{tx, ty + 78} : ImVec2{L, y + imgH}, lb = side ? ImVec2{pc.x - 40, ty + 82} : ImVec2{R, y + imgH + 4};
        pd->AddRectFilled(la, lb, TC(255, 255, 255, 40), side ? 2.0f : 0.0f);
        if (it.progress > 0) pd->AddRectFilled(la, {la.x + (lb.x - la.x) * std::min(1.0f, it.progress), lb.y}, teal, side ? 2.0f : 0.0f);
        pd->AddCircleFilled(pc, h ? 27.0f : 26.0f, teal, 40);
        pd->AddTriangleFilled({pc.x - 6, pc.y - 9}, {pc.x - 6, pc.y + 9}, {pc.x + 10, pc.y}, tealInk);
        y = cb.y + 16.0f;
    }

    // ---- the last playlist: "Continue: <the video it was at>   3 / 10"
    if (!m_continueName.empty() && !(m_continueCount.empty() && m_home.hero >= 0)) {   // (one file: the big card has it)
        const ImVec2 r0{L, y}, r1{R, y + 54};
        ImGui::SetCursorScreenPos(r0);
        if (ImGui::InvisibleButton("##continue", {W, 54})) out.continuePlaylist = true;
        const bool ch = ImGui::IsItemHovered();
        if (ch) ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
        pd->AddRectFilled(r0, r1, ch ? cardHi : card, 16.0f);
        const ImVec2 ic{L + 14 + 20, y + 27};
        pd->AddRectFilled({ic.x - 20, ic.y - 18}, {ic.x + 20, ic.y + 18}, TC(14, 46, 45, 255), 11.0f);
        iconPlaylist(pd, ic, 18, teal, false);
        const float cw = m_continueCount.empty() ? 0.0f : font->CalcTextSizeA(14.0f, FLT_MAX, 0, m_continueCount.c_str()).x;
        const std::string text = fit(TF("Continue: {}", {m_continueName}), 15.5f, W - 80 - (cw > 0 ? cw + 20 : 0));
        pd->AddText(font, 15.5f, {L + 68, y + 18}, TC(255, 255, 255, 235), text.c_str());
        if (cw > 0) pd->AddText(font, 14.0f, {R - 16 - cw, y + 19}, grey, m_continueCount.c_str());
        y += 54 + 12;
    }

    // ---- the user's phones: a heading with "+ Add" (this computer's code, for a phone to scan:
    // no need to open a file and Settings first); those that are on, their files (in Files).
    // None on: one card that says how.
    {
        auto openAdd = [&] {
            m_addPhoneOpen = true;
            m_addPhoneSeen = m_home.phones.size();
            out.phoneAddOpened = true;
            if (!m_remoteOn) {   // (the code needs the remote link on: turned on here)
                m_remoteOn = true;
                if (m_remoteToken.empty()) m_remoteToken = newRemoteToken();
                saveRemote();
                out.remoteChanged = true;
            }
            std::fprintf(stderr, "[home] add a phone: the code shown (remote link %s)\n", out.remoteChanged ? "turned on" : "on");
            poke();
        };
        y += 4.0f;
        bold(pd, 21.0f, {L, y}, TC(255, 255, 255, 240), T("iPhone and iPad"));
        if (!m_home.phones.empty() || !m_home.phonesOff.empty()) {
            const char* add = T("Add");
            const float aw = 14 + 12 + 6 + font->CalcTextSizeA(15.0f, FLT_MAX, 0, add).x + 14, ah = 32;
            const ImVec2 aa{R - aw, y - 4}, ab{R, y - 4 + ah};
            ImGui::SetCursorScreenPos(aa);
            if (ImGui::InvisibleButton("##addphone", {aw, ah})) openAdd();
            const bool h = ImGui::IsItemHovered();
            if (h) ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
            pd->AddRectFilled(aa, ab, h ? TC(20, 66, 64, 255) : TC(14, 46, 45, 255), ah * 0.5f);
            const ImVec2 pc{aa.x + 14 + 6, aa.y + ah * 0.5f};
            pd->AddLine({pc.x - 6, pc.y}, {pc.x + 6, pc.y}, teal, 2.0f);
            pd->AddLine({pc.x, pc.y - 6}, {pc.x, pc.y + 6}, teal, 2.0f);
            pd->AddText(font, 15.0f, {aa.x + 14 + 12 + 6, aa.y + (ah - 15.0f) * 0.5f - 1}, teal, add);
        }
        y += 38.0f;
        if (m_home.phones.empty() && m_home.phonesOff.empty()) {
            const ImVec2 r0{L, y}, r1{R, y + 62};
            ImGui::SetCursorScreenPos(r0);
            if (ImGui::InvisibleButton("##addphonecard", {W, 62})) openAdd();
            const bool h = ImGui::IsItemHovered();
            if (h) ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
            pd->AddRectFilled(r0, r1, h ? cardHi : card, 16.0f);
            const ImVec2 ic{L + 14 + 20, y + 31};
            pd->AddRectFilled({ic.x - 20, ic.y - 20}, {ic.x + 20, ic.y + 20}, TC(14, 46, 45, 255), 11.0f);
            pd->AddLine({ic.x - 7, ic.y}, {ic.x + 7, ic.y}, teal, 2.0f);
            pd->AddLine({ic.x, ic.y - 7}, {ic.x, ic.y + 7}, teal, 2.0f);
            bold(pd, 16.0f, {L + 68, y + 12}, TC(255, 255, 255, 240), fit(T("Connect an iPhone or iPad..."), 16.0f, W - 110).c_str());
            pd->AddText(font, 13.5f, {L + 68, y + 34}, grey,
                        fit(T("Its videos here, this computer's on the phone, the phone as the remote"), 13.5f, W - 110).c_str());
            const ImVec2 cv{R - 22, y + 31};
            pd->AddLine({cv.x - 4, cv.y - 6}, {cv.x + 2, cv.y}, grey, 2.0f);
            pd->AddLine({cv.x + 2, cv.y}, {cv.x - 4, cv.y + 6}, grey, 2.0f);
            y += 62 + 10;
        }
        // each phone: on, its files (in Files); off, greyed. Its "x" forgets it (asked first).
        const size_t nOn = m_home.phones.size();
        for (size_t i = 0; i < nOn + m_home.phonesOff.size(); ++i) {
            const bool on = i < nOn;
            const auto& [id, name] = on ? m_home.phones[i] : m_home.phonesOff[i - nOn];
            const ImVec2 r0{L, y}, r1{R, y + 62};
            const ImVec2 xc{R - 30, y + 31};
            ImGui::PushID(int(i) + 300);
            ImGui::SetCursorScreenPos({xc.x - 18, xc.y - 18});
            const bool xClick = ImGui::InvisibleButton("##forgetphone", {36, 36});
            const bool xHov = ImGui::IsItemHovered();
            ImGui::SetCursorScreenPos(r0);
            ImGui::SetNextItemAllowOverlap();
            const bool cardClick = ImGui::InvisibleButton("##phonecard", {W - 56, 62});
            const bool h = ImGui::IsItemHovered() && on;
            ImGui::PopID();
            if (xClick) {
                m_forgetPhoneId = id;
                m_forgetPhoneName = name;
                std::fprintf(stderr, "[home] forget %s? asked\n", name.c_str());
            } else if (cardClick && on) {
                m_netOpen = true;
                m_netPath.clear();
                m_netServer.clear();
                m_phone = id;
                m_phoneTab = 0;
                m_phoneTree.clear();
                m_phoneOpen.clear();
                m_phoneAsking = false;
                poke();
            }
            if (h || xHov) ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
            pd->AddRectFilled(r0, r1, h ? cardHi : card, 16.0f);
            const ImVec2 ic{L + 14 + 20, y + 31};
            const ImU32 ink = on ? teal : grey;
            pd->AddRectFilled({ic.x - 20, ic.y - 20}, {ic.x + 20, ic.y + 20}, on ? TC(14, 46, 45, 255) : TC(255, 255, 255, 18), 11.0f);
            pd->AddRect({ic.x - 6, ic.y - 10}, {ic.x + 6, ic.y + 10}, ink, 3.0f, 0, 1.8f);
            pd->AddLine({ic.x - 2, ic.y + 6.5f}, {ic.x + 2, ic.y + 6.5f}, ink, 1.8f);
            bold(pd, 16.0f, {L + 68, y + 12}, on ? TC(255, 255, 255, 240) : grey, fit(name, 16.0f, W - 130).c_str());
            pd->AddText(font, 13.5f, {L + 68, y + 34}, grey, on ? T("Its videos and music") : T("Off"));
            pd->AddCircleFilled(xc, 15.0f, xHov ? TC(255, 255, 255, 40) : TC(255, 255, 255, 16), 28);
            pd->AddLine({xc.x - 5, xc.y - 5}, {xc.x + 5, xc.y + 5}, grey, 1.8f);
            pd->AddLine({xc.x - 5, xc.y + 5}, {xc.x + 5, xc.y - 5}, grey, 1.8f);
            if (xHov) ImGui::SetTooltip("%s", T("Forget This Phone"));
            y += 62 + 10;
        }
        y += 6;
    }

    // ---- the recent files
    bool anyRow = false;
    for (size_t i = 0; i < items.size(); ++i) {
        if (int(i) == m_home.hero) continue;
        if (!anyRow) {
            y += 6;
            bold(pd, 21.0f, {L, y}, TC(255, 255, 255, 240), T("Recent"));
            y += 40;
            anyRow = true;
        }
        const HomeItem& it = items[i];
        constexpr float kRowH = 68.0f, kThumbW = 86.0f, kThumbH = 50.0f;
        const ImVec2 r0{L - 8, y}, r1{R + 8, y + kRowH};
        ImGui::PushID(int(i) + 600);
        ImGui::SetCursorScreenPos(r0);
        if (ImGui::InvisibleButton("##recent", {r1.x - r0.x, kRowH})) play(it);
        const bool h = ImGui::IsItemHovered();
        if (ImGui::BeginPopupContextItem("##recentmenu")) {
            if (ImGui::MenuItem(T("Remove from Recent"))) {
                if (it.device.empty()) {
                    out.forgetRecent = it.path;
                } else {
                    out.forgetRemoteId = it.device;
                    out.forgetRemoteKey = it.file.key;
                }
            }
            ImGui::EndPopup();
        }
        ImGui::PopID();
        if (h) {
            ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
            pd->AddRectFilled(r0, r1, TC(255, 255, 255, 16), 12.0f);
        }
        const ImVec2 pa{L, y + (kRowH - kThumbH) * 0.5f}, pb{L + kThumbW, pa.y + kThumbH};
        picture(pd, it, pa, pb, 9.0f, 0);
        phoneMark(pd, it, {pb.x + 2, pb.y + 2});
        if (it.progress > 0) {
            pd->PushClipRect(pa, pb, true);
            pd->AddRectFilled({pa.x, pb.y - 3.5f}, pb, TC(0, 0, 0, 140));
            pd->AddRectFilled({pa.x, pb.y - 3.5f}, {pa.x + kThumbW * std::min(1.0f, it.progress), pb.y}, teal);
            pd->PopClipRect();
        }
        const float tx = pb.x + 14;
        pd->AddText(font, 16.0f, {tx, y + 15}, TC(255, 255, 255, h ? 250 : 230), fit(it.title, 16.0f, R - tx).c_str());
        if (!it.meta.empty()) pd->AddText(font, 13.5f, {tx, y + 38}, grey, fit(it.meta, 13.5f, R - tx).c_str());
        y += kRowH;
    }
    // "Clear Recent"
    if (!items.empty()) {
        const char* clearLabel = T("Clear Recent");
        const ImVec2 cs = font->CalcTextSizeA(14.0f, FLT_MAX, 0, clearLabel);
        const ImVec2 cpos{c.x - cs.x * 0.5f, y + 18};
        ImGui::SetCursorScreenPos({cpos.x - 8, cpos.y - 5});
        if (ImGui::InvisibleButton("##clearRecent", {cs.x + 16, cs.y + 10})) {
            out.clearRecent = true;
            out.clearRecentEverywhere = true;   // (one list: the phones' too)
        }
        const bool ch = ImGui::IsItemHovered();
        if (ch) ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
        pd->AddText(font, 14.0f, cpos, TC(255, 255, 255, ch ? 200 : 100), clearLabel);
        y += 50;
    }
    ImGui::SetCursorScreenPos({0, y});
    ImGui::Dummy({1, 8});
    ImGui::EndChild();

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
    dl->PushClipRect({x0, 0}, {x1 - 70.0f, 90}, true);   // (the "x" at the right)
    dl->AddText(ImGui::GetFont(), 17.0f, {x0 + 24, 20}, raw(1, 0.92f * a), st.title.c_str());
    dl->PopClipRect();
}

// The "x" at the top right of the video (under the title bar; left of the side panel): what
// plays stops and the home screen comes back, its place kept for "Continue". Fades with the
// controls, as on the iPhone.
void Overlay::drawCloseButton(OverlayActions& out) {
    const ImVec2 size = ImGui::GetIO().DisplaySize;
    const float x1 = size.x - m_panelVisibleW;
    if (x1 - m_leftVisibleW < 120.0f) return;
    const float r = 15.0f;
    const ImVec2 c{x1 - 18.0f - r, topInset() + 14.0f + r};
    const ImVec2 p0{c.x - r - 4, c.y - r - 4}, p1{c.x + r + 4, c.y + r + 4};
    ImGui::SetNextWindowPos(p0);
    ImGui::SetNextWindowSize({p1.x - p0.x, p1.y - p0.y});
    ImGui::Begin("##closefile", nullptr, ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoBackground | ImGuiWindowFlags_NoMove |
                 ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoFocusOnAppearing | ImGuiWindowFlags_NoNav);
    ImGui::SetCursorScreenPos(p0);
    const bool clicked = ImGui::InvisibleButton("##x", {p1.x - p0.x, p1.y - p0.y});
    const bool hov = ImGui::IsItemHovered(), held = ImGui::IsItemActive();
    if (hov) {
        m_hoveringPanel = true;   // (the controls stay while the mouse is on it)
        tooltip("%s", T("Close"));
    }
    ImGui::End();
    ImDrawList* dl = ImGui::GetForegroundDrawList();
    const float a = m_alpha;
    // (over the video: real black and white, as the title bar's)
    dl->AddCircleFilled(c, r, ImGui::GetColorU32(ImVec4(held ? 0.35f : hov ? 0.25f : 0.0f, held ? 0.35f : hov ? 0.25f : 0.0f,
                                                         held ? 0.35f : hov ? 0.25f : 0.0f, (hov ? 0.85f : 0.55f) * a)), 32);
    const ImU32 ink = ImGui::GetColorU32(ImVec4(1, 1, 1, 0.95f * a));
    const float k = 5.5f;
    dl->AddLine({c.x - k, c.y - k}, {c.x + k, c.y + k}, ink, 1.8f);
    dl->AddLine({c.x - k, c.y + k}, {c.x + k, c.y - k}, ink, 1.8f);
    if (clicked) out.closeFile = true;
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

// A phone's "x" on the home screen: forgotten here once confirmed (its link to this computer
// ends; to have it again, the phone scans this computer's code once more).
void Overlay::drawForgetPhoneDialog(OverlayActions& out) {
    const ImVec2 size = ImGui::GetIO().DisplaySize;
    ImGui::SetNextWindowPos({0, 0});
    ImGui::SetNextWindowSize(size);
    ImGui::PushStyleColor(ImGuiCol_WindowBg, TV(0, 0, 0, 0.45f));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 0.0f);
    ImGui::Begin("##forgetphone_dim", nullptr, ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove |
                 ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoFocusOnAppearing);
    ImGui::End();
    ImGui::PopStyleVar();
    ImGui::PopStyleColor();
    const ImVec2 dlg{std::min(420.0f, size.x - 40.0f), 168.0f};
    ImGui::SetNextWindowPos({(size.x - dlg.x) * 0.5f, (size.y - dlg.y) * 0.5f});
    ImGui::SetNextWindowSize(dlg);
    ImGui::SetNextWindowFocus();
    ImGui::PushStyleColor(ImGuiCol_WindowBg, TV(0.10f, 0.10f, 0.12f, 0.97f));
    ImGui::PushStyleColor(ImGuiCol_Border, TV(1, 1, 1, 0.10f));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 1.0f);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 14.0f);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, {22, 20});
    ImGui::Begin("##forgetphone", nullptr, ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings);
    m_hoveringPanel = true;
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const std::string title = TF("Forget {}?", {m_forgetPhoneName});
    dl->AddText(ImGui::GetFont(), 18.0f, ImGui::GetCursorScreenPos(), TC(255, 255, 255, 245), title.c_str());
    ImGui::Dummy({0, 30});
    ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + dlg.x - 44);
    ImGui::TextColored(TV(1, 1, 1, 0.65f), "%s", T("To connect it again, scan this computer's code with the phone once more."));
    ImGui::PopTextWrapPos();
    ImGui::SetCursorPos({dlg.x - 22 - 100 - 10 - 150, dlg.y - 20 - 32});
    const ImVec2 bsz{100, 32};
    ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, 16.0f);
    ImGui::PushStyleColor(ImGuiCol_Button, TV(1, 1, 1, 0.08f));
    ImGui::PushStyleColor(ImGuiCol_ButtonHovered, TV(1, 1, 1, 0.14f));
    ImGui::PushStyleColor(ImGuiCol_ButtonActive, TV(1, 1, 1, 0.20f));
    bool done = ImGui::Button(T("Cancel"), bsz) || ImGui::IsKeyPressed(ImGuiKey_Escape);
    ImGui::PopStyleColor(3);
    ImGui::SameLine(0, 10);
    ImGui::PushStyleColor(ImGuiCol_Button, TV(0.75f, 0.22f, 0.22f, 1.0f));
    ImGui::PushStyleColor(ImGuiCol_ButtonHovered, TV(0.85f, 0.28f, 0.28f, 1.0f));
    ImGui::PushStyleColor(ImGuiCol_ButtonActive, TV(0.65f, 0.18f, 0.18f, 1.0f));
    ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1, 1, 1, 1));
    if (ImGui::Button(T("Forget This Phone"), {150, 32})) {
        std::fprintf(stderr, "[home] forgot %s (%s)\n", m_forgetPhoneName.c_str(), m_forgetPhoneId.substr(0, 8).c_str());
        out.phoneForget = m_forgetPhoneId;
        done = true;
    }
    ImGui::PopStyleColor(4);
    ImGui::PopStyleVar();
    ImGui::End();
    ImGui::PopStyleVar(3);
    ImGui::PopStyleColor(2);
    if (done) m_forgetPhoneId.clear();
}

// The home screen's "Add": this computer's code, large, for the phone to scan (in Tolga Player
// there: Add; or with the camera). Closes by itself when one more phone comes on.
void Overlay::drawAddPhoneDialog(OverlayActions& out) {
    (void)out;
    if (m_home.phones.size() > m_addPhoneSeen) {
        std::fprintf(stderr, "[home] add a phone: one more is on, the code closed\n");
        m_addPhoneOpen = false;
        return;
    }
    const ImVec2 size = ImGui::GetIO().DisplaySize;
    ImGui::SetNextWindowPos({0, 0});
    ImGui::SetNextWindowSize(size);
    ImGui::PushStyleColor(ImGuiCol_WindowBg, TV(0, 0, 0, 0.55f));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 0.0f);
    ImGui::Begin("##addphone_dim", nullptr, ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove |
                 ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoFocusOnAppearing);
    const bool outside = ImGui::IsWindowHovered() && ImGui::IsMouseClicked(0);
    ImGui::End();
    ImGui::PopStyleVar();
    ImGui::PopStyleColor();

    const float side = std::min(260.0f, size.y - 300.0f);
    const ImVec2 dlg{std::min(440.0f, size.x - 40.0f), side + 230.0f};
    const ImVec2 d0{(size.x - dlg.x) * 0.5f, (size.y - dlg.y) * 0.5f};
    ImGui::SetNextWindowPos(d0);
    ImGui::SetNextWindowSize(dlg);
    ImGui::SetNextWindowFocus();
    ImGui::PushStyleColor(ImGuiCol_WindowBg, TV(0.10f, 0.10f, 0.12f, 0.97f));
    ImGui::PushStyleColor(ImGuiCol_Border, TV(1, 1, 1, 0.10f));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 1.0f);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 16.0f);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, {24, 22});
    ImGui::Begin("##addphone", nullptr, ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings);
    m_hoveringPanel = true;
    ImDrawList* dl = ImGui::GetWindowDrawList();
    ImFont* font = ImGui::GetFont();
    const float inner = dlg.x - 48;
    const char* title = T("Connect an iPhone or iPad");
    const ImVec2 ts = font->CalcTextSizeA(20.0f, FLT_MAX, 0, title);
    const ImVec2 p = ImGui::GetCursorScreenPos();
    dl->AddText(font, 20.0f, {p.x + (inner - ts.x) * 0.5f, p.y}, TC(255, 255, 255, 245), title);
    dl->AddText(font, 20.0f, {p.x + (inner - ts.x) * 0.5f + 0.6f, p.y}, TC(255, 255, 255, 245), title);
    ImGui::Dummy({inner, 36});
    const ImVec2 q0{p.x + (inner - side) * 0.5f, ImGui::GetCursorScreenPos().y};
    if (!m_remoteProblem.empty() || m_qrSize <= 0) {
        // (no code yet: the link is starting, or can't)
        dl->AddRectFilled(q0, {q0.x + side, q0.y + side}, TC(255, 255, 255, 14), 14.0f);
        const std::string why = m_remoteProblem.empty() ? std::string(T("Preparing...")) : std::string(T(m_remoteProblem.c_str()));
        ImGui::SetCursorScreenPos({q0.x + 16, q0.y + side * 0.5f - 20});
        ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + side - 32);
        ImGui::TextColored(TV(1, 1, 1, 0.7f), "%s", why.c_str());
        ImGui::PopTextWrapPos();
    } else {
        // black on white with its quiet border (as in Settings > Phone Remote)
        dl->AddRectFilled(q0, {q0.x + side, q0.y + side}, IM_COL32(255, 255, 255, 255), 14.0f);
        const float cell = std::floor(side / float(m_qrSize + 8) * 4.0f) / 4.0f;
        const float o = (side - cell * m_qrSize) * 0.5f;
        for (int yy = 0; yy < m_qrSize; ++yy)
            for (int xx = 0; xx < m_qrSize; ++xx)
                if (m_qr[size_t(yy * m_qrSize + xx)])
                    dl->AddRectFilled({q0.x + o + xx * cell, q0.y + o + yy * cell}, {q0.x + o + (xx + 1) * cell, q0.y + o + (yy + 1) * cell},
                                      IM_COL32(0, 0, 0, 255));
    }
    ImGui::SetCursorScreenPos({p.x, q0.y + side + 16});
    ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + inner);
    ImGui::TextColored(TV(1, 1, 1, 0.75f), "%s",
                       T("Open Tolga Player on the phone, tap Connect to a Computer (or Add), and point the camera at this code. "
                         "The phone has to be on the same network as this computer."));
    ImGui::PopTextWrapPos();
    ImGui::Dummy({0, 10});
    const ImVec2 bsz{110, 32};
    ImGui::SetCursorPosX((dlg.x - bsz.x) * 0.5f);
    ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, 16.0f);
    ImGui::PushStyleColor(ImGuiCol_Button, TV(1, 1, 1, 0.08f));
    ImGui::PushStyleColor(ImGuiCol_ButtonHovered, TV(1, 1, 1, 0.14f));
    ImGui::PushStyleColor(ImGuiCol_ButtonActive, TV(1, 1, 1, 0.20f));
    if (ImGui::Button(T("Close"), bsz) || ImGui::IsKeyPressed(ImGuiKey_Escape) || outside) m_addPhoneOpen = false;
    ImGui::PopStyleColor(3);
    ImGui::PopStyleVar();
    ImGui::End();
    ImGui::PopStyleVar(3);
    ImGui::PopStyleColor(2);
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
    ImGui::PushStyleColor(ImGuiCol_WindowBg, TV(0, 0, 0, 0.55f));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 0.0f);
    ImGui::Begin("##net_dim", nullptr, ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove |
                 ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoFocusOnAppearing);
    const bool clickedOutside = ImGui::IsWindowHovered() && ImGui::IsMouseClicked(0);
    ImGui::End();
    ImGui::PopStyleVar();
    ImGui::PopStyleColor();

    const ImVec2 dlg{std::min(640.0f, size.x - 40.0f), std::min(560.0f, size.y - 60.0f)};
    const ImVec2 d0{(size.x - dlg.x) * 0.5f, (size.y - dlg.y) * 0.5f};
    ImGui::SetNextWindowPos(d0);
    ImGui::SetNextWindowSize(dlg);
    ImGui::PushStyleColor(ImGuiCol_WindowBg, TV(0.105f, 0.105f, 0.12f, 1.0f));
    ImGui::PushStyleColor(ImGuiCol_Border, TV(1, 1, 1, 0.10f));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 1.0f);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, {22, 20});
    ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 18.0f);
    ImGui::Begin("##net", nullptr, ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings);
    m_hoveringPanel = true;
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const float inner = dlg.x - 44;
    const ImU32 white = TC(255, 255, 255, 235), dim = TC(255, 255, 255, 120);
    const float rowH = 50.0f;
    const ImU32 teal = TC(43, 212, 205, 255), tile = TC(14, 46, 45, 255);

    // a list row: a tile with its icon (0 folder, 1 video, 2 server, 3 phone, 4 song), the name
    // and a dim second line under it, something dim on the right
    auto row = [&](const char* id, int icon, const std::string& name, const std::string& right, const std::string& sub = std::string()) {
        const ImVec2 a = ImGui::GetCursorScreenPos();
        const float w = ImGui::GetContentRegionAvail().x;
        const float h = sub.empty() ? rowH : rowH + 6;
        const bool clicked = ImGui::InvisibleButton(id, {w, h});
        const bool hov = ImGui::IsItemHovered();
        ImDrawList* d = ImGui::GetWindowDrawList();
        if (hov) {
            d->AddRectFilled(a, {a.x + w, a.y + h}, TC(255, 255, 255, 14), 10.0f);
            ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
        }
        const ImVec2 c{a.x + 8 + 18, a.y + h * 0.5f};
        d->AddRectFilled({c.x - 18, c.y - 18}, {c.x + 18, c.y + 18}, tile, 9.0f);
        if (icon == 0) {         // a folder
            iconFolder(d, c, 17, teal, false);
        } else if (icon == 1) {  // a video
            d->AddTriangleFilled({c.x - 4, c.y - 7}, {c.x - 4, c.y + 7}, {c.x + 7, c.y}, teal);
        } else if (icon == 3) {  // a phone
            d->AddRect({c.x - 5.5f, c.y - 9}, {c.x + 5.5f, c.y + 9}, teal, 2.5f, 0, 1.6f);
            d->AddLine({c.x - 1.5f, c.y + 6}, {c.x + 1.5f, c.y + 6}, teal, 1.5f);
        } else if (icon == 4) {  // a song
            d->AddLine({c.x + 3, c.y - 7}, {c.x + 3, c.y + 4}, teal, 1.7f);
            d->AddLine({c.x + 3, c.y - 7}, {c.x + 8, c.y - 5}, teal, 1.7f);
            d->AddCircleFilled({c.x, c.y + 4}, 3.3f, teal, 12);
        } else {                 // a server
            d->AddRect({c.x - 8, c.y - 7}, {c.x + 8, c.y + 7}, teal, 2.5f, 0, 1.6f);
            d->AddLine({c.x - 5, c.y - 2}, {c.x + 5, c.y - 2}, teal, 1.5f);
            d->AddLine({c.x - 5, c.y + 3}, {c.x + 5, c.y + 3}, teal, 1.5f);
        }
        ImFont* f = ImGui::GetFont();
        const ImVec2 rs = f->CalcTextSizeA(13.5f, FLT_MAX, 0, right.c_str());
        const float tx = a.x + 8 + 36 + 14, tr = a.x + w - (right.empty() ? 10 : rs.x + 24);
        d->PushClipRect({tx, a.y}, {tr, a.y + h}, true);
        if (sub.empty()) {
            d->AddText(f, 15.0f, {tx, a.y + (h - 15.0f) * 0.5f - 1}, white, name.c_str());
        } else {
            d->AddText(f, 15.0f, {tx, a.y + h * 0.5f - 18}, white, name.c_str());
            d->AddText(f, 13.0f, {tx, a.y + h * 0.5f + 2}, dim, sub.c_str());
        }
        d->PopClipRect();
        if (!right.empty()) d->AddText(f, 13.5f, {a.x + w - rs.x - 12, a.y + (h - 13.5f) * 0.5f}, dim, right.c_str());
        return clicked;
    };

    // ---- header: title (or back + the folder's name), close on the right
    const ImVec2 h0 = ImGui::GetCursorScreenPos();
    float titleX = h0.x;
    // (a phone's page: its name, and back to the list)
    std::string phoneName;
    for (const LinkComputer& ph : m_net.phones)
        if (ph.id == m_phone) phoneName = ph.name;
    if (!m_phone.empty() && phoneName.empty()) m_phone.clear();   // (forgotten)
    if (!m_netServer.empty() || !m_phone.empty()) {
        ImGui::SetCursorScreenPos(h0);
        if (ImGui::InvisibleButton("##netback", {28, 28})) {
            if (!m_phone.empty()) {
                m_phone.clear();
            } else {
                if (!m_netPath.empty()) m_netPath.pop_back();
                if (m_netPath.empty()) m_netServer.clear();
                else { out.netServer = m_netServer; out.netObject = m_netPath.back().first; }
            }
        }
        const bool hov = ImGui::IsItemHovered();
        dl->AddRectFilled(h0, {h0.x + 28, h0.y + 28}, TC(255, 255, 255, hov ? 34 : 18), 14.0f);
        dl->AddLine({h0.x + 16, h0.y + 8}, {h0.x + 10, h0.y + 14}, white, 1.8f);
        dl->AddLine({h0.x + 10, h0.y + 14}, {h0.x + 16, h0.y + 20}, white, 1.8f);
        titleX += 40;
    }
    const std::string title = !m_phone.empty() ? phoneName
                            : m_netServer.empty() || m_netPath.empty() ? std::string(T("Files")) : m_netPath.back().second;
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

    if (!m_phone.empty()) {
        // ---- a phone's files: Tolga's own, the videos in Photos, the songs in Music
        const LinkLibrary& lib = m_net.phoneLibrary;
        // (shown in this order: its recent files, its folders, Photos, Music)
        const char* tabs[4] = {T("Recent"), T("Files"), T("Photos"), T("Music")};
        static const int tabOf[4] = {0, 3, 1, 2};
        {   // a segmented control: the four side by side
            const ImVec2 s0 = ImGui::GetCursorScreenPos();
            float segW = 0;
            for (const char* t : tabs) segW = std::max(segW, ImGui::CalcTextSize(t).x + 36);
            const float sh = 34;
            dl->AddRectFilled(s0, {s0.x + segW * 4 + 6, s0.y + sh}, TC(255, 255, 255, 16), 10.0f);
            for (int i = 0; i < 4; ++i) {
                const ImVec2 a{s0.x + 3 + segW * i, s0.y + 3}, b{a.x + segW, s0.y + sh - 3};
                ImGui::SetCursorScreenPos(a);
                ImGui::PushID(i);
                if (ImGui::InvisibleButton("##ptab", {segW, sh - 6})) {
                    m_phoneTab = tabOf[i];
                    if (m_phoneTab == 3) {   // (its folders: listed again, from the top; the open ones stay open)
                        m_phoneTree.clear();
                        m_phoneAsking = false;
                    }
                }
                ImGui::PopID();
                const bool on = m_phoneTab == tabOf[i], hov = ImGui::IsItemHovered();
                if (on) dl->AddRectFilled(a, b, TC(255, 255, 255, 40), 8.0f);
                else if (hov) dl->AddRectFilled(a, b, TC(255, 255, 255, 14), 8.0f);
                const ImVec2 ts = ImGui::CalcTextSize(tabs[i]);
                dl->AddText({(a.x + b.x - ts.x) * 0.5f, (a.y + b.y - ts.y) * 0.5f}, on ? white : dim, tabs[i]);
                if (hov) ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
            }
            ImGui::SetCursorScreenPos({s0.x, s0.y + sh + 10});
        }
        {   // what the tab shows, and that it is the phone's (not this computer's)
            std::string phone = "iPhone";
            for (const LinkComputer& ph : m_net.phones)
                if (ph.id == m_phone) phone = ph.name;
            const std::string what = m_phoneTab == 1 ? TF("The videos in Photos on {}.", {phone})
                                   : m_phoneTab == 2 ? TF("The songs in the Music app on {}.", {phone})
                                   : m_phoneTab == 3 ? TF("The folders Tolga Player can open on {}.", {phone})
                                                     : TF("The files opened lately in Tolga Player on {}.", {phone});
            ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + inner - 10);
            ImGui::TextDisabled("%s %s", what.c_str(), T("They play here, streamed from it."));
            ImGui::PopTextWrapPos();
            ImGui::Dummy({0, 6});
        }
        const std::vector<LinkFile>& files = m_phoneTab == 1 ? lib.photos : m_phoneTab == 2 ? lib.music : lib.recent;
        ImGui::BeginChild("##phonefiles", {inner, ImGui::GetContentRegionAvail().y}, ImGuiChildFlags_None);
        auto length = [](double d) {
            if (!(d > 0)) return std::string();
            const long t = long(d + 0.5);
            char b[32];
            if (t >= 3600) std::snprintf(b, sizeof b, "%ld:%02ld:%02ld", t / 3600, t / 60 % 60, t % 60);
            else std::snprintf(b, sizeof b, "%ld:%02ld", t / 60, t % 60);
            return std::string(b);
        };
        if (!m_net.phoneState.ok) {
            ImGui::Dummy({0, 8});
            ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + inner - 10);
            ImGui::TextDisabled("%s", T("Open Tolga Player on the phone: it shares its files while it is on the screen."));
            ImGui::PopTextWrapPos();
        } else if (m_phoneTab == 3) {
            // ---- its folders as a tree: Tolga's own (Files > On My iPhone > Tolga) and the ones
            // opened in it; a folder opens in place (its listing asked of the phone once)
            const LinkFolder& fo = m_net.phoneFolder;
            if (m_phoneAsking && fo.id == m_phone && fo.done && fo.key == m_phoneAsked) {
                m_phoneTree[fo.key] = fo.ok ? fo.entries : std::vector<LinkFolder::Entry>{};
                m_phoneAsking = false;
            }
            if (!m_phoneAsking) {   // (the next listing it needs: the top, then each folder opened)
                std::string next = "-";
                if (!m_phoneTree.count("")) next.clear();
                else
                    for (const std::string& k : m_phoneOpen)
                        if (!m_phoneTree.count(k)) {
                            next = k;
                            break;
                        }
                if (next != "-") {
                    out.phoneBrowse = next.empty() ? "/" : next;
                    m_phoneAsked = next;
                    m_phoneAsking = true;
                }
            }
            const auto top = m_phoneTree.find("");
            if (top == m_phoneTree.end()) {
                ImGui::Dummy({0, 8});
                ImGui::TextDisabled("%s", T("Loading..."));
            } else if (top->second.empty()) {
                ImGui::Dummy({0, 8});
                ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + inner - 10);
                ImGui::TextDisabled("%s", T("No folders shared. Put films in Files > On My iPhone > Tolga, or open a folder in Tolga Player on the phone."));
                ImGui::PopTextWrapPos();
            } else {
                int n = 0;
                // a folder's rows, indented by its depth; a folder: open or closed (its arrow)
                std::function<void(const std::string&, int)> rows = [&](const std::string& key, int depth) {
                    const auto it = m_phoneTree.find(key);
                    if (it == m_phoneTree.end()) {
                        ImGui::Indent(float(depth) * 26.0f);
                        ImGui::TextDisabled("%s", T("Loading..."));
                        ImGui::Unindent(float(depth) * 26.0f);
                        return;
                    }
                    if (it->second.empty() && depth > 0) {
                        ImGui::Indent(float(depth) * 26.0f + 12.0f);
                        ImGui::TextDisabled("%s", T("No videos or music in this folder."));
                        ImGui::Unindent(float(depth) * 26.0f + 12.0f);
                        return;
                    }
                    for (const LinkFolder::Entry& e : it->second) {
                        ImGui::PushID(++n + 5000);
                        if (depth > 0) ImGui::Indent(float(depth) * 26.0f);
                        if (e.dir) {
                            // (a top folder's name can carry where it is: "Downloads\niCloud Drive")
                            const size_t nl = e.name.find('\n');
                            const std::string name = e.name.substr(0, nl), where = nl == std::string::npos ? "" : e.name.substr(nl + 1);
                            const bool open = m_phoneOpen.count(e.key) > 0;
                            if (row("##pdir", 0, name, "", where)) {
                                if (open) m_phoneOpen.erase(e.key);
                                else m_phoneOpen.insert(e.key);
                            }
                            // its arrow: right closed, down open
                            const ImVec2 r1 = ImGui::GetItemRectMax(), r0 = ImGui::GetItemRectMin();
                            const ImVec2 ac{r1.x - 20, (r0.y + r1.y) * 0.5f};
                            ImDrawList* d = ImGui::GetWindowDrawList();
                            if (open) {
                                d->AddLine({ac.x - 5, ac.y - 2.5f}, {ac.x, ac.y + 2.5f}, dim, 1.6f);
                                d->AddLine({ac.x, ac.y + 2.5f}, {ac.x + 5, ac.y - 2.5f}, dim, 1.6f);
                            } else {
                                d->AddLine({ac.x - 2.5f, ac.y - 5}, {ac.x + 2.5f, ac.y}, dim, 1.6f);
                                d->AddLine({ac.x + 2.5f, ac.y}, {ac.x - 2.5f, ac.y + 5}, dim, 1.6f);
                            }
                        } else {
                            const CleanTitle c = cleanTitle(e.name);
                            const std::string name = c.season > 0 ? c.title + " · " + TF("Season {0}, Episode {1}", {std::to_string(c.season), std::to_string(c.episode)})
                                                     : c.year > 0 ? c.title + " (" + std::to_string(c.year) + ")" : c.title;
                            if (row("##pfile", e.kind == 2 ? 4 : 1, name, "", e.name)) {
                                out.phonePlay = LinkFile{};
                                out.phonePlay.key = e.key;
                                out.phonePlay.name = e.name;
                                out.phonePlay.title = name;
                                out.phonePlayFrom = m_phone;
                                m_netOpen = false;
                            }
                        }
                        if (depth > 0) ImGui::Unindent(float(depth) * 26.0f);
                        ImGui::PopID();
                        if (e.dir && m_phoneOpen.count(e.key)) rows(e.key, depth + 1);
                    }
                };
                rows("", 0);
            }
        } else if (!lib.ok) {
            ImGui::Dummy({0, 8});
            ImGui::TextDisabled("%s", T("Loading..."));
        } else if (files.empty()) {
            ImGui::Dummy({0, 8});
            ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + inner - 10);
            ImGui::TextDisabled("%s", m_phoneTab == 1 ? T("No videos here. If Photos has some, allow Tolga Player on the phone: Settings > Privacy & Security > Photos.")
                                    : m_phoneTab == 2 ? T("No songs here. Songs from Apple Music can't be played outside the Music app; your own (synced, bought) can. Allow Tolga Player on the phone: Settings > Privacy & Security > Media & Apple Music.")
                                                      : T("Nothing opened in Tolga Player on the phone yet."));
            ImGui::PopTextWrapPos();
        }
        std::vector<std::string> seen;   // (the same file twice in a list: once)
        for (size_t i = 0; i < files.size() && m_net.phoneState.ok && m_phoneTab != 3; ++i) {
            const LinkFile& f = files[i];
            if (std::find(seen.begin(), seen.end(), f.key) != seen.end()) continue;
            seen.push_back(f.key);
            const std::string plain = f.name.substr(0, f.name.find_last_of('.'));
            std::string name, sub, right = length(f.dur);
            if (m_phoneTab == 1) {        // a video in Photos: its name, when it was taken
                name = plain;
                sub = f.title;
            } else if (m_phoneTab == 2) { // a song: its title, the artist
                name = f.title.empty() ? plain : f.title;
                sub = f.sub;
            } else {                      // Tolga's: the clean title, how far it was watched
                const CleanTitle c = cleanTitle(f.name);
                name = c.season > 0 ? c.title + " · " + TF("Season {0}, Episode {1}", {std::to_string(c.season), std::to_string(c.episode)})
                       : c.year > 0 ? c.title + " (" + std::to_string(c.year) + ")" : c.title;
                if (f.pos > 0) sub = TF("Continue: {}", {length(f.pos)});
            }
            ImGui::PushID(int(i));
            if (row("##pf", m_phoneTab == 2 || mediaKind(f.name) == 2 ? 4 : 1, name, right, sub)) {
                out.phonePlay = f;
                out.phonePlay.title = name;
                out.phonePlayFrom = m_phone;
                m_netOpen = false;
            }
            ImGui::PopID();
        }
        if (m_net.phoneState.ok) {
            ImGui::Dummy({0, 10});
        }
        ImGui::EndChild();
    } else if (m_netServer.empty()) {
        // ---- this computer: a file, an address (the one playing goes on until then)
        label(T("This Computer"));
        ImGui::Dummy({0, 4});
        {
            const ImVec2 bp = ImGui::GetCursorScreenPos();
            if (pillButton(T("Open File..."), bp, 30.0f)) {
                out.openFile = true;
                m_netOpen = false;
            }
            const float w1 = ImGui::CalcTextSize(T("Open File...")).x + 40 + 10;
            if (pillButton(T("Open URL..."), {bp.x + w1, bp.y}, 30.0f)) {
                out.openUrlDialog = true;
                m_netOpen = false;
            }
            ImGui::SetCursorScreenPos({bp.x, bp.y + 38});
        }
        ImGui::Dummy({0, 20});
        // ---- Tolga Player on the user's phones: their videos and music
        label(T("Phones and Tablets"));
        ImGui::Dummy({0, 4});
        if (m_net.phones.empty()) {
            ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + inner - 10);
            ImGui::TextDisabled("%s", T("Tolga Player on your iPhone or iPad, connected to this computer (Settings > General > Phone Remote here), shares its videos and music here."));
            ImGui::PopTextWrapPos();
        }
        for (size_t i = 0; i < m_net.phones.size(); ++i) {
            const LinkComputer& ph = m_net.phones[i];
            ImGui::PushID(int(i) + 1000);
            if (row("##phone", 3, ph.name, ph.online ? ph.os : std::string(T("Off")))) {
                m_phone = ph.id;
                m_phoneTab = 0;
                m_phoneTree.clear();
                m_phoneOpen.clear();
                m_phoneAsking = false;
            }
            if (ImGui::BeginPopupContextItem("##phonemenu")) {
                if (ImGui::MenuItem(T("Forget This Phone"))) out.phoneForget = ph.id;
                ImGui::EndPopup();
            }
            ImGui::PopID();
        }
        ImGui::Dummy({0, 24});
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
    ImGui::PopStyleVar(3);
    ImGui::PopStyleColor(2);
}
