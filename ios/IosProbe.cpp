// The length of a video, for the playlist (DurationCache asks it from its own thread). The
// desktop runs ffprobe for this; on iOS there are no other programs, so libavformat is asked in
// the app: the container's header is enough (no decoding), a few milliseconds a file.
#include "Ffmpeg.h"

#include <cstdio>

extern "C" {
#include <libavformat/avformat.h>
}

double probeDuration(const std::string& path) {
    if (path.find("://") != std::string::npos) return -1.0;   // (network: not worth the wait)
    AVFormatContext* fmt = nullptr;
    if (avformat_open_input(&fmt, path.c_str(), nullptr, nullptr) < 0) return -1.0;
    double seconds = fmt->duration > 0 ? double(fmt->duration) / AV_TIME_BASE : -1.0;
    if (seconds <= 0.0 && avformat_find_stream_info(fmt, nullptr) >= 0 && fmt->duration > 0)
        seconds = double(fmt->duration) / AV_TIME_BASE;   // (some files only say it after a look)
    avformat_close_input(&fmt);
    return seconds;
}
