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
#import <Photos/Photos.h>
#import <PhotosUI/PhotosUI.h>
#import <UniformTypeIdentifiers/UniformTypeIdentifiers.h>

#include <imgui.h>
#include <imgui_impl_opengl3.h>
#include <imgui_impl_sdl3.h>

#include "I18n.h"
#include "MpvPlayer.h"
#include "OpenSubtitles.h"
#include "IosLibrary.h"
#include "Dlna.h"
#include "PlayStyle.h"
#include "IosDownloads.h"
#include "LinkClient.h"
#include "PhoneShare.h"
#if TOLGA_SMB
#include "IosSmb.h"
#endif
#import <Security/Security.h>
#import <CoreText/CoreText.h>
#include "IosThumbs.h"
#include "IosCtFont.h"
#include "SubtitleOcr.h"
#include "SphereGl.h"
#include "MediaUtils.h"
#include "ResumePositions.h"
#include "DurationCache.h"
#include "VideoSettings.h"
#include "CleanTitle.h"
#include "ImageCodec.h"
#include "tolga/AirPlayApi.h"

#include <algorithm>
#include <os/log.h>
#include <sys/sysctl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <fcntl.h>
#include <sys/time.h>
#include <unistd.h>
#include <atomic>
#include <fstream>
#include <iterator>
#include <map>
#include <thread>
#include <cctype>
#include <cmath>
#include <memory>
#include <cstdio>
#include <cstdlib>
#include <chrono>
#include <cstring>
#include <mutex>
#include <nlohmann/json.hpp>
#include <functional>
#include <sstream>
#include <set>
#include <condition_variable>
#include <deque>
#include <tuple>
#include <string>
#include <vector>

namespace {

struct State {
    SDL_Window* window = nullptr;
    SDL_GLContext gl = nullptr;
    MpvPlayer player;
    bool renderOk = false;
    bool background = false;          // no OpenGL drawing allowed in the background on iOS
    // drawing only when something changed (a new video frame, a touch, the controls showing),
    // not 60 times a second: the screen stays as it is between (iOS keeps the last picture)
    std::atomic<bool> frameReady{true};   // mpv has a new frame (set from its thread)
    int drawFrames = 2;               // frames still to draw after a touch (presses, slides)
    bool drewControls = false;        // the controls were on the last frame drawn
    Uint64 lastDrawn = 0;
    unsigned drawn = 0, skipped = 0;  // for the log, every 10 s
    unsigned drawWhy[8] = {};         // (and why they were drawn)
    Uint64 drawLogAt = 0;

    std::mutex pendingMutex;          // files from the picker / "Open in", loaded on the next frame
    std::vector<std::pair<std::string, bool>> pending;   // path, added to the list (not played now)
    bool pickAppend = false;          // the picker was opened from the playlist's +
    bool pickFolder = false;          // it picks a folder (its files become the playlist)
    bool isPad = false;               // "This iPad" / "This iPhone"

    bool controls = true;             // the controls are shown
    Uint64 controlsUntil = 0;         // hidden after this while playing
    bool scrubbing = false;           // a finger is on the seek bar
    double scrubTime = 0.0;
    Uint64 lastTapMs = 0;             // for double taps
    float lastTapX = 0.0f;
    std::string flash;                // "-10 s" / "+10 s", shown for a moment
    Uint64 flashUntil = 0;
    int holdDir = 0;                  // a finger held on a side: winding on (1) / back (-1)
    Uint64 holdNextMs = 0;            // ... its next step
    double holdTotal = 0.0;           // ... how far it has wound so far
    bool holdEnded = false;           // ... lifted this frame (that lift is not a tap)
    // two fingers on the video: pinched apart, it fills the screen (cut at the edges); together,
    // all of it again (as Photos and the TV app do). Kept for the next films too.
    std::map<uint64_t, ImVec2> fingers;       // where each finger on the screen is (0..1)
    float pinchFrom = 0.0f;           // the two fingers' distance when the second came down
    bool pinchDone = false;           // this pinch has switched already
    bool pinched = false;             // two fingers were down: their lift is no tap
    bool fill = false;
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

    double tvVolume = -1.0;           // the TV's volume as shown here, 0..1 (-1: not known yet)
    Uint64 tvVolumeSetAt = 0;         // when it was last changed here (the TV's reports wait a moment)
    bool volDrag = false;             // a finger on the volume slider
    int padTouch = 0;                 // the touch pad: 0 no finger, 1 not decided, 2 seeking, 3 volume
    double padStartPos = 0.0, padStartVol = 0.0, padSeekTo = 0.0;
    int64_t castSentAudio = -1;       // the tracks chosen here for the TV (sub -1: off)
    int64_t castSentSub = -1;
    uint64_t castSeenSerial = 0;      // the TV's last track report seen

    std::unique_ptr<OpenSubtitles> online;   // subtitles from OpenSubtitles.com
    int onlineBack = 0;               // the panel the search was started from (back to it after)
    std::string castNewSub;           // a subtitle downloaded while casting: sent to the TV once mpv has it
    double castDelaySeen = 0.0;       // the subtitle delay last asked for (waits until it rests)
    Uint64 castDelayAt = 0;           // when it last changed
    double castDelaySent = 0.0;       // the delay the TV's subtitles were last made with (by us)
    bool castHls = false;             // this cast switches tracks on the TV (kept while it reloads)

    // ---- what is remembered: where each video was left and how it was set
    std::unique_ptr<ResumePositions> resume;
    std::unique_ptr<DurationCache> durations;   // the playlist's lengths (read in the background)
    std::map<std::string, float> watched;       // how much of each was watched (0..1), this session
    int plDrag = -1;                  // the playlist row being moved by its handle
    int plSwipe = -1;                 // the row slid left (its Remove button showing)
    float plSwipeX = 0.0f;            // how far (points, negative)
    std::unique_ptr<VideoSettings> videoSettings;
    struct Restore {                  // a video's own settings, put back once its tracks are known
        std::string path;
        VideoSetup setup;
        bool remembered = false, basicsDone = false, subAdded = false;
        Uint64 until = 0, lastTry = 0;
    } restore;
    std::string settingsOf;           // the video whose settings are noted while it plays
    Uint64 noteSettingsFrom = 0, lastNoted = 0, lastResumeNote = 0;
    struct FolderJob {                // the next episodes, listed on a thread
        std::mutex m;
        std::string path;
        std::vector<std::string> files;
        bool done = false;
    };
    std::shared_ptr<FolderJob> folderJob;
    std::string nextCancelledFor;     // "not the next one": this video stops at its end
    std::string castPath;             // the file on the TV
    AirPlayTarget castTarget;         // the TV it went to (the next video goes there too)
    bool castFollow = false;          // the next video is loading: it goes to that TV once loaded
    std::vector<RecentItem> recent;   // the idle screen's list (read when it shows)
    ImVec2 nextCardA, nextCardB;      // the next-episode card's place (a tap there isn't on the video)
    bool recentRead = false;
    float idleScroll = 0.0f;
    bool idleDrag = false;
    float idleDragY = 0.0f;
    float idleContentH = 0.0f;        // the home screen's height (from the last frame: how far it scrolls)
    bool homeMenu = false;            // "+": a file or a folder
    std::string homeSwipe;            // the recent file slid left (its Remove showing)
    float homeSwipeX = 0.0f;
    ImVec2 homeSwipeA, homeSwipeB;    // where its Remove is
    std::string homeMaybe;            // the row a finger went down on (it slides if the finger goes sideways)
    bool homeSliding = false;
    std::string homeWatch;            // the computer kept fresh for the home screen's card
    std::string homeWatchWas;         // (last frame's: its state is that one's)
    // the computer playing (or sending to a TV) while nothing plays here: its page opens by
    // itself, as its remote
    std::string autoRemoteFor;        // the computer whose page opened so ("" none)
    std::string remoteDismissed;      // "<computer>|<title>": left by the user while it played (not again)
    std::string lastLinkPage;         // (the page open the frame before: going back is seen)
    Uint64 compIdleSince = 0;         // the computer stopped while its page opened by itself
    bool remoteAsking = false;        // asking whether to switch to a computer's remote (askSwitchToRemote)
    Uint64 pageGoneSince = 0;         // the computer whose page is open went off (or closed Tolga)
    std::string remoteWanted;         // the computer said it plays now: its page opens once its state says so
    Uint64 remoteWantedUntil = 0;     // (given up then)
    std::string remoteWantedTitle;    // what it said plays (shown until its state comes)
    // the pictures of the files played here (ios/HomeScreen.inc), and their lengths
    struct Poster { unsigned tex = 0; int w = 0, h = 0; bool tried = false; };
    std::map<std::string, Poster> posters;   // path: its texture
    std::mutex posterMutex;
    std::vector<std::string> posterDone;     // made again since (from the thread): read again
    std::atomic<bool> posterBusy{false};
    std::atomic<uint64_t> posterGen{0};      // (changes when the app ends: a thread then leaves g alone)
    std::string posterFor;
    Uint64 posterAt = 0;
    std::map<std::string, double> lengths;   // path: seconds (lengths-ios.txt)
    bool lengthsRead = false;
    // a computer's page (a screen of its own): scrolling, its track lists, its sliders
    float compScroll = 0.0f, compDragY = 0.0f, compContentH = 0.0f;
    bool compFits = false;   // the remote is on the screen whole: the page doesn't scroll
    bool compDrag = false;
    int compSub = 0;                  // 0 the page, 1 its sound tracks, 2 its subtitles
    int compGrab = 0;                 // a finger on: 1 the seek bar, 2 the volume, 4 the subtitles' delay
    // the computer's subtitle delay as set here, shown till the computer says it back (or 2 s)
    double compDelay = 0.0;
    Uint64 compDelayAt = 0, compDelaySentAt = 0;
    bool compDelayDirty = false;      // set here, not sent yet (sent at most ten times a second)
    Uint64 compSubFindAt = 0;         // "Search Online..." or a result tapped (till the computer says how it goes)
    std::string nextUpGone;           // the computer's next-episode card answered here (computer|title): hidden
    Uint64 nextUpSince = 0;           // (when it showed: a log line once)
    int64_t compSubPicked = 0;        // the result picked: back to the subtitles once it is added
    // while something plays there the page is its remote alone; its folders and recent files are
    // a page of their own (Files): a finger scrolling them can't leave the remote by a slip
    bool compFiles = false;
    // the remote's pad: what a tap did, shown there a moment (1 play/pause, 2 back, 3 on; the
    // seconds of taps in a row on one side add up: "-30")
    int padFlashKind = 0, padFlashSecs = 0;
    Uint64 padFlashAt = 0;
    // what the pad does, said once on it the first time a remote shows (then never again)
    bool padHintChecked = false;
    Uint64 padHintUntil = 0;
    // the computer's subtitle style as set here (size, color, box, position), shown till it says it back
    int compStyle[4] = {1, 0, 0, 0};
    Uint64 compStyleAt = 0;
    double compSeekTo = 0.0;
    int compVolume = 0;
    Uint64 compVolumeAt = 0;
    // its touch pad (a tap: play/pause; sideways: seek, with the computer's picture there; up/down: volume)
    int compPadTouch = 0;             // 0 none, 1 not decided, 2 seeking, 3 volume
    double compPadStartPos = 0.0, compPadTo = 0.0;
    float compPadStartVol = 0.0f;
    double compThumbAsked = -100.0, compThumbAt = -1.0;
    Uint64 compThumbAskedAt = 0;
    uint64_t compThumbSerial = 0;
    unsigned compThumbTex = 0;
    int compThumbW = 0, compThumbH = 0;

    // ---- this video's sound and picture (noted with it), and the app's subtitle look
    float eq[10] = {};
    int eqPreset = 1;                 // Flat
    int aspect = 0, crop = 0;         // index in kAspects / kCrops
    struct SubStyle { int size = 1, color = 0, box = 0, pos = 0; } subStyle;
    bool nightMode = false;
    // the music screen: the sphere that moves with the music (as on the computer, SphereGl), or
    // the cover; the sphere's state from frame to frame
    bool musicSphere = true;
    SphereGl sphereGl;
    bool sphereTried = false, sphereShown = false, levelMeterOn = false;
    float sphereFlow = 0.0f, sphereRot = 0.0f, sphereLevel = 0.0f, sphereSlow = 0.0f;
    double sphereAvg = -20.0;
    Uint64 sphereAt = 0;
    SphereParams sphereParams;
    std::string prefsFile;

    std::string configDir;            // the app's own folder (ends in /)
    std::unique_ptr<Dlna> dlna;       // media servers on the home network
    // ---- Tolga Player on the user's computers (src/LinkClient.h, docs/ecosystem.md)
    std::unique_ptr<LinkClient> link;
    std::string linkPage;             // the computer whose page is open ("" none: home)
    std::string filesComputer;        // Files (while a film plays): the computer whose files show ("" the list)
    // a computer's shared folders (Movies, Music...): the ones open, the shared ones themselves
    std::string folderFor;            // the computer they are of
    std::vector<std::pair<std::string, std::string>> folderStack;   // key, name
    std::vector<LinkFolder::Entry> folderRoots;
    bool folderRootsOk = false;
    Uint64 folderAskedAt = 0;
    bool linkHelp = false;            // "Add a Computer...": how, shown under it
    bool linkPairing = false;         // a pairing link came: waiting for the computer's answer
    bool linkOnComputer = false;      // a file tapped on a computer's page plays there (not here)
    // a computer's file playing here (streamed): where it goes back to when it ends here
    std::string linkUrl, linkId, linkKey;
    double linkDur = -1.0, linkStartAt = -1.0, linkLastPos = -1.0;
    std::string linkStartedWith;   // a computer's file loaded with its start (mpv seeks as it opens it)
    // "[open]" lines: a film opening, step by step, from the tap to its picture
    Uint64 openNs = 0;             // (0: not timed now)
    Uint64 backNs = 0;             // back on the screen at (the steps until the computers know: timed; 0 when done)
    uint64_t openRestarts = 0;
    int openStage = 0;             // 0 load sent, 1 loaded, 2 playing, 3 drawn
    std::string openFrom;          // the computer the film comes from ("" one of this phone's)
    Uint64 linkReportAt = 0;
    bool linkSeen = false;            // it has opened (before: another file may still be the one open)
    // this phone's files for the computers (ios/PhoneShare.h)
    Uint64 shareRetryAt = 0, shareFilesAt = 0, shareAnnounceAt = 0;
    std::set<std::string> shareAnnounced;   // the computers told where this phone is (since then)
    std::vector<std::pair<std::string, std::string>> shareRoots;   // the folders offered (tickShare)
    std::map<std::string, std::string> shareReadable;   // a recent file: its path made readable (bookmark)
    std::string shareStartPath;       // one of ours a computer gave back: where it goes on (pendingMutex)
    PendingStyle pendingStyle;        // how a film handed over from a computer played there (applied once loaded)
    // the Live Activity (tickLive): what it was last told, to tell it only what changed
    bool liveShown = false;
    std::string liveKey;
    double livePos = 0.0, liveDur = 0.0;
    Uint64 liveAt = 0;
    double shareStartAt = -1.0;
    std::string netServer;            // the one being browsed ("" the list of servers)
    std::vector<std::pair<std::string, std::string>> netPath;   // its folders opened: id, title
    // shared folders (SMB): the servers kept (their passwords in the Keychain), the one browsed
    struct SmbServer { std::string host, user; };
    std::mutex smbMutex;              // (mpv asks for a login from its own thread)
    std::vector<SmbServer> smbServers;
    std::string smbHost, smbShare, smbPath;   // being browsed ("" host: none)
    struct SmbJob {                   // a listing, on a thread
        std::mutex m;
        bool done = false;
        std::string error;
        std::vector<std::string> shares;
        std::vector<std::pair<std::string, bool>> entries;   // name, folder
    };
    std::shared_ptr<SmbJob> smbJob;
    IosThumbs thumbs;                 // the seek bar's pictures
    std::string thumbsFor;            // the file they are for
    std::unique_ptr<SubtitleOcr> ocr; // a picture subtitle read into text (Vision)
    std::string ocrPartialShown;      // its first part, shown while the rest is read
    int ocrPartialSeen = 0;
    // the cover: a song's (iTunes) or a film's poster (OpenSubtitles), for the lock screen; a
    // sound file without a picture of its own shows it too
    std::string coverFor;
    bool coverAsked = false;
    std::atomic<uint64_t> coverGen{0};
    std::mutex coverMutex;
    std::string coverFile, coverImage;   // from the worker: picked up on the next frame
    bool coverOwnPicture = false;
    std::string artwork;              // the picture's bytes on the lock screen ("" none)
    uint64_t artworkSerial = 0;

    int panel = 0;                    // 0: none, 1: playlist, 2: settings, 3: TVs, 4: the TV's audio/subtitles,
                                      // 5: subtitles found online, 6: media servers, 7: files (while playing)
    int panelTab = 0;                 // playlist: 0 list, 1 chapters; settings: 0 subtitles, 1 audio, 2 picture
    int settingsPage = 0;             // settings: 0 the tab; a list opened from it: 1 search languages, 2 EQ presets
    int panelGrab = 0;                // a slider under a finger (the list doesn't scroll then)
    int panelMaybe = 0;               // a slider a finger went down on: it or the list, by the first move
    // the ruler under a finger or still gliding after a flick (its place in steps, unsnapped)
    int rulerId = 0;
    float marginTop = 0, marginBottom = 0, marginRight = 0;   // the picture's room kept free (screen parts)
    double rulerPos = 0.0, rulerVel = 0.0;   // steps; steps a second
    float rulerLastX = 0.0f;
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
        if (g->pickFolder) {
            // a folder: its videos (or songs) in order, as the playlist; the folder is kept open
            library::noteFolder(url.path.UTF8String);
            const std::vector<std::string> files = library::mediaIn(url.path.UTF8String);
            std::fprintf(stderr, "[ios] folder: %zu files\n", files.size());
            bool append = g->pickAppend;
            for (const std::string& f : files) {
                queueFile(f, append);
                append = true;
            }
            continue;
        }
        queueFile(url.path.UTF8String, g->pickAppend);
    }
}
@end
static TolgaPicker* g_picker = nil;

static void openPicker(bool append = false, bool folder = false) {
    g->pickAppend = append;
    g->pickFolder = folder;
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
        [[UIDocumentPickerViewController alloc] initForOpeningContentTypes:folder ? @[ UTTypeFolder ] : types asCopy:NO];
    if (!g_picker) g_picker = [TolgaPicker new];
    picker.delegate = g_picker;
    picker.allowsMultipleSelection = !folder;
    [root presentViewController:picker animated:YES completion:nil];
}

// ---------------------------------------------------------------- Photos picker
// The camera's videos, picked in the system's Photos picker (no permission needed to pick). In
// the order they were picked: the first plays, the rest after it (a playlist). When Tolga Player
// may read Photos, a video is read where it is ("photos:<id>", PhoneShare.mm: an iCloud one comes
// down first, how far shown on the screen); otherwise its file is copied into the app.
@interface TolgaPhotosPicker : NSObject <PHPickerViewControllerDelegate>
@end
@implementation TolgaPhotosPicker
- (void)picker:(PHPickerViewController*)picker didFinishPicking:(NSArray<PHPickerResult*>*)results {
    [picker dismissViewControllerAnimated:YES completion:nil];
    if (results.count == 0) return;
    std::fprintf(stderr, "[photos] picked %lu\n", (unsigned long)results.count);
    g->note = T("Getting it from Photos...");
    g->noteUntil = SDL_GetTicks() + 4000;
    NSArray<PHPickerResult*>* picked = [results copy];
    dispatch_async(dispatch_get_global_queue(QOS_CLASS_USER_INITIATED, 0), ^{
        const PHAuthorizationStatus ps = [PHPhotoLibrary authorizationStatusForAccessLevel:PHAccessLevelReadWrite];
        const bool mayRead = ps == PHAuthorizationStatusAuthorized || ps == PHAuthorizationStatusLimited;
        NSString* dir = [NSSearchPathForDirectoriesInDomains(NSCachesDirectory, NSUserDomainMask, YES).firstObject
            stringByAppendingPathComponent:@"from-photos"];
        [[NSFileManager defaultManager] createDirectoryAtPath:dir withIntermediateDirectories:YES attributes:nil error:nil];
        bool append = false;
        for (PHPickerResult* r in picked) {
            const auto t0 = std::chrono::steady_clock::now();
            NSItemProvider* item = r.itemProvider;
            const bool video = [item hasItemConformingToTypeIdentifier:UTTypeMovie.identifier];
            std::fprintf(stderr, "[photos] %s: %s, Photos may be read: %s, kinds: %s\n", video ? "a video" : "a photo",
                         r.assetIdentifier ? r.assetIdentifier.UTF8String : "(no id)", mayRead ? "yes" : "no",
                         [[item.registeredTypeIdentifiers componentsJoinedByString:@" "] UTF8String]);
            std::string file;
            if (video && mayRead && r.assetIdentifier) {
                // (an iCloud one comes down first: how far, on the screen)
                file = phoneshare::readable("photos:" + std::string(r.assetIdentifier.UTF8String), [](double p) {
                    const int pct = int(p * 100.0);
                    dispatch_async(dispatch_get_main_queue(), ^{
                        g->note = TF("Downloading from iCloud: {}%", {std::to_string(pct)});
                        g->noteUntil = SDL_GetTicks() + (pct >= 100 ? 1500 : 8000);
                        g->frameReady = true;
                    });
                });
            }
            if (file.empty()) {   // (copied out: the picker's file is there only while it is handed over)
                if (!video) continue;
                NSString* type = UTTypeMovie.identifier;
                __block std::string copied;
                dispatch_semaphore_t done = dispatch_semaphore_create(0);
                [item loadFileRepresentationForTypeIdentifier:type completionHandler:^(NSURL* url, NSError* error) {
                    if (url) {
                        NSString* to = [dir stringByAppendingPathComponent:
                            [NSString stringWithFormat:@"%@-%@", [NSUUID UUID].UUIDString.lowercaseString, url.lastPathComponent]];
                        NSError* e = nil;
                        if ([[NSFileManager defaultManager] copyItemAtPath:url.path toPath:to error:&e]) copied = to.UTF8String;
                        else std::fprintf(stderr, "[photos] copying: %s\n", e.localizedDescription.UTF8String);
                    } else {
                        std::fprintf(stderr, "[photos] not handed over: %s\n", error.localizedDescription.UTF8String ?: "?");
                    }
                    dispatch_semaphore_signal(done);
                }];
                dispatch_semaphore_wait(done, dispatch_time(DISPATCH_TIME_NOW, int64_t(600) * NSEC_PER_SEC));
                file = copied;
            }
            std::fprintf(stderr, "[photos] %s %s in %.0f ms: %s\n", video ? "video" : "photo",
                         file.empty() ? "not read" : "read",
                         std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count(),
                         file.empty() ? "" : file.c_str());
            if (file.empty()) continue;
            queueFile(file, append);
            append = true;
        }
    });
}
@end
static TolgaPhotosPicker* g_photosPicker = nil;

