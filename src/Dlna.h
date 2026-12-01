#pragma once
// Media servers on the home network (DLNA / UPnP AV: Plex, Jellyfin, Emby, Kodi, a NAS's media
// server, many routers): found with SSDP, browsed through their ContentDirectory service. The
// videos are then plain http addresses that mpv plays. Network work runs on threads of its own;
// `wake` is called when something changed.
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

struct DlnaServer {
    std::string id;          // its UDN ("uuid:...")
    std::string name;        // friendlyName
    std::string control;     // the ContentDirectory's control address
    std::string service;     // its service type (":1" or ":2"), for the SOAP action
};

struct DlnaEntry {
    std::string id, title;
    bool folder = false;
    std::string url;         // a file: where it is played from
    std::string kind;        // "video", "audio", "image" or "" (from the upnp:class / mime type)
    std::string duration;    // "1:52:10.000" as the server gives it ("" unknown)
};

struct DlnaListing {
    std::string serverId, objectId;
    bool busy = false;
    std::string error;       // English, for T()
    std::vector<DlnaEntry> entries;
    uint64_t serial = 0;     // bumps when a listing arrives
};

class Dlna {
public:
    explicit Dlna(std::function<void()> wake);
    ~Dlna();
    // Look for servers (again); they arrive over a few seconds.
    void discover();
    bool searching() const;
    std::vector<DlnaServer> servers() const;
    // The children of a folder ("0": the server's top), replacing the last listing.
    void browse(const DlnaServer& server, const std::string& objectId);
    DlnaListing listing() const;

private:
    struct State;
    std::shared_ptr<State> m;
};
