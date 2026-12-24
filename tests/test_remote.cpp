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

    std::printf("started and stopped again\n");
    CHECK(srv.start(0, tok, [] {}, err));
    CHECK_EQ(httpGet(srv.port(), base + "/info"), 200);
    srv.stop();
    fs::remove_all(dir);
    return finish("test_remote");
}
