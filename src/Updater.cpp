#include "Updater.h"
#include "DefaultApp.h"
#include "Paths.h"

#include <curl/curl.h>
#include <nlohmann/json.hpp>
#include <SDL3/SDL.h>

#include <chrono>
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <cstdlib>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <vector>

#include "ReleaseCheck.h"

#ifdef _WIN32
#include <windows.h>
#include <shellapi.h>
#else
#include <sys/stat.h>
#include <sys/types.h>
#if defined(__APPLE__)
#include <sys/sysctl.h>
#endif
#include <unistd.h>
#endif

namespace fs = std::filesystem;
using json = nlohmann::json;

namespace {
constexpr const char* kLatest = "https://api.github.com/repos/cctolga/tolga/releases/latest";
constexpr uint64_t kDay = 24 * 60 * 60;

#if defined(__APPLE__)
constexpr const char* kAsset = "Tolga-Player-Mac.dmg";   // (Apple Silicon and Intel in one)
// The smaller download that fits this Mac: Apple Silicon's (also for this app running in
// Rosetta there: the update is the native one) or Intel's. "" if it can't tell.
std::string macAssetForThisMac() {
    int arm = 0;
    size_t size = sizeof arm;
    if (sysctlbyname("hw.optional.arm64", &arm, &size, nullptr, 0) != 0) arm = 0;
#if defined(__arm64__) || defined(__aarch64__)
    arm = 1;
#endif
    return arm ? "Tolga-Player-Mac-AppleSilicon.dmg" : "Tolga-Player-Mac-Intel.dmg";
}
#elif defined(_WIN32)
constexpr const char* kAsset = "Tolga-Player-Win.exe";
#else
constexpr const char* kAsset = "Tolga-Player-Linux.AppImage";
#endif

uint64_t now() { return uint64_t(std::time(nullptr)); }

// The release signing key's public half (resources/release-signing.pub, built in by CMake): a
// download goes in only if the release's signed list of sums has it (ReleaseCheck.h)
#ifndef TOLGA_RELEASE_PUBKEY
#define TOLGA_RELEASE_PUBKEY ""
#endif
constexpr const char* kReleaseKey = TOLGA_RELEASE_PUBKEY;

size_t collect(char* data, size_t size, size_t n, void* user) {
    static_cast<std::string*>(user)->append(data, size * n);
    return size * n;
}
size_t toFile(char* data, size_t size, size_t n, void* user) {
    return std::fwrite(data, size, n, static_cast<FILE*>(user)) * size;
}

// curl handle that trusts the system's certificates (the Linux build's curl doesn't know where
// this distribution keeps them; as in OpenSubtitles.cpp)
CURL* newCurl();

constexpr bool isMac() {
#ifdef __APPLE__
    return true;
#else
    return false;
#endif
}

// a small file of a release (its list of sums, their signature) into `out`
bool fetch(const std::string& url, std::string& out) {
    out.clear();
    if (url.empty()) return false;
    CURL* c = newCurl();
    if (!c) return false;
    curl_easy_setopt(c, CURLOPT_URL, url.c_str());
    curl_easy_setopt(c, CURLOPT_TIMEOUT, 30L);
    curl_easy_setopt(c, CURLOPT_WRITEFUNCTION, collect);
    curl_easy_setopt(c, CURLOPT_WRITEDATA, &out);
    long code = 0;
    const bool ok = curl_easy_perform(c) == CURLE_OK;
    curl_easy_getinfo(c, CURLINFO_RESPONSE_CODE, &code);
    curl_easy_cleanup(c);
    return ok && code == 200 && out.size() < (1 << 20);
}

CURL* newCurl() {
    CURL* c = curl_easy_init();
#if defined(__linux__)
    if (c) {
        static const char* const bundle = []() -> const char* {
            if (const char* env = std::getenv("SSL_CERT_FILE")) return env;
            for (const char* p : {"/etc/ssl/certs/ca-certificates.crt", "/etc/pki/tls/certs/ca-bundle.crt",
                                  "/etc/ssl/ca-bundle.pem", "/etc/pki/ca-trust/extracted/pem/tls-ca-bundle.pem",
                                  "/etc/ssl/cert.pem"})
                if (FILE* f = std::fopen(p, "rb")) { std::fclose(f); return p; }
            return nullptr;
        }();
        if (bundle) curl_easy_setopt(c, CURLOPT_CAINFO, bundle);
    }
#endif
    if (c) {
        curl_easy_setopt(c, CURLOPT_USERAGENT, "Tolga-Player/" TOLGA_VERSION);
        curl_easy_setopt(c, CURLOPT_FOLLOWLOCATION, 1L);
        curl_easy_setopt(c, CURLOPT_CONNECTTIMEOUT, 15L);
    }
    return c;
}

// "v0.1.20" -> {0, 1, 20}; newer(a, b): a after b
std::vector<int> parts(const std::string& v) {
    std::vector<int> out;
    std::stringstream ss(v[0] == 'v' ? v.substr(1) : v);
    std::string p;
    while (std::getline(ss, p, '.')) out.push_back(std::atoi(p.c_str()));
    return out;
}
bool newer(const std::string& a, const std::string& b) {
    const std::vector<int> x = parts(a), y = parts(b);
    for (size_t i = 0; i < std::max(x.size(), y.size()); ++i) {
        const int p = i < x.size() ? x[i] : 0, q = i < y.size() ? y[i] : 0;
        if (p != q) return p > q;
    }
    return false;
}

#ifdef __APPLE__
// this app's bundle ("/Applications/Tolga Player.app"), "" when not run from one
std::string appBundle() {
    const char* base = SDL_GetBasePath();  // .../Tolga Player.app/Contents/Resources/
    if (!base) return {};
    const std::string b = base;
    const size_t p = b.find(".app/");
    return p == std::string::npos ? std::string() : b.substr(0, p + 4);
}
#endif

#if defined(_WIN32)
// installed with the installer (its uninstaller next to us), not the zip's copy
bool installed() {
    const char* base = SDL_GetBasePath();
    std::error_code ec;
    return base && fs::exists(utf8Path(std::string(base) + "Uninstall.exe"), ec);
}
#endif

// Whether this copy can be replaced by the new one here.
bool canInstallHere() {
    if (Updater::storeBuild()) return false;
#if defined(__APPLE__)
    const std::string app = appBundle();
    if (app.empty()) return false;
    const std::string parent = app.substr(0, app.find_last_of('/'));
    return access(parent.c_str(), W_OK) == 0 && access(app.c_str(), W_OK) == 0;  // (a non-admin user: no)
#elif defined(_WIN32)
    return installed();
#else
    const char* appimage = std::getenv("APPIMAGE");
    if (!appimage || !*appimage) return false;  // built from source / a distribution's package
    const std::string dir = fs::path(appimage).parent_path().string();
    return access(dir.c_str(), W_OK) == 0;
#endif
}
}  // namespace

