#pragma once

#include <mpv/client.h>
#include <mpv/render_gl.h>

#include <cstdint>
#include <functional>
#include <string>
#include <vector>

// One entry of mpv's "track-list" (audio, video or subtitle stream).
struct Track {
    int64_t     id = 0;
    std::string type;      // "video", "audio" or "sub"
    std::string title;
    std::string lang;
    bool        selected = false;
    bool        external = false;  // loaded from a separate file (.srt etc.)
    int64_t     ffIndex = -1;      // stream index inside the file (for ffmpeg -map 0:N)
    std::string codec;             // "h264", "aac", "subrip", "mov_text"...
    std::string externalFile;      // path of an external subtitle/audio file
    bool        isDefault = false; // marked default in the file
    bool        forced = false;
    int         channels = 0;      // audio channel count
    int         width = 0, height = 0;  // video size
    double      fps = 0.0;
    int         dvProfile = 0;     // Dolby Vision profile of a video track, 0 if none

    std::string label() const;     // human readable name for menus
};

// Subtitles kept as text, which the Apple TV can show (WebVTT); the others (PGS, DVD) are
// pictures. The same list as the AirPlay module's.
bool isTextSubtitle(const Track& t);


// One entry of mpv's playlist.
struct PlaylistEntry {
    std::string path;
    std::string title;     // from metadata, may be empty
    bool        current = false;
};

struct Chapter {
    std::string title;
    double      time = 0.0;
};

// Snapshot of the player state, updated from mpv property-change events.
struct PlayerState {
    double timePos  = 0.0;
    double duration = 0.0;
    double volume   = 100.0;
    bool   paused   = false;
    bool   muted    = false;
    bool   idle     = true;   // no file loaded
    bool   soundOut = false;  // a sound device is open and playing this file's sound
    bool   waiting  = false;  // stopped to wait for data (a stream, a network file)
    bool   ended    = false;  // at the end (kept open on the last picture)
    std::string title;
    std::string path;         // file path or URL that is loaded
    int    videoW = 0;        // display size of the video (after aspect correction)
    int    videoH = 0;
    bool   subVisible = true;
    double audioDelay = 0.0;        // seconds, + = audio later
    double speed = 1.0;
    int    rotate = 0;              // 0 / 90 / 180 / 270
    bool   hwdec = true;            // hardware decoding allowed
    int    brightness = 0, contrast = 0, saturation = 0, gamma = 0, hue = 0;  // -100..100
    double subDelay = 0.0;          // seconds, + = subtitles later
    double abA = -1.0, abB = -1.0;  // the A-B loop's points (-1: not set)
    // where the sound goes: mpv's device names ("auto", "coreaudio/...") with their descriptions
    std::vector<std::pair<std::string, std::string>> audioDevices;
    std::string audioDevice = "auto";
    uint64_t    restarts = 0;          // goes up each time playback (re)starts: after loading, after a seek
    uint64_t    soundStartFailed = 0;  // goes up each time the system refuses to start the sound device
    int64_t secondarySid = -1;      // second subtitle shown at the top, -1 = none
    bool   secondarySubVisible = true;
    std::vector<Track> tracks;

    std::vector<PlaylistEntry> playlist;
    int    playlistPos = -1;
    std::vector<Chapter> chapters;
    int    chapter = -1;
    bool   loopFile = false;        // repeat the current file
    bool   loopPlaylist = false;    // repeat the whole list
    bool   shuffled = false;
};

// Thin wrapper around libmpv + its OpenGL render API.
// All methods must be called from the thread that owns the GL context.
class MpvPlayer {
public:
    using GetProcAddressFn = void* (*)(void* ctx, const char* name);

