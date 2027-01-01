// test_regex_differential.cpp — the correctness bar for yeet_core_regex.h (project "Sieve")
//
// The old engine (libstdc++'s std::regex, ECMAScript grammar) is the oracle for
// everything it can run in bounded time: for each (pattern, flags, subject) both
// engines run and must agree on the match count and, for every match, on
// start, end and every group's text AND presence (an unmatched optional group is
// "did not participate", not empty — the distinction is kept).
//
// Three layers of cases:
//   1. every distinct pattern in the tree (the 44 call sites) × a dozen subjects;
//   2. a hand list of priority cases (leftmost-first, greedy vs lazy, nested
//      groups, anchors with and without m, empty matches, UTF-8 bytes);
//   3. a generated corpus: a random pattern over the supported grammar (depth
//      ≤ 4, classes from a fixed alphabet, counts ≤ 3) × a random subject over
//      {a, b, c, \n, é} as bytes (up to YEET_REGEX_SUBJECT_MAX bytes, default
//      12), YEET_REGEX_CORPUS pairs (default 5000) from a fixed seed
//      (YEET_REGEX_SEED, default 20261113), the seed printed so a failure
//      reproduces.
// The oracle runs under a 100 ms per-case guard; a case it cannot finish is
// dropped from comparison and logged (it is a ReDoS case, which the regression
// suite covers).
//
// Where the oracle is WRONG and the new engine is right, the case is pinned
// against the ECMA-262 text instead (the last section): libstdc++ allows one
// extra empty iteration of a quantified sub-pattern whose body can match the
// empty string, so its captures (and, for `(|a)*`, even its spans) disagree with
// RepeatMatcher's rule "if min = 0 and y's endIndex = x's endIndex, return
// failure" (ECMA-262 §22.2.2.3.1). The generator therefore never puts a nullable
// body under a quantifier; the hand pins below cover that ground.

#include <catch2/catch_all.hpp>
#include "yeet_core.h"

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <mutex>
#include <random>
#include <regex>
#include <thread>

using namespace ::Yeet::Core;
namespace yr = ::Yeet::Core::regex;

// ── Shapes ────────────────────────────────────────────────────────────────────

struct Cap { bool matched; ::std::string text; };
struct Found { int64_t start, end; ::std::vector<Cap> groups; };   // groups: 1…n
struct Result {
    bool error = false;          // the pattern was rejected
    ::std::string message;
    ::std::vector<Found> matches;
};

static ::std::string show(const ::std::string& s) {
    ::std::string o = "\"";
    for (unsigned char c : s) {
        if (c == '\n') o += "\\n";
        else if (c == '\r') o += "\\r";
        else if (c == '\t') o += "\\t";
        else if (c < 0x20 || c == 0x7f) { char b[8]; ::std::snprintf(b, sizeof b, "\\x%02X", c); o += b; }
        else o += (char)c;
    }
    return o + "\"";
}

static ::std::string show(const Result& r) {
    if (r.error) return "ERROR(" + r.message + ")";
    ::std::string o;
    for (const Found& f : r.matches) {
        o += "[" + ::std::to_string(f.start) + "," + ::std::to_string(f.end);
        for (size_t g = 0; g < f.groups.size(); g++)
            o += " g" + ::std::to_string(g + 1) + "=" + (f.groups[g].matched ? show(f.groups[g].text) : ::std::string("undef"));
        o += "] ";
    }
    return o.empty() ? "(no match)" : o;
}

static bool same(const Result& a, const Result& b) {
    if (a.error != b.error) return false;
    if (a.error) return true;   // both rejected the pattern: agreement (messages differ by design)
    if (a.matches.size() != b.matches.size()) return false;
    for (size_t i = 0; i < a.matches.size(); i++) {
        const Found& x = a.matches[i];
        const Found& y = b.matches[i];
        if (x.start != y.start || x.end != y.end || x.groups.size() != y.groups.size()) return false;
        for (size_t g = 0; g < x.groups.size(); g++)
            if (x.groups[g].matched != y.groups[g].matched || (x.groups[g].matched && x.groups[g].text != y.groups[g].text)) return false;
    }
    return true;
}

// ── The two engines ───────────────────────────────────────────────────────────

