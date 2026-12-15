// Tolga Player for iPhone and iPad: the first, small version.
//
// The same playback core as the desktop app (MpvPlayer, libmpv + FFmpeg), drawn through
// mpv's render API on SDL's OpenGL ES 3 context. The controls are drawn with Dear ImGui's
// draw lists and made for touch: tap to show them, double-tap the sides to skip 10 s,
// drag the bar to seek. Files come from the Files app (the Open button) or from
// "Open in Tolga" / AirDrop / the Share sheet (SDL hands them over as dropped files).
//
// TOLGA_TRACE-style logging goes to stderr, which Xcode shows in its console.
#define SDL_MAIN_USE_CALLBACKS 1
#include <SDL3/SDL.h>
#include <SDL3/SDL_main.h>

#define GLES_SILENCE_DEPRECATION
#include <OpenGLES/ES3/gl.h>

#import <AVFoundation/AVFoundation.h>
#import <MediaPlayer/MediaPlayer.h>
#import <UIKit/UIKit.h>
#import <UniformTypeIdentifiers/UniformTypeIdentifiers.h>

#include <imgui.h>
#include <imgui_impl_opengl3.h>
#include <imgui_impl_sdl3.h>

#include "I18n.h"
#include "MpvPlayer.h"
#include "tolga/AirPlayApi.h"

#include <algorithm>
#include <cmath>
#include <memory>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <string>
#include <vector>

namespace {

struct State {
    SDL_Window* window = nullptr;
    SDL_GLContext gl = nullptr;
    MpvPlayer player;
    bool renderOk = false;
    bool background = false;          // no OpenGL drawing allowed in the background on iOS

    std::mutex pendingMutex;          // files from the picker / "Open in", loaded on the next frame
    std::vector<std::pair<std::string, bool>> pending;   // path, added to the list (not played now)
    bool pickAppend = false;          // the picker was opened from the playlist's +

    bool controls = true;             // the controls are shown
    Uint64 controlsUntil = 0;         // hidden after this while playing
    bool scrubbing = false;           // a finger is on the seek bar
    double scrubTime = 0.0;
    Uint64 lastTapMs = 0;             // for double taps
    float lastTapX = 0.0f;
    std::string flash;                // "-10 s" / "+10 s", shown for a moment
    Uint64 flashUntil = 0;
    Uint64 statsAt = 0;               // when to log how the file is being decoded

    int64_t videoBeforeBackground = 0; // the picture track, switched off while in the background

    std::unique_ptr<AirPlay> airplay;  // the AirPlay / Google Cast module (null: none in this build)
    CastStatus cast;                   // its status, read every frame
    bool pinAsked = false;             // the code prompt is up for this NeedPin
    bool castScrubbing = false;        // a finger on the TV's seek bar
    std::string note;                  // a short message in the middle (why a cast can't start...)
    Uint64 noteUntil = 0;
    double castScrubTime = 0.0;
    Uint64 nowPlayingAt = 0;          // the lock screen's "Now Playing" last sent
    std::string nowPlayingKey;        // what it showed: sent again when this changes

    int panel = 0;                    // 0: none, 1: playlist, 2: settings
    float panelAnim = 0.0f;           // 0..1, slides in
    float panelScroll = 0.0f;
    bool panelDrag = false;           // a finger is moving the list
    float panelDragY = 0.0f;
};
State* g = nullptr;

void showControls(Uint64 now) {
    g->controls = true;
    g->controlsUntil = now + 3500;
}

void queueFile(const std::string& path, bool append = false) {
    std::lock_guard<std::mutex> lock(g->pendingMutex);
    g->pending.emplace_back(path, append);
}

std::string fmtTime(double seconds) {
    if (!(seconds >= 0.0)) seconds = 0.0;
    const long s = static_cast<long>(seconds);
    char buf[32];
    if (s >= 3600) std::snprintf(buf, sizeof buf, "%ld:%02ld:%02ld", s / 3600, (s / 60) % 60, s % 60);
    else std::snprintf(buf, sizeof buf, "%ld:%02ld", s / 60, s % 60);
    return buf;
}

void* glProc(void*, const char* name) {
    return reinterpret_cast<void*>(SDL_GL_GetProcAddress(name));
}

}  // namespace

// ---------------------------------------------------------------- Files app picker
@interface TolgaPicker : NSObject <UIDocumentPickerDelegate>
@end
@implementation TolgaPicker
- (void)documentPicker:(UIDocumentPickerViewController*)controller didPickDocumentsAtURLs:(NSArray<NSURL*>*)urls {
    for (NSURL* url in urls) {
        // the file stays where it is (iCloud Drive, a USB drive, another app's folder): the
        // access is kept open while the app runs, mpv reads it from there
        const bool access = [url startAccessingSecurityScopedResource];
        std::fprintf(stderr, "[ios] picked %s (access %s)\n", url.path.UTF8String, access ? "yes" : "no");
        queueFile(url.path.UTF8String, g->pickAppend);
    }
}
@end
static TolgaPicker* g_picker = nil;

static void openPicker(bool append = false) {
    g->pickAppend = append;
    SDL_PropertiesID props = SDL_GetWindowProperties(g->window);
    UIWindow* window = (__bridge UIWindow*)SDL_GetPointerProperty(props, SDL_PROP_WINDOW_UIKIT_WINDOW_POINTER, nullptr);
    UIViewController* root = window.rootViewController;
    if (!root) {
        std::fprintf(stderr, "[ios] no view controller to show the file picker on\n");
        return;
    }
    NSMutableArray<UTType*>* types = [NSMutableArray arrayWithObject:UTTypeAudiovisualContent];
    for (NSString* ext in @[ @"mkv", @"webm", @"avi", @"flv", @"wmv", @"ts", @"m2ts", @"mts", @"ogv", @"rmvb",
                             @"vob", @"mpg", @"mpeg", @"3gp", @"flac", @"opus", @"ogg", @"srt", @"ass" ])
        if (UTType* t = [UTType typeWithFilenameExtension:ext]) [types addObject:t];
    UIDocumentPickerViewController* picker =
        [[UIDocumentPickerViewController alloc] initForOpeningContentTypes:types asCopy:NO];
    if (!g_picker) g_picker = [TolgaPicker new];
    picker.delegate = g_picker;
    picker.allowsMultipleSelection = YES;
    [root presentViewController:picker animated:YES completion:nil];
}

// ---------------------------------------------------------------- the TV's code (AirPlay pairing)
static UIViewController* rootViewController() {
    SDL_PropertiesID props = SDL_GetWindowProperties(g->window);
    UIWindow* window = (__bridge UIWindow*)SDL_GetPointerProperty(props, SDL_PROP_WINDOW_UIKIT_WINDOW_POINTER, nullptr);
    UIViewController* vc = window.rootViewController;
    while (vc.presentedViewController) vc = vc.presentedViewController;
    return vc;
}