static void openPhotosPicker() {
    SDL_PropertiesID props = SDL_GetWindowProperties(g->window);
    UIWindow* window = (__bridge UIWindow*)SDL_GetPointerProperty(props, SDL_PROP_WINDOW_UIKIT_WINDOW_POINTER, nullptr);
    UIViewController* root = window.rootViewController;
    while (root.presentedViewController) root = root.presentedViewController;
    if (!root) return;
    PHPickerConfiguration* cfg = [[PHPickerConfiguration alloc] initWithPhotoLibrary:[PHPhotoLibrary sharedPhotoLibrary]];
    cfg.filter = PHPickerFilter.videosFilter;
    cfg.selectionLimit = 0;   // (as many as wanted)
    cfg.selection = PHPickerConfigurationSelectionOrdered;
    cfg.preferredAssetRepresentationMode = PHPickerConfigurationAssetRepresentationModeCurrent;
    PHPickerViewController* picker = [[PHPickerViewController alloc] initWithConfiguration:cfg];
    if (!g_photosPicker) g_photosPicker = [TolgaPhotosPicker new];
    picker.delegate = g_photosPicker;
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

// The opensubtitles.com account (optional: more downloads a day): user name and password,
// kept by the OpenSubtitles code in the app's own folder. Empty user name: logged out.
static void showOpenSubtitlesAccount() {
    UIViewController* root = rootViewController();
    if (!root || !g->online) return;
    const OpenSubtitlesSettings os = g->online->settings();
    UIAlertController* alert = [UIAlertController
        alertControllerWithTitle:[NSString stringWithUTF8String:T("OpenSubtitles Account")]
                         message:[NSString stringWithUTF8String:T("Optional: log in with your opensubtitles.com account to raise the daily download limit.")]
                  preferredStyle:UIAlertControllerStyleAlert];
    [alert addTextFieldWithConfigurationHandler:^(UITextField* field) {
        field.placeholder = [NSString stringWithUTF8String:T("User Name")];
        field.text = [NSString stringWithUTF8String:os.username.c_str()];
        field.textContentType = UITextContentTypeUsername;
        field.autocapitalizationType = UITextAutocapitalizationTypeNone;
        field.autocorrectionType = UITextAutocorrectionTypeNo;
    }];
    [alert addTextFieldWithConfigurationHandler:^(UITextField* field) {
        field.placeholder = [NSString stringWithUTF8String:T("Password")];
        field.secureTextEntry = YES;
        field.textContentType = UITextContentTypePassword;
    }];
    __weak UIAlertController* weakAlert = alert;
    [alert addAction:[UIAlertAction actionWithTitle:[NSString stringWithUTF8String:T("Cancel")]
                                              style:UIAlertActionStyleCancel handler:nil]];
    [alert addAction:[UIAlertAction actionWithTitle:[NSString stringWithUTF8String:T("Save")]
                                              style:UIAlertActionStyleDefault handler:^(UIAlertAction*) {
        OpenSubtitlesSettings s = g->online->settings();
        s.username = (weakAlert.textFields[0].text ?: @"").UTF8String;
        NSString* pass = weakAlert.textFields[1].text ?: @"";
        if (pass.length > 0 || s.username.empty()) s.password = pass.UTF8String;
        g->online->saveSettings(s);
        std::fprintf(stderr, "[subs] OpenSubtitles account: %s\n", s.username.empty() ? "none" : "set");
    }]];
    [root presentViewController:alert animated:YES completion:nil];
}

// The computer's film on the lock screen and in the Dynamic Island (iOS 17; Swift:
// LiveActivity/TolgaLiveActivity.swift, these its Objective-C names)
// The App Store purchase of AirPlay and Google Cast (TolgaStore.swift; these its Objective-C names)
@interface TolgaStore : NSObject
@property(class, readonly) BOOL owned;
@property(class, readonly) NSString* price;
@property(class, readonly) BOOL busy;
@property(class, readonly) NSString* result;
+ (void)start:(void (^)(void))onChange;
+ (void)buy;
+ (void)restore;
+ (void)clearResult;
@end

@interface TolgaLiveActivity : NSObject
+ (void)show:(NSString*)title subtitle:(NSString*)subtitle paused:(BOOL)paused position:(double)position
    duration:(double)duration commandUrl:(NSString*)commandUrl playLabel:(NSString*)playLabel pauseLabel:(NSString*)pauseLabel;
+ (void)end;
+ (void)endNow;
@end
static void liveShow(const std::string& title, const std::string& subtitle, bool paused, double position, double duration,
                     const std::string& commandUrl) {
    [TolgaLiveActivity show:[NSString stringWithUTF8String:title.c_str()]
                   subtitle:[NSString stringWithUTF8String:subtitle.c_str()]
                     paused:paused
                   position:position
                   duration:duration
                 commandUrl:[NSString stringWithUTF8String:commandUrl.c_str()]
                  playLabel:[NSString stringWithUTF8String:T("Play")]
                 pauseLabel:[NSString stringWithUTF8String:T("Pause")]];
}
static void liveEnd() { [TolgaLiveActivity end]; }

// the app's Documents folder (Files > On My iPhone > Tolga)
static std::string documentsFolder() {
    NSString* docs = NSSearchPathForDirectoriesInDomains(NSDocumentDirectory, NSUserDomainMask, YES).firstObject;
    return docs ? std::string(docs.UTF8String) : std::string();
}

// A computer started playing while something plays here: asked whether this iPhone becomes its
// remote (what plays here stops then) or goes on playing.
namespace {
void switchToRemote(const std::string& id, const std::string& title);   // (below, with what the computers ask)
}
static void askSwitchToRemote(const std::string& id, const std::string& computer, const std::string& title) {
    UIViewController* root = rootViewController();
    if (!root || g->remoteAsking) return;
    g->remoteAsking = true;
    const std::string cid = id, what = title;   // (copies: the block outlives the arguments)
    std::fprintf(stderr, "[share] %s plays %s: asking whether to switch to its remote\n", computer.c_str(), title.c_str());
    const std::string message = (title.empty() ? std::string() : title + "\n\n") + T("Switch to its remote? What plays here stops.");
    UIAlertController* alert = [UIAlertController
        alertControllerWithTitle:[NSString stringWithUTF8String:TF("{} started playing", {computer}).c_str()]
                         message:[NSString stringWithUTF8String:message.c_str()]
                  preferredStyle:UIAlertControllerStyleAlert];
    [alert addAction:[UIAlertAction actionWithTitle:[NSString stringWithUTF8String:T("Keep Playing Here")]
                                              style:UIAlertActionStyleCancel handler:^(UIAlertAction*) {
        std::fprintf(stderr, "[share] staying here\n");
        g->remoteAsking = false;
    }]];
    [alert addAction:[UIAlertAction actionWithTitle:[NSString stringWithUTF8String:T("Switch to Remote")]
                                              style:UIAlertActionStyleDefault handler:^(UIAlertAction*) {
        g->remoteAsking = false;
        switchToRemote(cid, what);
    }]];
    [root presentViewController:alert animated:YES completion:nil];
}

// ---------------------------------------------------------------- a computer's code (pairing)
// The QR code in Tolga Player's Settings > General > Phone Remote on a computer, read with the
// camera here: it is the remote's address ("http://<ip>:<port>/<secret>/"), which pairs that
// computer (src/LinkClient.h, docs/ecosystem.md). Any other code is said so, and the camera
// goes on looking.
namespace {
void linkPaired(const std::string& id);   // (below, with the computers' page: its page opens)
}

static bool isComputerCode(NSString* text) {
    // "http://192.168.1.20:7480/0123456789abcdef01234567/" (or the page's app link)
    if ([text hasPrefix:@"tolgaplayer://link?"]) return true;
    NSRegularExpression* re = [NSRegularExpression
        regularExpressionWithPattern:@"^http://[0-9]{1,3}(\\.[0-9]{1,3}){3}:[0-9]{2,5}/[0-9a-fA-F]{16,64}/?$"
                             options:0 error:nil];
    return [re numberOfMatchesInString:text options:0 range:NSMakeRange(0, text.length)] == 1;
}

static UIColor* turquoise() { return [UIColor colorWithRed:0.0 green:0.75 blue:0.74 alpha:1.0]; }

// The camera, full screen. A code read: the picture holds still and the frame beats while the
// computer is asked who it is; then a tick in a turquoise circle (and the computer's page opens),
// or the frame shakes red and says why, and the camera goes on looking.
@interface TolgaCodeScanner : UIViewController <AVCaptureMetadataOutputObjectsDelegate>
@property(nonatomic, strong) AVCaptureSession* session;
@property(nonatomic, strong) AVCaptureVideoPreviewLayer* preview;
@property(nonatomic, strong) UILabel* hint;
@property(nonatomic, strong) UIView* frameView;
@property(nonatomic, strong) UIActivityIndicatorView* spinner;
@property(nonatomic, strong) UIButton* settingsButton;   // (after "can't reach": the Local Network switch)
@property(nonatomic, assign) BOOL busy;                   // a code being tried, or the tick showing
@property(nonatomic, assign) BOOL success;
@property(nonatomic, copy) NSString* lastCode;            // the code that failed, and when: not tried
@property(nonatomic, assign) CFTimeInterval lastCodeAt;   // again while it is still in view
@property(nonatomic, strong) NSTimer* poll;
@property(nonatomic, assign) CFTimeInterval askedAt;
@end

@implementation TolgaCodeScanner
- (void)viewDidLoad {
    [super viewDidLoad];
    self.view.backgroundColor = UIColor.blackColor;
    self.session = [AVCaptureSession new];
    AVCaptureDevice* camera = [AVCaptureDevice defaultDeviceWithMediaType:AVMediaTypeVideo];
    NSError* error = nil;
    AVCaptureDeviceInput* input = camera ? [AVCaptureDeviceInput deviceInputWithDevice:camera error:&error] : nil;
    if (input && [self.session canAddInput:input]) [self.session addInput:input];
    else std::fprintf(stderr, "[link] no camera: %s\n", error ? error.localizedDescription.UTF8String : "none");
    AVCaptureMetadataOutput* output = [AVCaptureMetadataOutput new];
    if ([self.session canAddOutput:output]) {
        [self.session addOutput:output];
        [output setMetadataObjectsDelegate:self queue:dispatch_get_main_queue()];
        if ([output.availableMetadataObjectTypes containsObject:AVMetadataObjectTypeQRCode])
            output.metadataObjectTypes = @[ AVMetadataObjectTypeQRCode ];
    }
    self.preview = [AVCaptureVideoPreviewLayer layerWithSession:self.session];
    self.preview.videoGravity = AVLayerVideoGravityResizeAspectFill;
    [self.view.layer addSublayer:self.preview];

    // where to hold the code: a rounded square in the middle
    self.frameView = [UIView new];
    self.frameView.layer.borderColor = turquoise().CGColor;
    self.frameView.layer.borderWidth = 3.0;
    self.frameView.layer.cornerRadius = 22.0;
    [self.view addSubview:self.frameView];

    self.hint = [UILabel new];
    self.hint.text = [NSString stringWithUTF8String:T("Point the camera at the code in Tolga Player on the computer: Settings > General > Phone Remote.")];
    self.hint.textColor = UIColor.whiteColor;
    self.hint.font = [UIFont systemFontOfSize:16 weight:UIFontWeightMedium];
    self.hint.numberOfLines = 0;
    self.hint.textAlignment = NSTextAlignmentCenter;
    self.hint.backgroundColor = [UIColor colorWithWhite:0.0 alpha:0.55];
    self.hint.layer.cornerRadius = 14.0;
    self.hint.clipsToBounds = YES;
    [self.view addSubview:self.hint];

    self.spinner = [[UIActivityIndicatorView alloc] initWithActivityIndicatorStyle:UIActivityIndicatorViewStyleLarge];
    self.spinner.color = UIColor.whiteColor;
    self.spinner.hidesWhenStopped = YES;
    [self.view addSubview:self.spinner];

    self.settingsButton = [UIButton buttonWithType:UIButtonTypeSystem];
    [self.settingsButton setTitle:[NSString stringWithUTF8String:T("Settings")] forState:UIControlStateNormal];
    self.settingsButton.titleLabel.font = [UIFont systemFontOfSize:17 weight:UIFontWeightSemibold];
    [self.settingsButton setTitleColor:UIColor.blackColor forState:UIControlStateNormal];
    self.settingsButton.backgroundColor = turquoise();
    self.settingsButton.layer.cornerRadius = 22.0;
    self.settingsButton.hidden = YES;
    [self.settingsButton addTarget:self action:@selector(openSettings) forControlEvents:UIControlEventTouchUpInside];
    [self.view addSubview:self.settingsButton];

    UIButton* cancel = [UIButton buttonWithType:UIButtonTypeSystem];
    [cancel setTitle:[NSString stringWithUTF8String:T("Cancel")] forState:UIControlStateNormal];
    cancel.titleLabel.font = [UIFont systemFontOfSize:18 weight:UIFontWeightSemibold];
    [cancel setTitleColor:UIColor.whiteColor forState:UIControlStateNormal];
    cancel.tag = 7;
    [cancel addTarget:self action:@selector(cancel) forControlEvents:UIControlEventTouchUpInside];
    [self.view addSubview:cancel];
}

- (void)viewDidLayoutSubviews {
    [super viewDidLayoutSubviews];
    const CGRect b = self.view.bounds;
    const UIEdgeInsets safe = self.view.safeAreaInsets;
    self.preview.frame = b;
    const CGFloat side = MIN(b.size.width, b.size.height) * 0.62;
    const CGRect square = CGRectMake((b.size.width - side) / 2, (b.size.height - side) / 2, side, side);
    if (!self.success) self.frameView.frame = square;   // (the tick's circle keeps its own size)
    self.spinner.center = CGPointMake(CGRectGetMidX(square), CGRectGetMidY(square));
    const CGFloat w = MIN(b.size.width - 40, 460);
    const CGSize fit = [self.hint sizeThatFits:CGSizeMake(w - 28, CGFLOAT_MAX)];
    self.hint.frame = CGRectMake((b.size.width - w) / 2, CGRectGetMaxY(square) + 24, w, fit.height + 24);
    self.settingsButton.frame = CGRectMake((b.size.width - 180) / 2, CGRectGetMaxY(self.hint.frame) + 16, 180, 44);
    UIView* cancel = [self.view viewWithTag:7];
    cancel.frame = CGRectMake(16, safe.top + 8, 110, 44);
    // the picture upright however the phone or iPad is held
    const UIInterfaceOrientation o = self.view.window.windowScene.interfaceOrientation;
    AVCaptureConnection* conn = self.preview.connection;
    if (@available(iOS 17.0, *)) {
        const CGFloat angle = o == UIInterfaceOrientationLandscapeRight       ? 0.0
                              : o == UIInterfaceOrientationLandscapeLeft      ? 180.0
                              : o == UIInterfaceOrientationPortraitUpsideDown ? 270.0
                                                                              : 90.0;
        if ([conn isVideoRotationAngleSupported:angle]) conn.videoRotationAngle = angle;
    } else {
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
        if (conn.isVideoOrientationSupported) {
            AVCaptureVideoOrientation v = AVCaptureVideoOrientationPortrait;
            if (o == UIInterfaceOrientationLandscapeLeft) v = AVCaptureVideoOrientationLandscapeLeft;
            else if (o == UIInterfaceOrientationLandscapeRight) v = AVCaptureVideoOrientationLandscapeRight;
            else if (o == UIInterfaceOrientationPortraitUpsideDown) v = AVCaptureVideoOrientationPortraitUpsideDown;
            conn.videoOrientation = v;
        }
#pragma clang diagnostic pop
    }
}

- (void)viewWillAppear:(BOOL)animated {
    [super viewWillAppear:animated];
    AVCaptureSession* session = self.session;
    dispatch_async(dispatch_get_global_queue(QOS_CLASS_USER_INITIATED, 0), ^{ [session startRunning]; });
}

- (void)viewWillDisappear:(BOOL)animated {
    [super viewWillDisappear:animated];
    [self.poll invalidate];
    self.poll = nil;
    AVCaptureSession* session = self.session;
    dispatch_async(dispatch_get_global_queue(QOS_CLASS_USER_INITIATED, 0), ^{ [session stopRunning]; });
}

- (void)cancel {
    self.busy = YES;
    [self dismissViewControllerAnimated:YES completion:nil];
}

- (void)openSettings {
    [[UIApplication sharedApplication] openURL:[NSURL URLWithString:UIApplicationOpenSettingsURLString] options:@{}
                             completionHandler:nil];
}

- (void)say:(const char*)text {
    self.hint.text = [NSString stringWithUTF8String:text];
    [self.view setNeedsLayout];
    [self.view layoutIfNeeded];
}

// the frame shakes red: wrong code, or the computer didn't answer
- (void)shake {
    [[UINotificationFeedbackGenerator new] notificationOccurred:UINotificationFeedbackTypeError];
    self.frameView.layer.borderColor = UIColor.systemRedColor.CGColor;
    CAKeyframeAnimation* a = [CAKeyframeAnimation animationWithKeyPath:@"transform.translation.x"];
    a.values = @[ @0, @-16, @16, @-11, @11, @-5, @5, @0 ];
    a.duration = 0.45;
    [self.frameView.layer addAnimation:a forKey:@"shake"];
    dispatch_after(dispatch_time(DISPATCH_TIME_NOW, int64_t(0.9 * NSEC_PER_SEC)), dispatch_get_main_queue(), ^{
        if (!self.busy) self.frameView.layer.borderColor = turquoise().CGColor;
    });
}

// the computer answered: the frame becomes a turquoise circle and a tick is drawn in it
- (void)tick {
    [[UINotificationFeedbackGenerator new] notificationOccurred:UINotificationFeedbackTypeSuccess];
    self.success = YES;
    [self.frameView.layer removeAllAnimations];
    const CGPoint c = self.frameView.center;
    const CGFloat d = 116.0;
    [UIView animateWithDuration:0.35 delay:0 usingSpringWithDamping:0.72 initialSpringVelocity:0.4 options:0
        animations:^{
            self.frameView.bounds = CGRectMake(0, 0, d, d);
            self.frameView.center = c;
            self.frameView.layer.cornerRadius = d / 2;
            self.frameView.backgroundColor = turquoise();
        }
        completion:^(BOOL) {
            UIBezierPath* path = [UIBezierPath bezierPath];
            [path moveToPoint:CGPointMake(d * 0.29, d * 0.52)];
            [path addLineToPoint:CGPointMake(d * 0.44, d * 0.66)];
            [path addLineToPoint:CGPointMake(d * 0.72, d * 0.36)];
            CAShapeLayer* check = [CAShapeLayer layer];
            check.path = path.CGPath;
            check.strokeColor = UIColor.whiteColor.CGColor;
            check.fillColor = UIColor.clearColor.CGColor;
            check.lineWidth = 8.0;
            check.lineCap = kCALineCapRound;
            check.lineJoin = kCALineJoinRound;
            [self.frameView.layer addSublayer:check];
            CABasicAnimation* draw = [CABasicAnimation animationWithKeyPath:@"strokeEnd"];
            draw.fromValue = @0.0;
            draw.toValue = @1.0;
            draw.duration = 0.3;
            draw.timingFunction = [CAMediaTimingFunction functionWithName:kCAMediaTimingFunctionEaseOut];
            [check addAnimation:draw forKey:@"draw"];
        }];
    // (the cornerRadius doesn't animate with UIView: Core Animation does it)
    CABasicAnimation* round = [CABasicAnimation animationWithKeyPath:@"cornerRadius"];
    round.fromValue = @22.0;
    round.toValue = @(d / 2);
    round.duration = 0.35;
    [self.frameView.layer addAnimation:round forKey:@"round"];
}

- (void)captureOutput:(AVCaptureOutput*)output didOutputMetadataObjects:(NSArray<__kindof AVMetadataObject*>*)objects
       fromConnection:(AVCaptureConnection*)connection {
    if (self.busy || !g->link) return;
    for (AVMetadataObject* o in objects) {
        if (![o isKindOfClass:[AVMetadataMachineReadableCodeObject class]]) continue;
        NSString* text = ((AVMetadataMachineReadableCodeObject*)o).stringValue;
        if (!text) continue;
        // (a code that just failed, still in view, is tried again only after a moment)
        if ([text isEqualToString:self.lastCode] && CACurrentMediaTime() - self.lastCodeAt < 4.0) return;
        if (!isComputerCode(text)) {
            std::fprintf(stderr, "[link] a code that isn't a computer's: %s\n", text.UTF8String);
            self.lastCode = text;
            self.lastCodeAt = CACurrentMediaTime();
            self.settingsButton.hidden = YES;
            [self say:T("That isn't Tolga Player's code. It is in Settings > General > Phone Remote on the computer.")];
            [self shake];
            return;
        }
        // the picture holds still, the frame beats, the computer is asked who it is
        std::fprintf(stderr, "[link] computer's code read\n");
        self.busy = YES;
        self.lastCode = text;
        self.settingsButton.hidden = YES;
        self.preview.connection.enabled = NO;
        [[[UIImpactFeedbackGenerator alloc] initWithStyle:UIImpactFeedbackStyleLight] impactOccurred];
        CABasicAnimation* beat = [CABasicAnimation animationWithKeyPath:@"transform.scale"];
        beat.fromValue = @1.0;
        beat.toValue = @1.05;
        beat.duration = 0.45;
        beat.autoreverses = YES;
        beat.repeatCount = HUGE_VALF;
        beat.timingFunction = [CAMediaTimingFunction functionWithName:kCAMediaTimingFunctionEaseInEaseOut];
        [self.frameView.layer addAnimation:beat forKey:@"beat"];
        [self.spinner startAnimating];
        [self say:T("Connecting to the computer...")];
        g->link->pair(text.UTF8String);
        self.askedAt = CACurrentMediaTime();
        self.poll = [NSTimer scheduledTimerWithTimeInterval:0.1 target:self selector:@selector(check:) userInfo:nil
                                                   repeats:YES];
        return;
    }
}

// the computer's answer (LinkClient asks on its own thread)
- (void)check:(NSTimer*)timer {
    const LinkClient::PairResult r = g->link->pairingResult();
    if (!r.done && CACurrentMediaTime() - self.askedAt < 10.0) return;
    [timer invalidate];
    self.poll = nil;
    [self.spinner stopAnimating];
    [self.frameView.layer removeAnimationForKey:@"beat"];
    if (r.done && r.ok) {
        [self say:TF("Connected to {}.", {r.text}).c_str()];
        [self tick];
        const std::string id = r.id;
        dispatch_after(dispatch_time(DISPATCH_TIME_NOW, int64_t(1.3 * NSEC_PER_SEC)), dispatch_get_main_queue(), ^{
            [self dismissViewControllerAnimated:YES completion:^{ linkPaired(id); }];
        });
        return;
    }
    // why, and what to do; the camera looks again
    std::string why = r.done ? T(r.text.c_str()) : T("Can't reach the computer. Is this phone on the same network?");
    const bool unreachable = !r.done || r.text.rfind("Can't reach", 0) == 0;
    if (unreachable) {
        why += std::string("\n") + T("If it is, Tolga Player may not be allowed on the local network: Settings > Privacy & Security > Local Network.");
        self.settingsButton.hidden = NO;
    }
    [self say:why.c_str()];
    [self shake];
    self.lastCodeAt = CACurrentMediaTime();
    self.preview.connection.enabled = YES;
    self.busy = NO;
}
@end

// "Add a Computer...": the camera, once iOS lets the app use it (asked the first time)
static void scanComputerCode() {
    UIViewController* root = rootViewController();
    if (!root) return;
    // (an Objective-C block, not a C++ lambda: a block holding a C++ object can't be jumped over
    // by the switch's cases)
    void (^show)(void) = ^{
        TolgaCodeScanner* scanner = [TolgaCodeScanner new];
        scanner.modalPresentationStyle = UIModalPresentationFullScreen;
        [root presentViewController:scanner animated:YES completion:nil];
    };
    switch ([AVCaptureDevice authorizationStatusForMediaType:AVMediaTypeVideo]) {
    case AVAuthorizationStatusAuthorized:
        show();
        break;
    case AVAuthorizationStatusNotDetermined: {
        [AVCaptureDevice requestAccessForMediaType:AVMediaTypeVideo completionHandler:^(BOOL granted) {
            dispatch_async(dispatch_get_main_queue(), ^{
                if (granted) show();
            });
        }];
        break;
    }
    default: {   // turned off (or not allowed on this device): where to turn it on
        UIAlertController* alert = [UIAlertController
            alertControllerWithTitle:[NSString stringWithUTF8String:T("Camera")]
                             message:[NSString stringWithUTF8String:T("Tolga Player can't use the camera. Turn it on in Settings to scan the computer's code.")]
                      preferredStyle:UIAlertControllerStyleAlert];
        [alert addAction:[UIAlertAction actionWithTitle:[NSString stringWithUTF8String:T("Cancel")]
                                                  style:UIAlertActionStyleCancel handler:nil]];
        [alert addAction:[UIAlertAction actionWithTitle:[NSString stringWithUTF8String:T("Settings")]
                                                  style:UIAlertActionStyleDefault handler:^(UIAlertAction*) {
            [[UIApplication sharedApplication] openURL:[NSURL URLWithString:UIApplicationOpenSettingsURLString]
                                               options:@{} completionHandler:nil];
        }]];
        [root presentViewController:alert animated:YES completion:nil];
        break;
    }
    }
}

// A computer taken off this phone's list, asked first. `off`: it was tapped while it can't be
// reached (said so; forgetting it is one of the answers). To have it again: its code once more.
static void askForgetComputer(const std::string& id, const std::string& name, bool off) {
    UIViewController* root = rootViewController();
    if (!root || !g->link) return;
    const std::string cid = id, cname = name;   // (copies: the block outlives the arguments)
    std::fprintf(stderr, "[link] asking whether to forget %s (%s)%s\n", name.c_str(), id.substr(0, 8).c_str(), off ? ", it is off" : "");
    const std::string title = off ? TF("{} is off", {name}) : TF("Forget {}?", {name});
    const char* message = off ? T("Open Tolga Player on the computer, on the same network as this phone.")
                              : T("To connect again, scan the code on the computer once more.");
    UIAlertController* alert = [UIAlertController alertControllerWithTitle:[NSString stringWithUTF8String:title.c_str()]
                                                                   message:[NSString stringWithUTF8String:message]
                                                            preferredStyle:UIAlertControllerStyleAlert];
    [alert addAction:[UIAlertAction actionWithTitle:off ? @"OK" : [NSString stringWithUTF8String:T("Cancel")]
                                              style:UIAlertActionStyleCancel handler:nil]];
    [alert addAction:[UIAlertAction actionWithTitle:[NSString stringWithUTF8String:T("Forget This Computer")]
                                              style:UIAlertActionStyleDestructive handler:^(UIAlertAction*) {
        std::fprintf(stderr, "[link] forgot %s (%s)\n", cname.c_str(), cid.substr(0, 8).c_str());
        if (g->link) g->link->unpair(cid, phoneshare::id());   // (the computer told too: the link ends both ways)
        if (g->linkPage == cid) {
            g->linkPage.clear();
            g->compScroll = 0.0f;
        }
        if (g->filesComputer == cid) g->filesComputer.clear();
    }]];
    [root presentViewController:alert animated:YES completion:nil];
}

// ---------------------------------------------------------------- fonts
// Whether ImGui's font reader (stb_truetype) can read a font file: "" yes, else why not. A
// private copy of the same reader (static), so a file it refuses is left out instead of
// stopping the app in ImGui's assert.
#define STBTT_STATIC
// (the reader stops the app on a character map it doesn't know, the "high-byte" one some
// Japanese and Chinese fonts have: in this copy it says "no such letter" instead, and that font
// isn't used)
#define STBTT_assert(x) ((void)0)
#define STB_TRUETYPE_IMPLEMENTATION
#include "imstb_truetype.h"

// A font file mapped into memory (read only, never unmapped): the system reads only the parts
// used, the check below looks at the tables, and ImGui reads its glyphs from the same pages,
// with no copy of tens of megabytes.
struct MappedFont {
    void* data = nullptr;
    size_t size = 0;
};
static bool mapFont(const std::string& path, MappedFont& out) {
    const int fd = open(path.c_str(), O_RDONLY);
    if (fd < 0) return false;
    struct stat st{};
    if (fstat(fd, &st) != 0 || st.st_size < 12) {
        close(fd);
        return false;
    }
    void* p = mmap(nullptr, size_t(st.st_size), PROT_READ, MAP_PRIVATE, fd, 0);
    close(fd);   // (the mapping stays)
    if (p == MAP_FAILED) return false;
    out.data = p;
    out.size = size_t(st.st_size);
    return true;
}

// A font's PostScript name, as the reader sees it ("" none)
static std::string fontPsName(const stbtt_fontinfo& info) {
    int len = 0;
    const char* n = stbtt_GetFontNameString(&info, &len, STBTT_PLATFORM_ID_MICROSOFT, STBTT_MS_EID_UNICODE_BMP,
                                            STBTT_MS_LANG_ENGLISH, 6);
    std::string out;
    if (n) {   // (UTF-16, big-endian: the PostScript name is ASCII)
        for (int i = 0; i + 1 < len; i += 2) out += n[i + 1];
        return out;
    }
    n = stbtt_GetFontNameString(&info, &len, STBTT_PLATFORM_ID_MAC, STBTT_MAC_EID_ROMAN, STBTT_MAC_LANG_ENGLISH, 6);
    return n ? std::string(n, size_t(len)) : std::string();
}

// A font's tables, by their names ("cmap head glyf ..."), for the log
static std::string fontTables(const unsigned char* data, size_t size, int offset) {
    std::string out;
    if (size_t(offset) + 12 > size) return out;
    const int n = (data[offset + 4] << 8) | data[offset + 5];
    for (int i = 0; i < n && size_t(offset) + 12 + size_t(i) * 16 + 4 <= size; ++i) {
        const unsigned char* t = data + offset + 12 + i * 16;
        if (!out.empty()) out += ' ';
        out.append(reinterpret_cast<const char*>(t), 4);
    }
    return out;
}

// Which font of a file (a .ttc holds several) ImGui's reader can use for `wanted` (a PostScript
// name), one that has the letter `sample`: its number in `index`, "" if found, else why not.
// The one named first; else any of the file's that the reader reads and that has the letter.
static std::string fontReadable(const MappedFont& f, const std::string& wanted, int sample, int& index) {
    const unsigned char* data = static_cast<const unsigned char*>(f.data);
    const int count = std::max(1, stbtt_GetNumberOfFonts(data));
    int readable = 0, withLetter = -1, named = -1;
    std::string firstTables, namedTables;
    for (int i = 0; i < count; ++i) {
        const int offset = stbtt_GetFontOffsetForIndex(data, i);
        if (offset < 0 || size_t(offset) + 12 > f.size) continue;
        stbtt_fontinfo info;
        const std::string ps = [&] {   // (the name table alone: read even when the glyphs can't be)
            stbtt_fontinfo probe{};
            probe.data = const_cast<unsigned char*>(data);
            probe.fontstart = offset;
            return fontPsName(probe);
        }();
        const bool ok = stbtt_InitFont(&info, data, offset) != 0;
        if (i == 0) firstTables = fontTables(data, f.size, offset);
        if (ps == wanted) namedTables = fontTables(data, f.size, offset);
        if (!ok) continue;
        ++readable;
        const bool has = stbtt_FindGlyphIndex(&info, sample) != 0;
        if (ps == wanted && has) named = i;
        if (has && withLetter < 0) withLetter = i;
    }
    if (named >= 0) { index = named; return {}; }
    if (withLetter >= 0) {
        index = withLetter;
        std::fprintf(stderr, "[ios] font %s: not readable itself; font %d of the same file is (%d of %d readable)\n",
                     wanted.c_str(), withLetter, readable, count);
        return {};
    }
    char why[600];
    std::snprintf(why, sizeof why, "the reader can't use it (%zu bytes, %d font(s), %d readable; its tables: %s)", f.size, count,
                  readable, (namedTables.empty() ? firstTables : namedTables).c_str());
    return why;
}

// ---------------------------------------------------------------- shared folders (SMB)
// A server's password, in the Keychain (this device only, readable after the first unlock:
// a film may go on playing with the phone locked)
static void keychainSet(const std::string& host, const std::string& password) {
    NSDictionary* query = @{(__bridge id)kSecClass : (__bridge id)kSecClassGenericPassword,
                            (__bridge id)kSecAttrService : @"app.tolga.player.smb",
                            (__bridge id)kSecAttrAccount : [NSString stringWithUTF8String:host.c_str()] ?: @""};
    SecItemDelete((__bridge CFDictionaryRef)query);
    if (password.empty()) return;
    NSMutableDictionary* add = [query mutableCopy];
    add[(__bridge id)kSecValueData] = [NSData dataWithBytes:password.data() length:password.size()];
    add[(__bridge id)kSecAttrAccessible] = (__bridge id)kSecAttrAccessibleAfterFirstUnlockThisDeviceOnly;
    const OSStatus st = SecItemAdd((__bridge CFDictionaryRef)add, nullptr);
    if (st != errSecSuccess) std::fprintf(stderr, "[smb] keychain: %d\n", int(st));
}

static std::string keychainGet(const std::string& host) {
    NSDictionary* query = @{(__bridge id)kSecClass : (__bridge id)kSecClassGenericPassword,
                            (__bridge id)kSecAttrService : @"app.tolga.player.smb",
                            (__bridge id)kSecAttrAccount : [NSString stringWithUTF8String:host.c_str()] ?: @"",
                            (__bridge id)kSecReturnData : @YES,
                            (__bridge id)kSecMatchLimit : (__bridge id)kSecMatchLimitOne};
    CFTypeRef out = nullptr;
    if (SecItemCopyMatching((__bridge CFDictionaryRef)query, &out) != errSecSuccess || !out) return {};
    NSData* data = (__bridge_transfer NSData*)out;
    return std::string(static_cast<const char*>(data.bytes), data.length);
}

// the servers kept: <config dir>/smb-servers.json (host and user; never the password)
static void saveSmbServers() {
    nlohmann::json list = nlohmann::json::array();
    {
        std::lock_guard<std::mutex> lock(g->smbMutex);
        for (const auto& sv : g->smbServers) list.push_back({{"host", sv.host}, {"user", sv.user}});
    }
    std::ofstream out(g->configDir + "smb-servers.json", std::ios::trunc);
    out << list.dump(1);
}

static void loadSmbServers() {
    std::ifstream in(g->configDir + "smb-servers.json");
    const nlohmann::json list = nlohmann::json::parse(in, nullptr, false);
    if (!list.is_array()) return;
    std::lock_guard<std::mutex> lock(g->smbMutex);
    for (const auto& j : list) {
        const std::string host = j.value("host", "");
        if (!host.empty()) g->smbServers.push_back({host, j.value("user", "")});
    }
}

// "Add Server...": its address (nas.local, 192.168.1.20, or smb://nas/Movies), user name and
// password. The share in an address opens straight away.
static void askSmbServer() {
    UIViewController* root = rootViewController();
    if (!root) return;
    UIAlertController* alert = [UIAlertController alertControllerWithTitle:[NSString stringWithUTF8String:T("Shared Folder (SMB)")]
                                                                   message:nil
                                                            preferredStyle:UIAlertControllerStyleAlert];
    [alert addTextFieldWithConfigurationHandler:^(UITextField* f) {
        f.placeholder = [NSString stringWithUTF8String:T("Server address (nas.local or 192.168.1.20)")];
        f.keyboardType = UIKeyboardTypeURL;
        f.autocapitalizationType = UITextAutocapitalizationTypeNone;
        f.autocorrectionType = UITextAutocorrectionTypeNo;
    }];
    [alert addTextFieldWithConfigurationHandler:^(UITextField* f) {
        f.placeholder = [NSString stringWithUTF8String:T("User Name (optional)")];
        f.textContentType = UITextContentTypeUsername;
        f.autocapitalizationType = UITextAutocapitalizationTypeNone;
        f.autocorrectionType = UITextAutocorrectionTypeNo;
    }];
    [alert addTextFieldWithConfigurationHandler:^(UITextField* f) {
        f.placeholder = [NSString stringWithUTF8String:T("Password")];
        f.secureTextEntry = YES;
        f.textContentType = UITextContentTypePassword;
    }];
    __weak UIAlertController* weak = alert;
    [alert addAction:[UIAlertAction actionWithTitle:[NSString stringWithUTF8String:T("Cancel")] style:UIAlertActionStyleCancel handler:nil]];
    [alert addAction:[UIAlertAction actionWithTitle:[NSString stringWithUTF8String:T("Save")] style:UIAlertActionStyleDefault
                                            handler:^(UIAlertAction*) {
        std::string addr = (weak.textFields[0].text ?: @"").UTF8String;
        const std::string user = (weak.textFields[1].text ?: @"").UTF8String;
        const std::string pass = (weak.textFields[2].text ?: @"").UTF8String;
        while (!addr.empty() && addr.back() == ' ') addr.pop_back();
        while (!addr.empty() && addr.front() == ' ') addr.erase(0, 1);
        if (addr.rfind("smb://", 0) != 0) addr = "smb://" + addr;
        std::string host, share, path;
#if TOLGA_SMB
        if (!smb::parse(addr, host, share, path) || host.empty()) return;
#else
        return;
#endif
        {
            std::lock_guard<std::mutex> lock(g->smbMutex);
            auto it = std::find_if(g->smbServers.begin(), g->smbServers.end(), [&](const auto& s) { return s.host == host; });
            if (it != g->smbServers.end()) it->user = user;
            else g->smbServers.push_back({host, user});
        }
        keychainSet(host, pass);
        saveSmbServers();
        std::fprintf(stderr, "[smb] server %s kept (%s)\n", host.c_str(), user.empty() ? "guest" : "with a user name");
        g->smbHost = host;
        g->smbShare = share;
        g->smbPath = path;
        g->smbJob.reset();
    }]];
    [root presentViewController:alert animated:YES completion:nil];
}

void hapticTick();   // a light click under the finger (a ruler passing a step)

// ---------------------------------------------------------------- drawing helpers
// the playlist's footer icons (as on the desktop)
void iconRepeat(ImDrawList* dl, ImVec2 c, ImU32 col, bool one) {
    dl->AddLine({c.x - 8, c.y + 1}, {c.x - 8, c.y - 4}, col, 1.8f);
    dl->AddLine({c.x - 8, c.y - 4}, {c.x + 7, c.y - 4}, col, 1.8f);
    dl->AddTriangleFilled({c.x + 5, c.y - 8}, {c.x + 10, c.y - 4}, {c.x + 5, c.y}, col);
    dl->AddLine({c.x + 8, c.y - 1}, {c.x + 8, c.y + 4}, col, 1.8f);
    dl->AddLine({c.x + 8, c.y + 4}, {c.x - 7, c.y + 4}, col, 1.8f);
    dl->AddTriangleFilled({c.x - 5, c.y}, {c.x - 10, c.y + 4}, {c.x - 5, c.y + 8}, col);
    if (one) dl->AddText(ImGui::GetFont(), 11.0f, {c.x + 8, c.y - 16}, col, "1");
}
void iconShuffle(ImDrawList* dl, ImVec2 c, ImU32 col) {
    dl->AddBezierCubic({c.x - 9, c.y - 5}, {c.x - 1, c.y - 5}, {c.x - 1, c.y + 5}, {c.x + 7, c.y + 5}, col, 1.8f);
    dl->AddBezierCubic({c.x - 9, c.y + 5}, {c.x - 1, c.y + 5}, {c.x - 1, c.y - 5}, {c.x + 7, c.y - 5}, col, 1.8f);
    dl->AddTriangleFilled({c.x + 6, c.y - 9}, {c.x + 11, c.y - 5}, {c.x + 6, c.y - 1}, col);
    dl->AddTriangleFilled({c.x + 6, c.y + 1}, {c.x + 11, c.y + 5}, {c.x + 6, c.y + 9}, col);
}
void iconSort(ImDrawList* dl, ImVec2 c, ImU32 col) {
    dl->AddLine({c.x - 5, c.y + 8}, {c.x - 5, c.y - 7}, col, 1.8f);
    dl->AddTriangleFilled({c.x - 10, c.y - 3}, {c.x - 5, c.y - 9}, {c.x, c.y - 3}, col);
    dl->AddLine({c.x + 5, c.y - 8}, {c.x + 5, c.y + 7}, col, 1.8f);
    dl->AddTriangleFilled({c.x, c.y + 3}, {c.x + 5, c.y + 9}, {c.x + 10, c.y + 3}, col);
}
void iconTrash(ImDrawList* dl, ImVec2 c, ImU32 col) {
    dl->AddLine({c.x - 8, c.y - 6}, {c.x + 8, c.y - 6}, col, 1.8f);
    dl->AddLine({c.x - 2, c.y - 9}, {c.x + 2, c.y - 9}, col, 1.8f);
    dl->AddRect({c.x - 6, c.y - 6}, {c.x + 6, c.y + 8}, col, 1.5f, 0, 1.8f);
    dl->AddLine({c.x - 2, c.y - 2}, {c.x - 2, c.y + 5}, col, 1.4f);
    dl->AddLine({c.x + 2, c.y - 2}, {c.x + 2, c.y + 5}, col, 1.4f);
}

namespace {

void addSmbServer() { askSmbServer(); }
void forgetSmbServer(const std::string& host) {
    {
        std::lock_guard<std::mutex> lock(g->smbMutex);
        g->smbServers.erase(std::remove_if(g->smbServers.begin(), g->smbServers.end(),
                                           [&](const auto& s) { return s.host == host; }),
                            g->smbServers.end());
    }
    keychainSet(host, "");
    saveSmbServers();
}

void askOpenSubtitlesAccount() { showOpenSubtitlesAccount(); }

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
std::string fitText(const std::string& text, float size, float maxW);   // (below)
void panelRect(ImVec2 size, const SDL_Rect& safe, ImVec2& a, ImVec2& b);
void drawPanel(ImDrawList* dl, ImVec2 size, const SDL_Rect& safe, Uint64 now);
void setFill(bool fill, Uint64 now);
std::string storePrice();   // the App Store purchase (TolgaStore.swift): its price, "…" while busy
void storeBuy();
void storeRestore();
void savePicture(Uint64 now);

const ImU32 kAccent = IM_COL32(10, 132, 255, 255);        // the system's blue: what is chosen
const ImU32 kPanelFill = IM_COL32(28, 28, 32, 215);       // darker than the bar: long text on it
const ImU32 kMuted = IM_COL32(255, 255, 255, 140);

std::string fileName(const std::string& path) {
    const size_t slash = path.find_last_of('/');
    return slash == std::string::npos ? path : path.substr(slash + 1);
}

void drawIdle(ImDrawList* dl, ImVec2 size, const SDL_Rect& safe);   // (ios/HomeScreen.inc)
bool nextUpCardAt(ImVec2 size, const SDL_Rect& safe, ImVec2& ca, ImVec2& cb);   // (below)
void drawNextUpCard(ImDrawList* dl, ImVec2 ca, ImVec2 cb, Uint64 now);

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

// the TV button: the cast sign (a screen open at its lower left corner, waves coming out of
// it), drawn on a 24-unit grid; `s` is its width
void castIcon(ImDrawList* dl, ImVec2 c, ImU32 col, float s = 22.0f) {
    const float k = s / 24.0f;
    auto P = [&](float x, float y) { return ImVec2(c.x + (x - 12.0f) * k, c.y + (y - 12.0f) * k); };
    const float w = 2.0f * k, pi = 3.14159265f;
    // the screen: up the left side to the corner, along the top, down the right, back along the bottom
    dl->PathLineTo(P(2, 8));
    dl->PathArcTo(P(3.5f, 5.5f), 1.5f * k, pi, pi * 1.5f, 6);
    dl->PathArcTo(P(20.5f, 5.5f), 1.5f * k, pi * 1.5f, pi * 2.0f, 6);
    dl->PathArcTo(P(20.5f, 18.5f), 1.5f * k, 0.0f, pi * 0.5f, 6);
    dl->PathLineTo(P(14, 20));
    dl->PathStroke(col, 0, w);
    // the waves from the lower left corner
    dl->PathArcTo(P(1, 21), 6.0f * k, -pi * 0.5f, 0.0f, 10);
    dl->PathStroke(col, 0, w);
    dl->PathArcTo(P(1, 21), 10.0f * k, -pi * 0.5f, 0.0f, 14);
    dl->PathStroke(col, 0, w);
    dl->PathLineTo(P(1, 21));
    dl->PathArcTo(P(1, 21), 3.0f * k, -pi * 0.5f, 0.0f, 8);
    dl->PathFillConvex(col);
}

// `text` cut to `maxW` at `size`, with "..." at the end when it was too long
std::string fitText(const std::string& text, float size, float maxW) {
    ImFont* f = ImGui::GetFont();
    if (f->CalcTextSizeA(size, FLT_MAX, 0.0f, text.c_str()).x <= maxW) return text;
    std::string s = text;
    while (!s.empty()) {
        do s.pop_back(); while (!s.empty() && (static_cast<unsigned char>(s.back()) & 0xC0) == 0x80);  // whole UTF-8 letters
        if (!s.empty()) s.pop_back();
        if (f->CalcTextSizeA(size, FLT_MAX, 0.0f, (s + "...").c_str()).x <= maxW) return s + "...";
    }
    return "...";
}

bool isGoogleCast(const std::string& deviceId) { return deviceId.rfind("gcast:", 0) == 0; }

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
        g->note = T("The trial has ended. You can unlock AirPlay and Google Cast below.");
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
    g->castSentAudio = -1;
    g->castSentSub = -1;
    for (const Track& t : st.tracks) {
        if (t.type == "audio" && t.selected) g->castSentAudio = t.id;
        if (t.type == "sub" && t.selected && isTextSubtitle(t)) g->castSentSub = t.id;   // (a picture one the TV can't show)
    }
    g->castSeenSerial = 0;
    g->castPath = st.path;
    g->castTarget = d;
    g->castHls = false;
    g->castDelaySent = g->castDelaySeen = st.subDelay;
    g->airplay->startCast(d.deviceId, st.path, st.timePos, st.duration, tracks, st.subDelay);
    g->panel = 0;
}

// The video sent to the TV again from where it is, with the sound chosen here and subtitle `sub`
// (the tracks changed: a subtitle was added, or the TV can't switch as it plays)
void castResend(int64_t sub) {
    MpvPlayer& p = g->player;
    const CastStatus& c = g->cast;
    g->castSentSub = sub;
    std::vector<CastTrack> tracks = castTracks(p.state());
    for (CastTrack& t : tracks) {
        if (t.type == "audio") t.selected = t.mpvId == g->castSentAudio;
        if (t.type == "sub") t.selected = t.mpvId == sub;
    }
    const double dur = c.duration > 0.0 ? c.duration : p.state().duration;
    g->castSeenSerial = 0;
    g->castDelaySent = g->castDelaySeen = p.state().subDelay;
    g->airplay->startCast(c.deviceId, p.state().path, c.position, dur, tracks, p.state().subDelay);
}

// A sound or subtitle picked for the TV. HLS (several tracks): switched on the TV as it plays.
// Otherwise the video is sent again from where it is, with the new choice.
void castPick(bool audio, int64_t id) {
    MpvPlayer& p = g->player;
    const CastStatus& c = g->cast;
    if (audio) {
        g->castSentAudio = id;
        p.selectAudio(id);   // here too: the film goes on with it when casting stops
    } else {
        g->castSentSub = id;
        p.selectSubtitle(id);
    }
    std::fprintf(stderr, "[cast] %s %lld picked for the TV (%s)\n", audio ? "audio" : "sub", (long long)id,
                 c.hls ? "switched there" : "sending again");
    if (c.hls) {
        if (audio) g->airplay->selectAudio(id);
        else g->airplay->selectSubtitle(id);
        return;
    }
    castResend(g->castSentSub);
}

void openPanel(int which, Uint64 now);

// ---------------------------------------------------------------- the user's computers
// Tolga Player on the user's Mac or PC (src/LinkClient.h, docs/ecosystem.md): paired from the
// link on its remote page, then listed under Network, where its page shows what plays there
// (with a small remote) and its recent files, which play here (streamed) or there.

uint64_t steadyMs() {
    return uint64_t(std::chrono::duration_cast<std::chrono::milliseconds>(
                        std::chrono::steady_clock::now().time_since_epoch()).count());
}

std::string withoutExtension(const std::string& name) {
    const size_t dot = name.find_last_of('.');
    return dot == std::string::npos || dot == 0 ? name : name.substr(0, dot);
}

// "tolgaplayer://link?u=...": the computer is asked who it is; Network shows it once it answers
void linkPair(const std::string& url, Uint64 now) {
    if (!g->link) return;
    g->link->pair(url);
    g->linkPairing = true;
    g->note = T("Connecting to the computer...");
    g->noteUntil = now + 10000;
}

// Paired from the camera (its tick shown there): the computer's page opens in Network
void linkPaired(const std::string& id) {
    g->linkPage = id;
    g->linkHelp = false;
    g->panel = 0;   // (its page is a screen of its own)
    g->folderStack.clear();
    g->compSub = 0;
    g->compFiles = false;
    g->compScroll = 0.0f;
}

// Where the computer's file was left here, for the computer (it goes on from there next time)
void linkReport() {
    if (!g->link || g->linkUrl.empty() || g->linkLastPos <= 0.0) return;
    g->link->command(g->linkId, "resume", g->linkKey, g->linkLastPos, g->linkDur);
}

// A computer's file, played here: streamed from the computer, from where it was left there
// "[open]" lines: the steps of a film opening (load sent, loaded, playing, first picture drawn)
// (a computer's film: each line goes to that computer's log too, "[from the phone]" with
// TOLGA_LINK_DEBUG=1 there: both sides' times in one log)
void openLine(const std::string& line) {
    std::fprintf(stderr, "%s\n", line.c_str());
    if (g->link && !g->openFrom.empty()) g->link->commandNow(g->openFrom, "log", line);
}
// "[back]" lines: from coming back on the screen until the computers are told that it is here
// (to each paired computer's log too, "[from the phone]" with TOLGA_LINK_DEBUG=1 there)
void backLine(const std::string& what) {
    if (!g->backNs) return;
    char line[300];
    std::snprintf(line, sizeof line, "[back] +%5.0f ms: %s", (SDL_GetTicksNS() - g->backNs) / 1e6, what.c_str());
    std::fprintf(stderr, "%s\n", line);
    if (g->link)
        for (const LinkComputer& c : g->link->computers()) g->link->commandNow(c.id, "log", line);
}
void openStep(const char* what) {
    if (!g->openNs) return;
    char line[200];
    std::snprintf(line, sizeof line, "[open] +%5.0f ms: %s", (SDL_GetTicksNS() - g->openNs) / 1e6, what);
    openLine(line);
}
void openTimed(const char* kind, const std::string& path) {
    g->openNs = SDL_GetTicksNS();
    g->openRestarts = g->player.state().restarts;
    g->openStage = 0;
    g->openFrom = !g->linkUrl.empty() && path == g->linkUrl ? g->linkId : std::string();
    openLine("[open] " + std::string(kind) + ": " + fileName(path));
}

void linkPlayHere(const std::string& id, const LinkFile& f, Uint64 now) {
    if (!g->link) return;
    const std::string url = g->link->fileUrl(id, f.key, f.name);
    if (url.empty()) return;
    linkReport();   // (the one playing before, if it was one too)
    std::fprintf(stderr, "[link] playing %s here from %.1f s\n", f.name.c_str(), f.pos);
    g->linkUrl = url;
    g->linkId = id;
    g->linkKey = f.key;
    g->linkDur = f.dur;
    g->linkStartAt = f.pos;
    g->linkLastPos = -1.0;
    g->linkReportAt = now;
    g->linkSeen = false;
    // from where it is there, at once: mpv seeks as it opens it (a load from the start, then a
    // seek, read the film's start over the network first, then its place)
    g->linkStartedWith = f.pos > 0.0 ? url : std::string();
    openTimed("a computer's file", url);
    g->player.load(url, withoutExtension(f.name), f.pos);
    g->panel = 0;
    showControls(now);
}

// The computer's film on the lock screen and in the Dynamic Island, while it plays there and
// nothing plays here: started, told what changes (its title, paused or not, a jump, not each
// second: it runs on its own clock), ended when it stops there, the computer goes, or this
// phone plays. (In the background the app is asleep: the activity's buttons move it on.)
void tickLive(const std::string& id, Uint64 now) {
    const PlayerState& st = g->player.state();
    std::string name;
    bool on = false;
    for (const LinkComputer& k : g->link->computers())
        if (k.id == id) {
            name = k.name;
            on = k.online;
        }
    const LinkState ls = g->link->state();
    if (!id.empty() && on && st.idle && !ls.ok) return;   // (no answer this once: as it was)
    if (id.empty() && st.idle) return;   // (a panel of the app's open: none watched now, it stays as it was)
    const bool want = !id.empty() && on && st.idle && ls.ok && !ls.closed && (!ls.idle || !ls.tv.empty()) && ls.dur > 0;
    if (!want) {
        if (g->liveShown) {
            std::fprintf(stderr, "[live] ending (%s)\n", !st.idle ? "this phone plays" : !on ? "the computer went" : "nothing plays there");
            liveEnd();
            g->liveShown = false;
            g->liveKey.clear();
        }
        return;
    }
    const double pos = std::min(ls.dur, ls.pos + (ls.paused ? 0.0 : double(steadyMs() - ls.atMs) / 1000.0));
    const std::string subtitle = TF("Playing on {}", {ls.tv.empty() ? name : ls.tv});
    const std::string key = ls.title + "|" + subtitle + "|" + (ls.paused ? "p" : "r");
    const double predicted = g->livePos + (ls.paused || !g->liveShown ? 0.0 : double(now - g->liveAt) / 1000.0);
    if (g->liveShown && key == g->liveKey && std::fabs(pos - predicted) < 3.0 && std::fabs(ls.dur - g->liveDur) < 1.0) return;
    const std::string url = g->link->address(id) + "cmd";
    std::fprintf(stderr, "[live] %s: %s at %.1f s of %.1f%s\n", g->liveShown ? "moving on" : "starting", ls.title.c_str(), pos,
                 ls.dur, ls.paused ? " (paused)" : "");
    liveShow(ls.title, subtitle, ls.paused, pos, ls.dur, url);
    g->liveShown = true;
    g->liveKey = key;
    g->livePos = pos;
    g->liveDur = ls.dur;
    g->liveAt = now;
}

// every frame: the pairing's answer, the page being watched, where a streamed file is
void tickShare(Uint64 now);
void tickDownloads(Uint64 now);   // (HomeScreen.inc)
void tickLink(Uint64 now) {
    if (!g->link) return;
    tickShare(now);
    tickDownloads(now);
    const PlayerState& st = g->player.state();
    g->pendingStyle.tick(g->player, st, now);
    if (g->linkPairing) {
        const LinkClient::PairResult r = g->link->pairingResult();
        if (r.done) {
            g->linkPairing = false;
            g->note = r.ok ? TF("Connected to {}.", {r.text}) : std::string(T(r.text.c_str()));
            g->noteUntil = now + 4000;
            if (r.ok && g->player.state().idle) linkPaired(r.id);   // its page opens
        }
    }
    // kept fresh: the computer whose page is open; on the home screen the first one that is on
    // (its card says what plays there)
    if (!g->remoteWanted.empty() && now > g->remoteWantedUntil) {
        std::fprintf(stderr, "[link] the computer said it plays, but its state didn't: no remote\n");
        g->remoteWanted.clear();
    }
    std::string watch = g->linkPage;
    if (watch.empty()) watch = g->remoteWanted;
    if (watch.empty() && g->panel == 7) watch = g->filesComputer;   // (Files, while a film plays)
    if (watch.empty() && st.idle && g->panel == 0)
        for (const LinkComputer& c : g->link->computers())
            if (c.online) {
                watch = c.id;
                break;
            }
    g->homeWatch = watch;
    // A paired computer's license unlocks casting here too (docs/ecosystem.md): while it isn't
    // unlocked, the computers that answer are asked for their key; this phone checks its
    // signature and saves it, as if it had been typed in
    if (g->airplay) {
        const LicenseInfo::State ls = g->airplay->license().state;
        g->link->wantLicense(ls == LicenseInfo::State::Trial || ls == LicenseInfo::State::Expired);
        std::string key, from, error;
        if (g->link->takeLicense(key, from)) {
            if (g->airplay->activate(key, error)) {
                std::fprintf(stderr, "[license] unlocked with the license of \"%s\"\n", from.c_str());
                g->note = TF("AirPlay and Google Cast are unlocked with {}'s license.", {from});
                g->noteUntil = now + 6000;
            } else {
                std::fprintf(stderr, "[license] the license of \"%s\" wasn't taken: %s\n", from.c_str(), error.c_str());
            }
        }
    }
    // (for the home screen's card alone: every 5 s; the computer says itself when it starts playing)
    // (read often near a video's end there too: its next-episode card shows here)
    bool nearEnd = false;
    if (!watch.empty() && watch == g->homeWatchWas) {
        const LinkState ls = g->link->state();
        nearEnd = ls.ok && !ls.idle && !ls.paused && ls.dur > 0 && ls.dur - ls.pos < 25.0;
    }
    g->homeWatchWas = watch;
    g->link->watch(watch, g->linkPage.empty() && g->remoteWanted.empty() && !nearEnd &&
                              !(g->panel == 7 && watch == g->filesComputer));
    tickLive(watch, now);
    if (!watch.empty()) {
        const LinkState ls = g->link->state();
        const bool playing = ls.ok && !ls.closed && (!ls.idle || !ls.tv.empty());
        const std::string what = watch + "|" + ls.title;
        // gone back from its page while it played: not opened again for that film
        if (!g->lastLinkPage.empty() && g->linkPage.empty() && playing) g->remoteDismissed = what;
        if (ls.ok && !playing) g->remoteDismissed.clear();
        const bool wanted = !g->remoteWanted.empty() && watch == g->remoteWanted;
        if (wanted && playing && g->linkPage == watch) {   // (its page is open already: its state came)
            std::fprintf(stderr, "[link] its state came %llu ms after it said it plays\n",
                         static_cast<unsigned long long>(now + 6000 - g->remoteWantedUntil));
            g->remoteWanted.clear();
        }
        if (playing && g->linkPage.empty() && st.idle && g->panel == 0 && !g->background && !g->linkPairing &&
            (wanted || what != g->remoteDismissed)) {
            if (wanted)
                std::fprintf(stderr, "[link] its state came %llu ms after it said it plays\n",
                             static_cast<unsigned long long>(now + 6000 - g->remoteWantedUntil));
            g->remoteWanted.clear();
            std::fprintf(stderr, "[link] the computer plays %s%s: its remote opens\n", ls.title.c_str(),
                         ls.tv.empty() ? "" : (" on " + ls.tv).c_str());
            g->linkPage = watch;
            g->autoRemoteFor = watch;
            g->compScroll = 0.0f;
            g->compSub = 0;
            g->compFiles = false;
            g->folderStack.clear();
        }
        // opened by itself and it stopped there (nothing else done on the page): back home
        if (!g->autoRemoteFor.empty() && g->linkPage == g->autoRemoteFor && g->remoteWanted.empty() && ls.ok && !playing &&
            g->compSub == 0 &&
            g->folderStack.empty()) {
            if (g->compIdleSince == 0) {
                g->compIdleSince = now;
            } else if (now - g->compIdleSince > 3000) {
                std::fprintf(stderr, "[link] the computer stopped: back to the home screen\n");
                g->linkPage.clear();
                g->autoRemoteFor.clear();
                g->compIdleSince = 0;
            }
        } else {
            g->compIdleSince = 0;
        }
    }
    if (g->linkPage != g->autoRemoteFor) g->autoRemoteFor.clear();
    // its page open and the computer went off (or Tolga closed there): back home after a moment
    // (a page saying "not on this network" is no use)
    if (!g->linkPage.empty()) {
        bool on = false;
        for (const LinkComputer& k : g->link->computers())
            if (k.id == g->linkPage) on = k.online;
        const LinkState ls = g->link->state();
        if (!on || (ls.ok && ls.closed)) {
            if (g->pageGoneSince == 0) {
                g->pageGoneSince = now;
            } else if (now - g->pageGoneSince > 1500) {
                std::fprintf(stderr, "[link] the computer went off: back to the home screen\n");
                for (const LinkComputer& k : g->link->computers())
                    if (k.id == g->linkPage) g->note = TF("Lost the connection to {}.", {k.name});
                g->noteUntil = now + 5000;
                g->linkPage.clear();
                g->autoRemoteFor.clear();
                g->folderStack.clear();
                g->compSub = 0;
                g->pageGoneSince = 0;
            }
        } else {
            g->pageGoneSince = 0;
        }
    } else {
        g->pageGoneSince = 0;
    }
    if (g->linkPage != g->lastLinkPage)   // (every change of the page, why it changed is logged around it)
        std::fprintf(stderr, "[link] page: [%s] -> [%s] (panel %d, player %s, wanted [%s], auto [%s])\n",
                     g->lastLinkPage.substr(0, 8).c_str(), g->linkPage.substr(0, 8).c_str(), g->panel, st.idle ? "idle" : "playing",
                     g->remoteWanted.substr(0, 8).c_str(), g->autoRemoteFor.substr(0, 8).c_str());
    g->lastLinkPage = g->linkPage;
    // a computer's file playing here (or waiting at its end before that): is the computer still
    // there? Gone (Tolga closed there, asleep, off the network): stopped, said why, home screen
    const bool streaming = !g->linkUrl.empty() && !st.idle && st.path == g->linkUrl;
    const bool endedThere = st.ended && st.duration > 0 && st.timePos >= st.duration - 5;
    g->link->keepAlive(streaming && !endedThere ? g->linkId : std::string());
    if (streaming && !endedThere && g->link->gone(g->linkId)) {
        std::string name = "Mac";
        for (const LinkComputer& k : g->link->computers())
            if (k.id == g->linkId) name = k.name;
        std::fprintf(stderr, "[link] %s is gone while its file played (at %.1f s): stopped\n", name.c_str(), st.timePos);
        g->link->keepAlive("");
        g->linkUrl.clear();   // (its place can't reach it now)
        g->player.stop();
        g->linkPage.clear();
        g->panel = 0;
        g->note = TF("Lost the connection to {}.", {name});
        g->noteUntil = now + 5000;
        return;
    }
    if (g->linkUrl.empty()) return;
    if (!st.idle && st.path == g->linkUrl) {
        g->linkSeen = true;
        if (st.timePos > 0.0) g->linkLastPos = st.ended && st.duration > 0 ? st.duration : st.timePos;
        if (st.duration > 0.0) g->linkDur = st.duration;
        if (now - g->linkReportAt > 15000 && !st.paused) {   // (now and then: the app may be closed any time)
            g->linkReportAt = now;
            linkReport();
        }
    } else if (g->linkSeen || now - g->linkReportAt > 20000) {
        // another file now, or nothing (or it never opened): the last place goes to the computer
        linkReport();
        g->linkUrl.clear();
    }
}

// ---------------------------------------------------------------- this phone's files for the computers
// (ios/PhoneShare.h) The server runs while a computer is paired and the app is on the screen.
// Each computer that is on is told where it is now and then; they list this phone's files and
// play them, and can send a film over ("playurl": theirs; "playkey": ours back, "resume").

std::string urlName(const std::string& url) {   // ".../file/<key>/<name>": the name, decoded
    const size_t slash = url.find_last_of('/');
    std::string v = slash == std::string::npos ? url : url.substr(slash + 1), out;
    for (size_t i = 0; i < v.size(); ++i) {
        if (v[i] == '%' && i + 2 < v.size()) {
            out += char(std::strtol(v.substr(i + 1, 2).c_str(), nullptr, 16));
            i += 2;
        } else {
            out += v[i];
        }
    }
    return out;
}

double lengthOf(const std::string& path);   // (ios/HomeScreen.inc)
std::string posterFile(const std::string& path);   // (ios/HomeScreen.inc)

// A film of this phone's, its picture for a computer's lists (GET poster/<key>, on the server's
// thread): the home screen's one if it has one (200); else 202 and a frame taken on a thread
// (ten minutes in, or earlier in a short one) and kept as the home screen's too, there when the computer asks again.
// 410: a Photos video or a song, or no frame could be taken.
int phonePoster(const std::string& key, const std::string& path, std::string& jpeg) {
    static std::mutex& mutex = *new std::mutex;
    static std::set<std::string>& none = *new std::set<std::string>;     // (failed once: not tried again)
    static std::set<std::string>& making = *new std::set<std::string>;
    if (path.empty() || path[0] != '/') return 410;   // ("photos:", "music:" ...)
    const std::string file = posterFile(path);
    {
        std::ifstream in(file, std::ios::binary);
        std::ostringstream all;
        all << in.rdbuf();
        jpeg = all.str();
        if (!jpeg.empty()) return 200;
    }
    {
        std::lock_guard<std::mutex> lock(mutex);
        if (none.count(path)) return 410;
        if (!making.insert(path).second) return 202;
    }
    const std::string dir = g->configDir + "posters";
    std::thread([path, file, dir, key] {
        std::vector<uint8_t> rgba, out;
        int w = 0, h = 0;
        const auto t0 = std::chrono::steady_clock::now();
        bool ok = false;
        for (const double at : {600.0, 120.0, 0.0})   // (ten minutes in; a short one: earlier)
            if ((ok = grabVideoFrame(path, at, 640, rgba, w, h) && encodeJpeg(rgba.data(), w, h, 82, out))) break;
        std::fprintf(stderr, "[share] picture of %s for a computer: %s (%.0f ms)\n", key.c_str(), ok ? "made" : "none",
                     std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count());
        if (ok) {
            mkdir(dir.c_str(), 0755);
            const std::string tmp = file + ".tmp";
            {
                std::ofstream o(tmp, std::ios::binary | std::ios::trunc);
                o.write(reinterpret_cast<const char*>(out.data()), std::streamsize(out.size()));
            }
            std::rename(tmp.c_str(), file.c_str());
        }
        std::lock_guard<std::mutex> lock(mutex);
        making.erase(path);
        if (!ok) none.insert(path);
    }).detach();
    return 202;
}

void forgetPoster(const std::string& path);   // (HomeScreen.inc)

// This phone becomes the computer's remote: what plays here stops (where it was kept); its page
// opens when its state says it plays (opened before, it showed "nothing playing" for a moment).
void switchToRemote(const std::string& id, const std::string& title) {
    const Uint64 now = SDL_GetTicks();
    const PlayerState& st = g->player.state();
    if (!st.idle) {   // (a computer's stream tells it where it was in tickLink)
        std::fprintf(stderr, "[share] the computer plays now: %s stops here at %.1f s\n", st.title.c_str(), st.timePos);
        if (g->resume && st.duration > 0 && st.path.find("://") == std::string::npos)
            g->resume->update(st.path, st.timePos, st.duration);
        g->player.stop();
    }
    // its page at once (until its state comes it says what it said plays, not "nothing")
    std::fprintf(stderr, "[share] switching to %s's remote (%s); page was [%s], panel %d, player %s\n", id.substr(0, 8).c_str(),
                 title.c_str(), g->linkPage.substr(0, 8).c_str(), g->panel, st.idle ? "idle" : "playing");
    linkPaired(id);
    g->autoRemoteFor = id;
    g->remoteWanted = id;
    g->remoteWantedTitle = title;
    g->remoteWantedUntil = now + 6000;
    g->remoteDismissed.clear();
    if (g->link) g->link->watch(id);
    g->frameReady = true;
}

// One of this phone's files (by the key the computers know it by), played here from `pos`
// (a Photos video or a song: made readable on a thread first). False: no such file.
bool playOwnHere(const std::string& key, double pos, Uint64 now) {
    const std::string path = phoneshare::lookup(key);
    if (path.empty()) {
        std::fprintf(stderr, "[share] %s: not one of ours\n", key.c_str());
        return false;
    }
    std::fprintf(stderr, "[share] %s goes on here at %.1f s\n", path.c_str(), pos);
    std::thread([path, pos] {
        const std::string file = phoneshare::readable(path);
        if (file.empty()) return;
        std::lock_guard<std::mutex> lock(g->pendingMutex);
        g->shareStartPath = file;
        g->shareStartAt = pos;
        g->pending.emplace_back(file, false);
    }).detach();
    g->linkPage.clear();
    g->note = T("Continuing here.");
    g->noteUntil = now + 3000;
    return true;
}

// How a film handed over from a computer played there (`style`, PlayStyle.h): applied once it
// is loaded here. `path`: the address it is loaded from, or (`other`) the one playing before it.
void takeStyle(const std::string& style, const std::string& path, Uint64 now, bool other = false) {
    if (style.empty()) return;
    std::fprintf(stderr, "[style] from the computer: %s\n", style.c_str());
    if (other) g->pendingStyle.set(parsePlayStyle(style), [path](const std::string& p) { return !p.empty() && p != path; }, now);
    else g->pendingStyle.set(parsePlayStyle(style), [path](const std::string& p) { return p == path; }, now);
}

// How the film plays here, for a computer taking it over (a subtitle file of this phone's is
// offered to it; one read from a computer goes as its address)
std::string styleHere(const PlayerState& st) {
    return playStyleOf(st, [](const Track& t) -> std::string {
        if (t.externalFile.find("://") != std::string::npos) return t.externalFile;
        return t.externalFile.empty() ? std::string() : phoneshare::fileUrl(t.externalFile, fileName(t.externalFile));
    });
}

// The key of one of this phone's files that a computer streams from it ("" when the address isn't ours)
std::string ownKeyOf(const std::string& url) {
    const std::string base = phoneshare::address();
    if (base.empty() || url.rfind(base + "file/", 0) != 0) return {};
    std::string key = url.substr(base.size() + 5);
    if (const size_t slash = key.find('/'); slash != std::string::npos) key.erase(slash);
    return key;
}

// The computers that are on told that this phone is leaving (going off the screen, ending):
// they show it as off at once. Sent straight away (not queued): iOS gives the app only a moment.
void tellLeaving() {
    if (!g->link || !phoneshare::running()) return;
    const std::string addr = phoneshare::address();
    if (addr.empty()) return;
    for (const LinkComputer& c : g->link->computers())
        if (c.online) g->link->commandNow(c.id, "phoneoff", addr);
}

void tickShare(Uint64 now) {
    if (!g->link) return;
    const bool want = !g->link->computers().empty() && !g->background;
    if (!want) {
        if (phoneshare::running()) phoneshare::stop();
        return;
    }
    if (!phoneshare::running()) {
        if (now < g->shareRetryAt) return;
        if (!phoneshare::start(g->configDir, [] {})) {
            backLine("this phone's server didn't start: tried again in 30 s");
            g->shareRetryAt = now + 30000;
            return;
        }
        backLine("this phone's server on");
        g->shareAnnounceAt = 0;
        g->shareAnnounced.clear();   // (a new server: each told again)
        g->shareFilesAt = 0;
        g->shareRoots.clear();   // (a new server: its folders set again)
        phoneshare::setPosters(phonePoster);
        phoneshare::askAccess();
    }
    const PlayerState& st = g->player.state();
    // Tolga's files: the recent list (each made readable once: its bookmark), what plays now
    if (g->shareFilesAt == 0 || now - g->shareFilesAt > 3000) {
        g->shareFilesAt = now;
        std::vector<phoneshare::Item> items;
        for (const RecentItem& r : library::recent()) {
            auto it = g->shareReadable.find(r.path);
            if (it == g->shareReadable.end()) it = g->shareReadable.emplace(r.path, library::reopen(r)).first;
            if (it->second.empty()) continue;   // (gone)
            phoneshare::Item i;
            i.path = it->second;
            i.name = r.name;
            i.pos = g->resume ? g->resume->get(r.path) : -1.0;
            i.dur = lengthOf(r.path);
            i.when = r.when;
            items.push_back(i);
            if (items.size() >= 40) break;
        }
        phoneshare::Item nowItem;
        if (!st.idle && st.path.find("://") == std::string::npos) {
            nowItem.path = st.path;
            nowItem.name = fileName(st.path);
            nowItem.title = st.title;
            nowItem.pos = st.timePos;
            nowItem.dur = st.duration;
        }
        nlohmann::json state{{"idle", st.idle}, {"title", st.idle ? "" : st.title}, {"pos", st.timePos},
                             {"dur", st.duration}, {"paused", st.paused}};
        phoneshare::setFiles(items, nowItem, state.dump());
        // its folders for the computers' Files: Tolga's own (Files > On My iPhone > Tolga, where
        // the downloads are too) and the ones opened in it (set again only when they change)
        std::vector<std::pair<std::string, std::string>> roots;
        const std::string docs = documentsFolder();
        // (each with where it is: "On My iPhone › Tolga", "iCloud Drive")
        const std::string mine = g->isPad ? T("On My iPad") : T("On My iPhone");
        // (name, path; the name, a line break, where it is: the computer shows both)
        if (!docs.empty()) roots.emplace_back("Tolga Player\n" + mine + " › Tolga", docs);
        for (const std::string& f : library::folders()) {
            std::string place;
            const size_t icloud = f.find("/Mobile Documents/");
            const size_t usb = f.find("/LiveFiles/com.apple.filesystems.userfsd/");
            if (icloud != std::string::npos) {
                place = "iCloud Drive";
            } else if (usb != std::string::npos) {   // (a USB disk: its name)
                const size_t a = usb + std::strlen("/LiveFiles/com.apple.filesystems.userfsd/"), b = f.find('/', a);
                place = f.substr(a, b == std::string::npos ? std::string::npos : b - a);
            } else if (f.rfind(docs, 0) == 0) {
                place = mine;
            }
            roots.emplace_back(place.empty() ? fileName(f) : fileName(f) + "\n" + place, f);
        }
        if (roots != g->shareRoots) {
            std::fprintf(stderr, "[share] folders offered: %zu\n", roots.size());
            g->shareRoots = roots;
            phoneshare::setFolders(roots);
        }
    }
    // where it is, for each computer that is on: every 15 s, and at once when one comes on.
    // (Once a round, for all of them, missed a computer this phone hadn't reached yet: it was
    // told only in the next round, up to 15 s later, and showed this phone as off until then.)
    if (const std::string addr = phoneshare::address(); !addr.empty()) {
        if (g->shareAnnounceAt == 0 || now - g->shareAnnounceAt > 15000) {
            g->shareAnnounceAt = now;
            g->shareAnnounced.clear();   // (all told again)
        }
        for (const LinkComputer& c : g->link->computers()) {
            if (!c.online) {
                if (g->shareAnnounced.erase(c.id)) backLine("\"" + c.name + "\" taken as off here (" + c.problem + ")");
                continue;
            }
            if (!g->shareAnnounced.insert(c.id).second) continue;
            g->link->command(c.id, "phone", addr);
            backLine("\"" + c.name + "\" told that this phone is here");
        }
        if (!g->shareAnnounced.empty()) g->backNs = 0;   // (timed until here)
    }
    // what the computers ask
    for (const RemoteCommand& c : phoneshare::takeCommands()) {
        const double pos = c.pos.empty() ? -1.0 : std::atof(c.pos.c_str());
        const double dur = c.dur.empty() ? -1.0 : std::atof(c.dur.c_str());
        std::fprintf(stderr, "[share] %s %s at %.1f s\n", c.name.c_str(), c.value.c_str(), pos);
        if (c.name == "playurl") {   // a computer's film, on here from where it was there
            std::string id, key;
            if (!g->link->parseFileUrl(c.value, id, key)) continue;
            LinkFile f;
            f.key = key;
            f.name = urlName(c.value);
            f.pos = pos;
            f.dur = dur;
            g->linkPage.clear();
            linkPlayHere(id, f, now);
            g->note = T("Continuing here.");
            g->noteUntil = now + 3000;
            takeStyle(c.style, g->linkUrl, now);
        } else if (c.name == "remote") {   // the computer started playing something: this phone is its remote now
            // ("<computer's ID>|<what plays>")
            const size_t bar = c.value.find('|');
            const std::string cid = c.value.substr(0, bar), title = bar == std::string::npos ? "" : c.value.substr(bar + 1);
            std::string name;
            for (const LinkComputer& k : g->link->computers())
                if (k.id == cid) name = k.name;
            if (name.empty()) {
                std::fprintf(stderr, "[share] remote: computer %s not paired here\n", cid.c_str());
                continue;
            }
            const PlayerState& st = g->player.state();
            if (!st.idle) {   // (something plays here: asked first)
                askSwitchToRemote(cid, name, title);
                continue;
            }
            switchToRemote(cid, title);
        } else if (c.name == "forget") {   // a computer showing ours with its own: one taken off (one list)
            const std::string path = phoneshare::lookup(c.value);
            bool gone = false;
            for (const RecentItem& r : library::recent()) {
                const auto it = g->shareReadable.find(r.path);
                if (path.empty() || it == g->shareReadable.end() || it->second != path) continue;
                forgetPoster(r.path);
                library::forget(r.path);
                gone = true;
            }
            std::fprintf(stderr, "[share] recent %s taken off by a computer%s\n", c.value.c_str(), gone ? "" : " (not ours now)");
            g->recentRead = false;
            g->shareFilesAt = 0;
        } else if (c.name == "unpair") {   // a computer took this phone off its list: taken off here too
            std::string name;
            for (const LinkComputer& k : g->link->computers())
                if (k.id == c.value) name = k.name;
            std::fprintf(stderr, "[share] %s took this phone off its list: taken off here too\n",
                         name.empty() ? c.value.substr(0, 8).c_str() : name.c_str());
            if (name.empty()) continue;
            g->link->forget(c.value);
            if (g->linkPage == c.value) {
                g->linkPage.clear();
                g->compScroll = 0.0f;
            }
            if (g->filesComputer == c.value) g->filesComputer.clear();
            g->note = TF("{} removed this phone.", {name});
            g->noteUntil = now + 4000;
        } else if (c.name == "clearrecent") {
            std::fprintf(stderr, "[share] a computer cleared the recent list\n");
            library::clear();
            g->recentRead = false;
            g->shareFilesAt = 0;
        } else if (c.name == "playkey" || c.name == "resume") {   // one of ours
            const std::string path = phoneshare::lookup(c.value);
            if (path.empty()) continue;
            if (c.name == "resume") {
                if (path.find(':') == std::string::npos && g->resume && pos >= 0 && dur > 0) g->resume->update(path, pos, dur);
                continue;
            }
            const std::string before = g->player.state().path;
            if (playOwnHere(c.value, pos, now)) takeStyle(c.style, before, now, true);
        }
    }
}

// The film playing here, on a computer from where it is (it stops here; the computer's page
// opens as its remote). A computer's own film goes back to it; one of this phone's streams from here.
void sendToComputer(const LinkComputer& c, Uint64 now) {
    MpvPlayer& p = g->player;
    const PlayerState& st = p.state();
    const double dur = st.duration > 0 ? st.duration : g->linkDur;
    if (!g->linkUrl.empty() && st.path == g->linkUrl && c.id == g->linkId) {
        std::fprintf(stderr, "[link] continuing on %s at %.1f s\n", c.name.c_str(), st.timePos);
        g->link->command(c.id, "open", g->linkKey, st.timePos, dur, styleHere(st));
        g->linkLastPos = -1.0;   // (the computer has it from here: nothing more to tell it)
        g->linkUrl.clear();
    } else {
        const std::string url = phoneshare::fileUrl(st.path, fileName(st.path));
        if (url.empty()) {
            g->note = T("Not on this network now.");
            g->noteUntil = now + 3000;
            return;
        }
        std::fprintf(stderr, "[share] %s goes on on %s at %.1f s: %s\n", fileName(st.path).c_str(), c.name.c_str(),
                     st.timePos, url.c_str());
        if (g->resume && st.duration > 0) g->resume->update(st.path, st.timePos, st.duration);
        g->link->command(c.id, "playurl", url, st.timePos, dur, styleHere(st));
    }
    p.stop();
    g->panel = 0;
    g->note = TF("Continuing on {}.", {c.name});
    g->noteUntil = now + 3000;
    linkPaired(c.id);   // (its page: the remote)
}

std::string secs(double d);   // a delay: "+0.3 s" (below; the computer page uses it too)
#include "HomeScreen.inc"   // the home screen and a computer's page

// Subtitles from OpenSubtitles for the file playing (by its hash and its name), in the
// languages of the settings ("tr,en"); the results show in panel 5, `from` is where to go back
void searchOnline(int from) {
    const PlayerState& st = g->player.state();
    if (!g->online || st.path.empty()) return;
    const bool local = st.path.find("://") == std::string::npos;
    const std::string query = OpenSubtitles::queryFromFileName(st.path);
    const std::string langs = g->online->settings().languages;
    std::fprintf(stderr, "[subs] searching \"%s\" in %s\n", query.c_str(), langs.c_str());
    g->online->search(local ? st.path : std::string(), query, langs);
    g->onlineBack = from;
    openPanel(5, SDL_GetTicks());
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
        // (the playlist, the settings and the lists of subtitles hold more: they go higher; the
        // picture moves up above them)
        const bool tall = g->panel == 1 || g->panel == 2 || g->panel == 4 || g->panel == 5 || g->panel == 6 || g->panel == 7;
        a = ImVec2(safe.x + 8.0f, tall ? std::max(safe.y + 70.0f, size.y * 0.32f)
                                       : std::clamp(pictureBottom + 8.0f, size.y * 0.40f, size.y * 0.58f));
        b = ImVec2(safe.x + safe.w - 8.0f, safe.y + safe.h - 8.0f);
    }
}

