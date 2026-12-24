#pragma once
// The phone remote: a small web server on the home network. A phone opens its page (from the
// QR code in Settings > General > Phone Remote) and controls the player from there: play and
// pause, seeking, volume, audio and subtitle tracks, the playlist. It works while a video plays
// on the Apple TV too, as the control bar does.
//
// Every address starts with a secret (the token in the QR code): without it, nothing but a
// "scan the code again" page. The server runs only while the remote is switched on.
//
// Tolga Player on an iPhone or iPad talks to the same server (docs/ecosystem.md): it reads
// GET .../info (which computer this is), GET .../library (the files it may play from here and
// where each was left) and streams one with GET .../file/<key> (byte ranges, for seeking).
// Only the files the main loop lists in setLibrary can be read, nothing else on the computer.
//
// Threads: the server accepts on its own thread and answers each connection on a thread of its
// own (a film streamed to the phone must not hold up the remote's requests). The main loop gives
// it the player's state as JSON (setState) and takes the phone's commands (takeCommands); a
// command wakes the main loop.

#include <atomic>
#include <condition_variable>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

struct RemoteCommand {
    std::string name;   // "toggle", "seek", "seekto", "volume", "mute", "audio", "sub", "play", "next", "prev", "fullscreen",
                        // and from the app: "open" (a library file here), "resume" (where it was left on the phone)
    std::string value;  // its number, as the page sent it ("" when it has none); "open": key, "resume": key
    std::string pos;    // "open", "resume": the position (seconds; "" none)
    std::string dur;    // "resume": the film's length (seconds)
    std::string style;  // "open", "playurl", "playkey": how it played there (PlayStyle.h's JSON; "" none)
};

class RemoteServer {
public:
    ~RemoteServer() { stop(); }

    // Listens on every network interface: on `port` when it is free (so a phone's bookmark keeps
    // working), on any other port when not. False and `error` when it can't listen at all.
    bool start(int port, const std::string& token, std::function<void()> wake, std::string& error);
    void stop();
    bool running() const { return m_running; }
    int  port() const { return m_port; }

    void setState(std::string json);            // the player's state, for GET .../state
    // which computer this is, for GET .../info ({"api":1,"id":...,"name":...})
    void setInfo(std::string json);
    // This computer's license key ("TOLGA1-..."; "" none), for GET .../license: a paired iPhone
    // or iPad takes it, checks its signature itself and unlocks casting there with it
    void setLicenseKey(std::string key);
    // the library the app shows (GET .../library) and the files behind its keys (GET .../file/<key>)
    void setLibrary(std::string json, std::map<std::string, std::string> files);
    std::string libraryPath(const std::string& key) const;
    // a key's file ("" none); false (and "") when it is a listed one that leads out of its folder now
    bool listedPath(const std::string& key, std::string& path) const;   // the file behind a key ("" none)
    // Folders the app may look into (GET .../browse: these; GET .../browse/<key>: the folders and
    // the video and sound files in one of them). Their files can then be streamed by their keys
    // too, and nothing outside them is listed. `name`, `path` each.
    void setSharedFolders(std::vector<std::pair<std::string, std::string>> roots);
    // One more file the paired devices may read by its key (file/<key>/<name>): a subtitle file
    // loaded here, for a film going on there with it
    void offerFile(const std::string& key, const std::string& path);
    // The picture at a time of the film playing (GET .../thumb/<seconds>: a JPEG, for the app's
    // seeking preview): `picture` gives its bytes ("" none yet). Called on a connection's thread.
    void setThumbs(std::function<std::string(double)> picture);
    // A film's picture for the phones' lists (GET poster/<key>): 200 and its JPEG, 202 being
    // made (asked again later), 410 none. With the film's key and path (a file it serves).
    void setPosters(std::function<int(const std::string& key, const std::string& path, std::string& jpeg)> poster);
    // A file behind a key that has to be made readable first (the iPhone: a video in Photos, a
    // song in Music, copied out of their libraries): called on the connection's thread with what
    // setLibrary gave for the key, returns the file to send ("" none). Can take a while.
    void setResolver(std::function<std::string(const std::string&)> resolve);
    // the page's name (home screen, tab) and what an old link says, in the player's language
    void setTexts(const std::string& appName, const std::string& staleLink);
    // Tolga Player is quitting: the phone is told so (its page says Tolga Player was closed).
    // Waits up to `ms` for a phone that was watching to ask once more.
    void closing(int ms);
    std::vector<RemoteCommand> takeCommands();  // what the phone asked for since the last call
    // a phone asked for the state within the last few seconds (one is watching)
    bool phoneConnected() const;

private:
    void serve();
    void handle(intptr_t client);
    void sendFile(intptr_t client, const std::string& path, const std::string& head, bool body);

