// test_fs_durable.cpp — FS-7: temp files (mkstemp/mkdtemp), fsync-by-path, and
// crash-safe atomic writes (temp + fsync + rename + dir fsync). Pure libc.

#include <catch2/catch_all.hpp>
#include "yeet_foundation_os.h"
#include <string>
#include <cstdio>
#include <sys/stat.h>   // umask
#include <unistd.h>     // rmdir

using namespace ::Yeet::Core;
using namespace ::Yeet::Foundation::OS;

TEST_CASE("FS-7 makeTemp creates an empty 0600 file", "[fs][temp]") {
    auto p = File::makeTemp();
    REQUIRE(File::exists(p));
    auto info = File::stat(p);
    REQUIRE(info.isFile());
    REQUIRE(info.size() == 0);
    REQUIRE(info.mode() == 0600);
    File::delete_file(p);
}

TEST_CASE("FS-7 makeTempDir creates a directory", "[fs][temp]") {
    auto d = File::makeTempDir();
    REQUIRE(File::exists(d));
    REQUIRE(File::stat(d).isDirectory());
    ::rmdir(d.c_str());
}

TEST_CASE("FS-7 fsyncPath flushes a file and a directory", "[fs][fsync]") {
    auto d = File::makeTempDir();
    auto p = d + "/data";
    File::write_toFile("durable", p);
    REQUIRE_NOTHROW(File::fsyncPath(p));        // file
    REQUIRE_NOTHROW(File::fsyncPath(d));        // directory
    REQUIRE_THROWS_AS(File::fsyncPath(d + "/missing"), FilesystemException);
    File::delete_file(p);
    ::rmdir(d.c_str());
}

TEST_CASE("FS-7 atomic text write replaces content and leaves no temp turds", "[fs][atomic]") {
    auto d = File::makeTempDir();
    auto p = d + "/config.txt";
    File::write_toFileAtomically("first version", p);
    REQUIRE(File::readAll(p) == "first version");
    File::write_toFileAtomically("second version, longer", p);
    REQUIRE(File::readAll(p) == "second version, longer");

    auto entries = File::list(d);               // only the target — no .yeet_atomic_* left behind
    REQUIRE(entries.size() == 1);
    REQUIRE(entries[0] == "config.txt");

    File::delete_file(p);
    ::rmdir(d.c_str());
}

TEST_CASE("FS-7 atomic bytes write round-trips binary content", "[fs][atomic]") {
    auto d = File::makeTempDir();
    auto p = d + "/blob.bin";
    unsigned char raw[] = {0x00, 0x01, 0xFF, 0x00, 0x42, 0x00};
    Bytes b(reinterpret_cast<const char*>(raw), sizeof(raw));
    File::writeBytes_toFileAtomically(b, p);
    auto back = File::readAll(p);                // std::string holds embedded nulls by length
    REQUIRE(back.size() == static_cast<size_t>(b.count()));
    REQUIRE(::std::string(b._buf.begin(), b._buf.end()) == back);
    File::delete_file(p);
    ::rmdir(d.c_str());
}

TEST_CASE("FS-7 atomic write relaxes mode off mkstemp's 0600", "[fs][atomic]") {
    // With the usual 022 umask this lands at 0644; in any case it must not stay
    // locked at 0600, i.e. group/other gain read.
    ::mode_t um = ::umask(022); ::umask(um);     // probe without disturbing
    if ((0666 & ~um) != 0600) {                  // only meaningful when umask permits it
        auto p = File::makeTemp(); File::delete_file(p);
        File::write_toFileAtomically("x", p);
        REQUIRE((File::stat(p).mode() & 0044) != 0);
        File::delete_file(p);
    }
}

TEST_CASE("FS-7 atomic rewrite keeps an existing file's mode", "[fs][atomic]") {
    // Adversarial : a file written 0600 (a secret) and then
    // rewritten atomically must come back 0600, not widened to 0666 & ~umask — the
    // same as a plain truncating write of the same inode would leave it.
    auto p = File::makeTemp();                   // mkstemp: 0600
    ::chmod(p.c_str(), 0600);
    File::write_toFileAtomically("secret", p);
    REQUIRE((File::stat(p).mode() & 0777) == 0600);
    REQUIRE(File::readAll(p) == "secret");
    // And a tighter-than-default mode that is not 0600 is kept bit-for-bit too.
    ::chmod(p.c_str(), 0640);
    File::write_toFileAtomically("secret2", p);
    REQUIRE((File::stat(p).mode() & 0777) == 0640);
    File::delete_file(p);
}
