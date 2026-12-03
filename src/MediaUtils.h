#pragma once
// Plain helpers used by main.cpp (see MediaUtils.cpp). Pure functions over paths, the player
// state and tracks; no window or app-global state.

#include "MpvPlayer.h"  // PlayerState, Track

#include <imgui.h>      // ImVec4

#include <cstdint>
#include <string>
#include <vector>

// files and media kinds
bool naturalLess(const std::string& a, const std::string& b);  // "Show 2" before "Show 10"
int mediaKind(const std::string& path);                        // 1 video, 2 sound, 0 other
std::vector<std::string> laterInFolder(const std::string& path);
std::string seriesKey(const std::string& title);  // a title's show name, up to the SxxEyy / year
bool isSubtitleFile(const std::string& path);

// the player's tracks
bool hasSubtitleIn(const PlayerState& st, const std::string& lang);
bool isSoundFile(const PlayerState& st);
std::string trackSignature(const PlayerState& st);
int64_t selectedTrack(const PlayerState& st, const char* type);
int64_t tvSubtitleFor(const PlayerState& st, int64_t sid);

// covers and yt-dlp
std::vector<ImVec4> coverPalette(const std::vector<uint8_t>& rgba, int w, int h);
std::string embeddedCover(const std::string& path);
std::string findYtDlp();
bool isVideoPage(const std::string& url);

// the last playlist, kept to offer "continue" on the idle screen
struct LastPlaylist {
    int pos = -1;
    std::vector<std::string> paths;
};
LastPlaylist loadLastPlaylist(const std::string& configDir);
void saveLastPlaylist(const std::string& configDir, const LastPlaylist& l);