bool Updater::storeBuild() { return defaultapp::packaged(); }

Updater::Updater(std::string configDir, std::function<void()> wake)
    : m_configDir(std::move(configDir)), m_wake(std::move(wake)) {
    m_started = now();
    std::ifstream in(utf8Path(m_configDir + "updates.txt"));
    int automatic = 1;
    unsigned long long last = 0;
    if (in >> automatic >> last) {
        m_automatic = automatic != 0;
        m_lastCheck = last;
    }
    m_thread = std::thread([this] { worker(); });
}

Updater::~Updater() {
    {
        std::lock_guard<std::mutex> lock(m_jobMutex);
        m_quit = true;
    }
    m_jobCv.notify_all();
    if (m_thread.joinable()) m_thread.join();
}

void Updater::setAutomatic(bool on) {
    m_automatic = on;
    std::ofstream out(utf8Path(m_configDir + "updates.txt"), std::ios::trunc);
    out << (on ? 1 : 0) << ' ' << m_lastCheck << '\n';
}

void Updater::worker() {
    for (;;) {
        std::function<void()> job;
        {
            std::unique_lock<std::mutex> lock(m_jobMutex);
            m_jobCv.wait(lock, [&] { return m_quit || m_job; });
            if (m_quit) return;
            job = std::move(m_job);
            m_job = nullptr;
        }
        job();
    }
}

void Updater::post(std::function<void()> job) {
    {
        std::lock_guard<std::mutex> lock(m_jobMutex);
        m_job = std::move(job);
    }
    m_jobCv.notify_all();
}

void Updater::set(const std::function<void(UpdateStatus&)>& f) {
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        f(m_status);
    }
    if (m_wake) m_wake();
}

UpdateStatus Updater::status() const {
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_status;
}

void Updater::poll() {
    if (storeBuild() || !m_automatic || m_configDir.empty()) return;
    if (now() - m_started < 15) return;  // (not while Tolga is starting)
    if (now() - m_lastCheck < kDay) return;
    const UpdateStatus::State s = status().state;
    if (s != UpdateStatus::State::None && s != UpdateStatus::State::Failed) return;
    checkNow();
}

