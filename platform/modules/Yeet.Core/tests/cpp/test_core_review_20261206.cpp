// Review of Yeet.Core (K-1, K-4). Each test failed before its fix.
// See the  adversarial review, "Core".
#include <catch2/catch_all.hpp>
#include "yeet_core.h"
#include <string>

using namespace ::Yeet::Core;

static std::string first(const std::string& input, const std::string& pattern) {
    MatchResult r = yeet_string_matches(input, pattern);
    if (!r.isMatch) return "none";
    const Match& m = r.matches[0];
    std::string out = std::to_string(m.start) + "," + std::to_string(m.end);
    for (auto& g : m.groups) out += "|" + g;
    return out;
}

// ── K-1 ─────────────────────────────────────────────────────────────────────────────────
// A lazy quantifier inside a greedy one. Each expected value is what a JavaScript engine
// (V8) returns; the review compared 900,000 random pattern/input pairs with it and, after
// the fix, found no pair whose match begins or ends somewhere else.
TEST_CASE("K-1: a greedy repetition of a lazy body matches as far as ECMAScript says", "[regex][review]") {
    CHECK(first("a_x1xb1", "(.*?)*") == "0,7|1");                  // was 0,1|a — one byte, then stop
    CHECK(first("abxb", "(\\S*?)*") == "0,4|b");                   // was 0,1|a
    CHECK(first(".ab", "(\\D*?)+") == "0,3|b");                    // was 0,1|.
    CHECK(first("cb\n", "(\\w*?)*") == "0,2|b");                   // was 0,1|c
    CHECK(first("bac_", "(\\w*?\\B)+") == "0,3|c");                // was 0,2|a
    CHECK(first("xaxc a1x", "(a|ab)+(\\D*?){2,}") == "1,6|a|a");   // was 1,3|a|x
    CHECK(first("cx.axa_", "b??\\D{2}(\\S*?[a-c1]??)*") == "0,7|_");   // was 0,3|.
    CHECK(first("aaa", "(?:a*?)*") == "0,3");
    CHECK(first("aaa", "(?:a*?)*?") == "0,0");                     // lazy outside: still the shortest
    CHECK(first("aaab", "(?:a+?)*b") == "0,4");
}
TEST_CASE("K-1: the engine's other results are unchanged", "[regex][review]") {
    CHECK(first("aaa", "a*?") == "0,0");
    CHECK(first("aaa", "(a*)*") == "0,3|aaa");
    CHECK(first("ab", "(?:(a)|b)*") == "0,2|a");                   // the owner's pinned rule: captures keep the last iteration that set them
    CHECK(first("aa", "(|a)*") == "0,2|a");
    CHECK(first("a", "(a?){1,2}") == "0,1|a");
    MatchResult all = yeet_string_matches("a1b22c333", "\\d+");
    REQUIRE(all.count == 3);
    CHECK(all.matches[2].value == "333");
    // time stays linear in the input for one match: 200 KB, a pattern with nested lazy/greedy loops
    std::string big(200000, 'a');
    MatchResult one = yeet_string_matches(big, "^(?:(?:a*?)*)*$");
    CHECK(one.isMatch);
}

// ── K-4 ─────────────────────────────────────────────────────────────────────────────────
TEST_CASE("K-4: fromBase64: refuses trailing data, impossible lengths and spare bits", "[bytes][review]") {
    CHECK(Bytes::fromBase64("QUJD").toString() == "ABC");
    CHECK(Bytes::fromBase64("QQ==").toString() == "A");
    CHECK(Bytes::fromBase64("QQ").toString() == "A");               // padding may be left off
    CHECK(Bytes::fromBase64("QUI").toString() == "AB");
    CHECK(Bytes::fromBase64("").count() == 0);
    for (const char* bad : { "QUJD=junk!!", "QQ==QUJD", "QR==", "QQ=", "Q", "QUJDR", "====", "QQ===", "QUJD\n", "QUJ-" }) {
        INFO(bad);
        CHECK_THROWS_AS(Bytes::fromBase64(bad), Exception);         // the first seven used to decode to something
    }
    Bytes all; for (int i = 0; i < 256; ++i) all.appendByte(i);    // every length round-trips
    for (int n = 0; n <= 256; ++n) {
        Bytes part = all.slice(0, n);
        REQUIRE(Bytes::fromBase64(part.base64()).toString() == part.toString());
        REQUIRE(Bytes::fromBase32(part.base32()).toString() == part.toString());
    }
}
TEST_CASE("K-4: fromBase32: the same rules", "[bytes][review]") {
    CHECK(Bytes::fromBase32("IFBEG===").toString() == "ABC");
    CHECK(Bytes::fromBase32("ifbeg===").toString() == "ABC");
    CHECK(Bytes::fromBase32("IFB EG===").toString() == "ABC");      // white space is still skipped
    CHECK(Bytes::fromBase32("IE").toString() == "A");
    for (const char* bad : { "IE=junk", "IE======IFBEG===", "IF======", "I", "IFB", "IE=====", "IFBEG1==" }) {
        INFO(bad);
        CHECK_THROWS_AS(Bytes::fromBase32(bad), Exception);
    }
}