// The Apple TV shows a four-digit code the first time: the system's own prompt, with the number pad.
static void askForPin(bool again) {
    UIViewController* root = rootViewController();
    if (!root) return;
    NSString* message = [NSString stringWithUTF8String:again ? T("That code didn't work. Enter the new one.")
                                                             : T("Enter the code shown on your TV.")];
    UIAlertController* alert = [UIAlertController alertControllerWithTitle:@"AirPlay" message:message
                                                            preferredStyle:UIAlertControllerStyleAlert];
    [alert addTextFieldWithConfigurationHandler:^(UITextField* field) {
        field.keyboardType = UIKeyboardTypeNumberPad;
        field.textContentType = UITextContentTypeOneTimeCode;
    }];
    __weak UIAlertController* weakAlert = alert;
    [alert addAction:[UIAlertAction actionWithTitle:[NSString stringWithUTF8String:T("Cancel")]
                                              style:UIAlertActionStyleCancel
                                            handler:^(UIAlertAction*) {
                                                if (g->airplay) g->airplay->stopCast();
                                            }]];
    [alert addAction:[UIAlertAction actionWithTitle:@"OK" style:UIAlertActionStyleDefault handler:^(UIAlertAction*) {
        NSString* pin = weakAlert.textFields.firstObject.text ?: @"";
        if (g->airplay) g->airplay->submitPin(pin.UTF8String);
    }]];
    [root presentViewController:alert animated:YES completion:nil];
}

