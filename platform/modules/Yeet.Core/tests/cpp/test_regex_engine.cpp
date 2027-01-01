// test_regex_engine.cpp — unit tests of yeet_core_regex.h itself (project "Sieve")
//
// The differential suite (test_regex_differential.cpp) is the correctness bar:
// agreement with std::regex wherever it terminates. This file pins the rest:
//   - the program the compiler produces for a handful of patterns (instruction
//     counts, Split preference for greedy vs lazy, the Mark/Check guard only
//     where a body can match empty);
//   - every refused construct raises BEFORE any input is read, with its
//     documented message, and every malformed pattern raises "Regex error: …";
//   - every supported escape and class parses;
//   - YEET_CORE_REGEX_MAX_PROGRAM fires on (?:a{1000}){1000} with the size;
//   the /pattern/flags splitter behaves as before;
//   - ReDoS regression: the exponential family on 10 KiB subjects finishes in
//     milliseconds (asserted at a generous 200 ms), and a 1 MiB subject with a
//     200-instruction pattern matches with no stack dependency on the input —
//     the old 64 KiB cap is gone and nothing replaces it.
// Includes only yeet_core.h (which includes the engine), so it also pins that
// Core is self-sufficient for the engine: no <regex>, no library.

#include <catch2/catch_all.hpp>
#include "yeet_core.h"

#include <chrono>

using namespace ::Yeet::Core;
namespace yr = ::Yeet::Core::regex;

static ::std::string what_throws(const ::std::string& pat, yr::Flags f = yr::Flags{}) {
    try { yr::compile(pat, f); } catch (const yr::Error& e) { return e.what(); }
    return "";
}
static bool kind_is(const ::std::string& pat, yr::Error::Kind k) {
    try { yr::compile(pat, yr::Flags{}); } catch (const yr::Error& e) { return e.kind == k; }
    return false;
}
static size_t count_op(const yr::Program& p, yr::Op op) {
    size_t n = 0;
    for (const auto& i : p.insts) if (i.op == op) n++;
    return n;
}
static ::std::string spans(const ::std::string& pat, const ::std::string& s, yr::Flags f = yr::Flags{}) {
    ::std::string o;
    for (const auto& m : yr::find_all(yr::compile(pat, f), s))
        o += "[" + ::std::to_string(m[0].start) + "," + ::std::to_string(m[0].end) + "]";
    return o;
}

// ── Program shape ─────────────────────────────────────────────────────────────

TEST_CASE("compile — a literal is Save, Bytes, Save, Match", "[regex][engine][program]") {
    yr::Program p = yr::compile("abc", yr::Flags{});
    REQUIRE(p.insts.size() == 6);
    CHECK(p.insts[0].op == yr::Op::Save); CHECK(p.insts[0].x == 0);
    CHECK(p.insts[1].op == yr::Op::Byte); CHECK(p.insts[1].x == 'a');
    CHECK(p.insts[2].op == yr::Op::Byte); CHECK(p.insts[2].x == 'b');
    CHECK(p.insts[3].op == yr::Op::Byte); CHECK(p.insts[3].x == 'c');
    CHECK(p.insts[4].op == yr::Op::Save); CHECK(p.insts[4].x == 1);
    CHECK(p.insts[5].op == yr::Op::Match);
    CHECK(p.ngroups == 0);
    CHECK(p.nslots == 2);
}

TEST_CASE("compile — greedy star prefers the body, lazy star prefers the exit", "[regex][engine][program]") {
    yr::Program g = yr::compile("a*", yr::Flags{});
    // Save0, Split, Byte a, Jmp, Save1, Match
    REQUIRE(g.insts.size() == 6);
    REQUIRE(g.insts[1].op == yr::Op::Split);
    CHECK(g.insts[1].x == 2);   // body first
    CHECK(g.insts[1].y == 4);   // then out
    CHECK(g.insts[3].op == yr::Op::Jmp); CHECK(g.insts[3].x == 1);
    yr::Program l = yr::compile("a*?", yr::Flags{});
    REQUIRE(l.insts.size() == 6);
    REQUIRE(l.insts[1].op == yr::Op::Split);
    CHECK(l.insts[1].x == 4);   // out first
    CHECK(l.insts[1].y == 2);   // then body
    CHECK(count_op(g, yr::Op::Mark) == 0);   // `a` can't match empty: no guard
}

