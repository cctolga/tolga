#pragma once
// Tolga Player on an iPhone or iPad, talking to Tolga Player on the user's computers
// (docs/ecosystem.md). A computer is paired once: the phone remote's page on the computer
// (Settings > General > Phone Remote, its QR code) has a link that opens the app with the
// computer's address and secret ("tolgaplayer://link?u=http://<ip>:<port>/<secret>/"). From then
// on the app finds it on the home network by its ID (Bonjour, "_tolga._tcp"), also when its
// address changes, and can:
//  - show what plays there and work as its remote (GET .../state, POST .../cmd)
//  - list its recent files and playlist with where each was left (GET .../library)
//  - play one of them here, streamed (GET .../file/<key>), and tell the computer where it was
//    left here ("resume"), or send it back there to go on from here ("open").
//
// Threads: the requests go out on a worker thread of its own; what they bring back is read
// with the getters (copies) on the main thread. `wake` is called when something changed.

#include <atomic>
#include <chrono>
#include <ctime>
#include <condition_variable>
#include <cstdint>
#include <cstdio>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <map>
#include <set>
#include <string>
#include <thread>
#include <vector>

// The time of day to the millisecond ("15:24:07.123"), for log lines that are compared with
// another device's (its lines relayed here with TOLGA_LINK_DEBUG=1)
inline std::string linkClock() {
    using namespace std::chrono;
    const auto now = system_clock::now();
    const std::time_t t = system_clock::to_time_t(now);
    std::tm tm{};
#ifdef _WIN32
    localtime_s(&tm, &t);
#else
    localtime_r(&t, &tm);
#endif
    char b[32];
    std::snprintf(b, sizeof b, "%02d:%02d:%02d.%03d", tm.tm_hour, tm.tm_min, tm.tm_sec,
                  int(duration_cast<milliseconds>(now.time_since_epoch()).count() % 1000));
    return b;
}

struct LinkComputer {
    std::string id;          // the computer's own ID (link-id.txt there)
    std::string name;        // "Tolga's MacBook Pro"
    std::string os, version; // "macOS", "0.1.36"
    std::string token;       // the remote's secret (from the pairing link)
    std::string host;        // its address now (IPv4)
    int port = 0;
    bool online = false;     // it answered a moment ago
    bool found = false;      // Bonjour sees it on this network now
    std::string problem;     // why it can't be reached ("" fine): an old link, another network...
};

struct LinkFile {
    std::string key, name;   // the key it is asked for by; its file name
    std::string title, sub;  // a phone's: a song's title and artist, a video's date ("" none)
    double pos = -1.0;       // where it was left there (-1: from the start)
    double dur = -1.0;       // its length (-1: not known)
    bool current = false;    // the one playing there (playlist)
    int64_t when = 0;        // when it was last opened there (recent; unix seconds, 0 not known)
    std::string url;         // what plays there is a stream (no key): its address
};

struct LinkLibrary {
    bool ok = false;
    std::vector<LinkFile> recent, playlist;
    std::vector<LinkFile> photos, music;   // a phone's: the videos in Photos, the songs in Music
    bool hasNow = false;     // something plays there
    LinkFile now;            // ... this (pos: where it is now)
    std::string nowTitle, nowTv;   // its title; the TV it plays on ("" the computer itself)
    bool nowPaused = false;
};

struct LinkFolder {         // a folder the computer shares (Movies, Music...), as listed
    bool done = false, ok = false;
    std::string id, key;     // the computer, the folder's key ("" the shared folders themselves)
    std::string name;
    struct Entry { std::string key, name; bool dir = false; int kind = 0; };   // kind: 1 video, 2 sound
    std::vector<Entry> entries;
};
struct LinkTrack {
    int64_t id = 0;
    std::string name;
    bool selected = false;
};

struct LinkState {           // what the computer's player is doing (its remote's state)
    bool ok = false;
    bool closed = false;     // Tolga Player was closed there
    bool idle = true, paused = false, muted = false;
    std::string title, tv;   // tv: the TV it plays on ("" the computer)
    std::string style;       // how it plays there (PlayStyle.h's JSON: sound, subtitles, delays)
    double pos = 0.0, dur = 0.0;
    int volume = 100;
    std::vector<LinkTrack> audio, subs;
    double subDelay = 0.0;           // its subtitles' delay (seconds, + later); hasSubDelay: said (newer computers)
    bool hasSubStyle = false;        // how its subtitles look (newer computers; not while on a TV):
    int subStyle[4] = {1, 0, 0, 0};  //   size 0-3 (80/100/125/150%), color 0-1, box 0-1, position 0-1
    bool hasSubDelay = false;
    // its search on OpenSubtitles for this phone ("subsearch", then "subdl" with a result's id):
    // how it goes (in the computer's language; "" none lately) and what it found
    bool hasSubFind = false;         // (newer computers)
    std::string subFindText;
    bool subFindBusy = false;
    struct SubResult { int64_t id = 0; std::string lang, name; int64_t downloads = 0; bool match = false, done = false; };
    std::vector<SubResult> subResults;
    // its next-episode card (a video's last 10 seconds): the next one's name, the seconds left
    // when it was read ("" / -1: not shown there); its buttons are "nextnow" and "nextcancel"
    std::string nextUp;
    int nextUpSecs = -1;
    double speed = 1.0;              // its speed, and how the computer says it ("1.25x")
    std::string speedText;
    int sleep = -1;                  // its sleep timer's choice (an index of sleepChoices; -1 none there)
    std::string sleepText;           // "Off", "12 min left", "End of video" (in the computer's language)
    std::vector<std::string> sleepChoices;
    std::vector<int> sleepMinutes;   // each choice's minutes (0 off, -1 the end of the video; empty: not said)
    int sleepLeft = 0;               // seconds left
    uint64_t atMs = 0;       // when it was read (the position moves on from there while playing)
};