void Updater::checkNow() {
    if (storeBuild()) return;
    m_lastCheck = now();
    setAutomatic(m_automatic);  // (the time of the check kept)
    set([](UpdateStatus& s) { s.state = UpdateStatus::State::Checking; s.error.clear(); });
    post([this] { check(); });
}

void Updater::check() {
    std::string body;
    long code = 0;
    if (CURL* c = newCurl()) {
        curl_slist* headers = curl_slist_append(nullptr, "Accept: application/vnd.github+json");
        curl_easy_setopt(c, CURLOPT_URL, kLatest);
        curl_easy_setopt(c, CURLOPT_HTTPHEADER, headers);
        curl_easy_setopt(c, CURLOPT_TIMEOUT, 20L);
        curl_easy_setopt(c, CURLOPT_WRITEFUNCTION, collect);
        curl_easy_setopt(c, CURLOPT_WRITEDATA, &body);
        if (curl_easy_perform(c) == CURLE_OK) curl_easy_getinfo(c, CURLINFO_RESPONSE_CODE, &code);
        curl_slist_free_all(headers);
        curl_easy_cleanup(c);
    }
    std::string tag, page, asset, sums, sig, assetName = kAsset;
    try {
        if (code == 200) {
            const json j = json::parse(body);
            tag = j.value("tag_name", "");
            page = j.value("html_url", "");
            for (const json& a : j.value("assets", json::array()))
            {
                const std::string n = a.value("name", "");
                if (n == kAsset && asset.empty()) asset = a.value("browser_download_url", "");
#if defined(__APPLE__)
                // (this Mac's own, when the release has it: before the one for both)
                if (n == macAssetForThisMac()) {
                    asset = a.value("browser_download_url", "");
                    assetName = n;
                }
#endif
                else if (n == "SHA512SUMS") sums = a.value("browser_download_url", "");
                else if (n == "SHA512SUMS.sig") sig = a.value("browser_download_url", "");
            }
        }
    } catch (...) {
        tag.clear();
    }
    if (tag.empty()) {
        set([](UpdateStatus& s) { s.state = UpdateStatus::State::Failed; s.error = "no answer"; });
        return;
    }
    // TOLGA_UPDATE_AS=0.1.0: this copy taken for an older one (to try the update out)
    const char* as = std::getenv("TOLGA_UPDATE_AS");
    const std::string mine = as && *as ? as : TOLGA_VERSION;
    if (!newer(tag, mine)) {
        set([](UpdateStatus& s) { s = UpdateStatus{}; });
        return;
    }
    m_assetUrl = asset;
    m_assetName = assetName;
    std::fprintf(stderr, "[update] %s: %s\n", tag.c_str(), assetName.c_str());
    m_sumsUrl = sums;
    m_sigUrl = sig;
    // installed here only when the release is signed and this build knows the key (otherwise its
    // page is opened: the download there is the user's own choice). The Mac's download is also
    // checked by its own code signature (Apple's, with our team), so there the sums are checked
    // when the release has them.
    const bool haveSums = !sums.empty() && !sig.empty() && *kReleaseKey;
#ifdef __APPLE__
    (void)haveSums;
    const bool signedRelease = true;
#else
    const bool signedRelease = haveSums;
#endif
    const bool install = !asset.empty() && canInstallHere() && signedRelease;
    std::fprintf(stderr, "[update] %s is out (this is %s)%s\n", tag.c_str(), mine.c_str(),
                 install                      ? ""
                 : !*kReleaseKey              ? "; only its page can be opened (no release key in this build)"
                 : sums.empty() || sig.empty() ? "; only its page can be opened (the release has no signed sums)"
                                               : "; only its page can be opened");
    set([&](UpdateStatus& s) {
        s.state = UpdateStatus::State::Available;
        s.version = tag[0] == 'v' ? tag.substr(1) : tag;
        s.pageUrl = page;
        s.canInstall = install;
        s.progress = 0;
    });
}

void Updater::update() {
    const UpdateStatus s = status();
    if (s.state != UpdateStatus::State::Available && s.state != UpdateStatus::State::Failed) return;
    if (!s.canInstall) {
        if (!s.pageUrl.empty()) SDL_OpenURL(s.pageUrl.c_str());
        return;
    }
    set([](UpdateStatus& st) { st.state = UpdateStatus::State::Downloading; st.progress = 0; st.error.clear(); });
    post([this] { download(); });
}

