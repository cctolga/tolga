#pragma once
// Tolga Player on this computer, as the app on an iPhone or iPad sees it (docs/ecosystem.md):
// which computer this is (an ID kept for good, its name), the keys its files are asked for by,
// and its announcement on the home network (Bonjour / mDNS, "_tolga._tcp"), so the app finds
// it again when its address changes. The phone remote's server (RemoteServer) does the rest.

#include <memory>
#include <string>

namespace tolgalink {

constexpr int kApi = 1;                          // what /info says; raised when the app must know
constexpr const char* kService = "_tolga._tcp";  // the Bonjour service type

// This computer's ID: random, made once and kept in <config dir>/link-id.txt (32 hex digits)
std::string computerId(const std::string& configDir);
// The computer's name as people know it ("Tolga's MacBook Pro"; the host name elsewhere)
std::string computerName();
// The key a file is asked for by (GET .../file/<key>): 16 hex digits of its path's hash
std::string fileKey(const std::string& path);

// The announcement on the home network: while it runs, a phone on the same network finds
// "<name>._tolga._tcp.local" with this computer's address, the server's port and its ID
// (TXT "id=...", "v=1"). macOS: the system's Bonjour; Linux, Windows: a small responder.
class Advertiser {
public:
    Advertiser();
    ~Advertiser();
    Advertiser(const Advertiser&) = delete;
    Advertiser& operator=(const Advertiser&) = delete;

    // (again with other values: the old announcement goes first)
    void start(const std::string& name, const std::string& id, int port);
    void stop();
    bool running() const;

    struct Impl;

private:
    std::unique_ptr<Impl> m;
};

}  // namespace tolgalink