// the choices of the picture and the equalizer, as on the desktop
const char* const kAspects[] = {"Default", "4:3", "16:9", "16:10", "21:9", "5:4"};
const char* const kCrops[] = {"None", "4:3", "16:9", "16:10", "21:9", "5:4"};
struct EqPreset { const char* name; float gains[10]; };
const EqPreset kEqPresets[] = {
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
// the languages offered for the subtitle search (OpenSubtitles' codes)
const char* const kSearchLangs[] = {"tr", "en", "de", "fr", "es", "it", "pt", "nl", "ru", "ar",
                                    "pl", "el", "sv", "da", "no", "fi", "ja", "ko", "zh", "he"};
// each in its own language (so it needs no translating, and reads right to who speaks it);
// Arabic and Hebrew in English: the app's fonts have no letters for them
const char* const kSearchLangNames[] = {"Türkçe", "English", "Deutsch", "Français", "Español", "Italiano",
                                        "Português", "Nederlands", "Русский", "Arabic", "Polski", "Ελληνικά",
                                        "Svenska", "Dansk", "Norsk", "Suomi", "日本語", "한국어", "中文", "Hebrew"};

// the subtitles' look, for the whole app (as the desktop's Style: size, color, outline/box, height)
// The size follows the screen's short side (mpv sizes them by the window's height): sideways that is
// the height, the usual size of a film's subtitles on this screen; held upright the height is the
// long side, so the scale comes down to the short one (a little smaller still: the picture is small
// then). Sized by the picture instead, a wide film (2.39:1) had them at half size, upright smaller still.
// Called again when the phone turns.
void applySubStyle() {
    static const double kScale[] = {0.8, 1.0, 1.25, 1.5};
    const auto& s = g->subStyle;
    int w = 0, h = 0;
    if (g->window) SDL_GetWindowSize(g->window, &w, &h);
    const double upright = (w > 0 && h > w) ? double(w) / double(h) * 0.85 : 1.0;
    const double scale = kScale[std::clamp(s.size, 0, 3)] * upright;
    g->player.setSubStyle(scale, s.color == 1 ? "#FFE45C" : "#FFFFFF", s.box != 0, s.pos == 1 ? 110 : 36);
    std::fprintf(stderr, "[subs] size %.2f (window %dx%d%s)\n", scale, w, h, upright < 1.0 ? ", upright" : "");
}

void savePrefs() {
    const auto& s = g->subStyle;
    nlohmann::json j = {{"subSize", s.size}, {"subColor", s.color}, {"subBox", s.box}, {"subPos", s.pos},
                        {"nightMode", g->nightMode}, {"musicSphere", g->musicSphere}};
    std::ofstream out(g->prefsFile, std::ios::trunc);
    out << j.dump(1);
}

void loadPrefs() {
    std::ifstream in(g->prefsFile);
    const nlohmann::json j = nlohmann::json::parse(in, nullptr, false);
    if (!j.is_object()) return;
    auto& s = g->subStyle;
    s.size = j.value("subSize", 1);
    s.color = j.value("subColor", 0);
    s.box = j.value("subBox", 0);
    s.pos = j.value("subPos", 0);
    g->nightMode = j.value("nightMode", false);
    g->musicSphere = j.value("musicSphere", true);
}


std::string secs(double d) {   // a delay: "+0.3 s", "-1.2 s", "0 s"
    char buf[32];
    if (std::fabs(d) < 0.05) return "0 s";
    std::snprintf(buf, sizeof buf, "%+.1f s", d);
    return buf;
}

// A picture subtitle being read into text: "Converting... 40%" for its row ("" when it isn't)
std::string ocrDetail(int64_t trackId) {
    if (!g->ocr) return {};
    const SubtitleOcr::Status o = g->ocr->status();
    if (o.state != SubtitleOcr::State::Running || o.trackId != trackId) return {};
    return TF("Converting to text... {}%", {std::to_string(int(o.progress * 100.0f + 0.5f))});
}

// Starts reading a picture subtitle into text (from where the film is: that part comes first);
// one read before is added at once
void convertSubtitle(const Track& t) {
    const PlayerState& st = g->player.state();
    if (!g->ocr || st.path.empty()) return;
    const std::string srt = SubtitleOcr::cachePath(g->configDir, st.path, t.ffIndex);
    std::error_code ec;
    if (std::filesystem::exists(srt, ec)) {
        std::fprintf(stderr, "[ocr] subtitle %lld was read before: %s\n", (long long)t.id, srt.c_str());
        g->player.addSubtitle(srt, TF("{} (converted from pictures)", {t.label()}), t.lang);
        if (g->cast.active()) g->castNewSub = srt;
        return;
    }
    const double at = g->cast.active() ? g->cast.position : st.timePos;
    std::fprintf(stderr, "[ocr] reading subtitle %lld (stream %lld, %s) as text from %.0f s\n", (long long)t.id,
                 (long long)t.ffIndex, t.lang.c_str(), at);
    g->ocrPartialSeen = 0;
    g->ocrPartialShown.clear();
    g->ocr->start(st.path, t.id, t.ffIndex, t.lang, srt, at);
}

// The seek bar's picture at `seconds`, above `bottom` centered on `cx` (kept on the screen)
void drawThumb(ImDrawList* dl, const SDL_Rect& safe, float cx, float bottom, double seconds) {
    unsigned tex = 0;
    int w = 0, h = 0;
    if (!g->thumbs.get(seconds, tex, w, h)) return;
    const float dw = 176.0f, dh = dw * float(h) / float(w);
    const float x0 = std::clamp(cx - dw * 0.5f, safe.x + 8.0f, safe.x + safe.w - 8.0f - dw);
    const ImVec2 a(x0, bottom - dh - 26.0f), b(x0 + dw, bottom - 26.0f);
    dl->AddRectFilled(ImVec2(a.x - 3, a.y - 3), ImVec2(b.x + 3, b.y + 24), IM_COL32(20, 20, 24, 230), 12.0f);
    dl->AddImageRounded(ImTextureRef((ImTextureID)(intptr_t)tex), a, b, ImVec2(0, 0), ImVec2(1, 1), IM_COL32_WHITE, 9.0f);
    centeredText(dl, ImVec2((a.x + b.x) * 0.5f, b.y + 11.0f), kWhite, fmtTime(seconds).c_str(), 14.0f);
}

// The panels: the playlist (and the chapters), the settings (subtitles, sound, picture), the
// TVs, the TV's audio/subtitles and the subtitles found online. A list a finger scrolls; a
// short tap on a row picks it; a finger that goes down on a slider moves the slider instead.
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

    if (g->cast.active()) dl->AddRectFilled(a, b, IM_COL32(26, 27, 31, 255), 18.0f);   // over the cast screen's buttons: solid
    dl->AddRectFilled(a, b, kPanelFill, 18.0f);
    dl->AddRect(a, b, kGlassRim, 18.0f, 0, 1.0f);

    // header: the name, and + on the playlist (adds files to it)
    const bool playlist = g->panel == 1;
    const std::string castHeading = std::string(T("Audio")) + " / " + T("Subtitles");
    const char* heading = playlist ? T("Playlist") : g->panel == 2 ? T("Settings")
                        : g->panel == 4 ? castHeading.c_str() : g->panel == 5 ? "OpenSubtitles"
                        : g->panel == 6 ? T("Network") : g->panel == 7 ? T("Files") : T("Play On");
    dl->AddText(ImGui::GetFont(), 20.0f, ImVec2(a.x + 18, a.y + 16), kWhite, heading);
    if (playlist) {
        const ImVec2 pc(b.x - 34, a.y + 28);
        dl->AddCircleFilled(pc, 17, kGlassFill, 32);
        centeredText(dl, pc, kWhite, "+", 22.0f);
        if (tapped(ImVec2(pc.x - 20, pc.y - 20), ImVec2(pc.x + 20, pc.y + 20))) openPicker(true);
    }
    float top = a.y + 56.0f;
    // the list of the playlist has a footer under it (repeat, shuffle, sort, the total, clear)
    const bool plList = playlist && (g->panelTab == 0 || st.chapters.empty());
    const float bottom = b.y - (plList ? 58.0f : 10.0f);
    dl->AddLine(ImVec2(a.x + 14, top - 4), ImVec2(b.x - 14, top - 4), IM_COL32(255, 255, 255, 30), 1.0f);

    // tabs: the playlist and the chapters; subtitles, sound and picture
    std::vector<std::string> tabs;
    if (playlist && !st.chapters.empty()) tabs = {T("Playlist"), T("Chapters")};
    if (g->panel == 2) tabs = {T("Subtitles"), T("Audio"), T("Video")};
    if (tabs.empty()) g->panelTab = 0;
    if (g->panel != 2) g->settingsPage = 0;
    if (g->settingsPage != 0) {   // a list opened from a setting: back to the tab instead of the tabs
        const ImVec2 ta(a.x + 14, top + 4), tb(b.x - 14, top + 38);
        dl->AddRectFilled(ta, tb, IM_COL32(255, 255, 255, 22), 17.0f);
        const char* title = g->settingsPage == 1 ? T("Search languages") : T("Equalizer");
        dl->AddText(ImGui::GetFont(), 15.0f, ImVec2(ta.x + 14, ta.y + 8), kAccent, "<");
        centeredText(dl, ImVec2((ta.x + tb.x) * 0.5f, (ta.y + tb.y) * 0.5f), kWhite, title, 14.0f);
        if (tapped(ta, tb)) {
            g->settingsPage = 0;
            g->panelScroll = 0.0f;
        }
        top += 44.0f;
        tabs.clear();
    }
    if (!tabs.empty()) {
        g->panelTab = std::clamp(g->panelTab, 0, int(tabs.size()) - 1);
        const ImVec2 ta(a.x + 14, top + 4), tb(b.x - 14, top + 38);
        dl->AddRectFilled(ta, tb, IM_COL32(255, 255, 255, 22), 17.0f);
        const float w = (tb.x - ta.x) / float(tabs.size());
        for (int i = 0; i < int(tabs.size()); ++i) {
            const ImVec2 ca(ta.x + w * i + 2, ta.y + 2), cb(ta.x + w * (i + 1) - 2, tb.y - 2);
            const bool on = i == g->panelTab;
            if (on) dl->AddRectFilled(ca, cb, IM_COL32(255, 255, 255, 60), 15.0f);
            centeredText(dl, ImVec2((ca.x + cb.x) * 0.5f, (ca.y + cb.y) * 0.5f), on ? kWhite : kMuted, tabs[size_t(i)].c_str(), 14.0f);
            if (tapped(ca, cb) && !on) {
                g->panelTab = i;
                g->settingsPage = 0;
                g->panelScroll = 0.0f;
            }
        }
        top += 44.0f;
    }

    // scrolling: a finger that went down on the list moves it (unless a slider took it)
    const bool pressInList = inRect(io.MouseClickedPos[0], ImVec2(a.x, top), ImVec2(b.x, bottom));
    if (io.MouseClicked[0] && pressInList) {
        g->panelDrag = true;
        g->panelDragY = io.MousePos.y;
        g->panelGrab = g->panelMaybe = 0;
    }
    // A finger down on a slider: the first ~8 points of its move decide. Along the slider (sideways
    // for the picture's, a knob of the equalizer's) moves it; anything else scrolls the list, so a
    // page full of sliders still scrolls.
    if (g->panelMaybe && io.MouseDown[0] && io.MousePos.y > -FLT_MAX * 0.5f) {
        const float dx = io.MousePos.x - io.MouseClickedPos[0].x, dy = io.MousePos.y - io.MouseClickedPos[0].y;
        if (std::max(std::fabs(dx), std::fabs(dy)) > 8.0f) {
            if (g->panelMaybe >= 200 && std::fabs(dx) > std::fabs(dy)) {
                g->panelGrab = g->panelMaybe;
                g->panelDrag = false;
            }
            g->panelMaybe = 0;
        }
    }
    if (g->panelDrag && !g->panelMaybe) {
        if (io.MouseDown[0] && io.MousePos.y > -FLT_MAX * 0.5f) {
            g->panelScroll -= io.MousePos.y - g->panelDragY;
            g->panelDragY = io.MousePos.y;
        } else if (!io.MouseDown[0]) {
            g->panelDrag = false;
        }
    }
    if (!io.MouseDown[0] && !io.MouseReleased[0]) g->panelGrab = g->panelMaybe = 0;
    const bool tap = io.MouseReleased[0] && io.MouseDragMaxDistanceSqr[0] < 14.0f * 14.0f && pressInList && !g->panelGrab;
    // a slider tapped without moving: its value goes where the finger was
    const int tappedSlider = tap ? g->panelMaybe : 0;

    // the rows: laid out, drawn and hit in one go
    float y = top - g->panelScroll;
    const float L = a.x + 18, R = b.x - 18;   // the content's sides
    dl->PushClipRect(ImVec2(a.x, top), ImVec2(b.x, bottom), true);
    auto header = [&](const char* text) {
        dl->AddText(ImGui::GetFont(), 14.0f, ImVec2(L, y + 14), kMuted, text);
        y += 38.0f;
    };
    // `detail`: a short muted word at the right end (the TV's protocol)
    auto row = [&](const std::string& text, bool chosen, const char* detail = nullptr) {
        const ImVec2 ra(a.x + 8, y), rb(b.x - 8, y + 46.0f);
        const bool hit = tap && inRect(io.MouseClickedPos[0], ra, rb);
        if (hit) dl->AddRectFilled(ra, rb, IM_COL32(255, 255, 255, 30), 10.0f);
        float textEnd = rb.x - 34;
        if (detail) {
            const float w = ImGui::GetFont()->CalcTextSizeA(13.0f, FLT_MAX, 0.0f, detail).x;
            dl->AddText(ImGui::GetFont(), 13.0f, ImVec2(rb.x - 34 - w, y + 15), kMuted, detail);
            textEnd = rb.x - 34 - w - 10;
        }
        dl->PushClipRect(ra, ImVec2(textEnd, rb.y), true);
        dl->AddText(ImGui::GetFont(), 16.0f, ImVec2(ra.x + 10, y + 13), chosen ? kAccent : kWhite, text.c_str());
        dl->PopClipRect();
        if (chosen) checkMark(dl, ImVec2(rb.x - 18, y + 23), kAccent);
        y += 46.0f;
        return hit;
    };
    // a few lines of text (a hint, why something can't be done), wrapped to the panel
    auto para = [&](const char* text, ImU32 col) {
        const float w = R - L;
        const ImVec2 sz = ImGui::GetFont()->CalcTextSizeA(14.0f, FLT_MAX, w, text);
        dl->AddText(ImGui::GetFont(), 14.0f, ImVec2(L, y + 8), col, text, nullptr, w);
        y += sz.y + 18.0f;
    };
    // capsules in rows (as many as fit a line); `chosen(i)` lights one up; the tapped one or -1
    auto chips = [&](const std::vector<std::string>& labels, const std::function<bool(int)>& chosen) {
        int hit = -1;
        float x = L;
        for (int i = 0; i < int(labels.size()); ++i) {
            const float w = ImGui::GetFont()->CalcTextSizeA(14.0f, FLT_MAX, 0.0f, labels[size_t(i)].c_str()).x + 26.0f;
            if (x + w > R && x > L) { x = L; y += 42.0f; }
            const ImVec2 ca(x, y + 4), cb(x + w, y + 36);
            dl->AddRectFilled(ca, cb, chosen(i) ? kAccent : kGlassFill, 16.0f);
            centeredText(dl, ImVec2((ca.x + cb.x) * 0.5f, (ca.y + cb.y) * 0.5f), kWhite, labels[size_t(i)].c_str(), 14.0f);
            if (tap && inRect(io.MouseClickedPos[0], ca, cb)) hit = i;
            x += w + 6.0f;
        }
        y += 46.0f;
        return hit;
    };
    // A ruler, as in Photos' adjustments: a strip of marks slides under a fixed line, a drag moves
    // it a step at a time (a light click each), a flick lets it glide, a tap on a mark goes
    // there, a tap on the value goes back to zero. `major` steps make a long mark with its number.
    // Returns true when `v` changed.
    auto ruler = [&](int id, const char* label, double& v, double lo, double hi, double step, int major,
                     const std::string& shown, const char* unit) {
        constexpr float kGap = 9.0f;   // points between two marks
        dl->AddText(ImGui::GetFont(), 16.0f, ImVec2(L, y + 8), kWhite, label);
        const float vw = ImGui::GetFont()->CalcTextSizeA(15.0f, FLT_MAX, 0.0f, shown.c_str()).x;
        const ImVec2 va(R - vw - 10, y + 2), vb(R + 4, y + 30);
        const bool atZero = std::fabs(v) < step * 0.5;
        if (!atZero) dl->AddRectFilled(va, vb, IM_COL32(255, 255, 255, 22), 9.0f);
        dl->AddText(ImGui::GetFont(), 15.0f, ImVec2(R - vw - 3, y + 8), atZero ? kMuted : kWhite, shown.c_str());
        bool changed = false;
        const double steps = std::round(v / step);
        if (tap && !atZero && inRect(io.MouseClickedPos[0], ImVec2(va.x - 8, va.y - 6), ImVec2(vb.x + 8, vb.y + 6))) {
            v = 0.0;   // back to zero
            if (g->rulerId == id) g->rulerId = 0;
            changed = true;
        }
        const float sy = y + 36.0f, sh = 46.0f, cx = (L + R) * 0.5f, half = (R - L) * 0.5f;
        if (io.MouseClicked[0] && inRect(io.MouseClickedPos[0], ImVec2(L - 6, sy), ImVec2(R + 6, sy + sh)) &&
            inRect(io.MouseClickedPos[0], ImVec2(a.x, top), ImVec2(b.x, bottom))) {
            g->panelMaybe = id;   // (it, or the list: decided by the move)
            if (g->rulerId == id) g->rulerVel = 0.0;   // a finger stops a glide
        }
        const double loS = std::ceil(lo / step - 1e-9), hiS = std::floor(hi / step + 1e-9);
        if (g->panelGrab == id && io.MouseDown[0] && io.MousePos.x > -FLT_MAX * 0.5f) {
            if (g->rulerId != id) {   // just taken: from where it is
                g->rulerId = id;
                g->rulerPos = steps;
                g->rulerLastX = io.MousePos.x;
                g->rulerVel = 0.0;
            }
            const float dx = io.MousePos.x - g->rulerLastX;
            g->rulerLastX = io.MousePos.x;
            const double moved = -double(dx) / kGap;
            g->rulerPos = std::clamp(g->rulerPos + moved, loS, hiS);
            if (io.DeltaTime > 0.0f) g->rulerVel = g->rulerVel * 0.6 + (moved / io.DeltaTime) * 0.4;
        } else if (g->rulerId == id && !io.MouseDown[0]) {   // let go: it glides and slows down
            if (std::fabs(g->rulerVel) > 3.0) {
                g->rulerPos = std::clamp(g->rulerPos + g->rulerVel * io.DeltaTime, loS, hiS);
                g->rulerVel *= std::pow(0.04, double(io.DeltaTime));   // (about 1 s to stop)
                if (g->rulerPos <= loS || g->rulerPos >= hiS) g->rulerVel = 0.0;
                g->drawFrames = std::max(g->drawFrames, 2);
            } else {
                g->rulerId = 0;
            }
        }
        if (tappedSlider == id) {   // a tap on a mark: there
            const double to = std::clamp(steps + std::round((io.MouseClickedPos[0].x - cx) / kGap), loS, hiS);
            g->rulerId = 0;
            if (to != steps) { v = to * step; changed = true; }
        }
        if (g->rulerId == id) {
            const double snapped = std::round(g->rulerPos);
            if (snapped != steps) {
                v = snapped * step;
                changed = true;
                hapticTick();
            }
        }
        // the marks, sliding smoothly (between steps while a finger has it)
        const double at = g->rulerId == id ? g->rulerPos : std::round(v / step);
        const int first = int(std::floor(at - half / kGap)) - 1, last = int(std::ceil(at + half / kGap)) + 1;
        for (int k = std::max(first, int(loS)); k <= std::min(last, int(hiS)); ++k) {
            const float x = cx + float(k - at) * kGap;
            if (x < L - 2 || x > R + 2) continue;
            const float d = std::fabs(x - cx) / half;
            const int alpha = int(255 * std::clamp(1.0f - d * d, 0.0f, 1.0f));
            const bool big = k % major == 0;
            const float th = big ? 18.0f : 9.0f;
            dl->AddLine(ImVec2(x, sy + 6), ImVec2(x, sy + 6 + th), IM_COL32(255, 255, 255, big ? alpha : alpha / 2), big ? 1.6f : 1.0f);
            if (big) {
                char num[24];
                const double val = k * step;
                std::snprintf(num, sizeof num, "%g%s", std::fabs(val) < 1e-9 ? 0.0 : val, unit);
                centeredText(dl, ImVec2(x, sy + 36), IM_COL32(255, 255, 255, alpha * 3 / 5), num, 11.0f);
            }
        }
        // the fixed line: where the value is read
        dl->AddLine(ImVec2(cx, sy + 1), ImVec2(cx, sy + 30), kAccent, 2.5f);
        dl->AddTriangleFilled(ImVec2(cx - 5, sy), ImVec2(cx + 5, sy), ImVec2(cx, sy + 6), kAccent);
        y += 36.0f + sh + 8.0f;
        return changed;
    };
    auto toggle = [&](const char* label, bool on) {
        const bool hit = tap && inRect(io.MouseClickedPos[0], ImVec2(a.x + 8, y), ImVec2(b.x - 8, y + 46));
        dl->AddText(ImGui::GetFont(), 16.0f, ImVec2(L, y + 13), kWhite, label);
        const ImVec2 sa(R - 50, y + 9), sb(R, y + 37);
        dl->AddRectFilled(sa, sb, on ? IM_COL32(48, 209, 88, 255) : IM_COL32(255, 255, 255, 50), 14.0f);
        dl->AddCircleFilled(ImVec2(on ? sb.x - 14 : sa.x + 14, y + 23), 12.0f, kWhite, 24);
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
        // this phone first, as the Mac lists "This Computer": the TV stops, the film goes on
        // here from where the TV was (paused)
        if (row(g->isPad ? T("This iPad") : T("This iPhone"), !g->cast.active()) && g->cast.active()) {
            const double pos = g->airplay->stopCast();
            std::fprintf(stderr, "[cast] stopped at %.1f s\n", pos);
            if (pos > 0.0) {
                p.seekAbsolute(pos, true);
                p.noteTimePos(pos);
            }
            g->cast = CastStatus{};
            g->panel = 0;
            showControls(now);
        }
        // the user's computers that are on: the film goes on there, from here (a computer's own
        // film goes back to it; one of this phone's is streamed from here)
        if (g->link && !g->cast.active() && !st.idle)
            for (const LinkComputer& c : g->link->computers())
                if (c.online && row(c.name, false, T("Computer"))) {
                    sendToComputer(c, now);
                    break;
                }
        for (const AirPlayTarget& d : devices) {
            if (!d.video) continue;   // speakers: not for films
            const bool on = g->cast.active() && g->cast.deviceId == d.deviceId;
            // (a TV can offer both: an LG with AirPlay 2 and Google Cast shows twice)
            const char* protocol = isGoogleCast(d.deviceId) ? "Google Cast" : "AirPlay";
            if (row(d.name, on, protocol) && !on) startCastTo(d, now);
        }
        if (g->airplay) {
            const LicenseInfo lic = g->airplay->license();
            if (lic.state == LicenseInfo::State::Trial) {
                header(lic.trialDaysLeft == 1 ? T("AirPlay trial: 1 day left")
                                              : TF("AirPlay trial: {} days left", {std::to_string(lic.trialDaysLeft)}).c_str());
            } else if (lic.state == LicenseInfo::State::Expired) {
                header(T("AirPlay trial ended"));
            }
            // (in the trial and after it) bought once in the App Store, on all of the user's devices
            if (lic.state == LicenseInfo::State::Trial || lic.state == LicenseInfo::State::Expired) {
                const std::string price = storePrice();
                if (row(T("Unlock AirPlay and Google Cast"), false, price.empty() ? nullptr : price.c_str())) {
                    std::fprintf(stderr, "[store] buy tapped (price %s)\n", price.c_str());
                    storeBuy();
                }
                if (row(T("Restore Purchase"), false)) {
                    std::fprintf(stderr, "[store] restore tapped\n");
                    storeRestore();
                }
            }
        }
    } else if (g->panel == 7) {   // Files, while a film plays: another one from here, a computer or the network
        if (!g->filesComputer.empty() && g->link) {
            LinkComputer c;
            for (const LinkComputer& k : g->link->computers())
                if (k.id == g->filesComputer) c = k;
            const LinkState ls = g->link->state();
            const LinkLibrary lib = g->link->library();
            folderReset(c.id);
            const bool inFolder = !g->folderStack.empty();
            if (row(std::string("< ") + (inFolder ? (g->folderStack.size() > 1 ? g->folderStack[g->folderStack.size() - 2].second : c.name)
                                                  : std::string(T("Files"))), false) || c.id.empty()) {
                if (inFolder) folderBack(c.id);
                else g->filesComputer.clear();
                g->panelScroll = 0.0f;
            }
            header(inFolder ? g->folderStack.back().second.c_str() : c.name.c_str());
            if (inFolder) {
                const int where = chips({g->isPad ? T("This iPad") : T("This iPhone"), T("The Computer")},
                                        [&](int i) { return (i == 1) == g->linkOnComputer; });
                if (where >= 0) g->linkOnComputer = where == 1;
                const LinkFolder f = g->link->folder();
                const bool here = f.id == c.id && f.key == g->folderStack.back().first && f.done;
                if (!here) header(T("Loading..."));
                else if (!f.ok) para(T("This folder can't be read."), kMuted);
                else if (f.entries.empty()) para(T("No videos or music here."), kMuted);
                int openIndex = -1;
                for (size_t i = 0; here && f.ok && i < f.entries.size(); ++i)
                    if (row(f.entries[i].dir ? f.entries[i].name : niceTitle(f.entries[i].name), false, f.entries[i].dir ? ">" : nullptr))
                        openIndex = int(i);
                if (openIndex >= 0) {
                    const LinkFolder::Entry e = f.entries[size_t(openIndex)];
                    if (e.dir) {
                        folderOpen(c.id, e.key, e.name);
                        g->panelScroll = 0.0f;
                    } else {
                        folderPlay(c.id, f, size_t(openIndex), now);
                        g->panel = 0;
                    }
                }
            } else {
                // its shared folders
                const std::vector<LinkFolder::Entry> roots = sharedFolders(c.id, now);
                // (with where they are: the computer's, not this phone's)
                if (!roots.empty()) header((std::string(T("Folders")) + "  ·  " + TF("On {}", {c.name})).c_str());
                for (const LinkFolder::Entry& r : roots)
                    if (row(T(r.name.c_str()), false, ">")) {
                        folderOpen(c.id, r.key, T(r.name.c_str()));
                        g->panelScroll = 0.0f;
                    }
            }
            if (!ls.ok && !inFolder) para(c.problem.empty() ? T("Connecting...") : T(c.problem.c_str()), kMuted);
            if (ls.ok && lib.ok && !inFolder) {
                const std::string id = c.id;
                const int where = chips({g->isPad ? T("This iPad") : T("This iPhone"), T("The Computer")},
                                        [&](int i) { return (i == 1) == g->linkOnComputer; });
                if (where >= 0) g->linkOnComputer = where == 1;
                auto open = [&](const LinkFile& f, int playlistIndex) {
                    if (!g->linkOnComputer) linkPlayHere(id, f, now);
                    else if (playlistIndex >= 0) g->link->command(id, "play", std::to_string(playlistIndex));
                    else g->link->command(id, "open", f.key);
                    g->panel = 0;
                };
                auto detail = [](const LinkFile& f) {
                    return f.pos > 0 ? TF("Continue: {}", {fmtTime(f.pos)}) : f.dur > 0 ? fmtLength(f.dur) : std::string();
                };
                if (!lib.recent.empty()) header((std::string(T("Recent")) + "  ·  " + TF("On {}", {c.name})).c_str());
                for (const LinkFile& f : lib.recent) {
                    const std::string d = detail(f);
                    if (row(niceTitle(f.name), false, d.empty() ? nullptr : d.c_str())) open(f, -1);
                }
                if (lib.playlist.size() > 1) {
                    header((std::string(T("Playlist")) + "  ·  " + TF("On {}", {c.name})).c_str());
                    for (size_t i = 0; i < lib.playlist.size(); ++i) {
                        const LinkFile& f = lib.playlist[i];
                        const std::string d = detail(f);
                        if (row(niceTitle(f.name), f.current, d.empty() ? nullptr : d.c_str())) open(f, int(i));
                    }
                }
            }
        } else {
            // this phone: a file, a folder
            header(g->isPad ? T("This iPad") : T("This iPhone"));
            if (row(T("Open File..."), false)) {
                g->panel = 0;
                openPicker();
            }
            if (row(T("From Photos..."), false)) {   // (the camera's videos)
                g->panel = 0;
                openPhotosPicker();
            }
            if (row(T("Open Folder..."), false)) {
                g->panel = 0;
                openPicker(false, true);
            }
            // the user's computers (always here, so one is easy to add): one that is on opens; one
            // that is off says so and can be forgotten; "Add a Computer..." reads a code
            if (g->link) {
                header(T("Computers"));
                const std::vector<LinkComputer> comps = g->link->computers();
                for (const LinkComputer& c : comps)
                    if (row(c.name, false, c.online ? ">" : T("Off"))) {
                        if (!c.online) askForgetComputer(c.id, c.name, true);
                        else if (st.idle) linkPaired(c.id);   // (nothing plays: its page, a screen of its own)
                        else {
                            g->filesComputer = c.id;
                            g->folderStack.clear();   // (its own page first)
                            g->panelScroll = 0.0f;
                        }
                        break;
                    }
                if (row(T("Add a Computer..."), false)) {
                    g->panel = 0;
                    scanComputerCode();
                }
                if (comps.empty())
                    para(T("Tolga Player on your Mac or PC: play its videos here, or use this phone as its remote. "
                           "Its code is in Settings > General > Phone Remote there."),
                         kMuted);
            }
            // media servers, shared folders (and the computers again, as at home)
            header(T("Network"));
            if (row(T("Media Servers (DLNA)"), false, ">") && g->dlna) {
                g->dlna->discover();
                g->netServer.clear();
                g->netPath.clear();
                g->smbHost.clear();
                g->smbJob.reset();
                openPanel(6, now);
            }
        }
#if TOLGA_SMB
    } else if (g->panel == 6 && !g->smbHost.empty()) {   // a shared folder: its shares, then its folders
        // the listing, on a thread (a server can take seconds to answer)
        if (!g->smbJob) {
            auto job = std::make_shared<State::SmbJob>();
            g->smbJob = job;
            smb::Login login;
            login.host = g->smbHost;
            {
                std::lock_guard<std::mutex> lock(g->smbMutex);
                for (const auto& sv : g->smbServers) if (sv.host == g->smbHost) login.user = sv.user;
            }
            login.password = keychainGet(g->smbHost);
            const std::string share = g->smbShare, path = g->smbPath;
            std::thread([job, login, share, path] {
                std::string error;
                std::vector<std::string> shares;
                std::vector<smb::Entry> entries;
                if (share.empty()) shares = smb::shares(login, error);
                else smb::list(login, share, path, entries, error);
                std::lock_guard<std::mutex> lock(job->m);
                job->error = error;
                job->shares = shares;
                for (const smb::Entry& e : entries) job->entries.emplace_back(e.name, e.folder);
                job->done = true;
            }).detach();
        }
        std::shared_ptr<State::SmbJob> job = g->smbJob;
        std::lock_guard<std::mutex> lock(job->m);
        std::string where = g->smbHost;
        if (!g->smbShare.empty()) where += " / " + g->smbShare;
        if (!g->smbPath.empty()) where += " / " + g->smbPath;
        header(where.c_str());
        if (row("..", false)) {   // up: a folder, the shares, the servers
            if (!g->smbPath.empty()) {
                const size_t slash = g->smbPath.find_last_of('/');
                g->smbPath = slash == std::string::npos ? "" : g->smbPath.substr(0, slash);
            } else if (!g->smbShare.empty()) {
                g->smbShare.clear();
            } else {
                g->smbHost.clear();
            }
            g->smbJob.reset();
            g->panelScroll = 0.0f;
        } else if (!job->done) {
            header(T("Looking up the video..."));
        } else if (!job->error.empty()) {
            header(job->error.find("LOGON_FAILURE") != std::string::npos ? T("The user name or password is wrong.")
                                                                          : job->error.c_str());
            if (row(T("Add Server..."), false)) addSmbServer();   // (to give the login again)
        } else if (g->smbShare.empty()) {
            for (const std::string& sh : job->shares)
                if (row(sh, false, ">")) {
                    g->smbShare = sh;
                    g->smbPath.clear();
                    g->smbJob.reset();
                    g->panelScroll = 0.0f;
                    break;
                }
            if (row(T("Forget This Server"), false)) {
                forgetSmbServer(g->smbHost);
                g->smbHost.clear();
                g->smbJob.reset();
            }
        } else {
            if (job->entries.empty()) header(T("This folder is empty."));
            const auto entries = job->entries;   // (a tap below changes the job)
            for (size_t i = 0; i < entries.size(); ++i) {
                const auto& [name, folder] = entries[i];
                if (folder) {
                    if (row(name, false, ">")) {
                        g->smbPath = g->smbPath.empty() ? name : g->smbPath + "/" + name;
                        g->smbJob.reset();
                        g->panelScroll = 0.0f;
                        break;
                    }
                    continue;
                }
                const int kind = mediaKind(name);
                if (kind == 0) continue;   // (not a video or a song)
                if (row(name, false)) {
                    // this one, then the rest of the folder of the same kind
                    const auto addr = [&](const std::string& n) {
                        return smb::address(g->smbHost, g->smbShare, g->smbPath.empty() ? n : g->smbPath + "/" + n);
                    };
                    std::fprintf(stderr, "[smb] playing %s\n", addr(name).c_str());
                    p.load(addr(name), name);
                    for (size_t j = i + 1; j < entries.size(); ++j)
                        if (!entries[j].second && mediaKind(entries[j].first) == kind) p.append(addr(entries[j].first), entries[j].first);
                    g->panel = 0;
                    break;
                }
            }
        }
#endif
    } else if (g->panel == 6 && g->dlna) {   // media servers: the servers, then their folders; a file plays with the rest of its folder
        Dlna& net = *g->dlna;
        if (g->netServer.empty()) {
            const std::vector<DlnaServer> servers = net.servers();
            if (g->link) {   // Tolga Player on the user's computers (paired from their remote page)
                header(T("Computers"));
                for (const LinkComputer& c : g->link->computers())
                    if (row(c.name, false, c.online ? ">" : T("Off"))) {
                        if (st.idle) {
                            linkPaired(c.id);
                        } else {   // (a film plays: its files in Files)
                            g->filesComputer = c.id;
                            openPanel(7, now);
                        }
                    }
                if (row(T("Add a Computer..."), false)) scanComputerCode();   // (the camera reads its code)
                if (g->link->computers().empty())
                    para(T("Tolga Player on your Mac or PC: play its videos here, or use this phone as its remote. "
                           "Its code is in Settings > General > Phone Remote there."),
                         kMuted);
            }
            header(T("Media Servers (DLNA)"));
            if (net.searching()) header(T("Looking for media servers on this network..."));
            for (const DlnaServer& sv : servers)
                if (row(sv.name, false, ">")) {
                    g->netServer = sv.id;
                    g->netPath = {{"0", sv.name}};
                    net.browse(sv, "0");
                    g->panelScroll = 0.0f;
                }
            if (!net.searching() && row(T("Search Again"), false)) net.discover();
#if TOLGA_SMB
            header(T("Shared Folder (SMB)"));
            std::vector<State::SmbServer> kept;
            {
                std::lock_guard<std::mutex> lock(g->smbMutex);
                kept = g->smbServers;
            }
            for (const auto& sv : kept)
                if (row(sv.host, false, sv.user.empty() ? ">" : sv.user.c_str())) {
                    g->smbHost = sv.host;
                    g->smbShare.clear();
                    g->smbPath.clear();
                    g->smbJob.reset();
                    g->panelScroll = 0.0f;
                }
            if (row(T("Add Server..."), false)) addSmbServer();
#endif
        } else {
            const DlnaListing l = net.listing();
            auto serverOf = [&](const std::string& id) {
                for (const DlnaServer& sv : net.servers()) if (sv.id == id) return sv;
                return DlnaServer{};
            };
            header(g->netPath.empty() ? "" : g->netPath.back().second.c_str());
            if (row("..", false)) {   // up a folder (from the top: back to the servers)
                if (!g->netPath.empty()) g->netPath.pop_back();
                if (g->netPath.empty()) g->netServer.clear();
                else net.browse(serverOf(g->netServer), g->netPath.back().first);
                g->panelScroll = 0.0f;
            }
            if (l.busy) header(T("Looking up the video..."));
            if (!l.error.empty()) header(T(l.error.c_str()));
            if (!l.busy && l.error.empty() && l.entries.empty()) header(T("This folder is empty."));
            for (size_t i = 0; i < l.entries.size() && !l.busy; ++i) {
                const DlnaEntry& e = l.entries[i];
                if (e.folder) {
                    if (row(e.title, false, ">")) {
                        g->netPath.emplace_back(e.id, e.title);
                        net.browse(serverOf(g->netServer), e.id);
                        g->panelScroll = 0.0f;
                    }
                    continue;
                }
                if (e.kind == "image" || e.url.empty()) continue;
                const std::string len = e.duration.substr(0, e.duration.find('.'));
                if (row(e.title, false, len.empty() ? nullptr : len.c_str())) {
                    // this one, then the rest of the folder of the same kind
                    std::fprintf(stderr, "[dlna] playing %s\n", e.url.c_str());
                    p.load(e.url, e.title);
                    for (size_t j = i + 1; j < l.entries.size(); ++j)
                        if (!l.entries[j].folder && !l.entries[j].url.empty() && l.entries[j].kind == e.kind)
                            p.append(l.entries[j].url, l.entries[j].title);
                    g->panel = 0;
                }
            }
        }
    } else if (g->panel == 5) {   // what OpenSubtitles found; a tap downloads one and adds it
        const OpenSubtitlesStatus os = g->online ? g->online->status() : OpenSubtitlesStatus{};
        if (!os.message.empty() && (os.busy || os.error || os.results.empty())) header(os.message.c_str());
        else if (!os.busy && os.results.empty()) header(T("No subtitles found."));
        for (const OnlineSubtitle& r : os.results) {
            std::string lang = r.language;
            for (char& ch : lang) ch = char(std::toupper(static_cast<unsigned char>(ch)));
            const std::string name = lang + "   " + (r.release.empty() ? r.fileName : r.release);
            const std::string count = std::to_string(r.downloads);
            const char* detail = os.downloadingId == r.fileId ? T("Downloading...")
                               : !r.localPath.empty()         ? T("Downloaded")
                                                              : count.c_str();
            // (made for exactly this file: marked like a chosen one)
            if (row(name, r.hashMatch, detail) && os.downloadingId == 0) {
                std::fprintf(stderr, "[subs] downloading %lld %s\n", (long long)r.fileId, r.fileName.c_str());
                g->online->download(r);
            }
        }
    } else if (g->panel == 4) {   // on the TV: what it plays (as it reports), changed there
        const CastStatus& c = g->cast;
        const bool tvSays = c.hls && c.selectionSerial > 0;
        const int64_t subNow = tvSays ? c.tvSub : g->castSentSub;
        const int64_t audioNow = tvSays && c.tvAudio >= 0 ? c.tvAudio : g->castSentAudio;
        header(T("Subtitles"));
        if (row(T("Off"), subNow < 0) && subNow >= 0) castPick(false, -1);
        if (row(T("Search Online..."), false)) searchOnline(4);
        for (const Track& t : st.tracks)   // (picture subtitles can't go to the TV: read into text first)
            if (t.type == "sub" && isTextSubtitle(t) && row(t.label(), t.id == subNow) && t.id != subNow) castPick(false, t.id);
        for (const Track& t : st.tracks)
            if (t.type == "sub" && !isTextSubtitle(t) && t.ffIndex >= 0) {
                const std::string label = std::string(T("Convert from pictures to text")) + ": " + t.label();
                const std::string busy = ocrDetail(t.id);
                if (row(label, false, busy.empty() ? nullptr : busy.c_str()) && busy.empty()) convertSubtitle(t);
            }
        // the subtitles' timing on the TV: stays here while the TV reloads, so taps can go on; the
        // video goes again once they rest (and once more if they changed it meanwhile)
        if ((subNow >= 0 || g->castSentSub >= 0) && g->castHls) {
            y += 6.0f;
            double d = st.subDelay;
            if (ruler(300, T("Delay"), d, -30.0, 30.0, 0.1, 10, secs(d), "s")) p.setSubDelay(d);
        }
        header(T("Audio"));
        for (const Track& t : st.tracks)
            if (t.type == "audio" && row(t.label(), t.id == audioNow) && t.id != audioNow) castPick(true, t.id);
    } else if (playlist && g->panelTab == 1) {   // the chapters
        for (size_t i = 0; i < st.chapters.size(); ++i) {
            const Chapter& ch = st.chapters[i];
            const std::string name = ch.title.empty() ? TF("Chapter {}", {std::to_string(i + 1)}) : ch.title;
            if (row(name, int(i) == st.chapter, fmtTime(ch.time).c_str())) p.seekChapter(int(i));
        }
    } else if (playlist) {
        // A row: its number, name and length, a line under it for how much was watched. A tap plays
        // it; slid left it shows Remove; its handle (right) moves it up or down the list.
        constexpr float kRowH = 54.0f;
        const int n = int(st.playlist.size());
        if (io.MouseClicked[0] && g->plSwipe >= 0) {   // a touch anywhere else closes an open Remove
            const float ry = top - g->panelScroll + g->plSwipe * kRowH;
            if (!inRect(io.MouseClickedPos[0], ImVec2(b.x - 100, ry), ImVec2(b.x, ry + kRowH))) {
                g->plSwipe = -1;
                g->plSwipeX = 0.0f;
            }
        }
        int dropAt = -1;
        for (int i = 0; i < n; ++i) {
            const PlaylistEntry& e = st.playlist[size_t(i)];
            const ImVec2 ra(a.x + 8, y), rb(b.x - 8, y + kRowH);
            const int id = 400 + i;
            const bool visible = rb.y > top && ra.y < bottom;
            // a finger down: on the handle it moves the row; elsewhere sideways slides it, up/down scrolls
            if (io.MouseClicked[0] && visible && inRect(io.MouseClickedPos[0], ra, rb) &&
                inRect(io.MouseClickedPos[0], ImVec2(a.x, top), ImVec2(b.x, bottom))) {
                if (io.MouseClickedPos[0].x > rb.x - 44 && n > 1 && g->plSwipe != i) {
                    g->plDrag = i;
                    g->panelDrag = false;
                    hapticTick();
                } else if (!e.current && g->plSwipe != i) {
                    g->panelMaybe = id;
                }
            }
            float slide = g->plSwipe == i ? g->plSwipeX : 0.0f;
            if (g->panelGrab == id) {   // sliding: follows the finger, left only
                slide = std::clamp(io.MousePos.x - io.MouseClickedPos[0].x, -120.0f, 0.0f);
                if (io.MouseDown[0]) {
                    g->plSwipe = i;
                    g->plSwipeX = slide;
                }
            }
            if (g->plSwipe == i && !io.MouseDown[0] && g->panelGrab != id) {   // let go: open or closed
                g->plSwipeX = g->plSwipeX < -50.0f ? -92.0f : 0.0f;
                if (g->plSwipeX == 0.0f) g->plSwipe = -1;
                slide = g->plSwipeX;
            }
            if (g->plDrag == i) { y += kRowH; continue; }   // (drawn at the finger, below)
            if (g->plDrag >= 0 && io.MousePos.y >= y && io.MousePos.y < y + kRowH)
                dropAt = io.MousePos.y < y + kRowH * 0.5f ? i : i + 1;
            if (visible) {
                // Remove, under the row
                if (slide < -1.0f) {
                    const ImVec2 xa(rb.x + slide, ra.y + 4), xb(rb.x, rb.y - 4);
                    dl->AddRectFilled(xa, xb, IM_COL32(235, 64, 52, 255), 10.0f);
                    iconTrash(dl, ImVec2((xa.x + xb.x) * 0.5f, (xa.y + xb.y) * 0.5f), kWhite);
                    if (tap && g->plSwipe == i && slide <= -91.0f && inRect(io.MouseClickedPos[0], xa, xb)) {
                        std::fprintf(stderr, "[playlist] removing %d\n", i);
                        p.removeIndex(i);
                        g->plSwipe = -1;
                        g->plSwipeX = 0.0f;
                        y += kRowH;
                        continue;
                    }
                }
                const float ox = slide;
                const ImU32 col = e.current ? kAccent : kWhite;
                // (slid: what goes past the row's left edge is cut off)
                dl->PushClipRect(ImVec2(std::max(ra.x, a.x + 1), std::max(ra.y, top)),
                                 ImVec2(rb.x + std::min(ox, 0.0f) - 4, std::min(rb.y, bottom)), true);
                const std::string num = std::to_string(i + 1);
                dl->AddText(ImGui::GetFont(), 14.0f, ImVec2(ra.x + 10 + ox, ra.y + 18), kMuted, num.c_str());
                const double dur = g->durations ? g->durations->get(e.path) : -1.0;
                const std::string d = dur > 0 ? fmtTime(dur) : "";
                const float dw = ImGui::GetFont()->CalcTextSizeA(13.0f, FLT_MAX, 0.0f, d.c_str()).x;
                const float nameL = ra.x + 38 + ox, nameR = rb.x - 44 - dw - 10 + ox;
                const std::string name = e.title.empty() ? fileName(e.path) : e.title;
                dl->AddText(ImGui::GetFont(), 16.0f, ImVec2(nameL, ra.y + 16), col, fitText(name, 16.0f, nameR - nameL).c_str());
                if (!d.empty()) dl->AddText(ImGui::GetFont(), 13.0f, ImVec2(rb.x - 44 - dw + ox, ra.y + 19), kMuted, d.c_str());
                // the handle
                if (n > 1)
                    for (int k = -1; k <= 1; ++k)
                        dl->AddLine(ImVec2(rb.x - 30 + ox, ra.y + kRowH * 0.5f + k * 5.0f),
                                    ImVec2(rb.x - 16 + ox, ra.y + kRowH * 0.5f + k * 5.0f), kMuted, 1.5f);
                // watched so far
                float prog = 0.0f;
                if (auto w = g->watched.find(e.path); w != g->watched.end()) prog = w->second;
                else if (g->resume && dur > 0) prog = float(std::clamp(g->resume->get(e.path) / dur, 0.0, 1.0));
                dl->AddLine(ImVec2(ra.x + 8, rb.y - 0.5f), ImVec2(rb.x - 8, rb.y - 0.5f), IM_COL32(255, 255, 255, 18), 1.0f);
                if (prog > 0.01f)
                    dl->AddRectFilled(ImVec2(ra.x + 8 + ox, rb.y - 3), ImVec2(ra.x + 8 + ox + (rb.x - ra.x - 16) * std::min(prog, 1.0f), rb.y - 1),
                                      IM_COL32(46, 204, 194, 255), 1.0f);
                dl->PopClipRect();
                if (tap && g->plDrag < 0 && slide > -1.0f && inRect(io.MouseClickedPos[0], ra, ImVec2(rb.x - 44, rb.y)) &&
                    !e.current) {
                    std::fprintf(stderr, "[playlist] playing %d\n", i);
                    p.playIndex(i);
                }
            }
            y += kRowH;
        }
        if (g->plDrag >= 0 && g->plDrag < n) {   // the moved row, at the finger, and where it lands
            const float fy = std::clamp(io.MousePos.y, top, bottom);
            if (dropAt < 0) dropAt = fy <= top + 4 ? 0 : n;
            const float ly = top - g->panelScroll + dropAt * kRowH;
            dl->AddLine(ImVec2(a.x + 16, ly), ImVec2(b.x - 16, ly), kAccent, 2.5f);
            const PlaylistEntry& e = st.playlist[size_t(g->plDrag)];
            const ImVec2 da(a.x + 8, fy - kRowH * 0.5f), db(b.x - 8, fy + kRowH * 0.5f);
            dl->AddRectFilled(da, db, IM_COL32(60, 62, 70, 255), 12.0f);
            dl->AddRect(da, db, kAccent, 12.0f, 0, 1.5f);
            const std::string name = e.title.empty() ? fileName(e.path) : e.title;
            dl->AddText(ImGui::GetFont(), 16.0f, ImVec2(da.x + 38, da.y + 16), kWhite, fitText(name, 16.0f, db.x - da.x - 90).c_str());
            // near the edges the list scrolls along
            if (io.MousePos.y < top + 30) g->panelScroll -= 6.0f;
            if (io.MousePos.y > bottom - 30) g->panelScroll += 6.0f;
            g->drawFrames = std::max(g->drawFrames, 2);
            if (!io.MouseDown[0]) {
                if (dropAt != g->plDrag && dropAt != g->plDrag + 1) {
                    std::fprintf(stderr, "[playlist] moving %d before %d\n", g->plDrag, dropAt);
                    p.movePlaylistEntry(g->plDrag, dropAt);
                    hapticTick();
                }
                g->plDrag = -1;
            }
        } else {
            g->plDrag = -1;
        }
    } else if (g->settingsPage == 1 && g->online) {   // ---- the languages looked for, in their order
        OpenSubtitlesSettings os = g->online->settings();
        std::vector<std::string> langs;
        {
            std::stringstream ls(os.languages);
            for (std::string l; std::getline(ls, l, ',');) if (!l.empty()) langs.push_back(l);
        }
        header(T("Subtitles are looked for in these languages, the first one first."));
        for (size_t i = 0; i < std::size(kSearchLangs); ++i) {
            auto it = std::find(langs.begin(), langs.end(), kSearchLangs[i]);
            const bool on = it != langs.end();
            // (with more than one: its place in the order)
            const std::string order = on && langs.size() > 1 ? std::to_string(it - langs.begin() + 1) : "";
            if (row(kSearchLangNames[i], on, order.empty() ? nullptr : order.c_str())) {
                // on: added at the end; off: taken out (one always stays)
                if (on) { if (langs.size() > 1) langs.erase(it); }
                else langs.push_back(kSearchLangs[i]);
                std::string joined;
                for (const std::string& l : langs) joined += (joined.empty() ? "" : ",") + l;
                os.languages = joined;
                g->online->saveSettings(os);
                std::fprintf(stderr, "[subs] search languages: %s\n", joined.c_str());
            }
        }
    } else if (g->settingsPage == 2) {   // ---- the equalizer's settings: one picked, back to the bands
        for (size_t i = 1; i < std::size(kEqPresets); ++i)
            if (row(T(kEqPresets[i].name), int(i) == g->eqPreset)) {
                g->eqPreset = int(i);
                std::copy(std::begin(kEqPresets[i].gains), std::end(kEqPresets[i].gains), g->eq);
                p.setEqualizer(g->eq);
                g->settingsPage = 0;
                g->panelScroll = 0.0f;
            }
    } else if (g->panelTab == 0) {   // ---- settings: subtitles
        bool anySub = false;
        for (const Track& t : st.tracks) anySub |= t.type == "sub" && t.selected;
        if (row(T("Off"), !anySub)) p.selectSubtitle(-1);
        if (row(T("Search Online..."), false)) searchOnline(2);
        for (const Track& t : st.tracks)
            if (t.type == "sub" && row(t.label(), t.selected)) p.selectSubtitle(t.id);
        // subtitles stored as pictures (DVD, Blu-ray): read into text (for the TV, or to search in)
        for (const Track& t : st.tracks)
            if (t.type == "sub" && !isTextSubtitle(t) && t.ffIndex >= 0) {
                const std::string label = std::string(T("Convert from pictures to text")) + ": " + t.label();
                const std::string busy = ocrDetail(t.id);
                if (row(label, false, busy.empty() ? nullptr : busy.c_str()) && busy.empty()) convertSubtitle(t);
            }
        y += 6.0f;
        {
            double d = st.subDelay;
            if (ruler(301, T("Delay"), d, -30.0, 30.0, 0.1, 10, secs(d), "s")) p.setSubDelay(d);
        }
        header(T("Style"));
        auto& ss = g->subStyle;
        int changed = -1;
        dl->AddText(ImGui::GetFont(), 13.0f, ImVec2(L, y), kMuted, T("Size"));
        y += 16.0f;
        if ((changed = chips({"80%", "100%", "125%", "150%"}, [&](int i) { return i == ss.size; })) >= 0) ss.size = changed;
        bool restyle = changed >= 0;
        dl->AddText(ImGui::GetFont(), 13.0f, ImVec2(L, y), kMuted, T("Color"));
        y += 16.0f;
        if ((changed = chips({T("White"), T("Yellow")}, [&](int i) { return i == ss.color; })) >= 0) { ss.color = changed; restyle = true; }
        dl->AddText(ImGui::GetFont(), 13.0f, ImVec2(L, y), kMuted, T("Background"));
        y += 16.0f;
        if ((changed = chips({T("Outline"), T("Box")}, [&](int i) { return i == ss.box; })) >= 0) { ss.box = changed; restyle = true; }
        dl->AddText(ImGui::GetFont(), 13.0f, ImVec2(L, y), kMuted, T("Position"));
        y += 16.0f;
        if ((changed = chips({T("Bottom"), T("Higher")}, [&](int i) { return i == ss.pos; })) >= 0) { ss.pos = changed; restyle = true; }
        if (restyle) {
            applySubStyle();
            savePrefs();
        }
        if (g->online) {
            // one line: the languages chosen; a tap lists them all
            header(T("Online Subtitles"));
            OpenSubtitlesSettings os = g->online->settings();
            std::string chosen;
            {
                std::stringstream ls(os.languages);
                for (std::string l; std::getline(ls, l, ',');) {
                    for (char& ch : l) ch = char(std::toupper(static_cast<unsigned char>(ch)));
                    if (!l.empty()) chosen += (chosen.empty() ? "" : ", ") + l;
                }
            }
            if (chosen.size() > 18) chosen = chosen.substr(0, 16) + "...";
            if (row(T("Search languages"), false, (chosen + "   >").c_str())) {
                g->settingsPage = 1;
                g->panelScroll = 0.0f;
            }
            if (row(T("OpenSubtitles Account"), false, os.username.empty() ? nullptr : os.username.c_str()))
                askOpenSubtitlesAccount();
        }
    } else if (g->panelTab == 1) {   // ---- settings: sound
        for (const Track& t : st.tracks)
            if (t.type == "audio" && row(t.label(), t.selected)) p.selectAudio(t.id);
        y += 6.0f;
        {
            double d = st.audioDelay;
            if (ruler(302, T("Delay"), d, -10.0, 10.0, 0.1, 10, secs(d), "s")) p.setAudioDelay(d);
        }
        if (toggle(T("Night Mode"), g->nightMode)) {
            g->nightMode = !g->nightMode;
            p.setNightMode(g->nightMode);
            savePrefs();
        }
        // what a song shows: the sphere that moves with it, or its cover
        if (isSoundFile(st)) {
            header(T("Music Screen"));
            const bool sphere = row(T("Sphere"), g->musicSphere), cover = row(T("Cover"), !g->musicSphere);
            if ((sphere && !g->musicSphere) || (cover && g->musicSphere)) {
                g->musicSphere = sphere;
                std::fprintf(stderr, "[music] screen: %s\n", sphere ? "sphere" : "cover");
                savePrefs();
            }
        }
        // one line: the setting in use; a tap lists them all
        header(T("Equalizer"));
        {
            const int pr = std::clamp(g->eqPreset, 0, int(std::size(kEqPresets)) - 1);
            const std::string now = std::string(T(kEqPresets[pr].name)) + "   >";
            if (row(T("Preset"), false, now.c_str())) {
                g->settingsPage = 2;
                g->panelScroll = 0.0f;
            }
        }
        // the ten bands: a finger moves one up or down (-12..+12 dB)
        {
            static const char* const kFreq[] = {"32", "64", "125", "250", "500", "1k", "2k", "4k", "8k", "16k"};
            const float h = 150.0f, colW = (R - L) / 10.0f;
            const float y0 = y + 10.0f, y1 = y0 + h;
            dl->AddLine(ImVec2(L, (y0 + y1) * 0.5f), ImVec2(R, (y0 + y1) * 0.5f), IM_COL32(255, 255, 255, 30), 1.0f);
            for (int i = 0; i < 10; ++i) {
                const float cx = L + colW * (i + 0.5f);
                const int id = 100 + i;
                const float knobY = y0 + h * (0.5f - g->eq[i] / 24.0f);
                // up and down is also the list's way: the knob itself moves the band, elsewhere
                // on the band a move scrolls the list and a tap puts the knob there
                if (io.MouseClicked[0] && inRect(io.MouseClickedPos[0], ImVec2(cx - colW * 0.5f, y0 - 8), ImVec2(cx + colW * 0.5f, y1 + 8)) &&
                    inRect(io.MouseClickedPos[0], ImVec2(a.x, top), ImVec2(b.x, bottom))) {
                    if (std::fabs(io.MouseClickedPos[0].y - knobY) < 26.0f) {
                        g->panelGrab = id;
                        g->panelDrag = false;
                    } else {
                        g->panelMaybe = id;
                    }
                }
                const bool tapHere = tappedSlider == id;
                if ((g->panelGrab == id && io.MouseDown[0] && io.MousePos.y > -FLT_MAX * 0.5f) || tapHere) {
                    const float fy = tapHere ? io.MouseClickedPos[0].y : io.MousePos.y;
                    const float v = std::round((0.5f - (fy - y0) / h) * 24.0f);
                    const float nv = std::clamp(v, -12.0f, 12.0f);
                    if (nv != g->eq[i]) {
                        g->eq[i] = nv;
                        g->eqPreset = 0;   // Manual
                        p.setEqualizer(g->eq);
                    }
                }
                dl->AddRectFilled(ImVec2(cx - 2, y0), ImVec2(cx + 2, y1), IM_COL32(255, 255, 255, 50), 2.0f);
                const float ky = y0 + h * (0.5f - g->eq[i] / 24.0f);
                dl->AddRectFilled(ImVec2(cx - 2, std::min(ky, (y0 + y1) * 0.5f)), ImVec2(cx + 2, std::max(ky, (y0 + y1) * 0.5f)), kWhite, 2.0f);
                dl->AddCircleFilled(ImVec2(cx, ky), g->panelGrab == id ? 10.0f : 7.0f, kWhite, 20);
                centeredText(dl, ImVec2(cx, y1 + 16), kMuted, kFreq[i], 11.0f);
            }
            y = y1 + 32.0f;
        }
        if (row(T("Reset"), false)) {
            g->eqPreset = 1;
            std::fill(std::begin(g->eq), std::end(g->eq), 0.0f);
            p.setEqualizer(g->eq);
        }
        header(T("Speed"));
        static const double kSpeeds[] = {0.5, 0.75, 1.0, 1.25, 1.5, 2.0};
        std::vector<std::string> sl;
        for (double sp : kSpeeds) { char buf[16]; std::snprintf(buf, sizeof buf, "%gx", sp); sl.push_back(buf); }
        const int sp = chips(sl, [&](int i) { return std::fabs(st.speed - kSpeeds[i]) < 0.01; });
        if (sp >= 0) p.setSpeed(kSpeeds[sp]);
    } else {   // ---- settings: picture
        header(T("Aspect Ratio"));
        std::vector<std::string> as, cs;
        for (const char* x : kAspects) as.push_back(T(x));
        for (const char* x : kCrops) cs.push_back(T(x));
        int hit = chips(as, [&](int i) { return i == g->aspect; });
        if (hit >= 0) { g->aspect = hit; p.setAspect(hit == 0 ? "" : kAspects[hit]); }
        header(T("Crop"));
        hit = chips(cs, [&](int i) { return i == g->crop; });
        if (hit >= 0) { g->crop = hit; p.setCrop(hit == 0 ? "" : kCrops[hit]); }
        header(T("Rotation"));
        hit = chips({"0°", "90°", "180°", "270°"}, [&](int i) { return i * 90 == st.rotate; });
        if (hit >= 0) p.setRotate(hit * 90);
        y += 4.0f;
        struct Pic { const char* name; const char* prop; int value; };
        const Pic pics[] = {{"Brightness", "brightness", st.brightness}, {"Contrast", "contrast", st.contrast},
                            {"Saturation", "saturation", st.saturation}, {"Gamma", "gamma", st.gamma},
                            {"Hue", "hue", st.hue}};
        for (int i = 0; i < 5; ++i) {
            double v = pics[i].value;
            if (ruler(200 + i, T(pics[i].name), v, -100.0, 100.0, 1.0, 10, std::to_string(int(std::lround(v))), ""))
                p.setPicture(pics[i].prop, int(std::lround(v)));
        }
        if (row(T("Save Picture to Photos"), false)) savePicture(now);
        if (row(T("Reset"), false)) {
            for (const Pic& x : pics) p.setPicture(x.prop, 0);
            g->aspect = g->crop = 0;
            if (g->fill) setFill(false, SDL_GetTicks());
            p.setAspect("");
            p.setCrop("");
            p.setRotate(0);
        }
    }
    dl->PopClipRect();
    // keep the list inside the panel
    const float content = y + g->panelScroll - top;
    g->panelScroll = std::clamp(g->panelScroll, 0.0f, std::max(0.0f, content - (bottom - top)));

    // the playlist's footer: repeat (off / the list / this video), shuffle, sort by name | the
    // total length | clear (the playing video stays)
    if (plList) {
        const float fy = b.y - 30.0f;
        dl->AddLine(ImVec2(a.x + 14, bottom + 2), ImVec2(b.x - 14, bottom + 2), IM_COL32(255, 255, 255, 30), 1.0f);
        auto button = [&](float x, bool on, auto icon) {
            const ImVec2 c(x, fy);
            if (on) dl->AddCircleFilled(c, 19.0f, IM_COL32(46, 204, 194, 60), 32);
            icon(c, on ? IM_COL32(46, 204, 194, 255) : kWhite);
            return tapped(ImVec2(c.x - 22, c.y - 22), ImVec2(c.x + 22, c.y + 22));
        };
        if (button(a.x + 34, st.loopFile || st.loopPlaylist, [&](ImVec2 c, ImU32 col) { iconRepeat(dl, c, col, st.loopFile); })) {
            // off -> the list -> this video -> off
            if (!st.loopFile && !st.loopPlaylist) p.setRepeat(false, true);
            else if (st.loopPlaylist) p.setRepeat(true, false);
            else p.setRepeat(false, false);
            g->note = !st.loopFile && !st.loopPlaylist ? T("Repeat: playlist") : st.loopPlaylist ? T("Repeat: this video") : T("Repeat: off");
            g->noteUntil = now + 1500;
        }
        if (button(a.x + 80, st.shuffled, [&](ImVec2 c, ImU32 col) { iconShuffle(dl, c, col); })) {
            p.setShuffle(!st.shuffled);
            g->note = T("Shuffle");
            g->noteUntil = now + 1200;
        }
        if (button(a.x + 126, false, [&](ImVec2 c, ImU32 col) { iconSort(dl, c, col); })) {
            p.sortPlaylistByName();
            g->note = T("Sort by name");
            g->noteUntil = now + 1200;
        }
        double total = 0.0;
        bool all = true;
        for (const PlaylistEntry& e : st.playlist) {
            const double d = g->durations ? g->durations->get(e.path) : -1.0;
            if (d > 0) total += d; else all = false;
        }
        if (total > 0) {
            const std::string t = TF("{} in total", {(all ? "" : "~") + fmtTime(total)});
            centeredText(dl, ImVec2((a.x + 150 + b.x - 56) * 0.5f, fy), kMuted, t.c_str(), 13.0f);
        }
        if (st.playlist.size() > 1 && button(b.x - 34, false, [&](ImVec2 c, ImU32 col) { iconTrash(dl, c, col); })) {
            std::fprintf(stderr, "[playlist] cleared (the playing video stays)\n");
            p.clearPlaylist();
            g->note = T("Clear playlist (keeps the playing video)");
            g->noteUntil = now + 1500;
        }
    }
}