TEST_CASE("compile — counted repetition expands; optional copies nest to one exit", "[regex][engine][program]") {
    yr::Program p = yr::compile("a{2,4}", yr::Flags{});
    // Save0, a, a, Split, a, Split, a, Save1, Match
    REQUIRE(p.insts.size() == 9);
    CHECK(count_op(p, yr::Op::Byte) == 4);
    CHECK(count_op(p, yr::Op::Split) == 2);
    CHECK(p.insts[3].y == 7); CHECK(p.insts[5].y == 7);   // both skips land on Save1
    yr::Program q = yr::compile("a{3}", yr::Flags{});
    CHECK(q.insts.size() == 6);
    CHECK(count_op(q, yr::Op::Split) == 0);
    yr::Program r = yr::compile("a{2,}", yr::Flags{});
    // Save0, a, a, Split, a, Jmp, Save1, Match
    CHECK(r.insts.size() == 8);
}

TEST_CASE("compile — capture groups get Save pairs; (?:) gets none; slots count groups", "[regex][engine][program]") {
    yr::Program p = yr::compile("(a)(?:b)(c)", yr::Flags{});
    CHECK(p.ngroups == 2);
    CHECK(p.nslots == 6);
    CHECK(count_op(p, yr::Op::Save) == 6);   // 0,1 and two pairs
}

TEST_CASE("compile — the empty-iteration guard appears only when a quantified body can match empty", "[regex][engine][program]") {
    CHECK(count_op(yr::compile("(a*)*", yr::Flags{}), yr::Op::Mark) == 1);
    CHECK(count_op(yr::compile("(a*)*", yr::Flags{}), yr::Op::Check) == 1);
    CHECK(count_op(yr::compile("(a|b)*", yr::Flags{}), yr::Op::Mark) == 0);
    CHECK(count_op(yr::compile("(a?){1,3}", yr::Flags{}), yr::Op::Mark) == 2);   // the two optional copies, not the mandatory one
    CHECK(count_op(yr::compile("(a*){2}", yr::Flags{}), yr::Op::Mark) == 0);     // no optional copy
    yr::Program p = yr::compile("(a*)*(b*)?", yr::Flags{});
    CHECK(p.nslots == 2 * 3 + 2);   // two guarded loops, two registers
}

TEST_CASE("compile — alternation is a Split and a Jmp per alternative but the last", "[regex][engine][program]") {
    yr::Program p = yr::compile("a|b|c", yr::Flags{});
    CHECK(count_op(p, yr::Op::Split) == 2);
    CHECK(count_op(p, yr::Op::Jmp) == 2);
    CHECK(p.insts.size() == 3 + 3 + 4);
}

TEST_CASE("compile — the i flag folds at compile time: a letter becomes a two-byte Class", "[regex][engine][program]") {
    yr::Flags i; i.icase = true;
    yr::Program p = yr::compile("a1", i);
    REQUIRE(p.insts[1].op == yr::Op::Class);
    CHECK(p.classes[p.insts[1].x].test('a'));
    CHECK(p.classes[p.insts[1].x].test('A'));
    CHECK(p.classes[p.insts[1].x].count() == 2);
    CHECK(p.insts[2].op == yr::Op::Byte);   // a digit has no case
    yr::Program n = yr::compile("[^a]", i);
    CHECK_FALSE(p.classes.empty());
    CHECK_FALSE(n.classes[n.insts[1].x].test('A'));   // widened, then negated
    CHECK(n.classes[n.insts[1].x].test('b'));
}

// ── Refusals: before any input, with the documented message ──────────────────

TEST_CASE("refused — backreferences name the construct and the workaround", "[regex][engine][refuse]") {
    const ::std::string expect = "matches: backreferences (\\1) are not supported: this engine guarantees linear time, "
                                 "and a backreference makes matching NP-hard. Match the group, then compare the captures in Yeet.";
    CHECK(what_throws("(a)\\1") == expect);
    CHECK(kind_is("(a)\\1", yr::Error::Unsupported));
    CHECK(what_throws("\\1(a)") == expect);                           // even before the group exists
    CHECK(what_throws("(a)(b)\\2").find("(\\2)") != ::std::string::npos);
    CHECK(what_throws("\\10").find("(\\10)") != ::std::string::npos);
    CHECK(what_throws("(?<n>a)\\k<n>").find("named groups") != ::std::string::npos);   // the group is refused first
    CHECK(what_throws("a\\k<n>").find("backreferences (\\k<n>)") != ::std::string::npos);
}