// std::regex, iterated with the standard's regex_iterator stepping rule
// ([re.regiter.incr]) written out: after a non-empty match the search resumes at
// its end; after an empty match at p, a NON-empty match anchored at p is tried
// first, then the search resumes at p + 1; an empty match at the end is the
// last. One correction to what std::sregex_iterator itself does: its first
// retry after an empty match omits match_prev_avail, so ^, \b and \B at that
// position see a false beginning of input (/\B.{0,2}?/ on "aa" loses the match
// at [1,2]). ECMA-262 matches against the whole input (§22.2.7.2 RegExpBuiltinExec
// with lastIndex; IsWordChar and the ^ assertion read Input[e - 1]), so the
// previous byte is always available here.
static Result run_oracle_now(const ::std::string& pat, yr::Flags flags, const ::std::string& s) {
    Result r;
    try {
        auto opts = ::std::regex_constants::ECMAScript;
        if (flags.icase) opts |= ::std::regex_constants::icase;
        if (flags.multiline) opts |= ::std::regex_constants::multiline;
        ::std::regex re(pat, opts);
        const size_t n = s.size();
        auto search = [&](size_t from, ::std::regex_constants::match_flag_type extra, Found& out) -> bool {
            auto fl = ::std::regex_constants::match_default | extra;
            if (from > 0) fl |= ::std::regex_constants::match_prev_avail;
            ::std::smatch m;
            if (!::std::regex_search(s.begin() + (ptrdiff_t)from, s.end(), m, re, fl)) return false;
            out = Found{ (int64_t)(from + (size_t)m.position(0)), (int64_t)(from + (size_t)m.position(0) + (size_t)m.length(0)), {} };
            for (size_t g = 1; g < m.size(); g++) out.groups.push_back(Cap{ m[g].matched, m[g].str() });
            return true;
        };
        Found f;
        if (!search(0, ::std::regex_constants::match_default, f)) return r;
        while (true) {
            r.matches.push_back(f);
            size_t next;
            if (f.end == f.start) {
                if ((size_t)f.end >= n) break;
                if (search((size_t)f.end, ::std::regex_constants::match_not_null | ::std::regex_constants::match_continuous, f)) continue;
                next = (size_t)f.end + 1;
            } else {
                next = (size_t)f.end;
            }
            if (!search(next, ::std::regex_constants::match_default, f)) break;
        }
    } catch (const ::std::regex_error& e) {
        r.error = true; r.message = e.what();
    }
    return r;
}

// The oracle under a wall-clock guard. A backtracker can take forever; the
// thread is left to finish on its own (the subjects here are short) and the
// case is dropped.
static int g_oracle_dropped = 0;
static bool run_oracle(const ::std::string& pat, yr::Flags flags, const ::std::string& s, Result& out, ::std::chrono::milliseconds budget = ::std::chrono::milliseconds(100)) {
    struct Shared { ::std::mutex m; ::std::condition_variable cv; bool done = false; Result r; };
    auto sh = ::std::make_shared<Shared>();
    ::std::thread([sh, pat, flags, s]() {
        Result r = run_oracle_now(pat, flags, s);
        ::std::lock_guard<::std::mutex> lk(sh->m);
        sh->r = ::std::move(r);
        sh->done = true;
        sh->cv.notify_all();
    }).detach();
    ::std::unique_lock<::std::mutex> lk(sh->m);
    if (!sh->cv.wait_for(lk, budget, [&] { return sh->done; })) {
        g_oracle_dropped++;
        WARN("oracle (std::regex) exceeded " << budget.count() << " ms on /" << pat << "/ " << show(s) << " — dropped from comparison (a ReDoS case)");
        return false;
    }
    out = sh->r;
    return true;
}

static Result run_engine(const ::std::string& pat, yr::Flags flags, const ::std::string& s) {
    Result r;
    try {
        yr::Program prog = yr::compile(pat, flags);
        for (const auto& m : yr::find_all(prog, s)) {
            Found f{ m[0].start, m[0].end, {} };
            for (size_t g = 1; g < m.size(); g++)
                f.groups.push_back(Cap{ m[g].matched(), m[g].matched() ? s.substr((size_t)m[g].start, (size_t)(m[g].end - m[g].start)) : ::std::string() });
            r.matches.push_back(::std::move(f));
        }
    } catch (const yr::Error& e) {
        r.error = true; r.message = e.what();
    }
    return r;
}

