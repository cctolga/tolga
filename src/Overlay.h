#pragma once

#include <SDL3/SDL.h>
#include <imgui.h>  // (ImVec4: the glow's colors)
#include "MusicSphere.h"
#include <cstdint>
#include <functional>
#include <string>
#include <set>
#include <map>
#include <vector>
#include "Updater.h"  // (UpdateStatus)
#include "Dlna.h"     // (the Network dialog)
#include "LinkClient.h"  // (a phone's files, in the Network dialog)

struct AirPlayTarget;
struct CastStatus;
struct CastRoute;
class Thumbnailer;
struct OpenSubtitlesStatus;
struct OpenSubtitlesSettings;
struct LicenseInfo;

struct PlayerState;
struct PlaylistEntry;
struct Track;
// how the playlist names an entry, and a track's name for the phone remote's lists
std::string playlistEntryName(const PlaylistEntry& e);
std::string phoneTrackName(const Track& t);

// What the user asked for during one overlay frame.
struct OverlayActions {
    bool   togglePause      = false;
    bool   toggleMute       = false;
    bool   toggleFullscreen = false;
    bool   openFile         = false;
    std::string openPath;             // a file from the recent list on the idle screen
    bool   continuePlaylist = false;  // the last playlist, from where it was left (idle screen)
    std::string openUrl;              // Open URL: the address typed or pasted
    bool   openNetwork = false;       // Network... on the idle screen
    bool   netSearch = false;         // Network: look for media servers (again)
    std::string netServer, netObject; // Network: browse this folder of this server (its id)
    std::vector<std::string> netOpen; // Network: play these (the one clicked, then the rest of its folder)
    std::vector<std::string> netTitles; // ...and their titles on the server
    std::string smbConnect;           // Network: connect to this shared folder (smb://host/share)
    LinkFile phonePlay;               // Network: one of a phone's files, played here (its key; "" none)
    std::string phonePlayFrom;        //  ... the phone's ID
    std::string phoneForget;          // Network: a phone no longer listed
    bool        phoneAddOpened = false;   // the home screen's "Add" (a phone's code shown)
    std::string phoneBrowse;          // Network: a folder of the phone's listed ("/": its folders themselves)
    std::string sendToPhone;          // the cast menu: the film goes on on this phone (its ID)
    std::string forgetRecent;         // the home screen: a recent file no longer listed
    std::string forgetRemoteId, forgetRemoteKey;   // ... one of a paired device's (it is told)
    bool   clearRecentEverywhere = false;  // "Clear Recent": the paired devices' lists too
    bool   openUrlDialog = false;     // Open URL... on the idle screen
    bool   nextPlayNow      = false;  // the next-episode card: start the next one now
    bool   nextCancel       = false;  //  ... or stay on this one at its end
    bool   clearRecent      = false;
    double seekRelative     = 0.0;
    bool   seekAbsolute     = false;
    bool   seekExact        = false;
    double seekTo           = 0.0;
    bool   setVolume        = false;
    double volume           = 0.0;

    bool    selectSub        = false;
    int64_t subId            = -1;    // -1 = off
    bool    selectAudio      = false;
    int64_t audioId          = -1;
    bool    loadSubFile      = false;
    bool    selectSecondarySub = false;
    int64_t secondarySubId   = -1;    // -1 = none
    bool    setSubVisible    = false;
    bool    subVisible       = true;
    bool    setSecondaryVisible = false;
    bool    secondaryVisible = true;
    bool    selectVideo      = false;
    int64_t videoId          = -1;

    bool    setAudioDelay = false;
    double  audioDelay = 0.0;
    bool    setSubStyle = false;  // the subtitle style changed (Overlay::subStyle)
    bool    setNightMode = false;  // Audio panel > Night Mode switched
    bool    setAudioOutput = false; // Audio panel > Output: the device or passthrough changed (Overlay::audioDevice...)
    bool    nightMode = false;
    bool    screenshot = false;    // Video panel > Take Screenshot
    bool    togglePip = false;     // Video panel > Picture in Picture
    bool    setSubDelay = false;
    double  subDelay = 0.0;
    bool    setSpeed = false;
    double  speed = 1.0;
    bool    seekRelativeExact = false;  // seekRelative to that very point (the phone's -10 / +10: a 4K
                                        // film's keyframes are seconds apart, and -10 went back 12-15)
    bool    setSleep = false;  // Video panel > Sleep Timer: sleepChoice (Overlay::kSleepMinutes)
    int     sleepChoice = 0;
    bool    setAspect = false;
    std::string aspect;        // "" = default
    bool    setCrop = false;
    std::string crop;          // "" = none
    bool    setRotate = false;
    int     rotate = 0;
    bool    setHwdec = false;
    bool    hwdec = true;
    const char* pictureProperty = nullptr;  // "brightness" ...
    int     pictureValue = 0;
    bool    setEqualizer = false;
    float   eqGains[10] = {};

