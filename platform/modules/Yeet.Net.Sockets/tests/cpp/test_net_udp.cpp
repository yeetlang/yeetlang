// test_net_udp.cpp — C++ unit tests for UDPSocket + Datagram (yeet_net_sockets.h)
//
// Watch points from the NET-2 handoff:
//   - Loopback round-trip must be byte-exact, including embedded NUL / high bytes.
//   - Sender host/port must be populated on the received Datagram.
//   - Empty payload (0 bytes) is a valid datagram.
//   - A near-max payload must survive the default receive buffer (65507).
//
// Tests bind to 127.0.0.1:0 (ephemeral) and discover the assigned port via
// getsockname on the public _fd, to avoid fixed-port CI flakiness.

#include <catch2/catch_all.hpp>
#include "yeet_net_sockets.h"

#include <cstdint>
#include <string>
#include <vector>

using namespace ::Yeet::Core;
using namespace ::Yeet::Foundation::EventLoop;
using namespace ::Yeet::Net::Sockets;

// Discover the port the kernel assigned to a bound UDP socket.
static int bound_port_of(int fd) {
    struct sockaddr_in a{};
    socklen_t len = sizeof(a);
    REQUIRE(::getsockname(fd, (struct sockaddr*)&a, &len) == 0);
    return static_cast<int>(ntohs(a.sin_port));
}

TEST_CASE("UDPSocket — loopback round-trip is byte-exact incl. embedded NUL", "[net][udp]") {
    auto rx = UDPSocket::boundToHost("127.0.0.1", 0);
    REQUIRE(rx);
    int port = bound_port_of(rx->_fd);
    REQUIRE(port != 0);

    // Payload with a leading printable byte, an embedded NUL, a high byte, and a trailer.
    const char raw[] = { 'A', '\0', static_cast<char>(0xFF), 'z' };
    Bytes payload(raw, sizeof(raw));   // 4 bytes — must NOT truncate at the NUL

    auto tx = UDPSocket::makeNew();
    REQUIRE(tx);
    int64_t sent = tx->sendBytes(payload, "127.0.0.1", port);
    REQUIRE(sent == 4);

    Datagram d = rx->receive();
    REQUIRE(d.bytes.count() == 4);
    REQUIRE(d.bytes._buf[0] == 'A');
    REQUIRE(d.bytes._buf[1] == 0x00);
    REQUIRE(d.bytes._buf[2] == 0xFF);
    REQUIRE(d.bytes._buf[3] == 'z');

    // Sender metadata populated. tx is unbound, so the kernel assigned an
    // ephemeral source port — non-zero — and the host is loopback.
    REQUIRE(d.host == "127.0.0.1");
    REQUIRE(d.port != 0);

    rx->close();
    tx->close();
}

TEST_CASE("UDPSocket — empty payload is a valid datagram", "[net][udp]") {
    auto rx = UDPSocket::boundToHost("127.0.0.1", 0);
    int port = bound_port_of(rx->_fd);

    Bytes empty;                       // 0 bytes
    auto tx = UDPSocket::makeNew();
    int64_t sent = tx->sendBytes(empty, "127.0.0.1", port);
    REQUIRE(sent == 0);

    Datagram d = rx->receive();
    REQUIRE(d.bytes.count() == 0);
    REQUIRE(d.port != 0);

    rx->close();
    tx->close();
}

TEST_CASE("UDPSocket — near-max payload survives the default buffer", "[net][udp]") {
    auto rx = UDPSocket::boundToHost("127.0.0.1", 0);
    int port = bound_port_of(rx->_fd);

    // 60000 bytes — under the 65507 IPv4 UDP max, so the default receive
    // buffer must capture it without truncation.
    const size_t N = 60000;
    Bytes big(N);
    for (size_t i = 0; i < N; ++i) big._buf[i] = static_cast<uint8_t>(i & 0xFF);

    auto tx = UDPSocket::makeNew();
    int64_t sent = tx->sendBytes(big, "127.0.0.1", port);
    REQUIRE(sent == static_cast<int64_t>(N));

    Datagram d = rx->receive();
    REQUIRE(d.bytes.count() == static_cast<int64_t>(N));
    REQUIRE(d.bytes._buf[0] == 0x00);
    REQUIRE(d.bytes._buf[255] == 0xFF);
    REQUIRE(d.bytes._buf[N - 1] == static_cast<uint8_t>((N - 1) & 0xFF));

    rx->close();
    tx->close();
}

TEST_CASE("UDPSocket — receiveMax caps the buffer (truncation is kernel-side)", "[net][udp]") {
    auto rx = UDPSocket::boundToHost("127.0.0.1", 0);
    int port = bound_port_of(rx->_fd);

    Bytes payload(1000);
    for (size_t i = 0; i < 1000; ++i) payload._buf[i] = static_cast<uint8_t>(i & 0xFF);

    auto tx = UDPSocket::makeNew();
    tx->sendBytes(payload, "127.0.0.1", port);

    // Cap at 16 bytes: the kernel truncates the datagram to the buffer size.
    Datagram d = rx->receiveMax(16);
    REQUIRE(d.bytes.count() == 16);
    REQUIRE(d.bytes._buf[0] == 0x00);
    REQUIRE(d.bytes._buf[15] == 0x0F);

    rx->close();
    tx->close();
}

TEST_CASE("UDPSocket — double close is safe", "[net][udp]") {
    auto s = UDPSocket::makeNew();
    REQUIRE_NOTHROW(s->close());
    REQUIRE_NOTHROW(s->close());   // idempotent
    REQUIRE(s->_fd == -1);
}
