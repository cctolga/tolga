#include "PhoneShare.h"

#import <AVFoundation/AVFoundation.h>
#import <MediaPlayer/MediaPlayer.h>
#import <Photos/Photos.h>
#import <UIKit/UIKit.h>

#include <nlohmann/json.hpp>

#include <sys/stat.h>
#include <unistd.h>

#include <atomic>
#include <cctype>
#include <chrono>
#include <cstdio>
#include <fstream>
#include <map>
#include <memory>
#include <mutex>

#ifndef TOLGA_VERSION
#define TOLGA_VERSION "0"
#endif

namespace phoneshare {
namespace {

struct Share {
    RemoteServer server;
    std::string configDir, id, token, name;
    std::function<void()> wake;
    // what is given out: key -> path ("photos:<id>", "music:<id>" for those)
    std::mutex mutex;
    nlohmann::json recent = nlohmann::json::array(), photos = nlohmann::json::array(), music = nlohmann::json::array();
    nlohmann::json now;   // null: nothing plays here
    std::map<std::string, std::string> files, ownFiles, libraryFiles, extra;
    std::string state = "{}";
    std::atomic<bool> listing{false};
    std::atomic<uint64_t> gen{0};
};
Share* s = nullptr;
std::mutex exportMutex;   // (one copy out of Photos or Music at a time)

std::string keyOf(const std::string& path) {
    uint64_t h = 1469598103934665603ULL;
    for (unsigned char c : path) h = (h ^ c) * 1099511628211ULL;
    char k[20];
    std::snprintf(k, sizeof k, "%016llx", static_cast<unsigned long long>(h));
    return k;
}

std::string kept(const std::string& file, const std::function<std::string()> make) {
    std::ifstream in(file);
    std::string v;
    std::getline(in, v);
    if (v.size() >= 16) return v;
    v = make();
    std::ofstream(file, std::ios::trunc) << v << '\n';
    return v;
}

std::string randomHex(int n) {
    std::string t;
    static const char* hex = "0123456789abcdef";
    for (int i = 0; i < n; ++i) t += hex[arc4random_uniform(16)];
    return t;
}

std::string urlEncode(const std::string& v) {
    std::string out;
    static const char* hex = "0123456789ABCDEF";
    for (unsigned char ch : v) {
        if (std::isalnum(ch) || ch == '-' || ch == '_' || ch == '.' || ch == '~') out += char(ch);
        else { out += '%'; out += hex[ch >> 4]; out += hex[ch & 15]; }
    }
    return out;
}

std::string str(NSString* v) { return v ? std::string(v.UTF8String) : std::string(); }

// the library as the server gives it (under s->mutex)
void publish() {
    nlohmann::json j;
    j["api"] = 1;
    j["recent"] = s->recent;
    j["playlist"] = nlohmann::json::array();
    j["photos"] = s->photos;
    j["music"] = s->music;
    if (!s->now.is_null()) j["now"] = s->now;
    s->files = s->ownFiles;
    s->files.insert(s->libraryFiles.begin(), s->libraryFiles.end());
    s->files.insert(s->extra.begin(), s->extra.end());
    s->server.setLibrary(j.dump(), s->files);
}

// Photos' videos and Music's songs, read on a thread (a big library takes a moment)
void readLibraries() {
    if (!s || s->listing.exchange(true)) return;
    const uint64_t gen = s->gen;
    dispatch_async(dispatch_get_global_queue(QOS_CLASS_UTILITY, 0), ^{
        @autoreleasepool {
            const auto t0 = std::chrono::steady_clock::now();
            nlohmann::json photos = nlohmann::json::array(), music = nlohmann::json::array();
            std::map<std::string, std::string> files;
            const PHAuthorizationStatus ps = [PHPhotoLibrary authorizationStatusForAccessLevel:PHAccessLevelReadWrite];
            if (ps == PHAuthorizationStatusAuthorized || ps == PHAuthorizationStatusLimited) {
                PHFetchOptions* o = [PHFetchOptions new];
                o.sortDescriptors = @[[NSSortDescriptor sortDescriptorWithKey:@"creationDate" ascending:NO]];
                o.fetchLimit = 300;
                PHFetchResult<PHAsset*>* r = [PHAsset fetchAssetsWithMediaType:PHAssetMediaTypeVideo options:o];
                NSDateFormatter* df = [NSDateFormatter new];
                df.dateStyle = NSDateFormatterMediumStyle;
                df.timeStyle = NSDateFormatterShortStyle;
                for (PHAsset* a in r) {
                    const std::string path = "photos:" + str(a.localIdentifier);
                    const std::string key = keyOf(path);
                    NSArray<PHAssetResource*>* res = [PHAssetResource assetResourcesForAsset:a];
                    std::string name = res.count ? str(res.firstObject.originalFilename) : std::string("Video.mov");
                    photos.push_back({{"k", key}, {"n", name}, {"t", str(a.creationDate ? [df stringFromDate:a.creationDate] : @"")},
                                      {"dur", a.duration}});
                    files[key] = path;
                }
            }
            if (MPMediaLibrary.authorizationStatus == MPMediaLibraryAuthorizationStatusAuthorized) {
                MPMediaQuery* q = [MPMediaQuery songsQuery];
                [q addFilterPredicate:[MPMediaPropertyPredicate predicateWithValue:@NO forProperty:MPMediaItemPropertyIsCloudItem]];
                int n = 0;
                for (MPMediaItem* it in q.items) {
                    if (!it.assetURL || it.hasProtectedAsset) continue;   // (Apple Music's: can't be played elsewhere)
                    const std::string path = "music:" + std::to_string(it.persistentID);
                    const std::string key = keyOf(path);
                    const std::string title = str(it.title), artist = str(it.artist);
                    music.push_back({{"k", key}, {"n", (artist.empty() ? title : artist + " - " + title) + ".m4a"}, {"t", title},
                                     {"a", artist}, {"dur", it.playbackDuration}});
                    files[key] = path;
                    if (++n >= 2000) break;
                }
            }
            std::fprintf(stderr, "[share] Photos: %zu videos, Music: %zu songs (%.0f ms)\n", photos.size(), music.size(),
                         std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count());
            if (!s || s->gen != gen) return;
            {
                std::lock_guard<std::mutex> lock(s->mutex);
                s->photos = photos;
                s->music = music;
                s->libraryFiles = files;
                publish();
            }
            s->listing = false;
        }
    });
}

bool readableFile(const std::string& path) {
    FILE* f = std::fopen(path.c_str(), "rb");
    if (!f) return false;
    char b;
    const bool ok = std::fread(&b, 1, 1, f) == 1;
    std::fclose(f);
    return ok;
}

std::string exportDir() {
    NSString* d = [NSTemporaryDirectory() stringByAppendingPathComponent:@"link-export"];
    [[NSFileManager defaultManager] createDirectoryAtPath:d withIntermediateDirectories:YES attributes:nil error:nil];
    return str(d);
}

// copied out with AVFoundation (a song as M4A, a video as it is); waits for it
bool exportAsset(AVAsset* asset, NSString* preset, AVFileType type, const std::string& to) {
    AVAssetExportSession* ex = [[AVAssetExportSession alloc] initWithAsset:asset presetName:preset];
    if (!ex) return false;
    const std::string tmp = to + ".part";
    std::remove(tmp.c_str());
    ex.outputURL = [NSURL fileURLWithPath:@(tmp.c_str())];
    ex.outputFileType = type;
    dispatch_semaphore_t done = dispatch_semaphore_create(0);
    [ex exportAsynchronouslyWithCompletionHandler:^{ dispatch_semaphore_signal(done); }];
    dispatch_semaphore_wait(done, dispatch_time(DISPATCH_TIME_NOW, int64_t(900) * NSEC_PER_SEC));
    if (ex.status != AVAssetExportSessionStatusCompleted) {
        std::fprintf(stderr, "[share] copying out failed: %s\n", str(ex.error.localizedDescription).c_str());
        [ex cancelExport];
        std::remove(tmp.c_str());
        return false;
    }
    return std::rename(tmp.c_str(), to.c_str()) == 0;
}

std::string photoFile(const std::string& localId, const std::function<void(double)>& told = {}) {
    PHFetchResult<PHAsset*>* r = [PHAsset fetchAssetsWithLocalIdentifiers:@[@(localId.c_str())] options:nil];
    PHAsset* a = r.firstObject;
    if (!a) {
        std::fprintf(stderr, "[share] Photos video %s: not found (no access to it?)\n", localId.c_str());
        return {};
    }
    const std::string copy = exportDir() + "/" + keyOf(localId) + ".mov";
    if (readableFile(copy)) return copy;
    std::fprintf(stderr, "[share] Photos video %s: asking Photos for it (%.0f s, %lux%lu)\n", localId.c_str(), a.duration,
                 (unsigned long)a.pixelWidth, (unsigned long)a.pixelHeight);
    PHVideoRequestOptions* o = [PHVideoRequestOptions new];
    o.networkAccessAllowed = YES;   // (an iCloud one comes down first)
    o.version = PHVideoRequestOptionsVersionCurrent;
    o.deliveryMode = PHVideoRequestOptionsDeliveryModeHighQualityFormat;
    // (an iCloud one comes down first: how far, every tenth)
    __block int tenths = -1;
    std::function<void(double)> tell = told;
    o.progressHandler = ^(double progress, NSError* error, BOOL*, NSDictionary*) {
        if (tell) tell(progress);
        const int t = int(progress * 10.0);
        if (t != tenths || error) {
            tenths = t;
            std::fprintf(stderr, "[share] Photos video: from iCloud %d%%%s%s\n", int(progress * 100.0), error ? ": " : "",
                         error ? str(error.localizedDescription).c_str() : "");
        }
    };
    __block AVAsset* got = nil;
    __block NSDictionary* gotInfo = nil;
    dispatch_semaphore_t done = dispatch_semaphore_create(0);
    [[PHImageManager defaultManager] requestAVAssetForVideo:a options:o
                                              resultHandler:^(AVAsset* asset, AVAudioMix*, NSDictionary* info) {
                                                  got = asset;
                                                  gotInfo = info;
                                                  dispatch_semaphore_signal(done);
                                              }];
    const long waited = dispatch_semaphore_wait(done, dispatch_time(DISPATCH_TIME_NOW, int64_t(300) * NSEC_PER_SEC));
    if (!got) {
        NSError* e = gotInfo[PHImageErrorKey];
        std::fprintf(stderr, "[share] Photos video %s: Photos gave nothing (%s%s%s)\n", localId.c_str(),
                     waited ? "no answer in 300 s" : "answered", e ? ": " : "", e ? str(e.localizedDescription).c_str() : "");
        return {};
    }
    std::fprintf(stderr, "[share] Photos video %s: Photos gave a %s\n", localId.c_str(), str(NSStringFromClass([got class])).c_str());
    if ([got isKindOfClass:[AVURLAsset class]]) {
        const std::string path = str(((AVURLAsset*)got).URL.path);
        if (readableFile(path)) {
            std::fprintf(stderr, "[share] Photos video %s: read where it is (%s)\n", localId.c_str(), path.c_str());
            return path;
        }
    }
    // an edited one (a composition), or one the app can't read in place: copied out
    std::fprintf(stderr, "[share] Photos video %s: copying it out\n", localId.c_str());
    const bool plain = [got isKindOfClass:[AVURLAsset class]];
    return exportAsset(got, plain ? AVAssetExportPresetPassthrough : AVAssetExportPresetHighestQuality, AVFileTypeQuickTimeMovie, copy)
               ? copy : std::string();
}

std::string songFile(const std::string& pid) {
    const std::string copy = exportDir() + "/" + pid + ".m4a";
    if (readableFile(copy)) return copy;
    MPMediaQuery* q = [MPMediaQuery songsQuery];
    [q addFilterPredicate:[MPMediaPropertyPredicate predicateWithValue:@(std::strtoull(pid.c_str(), nullptr, 10))
                                                           forProperty:MPMediaItemPropertyPersistentID]];
    MPMediaItem* it = q.items.firstObject;
    if (!it.assetURL) return {};
    std::fprintf(stderr, "[share] song %s: copying it out of Music\n", str(it.title).c_str());
    AVURLAsset* asset = [AVURLAsset URLAssetWithURL:it.assetURL options:nil];
    return exportAsset(asset, AVAssetExportPresetAppleM4A, AVFileTypeAppleM4A, copy) ? copy : std::string();
}

}  // namespace

bool start(const std::string& configDir, std::function<void()> wake) {
    if (s && s->server.running()) return true;
    if (!s) s = new Share;
    s->configDir = configDir;
    s->wake = std::move(wake);
    s->id = kept(configDir + "share-id.txt", [] { return randomHex(32); });
    s->token = kept(configDir + "share-token.txt", [] { return newRemoteToken(); });
    s->name = str([UIDevice currentDevice].name);
    if (s->name.empty()) s->name = "iPhone";
    std::string error;
    if (!s->server.start(7480, s->token, s->wake, error)) {
        std::fprintf(stderr, "[share] can't listen: %s\n", error.c_str());
        return false;
    }
    const bool pad = [UIDevice currentDevice].userInterfaceIdiom == UIUserInterfaceIdiomPad;
    s->server.setInfo(nlohmann::json{{"api", 1}, {"id", s->id}, {"name", s->name}, {"app", "Tolga Player"},
                                     {"version", TOLGA_VERSION}, {"os", pad ? "iPadOS" : "iOS"}, {"kind", "phone"}}.dump());
    s->server.setResolver([](const std::string& path) { return readable(path); });
    {
        std::lock_guard<std::mutex> lock(s->mutex);
        s->server.setState(s->state);
        publish();
    }
    std::fprintf(stderr, "[share] this phone's files are offered at %s\n", address().c_str());
    readLibraries();
    return true;
}

void stop() {
    if (!s) return;
    ++s->gen;
    s->listing = false;
    s->server.stop();
}

bool running() { return s && s->server.running(); }
std::string id() { return s ? s->id : std::string(); }
std::string name() { return s ? s->name : std::string(); }

std::string address() {
    if (!running()) return {};
    const std::string ip = localNetworkAddress();
    if (ip.empty()) return {};
    return "http://" + ip + ":" + std::to_string(s->server.port()) + "/" + s->token + "/";
}

void setPosters(std::function<int(const std::string&, const std::string&, std::string&)> poster) {
    if (!s) return;
    s->server.setPosters(std::move(poster));
}

void setFolders(std::vector<std::pair<std::string, std::string>> roots) {
    if (!s) return;
    s->server.setSharedFolders(std::move(roots));
}

void setFiles(const std::vector<Item>& recent, const Item& now, const std::string& stateJson) {
    if (!s) return;
    nlohmann::json list = nlohmann::json::array();
    std::map<std::string, std::string> files;
    auto entry = [&](const Item& i) {
        const std::string key = keyOf(i.path);
        files[key] = i.path;
        nlohmann::json e{{"k", key}, {"n", i.name}, {"pos", i.pos}, {"dur", i.dur}};
        if (!i.title.empty()) e["t"] = i.title;
        if (i.when > 0) e["w"] = i.when;
        return e;
    };
    for (const Item& i : recent) list.push_back(entry(i));
    std::lock_guard<std::mutex> lock(s->mutex);
    const nlohmann::json nowJ = now.path.empty() ? nlohmann::json() : entry(now);
    if (list == s->recent && nowJ == s->now && files == s->ownFiles && stateJson == s->state) return;
    s->recent = list;
    s->now = nowJ;
    s->ownFiles = files;
    if (stateJson != s->state) {
        s->state = stateJson;
        s->server.setState(stateJson);
    }
    publish();
}

std::string fileUrl(const std::string& path, const std::string& fileName) {
    const std::string base = address();
    if (base.empty() || path.empty()) return {};
    const std::string key = keyOf(path);
    {
        std::lock_guard<std::mutex> lock(s->mutex);
        if (s->files.find(key) == s->files.end()) {
            s->extra[key] = path;
            publish();
        }
    }
    return base + "file/" + key + "/" + urlEncode(fileName);
}

std::string lookup(const std::string& key) {
    if (!s) return {};
    std::lock_guard<std::mutex> lock(s->mutex);
    const auto it = s->files.find(key);
    return it == s->files.end() ? std::string() : it->second;
}

std::string readable(const std::string& path, const std::function<void(double)>& progress) {
    @autoreleasepool {
        if (path.rfind("photos:", 0) == 0 || path.rfind("music:", 0) == 0) {
            std::unique_lock<std::mutex> lock(exportMutex, std::try_to_lock);
            if (!lock.owns_lock()) {   // (one is being copied out already: a computer's, say)
                std::fprintf(stderr, "[share] %s: waiting for another copy to end\n", path.c_str());
                lock.lock();
            }
            const auto t0 = std::chrono::steady_clock::now();
            const std::string file = path[0] == 'p' ? photoFile(path.substr(7), progress) : songFile(path.substr(6));
            std::fprintf(stderr, "[share] %s -> %s (%.0f ms)\n", path.c_str(), file.empty() ? "nothing" : file.c_str(),
                         std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count());
            return file;
        }
        return path;
    }
}

std::vector<RemoteCommand> takeCommands() { return s ? s->server.takeCommands() : std::vector<RemoteCommand>{}; }

void askAccess() {
    static bool asked = false;
    if (asked) return;
    asked = true;
    if ([PHPhotoLibrary authorizationStatusForAccessLevel:PHAccessLevelReadWrite] == PHAuthorizationStatusNotDetermined) {
        [PHPhotoLibrary requestAuthorizationForAccessLevel:PHAccessLevelReadWrite
                                                   handler:^(PHAuthorizationStatus st) {
                                                       std::fprintf(stderr, "[share] Photos access: %d\n", int(st));
                                                       dispatch_async(dispatch_get_main_queue(), ^{
                                                           if (s && s->listing) s->listing = false;
                                                           readLibraries();
                                                           // (Music's question after this one, not over it)
                                                           if (MPMediaLibrary.authorizationStatus == MPMediaLibraryAuthorizationStatusNotDetermined)
                                                               [MPMediaLibrary requestAuthorization:^(MPMediaLibraryAuthorizationStatus m) {
                                                                   std::fprintf(stderr, "[share] Music access: %d\n", int(m));
                                                                   dispatch_async(dispatch_get_main_queue(), ^{ readLibraries(); });
                                                               }];
                                                       });
                                                   }];
    } else if (MPMediaLibrary.authorizationStatus == MPMediaLibraryAuthorizationStatusNotDetermined) {
        [MPMediaLibrary requestAuthorization:^(MPMediaLibraryAuthorizationStatus m) {
            std::fprintf(stderr, "[share] Music access: %d\n", int(m));
            dispatch_async(dispatch_get_main_queue(), ^{ readLibraries(); });
        }];
    }
}

}  // namespace phoneshare
