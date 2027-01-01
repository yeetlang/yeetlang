// test_tls_stream.cpp — C++ unit tests for Yeet.Foundation.TLS (yeet_foundation_tls.h).
//
// The full client/server handshake and streaming behaviour is exercised end to end by
// Yeet.Net.Sockets' test_tls.cpp, which (since the TLS transport moved here) runs through
// TLSStream. These tests cover the module's own guards and failure paths without a server,
// so they are deterministic on any host.

#include <catch2/catch_all.hpp>

#include "yeet_foundation_tls.h"

using namespace Yeet::Foundation::TLS;

TEST_CASE("TLSStream.connectVerify to a refused port throws", "[tls]") {
    // 127.0.0.1:1 is refused immediately on loopback, so the TCP connect fails.
    REQUIRE_THROWS_AS(TLSStream::connectVerify("127.0.0.1", 1, false), TLSException);
}

TEST_CASE("TLSStream.upgradeFd rejects an invalid descriptor", "[tls]") {
    REQUIRE_THROWS_AS(TLSStream::upgradeFd(-1, "", false), TLSException);
}

TEST_CASE("TLSStream read guards reject bad counts", "[tls]") {
    auto s = std::make_shared<TLSStream>();   // not connected
    REQUIRE_THROWS_AS(s->readSome(-1), TLSException);
    REQUIRE_THROWS_AS(s->readBytes(-1), TLSException);
    REQUIRE_THROWS_AS(s->readSome((int64_t)2 * 1024 * 1024 * 1024), TLSException);   // over 1 GiB
    REQUIRE_THROWS_AS(s->readBytes((int64_t)2 * 1024 * 1024 * 1024), TLSException);
}

TEST_CASE("TLSStream close and rawFd are safe on a fresh stream", "[tls]") {
    auto s = std::make_shared<TLSStream>();
    REQUIRE(s->rawFd() == -1);
    s->close();                 // idempotent, no connection
    REQUIRE(s->rawFd() == -1);
}

// Review, N-3: a closed stream is not a clean end of stream, and a write to it
// is not a write.
TEST_CASE("TLSStream read and write on a closed stream throw", "[tls]") {
    auto s = std::make_shared<TLSStream>();   // never connected: the same state as closed
    REQUIRE_THROWS_AS(s->writeString("lost"), TLSException);
    REQUIRE_THROWS_AS(s->writeBytes(::Yeet::Core::Bytes(std::string("lost"))), TLSException);
    REQUIRE_THROWS_AS(s->readBytes(4), TLSException);
    REQUIRE_THROWS_AS(s->readSome(4), TLSException);
    REQUIRE_NOTHROW(s->close());
}

// Review, N-1: verifying with nothing to verify against is refused.
TEST_CASE("TLSStream.upgradeFd refuses verify:true with an empty host", "[tls]") {
    REQUIRE_THROWS_AS(TLSStream::upgradeFd(0, "", true), TLSException);
}