// ---------------------------------------------------------------- drawing helpers
namespace {

const ImU32 kGlassFill = IM_COL32(255, 255, 255, 40);
const ImU32 kGlassRim = IM_COL32(255, 255, 255, 90);
const ImU32 kWhite = IM_COL32(255, 255, 255, 255);
const ImU32 kSoftWhite = IM_COL32(255, 255, 255, 200);

bool inRect(ImVec2 p, ImVec2 a, ImVec2 b) { return p.x >= a.x && p.x <= b.x && p.y >= a.y && p.y <= b.y; }

// a tap that started and ended on this rectangle (fingers have no hover)
bool tapped(ImVec2 a, ImVec2 b) {
    const ImGuiIO& io = ImGui::GetIO();
    return io.MouseReleased[0] && io.MouseDragMaxDistanceSqr[0] < 20.0f * 20.0f && inRect(io.MouseClickedPos[0], a, b);
}

void pill(ImDrawList* dl, ImVec2 a, ImVec2 b, float r) {
    dl->AddRectFilled(a, b, kGlassFill, r);
    dl->AddRect(a, b, kGlassRim, r, 0, 1.0f);
}

void centeredText(ImDrawList* dl, ImVec2 c, ImU32 col, const char* text, float size = 0.0f) {
    ImFont* font = ImGui::GetFont();
    if (size <= 0.0f) size = ImGui::GetFontSize();
    const ImVec2 ts = font->CalcTextSizeA(size, FLT_MAX, 0.0f, text);
    dl->AddText(font, size, ImVec2(c.x - ts.x * 0.5f, c.y - ts.y * 0.5f), col, text);
}

void playIcon(ImDrawList* dl, ImVec2 c, float s, ImU32 col) {
    dl->AddTriangleFilled(ImVec2(c.x - s * 0.35f, c.y - s * 0.5f), ImVec2(c.x - s * 0.35f, c.y + s * 0.5f),
                          ImVec2(c.x + s * 0.55f, c.y), col);
}
void pauseIcon(ImDrawList* dl, ImVec2 c, float s, ImU32 col) {
    const float w = s * 0.28f;
    dl->AddRectFilled(ImVec2(c.x - s * 0.4f, c.y - s * 0.5f), ImVec2(c.x - s * 0.4f + w, c.y + s * 0.5f), col, 2.0f);
    dl->AddRectFilled(ImVec2(c.x + s * 0.4f - w, c.y - s * 0.5f), ImVec2(c.x + s * 0.4f, c.y + s * 0.5f), col, 2.0f);
}

// ---------------------------------------------------------------- the screens
void drawIdle(ImDrawList* dl, ImVec2 size) {
    const ImVec2 c(size.x * 0.5f, size.y * 0.5f);
    centeredText(dl, ImVec2(c.x, c.y - 70), kWhite, "Tolga Player", 34.0f);
    const ImVec2 a(c.x - 110, c.y - 26), b(c.x + 110, c.y + 26);
    pill(dl, a, b, 26.0f);
    centeredText(dl, c, kWhite, T("Open File..."), 19.0f);
    centeredText(dl, ImVec2(c.x, c.y + 62), kSoftWhite, "Files, AirDrop, Share", 15.0f);
    if (tapped(a, b)) openPicker();
}

const ImU32 kAccent = IM_COL32(10, 132, 255, 255);        // the system's blue: what is chosen
const ImU32 kPanelFill = IM_COL32(28, 28, 32, 215);       // darker than the bar: long text on it
const ImU32 kMuted = IM_COL32(255, 255, 255, 140);

std::string fileName(const std::string& path) {
    const size_t slash = path.find_last_of('/');
    return slash == std::string::npos ? path : path.substr(slash + 1);
}

// small line icons (no icon font yet)
void listIcon(ImDrawList* dl, ImVec2 c, ImU32 col) {
    for (int i = -1; i <= 1; ++i) {
        dl->AddCircleFilled(ImVec2(c.x - 8, c.y + i * 6), 1.6f, col);
        dl->AddLine(ImVec2(c.x - 4, c.y + i * 6), ImVec2(c.x + 9, c.y + i * 6), col, 2.0f);
    }
}
void slidersIcon(ImDrawList* dl, ImVec2 c, ImU32 col) {
    dl->AddLine(ImVec2(c.x - 9, c.y - 4), ImVec2(c.x + 9, c.y - 4), col, 2.0f);
    dl->AddLine(ImVec2(c.x - 9, c.y + 5), ImVec2(c.x + 9, c.y + 5), col, 2.0f);
    dl->AddCircleFilled(ImVec2(c.x - 3, c.y - 4), 3.6f, col);
    dl->AddCircleFilled(ImVec2(c.x + 4, c.y + 5), 3.6f, col);
}
void checkMark(ImDrawList* dl, ImVec2 c, ImU32 col) {
    dl->AddLine(ImVec2(c.x - 6, c.y), ImVec2(c.x - 2, c.y + 4), col, 2.2f);
    dl->AddLine(ImVec2(c.x - 2, c.y + 4), ImVec2(c.x + 7, c.y - 5), col, 2.2f);
}

// the TV button: a screen with a triangle under it (the AirPlay sign)
void tvIcon(ImDrawList* dl, ImVec2 c, ImU32 col) {
    dl->AddRect(ImVec2(c.x - 10, c.y - 9), ImVec2(c.x + 10, c.y + 4), col, 2.5f, 0, 2.0f);
    dl->AddTriangleFilled(ImVec2(c.x - 6, c.y + 10), ImVec2(c.x + 6, c.y + 10), ImVec2(c.x, c.y + 3), col);
}

// The tracks as the AirPlay module gets them (as the desktop app's castTracksOf)
std::vector<CastTrack> castTracks(const PlayerState& st) {
    std::vector<CastTrack> tracks;
    for (const Track& t : st.tracks) {
        tracks.push_back({t.id, t.type, t.ffIndex, t.codec, t.lang, t.title, t.externalFile, t.selected});
        tracks.back().channels = t.channels;
    }
    return tracks;
}

void startCastTo(const AirPlayTarget& d, Uint64 now) {
    const PlayerState& st = g->player.state();
    if (!g->airplay) return;
    if (!g->airplay->castingAllowed()) {
        g->note = T("AirPlay trial ended");
        g->noteUntil = now + 3000;
        return;
    }
    const std::vector<CastTrack> tracks = castTracks(st);
    std::string reason;
    if (!g->airplay->canCast(st.path, tracks, reason)) {
        std::fprintf(stderr, "[cast] %s: not castable: %s\n", d.name.c_str(), reason.c_str());
        g->note = T(reason.c_str());
        g->noteUntil = now + 5000;
        return;
    }
    std::fprintf(stderr, "[cast] to %s (%s) from %.1f s\n", d.name.c_str(), d.model.c_str(), st.timePos);
    g->player.setPause(true);   // the TV plays it now
    g->airplay->startCast(d.deviceId, st.path, st.timePos, st.duration, tracks, 0.0);
    g->panel = 0;
}

// where the open panel is: a floating side panel when the phone lies sideways (and on iPad),
// a sheet from the bottom when it stands, starting under the picture so the film stays in view
void panelRect(ImVec2 size, const SDL_Rect& safe, ImVec2& a, ImVec2& b) {
    const PlayerState& st = g->player.state();
    const float aspect = st.videoW > 0 && st.videoH > 0 ? static_cast<float>(st.videoW) / st.videoH : 16.0f / 9.0f;
    const float pictureBottom = size.y * 0.5f + std::min(size.y, size.x / aspect) * 0.5f;
    if (size.x > size.y) {
        const float w = std::min(340.0f, safe.w * 0.46f);
        a = ImVec2(safe.x + safe.w - w - 10.0f, safe.y + 62.0f);   // under the top row's buttons
        b = ImVec2(safe.x + safe.w - 10.0f, safe.y + safe.h - 10.0f);
    } else {
        a = ImVec2(safe.x + 8.0f, std::clamp(pictureBottom + 8.0f, size.y * 0.40f, size.y * 0.58f));
        b = ImVec2(safe.x + safe.w - 8.0f, safe.y + safe.h - 8.0f);
    }
}

// The playlist or the settings: a list a finger scrolls; a short tap on a row picks it.
void drawPanel(ImDrawList* dl, ImVec2 size, const SDL_Rect& safe, Uint64 now) {
    ImGuiIO& io = ImGui::GetIO();
    MpvPlayer& p = g->player;
    const PlayerState& st = p.state();
    ImVec2 a, b;
    panelRect(size, safe, a, b);
    // slide in from the side (or from below)
    g->panelAnim = std::min(1.0f, g->panelAnim + io.DeltaTime * 7.0f);
    const float ease = 1.0f - (1.0f - g->panelAnim) * (1.0f - g->panelAnim);
    const bool side = size.x > size.y;
    const float off = (1.0f - ease) * (side ? (b.x - a.x + 20.0f) : (b.y - a.y + 20.0f));
    if (side) { a.x += off; b.x += off; } else { a.y += off; b.y += off; }

    dl->AddRectFilled(a, b, kPanelFill, 18.0f);
    dl->AddRect(a, b, kGlassRim, 18.0f, 0, 1.0f);

    // header: the name, and + on the playlist (adds files to it)
    const bool playlist = g->panel == 1;
    const char* heading = playlist ? T("Playlist") : g->panel == 2 ? T("Settings") : "AirPlay";
    dl->AddText(ImGui::GetFont(), 20.0f, ImVec2(a.x + 18, a.y + 16), kWhite, heading);
    if (playlist) {
        const ImVec2 pc(b.x - 34, a.y + 28);
        dl->AddCircleFilled(pc, 17, kGlassFill, 32);
        centeredText(dl, pc, kWhite, "+", 22.0f);
        if (tapped(ImVec2(pc.x - 20, pc.y - 20), ImVec2(pc.x + 20, pc.y + 20))) openPicker(true);
    }
    const float top = a.y + 56.0f, bottom = b.y - 10.0f;
    dl->AddLine(ImVec2(a.x + 14, top - 4), ImVec2(b.x - 14, top - 4), IM_COL32(255, 255, 255, 30), 1.0f);

    // scrolling: a finger that went down on the list moves it
    const bool pressInList = inRect(io.MouseClickedPos[0], ImVec2(a.x, top), ImVec2(b.x, bottom));
    if (io.MouseClicked[0] && pressInList) { g->panelDrag = true; g->panelDragY = io.MousePos.y; }
    if (g->panelDrag) {
        if (io.MouseDown[0] && io.MousePos.y > -FLT_MAX * 0.5f) {
            g->panelScroll -= io.MousePos.y - g->panelDragY;
            g->panelDragY = io.MousePos.y;
        } else if (!io.MouseDown[0]) {
            g->panelDrag = false;
        }
    }
    const bool tap = io.MouseReleased[0] && io.MouseDragMaxDistanceSqr[0] < 14.0f * 14.0f && pressInList;

    // the rows: laid out, drawn and hit in one go
    float y = top - g->panelScroll;
    dl->PushClipRect(ImVec2(a.x, top), ImVec2(b.x, bottom), true);
    auto header = [&](const char* text) {
        dl->AddText(ImGui::GetFont(), 14.0f, ImVec2(a.x + 18, y + 14), kMuted, text);
        y += 38.0f;
    };
    auto row = [&](const std::string& text, bool chosen) {
        const ImVec2 ra(a.x + 8, y), rb(b.x - 8, y + 46.0f);
        const bool hit = tap && inRect(io.MouseClickedPos[0], ra, rb);
        if (hit || (io.MouseDown[0] && !g->panelDrag && inRect(io.MouseClickedPos[0], ra, rb)))
            dl->AddRectFilled(ra, rb, IM_COL32(255, 255, 255, 30), 10.0f);
        dl->PushClipRect(ra, ImVec2(rb.x - 34, rb.y), true);
        dl->AddText(ImGui::GetFont(), 16.0f, ImVec2(ra.x + 10, y + 13), chosen ? kAccent : kWhite, text.c_str());
        dl->PopClipRect();
        if (chosen) checkMark(dl, ImVec2(rb.x - 18, y + 23), kAccent);
        y += 46.0f;
        return hit;
    };

    if (g->panel == 3) {   // the TVs on the network
        const std::vector<AirPlayTarget> devices = g->airplay ? g->airplay->devices() : std::vector<AirPlayTarget>{};
        if (!g->airplay) {
            header(T("This build has no AirPlay."));
        } else if (devices.empty()) {
            header(g->airplay->searching() ? T("Looking for Apple TVs...") : T("No AirPlay devices found"));
        }
        for (const AirPlayTarget& d : devices) {
            if (!d.video) continue;   // speakers: not for films
            const bool on = g->cast.active() && g->cast.deviceId == d.deviceId;
            if (row(d.model.empty() ? d.name : d.name + "   " + d.model, on) && !on) startCastTo(d, now);
        }
        if (g->airplay) {
            const LicenseInfo lic = g->airplay->license();
            if (lic.state == LicenseInfo::State::Trial) {
                header(lic.trialDaysLeft == 1 ? T("AirPlay trial: 1 day left")
                                              : TF("AirPlay trial: {} days left", {std::to_string(lic.trialDaysLeft)}).c_str());
            }
        }
    } else if (playlist) {
        for (size_t i = 0; i < st.playlist.size(); ++i) {
            const PlaylistEntry& e = st.playlist[i];
            const std::string name = std::to_string(i + 1) + "   " + (e.title.empty() ? fileName(e.path) : e.title);
            if (row(name, e.current) && !e.current) p.playIndex(static_cast<int>(i));
        }
    } else {
        header(T("Subtitles"));
        bool anySub = false;
        for (const Track& t : st.tracks) anySub |= t.type == "sub" && t.selected;
        if (row(T("Off"), !anySub)) p.selectSubtitle(-1);
        for (const Track& t : st.tracks)
            if (t.type == "sub" && row(t.label(), t.selected)) p.selectSubtitle(t.id);
        header(T("Audio"));
        for (const Track& t : st.tracks)
            if (t.type == "audio" && row(t.label(), t.selected)) p.selectAudio(t.id);
        header(T("Speed"));
        // the speeds as one row of capsules
        static const double kSpeeds[] = {0.5, 0.75, 1.0, 1.25, 1.5, 2.0};
        const float gap = 6.0f, cw = ((b.x - a.x) - 28.0f - gap * 5) / 6.0f;
        for (int i = 0; i < 6; ++i) {
            const ImVec2 ca(a.x + 14 + i * (cw + gap), y + 4), cb(ca.x + cw, y + 40);
            const bool chosen = std::fabs(st.speed - kSpeeds[i]) < 0.01;
            dl->AddRectFilled(ca, cb, chosen ? kAccent : kGlassFill, 18.0f);
            char label[16];
            std::snprintf(label, sizeof label, "%g", kSpeeds[i]);
            centeredText(dl, ImVec2((ca.x + cb.x) * 0.5f, (ca.y + cb.y) * 0.5f), kWhite, label, 15.0f);
            if (tap && inRect(io.MouseClickedPos[0], ca, cb)) p.setSpeed(kSpeeds[i]);
        }
        y += 48.0f;
    }
    dl->PopClipRect();
    // keep the list inside the panel
    const float content = y + g->panelScroll - top;
    g->panelScroll = std::clamp(g->panelScroll, 0.0f, std::max(0.0f, content - (bottom - top)));
}

void openPanel(int which, Uint64 now) {
    g->panel = g->panel == which ? 0 : which;
    g->panelAnim = 0.0f;
    g->panelScroll = 0.0f;
    g->panelDrag = false;
    showControls(now);
}

void drawPlayer(ImDrawList* dl, ImVec2 size, const SDL_Rect& safe, Uint64 now) {
    ImGuiIO& io = ImGui::GetIO();
    MpvPlayer& p = g->player;
    const PlayerState& st = p.state();

    // where the controls are (also used to tell a tap on the video from a tap on a control)
    const float barH = 66.0f;
    const ImVec2 barA(safe.x + 16.0f, safe.y + safe.h - barH - 10.0f), barB(safe.x + safe.w - 16.0f, safe.y + safe.h - 10.0f);
    const ImVec2 topA(safe.x + 14.0f, safe.y + 10.0f), topB(safe.x + safe.w - 14.0f, safe.y + 52.0f);
    const ImVec2 c(size.x * 0.5f, size.y * 0.5f);
    const float bigR = 38.0f, smallR = 28.0f, gap = 92.0f;
    const ImVec2 backC(c.x - gap, c.y), fwdC(c.x + gap, c.y);
    // top right: playlist, settings
    const ImVec2 setC(topB.x - 21.0f, (topA.y + topB.y) * 0.5f), listC(setC.x - 50.0f, setC.y), tvC(listC.x - 50.0f, setC.y);
    ImVec2 panA, panB;
    panelRect(size, safe, panA, panB);
    const bool panel = g->panel != 0;
    if (panel) g->controls = true;   // the panel stays until it is closed
    auto onControl = [&](ImVec2 pt) {
        if (!g->controls) return false;
        if (inRect(pt, topA, topB)) return true;
        if (panel) return inRect(pt, panA, panB);
        return inRect(pt, barA, barB) || (std::fabs(pt.y - c.y) < bigR + 6 && std::fabs(pt.x - c.x) < gap + smallR + 6);
    };

    // taps on the video: with a panel open, one closes it; else one shows/hides the controls,
    // two on a side skip 10 s
    if (io.MouseReleased[0] && io.MouseDragMaxDistanceSqr[0] < 20.0f * 20.0f && !g->scrubbing &&
        !onControl(io.MouseClickedPos[0])) {
        const float x = io.MouseClickedPos[0].x;
        const bool side = x < size.x * 0.33f || x > size.x * 0.67f;
        if (panel) {
            g->panel = 0;
            showControls(now);
        } else if (side && now - g->lastTapMs < 320 && std::fabs(x - g->lastTapX) < 80.0f) {
            const double step = x < size.x * 0.5f ? -10.0 : 10.0;
            p.seekRelative(step);
            g->flash = step < 0 ? "-10 s" : "+10 s";
            g->flashUntil = now + 700;
            g->lastTapMs = 0;
            g->controls = !g->controls;  // undo the first tap's toggle
            if (g->controls) showControls(now);
        } else {
            g->lastTapMs = now;
            g->lastTapX = x;
            if (g->controls) g->controls = false;
            else showControls(now);
        }
    }
    if (g->controls && !panel && !st.paused && !g->scrubbing && now > g->controlsUntil) g->controls = false;

    if (now < g->flashUntil) {
        const ImVec2 fc(g->lastTapX < size.x * 0.5f ? size.x * 0.2f : size.x * 0.8f, c.y);
        pill(dl, ImVec2(fc.x - 56, fc.y - 24), ImVec2(fc.x + 56, fc.y + 24), 24.0f);
        centeredText(dl, fc, kWhite, g->flash.c_str(), 19.0f);
    }
    if (!g->controls) return;

    // a light shade, so the white controls read on a bright picture
    dl->AddRectFilled(ImVec2(0, 0), size, IM_COL32(0, 0, 0, 70));

    // top: open, title, playlist, settings
    const ImVec2 openA = topA, openB(topA.x + 42.0f, topB.y);
    pill(dl, openA, openB, 21.0f);
    centeredText(dl, ImVec2((openA.x + openB.x) * 0.5f, (openA.y + openB.y) * 0.5f), kWhite, "+", 24.0f);
    if (tapped(openA, openB)) openPicker();
    for (int i = 0; i < 3; ++i) {   // playlist (1), settings (2), TV (3)
        const ImVec2 bc = i == 0 ? listC : i == 1 ? setC : tvC;
        const bool on = g->panel == i + 1;
        dl->AddCircleFilled(bc, 21.0f, on ? IM_COL32(255, 255, 255, 230) : kGlassFill, 40);
        dl->AddCircle(bc, 21.0f, kGlassRim, 40, 1.0f);
        const ImU32 ink = on ? IM_COL32(20, 20, 24, 255) : kWhite;
        if (i == 0) listIcon(dl, bc, ink);
        else if (i == 1) slidersIcon(dl, bc, ink);
        else tvIcon(dl, bc, ink);
        if (tapped(ImVec2(bc.x - 22, bc.y - 22), ImVec2(bc.x + 22, bc.y + 22))) {
            if (i == 2 && g->airplay) g->airplay->refresh();
            openPanel(i + 1, now);
        }
    }
    const std::string title = st.title.empty() ? fileName(st.path) : st.title;
    const float titleEnd = (panel && size.x > size.y ? std::min(tvC.x - 30.0f, panA.x - 10.0f) : tvC.x - 30.0f);
    dl->PushClipRect(ImVec2(openB.x + 12, topA.y), ImVec2(titleEnd, topB.y), true);
    dl->AddText(ImGui::GetFont(), 16.0f, ImVec2(openB.x + 14, topA.y + 11), kWhite, title.c_str());
    dl->PopClipRect();

    if (panel) {   // the panel covers the middle and the bar: the video plays on beside it
        drawPanel(dl, size, safe, now);
        return;
    }

    // centre: -10, play/pause, +10
    dl->AddCircleFilled(c, bigR, kGlassFill, 48);
    dl->AddCircle(c, bigR, kGlassRim, 48, 1.0f);
    if (st.paused || st.ended) playIcon(dl, ImVec2(c.x + 3, c.y), 30.0f, kWhite);
    else pauseIcon(dl, c, 28.0f, kWhite);
    if (tapped(ImVec2(c.x - bigR, c.y - bigR), ImVec2(c.x + bigR, c.y + bigR))) {
        p.togglePause();
        showControls(now);
    }
    for (int i = 0; i < 2; ++i) {
        const ImVec2 bc = i == 0 ? backC : fwdC;
        dl->AddCircleFilled(bc, smallR, kGlassFill, 40);
        dl->AddCircle(bc, smallR, kGlassRim, 40, 1.0f);
        centeredText(dl, bc, kWhite, i == 0 ? "-10" : "+10", 17.0f);
        if (tapped(ImVec2(bc.x - smallR, bc.y - smallR), ImVec2(bc.x + smallR, bc.y + smallR))) {
            p.seekRelative(i == 0 ? -10.0 : 10.0);
            showControls(now);
        }
    }

    // bottom: time, seek bar, time left
    pill(dl, barA, barB, barH * 0.5f);
    const double dur = st.duration > 0.0 ? st.duration : 0.0;
    const float trackA = barA.x + 74.0f, trackB = barB.x - 84.0f, trackY = (barA.y + barB.y) * 0.5f;
    // a finger anywhere on the bar's height grabs the knob
    if (io.MouseClicked[0] && dur > 0.0 && inRect(io.MouseClickedPos[0], ImVec2(trackA - 16, barA.y), ImVec2(trackB + 16, barB.y)))
        g->scrubbing = true;
    if (g->scrubbing) {
        const float x = io.MousePos.x > -FLT_MAX * 0.5f ? io.MousePos.x : io.MouseClickedPos[0].x;
        g->scrubTime = dur * std::clamp((x - trackA) / (trackB - trackA), 0.0f, 1.0f);
        showControls(now);
        if (!io.MouseDown[0]) {
            p.seekAbsolute(g->scrubTime, true);
            p.noteTimePos(g->scrubTime);  // no jump back to the old place until mpv reports
            g->scrubbing = false;
        }
    }
    const double shown = g->scrubbing ? g->scrubTime : st.timePos;
    const float frac = dur > 0.0 ? static_cast<float>(std::clamp(shown / dur, 0.0, 1.0)) : 0.0f;
    dl->AddRectFilled(ImVec2(trackA, trackY - 2.5f), ImVec2(trackB, trackY + 2.5f), IM_COL32(255, 255, 255, 80), 2.5f);
    const float kx = trackA + (trackB - trackA) * frac;
    dl->AddRectFilled(ImVec2(trackA, trackY - 2.5f), ImVec2(kx, trackY + 2.5f), kWhite, 2.5f);
    const float kw = g->scrubbing ? 34.0f : 24.0f, kh = g->scrubbing ? 22.0f : 15.0f;   // the knob grows under a finger
    dl->AddRectFilled(ImVec2(kx - kw * 0.5f, trackY - kh * 0.5f), ImVec2(kx + kw * 0.5f, trackY + kh * 0.5f), kWhite, kh * 0.5f);
    centeredText(dl, ImVec2(barA.x + 40.0f, trackY), kWhite, fmtTime(shown).c_str(), 15.0f);
    centeredText(dl, ImVec2(barB.x - 44.0f, trackY), kWhite, ("-" + fmtTime(dur - shown)).c_str(), 15.0f);
}


// While the TV plays: the phone is the remote. What plays where, play/pause, 10 s back and
// forward, the TV's place (drag to seek), and Stop (the film goes on here from there, paused).
void drawCastScreen(ImDrawList* dl, ImVec2 size, const SDL_Rect& safe, Uint64 now) {
    ImGuiIO& io = ImGui::GetIO();
    const CastStatus& c = g->cast;
    const PlayerState& st = g->player.state();
    dl->AddRectFilled(ImVec2(0, 0), size, IM_COL32(14, 16, 20, 240));
    const ImVec2 mid(size.x * 0.5f, safe.y + safe.h * 0.42f);

    // a large TV sign
    const ImU32 soft = IM_COL32(255, 255, 255, 200);
    dl->AddRect(ImVec2(mid.x - 46, mid.y - 120), ImVec2(mid.x + 46, mid.y - 62), soft, 8.0f, 0, 3.0f);
    dl->AddTriangleFilled(ImVec2(mid.x - 22, mid.y - 46), ImVec2(mid.x + 22, mid.y - 46), ImVec2(mid.x, mid.y - 70), soft);

    const std::string name = c.deviceName.empty() ? "TV" : c.deviceName;
    std::string line;
    switch (c.phase) {
    case CastStatus::Phase::Preparing: {
        line = TF("Preparing for {}...", {name});
        if (c.progress > 0.0) line += "  " + std::to_string(int(c.progress * 100.0 + 0.5)) + "%";
        break;
    }
    case CastStatus::Phase::Connecting:
    case CastStatus::Phase::NeedPin: line = TF("Connecting to {}", {name}); break;
    case CastStatus::Phase::Pairing: line = TF("Pairing with {}", {name}); break;
    case CastStatus::Phase::Loading: line = TF("Loading on {}", {name}); break;
    default: line = TF("Playing on {}", {name}); break;
    }
    const std::string title = st.title.empty() ? fileName(st.path) : st.title;
    dl->PushClipRect(ImVec2(safe.x + 20, mid.y - 40), ImVec2(safe.x + safe.w - 20, mid.y - 5), true);
    centeredText(dl, ImVec2(mid.x, mid.y - 24), kWhite, title.c_str(), 18.0f);
    dl->PopClipRect();
    centeredText(dl, ImVec2(mid.x, mid.y + 4), kMuted, line.c_str(), 15.0f);
    if (!c.notice.empty()) centeredText(dl, ImVec2(mid.x, mid.y + 28), kMuted, T(c.notice.c_str()), 13.0f);

    // play/pause and 10 s back/forward, on the TV
    const ImVec2 pc(mid.x, mid.y + 92);
    const bool playing = c.phase == CastStatus::Phase::Playing || c.phase == CastStatus::Phase::Loading;
    dl->AddCircleFilled(pc, 38.0f, IM_COL32(255, 255, 255, 235), 48);
    if (playing) pauseIcon(dl, pc, 28.0f, IM_COL32(20, 20, 24, 255));
    else playIcon(dl, ImVec2(pc.x + 3, pc.y), 30.0f, IM_COL32(20, 20, 24, 255));
    if (tapped(ImVec2(pc.x - 38, pc.y - 38), ImVec2(pc.x + 38, pc.y + 38))) g->airplay->setPaused(playing);
    for (int i = 0; i < 2; ++i) {
        const ImVec2 bc(pc.x + (i == 0 ? -96.0f : 96.0f), pc.y);
        dl->AddCircleFilled(bc, 28.0f, kGlassFill, 40);
        dl->AddCircle(bc, 28.0f, kGlassRim, 40, 1.0f);
        centeredText(dl, bc, kWhite, i == 0 ? "-10" : "+10", 17.0f);
        if (tapped(ImVec2(bc.x - 28, bc.y - 28), ImVec2(bc.x + 28, bc.y + 28)))
            g->airplay->seek(std::max(0.0, c.position + (i == 0 ? -10.0 : 10.0)));
    }

    // the TV's place
    const float barH = 66.0f;
    const ImVec2 barA(safe.x + 16.0f, safe.y + safe.h - barH - 10.0f), barB(safe.x + safe.w - 16.0f, safe.y + safe.h - 10.0f);
    pill(dl, barA, barB, barH * 0.5f);
    const double dur = c.duration > 0.0 ? c.duration : st.duration;
    const float trackA = barA.x + 74.0f, trackB = barB.x - 84.0f, trackY = (barA.y + barB.y) * 0.5f;
    if (io.MouseClicked[0] && dur > 0.0 && inRect(io.MouseClickedPos[0], ImVec2(trackA - 16, barA.y), ImVec2(trackB + 16, barB.y)))
        g->castScrubbing = true;
    if (g->castScrubbing) {
        const float x = io.MousePos.x > -FLT_MAX * 0.5f ? io.MousePos.x : io.MouseClickedPos[0].x;
        g->castScrubTime = dur * std::clamp((x - trackA) / (trackB - trackA), 0.0f, 1.0f);
        if (!io.MouseDown[0]) {
            g->airplay->seek(g->castScrubTime);
            g->castScrubbing = false;
        }
    }
    const double shown = g->castScrubbing ? g->castScrubTime : c.position;
    const float frac = dur > 0.0 ? static_cast<float>(std::clamp(shown / dur, 0.0, 1.0)) : 0.0f;
    dl->AddRectFilled(ImVec2(trackA, trackY - 2.5f), ImVec2(trackB, trackY + 2.5f), IM_COL32(255, 255, 255, 80), 2.5f);
    const float kx = trackA + (trackB - trackA) * frac;
    dl->AddRectFilled(ImVec2(trackA, trackY - 2.5f), ImVec2(kx, trackY + 2.5f), kWhite, 2.5f);
    const float kw = g->castScrubbing ? 34.0f : 24.0f, kh = g->castScrubbing ? 22.0f : 15.0f;
    dl->AddRectFilled(ImVec2(kx - kw * 0.5f, trackY - kh * 0.5f), ImVec2(kx + kw * 0.5f, trackY + kh * 0.5f), kWhite, kh * 0.5f);
    centeredText(dl, ImVec2(barA.x + 40.0f, trackY), kWhite, fmtTime(shown).c_str(), 15.0f);
    centeredText(dl, ImVec2(barB.x - 44.0f, trackY), kWhite, ("-" + fmtTime(dur - shown)).c_str(), 15.0f);

    // Stop: the TV stops, the film waits here at the TV's place
    const ImVec2 sa(mid.x - 70, barA.y - 64), sb(mid.x + 70, barA.y - 18);
    pill(dl, sa, sb, 23.0f);
    centeredText(dl, ImVec2(mid.x, (sa.y + sb.y) * 0.5f), kWhite, T("Stop"), 17.0f);
    if (tapped(sa, sb)) {
        const double pos = g->airplay->stopCast();
        std::fprintf(stderr, "[cast] stopped at %.1f s\n", pos);
        if (pos > 0.0) {
            g->player.seekAbsolute(pos, true);
            g->player.noteTimePos(pos);
        }
        g->cast = CastStatus{};
        showControls(now);
    }
}

}  // namespace

