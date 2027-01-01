// test_os_binary.cpp — C++ unit tests for the binary File surface (FS-1)
//
// Covers the four new selectors on File:
//   readAllBytes, readBytes:, writeBytes:, appendBytes:
//
// Key watch points from the handoff doc:
//   - Byte-exact round-trip including embedded 0x00 and high 0xFF bytes.
//   - readBytes: chunked across EOF; empty Bytes at EOF (does NOT throw).
//   - readBytes:0 -> empty, no syscall. n < 0 -> throws.
//   - Empty file -> readAllBytes returns length-0 Bytes.
//   - Real I/O errors throw the existing File exception type (FilesystemException).

#include <catch2/catch_all.hpp>
#include "yeet_foundation_os.h"

#include <string>
#include <cstdio>

using namespace ::Yeet::Core;
using namespace ::Yeet::Foundation::OS;

namespace {

// A 4-byte payload that includes a NUL and a high byte: A \0 0xFF Z
Bytes makePayload() {
    ::std::string raw;
    raw.push_back('A');
    raw.push_back('\0');
    raw.push_back(static_cast<char>(0xFF));
    raw.push_back('Z');
    return Bytes(raw.data(), raw.size());
}

// Unique-ish temp path per test; removed on scope exit.
struct TempFile {
    ::std::string path;
    explicit TempFile(const char* tag)
        : path(::std::string("/tmp/yeet_fs1_") + tag + ".bin") { ::std::remove(path.c_str()); }
    ~TempFile() { ::std::remove(path.c_str()); }
};

}  // namespace

TEST_CASE("File binary — write then readAllBytes round-trips byte-exact", "[os][binary]") {
    TempFile tf("roundtrip");
    Bytes payload = makePayload();

    auto w = File::openForWriting(tf.path);
    w->writeBytes(payload);
    w->close();

    auto r = File::open(tf.path);
    Bytes all = r->readAllBytes();
    r->close();

    REQUIRE(all.count() == 4);
    REQUIRE(all.byteAt(0) == 'A');
    REQUIRE(all.byteAt(1) == 0);       // embedded NUL preserved
    REQUIRE(all.byteAt(2) == 0xFF);    // high byte preserved
    REQUIRE(all.byteAt(3) == 'Z');
}

TEST_CASE("File binary — readAllBytes a second time at EOF returns empty (no throw)", "[os][binary]") {
    TempFile tf("eof_all");
    auto w = File::openForWriting(tf.path);
    w->writeBytes(makePayload());
    w->close();

    auto r = File::open(tf.path);
    Bytes first = r->readAllBytes();
    REQUIRE(first.count() == 4);
    Bytes second = r->readAllBytes();  // already at EOF
    REQUIRE(second.count() == 0);
    r->close();
}

TEST_CASE("File binary — readBytes: chunked across EOF", "[os][binary]") {
    TempFile tf("chunked");
    auto w = File::openForWriting(tf.path);
    w->writeBytes(makePayload());      // 4 bytes
    w->close();

    auto r = File::open(tf.path);
    Bytes c1 = r->readBytes(3);
    REQUIRE(c1.count() == 3);
    REQUIRE(c1.byteAt(0) == 'A');
    REQUIRE(c1.byteAt(1) == 0);
    REQUIRE(c1.byteAt(2) == 0xFF);

    Bytes c2 = r->readBytes(3);        // only 1 byte left
    REQUIRE(c2.count() == 1);
    REQUIRE(c2.byteAt(0) == 'Z');

    Bytes c3 = r->readBytes(3);        // EOF -> empty, no throw
    REQUIRE(c3.count() == 0);
    r->close();
}

TEST_CASE("File binary — readBytes:0 returns empty", "[os][binary]") {
    TempFile tf("zero");
    auto w = File::openForWriting(tf.path);
    w->writeBytes(makePayload());
    w->close();

    auto r = File::open(tf.path);
    Bytes z = r->readBytes(0);
    REQUIRE(z.count() == 0);
    // The offset must not have moved: a following read still sees all 4 bytes.
    Bytes rest = r->readAllBytes();
    REQUIRE(rest.count() == 4);
    r->close();
}

TEST_CASE("File binary — readBytes: negative count throws FilesystemException", "[os][binary]") {
    TempFile tf("neg");
    auto w = File::openForWriting(tf.path);
    w->writeBytes(makePayload());
    w->close();

    auto r = File::open(tf.path);
    REQUIRE_THROWS_AS(r->readBytes(-1), FilesystemException);
    r->close();
}

TEST_CASE("File binary — empty file reads back as length-0 Bytes", "[os][binary]") {
    TempFile tf("empty");
    auto w = File::openForWriting(tf.path);  // truncates/creates
    w->close();

    auto r = File::open(tf.path);
    REQUIRE(r->readAllBytes().count() == 0);
    REQUIRE(r->readBytes(16).count() == 0);
    r->close();
}

TEST_CASE("File binary — appendBytes appends at end", "[os][binary]") {
    TempFile tf("append");
    Bytes payload = makePayload();

    auto w = File::openForWriting(tf.path);
    w->writeBytes(payload);
    w->close();

    auto a = File::openForAppending(tf.path);
    a->appendBytes(payload);
    a->close();

    auto r = File::open(tf.path);
    Bytes all = r->readAllBytes();
    r->close();

    REQUIRE(all.count() == 8);
    REQUIRE(all.byteAt(0) == 'A');
    REQUIRE(all.byteAt(2) == 0xFF);
    REQUIRE(all.byteAt(4) == 'A');   // second copy begins here
    REQUIRE(all.byteAt(6) == 0xFF);
}

