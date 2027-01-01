// test_bytes.cpp — C++ unit tests for the Bytes class (yeet_core.h; Core's since imports step 3-8a)
//
// Key watch point from handoff doc:
//   Bytes(const char*, size_t) must handle embedded null bytes correctly.
//   Bytes("hello\x00world", 11) must yield an 11-byte buffer, not 5.

#include <catch2/catch_all.hpp>
#include "yeet_core.h"

using namespace ::Yeet::Core;

// ── construction ──────────────────────────────────────────────────────────────

TEST_CASE("Bytes — default construction is empty", "[bytes]") {
    Bytes b;
    REQUIRE(b.count() == 0);
    REQUIRE(b.isEmpty());
    REQUIRE(b.get_length() == 0);
}

TEST_CASE("Bytes — size constructor creates zero-filled buffer", "[bytes]") {
    Bytes b(8);
    REQUIRE(b.count() == 8);
    REQUIRE_FALSE(b.isEmpty());
    for (int64_t i = 0; i < 8; ++i)
        REQUIRE(b.byteAt(i) == 0);
}

TEST_CASE("Bytes — string constructor copies all bytes", "[bytes]") {
    Bytes b(std::string("hello"));
    REQUIRE(b.count() == 5);
    REQUIRE(b.byteAt(0) == 'h');
    REQUIRE(b.byteAt(4) == 'o');
}

TEST_CASE("Bytes — (char*, size_t) constructor is null-byte safe", "[bytes]") {
    // KEY: must yield 11 bytes, not 5 — C-string truncation at \0 must not happen
    const char data[] = "hello\x00world";
    Bytes b(data, 11);
    REQUIRE(b.count() == 11);
    REQUIRE(b.byteAt(0) == 'h');
    REQUIRE(b.byteAt(5) == 0x00);  // the embedded null
    REQUIRE(b.byteAt(6) == 'w');
    REQUIRE(b.byteAt(10) == 'd');
}

TEST_CASE("Bytes — string constructor with embedded null truncates at null", "[bytes]") {
    // std::string("hello\x00world") in string form carries the null —
    // but constructing from std::string preserves it (begin/end iteration).
    std::string s("hello\x00world", 11);  // explicit length
    Bytes b(s);
    REQUIRE(b.count() == 11);
    REQUIRE(b.byteAt(5) == 0x00);
}

// ── byteAt / setByte ──────────────────────────────────────────────────────────

TEST_CASE("Bytes — byteAt and setByte", "[bytes]") {
    Bytes b(4);
    b.setByte(0xFF, 0);
    b.setByte(0x42, 3);

    REQUIRE(b.byteAt(0) == 0xFF);
    REQUIRE(b.byteAt(1) == 0x00);
    REQUIRE(b.byteAt(3) == 0x42);
}

TEST_CASE("Bytes — byteAt out of bounds throws", "[bytes]") {
    Bytes b(2);
    REQUIRE_THROWS(b.byteAt(2));
    REQUIRE_THROWS(b.byteAt(-1));
}

// ── append ────────────────────────────────────────────────────────────────────

TEST_CASE("Bytes — appendByte", "[bytes]") {
    Bytes b;
    b.appendByte(0x41);
    b.appendByte(0x42);

    REQUIRE(b.count() == 2);
    REQUIRE(b.byteAt(0) == 0x41);
    REQUIRE(b.byteAt(1) == 0x42);
}

TEST_CASE("Bytes — appendString", "[bytes]") {
    Bytes b;
    b.appendString("ABC");
    REQUIRE(b.count() == 3);
    REQUIRE(b.byteAt(0) == 'A');
    REQUIRE(b.byteAt(2) == 'C');
}

TEST_CASE("Bytes — appendCString appends null terminator", "[bytes]") {
    Bytes b;
    b.appendCString("hi");
    REQUIRE(b.count() == 3);          // 'h' 'i' '\0'
    REQUIRE(b.byteAt(2) == 0x00);
}

