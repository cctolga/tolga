#include "IosSmb.h"

#include "MediaUtils.h"  // naturalLess

extern "C" {
#include <smb2/smb2.h>
#include <smb2/libsmb2.h>
#include <smb2/libsmb2-raw.h>
#include <smb2/libsmb2-dcerpc-srvsvc.h>
#include <mpv/stream_cb.h>
}

#include <fcntl.h>
#include <poll.h>

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <memory>
#include <mutex>

namespace smb {
namespace {

LoginFor g_loginFor;
std::mutex g_loginMutex;

std::string decode(const std::string& s) {
    std::string out;
    for (size_t i = 0; i < s.size(); ++i) {
        if (s[i] == '%' && i + 2 < s.size() && std::isxdigit(static_cast<unsigned char>(s[i + 1])) &&
            std::isxdigit(static_cast<unsigned char>(s[i + 2]))) {
            out += char(std::stoi(s.substr(i + 1, 2), nullptr, 16));
            i += 2;
        } else {
            out += s[i];
        }
    }
    return out;
}

// a connected context on `share` of the login's host (nullptr and `error` when it didn't work)
struct Context {
    smb2_context* c = nullptr;
    ~Context() {
        if (c) {
            smb2_disconnect_share(c);
            smb2_destroy_context(c);
        }
    }
};

std::unique_ptr<Context> connect(const Login& login, const std::string& share, std::string& error) {
    auto ctx = std::make_unique<Context>();
    ctx->c = smb2_init_context();
    if (!ctx->c) {
        error = "out of memory";
        return nullptr;
    }
    smb2_set_security_mode(ctx->c, SMB2_NEGOTIATE_SIGNING_ENABLED);
    smb2_set_timeout(ctx->c, 20);
    if (!login.user.empty()) smb2_set_user(ctx->c, login.user.c_str());
    smb2_set_password(ctx->c, login.password.c_str());
    if (!login.domain.empty()) smb2_set_domain(ctx->c, login.domain.c_str());
    if (smb2_connect_share(ctx->c, login.host.c_str(), share.c_str(), login.user.empty() ? nullptr : login.user.c_str()) < 0) {
        error = smb2_get_error(ctx->c);
        std::fprintf(stderr, "[smb] %s/%s: %s\n", login.host.c_str(), share.c_str(), error.c_str());
        return nullptr;
    }
    return ctx;
}

// ---- a file mpv reads
struct Stream {
    std::unique_ptr<Context> ctx;
    smb2fh* fh = nullptr;
    int64_t pos = 0, size = -1;
    uint32_t maxRead = 65536;
    std::string what;
};

int64_t readFn(void* cookie, char* buf, uint64_t n) {
    Stream* s = static_cast<Stream*>(cookie);
    if (s->size >= 0 && s->pos >= s->size) return 0;
    const uint32_t want = uint32_t(std::min<uint64_t>(n, s->maxRead));
    const int got = smb2_pread(s->ctx->c, s->fh, reinterpret_cast<uint8_t*>(buf), want, uint64_t(s->pos));
    if (got < 0) {
        std::fprintf(stderr, "[smb] read %s at %lld: %s\n", s->what.c_str(), (long long)s->pos, smb2_get_error(s->ctx->c));
        return -1;
    }
    s->pos += got;
    return got;
}

int64_t seekFn(void* cookie, int64_t offset) {
    Stream* s = static_cast<Stream*>(cookie);
    if (offset < 0 || (s->size >= 0 && offset > s->size)) return MPV_ERROR_GENERIC;
    s->pos = offset;
    return offset;
}

int64_t sizeFn(void* cookie) {
    const Stream* s = static_cast<Stream*>(cookie);
    return s->size >= 0 ? s->size : MPV_ERROR_UNSUPPORTED;
}

void closeFn(void* cookie) {
    Stream* s = static_cast<Stream*>(cookie);
    if (s->fh) smb2_close(s->ctx->c, s->fh);
    std::fprintf(stderr, "[smb] closed %s\n", s->what.c_str());
    delete s;
}

int openFn(void*, char* uri, mpv_stream_cb_info* info) {
    std::string host, share, path;
    if (!parse(uri, host, share, path) || share.empty() || path.empty()) return MPV_ERROR_LOADING_FAILED;
    Login login;
    login.host = host;
    {
        std::lock_guard<std::mutex> lock(g_loginMutex);
        if (g_loginFor) g_loginFor(host, login);
    }
    std::string error;
    auto s = std::make_unique<Stream>();
    s->what = host + "/" + share + "/" + path;
    s->ctx = connect(login, share, error);
    if (!s->ctx) return MPV_ERROR_LOADING_FAILED;
    s->fh = smb2_open(s->ctx->c, path.c_str(), O_RDONLY);
    if (!s->fh) {
        std::fprintf(stderr, "[smb] open %s: %s\n", s->what.c_str(), smb2_get_error(s->ctx->c));
        return MPV_ERROR_LOADING_FAILED;
    }
    smb2_stat_64 st{};
    if (smb2_fstat(s->ctx->c, s->fh, &st) == 0) s->size = int64_t(st.smb2_size);
    s->maxRead = std::max<uint32_t>(65536, std::min<uint32_t>(smb2_get_max_read_size(s->ctx->c), 1u << 20));
    std::fprintf(stderr, "[smb] opened %s (%lld bytes, reads up to %u)\n", s->what.c_str(), (long long)s->size, s->maxRead);
    info->cookie = s.release();
    info->read_fn = readFn;
    info->seek_fn = seekFn;
    info->size_fn = sizeFn;
    info->close_fn = closeFn;
    return 0;
}

}  // namespace

bool parse(const std::string& url, std::string& host, std::string& share, std::string& path) {
    size_t skip = 0;
    if (url.rfind("smb://", 0) == 0) skip = 6;
    else if (url.rfind("smb2://", 0) == 0) skip = 7;
    else return false;
    const std::string rest = url.substr(skip);
    const size_t a = rest.find('/');
    host = decode(rest.substr(0, a));
    share.clear();
    path.clear();
    if (a == std::string::npos) return !host.empty();
    const std::string after = rest.substr(a + 1);
    const size_t b = after.find('/');
    share = decode(after.substr(0, b));
    if (b != std::string::npos) path = decode(after.substr(b + 1));
    while (!path.empty() && path.back() == '/') path.pop_back();
    return !host.empty();
}

std::string address(const std::string& host, const std::string& share, const std::string& path) {
    std::string a = "smb2://" + host + "/" + share;
    if (!path.empty()) a += "/" + path;
    return a;
}

std::vector<std::string> shares(const Login& login, std::string& error) {
    std::vector<std::string> out;
    auto ctx = connect(login, "IPC$", error);
    if (!ctx) return out;
    struct Result {
        bool done = false;
        int status = 0;
        std::vector<std::string> names;
    } r;
    auto cb = [](smb2_context* c, int status, void* data, void* priv) {
        Result* res = static_cast<Result*>(priv);
        res->done = true;
        res->status = status;
        if (status) return;
        auto* rep = static_cast<srvsvc_NetrShareEnum_rep*>(data);
        const auto& l1 = rep->ses.ShareInfo.Level1;
        for (uint32_t i = 0; i < l1.EntriesRead; ++i) {
            const auto& s = l1.Buffer->share_info_1[i];
            if ((s.type & 3) != SHARE_TYPE_DISKTREE || (s.type & SHARE_TYPE_HIDDEN)) continue;
            const std::string name = s.netname.utf8 ? s.netname.utf8 : "";
            if (name.empty() || name.back() == '$') continue;
            res->names.push_back(name);
        }
        smb2_free_data(c, rep);
    };
    if (smb2_share_enum_async(ctx->c, SHARE_INFO_1, cb, &r) != 0) {
        error = smb2_get_error(ctx->c);
        return out;
    }
    for (int waited = 0; !r.done && waited < 200; ++waited) {   // (20 s)
        pollfd pfd{smb2_get_fd(ctx->c), short(smb2_which_events(ctx->c)), 0};
        if (poll(&pfd, 1, 100) < 0) break;
        if (pfd.revents && smb2_service(ctx->c, pfd.revents) < 0) {
            error = smb2_get_error(ctx->c);
            break;
        }
    }
    if (!r.done) {
        if (error.empty()) error = "no answer";
        return out;
    }
    if (r.status) {
        error = std::strerror(-r.status);
        return out;
    }
    std::sort(r.names.begin(), r.names.end(), naturalLess);
    return r.names;
}

bool list(const Login& login, const std::string& share, const std::string& path, std::vector<Entry>& out,
          std::string& error) {
    out.clear();
    auto ctx = connect(login, share, error);
    if (!ctx) return false;
    smb2dir* dir = smb2_opendir(ctx->c, path.c_str());
    if (!dir) {
        error = smb2_get_error(ctx->c);
        return false;
    }
    while (smb2dirent* e = smb2_readdir(ctx->c, dir)) {
        if (!e->name || e->name[0] == '.' || e->name[0] == 0) continue;   // ".", "..", hidden ones
        Entry x;
        x.name = e->name;
        x.folder = e->st.smb2_type == SMB2_TYPE_DIRECTORY;
        x.size = e->st.smb2_size;
        out.push_back(std::move(x));
    }
    smb2_closedir(ctx->c, dir);
    std::sort(out.begin(), out.end(), [](const Entry& a, const Entry& b) {
        return a.folder != b.folder ? a.folder : naturalLess(a.name, b.name);
    });
    return true;
}

bool registerWithMpv(mpv_handle* mpv, LoginFor loginFor) {
    {
        std::lock_guard<std::mutex> lock(g_loginMutex);
        g_loginFor = std::move(loginFor);
    }
    // (its own name: an mpv built with Samba's library already has "smb")
    const int r = mpv_stream_cb_add_ro(mpv, "smb2", nullptr, openFn);
    std::fprintf(stderr, "[smb] smb2:// for mpv: %s\n", r < 0 ? mpv_error_string(r) : "ok");
    return r >= 0;
}

}  // namespace smb
