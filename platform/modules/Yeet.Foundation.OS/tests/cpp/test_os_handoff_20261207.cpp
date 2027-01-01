// test_os_handoff_20261207.cpp — tests for items raised against Yeet.Foundation.OS: Args hasOption: and UnixSocket
// setReadTimeoutMs:.

#include <catch2/catch_all.hpp>
#include "yeet_foundation_os.h"
#include <chrono>
#include <string>
#include <thread>
#include <vector>
#include <sys/socket.h>
#include <unistd.h>

using namespace ::Yeet::Foundation::OS;
using Catch::Matchers::ContainsSubstring;

TEST_CASE("Args hasOption: tells an option from a flag, and absent from empty", "[os][handoff]") {
    Args a(std::vector<std::string>{"prog", "serve", "--db", "x.db", "--quiet", "--port=8080", "--name", ""});
    CHECK(a.hasOption("--db"));                 // "--db x.db"
    CHECK(a.hasOption("--port"));               // "--port=8080"
    CHECK(a.hasOption("--name"));               // given, with an empty value …
    CHECK(a.option("--name") == "");
    CHECK_FALSE(a.hasOption("--missing"));      // … which option: alone cannot tell from this
    CHECK(a.option("--missing") == "");
    CHECK_FALSE(a.hasOption("--quiet"));        // a value-less flag is not an option
    CHECK(a.flag("--quiet"));
    CHECK(a.has("--quiet"));
    CHECK_FALSE(a.has("--db"));                 // has: is unchanged: flags only
    CHECK_FALSE(a.flag("--db"));
    CHECK(a.option("--db") == "x.db");
    CHECK(a.option("--port") == "8080");
}

namespace {
struct Pair {
    std::shared_ptr<UnixSocket> sock; int peer = -1;
    Pair() { int sp[2]; REQUIRE(::socketpair(AF_UNIX, SOCK_STREAM, 0, sp) == 0); sock = std::make_shared<UnixSocket>(); sock->_fd = sp[0]; sock->_connected = true; peer = sp[1]; }
    ~Pair() { if (peer >= 0) ::close(peer); }
};
long ms_since(std::chrono::steady_clock::time_point t0) { return (long)std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0).count(); }
}

TEST_CASE("UnixSocket setReadTimeoutMs: a silent peer no longer holds a read for ever", "[os][handoff]") {
    Pair p;
    p.sock->setReadTimeoutMs(150);
    auto t0 = std::chrono::steady_clock::now();
    CHECK_THROWS_WITH(p.sock->readLine(), ContainsSubstring("read timeout"));
    CHECK(ms_since(t0) >= 100); CHECK(ms_since(t0) < 2000);
    CHECK_THROWS_AS(p.sock->readBytes(4), UnixSocketException);
    CHECK_THROWS_AS(p.sock->receiveFd(), UnixSocketException);
    CHECK(p.sock->get_isConnected());           // a timeout is not a closed connection

    REQUIRE(::write(p.peer, "late\n1234", 9) == 9);        // the socket is still good afterwards
    CHECK(p.sock->readLine() == "late");
    CHECK(p.sock->readBytes(4).toString() == "1234");
}

TEST_CASE("UnixSocket setReadTimeoutMs: a peer that is slow but keeps sending is not timed out", "[os][handoff]") {
    Pair p;
    p.sock->setReadTimeoutMs(300);
    std::thread writer([&] { for (char c : std::string("slow\n")) { std::this_thread::sleep_for(std::chrono::milliseconds(120)); (void)!::write(p.peer, &c, 1); } });
    CHECK(p.sock->readLine() == "slow");        // 600 ms in all, but never 300 ms of silence
    writer.join();
}

TEST_CASE("UnixSocket setReadTimeoutMs: 0 is no limit, negative raises, a partial line is kept out of the next read", "[os][handoff]") {
    Pair p;
    CHECK_THROWS_WITH(p.sock->setReadTimeoutMs(-1), ContainsSubstring("negative"));
    p.sock->setReadTimeoutMs(0);
    std::thread writer([&] { std::this_thread::sleep_for(std::chrono::milliseconds(250)); (void)!::write(p.peer, "x\n", 2); });
    CHECK(p.sock->readLine() == "x");           // waited past any earlier limit
    writer.join();
    ::close(p.peer); p.peer = -1;
    p.sock->setReadTimeoutMs(100);
    CHECK(p.sock->readLine() == "");            // end of input is still end of input, not a timeout
}
