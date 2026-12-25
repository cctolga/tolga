#pragma once
// This iPhone's (iPad's) videos and music for Tolga Player on the user's computers
// (docs/ecosystem.md): the other way round from LinkClient. A small server like the computer's
// remote (src/RemoteServer.h) runs while a computer is paired and the app is on the screen; the
// app tells each computer that is on where it is ("phone", its address), and the computer lists
// and streams from it:
//  - GET .../library: Tolga's own files (its recent list, what plays now), the videos in Photos
//    and the songs in Music that can be played (not Apple Music's protected ones)
//  - GET .../file/<key>: one of them, with byte ranges. A video in Photos is read where the
//    system keeps it, or copied out first (iCloud, edited); a song is copied out of Music as
//    M4A (Music gives no file of its own), once, into the app's temporary folder.
//  - POST .../cmd: "playurl" (a computer's file, on here from where it was there), "playkey"
//    (one of ours the computer was playing, back here), "resume" (where it was left there).
//
// All on the main thread except where said.

#include "RemoteServer.h"

#include <functional>
#include <string>
#include <vector>

namespace phoneshare {

struct Item {
    std::string path;    // the file here
    std::string name;    // its file name
    std::string title;   // the name to show ("" the file name)
    double pos = -1.0, dur = -1.0;   // where it was left, its length (-1 not known)
    long long when = 0;              // when it was opened (unix seconds; recent)
};

// Starts the server; its ID and secret are kept in `configDir`. `name`: what computers call this
// phone ("iPhone"). False when it can't listen.
bool start(const std::string& configDir, std::function<void()> wake);
void stop();
bool running();
std::string id();
std::string name();
// "http://<ip>:<port>/<secret>/" on the home network ("" not running, or not on Wi-Fi)
std::string address();

// Tolga's own files, as the computers list them (with Photos' and Music's, read on a thread)
void setFiles(const std::vector<Item>& recent, const Item& now, const std::string& stateJson);
// A film's picture for the computers' lists (GET poster/<key>; RemoteServer::setPosters).
void setPosters(std::function<int(const std::string& key, const std::string& path, std::string& jpeg)> poster);
// The folders a computer may look into (GET browse): (name, path) each.
void setFolders(std::vector<std::pair<std::string, std::string>> roots);
// the address a computer streams one of this phone's files from (it is added to what the server
// gives); "" when the server isn't running
std::string fileUrl(const std::string& path, const std::string& name);
// the file behind a key of ours: a path here, or "photos:<id>" / "music:<id>" ("" none)
std::string lookup(const std::string& key);
// That file made readable (a Photos video or a Music song copied out first). Blocking: not on
// the main thread for those. `progress`: told how far an iCloud video has come down (0..1),
// on another thread.
std::string readable(const std::string& path, const std::function<void(double)>& progress = {});
std::vector<RemoteCommand> takeCommands();

// Photos and Music: the system asks the user once (and the lists are read again after)
void askAccess();

}  // namespace phoneshare