// One differential case. Returns false (after reporting) on disagreement.
static bool agree(const ::std::string& pat, yr::Flags flags, const ::std::string& s, const char* origin) {
    Result oracle;
    if (!run_oracle(pat, flags, s, oracle)) return true;   // dropped, logged
    Result engine = run_engine(pat, flags, s);
    if (same(oracle, engine)) return true;
    FAIL_CHECK(origin << ": /" << pat << "/" << (flags.icase ? "i" : "") << (flags.multiline ? "m" : "")
               << " on " << show(s) << "\n    std::regex: " << show(oracle) << "\n    yeet_core_regex: " << show(engine));
    return false;
}

// A pattern as a Yeet program writes it ("/…/flags" or verbatim), through the
// same splitter yeet_string_matches uses.
static bool agree_yeet(const ::std::string& yeet_pattern, const ::std::string& s, const char* origin) {
    yr::Delimited d = yr::split_delimited(yeet_pattern);
    return agree(d.pattern, d.flags, s, origin);
}

// ── 1. Every pattern in the tree ──────────────────────────────────────────────

// Every distinct `matches:` argument in the tree (Core tests, the
// two demos, cli/src/Version.yeet and Validator.yeet), as written in Yeet.
static const char* const kTreePatterns[] = {
    "/[0-9]+/", "/hello/i", "/([0-9]{4})-([0-9]{2})-([0-9]{2})/", "[0-9]+", "/world/", "/a/b",
    "/^[a-zA-Z0-9_.]+@[a-zA-Z0-9_.]+\\.[a-z]{2,}$/", "/^[0-9]+\\.[0-9]+\\.[0-9]+$/", "[0-9]", "/world$/",
    "/pattern/flags", "/hello/", "/abc/i", "/abc", "/a*/", "/^world/", "/^hello/", "/^[a-z]+/m",
    "/^[A-Z][A-Za-z0-9]*$/", "/^[0-9]+(\\.[0-9]+){0,2}$/", "/[invalid/", "/[a-z]/",
    // test_core_text.cpp's own patterns
    "(\\w+)=(\\w+)", "/", "(unclosed", "a",
};

static const char* const kTreeSubjects[] = {
    "", "a", "abc 123 def 456", "no digits here", "hello world", "Hello WORLD hello world", "Hello hello HELLO",
    "alpha\nbeta\ngamma", "Today is 2026-03-28 and tomorrow is 2026-03-29", "user@example.com", "not-an-email",
    "also@bad", "1.2.3", "1.2.3.4", "7", "x/a/by", "a/b/c", "/abc", "ABC", "héllo wörld", "a1 bb22 ccc333",
    "key=value; k2=v2", "\n\n", "2026-13-99-00", "aXa", "a1b22c333", "Foo9Bar", "fooBar", "\r\nline\r\n", "pattern/flags",
};

TEST_CASE("differential — every in-tree pattern agrees with std::regex", "[regex][differential][tree]") {
    for (const char* pat : kTreePatterns)
        for (const char* s : kTreeSubjects)
            agree_yeet(pat, s, "tree");
}

// ── 2. Priority and edge cases, by hand ───────────────────────────────────────

struct HandCase { const char* pat; const char* flags; const char* subject; };

