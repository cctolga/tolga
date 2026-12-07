#include "Thumbnailer.h"

#include "Ffmpeg.h"

#include <algorithm>
#include <cmath>
#include <chrono>
#include <thread>
#include <cstdio>

#include "ImageCodec.h"
#include "Paths.h"
#include "Subprocess.h"

#include <fstream>

#include <filesystem>

namespace {
constexpr int kMaxThumbs = 200;
constexpr uint64_t kCacheLimit = 200ull << 20;  // bytes of previews kept on disk (the oldest go first)
constexpr uint64_t kCacheKeep = 150ull << 20;   // ... down to this  // (each one a short ffmpeg run: 240 kept a core busy for minutes)
constexpr int kSearchSteps = 8;  // how far frameAt looks for a ready preview
}

Thumbnailer::Thumbnailer(std::function<void()> wake) : m_wake(std::move(wake)) {}

Thumbnailer::~Thumbnailer() { clear(); }

void Thumbnailer::clear() {
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        ++m_gen;
        m_frames.clear();
        m_path.clear();
    }
    if (m_thread.joinable()) m_thread.join();
}

void Thumbnailer::start(const std::string& path, double duration, int displayW, int displayH, int width) {
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        if (path == m_path) return;
    }
    clear();
    if (path.empty() || path.find("://") != std::string::npos || duration <= 0 || displayW <= 0 || displayH <= 0)
        return;
    uint64_t gen;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_path = path;
        m_width = std::max(16, width) & ~1;
        m_height = std::max(2, int(std::lround(double(m_width) * displayH / displayW)) & ~1);
        // one preview every few seconds, at most kMaxThumbs for the whole file
        m_interval = std::max(2.0, duration / kMaxThumbs);
        // one slot per preview, empty until it is made (they come in out of order)
        m_frames.assign(size_t(std::max(1.0, std::floor(duration / m_interval))), {});
        gen = m_gen;
    }
    m_thread = std::thread([this, path, duration, gen] { run(path, duration, gen); });
}

int Thumbnailer::frameAt(double seconds, std::vector<uint8_t>& rgba, int& width, int& height, uint64_t* gen) const {
    std::lock_guard<std::mutex> lock(m_mutex);
    if (m_frames.empty() || m_interval <= 0) return -1;
    const int n = int(m_frames.size());
    const int want = std::clamp(int(std::lround(seconds / m_interval)), 0, n - 1);
    // The previews come in coarse to fine (see run), so early on the nearest ready one can
    // be a few steps away; further than that it would show the wrong scene.
    for (int d = 0; d <= kSearchSteps; ++d) {
        for (const int i : {want - d, want + d}) {
            if (i < 0 || i >= n || m_frames[size_t(i)].empty()) continue;
            rgba = m_frames[size_t(i)];
            width = m_width;
            height = m_height;
            if (gen) *gen = m_gen;
            return i;
        }
    }
    return -1;
}

namespace {

// The order the previews are made in: every 16th first, then the ones between them, and so
// on, so the whole seek bar has rough previews soon and they get denser over time.
std::vector<int> fillOrder(int count) {
    std::vector<int> order;
    std::vector<bool> taken(size_t(count), false);
    for (int step = 16; step >= 1; step /= 2)
        for (int i = 0; i < count; i += step)
            if (!taken[size_t(i)]) {
                taken[size_t(i)] = true;
                order.push_back(i);
            }
    return order;
}

}  // namespace

