#include "SlowTrace.h"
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

void Overlay::loadTheme() {
    std::ifstream in(utf8Path(themeFile()));
    std::string word;
    if (in >> word) m_theme = word == "dark" ? Theme::Dark : word == "light" ? Theme::Light : Theme::System;
    std::ifstream q(utf8Path(qualityFile()));
    if (q >> word)
        m_quality = word == "saver" ? VideoQuality::BatterySaver : word == "best" ? VideoQuality::Best
                                                                               : VideoQuality::Automatic;
    std::ifstream mv(utf8Path(musicViewFile()));
    if (mv >> word)
        m_musicView = word == "glow" || word == "visualizer" ? MusicView::Glow
                    : word == "cover"                           ? MusicView::Cover
                                                                : MusicView::Automatic;
    std::ifstream ne(utf8Path(nextEpisodeFile()));
    if (ne >> word) m_nextEpisodes = word != "off";
    {
        std::ifstream rf(utf8Path(remoteFile()));  // "on|off" then the secret
        std::string on, token;
        if (rf >> on >> token) {
            m_remoteOn = on == "on";
            m_remoteToken = token;
        }
    }
    std::ifstream ao(utf8Path(audioOutputFile()));  // "passthrough 0|1" then the device's name
    {
        int pass = 0;
        std::string dev;
        if (ao >> pass) {
            std::getline(ao >> std::ws, dev);
            m_passthrough = pass == 1;
            if (!dev.empty()) m_audioDevice = dev;
        }
    }
    std::ifstream as(utf8Path(autoSubsFile()));
    if (as >> word) m_autoSubs = word == "on";
    std::ifstream ss(utf8Path(subStyleFile()));  // "size color box pos"
    SubStyle s;
    if (ss >> s.size >> s.color >> s.box >> s.pos) {
        m_subStyle.size = std::clamp(s.size, 0, 3);
        m_subStyle.color = std::clamp(s.color, 0, 1);
        m_subStyle.box = std::clamp(s.box, 0, 1);
        m_subStyle.pos = std::clamp(s.pos, 0, 1);
    }
}

void Overlay::saveAudioOutput() {
    std::ofstream out(utf8Path(audioOutputFile()), std::ios::trunc);
    out << (m_passthrough ? 1 : 0) << ' ' << m_audioDevice << '\n';
}

void Overlay::setAutoSubtitles(bool on) {
    m_autoSubs = on;
    std::ofstream out(utf8Path(autoSubsFile()), std::ios::trunc);
    out << (on ? "on" : "off") << '\n';
}

void Overlay::setSubStyle(const SubStyle& s) {
    m_subStyle.size = std::clamp(s.size, 0, 3);
    m_subStyle.color = std::clamp(s.color, 0, 1);
    m_subStyle.box = std::clamp(s.box, 0, 1);
    m_subStyle.pos = std::clamp(s.pos, 0, 1);
    saveSubStyle();
}

void Overlay::saveSubStyle() {
    std::ofstream out(utf8Path(subStyleFile()), std::ios::trunc);
    out << m_subStyle.size << ' ' << m_subStyle.color << ' ' << m_subStyle.box << ' ' << m_subStyle.pos << '\n';
}

double Overlay::subScale(int size) {
    static const double k[] = {0.8, 1.0, 1.25, 1.5};
    return k[std::clamp(size, 0, 3)];
}

const char* Overlay::subColor(int color) { return color == 1 ? "#FFE45C" : "#FFFFFF"; }

int Overlay::subMarginY(int pos) { return pos == 1 ? 110 : 36; }

void Overlay::saveRemote() {
    const std::string file = remoteFile();
    {
        std::ofstream out(utf8Path(file), std::ios::trunc);
        out << (m_remoteOn ? "on" : "off") << ' ' << m_remoteToken << '\n';
    }
    std::error_code ec;  // (the secret: readable only by this user)
    std::filesystem::permissions(utf8Path(file), std::filesystem::perms::owner_read | std::filesystem::perms::owner_write,
                                 std::filesystem::perm_options::replace, ec);
}

