// test_net_async.cpp — Catch2 tests for ASYNC-1 readiness on net (Socket).
// Exercises the C++ readiness API directly (the Yeet `on…:do:` routing lands
// in layer 4). Proves a loopback TCP echo server works on the single-thread
// EventLoop while a blocking client drives it from another thread.

#include <catch2/catch_all.hpp>
#include "yeet_net_sockets.h"
#include "yeet_foundation_eventloop.h"

#include <thread>
#include <string>
#include <atomic>
#include <unistd.h>
#include <fcntl.h>

using namespace ::Yeet::Core;
using namespace ::Yeet::Foundation::EventLoop;
using namespace ::Yeet::Net::Sockets;

static int pick_port() { return 22000 + (int)(::getpid() % 2000); }   // below 32768: not a port the OS hands to outgoing connections

TEST_CASE("loopback echo server round-trips through readiness handlers") {
    auto& loop = EventLoop::shared();
    REQUIRE(loop.liveHandleCount() == 0);

    const int port = pick_port();
    auto srv = Socket::listenOnPort(port);
    REQUIRE(srv);

    // Server: accept each connection, echo whatever it sends, and when the
    // client disconnects (EOF), stop the listener so the loop drains.
    // A handler stored on a socket must not hold that socket strongly: socket -> handler ->
    // socket is a cycle nothing ever frees.
    // Yeet code cannot write that cycle — a stored handler takes its owner weakly — so the
    // C++ here does what the compiler emits: capture weakly and lock.
    ::std::shared_ptr<Socket> srvPtr = srv;
    ::std::weak_ptr<Socket> wsrv = srvPtr;
    srv->onConnection([&loop, wsrv](::std::shared_ptr<Socket> c) {
        ::std::weak_ptr<Socket> wc = c;
        c->onReadable([wc](Bytes data) { if (auto s = wc.lock()) s->writeBytes(data); });   // echo
        c->onClose([wsrv]() { if (auto s = wsrv.lock()) s->unwatch(); });                  // client gone → stop
    });

    // Client runs blocking on its own thread; no Catch2 macros off the main
    // thread — results come back via shared state and are asserted after join.
    ::std::string echoed;
    ::std::atomic<bool> connected{false};
    ::std::thread client([port, &echoed, &connected]() {
        auto cli = Socket::connect("127.0.0.1", port);
        if (!cli) return;
        connected = true;
        const char* msg = "he\0llo-async";   // embedded NUL preserved
        cli->writeBytes(Bytes(msg, 12));
        Bytes back = cli->readBytes(12);      // blocking read of the echo
        echoed.assign(reinterpret_cast<const char*>(back._buf.data()), back._buf.size());
        cli->close();                          // EOF → server stops
    });

    loop.runUntilEmpty();   // drives accept + echo + EOF on the main thread
    client.join();

    REQUIRE(connected.load());
    REQUIRE(echoed.size() == 12);
    REQUIRE(::std::memcmp(echoed.data(), "he\0llo-async", 12) == 0);
    REQUIRE(loop.liveHandleCount() == 0);     // listener + connection both gone
}

TEST_CASE("setNonBlocking toggles O_NONBLOCK") {
    const int port = pick_port() + 1;
    auto srv = Socket::listenOnPort(port);
    REQUIRE(srv);
    srv->setNonBlocking(true);
    int flags = ::fcntl(srv->_fd, F_GETFL, 0);
    REQUIRE((flags & O_NONBLOCK) != 0);
    srv->setNonBlocking(false);
    flags = ::fcntl(srv->_fd, F_GETFL, 0);
    REQUIRE((flags & O_NONBLOCK) == 0);
    srv->close();
}

TEST_CASE("removing the last handler drains runUntilEmpty") {
    auto& loop = EventLoop::shared();
    REQUIRE(loop.liveHandleCount() == 0);
    const int port = pick_port() + 2;
    auto srv = Socket::listenOnPort(port);
    REQUIRE(srv);
    srv->onConnection([](::std::shared_ptr<Socket>) {});  // 1 live handle
    REQUIRE(loop.liveHandleCount() == 1);
    srv->unwatch();                                       // 0 handles
    REQUIRE(loop.liveHandleCount() == 0);
    loop.runUntilEmpty();                                 // returns immediately
    srv->close();
    SUCCEED();
}
