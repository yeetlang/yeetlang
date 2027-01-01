// Review of Yeet.System.Memory (R-1 … R-6). One test per finding; each failed
// before its fix. See the  adversarial review, "Memory, FFI and Value".
//
//   R-1  a NUL in the path mapped a different file from the one named
//   R-2  mapFile: on a named pipe waited for ever; non-files were refused only by accident
//   R-3  whoever holds a shared region's fd could shrink it: the next access was a SIGBUS
//   R-4  the descriptors were not close-on-exec
//   R-5  setByte:at: masked its value instead of raising
//   R-6  sync dropped msync's result (covered by the probe: needs a failing device)
#include <catch2/catch_all.hpp>
#include "yeet_system_memory.h"

#include <cerrno>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <fcntl.h>
#include <string>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

using ::Yeet::System::Memory::MemoryMap;

namespace {
struct Dir {
    std::string path;
    Dir() { char t[] = "/tmp/yeet_mem_review.XXXXXX"; path = ::mkdtemp(t); }
    ~Dir() { std::string cmd = "rm -r '" + path + "'"; (void)!::system(cmd.c_str()); }
    std::string file(const std::string& name, const std::string& body) const {
        std::string p = path + "/" + name;
        int fd = ::open(p.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0644);
        (void)!::write(fd, body.data(), body.size());
        ::close(fd);
        return p;
    }
};
}  // namespace

TEST_CASE("R-1: a path with a NUL byte is refused", "[mem][review-20261206]") {
    Dir d;
    const std::string real = d.file("real", "real file contents");
    d.file("real.secret", "SECRET");
    const std::string tricky = real + std::string(1, '\0') + ".secret";
    CHECK_THROWS_AS(MemoryMap::mapFile(tricky), ::Yeet::Core::Exception);          // was: mapped "real"
    CHECK_THROWS_AS(MemoryMap::mapFileWritable(tricky), ::Yeet::Core::Exception);
    CHECK(MemoryMap::mapFile(real)->count() == 18);
}

TEST_CASE("R-2: only a regular file is mapped; a named pipe does not hang", "[mem][review-20261206]") {
    Dir d;
    const std::string fifo = d.path + "/fifo";
    REQUIRE(::mkfifo(fifo.c_str(), 0644) == 0);
    const auto t0 = std::chrono::steady_clock::now();
    CHECK_THROWS_WITH(MemoryMap::mapFile(fifo), Catch::Matchers::ContainsSubstring("not a regular file"));   // was: waits for a writer for ever
    CHECK(std::chrono::steady_clock::now() - t0 < std::chrono::seconds(2));
    CHECK_THROWS_WITH(MemoryMap::mapFileWritable(fifo), Catch::Matchers::ContainsSubstring("not a regular file"));
    CHECK_THROWS_WITH(MemoryMap::mapFile(d.path), Catch::Matchers::ContainsSubstring("not a regular file"));
    CHECK_THROWS_WITH(MemoryMap::mapFile("/dev/null"), Catch::Matchers::ContainsSubstring("not a regular file"));
    CHECK_THROWS_AS(MemoryMap::mapFile(d.path + "/absent"), ::Yeet::Core::Exception);
    const std::string empty = d.file("empty", "");
    CHECK_THROWS_WITH(MemoryMap::mapFile(empty), Catch::Matchers::ContainsSubstring("is empty"));
}

TEST_CASE("R-3: a shared region cannot be shrunk by whoever holds its fd", "[mem][review-20261206]") {
    auto m = MemoryMap::createShared(1 << 16);
    m->setByteAt(7, 0);
    CHECK(m->get_isShrinkProof());
    int peer = ::dup((int)m->rawFd());            // what the other end of the socket would hold
    REQUIRE(peer >= 0);
    errno = 0;
    CHECK(::ftruncate(peer, 0) != 0);             // was 0 — and the next line a SIGBUS
    CHECK(errno == EPERM);
    CHECK(m->byteAt(0) == 7);
    CHECK(m->byteAt((1 << 16) - 1) == 0);
    // growing is not sealed off, and the region still reads and writes
    CHECK(::ftruncate(peer, 1 << 17) == 0);
    m->setByteAt(9, 100);
    CHECK(m->byteAt(100) == 9);
    ::close(peer);
}

