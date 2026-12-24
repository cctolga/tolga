// The settings window's General tab: language, appearance, video quality, the music screen, shortcuts and the rest.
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
