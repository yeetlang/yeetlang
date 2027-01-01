// test_stream.cpp — C++ unit tests for the Stream module (yeet_foundation_stream.{h,cpp})
//
// Step 2a gave Stream its own manifest owning FileStream, BufferStream,
// NullStream and NetworkStream (the Stream base itself stays in Core). These
// cover each concrete stream through the Stream base interface that Yeet code
// sees: write / writeText / writeLine / flush / close.

#include <catch2/catch_all.hpp>
#include "yeet_foundation_stream.h"

#include <cstdio>
#include <fstream>
#include <iterator>
#include <sys/socket.h>
#include <unistd.h>
#include <fcntl.h>

using namespace ::Yeet::Core;
using namespace ::Yeet::Foundation::Stream;

namespace {

::std::string temp_path(const char* tag) {
    char buf[] = "/tmp/yeet_stream_test_XXXXXX";
    int fd = ::mkstemp(buf);
    REQUIRE(fd >= 0);
    ::close(fd);
    return ::std::string(buf) + "_" + tag;
}

::std::string slurp(const ::std::string& path) {
    ::std::ifstream in(path, ::std::ios::binary);
    return ::std::string(::std::istreambuf_iterator<char>(in), {});
}

YeetBytes bytes(const ::std::string& s) { return YeetBytes(s.begin(), s.end()); }

}  // namespace

// ── All four are Streams ──────────────────────────────────────────────────────

TEST_CASE("Stream module — every concrete stream is a Yeet::Stream", "[stream]") {
    STATIC_REQUIRE(::std::is_base_of_v<Stream, FileStream>);
    STATIC_REQUIRE(::std::is_base_of_v<Stream, BufferStream>);
    STATIC_REQUIRE(::std::is_base_of_v<Stream, NullStream>);
    STATIC_REQUIRE(::std::is_base_of_v<Stream, NetworkStream>);
}

// ── FileStream ────────────────────────────────────────────────────────────────

TEST_CASE("FileStream — openForWriting creates/truncates and writes through the base", "[stream][file]") {
    auto path = temp_path("w");
    {
        ::std::ofstream pre(path); pre << "old content that must go";
    }
    auto fs = FileStream::openForWriting(path);
    ::std::shared_ptr<Stream> s = fs;
    s->writeText("hello");
    s->writeLine(" world");
    s->write(bytes("!"));
    // write() flushes, so the data is on disk before close.
    REQUIRE(slurp(path) == "hello world\n!");
    s->close();
    REQUIRE(slurp(path) == "hello world\n!");
    ::std::remove(path.c_str());
}

TEST_CASE("FileStream — openForAppending keeps existing content", "[stream][file]") {
    auto path = temp_path("a");
    {
        ::std::ofstream pre(path); pre << "first\n";
    }
    auto fs = FileStream::openForAppending(path);
    fs->writeLine("second");
    fs->close();
    REQUIRE(slurp(path) == "first\nsecond\n");
    ::std::remove(path.c_str());
}

TEST_CASE("FileStream — binary bytes round-trip unchanged", "[stream][file]") {
    auto path = temp_path("b");
    YeetBytes data = {0x00, 0xFF, 0x0A, 0x0D, 0x7F};
    auto fs = FileStream::openForWriting(path);
    fs->write(data);
    fs->close();
    auto got = slurp(path);
    REQUIRE(YeetBytes(got.begin(), got.end()) == data);
    ::std::remove(path.c_str());
}

TEST_CASE("FileStream — empty write is a no-op", "[stream][file]") {
    auto path = temp_path("e");
    auto fs = FileStream::openForWriting(path);
    fs->write(YeetBytes{});
    fs->close();
    REQUIRE(slurp(path).empty());
    ::std::remove(path.c_str());
}

// writeBytes(const Bytes&) is the Yeet-facing binary write on the Stream base
// (the counterpart of writeText). It forwards to each subtype's write(), so it is
// exercised here on FileStream and BufferStream, including the incremental,
// empty, and full-range cases.
TEST_CASE("Stream — writeBytes(Bytes) streams raw bytes via the base entry point", "[stream][bytes]") {
    const YeetBytes raw = {0x00, 0xFF, 0x0A, 0x0D, 0x7F};

    SECTION("FileStream: writeBytes round-trips, and successive calls append") {
        auto path = temp_path("wb");
        auto fs = FileStream::openForWriting(path);
        fs->writeBytes(Bytes(raw));
        fs->writeBytes(Bytes(YeetBytes{0x42}));   // incremental — no in-RAM buffer
        fs->close();
        YeetBytes want = raw; want.push_back(0x42);
        auto got = slurp(path);
        REQUIRE(YeetBytes(got.begin(), got.end()) == want);
        ::std::remove(path.c_str());
    }
    SECTION("FileStream: empty writeBytes is a no-op") {
        auto path = temp_path("wbe");
        auto fs = FileStream::openForWriting(path);
        fs->writeBytes(Bytes(YeetBytes{}));
        fs->close();
        REQUIRE(slurp(path).empty());
        ::std::remove(path.c_str());
    }
    SECTION("BufferStream: the same base method collects bytes in order") {
        BufferStream bs;
        bs.writeBytes(Bytes(raw));
        REQUIRE(bs.get_contents() == raw);
    }
    SECTION("full 0..255 byte range round-trips unchanged") {
        YeetBytes all; for (int i = 0; i < 256; ++i) all.push_back((uint8_t)i);
        BufferStream bs;
        bs.writeBytes(Bytes(all));
        REQUIRE(bs.get_contents() == all);
    }
}