TEST_CASE("refused — lookaround, all four kinds", "[regex][engine][refuse]") {
    const ::std::string tail = " is not supported: this engine guarantees linear time. Test the two conditions with two matches: calls.";
    CHECK(what_throws("a(?=b)")  == "matches: lookaround ((?=…))" + tail);
    CHECK(what_throws("a(?!b)")  == "matches: lookaround ((?!…))" + tail);
    CHECK(what_throws("(?<=a)b") == "matches: lookaround ((?<=…))" + tail);
    CHECK(what_throws("(?<!a)b") == "matches: lookaround ((?<!…))" + tail);
    CHECK(kind_is("(?=a)", yr::Error::Unsupported));
}

TEST_CASE("refused — the program-size limit fires on expansion, with the size", "[regex][engine][refuse]") {
    ::std::string m = what_throws("(?:a{1000}){1000}");
    CHECK(m == "matches: pattern too large after expansion (1000003 instructions > " + ::std::to_string((unsigned)YEET_CORE_REGEX_MAX_PROGRAM) + ")");
    CHECK(kind_is("(?:a{1000}){1000}", yr::Error::TooLarge));
    CHECK(what_throws("(?:(?:(?:a{100}){100}){100}){100}").find("pattern too large") != ::std::string::npos);
    // at the edge: 9 993 fine, 10 003 refused
    CHECK(what_throws("(?:a{10}){999}") == "");
    CHECK(what_throws("(?:a{10}){1000}").find("10003 instructions") != ::std::string::npos);
    // a huge program with no counted repetition at all
    ::std::string lits(YEET_CORE_REGEX_MAX_PROGRAM + 10, 'a');
    CHECK(what_throws(lits).find("pattern too large after expansion") != ::std::string::npos);
    CHECK(what_throws(::std::string(YEET_CORE_REGEX_MAX_PROGRAM - 3, 'a')) == "");
}

TEST_CASE("refused — the repeat-count limit, as Go's", "[regex][engine][refuse]") {
    CHECK(what_throws("a{1000}") == "");
    CHECK(what_throws("a{0,1000}") == "");
    ::std::string m = what_throws("a{1001}");
    CHECK(m == "matches: repeat count too large (a{1001}): the limit is " + ::std::to_string((unsigned)YEET_CORE_REGEX_MAX_REPEAT)
               + " — a counted repetition is expanded into that many copies of its body");
    CHECK(kind_is("a{1001}", yr::Error::TooLarge));
    CHECK(what_throws("a{0,1001}").find("repeat count too large (a{0,1001})") != ::std::string::npos);
    CHECK(what_throws("a{1001,}").find("repeat count too large") != ::std::string::npos);
    CHECK(what_throws("a{99999999999}").find("repeat count too large") != ::std::string::npos);
    CHECK(what_throws("a{99999999999999999999999}").find("repeat count too large") != ::std::string::npos);   // past uint64
    CHECK(what_throws("(?:ab){1001}").find("repeat count too large ((?:ab){1001})") != ::std::string::npos);
    CHECK(what_throws("a{1001}?").find("repeat count too large") != ::std::string::npos);
}

TEST_CASE("refused — the thread-state limit (instructions × slots) bounds VM memory", "[regex][engine][refuse]") {
    // (a)×k: 3k+3 instructions × (2k+2) slots; k = 1100 is 7.3 M entries, k = 300 is 1.1 M
    ::std::string many; for (int i = 0; i < 1100; i++) many += "(a)";
    ::std::string m = what_throws(many);
    CHECK(m.rfind("matches: pattern too large: 3303 instructions × 2202 capture slots = 7273206 thread-state entries > "
                  + ::std::to_string((unsigned)YEET_CORE_REGEX_MAX_STATE), 0) == 0);
    CHECK(m.find("(?:…)") != ::std::string::npos);   // the hint
    CHECK(kind_is(many, yr::Error::TooLarge));
    ::std::string some; for (int i = 0; i < 300; i++) some += "(a)";
    CHECK(what_throws(some) == "");
    // the same shape without captures is only bounded by the program size
    ::std::string nocap; for (int i = 0; i < 1100; i++) nocap += "(?:a)";
    CHECK(what_throws(nocap) == "");
    // every live thread with every slot: (?:(a)|(a)|…)* at 2000 groups is over the program cap first
    ::std::string alt = "(?:"; for (int i = 0; i < 2000; i++) { if (i) alt += "|"; alt += "(a)"; } alt += ")*";
    CHECK(what_throws(alt).find("pattern too large") != ::std::string::npos);
    ::std::string alt2 = "(?:"; for (int i = 0; i < 300; i++) { if (i) alt2 += "|"; alt2 += "(a)"; } alt2 += ")*";
    yr::Program p = yr::compile(alt2, yr::Flags{});
    CHECK((uint64_t)p.insts.size() * p.nslots <= YEET_CORE_REGEX_MAX_STATE);
}