    // playlist
    int     playlistPlay = -1;
    int     playlistRemove = -1;
    bool    playlistClear = false;
    bool    playlistAdd = false;     // open the file dialog in "add" mode
    int     playlistMoveFrom = -1, playlistMoveTo = -1;
    bool    playlistSort = false;
    bool    toggleShuffle = false;
    bool    cycleRepeat = false;
    int     seekChapter = -1;

    // online subtitles
    bool        onlineSearch = false;
    std::string onlineQuery, onlineLanguages;
    int         onlineDownload = -1;   // index into the results
    int         onlineSave = -1;       // index into the results: save that downloaded one as a file
    bool        onlineSaveSettings = false;
    std::string onlineApiKey, onlineUser, onlinePassword;

    bool        airplayMenuOpened = false;  // menu was just opened -> refresh the device list
    bool        selectCastTarget  = false;
    std::string castTarget;                 // device ID, empty = play on this computer

    bool        remoteChanged = false;      // Phone Remote switched on / off, or a new link made (Overlay::remote...)

    bool        makeDefaultPlayer = false;  // "Make Tolga Player your default video player"
    bool        updateNow = false;          // a newer Tolga Player: download it (or open its page)
    bool        updateRestart = false;      // downloaded: quit, so it is put in place and started
    bool        updateCheck = false;        // "Check Now"
    bool        updateAutomatic = false;    // the automatic check switched on / off

    // licensing (official builds)
    bool        openLicense = false;        // show the license dialog
    bool        closeLicense = false;
    bool        activateLicense = false;
    std::string licenseKey;
    bool        openBuyPage = false;
    bool        openWebsite = false;
    bool        minimizeWindow = false;  // the window buttons Tolga draws itself (Linux)
    bool        toggleMaximize = false;
    bool        closeWindow    = false;
    bool        closeFile      = false;  // the "x" over the video: stop, back to the home screen

    bool        convertSub = false;         // turn the picture subtitle `convertSubId` into text
    int64_t     convertSubId = -1;

    bool        submitPin = false;          // user typed the PIN shown on the TV
    std::string pin;
    bool        cancelPin = false;
};

// What the AirPlay menu needs to show.
struct AirPlayView {
    const std::vector<AirPlayTarget>* devices = nullptr;
    bool        searching = false;
    std::string castTarget;  // currently selected device ID ("" = this computer)
    const CastStatus* cast = nullptr;  // casting status; the panel acts as a remote while active
    const LicenseInfo* license = nullptr;
    std::string licenseError;          // last activation error, shown in the license dialog
    bool        available = true;      // false: this build has no AirPlay module
    std::string castBlocked;           // why the open video can't go to an Apple TV ("" = it can)
    std::vector<std::pair<std::string, std::string>> phones;   // Tolga Player on the user's phones that are on: ID, name
    bool        canConvertSubs = false;  // picture subtitles can be turned into text here
    int64_t     convertingSub = -1;      // the subtitle being turned into text (-1 = none)
    float       convertProgress = 0;     // 0..1
    bool        convertDownloading = false;  // getting the reading model first (progress is the download's)
    std::vector<int64_t> convertedSubs;  // picture subtitles whose text version is loaded already
};

// What the playlist view needs besides the player state.
struct PlaylistView {
    std::vector<double> durations;  // per playlist entry, seconds (-1 = unknown)
    std::vector<float>  progress;   // per entry, 0..1 how far it was watched (0 = not yet)
};

// What the "Search Online" view needs to show.
struct OnlineView {
    const OpenSubtitlesStatus*   status = nullptr;
    const OpenSubtitlesSettings* settings = nullptr;
    std::string defaultQuery;  // title guessed from the file name
};

// The ImGui layer drawn on top of the video: floating control bar,
// idle/drop screen and fullscreen title bar.
class Overlay {
public:
    // `glslVersion`: shader version for the GL context in use ("#version 150" for GL 3.2, "#version 120" for 2.1)
    bool init(SDL_Window* window, SDL_GLContext gl, const char* glslVersion);
    void shutdown();

    // Forwards an SDL event to ImGui. Mouse motion also counts as activity
    // and brings the controls back.
    void processEvent(const SDL_Event& e);

