#include "IosThumbs.h"

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libavutil/imgutils.h>
#include <libavutil/time.h>
#include <libswscale/swscale.h>
}

#include <OpenGLES/ES3/gl.h>
#include <pthread.h>
#include <cstdlib>
#include <cstring>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <set>

namespace {
constexpr int kWidth = 192;
constexpr int kMax = 200;
}  // namespace

void IosThumbs::start(const std::string& path, double duration) {
    stop();
    if (path.empty() || path.find("://") != std::string::npos || !(duration > 10.0)) return;
    const uint64_t gen = ++m_gen;
    m_thread = std::thread([this, path, duration, gen] { run(path, duration, gen); });
}

void IosThumbs::stop() {
    ++m_gen;  // the thread sees it and ends
    if (m_thread.joinable()) m_thread.join();
    std::lock_guard<std::mutex> lock(m_mutex);
    for (const Picture& p : m_pictures)
        if (p.texture) m_oldTextures.push_back(p.texture);
    m_pictures.clear();
}

void IosThumbs::freeTextures() {
    std::lock_guard<std::mutex> lock(m_mutex);
    for (Picture& p : m_pictures)
        if (p.texture) m_oldTextures.push_back(p.texture), p.texture = 0;
    if (!m_oldTextures.empty()) glDeleteTextures(GLsizei(m_oldTextures.size()), m_oldTextures.data());
    m_oldTextures.clear();
}

bool IosThumbs::get(double seconds, unsigned& texture, int& width, int& height) {
    std::lock_guard<std::mutex> lock(m_mutex);
    if (!m_oldTextures.empty()) {
        glDeleteTextures(GLsizei(m_oldTextures.size()), m_oldTextures.data());
        m_oldTextures.clear();
    }
    if (m_pictures.empty()) return false;
    // the nearest one at or before the time (a keyframe shows what comes after it)
    auto it = std::upper_bound(m_pictures.begin(), m_pictures.end(), seconds,
                               [](double t, const Picture& p) { return t < p.time; });
    if (it != m_pictures.begin()) --it;
    Picture& p = *it;
    if (!p.texture) {
        GLuint tex = 0;
        glGenTextures(1, &tex);
        glBindTexture(GL_TEXTURE_2D, tex);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
        glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, p.w, p.h, 0, GL_RGBA, GL_UNSIGNED_BYTE, p.rgba.data());
        p.texture = tex;
        p.rgba.clear();
        p.rgba.shrink_to_fit();
    }
    texture = p.texture;
    width = p.w;
    height = p.h;
    return true;
}