void openPanel(int which, Uint64 now) {
    if (which != g->panel) g->panelTab = 0;
    g->settingsPage = 0;
    g->panel = g->panel == which ? 0 : which;
    g->panelAnim = 0.0f;
    g->panelScroll = 0.0f;
    g->panelDrag = false;
    showControls(now);
}

void drawNextCard(ImDrawList* dl, const SDL_Rect& safe, float barTop, Uint64 now, ImVec2& ca, ImVec2& cb);

// The music screen's sphere, as on the computer (MusicSphere, SphereGl): a membrane of particles
// that flows while the song plays, faster when it is livelier, and swells on a beat; the title
// and the artist under it. Drawn by the GPU at its place in ImGui's list (a callback), about 24
// times a second. False: not shown (Cover chosen, casting, no OpenGL ES 3 shaders): the cover is.
void sphereDraw(const ImDrawList*, const ImDrawCmd*) {
    const ImDrawData* dd = ImGui::GetDrawData();
    if (dd) g->sphereGl.draw(g->sphereParams, dd->DisplayPos, dd->DisplaySize, dd->FramebufferScale);
}

bool drawMusicSphere(ImDrawList* dl, ImVec2 size, const SDL_Rect& safe, Uint64 now) {
    MpvPlayer& p = g->player;
    const PlayerState& st = p.state();
    const bool want = g->musicSphere && !st.idle && isSoundFile(st) && !g->cast.active();
    if (want != g->levelMeterOn) {   // (the sound measured only while the sphere shows)
        g->levelMeterOn = want;
        p.setLevelMeter(want);
        std::fprintf(stderr, "[music] sphere %s\n", want ? "on" : "off");
    }
    g->sphereShown = false;
    if (!want) {
        g->sphereAt = 0;
        return false;
    }
    if (!g->sphereTried) {
        g->sphereTried = true;
        std::string why;
        if (g->sphereGl.init("#version 300 es", why)) std::fprintf(stderr, "[music] sphere on the GPU\n");
        else std::fprintf(stderr, "[music] no sphere (%s): the cover instead\n", why.c_str());
    }
    const ImDrawCallback reset = ImGui::GetPlatformIO().DrawCallback_ResetRenderState;
    if (!g->sphereGl.ready() || !reset) return false;

    // the loudness against the song's own (mastered music stays around -10..-16 dB): how far
    // above its recent average it is now; followed quickly up and slowly down
    const float dt = g->sphereAt ? std::min(0.5f, float(now - g->sphereAt) / 1000.0f) : 0.0f;
    g->sphereAt = now;
    const double db = p.loudnessDb();
    if (db > -90.0) g->sphereAvg += (db - g->sphereAvg) * 0.02;
    const float target = db > -90.0 ? float(std::clamp((db - g->sphereAvg + 4.0) / 9.0, 0.0, 1.0)) : 0.0f;
    const float up = 1.0f - std::exp(-dt / 0.03f), down = 1.0f - std::exp(-dt / 0.20f);
    g->sphereLevel += (target - g->sphereLevel) * (target > g->sphereLevel ? up : down);
    g->sphereSlow += (target - g->sphereSlow) * (1.0f - std::exp(-dt / 2.0f));
    const float l = st.paused ? 0.0f : g->sphereLevel, slow = st.paused ? 0.0f : g->sphereSlow;
    if (!st.paused) {
        g->sphereFlow += dt * (0.6f + 0.9f * slow) * (1.0f + 0.5f * l);
        g->sphereRot += dt * 0.07f;
    }

    // a dark page, a little bluer at the top (the phone's player is dark), the sphere a light blue
    dl->AddRectFilledMultiColor(ImVec2(0, 0), size, IM_COL32(18, 26, 42, 255), IM_COL32(18, 26, 42, 255),
                                IM_COL32(6, 8, 14, 255), IM_COL32(6, 8, 14, 255));
    const bool sideways = size.x > size.y;
    const float radius = sideways ? safe.h * 0.30f : std::min(safe.w, safe.h) * 0.36f;
    const ImVec2 c = sideways ? ImVec2(safe.x + safe.w * 0.30f, safe.y + safe.h * 0.45f)
                              : ImVec2(size.x * 0.5f, safe.y + safe.h * 0.36f);
    SphereParams& sp = g->sphereParams;
    sp.flow = g->sphereFlow;
    sp.rot = g->sphereRot;
    sp.level = l;
    sp.cx = c.x;
    sp.cy = c.y;
    sp.radius = radius * (1.0f + 0.04f * l);
    sp.r = 120 / 255.0f;
    sp.g = 180 / 255.0f;
    sp.b = 255 / 255.0f;
    sp.alpha = 0.2f;
    dl->AddCallback(sphereDraw, nullptr);
    dl->AddCallback(reset, nullptr);   // ImGui's own drawing state back for what follows

    // the title and the artist: under it upright, beside it lying sideways
    const std::string artist = p.propertyString("metadata/by-key/artist");
    const std::string title = st.title.empty() ? fileName(st.path) : st.title;
    const float tw = sideways ? safe.w * 0.36f : safe.w - 40.0f;
    const ImVec2 tc = sideways ? ImVec2(safe.x + safe.w * 0.74f, c.y - 12.0f) : ImVec2(c.x, c.y + radius * 1.45f);
    centeredText(dl, tc, kWhite, fitText(title, 20.0f, tw).c_str(), 20.0f);
    if (!artist.empty()) centeredText(dl, ImVec2(tc.x, tc.y + 26.0f), kMuted, fitText(artist, 16.0f, tw).c_str(), 16.0f);
    g->sphereShown = true;
    return true;
}

