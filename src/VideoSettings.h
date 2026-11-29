#pragma once
// What was set for each video, so it is there again when the video is opened again: the
// sound and subtitle tracks, the delays, the equalizer and the picture. Kept in
// <config dir>/video-settings.json, the most recent first. The volume is not in it (it is
// the app's, for every video), and a video opened for the first time gets the defaults.

#include <cstdint>
#include <string>
#include <utility>
#include <vector>

struct PlayerState;
struct Track;

// A track, as it can be found again in a later run (mpv's IDs change: a subtitle added from
// a file gets a new one each time)
struct TrackRef {
    bool off = true;          // none chosen
    bool external = false;
    std::string file;         // an external one's file
    int64_t ffIndex = -1;     // the stream inside the video
    std::string lang, title, codec;

    static TrackRef of(const Track& t);
    // the matching track of `type` in `st`, or -1
    int64_t find(const PlayerState& st, const char* type) const;
    bool operator==(const TrackRef& o) const;
};

struct VideoSetup {
    TrackRef audio, sub, secondary;
    bool subVisible = true, secondaryVisible = true;
    double subDelay = 0, audioDelay = 0;
    int brightness = 0, contrast = 0, saturation = 0, gamma = 0, hue = 0;
    int rotate = 0, aspect = 0, crop = 0;  // aspect / crop: index in the panel's lists
    float eq[10] = {};
    int eqPreset = 0;
    bool operator==(const VideoSetup& o) const;
};

class VideoSettings {
public:
    static constexpr size_t kMax = 300;  // videos remembered; the oldest go first

    explicit VideoSettings(std::string configDir);
    ~VideoSettings() { flush(); }

    bool get(const std::string& path, VideoSetup& out) const;
    void put(const std::string& path, const VideoSetup& setup);  // written to disk now and then
    void flush();

private:
    void load();
    void save();

    std::string m_file;
    std::vector<std::pair<std::string, VideoSetup>> m_entries;  // most recent first
    bool m_dirty = false;
    unsigned long long m_savedAt = 0;  // ms
};