TEST_CASE("Bytes — appendBytes concatenates buffers", "[bytes]") {
    Bytes a, b;
    a.appendByte(1);
    a.appendByte(2);
    b.appendByte(3);
    b.appendByte(4);
    a.appendBytes(b);

    REQUIRE(a.count() == 4);
    REQUIRE(a.byteAt(2) == 3);
    REQUIRE(a.byteAt(3) == 4);
}

// ── multi-byte int read/write (little-endian) ─────────────────────────────────

TEST_CASE("Bytes — appendInt16 / int16At little-endian", "[bytes]") {
    Bytes b;
    b.appendInt16(0x0102);
    REQUIRE(b.count() == 2);
    REQUIRE(b.byteAt(0) == 0x02);  // low byte first
    REQUIRE(b.byteAt(1) == 0x01);
    REQUIRE(b.int16At(0) == 0x0102);
}

TEST_CASE("Bytes — appendSInt16 / sInt16At signed round-trip (S16 PCM)", "[bytes]") {
    Bytes b;
    b.appendSInt16(-1);                 // 0xFFFF little-endian
    b.appendSInt16(-32768);             // min
    b.appendSInt16(32767);              // max
    b.appendSInt16(0);
    REQUIRE(b.count() == 8);
    REQUIRE(b.byteAt(0) == 0xFF);
    REQUIRE(b.byteAt(1) == 0xFF);
    REQUIRE(b.sInt16At(0) == -1);
    REQUIRE(b.sInt16At(2) == -32768);
    REQUIRE(b.sInt16At(4) == 32767);
    REQUIRE(b.sInt16At(6) == 0);
    // sInt16At sign-extends where the unsigned int16At does not
    REQUIRE(b.int16At(0) == 0xFFFF);
    REQUIRE(b.sInt16At(0) == -1);
    REQUIRE_THROWS_AS(b.appendSInt16(32768), Exception);
    REQUIRE_THROWS_AS(b.appendSInt16(-32769), Exception);
    REQUIRE_NOTHROW(b.appendSInt16(-32768));
}

TEST_CASE("Bytes — appendInt32 / int32At little-endian", "[bytes]") {
    Bytes b;
    b.appendInt32(0x01020304);
    REQUIRE(b.count() == 4);
    REQUIRE(b.byteAt(0) == 0x04);
    REQUIRE(b.byteAt(3) == 0x01);
    REQUIRE(b.int32At(0) == 0x01020304);
}

TEST_CASE("Bytes — int24At little-endian", "[bytes]") {
    Bytes b;
    b.appendByte(0x01);
    b.appendByte(0x02);
    b.appendByte(0x03);
    REQUIRE(b.int24At(0) == (0x01 | (0x02 << 8) | (0x03 << 16)));
}

// ── slice ─────────────────────────────────────────────────────────────────────

TEST_CASE("Bytes — slice extracts sub-range", "[bytes]") {
    Bytes b;
    for (int64_t i = 0; i < 8; ++i) b.appendByte(static_cast<int64_t>(i));

    Bytes s = b.slice(2, 4);
    REQUIRE(s.count() == 4);
    REQUIRE(s.byteAt(0) == 2);
    REQUIRE(s.byteAt(3) == 5);
}

// (Former "slice clamped to buffer end" removed in P2-14: slice no longer clamps — it
// validates its range and throws. The new contract is covered by "Bytes — slice validates
// its range instead of clamping" below.)

// ── cStringAt ─────────────────────────────────────────────────────────────────

TEST_CASE("Bytes — cStringAt reads until null", "[bytes]") {
    Bytes b;
    b.appendCString("hello");       // appends "hello\0"
    b.appendCString("world");

    REQUIRE(b.cStringAt(0) == "hello");
    REQUIRE(b.cStringAt(6) == "world");
}

// ── toString round-trip ───────────────────────────────────────────────────────

TEST_CASE("Bytes — toString recovers original string bytes", "[bytes]") {
    std::string original = "hello world";
    Bytes b(original);
    REQUIRE(b.toString() == original);
}

// ── xorWith ───────────────────────────────────────────────────────────────────

