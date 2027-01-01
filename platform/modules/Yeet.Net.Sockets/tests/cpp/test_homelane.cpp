// test_homelane.cpp — Homelane on a Socket: the home word, registration-as-move, the
// onConnection shard move, the H11 check, and D11 (service members post to the home lane).
//
// HOMELANE-design §6.2/§7.1 (D11), §3.5 (H11). With worker reactor lanes live (YEET_LANES>0)
// an accepted connection is MOVED to the lane that serves it (its `_yeet_home_lane` is that
// lane); from main, a non-`service` member on it is a LaneException naming "main" and the
// lane, and the `service` members — writeString:, close — are POSTED to the reactor that owns
// the fd and run there (the spike-2 Q3 close/recv race is gone: the TSan relay run proves the
// absence, this proves the mechanism).
//
// Its OWN test binary, like test_net_shard: ReactorPool worker lanes are process-lifetime.

#include <catch2/catch_all.hpp>
#include "yeet_net_sockets.h"
#include "yeet_foundation_eventloop.h"

#include <thread>
#include <atomic>
#include <mutex>
#include <string>
#include <chrono>
#include <cstdlib>
#include <unistd.h>

using namespace ::Yeet::Core;
using namespace ::Yeet::Foundation::EventLoop;
using namespace ::Yeet::Net::Sockets;
using ::Yeet::Core::rt::Lane;
using ::Yeet::Core::rt::LaneRegistry;
using ::Yeet::Core::rt::LaneException;
using ::Yeet::Core::rt::yeet_home_check;

static int pick_port() { return 20100 + (int)(::getpid() % 1900); }   // below 32768: not a port the OS hands to outgoing connections

TEST_CASE("Homelane: a sharded connection is homed on its worker lane; H11 faults main; D11 posts the service members") {
    ::setenv("YEET_LANES", "2", 1);
    ReactorPool::instance().start();
    REQUIRE(ReactorPool::instance().count() == 2);
    auto& main_lane = LaneRegistry::instance().main();
    REQUIRE(main_lane.is_current());                  // start() bound lane 0 to this thread

    const int port = pick_port();
    auto srv = Socket::listenOnPort(port);
    REQUIRE(srv);
    // H1: created on main (bound) -> homed on main; the registration below keeps it there
    CHECK(srv->_yeet_home_lane == &main_lane);

    std::mutex mu;
    std::shared_ptr<Socket> accepted;                 // the server-side connection, handed to main by the handler
    Lane* accepted_home = nullptr;
    std::atomic<bool> got{false};
    srv->onConnection([&](std::shared_ptr<Socket> c) {
        // A handler stored on a socket must not hold that socket strongly: socket -> handler ->
        // socket is a cycle nothing ever frees.
        // Yeet code cannot write that cycle — a stored handler takes its owner weakly — so the
        // C++ here does what the compiler emits: capture weakly and lock.
        std::weak_ptr<Socket> wc = c;
        c->onReadable([wc](Bytes d) { if (auto s = wc.lock()) s->writeBytes(d); });   // echo, registered on the connection's lane
        std::lock_guard<std::mutex> lk(mu);
        accepted = c;
        accepted_home = c->_yeet_home_lane;
        got.store(true);
    });
    CHECK(srv->_yeet_home_lane == &main_lane);        // registration from main is a move to main's reactor (no-op here)

    auto cli = Socket::connect("127.0.0.1", port);
    REQUIRE(cli);
    for (int i = 0; i < 300 && !got.load(); i++) EventLoop::shared().runOnce(10);
    REQUIRE(got.load());

    std::shared_ptr<Socket> conn;
    { std::lock_guard<std::mutex> lk(mu); conn = accepted; }
    REQUIRE(conn);
    // §6.2: an onConnection: socket is loop-homed — on the WORKER lane it was sharded to, never lane 0
    CHECK(accepted_home != nullptr);
    CHECK(accepted_home != &main_lane);
    CHECK(conn->_yeet_home_lane == accepted_home);
    CHECK_FALSE(conn->yeet_on_home_lane());           // main is not its home

    // H11 from main: a non-service member faults, naming the member, the home and the caller
    std::string member, home, caller;
    try { (void)yeet_home_check(conn, ".rawFd", "Socket")->rawFd(); }
    catch (const LaneException& e) { member = e.member; home = e.home; caller = e.caller; }
    CHECK(member == "Socket .rawFd");
    CHECK(caller == "main");
    CHECK(home.rfind("lane ", 0) == 0);               // "lane 1" or "lane 2"

    // D11: writeString: from main is posted to the reactor that owns the fd, and still arrives:
    // the echo handler (on the reactor) sends it back to the client, which main reads blocking.
    conn->writeString("ping");
    Bytes back = cli->readBytes(4);
    CHECK(std::string(back._buf.begin(), back._buf.end()) == "ping");

    // D11: close from main is posted — closed once the reactor has run the post (the client
    // then sees EOF). This used to assert that the fd was STILL OPEN on return from close:
    // true only while the reactor, on its own thread, had not yet run the post. It usually
    // had not; about one run in four it had, and the gate failed. When
    // the post runs is the reactor's business; that it runs is what is checked below.
    conn->close();
    cli->setReadTimeoutMs(2000);
    bool eof = false;
    try { std::string rest = cli->readLine(); eof = rest.empty(); } catch (const SocketException&) { eof = true; }
    CHECK(eof);
    for (int i = 0; i < 20; i++) EventLoop::shared().runOnce(5);
    CHECK(conn->rawFd() < 0);                         // the posted close ran on the reactor

    // a second close is harmless (idempotent, posted or not); a write after the close fails fast
    CHECK_NOTHROW(conn->close());
    CHECK_THROWS_AS(conn->writeString("late"), SocketException);

    cli->close();
    srv->unwatch();
    srv->close();
    ReactorPool::instance().stop();
    ::unsetenv("YEET_LANES");
}

TEST_CASE("Homelane: an unhomed socket (created on an unbound thread) passes the check anywhere and runs its service members inline") {
    std::shared_ptr<Socket> s;
    std::thread t([&] { s = std::make_shared<Socket>(); });   // the pool's shape: no lane bound
    t.join();
    REQUIRE(s);
    CHECK(s->_yeet_home_lane == nullptr);
    CHECK(s->yeet_on_home_lane());
    CHECK_NOTHROW((void)yeet_home_check(s, ".rawFd", "Socket")->rawFd());
    CHECK_NOTHROW(s->close());                        // unwatched + unhomed: inline, as a blocking socket always was
}