void Updater::download() {
    std::error_code ec;
    std::string target;
#if defined(__linux__)
    target = std::string(std::getenv("APPIMAGE")) + ".download";  // (next to it: renamed over it after)
#else
    target = utf8String(fs::temp_directory_path(ec) / m_assetName);
#endif
    FILE* f =
#ifdef _WIN32
        _wfopen(utf8Path(target).wstring().c_str(), L"wb");
#else
        std::fopen(target.c_str(), "wb");
#endif
    bool ok = false;
    if (f) {
        if (CURL* c = newCurl()) {
            curl_easy_setopt(c, CURLOPT_URL, m_assetUrl.c_str());
            curl_easy_setopt(c, CURLOPT_WRITEFUNCTION, toFile);
            curl_easy_setopt(c, CURLOPT_WRITEDATA, f);
            curl_easy_setopt(c, CURLOPT_NOPROGRESS, 0L);
            curl_easy_setopt(c, CURLOPT_XFERINFOFUNCTION,
                             +[](void* me, curl_off_t total, curl_off_t got, curl_off_t, curl_off_t) -> int {
                                 auto* u = static_cast<Updater*>(me);
                                 if (total > 0) {
                                     std::lock_guard<std::mutex> lock(u->m_mutex);
                                     u->m_status.progress = double(got) / double(total);
                                 }
                                 const auto t = std::chrono::steady_clock::now();
                                 if (t - u->m_lastProgressWake > std::chrono::milliseconds(250)) {
                                     u->m_lastProgressWake = t;
                                     if (u->m_wake) u->m_wake();
                                 }
                                 std::lock_guard<std::mutex> lock(u->m_jobMutex);
                                 return u->m_quit ? 1 : 0;
                             });
            curl_easy_setopt(c, CURLOPT_XFERINFODATA, this);
            long code = 0;
            ok = curl_easy_perform(c) == CURLE_OK;
            curl_easy_getinfo(c, CURLINFO_RESPONSE_CODE, &code);
            ok = ok && code == 200;
            curl_easy_cleanup(c);
        }
        ok = std::fclose(f) == 0 && ok;
    }
    // the download against the release's signed list of sums, before anything is done with it
    if (ok && (!isMac() || (!m_sumsUrl.empty() && !m_sigUrl.empty() && *kReleaseKey))) {
        std::string sums, sig, error;
        if (!fetch(m_sumsUrl, sums) || !fetch(m_sigUrl, sig)) {
            error = "the signed list of sums couldn't be downloaded";
        } else if (releasecheck::checkFile(target, m_assetName, sums, sig, kReleaseKey, error)) {
            std::fprintf(stderr, "[update] %s matches the release's signed sums\n", m_assetName.c_str());
        }
        if (!error.empty()) {
            std::fprintf(stderr, "[update] refused: %s\n", error.c_str());
            fs::remove(utf8Path(target), ec);
            set([](UpdateStatus& s) { s.state = UpdateStatus::State::Failed; s.error = "signature"; });
            return;
        }
    }
#if defined(__linux__)
    if (ok) {
        // the new AppImage in place of this one (Linux lets a running file be replaced)
        const std::string appimage = std::getenv("APPIMAGE");
        ok = chmod(target.c_str(), 0755) == 0 && std::rename(target.c_str(), appimage.c_str()) == 0;
    }
#endif
    if (!ok) {
        fs::remove(utf8Path(target), ec);
        set([](UpdateStatus& s) { s.state = UpdateStatus::State::Failed; s.error = "download"; });
        return;
    }
    m_downloaded = target;
    std::fprintf(stderr, "[update] downloaded %s\n", target.c_str());
    set([](UpdateStatus& s) { s.state = UpdateStatus::State::Ready; s.progress = 1; });
}