void Overlay::setRemoteInfo(const std::string& url, const std::string& problem, bool phone) {
    m_remoteProblem = problem;
    m_remotePhone = phone;
    if (url == m_remoteUrl) return;
    m_remoteUrl = url;
    m_qr.clear();
    m_qrSize = 0;
    if (url.empty()) return;
    const qrcodegen::QrCode qr = qrcodegen::QrCode::encodeText(url.c_str(), qrcodegen::QrCode::Ecc::MEDIUM);
    m_qrSize = qr.getSize();
    m_qr.resize(size_t(m_qrSize * m_qrSize));
    for (int y = 0; y < m_qrSize; ++y)
        for (int x = 0; x < m_qrSize; ++x) m_qr[size_t(y * m_qrSize + x)] = qr.getModule(x, y) ? 1 : 0;
}

void Overlay::setNextEpisodes(bool on) {
    m_nextEpisodes = on;
    std::ofstream out(utf8Path(nextEpisodeFile()), std::ios::trunc);
    out << (on ? "on" : "off") << '\n';
}

void Overlay::setMusicView(MusicView v) {
    m_musicView = v;
    std::ofstream out(utf8Path(musicViewFile()), std::ios::trunc);
    out << (v == MusicView::Glow ? "glow" : v == MusicView::Cover ? "cover" : "auto") << '\n';
    poke();
}

void Overlay::setVideoQuality(VideoQuality q) {
    m_quality = q;
    std::ofstream out(utf8Path(qualityFile()), std::ios::trunc);
    out << (q == VideoQuality::BatterySaver ? "saver" : q == VideoQuality::Best ? "best" : "auto") << '\n';
    poke();
}

void Overlay::setTheme(Theme theme) {
    m_theme = theme;
    std::ofstream out(utf8Path(themeFile()), std::ios::trunc);
    out << (theme == Theme::System ? "system" : theme == Theme::Light ? "light" : "dark") << '\n';
    poke();
}

bool Overlay::lightTheme() const { return g_light; }

bool Overlay::init(SDL_Window* window, SDL_GLContext gl, const char* glslVersion) {
    m_window = window;
    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    ImGuiIO& io = ImGui::GetIO();
    io.IniFilename = nullptr;  // no imgui.ini next to the binary

    if (const char* font = findSystemFont())
        io.Fonts->AddFontFromFileTTF(font, 15.0f);
    else
        io.Fonts->AddFontDefault();
    for (const char* fallback : findFallbackFonts()) {
        ImFontConfig merge;
        merge.MergeMode = true;
        io.Fonts->AddFontFromFileTTF(fallback, 15.0f, &merge);
    }

    ImGuiStyle& style = ImGui::GetStyle();
    style.WindowBorderSize = 0.0f;
    style.WindowPadding = {0, 0};
    style.WindowRounding = 16.0f;
    loadTheme();
    applyThemeColors();
    style.PopupRounding = 12.0f;
    style.PopupBorderSize = 1.0f;
    style.ItemSpacing = {8, 4};

    if (!ImGui_ImplSDL3_InitForOpenGL(window, gl)) return false;
    // (the OpenGL side of ImGui is set up on the render thread: RenderThread)
#ifdef _WIN32
    m_mergeDrawLists = std::strcmp(glslVersion, "#version 120") == 0;
#endif
    if (const char* m = std::getenv("TOLGA_GL_MERGE"); m && *m) m_mergeDrawLists = *m != '0';
    m_lastActivity = m_lastFrame = SDL_GetTicks();
    return true;
}

void Overlay::shutdown() {
    // (the textures and ImGui's OpenGL side went with the render thread: RenderThread::stop)
    if (m_merged) {
        IM_DELETE(m_merged);
        m_merged = nullptr;
    }
    ImGui_ImplSDL3_Shutdown();
    ImGui::DestroyContext();
}