// One short ffmpeg run per preview: it jumps to the keyframe at or before that time and
// decodes only that one picture. Reading the whole file and decoding every keyframe (the
// old way) costs far more on long films, in CPU and in disk reads.
void Thumbnailer::run(std::string path, double duration, uint64_t gen) {
    const std::string ffmpeg = findFfmpeg();
    if (ffmpeg.empty()) return;
    int w, h, count;
    double interval;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        w = m_width;
        h = m_height;
        interval = m_interval;
        count = int(m_frames.size());
    }
    (void)duration;
    // Made before (this file, unchanged since, at this size): from the disk
    std::string key, cacheFile;
    if (!m_cacheDir.empty()) {
        std::error_code ec;
        const auto p = utf8Path(path);
        const uintmax_t size = std::filesystem::file_size(p, ec);
        const auto mtime = std::filesystem::last_write_time(p, ec);
        if (!ec) {
            key = path + "|" + std::to_string(size) + "|" +
                  std::to_string((long long)mtime.time_since_epoch().count()) + "|" + std::to_string(w) + "x" +
                  std::to_string(h) + "|" + std::to_string(count);
            uint64_t hash = 1469598103934665603ull;  // FNV-1a
            for (const unsigned char c : key) hash = (hash ^ c) * 1099511628211ull;
            char name[32];
            std::snprintf(name, sizeof name, "%016llx.thumbs", (unsigned long long)hash);
            cacheFile = utf8String(utf8Path(m_cacheDir) / name);
            const auto t0 = std::chrono::steady_clock::now();
            if (loadCache(cacheFile, key, gen)) {
                std::fprintf(stderr, "[thumbs] %d previews from the cache in %.2f s\n", count,
                             std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count());
                if (m_wake) m_wake();
                return;
            }
        }
    }
    char vf[96];
    std::snprintf(vf, sizeof vf, "scale=%d:%d:flags=fast_bilinear", w, h);
    const size_t frameBytes = size_t(w) * size_t(h) * 4;
    auto cancelled = [&] {
        std::lock_guard<std::mutex> lock(m_mutex);
        return gen != m_gen;
    };
    const std::string logPath = utf8String(std::filesystem::temp_directory_path() / "tolga-thumbnails.log");
    std::fprintf(stderr, "[thumbs] making %d previews (one every %.0f s) with %s\n", count, interval, ffmpeg.c_str());

    const auto t0 = std::chrono::steady_clock::now();
    std::vector<uint8_t> frame(frameBytes);
    int made = 0, tried = 0;
    bool suspended = false;
#ifdef __APPLE__
    bool hw = true;  // see below
#endif
    const auto order = fillOrder(count);
    for (size_t k = 0; k < order.size(); ++k) {
        const int index = order[k];
        if (cancelled()) break;
        // while paused, wait here between two previews
        while (m_paused && !cancelled()) std::this_thread::sleep_for(std::chrono::milliseconds(200));
        if (cancelled()) break;

        char at[32];
        std::snprintf(at, sizeof at, "%.3f", index * interval);
        std::vector<std::string> args = {ffmpeg, "-nostdin", "-hide_banner", "-loglevel", "error",
                                         "-threads", "1", "-skip_frame", "nokey", "-noaccurate_seek"};
#ifdef __APPLE__
        // the picture decoded by the graphics chip (HEVC 10-bit took the processor ~0.6 s each);
        // ffmpeg decodes it itself where that can't be done, except AV1 on a chip without an AV1
        // decoder (before M3): that fails, and the previews are made without it (hw)
        if (hw) args.insert(args.end(), {"-hwaccel", "videotoolbox"});
#endif
        args.insert(args.end(), {"-ss", at, "-i", path, "-an", "-sn", "-dn", "-frames:v", "1",
                                 "-vf", vf, "-f", "rawvideo", "-pix_fmt", "rgba", "pipe:1"});
        tolga_sub::Process proc;
        if (!proc.start(args, logPath)) {
            std::fprintf(stderr, "[thumbs] could not start %s\n", ffmpeg.c_str());
            return;
        }
        // previews wait for everything else (playback, AirPlay, other apps), but not in macOS's
        // background class: there 100 previews took 84 s instead of ~20
        proc.setBackground(false);
        size_t have = 0;
        suspended = false;
        for (;;) {
            if (cancelled()) {
                proc.terminate();
                break;
            }
            if (const bool pause = m_paused; pause != suspended) {  // AirPlay started mid-preview
                proc.suspend(pause);
                suspended = pause;
            }
            const long n = proc.read(reinterpret_cast<char*>(frame.data()) + have, frameBytes - have, 200);
            if (n == 0) break;
            if (n < 0) continue;
            have += size_t(n);
            if (have == frameBytes) break;
        }
        // A stopped ffmpeg never exits: if it was held after writing its picture (AirPlay
        // started just then), the wait below would never return, and quitting would hang here.
        if (suspended) proc.suspend(false);
        proc.wait();
#ifdef __APPLE__
        if (have != frameBytes && hw && made == 0 && !cancelled()) {
            hw = false;
            std::fprintf(stderr, "[thumbs] the graphics chip can't decode this video: without it\n");
            --k;
            continue;
        }
#endif
        ++tried;
        if (have == frameBytes) {
            {
                std::lock_guard<std::mutex> lock(m_mutex);
                if (gen == m_gen) m_frames[size_t(index)] = frame;
            }
            ++made;
            if (m_wake && made % 8 == 0) m_wake();
        } else if (made == 0 && tried >= 3 && !cancelled()) {
            // three misses before any picture: this file won't give previews; show why
            std::string last;
            std::ifstream f(utf8Path(logPath));
            for (std::string line; std::getline(f, line);) last = line;
            std::fprintf(stderr, "[thumbs] no previews; ffmpeg said: %s\n", last.empty() ? "(nothing)" : last.c_str());
            break;
        }
    }
    if (!cancelled() && made > 0) {
        const double secs = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
        std::fprintf(stderr, "[thumbs] %d previews ready in %.1f s\n", made, secs);
        if (tried == count && !cacheFile.empty()) saveCache(cacheFile, key);  // (all of them tried)
    }
    if (m_wake) m_wake();
}