    // Builds the UI for this frame. Call between video render and swap.
    OverlayActions draw(const PlayerState& st, bool fullscreen, const AirPlayView& airplay,
                        const OnlineView& online = {}, const PlaylistView& playlist = {});
    // ImGui's draw data for this frame (for the render thread)
    struct ImDrawData* finish();
    // where the seek bar's preview pictures go (RenderThread::setThumbnail)
    void setThumbnailSink(std::function<void(int, int, const std::vector<uint8_t>&)> sink) { m_thumbSink = std::move(sink); }
    // where the music view's sphere goes (RenderThread::setSphere)
    void setSphereSink(std::function<void(int, int, const std::vector<uint8_t>&)> sink) { m_sphereSink = std::move(sink); }
    // The sphere on the GPU instead (RenderThread::sphereOnGpu): its draw callback goes into the
    // draw list and its place and movement to `sink` (RenderThread::setSphereParams)
    void setSphereFrameTime(float seconds) { m_sphereEvery = seconds; }
    // the control bar's glass (RenderThread::glassCallback), null: its plain tinted background
    void setGlass(ImDrawCallback callback) { m_glassCallback = callback; }
    // How bright the video under the glass is (RenderThread::glassLuminance): the bar's icons and
    // text are dark on bright glass, light on dark glass. true when that just changed (draw again).
    bool setGlassLuma(float luma);
    // Glass behind the current window (just after its Begin; its own background made clear):
    // `slot` one per window (GlassGl::kSlots), `thick` for panels with text in the look's colors.
    // false: no glass here (the window keeps its plain background).
    bool glassBehind(int slot, float radius, bool thick, float alpha, bool measure = false);
    // the same for p0 .. p1 into `dl` (a box drawn without a window of its own: the toast)
    bool glassAt(ImDrawList* dl, ImVec2 p0, ImVec2 p1, int slot, float radius, bool thick, float alpha,
                 bool measure = false);
    bool glassOn() const { return m_glassCallback && ImGui::GetPlatformIO().DrawCallback_ResetRenderState; }
    // the window is see-through where nothing is drawn (macOS, the idle screen): its
    // background is drawn partly transparent then
    void setSeeThrough(bool on) { m_seeThrough = on; }
    void setSphereGpu(ImDrawCallback callback, std::function<void(const SphereParams&)> sink) {
        m_sphereCallback = callback;
        m_sphereParamsSink = std::move(sink);
    }

