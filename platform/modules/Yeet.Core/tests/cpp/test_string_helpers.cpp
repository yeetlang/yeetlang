// test_string_helpers.cpp — C++ unit tests for yeet_string_* free functions,
// yeet_to_string conversions, and yeet_int_*/yeet_float_* helpers.
// All are inline in yeet_core.h — no link step needed.

#include <catch2/catch_all.hpp>
#include "yeet_core.h"

using namespace ::Yeet::Core;

// ── yeet_to_string ────────────────────────────────────────────────────────────

TEST_CASE("yeet_to_string — bool", "[string_helpers]") {
    REQUIRE(yeet_to_string(true)  == "true");
    REQUIRE(yeet_to_string(false) == "false");
}

TEST_CASE("yeet_to_string — int64_t", "[string_helpers]") {
    REQUIRE(yeet_to_string((int64_t)0)    == "0");
    REQUIRE(yeet_to_string((int64_t)42)   == "42");
    REQUIRE(yeet_to_string((int64_t)-99)  == "-99");
}

TEST_CASE("yeet_to_string — double strips trailing zeros", "[string_helpers]") {
    std::string r1 = yeet_to_string(3.14);
    REQUIRE(r1.find("3.14") != std::string::npos);
    REQUIRE(r1.back() != '0');  // trailing zeros stripped

    // Whole-number doubles should not end in ".0" after strip
    std::string r2 = yeet_to_string(2.0);
    REQUIRE(r2.find("2") != std::string::npos);
}

TEST_CASE("yeet_to_string — string passthrough", "[string_helpers]") {
    REQUIRE(yeet_to_string(std::string("hello")) == "hello");
    REQUIRE(yeet_to_string(std::string(""))      == "");
}

// ── contains / startsWith / endsWith ─────────────────────────────────────────

TEST_CASE("yeet_string_contains", "[string_helpers]") {
    REQUIRE(yeet_string_contains("hello world", "world"));
    REQUIRE(yeet_string_contains("hello world", "hello"));
    REQUIRE(yeet_string_contains("hello world", "o w"));
    REQUIRE_FALSE(yeet_string_contains("hello", "xyz"));
    REQUIRE(yeet_string_contains("abc", ""));  // empty sub always found
}

TEST_CASE("yeet_string_startsWith", "[string_helpers]") {
    REQUIRE(yeet_string_startsWith("foobar", "foo"));
    REQUIRE(yeet_string_startsWith("foobar", "foobar"));
    REQUIRE_FALSE(yeet_string_startsWith("foobar", "bar"));
    REQUIRE(yeet_string_startsWith("foobar", ""));
}

TEST_CASE("yeet_string_endsWith", "[string_helpers]") {
    REQUIRE(yeet_string_endsWith("foobar", "bar"));
    REQUIRE(yeet_string_endsWith("foobar", "foobar"));
    REQUIRE_FALSE(yeet_string_endsWith("foobar", "foo"));
    REQUIRE(yeet_string_endsWith("foobar", ""));
}

// ── indexOf / lastIndexOf ─────────────────────────────────────────────────────

TEST_CASE("yeet_string_indexOf", "[string_helpers]") {
    REQUIRE(yeet_string_indexOf("abcabc", "b") == 1);
    REQUIRE(yeet_string_indexOf("abcabc", "abc") == 0);
    REQUIRE(yeet_string_indexOf("abcabc", "z") == -1);
    REQUIRE(yeet_string_indexOf("", "x") == -1);
}

TEST_CASE("yeet_string_lastIndexOf", "[string_helpers]") {
    REQUIRE(yeet_string_lastIndexOf("abcabc", "b") == 4);
    REQUIRE(yeet_string_lastIndexOf("abcabc", "abc") == 3);
    REQUIRE(yeet_string_lastIndexOf("abcabc", "z") == -1);
}

// ── charAt ────────────────────────────────────────────────────────────────────

TEST_CASE("yeet_string_charAt — valid indices", "[string_helpers]") {
    REQUIRE(yeet_string_charAt("hello", 0) == "h");
    REQUIRE(yeet_string_charAt("hello", 4) == "o");
}

TEST_CASE("yeet_string_charAt — out of bounds throws", "[string_helpers]") {
    REQUIRE_THROWS_AS(yeet_string_charAt("hi", -1), Exception);
    REQUIRE_THROWS_AS(yeet_string_charAt("hi",  2), Exception);
    REQUIRE_THROWS_AS(yeet_string_charAt("",    0), Exception);
}