TEST_CASE("Bytes — xorWith applies XOR element-wise up to shorter length", "[bytes]") {
    Bytes a, b;
    a.appendByte(0xFF); a.appendByte(0xAA); a.appendByte(0x0F);
    b.appendByte(0xFF); b.appendByte(0x55);  // only 2 bytes

    Bytes result = a.xorWith(b);
    REQUIRE(result.count() == 2);
    REQUIRE(result.byteAt(0) == 0x00);   // FF ^ FF
    REQUIRE(result.byteAt(1) == 0xFF);   // AA ^ 55
}

TEST_CASE("Bytes — xorWith self gives all zeros", "[bytes]") {
    Bytes a;
    a.appendByte(0x42); a.appendByte(0xAB);
    Bytes result = a.xorWith(a);
    REQUIRE(result.byteAt(0) == 0x00);
    REQUIRE(result.byteAt(1) == 0x00);
}

// ── appendLenenc ──────────────────────────────────────────────────────────────

TEST_CASE("Bytes — appendLenenc one-byte encoding for small values", "[bytes]") {
    Bytes b;
    b.appendLenenc(0);
    b.appendLenenc(250);
    REQUIRE(b.count() == 2);
    REQUIRE(b.byteAt(0) == 0);
    REQUIRE(b.byteAt(1) == 250);
}

TEST_CASE("Bytes — appendLenenc two-byte encoding for values 251-65535", "[bytes]") {
    Bytes b;
    b.appendLenenc(1000);
    // Should start with 0xFC marker
    REQUIRE(b.byteAt(0) == 0xFC);
    REQUIRE(b.count() == 3);  // 1 marker + 2 bytes
}

// ── console byte I/O (Core's since imports step 3-8a) ────────────────────────

TEST_CASE("Bytes — writeToStream writes every byte, embedded nulls included", "[bytes][console]") {
    FILE* f = ::tmpfile();
    REQUIRE(f != nullptr);
    auto out = ::std::make_shared<ConsoleStream>(f);
    Bytes::writeToStream(out, Bytes("a\0b", 3));
    out->flush();
    ::rewind(f);
    char buf[8] = {};
    REQUIRE(::fread(buf, 1, sizeof buf, f) == 3);
    REQUIRE(buf[0] == 'a');
    REQUIRE(buf[1] == '\0');
    REQUIRE(buf[2] == 'b');
    ::fclose(f);
}

TEST_CASE("Bytes — writeToStream to a nil stream writes nothing", "[bytes][console]") {
    ::std::shared_ptr<ConsoleStream> none;
    Bytes::writeToStream(none, Bytes("x"));             // no crash
    REQUIRE(Bytes("x").count() == 1);
}

// ── P2-14: value-range and slice validation (was silent truncation / clamping) ──

TEST_CASE("Bytes — appendByte/setByte reject out-of-byte values", "[bytes][p2-14]") {
    Bytes b("hello");
    REQUIRE_THROWS_AS(b.appendByte(300), Exception);
    REQUIRE_THROWS_AS(b.appendByte(-1), Exception);
    REQUIRE_THROWS_AS(b.setByte(300, 0), Exception);
    REQUIRE_NOTHROW(b.appendByte(255));
    REQUIRE_NOTHROW(b.appendByte(0));
}

TEST_CASE("Bytes — appendInt16 rejects out-of-16-bit values", "[bytes][p2-14]") {
    Bytes b;
    REQUIRE_THROWS_AS(b.appendInt16(70000), Exception);
    REQUIRE_THROWS_AS(b.appendInt16(-1), Exception);
    REQUIRE_NOTHROW(b.appendInt16(65535));
    REQUIRE(b.count() == 2);
}

TEST_CASE("Bytes — slice validates its range instead of clamping", "[bytes][p2-14]") {
    Bytes b("hello");                       // 5 bytes
    REQUIRE(b.slice(1, 3).toString() == "ell");
    REQUIRE(b.slice(5, 0).count() == 0);    // empty tail is in-range
    REQUIRE_THROWS_AS(b.slice(2, 9999), Exception);
    REQUIRE_THROWS_AS(b.slice(-1, 1), Exception);
    REQUIRE_THROWS_AS(b.slice(6, 0), Exception);
}