    bool wantsMouse() const;
    bool overPanel(float x, float y) const;  // a window point on a panel or dialog (see Overlay.cpp)
    bool wantsKeyboard() const;
    bool isAnimating() const;
    // a text field's cursor blinking (the PIN, the license key): a frame now and then
    bool wantsBlink() const { return m_pinOpen || m_licenseOpen; }
    // the "playing" bars in the control bar move: draw again every ~50 ms (not every screen frame)
    bool barsTick() const { return m_barsShown && m_alpha > 0.0f; }
    // Short message shown at the top of the window for a few seconds.
    void showToast(const std::string& text);
    // the notice shown now ("" none) and its number, which changes with every new one (the
    // phone remote shows them too)
    std::string currentToast() const { return SDL_GetTicks() < m_toastUntil ? m_toast : std::string(); }
    uint64_t toastSerial() const { return m_toastSerial; }
    bool controlsHidden() const { return m_alpha <= 0.0f; }
    bool controlsShown() const { return m_targetAlpha > 0.0f; }
    // Height (in window points) covered by the control bar, so subtitles can move above it.
    static float controlsHeight();
    void poke();  // mark user activity (e.g. a key press)
    // macOS' full screen animation: it scales a picture of the window taken as it starts, and
    // the controls in it grew and shrank with it. They are hidden meanwhile (what isn't controls,
    // the music's sphere, the cast and idle screens, is drawn as always); after it they fade in.
    void setTransition(bool on) { m_transition = on; if (on) { m_alpha = 0.0f; m_targetAlpha = 0.0f; } }
    bool inTransition() const { return m_transition; }
    // The title bar (macOS' over the video, and the name shown in full screen) kept hidden until
    // the mouse moves or clicks, while the controls show as usual (after a full screen animation).
    void holdTitlebar() { m_titlebarHeld = true; }
    // The sleep timer (Video panel): off, minutes, or the end of the video; what the panel shows
    static constexpr int kSleepMinutes[6] = {0, 15, 30, 60, 90, 0};  // (the last: at the end of the video)
    static constexpr int kSleepEndOfVideo = 5;
    void setSleepState(int choice, int secondsLeft) { m_sleepChoice = choice; m_sleepLeft = secondsLeft; }
    int sleepChoice() const { return m_sleepChoice; }
    // "Skip Intro" / "Skip Recap" while such a chapter plays (and where it ends), else null
    static const char* skipIntroLabel(const PlayerState& st, double timePos, double* next = nullptr);
    int sleepLeft() const { return m_sleepLeft; }
    bool titlebarHeld() const { return m_titlebarHeld; }
    // macOS: the native title bar sits transparently over the video (see MacWindow.h).
    void setTitlebarOverlay(bool on, bool fullscreen) { m_titlebarOverlay = on; m_fullscreen = fullscreen; }
    // Linux: the window has no system frame; Tolga draws the title, the window buttons and
    // leaves the top strip for dragging (see chromeHeight / chromeButtonsWidth).
    void setCustomChrome(bool on, bool maximized) { m_customChrome = on; m_maximized = maximized; }
    // The control bar's narrowest: playlist, speaker + a 50-point volume slider, the transport
    // and the four buttons on the right side by side (see drawControls)
    static constexpr float kBarMinW = 464.0f;
    // The window's narrowest, in UI units: that bar with its margins
    static constexpr float kWindowMinW = kBarMinW + 36.0f;
    static constexpr float kChromeH = 36.0f;          // in UI units, like everything here
    static constexpr float kChromeButtonW = 34.0f;    // one round button and the gap after it (GNOME style)
    float controlsAlpha() const { return m_alpha; }
    // Seek-bar previews come from here (may be null).
    void setThumbnails(const Thumbnailer* thumbs) { m_thumbs = thumbs; }
    // recently opened files for the idle screen (nullptr / empty = no list)
    void setRecentFiles(const std::vector<std::string>* recent) { m_recent = recent; }
    // The home screen (as the iPhone's): the recent files with their pictures and how far each
    // was watched, the first one left halfway big on top; the user's phones that are on.
    struct HomeItem {
        std::string path, title, meta;   // the file, its clean title, "1 h 47 min left"
        float progress = -1.0f;          // how far it was watched (-1 not started)
        int poster = -1;                 // its picture (RenderThread::kPoster + this; -1 none)
        int posterW = 0, posterH = 0;
        bool sound = false;
        // one of a paired phone's recent files (the list is one: the user's): the phone's ID
        // ("" one of this computer's), its name, the file (it streams from there)
        std::string device, deviceName;
        LinkFile file;
        long long when = 0;              // when it was opened (unix seconds; the list's order)
    };
    struct HomeView {
        std::vector<HomeItem> recent;
        int hero = -1;                   // the one left halfway, big on top (an index into recent)
        std::vector<std::pair<std::string, std::string>> phones;   // on: ID, name
        std::vector<std::pair<std::string, std::string>> phonesOff;   // paired but off now: ID, name
    };
    void setHome(HomeView v) { m_home = std::move(v); }
    // the last playlist, offered on the idle screen: "" = none; `count` e.g. "3 / 10"
    void setContinue(const std::string& name, const std::string& count) { m_continueName = name; m_continueCount = count; }
    // The idle screen offers "Make Tolga Player your default video player" while `offer` is
    // true; `note` (the result of the last attempt) is shown instead when it isn't empty.
    // a newer version (Settings > Updates, the start screen); `store`: the Store's copy (no section)
    void setUpdate(const UpdateStatus& s, bool automatic, bool store) { m_update = s; m_updateAuto = automatic; m_updateStore = store; }
    void setDefaultPlayer(bool available, bool offer, const std::string& note) {
        m_defaultAvailable = available; m_offerDefault = offer; m_defaultNote = note;
    }
    // The drawable the frame is rendered into (pixels) and its pixels per point; the
    // controls are laid out for exactly this size.
    // scale: pixels per window unit (Retina 2); ui: how much bigger the controls are drawn
    // (Windows at 150 % display scaling: 1.5), mouse positions are divided by it too
    void setFramebuffer(int w, int h, float scale, float ui = 1.0f) {
        m_fbW = w; m_fbH = h; m_fbScale = scale > 0 ? scale : 1.0f; m_uiScale = ui > 0 ? ui : 1.0f;
    }

