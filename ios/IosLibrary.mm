#include "IosLibrary.h"

#include "MediaUtils.h"  // mediaKind, naturalLess

#import <Foundation/Foundation.h>

#include <nlohmann/json.hpp>

#include <algorithm>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <mutex>

#include <sys/stat.h>
#include <ctime>

namespace {

struct Entry {
    std::string path, name, bookmark;  // bookmark: base64
    bool folder = false;
    long long when = 0;  // when it was opened (unix seconds)
};

constexpr size_t kMaxFiles = 40, kMaxFolders = 20;

std::mutex g_mutex;
std::string g_file;
std::vector<Entry> g_entries;  // files, most recent first, then the folders

NSString* ns(const std::string& s) { return [NSString stringWithUTF8String:s.c_str()] ?: @""; }

std::string makeBookmark(const std::string& path) {
    NSError* err = nil;
    NSData* data = [[NSURL fileURLWithPath:ns(path)] bookmarkDataWithOptions:0
                                               includingResourceValuesForKeys:nil
                                                                relativeToURL:nil
                                                                        error:&err];
    if (!data) {
        std::fprintf(stderr, "[library] no bookmark for %s: %s\n", path.c_str(), err.localizedDescription.UTF8String);
        return {};
    }
    return [data base64EncodedStringWithOptions:0].UTF8String;
}

// the place the bookmark leads to now, opened for reading ("" if gone)
std::string resolve(const std::string& bookmark, bool& stale) {
    stale = false;
    NSData* data = [[NSData alloc] initWithBase64EncodedString:ns(bookmark) options:0];
    if (!data) return {};
    BOOL isStale = NO;
    NSError* err = nil;
    NSURL* url = [NSURL URLByResolvingBookmarkData:data options:0 relativeToURL:nil bookmarkDataIsStale:&isStale error:&err];
    if (!url) {
        std::fprintf(stderr, "[library] bookmark: %s\n", err.localizedDescription.UTF8String);
        return {};
    }
    stale = isStale;
    [url startAccessingSecurityScopedResource];  // kept open while the app runs, like a picked file
    return url.path.UTF8String;
}

void save() {
    nlohmann::json list = nlohmann::json::array();
    for (const Entry& e : g_entries)
        list.push_back({{"path", e.path}, {"name", e.name}, {"bookmark", e.bookmark}, {"folder", e.folder}, {"when", e.when}});
    std::ofstream out(g_file, std::ios::trunc);
    out << list.dump(1);
}

std::string nameOf(const std::string& path) {
    const size_t slash = path.find_last_of('/');
    return slash == std::string::npos ? path : path.substr(slash + 1);
}

void note(const std::string& path, bool folder) {
    if (path.empty() || path.find("://") != std::string::npos) return;
    Entry e{path, nameOf(path), makeBookmark(path), folder, static_cast<long long>(time(nullptr))};
    if (e.bookmark.empty()) return;
    std::lock_guard<std::mutex> lock(g_mutex);
    g_entries.erase(std::remove_if(g_entries.begin(), g_entries.end(), [&](const Entry& x) { return x.path == path; }),
                    g_entries.end());
    g_entries.insert(g_entries.begin(), e);
    size_t files = 0, folders = 0;
    g_entries.erase(std::remove_if(g_entries.begin(), g_entries.end(),
                                   [&](const Entry& x) { return x.folder ? ++folders > kMaxFolders : ++files > kMaxFiles; }),
                    g_entries.end());
    save();
}

}  // namespace

