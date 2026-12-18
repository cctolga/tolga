#include "IosDownloads.h"

#import <Foundation/Foundation.h>

#include <nlohmann/json.hpp>

#include <cstdio>
#include <fstream>
#include <mutex>

namespace {

struct Entry {
    downloads::Item item;
    std::string url, subsUrl;
};

std::mutex g_mutex;
std::vector<Entry> g_list;   // the newest first
std::vector<downloads::Item> g_finished, g_failed;
std::string g_file;
NSURLSession* g_session = nil;

void save() {   // (g_mutex held)
    nlohmann::json list = nlohmann::json::array();
    for (const Entry& e : g_list) {
        const downloads::Item& i = e.item;
        list.push_back({{"id", i.id}, {"name", i.name}, {"computer", i.computer}, {"pos", i.pos}, {"dur", i.dur},
                        {"total", i.total}, {"state", int(i.state)}, {"path", i.path}, {"error", i.error},
                        {"url", e.url}, {"subs", e.subsUrl}});
    }
    std::ofstream out(g_file, std::ios::trunc);
    out << list.dump(1, ' ', false, nlohmann::json::error_handler_t::replace);
}

Entry* entryOf(const std::string& id) {   // (g_mutex held)
    for (Entry& e : g_list)
        if (e.item.id == id) return &e;
    return nullptr;
}

std::string downloadsFolder() {
    NSString* docs = NSSearchPathForDirectoriesInDomains(NSDocumentDirectory, NSUserDomainMask, YES).firstObject;
    NSString* dir = [docs stringByAppendingPathComponent:@"Downloads"];
    [[NSFileManager defaultManager] createDirectoryAtPath:dir withIntermediateDirectories:YES attributes:nil error:nil];
    return dir.UTF8String;
}

std::string stemOf(const std::string& name) {
    const size_t dot = name.find_last_of('.');
    return dot == std::string::npos || dot == 0 ? name : name.substr(0, dot);
}

// "Film.mkv", or "Film (2).mkv" when there is one already
std::string freePath(const std::string& folder, const std::string& name) {
    NSFileManager* fm = [NSFileManager defaultManager];
    std::string path = folder + "/" + name;
    const size_t dot = name.find_last_of('.');
    const std::string stem = stemOf(name), ext = dot == std::string::npos ? "" : name.substr(dot);
    for (int n = 2; [fm fileExistsAtPath:[NSString stringWithUTF8String:path.c_str()]]; ++n)
        path = folder + "/" + stem + " (" + std::to_string(n) + ")" + ext;
    return path;
}

int64_t freeSpace() {
    NSDictionary* a = [[NSFileManager defaultManager] attributesOfFileSystemForPath:NSHomeDirectory() error:nil];
    NSNumber* n = a[NSFileSystemFreeSize];
    return n ? n.longLongValue : -1;
}

// the subtitle files beside the film there, next to it here under its name here
int fetchSubtitles(const std::string& subsUrl, const std::string& originalName, const std::string& filmPath) {
    if (subsUrl.empty()) return 0;
    NSData* data = [NSData dataWithContentsOfURL:[NSURL URLWithString:[NSString stringWithUTF8String:subsUrl.c_str()]]];
    if (!data) {
        std::fprintf(stderr, "[download] the subtitle list didn't come: %s\n", subsUrl.c_str());
        return 0;
    }
    const nlohmann::json j = nlohmann::json::parse(std::string(static_cast<const char*>(data.bytes), data.length), nullptr, false);
    if (!j.is_object()) return 0;
    const std::string base = subsUrl.substr(0, subsUrl.rfind("subs/"));   // http://<ip>:<port>/<secret>/
    const std::string there = stemOf(originalName);
    const std::string folder = filmPath.substr(0, filmPath.find_last_of('/'));
    const std::string here = stemOf(filmPath.substr(filmPath.find_last_of('/') + 1));
    int n = 0;
    for (const auto& s : j.value("subs", nlohmann::json::array())) {
        const std::string key = s.value("k", ""), name = s.value("n", "");
        if (key.empty() || name.size() <= there.size()) continue;
        NSString* enc = [[NSString stringWithUTF8String:name.c_str()]
            stringByAddingPercentEncodingWithAllowedCharacters:[NSCharacterSet URLPathAllowedCharacterSet]];
        NSURL* u = [NSURL URLWithString:[NSString stringWithFormat:@"%sfile/%s/%@", base.c_str(), key.c_str(), enc]];
        NSData* sub = u ? [NSData dataWithContentsOfURL:u] : nil;
        if (!sub) {
            std::fprintf(stderr, "[download] subtitle file %s didn't come\n", name.c_str());
            continue;
        }
        const std::string to = folder + "/" + here + name.substr(there.size());   // ("Film.tr.srt" -> "<here>.tr.srt")
        [sub writeToFile:[NSString stringWithUTF8String:to.c_str()] atomically:YES];
        std::fprintf(stderr, "[download] subtitle file: %s\n", to.c_str());
        ++n;
    }
    return n;
}

}  // namespace