    // Side panel with video / audio / subtitle tracks (IINA-style), sliding in from the right.
    enum class PanelTab { Video, Audio, Subtitles, General };
    // Whatever the system uses (the default), dark or light; remembered between runs.
    enum class Theme { System, Dark, Light };
    Theme theme() const { return m_theme; }
    void setTheme(Theme theme);
    bool lightTheme() const;  // the light appearance is in use (after the last draw)
    // How the video is drawn: Automatic (the best picture on power, the battery saver on
    // battery; the default), always the battery saver, or always the best picture.
    enum class VideoQuality { Automatic, BatterySaver, Best };
    VideoQuality videoQuality() const { return m_quality; }
    // what the window shows while a sound file plays: its cover, or a picture of the sound
    enum class MusicView { Automatic, Cover, Glow };  // Automatic: the glow plugged in, the cover on battery
    // The glow (MusicView::Glow): soft lights in the cover's colors that breathe with the sound,
    // the cover in the middle. `level`: the sound's loudness now, 0..1.
    void setGlow(bool on) { m_glowOn = on; }
    void setGlowLevel(float level) { m_glowTarget = level; }
    void setGlowCover(bool has, float aspect, const std::vector<ImVec4>& palette);
    bool glowTick() const { return m_glowOn; }  // drawn about 30 times a second while it shows
    MusicView musicView() const { return m_musicView; }
    // Settings > Next Episode: a video opened on its own brings the ones after it in its folder,
    // and a card offers the next one in the last seconds (on by default)
    bool nextEpisodes() const { return m_nextEpisodes; }
    // Subtitles panel > Download Automatically: when a video has none in the first of the
    // search's languages, the best one from OpenSubtitles (off by default; remembered)
    bool autoSubtitles() const { return m_autoSubs; }
    // Audio panel > Output: the device chosen ("auto": the system's) and passthrough; remembered
    const std::string& audioDevice() const { return m_audioDevice; }
    bool passthrough() const { return m_passthrough; }
    // picture in picture is on (its button on the control bar shows it)
    void setPip(bool on) { m_pip = on; }
    // How subtitles look (Subtitles panel > Style), remembered between runs. Indexes into the
    // choices: size 80/100/125/150 %, color white/yellow, outline/box, bottom/higher.
    struct SubStyle { int size = 1, color = 0, box = 0, pos = 0; };
    const SubStyle& subStyle() const { return m_subStyle; }
    void setSubStyle(const SubStyle& s);   // (a phone's remote: clamped and saved, as the panel does)
    static double subScale(int size);
    static const char* subColor(int color);
    static int subMarginY(int pos);
    // the card: the next one's name and the seconds left (-1: no card)
    void setNextUp(const std::string& name, int seconds) { m_nextName = name; m_nextSecs = seconds; }
    // (the card as it is now, for a phone: its name, the seconds left; -1 not shown)
    const std::string& nextUpName() const { return m_nextName; }
    int nextUpSecs() const { return m_nextSecs; }
    void setOnBattery(bool on) { m_onBattery = on; }  // (shown next to Automatic)
    // The phone remote (Settings > General > Phone Remote): switched on, and its secret
    bool remoteOn() const { return m_remoteOn; }
    const std::string& remoteToken() const { return m_remoteToken; }
    // what the group shows: the address for the QR code ("" while off or without a network),
    // a problem, and whether a phone is using it now
    void setRemoteInfo(const std::string& url, const std::string& problem, bool phone);
    bool onBattery() const { return m_onBattery; }
    void togglePanel(PanelTab tab);
    bool panelOpen() const { return m_panelOpen; }
    void togglePlaylist() { m_playlistOpen = !m_playlistOpen; poke(); }
    bool playlistOpen() const { return m_playlistOpen; }
    void closePlaylist() { m_playlistOpen = false; }
    void closePanel() { m_panelOpen = false; }
    // back from the online search to the subtitle list (e.g. after a download)
    // new file: aspect / crop choices back to their defaults
    void resetVideoSettings() { m_aspectIdx = 0; m_cropIdx = 0; }
    // what the panel shows, for remembering it per video (VideoSettings), and back
    int aspectIndex() const { return m_aspectIdx; }
    int cropIndex() const { return m_cropIdx; }
    const float* eqGains() const { return m_eqGains; }
    int eqPreset() const { return m_eqPreset; }
    void restoreVideoSettings(int aspect, int crop, const float eq[10], int eqPreset);
    static std::string aspectValue(int index);  // for MpvPlayer::setAspect ("" = the file's own)
    static std::string cropValue(int index);    // for MpvPlayer::setCrop ("" = none)
    void showSubtitleList() { m_resultsOpen = false; m_accountOpen = false; }
    bool resultsOpen() const { return m_resultsOpen; }
    void openLicenseDialog() { m_licenseOpen = true; m_licenseFirstFrame = true; poke(); }
    // About window (like IINA's): name, version, mpv/FFmpeg versions, license and credits.
    struct AboutInfo {
        std::string version;        // "0.1.0"
        std::string mpvVersion;     // "mpv v0.41.0"
        std::string ffmpegVersion;  // "7.1"
        std::string licenseText;    // the player's license (Apache-2.0)
        std::string creditsText;    // third-party notices
    };
    void setAbout(AboutInfo info);
    void openAbout() { m_aboutOpen = true; m_aboutTab = 0; poke(); }
    // Open URL (Cmd/Ctrl+U): a field for a web address, `prefill` from the clipboard when it is one
    void openUrlDialog(const std::string& prefill);
    bool urlDialogOpen() const { return m_urlOpen; }
    // The link needs yt-dlp, which isn't installed: the Open URL dialog stays open with how to
    // install it (`command`, for this system) and a button that copies it
    void showYtDlpNeeded(const std::string& url, const std::string& command) {
        openUrlDialog(url);
        m_urlFirst = false;
        m_ytdlpCommand = command;
    }
    // Network (Cmd/Ctrl+K): the media servers found, a folder of one, and a shared folder to connect to
    struct NetworkView {
        std::vector<DlnaServer> servers;
        bool searching = false;
        DlnaListing listing;
        std::vector<LinkComputer> phones;   // Tolga Player on the user's phones (they offered their files)
        LinkState phoneState;               // the one whose page is open
        LinkLibrary phoneLibrary;
        LinkFolder phoneFolder;             // ... a folder of its (the Files tab), as listed last
    };
    const std::string& phonePage() const { return m_phone; }   // the phone whose files show ("" none)
    void openNetworkDialog() { m_netOpen = true; m_netPath.clear(); m_netServer.clear(); m_phone.clear(); poke(); }
    bool networkOpen() const { return m_netOpen; }
    void closeNetwork() { m_netOpen = false; }
    void setNetwork(NetworkView v) { m_net = std::move(v); }
    // Settings > Keyboard Shortcuts waiting for new keys: the action (keys::Action), or -1
    int capturingKey() const { return m_captureKey; }
    void stopCapture() { m_captureKey = -1; }
    bool aboutOpen() const { return m_aboutOpen; }
    void closeLicenseDialog() { m_licenseOpen = false; }
    bool licenseOpen() const { return m_licenseOpen; }
    void closeResults() { m_resultsOpen = false; }

private:
    // Old Intel OpenGL 2.1 drivers on Windows draw only the first of several vertex buffers
    // given in one frame: everything after it (the idle window, the side panel, menus) stays
    // invisible. There all lists go to the GPU as one (TOLGA_GL_MERGE=0/1 to force it off/on).
    bool m_mergeDrawLists = false;
    struct ImDrawList* m_merged = nullptr;
    void mergeDrawLists(struct ImDrawData* dd);
    void drawIdleScreen(OverlayActions& out);
    void drawControls(const PlayerState& st, bool fullscreen, const AirPlayView& airplay, OverlayActions& out);
    void drawAirPlayMenu(const AirPlayView& airplay, OverlayActions& out);
    void drawTitleBar(const PlayerState& st);
    void drawCloseButton(OverlayActions& out);
    void drawAddPhoneDialog(OverlayActions& out);
    void drawForgetPhoneDialog(OverlayActions& out);
    float topInset() const {
        if (m_fullscreen) return 0.0f;
        return m_customChrome ? kChromeH : m_titlebarOverlay ? 28.0f : 0.0f;
    }
    void drawWindowChrome(const PlayerState& st, OverlayActions& out);
    void drawSidePanel(const PlayerState& st, const AirPlayView& airplay, const OnlineView& online,
                       OverlayActions& out);
    void drawResultsDialog(const OnlineView& online, OverlayActions& out);
    bool delayCard(const char* id, double value, float inner, double& changed);
    // A group of the side panel that opens with a click (one open at a time): true while open,
    // and its cards are drawn without their own title then (endGroup after them)
    bool panelGroup(const char* id, const char* title, const std::string& value, float inner);
    void endGroup();
    std::string m_panelFold;   // the group open in the side panel ("" none)
    bool m_bareCards = false;  // drawing inside an open group: no card titles
    void equalizerCard(float inner, OverlayActions& out);
    void videoCards(const PlayerState& st, float inner, OverlayActions& out, bool sound = false);
    // (sound: a song plays; what only changes a picture is dimmed and can't be used)
    void drawPlaylist(const PlayerState& st, const PlaylistView& pl, OverlayActions& out);
    void openAccountForm(const OnlineView& online);
    void drawAccountForm(const OnlineView& online, float inner, OverlayActions& out);
    void drawSkipIntro(const PlayerState& st, double timePos, OverlayActions& out);
    float drawCastRoute(const CastRoute& route, float cx, float y);  // (under the cast screen's title)
    void drawCastScreen(const PlayerState& st, const CastStatus& cast);
    void drawPinDialog(const CastStatus& cast, OverlayActions& out);
    void drawLicenseDialog(const AirPlayView& airplay, OverlayActions& out);
    void drawAbout(const AirPlayView& airplay, OverlayActions& out);
    void drawGeneralTab(float inner, OverlayActions& out);
    void drawToast();
    void drawVolumeHud(const PlayerState& st);
    void drawNextUp(OverlayActions& out);
    void drawUrlDialog(OverlayActions& out);
    void drawNetworkDialog(OverlayActions& out);
    bool m_netOpen = false;
    NetworkView m_net;
    std::string m_netServer;                                   // the server being browsed ("" = the list)
    std::vector<std::pair<std::string, std::string>> m_netPath;  // folders: id, title
    std::string m_phone;                                        // a phone's files shown ("" none)
    int m_phoneTab = 0;                                         // 0 Recent, 1 Photos, 2 Music, 3 Files
    // Files: its folders as a tree: the listings come (key -> what is in it; "" the top), the
    // folders open, the listing asked for now
    std::map<std::string, std::vector<LinkFolder::Entry>> m_phoneTree;
    std::set<std::string> m_phoneOpen;
    std::string m_phoneAsked;
    bool m_phoneAsking = false;
    char m_smbBuf[512] = {};
    bool m_urlOpen = false, m_urlFirst = false;
    int m_captureKey = -1;
    std::string m_generalOpen;  // the group open in Settings > General ("" none)
    char m_urlBuf[4096] = {};
    std::string m_ytdlpCommand;  // shown in the Open URL dialog ("" = nothing to install)
    uint64_t m_copiedAt = 0;