// ── byteAt ──────────────────────────────────────────────────────────────────────

TEST_CASE("yeet_string_byteAt — valid indices", "[string_helpers]") {
    REQUIRE(yeet_string_byteAt("hello", 0) == 104);  // 'h'
    REQUIRE(yeet_string_byteAt("hello", 4) == 111);  // 'o'
}

TEST_CASE("yeet_string_byteAt — unsigned: bytes >127 do not sign-extend", "[string_helpers]") {
    // "é" is 0xC3 0xA9 in UTF-8; the bytes read back as 195 and 169, not negatives.
    REQUIRE(yeet_string_byteAt(::std::string("\xC3\xA9"), 0) == 195);
    REQUIRE(yeet_string_byteAt(::std::string("\xC3\xA9"), 1) == 169);
}

TEST_CASE("yeet_string_byteAt — out of bounds throws", "[string_helpers]") {
    REQUIRE_THROWS_AS(yeet_string_byteAt("hi", -1), Exception);
    REQUIRE_THROWS_AS(yeet_string_byteAt("hi",  2), Exception);
    REQUIRE_THROWS_AS(yeet_string_byteAt("",    0), Exception);
}

// ── substring ─────────────────────────────────────────────────────────────────

TEST_CASE("yeet_string_substring_length", "[string_helpers]") {
    REQUIRE(yeet_string_substring_length("hello world", 6, 5) == "world");
    REQUIRE(yeet_string_substring_length("hello", 0, 5) == "hello");
    REQUIRE(yeet_string_substring_length("hello", 2, 0) == "");
}

TEST_CASE("yeet_string_substringFrom_to", "[string_helpers]") {
    REQUIRE(yeet_string_substringFrom_to("hello world", 6, 11) == "world");
    REQUIRE(yeet_string_substringFrom_to("hello", 0, 5) == "hello");
    REQUIRE(yeet_string_substringFrom_to("hello", 2, 2) == "");
}

TEST_CASE("yeet_string_substring — out of bounds throws", "[string_helpers]") {
    REQUIRE_THROWS_AS(yeet_string_substring_length("hi", -1, 1), Exception);
    REQUIRE_THROWS_AS(yeet_string_substring_length("hi", 0, 10), Exception);
    REQUIRE_THROWS_AS(yeet_string_substringFrom_to("hi", 0, 99), Exception);
}

// ── replace ───────────────────────────────────────────────────────────────────

TEST_CASE("yeet_string_replace_with — replaces first occurrence only", "[string_helpers]") {
    REQUIRE(yeet_string_replace_with("aabbaa", "aa", "X") == "Xbbaa");
    REQUIRE(yeet_string_replace_with("hello", "z", "q") == "hello");  // not found
}

TEST_CASE("yeet_string_replaceAll_with — replaces all occurrences", "[string_helpers]") {
    REQUIRE(yeet_string_replaceAll_with("aabbaa", "aa", "X") == "XbbX");
    REQUIRE(yeet_string_replaceAll_with("abab", "ab", "c") == "cc");
    REQUIRE(yeet_string_replaceAll_with("hello", "z", "q") == "hello");
}

// ── pad / repeat ──────────────────────────────────────────────────────────────

TEST_CASE("yeet_string_padLeft_with", "[string_helpers]") {
    REQUIRE(yeet_string_padLeft_with("42", 5, "0") == "00042");
    REQUIRE(yeet_string_padLeft_with("hello", 3, "x") == "hello");  // already wide enough
}

TEST_CASE("yeet_string_padRight_with", "[string_helpers]") {
    REQUIRE(yeet_string_padRight_with("hi", 5, ".") == "hi...");
    REQUIRE(yeet_string_padRight_with("hello", 2, ".") == "hello");
}

TEST_CASE("yeet_string_repeat", "[string_helpers]") {
    REQUIRE(yeet_string_repeat("ab", 3) == "ababab");
    REQUIRE(yeet_string_repeat("x", 0) == "");
    REQUIRE(yeet_string_repeat("", 10) == "");
}

// ── split / join ──────────────────────────────────────────────────────────────

TEST_CASE("yeet_string_split — basic delimiter", "[string_helpers]") {
    auto parts = yeet_string_split("a,b,c", ",");
    REQUIRE(parts.size() == 3);
    REQUIRE(parts[0] == "a");
    REQUIRE(parts[1] == "b");
    REQUIRE(parts[2] == "c");
}