// None of these puts a nullable body under a quantifier (see the header note).
static const HandCase kHandCases[] = {
    {"a|ab", "", "ab"}, {"ab|a", "", "ab"}, {"(a|ab)(c|bcd)(d*)", "", "abcd"}, {"(ab|a)(bc|c)?", "", "abc"},
    {"(a|b)*c", "", "ababc"}, {"(a|b)*", "", "ab"}, {"(?:(a)|b)*", "", "ab"}, {"((a)|b)+", "", "ab"}, {"((a)|b)+", "", "ba"},
    {"(a)|(b)|(c)", "", "abc"}, {"(a)|(b)", "", "b"}, {"(a)?(b)?", "", "b"}, {"(a)*(b)*", "", "ab"}, {"(a)*b", "", "b"}, {"(a)?b", "", "b"},
    {"x*", "", ""}, {"x*", "", "xx"}, {"a*", "", "abc"}, {"a*?", "", "aa"}, {"a??", "", "a"}, {"|a", "", "a"}, {"a|", "", "b"}, {"a|b|", "", "c"},
    {"(?:)", "", "ab"}, {"()", "", "a"}, {"(|)", "", "a"}, {"a{0}", "", "a"}, {"(a){0}", "", "a"}, {"x{0,0}", "", "x"},
    {"a+", "", "aaa"}, {"a+?", "", "aaa"}, {"(a+?)(a*)", "", "aaa"}, {"(a+)(a*)", "", "aaa"}, {"a{1,2}?", "", "aaa"}, {"a{2}?", "", "aaaa"},
    {"a{2}", "", "aaaaa"}, {"a{2,}", "", "aaaaa"}, {"a{2,3}", "", "aaaaaaa"}, {"(a+)+b", "", "aaab"}, {"(a+)+b", "", "aaa"},
    {"(?:ab)*c", "", "ababc"}, {"(ab)*c", "", "ababc"}, {"(a)+", "", "aa"}, {"(a*)+", "", "b"}, {"(a*){2}", "", "aa"}, {"(a*){2}", "", "b"},
    {"^", "", "a\nb"}, {"^", "m", "a\nb"}, {"$", "", "a\nb"}, {"$", "m", "a\nb"}, {"$", "", "a\n"}, {"$", "m", "a\n"}, {"^", "m", "\n"},
    {"^$", "", ""}, {"^$", "m", "a\n\nb"}, {"^a", "m", "\ra"}, {"a$", "m", "a\r"}, {"^[a-z]+", "m", "alpha\nbeta\ngamma"}, {"^[a-z]+", "", "alpha\nbeta"},
    {"\\b", "", "ab cd"}, {"\\B", "", "ab cd"}, {"\\b", "", ""}, {"\\B", "", ""}, {"\\B", "", "a"}, {"\\b\\w", "", "ab cd"}, {"\\bb", "m", "a\nb"},
    {"\\w+\\b", "", "héllo wörld"}, {"\\b[a-z]+\\b", "", "the cat_dog sat"},
    {".", "", "a\nb"}, {".", "", "\r"}, {"[^\\n]", "", "a\nb"}, {"[^a]", "", "a\nb"}, {".", "", "é"}, {"[é]", "", "é"}, {"é", "", "café"}, {"\\w+", "", "héllo"},
    {"\\d\\w\\s", "", "1a "}, {"\\s+", "", "a\t\n\v\f\r b"}, {"[\\s\\S]", "", "a\n"}, {"[\\w-]", "", "-"}, {"[^\\W]", "", "a_"}, {"\\W", "", "a-"}, {"\\S", "", " a"}, {"\\D", "", "1a"},
    {"[^\\d\\s]", "", "a1 "}, {"[\\d]", "", "1a"}, {"[a-]", "", "-"}, {"[-a]", "", "-"}, {"[a-c-e]", "", "-e"}, {"[\\d-]", "", "-"}, {"[[]", "", "["}, {"[a-a]", "", "a"}, {"[]a]", "", "a]"}, {"[^]a]", "", "b"},
    {"\\x41", "", "A"}, {"\\u0041", "", "A"}, {"\\/", "", "/"}, {"\\-", "", "-"}, {"]", "", "]"}, {"}", "", "}"}, {"\\0", "", "a0"}, {"[\\b]", "", "\b"}, {"\\e", "", "e"}, {"\\q", "", "q"},
    {"\\n", "", "a\nb"}, {"a\\.b", "", "a.b axb"}, {"\\t", "", "\t"},
    {"[A-Z]", "i", "a"}, {"[^a]", "i", "A"}, {"[^a]", "i", "b"}, {"hello", "i", "Hello HELLO hello"}, {"[a-z]+", "i", "Hello World"}, {"\\w+", "i", "Hello"}, {"É", "i", "é"},
    {"(a)(b)(c)(d)(e)(f)(g)(h)(i)(j)", "", "abcdefghij"}, {"(a)(?:b)(c)", "", "abc"}, {"((a)(b))(c)", "", "abc"}, {"(a(b(c)))", "", "abc"},
    {"(a|b)(c|d)", "", "ac bd ad"}, {"(ab|cd)+", "", "abcdab"}, {"a(?:b|c)*d", "", "abcbd"},
    // the C7 delimited form, verbatim patterns with slashes
    {"/a/b", "", "x/a/by"}, {"/", "", "a/b/c"},
};