// A song with no picture (yet: the cover is looked for online): a note, the title and the
// artist in the middle, behind the controls
void drawMusic(ImDrawList* dl, ImVec2 size, const SDL_Rect& safe) {
    const PlayerState& st = g->player.state();
    if (!isSoundFile(st)) return;
    for (const Track& t : st.tracks)
        if (t.type == "video" && t.selected) return;   // its cover shows (mpv draws it)
    // (above the middle's buttons when upright, left of them lying sideways)
    const bool sideways = size.x > size.y;
    const float s = sideways ? safe.h * 0.42f : std::min(safe.w * 0.55f, 210.0f);
    const ImVec2 c = sideways ? ImVec2(safe.x + safe.w * 0.18f, safe.y + safe.h * 0.40f)
                              : ImVec2(size.x * 0.5f, safe.y + 64.0f + s * 0.5f);
    const ImVec2 a(c.x - s * 0.5f, c.y - s * 0.5f), b(c.x + s * 0.5f, c.y + s * 0.5f);
    dl->AddRectFilledMultiColor(a, b, IM_COL32(58, 52, 92, 255), IM_COL32(32, 70, 110, 255), IM_COL32(20, 28, 48, 255),
                                IM_COL32(48, 30, 64, 255));
    // a note: two heads, their stems and the beam
    const float u = s / 10.0f;
    const ImU32 ink = IM_COL32(255, 255, 255, 170);
    dl->AddCircleFilled(ImVec2(c.x - 1.6f * u, c.y + 1.8f * u), 1.0f * u, ink, 24);
    dl->AddCircleFilled(ImVec2(c.x + 2.0f * u, c.y + 1.2f * u), 1.0f * u, ink, 24);
    dl->AddRectFilled(ImVec2(c.x - 0.75f * u, c.y - 2.6f * u), ImVec2(c.x - 0.35f * u, c.y + 1.8f * u), ink);
    dl->AddRectFilled(ImVec2(c.x + 2.85f * u, c.y - 3.2f * u), ImVec2(c.x + 3.25f * u, c.y + 1.2f * u), ink);
    dl->AddQuadFilled(ImVec2(c.x - 0.75f * u, c.y - 2.6f * u), ImVec2(c.x + 3.25f * u, c.y - 3.2f * u),
                      ImVec2(c.x + 3.25f * u, c.y - 2.3f * u), ImVec2(c.x - 0.75f * u, c.y - 1.7f * u), ink);
    const std::string artist = g->player.propertyString("metadata/by-key/artist");
    const std::string title = st.title.empty() ? fileName(st.path) : st.title;
    const float tw = sideways ? s + 60.0f : safe.w - 40.0f;
    centeredText(dl, ImVec2(c.x, b.y + 22.0f), kWhite, fitText(title, 18.0f, tw).c_str(), 18.0f);
    if (!artist.empty()) centeredText(dl, ImVec2(c.x, b.y + 45.0f), kMuted, fitText(artist, 15.0f, tw).c_str(), 15.0f);
}

void barRect(ImVec2 size, const SDL_Rect& safe, ImVec2& a, ImVec2& b);
void drawControlBar(ImDrawList* dl, ImVec2 size, const SDL_Rect& safe, Uint64 now, bool remote, ImVec2& p0, ImVec2& p1);

// The "x" at the top left: what plays stops and the home screen comes back. Its place is kept
// (the home screen's "Pick up where you left off"; a computer's film tells the computer).
void closePlayer() {
    const PlayerState& st = g->player.state();
    if (st.idle) return;
    std::fprintf(stderr, "[player] closed with the x at %.1f s of %.1f (%s)\n", st.timePos, st.duration, st.title.c_str());
    if (g->resume && st.duration > 0 && st.path.find("://") == std::string::npos) {
        g->resume->update(st.path, st.timePos, st.duration);
        g->resume->flush();
    }
    if (g->videoSettings) g->videoSettings->flush();
    g->player.stop();   // (a computer's film: tickLink tells the computer where it was, once idle)
    g->panel = 0;
    g->controls = false;
    g->recentRead = false;   // (the home screen reads the list again: this one at its top)
    g->idleScroll = 0.0f;
}

// The "x" over the TV's remote: the TV stops (it goes back to its own screen), the film's
// place is kept where the TV was, and the home screen comes back
void closeCast() {
    const double pos = g->airplay ? g->airplay->stopCast() : -1.0;
    std::fprintf(stderr, "[cast] closed with the x at %.1f s\n", pos);
    if (pos > 0.0) g->player.noteTimePos(pos);   // (closePlayer keeps this place)
    g->cast = CastStatus{};
    closePlayer();
}