    // `wakeup` is called from mpv's internal threads whenever there are new
    // events or a new frame. It must be thread-safe (we push an SDL event).
    bool init(std::function<void()> wakeup);
    // why init() failed, for the message to the user and the trace (empty when it worked)
    const std::string& initError() const { return m_initError; }
    void shutdown();
    // the cheaper scaling and no dithering of mpv's "fast" profile, for weak graphics
    // (OpenGL 2.1: Intel graphics before 2011), where the default ones can't keep up
    void useLightRendering();
    // Battery saver (mpv's "fast" profile: simple scaling, no dithering etc.) or mpv's own,
    // better looking defaults. The first call notes those defaults (after useLightRendering:
    // old graphics stay light either way).
    void setBatterySaver(bool on);
    // A meter on the sound (an audio filter that only measures, astats): loudnessDb() then
    // gives the latest RMS level in dB (-100 when silent or unknown).
    void setLevelMeter(bool on);
    // Night mode: a compressor on the sound (loud scenes softer, quiet voices louder)
    void setNightMode(bool on);
    // The picture now, with its subtitles, as a JPEG at `path`
    void screenshot(const std::string& path);
    // the picture alone (no subtitles, the video's own size), as JPEG: the home screen's picture
    void snapshot(const std::string& path);
    double loudnessDb() const;
    // A property as text ("mpv-version", "ffmpeg-version"...), "" if unknown.
    std::string propertyString(const char* name) const;

    void load(const std::string& path);
    // a video and its sound as two streams (as yt-dlp finds them for a web page), with a title
    void loadStreams(const std::string& video, const std::string& audio, const std::string& title);
    void togglePause();
    void stop();   // nothing open any more (the playlist goes too)
    void setAudioDevice(const std::string& name);  // "auto": the system's
    void reloadAudio();  // opens the sound device again (one that went away left it silent)
    // Dolby Digital (Plus), DTS and TrueHD sent untouched to a receiver (it decodes them)
    void setPassthrough(bool on);
    void cycleAbLoop();          // L: the loop's start here, then its end here, then no loop
    void frameStep(bool back);   // . and , : one frame on / back (and paused)
    // playlist
    void append(const std::string& path);
    // the same with the name to show for it (a media server's file, called by a number)
    void load(const std::string& path, const std::string& title);
    // ... from `start` seconds: mpv seeks there as it opens it (not from the start, then a seek)
    void load(const std::string& path, const std::string& title, double start);
    void append(const std::string& path, const std::string& title);
    // the name shown for the file playing now (window, controls, phone, Control Center), for it only
    void setFileTitle(const std::string& title);      // starts playing if nothing is loaded
    void playIndex(int index);
    void removeIndex(int index);
    void clearPlaylist();                       // keeps the playing file
    void movePlaylistEntry(int from, int to);   // `to` = index before which it lands
    void sortPlaylistByName();
    void setShuffle(bool on);
    void setRepeat(bool file, bool playlist);
    // stay on this video at its end instead of going on to the next one (until another loads)
    void setStopAtEnd(bool stop);
    bool playNext();                            // false if this was the last one
    void seekChapter(int index);
    void setPause(bool paused);
    void seekRelative(double seconds, bool exact = false);  // exact: to that very point, not the keyframe before it
    // the time shown until mpv reports it (a seek asked for elsewhere, drawn right away)
    void noteTimePos(double seconds) { m_state.timePos = seconds; }
    void notePaused(bool paused) { m_state.paused = paused; }
    void seekAbsolute(double seconds, bool exact);
    void setVolume(double volume);
    void toggleMute();
    void setMute(bool mute);