// ---------------------------------------------------------------- lock screen and Control Center
// The film's name, length and place on the lock screen ("Now Playing"), and its buttons:
// play/pause, 10 s back/forward and dragging the place. iOS moves the time on by itself from
// the rate, so it is sent when something changes and every few seconds.
static void setupRemoteCommands() {
    [[UIApplication sharedApplication] beginReceivingRemoteControlEvents];
    MPRemoteCommandCenter* cc = [MPRemoteCommandCenter sharedCommandCenter];
    [cc.playCommand addTargetWithHandler:^MPRemoteCommandHandlerStatus(MPRemoteCommandEvent*) {
        g->player.setPause(false);
        return MPRemoteCommandHandlerStatusSuccess;
    }];
    [cc.pauseCommand addTargetWithHandler:^MPRemoteCommandHandlerStatus(MPRemoteCommandEvent*) {
        g->player.setPause(true);
        return MPRemoteCommandHandlerStatusSuccess;
    }];
    [cc.togglePlayPauseCommand addTargetWithHandler:^MPRemoteCommandHandlerStatus(MPRemoteCommandEvent*) {
        g->player.togglePause();
        return MPRemoteCommandHandlerStatusSuccess;
    }];
    cc.skipForwardCommand.preferredIntervals = @[ @10 ];
    cc.skipBackwardCommand.preferredIntervals = @[ @10 ];
    [cc.skipForwardCommand addTargetWithHandler:^MPRemoteCommandHandlerStatus(MPRemoteCommandEvent*) {
        g->player.seekRelative(10.0);
        return MPRemoteCommandHandlerStatusSuccess;
    }];
    [cc.skipBackwardCommand addTargetWithHandler:^MPRemoteCommandHandlerStatus(MPRemoteCommandEvent*) {
        g->player.seekRelative(-10.0);
        return MPRemoteCommandHandlerStatusSuccess;
    }];
    [cc.changePlaybackPositionCommand addTargetWithHandler:^MPRemoteCommandHandlerStatus(MPRemoteCommandEvent* e) {
        const double t = ((MPChangePlaybackPositionCommandEvent*)e).positionTime;
        g->player.seekAbsolute(t, true);
        g->player.noteTimePos(t);
        return MPRemoteCommandHandlerStatusSuccess;
    }];
    // the playlist's next/previous are not offered yet: the ±10 s buttons take their place
    cc.nextTrackCommand.enabled = NO;
    cc.previousTrackCommand.enabled = NO;
}

