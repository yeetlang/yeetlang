// test_map.cpp — C++ unit tests for YeetMap<K, V>
// Tests the fundamental key-value collection in yeet_core.h.
//
// YeetMap is the C++ backing for Yeet's Map type. Every Map operation
// in a Yeet program goes through these methods, so correctness here
// underpins all map-using yeet code.

#include <catch2/catch_all.hpp>
#include "yeet_core.h"

using namespace ::Yeet::Core;

TEST_CASE("YeetMap — basic set and get", "[map]") {
    YeetMap<std::string, int64_t> m;

    m.set_to("a", 1);
    m.set_to("b", 2);

    REQUIRE(m.get("a").has_value());
    REQUIRE(m.get("a").value() == 1);
    REQUIRE(m.get("b").value() == 2);
}

TEST_CASE("YeetMap — get missing key returns nullopt", "[map]") {
    YeetMap<std::string, int64_t> m;
    REQUIRE_FALSE(m.get("missing").has_value());
}

TEST_CASE("YeetMap — containsKey", "[map]") {
    YeetMap<std::string, std::string> m;
    m.set_to("x", "hello");

    REQUIRE(m.containsKey("x"));
    REQUIRE_FALSE(m.containsKey("y"));
}

TEST_CASE("YeetMap — count and isEmpty", "[map]") {
    YeetMap<std::string, int64_t> m;
    REQUIRE(m.get_isEmpty());
    REQUIRE(m.get_count() == 0);

    m.set_to("a", 1);
    REQUIRE_FALSE(m.get_isEmpty());
    REQUIRE(m.get_count() == 1);

    m.set_to("b", 2);
    REQUIRE(m.get_count() == 2);
}

TEST_CASE("YeetMap — overwrite existing key", "[map]") {
    YeetMap<std::string, int64_t> m;
    m.set_to("k", 10);
    m.set_to("k", 20);

    REQUIRE(m.get_count() == 1);          // no duplicate
    REQUIRE(m.get("k").value() == 20); // new value
}

TEST_CASE("YeetMap — remove present key", "[map]") {
    YeetMap<std::string, int64_t> m;
    m.set_to("a", 1);
    m.set_to("b", 2);

    auto removed = m.remove("a");
    REQUIRE(removed.has_value());
    REQUIRE(removed.value() == 1);
    REQUIRE(m.get_count() == 1);
    REQUIRE_FALSE(m.containsKey("a"));
}

TEST_CASE("YeetMap — remove absent key returns nullopt", "[map]") {
    YeetMap<std::string, int64_t> m;
    auto removed = m.remove("nope");
    REQUIRE_FALSE(removed.has_value());
    REQUIRE(m.get_count() == 0);
}

TEST_CASE("YeetMap — removeAll clears everything", "[map]") {
    YeetMap<std::string, int64_t> m;
    m.set_to("a", 1);
    m.set_to("b", 2);
    m.removeAll();
    REQUIRE(m.get_isEmpty());
    REQUIRE(m.get_count() == 0);
}

TEST_CASE("YeetMap — keys and values", "[map]") {
    YeetMap<std::string, int64_t> m;
    m.set_to("x", 10);
    m.set_to("y", 20);

    auto keys = m.get_keys();
    auto vals = m.get_values();

    REQUIRE(keys.size() == 2);
    REQUIRE(vals.size() == 2);

    // Both should contain the expected values (order not guaranteed)
    REQUIRE(std::find(keys.begin(), keys.end(), "x") != keys.end());
    REQUIRE(std::find(keys.begin(), keys.end(), "y") != keys.end());
    REQUIRE(std::find(vals.begin(), vals.end(), 10LL) != vals.end());
    REQUIRE(std::find(vals.begin(), vals.end(), 20LL) != vals.end());
}