class LinkClient {
public:
    // `configDir`: the computers paired are kept in <configDir><file> (a computer keeps the
    // phones that offered it their files the same way, in link-phones.json)
    LinkClient(std::string configDir, std::function<void()> wake, const std::string& file = "link-computers.json");
    ~LinkClient();

    // "tolgaplayer://link?u=..." (from the computer's remote page), or the remote's address
    // itself ("http://<ip>:<port>/<secret>/", its QR code scanned in the app): the computer is
    // asked who it is and kept. Done on the worker; pairingResult() says how it went.
    void pair(const std::string& appUrl, bool automatic = false);   // automatic: a phone that announced itself
    // "" while it runs or before any; else the computer's name, or an error (ok false)
    struct PairResult { bool done = false, ok = false; std::string text, id; };
    PairResult pairingResult() const;

    std::vector<LinkComputer> computers() const;
    void forget(const std::string& id);
    // Taken off here, and the other side told ("unpair", with `selfId`: who we are there), so
    // the link ends both ways. When it can't be told now (off), it is told when it answers again
    // (kept in the file till then); an automatic pairing with it (its announcing) is refused
    // meanwhile. A pairing the user makes (a code scanned), or clearForgotten(), ends that.
    void unpair(const std::string& id, const std::string& selfId);
    void clearForgotten();

    // A computer's license for this phone (ios): while wanted (casting isn't unlocked here), each
    // paired computer that answers is asked for its license key (GET .../license). A key it
    // gives is taken once with the computer's name; the caller checks and activates it.
    void wantLicense(bool want);
    bool takeLicense(std::string& key, std::string& from);

    // the computer whose page is open: its state and library kept fresh (about once a second;
    // `slow`: every 5 s, for a card that only says what plays there). A phone's Photos and
    // Music lists are read when its page opens and every 30 s, not each time.
    void watch(const std::string& id, bool slow = false);
    LinkState state() const;
    LinkLibrary library() const;

    // The recent files of each paired device that answers (read every few seconds, by id), to
    // show with this one's own: one user, one list. A device that stops answering drops out.
    std::map<std::string, std::vector<LinkFile>> recents() const;
    void readRecentsSoon();   // (the home screen just came up)

    // a remote command ("toggle", "seek", "seekto", "volume", "audio", "sub", ...; "open" and
    // "resume" with a library file's key, where it is, and its length)
    void command(const std::string& id, const std::string& name, const std::string& value,
                 double pos = -1.0, double dur = -1.0, const std::string& style = {});
    // GET <its address><path> now, on the caller's thread (a picture, say); false: no answer
    bool get(const std::string& id, const std::string& path, int timeoutMs, int& status, std::string& body) const;
    // The same, sent at once on a thread of its own (not behind the worker's reading), and to a
    // device marked off too (it may have just come on): for what must happen right away
    void commandNow(const std::string& id, const std::string& name, const std::string& value);
    // whether each one answers, asked now (one just said it is there)
    void checkSoon();
    // A paired device told us itself that it came on or is leaving (its "phone" / "phoneoff"
    // command): taken as on / off at once, not at the next check (up to 15 s)
    void heard(const std::string& id, bool on);
    // One whose file plays here: asked whether it answers every 1.5 s ("" none). Two answers
    // missed in a row and it is off (online false): the player stops it, says so.
    void keepAlive(const std::string& id);
    bool gone(const std::string& id) const;   // keepAlive's one missed two in a row
    // A folder of the computer's (Movies, Music, Downloads... and the folders in them): asked on
    // the worker, folder() has it once it came ("" key: the shared folders themselves). Its files
    // stream like the library's, by their keys (fileUrl).
    void browse(const std::string& id, const std::string& key);
    LinkFolder folder() const;
    // The computer's picture at a time of the film playing there (its seeking preview), asked on
    // the worker: only the latest one asked for is fetched. thumbnail() gives the last that came
    // (a JPEG; its time and a number that changes with each new one).
    void askThumbnail(const std::string& id, double seconds);
    bool thumbnail(std::string& jpeg, double& seconds, uint64_t& serial) const;
    // the address it is reached at now ("http://<ip>:<port>/<secret>/"; "" not known)
    std::string address(const std::string& id) const;
    // the address a library file streams from (for the player); "" if the computer isn't known
    std::string fileUrl(const std::string& id, const std::string& key, const std::string& name) const;
    // the computer and key of a stream address made by fileUrl ("" when it isn't one)
    bool parseFileUrl(const std::string& url, std::string& id, std::string& key) const;