TEST_CASE("yeet_string_split — empty delimiter splits into chars", "[string_helpers]") {
    auto parts = yeet_string_split("abc", "");
    REQUIRE(parts.size() == 3);
    REQUIRE(parts[0] == "a");
    REQUIRE(parts[2] == "c");
}

TEST_CASE("yeet_string_split — trailing delimiter produces empty string", "[string_helpers]") {
    auto parts = yeet_string_split("a,b,", ",");
    REQUIRE(parts.size() == 3);
    REQUIRE(parts[2] == "");
}

TEST_CASE("yeet_string_join", "[string_helpers]") {
    REQUIRE(yeet_string_join({"a", "b", "c"}, ",")  == "a,b,c");
    REQUIRE(yeet_string_join({"hello"}, "-")          == "hello");
    REQUIRE(yeet_string_join({}, ",")                 == "");
    REQUIRE(yeet_string_join({"x", "y"}, "")          == "xy");
}

// ── case / trim / reverse ─────────────────────────────────────────────────────

TEST_CASE("yeet_string_uppercased and lowercased", "[string_helpers]") {
    REQUIRE(yeet_string_uppercased("Hello World") == "HELLO WORLD");
    REQUIRE(yeet_string_lowercased("Hello World") == "hello world");
}

TEST_CASE("yeet_string_trimmed", "[string_helpers]") {
    REQUIRE(yeet_string_trimmed("  hello  ") == "hello");
    REQUIRE(yeet_string_trimmed("\t\nhello\n") == "hello");
    REQUIRE(yeet_string_trimmed("   ") == "");
    REQUIRE(yeet_string_trimmed("none") == "none");
}

TEST_CASE("yeet_string_reversed", "[string_helpers]") {
    REQUIRE(yeet_string_reversed("hello") == "olleh");
    REQUIRE(yeet_string_reversed("a")     == "a");
    REQUIRE(yeet_string_reversed("")      == "");
}

// ── character classification ──────────────────────────────────────────────────

TEST_CASE("yeet_string character classification", "[string_helpers]") {
    REQUIRE(yeet_string_isLetter("a"));
    REQUIRE_FALSE(yeet_string_isLetter("1"));

    REQUIRE(yeet_string_isDigit("7"));
    REQUIRE_FALSE(yeet_string_isDigit("a"));

    REQUIRE(yeet_string_isAlphanumeric("a"));
    REQUIRE(yeet_string_isAlphanumeric("1"));
    REQUIRE_FALSE(yeet_string_isAlphanumeric("!"));

    REQUIRE(yeet_string_isUppercase("A"));
    REQUIRE_FALSE(yeet_string_isUppercase("a"));

    REQUIRE(yeet_string_isLowercase("a"));
    REQUIRE_FALSE(yeet_string_isLowercase("A"));

    REQUIRE(yeet_string_isWhitespace(" "));
    REQUIRE(yeet_string_isWhitespace("\t"));
    REQUIRE_FALSE(yeet_string_isWhitespace("a"));

    REQUIRE(yeet_string_isBlank("   "));
    REQUIRE(yeet_string_isBlank(""));
    REQUIRE_FALSE(yeet_string_isBlank("  x  "));
}

// ── ASCII / codepoints ────────────────────────────────────────────────────────

TEST_CASE("yeet_string_asciiValue and fromAscii", "[string_helpers]") {
    REQUIRE(yeet_string_asciiValue("A") == 65);
    REQUIRE(yeet_string_asciiValue("a") == 97);
    REQUIRE(yeet_string_fromAscii(65) == "A");
    REQUIRE(yeet_string_fromAscii(97) == "a");

    // round-trip
    REQUIRE(yeet_string_fromAscii(yeet_string_asciiValue("Z")) == "Z");
}

TEST_CASE("yeet_string_codepoints — ASCII counts same as size", "[string_helpers]") {
    REQUIRE(yeet_string_codepoints("hello") == 5);
    REQUIRE(yeet_string_codepoints("") == 0);
    REQUIRE(yeet_string_codepoints("abc") == 3);
}

// ── toInt / toFloat ───────────────────────────────────────────────────────────

