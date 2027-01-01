// test_outbound_buffer.cpp — B3, network half: a non-blocking socket's
// write to a full peer is queued, flushed on writable, bounded by the Broker's overflow policies.

#include <catch2/catch_all.hpp>
#include "yeet_net_sockets.h"

#include <thread>
#include <chrono>

using namespace ::Yeet::Core;
using namespace ::Yeet::Foundation::EventLoop;
using namespace ::Yeet::Net::Sockets;
using ::Yeet::Foundation::ControlBus::BrokerOverflow;

namespace {
// Audit (gate flake): the tests used fixed ports 39950..39954, which sit inside the
// kernel's ephemeral range (32768..60999). The gate runs ctest --parallel beside the
// Yeet suites, so any connect() anywhere could be handed one of those ports as its
// local port at the wrong moment, and bind() failed with "Address already in use"
// (SO_REUSEADDR does not help against an active socket). Bind port 0 and read the
// port the kernel assigned back, as test_tls already does.
struct Pair { std::shared_ptr<Socket> server, conn, client; };
Pair make() {
    Pair p;
    p.server = Socket::listenOnHost("127.0.0.1", 0).shared();
    p.client = Socket::connect("127.0.0.1", p.server->localPort()).shared();
    p.conn = p.server->accept().shared();
    p.conn->onReadable([](Bytes) {});          // watched: non-blocking, on EventLoop::shared()
    return p;
}
std::string big(size_t n, char c) { return std::string(n, c) + "\n"; }
int fill(const std::shared_ptr<Socket>& conn) {
    int writes = 0;
    while (conn->outboundPending() == 0 && writes < 2000) { conn->writeString(big(65535, 'x')); ++writes; }
    return writes;
}
}  // namespace

TEST_CASE("B3-net: a full peer queues; the queue drains on writable", "[net][b3]") {
    auto p = make();
    int writes = fill(p.conn);
    REQUIRE(writes > 1);
    REQUIRE(p.conn->outboundPending() > 0);
    REQUIRE(p.conn->get_isConnected());
    REQUIRE(p.conn->outboundDropped() == 0);
    // the peer reads; the loop flushes
    p.client->setReadTimeoutMs(20);
    auto& loop = EventLoop::shared();
    for (int i = 0; i < 20000 && p.conn->outboundPending() > 0; ++i) {
        try { (void)p.client->readBytes(4096); } catch (const SocketException&) {}
        loop.runOnce(1);
    }
    CHECK(p.conn->outboundPending() == 0);
    p.conn->close(); p.client->close(); p.server->close();
}

TEST_CASE("B3-net: DropNewest keeps the bound and counts", "[net][b3]") {
    auto p = make();
    p.conn->setOutboundLimit(131072, BrokerOverflow::DropNewest);
    fill(p.conn);
    for (int i = 0; i < 10; ++i) p.conn->writeString(big(65535, 'y'));
    CHECK(p.conn->outboundPending() <= 131072);
    CHECK(p.conn->outboundDropped() > 0);
    CHECK(p.conn->get_isConnected());
    p.conn->close(); p.client->close(); p.server->close();
}

TEST_CASE("B3-net: DropOldest sheds queued whole messages, never the one on the wire", "[net][b3]") {
    auto p = make();
    p.conn->setOutboundLimit(131072, BrokerOverflow::DropOldest);
    fill(p.conn);
    for (int i = 0; i < 300; ++i) p.conn->writeString(big(1023, 'z'));
    CHECK(p.conn->outboundPending() <= 131072);
    CHECK(p.conn->outboundDropped() > 0);
    p.conn->close(); p.client->close(); p.server->close();
}

TEST_CASE("B3-net: Disconnect sheds the peer and fires onClose; Block is refused", "[net][b3]") {
    auto p = make();
    int closes = 0;
    p.conn->onClose([&] { ++closes; });
    REQUIRE_THROWS_AS(p.conn->setOutboundLimit(1024, BrokerOverflow::Block), SocketException);
    p.conn->setOutboundLimit(131072, BrokerOverflow::Disconnect);
    fill(p.conn);
    for (int i = 0; i < 10 && p.conn->get_isConnected(); ++i) p.conn->writeString(big(65535, 'w'));
    CHECK_FALSE(p.conn->get_isConnected());
    CHECK(closes == 1);
    REQUIRE_THROWS_AS(p.conn->writeString("late\n"), SocketException);
    p.client->close(); p.server->close();
}

TEST_CASE("B3-net: a blocking socket writes synchronously and queues nothing", "[net][b3]") {
    auto server = Socket::listenOnHost("127.0.0.1", 0).shared();
    auto client = Socket::connect("127.0.0.1", server->localPort()).shared();
    auto conn = server->accept().shared();
    conn->writeString("hello\n");
    CHECK(conn->outboundPending() == 0);
    client->setReadTimeoutMs(1000);
    CHECK(client->readLine() == "hello");
    conn->close(); client->close(); server->close();
}
