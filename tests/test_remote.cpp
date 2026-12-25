// The phone remote's server (src/RemoteServer.cpp): its secret, commands, the license.
#include "Check.h"
#include "Http.h"
#include "RemoteServer.h"

#include <atomic>
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <thread>

namespace {
// the keys a /browse listing gives, by name
std::string keyOf(const std::string& json, const std::string& name) {
    const size_t at = json.find("\"n\":\"" + name + "\"");
    if (at == std::string::npos) return {};
    const size_t k = json.rfind("\"k\":\"", at);
    if (k == std::string::npos) return {};
    return json.substr(k + 5, json.find('"', k + 5) - (k + 5));
}
}  // namespace

int main() {
    const std::string tok = "0123456789abcdef01234567";
    RemoteServer srv;
    std::string err;
    int woke = 0;
    CHECK(srv.start(0, tok, [&] { ++woke; }, err));
    const int port = srv.port();
    const std::string base = "/" + tok;

    std::printf("the secret\n");
    CHECK_EQ(httpGet(port, "/wrongwrongwrongwrongwron/info"), 403);
    CHECK_EQ(httpPost(port, "/wrongwrongwrongwrongwron/cmd", "c=toggle"), 403);
    CHECK_EQ(httpGet(port, base), 302);
    CHECK_EQ(httpGet(port, base + "/"), 200);
    CHECK(srv.takeCommands().empty());

    std::printf("info\n");
    srv.setInfo(R"({"api":1,"id":"c0ffee","name":"Test Mac"})");
    std::string body;
    CHECK_EQ(httpGet(port, base + "/info", &body), 200);
    CHECK(body.find("Test Mac") != std::string::npos);

    std::printf("a whole command\n");
    CHECK_EQ(httpPost(port, base + "/cmd", "c=seek&v=10"), 204);
    auto cmds = srv.takeCommands();
    CHECK_EQ(cmds.size(), size_t(1));
    if (!cmds.empty()) {
        CHECK_EQ(cmds[0].name, std::string("seek"));
        CHECK_EQ(cmds[0].value, std::string("10"));
    }
    CHECK(woke > 0);

    std::printf("a command cut short (says 40 bytes, sends 11)\n");
    CHECK_EQ(rawHttp(port, "POST " + base + "/cmd HTTP/1.1\r\nHost: x\r\nContent-Length: 40\r\n\r\nc=pause&v=1", nullptr, true), 400);
    CHECK(srv.takeCommands().empty());

    std::printf("more sent than it says: only its own bytes are read\n");
    CHECK_EQ(rawHttp(port, "POST " + base + "/cmd HTTP/1.1\r\nHost: x\r\nContent-Length: 8\r\n\r\nc=toggle&c=stop", nullptr, true), 204);
    cmds = srv.takeCommands();
    CHECK_EQ(cmds.size(), size_t(1));
    if (!cmds.empty()) CHECK_EQ(cmds[0].name, std::string("toggle"));

    std::printf("too big, and no command\n");
    CHECK_EQ(httpPost(port, base + "/cmd", "c=x&v=" + std::string(5000, 'a')), 413);
    CHECK_EQ(httpPost(port, base + "/cmd", "v=1"), 400);
    CHECK(srv.takeCommands().empty());

    std::printf("the license\n");
    CHECK_EQ(httpGet(port, base + "/license"), 404);
    srv.setLicenseKey("TOLGA1-cGF5bG9hZA.c2ln");
    CHECK_EQ(httpGet(port, base + "/license", &body), 200);
    CHECK(body.find("TOLGA1-cGF5bG9hZA.c2ln") != std::string::npos);
    CHECK_EQ(httpGet(port, "/wrongwrongwrongwrongwron/license", &body), 403);
    CHECK(body.find("TOLGA1-") == std::string::npos);
    srv.setLicenseKey("");
    CHECK_EQ(httpGet(port, base + "/license"), 404);

    std::printf("shared folders: links leading out of them aren't listed\n");
    namespace fs = std::filesystem;
    const fs::path dir = fs::temp_directory_path() / "tolga-test-remote";
    fs::remove_all(dir);
    fs::create_directories(dir / "Movies" / "Inside");
    fs::create_directories(dir / "Elsewhere");
    std::ofstream(dir / "Movies" / "film.mkv") << "x";
    std::ofstream(dir / "Movies" / "Inside" / "other.mkv") << "x";
    std::ofstream(dir / "Elsewhere" / "secret.mkv") << "x";
    std::error_code ec;
    fs::create_directory_symlink(dir / "Movies" / "Inside", dir / "Movies" / "LinkInside", ec);
    fs::create_directory_symlink(dir / "Elsewhere", dir / "Movies" / "LinkOut", ec);
    fs::create_symlink(dir / "Elsewhere" / "secret.mkv", dir / "Movies" / "secret.mkv", ec);
    fs::create_symlink(dir / "Movies" / "film.mkv", dir / "Movies" / "same.mkv", ec);
    srv.setSharedFolders({{"Movies", (dir / "Movies").string()}});
    CHECK_EQ(httpGet(port, base + "/browse", &body), 200);
    const std::string movies = keyOf(body, "Movies");
    CHECK(!movies.empty());
    CHECK_EQ(httpGet(port, base + "/browse/" + movies, &body), 200);
    {   // keys from an earlier run (another server, nothing listed yet): a folder inside isn't
        // known until its shared folder is listed; the shared folder itself is found again
        RemoteServer again;
        CHECK(again.start(0, tok, [] {}, err));
        again.setSharedFolders({{"Movies", (dir / "Movies").string()}});
        const std::string inside = keyOf(body, "Inside");
        CHECK(!inside.empty());
        CHECK_EQ(httpGet(again.port(), base + "/browse/" + inside), 404);
        std::string b;
        CHECK_EQ(httpGet(again.port(), base + "/browse/" + movies, &b), 200);
        CHECK(b.find("\"film.mkv\"") != std::string::npos);
        CHECK_EQ(httpGet(again.port(), base + "/browse/" + inside), 200);   // (listed now)
        again.stop();
    }
    CHECK(body.find("\"film.mkv\"") != std::string::npos);
    CHECK(body.find("\"Inside\"") != std::string::npos);
    CHECK(body.find("\"LinkInside\"") != std::string::npos);   // (a link that stays inside)
    CHECK(body.find("\"same.mkv\"") != std::string::npos);
    CHECK(body.find("LinkOut") == std::string::npos);
    CHECK(body.find("secret") == std::string::npos);

    std::printf("a listed file turned into a link to elsewhere afterwards: refused as it opens\n");
    std::ofstream(dir / "Movies" / "later.mkv") << "mine";
    CHECK_EQ(httpGet(port, base + "/browse/" + movies, &body), 200);
    const std::string later = keyOf(body, "later.mkv");
    CHECK(!later.empty());
    CHECK_EQ(httpGet(port, base + "/file/" + later, &body), 200);
    CHECK_EQ(body, std::string("mine"));
    fs::remove(dir / "Movies" / "later.mkv");
    fs::create_symlink(dir / "Elsewhere" / "secret.mkv", dir / "Movies" / "later.mkv", ec);
    CHECK_EQ(httpGet(port, base + "/file/" + later, &body), 404);
    std::printf("a listed folder turned into a link to elsewhere afterwards: refused as it opens\n");
    const std::string insideKey = [&] {
        std::string b;
        httpGet(port, base + "/browse/" + movies, &b);
        return keyOf(b, "Inside");
    }();
    CHECK(!insideKey.empty());
    fs::rename(dir / "Movies" / "Inside", dir / "Inside-moved");
    fs::create_directory_symlink(dir / "Elsewhere", dir / "Movies" / "Inside", ec);
    CHECK(httpGet(port, base + "/browse/" + insideKey, &body) != 200 || body.find("secret") == std::string::npos);
    CHECK(body.find("secret") == std::string::npos);

    std::printf("subtitles beside a film: a link to elsewhere isn't one\n");
    std::ofstream(dir / "Movies" / "film.tr.srt") << "1";
    fs::create_symlink(dir / "Elsewhere" / "secret.mkv", dir / "Movies" / "film.en.srt", ec);
    srv.setLibrary("{}", {{"f1", (dir / "Movies" / "film.mkv").string()}});
    CHECK_EQ(httpGet(port, base + "/subs/f1", &body), 200);
    CHECK(body.find("film.tr.srt") != std::string::npos);
    CHECK(body.find("film.en.srt") == std::string::npos);

    std::printf("stop() waits for a connection still working (a poster being made)\n");
    std::atomic<bool> started{false}, finished{false};
    srv.setPosters([&](const std::string&, const std::string&, std::string& jpeg) {
        started = true;
        std::this_thread::sleep_for(std::chrono::milliseconds(1500));
        jpeg = "x";
        finished = true;
        return 200;
    });
    std::thread asker([&] { httpGet(port, base + "/poster/f1"); });
    for (int i = 0; i < 100 && !started; ++i) std::this_thread::sleep_for(std::chrono::milliseconds(20));
    CHECK(started);
    srv.stop();
    CHECK(finished);   // (it ended before stop() returned)
    asker.join();
    CHECK(!srv.running());

    std::printf("the state: a device waiting with its number is answered when it changes\n");
    {
        CHECK(srv.start(0, tok, [&] { ++woke; }, err));
        const int port = srv.port();
        srv.setState(R"({"idle":false,"paused":false,"pos":10.0,"title":"Film"})");
        CHECK_EQ(httpGet(port, base + "/state", &body), 200);   // (no number: at once)
        const size_t at = body.find("\"sv\":");
        CHECK(at != std::string::npos);
        const unsigned long long ver = at == std::string::npos ? 0 : std::strtoull(body.c_str() + at + 5, nullptr, 10);
        CHECK(body.find("\"title\":\"Film\"") != std::string::npos);
        CHECK(body.find("\"lv\":") != std::string::npos);
        // an older number: at once
        CHECK_EQ(httpGet(port, base + "/state?w=" + std::to_string(ver - 1), &body), 200);
        std::atomic<bool> answered{false};
        std::string waitedBody;
        const auto t0 = std::chrono::steady_clock::now();
        std::thread waiting([&] {
            httpGet(port, base + "/state?w=" + std::to_string(ver), &waitedBody);
            answered = true;
        });
        std::this_thread::sleep_for(std::chrono::milliseconds(300));
        CHECK(srv.phoneConnected());
        srv.setState(R"({"idle":false,"paused":false,"pos":10.3,"title":"Film"})");   // (only the time: no)
        std::this_thread::sleep_for(std::chrono::milliseconds(300));
        CHECK(!answered);
        srv.setState(R"({"idle":false,"paused":true,"pos":10.4,"title":"Film"})");   // paused: yes
        waiting.join();
        const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0).count();
        CHECK(ms < 1500);
        CHECK(waitedBody.find("\"paused\":true") != std::string::npos);
        // the library's lists changing is a change too (its number with it)
        CHECK_EQ(httpGet(port, base + "/state", &body), 200);
        const size_t at2 = body.find("\"sv\":");
        const unsigned long long ver2 = at2 == std::string::npos ? 0 : std::strtoull(body.c_str() + at2 + 5, nullptr, 10);
        std::thread waiting2([&] { httpGet(port, base + "/state?w=" + std::to_string(ver2), &waitedBody); });
        std::this_thread::sleep_for(std::chrono::milliseconds(200));
        srv.setLibrary(R"({"recent":[{"k":"a","n":"a.mkv"}]})", {});
        waiting2.join();
        CHECK(waitedBody.find("\"sv\":" + std::to_string(ver2 + 1)) != std::string::npos);
        // quitting: told to one waiting at once, and not waited for when none asked lately
        {
            CHECK_EQ(httpGet(port, base + "/state", &body), 200);
            const size_t a = body.find("\"sv\":");
            const unsigned long long v = a == std::string::npos ? 0 : std::strtoull(body.c_str() + a + 5, nullptr, 10);
            std::string got;
            std::thread w([&] { httpGet(port, base + "/state?w=" + std::to_string(v), &got); });
            std::this_thread::sleep_for(std::chrono::milliseconds(200));
            const auto q0 = std::chrono::steady_clock::now();
            srv.closing(1500);
            w.join();
            const auto qms = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - q0).count();
            std::printf("  (closing with one waiting: %lld ms)\n", (long long)qms);
            CHECK(qms < 500);
            CHECK(got.find("\"closed\":true") != std::string::npos);
            std::this_thread::sleep_for(std::chrono::milliseconds(1500));   // (nobody asks now)
            const auto q1 = std::chrono::steady_clock::now();
            srv.closing(1500);
            CHECK(std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - q1).count() < 100);
            srv.setState(R"({"idle":true})");
        }
        // stop() answers one still waiting at once
        CHECK_EQ(httpGet(port, base + "/state", &body), 200);
        const size_t at3 = body.find("\"sv\":");
        const unsigned long long ver3 = at3 == std::string::npos ? 0 : std::strtoull(body.c_str() + at3 + 5, nullptr, 10);
        std::thread waiting3([&] { httpGet(port, base + "/state?w=" + std::to_string(ver3)); });
        std::this_thread::sleep_for(std::chrono::milliseconds(200));
        const auto s0 = std::chrono::steady_clock::now();
        srv.stop();
        waiting3.join();
        CHECK(std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - s0).count() < 1000);
    }
    std::printf("started and stopped again\n");
    CHECK(srv.start(0, tok, [] {}, err));
    CHECK_EQ(httpGet(srv.port(), base + "/info"), 200);
    srv.stop();
    fs::remove_all(dir);
    return finish("test_remote");
}
