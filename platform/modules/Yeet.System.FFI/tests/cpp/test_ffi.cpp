// test_ffi.cpp — C++ unit tests for the FFI module (yeet_system_ffi.h)
//
// Watch points from the FFI-2 handoff:
//   - Pointer is an opaque value type: zero() is null with address 0;
//     fromAddress() round-trips an integer address; equals() is identity by
//     address (not pointee).
//   - rawFd exposes the live OS descriptor of a Socket / UDPSocket, and reports
//     -1 once the socket is closed (so callers can detect a dead handle).
//
// Sockets bind to 127.0.0.1:0 (ephemeral) to avoid fixed-port CI flakiness.

#include <catch2/catch_all.hpp>
#include "yeet_system_ffi.h"
#include "yeet_net_sockets.h"

using namespace ::Yeet::Core;
using namespace ::Yeet::Foundation::EventLoop;
using namespace ::Yeet::System::FFI;
using namespace ::Yeet::Net::Sockets;

TEST_CASE("Pointer.zero is null with address 0", "[ffi][pointer]") {
    Pointer p = Pointer::zero();
    REQUIRE(p.isNull());
    REQUIRE(p.address() == 0);
}

TEST_CASE("Pointer.fromAddress round-trips an integer address", "[ffi][pointer]") {
    Pointer p = Pointer::fromAddress(0x1000);
    REQUIRE_FALSE(p.isNull());
    REQUIRE(p.address() == 0x1000);
}

TEST_CASE("Pointer.equals is identity by address", "[ffi][pointer]") {
    REQUIRE(Pointer::fromAddress(42).equals(Pointer::fromAddress(42)));
    REQUIRE_FALSE(Pointer::fromAddress(42).equals(Pointer::fromAddress(43)));
    REQUIRE(Pointer::zero().equals(Pointer::fromAddress(0)));
}

TEST_CASE("Socket.rawFd exposes a live descriptor, -1 after close", "[ffi][net][fd]") {
    auto s = Socket::listenOnPort(0);
    REQUIRE(s);
    REQUIRE(s->rawFd() >= 0);
    REQUIRE(s->rawFd() == s->_fd);   // accessor mirrors the underlying fd
    s->close();
    REQUIRE(s->rawFd() == -1);
}

TEST_CASE("UDPSocket.rawFd exposes a live descriptor, -1 after close", "[ffi][net][fd]") {
    auto u = UDPSocket::boundToHost("127.0.0.1", 0);
    REQUIRE(u);
    REQUIRE(u->rawFd() >= 0);
    u->close();
    REQUIRE(u->rawFd() == -1);
}
