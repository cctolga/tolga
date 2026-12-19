#pragma once
// The pictures of this computer's films for the paired phones' lists (docs/ecosystem.md:
// GET poster/<key>): <config dir>/posters/<key>.jpg, the same files as the home screen's (a
// film played here has one already); for the others one frame is taken with the ffmpeg
// program on a thread (a tenth of the way in, else a minute, else the start), 480 px wide.

#include <condition_variable>
#include <deque>
#include <functional>
#include <set>
#include <map>
#include <mutex>
#include <string>
#include <thread>

class PosterMaker {
public:
    explicit PosterMaker(std::string configDir);
    ~PosterMaker();

    enum Answer { Ready = 200, Coming = 202, None = 410 };
    // `key`: the film's key (tolgalink::fileKey of `path`). Ready: its JPEG in `jpeg`; Coming:
    // being made (ask again in a few seconds); None: a sound file, or one with no picture.
    Answer poster(const std::string& key, const std::string& path, std::string& jpeg);
    // The home screen's picture of a film is (nearly) black (`light`: pictureLight of it): a few
    // more frames are taken and the lightest kept in its place if it is lighter, `better`
    // called with the film's path then (on the thread). Once per film while the app runs.
    void brighten(const std::string& key, const std::string& path, float light);
    void onBetter(std::function<void(const std::string& path)> better);

private:
    void worker();

    std::string m_dir;
    std::mutex m_mutex;
    std::condition_variable m_cv;
    std::map<std::string, int> m_state;   // key -> 1 queued, -1 failed
    struct Job {
        std::string key, path;
        float light = -1.0f;   // (>= 0: a brighter one for the home screen, 800 wide)
    };
    std::deque<Job> m_queue;
    std::set<std::string> m_brightened;
    std::function<void(const std::string&)> m_better;
    bool m_quit = false;
    std::thread m_thread;
};