static void updateNowPlaying(Uint64 now) {
    const PlayerState& st = g->player.state();
    MPNowPlayingInfoCenter* center = [MPNowPlayingInfoCenter defaultCenter];
    if (st.idle) {
        if (!g->nowPlayingKey.empty()) {
            center.nowPlayingInfo = nil;
            g->nowPlayingKey.clear();
        }
        return;
    }
    std::string title = st.title;
    if (title.empty()) {
        const size_t slash = st.path.find_last_of('/');
        title = slash == std::string::npos ? st.path : st.path.substr(slash + 1);
    }
    char key[64];
    std::snprintf(key, sizeof key, "|%d|%.0f|%.2f", st.paused ? 1 : 0, st.duration, st.speed);
    const std::string k = title + key;
    if (k == g->nowPlayingKey && now < g->nowPlayingAt + 5000) return;
    g->nowPlayingKey = k;
    g->nowPlayingAt = now;
    center.nowPlayingInfo = @{
        MPMediaItemPropertyTitle : [NSString stringWithUTF8String:title.c_str()] ?: @"",
        MPMediaItemPropertyPlaybackDuration : @(st.duration),
        MPNowPlayingInfoPropertyElapsedPlaybackTime : @(st.timePos),
        MPNowPlayingInfoPropertyPlaybackRate : @(st.paused ? 0.0 : st.speed),
        MPNowPlayingInfoPropertyDefaultPlaybackRate : @1.0,
        MPNowPlayingInfoPropertyMediaType : @(MPNowPlayingInfoMediaTypeVideo),
    };
}

