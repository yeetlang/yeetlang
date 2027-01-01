// test_b6_hangup_drain.cpp — : a vanished peer is reported (Hangup), and
// onWritable: means "the bytes you queued have drained", once per drain.
//
// Before the fix a socket registered for Write only (onWritable: set, nothing to read)
// whose peer closed was redispatched on every loop pass with nothing to do: 428 105
// passes and 428 105 onWritable: calls in 300 ms, onClose: never, isConnected true.
// With the peer still open it was the same spin (475 799 calls) because "writable" is a
// level condition that is true almost always. Every case below runs the loop for a
// fixed 300 ms and counts passes: a sleeping loop makes ~6 (runOnce(50)); a spinning
// one makes hundreds of thousands.

#include <catch2/catch_all.hpp>
#include "yeet_net_sockets.h"

#include <thread>
#include <atomic>
#include <chrono>
#include <string>
#include <sys/socket.h>

using namespace ::Yeet::Core;
using namespace ::Yeet::Foundation::EventLoop;
using namespace ::Yeet::Net::Sockets;

namespace {

struct Pair {
    std::shared_ptr<Socket> server, conn, peer;
    // The loop holds a watched socket strongly and its handlers capture this case's
    // stack counters: unregister before the case's frame goes away, or the next case's
    // pump delivers a Hangup into freed memory.
    ~Pair() {
        if (conn)   { conn->unwatch();   conn->close(); }
        if (server) { server->unwatch(); server->close(); }
        if (peer)   { peer->close(); }
    }
};

// A loopback connection: `conn` is the accepted (server-side) socket under test, `peer`
// the client end we close or read from. Port 0 + localPort(), never a fixed port.
Pair make() {
    Pair p;
    p.server = Socket::listenOnHost("127.0.0.1", 0);
    const int64_t port = p.server->localPort();
    std::thread t([&] { p.peer = Socket::connect("127.0.0.1", port, 2000); });
    p.conn = p.server->accept();
    t.join();
    REQUIRE(p.peer != nullptr);
    return p;
}

// Run the shared loop for `ms` wall-clock milliseconds and return the pass count.
long pump(int ms) {
    auto& loop = EventLoop::shared();
    auto t0 = std::chrono::steady_clock::now();
    long passes = 0;
    while (std::chrono::steady_clock::now() - t0 < std::chrono::milliseconds(ms)) { loop.runOnce(50); passes++; }
    return passes;
}

void reset_peer(Socket& s) {                 // close with RST instead of FIN
    struct linger l{1, 0};
    ::setsockopt(s.rawFd(), SOL_SOCKET, SO_LINGER, &l, sizeof l);
    s.close();
}

}  // namespace

TEST_CASE("B6: a Write-only socket whose peer closes (FIN) gets onClose: once and the loop sleeps", "[net][b6]") {
    Pair p = make();
    std::atomic<int> writable{0}, closed{0};
    p.conn->onWritable([&] { writable++; });
    p.conn->onClose([&] { closed++; });
    p.peer->close();
    long passes = pump(300);
    CHECK(closed == 1);
    CHECK(writable == 0);
    CHECK_FALSE(p.conn->get_isConnected());
    CHECK(passes < 50);                       // ~6 when sleeping; 400 000+ when spinning
}

TEST_CASE("B6: a Write-only socket whose peer resets (RST) gets onClose: once and the loop sleeps", "[net][b6]") {
    Pair p = make();
    std::atomic<int> writable{0}, closed{0};
    p.conn->onWritable([&] { writable++; });
    p.conn->onClose([&] { closed++; });
    reset_peer(*p.peer);
    long passes = pump(300);
    CHECK(closed == 1);
    CHECK(writable == 0);
    CHECK_FALSE(p.conn->get_isConnected());
    CHECK(passes < 50);
}

TEST_CASE("B6: onWritable: with a healthy peer and nothing queued never fires, and the loop sleeps", "[net][b6]") {
    Pair p = make();
    std::atomic<int> writable{0}, closed{0};
    p.conn->onWritable([&] { writable++; });
    p.conn->onClose([&] { closed++; });
    long passes = pump(300);
    CHECK(writable == 0);                     // was 475 799
    CHECK(closed == 0);
    CHECK(p.conn->get_isConnected());
    CHECK(passes < 50);
}

