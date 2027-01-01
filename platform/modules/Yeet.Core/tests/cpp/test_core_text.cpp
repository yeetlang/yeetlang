// test_core_text.cpp — C++ unit tests for the Text surface folded into Core (2b)
//
// StringBuilder, Match / MatchResult and yeet_string_matches (the private helper
// behind [String matches:]) moved from the removed Text module into
// yeet_core.h. These tests include ONLY core.h, so they also pin that
// Core is self-sufficient for them: no Text header is needed.
//
// Match::describe / MatchResult::describe live in core.cpp.

#include <catch2/catch_all.hpp>
#include "yeet_core.h"

using namespace ::Yeet::Core;

// ── StringBuilder ─────────────────────────────────────────────────────────────

TEST_CASE("StringBuilder — starts empty", "[core_text][stringbuilder]") {
    StringBuilder sb;
    REQUIRE(sb.get_isEmpty());
    REQUIRE(sb.get_length() == 0);
    REQUIRE(sb.toString() == "");
}

TEST_CASE("StringBuilder — append overloads", "[core_text][stringbuilder]") {
    StringBuilder sb;
    sb.append(::std::string("n="));
    sb.append(static_cast<int64_t>(42));
    sb.append(::std::string(" ok="));
    sb.append(true);
    sb.append(::std::string(","));
    sb.append(false);
    REQUIRE(sb.toString() == "n=42 ok=true,false");
    REQUIRE(sb.get_length() == static_cast<int64_t>(sb.toString().size()));
    REQUIRE_FALSE(sb.get_isEmpty());
}

TEST_CASE("StringBuilder — append(double) uses Yeet float formatting", "[core_text][stringbuilder]") {
    StringBuilder sb;
    sb.append(2.5);
    REQUIRE(sb.toString() == yeet_float_toString(2.5));
}

TEST_CASE("StringBuilder — appendLine overloads end every line with \\n", "[core_text][stringbuilder]") {
    StringBuilder sb;
    sb.appendLine(::std::string("a"));
    sb.appendLine(static_cast<int64_t>(7));
    sb.appendLine(true);
    REQUIRE(sb.toString() == "a\n7\ntrue\n");
}

TEST_CASE("StringBuilder — appendAll joins without separators, appendLines adds \\n", "[core_text][stringbuilder]") {
    StringBuilder sb;
    sb.appendAll({"x", "y", "z"});
    REQUIRE(sb.toString() == "xyz");
    sb.clear();
    sb.appendLines({"one", "two"});
    REQUIRE(sb.toString() == "one\ntwo\n");
    sb.appendLines({});
    REQUIRE(sb.toString() == "one\ntwo\n");
}

TEST_CASE("StringBuilder — clear resets to empty and stays usable", "[core_text][stringbuilder]") {
    StringBuilder sb;
    sb.append(::std::string("abc"));
    sb.clear();
    REQUIRE(sb.get_isEmpty());
    REQUIRE(sb.get_length() == 0);
    sb.append(::std::string("d"));
    REQUIRE(sb.toString() == "d");
}

TEST_CASE("StringBuilder — is a value type (copies are independent)", "[core_text][stringbuilder]") {
    StringBuilder a;
    a.append(::std::string("base"));
    StringBuilder b = a;
    b.append(::std::string("+more"));
    REQUIRE(a.toString() == "base");
    REQUIRE(b.toString() == "base+more");
}

// ── yeet_string_matches ───────────────────────────────────────────────────────

TEST_CASE("matches — plain pattern finds every occurrence with positions", "[core_text][regex]") {
    MatchResult r = yeet_string_matches("a1b22c333", "[0-9]+");
    REQUIRE(r.isMatch);
    REQUIRE(r.count == 3);
    REQUIRE(r.matches.size() == 3);
    REQUIRE(r.matches[0].value == "1");
    REQUIRE(r.matches[0].start == 1);
    REQUIRE(r.matches[0].end == 2);
    REQUIRE(r.matches[1].value == "22");
    REQUIRE(r.matches[1].start == 3);
    REQUIRE(r.matches[1].end == 5);
    REQUIRE(r.matches[2].value == "333");
    REQUIRE(r.matches[2].start == 6);
    REQUIRE(r.matches[2].end == 9);
}

TEST_CASE("matches — no match gives an empty, non-matching result", "[core_text][regex]") {
    MatchResult r = yeet_string_matches("abc", "[0-9]");
    REQUIRE_FALSE(r.isMatch);
    REQUIRE(r.count == 0);
    REQUIRE(r.matches.empty());
}

TEST_CASE("matches — capture groups exclude group 0", "[core_text][regex]") {
    MatchResult r = yeet_string_matches("key=value; k2=v2", "(\\w+)=(\\w+)");
    REQUIRE(r.count == 2);
    REQUIRE(r.matches[0].value == "key=value");
    REQUIRE(r.matches[0].groups == ::std::vector<::std::string>{"key", "value"});
    REQUIRE(r.matches[1].groups == ::std::vector<::std::string>{"k2", "v2"});
}

TEST_CASE("matches — /pattern/ form without flags is case-sensitive", "[core_text][regex]") {
    REQUIRE(yeet_string_matches("Hello hello", "/hello/").count == 1);
}

TEST_CASE("matches — /pattern/i is case-insensitive", "[core_text][regex]") {
    MatchResult r = yeet_string_matches("Hello hello HELLO", "/hello/i");
    REQUIRE(r.count == 3);
    REQUIRE(r.matches[0].value == "Hello");
    REQUIRE(r.matches[2].value == "HELLO");
}

TEST_CASE("matches — a lone \"/\" is a literal pattern, not /pattern/ form", "[core_text][regex]") {
    MatchResult r = yeet_string_matches("a/b/c", "/");
    REQUIRE(r.count == 2);
    REQUIRE(r.matches[0].start == 1);
}

TEST_CASE("matches — an invalid regex throws a Yeet Exception naming the problem", "[core_text][regex]") {
    try {
        yeet_string_matches("abc", "(unclosed");
        FAIL("expected an exception");
    } catch (const GuardException&) {
        FAIL("should be a plain Exception, not a GuardException");
    } catch (const Exception& e) {
        REQUIRE(::std::string(e.what()).rfind("Regex error: ", 0) == 0);
    }
}

// ── Match / MatchResult describe ──────────────────────────────────────────────

TEST_CASE("Match::describe — value, positions, and groups only when present", "[core_text][match]") {
    Match m{"ab", 1, 3, {}};
    REQUIRE(m.describe() == "Match { value: \"ab\", start: 1, end: 3 }");
    Match g{"k=v", 0, 3, {"k", "v"}};
    REQUIRE(g.describe() == "Match { value: \"k=v\", start: 0, end: 3, groups: [\"k\", \"v\"] }");
}

TEST_CASE("MatchResult::describe — count, flag and each match", "[core_text][match]") {
    MatchResult none{0, false, {}};
    REQUIRE(none.describe() == "MatchResult { count: 0, isMatch: false, matches: [] }");
    MatchResult r = yeet_string_matches("aXa", "a");
    REQUIRE(r.describe() ==
            "MatchResult { count: 2, isMatch: true, matches: ["
            "Match { value: \"a\", start: 0, end: 1 }, "
            "Match { value: \"a\", start: 2, end: 3 }] }");
}