TEST_CASE("refused — non-ECMAScript group syntax is a Regex error naming it", "[regex][engine][refuse]") {
    CHECK(what_throws("(?>a)").find("atomic groups") != ::std::string::npos);
    CHECK(what_throws("(?<n>a)").find("named groups") != ::std::string::npos);
    CHECK(what_throws("(?P<n>a)").find("named groups") != ::std::string::npos);
    CHECK(what_throws("(?i)a").find("unknown group syntax '(?i'") != ::std::string::npos);
    CHECK(what_throws("(?#c)a").find("unknown group syntax") != ::std::string::npos);
    CHECK(kind_is("(?>a)", yr::Error::Syntax));
}

TEST_CASE("refused — a quantifier on a quantifier or on an assertion is nothing to repeat", "[regex][engine][refuse]") {
    CHECK(what_throws("a**").find("nothing to repeat") != ::std::string::npos);
    CHECK(what_throws("a++").find("nothing to repeat") != ::std::string::npos);
    CHECK(what_throws("a{2}{3}").find("(?:a{2})") != ::std::string::npos);   // the hint groups the repeated part
    CHECK(what_throws("^*").find("nothing to repeat") != ::std::string::npos);
    CHECK(what_throws("\\b+").find("nothing to repeat") != ::std::string::npos);
    CHECK(what_throws("a*?") == "");    // a lazy marker is not a second quantifier
    CHECK(what_throws("(?:a*)*") == "");
}

TEST_CASE("malformed — every syntax error is a Regex error", "[regex][engine][errors]") {
    for (const char* bad : {"(", ")", "[", "*", "+a", "?a", "a|*", "(*)", "a{,2}", "a{2,1}", "a{", "a{1", "a{1,2", "{", "\\x4", "\\x",
                            "\\xZZ", "\\u004", "[z-a]", "[\\d-z]", "[a-\\d]", "(?", "a\\", "x{3,2}", "\\c1", "\\01", "[\\1]", "[\\u00e9]", "(a"}) {
        INFO("pattern " << bad);
        ::std::string m = what_throws(bad);
        CHECK(m.rfind("Regex error: ", 0) == 0);
        CHECK(kind_is(bad, yr::Error::Syntax));
    }
    CHECK(what_throws("(a").find("unmatched '(' at offset 0") != ::std::string::npos);
    CHECK(what_throws("a)b").find("unmatched ')' at offset 1") != ::std::string::npos);
    CHECK(what_throws("[abc").find("unterminated character class") != ::std::string::npos);
}

TEST_CASE("nesting — deeper than YEET_CORE_REGEX_MAX_DEPTH groups is refused, at the limit is fine", "[regex][engine][errors]") {
    ::std::string deep;
    for (unsigned i = 0; i < YEET_CORE_REGEX_MAX_DEPTH; i++) deep += "(?:";
    deep += "a";
    for (unsigned i = 0; i < YEET_CORE_REGEX_MAX_DEPTH; i++) deep += ")";
    CHECK(what_throws(deep) == "");
    CHECK(what_throws("(" + deep + ")").find("nests groups deeper than") != ::std::string::npos);
}

// ── Supported syntax parses and matches ───────────────────────────────────────