// Playing here: the video, its title on top and the control bar at the bottom (as on the Mac).
// A tap shows/hides them; two taps on a side skip 10 s; a finger held on a side winds on (right)
// or back (left), faster the longer it is held, until it is lifted; with a panel open, a tap
// beside it closes it.
void drawPlayer(ImDrawList* dl, ImVec2 size, const SDL_Rect& safe, Uint64 now) {
    ImGuiIO& io = ImGui::GetIO();
    MpvPlayer& p = g->player;
    const PlayerState& st = p.state();
    if (!drawMusicSphere(ImGui::GetBackgroundDrawList(), size, safe, now)) drawMusic(ImGui::GetBackgroundDrawList(), size, safe);

    ImVec2 barA, barB, panA, panB;
    barRect(size, safe, barA, barB);
    panelRect(size, safe, panA, panB);
    const bool panel = g->panel != 0;
    if (panel) g->controls = true;   // the panel stays until it is closed
    // With a panel open the picture moves out from under it: above it when the phone is upright,
    // to its left when sideways. So what the settings change (brightness, subtitles' size and
    // place...) shows as it changes. Closed: the whole screen again.
    {
        float top = 0, bottom = 0, right = 0;
        if (panel && size.y > 0 && size.x > 0) {
            if (size.x > size.y) {
                right = (size.x - panA.x + 6.0f) / size.x;
            } else {
                top = (safe.y + 52.0f) / size.y;   // (under the name)
                bottom = (size.y - panA.y + 6.0f) / size.y;
            }
        }
        if (top != g->marginTop || bottom != g->marginBottom || right != g->marginRight) {
            g->marginTop = top;
            g->marginBottom = bottom;
            g->marginRight = right;
            char v[16];
            std::snprintf(v, sizeof v, "%.4f", top);
            p.setPropertyString("video-margin-ratio-top", v);
            std::snprintf(v, sizeof v, "%.4f", bottom);
            p.setPropertyString("video-margin-ratio-bottom", v);
            std::snprintf(v, sizeof v, "%.4f", right);
            p.setPropertyString("video-margin-ratio-right", v);
        }
    }
    // the "x" (top left, with the title): a finger-sized place around it
    const ImVec2 closeC(safe.x + 30.0f, safe.y + 22.0f), closeA(closeC.x - 26, closeC.y - 22), closeB(closeC.x + 26, closeC.y + 24);
    auto onControl = [&](ImVec2 pt) {
        if (g->nextCardB.x > 0.0f && inRect(pt, g->nextCardA, g->nextCardB)) return true;
        if (!g->controls) return false;
        if (inRect(pt, closeA, closeB)) return true;
        if (panel) return inRect(pt, panA, panB);
        return inRect(pt, barA, barB);
    };
    // a finger held still on a side (not on the controls, no panel): winding, in steps that grow
    if (io.MouseDown[0] && g->holdDir == 0 && !g->pinched && !panel && !g->scrubbing && !g->volDrag && io.MouseDownDuration[0] > 0.4f &&
        io.MouseDragMaxDistanceSqr[0] < 20.0f * 20.0f && !onControl(io.MouseClickedPos[0]) && !st.idle) {
        const float x = io.MouseClickedPos[0].x;
        if (x < size.x * 0.33f || x > size.x * 0.67f) {
            g->holdDir = x < size.x * 0.5f ? -1 : 1;
            g->holdTotal = 0.0;
            g->holdNextMs = now;
            g->lastTapX = x;
            std::fprintf(stderr, "[player] held on the %s: winding %s\n", g->holdDir > 0 ? "right" : "left", g->holdDir > 0 ? "on" : "back");
        }
    }
    if (g->holdDir != 0) {
        if (!io.MouseDown[0] || g->scrubbing || st.idle) {   // lifted: where it got to
            std::fprintf(stderr, "[player] winding stopped: %+.0f s\n", g->holdTotal);
            g->holdDir = 0;
            g->holdEnded = true;
            g->lastTapMs = 0;
            g->flashUntil = now + 600;
        } else if (now >= g->holdNextMs) {
            const float held = io.MouseDownDuration[0] - 0.4f;   // (seconds since it began)
            const double step = held < 1.5f ? 3.0 : held < 3.0f ? 8.0 : held < 5.0f ? 20.0 : 45.0;
            double d = g->holdDir * step;
            if (st.duration > 0) d = std::max(-st.timePos, std::min(d, st.duration - 2.0 - st.timePos));   // (not past the ends)
            if (std::fabs(d) > 0.01) {
                p.seekRelative(d);
                g->holdTotal += d;
            }
            g->holdNextMs = now + 150;
            const long t = long(std::fabs(g->holdTotal) + 0.5);
            char b[32];
            if (t >= 3600) std::snprintf(b, sizeof b, "%c%ld:%02ld:%02ld", g->holdDir > 0 ? '+' : '-', t / 3600, t / 60 % 60, t % 60);
            else std::snprintf(b, sizeof b, "%c%ld:%02ld", g->holdDir > 0 ? '+' : '-', t / 60, t % 60);
            g->flash = b;
        }
        if (g->holdDir != 0) g->flashUntil = now + 600;
    }
    if (g->holdDir != 0 && g->fingers.size() >= 2) g->holdDir = 0, g->holdEnded = true;   // (a second finger: a pinch)
    if (g->pinched) {   // (a pinch's fingers lifting: no tap; over when all are up)
        if (!io.MouseDown[0] && g->fingers.empty()) g->pinched = false;
        g->lastTapMs = 0;
        g->holdEnded = false;
    } else if (g->holdEnded) {
        g->holdEnded = false;   // (the lift that ended a winding: not a tap)
    } else if (io.MouseReleased[0] && io.MouseDragMaxDistanceSqr[0] < 20.0f * 20.0f && !g->scrubbing && !g->volDrag &&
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
    if (g->controls && !panel && !st.paused && !g->scrubbing && !g->volDrag && now > g->controlsUntil) g->controls = false;

    if (now < g->flashUntil) {
        const ImVec2 fc(g->lastTapX < 0.0f ? size.x * 0.5f : g->lastTapX < size.x * 0.5f ? size.x * 0.2f : size.x * 0.8f, size.y * 0.5f);
        const float half = std::max(64.0f, ImGui::GetFont()->CalcTextSizeA(19.0f, FLT_MAX, 0.0f, g->flash.c_str()).x * 0.5f + 24.0f);
        pill(dl, ImVec2(fc.x - half, fc.y - 24), ImVec2(fc.x + half, fc.y + 24), 24.0f);
        if (g->holdDir != 0) {   // winding: two arrows the way it goes, over the time
            const float dir = float(g->holdDir), ax = fc.x, ay = fc.y - 40.0f;
            for (int i = 0; i < 2; ++i) {
                const float x0 = ax + dir * (float(i) * 12.0f - 12.0f);
                dl->AddTriangleFilled(ImVec2(x0, ay - 8.0f), ImVec2(x0, ay + 8.0f), ImVec2(x0 + dir * 12.0f, ay), kWhite);
            }
        }
        centeredText(dl, fc, kWhite, g->flash.c_str(), 19.0f);
    }
    if (!g->controls) {
        drawNextCard(dl, safe, barA.y, now, g->nextCardA, g->nextCardB);
        return;
    }

    // the title on top, over a soft shade (as the Mac's title bar over the video)
    dl->AddRectFilledMultiColor(ImVec2(0, 0), ImVec2(size.x, safe.y + 70.0f), IM_COL32(0, 0, 0, 130), IM_COL32(0, 0, 0, 130),
                                IM_COL32(0, 0, 0, 0), IM_COL32(0, 0, 0, 0));
    const std::string title = st.title.empty() ? fileName(st.path) : st.title;
    // (room for the "x" on the left; upright the title stays in the middle, so as much on the right)
    const float titleW = panel && size.x > size.y ? panA.x - safe.x - 64.0f - 20.0f : safe.w - 2 * 64.0f;
    centeredText(dl, ImVec2(panel && size.x > size.y ? safe.x + 64.0f + titleW * 0.5f : safe.x + safe.w * 0.5f, safe.y + 22.0f),
                 kWhite, fitText(title, 15.0f, titleW).c_str(), 15.0f);
    {
        const bool down = io.MouseDown[0] && inRect(io.MouseClickedPos[0], closeA, closeB);
        dl->AddCircleFilled(closeC, 17.0f, down ? IM_COL32(255, 255, 255, 70) : IM_COL32(0, 0, 0, 110), 32);
        dl->AddLine(ImVec2(closeC.x - 6, closeC.y - 6), ImVec2(closeC.x + 6, closeC.y + 6), kWhite, 2.2f);
        dl->AddLine(ImVec2(closeC.x - 6, closeC.y + 6), ImVec2(closeC.x + 6, closeC.y - 6), kWhite, 2.2f);
        if (io.MouseReleased[0] && io.MouseDragMaxDistanceSqr[0] < 20.0f * 20.0f && inRect(io.MouseClickedPos[0], closeA, closeB)) {
            closePlayer();
            return;
        }
    }

    if (panel) {   // the panel takes the place of the bar: the video plays on beside it
        drawPanel(dl, size, safe, now);
        return;
    }
    drawControlBar(dl, size, safe, now, false, barA, barB);
    drawNextCard(dl, safe, barA.y, now, g->nextCardA, g->nextCardB);
}

// ---------------------------------------------------------------- what is remembered
// A file has opened: continue where it was left, put its own settings back (once its tracks
// are known), note it in the recent list, and look for its next episodes in its folder.
void onFileLoaded(Uint64 now) {
    MpvPlayer& p = g->player;
    const PlayerState& st = p.state();
    const std::string path = st.path;
    if (path.find("://") == std::string::npos) library::noteOpened(path);
    g->recentRead = false;
    // where it was left (the TV takes it from there, if it plays there)
    // TOLGA_FROM_START=1 (for measuring): every file starts at the beginning, the same each time
    static const bool fromStart = [] {
        const char* e = std::getenv("TOLGA_FROM_START");
        const bool on = e && *e && *e != '0';
        if (on) std::fprintf(stderr, "[memory] TOLGA_FROM_START: files start at the beginning\n");
        return on;
    }();
    double at = (g->resume && !fromStart) ? g->resume->get(path) : -1.0;
    // a computer's file: from where it was left there (or where it plays there now)
    if (!g->linkUrl.empty() && path == g->linkUrl && g->linkStartAt > 0.0) at = g->linkStartAt;
    g->linkStartAt = -1.0;
    const bool startedThere = !g->linkStartedWith.empty() && path == g->linkStartedWith;   // (loaded with its start)
    g->linkStartedWith.clear();
    if (!g->openNs) openTimed("a file", path);   // (opened some other way: timed from here)
    if (g->openStage < 1) {
        g->openStage = 1;
        openStep(startedThere ? "loaded (mpv went to its place as it opened it)" : "loaded");
    }
    {   // one of ours, back from a computer: from where it was there
        std::lock_guard<std::mutex> lock(g->pendingMutex);
        if (!g->shareStartPath.empty() && path == g->shareStartPath && g->shareStartAt > 0.0) at = g->shareStartAt;
        if (path == g->shareStartPath) g->shareStartPath.clear();
    }
    if (at > 0.0) {
        if (!startedThere) {
            p.seekAbsolute(at, true);
            char what[64];
            std::snprintf(what, sizeof what, "seek to %.1f s sent", at);
            openStep(what);
        }
        p.noteTimePos(at);
        g->note = TF("Continuing from {}, where you left off.", {fmtTime(at)});
        g->noteUntil = now + 3000;
        std::fprintf(stderr, "[memory] %s: from %.1f s\n", fileName(path).c_str(), at);
    }
    // a new video: the sound and picture start as they are by default, then its own come back
    p.resetVideoSettings();
    g->aspect = g->crop = 0;
    g->restore = {};
    g->restore.path = path;
    g->restore.remembered = g->videoSettings && g->videoSettings->get(path, g->restore.setup);
    g->restore.until = now + 4000;
    g->settingsOf.clear();
    g->noteSettingsFrom = g->restore.until;
    // the next episodes: the later files of the same series in its folder (a file opened on its own)
    if (!g->nextCancelledFor.empty()) p.setStopAtEnd(false);
    g->nextCancelledFor.clear();
    if (st.playlist.size() <= 1 && path.find("://") == std::string::npos) {
        auto job = std::make_shared<State::FolderJob>();
        job->path = path;
        g->folderJob = job;
        std::thread([job] {
            std::vector<std::string> found = laterInFolder(job->path);
            std::lock_guard<std::mutex> lock(job->m);
            job->files = std::move(found);
            job->done = true;
        }).detach();
    }
    // Casting, or the next video after the TV's ended: this one goes to the same TV (a video
    // picked from the list while casting too), from where it was left
    if ((g->castFollow || g->cast.active()) && path != g->castPath && !g->castTarget.deviceId.empty() &&
        !isSoundFile(st)) {
        g->castFollow = false;
        std::fprintf(stderr, "[cast] %s: to %s as well\n", fileName(path).c_str(), g->castTarget.name.c_str());
        startCastTo(g->castTarget, now);
    }
}

// every frame: the seek bar's pictures, a subtitle read into text, the cover
void tickMedia(Uint64 now) {
    MpvPlayer& p = g->player;
    const PlayerState& st = p.state();
    tickPoster(now);   // the home screen's picture of it
    // ---- the pictures: once the length is known
    if (st.idle) {
        if (!g->thumbsFor.empty()) { g->thumbs.stop(); g->thumbsFor.clear(); }
    } else if (st.path != g->thumbsFor && st.duration > 0.0 && !isSoundFile(st)) {
        g->thumbsFor = st.path;
        g->thumbs.start(st.path, st.duration);
    }
    // ---- a picture subtitle read into text: shown (and sent to the TV) as soon as a part is there
    if (g->ocr) {
        const SubtitleOcr::Status o = g->ocr->status();
        auto trackOfFile = [&](const std::string& file) -> int64_t {
            if (file.empty()) return -1;
            const std::string name = fileName(file);
            for (const Track& t : st.tracks)
                if (t.type == "sub" && t.external && fileName(t.externalFile) == name) return t.id;
            return -1;
        };
        auto add = [&](const std::string& srt) {
            std::string label;
            for (const Track& t : st.tracks) if (t.id == o.trackId && t.type == "sub") label = t.label();
            p.addSubtitle(srt, TF("{} (converted from pictures)", {label}), "");
            p.setSubVisibility(true);
            if (g->cast.active()) g->castNewSub = srt;
        };
        if (o.state == SubtitleOcr::State::Running && !st.idle && st.path == o.video)
            g->ocr->watch(g->cast.active() ? g->cast.position : st.timePos);
        if (o.state == SubtitleOcr::State::Running && (st.idle || st.path != o.video)) {
            g->ocr->cancel();   // another file was opened
        } else if (o.state == SubtitleOcr::State::Running && o.partialSerial != g->ocrPartialSeen && !o.partial.empty()) {
            g->ocrPartialSeen = o.partialSerial;
            const int64_t before = o.partial != g->ocrPartialShown ? trackOfFile(g->ocrPartialShown) : -1;
            g->ocrPartialShown = o.partial;
            add(o.partial);
            if (before >= 0) p.removeSubtitle(before);
            g->note = T("The subtitles for the next minutes are ready; the rest follow.");
            g->noteUntil = now + 3000;
        } else if (o.state == SubtitleOcr::State::Done || o.state == SubtitleOcr::State::Failed) {
            g->ocr->acknowledge();
            g->ocrPartialSeen = 0;
            const int64_t partialId = trackOfFile(g->ocrPartialShown);
            g->ocrPartialShown.clear();
            if (o.state == SubtitleOcr::State::Done && !st.idle && st.path == o.video) {
                add(o.output);
                if (partialId >= 0) p.removeSubtitle(partialId);
                g->note = T("Subtitles converted to text.");
            } else if (o.state == SubtitleOcr::State::Failed) {
                g->note = o.error.empty() ? T("Couldn't read text from these subtitles.") : T(o.error.c_str());
            }
            g->noteUntil = now + 3000;
            std::fprintf(stderr, "[ocr] %s%s\n", o.state == SubtitleOcr::State::Done ? "done: " : "failed: ",
                         o.state == SubtitleOcr::State::Done ? o.output.c_str() : o.error.c_str());
        }
    }
    // ---- the cover, once the tracks are known: a song's (iTunes) or a film's poster (OpenSubtitles)
    if (st.path != g->coverFor) {
        g->coverFor = st.path;
        g->coverAsked = false;
        ++g->coverGen;
        g->artwork.clear();
        ++g->artworkSerial;
    }
    if (!g->coverAsked && g->online && !st.idle && !st.path.empty() && !st.tracks.empty()) {
        g->coverAsked = true;
        const uint64_t gen = g->coverGen.load();
        const std::string path = st.path;
        if (isSoundFile(st)) {
            const std::string artist = p.propertyString("metadata/by-key/artist");
            const std::string album = p.propertyString("metadata/by-key/album");
            const std::string title = p.propertyString("metadata/by-key/title");
            const bool byAlbum = !artist.empty() && !album.empty();
            const std::string term = byAlbum ? artist + " " + album
                                   : !artist.empty() && !title.empty() ? artist + " " + title
                                                                       : OpenSubtitles::queryFromFileName(path);
            bool own = false;
            for (const Track& t : st.tracks) own |= t.type == "video";
            std::fprintf(stderr, "[cover] looking for \"%s\"\n", term.c_str());
            g->online->findMusicCover(term, byAlbum, [gen, own](std::string image, std::string file) {
                if (gen != g->coverGen.load() || image.empty()) return;
                std::lock_guard<std::mutex> lock(g->coverMutex);
                g->coverImage = std::move(image);
                g->coverFile = file;
                g->coverOwnPicture = own;
            });
        } else {
            const bool stream = path.find("://") != std::string::npos;
            g->online->findCover(stream ? std::string() : path, stream ? st.title : std::string(), [gen](std::string image) {
                if (gen != g->coverGen.load() || image.empty()) return;
                std::lock_guard<std::mutex> lock(g->coverMutex);
                g->coverImage = std::move(image);
                g->coverOwnPicture = true;   // (a film: only for the lock screen)
            });
        }
    }
    {
        std::lock_guard<std::mutex> lock(g->coverMutex);
        if (!g->coverImage.empty()) {
            g->artwork = std::move(g->coverImage);
            g->coverImage.clear();
            ++g->artworkSerial;
            if (!g->coverOwnPicture && !g->coverFile.empty()) p.addCoverPicture(g->coverFile);
            std::fprintf(stderr, "[cover] found (%zu bytes)%s\n", g->artwork.size(),
                         !g->coverOwnPicture && !g->coverFile.empty() ? ", shown" : "");
            g->coverFile.clear();
        }
    }
}

// every frame: the next episodes found, the settings put back / noted, the place noted
void tickMemory(Uint64 now) {
    MpvPlayer& p = g->player;
    const PlayerState& st = p.state();
    if (auto job = g->folderJob) {
        std::lock_guard<std::mutex> lock(job->m);
        if (job->done) {
            g->folderJob.reset();
            if (!st.idle && st.path == job->path && st.playlist.size() <= 1) {
                for (const std::string& f : job->files) p.append(f);
                std::fprintf(stderr, "[memory] %zu later episode(s) from the folder\n", job->files.size());
            }
        }
    }
    // ---- this video's settings: put back after opening (as on the desktop)
    auto& r = g->restore;
    if (!r.path.empty() && (st.idle || st.path != r.path || now > r.until)) {
        if (!st.idle && st.path == r.path) g->settingsOf = r.path;
        r.path.clear();
        g->noteSettingsFrom = now + 500;
    } else if (!r.path.empty() && !st.tracks.empty() && now - r.lastTry > 250) {
        r.lastTry = now;
        const VideoSetup& s = r.setup;
        if (!r.basicsDone) {
            r.basicsDone = true;
            std::copy(s.eq, s.eq + 10, g->eq);
            g->eqPreset = r.remembered ? s.eqPreset : 1;
            g->aspect = std::clamp(s.aspect, 0, 5);
            g->crop = std::clamp(s.crop, 0, 5);
            p.setEqualizer(g->eq);
            p.setAspect(g->aspect == 0 ? "" : kAspects[g->aspect]);
            p.setCrop(g->crop == 0 ? "" : kCrops[g->crop]);
            p.setRotate(s.rotate);
            p.setPicture("brightness", s.brightness);
            p.setPicture("contrast", s.contrast);
            p.setPicture("saturation", s.saturation);
            p.setPicture("gamma", s.gamma);
            p.setPicture("hue", s.hue);
            p.setAudioDelay(s.audioDelay);
            p.setSubDelay(s.subDelay);
            if (r.remembered) p.setSubVisibility(s.subVisible);
            std::fprintf(stderr, "[memory] settings: %s\n", r.remembered ? "this video's put back" : "the defaults (a new video)");
        }
        bool done = true;
        if (r.remembered) {
            auto selected = [&](const char* type, int64_t id) {
                for (const Track& t : st.tracks)
                    if (t.type == type && t.id == id) return t.selected;
                return false;
            };
            if (!s.audio.off) {
                const int64_t id = s.audio.find(st, "audio");
                if (id >= 0 && !selected("audio", id)) { p.selectAudio(id); done = false; }
            }
            if (s.sub.off) {
                bool any = false;
                for (const Track& t : st.tracks) any |= t.type == "sub" && t.selected;
                if (any) { p.selectSubtitle(-1); done = false; }
            } else {
                const int64_t id = s.sub.find(st, "sub");
                std::error_code ec;
                if (id < 0) {   // a downloaded one that isn't loaded: load it
                    if (s.sub.external && !r.subAdded && !s.sub.file.empty() && std::filesystem::exists(s.sub.file, ec)) {
                        r.subAdded = true;
                        p.addSubtitle(s.sub.file, s.sub.title, s.sub.lang);
                        done = false;
                    }
                } else if (!selected("sub", id)) {
                    p.selectSubtitle(id);
                    done = false;
                }
            }
        }
        if (done) {
            g->settingsOf = r.path;
            r.path.clear();
            g->noteSettingsFrom = now + 500;
        }
    }
    // ---- noted once a second while it plays (written to disk now and then)
    if (r.path.empty() && !st.idle && st.path == g->settingsOf && now > g->noteSettingsFrom && now - g->lastNoted > 1000 &&
        !st.tracks.empty() && g->videoSettings) {
        g->lastNoted = now;
        VideoSetup s;
        for (const Track& t : st.tracks) {
            if (!t.selected) continue;
            if (t.type == "audio") s.audio = TrackRef::of(t);
            else if (t.type == "sub") s.sub = TrackRef::of(t);
        }
        s.subVisible = st.subVisible;
        s.subDelay = st.subDelay;
        s.audioDelay = st.audioDelay;
        s.brightness = st.brightness;
        s.contrast = st.contrast;
        s.saturation = st.saturation;
        s.gamma = st.gamma;
        s.hue = st.hue;
        s.rotate = st.rotate;
        s.aspect = g->aspect;
        s.crop = g->crop;
        std::copy(g->eq, g->eq + 10, s.eq);
        s.eqPreset = g->eqPreset;
        g->videoSettings->put(st.path, s);
    }
    // ---- where it is (the TV's place while it plays there)
    if (g->resume && !st.idle && !st.path.empty() && now - g->lastResumeNote > 1000) {
        g->lastResumeNote = now;
        const bool tv = g->cast.active() && g->castPath == st.path && g->cast.duration > 0.0;
        if (tv) g->resume->update(st.path, g->cast.position, g->cast.duration);
        else if (st.duration > 0.0) g->resume->update(st.path, st.timePos, st.duration);
    }
    // the playlist's lengths and the line under each row: the playing one, as it goes
    if (!st.idle && st.duration > 0.0) {
        const bool tv = g->cast.active() && g->castPath == st.path && g->cast.duration > 0.0;
        if (g->durations) g->durations->set(st.path, st.duration);
        g->watched[st.path] = float(std::clamp((tv ? g->cast.position : st.timePos) / st.duration, 0.0, 1.0));
    }
}

// The next episode: in a video's last 10 seconds, a card offers the next one in the list
// ("Play Now", or "Cancel": this one stops at its end). Returns the card's place (empty: none).
void drawNextCard(ImDrawList* dl, const SDL_Rect& safe, float barTop, Uint64 now, ImVec2& ca, ImVec2& cb) {
    MpvPlayer& p = g->player;
    const PlayerState& st = p.state();
    ca = cb = ImVec2(0, 0);
    const bool hasNext = st.playlistPos >= 0 && st.playlistPos + 1 < int(st.playlist.size());
    if (st.idle || !hasNext || st.loopFile || g->nextCancelledFor == st.path || isSoundFile(st)) return;
    // (playing on the TV: the TV's clock)
    const bool tv = g->cast.active() && g->castPath == st.path && g->cast.duration > 0.0;
    const double dur = tv ? g->cast.duration : st.duration, pos = tv ? g->cast.position : st.timePos;
    const double left = dur - pos;
    if (!(dur > 90 && left > 0.3 && left <= 10.0)) return;
    const PlaylistEntry& ne = st.playlist[size_t(st.playlistPos + 1)];
    std::string name = ne.title.empty() ? fileName(ne.path) : ne.title;
    const size_t dot = name.find_last_of('.');
    if (ne.title.empty() && dot != std::string::npos && dot > 0) name.erase(dot);
    const float w = std::min(340.0f, safe.w - 32.0f), h = 118.0f;
    cb = ImVec2(safe.x + safe.w - 16.0f, barTop - 12.0f);
    ca = ImVec2(cb.x - w, cb.y - h);
    dl->AddRectFilled(ca, cb, IM_COL32(28, 28, 32, 235), 18.0f);
    dl->AddRect(ca, cb, kGlassRim, 18.0f, 0, 1.0f);
    dl->AddText(ImGui::GetFont(), 13.0f, ImVec2(ca.x + 16, ca.y + 12), kMuted,
                TF("Next episode in {} s", {std::to_string(int(std::ceil(left)))}).c_str());
    dl->AddText(ImGui::GetFont(), 16.0f, ImVec2(ca.x + 16, ca.y + 32), kWhite, fitText(name, 16.0f, w - 32.0f).c_str());
    const float bw = (w - 44.0f) * 0.5f;
    const ImVec2 pa(ca.x + 16, cb.y - 50), pb(pa.x + bw, cb.y - 14), xa(pb.x + 12, pa.y), xb(xa.x + bw, pb.y);
    dl->AddRectFilled(pa, pb, IM_COL32(255, 255, 255, 235), 18.0f);
    centeredText(dl, ImVec2((pa.x + pb.x) * 0.5f, (pa.y + pb.y) * 0.5f), IM_COL32(20, 20, 24, 255), T("Play Now"), 15.0f);
    pill(dl, xa, xb, 18.0f);
    centeredText(dl, ImVec2((xa.x + xb.x) * 0.5f, (xa.y + xb.y) * 0.5f), kWhite, T("Cancel"), 15.0f);
    if (tapped(pa, pb)) {
        std::fprintf(stderr, "[memory] next episode now%s\n", tv ? " (to the TV)" : "");
        if (tv) g->castFollow = true;
        p.playNext();
    }
    if (tapped(xa, xb)) {
        std::fprintf(stderr, "[memory] next episode cancelled: this one stops at its end\n");
        g->nextCancelledFor = st.path;
        p.setStopAtEnd(true);
    }
}

// The computer's next-episode card, on this phone too: while the home screen or the
// computer's page is up and the computer plays a video's last 10 seconds with one after it
// (the computer says so in its state). The same card as this phone's own; its buttons are the
// computer's ("nextnow", "nextcancel"). Returns where it goes (false: not shown).
bool nextUpCardAt(ImVec2 size, const SDL_Rect& safe, ImVec2& ca, ImVec2& cb) {
    (void)size;
    ca = cb = ImVec2(0, 0);
    bool shown = false;
    if (g->link && !g->homeWatch.empty() && g->panel == 0 && !g->cast.active() && g->player.state().idle) {
        const LinkState ls = g->link->state();
        const std::string what = g->homeWatch + "|" + ls.title;
        if (ls.ok && ls.nextUp.empty()) g->nextUpGone.clear();   // (the computer's card is gone too)
        if (ls.ok && !ls.closed && !ls.nextUp.empty() && ls.nextUpSecs >= 0 && ls.dur > 0 && g->nextUpGone != what) {
            const double pos = ls.pos + (ls.paused ? 0.0 : double(steadyMs() - ls.atMs) / 1000.0);
            const double left = ls.dur - pos;
            shown = left > 0.3 && left <= 10.5;
        }
        if (shown && !g->nextUpSince) {
            std::fprintf(stderr, "[link] the computer's next-episode card: %s in %d s\n", ls.nextUp.c_str(), ls.nextUpSecs);
            g->nextUpSince = SDL_GetTicks();
        }
    }
    if (!shown) {
        g->nextUpSince = 0;
        return false;
    }
    const float w = std::min(380.0f, safe.w - 32.0f), h = 118.0f;
    ca = ImVec2(safe.x + (safe.w - w) * 0.5f, safe.y + safe.h - 14.0f - h);
    cb = ImVec2(ca.x + w, ca.y + h);
    return true;
}

void drawNextUpCard(ImDrawList* dl, ImVec2 ca, ImVec2 cb, Uint64 now) {
    (void)now;
    const LinkState ls = g->link->state();
    const std::string id = g->homeWatch;
    const double pos = ls.pos + (ls.paused ? 0.0 : double(steadyMs() - ls.atMs) / 1000.0);
    const double left = std::clamp(ls.dur - pos, 0.0, 10.0);
    const float w = cb.x - ca.x;
    dl->AddRectFilled(ca, cb, IM_COL32(28, 28, 32, 245), 18.0f);
    dl->AddRect(ca, cb, kGlassRim, 18.0f, 0, 1.0f);
    dl->AddText(ImGui::GetFont(), 13.0f, ImVec2(ca.x + 16, ca.y + 12), kMuted,
                TF("Next episode in {} s", {std::to_string(std::max(1, int(std::ceil(left))))}).c_str());
    dl->AddText(ImGui::GetFont(), 16.0f, ImVec2(ca.x + 16, ca.y + 32), kWhite, fitText(ls.nextUp, 16.0f, w - 32.0f).c_str());
    // the seconds left as a thin line that runs out (as on the computer)
    const float fy = ca.y + 58.0f, frac = float(left / 10.0);
    dl->AddRectFilled(ImVec2(ca.x + 16, fy), ImVec2(cb.x - 16, fy + 2), IM_COL32(255, 255, 255, 30), 1.0f);
    dl->AddRectFilled(ImVec2(ca.x + 16, fy), ImVec2(ca.x + 16 + (w - 32) * frac, fy + 2), IM_COL32(46, 204, 194, 230), 1.0f);
    const float bw = (w - 44.0f) * 0.5f;
    const ImVec2 pa(ca.x + 16, cb.y - 48), pb(pa.x + bw, cb.y - 12), xa(pb.x + 12, pa.y), xb(xa.x + bw, pb.y);
    const ImGuiIO& io = ImGui::GetIO();
    const bool pDown = io.MouseDown[0] && inRect(io.MouseClickedPos[0], pa, pb);
    dl->AddRectFilled(pa, pb, IM_COL32(255, 255, 255, pDown ? 190 : 235), 18.0f);
    centeredText(dl, ImVec2((pa.x + pb.x) * 0.5f, (pa.y + pb.y) * 0.5f), IM_COL32(20, 20, 24, 255), T("Play Now"), 15.0f);
    pill(dl, xa, xb, 18.0f);
    centeredText(dl, ImVec2((xa.x + xb.x) * 0.5f, (xa.y + xb.y) * 0.5f), kWhite, T("Cancel"), 15.0f);
    const bool play = tapped(pa, pb), cancel = !play && tapped(xa, xb);
    if (play || cancel) {
        std::fprintf(stderr, "[link] the computer's next episode: %s, sent to it\n", play ? "Play Now" : "Cancel");
        g->link->command(id, play ? "nextnow" : "nextcancel", "");
        g->nextUpGone = id + "|" + ls.title;   // (hidden here at once; the computer's answer follows)
        g->nextUpSince = 0;
    }
}

// The TV's volume changed here (slider, pad, the phone's volume buttons): shown at once, sent
// to the TV (the module sends only the latest of quick changes)
void setTvVolume(double v, Uint64 now) {
    v = std::clamp(v, 0.0, 1.0);
    if (g->tvVolume >= 0.0 && std::fabs(v - g->tvVolume) < 0.004) return;
    g->tvVolume = v;
    g->tvVolumeSetAt = now;
    if (g->airplay) g->airplay->setVolume(v);
}

void speakerIcon(ImDrawList* dl, ImVec2 c, ImU32 col, int waves) {
    dl->AddRectFilled(ImVec2(c.x - 8, c.y - 3), ImVec2(c.x - 4, c.y + 3), col);
    dl->AddQuadFilled(ImVec2(c.x - 4, c.y - 3), ImVec2(c.x + 1, c.y - 7), ImVec2(c.x + 1, c.y + 7), ImVec2(c.x - 4, c.y + 3), col);
    for (int i = 0; i < waves; ++i) {
        dl->PathArcTo(ImVec2(c.x + 1, c.y), 5.0f + 4.0f * i, -0.9f, 0.9f, 8);
        dl->PathStroke(col, 0, 1.8f);
    }
}

void chevron(ImDrawList* dl, ImVec2 c, float dx, float dy, ImU32 col) {   // pointing along (dx, dy)
    const float s = 7.0f;
    const ImVec2 tip(c.x + dx * s, c.y + dy * s);
    dl->AddLine(ImVec2(c.x - dy * s, c.y + dx * s), tip, col, 2.0f);
    dl->AddLine(ImVec2(c.x + dy * s, c.y - dx * s), tip, col, 2.0f);
}

// ---------------------------------------------------------------- the control bar (as on the Mac)
// A floating bar at the bottom, as the desktop app has it:
//   row 1: playlist (and the volume, where there is room) | -10, play/pause, +10 | cast, settings
//   row 2: elapsed | seek bar | duration
// While casting it is the TV's remote: the TV's place and state, its volume; the cast button
// lists the TVs (and this phone, to stop), the settings button the TV's audio and subtitles.
const ImU32 kTurquoise = IM_COL32(46, 204, 194, 255);   // what is on (the Mac's active icons)
constexpr float kBarH = 92.0f;

void barRect(ImVec2 size, const SDL_Rect& safe, ImVec2& a, ImVec2& b) {
    (void)size;
    const float w = std::min(540.0f, float(safe.w) - 24.0f);
    a = ImVec2(safe.x + (safe.w - w) * 0.5f, safe.y + safe.h - kBarH - 8.0f);
    b = ImVec2(a.x + w, a.y + kBarH);
}

void skipIcon(ImDrawList* dl, ImVec2 c, float s, ImU32 col, bool forward) {   // two triangles (the Mac's)
    const float h = s * 0.32f, w = s * 0.42f, dir = forward ? 1.0f : -1.0f;
    for (int i = 0; i < 2; ++i) {
        const float x0 = c.x + dir * (i == 0 ? -w : 0.0f);
        dl->AddTriangleFilled(ImVec2(x0, c.y - h), ImVec2(x0, c.y + h), ImVec2(x0 + dir * w, c.y), col);
    }
}

void folderIcon(ImDrawList* dl, ImVec2 c, ImU32 col) {
    dl->PathLineTo(ImVec2(c.x - 10, c.y + 7));
    dl->PathLineTo(ImVec2(c.x - 10, c.y - 8));
    dl->PathLineTo(ImVec2(c.x - 3, c.y - 8));
    dl->PathLineTo(ImVec2(c.x, c.y - 5));
    dl->PathLineTo(ImVec2(c.x + 10, c.y - 5));
    dl->PathLineTo(ImVec2(c.x + 10, c.y + 7));
    dl->PathStroke(col, ImDrawFlags_Closed, 1.8f);
}

void gearIcon(ImDrawList* dl, ImVec2 c, float s, ImU32 col) {
    const float r = s * 0.36f, tooth = s * 0.13f;
    for (int i = 0; i < 8; ++i) {
        const float ang = i * 3.14159265f / 4.0f;
        const ImVec2 d(std::cos(ang), std::sin(ang));
        dl->AddLine(ImVec2(c.x + d.x * r, c.y + d.y * r), ImVec2(c.x + d.x * (r + tooth), c.y + d.y * (r + tooth)), col, 2.6f);
    }
    dl->AddCircle(c, r, col, 24, 2.0f);
    dl->AddCircle(c, r * 0.42f, col, 16, 1.6f);
}

void playlistIcon(ImDrawList* dl, ImVec2 c, float s, ImU32 col) {
    const float w = s * 0.5f;
    for (int i = 0; i < 3; ++i) {
        const float y = c.y - s * 0.28f + i * s * 0.28f;
        dl->AddCircleFilled(ImVec2(c.x - w + 1.5f, y), 1.6f, col);
        dl->AddLine(ImVec2(c.x - w + 5.5f, y), ImVec2(c.x + w, y), col, 1.7f);
    }
}

// Draws the bar and does what it is asked; `remote`: the TV's. Its place goes into a, b.
void drawControlBar(ImDrawList* dl, ImVec2 size, const SDL_Rect& safe, Uint64 now, bool remote, ImVec2& p0, ImVec2& p1) {
    ImGuiIO& io = ImGui::GetIO();
    MpvPlayer& p = g->player;
    const PlayerState& st = p.state();
    const CastStatus& c = g->cast;
    barRect(size, safe, p0, p1);
    dl->AddRectFilled(p0, p1, IM_COL32(20, 20, 25, 200), 16.0f);
    dl->AddRect(p0, p1, IM_COL32(255, 255, 255, 24), 16.0f, 0, 1.0f);

    const double timePos = remote ? c.position : st.timePos;
    const double duration = remote ? (c.duration > 0.0 ? c.duration : st.duration) : st.duration;
    const bool paused = remote ? !(c.phase == CastStatus::Phase::Playing || c.phase == CastStatus::Phase::Loading)
                               : (st.paused || st.ended);
    const float pad = 20.0f, row1 = p0.y + 32.0f, rowY = p0.y + 70.0f;
    auto hit = [&](ImVec2 ctr, float r) { return tapped(ImVec2(ctr.x - r, ctr.y - r), ImVec2(ctr.x + r, ctr.y + r)); };
    auto touchShade = [&](ImVec2 ctr, float r) {   // a soft circle under a finger
        if (io.MouseDown[0] && inRect(io.MouseClickedPos[0], ImVec2(ctr.x - r, ctr.y - r), ImVec2(ctr.x + r, ctr.y + r)))
            dl->AddCircleFilled(ctr, r, IM_COL32(255, 255, 255, 30), 32);
    };

    // ---- right: settings, cast
    const ImVec2 gearC(p1.x - pad - 10, row1), castC(gearC.x - 44, row1);
    touchShade(gearC, 20);
    const bool setOn = remote ? g->panel == 4 : g->panel == 2;
    gearIcon(dl, gearC, 18, setOn ? kTurquoise : kWhite);
    if (hit(gearC, 21)) openPanel(remote ? 4 : 2, now);
    touchShade(castC, 20);
    castIcon(dl, castC, remote || g->panel == 3 ? kTurquoise : kWhite, 20.0f);
    if (hit(castC, 21)) {
        if (g->airplay) g->airplay->refresh();
        openPanel(3, now);
    }

    // ---- transport in the middle (moves left when the bar is narrow)
    float midX = (p0.x + p1.x) * 0.5f;
    const float rightEdge = castC.x - 22;
    if (midX + 56 + 20 > rightEdge) midX = rightEdge - 56 - 20;
    const ImVec2 mid(midX, row1), backC(midX - 56, row1), fwdC(midX + 56, row1);
    touchShade(mid, 24);
    if (paused) playIcon(dl, ImVec2(mid.x + 1, mid.y), 24, kWhite);
    else pauseIcon(dl, mid, 24, kWhite);
    if (hit(mid, 24)) {
        if (remote) g->airplay->setPaused(!paused);
        else p.togglePause();
        showControls(now);
    }
    for (int i = 0; i < 2; ++i) {
        const ImVec2 bc = i == 0 ? backC : fwdC;
        touchShade(bc, 21);
        skipIcon(dl, bc, 22, kWhite, i == 1);
        if (hit(bc, 22)) {
            const double step = i == 0 ? -10.0 : 10.0;
            if (remote) g->airplay->seek(std::max(0.0, c.position + step));
            else p.seekRelative(step);
            showControls(now);
        }
    }

    // ---- "playing" bars (as in Control Center), between the transport and cast, when there is room
    if (const float bx = rightEdge - 14; bx - 12 > fwdC.x + 26) {
        const bool moving = !paused && (remote || (!st.waiting && !st.ended));
        const double t = ImGui::GetTime();
        const float w = 3.0f, gap = 2.5f, hMax = 16.0f, hMin = 3.0f;
        const float left = bx - (4 * w + 3 * gap) * 0.5f, base = row1 + hMax * 0.5f;
        static const float kSpeed[4] = {5.1f, 7.3f, 4.2f, 6.4f}, kPhase[4] = {0.0f, 1.7f, 3.1f, 4.6f};
        for (int i = 0; i < 4; ++i) {
            float k = 0.0f;
            if (moving)
                k = float(std::clamp(0.5 + 0.30 * std::sin(t * kSpeed[i] + kPhase[i]) +
                                         0.20 * std::sin(t * kSpeed[i] * 2.3 + kPhase[i] * 1.9), 0.0, 1.0));
            const float h = hMin + (hMax - hMin) * k, x = left + i * (w + gap);
            dl->AddRectFilled(ImVec2(x, base - h), ImVec2(x + w, base), IM_COL32(255, 255, 255, moving ? 215 : 100), w * 0.5f);
        }
    }

    // ---- left: the playlist, then the volume where there is room (the TV's while casting)
    const ImVec2 listC(p0.x + pad + 10, row1);
    touchShade(listC, 20);
    playlistIcon(dl, listC, 18, g->panel == 1 ? kTurquoise : kWhite);
    if (hit(listC, 21)) openPanel(1, now);
    // Files: this phone's, the computers', the network's (another one plays from there)
    const ImVec2 filesC(listC.x + 40, row1);
    if (!remote) {
        touchShade(filesC, 20);
        folderIcon(dl, filesC, g->panel == 7 ? kTurquoise : kWhite);
        if (hit(filesC, 21)) {
            g->filesComputer.clear();
            openPanel(7, now);
        }
    }
    const ImVec2 spk(remote ? listC.x + 40 : filesC.x + 40, row1);
    const float volX = spk.x + 22, volW = std::min(90.0f, backC.x - 30 - volX);
    if (volW >= 50) {
        speakerIcon(dl, ImVec2(spk.x + 3, spk.y), kWhite, 2);
        const double v = remote ? std::max(0.0, g->tvVolume) : (st.muted ? 0.0 : st.volume / 100.0);
        if (io.MouseClicked[0] && inRect(io.MouseClickedPos[0], ImVec2(volX - 10, row1 - 16), ImVec2(volX + volW + 10, row1 + 16)))
            g->volDrag = true;
        if (g->volDrag) {
            const float x = io.MousePos.x > -FLT_MAX * 0.5f ? io.MousePos.x : io.MouseClickedPos[0].x;
            const double nv = std::clamp((x - volX) / volW, 0.0f, 1.0f);
            if (remote) setTvVolume(nv, now);
            else p.setVolume(nv * 100.0);
            showControls(now);
            if (!io.MouseDown[0]) g->volDrag = false;
        }
        const float kx = volX + volW * float(std::clamp(v, 0.0, 1.0));
        dl->AddRectFilled(ImVec2(volX, row1 - 1.5f), ImVec2(volX + volW, row1 + 1.5f), IM_COL32(255, 255, 255, 70), 1.5f);
        dl->AddRectFilled(ImVec2(volX, row1 - 1.5f), ImVec2(kx, row1 + 1.5f), kWhite, 1.5f);
        dl->AddCircleFilled(ImVec2(kx, row1), g->volDrag ? 8.0f : 5.5f, kWhite, 20);
    }

    // ---- row 2: elapsed | seek bar | duration
    bool& scrubbing = remote ? g->castScrubbing : g->scrubbing;
    double& scrubTime = remote ? g->castScrubTime : g->scrubTime;
    const float labelW = 56.0f;
    const float trackA = p0.x + pad + labelW, trackB = p1.x - pad - labelW;
    if (io.MouseClicked[0] && duration > 0.0 && inRect(io.MouseClickedPos[0], ImVec2(trackA - 14, rowY - 16), ImVec2(trackB + 14, p1.y)))
        scrubbing = true;
    if (scrubbing) {
        const float x = io.MousePos.x > -FLT_MAX * 0.5f ? io.MousePos.x : io.MouseClickedPos[0].x;
        scrubTime = duration * std::clamp((x - trackA) / (trackB - trackA), 0.0f, 1.0f);
        showControls(now);
        if (!io.MouseDown[0]) {
            if (remote) {
                g->airplay->seek(scrubTime);
            } else {
                p.seekAbsolute(scrubTime, true);
                p.noteTimePos(scrubTime);   // no jump back to the old place until mpv reports
            }
            scrubbing = false;
        }
    }
    const double shown = scrubbing ? scrubTime : remote && g->padTouch == 2 ? g->padSeekTo : timePos;
    const float frac = duration > 0.0 ? float(std::clamp(shown / duration, 0.0, 1.0)) : 0.0f;
    const float kx = trackA + (trackB - trackA) * frac;
    dl->AddRectFilled(ImVec2(trackA, rowY - 2.0f), ImVec2(trackB, rowY + 2.0f), IM_COL32(255, 255, 255, 70), 2.0f);
    dl->AddRectFilled(ImVec2(trackA, rowY - 2.0f), ImVec2(kx, rowY + 2.0f), kWhite, 2.0f);
    if (duration > 0.0)   // the chapters: small gaps where each one starts
        for (const Chapter& ch : st.chapters)
            if (ch.time > 1.0 && ch.time < duration) {
                const float cx = trackA + (trackB - trackA) * float(ch.time / duration);
                dl->AddRectFilled(ImVec2(cx - 1.0f, rowY - 3.0f), ImVec2(cx + 1.0f, rowY + 3.0f), IM_COL32(20, 20, 25, 255));
            }
    dl->AddCircleFilled(ImVec2(kx, rowY), scrubbing ? 10.0f : 6.5f, kWhite, 24);
    centeredText(dl, ImVec2(p0.x + pad + labelW * 0.5f - 4, rowY), kWhite, fmtTime(shown).c_str(), 13.0f);
    centeredText(dl, ImVec2(p1.x - pad - labelW * 0.5f + 4, rowY), kWhite, fmtTime(duration).c_str(), 13.0f);
    if (scrubbing) drawThumb(dl, safe, kx, p0.y + 4.0f, scrubTime);
}

// The phone becomes the TV's remote while casting: what plays where, a touch pad (a tap
// pauses/plays, sideways seeks, up/down the volume), play/pause and ±10 s, the TV's volume,
// audio/subtitles, Stop and the TV's place.
void drawCastScreen(ImDrawList* dl, ImVec2 size, const SDL_Rect& safe, Uint64 now) {
    ImGuiIO& io = ImGui::GetIO();
    const CastStatus& c = g->cast;
    const PlayerState& st = g->player.state();
    dl->AddRectFilled(ImVec2(0, 0), size, IM_COL32(14, 16, 20, 255));
    const bool sideways = size.x > size.y;
    const float midX = safe.x + safe.w * 0.5f;

    // the audio/subtitle panel over it: a tap beside it closes it, the buttons under it rest
    const bool panelOpen = g->panel == 1 || g->panel == 3 || g->panel == 4 || g->panel == 5;
    if (panelOpen) {
        ImVec2 pa, pb;
        panelRect(size, safe, pa, pb);
        if (io.MouseReleased[0] && io.MouseDragMaxDistanceSqr[0] < 20.0f * 20.0f && !inRect(io.MouseClickedPos[0], pa, pb))
            g->panel = 0;
    }
    auto press = [&](ImVec2 a, ImVec2 b) { return !panelOpen && tapped(a, b); };

    // the TV's volume as shown: the TV's report, unless it was just changed here
    if (c.volume >= 0.0 && !g->volDrag && g->padTouch != 3 && now > g->tvVolumeSetAt + 1500) g->tvVolume = c.volume;
    if (g->tvVolume < 0.0) g->tvVolume = [AVAudioSession sharedInstance].outputVolume;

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
    const char* protocol = isGoogleCast(c.deviceId) ? "Google Cast" : "AirPlay";
    const std::string title = st.title.empty() ? fileName(st.path) : st.title;
    const double dur = c.duration > 0.0 ? c.duration : st.duration;
    const bool playing = c.phase == CastStatus::Phase::Playing || c.phase == CastStatus::Phase::Loading;

    // ---- where everything goes: the control bar at the bottom (the TV's remote), the TV's
    // volume over it, the touch pad above
    ImVec2 barA, barB;
    barRect(size, safe, barA, barB);
    ImVec2 padA, padB, volA, volB;
    if (!sideways) {
        volA = ImVec2(barA.x, barA.y - 12.0f - 44.0f);
        volB = ImVec2(barB.x, barA.y - 12.0f);
        // the info on top: the cast sign, the film, where it plays
        castIcon(dl, ImVec2(midX, safe.y + 34.0f), IM_COL32(255, 255, 255, 200), 40.0f);
        centeredText(dl, ImVec2(midX, safe.y + 76.0f), kWhite, fitText(title, 18.0f, safe.w - 40.0f).c_str(), 18.0f);
        const std::string where = line + "  ·  " + protocol;
        centeredText(dl, ImVec2(midX, safe.y + 100.0f), kMuted, fitText(where, 14.0f, safe.w - 40.0f).c_str(), 14.0f);
        float top = safe.y + 120.0f;
        if (!c.notice.empty()) {
            centeredText(dl, ImVec2(midX, top + 4.0f), kMuted, fitText(T(c.notice.c_str()), 13.0f, safe.w - 40.0f).c_str(), 13.0f);
            top += 20.0f;
        }
        padA = ImVec2(barA.x, top + 8.0f);
        padB = ImVec2(barB.x, volA.y - 16.0f);
    } else {
        // (right of the "x")
        const float tx = std::max(barA.x + 4.0f, safe.x + 64.0f);
        dl->AddText(ImGui::GetFont(), 18.0f, ImVec2(tx, safe.y + 12.0f), kWhite,
                    fitText(title, 18.0f, barB.x - tx - 4.0f).c_str());
        const std::string where = line + "  ·  " + protocol + (c.notice.empty() ? "" : "  ·  " + std::string(T(c.notice.c_str())));
        dl->AddText(ImGui::GetFont(), 14.0f, ImVec2(tx, safe.y + 36.0f), kMuted,
                    fitText(where, 14.0f, barB.x - tx - 4.0f).c_str());
        const float top = safe.y + 70.0f, bottom = barA.y - 12.0f;
        // (the bar has the TV's volume here: the pad takes the whole width)
        padA = ImVec2(barA.x, top);
        padB = ImVec2(barB.x, bottom);
        volA = volB = ImVec2(0, 0);
    }

    // ---- the "x" at the top left, as over a film playing here: the TV stops, home screen
    {
        const ImVec2 closeC(safe.x + 30.0f, safe.y + 22.0f), closeA(closeC.x - 26, closeC.y - 22), closeB(closeC.x + 26, closeC.y + 24);
        const bool down = !panelOpen && io.MouseDown[0] && inRect(io.MouseClickedPos[0], closeA, closeB);
        dl->AddCircleFilled(closeC, 17.0f, down ? IM_COL32(255, 255, 255, 70) : IM_COL32(255, 255, 255, 22), 32);
        dl->AddLine(ImVec2(closeC.x - 6, closeC.y - 6), ImVec2(closeC.x + 6, closeC.y + 6), kWhite, 2.2f);
        dl->AddLine(ImVec2(closeC.x - 6, closeC.y + 6), ImVec2(closeC.x + 6, closeC.y - 6), kWhite, 2.2f);
        if (press(closeA, closeB)) {
            closeCast();
            return;
        }
    }

    // ---- the touch pad
    const bool hasPad = padB.y - padA.y > 90.0f;
    if (hasPad) {
        const float padW = padB.x - padA.x, padH = padB.y - padA.y;
        const bool onCard = g->nextCardB.x > 0.0f && inRect(io.MouseClickedPos[0], g->nextCardA, g->nextCardB);
        if (io.MouseClicked[0] && !panelOpen && !onCard && inRect(io.MouseClickedPos[0], padA, padB)) {
            g->padTouch = 1;
            g->padStartPos = c.position;
            g->padStartVol = g->tvVolume;
        }
        if (g->padTouch) {
            const ImVec2 cur = io.MousePos.x > -FLT_MAX * 0.5f ? io.MousePos : io.MouseClickedPos[0];
            const float dx = cur.x - io.MouseClickedPos[0].x, dy = cur.y - io.MouseClickedPos[0].y;
            if (g->padTouch == 1 && dx * dx + dy * dy > 14.0f * 14.0f) g->padTouch = std::fabs(dx) > std::fabs(dy) ? 2 : 3;
            if (g->padTouch == 2) {
                // a short move is a few seconds, the whole pad about 11 minutes
                const double x = std::clamp(double(dx / padW), -1.0, 1.0);
                g->padSeekTo = std::clamp(g->padStartPos + 600.0 * x * std::fabs(x) + 60.0 * x, 0.0, dur > 0.0 ? dur : 1e9);
            } else if (g->padTouch == 3) {
                setTvVolume(g->padStartVol - dy / padH * 1.2, now);   // up: louder
            }
            if (!io.MouseDown[0]) {
                if (g->padTouch == 1 && c.active()) {
                    std::fprintf(stderr, "[remote] pad tap: %s\n", playing ? "pause" : "play");
                    g->airplay->setPaused(playing);
                } else if (g->padTouch == 2) {
                    std::fprintf(stderr, "[remote] pad seek %.1f -> %.1f s\n", g->padStartPos, g->padSeekTo);
                    g->airplay->seek(g->padSeekTo);
                }
                g->padTouch = 0;
            }
        }
        dl->AddRectFilled(padA, padB, IM_COL32(255, 255, 255, g->padTouch ? 26 : 14), 24.0f);
        dl->AddRect(padA, padB, kGlassRim, 24.0f, 0, 1.0f);
        const ImVec2 pm((padA.x + padB.x) * 0.5f, (padA.y + padB.y) * 0.5f);
        const ImU32 hint = IM_COL32(255, 255, 255, 70);
        if (g->padTouch == 2) {
            const double off = g->padSeekTo - g->padStartPos;
            const std::string jump = (off < 0 ? "-" : "+") + fmtTime(std::fabs(off));
            unsigned tex = 0;
            int tw = 0, th = 0;
            if (padH > 200.0f && g->thumbs.get(g->padSeekTo, tex, tw, th)) {   // the picture there, under the jump
                const float dw = std::min(padW - 60.0f, 220.0f), dh = dw * float(th) / float(tw);
                const ImVec2 ia(pm.x - dw * 0.5f, pm.y - dh * 0.5f + 10.0f), ib(pm.x + dw * 0.5f, ia.y + dh);
                dl->AddImageRounded(ImTextureRef((ImTextureID)(intptr_t)tex), ia, ib, ImVec2(0, 0), ImVec2(1, 1), IM_COL32_WHITE, 10.0f);
                centeredText(dl, ImVec2(pm.x, ia.y - 22.0f), kWhite, jump.c_str(), 26.0f);
                centeredText(dl, ImVec2(pm.x, ib.y + 14.0f), kMuted, fmtTime(g->padSeekTo).c_str(), 15.0f);
            } else {
                centeredText(dl, ImVec2(pm.x, pm.y - 12.0f), kWhite, jump.c_str(), 34.0f);
                centeredText(dl, ImVec2(pm.x, pm.y + 22.0f), kMuted, fmtTime(g->padSeekTo).c_str(), 16.0f);
            }
        } else if (g->padTouch == 3) {
            const float bw = std::min(220.0f, padW - 60.0f);
            speakerIcon(dl, ImVec2(pm.x - bw * 0.5f - 4.0f, pm.y + 18.0f), kWhite, 2);
            const ImVec2 ta(pm.x - bw * 0.5f + 14.0f, pm.y + 15.0f), tb(pm.x + bw * 0.5f, pm.y + 21.0f);
            dl->AddRectFilled(ta, tb, IM_COL32(255, 255, 255, 60), 3.0f);
            dl->AddRectFilled(ta, ImVec2(ta.x + (tb.x - ta.x) * float(g->tvVolume), tb.y), kWhite, 3.0f);
            centeredText(dl, ImVec2(pm.x, pm.y - 16.0f), kWhite, std::to_string(int(g->tvVolume * 100.0 + 0.5)).c_str(), 34.0f);
        } else {
            // what the pad does, faintly: tap in the middle, sideways to seek, up/down for the volume
            if (playing) pauseIcon(dl, pm, 22.0f, hint);
            else playIcon(dl, ImVec2(pm.x + 2, pm.y), 24.0f, hint);
            chevron(dl, ImVec2(padA.x + 22.0f, pm.y), -1, 0, hint);
            chevron(dl, ImVec2(padB.x - 22.0f, pm.y), 1, 0, hint);
            if (padH > 150.0f) {
                speakerIcon(dl, ImVec2(pm.x - 1.0f, padA.y + 26.0f), hint, 2);
                chevron(dl, ImVec2(pm.x, padA.y + 46.0f), 0, -1, hint);
                chevron(dl, ImVec2(pm.x, padB.y - 22.0f), 0, 1, hint);
            }
        }
    }

    // ---- the TV's volume: - and + step it, the slider sets it (upright: the bar has no room for it)
    if (!sideways) {
        pill(dl, volA, volB, (volB.y - volA.y) * 0.5f);
        const float vy = (volA.y + volB.y) * 0.5f;
        const ImVec2 lessC(volA.x + 26.0f, vy), moreC(volB.x - 28.0f, vy);
        speakerIcon(dl, lessC, kWhite, 0);
        speakerIcon(dl, moreC, kWhite, 2);
        const float ta = volA.x + 50.0f, tb = volB.x - 54.0f;
        if (io.MouseClicked[0] && !panelOpen && inRect(io.MouseClickedPos[0], ImVec2(ta - 10, volA.y), ImVec2(tb + 10, volB.y)))
            g->volDrag = true;
        if (g->volDrag) {
            const float x = io.MousePos.x > -FLT_MAX * 0.5f ? io.MousePos.x : io.MouseClickedPos[0].x;
            setTvVolume((x - ta) / (tb - ta), now);
            if (!io.MouseDown[0]) g->volDrag = false;
        }
        if (press(ImVec2(lessC.x - 22, volA.y), ImVec2(lessC.x + 18, volB.y))) setTvVolume(g->tvVolume - 0.0625, now);
        if (press(ImVec2(moreC.x - 18, volA.y), ImVec2(moreC.x + 24, volB.y))) setTvVolume(g->tvVolume + 0.0625, now);
        const float kx = ta + (tb - ta) * float(std::clamp(g->tvVolume, 0.0, 1.0));
        dl->AddRectFilled(ImVec2(ta, vy - 2.5f), ImVec2(tb, vy + 2.5f), IM_COL32(255, 255, 255, 80), 2.5f);
        dl->AddRectFilled(ImVec2(ta, vy - 2.5f), ImVec2(kx, vy + 2.5f), kWhite, 2.5f);
        dl->AddCircleFilled(ImVec2(kx, vy), g->volDrag ? 11.0f : 8.0f, kWhite, 24);
    }

    // ---- the control bar: the TV's remote
    if (!panelOpen) drawControlBar(dl, size, safe, now, true, barA, barB);
    // the next video, in the TV's last 10 seconds: it goes to the TV too (or this one stops there)
    if (!panelOpen) drawNextCard(dl, safe, volB.y > 0.0f ? volA.y : barA.y, now, g->nextCardA, g->nextCardB);
    else g->nextCardA = g->nextCardB = ImVec2(0, 0);

    if (panelOpen && g->panel != 0) {   // the screen under it dims, so only the panel reads
        dl->AddRectFilled(ImVec2(0, 0), size, IM_COL32(0, 0, 0, 150));
        drawPanel(dl, size, safe, now);
    }
}

// Fill the screen (the picture cut at its edges) or show all of it.
void setFill(bool fill, Uint64 now) {
    g->fill = fill;
    g->player.setPropertyString("panscan", fill ? "1.0" : "0.0");
    g->flash = fill ? T("Fill Screen") : T("Fit to Screen");
    g->flashUntil = now + 900;
    g->lastTapX = -1.0f;   // (the note in the middle)
    std::fprintf(stderr, "[player] pinched: %s\n", fill ? "fill the screen" : "all of the picture");
}

}  // namespace

