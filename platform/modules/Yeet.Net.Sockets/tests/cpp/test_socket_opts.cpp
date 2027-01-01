// test_socket_opts.cpp — NET-4: socket options & read timeout (TCP loopback).

#include <catch2/catch_all.hpp>
#include "yeet_net_sockets.h"

#include <thread>
#include <atomic>
#include <chrono>

using namespace ::Yeet::Core;
using namespace ::Yeet::Foundation::EventLoop;
using namespace ::Yeet::Net::Sockets;

// Audit (gate flake): bind port 0 and read it back — see test_outbound_buffer.cpp.

TEST_CASE("NET-4 socket options + read timeout", "[net][net4]") {
    auto server = Socket::listenOnHost("127.0.0.1", 0);
    REQUIRE(server != nullptr);
    const int64_t port = server->localPort();

    // Client connects and stays open ~1s (so the server's read times out rather
    // than seeing EOF).
    std::thread client([&] {
        auto c = Socket::connect("127.0.0.1", port, 2000);
        if (c) { std::this_thread::sleep_for(std::chrono::milliseconds(1000)); c->close(); }
    });

    auto conn = server->acceptTimeoutMs(2000);
    REQUIRE(conn != nullptr);

    // Setters succeed on a connected socket.
    REQUIRE_NOTHROW(conn->setNoDelay(true));
    REQUIRE_NOTHROW(conn->setKeepAlive(true));
    REQUIRE_NOTHROW(conn->setReceiveBufferSize(65536));
    REQUIRE_NOTHROW(conn->setSendBufferSize(65536));

    // With a read timeout and no data arriving, a read fails within the budget
    // instead of blocking forever.
    conn->setReadTimeoutMs(300);
    auto t0 = std::chrono::steady_clock::now();
    REQUIRE_THROWS(conn->readBytes(1));
    auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                  std::chrono::steady_clock::now() - t0).count();
    REQUIRE(ms < 1500);          // returned promptly, not hung

    conn->close();
    server->close();
    client.join();
}

// A stalled readLine throws too (it returned "" like an empty line — Lighthouse finding,
// ), the message names the timeout, and EOF keeps the "line so far" convention.
TEST_CASE("NET-4 readLine: timeout throws, EOF returns the line so far", "[net][net4]") {
    auto server = Socket::listenOnHost("127.0.0.1", 0);
    REQUIRE(server != nullptr);
    const int64_t port = server->localPort();
    std::thread client([&] {
        auto c = Socket::connect("127.0.0.1", port, 2000);
        if (!c) return;
        std::this_thread::sleep_for(std::chrono::milliseconds(600));
        c->writeString("partial");            // no terminator, then EOF
        c->close();
    });
    auto conn = server->acceptTimeoutMs(2000);
    REQUIRE(conn != nullptr);
    conn->setReadTimeoutMs(200);
    try {
        (void)conn->readLine();
        FAIL("readLine returned instead of throwing on a stalled read");
    } catch (const SocketException& e) {
        REQUIRE(std::string(e.what()).find("timed out") != std::string::npos);
    }
    REQUIRE(conn->get_isConnected());         // a timeout is not a closed connection
    conn->setReadTimeoutMs(2000);
    REQUIRE(conn->readLine() == "partial");   // EOF: the line read so far
    REQUIRE(conn->readLine() == "");          // nothing left
    conn->close();
    server->close();
    client.join();
}

// readLine refuses an unterminated line past YEET_NET_SOCKETS_MAX_LINE_BYTES
// (1 MiB) with a catchable exception instead of buffering it without bound. The writer
// is a THREAD: a blocking write of 2 MiB and the read that drains it cannot share a
// thread (the loopback buffers fill long before 2 MiB on a stock desktop, where
// net.core.wmem_max is 212992, and the write would never return).
TEST_CASE("Audit B3 readLine: an unterminated line past the cap throws, the writer is not stuck", "[net][b3]") {
    auto server = Socket::listenOnHost("127.0.0.1", 0);
    REQUIRE(server != nullptr);
    const int64_t port = server->localPort();
    std::atomic<bool> writer_done{false};
    std::thread client([&] {
        auto c = Socket::connect("127.0.0.1", port, 2000);
        if (!c) return;
        try { c->writeString(std::string(2 * 1024 * 1024, 'x')); } catch (...) {}   // peer may close mid-write
        writer_done.store(true);
        c->close();
    });
    auto conn = server->acceptTimeoutMs(2000);
    REQUIRE(conn != nullptr);
    conn->setReadTimeoutMs(5000);
    bool capped = false;
    try {
        (void)conn->readLine();
    } catch (const SocketException& e) {
        capped = std::string(e.what()).find("maximum length") != std::string::npos;
    }
    CHECK(capped);
    conn->close();                       // releases the writer if it is still blocked
    client.join();
    server->close();
}
