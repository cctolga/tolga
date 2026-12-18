#pragma once

// Shared internals for the Overlay translation units: theme constants, colour + icon helpers,
// fonts, small widgets and per-setting file paths. Each Overlay*.cpp does `using namespace ovl;`.

#include "MpvPlayer.h"   // Track, PlaylistEntry
#include "MediaUtils.h"  // seriesKey
#include <imgui.h>
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace ovl {

inline constexpr uint64_t kHideAfterMs = 2000;
inline constexpr float    kFadeSeconds = 0.22f;
inline constexpr float    kPanelH = 92.0f;
inline constexpr float    kPanelBottom = 22.0f;
// the side panel and the playlist float this far from the window's edges, with round corners
inline constexpr float    kSidePanelGap = 10.0f;
inline constexpr float    kSidePanelRadius = 18.0f;
inline constexpr float    kBareTop = 36.0f;
extern bool g_light;

struct RowAction {
    const char* label = nullptr;      // nullptr: no action
    int64_t     busyId = -1;          // the track it is running for (-1 = none)
    float       progress = 0;         // 0..1
    std::string busyLabel;            // shown instead of the label while running
    int64_t     clicked = -1;         // set to the track whose action was clicked
    const std::vector<int64_t>* done = nullptr;  // tracks it was done for already (not offered again)
};

struct EqPreset { const char* name; float gains[10]; };
inline constexpr EqPreset kEqPresets[] = {
    {"Manual",         {0, 0, 0, 0, 0, 0, 0, 0, 0, 0}},
    {"Flat",           {0, 0, 0, 0, 0, 0, 0, 0, 0, 0}},
    {"Bass Booster",   {6, 5, 4, 2, 1, 0, 0, 0, 0, 0}},
    {"Bass Reducer",   {-6, -5, -4, -2, -1, 0, 0, 0, 0, 0}},
    {"Treble Booster", {0, 0, 0, 0, 0, 1, 2, 4, 5, 6}},
    {"Treble Reducer", {0, 0, 0, 0, 0, -1, -2, -4, -5, -6}},
    {"Vocal Booster",  {-2, -3, -3, 1, 4, 4, 3, 1, 0, -2}},
    {"Spoken Word",    {-3, -1, 0, 1, 3, 4, 4, 3, 1, -2}},
    {"Loudness",       {6, 4, 0, 0, -2, 0, -1, -5, 5, 1}},
    {"Rock",           {5, 4, 3, 1, -1, -1, 1, 3, 4, 5}},
    {"Pop",            {-1, 0, 2, 4, 4, 2, 0, -1, -1, -1}},
    {"Jazz",           {4, 3, 1, 2, -2, -2, 0, 1, 3, 4}},
    {"Classical",      {5, 4, 3, 2, -1, -1, 0, 2, 3, 4}},
    {"Electronic",     {4, 4, 1, 0, -2, 2, 1, 1, 4, 5}},
};

inline constexpr const char* kAspects[] = {"Default", "4:3", "16:9", "16:10", "21:9", "5:4"};
inline constexpr const char* kCrops[]   = {"None", "4:3", "16:9", "16:10", "21:9", "5:4"};
inline constexpr const char* kRotations[] = {"0\xC2\xB0", "90\xC2\xB0", "180\xC2\xB0", "270\xC2\xB0"};

ImVec4 TV(float r, float g, float b, float a);
ImU32 TC(int r, int g, int b, int a);
// Dims what was drawn since `from` (to the cursor's line, `w` wide): for a part that can't be
// used now (ImGui::BeginDisabled alone doesn't dim our own drawing)
void dimSince(ImVec2 from, float w);
ImU32 col(float r, float g, float b, float a, float alpha);
// A small label for the hovered item: centred above it, with room around the text and round
// corners, in the look's colors (ImGui's own sat on the pointer, tight and unpadded)
void tooltip(const char* fmt, ...) IM_FMTARGS(1);
std::string formatTime(double t);
void iconPlay(ImDrawList* dl, ImVec2 c, float s, ImU32 color);
void iconPause(ImDrawList* dl, ImVec2 c, float s, ImU32 color);
void iconSkip(ImDrawList* dl, ImVec2 c, float s, ImU32 color, bool forward);
void iconVolume(ImDrawList* dl, ImVec2 c, float s, ImU32 color, double volume, bool muted);
void iconPip(ImDrawList* dl, ImVec2 c, float s, ImU32 col, bool on);
void iconFullscreen(ImDrawList* dl, ImVec2 c, float s, ImU32 color, bool exit);
void iconSubtitles(ImDrawList* dl, ImVec2 c, float s, ImU32 color, bool on);
void roundedTriangle(ImDrawList* dl, ImVec2 a, ImVec2 b, ImVec2 c, float r, ImU32 color);
void iconCast(ImDrawList* dl, ImVec2 c, float s, ImU32 color, bool active, const float* waveAlpha = nullptr);
void iconGear(ImDrawList* dl, ImVec2 c, float s, ImU32 color, bool active);
void iconPlaylist(ImDrawList* dl, ImVec2 c, float s, ImU32 color, bool active);
void iconFolder(ImDrawList* dl, ImVec2 c, float s, ImU32 color, bool active);   // Files: a folder
bool iconButton(const char* id, ImVec2 center, float radius, float alpha);
// Liquid Glass touches for the controls on the glass
// A value easing towards `target` (0..1 or a position), kept per `key` in the current window
// across frames; while it moves, g_uiAnimUntil keeps the overlay drawing. `rate`: per second.
float animateTo(ImGuiID key, float target, float rate, bool snapFirst = false);
extern uint64_t g_uiAnimUntil;  // (SDL ticks)
// A little pane of glass over what is behind: `fill` tinted body, a light upper half, a bright rim
void glassBlob(ImDrawList* dl, ImVec2 a, ImVec2 b, float r, ImU32 fill, float alpha);
// Apple's slider handle: a white pill at rest; held, it swells into a clear lens with a bright
// rim that shows the track through it, magnified. `c`: its centre on the track (trackA ..
// trackB, `thick` wide, in `back`; filled in `fill` between fillA and fillB along it, screen x
// for a level track, y for an upright one). `id`: the slider's item (keeps the animation).
void liquidKnob(ImDrawList* dl, ImVec2 c, ImGuiID id, bool shown, bool held, float alpha, ImVec2 trackA,
                ImVec2 trackB, float thick, ImU32 back, float fillA, float fillB, ImU32 fill);
bool thinSlider(const char* id, ImVec2 pos, float width, float& value, float alpha, bool* released = nullptr, float* hoverValue = nullptr);
const char* findSystemFont();
std::vector<const char*> findFallbackFonts();
void applyThemeColors();
std::string settingFile(const char* name);
std::string themeFile();
std::string qualityFile();
std::string musicViewFile();
std::string nextEpisodeFile();
std::string subStyleFile();
std::string autoSubsFile();
std::string audioOutputFile();
std::string remoteFile();
void drawAppIcon(ImDrawList* dl, ImVec2 o, float s);
std::string reflowText(const std::string& text, bool license);
std::string languageName(const std::string& code);
std::string fileName(const std::string& path);
bool displayable(const std::string& text);
std::string trackText(const Track& t);
bool toggleSwitch(const char* id, ImVec2 pos, bool on);
bool pillButton(const char* label, ImVec2 pos, float height = 34.0f);
void iconPicture(ImDrawList* dl, ImVec2 c, ImU32 col);
void iconWaveform(ImDrawList* dl, ImVec2 c, ImU32 col);
void iconBubble(ImDrawList* dl, ImVec2 c, ImU32 col);
bool trackList(const char* id, const std::vector<const Track*>& tracks, int64_t selected, bool withNone, float width, int64_t& picked, bool (*notHere)(const Track&) = nullptr, const char* notHereLabel = nullptr, RowAction* action = nullptr);
bool choiceList(const char* id, const std::vector<std::string>& labels, int selected, float width, int& picked);
bool foldHeader(const char* id, const char* title, const std::string& value, float width, bool open);
bool sectionHeader(const char* number, const char* title, float width, const bool* toggle);
bool textField(const char* id, char* buf, size_t size, float width, ImGuiInputTextFlags flags = 0, const char* hint = nullptr);
void label(const char* text);
bool backHeader(const char* title);
void iconClock(ImDrawList* dl, ImVec2 c, ImU32 col);
void iconSliders(ImDrawList* dl, ImVec2 c, ImU32 col);
ImVec2 card(float width, float height);
void iconAspect(ImDrawList* dl, ImVec2 c, ImU32 col);
void iconCrop(ImDrawList* dl, ImVec2 c, ImU32 col);
void iconRotate(ImDrawList* dl, ImVec2 c, ImU32 col);
void iconSpeed(ImDrawList* dl, ImVec2 c, ImU32 col);
void iconChip(ImDrawList* dl, ImVec2 c, ImU32 col);
int segmented(const char* id, const char* const* labels, int count, int selected, ImVec2 pos, float maxW);
std::string clockText(double t);
void iconRepeat(ImDrawList* dl, ImVec2 c, ImU32 col, bool one);
void iconShuffle(ImDrawList* dl, ImVec2 c, ImU32 col);
void iconSort(ImDrawList* dl, ImVec2 c, ImU32 col);
void iconTrash(ImDrawList* dl, ImVec2 c, ImU32 col);
void iconChapters(ImDrawList* dl, ImVec2 c, ImU32 col);
bool footerButton(const char* id, ImVec2 c, bool active, void (*draw)(ImDrawList*, ImVec2, ImU32));
std::string displayName(const PlaylistEntry& e);
std::string prettyDate(const std::string& iso);
bool textButton(const char* label, ImVec2 rightEdge, ImU32 color, bool enabled, float* widthOut);

}  // namespace ovl