// The cache file: a line naming the file it is for (path, size, time, picture size, count),
// then each preview as a 4-byte length and the JPEG (length 0: none).
namespace {
constexpr char kMagic[] = "TOLGATHUMBS1\n";
}

bool Thumbnailer::loadCache(const std::string& file, const std::string& key, uint64_t gen) {
    std::ifstream in(utf8Path(file), std::ios::binary);
    if (!in) return false;
    std::string magic(sizeof kMagic - 1, '\0'), line;
    in.read(magic.data(), std::streamsize(magic.size()));
    if (magic != kMagic || !std::getline(in, line) || line != key) return false;
    int w, h, count;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        if (gen != m_gen) return false;
        w = m_width;
        h = m_height;
        count = int(m_frames.size());
    }
    std::vector<std::vector<uint8_t>> frames;
    frames.resize(size_t(count));
    std::vector<uint8_t> jpeg;
    for (int i = 0; i < count; ++i) {
        unsigned char len[4];
        if (!in.read(reinterpret_cast<char*>(len), 4)) return false;
        const uint32_t n = uint32_t(len[0]) | uint32_t(len[1]) << 8 | uint32_t(len[2]) << 16 | uint32_t(len[3]) << 24;
        if (n == 0) continue;
        if (n > 16u << 20) return false;
        jpeg.resize(n);
        if (!in.read(reinterpret_cast<char*>(jpeg.data()), std::streamsize(n))) return false;
        if (!decodeJpeg(jpeg.data(), jpeg.size(), w, h, frames[size_t(i)])) return false;
    }
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        if (gen != m_gen) return false;
        m_frames = std::move(frames);
    }
    in.close();
    std::error_code ec;
    std::filesystem::last_write_time(utf8Path(file), std::filesystem::file_time_type::clock::now(), ec);  // (used: kept longer)
    return true;
}

void Thumbnailer::saveCache(const std::string& file, const std::string& key) {
    std::vector<std::vector<uint8_t>> frames;
    int w, h;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        frames = m_frames;
        w = m_width;
        h = m_height;
    }
    std::error_code ec;
    const auto dir = utf8Path(m_cacheDir);
    std::filesystem::create_directories(dir, ec);
    const std::string tmp = file + ".tmp";
    {
        std::ofstream out(utf8Path(tmp), std::ios::binary | std::ios::trunc);
        if (!out) return;
        out.write(kMagic, std::streamsize(sizeof kMagic - 1));
        out << key << '\n';
        std::vector<uint8_t> jpeg;
        for (const auto& f : frames) {
            uint32_t n = 0;
            if (!f.empty() && encodeJpeg(f.data(), w, h, 80, jpeg)) n = uint32_t(jpeg.size());
            const unsigned char len[4] = {uint8_t(n), uint8_t(n >> 8), uint8_t(n >> 16), uint8_t(n >> 24)};
            out.write(reinterpret_cast<const char*>(len), 4);
            if (n) out.write(reinterpret_cast<const char*>(jpeg.data()), std::streamsize(n));
        }
        if (!out) {
            out.close();
            std::filesystem::remove(utf8Path(tmp), ec);
            return;
        }
    }
    std::filesystem::rename(utf8Path(tmp), utf8Path(file), ec);
    if (ec) {
        std::filesystem::remove(utf8Path(tmp), ec);
        return;
    }
    // Over the limit: the previews of the videos not opened for the longest time go
    struct Entry { std::filesystem::path p; uintmax_t size; std::filesystem::file_time_type t; };
    std::vector<Entry> all;
    uintmax_t total = 0;
    for (const auto& e : std::filesystem::directory_iterator(dir, ec)) {
        if (!e.is_regular_file(ec) || e.path().extension() != ".thumbs") continue;
        const uintmax_t size = e.file_size(ec);
        all.push_back({e.path(), size, e.last_write_time(ec)});
        total += size;
    }
    if (total <= kCacheLimit) return;
    std::sort(all.begin(), all.end(), [](const Entry& a, const Entry& b) { return a.t < b.t; });
    for (const Entry& e : all) {
        if (total <= kCacheKeep) break;
        if (std::filesystem::remove(e.p, ec)) total -= e.size;
    }
}