// ---------------------------------------------------------------- SDL's app callbacks
SDL_AppResult SDL_AppInit(void** appstate, int argc, char* argv[]) {
    g = new State;
    *appstate = g;

    SDL_SetHint(SDL_HINT_IOS_HIDE_HOME_INDICATOR, "2");   // faded until touched
    SDL_SetHint(SDL_HINT_ORIENTATIONS, "LandscapeLeft LandscapeRight Portrait PortraitUpsideDown");
    if (!SDL_Init(SDL_INIT_VIDEO | SDL_INIT_EVENTS)) {
        std::fprintf(stderr, "[ios] SDL_Init: %s\n", SDL_GetError());
        return SDL_APP_FAILURE;
    }

    // playback sound: plays with the silent switch on and keeps playing in the background
    NSError* err = nil;
    AVAudioSession* session = [AVAudioSession sharedInstance];
    [session setCategory:AVAudioSessionCategoryPlayback mode:AVAudioSessionModeMoviePlayback options:0 error:&err];
    [session setActive:YES error:&err];
    if (err) std::fprintf(stderr, "[ios] audio session: %s\n", err.localizedDescription.UTF8String);

    SDL_GL_SetAttribute(SDL_GL_CONTEXT_PROFILE_MASK, SDL_GL_CONTEXT_PROFILE_ES);
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_MAJOR_VERSION, 3);
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_MINOR_VERSION, 0);
    SDL_GL_SetAttribute(SDL_GL_DOUBLEBUFFER, 1);
    SDL_GL_SetAttribute(SDL_GL_DEPTH_SIZE, 0);
    g->window = SDL_CreateWindow("Tolga Player", 0, 0,
                                 SDL_WINDOW_OPENGL | SDL_WINDOW_FULLSCREEN | SDL_WINDOW_HIGH_PIXEL_DENSITY |
                                     SDL_WINDOW_BORDERLESS);
    if (!g->window) {
        std::fprintf(stderr, "[ios] window: %s\n", SDL_GetError());
        return SDL_APP_FAILURE;
    }
    g->gl = SDL_GL_CreateContext(g->window);
    if (!g->gl) {
        std::fprintf(stderr, "[ios] OpenGL ES 3 context: %s\n", SDL_GetError());
        return SDL_APP_FAILURE;
    }
    SDL_GL_MakeCurrent(g->window, g->gl);
    SDL_GL_SetSwapInterval(1);
    std::fprintf(stderr, "[ios] GL: %s / %s / GLSL %s\n", (const char*)glGetString(GL_VERSION),
                 (const char*)glGetString(GL_RENDERER), (const char*)glGetString(GL_SHADING_LANGUAGE_VERSION));

    i18n::init();

    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    ImGuiIO& io = ImGui::GetIO();
    io.IniFilename = nullptr;
    // the system font (iOS keeps it readable for apps); ImGui's own if it isn't there
    bool font = false;
    for (const char* path : {"/System/Library/Fonts/CoreUI/SFUI.ttf", "/System/Library/Fonts/Core/SFUI.ttf",
                             "/System/Library/Fonts/Core/Helvetica.ttc", "/System/Library/Fonts/CoreAddition/ArialHB.ttc"}) {
        if (FILE* f = std::fopen(path, "rb")) {
            std::fclose(f);
            font = io.Fonts->AddFontFromFileTTF(path, 17.0f) != nullptr;
            std::fprintf(stderr, "[ios] font %s: %s\n", path, font ? "loaded" : "failed");
            if (font) break;
        }
    }
    if (!font) io.Fonts->AddFontDefault();
    ImGui_ImplSDL3_InitForOpenGL(g->window, g->gl);
    ImGui_ImplOpenGL3_Init("#version 300 es");

    if (!g->player.init([] {})) {
        std::fprintf(stderr, "[ios] mpv: %s\n", g->player.initError().c_str());
        return SDL_APP_FAILURE;
    }
    // iOS 27's OpenGL ES runs on Metal, and there mpv's separate chroma pass (cscale with a
    // lookup-table filter such as lanczos) comes out as zero: a green picture. Bilinear chroma is
    // sampled in the main pass instead; the picture itself is still scaled with lanczos.
    g->player.setPropertyString("cscale", "bilinear");
    // mpv's iOS sound output mixes with other apps unless told otherwise, and then iOS doesn't
    // take it as the "Now Playing" app: no lock screen controls. A film player plays alone.
    g->player.setPropertyString("audio-exclusive", "yes");

    // TOLGA_HWDEC=no (Xcode: Edit Scheme > Run > Environment Variables): decode on the processor,
    // to tell a VideoToolbox / OpenGL ES problem from anything else
    if (const char* hw = std::getenv("TOLGA_HWDEC"); hw && std::strcmp(hw, "no") == 0) {
        g->player.setHardwareDecoding(false);
        std::fprintf(stderr, "[ios] hardware decoding off (TOLGA_HWDEC=no)\n");
    }
    // TOLGA_MPV_SET="name=value;name=value": any mpv setting, for experiments without a rebuild
    // (e.g. vf=format=rgb0 converts the colours on the processor; gpu-dumb-mode=yes the simplest shaders)
    if (const char* set = std::getenv("TOLGA_MPV_SET")) {
        std::string all = set;
        size_t start = 0;
        while (start < all.size()) {
            size_t end = all.find(';', start);
            if (end == std::string::npos) end = all.size();
            const std::string item = all.substr(start, end - start);
            const size_t eq = item.find('=');
            if (eq != std::string::npos) {
                // Xcode's environment table easily keeps a stray tab or space: trimmed
                auto trim = [](std::string v) {
                    const char* ws = " \t\r\n";
                    const size_t a = v.find_first_not_of(ws), b = v.find_last_not_of(ws);
                    return a == std::string::npos ? std::string() : v.substr(a, b - a + 1);
                };
                const std::string name = trim(item.substr(0, eq)), value = trim(item.substr(eq + 1));
                g->player.setPropertyString(name, value);
                std::fprintf(stderr, "[ios] mpv %s=%s\n", name.c_str(), value.c_str());
            }
            start = end + 1;
        }
    }
    g->renderOk = g->player.initRender(glProc, [] {});
    std::fprintf(stderr, "[ios] mpv drawing: %s\n", g->renderOk ? "ok" : g->player.initError().c_str());
    setupRemoteCommands();

    // the AirPlay / Google Cast module (when this build has it); settings next to the app's own
    char* pref = SDL_GetPrefPath("Tolga", "Tolga Player");
    g->airplay = createAirPlay(pref ? pref : "", [] {});
    SDL_free(pref);
    if (g->airplay) {
        g->airplay->start();
        std::fprintf(stderr, "[ios] AirPlay module: on\n");
    } else {
        std::fprintf(stderr, "[ios] AirPlay module: not in this build\n");
    }
    showControls(SDL_GetTicks());
    return SDL_APP_CONTINUE;
}

