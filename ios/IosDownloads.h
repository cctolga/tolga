#pragma once
// Films downloaded from a paired computer, to watch with no network (a flight, the road):
// into Documents/Downloads (in the Files app as Tolga > Downloads), with the subtitle files
// beside the film there ("Film.tr.srt": the player finds them by the name), and where it was
// left there. iOS goes on downloading while the app is in the background (a background
// URLSession); a download in progress when the app is ended by the user is lost.
// The list is kept in <config dir>/downloads.json.

#include <cstdint>
#include <string>
#include <vector>

namespace downloads {

struct Item {
    std::string id;          // "<computer ID>:<the file's key there>"
    std::string name;        // its file name
    std::string computer;    // the computer's name
    double pos = -1.0, dur = -1.0;   // where it was left there, its length
    int64_t bytes = 0, total = 0;    // so far, of (0 not known yet)
    enum State { Running, Done, Failed } state = Running;
    std::string path;        // here, once done
    std::string error;       // why it failed (in English: the app translates it)
};

void init(const std::string& configDir);
// `url`: the file there; `subsUrl`: the list of the subtitle files beside it (GET subs/<key>)
void start(const std::string& id, const std::string& name, const std::string& computer, const std::string& url,
           const std::string& subsUrl, double pos, double dur);
void cancel(const std::string& id);            // a running one stops; a failed one goes
std::vector<Item> items();                     // the newest first
const Item* find(const std::vector<Item>& list, const std::string& id);
// the ones finished since the last call (the app adds each to the recent list, where it was left)
std::vector<Item> takeFinished();
// the ones that failed since the last call (the app says so)
std::vector<Item> takeFailed();

}  // namespace downloads