TEST_CASE("supported — every escape and class", "[regex][engine][syntax]") {
    CHECK(spans("\\n\\t\\r\\f\\v", "\n\t\r\f\v") == "[0,5]");
    CHECK(spans("\\0", ::std::string("a\0b", 3)) == "[1,2]");
    CHECK(spans("\\x41\\u0042", "AB") == "[0,2]");
    CHECK(spans("\\u00e9", "é") == "[0,2]");                 // above \u007F: the UTF-8 bytes
    CHECK(spans("\\cJ", "\n") == "[0,1]");
    CHECK(spans("\\d\\D\\w\\W\\s\\S", "1a_- x") == "[0,6]");
    CHECK(spans("[\\d\\s][^\\w]", "1 x") == "[0,2]");
    CHECK(spans("[\\b]", "\b") == "[0,1]");                   // backspace inside a class
    CHECK(spans("\\.\\*\\+\\?\\(\\)\\[\\]\\{\\}\\|\\^\\$\\\\\\/", ".*+?()[]{}|^$\\/") == "[0,15]");
    CHECK(spans("\\e\\q", "eq") == "[0,2]");                  // identity escapes
    CHECK(spans("]}", "]}") == "[0,2]");                      // literal without escape (Annex B)
    CHECK(spans("[a-c-]", "-") == "[0,1]");
    CHECK(spans("[]", "a") == "");                            // the empty class matches nothing
    CHECK(spans("[^]", "a\n") == "[0,1][1,2]");               // its negation matches any byte
    CHECK(spans("\\b\\B", "a") == "");
    CHECK(spans("a|b|c", "cab") == "[0,1][1,2][2,3]");
    CHECK(spans("(?:ab)+", "ababx") == "[0,4]");
    CHECK(spans(".", "a\n\rb") == "[0,1][3,4]");              // . excludes \n and \r
    CHECK(spans("[[:alpha:]]", ":]") == "[0,2]");             // ECMAScript: a class of [ : a l p h, then ]
}

TEST_CASE("supported — flags: i folds ASCII only, m moves ^ and $ to line terminators", "[regex][engine][syntax]") {
    yr::Flags i; i.icase = true;
    yr::Flags m; m.multiline = true;
    CHECK(spans("hello", "Hello HELLO hello", i) == "[0,5][6,11][12,17]");
    CHECK(spans("é", "É", i) == "");                          // no Unicode folding (bytes)
    CHECK(spans("^b", "a\nb") == "");
    CHECK(spans("^b", "a\nb", m) == "[2,3]");
    CHECK(spans("a$", "a\nb", m) == "[0,1]");
    CHECK(spans("a$", "a\rb", m) == "[0,1]");
    CHECK(spans("^", "\r\n", m) == "[0,0][1,1][2,2]");        // after \r and after \n alike
}

TEST_CASE("captures — did-not-participate is distinct from empty in the engine", "[regex][engine][captures]") {
    auto r = yr::find_all(yr::compile("(a)?(b*)", yr::Flags{}), "b");
    REQUIRE(r.size() == 2);
    CHECK_FALSE(r[0][1].matched());
    CHECK(r[0][2].matched()); CHECK(r[0][2].start == 0); CHECK(r[0][2].end == 1);
    // the Yeet-facing shape collapses both to "", as std::sub_match::str() did
    MatchResult m = yeet_string_matches("b", "(a)?(b*)");
    REQUIRE(m.count == 2);
    CHECK(m.matches[0].groups == ::std::vector<::std::string>{"", "b"});
}

// ── The /pattern/flags form ───────────────────────────────────────

TEST_CASE("split_delimited — the C7 rules, unchanged", "[regex][engine][delimited]") {
    yr::Delimited d = yr::split_delimited("/abc/im");
    CHECK(d.pattern == "abc"); CHECK(d.flags.icase); CHECK(d.flags.multiline);
    d = yr::split_delimited("/abc/");
    CHECK(d.pattern == "abc"); CHECK_FALSE(d.flags.icase); CHECK_FALSE(d.flags.multiline);
    d = yr::split_delimited("/a/b");
    CHECK(d.pattern == "/a/b");                             // slashes inside: verbatim
    d = yr::split_delimited("/abc");
    CHECK(d.pattern == "/abc");                             // no closing slash: verbatim
    d = yr::split_delimited("/");
    CHECK(d.pattern == "/");
    d = yr::split_delimited("/pattern/flags");
    CHECK(d.pattern == "/pattern/flags");                   // unknown flag letters: verbatim
    d = yr::split_delimited("[0-9]+");
    CHECK(d.pattern == "[0-9]+");
    d = yr::split_delimited("//");
    CHECK(d.pattern == "");                                 // the empty pattern, delimited
}