TEST_CASE("yeet_string_toInt — an optional: a miss is nullopt, never 0 (audit C1)", "[string_helpers][c1]") {
    REQUIRE(yeet_string_toInt("42")   == 42);
    REQUIRE(yeet_string_toInt("-7")   == -7);
    REQUIRE(yeet_string_toInt("+7")   == 7);
    REQUIRE(yeet_string_toInt("0")    == 0);                       // a parsed zero is a zero…
    REQUIRE(yeet_string_toInt("0").has_value());
    REQUIRE_FALSE(yeet_string_toInt("abc").has_value());           // …and a miss is not
    REQUIRE_FALSE(yeet_string_toInt("").has_value());
    REQUIRE_FALSE(yeet_string_toInt("42abc").has_value());         // trailing junk
    REQUIRE_FALSE(yeet_string_toInt(" 42").has_value());           // not trimmed (stoll would skip the blank)
    REQUIRE_FALSE(yeet_string_toInt("42 ").has_value());
    REQUIRE_FALSE(yeet_string_toInt("3.5").has_value());
    REQUIRE_FALSE(yeet_string_toInt("99999999999999999999").has_value());   // past 64 bits: not representable
    REQUIRE(yeet_string_toInt("9223372036854775807") == INT64_MAX);
    REQUIRE(yeet_string_toInt("-9223372036854775808") == INT64_MIN);
}

TEST_CASE("yeet_string_toFloat — an optional likewise", "[string_helpers][c1]") {
    REQUIRE(*yeet_string_toFloat("3.14") == Catch::Approx(3.14));
    REQUIRE(*yeet_string_toFloat("-1.5") == Catch::Approx(-1.5));
    REQUIRE(*yeet_string_toFloat("1e3")  == Catch::Approx(1000.0));
    REQUIRE(*yeet_string_toFloat("0")    == Catch::Approx(0.0));
    REQUIRE(yeet_string_toFloat("0").has_value());
    REQUIRE_FALSE(yeet_string_toFloat("abc").has_value());
    REQUIRE_FALSE(yeet_string_toFloat("").has_value());
    REQUIRE_FALSE(yeet_string_toFloat("1.5x").has_value());
    REQUIRE_FALSE(yeet_string_toFloat(" 1.5").has_value());
}

// ── URL encode/decode ─────────────────────────────────────────────────────────

TEST_CASE("yeet_string_urlEncoded and urlDecoded round-trip", "[string_helpers]") {
    std::string original = "hello world & foo=bar+baz";
    std::string encoded  = yeet_string_urlEncoded(original);
    std::string decoded  = yeet_string_urlDecoded(encoded);

    REQUIRE(decoded == original);
    // spaces become %20
    REQUIRE(encoded.find("%20") != std::string::npos);
}

TEST_CASE("yeet_string_urlEncoded — unreserved chars pass through", "[string_helpers]") {
    std::string safe = "abc-ABC_123.~";
    REQUIRE(yeet_string_urlEncoded(safe) == safe);
}

// ── JSON escape ───────────────────────────────────────────────────────────────

TEST_CASE("yeet_string_jsonEscaped", "[string_helpers]") {
    REQUIRE(yeet_string_jsonEscaped("hello") == "hello");
    REQUIRE(yeet_string_jsonEscaped("say \"hi\"") == "say \\\"hi\\\"");
    REQUIRE(yeet_string_jsonEscaped("line1\nline2") == "line1\\nline2");
    REQUIRE(yeet_string_jsonEscaped("tab\there") == "tab\\there");
    REQUIRE(yeet_string_jsonEscaped("back\\slash") == "back\\\\slash");
}

// ── lines / words ─────────────────────────────────────────────────────────────

TEST_CASE("yeet_string_lines", "[string_helpers]") {
    auto lines = yeet_string_lines("a\nb\nc");
    REQUIRE(lines.size() == 3);
    REQUIRE(lines[0] == "a");
    REQUIRE(lines[2] == "c");
}

TEST_CASE("yeet_string_lines — a final newline adds no trailing empty line", "[string_helpers]") {
    // Rust str::lines / Python splitlines / Go bufio.Scanner all drop it.
    auto lines = yeet_string_lines("a\nb\n");
    REQUIRE(lines.size() == 2);
    REQUIRE(lines[0] == "a");
    REQUIRE(lines[1] == "b");
}

TEST_CASE("yeet_string_lines — CRLF endings strip the carriage return", "[string_helpers]") {
    auto lines = yeet_string_lines("a\r\nb\r\n");
    REQUIRE(lines.size() == 2);
    REQUIRE(lines[0] == "a");
    REQUIRE(lines[1] == "b");
}