TEST_CASE("differential — priority, anchors, classes and escapes agree with std::regex", "[regex][differential][hand]") {
    for (const HandCase& c : kHandCases) {
        yr::Flags f;
        for (const char* p = c.flags; *p; p++) { if (*p == 'i') f.icase = true; if (*p == 'm') f.multiline = true; }
        agree(c.pat, f, c.subject, "hand");
    }
}

TEST_CASE("differential — both engines reject the same malformed patterns", "[regex][differential][errors]") {
    static const char* const kBad[] = {
        "(", ")", "[", "*", "+a", "?a", "a|*", "(*)", "a{,2}", "a{2,1}", "a{", "a{1", "a{1,2", "{", "\\x4", "\\x", "\\xZZ", "\\u004",
        "[z-a]", "[\\d-z]", "[a-\\d]", "(?", "(?<n>a)", "(?P<n>a)", "(?>a)", "(?i)a", "a\\", "x{3,2}", "x{99999999999}",
    };
    for (const char* pat : kBad) agree(pat, yr::Flags{}, "a", "errors");
}

// ── 3. The generated corpus ───────────────────────────────────────────────────

struct Gen {
    ::std::mt19937_64 rng;
    explicit Gen(uint64_t seed) : rng(seed) {}
    int pick(int n) { return (int)(rng() % (uint64_t)n); }
    bool chance(int percent) { return pick(100) < percent; }

    struct Piece { ::std::string text; bool nullable; bool assertion; };

    Piece literal() {
        static const char* const lits[] = {"a", "b", "c", "\\n", "\\x61", "\\u0062"};
        return Piece{lits[pick(6)], false, false};
    }
    Piece cls() {
        static const char* const classes[] = {"[ab]", "[^a]", "[a-c]", "[^\\n]", "\\d", "\\w", "\\s", "\\W", "\\S", ".", "[\\wb]", "[a-bc]"};
        return Piece{classes[pick(12)], false, false};
    }
    Piece assertion() {
        static const char* const as[] = {"^", "$", "\\b", "\\B"};
        return Piece{as[pick(4)], true, true};
    }
    Piece atom(int depth) {
        int r = pick(100);
        if (depth == 0 || r < 40) return literal();
        if (r < 65) return cls();
        if (r < 90) {
            Piece inner = alt(depth - 1);
            bool capturing = chance(70);
            return Piece{(capturing ? "(" : "(?:") + inner.text + ")", inner.nullable, false};
        }
        return assertion();
    }
    Piece repeat(int depth) {
        Piece a = atom(depth);
        if (a.assertion || !chance(50)) return a;
        // Never a nullable body under a quantifier: the oracle is unreliable there (see the header note).
        if (a.nullable) return a;
        static const char* const qs[] = {"*", "+", "?", "{2}", "{1,}", "{1,3}", "{0,2}", "{2,3}", "{0,1}", "{3}"};
        int q = pick(10);
        ::std::string quant = qs[q];
        bool min_zero = (q == 0 || q == 2 || q == 6 || q == 8);
        if (chance(25)) quant += "?";   // lazy
        return Piece{a.text + quant, min_zero, false};
    }
    Piece concat(int depth) {
        int n = 1 + pick(3);
        Piece out{"", true, false};
        for (int i = 0; i < n; i++) { Piece p = repeat(depth); out.text += p.text; out.nullable = out.nullable && p.nullable; }
        return out;
    }
    Piece alt(int depth) {
        int n = chance(30) ? 2 + pick(2) : 1;
        Piece out{"", false, false};
        for (int i = 0; i < n; i++) { Piece p = concat(depth); if (i) out.text += "|"; out.text += p.text; out.nullable = out.nullable || p.nullable; }
        return out;
    }
    int subject_max = 12;   // YEET_REGEX_SUBJECT_MAX
    ::std::string subject() {
        static const char* const alphabet[] = {"a", "b", "c", "\n", "é", "A", " "};
        int n = pick(subject_max + 1);
        ::std::string s;
        for (int i = 0; i < n; i++) s += alphabet[pick(chance(80) ? 5 : 7)];
        return s;
    }
};

