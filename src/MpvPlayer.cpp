#include "MpvPlayer.h"

#include <cctype>
#include <algorithm>
#include "I18n.h"
#include "Paths.h"

#include <cstdio>
#include <cmath>
#include <cstring>
#include <cstdlib>
#include <string>

namespace {
enum PropId : uint64_t {
    kTimePos = 1, kDuration, kPause, kVolume, kMute, kIdle, kTitle, kDWidth, kDHeight,
    kTrackList, kSubVisible, kPath, kSecondarySid, kSecondaryVisible, kAudioDelay, kSubDelay,
    kSpeed, kRotate, kHwdec, kBrightness, kContrast, kSaturation, kGamma, kHue,
    kPlaylist, kPlaylistPos, kChapterList, kChapter, kLoopFile, kLoopPlaylist, kShuffle, kSampleRate,
    kAbA, kAbB, kAudioDevices, kAudioDevice, kCurrentAo, kCacheWait, kEof
};
}

void MpvPlayer::onWakeup(void* self) {
    auto* p = static_cast<MpvPlayer*>(self);
    if (p->m_wakeup) p->m_wakeup();
}

namespace {
#if defined(__linux__)
// NVIDIA: NVDEC straight to OpenGL. Intel/AMD: VA-API, copied back to the CPU; the LGPL
// libmpv has no X11/Wayland code for handing VA-API frames to OpenGL directly.
const char* const kHwdecMode = "nvdec,vaapi-copy,auto-copy-safe";
#elif defined(_WIN32)
// D3D11 (any GPU) or NVDEC, copied back: this libmpv draws through OpenGL without D3D interop
const char* const kHwdecMode = "auto-copy-safe";
#else
const char* const kHwdecMode = "auto-safe";   // VideoToolbox
#endif
}  // namespace