    // Bonjour (the platform's): a computer seen on the network, or gone
    void found(const std::string& id, const std::string& name, const std::string& host, int port);
    void lost(const std::string& id);

private:
    struct Job {
        enum Kind { Pair, Command, Browse, Thumb, Unpair } kind;
        std::string url, id, name, value, style;
        double pos = -1.0, dur = -1.0;
        bool automatic = false;   // Pair: a phone's announcing (not a code the user scanned)
    };
    bool tellUnpaired(const LinkComputer& c, const std::string& selfId);   // "unpair" sent: it answered
    void worker();
    // The watched one's state as it changes: asks it with the number of the state it has and is
    // answered when there is a newer one (RemoteServer: GET state?w=). A computer with an older
    // Tolga Player answers at once without a number: then the worker's reading every 850 ms does.
    void waiter();
    // The commands, sent in order on a thread of their own (not behind the worker's reading); a
    // volume, seek or subtitle delay not sent yet is replaced by a newer one of the same kind
    void sender();
    void load();
    void save() const;   // (m_mutex held)
    void refresh(const std::string& id);
    void checkAll();
    void askLicense(const LinkComputer& c);
    void readRecents();
    bool target(const std::string& id, std::string& host, int& port, std::string& token) const;
    void setOnline(const std::string& id, bool online, const std::string& problem);

    std::string m_file;
    std::function<void()> m_wake;
    mutable std::mutex m_mutex;
    std::condition_variable m_cv;
    std::vector<LinkComputer> m_computers;
    std::vector<std::pair<LinkComputer, std::string>> m_forgotten;   // unpaired, not told yet: it, and who we are there
    std::deque<Job> m_jobs;
    std::string m_watch;
    bool m_watchSlow = false;
    std::string m_alive;          // keepAlive's
    int m_aliveMissed = 0;
    uint64_t m_fullLibraryAt = 0;   // when the watched one's whole library (Photos, Music) was read
    LinkState m_state;
    LinkLibrary m_library;
    std::map<std::string, std::vector<LinkFile>> m_recents;
    PairResult m_pair;
    LinkFolder m_folder;
    std::string m_thumbId, m_thumbJpeg;
    double m_thumbWant = -1.0, m_thumbAt = -1.0;
    uint64_t m_thumbSerial = 0;
    bool m_quit = false;
    bool m_checkSoon = true;
    bool m_recentsSoon = true;
    bool m_listed = false;   // (checkAll logged the paired ones)
    bool m_wantLicense = false;
    std::string m_licenseKey, m_licenseFrom;          // (a key a computer gave, not taken yet)
    std::map<std::string, uint64_t> m_licenseAsked;   // (computer id: when it was last asked)
    bool m_watchChanged = false;   // another computer's page opened: read at once   // whether each computer answers: asked at the start, and when Bonjour sees one
    std::thread m_thread;
    std::thread m_waitThread, m_sendThread;
    std::condition_variable m_waitCv, m_sendCv;
    std::deque<Job> m_commands;          // (sender's)
    std::string m_waitingOn;             // the one waiter has a state number from ("" none)
    bool m_waitWorks = false;            // ... and it answers that way (the worker reads less often)
    bool m_libraryChanged = false;       // its lists changed: the worker reads them at once
    std::set<std::string> m_noWaiting;   // ones that answered without a number (older Tolga Player)
    std::mutex m_waitSockMutex;
    intptr_t m_waitSock = -1;            // waiter's request now (cut when the watched one changes)
    void cutWaiting();

    struct Browser;
    std::unique_ptr<Browser> m_browser;   // Bonjour (Apple); none elsewhere yet
};

// tiny HTTP for the home network (exposed for tests): one request, "Connection: close"
// host: an IPv4 address; false when nothing came back (status 0)
// onSocket: told the socket once it is made, and -1 just before it is closed (another thread may
// shut it down in between, to end a request that waits)
bool linkHttp(const std::string& host, int port, const std::string& method, const std::string& path,
              const std::string& body, int timeoutMs, int& status, std::string& reply,
              const std::function<void(intptr_t)>& onSocket = {});