void Overlay::processEvent(const SDL_Event& e) {
    if (m_uiScale != 1.0f) {
        // the controls are laid out in scaled units: mouse positions in window pixels -> those
        SDL_Event s = e;
        const float k = 1.0f / m_uiScale;
        switch (s.type) {
        case SDL_EVENT_MOUSE_MOTION:
            s.motion.x *= k; s.motion.y *= k; s.motion.xrel *= k; s.motion.yrel *= k;
            break;
        case SDL_EVENT_MOUSE_BUTTON_DOWN:
        case SDL_EVENT_MOUSE_BUTTON_UP:
            s.button.x *= k; s.button.y *= k;
            break;
        case SDL_EVENT_MOUSE_WHEEL:
            s.wheel.mouse_x *= k; s.wheel.mouse_y *= k;
            break;
        default:
            break;
        }
        ImGui_ImplSDL3_ProcessEvent(&s);
    } else {
        ImGui_ImplSDL3_ProcessEvent(&e);
    }
    if (e.type == SDL_EVENT_MOUSE_MOTION) {
        // only when the pointer really moved on the screen: a window changing size under a still
        // pointer (full screen in or out) sends motion too, and brought the controls back
        float gx = 0, gy = 0;
        SDL_GetGlobalMouseState(&gx, &gy);
        if (std::fabs(gx - m_pointerX) > 0.5f || std::fabs(gy - m_pointerY) > 0.5f) {
            poke();
            m_titlebarHeld = false;
        }
        m_pointerX = gx;
        m_pointerY = gy;
    } else if (e.type == SDL_EVENT_MOUSE_BUTTON_DOWN || e.type == SDL_EVENT_MOUSE_WHEEL) {
        poke();
        if (e.type == SDL_EVENT_MOUSE_BUTTON_DOWN) m_titlebarHeld = false;
    }
}

float Overlay::controlsHeight() { return kPanelH + kPanelBottom; }

void Overlay::poke() { m_lastActivity = SDL_GetTicks(); }

bool Overlay::wantsMouse() const { return ImGui::GetIO().WantCaptureMouse; }

bool Overlay::overPanel(float x, float y) const {
    const ImGuiContext* g = ImGui::GetCurrentContext();
    if (!g) return false;
    const ImVec2 p{x / m_uiScale, y / m_uiScale};
    for (const ImGuiWindow* w : g->Windows) {
        if (!w->WasActive || w->Hidden || (w->Flags & ImGuiWindowFlags_ChildWindow)) continue;
        // the controls bar, the title bar's buttons and the idle screen: not panels (WantCaptureMouse
        // covers the controls while they show)
        const char* n = w->Name;
        if (!std::strcmp(n, "##controls") || !std::strcmp(n, "##chrome") || !std::strcmp(n, "##idle")) continue;
        if (p.x >= w->Pos.x && p.y >= w->Pos.y && p.x < w->Pos.x + w->Size.x && p.y < w->Pos.y + w->Size.y)
            return true;
    }
    return false;
}

bool Overlay::wantsKeyboard() const { return ImGui::GetIO().WantCaptureKeyboard; }

