#include "RecentFiles.h"
#include "MacWindow.h"
#include "Paths.h"

#include <SDL3/SDL.h>

#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <thread>

RecentFiles::RecentFiles(std::string configDir, std::function<void()> wake) : m_wake(std::move(wake)) {
    if (!configDir.empty()) m_file = configDir + "recent.txt";
    load();
}

namespace {
long long unixNow() {
    return std::chrono::duration_cast<std::chrono::seconds>(std::chrono::system_clock::now().time_since_epoch()).count();
}
}  // namespace

void RecentFiles::load() {
    m_paths.clear();
    m_when.clear();
    if (m_file.empty()) return;
    // an older list has no times: taken as a second apart before the list was last written
    long long written = unixNow();
    {
        std::error_code ec;
        const auto t = std::filesystem::last_write_time(utf8Path(m_file), ec);
        if (!ec)
            written = std::chrono::duration_cast<std::chrono::seconds>(
                          (t - std::filesystem::file_time_type::clock::now() + std::chrono::system_clock::now())
                              .time_since_epoch())
                          .count();
    }
    std::ifstream in(utf8Path(m_file));
    std::string line;
    while (std::getline(in, line) && m_paths.size() < kMax) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (line.empty()) continue;
        long long when = written - static_cast<long long>(m_paths.size());
        const size_t tab = line.find('\t');
        if (tab != std::string::npos && tab > 0 && line.find_first_not_of("0123456789") == tab) {
            when = std::atoll(line.substr(0, tab).c_str());
            line.erase(0, tab + 1);
        }
        if (line.empty() || m_when.count(line)) continue;
        m_paths.push_back(line);
        m_when[line] = when;
    }
}

long long RecentFiles::when(const std::string& path) const {
    const auto it = m_when.find(path);
    return it == m_when.end() ? 0 : it->second;
}

void RecentFiles::save() const {
    if (m_file.empty()) return;
    const std::string tmp = m_file + ".tmp";
    {
        std::ofstream out(utf8Path(tmp), std::ios::trunc);
        for (const std::string& p : m_paths) out << when(p) << '\t' << p << '\n';
        if (!out) return;
    }
    std::error_code ec;
    std::filesystem::rename(utf8Path(tmp), utf8Path(m_file), ec);
}

void RecentFiles::add(const std::string& path) {
    if (path.empty() || path.find("://") != std::string::npos) return;  // streams are not files
    m_paths.erase(std::remove(m_paths.begin(), m_paths.end(), path), m_paths.end());
    m_paths.insert(m_paths.begin(), path);
    m_when[path] = unixNow();
    if (m_paths.size() > kMax) {
        for (size_t i = kMax; i < m_paths.size(); ++i) m_when.erase(m_paths[i]);
        m_paths.resize(kMax);
    }
    {   // just opened: it is there
        std::lock_guard<std::mutex> lock(m_checks->mutex);
        m_checks->there[path] = true;
    }
    m_checkedAt = 0;
    save();
    macNoteRecentFile(path);
}

void RecentFiles::clear() {
    m_paths.clear();
    m_when.clear();
    m_existing.clear();
    save();
    macClearRecentFiles();
}

void RecentFiles::remove(const std::string& path) {
    m_paths.erase(std::remove(m_paths.begin(), m_paths.end(), path), m_paths.end());
    m_when.erase(path);
    m_existing.erase(std::remove(m_existing.begin(), m_existing.end(), path), m_existing.end());
    save();
}

bool RecentFiles::takeChanged() {
    std::lock_guard<std::mutex> lock(m_checks->mutex);
    const bool c = m_checks->changed;
    m_checks->changed = false;
    return c;
}

const std::vector<std::string>& RecentFiles::existing() {
    // checked at most every few seconds: the idle screen asks every frame
    const unsigned long long now = SDL_GetTicks();
    if (m_checkedAt == 0 || now - m_checkedAt > 3000) {
        m_checkedAt = now ? now : 1;
        std::lock_guard<std::mutex> lock(m_checks->mutex);
        for (const std::string& p : m_paths) {
            if (!m_checks->pending.insert(p).second) continue;  // (still waiting for its answer)
            // one thread per file, detached: a file on a share that doesn't answer holds up
            // neither the window nor the other files, nor quitting
            std::thread([checks = m_checks, wake = m_wake, p] {
                std::error_code ec;
                const bool there = std::filesystem::is_regular_file(utf8Path(p), ec);
                bool changed;
                {
                    std::lock_guard<std::mutex> lock(checks->mutex);
                    auto it = checks->there.find(p);
                    changed = it == checks->there.end() || it->second != there;
                    checks->there[p] = there;
                    checks->pending.erase(p);
                    if (changed) checks->changed = true;
                }
                if (changed && wake) wake();
            }).detach();
        }
    }
    m_existing.clear();
    {
        std::lock_guard<std::mutex> lock(m_checks->mutex);
        for (const std::string& p : m_paths) {
            auto it = m_checks->there.find(p);
            if (it != m_checks->there.end() && it->second) m_existing.push_back(p);
        }
    }
    return m_existing;
}