    // Subtitles / audio tracks. id < 0 means "off".
    void selectSubtitle(int64_t id);
    void selectAudio(int64_t id);
    void addSubtitle(const std::string& path, const std::string& title = {}, const std::string& lang = {});
    // a picture shown as the cover of a sound file (as an embedded one is). Any thread.
    void addCoverPicture(const std::string& path);
    // the file's tags (title, artist, lyrics...), as mpv reads them; keys as in the file
    std::vector<std::pair<std::string, std::string>> metadata() const;
    void removeSubtitle(int64_t id);
    void toggleSubVisibility();
    void setSubVisibility(bool visible);
    void selectSecondarySubtitle(int64_t id);  // -1 = none
    void setSecondarySubVisibility(bool visible);
    void selectVideo(int64_t id);
    void setAudioDelay(double seconds);
    void setSpeed(double speed);
    void setAspect(const std::string& ratio);   // "" = the file's own, else "16:9" ...
    void setCrop(const std::string& ratio);     // "" = none, else crop to "21:9" ... (centred)
    void setRotate(int degrees);
    void setHardwareDecoding(bool on);
    // any mpv property by name, as text (experiments, e.g. the iOS app's TOLGA_MPV_SET)
    void setPropertyString(const std::string& name, const std::string& value);
    // mpv itself, for what goes past this wrapper (iOS: the shared folders' stream protocol)
    mpv_handle* handle() const { return m_mpv; }
    // "brightness", "contrast", "saturation", "gamma", "hue": -100..100
    void setPicture(const char* property, int value);
    // Back to defaults for a new file (aspect, crop, rotation, speed, picture).
    void resetVideoSettings();
    void setSubDelay(double seconds);
    // 10-band graphic equalizer (32 Hz ... 16 kHz), gains in dB; all zero = off.
    static constexpr int kEqBands = 10;
    static const float kEqFrequencies[kEqBands];
    void setEqualizer(const float gains[kEqBands]);
    void cycleSubtitle();
    // Vertical subtitle position, 0 = top, 100 = bottom (mpv's sub-pos).
    void setSubPos(int pos);
    // How text subtitles look: size (1 = mpv's), text color ("#FFFFFF"), a dark box behind the
    // lines instead of the outline, and the distance from the bottom (scaled pixels)
    void setSubStyle(double scale, const std::string& color, bool box, int marginY);

    // Drains the mpv event queue. Returns false when mpv wants to quit.
    // `fileLoaded` is set to true when a new file finished loading.
    bool processEvents(bool& fileLoaded);

    // The video's drawing, on the thread that has the OpenGL context (RenderThread): set up
    // after init(); `newFrame` is called (from mpv's threads) when there is a frame to draw.
    bool initRender(GetProcAddressFn getProcAddress, std::function<void()> newFrame);
    void freeRender();

    // True if mpv has a new video frame to show (on the render thread).
    bool hasNewFrame();

    // Renders the current video frame into the given framebuffer.
    // `waitForTime`: hold the frame until it is due (a new frame); a redraw (new size, the
    // controls changed) goes at once.
    void render(int fbo, int width, int height, bool waitForTime = true);
    void reportSwap();
    // mpv's own counts of dropped / late frames and the audio-video offset (for the trace)
    std::string frameCounters();
    // In how many microseconds the frame mpv has for us is due (0: now / unknown)
    int64_t frameDueInUs();

    const PlayerState& state() const { return m_state; }

private:
    std::string m_initError;
    static void onWakeup(void* self);
    static void onNewFrame(void* self);
    void command(const char* const* args);
    void readTrackList(const mpv_node& list);
    void readPlaylist(const mpv_node& list);
    void readChapters(const mpv_node& list);
    void applyEqualizer();

    mpv_handle*         m_mpv = nullptr;
    mpv_render_context* m_render = nullptr;
    std::function<void()> m_wakeup;
    std::function<void()> m_newFrame;
    std::vector<std::pair<std::string, std::string>> m_qualityDefaults;  // option, its value
    int m_batterySaver = -1;  // -1: never set
    bool m_levelMeter = false;
    bool m_nightMode = false;
    bool m_passthrough = false;
    std::string extraFilters() const;  // the night mode's and the meter's filters, after the equalizer
    PlayerState m_state;
    float m_eqGains[kEqBands] = {};    // what the user set
    float m_eqApplied[kEqBands] = {};  // what the filter chain has now
    bool m_eqBuilt = false;
    bool m_eqStale = false;            // gains changed by af-command since it was built
    int m_eqRate = 0;
    int m_sampleRate = 0;              // of the audio playing now
};