bool MpvPlayer::init(std::function<void()> wakeup) {
    m_wakeup = std::move(wakeup);

    m_mpv = mpv_create();
    if (!m_mpv) {
        m_initError = "mpv_create failed";
        std::fprintf(stderr, "%s\n", m_initError.c_str());
        return false;
    }

    // Playback options. Errors on optional ones are ignored.
    mpv_set_option_string(m_mpv, "vo", "libmpv");
    mpv_set_option_string(m_mpv, "hwdec", kHwdecMode);
    mpv_set_option_string(m_mpv, "keep-open", "yes");     // stay on last frame at the end
    mpv_set_option_string(m_mpv, "idle", "yes");
    mpv_set_option_string(m_mpv, "osc", "no");            // we draw our own controls
    mpv_set_option_string(m_mpv, "input-default-bindings", "no");
    mpv_set_option_string(m_mpv, "terminal", "yes");
    // TOLGA_MPV_LOG=v (or debug) enables verbose mpv logging for troubleshooting.
    const char* logLevel = std::getenv("TOLGA_MPV_LOG");
    // A single level (v, debug) is for everything; a list (vd=debug,ao=debug) only raises those
    // parts. ("all=" in front of a list made mpv reject the whole option, and nothing changed.)
    std::string levels = logLevel ? logLevel : "warn";
    if (levels.find('=') != std::string::npos) levels = "all=status," + levels;
    else levels = "all=" + levels;
    if (mpv_set_option_string(m_mpv, "msg-level", levels.c_str()) < 0)
        std::fprintf(stderr, "[mpv] log levels \"%s\" not understood\n", levels.c_str());
    // with a detailed log, each line carries mpv's clock (seconds since it started): what took how long
    if (logLevel) mpv_set_option_string(m_mpv, "msg-time", "yes");
    // TOLGA_TRACE=1 also keeps mpv's own detailed log next to the trace (tolga-mpv.log in the
    // temp folder): on Windows a windowed app has no terminal to print it to.
    if (const char* t = std::getenv("TOLGA_TRACE"); t && *t && *t != '0') {
        std::error_code ec;
        const auto dir = std::filesystem::temp_directory_path(ec);
        if (!ec) mpv_set_option_string(m_mpv, "log-file", utf8String(dir / "tolga-mpv.log").c_str());
    }

    // Subtitles: pick up "Movie.tr.srt", "Movie.srt" etc. from the video's folder,
    // prefer Turkish then English, and give them a clean, readable look.
#ifdef __linux__
    // https (links, YouTube): our ffmpeg's OpenSSL looks for the certificates where it was
    // built; each distribution keeps them somewhere else ("certificate verify failed" otherwise)
    {
        const char* bundle = std::getenv("SSL_CERT_FILE");
        if (!bundle)
            for (const char* p : {"/etc/ssl/certs/ca-certificates.crt", "/etc/pki/tls/certs/ca-bundle.crt",
                                  "/etc/ssl/ca-bundle.pem", "/etc/pki/ca-trust/extracted/pem/tls-ca-bundle.pem",
                                  "/etc/ssl/cert.pem"})
                if (FILE* f = std::fopen(p, "rb")) { std::fclose(f); bundle = p; break; }
        if (bundle) mpv_set_option_string(m_mpv, "tls-ca-file", bundle);
    }
#endif
    mpv_set_option_string(m_mpv, "sub-auto", "fuzzy");
    mpv_set_option_string(m_mpv, "slang", "tr,tur,en,eng");
    // UTF-8 files are always read as UTF-8; anything else is assumed to be Turkish
    // Windows-1254 (auto-detection mistakes it for Latin-1: "Ð" instead of "Ğ").
    // TODO: make this a setting for other languages (cp1251 for Russian, etc.)
    mpv_set_option_string(m_mpv, "sub-codepage", "cp1254");
    mpv_set_option_string(m_mpv, "sub-font-size", "44");
    if (mpv_set_option_string(m_mpv, "sub-outline-size", "2.2") < 0)  // newer mpv
        mpv_set_option_string(m_mpv, "sub-border-size", "2.2");       // older name
    mpv_set_option_string(m_mpv, "sub-shadow-offset", "1");
    mpv_set_option_string(m_mpv, "sub-shadow-color", "#80000000");
    mpv_set_option_string(m_mpv, "sub-margin-y", "36");

#ifdef __APPLE__
    // The media keys and Now Playing are Tolga's (MacWindow.mm): mpv's own handling went
    // through the main thread, and held it (and with it mpv) up while the system's volume /
    // brightness indicator was on the screen.
    mpv_set_option_string(m_mpv, "input-media-keys", "no");
#endif
    // TOLGA_MPV_OPTIONS="name=value,name=value": mpv options for trying things out
    if (const char* opts = std::getenv("TOLGA_MPV_OPTIONS"); opts && *opts) {
        std::string all = opts;
        size_t start = 0;
        while (start <= all.size()) {
            const size_t end = std::min(all.find(',', start), all.size());
            const std::string kv = all.substr(start, end - start);
            if (const size_t eq = kv.find('='); eq != std::string::npos) {
                const int err = mpv_set_option_string(m_mpv, kv.substr(0, eq).c_str(), kv.substr(eq + 1).c_str());
                std::fprintf(stderr, "[mpv] %s: %s\n", kv.c_str(), err < 0 ? mpv_error_string(err) : "set");
            }
            start = end + 1;
        }
    }

    if (const int err = mpv_initialize(m_mpv); err < 0) {
        m_initError = std::string("mpv_initialize failed: ") + mpv_error_string(err);
        std::fprintf(stderr, "%s\n", m_initError.c_str());
        return false;
    }
    // mpv's warnings come here too (they still go to the terminal as before): a sound device
    // macOS can't start is told to the user (PlayerState::soundStartFailed)
    mpv_request_log_messages(m_mpv, "warn");

    mpv_observe_property(m_mpv, kTimePos,  "time-pos",    MPV_FORMAT_DOUBLE);
    mpv_observe_property(m_mpv, kDuration, "duration",    MPV_FORMAT_DOUBLE);
    mpv_observe_property(m_mpv, kPause,    "pause",       MPV_FORMAT_FLAG);
    mpv_observe_property(m_mpv, kVolume,   "volume",      MPV_FORMAT_DOUBLE);
    mpv_observe_property(m_mpv, kMute,     "mute",        MPV_FORMAT_FLAG);
    mpv_observe_property(m_mpv, kIdle,     "idle-active", MPV_FORMAT_FLAG);
    mpv_observe_property(m_mpv, kTitle,    "media-title", MPV_FORMAT_STRING);
    mpv_observe_property(m_mpv, kDWidth,   "dwidth",      MPV_FORMAT_INT64);
    mpv_observe_property(m_mpv, kDHeight,  "dheight",     MPV_FORMAT_INT64);
    mpv_observe_property(m_mpv, kTrackList, "track-list", MPV_FORMAT_NODE);
    mpv_observe_property(m_mpv, kSubVisible, "sub-visibility", MPV_FORMAT_FLAG);
    mpv_observe_property(m_mpv, kSecondarySid, "secondary-sid", MPV_FORMAT_STRING);
    mpv_observe_property(m_mpv, kAudioDelay, "audio-delay", MPV_FORMAT_DOUBLE);
    mpv_observe_property(m_mpv, kSubDelay, "sub-delay", MPV_FORMAT_DOUBLE);
    mpv_observe_property(m_mpv, kAbA, "ab-loop-a", MPV_FORMAT_DOUBLE);  // (none when "no")
    mpv_observe_property(m_mpv, kAbB, "ab-loop-b", MPV_FORMAT_DOUBLE);
    mpv_observe_property(m_mpv, kAudioDevices, "audio-device-list", MPV_FORMAT_NODE);
    mpv_observe_property(m_mpv, kAudioDevice, "audio-device", MPV_FORMAT_STRING);
    mpv_observe_property(m_mpv, kCurrentAo, "current-ao", MPV_FORMAT_STRING);  // (none: no sound going out)
    mpv_observe_property(m_mpv, kCacheWait, "paused-for-cache", MPV_FORMAT_FLAG);
    mpv_observe_property(m_mpv, kEof, "eof-reached", MPV_FORMAT_FLAG);
    mpv_observe_property(m_mpv, kSpeed, "speed", MPV_FORMAT_DOUBLE);
    mpv_observe_property(m_mpv, kPlaylist, "playlist", MPV_FORMAT_NODE);
    mpv_observe_property(m_mpv, kPlaylistPos, "playlist-pos", MPV_FORMAT_INT64);
    mpv_observe_property(m_mpv, kChapterList, "chapter-list", MPV_FORMAT_NODE);
    mpv_observe_property(m_mpv, kChapter, "chapter", MPV_FORMAT_INT64);
    mpv_observe_property(m_mpv, kLoopFile, "loop-file", MPV_FORMAT_STRING);
    mpv_observe_property(m_mpv, kLoopPlaylist, "loop-playlist", MPV_FORMAT_STRING);
    mpv_observe_property(m_mpv, kShuffle, "shuffle", MPV_FORMAT_FLAG);
    mpv_observe_property(m_mpv, kRotate, "video-rotate", MPV_FORMAT_INT64);
    mpv_observe_property(m_mpv, kHwdec, "hwdec", MPV_FORMAT_STRING);
    mpv_observe_property(m_mpv, kBrightness, "brightness", MPV_FORMAT_INT64);
    mpv_observe_property(m_mpv, kContrast, "contrast", MPV_FORMAT_INT64);
    mpv_observe_property(m_mpv, kSaturation, "saturation", MPV_FORMAT_INT64);
    mpv_observe_property(m_mpv, kGamma, "gamma", MPV_FORMAT_INT64);
    mpv_observe_property(m_mpv, kHue, "hue", MPV_FORMAT_INT64);
    mpv_observe_property(m_mpv, kSecondaryVisible, "secondary-sub-visibility", MPV_FORMAT_FLAG);
    mpv_observe_property(m_mpv, kPath,     "path",        MPV_FORMAT_STRING);
    mpv_observe_property(m_mpv, kSampleRate, "audio-params/samplerate", MPV_FORMAT_INT64);

    mpv_set_wakeup_callback(m_mpv, &MpvPlayer::onWakeup, this);
    return true;
}

bool MpvPlayer::initRender(GetProcAddressFn getProcAddress, std::function<void()> newFrame) {
    m_newFrame = std::move(newFrame);
    mpv_opengl_init_params glInit{getProcAddress, nullptr};
    // No MPV_RENDER_PARAM_ADVANCED_CONTROL: with it the core may wait for the render thread
    // while that thread waits for the core, and both freeze for good (seen while resizing the
    // window: sound kept playing, picture and app hung). Without it mpv falls back to short
    // timeouts instead, at the cost of one extra copy per frame.
    mpv_render_param params[] = {
        {MPV_RENDER_PARAM_API_TYPE, const_cast<char*>(MPV_RENDER_API_TYPE_OPENGL)},
        {MPV_RENDER_PARAM_OPENGL_INIT_PARAMS, &glInit},
        {MPV_RENDER_PARAM_INVALID, nullptr},
    };
    if (const int err = mpv_render_context_create(&m_render, m_mpv, params); err < 0) {
        m_initError = std::string("mpv could not draw with this OpenGL (") + mpv_error_string(err) + ")";
        std::fprintf(stderr, "%s\n", m_initError.c_str());
        m_render = nullptr;
        return false;
    }
    mpv_render_context_set_update_callback(m_render, &MpvPlayer::onNewFrame, this);
    return true;
}