SDL_AppResult SDL_AppEvent(void*, SDL_Event* event) {
    ImGui_ImplSDL3_ProcessEvent(event);
    switch (event->type) {
    case SDL_EVENT_QUIT:
    case SDL_EVENT_TERMINATING:
        return SDL_APP_SUCCESS;
    case SDL_EVENT_DROP_FILE:   // "Open in Tolga", AirDrop, the Share sheet
        if (event->drop.data) {
            std::fprintf(stderr, "[ios] opened from another app: %s\n", event->drop.data);
            std::string path = event->drop.data;
            if (path.rfind("file://", 0) == 0) {
                NSURL* url = [NSURL URLWithString:[NSString stringWithUTF8String:path.c_str()]];
                [url startAccessingSecurityScopedResource];
                if (url.path) path = url.path.UTF8String;
            }
            queueFile(path);
        }
        break;
    case SDL_EVENT_WILL_ENTER_BACKGROUND:
        g->background = true;   // drawing with OpenGL now would get the app killed
        glFinish();
        std::fprintf(stderr, "[ios] background: sound goes on, no picture\n");
        break;
    case SDL_EVENT_DID_ENTER_BACKGROUND: {
        // really in the background (home screen, locked): no picture is decoded, the sound goes on
        g->videoBeforeBackground = 0;
        for (const Track& t : g->player.state().tracks)
            if (t.type == "video" && t.selected) g->videoBeforeBackground = t.id;
        if (g->videoBeforeBackground > 0) {
            g->player.selectVideo(-1);
            std::fprintf(stderr, "[ios] picture track %lld off in the background\n", (long long)g->videoBeforeBackground);
        }
        break;
    }
    case SDL_EVENT_WILL_ENTER_FOREGROUND:
        if (g->videoBeforeBackground > 0) {
            g->player.selectVideo(g->videoBeforeBackground);
            std::fprintf(stderr, "[ios] picture track %lld back\n", (long long)g->videoBeforeBackground);
            g->videoBeforeBackground = 0;
        }
        break;
    case SDL_EVENT_DID_ENTER_FOREGROUND:
        g->background = false;
        showControls(SDL_GetTicks());
        break;
    default:
        break;
    }
    return SDL_APP_CONTINUE;
}