void IosThumbs::run(std::string path, double duration, uint64_t gen) {
    // Background: iOS keeps this on the efficiency cores. With "utility" it ran on the performance
    // cores (Time Profiler: about 4 s of their time in the first 6 s, more than the film itself).
    // The pictures come a little later, for much less battery (the decoder runs on this thread
    // too: see thread_count below).
    pthread_set_qos_class_self_np(QOS_CLASS_BACKGROUND, 0);
    auto cancelled = [&] { return m_gen.load() != gen; };
    AVFormatContext* fmt = nullptr;
    if (avformat_open_input(&fmt, path.c_str(), nullptr, nullptr) < 0) {
        std::fprintf(stderr, "[thumbs] can't open %s\n", path.c_str());
        return;
    }
    AVCodecContext* dec = nullptr;
    SwsContext* sws = nullptr;
    AVPacket* pkt = av_packet_alloc();
    AVFrame* frame = av_frame_alloc();
    int made = 0;
    long long packets = 0;   // read for the pictures (with the bytes: what it costs the disk)
    const auto t0 = av_gettime_relative();
    do {
        if (avformat_find_stream_info(fmt, nullptr) < 0) break;
        const int vs = av_find_best_stream(fmt, AVMEDIA_TYPE_VIDEO, -1, -1, nullptr, 0);
        if (vs < 0) break;
        AVStream* st = fmt->streams[vs];
        if (st->disposition & AV_DISPOSITION_ATTACHED_PIC) break;   // a song's cover: nothing to preview
        const AVCodec* codec = avcodec_find_decoder(st->codecpar->codec_id);
        if (!codec) break;
        dec = avcodec_alloc_context3(codec);
        avcodec_parameters_to_context(dec, st->codecpar);
        // One thread: the work stays on this background thread (the efficiency cores). The
        // decoder's own threads didn't take its class and ran on the performance cores.
        dec->thread_count = 1;
        dec->skip_frame = AVDISCARD_NONKEY;   // keyframes only: they decode on their own, fast
        if (avcodec_open2(dec, codec, nullptr) < 0) break;
        for (int i = 0; i < int(fmt->nb_streams); ++i)
            if (i != vs) fmt->streams[i]->discard = AVDISCARD_ALL;

        // the times: the whole film coarsely first, then the gaps between (halving each round)
        const double step = std::max(4.0, duration / kMax);
        const int count = int(duration / step);
        std::vector<int> order;
        std::set<int> taken;
        for (int stride = 32; stride >= 1; stride /= 2)
            for (int i = 0; i < count; i += stride)
                if (taken.insert(i).second) order.push_back(i);

        std::set<int64_t> seen;   // keyframes already made (a long GOP gives the same one twice)
        for (int index : order) {
            if (cancelled()) break;
            const double want = index * step + step * 0.5;
            const int64_t ts = av_rescale_q(int64_t(want * AV_TIME_BASE), AV_TIME_BASE_Q, st->time_base) +
                               (st->start_time != AV_NOPTS_VALUE ? st->start_time : 0);
            if (av_seek_frame(fmt, vs, ts, AVSEEK_FLAG_BACKWARD) < 0) continue;
            avcodec_flush_buffers(dec);
            bool got = false;
            for (int reads = 0; !got && reads < 400 && !cancelled(); ++reads) {
                if (av_read_frame(fmt, pkt) < 0) break;
                ++packets;
                const bool key = pkt->flags & AV_PKT_FLAG_KEY;
                if (pkt->stream_index == vs && avcodec_send_packet(dec, pkt) >= 0) {
                    got = avcodec_receive_frame(dec, frame) >= 0;
                    // A film with B-frames: the decoder keeps the keyframe back to put the frames
                    // in display order, and only lets it out after two more decoded frames -
                    // with all but keyframes skipped, two more keyframes, read up to ~20 s on
                    // (Troy: 300 packets, 3.5 MB a picture). Asked to give out what it has, it
                    // hands the keyframe over at once.
                    if (!got && key) {
                        avcodec_send_packet(dec, nullptr);
                        got = avcodec_receive_frame(dec, frame) >= 0;
                        avcodec_flush_buffers(dec);   // (ready for the next seek)
                    }
                }
                av_packet_unref(pkt);
            }
            if (!got) {   // (a decoder that holds frames back: ask it to give them out)
                avcodec_send_packet(dec, nullptr);
                got = avcodec_receive_frame(dec, frame) >= 0;
                avcodec_flush_buffers(dec);
            }
            if (!got || frame->width <= 0 || frame->height <= 0) continue;
            const int64_t pts = frame->best_effort_timestamp != AV_NOPTS_VALUE ? frame->best_effort_timestamp : ts;
            if (!seen.insert(pts).second) {
                av_frame_unref(frame);
                continue;
            }
            double at = double(pts - (st->start_time != AV_NOPTS_VALUE ? st->start_time : 0)) * av_q2d(st->time_base);
            if (!(at >= 0.0)) at = want;
            // the picture's shape as shown (sample aspect ratio)
            double sar = frame->sample_aspect_ratio.num > 0 ? av_q2d(frame->sample_aspect_ratio) : 1.0;
            const int w = kWidth, h = std::max(2, int(std::lround(kWidth * frame->height / (frame->width * sar)) & ~1));
            sws = sws_getCachedContext(sws, frame->width, frame->height, AVPixelFormat(frame->format), w, h,
                                       AV_PIX_FMT_RGBA, SWS_BILINEAR, nullptr, nullptr, nullptr);
            if (!sws) {
                av_frame_unref(frame);
                break;
            }
            Picture p;
            p.time = at;
            p.w = w;
            p.h = h;
            p.rgba.resize(size_t(w) * h * 4);
            uint8_t* dst[4] = {p.rgba.data(), nullptr, nullptr, nullptr};
            int dstStride[4] = {w * 4, 0, 0, 0};
            sws_scale(sws, frame->data, frame->linesize, 0, frame->height, dst, dstStride);
            av_frame_unref(frame);
            {
                std::lock_guard<std::mutex> lock(m_mutex);
                if (cancelled()) break;
                auto pos = std::lower_bound(m_pictures.begin(), m_pictures.end(), at,
                                            [](const Picture& x, double t) { return x.time < t; });
                m_pictures.insert(pos, std::move(p));
            }
            ++made;
        }
    } while (false);
    std::fprintf(stderr, "[thumbs] %d pictures in %.1f s, %lld packets, %.1f MB read, qos %s%s\n",
                 made, double(av_gettime_relative() - t0) / 1e6, packets,
                 fmt && fmt->pb ? double(fmt->pb->bytes_read) / 1e6 : 0.0,
                 qos_class_self() == QOS_CLASS_BACKGROUND ? "background" : "other",
                 cancelled() ? " (stopped: another file)" : "");
    sws_freeContext(sws);
    av_frame_free(&frame);
    av_packet_free(&pkt);
    avcodec_free_context(&dec);
    avformat_close_input(&fmt);
}

