// The home screen: recent files, the computers' and phones' cards, the code to pair a phone.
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
