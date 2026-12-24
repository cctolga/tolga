// Dialogs: forgetting or adding a phone, opening an address, the network's computers and shares.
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