void MpvPlayer::onNewFrame(void* self) {
    auto* p = static_cast<MpvPlayer*>(self);
    if (p->m_newFrame) p->m_newFrame();
}

void MpvPlayer::freeRender() {
    if (m_render) {
        mpv_render_context_free(m_render);
        m_render = nullptr;
    }
}

void MpvPlayer::useLightRendering() {
    const char* args[] = {"apply-profile", "fast", nullptr};
    if (m_mpv) mpv_command(m_mpv, args);
}

void MpvPlayer::shutdown() {
    // (the render context is freed before, on the render thread: freeRender())
    if (m_mpv) {
        mpv_terminate_destroy(m_mpv);
        m_mpv = nullptr;
    }
}
// All property changes go through mpv's async API: a synchronous call that has to
// reconfigure the video output can deadlock with the render API, which runs on this
// same thread (mpv waits for a frame that we can't render while blocked).
static void setString(mpv_handle* mpv, const char* name, const std::string& value) {
    const char* v = value.c_str();  // mpv copies the value before returning
    mpv_set_property_async(mpv, 0, name, MPV_FORMAT_STRING, &v);
}
static void setDouble(mpv_handle* mpv, const char* name, double value) {
    mpv_set_property_async(mpv, 0, name, MPV_FORMAT_DOUBLE, &value);
}
static void setInt(mpv_handle* mpv, const char* name, int64_t value) {
    mpv_set_property_async(mpv, 0, name, MPV_FORMAT_INT64, &value);
}

void MpvPlayer::setSubStyle(double scale, const std::string& color, bool box, int marginY) {
    if (!m_mpv) return;
    setDouble(m_mpv, "sub-scale", scale);
    setString(m_mpv, "sub-color", color);
    // background-box: one box behind the whole text, in sub-back-color (mpv 0.38+)
    if (box) setString(m_mpv, "sub-back-color", "#B4000000");
    setString(m_mpv, "sub-border-style", box ? "background-box" : "outline-and-shadow");
    setInt(m_mpv, "sub-margin-y", marginY);
}

void MpvPlayer::setBatterySaver(bool on) {
    if (!m_mpv || m_batterySaver == int(on)) return;
    // mpv's "fast" profile
    static const char* const kFast[][2] = {{"scale", "bilinear"},          {"dscale", "bilinear"},
                                           {"dither", "no"},               {"correct-downscaling", "no"},
                                           {"linear-downscaling", "no"},   {"sigmoid-upscaling", "no"},
                                           {"hdr-compute-peak", "no"}};
    if (m_qualityDefaults.empty())
        for (const auto& o : kFast) {
            char* v = mpv_get_property_string(m_mpv, o[0]);
            if (v) {
                m_qualityDefaults.emplace_back(o[0], v);
                mpv_free(v);
            }
        }
    if (on) {
        for (const auto& o : kFast) setString(m_mpv, o[0], o[1]);
    } else {
        for (const auto& [name, value] : m_qualityDefaults) setString(m_mpv, name.c_str(), value);
    }
    m_batterySaver = int(on);
}



void MpvPlayer::command(const char* const* args) {
    mpv_command_async(m_mpv, 0, const_cast<const char**>(args));
}

void MpvPlayer::load(const std::string& path) {
    const char* args[] = {"loadfile", path.c_str(), nullptr};
    command(args);
    setString(m_mpv, "pause", "no");
}

void MpvPlayer::loadStreams(const std::string& video, const std::string& audio, const std::string& title) {
    // per-file options; %n% quotes a value of n bytes (the addresses are full of commas)
    auto quoted = [](const std::string& v) { return "%" + std::to_string(v.size()) + "%" + v; };
    std::string opts;
    // ("audio-file" adds one file; the list option "audio-files" would split the address at
    // its colons, as it does paths on Unix)
    if (!audio.empty()) opts += "audio-file=" + quoted(audio);
    if (!title.empty()) opts += std::string(opts.empty() ? "" : ",") + "force-media-title=" + quoted(title);
    const char* args[] = {"loadfile", video.c_str(), "replace", "-1", opts.c_str(), nullptr};
    command(args);
    setString(m_mpv, "pause", "no");
}

void MpvPlayer::setAudioDevice(const std::string& name) {
    if (!m_mpv) return;
    setString(m_mpv, "audio-device", name.empty() ? "auto" : name);
}

void MpvPlayer::reloadAudio() {
    if (!m_mpv) return;
    const char* args[] = {"ao-reload", nullptr};
    command(args);
}

// Not on macOS: Core Audio passes on only AC-3 and the DTS core, and only in its exclusive mode,
// which took the device for itself and then refused plain sound on it ("can't start audio unit")
// when a track couldn't go as it is (E-AC-3 needs 192 kHz, which macOS doesn't give HDMI). A Mac
// sends a receiver up to 7.1 channels as PCM, uncompressed, which is at least as good.
void MpvPlayer::setPassthrough(bool on) {
#ifdef __APPLE__
    on = false;
#endif
    if (!m_mpv || on == m_passthrough) return;
    m_passthrough = on;
    setString(m_mpv, "audio-spdif", on ? "ac3,eac3,dts,dts-hd,truehd" : "");
    const char* args[] = {"ao-reload", nullptr};
    command(args);
}

void MpvPlayer::cycleAbLoop() {
    const char* args[] = {"ab-loop", nullptr};  // A here, then B here, then off
    command(args);
}

void MpvPlayer::frameStep(bool back) {
    const char* args[] = {back ? "frame-back-step" : "frame-step", nullptr};  // (pauses)
    command(args);
}

void MpvPlayer::togglePause() {
    const char* args[] = {"cycle", "pause", nullptr};
    command(args);
}

void MpvPlayer::stop() {
    const char* args[] = {"stop", nullptr};
    command(args);
}

void MpvPlayer::setPause(bool paused) {
    setString(m_mpv, "pause", paused ? "yes" : "no");
}

void MpvPlayer::seekRelative(double seconds, bool exact) {
    std::string s = std::to_string(seconds);
    const char* args[] = {"seek", s.c_str(), exact ? "relative+exact" : "relative", nullptr};
    command(args);
}