    std::thread m_thread;
    std::atomic<bool> m_running{false};
    std::atomic<bool> m_quit{false};
    intptr_t m_listen = -1;
    int m_port = 0;
    std::string m_token;
    std::function<void()> m_wake;

    mutable std::mutex m_mutex;
    std::string m_state = "{}";
    // The state's number, one more each time it changes (the playing time moving on doesn't count:
    // the phone moves it on itself), and when it last did. A device that asks for the state with
    // the number it has (GET state?w=<n>) is answered when it changes, or after 10 s.
    std::string m_stateKey;               // (the state without its time, to see a change)
    uint64_t m_stateVer = 1, m_stateChangedMs = 0;
    uint64_t m_libraryVer = 1;            // the same for the library's lists (setLibrary)
    std::condition_variable m_stateCv;
    std::atomic<int> m_waiting{0};        // devices waiting for a change now
    std::string m_appName = "Tolga Player Remote";
    std::string m_staleLink = "This remote link no longer works. Scan the code in Tolga Player again: Settings > General > Phone Remote.";
    std::vector<RemoteCommand> m_commands;
    std::string m_info = "{}";
    std::string m_licenseKey;
    std::string m_library = "{}";
    std::string m_libraryLite = "{}";   // ... without a phone's Photos and Music (GET library/lite)
    std::string m_recent = "{\"recent\":[]}";   // the library's recent list alone (GET recent)
    std::map<std::string, std::string> m_files;  // key -> path
    std::function<std::string(const std::string&)> m_resolve;
    std::function<std::string(double)> m_thumbs;
    std::function<int(const std::string&, const std::string&, std::string&)> m_posters;
    std::vector<std::pair<std::string, std::string>> m_roots;   // shared folders: name, path
    std::map<std::string, std::string> m_folderKeys;            // a folder listed: key -> path
    std::map<std::string, std::string> m_browseFiles;           // a file listed in one: key -> path
    // those of them checked again as they are opened: key -> the canonical folder they must be
    // in ("" the shared folders). (Files offered by the app itself, offerFile, aren't.)
    std::map<std::string, std::string> m_checkInside;
    std::string browse(const std::string& key);                 // the JSON of a folder ("" none)
    std::atomic<uint64_t> m_lastSeenMs{0};
    std::atomic<int> m_active{0};               // connections being answered (each on its own thread)
    std::vector<intptr_t> m_open;               // their sockets (stop() cuts them, so a stalled stream ends at once)
    // Their threads, joined: stop() returns only when each has ended, so none of them uses this
    // object (or the app's callbacks: posters, previews) after it. Finished ones are joined as the
    // server goes (serve()); only serve() and stop(), after serve() ended, touch the list.
    struct Connection {
        std::thread thread;
        std::shared_ptr<std::atomic<bool>> done;
    };
    std::vector<Connection> m_connections;
    void joinFinished();
};

// This computer's address on the home network (192.168.1.20...), for the phone; "" if none.
std::string localNetworkAddress();
// A new secret for the remote's address: 24 hexadecimal digits from the system's random source.
std::string newRemoteToken();
