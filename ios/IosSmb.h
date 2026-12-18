#pragma once
// Shared folders (SMB: a NAS, a Windows or Mac computer) on the iPhone/iPad, with libsmb2
// (LGPL, its own framework). The Files app can open them too, but it copies a file whole to the
// phone before an app may read it; here a video plays as it is read, from any point.
//
// mpv plays "smb2://host/share/folder/file.mkv" (its own name: an mpv built with Samba's library
// has "smb" already): the address is opened through mpv's stream callbacks with the login kept
// for that host. Passwords are never part of an address.

#include <mpv/client.h>

#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace smb {

struct Login {
    std::string host;            // "nas.local", "192.168.1.20"
    std::string user, password;  // empty user: as a guest
    std::string domain;          // usually empty
};

struct Entry {
    std::string name;
    bool folder = false;
    uint64_t size = 0;
};

// "smb://host/share/a/b.mkv" (or smb2://) -> host, share and the path in it ("a/b.mkv"); %XX decoded
bool parse(const std::string& url, std::string& host, std::string& share, std::string& path);
// "smb2://host/share/path", what mpv opens (the parts as they are: mpv takes them so)
std::string address(const std::string& host, const std::string& share, const std::string& path);

// The server's shared folders (not the hidden ones, nor printers). Blocks: call on a thread.
std::vector<std::string> shares(const Login& login, std::string& error);
// A folder of a share: folders first, then the files, by name ("2" before "10"). Blocks.
bool list(const Login& login, const std::string& share, const std::string& path, std::vector<Entry>& out,
          std::string& error);

// mpv opens "smb2://..." through here; `loginFor` gives the login for a host (false: none kept,
// then it is tried as a guest).
using LoginFor = std::function<bool(const std::string& host, Login& login)>;
bool registerWithMpv(mpv_handle* mpv, LoginFor loginFor);

}  // namespace smb
