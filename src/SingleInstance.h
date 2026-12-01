#pragma once
// One Tolga Player at a time on Windows and Linux: a video opened from the file manager while one
// is running goes to that one (as on a Mac, where the system does this), instead of a second
// window. A local socket (Linux) or named pipe (Windows) of this user carries the paths.
#include <functional>
#include <string>
#include <vector>

namespace single {

#ifndef __APPLE__
// Before the window is made: when another Tolga Player runs, hands it `files` (absolute paths or
// addresses) and returns true; this one then quits. False: none runs (or no files).
bool forwardToRunning(const std::vector<std::string>& files);
// Takes the files later launches hand over; `onFiles` runs on a thread of its own.
void listen(std::function<void(const std::vector<std::string>&)> onFiles);
#endif

}  // namespace single
