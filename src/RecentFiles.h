#pragma once
// The files opened most recently, newest first, kept in <config dir>/recent.txt
// (one per line: when it was opened, in unix seconds, a tab, its path; an older list has the
// path alone). On macOS they also go to the system's list, which the Dock
// menu of the app shows.

#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <vector>

class RecentFiles {
public:
    static constexpr size_t kMax = 8;

    // `wake`: called (from another thread) when a file was found to be there or gone
    explicit RecentFiles(std::string configDir, std::function<void()> wake = nullptr);

    void add(const std::string& path);  // local files only; moves an existing entry to the top
    void clear();
    void remove(const std::string& path);   // one file no longer listed
    long long when(const std::string& path) const;   // when it was opened (unix seconds; 0 not listed)
    // Entries whose file still exists (moved or deleted files are left out, not forgotten:
    // they come back if the drive is connected again). Whether a file is there is checked on
    // threads of their own: on a network share that can't be reached Windows waited 31 s for
    // one answer, with the window frozen at start-up. A file not checked yet isn't listed.
    const std::vector<std::string>& existing();
    // True once after a check found a file there or gone since the last call: the idle screen
    // is drawn only when something changes, so it has to be told.
    bool takeChanged();

private:
    void load();
    void save() const;

    std::string m_file;
    std::vector<std::string> m_paths;
    std::map<std::string, long long> m_when;   // path -> when it was opened
    std::vector<std::string> m_existing;
    unsigned long long m_checkedAt = 0;  // when the files were last checked (ms)
    std::function<void()> m_wake;
    struct Checks {  // shared with the checking threads (which may outlive this object)
        std::mutex mutex;
        std::map<std::string, bool> there;  // path -> found there at the last check
        std::set<std::string> pending;      // being checked now
        bool changed = false;               // an answer changed the list (see takeChanged)
    };
    std::shared_ptr<Checks> m_checks = std::make_shared<Checks>();
};