TEST_CASE("R-3: fromFd: seals a region that accepts seals, and says when it could not", "[mem][review-20261206]") {
    SECTION("a region from createShared") {
        auto a = MemoryMap::createShared(4096);
        auto b = MemoryMap::fromFd(a->rawFd(), 4096);
        CHECK(b->get_isShrinkProof());
    }
    SECTION("a sealable region made elsewhere, not yet sealed") {
        int fd = ::memfd_create("peer", MFD_ALLOW_SEALING);
        REQUIRE(fd >= 0);
        REQUIRE(::ftruncate(fd, 4096) == 0);
        auto b = MemoryMap::fromFd(fd, 4096);
        CHECK(b->get_isShrinkProof());            // sealed on the way in
        CHECK(::ftruncate(fd, 0) != 0);
        CHECK(b->byteAt(0) == 0);
        b->close();
        ::close(fd);
    }
    SECTION("a region that does not accept seals is mapped, and reported") {
        int fd = ::memfd_create("peer", 0);
        REQUIRE(fd >= 0);
        REQUIRE(::ftruncate(fd, 4096) == 0);
        auto b = MemoryMap::fromFd(fd, 4096);
        CHECK_FALSE(b->get_isShrinkProof());
        b->close();
        ::close(fd);
    }
    SECTION("a file is never shrink-proof") {
        Dir d;
        auto f = MemoryMap::mapFile(d.file("f", "abc"));
        CHECK_FALSE(f->get_isShrinkProof());
        f->close();
        CHECK_FALSE(f->get_isShrinkProof());      // closed: no object behind it
    }
}

TEST_CASE("R-4: the descriptors are close-on-exec", "[mem][review-20261206]") {
    Dir d;
    auto shared = MemoryMap::createShared(4096);
    CHECK((::fcntl((int)shared->rawFd(), F_GETFD) & FD_CLOEXEC) != 0);             // was 0
    auto ro = MemoryMap::mapFile(d.file("a", "abc"));
    CHECK((::fcntl((int)ro->rawFd(), F_GETFD) & FD_CLOEXEC) != 0);
    auto rw = MemoryMap::mapFileWritable(d.file("b", "abc"));
    CHECK((::fcntl((int)rw->rawFd(), F_GETFD) & FD_CLOEXEC) != 0);
}

TEST_CASE("R-5: setByte:at: raises for a value outside 0..255", "[mem][review-20261206]") {
    auto m = MemoryMap::createShared(16);
    m->setByteAt(200, 0);
    CHECK_THROWS_AS(m->setByteAt(300, 0), ::Yeet::Core::Exception);                // was: stored 44
    CHECK_THROWS_AS(m->setByteAt(-1, 0), ::Yeet::Core::Exception);                 // was: stored 255
    CHECK_THROWS_AS(m->setByteAt(256, 0), ::Yeet::Core::Exception);
    CHECK(m->byteAt(0) == 200);
    m->setByteAt(0, 1); m->setByteAt(255, 2);
    CHECK(m->byteAt(1) == 0);
    CHECK(m->byteAt(2) == 255);
}

TEST_CASE("R-6: sync on a healthy mapping still returns", "[mem][review-20261206]") {
    Dir d;
    const std::string p = d.file("w", "0123456789");
    auto m = MemoryMap::mapFileWritable(p);
    m->setByteAt('X', 0);
    REQUIRE_NOTHROW(m->sync());
    auto ro = MemoryMap::mapFile(p);
    REQUIRE_NOTHROW(ro->sync());                  // read-only: nothing to write back
    CHECK(ro->byteAt(0) == 'X');
    m->close();
    REQUIRE_NOTHROW(m->sync());                   // closed: nothing to write back
}