void MpvPlayer::seekAbsolute(double seconds, bool exact) {
    std::string s = std::to_string(seconds);
    const char* args[] = {"seek", s.c_str(), exact ? "absolute+exact" : "absolute+keyframes", nullptr};
    command(args);
}

void MpvPlayer::setVolume(double volume) {
    mpv_set_property_async(m_mpv, 0, "volume", MPV_FORMAT_DOUBLE, &volume);
}

void MpvPlayer::toggleMute() {
    const char* args[] = {"cycle", "mute", nullptr};
    command(args);
}

void MpvPlayer::setMute(bool mute) {
    int flag = mute ? 1 : 0;
    mpv_set_property_async(m_mpv, 0, "mute", MPV_FORMAT_FLAG, &flag);
}

void MpvPlayer::selectSubtitle(int64_t id) {
    std::string v = id < 0 ? "no" : std::to_string(id);
    const char* cv = v.c_str();  // mpv copies the value before returning
    mpv_set_property_async(m_mpv, 0, "sid", MPV_FORMAT_STRING, &cv);
}

void MpvPlayer::selectAudio(int64_t id) {
    std::string v = id < 0 ? "no" : std::to_string(id);
    const char* cv = v.c_str();
    mpv_set_property_async(m_mpv, 0, "aid", MPV_FORMAT_STRING, &cv);
}

std::vector<std::pair<std::string, std::string>> MpvPlayer::metadata() const {
    std::vector<std::pair<std::string, std::string>> out;
    if (!m_mpv) return out;
    mpv_node node{};
    if (mpv_get_property(m_mpv, "metadata", MPV_FORMAT_NODE, &node) < 0) return out;
    if (node.format == MPV_FORMAT_NODE_MAP)
        for (int i = 0; i < node.u.list->num; ++i)
            if (node.u.list->values[i].format == MPV_FORMAT_STRING)
                out.emplace_back(node.u.list->keys[i], node.u.list->values[i].u.string);
    mpv_free_node_contents(&node);
    return out;
}

// the glow's meter: measures only (all of astats' numbers: older ffmpegs refuse a choice of them)
// (only the one figure read, the overall RMS level: astats works out dozens per channel otherwise)
static const char* const kLevelMeter =
    "@tolgalevel:lavfi=[astats=metadata=1:reset=1:measure_perchannel=none:measure_overall=RMS_level]";

void MpvPlayer::setLevelMeter(bool on) {
    if (!m_mpv || on == m_levelMeter) return;
    m_levelMeter = on;
    if (on) {
        const char* args[] = {"af", "add", kLevelMeter, nullptr};
        command(args);
    } else {
        const char* args[] = {"af", "remove", "@tolgalevel", nullptr};
        command(args);
    }
}

// Night mode: only what is louder than speech is pressed down: 8:1 above -26 dB, judged by the
// loudest channel (a 5.1 film's average of all six is low: the rear ones are mostly quiet).
// Nothing is lifted, so it is never louder than without it: speech stays, explosions come down
// a lot, and a limiter keeps the peaks under -1 dB. (No look-ahead in the compressor; the
// limiter's is 5 ms: the picture stays in sync.)
static const char* const kNightMode =
    "@tolganight:lavfi=[acompressor=threshold=0.05:ratio=8:attack=5:release=300:knee=4:link=maximum:makeup=1,"
    "alimiter=limit=0.89:level=disabled]";

void MpvPlayer::setNightMode(bool on) {
    if (!m_mpv || on == m_nightMode) return;
    m_nightMode = on;
    // (at once, not async: an audio filter doesn't touch the video output, and a refused one
    // is reported here)
    const char* add[] = {"af", "add", kNightMode, nullptr};
    const char* remove[] = {"af", "remove", "@tolganight", nullptr};
    const int r = mpv_command(m_mpv, on ? add : remove);
    if (r < 0) std::fprintf(stderr, "[audio] night mode %s: %s\n", on ? "on" : "off", mpv_error_string(r));
}

std::string MpvPlayer::extraFilters() const {
    std::string list;
    if (m_nightMode) list += kNightMode;
    if (m_levelMeter) list += std::string(list.empty() ? "" : ",") + kLevelMeter;
    return list;
}

void MpvPlayer::snapshot(const std::string& path) {
    if (!m_mpv) return;
    setString(m_mpv, "screenshot-format", "jpg");
    const char* args[] = {"screenshot-to-file", path.c_str(), "video", nullptr};
    command(args);
}

void MpvPlayer::screenshot(const std::string& path) {
    if (!m_mpv) return;
    setString(m_mpv, "screenshot-format", "jpg");
    setString(m_mpv, "screenshot-jpeg-quality", "95");
    const char* args[] = {"screenshot-to-file", path.c_str(), "subtitles", nullptr};
    command(args);
}

double MpvPlayer::loudnessDb() const {
    if (!m_mpv || !m_levelMeter) return -100.0;
    mpv_node node{};
    if (mpv_get_property(m_mpv, "af-metadata/tolgalevel", MPV_FORMAT_NODE, &node) < 0) return -100.0;
    double db = -100.0;
    if (node.format == MPV_FORMAT_NODE_MAP)
        for (int i = 0; i < node.u.list->num; ++i)
            if (std::strstr(node.u.list->keys[i], "Overall.RMS_level") != nullptr &&
                node.u.list->values[i].format == MPV_FORMAT_STRING) {
                const char* v = node.u.list->values[i].u.string;
                if (std::strstr(v, "inf") == nullptr) db = std::atof(v);
            }
    mpv_free_node_contents(&node);
    return db;
}

void MpvPlayer::addCoverPicture(const std::string& path) {
    // video-add <file> <flags> <title> <lang> <albumart>
    const char* args[] = {"video-add", path.c_str(), "select", "", "", "yes", nullptr};
    command(args);
}

void MpvPlayer::addSubtitle(const std::string& path, const std::string& title, const std::string& lang) {
    if (title.empty() && lang.empty()) {
        const char* args[] = {"sub-add", path.c_str(), "select", nullptr};
        command(args);
    } else {
        const char* args[] = {"sub-add", path.c_str(), "select", title.c_str(), lang.c_str(), nullptr};
        command(args);
    }
}

void MpvPlayer::removeSubtitle(int64_t id) {
    const std::string v = std::to_string(id);
    const char* args[] = {"sub-remove", v.c_str(), nullptr};
    command(args);
}

void MpvPlayer::toggleSubVisibility() {
    const char* args[] = {"cycle", "sub-visibility", nullptr};
    command(args);
}

