#include "PosterMaker.h"

#include "Ffmpeg.h"       // findFfmpeg, probeDuration
#include "MediaUtils.h"   // mediaKind
#include "Paths.h"        // utf8Path
#include "Subprocess.h"   // tolga_sub::Process
#include "ImageCodec.h"   // decodeImage, pictureLight

#include <chrono>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <vector>

PosterMaker::PosterMaker(std::string configDir) : m_dir(std::move(configDir) + "posters/") {
    std::error_code ec;
    std::filesystem::create_directories(utf8Path(m_dir), ec);
    m_thread = std::thread([this] { worker(); });
}

PosterMaker::~PosterMaker() {
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_quit = true;
    }
    m_cv.notify_all();
    if (m_thread.joinable()) m_thread.join();
}

PosterMaker::Answer PosterMaker::poster(const std::string& key, const std::string& path, std::string& jpeg) {
    {
        std::ifstream in(utf8Path(m_dir + key + ".jpg"), std::ios::binary);
        if (in) {
            std::ostringstream all;
            all << in.rdbuf();
            jpeg = all.str();
            if (!jpeg.empty()) return Ready;
        }
    }
    if (mediaKind(path) == 2) return None;   // (a song: no picture of its own here)
    std::lock_guard<std::mutex> lock(m_mutex);
    int& state = m_state[key];
    if (state < 0) return None;
    if (state == 0 || state == 2) {   // (2: made, and its file gone since)
        state = 1;
        m_queue.push_back({key, path, -1.0f});
        m_cv.notify_all();
    }
    return Coming;
}

void PosterMaker::brighten(const std::string& key, const std::string& path, float light) {
    if (mediaKind(path) == 2 || path.find("://") != std::string::npos) return;
    std::lock_guard<std::mutex> lock(m_mutex);
    if (!m_brightened.insert(key).second) return;
    m_queue.push_back({key, path, light});
    m_cv.notify_all();
}

void PosterMaker::onBetter(std::function<void(const std::string&)> better) {
    std::lock_guard<std::mutex> lock(m_mutex);
    m_better = std::move(better);
}

namespace {
// One frame at `at` seconds (-1: the start) as a JPEG, by the ffmpeg program; "" if none came.
// How light a JPEG is (pictureLight); -1 if it can't be read.
float lightOf(const std::string& jpeg) {
    std::vector<uint8_t> rgba;
    int w = 0, h = 0;
    if (jpeg.empty() || !decodeImage(reinterpret_cast<const uint8_t*>(jpeg.data()), jpeg.size(), rgba, w, h)) return -1.0f;
    return pictureLight(rgba.data(), w, h);
}

std::string grab(const std::string& ffmpeg, const std::string& path, double at, int width = 480) {
    std::vector<std::string> args = {ffmpeg, "-nostdin", "-hide_banner", "-loglevel", "error", "-threads", "1",
                                     "-skip_frame", "nokey", "-noaccurate_seek"};
#ifdef __APPLE__
    args.insert(args.end(), {"-hwaccel", "videotoolbox"});
#endif
    if (at > 0) {
        char t[32];
        std::snprintf(t, sizeof t, "%.3f", at);
        args.insert(args.end(), {"-ss", t});
    }
    args.insert(args.end(), {"-i", path, "-an", "-sn", "-dn", "-frames:v", "1", "-vf", "scale=" + std::to_string(width) + ":-2", "-q:v", "4",
                             "-f", "mjpeg", "pipe:1"});
    tolga_sub::Process proc;
    if (!proc.start(args)) return {};
    proc.setBackground(true);   // (the film playing here comes first)
    std::string out;
    char buf[65536];
    const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(20);
    for (;;) {
        if (std::chrono::steady_clock::now() > until) {
            proc.terminate();
            break;
        }
        const long n = proc.read(buf, sizeof buf, 200);
        if (n == 0) break;
        if (n > 0) out.append(buf, size_t(n));
    }
    proc.wait();
    return out.size() > 100 && static_cast<unsigned char>(out[0]) == 0xFF ? out : std::string();
}
}  // namespace

void PosterMaker::worker() {
    for (;;) {
        Job job;
        {
            std::unique_lock<std::mutex> lock(m_mutex);
            m_cv.wait(lock, [&] { return m_quit || !m_queue.empty(); });
            if (m_quit) return;
            job = m_queue.front();
            m_queue.pop_front();
        }
        const auto t0 = std::chrono::steady_clock::now();
        const std::string ffmpeg = findFfmpeg();
        const std::string name = job.path.substr(job.path.find_last_of("/\\") + 1);
        const bool brighter = job.light >= 0.0f;
        std::string jpeg;
        float light = -1.0f;
        if (!ffmpeg.empty()) {
            const double length = probeDuration(job.path);
            // a tenth of the way in (past the titles), else a minute, else the start; a dark one:
            // more frames through the film, the lightest kept
            std::vector<double> times;
            if (length > 0)
                for (const double f : brighter ? std::vector<double>{0.15, 0.3, 0.45, 0.6, 0.75} : std::vector<double>{0.1, 0.25, 0.4, 0.55})
                    times.push_back(length * f);
            if (!brighter) times.insert(times.end(), {60.0, -1.0});
            for (const double at : times) {
                if (at > 0 && length > 0 && at >= length) continue;
                const std::string j = grab(ffmpeg, job.path, at, brighter ? 800 : 480);
                if (j.empty()) continue;
                const float l = lightOf(j);
                std::fprintf(stderr, "[posters] %s at %.0f s: light %.0f\n", name.c_str(), at, l);
                if (l > light) {
                    light = l;
                    jpeg = j;
                }
                if (light >= kDarkPicture * 1.5f) break;   // (light enough)
            }
        }
        const long long ms =
            std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0).count();
        const bool keep = !jpeg.empty() && (!brighter || light > job.light + 8.0f);
        if (keep) {
            const std::string file = m_dir + job.key + ".jpg";
            {
                std::ofstream o(utf8Path(file + ".part"), std::ios::binary | std::ios::trunc);
                o.write(jpeg.data(), std::streamsize(jpeg.size()));
            }
            std::error_code e;
            std::filesystem::rename(utf8Path(file + ".part"), utf8Path(file), e);
            std::fprintf(stderr, "[posters] %s: %s (light %.0f, %zu KB, %lld ms)\n", brighter ? "a lighter picture" : "made one for the phones",
                         name.c_str(), light, jpeg.size() / 1024, ms);
        } else if (brighter) {
            std::fprintf(stderr, "[posters] no lighter picture of %s (was %.0f, best %.0f, %lld ms)\n", name.c_str(), job.light, light, ms);
        } else {
            std::fprintf(stderr, "[posters] no picture of %s%s\n", job.path.c_str(), ffmpeg.empty() ? " (no ffmpeg)" : "");
        }
        std::function<void(const std::string&)> better;
        {
            std::lock_guard<std::mutex> lock(m_mutex);
            if (!brighter) m_state[job.key] = jpeg.empty() ? -1 : 2;
            better = m_better;
        }
        if (keep && better) better(job.path);
    }
}
