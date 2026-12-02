#pragma once
// The phone remote: a small web server on the home network. A phone opens its page (from the
// QR code in Settings > General > Phone Remote) and controls the player from there: play and
// pause, seeking, volume, audio and subtitle tracks, the playlist. It works while a video plays
// on the Apple TV too, as the control bar does.
//
// Every address starts with a secret (the token in the QR code): without it, nothing but a
// "scan the code again" page. The server runs only while the remote is switched on.
//
// Threads: the server answers on its own thread. The main loop gives it the player's state as
// JSON (setState) and takes the phone's commands (takeCommands); a command wakes the main loop.

#include <atomic>
#include <functional>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

struct RemoteCommand {
    std::string name;   // "toggle", "seek", "seekto", "volume", "mute", "audio", "sub", "play", "next", "prev", "fullscreen"
    std::string value;  // its number, as the page sent it ("" when it has none)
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

    std::thread m_thread;
    std::atomic<bool> m_running{false};
    std::atomic<bool> m_quit{false};
    intptr_t m_listen = -1;
    int m_port = 0;
    std::string m_token;
    std::function<void()> m_wake;

    mutable std::mutex m_mutex;
    std::string m_state = "{}";
    std::string m_appName = "Tolga Player Remote";
    std::string m_staleLink = "This remote link no longer works. Scan the code in Tolga Player again: Settings > General > Phone Remote.";
    std::vector<RemoteCommand> m_commands;
    std::atomic<uint64_t> m_lastSeenMs{0};
};

// This computer's address on the home network (192.168.1.20...), for the phone; "" if none.
std::string localNetworkAddress();
// A new secret for the remote's address: 24 hexadecimal digits from the system's random source.
std::string newRemoteToken();