void MpvPlayer::setSubVisibility(bool visible) {
    setString(m_mpv, "sub-visibility", visible ? "yes" : "no");
}

void MpvPlayer::selectSecondarySubtitle(int64_t id) {
    const std::string v = id < 0 ? "no" : std::to_string(id);
    setString(m_mpv, "secondary-sid", v.c_str());
}

void MpvPlayer::setSecondarySubVisibility(bool visible) {
    setString(m_mpv, "secondary-sub-visibility", visible ? "yes" : "no");
}

void MpvPlayer::selectVideo(int64_t id) {
    const std::string v = id < 0 ? "no" : std::to_string(id);
    setString(m_mpv, "vid", v.c_str());
}

void MpvPlayer::setAudioDelay(double seconds) {
    setDouble(m_mpv, "audio-delay", seconds);
}

void MpvPlayer::setSubDelay(double seconds) {
    setDouble(m_mpv, "sub-delay", seconds);
}

void MpvPlayer::setSpeed(double speed) {
    setDouble(m_mpv, "speed", speed);
}

void MpvPlayer::setAspect(const std::string& ratio) {
    setString(m_mpv, "video-aspect-override", ratio.empty() ? "no" : ratio.c_str());
}

void MpvPlayer::setCrop(const std::string& ratio) {
    // the source size of the playing video track
    int w = 0, h = 0;
    for (const Track& t : m_state.tracks)
        if (t.type == "video" && t.selected) { w = t.width; h = t.height; }
    int num = 0, den = 0;
    if (ratio.empty() || w <= 0 || h <= 0 || std::sscanf(ratio.c_str(), "%d:%d", &num, &den) != 2 || den <= 0) {
        setString(m_mpv, "video-crop", "");
        return;
    }
    const double r = double(num) / den;
    int cw = w, ch = h;
    if (double(w) / h > r) cw = int(h * r + 0.5) & ~1;  // too wide: cut the sides
    else                   ch = int(w / r + 0.5) & ~1;  // too tall: cut top and bottom
    char crop[64];
    std::snprintf(crop, sizeof crop, "%dx%d+%d+%d", cw, ch, (w - cw) / 2, (h - ch) / 2);
    setString(m_mpv, "video-crop", crop);
}

void MpvPlayer::setRotate(int degrees) {
    setInt(m_mpv, "video-rotate", degrees);
}

void MpvPlayer::setPropertyString(const std::string& name, const std::string& value) {
    const int err = mpv_set_property_string(m_mpv, name.c_str(), value.c_str());
    if (err < 0) std::fprintf(stderr, "[mpv] %s=%s: %s\n", name.c_str(), value.c_str(), mpv_error_string(err));
}

void MpvPlayer::setHardwareDecoding(bool on) {
    setString(m_mpv, "hwdec", on ? kHwdecMode : "no");
}

void MpvPlayer::setPicture(const char* property, int value) {
    setInt(m_mpv, property, value);
}

void MpvPlayer::resetVideoSettings() {
    setAspect("");
    setString(m_mpv, "video-crop", "");
    setRotate(0);
    setSpeed(1.0);
    for (const char* p : {"brightness", "contrast", "saturation", "gamma", "hue"}) setPicture(p, 0);
}

const float MpvPlayer::kEqFrequencies[MpvPlayer::kEqBands] = {32, 64, 125, 250, 500, 1000, 2000, 4000, 8000, 16000};

void MpvPlayer::setEqualizer(const float gains[kEqBands]) {
    std::copy(gains, gains + kEqBands, m_eqGains);
    applyEqualizer();
}

// One ffmpeg "equalizer" peak filter per band, one octave wide, as IINA does.
//  - A band must stay well under half the sample rate: at 16 kHz on a 32 kHz track the
//    filter divides by zero and every sample after that is silent.
//  - The chain is built once with all bands (named equalizer@b0...) and later moves only
//    change gains with af-command. Building it again on every slider move reopened the
//    audio chain dozens of times a second.
void MpvPlayer::applyEqualizer() {
    bool any = false;
    for (float g : m_eqGains) any = any || std::abs(g) >= 0.05f;
    if (!any) {
        if (m_eqBuilt) setString(m_mpv, "af", extraFilters());
        m_eqBuilt = false;
        return;
    }
    const int rate = m_sampleRate > 0 ? m_sampleRate : 48000;
    auto fits = [&](int i) { return kEqFrequencies[i] < rate * 0.4f; };
    char value[32];
    if (!m_eqBuilt || rate != m_eqRate) {
        std::string graph;
        for (int i = 0; i < kEqBands; ++i) {
            if (!fits(i)) continue;
            char band[112];
            std::snprintf(band, sizeof band, "%sequalizer@b%d=f=%g:t=o:w=1:g=%.1f", graph.empty() ? "" : ",", i,
                          kEqFrequencies[i], m_eqGains[i]);
            graph += band;
            m_eqApplied[i] = m_eqGains[i];
        }
        // (the whole list is set: the glow's meter stays after the equalizer)
        std::string list = graph.empty() ? std::string() : "@tolgaeq:lavfi=[" + graph + "]";
        const std::string extra = extraFilters();
        if (!extra.empty()) list += std::string(list.empty() ? "" : ",") + extra;
        setString(m_mpv, "af", list);
        m_eqBuilt = !graph.empty();
        m_eqStale = false;
        m_eqRate = rate;
        return;
    }
    for (int i = 0; i < kEqBands; ++i) {
        if (!fits(i) || m_eqGains[i] == m_eqApplied[i]) continue;
        std::snprintf(value, sizeof value, "%.1f", m_eqGains[i]);
        char target[24];
        std::snprintf(target, sizeof target, "equalizer@b%d", i);
        const char* args[] = {"af-command", "tolgaeq", "g", value, target, nullptr};
        if (mpv_command(m_mpv, args) < 0) {
            // no audio chain right now (a file is just opening): build it with the gains
            m_eqBuilt = false;
            applyEqualizer();
            return;
        }
        m_eqApplied[i] = m_eqGains[i];
        m_eqStale = true;  // the "af" text doesn't have this gain
    }
}

void MpvPlayer::cycleSubtitle() {
    const char* args[] = {"cycle", "sub", nullptr};
    command(args);
}

void MpvPlayer::setSubPos(int pos) {
    int64_t v = pos;
    mpv_set_property_async(m_mpv, 0, "sub-pos", MPV_FORMAT_INT64, &v);
}