// ── Through yeet_string_matches ──────────────────────────────────────────────

TEST_CASE("yeet_string_matches — a refusal is a Yeet Exception carrying the engine's text", "[regex][engine][yeet]") {
    try {
        yeet_string_matches("aa", "/(a)\\1/");
        FAIL("expected an exception");
    } catch (const Exception& e) {
        CHECK(::std::string(e.what()).rfind("matches: backreferences (\\1)", 0) == 0);
    }
    try {
        yeet_string_matches("abc", "(unclosed");
        FAIL("expected an exception");
    } catch (const Exception& e) {
        CHECK(::std::string(e.what()).rfind("Regex error: ", 0) == 0);   // the prefix callers test for
    }
    try {
        yeet_string_matches("x", "(?:a{1000}){1000}");
        FAIL("expected an exception");
    } catch (const Exception& e) {
        CHECK(::std::string(e.what()).rfind("matches: pattern too large", 0) == 0);
    }
    try {
        yeet_string_matches("x", "a{5000}");
        FAIL("expected an exception");
    } catch (const Exception& e) {
        CHECK(::std::string(e.what()).rfind("matches: repeat count too large", 0) == 0);
    }
}

TEST_CASE("yeet_string_matches — the old size caps are gone", "[regex][engine][yeet]") {
    ::std::string big(200 * 1024, 'a');   // over the old 64 KiB input cap
    MatchResult r = yeet_string_matches(big, "a+");
    REQUIRE(r.count == 1);
    CHECK(r.matches[0].end == (int64_t)big.size());
    ::std::string long_pat;              // over the old 4 KiB pattern cap, under the program limit
    for (int i = 0; i < 1500; i++) long_pat += "abc";
    CHECK(yeet_string_matches("x", long_pat).count == 0);
}

// ── ReDoS regression ──────────────────────────────────────────────────────────

// The wall-clock budgets are for an ordinary -O2 build; a sanitizer build runs
// the engine several times slower (instrumented loads on every byte), so they
// scale up there. They are generous either way: the measurements are ~30 ms.
#if defined(__SANITIZE_ADDRESS__) || defined(__SANITIZE_THREAD__)
static constexpr double kBudgetScale = 10.0;
#elif defined(__has_feature)
#  if __has_feature(address_sanitizer) || __has_feature(thread_sanitizer) || __has_feature(undefined_behavior_sanitizer)
static constexpr double kBudgetScale = 10.0;
#  else
static constexpr double kBudgetScale = 1.0;
#  endif
#else
static constexpr double kBudgetScale = 1.0;
#endif

static double ms_to_match(const ::std::string& pat, const ::std::string& s, int64_t& count) {
    auto t0 = ::std::chrono::steady_clock::now();
    count = yeet_string_matches(s, pat).count;
    return ::std::chrono::duration<double, ::std::milli>(::std::chrono::steady_clock::now() - t0).count();
}

TEST_CASE("ReDoS — the exponential family on 10 KiB subjects finishes in milliseconds", "[regex][engine][redos]") {
    const ::std::string as(10 * 1024, 'a');
    // the handoff's four, and more of the family: each needs a trailing b the subject lacks
    for (const char* pat : {"(a+)+b", "(a|a)*b", "(a*)*b", "(a|aa)+b", "((a+)+)+b", "(.*a){20}b"}) {
        int64_t count = -1;
        double ms = ms_to_match(pat, as, count);
        INFO("/" << pat << "/ on 10 KiB of a: " << ms << " ms");
        CHECK(ms < 200.0 * kBudgetScale);
        CHECK(count == 0);
    }
    // and the ones that DO match — a backtracker is slow on these too (the match is found late or many times)
    for (const char* pat : {"(.*a){20}", "^(a+)+$", "(a?){30}a{30}"}) {
        int64_t count = -1;
        double ms = ms_to_match(pat, as, count);
        INFO("/" << pat << "/ on 10 KiB of a: " << ms << " ms");
        CHECK(ms < 200.0 * kBudgetScale);
        CHECK(count > 0);
    }
    // the same, with an attacker-chosen subject that defeats a backtracker's prefix check
    int64_t count = -1;
    CHECK(ms_to_match("(a+)+b", as + "c", count) < 200.0 * kBudgetScale);
    CHECK(count == 0);
    CHECK(ms_to_match("(a+)+b", as + "b", count) < 200.0 * kBudgetScale);
    CHECK(count == 1);
}

