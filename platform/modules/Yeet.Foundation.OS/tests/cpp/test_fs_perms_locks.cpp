// test_fs_perms_locks.cpp — FS-4 (chmod/chown/symlink/readlink/hardlink) and
// FS-5 (flock advisory locks). Pure libc over the os module.

#include <catch2/catch_all.hpp>
#include "yeet_foundation_os.h"
#include <unistd.h>
#include <string>
#include <cstdio>

using namespace ::Yeet::Core;
using namespace ::Yeet::Foundation::OS;

static ::std::string tmp(const char* name) {
    return ::std::string("/tmp/yeet_fs45_") + name + "_" + ::std::to_string(::getpid());
}
static void put(const ::std::string& p, const ::std::string& s) {
    File::write_toFile(s, p);
}

TEST_CASE("FS-4 chmod sets permission bits", "[fs][chmod]") {
    auto p = tmp("mode");
    put(p, "x");
    File::setMode(p, 0600);
    REQUIRE(File::stat(p).mode() == 0600);
    File::setMode(p, 0644);
    REQUIRE(File::stat(p).mode() == 0644);
    File::setMode(p, 0755);
    REQUIRE(File::stat(p).mode() == 0755);
    File::delete_file(p);
}

TEST_CASE("FS-4 chmod on a missing path throws", "[fs][chmod]") {
    REQUIRE_THROWS_AS(File::setMode("/tmp/yeet_fs45_nope_does_not_exist", 0644), FilesystemException);
}

TEST_CASE("FS-4 chown to the current owner succeeds (no-op change)", "[fs][chown]") {
    auto p = tmp("own");
    put(p, "x");
    REQUIRE_NOTHROW(File::setOwner(p, (int64_t)::geteuid(), (int64_t)::getegid()));
    REQUIRE_NOTHROW(File::setOwner(p, -1, -1));   // -1 == leave unchanged
    File::delete_file(p);
}

TEST_CASE("FS-4 symlink + readlink round-trip", "[fs][symlink]") {
    auto target = tmp("sym_target");
    auto link   = tmp("sym_link");
    put(target, "hello");
    ::remove(link.c_str());
    File::createSymlink(target, link);
    REQUIRE(File::readSymlink(link) == target);
    REQUIRE(File::lstat(link).isSymlink());        // the link itself
    REQUIRE_FALSE(File::stat(link).isSymlink());   // stat follows it -> regular file
    REQUIRE(File::readAll(link) == "hello");       // reading through the link
    ::remove(link.c_str());
    File::delete_file(target);
}

TEST_CASE("FS-4 hardlink shares inode and content", "[fs][hardlink]") {
    auto target = tmp("hard_target");
    auto link   = tmp("hard_link");
    put(target, "shared");
    ::remove(link.c_str());
    File::createHardlink(target, link);
    REQUIRE(File::stat(link).inode() == File::stat(target).inode());
    REQUIRE(File::readAll(link) == "shared");
    File::delete_file(link);
    File::delete_file(target);
}

TEST_CASE("FS-5 exclusive lock blocks a second acquirer until released", "[fs][lock]") {
    auto p = tmp("lock_ex");
    auto a = FileLock::lockExclusive(p);
    REQUIRE(a != nullptr);
    REQUIRE(a->isHeld());
    REQUIRE(a->get_path() == p);

    auto b = FileLock::tryLockExclusive(p);          // different fd -> contended
    REQUIRE(b == nullptr);

    a->release();
    REQUIRE_FALSE(a->isHeld());

    auto c = FileLock::tryLockExclusive(p);          // now free
    REQUIRE(c != nullptr);
    c->release();
    ::remove(p.c_str());
}

TEST_CASE("FS-5 shared locks coexist but block an exclusive", "[fs][lock]") {
    auto p = tmp("lock_sh");
    auto s1 = FileLock::lockShared(p);
    auto s2 = FileLock::tryLockShared(p);            // shared + shared -> ok
    REQUIRE(s1 != nullptr);
    REQUIRE(s2 != nullptr);
    auto x = FileLock::tryLockExclusive(p);          // exclusive while shared held -> contended
    REQUIRE(x == nullptr);
    s1->release();
    s2->release();
    ::remove(p.c_str());
}

TEST_CASE("FS-5 release is idempotent and auto-releases on destruction", "[fs][lock]") {
    auto p = tmp("lock_auto");
    {
        auto a = FileLock::lockExclusive(p);
        a->release();
        a->release();                                // idempotent, no crash
    }
    auto b = FileLock::tryLockExclusive(p);          // prior scope released on destruction too
    REQUIRE(b != nullptr);
    b->release();
    ::remove(p.c_str());
}