    SDL_Window* m_window = nullptr;
    bool  m_barsShown = false;  // the playing bars were drawn moving (barsTick)
    bool  m_glowOn = false;
    float m_glowTarget = 0.0f, m_glowLevel = 0.0f, m_glowSlow = 0.0f;
    bool  m_glowHasCover = false;
    float m_glowAspect = 1.0f;
    std::vector<ImVec4> m_glowPalette;
    MusicSphere m_sphere;
    float m_sphereFlow = 0.0f, m_sphereRot = 0.0f;
    // The sphere moves on only every m_sphereEvery seconds: in between (mpv wakes the loop
    // about 20 times a second) the frame stays the same, and the render thread skips it
    float m_sphereEvery = 1.0f / 24.0f, m_sphereAccum = 1.0f;
    std::function<void(int, int, const std::vector<uint8_t>&)> m_sphereSink;
    ImDrawCallback m_sphereCallback = nullptr;
    ImDrawCallback m_glassCallback = nullptr;
    int m_glassInk = -1;
    bool m_seeThrough = false;  // -1: by the theme, 0: light ink, 1: dark ink (setGlassLuma)
    std::function<void(const SphereParams&)> m_sphereParamsSink;
    void drawGlow(const PlayerState& st, float dt);
    float    m_alpha = 1.0f;
    float    m_targetAlpha = 1.0f;
    bool     m_transition = false;  // (setTransition)
    float    m_pointerX = -1.0f, m_pointerY = -1.0f;
    bool     m_titlebarHeld = false;  // (holdTitlebar)
    int      m_sleepChoice = 0, m_sleepLeft = 0;  // (setSleepState)  // where the pointer was on the screen (motion events)
    uint64_t m_lastActivity = 0;
    uint64_t m_lastFrame = 0;
    bool     m_hoveringPanel = false;
    bool     m_menuOpen = false;