std::string Track::label() const {
    std::string s;
    if (!lang.empty()) s = lang;
    if (!title.empty()) s += (s.empty() ? "" : " - ") + title;
    if (s.empty()) s = TF("Track {}", {std::to_string(id)});
    if (external) s += std::string(" (") + T("file") + ")";
    return s;
}

namespace {
const mpv_node* mapGet(const mpv_node& map, const char* key) {
    if (map.format != MPV_FORMAT_NODE_MAP) return nullptr;
    for (int k = 0; k < map.u.list->num; ++k)
        if (std::strcmp(map.u.list->keys[k], key) == 0) return &map.u.list->values[k];
    return nullptr;
}
}  // namespace

void MpvPlayer::readPlaylist(const mpv_node& list) {
    if (list.format != MPV_FORMAT_NODE_ARRAY) return;
    for (int i = 0; i < list.u.list->num; ++i) {
        const mpv_node& item = list.u.list->values[i];
        PlaylistEntry e;
        if (const mpv_node* v = mapGet(item, "filename"); v && v->format == MPV_FORMAT_STRING) e.path = v->u.string;
        if (const mpv_node* v = mapGet(item, "title"); v && v->format == MPV_FORMAT_STRING) e.title = v->u.string;
        if (const mpv_node* v = mapGet(item, "current"); v && v->format == MPV_FORMAT_FLAG) e.current = v->u.flag;
        m_state.playlist.push_back(std::move(e));
    }
}

void MpvPlayer::readChapters(const mpv_node& list) {
    if (list.format != MPV_FORMAT_NODE_ARRAY) return;
    for (int i = 0; i < list.u.list->num; ++i) {
        const mpv_node& item = list.u.list->values[i];
        Chapter c;
        if (const mpv_node* v = mapGet(item, "title"); v && v->format == MPV_FORMAT_STRING) c.title = v->u.string;
        if (const mpv_node* v = mapGet(item, "time"); v && v->format == MPV_FORMAT_DOUBLE) c.time = v->u.double_;
        if (c.title.empty()) c.title = TF("Chapter {}", {std::to_string(i + 1)});
        m_state.chapters.push_back(std::move(c));
    }
}

void MpvPlayer::load(const std::string& path, const std::string& title) {
    const std::string opts = "force-media-title=%" + std::to_string(title.size()) + "%" + title;
    const char* args[] = {"loadfile", path.c_str(), "replace", "-1", opts.c_str(), nullptr};
    command(args);
    setString(m_mpv, "pause", "no");
}

void MpvPlayer::load(const std::string& path, const std::string& title, double start) {
    if (start <= 0.0) {
        load(path, title);
        return;
    }
    char at[32];
    std::snprintf(at, sizeof at, "%.3f", start);
    const std::string opts = "start=" + std::string(at) + ",force-media-title=%" + std::to_string(title.size()) + "%" + title;
    const char* args[] = {"loadfile", path.c_str(), "replace", "-1", opts.c_str(), nullptr};
    command(args);
    setString(m_mpv, "pause", "no");
}

void MpvPlayer::append(const std::string& path, const std::string& title) {
    const std::string opts = "force-media-title=%" + std::to_string(title.size()) + "%" + title;
    const char* args[] = {"loadfile", path.c_str(), "append-play", "-1", opts.c_str(), nullptr};
    command(args);
}

void MpvPlayer::setFileTitle(const std::string& title) {
    if (m_mpv) setString(m_mpv, "file-local-options/force-media-title", title);
}

void MpvPlayer::append(const std::string& path) {
    const char* args[] = {"loadfile", path.c_str(), "append-play", nullptr};
    command(args);
}

void MpvPlayer::playIndex(int index) {
    setInt(m_mpv, "playlist-pos", index);
    setString(m_mpv, "pause", "no");
}

void MpvPlayer::removeIndex(int index) {
    const std::string i = std::to_string(index);
    const char* args[] = {"playlist-remove", i.c_str(), nullptr};
    command(args);
}

void MpvPlayer::clearPlaylist() {
    const char* args[] = {"playlist-clear", nullptr};
    command(args);
}

void MpvPlayer::movePlaylistEntry(int from, int to) {
    const std::string a = std::to_string(from), b = std::to_string(to);
    const char* args[] = {"playlist-move", a.c_str(), b.c_str(), nullptr};
    command(args);
}

void MpvPlayer::sortPlaylistByName() {
    // selection sort with playlist-move; mpv runs the async commands in order
    std::vector<std::string> names;
    for (const PlaylistEntry& e : m_state.playlist) {
        std::string n = e.path.substr(e.path.find_last_of("/\\") + 1);
        for (char& c : n) c = char(std::tolower(static_cast<unsigned char>(c)));
        names.push_back(n);
    }
    for (size_t i = 0; i < names.size(); ++i) {
        size_t best = i;
        for (size_t j = i + 1; j < names.size(); ++j)
            if (names[j] < names[best]) best = j;
        if (best != i) {
            movePlaylistEntry(int(best), int(i));
            const std::string moved = names[best];
            names.erase(names.begin() + long(best));
            names.insert(names.begin() + long(i), moved);
        }
    }
}

void MpvPlayer::setShuffle(bool on) {
    const char* args[] = {on ? "playlist-shuffle" : "playlist-unshuffle", nullptr};
    command(args);
    setString(m_mpv, "shuffle", on ? "yes" : "no");
}

void MpvPlayer::setStopAtEnd(bool stop) {
    setString(m_mpv, "keep-open", stop ? "always" : "yes");
}

void MpvPlayer::setRepeat(bool file, bool playlist) {
    setString(m_mpv, "loop-file", file ? "inf" : "no");
    setString(m_mpv, "loop-playlist", playlist ? "inf" : "no");
}

bool MpvPlayer::playNext() {
    if (m_state.playlistPos < 0 || m_state.playlistPos + 1 >= int(m_state.playlist.size())) return false;
    playIndex(m_state.playlistPos + 1);
    return true;
}

void MpvPlayer::seekChapter(int index) {
    setInt(m_mpv, "chapter", index);
}