TEST_CASE("B6: a write that goes straight to the kernel still drains: onWritable: exactly once", "[net][b6]") {
    Pair p = make();
    std::atomic<int> writable{0};
    p.conn->onWritable([&] { writable++; });
    p.conn->writeString("hello");             // non-blocking (a handler is set); fits the kernel buffer
    pump(200);
    CHECK(writable == 1);                     // posted once, not per pass, not zero
    Bytes got = p.peer->readBytes(5);
    CHECK(got.toString() == "hello");
}

TEST_CASE("B6: a queued write drains when the peer reads, then onWritable: exactly once", "[net][b6]") {
    Pair p = make();
    std::atomic<int> writable{0}, closed{0};
    p.conn->onWritable([&] { writable++; });
    p.conn->onClose([&] { closed++; });
    // More than the loopback buffers hold while the peer is not reading: the tail is queued.
    const size_t total = 16u * 1024 * 1024;
    p.conn->writeBytes(Bytes(std::string(total, 'x')));
    REQUIRE(p.conn->outboundPending() > 0);   // something is queued, so Write interest is armed
    pump(100);
    CHECK(writable == 0);                     // not drained yet: the peer has read nothing
    // The peer drains everything on its own thread; the loop flushes the queue as room appears.
    std::atomic<size_t> read{0};
    std::thread reader([&] {
        p.peer->setReadTimeoutMs(2000);
        while (read < total) {
            try { Bytes b = p.peer->readBytes(65536); if (b.get_length() == 0) break; read += (size_t)b.get_length(); }
            catch (...) { break; }
        }
    });
    auto t0 = std::chrono::steady_clock::now();
    while (writable == 0 && std::chrono::steady_clock::now() - t0 < std::chrono::seconds(5)) EventLoop::shared().runOnce(50);
    reader.join();
    CHECK(read == total);
    CHECK(writable == 1);                     // once, when the LAST queued byte left
    CHECK(closed == 0);
    CHECK(p.conn->outboundPending() == 0);
    // And now that nothing is queued, Write interest is gone: more passes, no more calls.
    long passes = pump(200);
    CHECK(writable == 1);
    CHECK(passes < 50);
}

TEST_CASE("B6: a peer that dies while bytes are queued: onClose: once, onWritable: never", "[net][b6]") {
    Pair p = make();
    std::atomic<int> writable{0}, closed{0};
    p.conn->onWritable([&] { writable++; });
    p.conn->onClose([&] { closed++; });
    p.conn->writeBytes(Bytes(std::string(16u * 1024 * 1024, 'y')));
    REQUIRE(p.conn->outboundPending() > 0);
    reset_peer(*p.peer);
    long passes = pump(300);
    CHECK(closed == 1);
    CHECK(writable == 0);
    CHECK_FALSE(p.conn->get_isConnected());
    CHECK(passes < 50);
}

TEST_CASE("B6: a socket with only onClose: still hears the peer go away", "[net][b6]") {
    Pair p = make();
    std::atomic<int> closed{0};
    p.conn->onClose([&] { closed++; });       // no Read, no Write interest: Hangup alone
    p.peer->close();
    long passes = pump(300);
    CHECK(closed == 1);
    CHECK(passes < 50);
}

TEST_CASE("B6: a reading socket keeps its EOF path: data first, then onClose: once", "[net][b6]") {
    Pair p = make();
    std::atomic<int> closed{0};
    std::string seen;
    p.conn->onReadable([&](Bytes b) { seen += b.toString(); });
    p.conn->onClose([&] { closed++; });
    p.peer->writeString("bye");
    p.peer->close();                          // FIN behind the data
    long passes = pump(300);
    CHECK(seen == "bye");                     // the buffered bytes were delivered, not dropped by the hangup
    CHECK(closed == 1);
    CHECK_FALSE(p.conn->get_isConnected());
    CHECK(passes < 50);
}