TEST_CASE("yeet_string_lines — interior blank lines are kept; edges follow the rule", "[string_helpers]") {
    auto blanks = yeet_string_lines("a\n\nb");   // interior empty line stays
    REQUIRE(blanks.size() == 3);
    REQUIRE(blanks[1] == "");
    REQUIRE(yeet_string_lines("").empty());       // "" -> no lines
    auto nl = yeet_string_lines("\n");            // "\n" -> one empty line
    REQUIRE(nl.size() == 1);
    REQUIRE(nl[0] == "");
}

TEST_CASE("yeet_string_words", "[string_helpers]") {
    auto words = yeet_string_words("  hello   world  ");
    REQUIRE(words.size() == 2);
    REQUIRE(words[0] == "hello");
    REQUIRE(words[1] == "world");
}

// ── yeet_int_* helpers ────────────────────────────────────────────────────────

TEST_CASE("yeet_int_mod — Euclidean (always non-negative)", "[string_helpers]") {
    REQUIRE(yeet_int_mod(7, 3)   == 1);
    REQUIRE(yeet_int_mod(-1, 3)  == 2);  // not -1
    REQUIRE(yeet_int_mod(-7, 3)  == 2);
    REQUIRE(yeet_int_mod(0, 5)   == 0);
    // a negative divisor too — this case was never tried, and returned -1 / -1.
    REQUIRE(yeet_int_mod(7, -3)  == 1);
    REQUIRE(yeet_int_mod(-7, -3) == 2);
    REQUIRE(yeet_int_mod(7, -2)  == 1);
    REQUIRE(yeet_int_mod(-7, -2) == 1);
    REQUIRE(yeet_int_mod(5, 1)   == 0);
    REQUIRE(yeet_int_mod(INT64_MIN, -1) == 0);
    REQUIRE(yeet_int_mod(INT64_MIN, 3)  == 1);   // -9223372036854775808 = 3 * (-3074457345618258603) + 1
    REQUIRE_THROWS_AS(yeet_int_mod(1, 0), Exception);
}

TEST_CASE("yeet_int_divide — division by zero throws", "[string_helpers]") {
    REQUIRE_THROWS_AS(yeet_int_divide(10, 0), Exception);
    REQUIRE(yeet_int_divide(10, 2) == 5);
}

TEST_CASE("yeet_int_clamp_max", "[string_helpers]") {
    REQUIRE(yeet_int_clamp_max(5, 0, 10) == 5);
    REQUIRE(yeet_int_clamp_max(-5, 0, 10) == 0);
    REQUIRE(yeet_int_clamp_max(15, 0, 10) == 10);
}

TEST_CASE("yeet_int_between_to", "[string_helpers]") {
    REQUIRE(yeet_int_between_to(5, 0, 10));
    REQUIRE(yeet_int_between_to(0, 0, 10));
    REQUIRE(yeet_int_between_to(10, 0, 10));
    REQUIRE_FALSE(yeet_int_between_to(-1, 0, 10));
    REQUIRE_FALSE(yeet_int_between_to(11, 0, 10));
}

TEST_CASE("yeet_int_toHex", "[string_helpers]") {
    REQUIRE(yeet_int_toHex(255) == "ff");
    REQUIRE(yeet_int_toHex(0)   == "0");
    REQUIRE(yeet_int_toHex_pad(255, 4) == "00ff");
}

// ── yeet_float_* helpers ──────────────────────────────────────────────────────

TEST_CASE("yeet_float_toString formats floats correctly", "[string_helpers]") {
    // Fractional values: ostringstream default formatting
    std::string r = yeet_float_toString(1.5);
    REQUIRE(r == "1.5");

    // Whole-number doubles: function appends ".0" to ensure a decimal is present
    std::string r2 = yeet_float_toString(3.0);
    REQUIRE(r2 == "3.0");

    // Negative value
    std::string r3 = yeet_float_toString(-2.5);
    REQUIRE(r3 == "-2.5");
}

TEST_CASE("yeet_float conversion helpers", "[string_helpers]") {
    REQUIRE(yeet_float_toInt(3.9)  == 3);   // truncation
    REQUIRE(yeet_float_rounded(3.5) == 4);
    REQUIRE(yeet_float_ceiling(3.1) == 4);
    REQUIRE(yeet_float_floor(3.9)   == 3);
}

