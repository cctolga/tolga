#pragma once
// Turns a subtitle track stored as pictures (DVD, Blu-ray PGS) into a text .srt file with the
// system's text recognition (macOS: Vision), so it can go to an Apple TV, which shows only
// text subtitles. Runs in the background; the result is kept, so the same track is converted
// once.

#include <atomic>
#include <chrono>
#include <cstdint>
#include <functional>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

// ---- the system's text recognition (SubtitleOcrMac.mm, SubtitleOcrNone.cpp)
// This computer can read text from pictures.
bool ocrAvailable();
// Gets ready to read subtitles in `lang` (the file's language: "eng", "tur"...; may be empty).
// Where the reading model has to be downloaded first (Windows, Linux) this does it, telling
// `progress` how far it is (0..1) and stopping when `cancel` turns true. False when this
// language can't be read here or the download failed (`error` says why, in English).
bool ocrPrepare(const std::string& lang, const std::function<void(float)>& progress, const std::atomic<bool>& cancel,
                std::string& error);
// How many pictures to read at the same time (each call to ocrRecognize then comes from its
// own thread): the recognition is what takes the time.
int ocrThreads();
// A piece of text found in a picture and where it is (pixels, top-left origin).
struct OcrPiece {
    std::string text;
    float x0 = 0, y0 = 0, x1 = 0, y1 = 0;
};
// Reads the text in a grey picture (dark text on white, `width` x `height`, one byte per
// pixel). `lang`: the subtitle's language as in the file ("eng", "tur"...; may be empty).
// False when nothing could be read.
bool ocrRecognize(const std::vector<uint8_t>& gray, int width, int height, const std::string& lang,
                  std::vector<OcrPiece>& pieces);

// The subtitle's text from the pieces: lines top to bottom, pieces on one line left to right,
// with fixes for what recognition typically gets wrong in subtitles (see the .cpp).
std::string ocrAssemble(const std::vector<uint8_t>& gray, int width, int height, const std::string& lang,
                        std::vector<OcrPiece> pieces);

class SubtitleOcr {
public:
    enum class State { Idle, Running, Done, Failed };
    struct Status {
        State       state = State::Idle;
        float       progress = 0;   // 0..1 while running
        bool        downloading = false;  // getting the reading model first (progress is the download's)
        std::string error;          // why it failed (Failed; English, may be empty)
        std::string video;          // the video file
        int64_t     trackId = -1;   // mpv's ID of the picture track
        std::string output;         // the .srt (Done)
        // The subtitles from where the movie is for the next few minutes, kept while the rest is
        // still being read (a slow computer takes minutes for a whole film): `partial` is that
        // .srt, written again whenever `partialSerial` changes.
        std::string partial;
        int         partialSerial = 0;
    };

    explicit SubtitleOcr(std::function<void()> wake) : m_wake(std::move(wake)) {}
    ~SubtitleOcr() { cancel(); }

    // Where the text version of stream `ffIndex` of `video` is kept (under `configDir`).
    static std::string cachePath(const std::string& configDir, const std::string& video, int64_t ffIndex);

    // Starts converting stream `ffIndex` (mpv track `trackId`) of `video` into `output`.
    // Cancels a conversion already running.
    // Starting `from` seconds into the video: those subtitles are ready first (see partial).
    void start(const std::string& video, int64_t trackId, int64_t ffIndex, const std::string& lang,
               const std::string& output, double from = 0);
    void cancel();
    // Where the movie is now (called often while it runs): after a jump to a part not read yet,
    // the next minutes from there come first.
    void watch(double position);
    Status status() const;
    // Done / Failed was handled: back to Idle.
    void acknowledge();

private:
    void run(std::string video, int64_t ffIndex, std::string lang, std::string output, double from);

    std::function<void()> m_wake;
    mutable std::mutex m_mutex;
    Status m_status;
    std::thread m_thread;
    std::atomic<bool> m_cancel{false};
    std::atomic<double> m_jumpTo{-1};
    std::atomic<double> m_position{-1};  // where the movie is (watch())
    double m_watched = -1;
    double m_jumpSeen = -1;  // a jump not trusted yet (it has to stay for a moment)
    std::chrono::steady_clock::time_point m_jumpSeenAt{};
    std::chrono::steady_clock::time_point m_watchedAt{};
};
