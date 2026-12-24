#pragma once
// Tells about a newer Tolga Player and installs it. Once a day (and when asked) it looks at the
// newest release on GitHub; when there is a newer one, update() downloads this system's file and
// puts it in place:
//   Mac:     the .dmg is mounted and its app copied over this one once Tolga has quit, then it
//            starts again (a small script does it, as Tolga can't replace itself while running);
//   Windows: the installer starts (it closes Tolga itself) and offers to start it again;
//   Linux:   the AppImage file is replaced (allowed while it runs) and Tolga starts again.
// Builds that can't do that (from source, the Microsoft Store's: the Store updates it) only
// say that there is one and open its page.
#include <condition_variable>
#include <cstdint>
#include <chrono>
#include <functional>
#include <mutex>
#include <string>
#include <thread>

struct UpdateStatus {
    enum class State { None, Checking, Available, Downloading, Ready, Failed };
    State state = State::None;
    std::string version;      // the newer one ("0.1.20")
    std::string pageUrl;      // its release page
    bool canInstall = false;  // false: only its page can be opened
    double progress = 0;      // downloading, 0..1
    std::string error;        // Failed
};

class Updater {
public:
    // `configDir`: where the last check is kept; `wake`: called when the status changes (any thread)
    Updater(std::string configDir, std::function<void()> wake);
    ~Updater();
    void setAutomatic(bool on);       // the daily check (Settings); kept in the config folder
    bool automatic() const { return m_automatic; }
    void checkNow();                  // "Check for Updates"
    void poll();                      // main thread, every few seconds: the daily check when due
    void update();                    // download it (Available) ...
    // ... and once Ready: what to do as Tolga quits (Mac: the script; Linux: start the new one).
    // Returns false when nothing needs Tolga to quit.
    bool finishOnQuit();
    UpdateStatus status() const;
    static bool storeBuild();         // the Microsoft Store's package: it updates itself

private:
    void worker();
    void post(std::function<void()> job);
    void set(const std::function<void(UpdateStatus&)>& f);
    void check();
    void download();

    std::string m_configDir;
    std::function<void()> m_wake;
    bool m_automatic = true;
    uint64_t m_lastCheck = 0;         // seconds since 1970
    uint64_t m_started = 0;           // when this Updater was made (seconds since 1970)
    std::chrono::steady_clock::time_point m_lastProgressWake{};  // (the download's progress, 4 times a second)
    mutable std::mutex m_mutex;
    UpdateStatus m_status;
    std::string m_assetUrl, m_assetName, m_downloaded;
    std::string m_sumsUrl, m_sigUrl;   // (the release's SHA512SUMS and its signature)
    std::mutex m_jobMutex;
    std::condition_variable m_jobCv;
    std::function<void()> m_job;
    bool m_quit = false;
    std::thread m_thread;
};
