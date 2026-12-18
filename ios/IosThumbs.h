#pragma once
// The seek bar's little pictures on the iPhone/iPad. The desktop runs the ffmpeg program for
// them; iOS can't start programs, so the app's own FFmpeg libraries read the video's keyframes
// on a thread: first a few across the whole film, then more between them, so a preview is
// there anywhere soon after opening. At most ~200 pictures, 192 px wide.

#include <atomic>
#include <cstdint>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

class IosThumbs {
public:
    ~IosThumbs() { stop(); }
    void start(const std::string& path, double duration);  // a new file (a stream gets none)
    void stop();
    // The picture nearest `seconds`, as an OpenGL texture (made here: call on the drawing
    // thread). False when none is ready yet.
    bool get(double seconds, unsigned& texture, int& width, int& height);
    // Textures go with the GL context: call before it ends.
    void freeTextures();

private:
    struct Picture {
        double time = 0;
        int w = 0, h = 0;
        std::vector<uint8_t> rgba;  // emptied once it is a texture
        unsigned texture = 0;
    };
    void run(std::string path, double duration, uint64_t gen);

    std::mutex m_mutex;
    std::vector<Picture> m_pictures;  // sorted by time
    std::vector<unsigned> m_oldTextures;  // of an earlier file, deleted on the drawing thread
    std::thread m_thread;
    std::atomic<uint64_t> m_gen{0};
};

// One picture of a video, `width` pixels wide (its height by its shape): the keyframe at or before
// `seconds`, or a later one when that is (nearly) black. For the home screen's cards; slow (opens
// the file), so on a thread of the caller's. False if the video can't be read.
bool grabVideoFrame(const std::string& path, double seconds, int width, std::vector<uint8_t>& rgba, int& w, int& h);