SDL_AppResult SDL_AppIterate(void*) {
    // files picked or opened since the last frame: the first one plays, the rest are queued
    {
        std::lock_guard<std::mutex> lock(g->pendingMutex);
        bool loadedOne = false;   // the first new file plays, the others join the list
        for (const auto& [path, append] : g->pending) {
            if (append || loadedOne) g->player.append(path);
            else { g->player.load(path); loadedOne = true; }
        }
        if (!g->pending.empty()) showControls(SDL_GetTicks());
        g->pending.clear();
    }
    if (g->airplay) {
        const CastStatus before = g->cast;
        g->cast = g->airplay->status();
        const Uint64 now = SDL_GetTicks();
        if (g->cast.phase != before.phase)
            std::fprintf(stderr, "[cast] phase %d -> %d%s%s\n", int(before.phase), int(g->cast.phase),
                         g->cast.error.empty() ? "" : ": ", g->cast.error.c_str());
        if (g->cast.phase == CastStatus::Phase::NeedPin) {
            if (!g->pinAsked) askForPin(g->cast.pinRejected);
            g->pinAsked = true;
        } else {
            g->pinAsked = false;
        }
        if (g->cast.phase == CastStatus::Phase::Failed && before.phase != CastStatus::Phase::Failed) {
            g->note = g->cast.error.empty() ? std::string("AirPlay") : std::string(T(g->cast.error.c_str()));
            g->noteUntil = now + 5000;
        }
        if (g->cast.phase == CastStatus::Phase::Ended && before.phase != CastStatus::Phase::Ended) {
            g->airplay->stopCast();   // the film ended on the TV
            g->cast = CastStatus{};
            showControls(now);
        }
    }

    bool loaded = false;
    g->player.processEvents(loaded);
    if (loaded) {
        std::fprintf(stderr, "[ios] playing: %s\n", g->player.state().path.c_str());
        g->statsAt = SDL_GetTicks() + 2000;
    }
    if (g->statsAt && SDL_GetTicks() >= g->statsAt) {   // once the first frames are out
        g->statsAt = 0;
        const PlayerState& st = g->player.state();
        std::fprintf(stderr, "[ios] video %dx%d, %s\n", st.videoW, st.videoH, g->player.frameCounters().c_str());
    }

    updateNowPlaying(SDL_GetTicks());
    if (g->background) {
        SDL_Delay(50);
        return SDL_APP_CONTINUE;
    }

    int w = 0, h = 0;
    SDL_GetWindowSizeInPixels(g->window, &w, &h);
    // SDL draws into its own framebuffer on iOS, not 0
    const GLint fbo = static_cast<GLint>(
        SDL_GetNumberProperty(SDL_GetWindowProperties(g->window), SDL_PROP_WINDOW_UIKIT_OPENGL_FRAMEBUFFER_NUMBER, 0));
    glBindFramebuffer(GL_FRAMEBUFFER, fbo);
    glViewport(0, 0, w, h);
    glClearColor(0.0f, 0.0f, 0.0f, 1.0f);
    glClear(GL_COLOR_BUFFER_BIT);
    if (g->renderOk && !g->player.state().idle) {
        g->player.render(fbo, w, h, false);
        glBindFramebuffer(GL_FRAMEBUFFER, fbo);   // mpv leaves its own state behind
        glViewport(0, 0, w, h);
    }

    ImGui_ImplOpenGL3_NewFrame();
    ImGui_ImplSDL3_NewFrame();
    ImGui::NewFrame();
    SDL_Rect safe{0, 0, 0, 0};
    if (!SDL_GetWindowSafeArea(g->window, &safe) || safe.w <= 0) {
        safe.w = static_cast<int>(ImGui::GetIO().DisplaySize.x);
        safe.h = static_cast<int>(ImGui::GetIO().DisplaySize.y);
    }
    ImDrawList* dl = ImGui::GetForegroundDrawList();
    const Uint64 frameNow = SDL_GetTicks();
    if (g->cast.active()) drawCastScreen(dl, ImGui::GetIO().DisplaySize, safe, frameNow);
    else if (g->player.state().idle) drawIdle(dl, ImGui::GetIO().DisplaySize);
    else drawPlayer(dl, ImGui::GetIO().DisplaySize, safe, frameNow);
    if (frameNow < g->noteUntil) {   // a short message, over everything
        const ImVec2 sz = ImGui::GetIO().DisplaySize;
        const float w = std::min(sz.x - 40.0f, ImGui::GetFont()->CalcTextSizeA(15.0f, FLT_MAX, 0.0f, g->note.c_str()).x + 40.0f);
        const ImVec2 na(sz.x * 0.5f - w * 0.5f, safe.y + 64.0f), nb(sz.x * 0.5f + w * 0.5f, safe.y + 104.0f);
        dl->AddRectFilled(na, nb, IM_COL32(28, 28, 32, 230), 20.0f);
        dl->PushClipRect(na, nb, true);
        centeredText(dl, ImVec2(sz.x * 0.5f, (na.y + nb.y) * 0.5f), kWhite, g->note.c_str(), 15.0f);
        dl->PopClipRect();
    }
    ImGui::Render();
    ImGui_ImplOpenGL3_RenderDrawData(ImGui::GetDrawData());

    SDL_GL_SwapWindow(g->window);
    g->player.reportSwap();
    return SDL_APP_CONTINUE;
}

void SDL_AppQuit(void*, SDL_AppResult) {
    if (!g) return;
    g->player.freeRender();
    g->player.shutdown();
    ImGui_ImplOpenGL3_Shutdown();
    ImGui_ImplSDL3_Shutdown();
    ImGui::DestroyContext();
    if (g->gl) SDL_GL_DestroyContext(g->gl);
    if (g->window) SDL_DestroyWindow(g->window);
}