TEST_CASE("YeetMap — getOrDefault", "[map]") {
    YeetMap<std::string, std::string> m;
    m.set_to("found", "yes");

    REQUIRE(m.getOrDefault_default("found",   "no") == "yes");
    REQUIRE(m.getOrDefault_default("missing", "no") == "no");
}

TEST_CASE("YeetMap — integer keys", "[map]") {
    YeetMap<int64_t, std::string> m;
    m.set_to(0,  "zero");
    m.set_to(42, "forty-two");

    REQUIRE(m.get(0).value()  == "zero");
    REQUIRE(m.get(42).value() == "forty-two");
    REQUIRE_FALSE(m.get(1).has_value());
}

TEST_CASE("YeetMap — large map (hash stress)", "[map]") {
    YeetMap<std::string, int64_t> m;
    for (int64_t i = 0; i < 1000; ++i) {
        m.set_to(std::to_string(i), i * i);
    }
    REQUIRE(m.get_count() == 1000);
    REQUIRE(m.get("0").value()   == 0);
    REQUIRE(m.get("31").value()  == 961);
    REQUIRE(m.get("999").value() == 998001);
}

// (HashDoS): string keys are hashed with keyed SipHash-2-4, not
// std::hash. Pin the implementation against the reference test vector from the SipHash
// paper (Aumasson & Bernstein, appendix A): key = 00 01 .. 0f, input = 00 01 .. 0e
// (15 bytes) -> 0xa129ca6149be45e5. If this drifts, the keyed hash is wrong.
TEST_CASE("yeet_siphash matches the SipHash-2-4 reference vector", "[map][hash]") {
    unsigned char in[15];
    for (int i = 0; i < 15; ++i) in[i] = (unsigned char)i;
    uint64_t k0 = 0x0706050403020100ULL;
    uint64_t k1 = 0x0f0e0d0c0b0a0908ULL;
    REQUIRE(yeet_siphash(in, sizeof(in), k0, k1) == 0xa129ca6149be45e5ULL);
}

// yeet_siphash reads its input a word at a time and takes the 0-7 byte tail
// with overlapping loads. Pin it against a byte-at-a-time SipHash-2-4 written here from the
// paper, at every length 0..200 (every tail length, many times) and at nine alignments, and
// against the first and last entries of the reference table (key 00..0f, input 00..n-1).
static uint64_t reference_siphash24(const unsigned char* in, size_t len, uint64_t k0, uint64_t k1) {
    auto rotl = [](uint64_t x, int b) { return (x << b) | (x >> (64 - b)); };
    uint64_t v0 = 0x736f6d6570736575ULL ^ k0, v1 = 0x646f72616e646f6dULL ^ k1;
    uint64_t v2 = 0x6c7967656e657261ULL ^ k0, v3 = 0x7465646279746573ULL ^ k1;
    auto round = [&]() {
        v0 += v1; v1 = rotl(v1, 13); v1 ^= v0; v0 = rotl(v0, 32);
        v2 += v3; v3 = rotl(v3, 16); v3 ^= v2;
        v0 += v3; v3 = rotl(v3, 21); v3 ^= v0;
        v2 += v1; v1 = rotl(v1, 17); v1 ^= v2; v2 = rotl(v2, 32);
    };
    size_t i = 0;
    for (; i + 8 <= len; i += 8) {
        uint64_t m = 0;
        for (int j = 0; j < 8; ++j) m |= (uint64_t)in[i + j] << (8 * j);
        v3 ^= m; round(); round(); v0 ^= m;
    }
    uint64_t b = (uint64_t)len << 56;
    for (int j = 0; i < len; ++i, ++j) b |= (uint64_t)in[i] << (8 * j);
    v3 ^= b; round(); round(); v0 ^= b;
    v2 ^= 0xff; round(); round(); round(); round();
    return v0 ^ v1 ^ v2 ^ v3;
}