bool grabVideoFrame(const std::string& path, double seconds, int width, std::vector<uint8_t>& rgba, int& outW, int& outH) {
    AVFormatContext* fmt = nullptr;
    if (avformat_open_input(&fmt, path.c_str(), nullptr, nullptr) < 0) return false;
    AVCodecContext* dec = nullptr;
    SwsContext* sws = nullptr;
    AVPacket* pkt = av_packet_alloc();
    AVFrame* frame = av_frame_alloc();
    bool ok = false;
    do {
        if (avformat_find_stream_info(fmt, nullptr) < 0) break;
        const int vs = av_find_best_stream(fmt, AVMEDIA_TYPE_VIDEO, -1, -1, nullptr, 0);
        if (vs < 0) break;
        AVStream* st = fmt->streams[vs];
        if (st->disposition & AV_DISPOSITION_ATTACHED_PIC) break;
        const AVCodec* codec = avcodec_find_decoder(st->codecpar->codec_id);
        if (!codec) break;
        dec = avcodec_alloc_context3(codec);
        avcodec_parameters_to_context(dec, st->codecpar);
        dec->thread_count = 1;
        dec->skip_frame = AVDISCARD_NONKEY;
        if (avcodec_open2(dec, codec, nullptr) < 0) break;
        for (int i = 0; i < int(fmt->nb_streams); ++i)
            if (i != vs) fmt->streams[i]->discard = AVDISCARD_ALL;
        const double length = fmt->duration > 0 ? double(fmt->duration) / AV_TIME_BASE : 0.0;
        // the time asked for; if its picture is dark, 20 s, 60 s and 2 min on
        for (double extra : {0.0, 20.0, 60.0, 120.0}) {
            double want = seconds + extra;
            if (length > 0.0 && want > length - 5.0) want = std::max(0.0, length * 0.5 + extra * 0.1);
            const int64_t ts = av_rescale_q(int64_t(want * AV_TIME_BASE), AV_TIME_BASE_Q, st->time_base) +
                               (st->start_time != AV_NOPTS_VALUE ? st->start_time : 0);
            if (av_seek_frame(fmt, vs, ts, AVSEEK_FLAG_BACKWARD) < 0) continue;
            avcodec_flush_buffers(dec);
            bool got = false;
            for (int reads = 0; !got && reads < 600; ++reads) {
                if (av_read_frame(fmt, pkt) < 0) break;
                const bool key = pkt->flags & AV_PKT_FLAG_KEY;
                if (pkt->stream_index == vs && avcodec_send_packet(dec, pkt) >= 0) {
                    got = avcodec_receive_frame(dec, frame) >= 0;
                    if (!got && key) {   // (B-frames: it gives the keyframe out when asked; see run())
                        avcodec_send_packet(dec, nullptr);
                        got = avcodec_receive_frame(dec, frame) >= 0;
                        avcodec_flush_buffers(dec);
                    }
                }
                av_packet_unref(pkt);
            }
            if (!got) {
                avcodec_send_packet(dec, nullptr);
                got = avcodec_receive_frame(dec, frame) >= 0;
                avcodec_flush_buffers(dec);
            }
            if (!got || frame->width <= 0 || frame->height <= 0) continue;
            const double sar = frame->sample_aspect_ratio.num > 0 ? av_q2d(frame->sample_aspect_ratio) : 1.0;
            const int w = width, h = std::max(2, int(std::lround(width * frame->height / (frame->width * sar))) & ~1);
            sws = sws_getCachedContext(sws, frame->width, frame->height, AVPixelFormat(frame->format), w, h,
                                       AV_PIX_FMT_RGBA, SWS_BICUBIC, nullptr, nullptr, nullptr);
            if (!sws) {
                av_frame_unref(frame);
                break;
            }
            std::vector<uint8_t> pic(size_t(w) * h * 4, 0);
            uint8_t* dst[4] = {pic.data(), nullptr, nullptr, nullptr};
            int dstStride[4] = {w * 4, 0, 0, 0};
            sws_scale(sws, frame->data, frame->linesize, 0, frame->height, dst, dstStride);
            av_frame_unref(frame);
            // bright enough? (the average of every 16th pixel); a dark one is kept if none is brighter
            unsigned long long sum = 0, n = 0;
            for (size_t i = 0; i + 3 < pic.size(); i += 64) {
                sum += pic[i] * 2u + pic[i + 1] * 5u + pic[i + 2];
                ++n;
            }
            const bool bright = n > 0 && sum / n / 8 >= 28;
            if (!ok || bright) {
                rgba.swap(pic);
                outW = w;
                outH = h;
                ok = true;
            }
            if (bright) break;
        }
    } while (false);
    sws_freeContext(sws);
    av_frame_free(&frame);
    av_packet_free(&pkt);
    avcodec_free_context(&dec);
    avformat_close_input(&fmt);
    return ok;
}