// ---------------------------------------------------------------- lock screen and Control Center

void hapticTick() {
    static UISelectionFeedbackGenerator* gen = [UISelectionFeedbackGenerator new];
    [gen selectionChanged];
    [gen prepare];
}

// The film's name, length and place on the lock screen ("Now Playing"), and its buttons:
// play/pause, 10 s back/forward and dragging the place. iOS moves the time on by itself from
// the rate, so it is sent when something changes and every few seconds.
// While casting the same buttons drive the TV: the phone is its remote, on the lock screen too.
static bool castOn(CastStatus* out = nullptr) {
    if (!g || !g->airplay) return false;
    const CastStatus c = g->airplay->status();
    if (out) *out = c;
    return c.active();
}

static void setupRemoteCommands() {
    [[UIApplication sharedApplication] beginReceivingRemoteControlEvents];
    MPRemoteCommandCenter* cc = [MPRemoteCommandCenter sharedCommandCenter];
    [cc.playCommand addTargetWithHandler:^MPRemoteCommandHandlerStatus(MPRemoteCommandEvent*) {
        if (castOn()) g->airplay->setPaused(false);
        else g->player.setPause(false);
        return MPRemoteCommandHandlerStatusSuccess;
    }];
    [cc.pauseCommand addTargetWithHandler:^MPRemoteCommandHandlerStatus(MPRemoteCommandEvent*) {
        if (castOn()) g->airplay->setPaused(true);
        else g->player.setPause(true);
        return MPRemoteCommandHandlerStatusSuccess;
    }];
    [cc.togglePlayPauseCommand addTargetWithHandler:^MPRemoteCommandHandlerStatus(MPRemoteCommandEvent*) {
        CastStatus c;
        if (castOn(&c)) g->airplay->setPaused(c.playing());
        else g->player.togglePause();
        return MPRemoteCommandHandlerStatusSuccess;
    }];
    cc.skipForwardCommand.preferredIntervals = @[ @10 ];
    cc.skipBackwardCommand.preferredIntervals = @[ @10 ];
    [cc.skipForwardCommand addTargetWithHandler:^MPRemoteCommandHandlerStatus(MPRemoteCommandEvent*) {
        CastStatus c;
        if (castOn(&c)) g->airplay->seek(c.position + 10.0);
        else g->player.seekRelative(10.0);
        return MPRemoteCommandHandlerStatusSuccess;
    }];
    [cc.skipBackwardCommand addTargetWithHandler:^MPRemoteCommandHandlerStatus(MPRemoteCommandEvent*) {
        CastStatus c;
        if (castOn(&c)) g->airplay->seek(std::max(0.0, c.position - 10.0));
        else g->player.seekRelative(-10.0);
        return MPRemoteCommandHandlerStatusSuccess;
    }];
    [cc.changePlaybackPositionCommand addTargetWithHandler:^MPRemoteCommandHandlerStatus(MPRemoteCommandEvent* e) {
        const double t = ((MPChangePlaybackPositionCommandEvent*)e).positionTime;
        if (castOn()) {
            g->airplay->seek(t);
        } else {
            g->player.seekAbsolute(t, true);
            g->player.noteTimePos(t);
        }
        return MPRemoteCommandHandlerStatusSuccess;
    }];
    // the playlist's next / previous (headphones' double and triple press, CarPlay, the
    // Watch); turned on only while there is a list (updateNowPlaying)
    [cc.nextTrackCommand addTargetWithHandler:^MPRemoteCommandHandlerStatus(MPRemoteCommandEvent*) {
        if (castOn()) g->castFollow = true;   // (it goes on to the TV)
        return g->player.playNext() ? MPRemoteCommandHandlerStatusSuccess : MPRemoteCommandHandlerStatusNoSuchContent;
    }];
    [cc.previousTrackCommand addTargetWithHandler:^MPRemoteCommandHandlerStatus(MPRemoteCommandEvent*) {
        const PlayerState& st = g->player.state();
        CastStatus c;
        const double pos = castOn(&c) ? c.position : st.timePos;
        if (pos > 5.0 || st.playlistPos <= 0) {   // (well into it: back to its start first)
            if (castOn()) g->airplay->seek(0.0);
            else g->player.seekAbsolute(0.0, true);
        } else {
            if (castOn()) g->castFollow = true;
            g->player.playIndex(st.playlistPos - 1);
        }
        return MPRemoteCommandHandlerStatusSuccess;
    }];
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
    // casting: the TV's place and state (the film here waits)
    CastStatus c;
    const bool cast = castOn(&c);
    {
        MPRemoteCommandCenter* cc = [MPRemoteCommandCenter sharedCommandCenter];
        const bool list = st.playlist.size() > 1;
        if (cc.nextTrackCommand.enabled != list) {
            cc.nextTrackCommand.enabled = list;
            cc.previousTrackCommand.enabled = list;
        }
    }
    const double duration = cast && c.duration > 0.0 ? c.duration : st.duration;
    const double position = cast ? c.position : st.timePos;
    const double rate = cast ? (c.phase == CastStatus::Phase::Playing ? 1.0 : 0.0) : (st.paused ? 0.0 : st.speed);
    char key[96];
    std::snprintf(key, sizeof key, "|%d|%.0f|%.2f|%llu|%s", cast ? 1 : 0, duration, rate,
                  (unsigned long long)g->artworkSerial, cast ? c.deviceName.c_str() : "");
    const std::string k = title + key;
    // (a seek on the TV moves the place without changing the key: sent every few seconds anyway)
    if (k == g->nowPlayingKey && now < g->nowPlayingAt + (cast ? 2000 : 5000)) return;
    g->nowPlayingKey = k;
    g->nowPlayingAt = now;
    NSMutableDictionary* info = [@{
        MPMediaItemPropertyTitle : [NSString stringWithUTF8String:title.c_str()] ?: @"",
        MPMediaItemPropertyPlaybackDuration : @(duration),
        MPNowPlayingInfoPropertyElapsedPlaybackTime : @(position),
        MPNowPlayingInfoPropertyPlaybackRate : @(rate),
        MPNowPlayingInfoPropertyDefaultPlaybackRate : @1.0,
        MPNowPlayingInfoPropertyMediaType : @(MPNowPlayingInfoMediaTypeVideo),
    } mutableCopy];
    if (cast) info[MPMediaItemPropertyArtist] = [NSString stringWithUTF8String:c.deviceName.c_str()] ?: @"";
    else if (isSoundFile(st)) {
        const std::string artist = g->player.propertyString("metadata/by-key/artist");
        const std::string album = g->player.propertyString("metadata/by-key/album");
        if (!artist.empty()) info[MPMediaItemPropertyArtist] = [NSString stringWithUTF8String:artist.c_str()] ?: @"";
        if (!album.empty()) info[MPMediaItemPropertyAlbumTitle] = [NSString stringWithUTF8String:album.c_str()] ?: @"";
        info[MPNowPlayingInfoPropertyMediaType] = @(MPNowPlayingInfoMediaTypeAudio);
    }
    if (!g->artwork.empty()) {   // the cover / poster
        UIImage* image = [UIImage imageWithData:[NSData dataWithBytes:g->artwork.data() length:g->artwork.size()]];
        if (image)
            info[MPMediaItemPropertyArtwork] = [[MPMediaItemArtwork alloc] initWithBoundsSize:image.size
                                                                               requestHandler:^UIImage*(CGSize) { return image; }];
    }
    center.nowPlayingInfo = info;
}

// ---------------------------------------------------------------- staying awake while casting
// The TV reads the film from this app (its own small web server), and iOS stops an app in the
// background that plays nothing. While casting a silent sound plays here, as cast apps do,
// so the TV keeps getting the film with the phone locked, and the lock screen stays its remote.
static AVAudioPlayer* g_silence = nil;
static NSTimer* g_castTimer = nil;

static void castKeepAlive(bool on) {
    if (on == (g_silence != nil)) return;
    if (!on) {
        [g_silence stop];
        g_silence = nil;
        std::fprintf(stderr, "[remote] casting over: the silent sound stops\n");
        return;
    }
    // one second of silence, 8 kHz mono 16 bit, as a WAV in memory
    const uint32_t samples = 8000, dataBytes = samples * 2;
    NSMutableData* wav = [NSMutableData dataWithLength:44 + dataBytes];
    uint8_t* w = static_cast<uint8_t*>(wav.mutableBytes);
    auto put32 = [](uint8_t* p, uint32_t v) { p[0] = v; p[1] = v >> 8; p[2] = v >> 16; p[3] = v >> 24; };
    auto put16 = [](uint8_t* p, uint16_t v) { p[0] = v; p[1] = v >> 8; };
    std::memcpy(w, "RIFF", 4); put32(w + 4, 36 + dataBytes); std::memcpy(w + 8, "WAVEfmt ", 8);
    put32(w + 16, 16); put16(w + 20, 1); put16(w + 22, 1); put32(w + 24, 8000); put32(w + 28, 16000);
    put16(w + 32, 2); put16(w + 34, 16); std::memcpy(w + 36, "data", 4); put32(w + 40, dataBytes);
    NSError* err = nil;
    [[AVAudioSession sharedInstance] setActive:YES error:&err];
    g_silence = [[AVAudioPlayer alloc] initWithData:wav error:&err];
    if (!g_silence) {
        std::fprintf(stderr, "[remote] silent sound: %s\n", err.localizedDescription.UTF8String);
        return;
    }
    g_silence.numberOfLoops = -1;
    g_silence.volume = 0.0f;
    const bool ok = [g_silence play];
    std::fprintf(stderr, "[remote] casting: a silent sound keeps the app running in the background (%s)\n",
                 ok ? "playing" : "didn't start");
}

// every second, also in the background (the frame loop stops there): the lock screen follows
// the TV, and the silent sound stops when casting is over
static void castTimerTick() {
    const bool on = castOn();
    castKeepAlive(on);
    if (on || g->background) updateNowPlaying(SDL_GetTicks());
}

// The phone's volume buttons while casting: the TV's volume moves by as much as the phone's
@interface TolgaVolumeWatch : NSObject
@end
@implementation TolgaVolumeWatch
- (void)observeValueForKeyPath:(NSString*)keyPath ofObject:(id)object change:(NSDictionary*)change context:(void*)ctx {
    const double was = [change[NSKeyValueChangeOldKey] doubleValue], now = [change[NSKeyValueChangeNewKey] doubleValue];
    dispatch_async(dispatch_get_main_queue(), ^{
        CastStatus c;
        if (!castOn(&c)) return;
        const double base = g->tvVolume >= 0.0 ? g->tvVolume : c.volume >= 0.0 ? c.volume : was;
        // (at the phone's own top or bottom the buttons move nothing; the slider still does)
        const double step = now - was;
        if (std::fabs(step) < 0.001) return;
        std::fprintf(stderr, "[remote] volume button %+.3f -> TV %.2f\n", step, std::clamp(base + step, 0.0, 1.0));
        setTvVolume(base + step, SDL_GetTicks());
    });
}
@end
static TolgaVolumeWatch* g_volumeWatch = nil;

// ---------------------------------------------------------------- SDL's app callbacks
// ---------------------------------------------------------------- start-up timing
// "[start]" lines: how long each step of opening the app takes, and how long iOS took before
// the app's own code ran (loading the libraries); the first frames are timed too.
// They go to the system's log too (subsystem app.tolga.player, category start), so a start
// without Xcode can be read: Console on the Mac, the iPhone picked, "subsystem:app.tolga.player".
static Uint64 g_startNs = 0, g_stepNs = 0;
static int g_framesTimed = 0;
static double g_beforeCodeMs = -1.0;   // iOS's part: the process started -> the app's code
static os_log_t startLog() {
    static os_log_t log = os_log_create("app.tolga.player", "start");
    return log;
}
static bool debuggerAttached();
static void startLine(const char* line) {
    std::fprintf(stderr, "%s\n", line);
    // (Xcode's console shows the system log too: there it would be each line twice)
    static const bool xcode = debuggerAttached();
    if (!xcode) os_log(startLog(), "%{public}s", line);
}
static void startStep(const char* what) {
    const Uint64 now = SDL_GetTicksNS();
    char line[256];
    std::snprintf(line, sizeof line, "[start] %7.1f ms  (+%6.1f ms)  %s", (now - g_startNs) / 1e6, (now - g_stepNs) / 1e6, what);
    startLine(line);
    g_stepNs = SDL_GetTicksNS();
}
static bool debuggerAttached() {   // (run from Xcode: iOS loads the app far slower then)
    kinfo_proc info{};
    size_t size = sizeof info;
    int mib[4] = {CTL_KERN, KERN_PROC, KERN_PROC_PID, getpid()};
    return sysctl(mib, 4, &info, &size, nullptr, 0) == 0 && (info.kp_proc.p_flag & P_TRACED) != 0;
}
// Whether this build of the app runs for the first time (iOS prepares its libraries then: a
// slower start), from a note of the last build that ran in Library/Caches
static bool firstRunOfThisBuild() {
    NSString* exe = [[NSBundle mainBundle] executablePath];
    NSDictionary* attrs = exe ? [[NSFileManager defaultManager] attributesOfItemAtPath:exe error:nil] : nil;
    NSDate* built = attrs[NSFileModificationDate];
    const long long stamp = built ? (long long)[built timeIntervalSince1970] : 0;
    NSString* caches = NSSearchPathForDirectoriesInDomains(NSCachesDirectory, NSUserDomainMask, YES).firstObject;
    NSString* note = [caches stringByAppendingPathComponent:@"last-build-run.txt"];
    NSString* was = [NSString stringWithContentsOfFile:note encoding:NSUTF8StringEncoding error:nil];
    NSString* now = [NSString stringWithFormat:@"%lld %s", stamp, TOLGA_VERSION];
    if (was && [was isEqualToString:now]) return false;
    [now writeToFile:note atomically:YES encoding:NSUTF8StringEncoding error:nil];
    return true;
}
static double msSinceProcessStart() {   // the process's start, as the kernel noted it
    kinfo_proc info{};
    size_t size = sizeof info;
    int mib[4] = {CTL_KERN, KERN_PROC, KERN_PROC_PID, getpid()};
    if (sysctl(mib, 4, &info, &size, nullptr, 0) != 0) return -1;
    timeval now{};
    gettimeofday(&now, nullptr);
    const timeval st = info.kp_proc.p_starttime;
    return (now.tv_sec - st.tv_sec) * 1000.0 + (now.tv_usec - st.tv_usec) / 1000.0;
}