namespace library {

void init(const std::string& configDir) {
    std::lock_guard<std::mutex> lock(g_mutex);
    g_file = configDir + "recent-ios.json";
    std::ifstream in(g_file);
    const nlohmann::json list = nlohmann::json::parse(in, nullptr, false);
    if (!list.is_array()) return;
    int folders = 0;
    // an older list has no times: taken as a second apart before the list was last written
    long long written = static_cast<long long>(time(nullptr));
    struct stat st{};
    if (stat(g_file.c_str(), &st) == 0) written = static_cast<long long>(st.st_mtime);
    long long files = 0;
    for (const auto& j : list) {
        Entry e;
        e.path = j.value("path", "");
        e.name = j.value("name", "");
        e.bookmark = j.value("bookmark", "");
        e.folder = j.value("folder", false);
        e.when = j.value("when", 0LL);
        if (e.path.empty() || e.bookmark.empty()) continue;
        if (!e.folder && e.when <= 0) e.when = written - files;
        if (!e.folder) ++files;
        if (e.folder) {   // opened now: the files in it (and the next episodes) can be read
            bool stale = false;
            const std::string now = resolve(e.bookmark, stale);
            if (now.empty()) continue;
            if (now != e.path || stale) {
                e.path = now;
                e.bookmark = makeBookmark(now);
            }
            ++folders;
        }
        g_entries.push_back(e);
    }
    std::fprintf(stderr, "[library] %zu recent, %d folders open\n", g_entries.size() - folders, folders);
}

void noteOpened(const std::string& path) { note(path, false); }
void noteFolder(const std::string& path) { note(path, true); }

std::vector<std::string> folders() {
    std::lock_guard<std::mutex> lock(g_mutex);
    std::vector<std::string> out;
    for (const Entry& e : g_entries)
        if (e.folder) out.push_back(e.path);
    return out;
}

std::vector<RecentItem> recent() {
    std::lock_guard<std::mutex> lock(g_mutex);
    std::vector<RecentItem> out;
    for (const Entry& e : g_entries)
        if (!e.folder) out.push_back({e.path, e.name, e.when});
    return out;
}

std::string reopen(const RecentItem& item) {
    std::string bookmark;
    {
        std::lock_guard<std::mutex> lock(g_mutex);
        for (const Entry& e : g_entries)
            if (!e.folder && e.path == item.path) bookmark = e.bookmark;
    }
    if (bookmark.empty()) return {};
    bool stale = false;
    const std::string now = resolve(bookmark, stale);
    std::error_code ec;
    if (now.empty() || !std::filesystem::exists(now, ec)) {
        std::fprintf(stderr, "[library] %s is gone\n", item.path.c_str());
        return {};
    }
    std::fprintf(stderr, "[library] reopened %s%s\n", now.c_str(), stale ? " (bookmark renewed)" : "");
    return now;
}

void forget(const std::string& path) {
    std::lock_guard<std::mutex> lock(g_mutex);
    g_entries.erase(std::remove_if(g_entries.begin(), g_entries.end(),
                                   [&](const Entry& x) { return !x.folder && x.path == path; }),
                    g_entries.end());
    save();
}

void clear() {
    std::lock_guard<std::mutex> lock(g_mutex);
    g_entries.erase(std::remove_if(g_entries.begin(), g_entries.end(), [](const Entry& x) { return !x.folder; }),
                    g_entries.end());
    save();
}

std::vector<std::string> mediaIn(const std::string& folder) {
    std::vector<std::pair<std::string, std::string>> files;  // name, path
    std::error_code ec;
    for (auto it = std::filesystem::directory_iterator(folder, ec); !ec && it != std::filesystem::directory_iterator();
         it.increment(ec)) {
        std::error_code fe;
        if (!it->is_regular_file(fe)) continue;
        const std::string name = it->path().filename().string();
        if (name.empty() || name[0] == '.' || mediaKind(name) == 0) continue;
        files.emplace_back(name, it->path().string());
        if (files.size() >= 3000) break;
    }
    std::sort(files.begin(), files.end(), [](const auto& a, const auto& b) { return naturalLess(a.first, b.first); });
    std::vector<std::string> out;
    for (const auto& f : files) out.push_back(f.second);
    return out;
}

}  // namespace library