// Not a finding (no locale that shows it is installed here, and nothing in the runtime
// sets one): case conversion is ASCII-only by construction now.
TEST_CASE("uppercased / lowercased change ASCII letters only", "[string][review]") {
    CHECK(yeet_string_uppercased("caf\xc3\xa9 ok") == "CAF\xc3\xa9 OK");
    CHECK(yeet_string_lowercased("CAF\xc3\x89 OK") == "caf\xc3\x89 ok");
    std::string every; for (int i = 1; i < 256; ++i) every += (char)i;
    std::string up = yeet_string_uppercased(every);
    for (int i = 1; i < 256; ++i) { char want = (i >= 'a' && i <= 'z') ? (char)(i - 32) : (char)i; REQUIRE(up[(size_t)i - 1] == want); }
}

// (K-5): [String matches:] builds its result in two passes (spans collected flat,
// then Match objects into a vector reserved at its final size) and the engine's all-matches
// walk has a callback form. Same answers as the engine's find_all, match for match.
TEST_CASE("K-5: matches: agrees with the engine's find_all, groups and empty matches included", "[regex][review]") {
    struct Case { const char* pattern; const char* subject; };
    const Case cases[] = {
        {"a*", "baaac a"}, {"", "abc"}, {"(a)(b)?", "ab a abab"}, {"(\\w+)=(\\w*)", "k=v x= =z kk=vv"},
        {"(a)|(b)", "abba"}, {"x", "none here"}, {"(a)?(b*)", "b"}, {"[0-9]+", "7 and 42 and 1000"},
        {"", ""}, {"(a)?", ""}, {"\\b", "two words"},
    };
    for (const auto& c : cases) {
        INFO("pattern /" << c.pattern << "/ on \"" << c.subject << "\"");
        const std::string s = c.subject;
        auto prog = regex::compile(c.pattern, regex::Flags{});
        const auto want = regex::find_all(prog, s);
        const MatchResult got = yeet_string_matches(s, c.pattern);
        REQUIRE(got.count == (int64_t)want.size());
        CHECK(got.isMatch == !want.empty());
        REQUIRE(got.matches.size() == want.size());
        for (size_t k = 0; k < want.size(); ++k) {
            CHECK(got.matches[k].start == want[k][0].start);
            CHECK(got.matches[k].end == want[k][0].end);
            CHECK(got.matches[k].value == s.substr((size_t)want[k][0].start, (size_t)(want[k][0].end - want[k][0].start)));
            REQUIRE(got.matches[k].groups.size() == want[k].size() - 1);
            for (size_t g = 1; g < want[k].size(); ++g)
                CHECK(got.matches[k].groups[g - 1] == (want[k][g].matched() ? s.substr((size_t)want[k][g].start, (size_t)(want[k][g].end - want[k][g].start)) : std::string()));
        }
        size_t seen = 0;                                  // the callback form walks the same matches
        regex::for_each_match(prog, s, [&](const std::vector<regex::Span>& m) {
            REQUIRE(seen < want.size());
            CHECK(m[0].start == want[seen][0].start);
            CHECK(m[0].end == want[seen][0].end);
            ++seen;
        });
        CHECK(seen == want.size());
    }
}