TEST_CASE("File binary — writeBytes of empty Bytes is a no-op", "[os][binary]") {
    TempFile tf("emptywrite");
    auto w = File::openForWriting(tf.path);
    w->writeBytes(Bytes());          // nothing
    w->close();

    auto r = File::open(tf.path);
    REQUIRE(r->readAllBytes().count() == 0);
    r->close();
}

// ── Flush regression (handoff: File.write buffered until close) ───────────────
// These deliberately do NOT call close() before reading back. They reproduce the
// original symptom: a same-run reader saw stale/empty contents because the write
// was still sitting in the stream buffer. write/writeLine/writeBytes now flush,
// so the data must be durable the instant the call returns.

TEST_CASE("File text — write is durable without close (static readAll same run)", "[os][flush]") {
    TempFile tf("flush_write");
    auto w = File::openForWriting(tf.path);
    w->write("hello");
    // no close()
    REQUIRE(File::readAll(tf.path) == "hello");
}

TEST_CASE("File text — writeLine is durable without close", "[os][flush]") {
    TempFile tf("flush_writeline");
    auto w = File::openForWriting(tf.path);
    w->writeLine("line1");
    w->writeLine("line2");
    // no close()
    REQUIRE(File::readAll(tf.path) == "line1\nline2\n");
}

TEST_CASE("File binary — writeBytes is durable without close", "[os][flush]") {
    TempFile tf("flush_writebytes");
    auto w = File::openForWriting(tf.path);
    w->writeBytes(makePayload());    // 4 bytes incl. NUL + 0xFF
    // no close()

    auto r = File::open(tf.path);
    Bytes all = r->readAllBytes();
    r->close();
    REQUIRE(all.count() == 4);
    REQUIRE(all.byteAt(1) == 0);
    REQUIRE(all.byteAt(2) == 0xFF);
}

TEST_CASE("File text — second write is visible immediately (no stale read)", "[os][flush]") {
    TempFile tf("flush_overwrite");
    auto w = File::openForWriting(tf.path);
    w->write("first");
    REQUIRE(File::readAll(tf.path) == "first");
    w->write("-second");
    // no close()
    REQUIRE(File::readAll(tf.path) == "first-second");
}

// ── File::modifiedTime is a Unix timestamp (agrees with stat) ─────────────────

#include <sys/stat.h>

TEST_CASE("File::modifiedTime — matches POSIX stat st_mtime", "[os]") {
    const std::string p = "/tmp/yeet_cpp_mtime_match.txt";
    File::write_toFile("x", p);
    struct ::stat st;
    REQUIRE(::stat(p.c_str(), &st) == 0);
    REQUIRE(File::modifiedTime(p) == static_cast<int64_t>(st.st_mtime));
    REQUIRE(File::modifiedTime(p) > 1600000000);   // after 2020, not ~1822
    std::remove(p.c_str());
    REQUIRE(File::modifiedTime(p) == 0);           // missing file -> 0
}

// ── APIs that report the same fact agree (oracle: POSIX stat) ─────────────────
// Part 1 of the v0.100.273 handoff: [File modifiedTime:] and [File stat:] both
// reported mtime, from different clocks, and the only test asserted `> 0`. Each
// overlapping accessor is checked against the others and against ::stat itself,
// for a file, a directory and a missing path.

TEST_CASE("File/OS/FileInfo — overlapping accessors agree with stat", "[os]") {
    const std::string p = "/tmp/yeet_cpp_agree.txt";
    File::write_toFile("hello", p);
    struct ::stat st;
    REQUIRE(::stat(p.c_str(), &st) == 0);
    FileInfo fi = File::stat(p);

    REQUIRE(File::exists(p));
    REQUIRE(fi.size() == static_cast<int64_t>(st.st_size));
    REQUIRE(OS::fileSize(p) == fi.size());
    REQUIRE(fi.modifiedTime() == static_cast<int64_t>(st.st_mtime));
    REQUIRE(File::modifiedTime(p) == fi.modifiedTime());
    REQUIRE(fi.isFile());
    REQUIRE_FALSE(fi.isDirectory());
    REQUIRE(OS::isDirectory(p) == fi.isDirectory());
    std::remove(p.c_str());
}

TEST_CASE("File/OS/FileInfo — a directory agrees too", "[os]") {
    const std::string d = "/tmp/yeet_cpp_agree_dir";
    OS::mkdir(d);
    FileInfo fi = File::stat(d);
    REQUIRE(File::exists(d));
    REQUIRE(fi.isDirectory());
    REQUIRE(OS::isDirectory(d));
    REQUIRE(File::modifiedTime(d) == fi.modifiedTime());
    ::rmdir(d.c_str());
}

TEST_CASE("File/OS — a missing path is missing everywhere", "[os]") {
    const std::string p = "/tmp/yeet_cpp_agree_missing_zz";
    std::remove(p.c_str());
    REQUIRE_FALSE(File::exists(p));
    REQUIRE(File::modifiedTime(p) == 0);
    REQUIRE_FALSE(OS::isDirectory(p));
    REQUIRE_THROWS(File::stat(p));
    REQUIRE_THROWS(OS::fileSize(p));
}
