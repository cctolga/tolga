#pragma once
// Names given to addresses that have none worth showing: a media server's files are called by a
// number ("http://nas:8200/MediaItems/74.mkv"), and the server's own title is used instead, in
// the playlist, the next-episode card, the subtitle search, the recent list and everywhere else
// a name is shown. Kept in a file (one "address<TAB>title" a line), so the recent list and the
// last playlist still have them after a restart.

#include "Paths.h"  // utf8Path: the file opened by its UTF-8 name on Windows too

#include <fstream>
#include <map>
#include <mutex>
#include <string>

struct GivenTitles {
    std::mutex mutex;
    std::map<std::string, std::string> titles;
    std::string file;
    static GivenTitles& get() {
        static GivenTitles g;
        return g;
    }
};

// reads the names kept before; `file` is where new ones are added (UTF-8 path)
inline void loadGivenTitles(const std::string& file) {
    GivenTitles& g = GivenTitles::get();
    std::lock_guard<std::mutex> lock(g.mutex);
    g.file = file;
    if (file.empty()) return;
    std::ifstream in(utf8Path(file));
    std::map<std::string, std::string> all;
    size_t lines = 0;
    for (std::string line; std::getline(in, line); ++lines) {
        const size_t tab = line.find('\t');
        if (tab != std::string::npos && tab > 0) all[line.substr(0, tab)] = line.substr(tab + 1);
    }
    g.titles = all;
    if (lines > 3000 || lines > all.size() * 2 + 50) {  // (grown with repeats: written again, each once)
        std::ofstream out(utf8Path(file), std::ios::trunc);
        for (const auto& [path, title] : all) out << path << '\t' << title << '\n';
    }
}

inline void setGivenTitle(const std::string& path, const std::string& title) {
    if (path.empty() || title.empty() || path.find_first_of("\t\n") != std::string::npos) return;
    std::string clean = title;
    for (char& c : clean)
        if (c == '\t' || c == '\n' || c == '\r') c = ' ';
    GivenTitles& g = GivenTitles::get();
    std::lock_guard<std::mutex> lock(g.mutex);
    auto it = g.titles.find(path);
    if (it != g.titles.end() && it->second == clean) return;
    g.titles[path] = clean;
    if (!g.file.empty()) std::ofstream(utf8Path(g.file), std::ios::app) << path << '\t' << clean << '\n';
}

// the name given to `path`, "" if none
inline std::string givenTitle(const std::string& path) {
    GivenTitles& g = GivenTitles::get();
    std::lock_guard<std::mutex> lock(g.mutex);
    const auto it = g.titles.find(path);
    return it == g.titles.end() ? std::string() : it->second;
}
