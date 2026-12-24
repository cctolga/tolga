// The phone's side of the link (src/LinkClient.cpp) against a real RemoteServer: pairing,
// taking a computer off (told now, or when it answers again), a computer's license.
#include "Check.h"
#include "LinkClient.h"
#include "RemoteServer.h"

#include <chrono>
#include <memory>
#include <thread>
#include <vector>

#include <chrono>
#include <filesystem>
#include <functional>
#include <thread>

namespace {
// waits up to `seconds` for `done`
bool waitFor(const std::function<bool()>& done, double seconds) {
    const auto until = std::chrono::steady_clock::now() + std::chrono::milliseconds(int(seconds * 1000));
    while (std::chrono::steady_clock::now() < until) {
        if (done()) return true;
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
    }
    return done();
}
}  // namespace

int main() {
    namespace fs = std::filesystem;
    const fs::path dir = fs::temp_directory_path() / "tolga-test-link";
    fs::remove_all(dir);
    fs::create_directories(dir);
    const std::string cfg = dir.string() + "/";

    const std::string tok = "0123456789abcdef01234567";
    RemoteServer srv;
    std::string err;
    CHECK(srv.start(0, tok, [] {}, err));
    srv.setInfo(R"({"api":1,"id":"c0ffee00c0ffee00c0ffee00c0ffee00","name":"Test Mac","app":"Tolga Player","version":"1","os":"macOS"})");
    const std::string url = "http://127.0.0.1:" + std::to_string(srv.port()) + "/" + tok + "/";
    const std::string id = "c0ffee00c0ffee00c0ffee00c0ffee00";

    std::printf("pairing\n");
    {
        LinkClient lc(cfg, [] {});
        lc.pair(url);
        CHECK(waitFor([&] { return lc.pairingResult().done; }, 10));
        const auto r = lc.pairingResult();
        CHECK(r.ok);
        CHECK_EQ(r.id, id);
        CHECK_EQ(lc.computers().size(), size_t(1));
        if (!lc.computers().empty()) CHECK_EQ(lc.computers()[0].name, std::string("Test Mac"));
    }
    {
        LinkClient again(cfg, [] {});   // (kept in the file)
        CHECK_EQ(again.computers().size(), size_t(1));
    }

    std::printf("a pairing link with a wrong secret\n");
    {
        LinkClient lc(cfg, [] {}, "other.json");
        lc.pair("http://127.0.0.1:" + std::to_string(srv.port()) + "/wrongwrongwrongwrongwron/");
        CHECK(waitFor([&] { return lc.pairingResult().done; }, 10));
        CHECK(!lc.pairingResult().ok);
        CHECK(lc.computers().empty());
    }

    std::printf("the license: none there, then one\n");
    {
        LinkClient lc(cfg, [] {});
        lc.wantLicense(true);
        lc.checkSoon();
        std::string key, from;
        CHECK(!waitFor([&] { return lc.takeLicense(key, from); }, 3));
        srv.setLicenseKey("TOLGA1-cGF5bG9hZA.c2ln");
    }
    {
        LinkClient lc(cfg, [] {});   // (a computer is asked again only after 10 minutes: a fresh one)
        lc.wantLicense(true);
        lc.checkSoon();
        std::string key, from;
        CHECK(waitFor([&] { return lc.takeLicense(key, from); }, 20));
        CHECK_EQ(key, std::string("TOLGA1-cGF5bG9hZA.c2ln"));
        CHECK_EQ(from, std::string("Test Mac"));
        CHECK(!lc.takeLicense(key, from));   // (taken once)
    }
    srv.setLicenseKey("");

    std::printf("the watched computer's state: here as soon as it changes there\n");
    {
        srv.setState(R"({"idle":false,"paused":false,"pos":5.0,"dur":100.0,"title":"Film","vol":50})");
        auto lc = std::make_unique<LinkClient>(cfg, [] {});
        lc->watch(id);
        CHECK(waitFor([&] { return lc->state().ok && lc->state().title == "Film"; }, 10));
        std::this_thread::sleep_for(std::chrono::milliseconds(300));   // (the waiter waits now)
        const auto t0 = std::chrono::steady_clock::now();
        srv.setState(R"({"idle":false,"paused":true,"pos":5.4,"dur":100.0,"title":"Film","vol":50})");
        CHECK(waitFor([&] { return lc->state().paused; }, 5));
        const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0).count();
        std::printf("  (here after %lld ms)\n", (long long)ms);
        CHECK(ms < 400);   // (the worker alone reads it every 850 ms or so)

        std::printf("  volumes sent while one is on its way: the last one comes, in order\n");
        srv.takeCommands();
        for (int v = 1; v <= 30; ++v) lc->command(id, "volume", std::to_string(v));
        lc->command(id, "toggle", "");
        std::vector<RemoteCommand> got;
        waitFor([&] {
            for (auto& c : srv.takeCommands()) got.push_back(c);
            return !got.empty() && got.back().name == "toggle";
        }, 5);
        CHECK(!got.empty() && got.back().name == "toggle");
        CHECK(got.size() >= 2 && got[got.size() - 2].name == "volume" && got[got.size() - 2].value == "30");
        CHECK(got.size() < 30);

        std::printf("  closed while it waits: at once\n");
        const auto c0 = std::chrono::steady_clock::now();
        lc.reset();
        const auto cms = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - c0).count();
        std::printf("  (closed in %lld ms)\n", (long long)cms);
        CHECK(cms < 1000);
    }

    std::printf("taken off while the computer answers: it is told at once\n");
    {
        srv.takeCommands();
        LinkClient lc(cfg, [] {});
        lc.unpair(id, "phone-1");
        CHECK(waitFor([&] { return lc.computers().empty(); }, 10));
        bool told = false;
        waitFor([&] {
            for (const auto& c : srv.takeCommands())
                if (c.name == "unpair" && c.value == "phone-1") told = true;
            return told;
        }, 5);
        CHECK(told);
    }

    std::printf("taken off while the computer is off: told when it answers again\n");
    {
        LinkClient lc(cfg, [] {});
        lc.pair(url);
        CHECK(waitFor([&] { return lc.pairingResult().done && lc.pairingResult().ok; }, 10));
        const int port = srv.port();
        srv.stop();
        lc.unpair(id, "phone-2");
        CHECK(waitFor([&] { return lc.computers().empty(); }, 10));

        std::printf("  meanwhile its announcing doesn't pair it again\n");
        RemoteServer back;
        CHECK(back.start(port, tok, [] {}, err));
        CHECK_EQ(back.port(), port);
        back.setInfo(R"({"api":1,"id":"c0ffee00c0ffee00c0ffee00c0ffee00","name":"Test Mac","app":"Tolga Player","version":"1","os":"macOS"})");
        lc.pair(url, true);   // (as when it announces itself)
        CHECK(waitFor([&] { return lc.pairingResult().done; }, 10));
        CHECK(!lc.pairingResult().ok);
        CHECK(lc.computers().empty());
        lc.checkSoon();
        bool told = false;
        waitFor([&] {
            for (const auto& c : back.takeCommands())
                if (c.name == "unpair" && c.value == "phone-2") told = true;
            return told;
        }, 25);
        CHECK(told);
        CHECK(lc.computers().empty());
        back.stop();
    }

    fs::remove_all(dir);
    return finish("test_link");
}