OverlayActions Overlay::draw(const PlayerState& st, bool fullscreen, const AirPlayView& airplay,
                             const OnlineView& online, const PlaylistView& playlist) {
    {
        SlowTrace t("ImGui_ImplSDL3_NewFrame");
        ImGui_ImplSDL3_NewFrame();
    }
    if (m_fbW > 0 && m_fbH > 0) {  // same size as the video below, even mid-resize
        ImGuiIO& io = ImGui::GetIO();
        const float k = m_fbScale * m_uiScale;
        io.DisplaySize = {m_fbW / k, m_fbH / k};
        io.DisplayFramebufferScale = {k, k};
    }
    // the appearance: chosen in Settings > General, or the system's
    const bool light = m_theme == Theme::Light ||
                       (m_theme == Theme::System && SDL_GetSystemTheme() == SDL_SYSTEM_THEME_LIGHT);
    if (light != g_light) {
        g_light = light;
        applyThemeColors();
    }
    {
        SlowTrace t("ImGui::NewFrame (fonts)");
        ImGui::NewFrame();
    }

    const uint64_t now = SDL_GetTicks();
    const float dt = std::min(0.1f, (now - m_lastFrame) / 1000.0f);
    m_lastFrame = now;

    const CastStatus* cast = airplay.cast && airplay.cast->active() ? airplay.cast : nullptr;

    // Controls stay visible while idle, paused, casting, hovered, dragging or recently active.
    bool visible = st.idle || st.paused || cast || m_hoveringPanel || m_dragging || m_menuOpen || m_panelOpen ||
                   m_playlistOpen ||
                   (now - m_lastActivity) < kHideAfterMs;
    // picture in picture: the controls and the title bar only while the mouse is over the small
    // window (paused too), so nothing covers the picture otherwise
    // (where the pointer really is: the window has just moved away from under it to the corner,
    // and the system says nothing of that until the pointer moves)
    if (m_pip && !st.idle) {
        float mx = 0, my = 0;
        SDL_GetGlobalMouseState(&mx, &my);
        int wx = 0, wy = 0, ww = 0, wh = 0;
        SDL_GetWindowPosition(m_window, &wx, &wy);
        SDL_GetWindowSize(m_window, &ww, &wh);
        bool inside = mx >= wx && mx < wx + ww && my >= wy && my < wy + wh;
        // Wayland tells an app neither where its window is nor where the pointer is outside it
        // (and doesn't let it move the window either): whether the pointer is over it, then
        static const bool wayland = SDL_GetCurrentVideoDriver() && SDL_strcmp(SDL_GetCurrentVideoDriver(), "wayland") == 0;
        if (wayland) inside = SDL_GetMouseFocus() == m_window;
        visible = inside || m_dragging || m_menuOpen || m_panelOpen || m_playlistOpen;
    }
    m_targetAlpha = visible ? 1.0f : 0.0f;
    const float step = dt / kFadeSeconds;
    if (m_alpha < m_targetAlpha) m_alpha = std::min(m_targetAlpha, m_alpha + step);
    else                         m_alpha = std::max(m_targetAlpha, m_alpha - step);
    if (m_transition) m_alpha = m_targetAlpha = 0.0f;  // (see setTransition: the rest, the music's sphere too, as always)

    // side panel slides in over ~0.18 s; the control bar moves into the space left of it
    if (st.idle) m_panelOpen = false;
    // Both open but no room left between them for the control bar (a narrow window): the one
    // opened before closes (the bar went under the side panel)
    {
        const float dw = ImGui::GetIO().DisplaySize.x;
        if (m_panelOpen && m_playlistOpen && dw - 2.0f * panelWidth(dw) < kBarMinW + 32.0f) {
            if (!m_wasPlaylistOpen) m_panelOpen = false;  // the playlist just opened
            else m_playlistOpen = false;
        }
        m_wasPlaylistOpen = m_playlistOpen;
    }
    m_panelAnim = std::clamp(m_panelAnim + (m_panelOpen ? 1.0f : -1.0f) * dt / 0.18f, 0.0f, 1.0f);
    {
        const float dw = ImGui::GetIO().DisplaySize.x;
        const float ease = 1.0f - (1.0f - m_panelAnim) * (1.0f - m_panelAnim);
        m_panelVisibleW = panelWidth(dw) * ease;
        // the playlist slides in from the left the same way
        m_playlistAnim = std::clamp(m_playlistAnim + (m_playlistOpen ? 1.0f : -1.0f) * dt / 0.18f, 0.0f, 1.0f);
        const float pe = 1.0f - (1.0f - m_playlistAnim) * (1.0f - m_playlistAnim);
        m_leftVisibleW = panelWidth(dw) * pe;
    }

    OverlayActions out;
    if (!m_panelOpen || m_panelTab != PanelTab::General) m_captureKey = -1;  // (left without new keys)
    if (m_glowOn && !st.idle && !cast) drawGlow(st, dt);
    if (cast && !st.idle) drawCastScreen(st, *cast);
    if (st.idle) {
        SlowTrace t("idle screen");
        drawIdleScreen(out);
    } else if (m_alpha > 0.0f) {
        m_menuOpen = false;  // set again below by whichever popup is open
        if (fullscreen && !m_titlebarHeld) drawTitleBar(st);
        SlowTrace t("control bar");
        drawControls(st, fullscreen, airplay, out);
        drawCloseButton(out);
    } else {
        m_hoveringPanel = false;
        m_menuOpen = false;
    }

    if (!st.idle && !m_transition) drawSkipIntro(st, cast ? cast->position : st.timePos, out);
    if (m_playlistAnim > 0.0f) drawPlaylist(st, playlist, out);
    if (m_panelAnim > 0.0f && !st.idle) drawSidePanel(st, airplay, online, out);
    if (m_customChrome && !fullscreen) drawWindowChrome(st, out);  // (over the panels)
    if (m_resultsOpen && !st.idle) drawResultsDialog(online, out);

    const bool wantPin = cast && (cast->phase == CastStatus::Phase::NeedPin ||
                                  cast->phase == CastStatus::Phase::Pairing);
    if (wantPin) drawPinDialog(*cast, out);
    else         m_pinOpen = false;
    if (m_licenseOpen && !wantPin) drawLicenseDialog(airplay, out);
    if (m_aboutOpen && !wantPin && !m_licenseOpen) drawAbout(airplay, out);
    if (m_nextSecs >= 0 && !st.idle && !wantPin) drawNextUp(out);
    if (m_urlOpen && !wantPin) drawUrlDialog(out);
    if (m_addPhoneOpen && st.idle && !wantPin && !m_netOpen) drawAddPhoneDialog(out);
    else m_addPhoneOpen = false;
    if (!m_forgetPhoneId.empty() && st.idle && !wantPin && !m_netOpen) drawForgetPhoneDialog(out);
    else m_forgetPhoneId.clear();
    if (m_netOpen && !wantPin) drawNetworkDialog(out);
    drawVolumeHud(st);
    drawToast();
    return out;
}

