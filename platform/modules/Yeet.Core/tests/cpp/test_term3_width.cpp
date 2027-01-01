// test_term3_width.cpp — TERM-3: String.displayWidth / graphemes / truncatedToWidth:
//The expected values are
// the ratified reference model (terminal/width/width_ref.py) over its sample strings; the
// C++ port (yeet_core_unicode_width.h, tables generated from the UCD by gen_unicode_width.py)
// must reproduce them. Samples are given as UTF-8 hex so the multi-byte inputs are exact.

#include <catch2/catch_all.hpp>
#include "yeet_core.h"
#include <string>
#include <vector>

using namespace ::Yeet::Core;

static std::string unhex(const char* h) {
    auto nyb = [](char c) { return (c <= '9') ? (c - '0') : ((c | 0x20) - 'a' + 10); };
    std::string s;
    for (const char* p = h; p[0] && p[1]; p += 2) s.push_back((char)((nyb(p[0]) << 4) | nyb(p[1])));
    return s;
}

namespace { struct Sample { const char* hex; int64_t width; int clusters; const char* note; }; }

TEST_CASE("TERM-3: displayWidth and graphemes match the reference over the sample strings", "[term3][width]") {
    static const Sample S[] = {
        {"706c61696e2e747874",                 9,  9,  "plain.txt (ASCII)"},
        {"e5a0b1e5918ae69bb82e706466",         10, 7,  "報告書.pdf (CJK wide)"},
        {"f09f8e8970617274792e747874",         11, 10, "🎉party.txt (emoji + ASCII)"},
        {"c3a9636f6c652e747874",               9,  9,  "école.txt (precomposed é)"},
        {"f09f91a8e2808df09f91a9e2808df09f91a7", 2, 1, "👨‍👩‍👧 family ZWJ sequence"},
        {"f09f87baf09f87b8",                   2,  1,  "🇺🇸 regional-indicator flag"},
        {"e29da4efb88f",                       2,  1,  "❤️ heart + VS16 (emoji presentation)"},
        {"e298baefb88e",                       1,  1,  "☺︎ smiley + VS15 (text presentation)"},
        {"eab081",                             2,  1,  "각 Hangul syllable"},
        {"efbdb6efbe80efbdb6efbe85",           4,  4,  "ｶﾀｶﾅ halfwidth katakana"},
        {"efbca1",                             2,  1,  "Ａ fullwidth A"},
        {"cc8178",                             1,  2,  "combining accent + x"},
        {"610962",                             2,  3,  "a<TAB>b (control is zero-width)"},
        {"68656c6c6f20776f726c64",             11, 11, "hello world"},
    };
    for (const auto& s : S) {
        std::string in = unhex(s.hex);
        CHECK(yeet_string_display_width(in) == s.width);
        CHECK((int)yeet_string_graphemes(in).size() == s.clusters);
    }
}

TEST_CASE("TERM-3: truncatedToWidth: never splits a cluster", "[term3][width]") {
    // "報告書" is three width-2 CJK clusters (total width 6).
    std::string cjk = unhex("e5a0b1e5918ae69bb8");
    REQUIRE(yeet_string_display_width(cjk) == 6);
    REQUIRE(yeet_string_truncated_to_width(cjk, 6) == cjk);          // fits exactly
    REQUIRE(yeet_string_truncated_to_width(cjk, 5) == unhex("e5a0b1e5918a"));  // 5 can't take the 3rd (would be 6)
    REQUIRE(yeet_string_truncated_to_width(cjk, 4) == unhex("e5a0b1e5918a"));  // two clusters = width 4
    REQUIRE(yeet_string_truncated_to_width(cjk, 3) == unhex("e5a0b1"));        // one cluster = width 2
    REQUIRE(yeet_string_truncated_to_width(cjk, 1) == "");                     // can't fit a width-2 cluster
    REQUIRE(yeet_string_truncated_to_width(cjk, 0) == "");
    REQUIRE(yeet_string_truncated_to_width("hello", 3) == "hel");              // ASCII
}

TEST_CASE("TERM-3: an empty string is zero width with no clusters", "[term3][width]") {
    REQUIRE(yeet_string_display_width("") == 0);
    REQUIRE(yeet_string_graphemes("").empty());
}