// ---------------------------------------------------------------- the session's delegate

@interface TolgaDownloadDelegate : NSObject <NSURLSessionDownloadDelegate>
@end

@implementation TolgaDownloadDelegate

- (void)URLSession:(NSURLSession*)session
                 downloadTask:(NSURLSessionDownloadTask*)task
                 didWriteData:(int64_t)written
            totalBytesWritten:(int64_t)soFar
    totalBytesExpectedToWrite:(int64_t)total {
    const std::string id = task.taskDescription.UTF8String ?: "";
    bool cancelIt = false;
    {
        std::lock_guard<std::mutex> lock(g_mutex);
        Entry* e = entryOf(id);
        if (!e) return;
        const bool first = e->item.total <= 0 && total > 0;
        e->item.bytes = soFar;
        if (total > 0) e->item.total = total;
        // (once its size is known: room for it here, with some left over?)
        if (first) {
            const int64_t room = freeSpace();
            std::fprintf(stderr, "[download] %s: %.1f MB, %.1f MB free\n", e->item.name.c_str(), total / 1e6, room / 1e6);
            if (room >= 0 && total > room - 200LL * 1000 * 1000) {
                e->item.state = downloads::Item::Failed;
                e->item.error = "Not enough space";
                g_failed.push_back(e->item);
                save();
                cancelIt = true;
            }
        }
    }
    if (cancelIt) [task cancel];
}

- (void)URLSession:(NSURLSession*)session downloadTask:(NSURLSessionDownloadTask*)task didFinishDownloadingToURL:(NSURL*)location {
    const std::string id = task.taskDescription.UTF8String ?: "";
    const NSInteger status = [task.response isKindOfClass:[NSHTTPURLResponse class]] ? ((NSHTTPURLResponse*)task.response).statusCode : 0;
    std::string name, subsUrl;
    {
        std::lock_guard<std::mutex> lock(g_mutex);
        Entry* e = entryOf(id);
        if (!e || e->item.state != downloads::Item::Running) return;
        if (status != 200 && status != 206) {
            e->item.state = downloads::Item::Failed;
            e->item.error = "The computer didn't give the file";
            std::fprintf(stderr, "[download] %s: the computer answered %ld\n", e->item.name.c_str(), long(status));
            g_failed.push_back(e->item);
            save();
            return;
        }
        name = e->item.name;
        subsUrl = e->subsUrl;
    }
    // (the file at `location` is gone once this returns: moved now)
    const std::string to = freePath(downloadsFolder(), name);
    NSError* err = nil;
    if (![[NSFileManager defaultManager] moveItemAtURL:location toURL:[NSURL fileURLWithPath:[NSString stringWithUTF8String:to.c_str()]]
                                                 error:&err]) {
        std::lock_guard<std::mutex> lock(g_mutex);
        if (Entry* e = entryOf(id)) {
            e->item.state = downloads::Item::Failed;
            e->item.error = err ? err.localizedDescription.UTF8String : "It couldn't be kept";
            g_failed.push_back(e->item);
            save();
        }
        return;
    }
    const int subs = fetchSubtitles(subsUrl, name, to);
    std::fprintf(stderr, "[download] done: %s (%d subtitle file(s))\n", to.c_str(), subs);
    std::lock_guard<std::mutex> lock(g_mutex);
    if (Entry* e = entryOf(id)) {
        e->item.state = downloads::Item::Done;
        e->item.path = to;
        e->item.bytes = e->item.total;
        g_finished.push_back(e->item);
        save();
    }
}

- (void)URLSession:(NSURLSession*)session task:(NSURLSessionTask*)task didCompleteWithError:(NSError*)error {
    if (!error) return;
    const std::string id = task.taskDescription.UTF8String ?: "";
    std::lock_guard<std::mutex> lock(g_mutex);
    Entry* e = entryOf(id);
    if (!e || e->item.state != downloads::Item::Running) return;   // (cancelled here: gone, or failed already)
    std::fprintf(stderr, "[download] %s failed: %s\n", e->item.name.c_str(), error.localizedDescription.UTF8String);
    e->item.state = downloads::Item::Failed;
    e->item.error = error.localizedDescription.UTF8String;
    g_failed.push_back(e->item);
    save();
}

@end

// ---------------------------------------------------------------- the app's side