// Only what really moves: the controls fading, a panel sliding, a notice fading out (its last
// 0.3 s; the loop wakes at least every 100 ms, so it starts in time). A notice standing still or
// an open dialog don't: they were redrawn 125 times a second for as long as they showed.
bool Overlay::isAnimating() const {
    const bool panelMoving = (m_panelOpen ? m_panelAnim < 1.0f : m_panelAnim > 0.0f) ||
                             (m_playlistOpen ? m_playlistAnim < 1.0f : m_playlistAnim > 0.0f);
    const uint64_t now = SDL_GetTicks();
    const bool toastFading = now < m_toastUntil && (now + 400 >= m_toastUntil || now < m_toastShownAt + 150);  // (and shown at once)
    const bool volumeShowing = now < m_volUntil;   // (it fades, and its bar slides)
    return m_alpha != m_targetAlpha || panelMoving || toastFading || volumeShowing || now < g_uiAnimUntil;
}

void Overlay::togglePanel(PanelTab tab) {
    if (m_panelOpen && m_panelTab == tab) m_panelOpen = false;
    else { m_panelOpen = true; m_panelTab = tab; }
    poke();
}

void Overlay::showToast(const std::string& text) {
    m_toast = text;
    ++m_toastSerial;
    m_toastShownAt = SDL_GetTicks();
    // long messages (a reason with what to do) stay longer: about 15 characters a second
    m_toastUntil = SDL_GetTicks() + std::clamp<uint64_t>(uint64_t(text.size()) * 65, 5000, 14000);
}

void Overlay::setAbout(AboutInfo info) {
    m_about = std::move(info);
    m_licenseReflowed = reflowText(m_about.licenseText, true);
    m_creditsReflowed = reflowText(m_about.creditsText, false);
}

ImDrawData* Overlay::finish() {
    ImGui::Render();
    ImDrawData* dd = ImGui::GetDrawData();
    if (m_mergeDrawLists) mergeDrawLists(dd);
    return dd;  // drawn by the render thread (RenderThread::submit)
}

void Overlay::mergeDrawLists(ImDrawData* dd) {
    if (dd->CmdListsCount < 2) return;
    if (size_t(dd->TotalVtxCount) > size_t(std::numeric_limits<ImDrawIdx>::max()) + 1) return;
    if (!m_merged) m_merged = IM_NEW(ImDrawList)(ImGui::GetDrawListSharedData());
    ImDrawList& m = *m_merged;
    m.CmdBuffer.resize(0);
    m.VtxBuffer.resize(0);
    m.IdxBuffer.resize(0);
    m.VtxBuffer.reserve(dd->TotalVtxCount);
    m.IdxBuffer.reserve(dd->TotalIdxCount);
    // VtxOffset is always 0 here: without glDrawElementsBaseVertex (OpenGL 3.2) the renderer
    // doesn't announce it, and ImGui then starts a new list instead of a vertex offset.
    for (const ImDrawList* list : dd->CmdLists) {
        const unsigned vtxBase = unsigned(m.VtxBuffer.Size);
        const unsigned idxBase = unsigned(m.IdxBuffer.Size);
        for (const ImDrawVert& v : list->VtxBuffer) m.VtxBuffer.push_back(v);
        for (const ImDrawIdx i : list->IdxBuffer) m.IdxBuffer.push_back(ImDrawIdx(i + vtxBase));
        for (const ImDrawCmd& c : list->CmdBuffer) {
            ImDrawCmd n = c;
            n.IdxOffset = idxBase + c.IdxOffset;
            n.VtxOffset = 0;
            m.CmdBuffer.push_back(n);
        }
    }
    dd->CmdLists.resize(0);
    dd->CmdLists.push_back(&m);
    dd->CmdListsCount = 1;
}