TEST_CASE("yeet_siphash is SipHash-2-4 at every length and alignment", "[map][hash]") {
    const uint64_t k0 = 0x0706050403020100ULL, k1 = 0x0f0e0d0c0b0a0908ULL;
    unsigned char seq[64];
    for (int i = 0; i < 64; ++i) seq[i] = (unsigned char)i;
    REQUIRE(yeet_siphash(seq, 0, k0, k1) == 0x726fdb47dd0e0e31ULL);
    REQUIRE(yeet_siphash(seq, 63, k0, k1) == 0x958a324ceb064572ULL);
    std::vector<unsigned char> buf(220);
    for (size_t i = 0; i < buf.size(); ++i) buf[i] = (unsigned char)(i * 131 + 7);
    size_t mismatches = 0;
    for (size_t off = 0; off < 9; ++off)
        for (size_t n = 0; n <= 200; ++n)
            if (yeet_siphash(buf.data() + off, n, k0, k1) != reference_siphash24(buf.data() + off, n, k0, k1)) ++mismatches;
    REQUIRE(mismatches == 0);
}

#if defined(__GLIBCXX__)
// a String-keyed table keeps each key's hash in its node, so growing the
// table does not run SipHash over the keys again. Pinned as a property of the type.
TEST_CASE("string-keyed tables store the hash with the key", "[map][hash]") {
    STATIC_REQUIRE_FALSE(std::__is_fast_hash<YeetSeededHash<std::string>>::value);
    STATIC_REQUIRE(std::__is_fast_hash<YeetSeededHash<int64_t>>::value);
#if _GLIBCXX_RELEASE >= 12
    // ...and a small table still hashes: libstdc++ would otherwise compare the key against
    // every entry of a table of 20 or fewer (measured slower; see yeet_core.h).
    STATIC_REQUIRE(std::__detail::_Hashtable_hash_traits<YeetSeededHash<std::string>>::__small_size_threshold() == 0);
#endif
}

// The stored hash must not change what a table does: grow one far past every rehash, erase
// from it, copy it, and read everything back.
TEST_CASE("a string-keyed table survives growth, erase and copy with stored hashes", "[map][hash]") {
    std::unordered_map<std::string, int64_t, YeetSeededHash<std::string>> m;
    for (int64_t i = 0; i < 5000; ++i) m["key" + std::to_string(i)] = i;
    for (int64_t i = 0; i < 5000; i += 3) REQUIRE(m.erase("key" + std::to_string(i)) == 1);
    auto copy = m;
    REQUIRE(copy.size() == m.size());
    int64_t wrong = 0;
    for (int64_t i = 0; i < 5000; ++i) {
        auto it = copy.find("key" + std::to_string(i));
        if (i % 3 == 0) { if (it != copy.end()) ++wrong; }
        else if (it == copy.end() || it->second != i) ++wrong;
    }
    REQUIRE(wrong == 0);
    YeetMap<std::string, int64_t> ym;
    for (int64_t i = 0; i < 40; ++i) ym.set_to("k" + std::to_string(i), i);
    int64_t sum = 0;
    for (int64_t i = 0; i < 40; ++i) sum += ym.get("k" + std::to_string(i)).value();
    REQUIRE(sum == 780);
    REQUIRE_FALSE(ym.get("k40").has_value());
}
#endif

// The seed actually changes the hash (so it is keyed, not a fixed function with a
// post-mix), and a string and the Value holding it hash alike (shared entry point).
TEST_CASE("string hashing is keyed and Value-consistent", "[map][hash]") {
    std::string s = "the quick brown fox";
    REQUIRE(yeet_siphash(s.data(), s.size(), 1, 2) != yeet_siphash(s.data(), s.size(), 3, 4));
    REQUIRE(YeetSeededHash<std::string>{}(s) == yeet_seeded_hash_bytes(s.data(), s.size()));
    REQUIRE(Value(std::string(s)).hash() == yeet_seeded_hash_bytes(s.data(), s.size()));
}