static uint64_t env_u64(const char* name, uint64_t dflt) {
    const char* v = ::std::getenv(name);
    if (!v || !*v) return dflt;
    return ::std::strtoull(v, nullptr, 10);
}

TEST_CASE("differential — a generated corpus agrees with std::regex (fixed seed)", "[regex][differential][corpus]") {
    const uint64_t seed = env_u64("YEET_REGEX_SEED", 20261113);
    const uint64_t pairs = env_u64("YEET_REGEX_CORPUS", 5000);
    INFO("seed " << seed << " (YEET_REGEX_SEED), " << pairs << " pairs (YEET_REGEX_CORPUS)");
    Gen gen(seed);
    gen.subject_max = (int)env_u64("YEET_REGEX_SUBJECT_MAX", 12);
    int disagreements = 0, compared = 0;
    g_oracle_dropped = 0;
    for (uint64_t i = 0; i < pairs; i++) {
        Gen::Piece p = gen.alt(4);
        yr::Flags f; f.icase = gen.chance(20); f.multiline = gen.chance(25);
        ::std::string s = gen.subject();
        Result oracle;
        if (!run_oracle(p.text, f, s, oracle)) continue;
        compared++;
        Result engine = run_engine(p.text, f, s);
        if (!same(oracle, engine)) {
            disagreements++;
            if (disagreements <= 25) {
                FAIL_CHECK("corpus seed " << seed << " case " << i << ": /" << p.text << "/" << (f.icase ? "i" : "") << (f.multiline ? "m" : "")
                           << " on " << show(s) << "\n    std::regex: " << show(oracle) << "\n    yeet_core_regex: " << show(engine));
            }
        }
    }
    WARN("corpus: seed " << seed << ", " << compared << " pairs compared, " << g_oracle_dropped << " dropped (oracle over budget), " << disagreements << " disagreement(s)");
    REQUIRE(disagreements == 0);
    REQUIRE(compared >= (int)(pairs * 9 / 10));   // the oracle must have finished nearly all of them
}

// ── 4. Where the oracle is wrong: pinned to ECMA-262 ─────────────────────────
//
// libstdc++'s std::regex lets a quantified sub-pattern run ONE extra empty
// iteration (its loop-guard counts visits rather than progress), so for a body
// that can match the empty string it reports the capture of that empty
// iteration — and for `(|a)*` even stops the whole match there. ECMA-262
// §22.2.2.3.1 RepeatMatcher step "if min = 0 and y's endIndex = x's endIndex,
// return failure" says an optional iteration that consumes nothing fails, so
// the capture is the last iteration that consumed input (or the group did not
// participate), and `(|a)*` on "aa" matches "aa". The engine's Mark/Check
// instructions implement that rule; these cases pin it.

struct Pin { const char* pat; const char* subject; const char* expect; };

static ::std::string engine_string(const char* pat, const char* s) {
    return show(run_engine(pat, yr::Flags{}, s));
}

TEST_CASE("empty iterations of a quantified group follow ECMA-262 RepeatMatcher, not libstdc++", "[regex][differential][spec]") {
    static const Pin pins[] = {
        {"(a*)*",      "aa",  "[0,2 g1=\"aa\"] [2,2 g1=undef] "},    // libstdc++: g1="" for both
        {"(a*)*",      "b",   "[0,0 g1=undef] [1,1 g1=undef] "},     // libstdc++: g1=""
        {"(a?)*",      "a",   "[0,1 g1=\"a\"] [1,1 g1=undef] "},
        {"(|a)*",      "aa",  "[0,2 g1=\"a\"] [2,2 g1=undef] "},     // libstdc++: five matches, the first empty
        {"(a|)*",      "aa",  "[0,2 g1=\"a\"] [2,2 g1=undef] "},
        {"(a{0,2})*",  "aaa", "[0,3 g1=\"a\"] [3,3 g1=undef] "},
        {"(a?){1,2}",  "a",   "[0,1 g1=\"a\"] [1,1 g1=\"\"] "},       // the mandatory iteration may be empty; the optional one may not
        {"(a*)?",      "b",   "[0,0 g1=undef] [1,1 g1=undef] "},
        {"()*",        "a",   "[0,0 g1=undef] [1,1 g1=undef] "},
        {"(a*)+",      "aa",  "[0,2 g1=\"aa\"] [2,2 g1=\"\"] "},      // first iteration is mandatory (min = 1): "" at the end is right
        {"(?:a*)*b",   "aab", "[0,3] "},                               // no capture: spans agree with libstdc++ anyway
    };
    for (const Pin& p : pins) {
        INFO("/" << p.pat << "/ on " << show(p.subject));
        CHECK(engine_string(p.pat, p.subject) == p.expect);
    }
}