void Overlay::setGlowCover(bool has, float aspect, const std::vector<ImVec4>& palette) {
    m_glowHasCover = has;
    m_glowAspect = aspect > 0.1f ? aspect : 1.0f;
    m_glowPalette = palette;
}

void Overlay::restoreVideoSettings(int aspect, int crop, const float eq[10], int eqPreset) {
    m_aspectIdx = std::clamp(aspect, 0, 5);
    m_cropIdx = std::clamp(crop, 0, 5);
    std::copy(eq, eq + 10, m_eqGains);
    m_eqPreset = std::clamp(eqPreset, 0, int(std::size(kEqPresets)) - 1);
}

std::string Overlay::aspectValue(int index) { return index > 0 && index < 6 ? kAspects[index] : ""; }

std::string Overlay::cropValue(int index) { return index > 0 && index < 6 ? kCrops[index] : ""; }

float Overlay::panelWidth(float displayW) { return std::min(420.0f, std::max(300.0f, displayW * 0.42f)); }

void Overlay::openAccountForm(const OnlineView& online) {
    m_resultsOpen = false;
    m_accountOpen = true;
    m_panelOpen = true;
    m_panelTab = PanelTab::Subtitles;
    if (online.settings) {
        std::snprintf(m_keyBuf, sizeof m_keyBuf, "%s", online.settings->apiKey.c_str());
        std::snprintf(m_userBuf, sizeof m_userBuf, "%s", online.settings->username.c_str());
        std::snprintf(m_passBuf, sizeof m_passBuf, "%s", online.settings->password.c_str());
    }
}

void Overlay::openUrlDialog(const std::string& prefill) {
    std::snprintf(m_urlBuf, sizeof m_urlBuf, "%s", prefill.c_str());
    m_ytdlpCommand.clear();
    m_urlOpen = true;
    m_urlFirst = true;
    poke();
}

bool Overlay::panelGroup(const char* id, const char* title, const std::string& value, float inner) {
    const bool open = m_panelFold == id;
    if (foldHeader(id, title, value, inner, open)) {
        m_panelFold = open ? std::string() : std::string(id);
        poke();
    }
    m_bareCards = m_panelFold == id;
    return m_bareCards;
}

void Overlay::endGroup() {
    m_bareCards = false;
    ImGui::Dummy({0, 10});
}

// Exported helpers used by RemoteState.cpp (names for the phone remote).
std::string playlistEntryName(const PlaylistEntry& e) { return displayName(e); }

std::string phoneTrackName(const Track& t) {
    // (a title that is only its format, "srt", as a file added may have: no name, so its
    // language, or its file's name, instead)
    std::string fmt = t.title;
    for (char& ch : fmt) ch = char(std::tolower(static_cast<unsigned char>(ch)));
    const bool onlyFormat = fmt == "srt" || fmt == "ass" || fmt == "ssa" || fmt == "vtt" || fmt == "webvtt" || fmt == "sub" ||
                            fmt == "subrip" || fmt == "mov_text";
    const std::string title = onlyFormat ? std::string() : t.title;
    std::string name = !title.empty() ? title : languageName(t.lang);
    if (name.empty()) name = t.external ? fileName(t.externalFile) : TF("Track {}", {std::to_string(t.id)});
    else if (!title.empty() && !languageName(t.lang).empty() && title.find(languageName(t.lang)) == std::string::npos)
        name = languageName(t.lang) + " - " + name;
    if (t.type == "audio" && t.channels == 6) name += " (5.1)";
    if (t.type == "audio" && t.channels == 8) name += " (7.1)";
    if (t.forced) name += " (" + std::string(T("Forced")) + ")";
    return name;
}