bool Updater::finishOnQuit() {
    if (status().state != UpdateStatus::State::Ready || m_downloaded.empty()) return false;
#if defined(__APPLE__)
    // after Tolga has quit: the .dmg mounted, its app copied over this one (the old one put back
    // if that fails), the .dmg put away, the app started again. The new app goes in only if its
    // signature is whole and made by the same developer as this one (codesign: the Team ID): a
    // file changed on the way, or put in the release by someone else, is left out. What happened
    // is written to ~/Library/Logs/Tolga Player update.log.
    const std::string app = appBundle();
    std::error_code ec;
    // (a new file of its own in the temporary folder, readable by this user only)
    std::string script = utf8String(fs::temp_directory_path(ec) / "tolga-update.XXXXXX");
    const int fd = mkstemp(script.data());
    if (fd < 0) return false;
    {
        const std::string text =
               "#!/bin/sh\n"
               "pid=\"$1\"; dmg=\"$2\"; app=\"$3\"\n"
               "log=\"$HOME/Library/Logs/Tolga Player update.log\"\n"
               "say() { echo \"$(date '+%Y-%m-%d %H:%M:%S') $*\" >> \"$log\"; }\n"
               "team() { codesign -dv \"$1\" 2>&1 | sed -n 's/^TeamIdentifier=//p'; }\n"
               "while kill -0 \"$pid\" 2>/dev/null; do sleep 0.3; done\n"
               "mnt=$(mktemp -d /tmp/tolga-update.XXXXXX)\n"
               "if hdiutil attach -nobrowse -noautoopen -quiet -mountpoint \"$mnt\" \"$dmg\"; then\n"
               "  src=$(ls -d \"$mnt\"/*.app 2>/dev/null | head -n 1)\n"
               "  want=$(team \"$app\"); got=$(team \"$src\")\n"
               "  if [ ! -d \"$src\" ]; then say \"no app in the update\"\n"
               "  elif [ -z \"$want\" ] || [ \"$want\" = \"not set\" ] || [ \"$want\" != \"$got\" ]; then\n"
               "    say \"update refused: signed by '$got', this app by '$want'\"\n"
               "  elif ! codesign --verify --deep --strict \"$src\" 2>>\"$log\"; then say \"update refused: its signature is broken\"\n"
               // (an app without this Mac's code wouldn't start: Apple Silicon's on an Intel Mac)
               // (file, not lipo: lipo is in Xcode's tools, which most Macs don't have)
               "  elif ! file \"$src/Contents/MacOS/Tolga\" | grep -q \"$(sysctl -n hw.optional.arm64 2>/dev/null | grep -q 1 && echo arm64 || echo x86_64)\"; then\n"
               "    say \"update refused: it isn't made for this Mac\"\n"
               "  else\n"
               "    rm -rf \"$app.old\"\n"
               "    if mv \"$app\" \"$app.old\"; then\n"
               "      if ditto \"$src\" \"$app\"; then rm -rf \"$app.old\"; say \"updated (team $got)\"\n"
               "      else rm -rf \"$app\"; mv \"$app.old\" \"$app\"; say \"update failed: copying\"; fi\n"
               "    fi\n"
               "  fi\n"
               "  hdiutil detach \"$mnt\" -quiet\n"
               "else say \"update failed: the disk image didn't open\"\n"
               "fi\n"
               "rmdir \"$mnt\" 2>/dev/null\n"
               "rm -f \"$dmg\" \"$0\"\n"
               "open \"$app\"\n";
        const bool written = ::write(fd, text.data(), text.size()) == ssize_t(text.size());
        ::close(fd);
        if (!written) {
            ::unlink(script.c_str());
            return false;
        }
    }
    const pid_t me = getpid();
    const pid_t child = fork();
    if (child == 0) {
        setsid();
        const std::string pid = std::to_string(me);
        execl("/bin/sh", "sh", script.c_str(), pid.c_str(), m_downloaded.c_str(), app.c_str(), (char*)nullptr);
        _exit(1);
    }
    if (child < 0) {   // (no new process: nothing will put the update in place)
        std::fprintf(stderr, "[update] the update script couldn't be started: %s\n", std::strerror(errno));
        ::unlink(script.c_str());
        return false;
    }
    return true;
#elif defined(_WIN32)
    // the installer: it closes Tolga (if still running) and offers to start it again
    // (ShellExecute tells success by a value above 32)
    const INT_PTR rc = reinterpret_cast<INT_PTR>(
        ShellExecuteW(nullptr, L"open", utf8Path(m_downloaded).wstring().c_str(), nullptr, nullptr, SW_SHOWNORMAL));
    if (rc <= 32) {
        std::fprintf(stderr, "[update] the installer couldn't be started (ShellExecute %lld)\n", (long long)rc);
        return false;
    }
    return true;
#else
    // the AppImage was replaced already: the new one started
    const char* appimage = std::getenv("APPIMAGE");
    if (!appimage) return false;
    const pid_t child = fork();
    if (child == 0) {
        setsid();
        execl(appimage, appimage, (char*)nullptr);
        _exit(1);
    }
    if (child < 0) {
        std::fprintf(stderr, "[update] the new AppImage couldn't be started: %s\n", std::strerror(errno));
        return false;
    }
    return true;
#endif
}
