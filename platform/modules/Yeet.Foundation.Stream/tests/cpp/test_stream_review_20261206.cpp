// Review of Yeet.Foundation.Stream (W-1, W-2). Each failed before its fix.
// See the  adversarial review, "Stream, Timer, Logging, Reflect, Geometry".
//
//   W-1  FileStream: a NUL in the path opened (and truncated) a different file
//   W-2  NetworkStream: a write was cut short by a signal or a momentarily full socket
//   W-3  stream write failures were silent
#include <catch2/catch_all.hpp>
#include "yeet_foundation_stream.h"

#include <atomic>
#include <chrono>
#include <csignal>
#include <cstdlib>
#include <fcntl.h>
#include <fstream>
#include <pthread.h>
#include <string>
#include <thread>
#include <unistd.h>

using namespace ::Yeet::Foundation::Stream;

namespace {
std::string slurp(const std::string& p) { std::ifstream f(p, std::ios::binary); return std::string((std::istreambuf_iterator<char>(f)), {}); }
void on_usr1(int) {}
}  // namespace

TEST_CASE("W-1: FileStream refuses a path with a NUL byte", "[stream][review-20261206]") {
    char t[] = "/tmp/yeet_stream_review.XXXXXX";
    const std::string dir = ::mkdtemp(t);
    const std::string real = dir + "/app.log";
    { std::ofstream f(real); f << "precious"; }
    const std::string tricky = real + std::string(1, '\0') + ".txt";
    CHECK_THROWS_AS(FileStream::openForWriting(tricky), ::Yeet::Core::FilesystemException);    // was: truncated app.log
    CHECK_THROWS_AS(FileStream::openForAppending(tricky), ::Yeet::Core::FilesystemException);
    CHECK(slurp(real) == "precious");
    ::unlink(real.c_str());
    ::rmdir(dir.c_str());
}

TEST_CASE("W-2: NetworkStream delivers the whole write to a non-blocking socket with a slow reader", "[stream][review-20261206]") {
    int sv[2];
    REQUIRE(::socketpair(AF_UNIX, SOCK_STREAM, 0, sv) == 0);
    REQUIRE(::fcntl(sv[0], F_SETFL, ::fcntl(sv[0], F_GETFL) | O_NONBLOCK) == 0);
    const size_t total = 1 << 20;
    std::atomic<size_t> got{0};
    std::thread reader([&] {
        char buf[65536];
        std::this_thread::sleep_for(std::chrono::milliseconds(80));       // the socket buffer fills first
        for (;;) { ssize_t n = ::read(sv[1], buf, sizeof buf); if (n <= 0) break; got += (size_t)n; }
    });
    auto ns = NetworkStream::fromFd(sv[0]);
    ns->write(::Yeet::Core::YeetBytes(total, 'x'));
    ns->close();
    reader.join();
    CHECK(got.load() == total);                   // was the first socket-buffer's worth (about 200 KiB)
    ::close(sv[1]);
}

TEST_CASE("W-2: NetworkStream delivers the whole write while signals interrupt it", "[stream][review-20261206]") {
    struct sigaction sa{}, old{};
    sa.sa_handler = on_usr1;                      // no SA_RESTART: send() returns EINTR
    REQUIRE(::sigaction(SIGUSR1, &sa, &old) == 0);
    int sv[2];
    REQUIRE(::socketpair(AF_UNIX, SOCK_STREAM, 0, sv) == 0);
    const size_t total = 1 << 20;
    std::atomic<size_t> got{0};
    std::atomic<bool> done{false};
    const pthread_t writer = ::pthread_self();
    std::thread reader([&] {
        char buf[4096];
        for (;;) { ssize_t n = ::read(sv[1], buf, sizeof buf); if (n <= 0) break; got += (size_t)n; std::this_thread::sleep_for(std::chrono::microseconds(100)); }
    });
    std::thread signaller([&] { while (!done.load()) { ::pthread_kill(writer, SIGUSR1); std::this_thread::sleep_for(std::chrono::microseconds(300)); } });
    auto ns = NetworkStream::fromFd(sv[0]);
    ns->write(::Yeet::Core::YeetBytes(total, 'x'));
    done.store(true);
    signaller.join();
    ns->close();
    reader.join();
    CHECK(got.load() == total);                   // was cut off at the first signal
    ::close(sv[1]);
    ::sigaction(SIGUSR1, &old, nullptr);
}

// ── W-3 ─────────────────────────────────────────────────────────────────────────────────

TEST_CASE("W-3: FileStream raises when the data cannot be written", "[stream][review-20261206]") {
    auto s = FileStream::openForWriting("/dev/full");            // every write fails with ENOSPC
    CHECK_THROWS_AS(s->writeText("x"), ::Yeet::Core::FilesystemException);        // was: returned normally
    CHECK_THROWS_AS(s->write(::Yeet::Core::YeetBytes(1 << 16, 'x')), ::Yeet::Core::FilesystemException);
    try { s->writeText("y"); FAIL("expected a FilesystemException"); }
    catch (const ::Yeet::Core::FilesystemException& e) { CHECK(e.path == "/dev/full"); }
    REQUIRE_NOTHROW(s->write(::Yeet::Core::YeetBytes{}));        // nothing to write: nothing to fail
}

TEST_CASE("W-3: FileStream after close raises HandleClosedException; close twice is fine", "[stream][review-20261206]") {
    char t[] = "/tmp/yeet_stream_w3.XXXXXX";
    const std::string dir = ::mkdtemp(t);
    const std::string p = dir + "/f";
    auto s = FileStream::openForWriting(p);
    s->writeText("kept");
    s->close();
    REQUIRE_NOTHROW(s->close());
    CHECK_THROWS_AS(s->writeText("lost"), ::Yeet::Core::HandleClosedException);   // was: did nothing
    CHECK_THROWS_AS(s->flush(), ::Yeet::Core::HandleClosedException);
    CHECK(slurp(p) == "kept");
    // a failed write does not poison the stream: the next one is judged on its own
    auto ok = FileStream::openForAppending(p);
    ok->writeText("+more");
    ok->close();
    CHECK(slurp(p) == "kept+more");
    ::unlink(p.c_str());
    ::rmdir(dir.c_str());
}

TEST_CASE("W-3: NetworkStream raises when the peer has gone, and says how far it got", "[stream][review-20261206]") {
    int sv[2];
    REQUIRE(::socketpair(AF_UNIX, SOCK_STREAM, 0, sv) == 0);
    auto ns = NetworkStream::fromFd(sv[0]);
    ns->writeText("hello");                                       // a live peer: fine
    ::close(sv[1]);
    try { ns->write(::Yeet::Core::YeetBytes(1 << 20, 'x')); FAIL("expected an exception"); }
    catch (const ::Yeet::Core::HandleClosedException&) { FAIL("the stream is open; this is a send failure"); }
    catch (const ::Yeet::Core::Exception& e) { CHECK(std::string(e.what()).find("of 1048576 bytes sent") != std::string::npos); }
    REQUIRE_NOTHROW(ns->write(::Yeet::Core::YeetBytes{}));       // nothing to send
    ns->close();
    CHECK_THROWS_AS(ns->write(::Yeet::Core::YeetBytes{}), ::Yeet::Core::HandleClosedException);   // closed is closed, even for nothing
    CHECK_THROWS_AS(NetworkStream::fromFd(-1), ::Yeet::Core::Exception);
    CHECK_THROWS_AS(NetworkStream::fromFd(-7), ::Yeet::Core::Exception);
}