TEST_CASE("FileStream — unopenable path throws FilesystemException", "[stream][file]") {
    REQUIRE_THROWS_AS(FileStream::openForWriting("/nonexistent_dir_yeet/x.txt"),
                      FilesystemException);
}

// ── BufferStream ──────────────────────────────────────────────────────────────

TEST_CASE("BufferStream — collects writes in order", "[stream][buffer]") {
    auto bs = BufferStream::init();
    ::std::shared_ptr<Stream> s = bs;
    s->writeText("a");
    s->writeLine("b");
    s->write(bytes("c"));
    REQUIRE(bs->get_contentsAsText() == "ab\nc");
    REQUIRE(bs->get_contents() == bytes("ab\nc"));
}

TEST_CASE("BufferStream — clear empties the buffer; flush/close keep contents", "[stream][buffer]") {
    auto bs = BufferStream::init();
    bs->writeText("xyz");
    bs->flush();
    bs->close();
    REQUIRE(bs->get_contentsAsText() == "xyz");
    bs->clear();
    REQUIRE(bs->get_contents().empty());
    bs->writeText("q");
    REQUIRE(bs->get_contentsAsText() == "q");
}

TEST_CASE("BufferStream — init returns independent buffers", "[stream][buffer]") {
    auto a = BufferStream::init();
    auto b = BufferStream::init();
    a->writeText("a");
    REQUIRE(b->get_contents().empty());
}

// ── NullStream ────────────────────────────────────────────────────────────────

TEST_CASE("NullStream — accepts every operation and keeps nothing", "[stream][null]") {
    ::std::shared_ptr<Stream> s = NullStream::init();
    REQUIRE_NOTHROW(s->write(bytes("data")));
    REQUIRE_NOTHROW(s->writeLine("line"));
    REQUIRE_NOTHROW(s->flush());
    REQUIRE_NOTHROW(s->close());
}

// ── NetworkStream ─────────────────────────────────────────────────────────────

TEST_CASE("NetworkStream — writes reach the peer of a connected socket", "[stream][network]") {
    int sv[2];
    REQUIRE(::socketpair(AF_UNIX, SOCK_STREAM, 0, sv) == 0);
    auto ns = NetworkStream::fromFd(sv[0]);
    REQUIRE(ns->_fd == sv[0]);
    ns->writeLine("ping");

    char buf[16] = {0};
    ssize_t n = ::read(sv[1], buf, sizeof(buf));
    REQUIRE(n == 5);
    REQUIRE(::std::string(buf, 5) == "ping\n");

    ns->close();
    REQUIRE(ns->_fd == -1);
    // The peer sees EOF once the stream closes its end.
    REQUIRE(::read(sv[1], buf, sizeof(buf)) == 0);
    ::close(sv[1]);
}

// Owner's decision : a stream write that cannot be completed RAISES.
// (These two cases used to pin the opposite: a write after close or to a dead peer did
// nothing, and a stream over fd -1 was "a harmless no-op".)
TEST_CASE("NetworkStream — write to a dead peer raises (and no SIGPIPE); write after close raises", "[stream][network]") {
    int sv[2];
    REQUIRE(::socketpair(AF_UNIX, SOCK_STREAM, 0, sv) == 0);
    auto ns = NetworkStream::fromFd(sv[0]);
    ::close(sv[1]);                              // peer gone: send gets EPIPE
    REQUIRE_THROWS_AS(ns->write(bytes("x")), ::Yeet::Core::Exception);     // MSG_NOSIGNAL: an exception, not SIGPIPE
    ns->close();
    REQUIRE_THROWS_AS(ns->write(bytes("y")), ::Yeet::Core::HandleClosedException);
    REQUIRE_NOTHROW(ns->close());                // close is still idempotent
}

TEST_CASE("NetworkStream — a negative fd is refused at fromFd:", "[stream][network]") {
    REQUIRE_THROWS_AS(NetworkStream::fromFd(-1), ::Yeet::Core::Exception);
}