    // seek-bar drag state
    bool     m_dragging = false;
    double   m_dragPos = 0.0;
    double   m_lastSentSeek = -1.0;
    uint64_t m_lastSeekTime = 0;

    bool        m_panelOpen = false;
    PanelTab    m_panelTab = PanelTab::Subtitles;
    float       m_panelAnim = 0.0f;   // 0 = hidden, 1 = fully in
    float       m_panelVisibleW = 0.0f;
    // playlist (left side)
    bool        m_playlistOpen = false;
    bool        m_wasPlaylistOpen = false;  // (as it was the frame before: which panel opened last)
    float       m_playlistAnim = 0.0f;
    float       m_leftVisibleW = 0.0f;
    bool        m_chaptersTab = false;
    int         m_fbW = 0, m_fbH = 0;
    float       m_fbScale = 1.0f;
    float       m_uiScale = 1.0f;  // see setFramebuffer
    int         m_playlistSelected = -1;
    int         m_dragFrom = -1;     // playlist row being dragged
    int         m_aspectIdx = 0;
    int         m_cropIdx = 0;
    float       m_eqGains[10] = {};
    int         m_eqPreset = 0;        // index into the preset list, 0 = Manual
    uint64_t    m_lastEqSent = 0;
    bool        m_eqDragging = false;
    bool        m_resultsOpen = false;  // online subtitle results dialog
    int         m_selectedResult = -1;
    bool        m_accountOpen = false;  // ... or the OpenSubtitles account form
    std::string m_queryFor;             // file the query box was filled for
    char        m_queryBuf[256] = {};
    char        m_langBuf[64] = {};
    char        m_keyBuf[128] = {};
    char        m_userBuf[128] = {};
    char        m_passBuf[128] = {};
    static float panelWidth(float displayW);