TEST_CASE("ReDoS — a 1 MiB subject with a 200-instruction pattern matches; no stack grows with the input", "[regex][engine][redos]") {
    ::std::string s;
    s.reserve(1024 * 1024 + 8);
    for (size_t i = 0; s.size() < 1024 * 1024; i++) s += (i % 7 == 0) ? "word " : "abc";
    s += " end";
    // ~200 instructions: a 20-way alternation of 8-byte literals, repeated, with classes and anchors
    ::std::string pat = "(?:";
    for (int i = 0; i < 20; i++) { if (i) pat += "|"; pat += "abcabcab" + ::std::string(1, (char)('a' + i)); }
    pat += ")*[a-z ]+\\bend$";
    yr::Program prog = yr::compile(pat, yr::Flags{});
    CHECK(prog.insts.size() >= 180);
    CHECK(prog.insts.size() <= 260);
    int64_t count = -1;
    double ms = ms_to_match(pat, s, count);
    INFO(prog.insts.size() << " instructions on 1 MiB: " << ms << " ms");
    CHECK(count == 1);
    // A hostile pattern on the same input: still bounded.
    CHECK(ms_to_match("(a|ab|abc)*c(d+)+z", s, count) < 5000.0 * kBudgetScale);
    CHECK(count == 0);
}

TEST_CASE("ReDoS — the old engine's measurements are the before column (for the CHANGELOG)", "[regex][engine][redos]") {
    //  on std::regex: (a+)+b on 20 a's 49 ms, 24: 790 ms, 26: 3.7 s, 28: 14 s — doubling every ~2 bytes.
    const ::std::string a28(28, 'a');
    int64_t count = -1;
    double ms = ms_to_match("(a+)+b", a28, count);
    INFO("(a+)+b on 28 a's: " << ms << " ms (was 14 s)");
    CHECK(ms < 50.0 * kBudgetScale);
    CHECK(count == 0);
}

// ── The definition of done, mechanically ─────────────────────────────────────

#include <fstream>
#include <iterator>

static ::std::string read_sibling(const char* rel) {
    // This file is tests/cpp/test_regex_engine.cpp; the module's headers are ../../extern/.
    ::std::string here = __FILE__;
    ::std::string dir = here.substr(0, here.find_last_of('/'));
    ::std::ifstream f(dir + "/../../extern/" + rel, ::std::ios::binary);
    return ::std::string((::std::istreambuf_iterator<char>(f)), ::std::istreambuf_iterator<char>());
}

TEST_CASE("definition of done — <regex> and std::regex are gone from Core; the engine is the only one", "[regex][engine][dod]") {
    ::std::string core_h = read_sibling("yeet_core.h"), core_cpp = read_sibling("yeet_core.cpp"), engine_h = read_sibling("yeet_core_regex.h");
    REQUIRE_FALSE(core_h.empty());
    REQUIRE_FALSE(engine_h.empty());
    // Core's code is written ::std::-qualified; comments may still name std::regex_iterator's rule.
    CHECK(core_h.find("#include <regex>") == ::std::string::npos);
    CHECK(core_h.find("::std::regex") == ::std::string::npos);
    CHECK(core_h.find("::std::smatch") == ::std::string::npos);
    CHECK(core_h.find("sregex_iterator(") == ::std::string::npos);
    CHECK(core_cpp.find("#include <regex>") == ::std::string::npos);
    CHECK(core_cpp.find("::std::regex") == ::std::string::npos);
    CHECK(engine_h.find("#include <regex>") == ::std::string::npos);
    CHECK(core_h.find("#include \"yeet_core_regex.h\"") != ::std::string::npos);
    CHECK(core_h.find("YEET_CORE_REGEX_MAX_INPUT") == ::std::string::npos);     // the caps are gone
    CHECK(core_h.find("YEET_CORE_REGEX_MAX_PATTERN") == ::std::string::npos);
    // nothing in the engine comes from a vendor: no RE2, Abseil or PCRE include
    CHECK(engine_h.find("re2/") == ::std::string::npos);
    CHECK(engine_h.find("absl/") == ::std::string::npos);
    CHECK(engine_h.find("pcre") == ::std::string::npos);
}
