#include "SingleInstance.h"

#ifndef __APPLE__

#include <cstring>
#include <string>
#include <thread>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#else
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>
#include <cstdlib>
#endif

namespace single {
namespace {

// the files as one message: each path, then a 0 byte
std::string pack(const std::vector<std::string>& files) {
    std::string m;
    for (const std::string& f : files) m += f + '\0';
    return m;
}

std::vector<std::string> unpack(const std::string& m) {
    std::vector<std::string> out;
    size_t at = 0;
    while (at < m.size()) {
        const size_t end = m.find('\0', at);
        const std::string f = m.substr(at, end == std::string::npos ? std::string::npos : end - at);
        if (!f.empty()) out.push_back(f);
        if (end == std::string::npos) break;
        at = end + 1;
    }
    return out;
}

#ifdef _WIN32
// one pipe per user (a session's own)
std::wstring pipeName() {
    wchar_t user[256] = L"user";
    DWORD n = 256;
    GetUserNameW(user, &n);
    return std::wstring(L"\\\\.\\pipe\\TolgaPlayer-") + user;
}
#else
std::string socketPath() {
    if (const char* dir = std::getenv("XDG_RUNTIME_DIR"); dir && *dir) return std::string(dir) + "/tolga-player.sock";
    return "/tmp/tolga-player-" + std::to_string(getuid()) + ".sock";
}
#endif

}  // namespace

bool forwardToRunning(const std::vector<std::string>& files) {
    if (files.empty()) return false;
    const std::string message = pack(files);
#ifdef _WIN32
    HANDLE pipe = CreateFileW(pipeName().c_str(), GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, 0, nullptr);
    if (pipe == INVALID_HANDLE_VALUE) return false;
    AllowSetForegroundWindow(ASFW_ANY);  // (the running one may come to the front)
    DWORD written = 0;
    const bool ok = WriteFile(pipe, message.data(), DWORD(message.size()), &written, nullptr) && written == message.size();
    CloseHandle(pipe);
    return ok;
#else
    const int s = socket(AF_UNIX, SOCK_STREAM, 0);
    if (s < 0) return false;
    sockaddr_un addr{};
    addr.sun_family = AF_UNIX;
    std::strncpy(addr.sun_path, socketPath().c_str(), sizeof addr.sun_path - 1);
    bool ok = connect(s, reinterpret_cast<sockaddr*>(&addr), sizeof addr) == 0;
    for (size_t sent = 0; ok && sent < message.size();) {
        const ssize_t n = send(s, message.data() + sent, message.size() - sent, 0);
        if (n <= 0) ok = false;
        else sent += size_t(n);
    }
    close(s);
    return ok;
#endif
}

void listen(std::function<void(const std::vector<std::string>&)> onFiles) {
#ifdef _WIN32
    std::thread([onFiles] {
        const std::wstring name = pipeName();
        for (;;) {
            HANDLE pipe = CreateNamedPipeW(name.c_str(), PIPE_ACCESS_INBOUND, PIPE_TYPE_BYTE | PIPE_WAIT | PIPE_REJECT_REMOTE_CLIENTS,
                                           PIPE_UNLIMITED_INSTANCES, 0, 64 * 1024, 0, nullptr);
            if (pipe == INVALID_HANDLE_VALUE) return;
            if (ConnectNamedPipe(pipe, nullptr) || GetLastError() == ERROR_PIPE_CONNECTED) {
                std::string message;
                char buf[4096];
                DWORD n = 0;
                while (ReadFile(pipe, buf, sizeof buf, &n, nullptr) && n > 0) message.append(buf, n);
                const std::vector<std::string> files = unpack(message);
                if (!files.empty()) onFiles(files);
            }
            DisconnectNamedPipe(pipe);
            CloseHandle(pipe);
        }
    }).detach();
#else
    const std::string path = socketPath();
    const int s = socket(AF_UNIX, SOCK_STREAM, 0);
    if (s < 0) return;
    sockaddr_un addr{};
    addr.sun_family = AF_UNIX;
    std::strncpy(addr.sun_path, path.c_str(), sizeof addr.sun_path - 1);
    unlink(path.c_str());  // (left by a Tolga Player that didn't quit cleanly: no one answered on it)
    if (bind(s, reinterpret_cast<sockaddr*>(&addr), sizeof addr) != 0 || ::listen(s, 4) != 0) {
        close(s);
        return;
    }
    chmod(path.c_str(), 0600);  // (this user's only)
    std::thread([s, onFiles] {
        for (;;) {
            const int c = accept(s, nullptr, nullptr);
            if (c < 0) continue;
            std::string message;
            char buf[4096];
            for (;;) {
                const ssize_t n = recv(c, buf, sizeof buf, 0);
                if (n <= 0) break;
                message.append(buf, size_t(n));
                if (message.size() > (1u << 20)) break;
            }
            close(c);
            const std::vector<std::string> files = unpack(message);
            if (!files.empty()) onFiles(files);
        }
    }).detach();
#endif
}

}  // namespace single

#endif  // !__APPLE__