void MpvPlayer::readTrackList(const mpv_node& list) {
    m_state.tracks.clear();
    if (list.format != MPV_FORMAT_NODE_ARRAY) return;
    for (int i = 0; i < list.u.list->num; ++i) {
        const mpv_node& item = list.u.list->values[i];
        if (item.format != MPV_FORMAT_NODE_MAP) continue;
        Track t;
        for (int k = 0; k < item.u.list->num; ++k) {
            const std::string key = item.u.list->keys[k];
            const mpv_node& v = item.u.list->values[k];
            if      (key == "id"       && v.format == MPV_FORMAT_INT64)  t.id = v.u.int64;
            else if (key == "type"     && v.format == MPV_FORMAT_STRING) t.type = v.u.string;
            else if (key == "title"    && v.format == MPV_FORMAT_STRING) t.title = v.u.string;
            else if (key == "lang"     && v.format == MPV_FORMAT_STRING) t.lang = v.u.string;
            else if (key == "selected" && v.format == MPV_FORMAT_FLAG)   t.selected = v.u.flag;
            else if (key == "external" && v.format == MPV_FORMAT_FLAG)   t.external = v.u.flag;
            else if (key == "ff-index" && v.format == MPV_FORMAT_INT64)  t.ffIndex = v.u.int64;
            else if (key == "codec"    && v.format == MPV_FORMAT_STRING) t.codec = v.u.string;
            else if (key == "external-filename" && v.format == MPV_FORMAT_STRING) t.externalFile = v.u.string;
            else if (key == "default"  && v.format == MPV_FORMAT_FLAG)   t.isDefault = v.u.flag;
            else if (key == "forced"   && v.format == MPV_FORMAT_FLAG)   t.forced = v.u.flag;
            else if (key == "demux-channel-count" && v.format == MPV_FORMAT_INT64) t.channels = int(v.u.int64);
            else if (key == "demux-w"  && v.format == MPV_FORMAT_INT64)  t.width = int(v.u.int64);
            else if (key == "demux-h"  && v.format == MPV_FORMAT_INT64)  t.height = int(v.u.int64);
            else if (key == "demux-fps" && v.format == MPV_FORMAT_DOUBLE) t.fps = v.u.double_;
            else if (key == "dolby-vision-profile" && v.format == MPV_FORMAT_INT64) t.dvProfile = int(v.u.int64);
        }
        m_state.tracks.push_back(std::move(t));
    }
}

bool MpvPlayer::processEvents(bool& fileLoaded) {
    while (true) {
        mpv_event* ev = mpv_wait_event(m_mpv, 0);
        if (ev->event_id == MPV_EVENT_NONE) break;

        switch (ev->event_id) {
        case MPV_EVENT_SHUTDOWN:
            return false;
        case MPV_EVENT_LOG_MESSAGE: {
            const auto* msg = static_cast<const mpv_event_log_message*>(ev->data);
            // "[ao/coreaudio] can't start audio unit (pots/...)": macOS refused to start the
            // device (kAudioHardwareNotRunningError; afplay fails the same way then)
            if (msg && msg->prefix && msg->text && std::strncmp(msg->prefix, "ao", 2) == 0 &&
                std::strstr(msg->text, "can't start audio unit"))
                ++m_state.soundStartFailed;
            break;
        }
        case MPV_EVENT_PLAYBACK_RESTART:
            ++m_state.restarts;
            break;
        case MPV_EVENT_FILE_LOADED:
            fileLoaded = true;
            // Drop the previous file's size right away; dwidth/dheight for the new file arrive
            // in a later property change. Otherwise the stale size (e.g. a 600x600 cover) would
            // momentarily look like the new file's and the window would fit to the wrong shape.
            m_state.videoW = m_state.videoH = 0;
            break;
        case MPV_EVENT_AUDIO_RECONFIG:
            // mpv made the audio chain again (another file or audio track) from the "af"
            // text, which still has the gains of when it was built: put the current ones in
            if (m_eqBuilt && m_eqStale) {
                m_eqBuilt = false;
                applyEqualizer();
            }
            break;
        case MPV_EVENT_PROPERTY_CHANGE: {
            auto* prop = static_cast<mpv_event_property*>(ev->data);
            const bool has = prop->format != MPV_FORMAT_NONE && prop->data;
            switch (ev->reply_userdata) {
            case kTimePos:  m_state.timePos  = has ? *static_cast<double*>(prop->data) : 0.0; break;
            case kDuration: m_state.duration = has ? *static_cast<double*>(prop->data) : 0.0; break;
            case kVolume:   m_state.volume   = has ? *static_cast<double*>(prop->data) : 100.0; break;
            case kPause:    m_state.paused   = has && *static_cast<int*>(prop->data); break;
            case kMute:     m_state.muted    = has && *static_cast<int*>(prop->data); break;
            case kCurrentAo: m_state.soundOut = has && **static_cast<char**>(prop->data); break;
            case kCacheWait: m_state.waiting = has && *static_cast<int*>(prop->data); break;
            case kEof:       m_state.ended = has && *static_cast<int*>(prop->data); break;
            case kIdle:     m_state.idle     = has && *static_cast<int*>(prop->data); break;
            case kTitle:    m_state.title    = has ? *static_cast<char**>(prop->data) : ""; break;
            case kDWidth:   m_state.videoW   = has ? int(*static_cast<int64_t*>(prop->data)) : 0; break;
            case kDHeight:  m_state.videoH   = has ? int(*static_cast<int64_t*>(prop->data)) : 0; break;
            case kPath:     m_state.path     = has ? *static_cast<char**>(prop->data) : ""; break;
            case kSampleRate: {
                const int rate = has ? int(*static_cast<int64_t*>(prop->data)) : 0;
                if (rate > 0 && rate != m_sampleRate) {
                    m_sampleRate = rate;
                    applyEqualizer();  // the bands that fit under this rate's highest frequency
                }
                break;
            }
            case kSubVisible: m_state.subVisible = !has || *static_cast<int*>(prop->data); break;
            case kPlaylist:
                m_state.playlist.clear();
                if (has) readPlaylist(*static_cast<mpv_node*>(prop->data));
                break;
            case kPlaylistPos: m_state.playlistPos = has ? int(*static_cast<int64_t*>(prop->data)) : -1; break;
            case kChapterList:
                m_state.chapters.clear();
                if (has) readChapters(*static_cast<mpv_node*>(prop->data));
                break;
            case kChapter:  m_state.chapter = has ? int(*static_cast<int64_t*>(prop->data)) : -1; break;
            case kLoopFile:
                m_state.loopFile = has && std::string(*static_cast<char**>(prop->data)) != "no";
                break;
            case kLoopPlaylist:
                m_state.loopPlaylist = has && std::string(*static_cast<char**>(prop->data)) != "no";
                break;
            case kShuffle:  m_state.shuffled = has && *static_cast<int*>(prop->data); break;
            case kSpeed:      m_state.speed = has ? *static_cast<double*>(prop->data) : 1.0; break;
            case kRotate:     m_state.rotate = has ? int(*static_cast<int64_t*>(prop->data)) : 0; break;
            case kHwdec:      m_state.hwdec = !has || std::string(*static_cast<char**>(prop->data)) != "no"; break;
            case kBrightness: m_state.brightness = has ? int(*static_cast<int64_t*>(prop->data)) : 0; break;
            case kContrast:   m_state.contrast = has ? int(*static_cast<int64_t*>(prop->data)) : 0; break;
            case kSaturation: m_state.saturation = has ? int(*static_cast<int64_t*>(prop->data)) : 0; break;
            case kGamma:      m_state.gamma = has ? int(*static_cast<int64_t*>(prop->data)) : 0; break;
            case kHue:        m_state.hue = has ? int(*static_cast<int64_t*>(prop->data)) : 0; break;
            case kAudioDelay: m_state.audioDelay = has ? *static_cast<double*>(prop->data) : 0.0; break;
            case kSubDelay:   m_state.subDelay = has ? *static_cast<double*>(prop->data) : 0.0; break;
            case kAbA:        m_state.abA = has ? *static_cast<double*>(prop->data) : -1.0; break;
            case kAbB:        m_state.abB = has ? *static_cast<double*>(prop->data) : -1.0; break;
            case kAudioDevice:
                m_state.audioDevice = has ? *static_cast<char**>(prop->data) : "auto";
                break;
            case kAudioDevices: {
                m_state.audioDevices.clear();
                if (!has) break;
                const mpv_node& list = *static_cast<mpv_node*>(prop->data);
                if (list.format != MPV_FORMAT_NODE_ARRAY) break;
                for (int i = 0; i < list.u.list->num; ++i) {
                    const mpv_node& d = list.u.list->values[i];
                    if (d.format != MPV_FORMAT_NODE_MAP) continue;
                    std::string name, desc;
                    for (int k = 0; k < d.u.list->num; ++k) {
                        const char* key = d.u.list->keys[k];
                        const mpv_node& v = d.u.list->values[k];
                        if (v.format != MPV_FORMAT_STRING) continue;
                        if (!std::strcmp(key, "name")) name = v.u.string;
                        else if (!std::strcmp(key, "description")) desc = v.u.string;
                    }
                    if (!name.empty()) m_state.audioDevices.emplace_back(name, desc.empty() ? name : desc);
                }
                // (TOLGA_AUDIO_DEBUG=1: the list as mpv gives it, each time it changes)
                if (const char* dbg = std::getenv("TOLGA_AUDIO_DEBUG"); dbg && *dbg == '1') {
                    std::fprintf(stderr, "[audio] devices:\n");
                    for (const auto& d : m_state.audioDevices) {
                        std::string desc = d.second;
                        for (char& c : desc) if (c == '\n') c = '|';
                        std::fprintf(stderr, "  %s  =  %s\n", d.first.c_str(), desc.c_str());
                    }
                }
                break;
            }
            case kSecondaryVisible: m_state.secondarySubVisible = !has || *static_cast<int*>(prop->data); break;
            case kSecondarySid: {
                // "no", "auto" or a number
                const char* v = has ? *static_cast<char**>(prop->data) : nullptr;
                m_state.secondarySid = (v && *v >= '0' && *v <= '9') ? std::atoll(v) : -1;
                break;
            }
            case kTrackList:
                if (has) readTrackList(*static_cast<mpv_node*>(prop->data));
                else     m_state.tracks.clear();
                break;
            }
            break;
        }
        default:
            break;
        }
    }
    return true;
}

