#include "RecentFiles.h"
#include "MacWindow.h"
#include "Paths.h"

#include <SDL3/SDL.h>

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <thread>

RecentFiles::RecentFiles(std::string configDir, std::function<void()> wake) : m_wake(std::move(wake)) {
    if (!configDir.empty()) m_file = configDir + "recent.txt";
    load();
}

void RecentFiles::load() {
    m_paths.clear();
    if (m_file.empty()) return;
    std::ifstream in(utf8Path(m_file));
    std::string line;
    while (std::getline(in, line) && m_paths.size() < kMax) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (!line.empty()) m_paths.push_back(line);
    }
}

void RecentFiles::save() const {
    if (m_file.empty()) return;
    const std::string tmp = m_file + ".tmp";
    {
        std::ofstream out(utf8Path(tmp), std::ios::trunc);
        for (const std::string& p : m_paths) out << p << '\n';
        if (!out) return;
    }
    std::error_code ec;
    std::filesystem::rename(utf8Path(tmp), utf8Path(m_file), ec);
}

void RecentFiles::add(const std::string& path) {
    if (path.empty() || path.find("://") != std::string::npos) return;  // streams are not files
    m_paths.erase(std::remove(m_paths.begin(), m_paths.end(), path), m_paths.end());
    m_paths.insert(m_paths.begin(), path);
    if (m_paths.size() > kMax) m_paths.resize(kMax);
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
    m_existing.clear();
    save();
    macClearRecentFiles();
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