SDL_AppResult SDL_AppInit(void** appstate, int argc, char* argv[]) {
    g_startNs = g_stepNs = SDL_GetTicksNS();
    g_beforeCodeMs = msSinceProcessStart();
    {
        // (iOS may start an app ahead of time, "prewarming" it, and only open it when it is
        // tapped: then the time before the app's code also holds the time it waited)
        const char* prewarm = std::getenv("ActivePrewarm");
        char line[320];
        std::snprintf(line, sizeof line,
                      "[start] the app's code begins %.0f ms after the process started (iOS loading the app and its libraries)"
                      "; Xcode's debugger: %s; this build's first run: %s; started ahead of time by iOS: %s",
                      g_beforeCodeMs, debuggerAttached() ? "attached (slower)" : "no", firstRunOfThisBuild() ? "yes (slower)" : "no",
                      prewarm && std::strcmp(prewarm, "1") == 0 ? "yes" : "no");
        startLine(line);
    }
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
    // TOLGA_IO_BUFFER=0.1 (seconds): how much sound iOS asks for at a time, to compare in
    // Instruments what it costs audiomxd (a bigger piece: it wakes up less often)
    if (const char* io = std::getenv("TOLGA_IO_BUFFER"); io && *io) {
        NSError* ioErr = nil;
        [session setPreferredIOBufferDuration:std::atof(io) error:&ioErr];
        std::fprintf(stderr, "[ios] sound in pieces of %s s asked%s\n", io, ioErr ? " (refused)" : "");
    }
    [session setActive:YES error:&err];
    if (err) std::fprintf(stderr, "[ios] audio session: %s\n", err.localizedDescription.UTF8String);
    startStep("SDL, audio session");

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
    startStep("window, OpenGL ES context");
    std::fprintf(stderr, "[ios] GL: %s / %s / GLSL %s\n", (const char*)glGetString(GL_VERSION),
                 (const char*)glGetString(GL_RENDERER), (const char*)glGetString(GL_SHADING_LANGUAGE_VERSION));

    i18n::init();
    // always the phone's language (iOS's own Settings > Tolga > Language can set another one
    // for this app); a choice kept from an earlier build that had one is dropped
    if (!i18n::choice().empty()) i18n::choose("");
    startStep("languages");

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
    if (!font) {   // (not at those paths, e.g. in the simulator: the system's UI font, where CoreText says it is)
        CTFontRef ui = CTFontCreateUIFontForLanguage(kCTFontUIFontSystem, 17.0, nullptr);
        if (ui) {
            NSURL* url = (__bridge_transfer NSURL*)CTFontCopyAttribute(ui, kCTFontURLAttribute);
            CFRelease(ui);
            if (url.path) {
                font = io.Fonts->AddFontFromFileTTF(url.path.UTF8String, 17.0f) != nullptr;
                std::fprintf(stderr, "[ios] font %s (CoreText's UI font): %s\n", url.path.UTF8String, font ? "loaded" : "failed");
            } else {
                std::fprintf(stderr, "[ios] font: CoreText's UI font has no file\n");
            }
        }
    }
    if (!font) {   // ImGui's own, at an explicit size (the letters merged below need one: ImGui stops otherwise)
        ImFontConfig own;
        own.SizePixels = 17.0f;
        io.Fonts->AddFontDefault(&own);
        std::fprintf(stderr, "[ios] font: no system font found, ImGui's own\n");
    }
    startStep("ImGui, the main font");
    // Japanese, Chinese and Korean letters (the menus in those languages, file and track names):
    // the system's fonts, found through CoreText; their glyphs are loaded only when a text needs
    // them. Han characters look different in Chinese and Japanese: the user's language goes first.
    // Each is tried with ImGui's own font reader first: some of iOS's fonts are in a form it can't
    // read (it would stop the app), those are left out and the next one of that script is tried.
    {
        struct Script { const char* name; std::vector<NSString*> fonts; };
        std::vector<Script> scripts = {
            {"Japanese", {@"HiraginoSans-W3", @"HiraginoKakuGothicProN-W3"}},
            {"Chinese", {@"PingFangSC-Regular", @"STHeitiSC-Light", @"STHeitiSC-Medium"}},
            {"Korean", {@"AppleSDGothicNeo-Regular", @"AppleSDGothicNeo-Medium"}}};
        // a letter each must have (あ, 的, 가)
        auto sampleOf = [](const char* script) { return std::strcmp(script, "Japanese") == 0 ? 0x3042
                                                       : std::strcmp(script, "Chinese") == 0 ? 0x7684 : 0xAC00; };
        if (i18n::language() == "zh") std::swap(scripts[0], scripts[1]);
        if (i18n::language() == "ko") std::swap(scripts[0], scripts[2]);
        for (const Script& sc : scripts) {
            bool added = false;
            for (NSString* name : sc.fonts) {
                CTFontRef f = CTFontCreateWithName((__bridge CFStringRef)name, 17.0, nullptr);
                if (!f) continue;
                NSURL* url = (__bridge_transfer NSURL*)CTFontCopyAttribute(f, kCTFontURLAttribute);
                NSString* real = (__bridge_transfer NSString*)CTFontCopyPostScriptName(f);
                CFRelease(f);
                if (!url.path) {
                    std::fprintf(stderr, "[ios] font %s: no file\n", name.UTF8String);
                    continue;
                }
                const Uint64 t0 = SDL_GetTicksNS();
                std::string why;
                MappedFont mapped;
                int index = 0;
                if (![real isEqualToString:name]) why = std::string("not on this device (CoreText gave ") + real.UTF8String + ")";
                else if (!mapFont(url.path.UTF8String, mapped)) why = "can't be opened";
                else if (why = fontReadable(mapped, real.UTF8String, sampleOf(sc.name), index); !why.empty())
                    munmap(mapped.data, mapped.size);
                if (!why.empty()) {
                    std::fprintf(stderr, "[ios] font %s (%s): left out: %s\n", name.UTF8String, url.path.UTF8String, why.c_str());
                    continue;
                }
                ImFontConfig merge;
                merge.MergeMode = true;
                merge.FontDataOwnedByAtlas = false;   // (the mapping: ImGui neither copies nor frees it)
                merge.FontNo = index;                  // (which font of a .ttc)
                const Uint64 t1 = SDL_GetTicksNS();
                added = io.Fonts->AddFontFromMemoryTTF(mapped.data, int(mapped.size), 17.0f, &merge) != nullptr;
                std::fprintf(stderr, "[ios] font %s (%s): %s (check %.1f ms, adding %.1f ms)\n", name.UTF8String,
                             url.path.UTF8String, added ? "merged" : "failed", (t1 - t0) / 1e6, (SDL_GetTicksNS() - t1) / 1e6);
                if (added) break;
            }
            // Chinese: iOS 27's PingFang keeps its outlines in a form ImGui's reader can't use
            // ("hvgl"): its letters are drawn by iOS itself then (IosCtFont.mm)
            if (!added && std::strcmp(sc.name, "Chinese") == 0) {
                for (const char* ps : {"PingFangSC-Regular", "PingFangTC-Regular"}) {
                    if (!iosCoreTextFontExists(ps)) continue;
                    ImFontConfig merge;
                    merge.MergeMode = true;
                    merge.SizePixels = 17.0f;
                    merge.FontLoader = iosCoreTextFontLoader();
                    std::snprintf(merge.Name, sizeof merge.Name, "%s", ps);
                    added = io.Fonts->AddFont(&merge) != nullptr;
                    if (added) break;
                }
            }
            if (!added) std::fprintf(stderr, "[ios] no %s font: those letters show as boxes\n", sc.name);
        }
    }
    ImGui_ImplSDL3_InitForOpenGL(g->window, g->gl);
    ImGui_ImplOpenGL3_Init("#version 300 es");
    startStep("the CJK fonts, ImGui backends");

    if (!g->player.init([] {})) {
        std::fprintf(stderr, "[ios] mpv: %s\n", g->player.initError().c_str());
        return SDL_APP_FAILURE;
    }
    // iOS 27's OpenGL ES runs on Metal, and there mpv's separate chroma pass (cscale with a
    // lookup-table filter such as lanczos) comes out as zero: a green picture. Bilinear chroma is
    // sampled in the main pass instead; the picture itself is still scaled with lanczos.
    g->player.setPropertyString("cscale", "bilinear");
    // subtitles sized by the screen (applySubStyle scales them down when held upright)
    g->player.setPropertyString("sub-scale-by-window", "yes");
    // mpv's iOS sound output mixes with other apps unless told otherwise, and then iOS doesn't
    // take it as the "Now Playing" app: no lock screen controls. A film player plays alone.
    g->player.setPropertyString("audio-exclusive", "yes");
    // Sound kept ready ahead: 0.5 s instead of mpv's 0.2 s. Switching the picture off as the app
    // leaves the screen closes the hardware decoder, and mpv waits for that: once it took 245 ms,
    // longer than 0.2 s of sound, and the sound ran dry for a moment (a click). Pause, seeking and
    // the volume still act at once; only a new EQ or speed is heard up to half a second later.
    g->player.setPropertyString("audio-buffer", "0.5");
    // A phone's screen is small and close to the eye: mpv's "fast" profile (bilinear scaling, no
    // dithering, no linear-light downscaling, HDR peak not measured each frame) looks the same
    // there and costs the GPU and the battery much less than its default lanczos scaling.
    {
        const char* fast[] = {"apply-profile", "fast", nullptr};
        const int rc = mpv_command(g->player.handle(), fast);
        std::fprintf(stderr, "[ios] mpv: battery-saving picture (profile fast): %s\n",
                     rc < 0 ? mpv_error_string(rc) : "on");
    }

    // VideoToolbox hands 10-bit video (HEVC Main10, most x265 encodes, HDR) over as P010, two
    // 16-bit planes, and mpv's OpenGL ES way of showing its frames takes only 8-bit planes: such
    // a film played with its sound and no picture ("[libmpv_render/videotoolbox] Format
    // unsupported."). Asked for NV12, VideoToolbox makes 8-bit frames itself, on its hardware.
    {
        const int rc = mpv_set_property_string(g->player.handle(), "hwdec-image-format", "nv12");
        std::fprintf(stderr, "[ios] mpv: hardware-decoded frames as nv12 (10-bit video too): %s\n",
                     rc < 0 ? mpv_error_string(rc) : "on");
    }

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
    g->renderOk = g->player.initRender(glProc, [] { if (g) g->frameReady = true; });
    std::fprintf(stderr, "[ios] mpv drawing: %s\n", g->renderOk ? "ok" : g->player.initError().c_str());
    startStep("mpv, its drawing");
    setupRemoteCommands();
    g->isPad = [UIDevice currentDevice].userInterfaceIdiom == UIUserInterfaceIdiomPad;
    startStep("lock screen commands");
    {
        // what is remembered: in the app's own folder
        char* dir = SDL_GetPrefPath("Tolga", "Tolga Player");
        const std::string conf = dir ? dir : "";
        SDL_free(dir);
        g->resume = std::make_unique<ResumePositions>(conf);
        g->durations = std::make_unique<DurationCache>(nullptr);
        g->videoSettings = std::make_unique<VideoSettings>(conf);
        library::init(conf);
        downloads::init(conf);
        g->prefsFile = conf + "ios-settings.json";
        g->configDir = conf;
        g->dlna = std::make_unique<Dlna>([] {});
        // (its answers come on its own thread: the next frame draws them)
        g->link = std::make_unique<LinkClient>(conf, [] {
            if (g) g->frameReady = true;
        });
        loadSmbServers();
#if TOLGA_SMB
        // mpv reads "smb2://" addresses through libsmb2, with the login kept for the host
        smb::registerWithMpv(g->player.handle(), [](const std::string& host, smb::Login& login) {
            {
                std::lock_guard<std::mutex> lock(g->smbMutex);
                for (const auto& sv : g->smbServers) if (sv.host == host) login.user = sv.user;
            }
            login.password = keychainGet(host);
            return true;
        });
#endif
        if (ocrAvailable()) g->ocr = std::make_unique<SubtitleOcr>([] {});
        loadPrefs();
        applySubStyle();
        if (g->nightMode) g->player.setNightMode(true);
    }
    startStep("memory, library (bookmarks), settings, DLNA, SMB");
    g_volumeWatch = [TolgaVolumeWatch new];
    [[AVAudioSession sharedInstance] addObserver:g_volumeWatch forKeyPath:@"outputVolume"
                                         options:NSKeyValueObservingOptionOld | NSKeyValueObservingOptionNew context:nil];
    g_castTimer = [NSTimer timerWithTimeInterval:1.0 repeats:YES block:^(NSTimer*) { castTimerTick(); }];
    [[NSRunLoop mainRunLoop] addTimer:g_castTimer forMode:NSRunLoopCommonModes];

    // the AirPlay / Google Cast module (when this build has it); settings next to the app's own
    char* pref = SDL_GetPrefPath("Tolga", "Tolga Player");
    g->airplay = createAirPlay(pref ? pref : "", [] {});
    g->online = std::make_unique<OpenSubtitles>(pref ? pref : "", [] {});
    SDL_free(pref);
    if (g->airplay) {
        g->airplay->start();
        std::fprintf(stderr, "[ios] AirPlay module: on\n");
        // bought in the App Store: AirPlay and Google Cast unlocked (told again when it changes)
        [TolgaStore start:^{
            if (!g || !g->airplay) return;
            g->airplay->setStorePurchase(TolgaStore.owned);
            const std::string r = TolgaStore.result.UTF8String ?: "";
            if (!r.empty()) {
                [TolgaStore clearResult];
                const char* text = r == "bought" || r == "restored" ? "AirPlay and Google Cast are unlocked. Thank you!"
                                 : r == "pending" ? "The purchase is waiting for approval."
                                 : r == "none" ? "No earlier purchase was found."
                                 : r == "failed" ? "The purchase couldn't be completed." : nullptr;
                if (text) {
                    g->note = T(text);
                    g->noteUntil = SDL_GetTicks() + 4000;
                }
            }
            g->drawFrames = std::max(g->drawFrames, 30);
        }];
    } else {
        std::fprintf(stderr, "[ios] AirPlay module: not in this build\n");
    }
    startStep("volume buttons, AirPlay module, OpenSubtitles");
    g->backNs = SDL_GetTicksNS();   // (the "[back]" steps from here too: until the computers are told)
    showControls(SDL_GetTicks());
    return SDL_APP_CONTINUE;
}

// mpv's own clock (what its log lines start with when msg-time is on), to put our lines among them
static double mpvClock() {
    return g ? mpv_get_time_us(g->player.handle()) / 1e6 : 0.0;
}

namespace {
std::string storePrice() { return TolgaStore.busy ? "…" : std::string(TolgaStore.price.UTF8String ?: ""); }
void storeBuy() { [TolgaStore buy]; }
void storeRestore() { [TolgaStore restore]; }

// The picture on the screen now (the video's own, without the controls or subtitles' panel),
// into Photos: mpv's snapshot to a file, then added (asking for permission to add the first time).
void savePicture(Uint64 now) {
    const PlayerState& st = g->player.state();
    if (st.idle || st.videoW <= 0) {
        g->note = T("There is no picture to save.");
        g->noteUntil = now + 2500;
        return;
    }
    const std::string file = std::string(NSTemporaryDirectory().UTF8String) + "tolga-picture.jpg";
    std::remove(file.c_str());
    g->player.snapshot(file);   // (mpv writes it on its own thread, a moment later: waited for below)
    std::fprintf(stderr, "[player] picture at %.1f s: asked mpv for %s\n", st.timePos, file.c_str());
    auto told = [](const char* text) {
        dispatch_async(dispatch_get_main_queue(), ^{
            if (!g) return;
            g->note = T(text);
            g->noteUntil = SDL_GetTicks() + 2500;
        });
    };
    dispatch_async(dispatch_get_global_queue(QOS_CLASS_USER_INITIATED, 0), ^{
        // the file there, its size settled (up to 5 s)
        const auto t0 = std::chrono::steady_clock::now();
        long long size = -1;
        for (int i = 0; i < 50; ++i) {
            std::this_thread::sleep_for(std::chrono::milliseconds(100));
            struct stat a {};
            if (stat(file.c_str(), &a) != 0 || a.st_size <= 0) continue;
            std::this_thread::sleep_for(std::chrono::milliseconds(100));
            struct stat b {};
            if (stat(file.c_str(), &b) == 0 && b.st_size == a.st_size) {
                size = b.st_size;
                break;
            }
        }
        const long long ms = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0).count();
        if (size <= 0) {
            std::fprintf(stderr, "[player] picture: mpv wrote no file in %lld ms\n", ms);
            told("The picture couldn't be saved.");
            return;
        }
        std::fprintf(stderr, "[player] picture: %lld bytes after %lld ms\n", size, ms);
        [PHPhotoLibrary requestAuthorizationForAccessLevel:PHAccessLevelAddOnly handler:^(PHAuthorizationStatus status) {
            std::fprintf(stderr, "[player] picture: permission to add to Photos: %d\n", int(status));
            if (status != PHAuthorizationStatusAuthorized && status != PHAuthorizationStatusLimited) {
                told("Tolga Player may not add to Photos. You can allow it in Settings.");
                return;
            }
            NSURL* url = [NSURL fileURLWithPath:[NSString stringWithUTF8String:file.c_str()]];
            [[PHPhotoLibrary sharedPhotoLibrary] performChanges:^{
                [PHAssetChangeRequest creationRequestForAssetFromImageAtFileURL:url];
            } completionHandler:^(BOOL ok, NSError* error) {
                std::fprintf(stderr, "[player] picture to Photos: %s%s%s (%s %ld)\n", ok ? "saved" : "not saved",
                             error ? ": " : "", error ? error.localizedDescription.UTF8String : "",
                             error ? error.domain.UTF8String : "", error ? long(error.code) : 0L);
                told(ok ? "Picture saved to Photos." : "The picture couldn't be saved.");
            }];
        }];
    });
}

// The fingers on the screen (SDL's touch events): a pinch on the playing video.
void pinchTouch(const SDL_Event& e) {
    const SDL_TouchFingerEvent& f = e.tfinger;
    float w = 1.0f, h = 1.0f;
    {
        int iw = 0, ih = 0;
        if (g->window && SDL_GetWindowSize(g->window, &iw, &ih) && iw > 0 && ih > 0) {
            w = float(iw);
            h = float(ih);
        }
    }
    if (e.type == SDL_EVENT_FINGER_UP || e.type == SDL_EVENT_FINGER_CANCELED) {
        g->fingers.erase(uint64_t(f.fingerID));
        if (g->fingers.size() < 2) g->pinchFrom = 0.0f;
        return;
    }
    g->fingers[uint64_t(f.fingerID)] = ImVec2(f.x * w, f.y * h);
    if (g->fingers.size() != 2) return;
    const ImVec2 a = g->fingers.begin()->second, b = std::next(g->fingers.begin())->second;
    const float d = std::sqrt((a.x - b.x) * (a.x - b.x) + (a.y - b.y) * (a.y - b.y));
    if (e.type == SDL_EVENT_FINGER_DOWN || g->pinchFrom <= 0.0f) {   // the second finger: a pinch begins
        g->pinchFrom = d;
        g->pinchDone = false;
        g->pinched = true;
        return;
    }
    if (g->pinchDone || g->player.state().idle || g->cast.active() || g->panel != 0 || g->pinchFrom < 1.0f) return;
    const float r = d / g->pinchFrom;
    if (r > 1.2f && !g->fill) {
        setFill(true, SDL_GetTicks());
        g->pinchDone = true;
    } else if (r < 0.83f && g->fill) {
        setFill(false, SDL_GetTicks());
        g->pinchDone = true;
    }
}

}  // namespace

SDL_AppResult SDL_AppEvent(void*, SDL_Event* event) {
    ImGui_ImplSDL3_ProcessEvent(event);
    if (g) g->drawFrames = std::max(g->drawFrames, 30);   // a touch (or anything else): half a second of frames
    if (g && (event->type == SDL_EVENT_FINGER_DOWN || event->type == SDL_EVENT_FINGER_MOTION ||
              event->type == SDL_EVENT_FINGER_UP || event->type == SDL_EVENT_FINGER_CANCELED))
        pinchTouch(*event);
    switch (event->type) {
    case SDL_EVENT_WINDOW_RESIZED:   // turned: the subtitles' size follows
        applySubStyle();
        break;
    case SDL_EVENT_QUIT:
    case SDL_EVENT_TERMINATING:
        // which one ended it, and where the app was (on the screen or behind it)
        std::fprintf(stderr, "[ios] ending: %s, %s, at %.1f s of the film\n",
                     event->type == SDL_EVENT_QUIT ? "SDL quit" : "iOS ends the app (applicationWillTerminate)",
                     g->background ? "in the background" : "on the screen", g->player.state().timePos);
        if (g->resume) g->resume->flush();
        if (g->videoSettings) g->videoSettings->flush();
        linkReport();   // (a computer's film: where it was left, for the computer)
        tellLeaving();
        [TolgaLiveActivity endNow];   // (the lock screen's: nothing will move it on now)
        return SDL_APP_SUCCESS;
    case SDL_EVENT_LOW_MEMORY:
        std::fprintf(stderr, "[ios] iOS says memory is low\n");
        break;
    case SDL_EVENT_DROP_FILE:   // "Open in Tolga", AirDrop, the Share sheet
        if (event->drop.data && std::strncmp(event->drop.data, "tolgaplayer:", 12) == 0) {
            // the link on a computer's remote page: that computer is paired (docs/ecosystem.md)
            std::fprintf(stderr, "[link] pairing link opened\n");
            linkPair(event->drop.data, SDL_GetTicks());
            break;
        }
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
    // iOS sends each of these twice here (the app and its scene): done once.
    // The picture is switched off as the app starts leaving the screen, not once it is gone:
    // iOS takes the hardware decoder away from an app in the background (its session turns
    // invalid, -12903), and a decoder still at work then made mpv give up on it and decode
    // the rest of the film the slow way (videotoolbox-copy), even back on the screen.
    case SDL_EVENT_WILL_ENTER_BACKGROUND:
        if (g->background) break;
        g->background = true;   // drawing with OpenGL now would get the app killed
        linkReport();           // (a computer's film: where it is, in case iOS ends the app)
        tellLeaving();          // (the computers show this phone as off at once, not at their next check)
        phoneshare::stop();     // (iOS takes its network away in the background; on again when back)
        glFinish();
        g->videoBeforeBackground = 0;
        for (const Track& t : g->player.state().tracks)
            if (t.type == "video" && t.selected) g->videoBeforeBackground = t.id;
        if (g->videoBeforeBackground > 0 && !isSoundFile(g->player.state())) {
            const uint64_t t0 = SDL_GetTicksNS();
            g->player.selectVideo(-1);
            std::fprintf(stderr, "[ios] leaving the screen: sound goes on, picture track %lld off (asking took %.1f ms, mpv clock %.3f s)\n",
                         (long long)g->videoBeforeBackground, (SDL_GetTicksNS() - t0) / 1e6, mpvClock());
        } else {
            g->videoBeforeBackground = 0;   // (a song's cover stays: it is decoded once)
            std::fprintf(stderr, "[ios] leaving the screen: sound goes on\n");
        }
        break;
    case SDL_EVENT_DID_ENTER_BACKGROUND:
        // gone from the screen (home screen, locked): what is remembered is written now
        if (g->resume) g->resume->flush();
        if (g->videoSettings) g->videoSettings->flush();
        break;
    // back: the picture again, with a new decoder (it tries the hardware first again). After
    // Control Center or a notification only the second comes, so both bring it back.
    case SDL_EVENT_WILL_ENTER_FOREGROUND:
    case SDL_EVENT_DID_ENTER_FOREGROUND:
        if (g->videoBeforeBackground > 0) {
            const uint64_t t0 = SDL_GetTicksNS();
            g->player.selectVideo(g->videoBeforeBackground);
            std::fprintf(stderr, "[ios] back on the screen: picture track %lld on (asking took %.1f ms, mpv clock %.3f s)\n",
                         (long long)g->videoBeforeBackground, (SDL_GetTicksNS() - t0) / 1e6, mpvClock());
            g->videoBeforeBackground = 0;
        }
        if (event->type == SDL_EVENT_DID_ENTER_FOREGROUND && g->background) {
            g->background = false;
            g->backNs = SDL_GetTicksNS();
            backLine("back on the screen");
            if (g->link) g->link->readRecentsSoon();   // (the computers' recent files, with ours)
            g->statsAt = SDL_GetTicks() + 2000;   // how it decodes now, in the log
            showControls(SDL_GetTicks());
        }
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
        // The TV's first track report: it may have started with its own pick (its language
        // settings, the file's default); the ones chosen here are sent to it.
        if (g->cast.hls && g->cast.selectionSerial != g->castSeenSerial) {
            const bool first = g->castSeenSerial == 0;
            g->castSeenSerial = g->cast.selectionSerial;
            std::fprintf(stderr, "[cast] TV reports audio %lld sub %lld (chosen here: audio %lld sub %lld)\n",
                         (long long)g->cast.tvAudio, (long long)g->cast.tvSub, (long long)g->castSentAudio,
                         (long long)g->castSentSub);
            if (first) {
                if (g->castSentAudio >= 0 && g->cast.tvAudio >= 0 && g->cast.tvAudio != g->castSentAudio)
                    g->airplay->selectAudio(g->castSentAudio);
                if (g->cast.tvSub != g->castSentSub) g->airplay->selectSubtitle(g->castSentSub);
            }
        }
        if (!g->cast.active() && g->panel == 4) g->panel = 0;
        if (!g->cast.active() && g->panel == 5 && g->onlineBack == 4) g->onlineBack = 0;
        if (g->cast.phase == CastStatus::Phase::Ended && before.phase != CastStatus::Phase::Ended) {
            // The film ended on the TV. The playlist's next one goes there too (unless "Cancel"
            // was tapped on the card): it loads here paused and onFileLoaded sends it.
            MpvPlayer& p = g->player;
            const std::string tvName = g->cast.deviceName.empty() ? std::string("TV") : g->cast.deviceName;
            std::fprintf(stderr, "[cast] ended at %.1f s of %.1f s\n", g->cast.position, g->cast.duration);
            if (g->nextCancelledFor != g->castPath && !isSoundFile(p.state()) && p.playNext()) {
                g->castFollow = true;
                p.setPause(true);
                g->note = TF("Playing the next video on {}.", {tvName});
                std::fprintf(stderr, "[cast] the next video goes to %s\n", tvName.c_str());
            } else {
                g->airplay->stopCast();
                g->cast = CastStatus{};
                g->castFollow = false;
                g->note = TF("Finished playing on {}.", {tvName});
                if (!p.state().idle) p.seekAbsolute(0, true);   // (here: paused at its start)
                showControls(now);
            }
            g->noteUntil = now + 4000;
        }
    }

    // a subtitle from OpenSubtitles finished: added and shown (and back to the list it was
    // looked for from); while casting it goes to the TV too, once mpv lists it
    if (g->online) {
        std::string lang;
        const std::string sub = g->online->takeDownloaded(&lang);
        if (!sub.empty() && !g->player.state().idle) {
            std::fprintf(stderr, "[subs] adding %s (%s)\n", sub.c_str(), lang.c_str());
            g->player.addSubtitle(sub, sub.substr(sub.find_last_of('/') + 1), lang);
            g->player.setSubVisibility(true);
            g->note = g->online->status().message;
            g->noteUntil = SDL_GetTicks() + 3000;
            if (g->panel == 5) openPanel(g->onlineBack, SDL_GetTicks());
            if (g->cast.active()) g->castNewSub = sub;
        }
    }
    if (!g->castNewSub.empty()) {
        if (!g->cast.active()) g->castNewSub.clear();
        else for (const Track& t : g->player.state().tracks)
            if (t.type == "sub" && t.externalFile == g->castNewSub) {
                std::fprintf(stderr, "[cast] new subtitle %lld: sending the video again with it\n", (long long)t.id);
                g->castNewSub.clear();
                castResend(t.id);
                break;
            }
    }
    // The subtitle delay changed while a subtitle is on the TV: its subtitles are made again with
    // the new timing and the video goes on from where it is (as on the desktop). It waits until
    // the -/+ taps rest, so a few taps send it once.
    if (g->cast.active() && g->cast.hls) g->castHls = true;
    if (!g->cast.active()) g->castHls = false;
    if (g->cast.active() && g->castHls && g->castSentSub >= 0) {
        using P = CastStatus::Phase;
        // (taps while it reloads only change what is wanted: sent once it plays again)
        const bool live = (g->cast.phase == P::Playing || g->cast.phase == P::Paused) && g->cast.hls;
        const double want = g->player.state().subDelay;
        if (std::abs(want - g->castDelaySeen) > 0.001) {
            g->castDelaySeen = want;
            g->castDelayAt = SDL_GetTicks();
        } else if (live && std::abs(want - g->castDelaySent) > 0.05 && SDL_GetTicks() - g->castDelayAt > 1200) {
            std::fprintf(stderr, "[cast] subtitle delay %.1f s (the TV has %.1f s): sending the video again from %.1f s\n",
                         want, g->cast.subtitleDelay, g->cast.position);
            g->note = TF("Updating subtitle timing on {}...", {g->cast.deviceName});
            g->noteUntil = SDL_GetTicks() + 3000;
            castResend(g->castSentSub);
        }
    }

    const Uint64 frameStart = SDL_GetTicksNS();
    bool loaded = false;
    g->player.processEvents(loaded);
    if (loaded) {
        std::fprintf(stderr, "[ios] playing: %s\n", g->player.state().path.c_str());
        g->statsAt = SDL_GetTicks() + 2000;
        onFileLoaded(SDL_GetTicks());
    }
    if (g->openNs && g->openStage >= 1 && g->player.state().restarts != g->openRestarts) {
        // (each start of playback: after loading, after the seek to its place)
        g->openRestarts = g->player.state().restarts;
        char what[96];
        std::snprintf(what, sizeof what, "playing at %.1f s%s", g->player.state().timePos,
                      g->player.state().waiting ? " (waiting for the network)" : "");
        openStep(what);
        g->openStage = 2;
    }
    if (g->openNs && SDL_GetTicksNS() - g->openNs > 20000000000ull) {
        openStep("(20 s: no longer timed)");
        g->openNs = 0;
    }
    tickMemory(SDL_GetTicks());
    tickMedia(SDL_GetTicks());
    tickLink(SDL_GetTicks());
    if (g->statsAt && SDL_GetTicks() >= g->statsAt) {   // once the first frames are out
        g->statsAt = 0;
        // not while the picture track is off (behind the screen, or a song): there is no decoder
        // then, and the line read as if the processor were decoding. Back on the screen asks again.
        const PlayerState& st = g->player.state();
        if (!g->background && st.videoW > 0) {
            // the decoder and the pixels it hands over (a picture that doesn't show starts here:
            // a 10-bit film decoded to a format the screen can't take)
            char* src = mpv_get_property_string(g->player.handle(), "video-params/pixelformat");
            char* hw = mpv_get_property_string(g->player.handle(), "video-params/hw-pixelformat");
            std::fprintf(stderr, "[ios] video %dx%d (frames: %s%s%s), %s\n", st.videoW, st.videoH, src ? src : "?",
                         hw ? " " : "", hw ? hw : "", g->player.frameCounters().c_str());
            mpv_free(src);
            mpv_free(hw);
        }
        // what the sound costs iOS: how often it asks for more (the piece), at what rate, where to
        AVAudioSession* as = [AVAudioSession sharedInstance];
        AVAudioSessionPortDescription* out = as.currentRoute.outputs.firstObject;
        std::fprintf(stderr, "[ios] sound: %.0f Hz, pieces of %.1f ms (%.0f a second), output latency %.1f ms, to %s\n",
                     as.sampleRate, as.IOBufferDuration * 1000.0,
                     as.IOBufferDuration > 0 ? 1.0 / as.IOBufferDuration : 0.0, as.outputLatency * 1000.0,
                     out ? [NSString stringWithFormat:@"%@ (%@)", out.portName, out.portType].UTF8String : "?");
    }

    updateNowPlaying(SDL_GetTicks());
    if (g->background) {
        SDL_Delay(50);
        return SDL_APP_CONTINUE;
    }

    // ---- draw this time? Only when something on the screen changes: a new video frame, a
    // touch (and the half second after it, for presses and slides), the controls or a panel
    // showing (their timers and the playing bars), a message; the TV's remote ten times a
    // second (its clock); else twice a second, to be safe.
    {
        const Uint64 t = SDL_GetTicks();
        // why each frame is drawn (several reasons can hold at once), for the log every 10 s
        bool why[8] = {};
        why[0] = g->frameReady.exchange(false);   // a new video frame from mpv
        if (g->drawFrames > 0) {                  // a touch, and the moments after it
            --g->drawFrames;
            why[1] = true;
        }
        // The controls and the panels: every frame only while something moves (a panel sliding
        // in, a finger on the screen, the seek bar or the volume held, the controls just shown
        // or hidden); standing still, 4 a second is enough for the clock and the seek bar (a
        // video's frames draw them too), and one frame when the controls' time to hide comes.
        // (the TV's remote keeps its controls up for good: it goes by the TV's clock below)
        {
            const bool shown = (g->controls && !g->cast.active()) || g->panel != 0;
            const bool moving = (g->panel != 0 && g->panelAnim < 1.0f) || ImGui::GetIO().MouseDown[0] || g->scrubbing ||
                                g->volDrag || g->castScrubbing || g->controls != g->drewControls;
            const bool hideNow = g->controls && g->controlsUntil > g->lastDrawn && g->controlsUntil <= t;
            why[2] = moving || hideNow || (shown && t - g->lastDrawn >= 250);
        }
        why[3] = t < g->noteUntil + 300 || t < g->flashUntil + 300 || g->nextCardB.x > 0.0f;
        why[4] = g->nextUpSince && t - g->lastDrawn >= 60;      // (the computer's card: its line runs out)
        why[5] = g->sphereShown && t - g->lastDrawn >= 40;      // (the music's sphere: about 24 a second)
        why[6] = g->cast.active() && t - g->lastDrawn >= 100;
        why[7] = t - g->lastDrawn >= 500;
        bool want = false;
        for (bool b : why) want = want || b;
        if (t >= g->drawLogAt) {
            if (g->drawLogAt)
                std::fprintf(stderr, "[draw] last 10 s: %u frames drawn, %u skipped (why: mpv %u, touch %u, controls/panel %u, "
                             "message %u, computer's card %u, sphere %u, TV %u, every 0.5 s %u)\n",
                             g->drawn, g->skipped, g->drawWhy[0], g->drawWhy[1], g->drawWhy[2], g->drawWhy[3], g->drawWhy[4],
                             g->drawWhy[5], g->drawWhy[6], g->drawWhy[7]);
            g->drawn = g->skipped = 0;
            std::fill(std::begin(g->drawWhy), std::end(g->drawWhy), 0u);
            g->drawLogAt = t + 10000;
        }
        if (!want) {
            ++g->skipped;
            return SDL_APP_CONTINUE;
        }
        for (int i = 0; i < 8; ++i) g->drawWhy[i] += why[i] ? 1u : 0u;
        ++g->drawn;
        g->lastDrawn = t;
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
        if (g->openNs && g->openStage == 2 && g->player.state().videoW > 0) {
            g->openStage = 3;
            openStep("its picture drawn");
            g->openNs = 0;
        }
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
    else if (g->player.state().idle) {
        // the computer's next-episode card over the page: a finger on it is the card's alone
        ImGuiIO& io = ImGui::GetIO();
        ImVec2 ca, cb;
        const bool card = nextUpCardAt(io.DisplaySize, safe, ca, cb);
        const ImVec2 clicked = io.MouseClickedPos[0];
        const bool onCard = card && inRect(clicked, ca, cb);
        if (onCard) io.MouseClickedPos[0] = ImVec2(-1e5f, -1e5f);
        drawIdle(dl, io.DisplaySize, safe);
        if (onCard) io.MouseClickedPos[0] = clicked;
        if (card) drawNextUpCard(dl, ca, cb, frameNow);
    }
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
    g->drewControls = g->controls;
    if (g_framesTimed < 3) {   // the first frames (ImGui makes its font pictures in the first one)
        ++g_framesTimed;
        char what[64];
        std::snprintf(what, sizeof what, "frame %d drawn (it took %.1f ms)", g_framesTimed, (SDL_GetTicksNS() - frameStart) / 1e6);
        startStep(what);
        if (g_framesTimed == 1) {
            char line[200];
            std::snprintf(line, sizeof line, "[start] the first picture: %.0f ms after the process started (iOS %.0f ms, the app %.0f ms)",
                          g_beforeCodeMs + (SDL_GetTicksNS() - g_startNs) / 1e6, g_beforeCodeMs, (SDL_GetTicksNS() - g_startNs) / 1e6);
            startLine(line);
        }
    }
    g->player.reportSwap();
    return SDL_APP_CONTINUE;
}

void SDL_AppQuit(void*, SDL_AppResult) {
    if (!g) return;
    if (g->resume) g->resume->flush();
    if (g->videoSettings) g->videoSettings->flush();
    g->thumbs.stop();
    g->thumbs.freeTextures();
    ++g->posterGen;   // (a picture being made is dropped)
    for (auto& [path, poster] : g->posters)
        if (poster.tex) glDeleteTextures(1, &poster.tex);
    g->posters.clear();
    g->player.freeRender();
    g->player.shutdown();
    ImGui_ImplOpenGL3_Shutdown();
    ImGui_ImplSDL3_Shutdown();
    ImGui::DestroyContext();
    if (g->gl) SDL_GL_DestroyContext(g->gl);
    if (g->window) SDL_DestroyWindow(g->window);
}