    bool        m_titlebarOverlay = false;
    bool        m_customChrome = false;
    bool        m_maximized = false;
    bool        m_fullscreen = false;
    const Thumbnailer* m_thumbs = nullptr;
    const std::vector<std::string>* m_recent = nullptr;
    HomeView m_home;
    float m_homeScroll = 0.0f;
    bool m_homeMenu = false;
    std::string m_continueName, m_continueCount;
    Theme m_theme = Theme::System;
    void loadTheme();
    VideoQuality m_quality = VideoQuality::Automatic;
    MusicView m_musicView = MusicView::Automatic;
    bool m_nextEpisodes = true;
    bool m_remoteOn = false;
    std::string m_remoteToken;
    std::string m_remoteUrl, m_remoteProblem;
    bool m_remotePhone = false;
    bool m_addPhoneOpen = false;      // the home screen's "Add": this computer's code, for a phone to scan
    size_t m_addPhoneSeen = 0;        // ... the phones that were on when it opened (one more: it closes)
    std::string m_forgetPhoneId, m_forgetPhoneName;   // a phone's "x" on the home screen: asked first
    std::vector<unsigned char> m_qr;  // the QR code of m_remoteUrl: m_qrSize x m_qrSize, 1 = dark
    int m_qrSize = 0;
    void saveRemote();
    SubStyle m_subStyle;
    bool m_nightMode = false;  // (for this run only)
    bool m_pip = false;
    bool m_autoSubs = false;
    std::string m_audioDevice = "auto";
    bool m_passthrough = false;
    void saveAudioOutput();
    void setAutoSubtitles(bool on);
    void saveSubStyle();
    std::string m_nextName;
    int m_nextSecs = -1;
    void setNextEpisodes(bool on);
    bool m_onBattery = false;
    void setVideoQuality(VideoQuality q);
    void setMusicView(MusicView v);
    bool m_defaultAvailable = false;
    UpdateStatus m_update;
    bool m_updateAuto = true, m_updateStore = false;
    bool m_offerDefault = false;
    std::string m_defaultNote;
    std::function<void(int, int, const std::vector<uint8_t>&)> m_thumbSink;
    int         m_thumbIndex = -1;    // which preview was sent to the texture
    uint64_t    m_thumbGen = 0;       // ... of which file's previews (Thumbnailer::frameAt)
    std::vector<uint8_t> m_thumbPixels;

    std::string m_toast;
    uint64_t m_toastSerial = 0;
    uint64_t    m_toastUntil = 0;
    uint64_t    m_toastShownAt = 0;
    // the volume, big in the middle when it changes (keys, wheel, the slider, a phone, the media
    // keys): what it was last frame, until when it shows, the bar's level as it moves to the new one
    double      m_volSeen = -1.0;
    bool        m_muteSeen = false;
    std::string m_volPath;            // (another file: its own volume coming back isn't a change)
    uint64_t    m_volUntil = 0, m_volPathAt = 0;
    float       m_volShown = 0.0f;
    char        m_pinBuf[8] = {};
    bool        m_pinOpen = false;
    bool        m_pinChecking = false;
    bool        m_licenseOpen = false;
    AboutInfo   m_about;
    std::string m_licenseReflowed;  // license text with its hard line breaks joined into paragraphs
    std::string m_creditsReflowed;  // the same for the third-party notices
    bool        m_aboutOpen = false;
    int         m_aboutTab = 0;  // 0 license, 1 credits
    bool        m_licenseFirstFrame = false;
    char        m_licenseBuf[512] = {};
};