namespace downloads {

void init(const std::string& configDir) {
    {
        std::lock_guard<std::mutex> lock(g_mutex);
        g_file = configDir + "downloads.json";
        std::ifstream in(g_file);
        const nlohmann::json j = nlohmann::json::parse(in, nullptr, false);
        if (j.is_array())
            for (const auto& x : j) {
                Entry e;
                e.item.id = x.value("id", "");
                e.item.name = x.value("name", "");
                e.item.computer = x.value("computer", "");
                e.item.pos = x.value("pos", -1.0);
                e.item.dur = x.value("dur", -1.0);
                e.item.total = x.value("total", int64_t(0));
                e.item.state = downloads::Item::State(x.value("state", 2));
                e.item.path = x.value("path", "");
                e.item.error = x.value("error", "");
                e.url = x.value("url", "");
                e.subsUrl = x.value("subs", "");
                // (one finished whose file was deleted since, in the Files app: not listed)
                if (e.item.state == downloads::Item::Done &&
                    ![[NSFileManager defaultManager] fileExistsAtPath:[NSString stringWithUTF8String:e.item.path.c_str()]])
                    continue;
                if (!e.item.id.empty()) g_list.push_back(e);
            }
    }
    // the background session (the same name: the downloads iOS went on with come back to it)
    NSURLSessionConfiguration* config =
        [NSURLSessionConfiguration backgroundSessionConfigurationWithIdentifier:@"app.tolga.player.downloads"];
    config.sessionSendsLaunchEvents = YES;
    config.discretionary = NO;
    config.timeoutIntervalForRequest = 60;
    g_session = [NSURLSession sessionWithConfiguration:config delegate:[TolgaDownloadDelegate new] delegateQueue:nil];
    // a running one iOS no longer has (the app was ended while it ran): failed
    [g_session getAllTasksWithCompletionHandler:^(NSArray<NSURLSessionTask*>* tasks) {
        std::lock_guard<std::mutex> lock(g_mutex);
        int lost = 0;
        for (Entry& e : g_list) {
            if (e.item.state != downloads::Item::Running) continue;
            bool alive = false;
            for (NSURLSessionTask* t in tasks) alive |= e.item.id == (t.taskDescription.UTF8String ?: "");
            if (alive) continue;
            e.item.state = downloads::Item::Failed;
            e.item.error = "It stopped when the app was closed";
            ++lost;
        }
        std::fprintf(stderr, "[download] %zu listed, %zu going on%s\n", g_list.size(), size_t(tasks.count),
                     lost ? (", " + std::to_string(lost) + " lost").c_str() : "");
        if (lost) save();
    }];
}

void start(const std::string& id, const std::string& name, const std::string& computer, const std::string& url,
           const std::string& subsUrl, double pos, double dur) {
    NSURL* u = [NSURL URLWithString:[NSString stringWithUTF8String:url.c_str()]];
    if (!u || !g_session) return;
    {
        std::lock_guard<std::mutex> lock(g_mutex);
        if (Entry* e = entryOf(id)) {
            if (e->item.state == downloads::Item::Running || e->item.state == downloads::Item::Done) return;
            g_list.erase(g_list.begin() + (e - g_list.data()));   // (a failed one: again)
        }
        Entry e;
        e.item.id = id;
        e.item.name = name;
        e.item.computer = computer;
        e.item.pos = pos;
        e.item.dur = dur;
        e.url = url;
        e.subsUrl = subsUrl;
        g_list.insert(g_list.begin(), e);
        save();
    }
    NSURLSessionDownloadTask* task = [g_session downloadTaskWithURL:u];
    task.taskDescription = [NSString stringWithUTF8String:id.c_str()];
    [task resume];
    std::fprintf(stderr, "[download] starting %s from %s\n", name.c_str(), computer.c_str());
}

void cancel(const std::string& id) {
    {
        std::lock_guard<std::mutex> lock(g_mutex);
        Entry* e = entryOf(id);
        if (!e) return;
        std::fprintf(stderr, "[download] %s: taken off\n", e->item.name.c_str());
        g_list.erase(g_list.begin() + (e - g_list.data()));
        save();
    }
    NSString* want = [NSString stringWithUTF8String:id.c_str()];
    [g_session getAllTasksWithCompletionHandler:^(NSArray<NSURLSessionTask*>* tasks) {
        for (NSURLSessionTask* t in tasks)
            if ([t.taskDescription isEqualToString:want]) [t cancel];
    }];
}

std::vector<Item> items() {
    std::lock_guard<std::mutex> lock(g_mutex);
    std::vector<Item> out;
    for (const Entry& e : g_list) out.push_back(e.item);
    return out;
}

const Item* find(const std::vector<Item>& list, const std::string& id) {
    for (const Item& i : list)
        if (i.id == id) return &i;
    return nullptr;
}

std::vector<Item> takeFinished() {
    std::lock_guard<std::mutex> lock(g_mutex);
    std::vector<Item> out;
    out.swap(g_finished);
    return out;
}

std::vector<Item> takeFailed() {
    std::lock_guard<std::mutex> lock(g_mutex);
    std::vector<Item> out;
    out.swap(g_failed);
    return out;
}

}  // namespace downloads