TEST_CASE("yeet_float_clamp_max", "[string_helpers]") {
    REQUIRE(yeet_float_clamp_max(0.5, 0.0, 1.0) == Catch::Approx(0.5));
    REQUIRE(yeet_float_clamp_max(-0.1, 0.0, 1.0) == Catch::Approx(0.0));
    REQUIRE(yeet_float_clamp_max(1.5, 0.0, 1.0) == Catch::Approx(1.0));
}

// ── hexValue / toIntWithRadix: ────────────────────────────────────────────────

TEST_CASE("yeet_string_hexValue", "[string_helpers]") {
    REQUIRE(yeet_string_hexValue("ff") == 255);
    REQUIRE(yeet_string_hexValue("FF") == 255);
    REQUIRE(yeet_string_hexValue("0x1A") == 26);
    REQUIRE(yeet_string_hexValue("7fffffffffffffff") == INT64_MAX);
    REQUIRE_FALSE(yeet_string_hexValue("").has_value());
    REQUIRE_FALSE(yeet_string_hexValue("0x").has_value());
    REQUIRE_FALSE(yeet_string_hexValue("fg").has_value());
    REQUIRE_FALSE(yeet_string_hexValue("-1").has_value());
    REQUIRE_FALSE(yeet_string_hexValue("8000000000000000").has_value());   // overflow
}

TEST_CASE("yeet_string_toIntWithRadix", "[string_helpers]") {
    REQUIRE(yeet_string_toIntWithRadix("101", 2) == 5);
    REQUIRE(yeet_string_toIntWithRadix("-101", 2) == -5);
    REQUIRE(yeet_string_toIntWithRadix("+777", 8) == 511);
    REQUIRE(yeet_string_toIntWithRadix("zz", 36) == 1295);
    REQUIRE(yeet_string_toIntWithRadix("-9223372036854775808", 10) == INT64_MIN);
    REQUIRE_FALSE(yeet_string_toIntWithRadix("2", 2).has_value());
    REQUIRE_FALSE(yeet_string_toIntWithRadix("1", 1).has_value());
    REQUIRE_FALSE(yeet_string_toIntWithRadix("1", 37).has_value());
    REQUIRE_FALSE(yeet_string_toIntWithRadix("-", 10).has_value());
}

// ── yeet_or (??) ──────────────────────────────────────────────────────────────

TEST_CASE("yeet_or — same-type shared_ptrs are not ambiguous", "[string_helpers]") {
    auto a = std::make_shared<std::string>("a");
    std::shared_ptr<std::string> none;
    REQUIRE(yeet_or(none, a) == a);
    REQUIRE(yeet_or(a, std::make_shared<std::string>("b")) == a);
    REQUIRE(yeet_or(std::shared_ptr<std::string>(), a) == a);
}

TEST_CASE("yeet_or — optional and plain values", "[string_helpers]") {
    std::optional<int64_t> empty;
    REQUIRE(yeet_or(empty, 3) == 3);
    REQUIRE(yeet_or(std::optional<int64_t>(5), 3) == 5);
    REQUIRE(yeet_or(int64_t(4), int64_t(9)) == 4);
}

// ── P2-14: input validation (was silent masking / NaN poisoning / overflow) ─────

TEST_CASE("yeet_string_fromAscii rejects values outside a byte", "[string_helpers][p2-14]") {
    REQUIRE_THROWS_AS(yeet_string_fromAscii(300), Exception);
    REQUIRE_THROWS_AS(yeet_string_fromAscii(-1), Exception);
    REQUIRE(yeet_string_fromAscii(255).size() == 1);
}

TEST_CASE("yeet_string_toFloat rejects non-finite and hex-float", "[string_helpers][p2-14]") {
    REQUIRE_FALSE(yeet_string_toFloat("nan").has_value());
    REQUIRE_FALSE(yeet_string_toFloat("inf").has_value());
    REQUIRE_FALSE(yeet_string_toFloat("-inf").has_value());
    REQUIRE_FALSE(yeet_string_toFloat("0x1p3").has_value());
    REQUIRE(*yeet_string_toFloat("1e3") == Catch::Approx(1000.0));   // ordinary scientific still ok
    REQUIRE(*yeet_string_toFloat("-2.5") == Catch::Approx(-2.5));
}

TEST_CASE("yeet_string_substring length overflow cannot wrap the check", "[string_helpers][p2-14]") {
    REQUIRE_THROWS_AS(yeet_string_substring_length("hi", 1, INT64_MAX), Exception);
    REQUIRE_THROWS_AS(yeet_string_substring_length("hi", 0, INT64_MAX), Exception);
}
