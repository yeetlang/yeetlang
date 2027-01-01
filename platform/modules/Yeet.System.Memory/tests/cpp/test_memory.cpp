// test_memory.cpp — MEM-1 mmap-backed MemoryMap.

#include <catch2/catch_all.hpp>
#include "yeet_system_memory.h"
#include "yeet_core.h"

#include <sys/wait.h>
#include <unistd.h>
#include <cstdio>
#include <fstream>
#include <string>

using namespace ::Yeet::Core;
using namespace ::Yeet::System::Memory;

TEST_CASE("shared region: write/read round-trip + bounds", "[mem]") {
    auto m = MemoryMap::createShared(256);
    REQUIRE(m != nullptr);
    REQUIRE(m->get_isValid());
    REQUIRE(m->count() == 256);
    REQUIRE(m->rawFd() >= 0);

    m->setByteAt(0xAB, 10);
    REQUIRE(m->byteAt(10) == 0xAB);

    Bytes b("hello mmap");
    m->writeBytes(b, 32);
    Bytes back = m->readRange(32, (int64_t)b._buf.size());
    REQUIRE(back.toString() == "hello mmap");

    REQUIRE_THROWS_AS(m->byteAt(256), IndexOutOfBoundsException);
    REQUIRE_THROWS_AS(m->setByteAt(1, -1), IndexOutOfBoundsException);
    REQUIRE_THROWS_AS(m->readRange(250, 10), IndexOutOfBoundsException);

    m->close();
    REQUIRE_FALSE(m->get_isValid());
    m->close();   // idempotent
}

TEST_CASE("read-only file map reflects file contents; writes are rejected", "[mem]") {
    const char* path = "/tmp/yeet_mem_ro.bin";
    { std::ofstream f(path, std::ios::binary); f << "ABCDEFGHIJ"; }

    auto m = MemoryMap::mapFile(path);
    REQUIRE(m != nullptr);
    REQUIRE(m->count() == 10);
    REQUIRE(m->byteAt(0) == 'A');
    REQUIRE(m->readRange(4, 3).toString() == "EFG");
    REQUIRE_THROWS_AS(m->setByteAt('x', 0), Exception);   // read-only
    m->close();
    ::remove(path);

    // null-safety follow-up 5: the factories are NonNull<MemoryMap> and throw with the reason
    STATIC_REQUIRE(std::is_same_v<decltype(MemoryMap::mapFile("")), ::Yeet::Core::NonNull<MemoryMap>>);
    REQUIRE_THROWS_WITH(MemoryMap::mapFile("/no/such/file.bin"),
                        Catch::Matchers::ContainsSubstring("cannot open /no/such/file.bin"));
    REQUIRE_THROWS_WITH(MemoryMap::createShared(0), Catch::Matchers::ContainsSubstring("size must be positive"));
    REQUIRE_THROWS_WITH(MemoryMap::fromFd(-1, 16), Catch::Matchers::ContainsSubstring("invalid fd"));
}

TEST_CASE("writable file map persists to disk after sync", "[mem]") {
    const char* path = "/tmp/yeet_mem_rw.bin";
    { std::ofstream f(path, std::ios::binary); f << "0000000000"; }

    auto m = MemoryMap::mapFileWritable(path);
    REQUIRE(m != nullptr);
    Bytes b("WXYZ");
    m->writeBytes(b, 3);
    m->sync();
    m->close();

    std::ifstream f(path, std::ios::binary);
    std::string disk((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
    REQUIRE(disk == "000WXYZ000");
    ::remove(path);
}

TEST_CASE("shared memory is visible across a fork via fromFd", "[mem]") {
    auto parent = MemoryMap::createShared(4096);
    REQUIRE(parent != nullptr);
    int fd = (int)parent->rawFd();

    // Parent stamps a marker before forking.
    parent->setByteAt(0x11, 0);

    pid_t pid = fork();
    REQUIRE(pid >= 0);
    if (pid == 0) {
        // Child: map the *same* memfd independently (the fd is inherited across
        // fork, mirroring an fd received over a Unix socket). Shared pages, so
        // the parent's marker is visible; reply by stamping another byte.
        auto child = MemoryMap::fromFd(fd, 4096);
        bool ok = child && child->byteAt(0) == 0x11;
        child->setByteAt(ok ? 0x22 : 0xEE, 1);
        child->close();
        _exit(0);
    }
    int status = 0;
    waitpid(pid, &status, 0);
    REQUIRE(parent->byteAt(1) == 0x22);   // saw the child's write through shared pages
    parent->close();
}