// After an empty match, the retry at the same position still sees the byte
// before it: std::sregex_iterator forgets it (no match_prev_avail on that one
// search), so it drops /\B.{0,2}?/'s match at [1,2] on "aa" and lets /^/ match
// mid-string. ECMA-262's assertions read Input[e - 1] whatever lastIndex is.
TEST_CASE("assertions after an empty match see the previous byte (ECMA-262), unlike std::sregex_iterator", "[regex][differential][spec]") {
    CHECK(engine_string("\\B.{0,2}?", "aa") == "[1,1] [1,2] ");
    CHECK(engine_string("\\Bc??", "acb") == "[1,1] [1,2] [2,2] ");
    CHECK(engine_string("^.{2}?a{0,2}|ca{0,2}?|\\b", "\nacb") == "[1,1] [2,3] [4,4] ");
    // and with the Yeet-facing loop, end to end
    MatchResult r = yeet_string_matches("aa", "\\B.{0,2}?");
    REQUIRE(r.count == 2);
    CHECK(r.matches[1].start == 1);
    CHECK(r.matches[1].end == 2);
}

// Captures inside a repeated group keep the last iteration that set them
// (`(?:(a)|b)*` on "ab" gives g1 = "a"): libstdc++, Perl, PCRE, Go and Rust all
// do this; ECMA-262 alone resets them each iteration. The engine follows the
// oracle here, and the differential cases above already check it — this pins
// the choice so a future "fix" is a deliberate one.
TEST_CASE("captures inside a repeated group keep the last iteration that set them (Perl rule, as std::regex)", "[regex][differential][spec]") {
    CHECK(engine_string("(?:(a)|b)*", "ab") == "[0,2 g1=\"a\"] [2,2 g1=undef] ");
    CHECK(engine_string("((a)|b)+", "ab") == "[0,2 g1=\"b\" g2=\"a\"] ");
}

// ── 5. The Yeet-facing shape, end to end ──────────────────────────────────────

TEST_CASE("yeet_string_matches agrees with the oracle's iterator on the in-tree patterns", "[regex][differential][yeet]") {
    for (const char* pat : kTreePatterns) {
        yr::Delimited d = yr::split_delimited(pat);
        for (const char* s : kTreeSubjects) {
            Result oracle;
            if (!run_oracle(d.pattern, d.flags, s, oracle)) continue;
            MatchResult r;
            bool threw = false;
            try { r = yeet_string_matches(s, pat); } catch (const Exception&) { threw = true; }
            INFO("pattern " << pat << " on " << show(s));
            REQUIRE(threw == oracle.error);
            if (threw) continue;
            REQUIRE(r.count == (int64_t)oracle.matches.size());
            REQUIRE(r.isMatch == !oracle.matches.empty());
            for (size_t i = 0; i < oracle.matches.size(); i++) {
                CHECK(r.matches[i].start == oracle.matches[i].start);
                CHECK(r.matches[i].end == oracle.matches[i].end);
                CHECK(r.matches[i].value == ::std::string(s).substr((size_t)oracle.matches[i].start, (size_t)(oracle.matches[i].end - oracle.matches[i].start)));
                REQUIRE(r.matches[i].groups.size() == oracle.matches[i].groups.size());
                for (size_t g = 0; g < oracle.matches[i].groups.size(); g++)
                    CHECK(r.matches[i].groups[g] == oracle.matches[i].groups[g].text);   // an unmatched group is "" at the Yeet level, as before
            }
        }
    }
}
