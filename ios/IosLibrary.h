#pragma once
// What the iPhone/iPad app remembers about files: the recently opened ones and the folders
// the user opened. iOS lets the app into a file from another place (iCloud Drive, a USB disk,
// another app's folder, a server in Files) only while it runs, so a "bookmark" of each is
// kept: with it the file (or the folder, and every file in it) opens again after a restart.
// Kept in <config dir>/recent-ios.json.

#include <string>
#include <vector>

struct RecentItem {
    std::string path;  // as it was when it was opened (also the key of its resume position)
    std::string name;  // its file name
    long long when = 0;  // when it was opened (unix seconds)
};

namespace library {

void init(const std::string& configDir);  // reads the list and opens the folders kept

// A file that was opened (`path` must be readable now): to the top of the list.
void noteOpened(const std::string& path);
// A folder the user picked: its access is kept (the next episodes in it play after a restart too).
void noteFolder(const std::string& path);
std::vector<RecentItem> recent();  // the most recent first
std::vector<std::string> folders();  // the folders opened (readable now), the most recent first
// Makes the file readable again (its bookmark); "" if it is gone. The path may have moved.
std::string reopen(const RecentItem& item);
void forget(const std::string& path);
void clear();

// The video and sound files in a folder, sorted as people number them ("2" before "10").
std::vector<std::string> mediaIn(const std::string& folder);

}  // namespace library