bool MpvPlayer::hasNewFrame() {
    return m_render && (mpv_render_context_update(m_render) & MPV_RENDER_UPDATE_FRAME) != 0;
}

void MpvPlayer::render(int fbo, int width, int height, bool waitForTime) {
    if (!m_render) return;
    mpv_opengl_fbo target{fbo, width, height, 0};
    int flipY = 1;  // render to the default framebuffer, which is bottom-up
    int block = waitForTime ? 1 : 0;
    mpv_render_param params[] = {
        {MPV_RENDER_PARAM_OPENGL_FBO, &target},
        {MPV_RENDER_PARAM_FLIP_Y, &flipY},
        {MPV_RENDER_PARAM_BLOCK_FOR_TARGET_TIME, &block},
        {MPV_RENDER_PARAM_INVALID, nullptr},
    };
    mpv_render_context_render(m_render, params);
}

int64_t MpvPlayer::frameDueInUs() {
    if (!m_render) return 0;
    mpv_render_frame_info info{};
    if (mpv_render_context_get_info(m_render, {MPV_RENDER_PARAM_NEXT_FRAME_INFO, &info}) < 0) return 0;
    if (!(info.flags & MPV_RENDER_FRAME_INFO_PRESENT) || info.target_time <= 0) return 0;
    return info.target_time - mpv_get_time_us(m_mpv);
}

std::string MpvPlayer::frameCounters() {
    auto i = [&](const char* name) {
        int64_t v = -1;
        mpv_get_property(m_mpv, name, MPV_FORMAT_INT64, &v);
        return (long long)v;
    };
    double avsync = 0;
    mpv_get_property(m_mpv, "avsync", MPV_FORMAT_DOUBLE, &avsync);
    char* hw = mpv_get_property_string(m_mpv, "hwdec-current");
    char* scale = mpv_get_property_string(m_mpv, "scale");
    char buf[300];
    std::snprintf(buf, sizeof buf, "dropped %lld (decoder %lld), late %lld, delayed %lld, a/v %.0f ms, decoding %s, scaler %s",
                  i("frame-drop-count"), i("decoder-frame-drop-count"), i("mistimed-frame-count"),
                  i("vo-delayed-frame-count"), avsync * 1000.0, hw && *hw ? hw : "by the processor",
                  scale ? scale : "?");
    if (hw) mpv_free(hw);
    if (scale) mpv_free(scale);
    return buf;
}

void MpvPlayer::reportSwap() {
    if (m_render) mpv_render_context_report_swap(m_render);
}

std::string MpvPlayer::propertyString(const char* name) const {
    if (!m_mpv) return {};
    char* v = mpv_get_property_string(m_mpv, name);
    if (!v) return {};
    std::string out = v;
    mpv_free(v);
    return out;
}

bool isTextSubtitle(const Track& t) {
    if (t.external) return true;
    std::string c = t.codec;
    for (char& ch : c) ch = char(std::tolower(static_cast<unsigned char>(ch)));
    return c == "subrip" || c == "srt" || c == "mov_text" || c == "ass" || c == "ssa" || c == "webvtt" ||
           c == "text" || c == "microdvd" || c == "subviewer" || c == "tx3g";
}
