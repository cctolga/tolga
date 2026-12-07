#pragma once
// Small preview images for the seek bar (like IINA): when a local file opens, ffmpeg jumps
// to one point every few seconds in the background and decodes just the keyframe there.
// The UI asks for the ready frame nearest to the time under the mouse.

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <functional>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

class Thumbnailer {
public:
    explicit Thumbnailer(std::function<void()> wake);
    ~Thumbnailer();

    // Starts making previews for `path` (a local file of `duration` seconds whose picture
    // is displayW x displayH), `width` pixels wide. Cancels the previous file's work.
    void start(const std::string& path, double duration, int displayW, int displayH, int width = 240);
    // Where finished previews are kept (as JPEG), so a video opened again has them at once.
    void setCacheDir(const std::string& dir) { m_cacheDir = dir; }
    void clear();
    // Holds the work while something more urgent needs the computer (sending a video to an
    // Apple TV); it continues where it was once paused again with false.
    void pause(bool on) { m_paused = on; }

    // Copies the preview nearest to `seconds` into `rgba` (width x height, 4 bytes per
    // pixel). Returns its index, or -1 if none is ready yet. `gen` (optional) gets which file's
    // previews these are: it changes with every new file, so index 5 of the next film isn't
    // taken for index 5 of the last one.
    int frameAt(double seconds, std::vector<uint8_t>& rgba, int& width, int& height, uint64_t* gen = nullptr) const;
    int width() const { return m_width; }
    int height() const { return m_height; }

private:
    void run(std::string path, double duration, uint64_t gen);
    bool loadCache(const std::string& file, const std::string& key, uint64_t gen);
    void saveCache(const std::string& file, const std::string& key);

    std::function<void()> m_wake;
    mutable std::mutex m_mutex;
    std::vector<std::vector<uint8_t>> m_frames;
    double m_interval = 0;
    int m_width = 0, m_height = 0;
    uint64_t m_gen = 0;
    std::string m_path;
    std::string m_cacheDir;
    std::thread m_thread;
    std::atomic<bool> m_paused{false};
};
