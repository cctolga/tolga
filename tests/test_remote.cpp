// The phone remote's server (src/RemoteServer.cpp): its secret, commands, the license.
#include "Check.h"
#include "Http.h"
#include "RemoteServer.h"

#include <cstdlib>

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

    srv.stop();
    CHECK(!srv.running());
    return finish("test_remote");
}
