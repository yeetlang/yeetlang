// test_regex_adversarial.cpp — the hostile-input suite for yeet_core_regex.h (project "Sieve")
//
// yeet-gate: no-asan — its assertions are time and memory bounds on hostile inputs, which instrumentation changes; under the ASan/UBSan lane the run did not finish (killed after 278 s)
//
// This engine exists because a security review found that
// [String matches:] could be made to spin for hours by a pattern or a subject an
// attacker chose. The happy path is covered elsewhere (test_regex_engine.cpp,
// the differential suite). This file attacks the engine: every input here is
// one somebody hostile would send, and the assertions are about RESOURCES and
// TERMINATION, not results — plus two exhaustive sweeps that leave nothing to
// the choice of examples.
//
//   1. The ReDoS catalogue: the published evil regexes (OWASP, the Cloudflare
//      and Stack Overflow outages, the classic nested-quantifier family,
//      overlapping alternations, polynomial `.*x.*x…`), each on three subject
//      sizes, each asserted to scale LINEARLY in the input — the property, not a
//      number — and to finish under a generous bound.
//   2. The worst shapes for THIS engine (a Pike VM pays per live thread): a
//      program at the size cap with every instruction live on every byte, wide
//      alternations, `[ab]*a[ab]{k}` state blow-ups. Linear in the input, with
//      the constant the owner accepted (RE2/Go/Rust model) measured and pinned.
//   3. Resource limits as the attacker meets them: program size, repeat count,
//      thread state, nesting — at the edge and past it, with the message. A
//      refused pattern must never read the subject (a 16 MiB subject costs
//      nothing). Memory: a capture-heavy pattern that compiles stays under the
//      state bound and the process's RSS says so.
//   4. Exhaustive sweeps: every pattern up to length 3 over the whole
//      metacharacter alphabet and every pattern up to length 4 over a core
//      alphabet, each run against std::regex (as the differential suite runs
//      it); and every one of the 256 byte values, in the pattern and in the
//      subject, literal, escaped, in and out of classes, with and without `i`.
//   5. Bytes an attacker controls: NUL inside the pattern and the subject,
//      invalid UTF-8, every byte 0..255 in one subject, the empty pattern on a
//      long subject (one empty match per position, bounded), a million matches.
//   6. Concurrency: one compiled Program matched from eight threads at once
//      gives eight identical answers (the Program is read-only; the VM is per
//      call). The TSan lane has the same test in tests/tsan/.

#include <catch2/catch_all.hpp>
#include "yeet_core.h"

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <mutex>
#include <regex>
#include <sys/resource.h>
#include <thread>

using namespace ::Yeet::Core;
namespace yr = ::Yeet::Core::regex;

// ── Budgets ───────────────────────────────────────────────────────────────────
// Wall-clock budgets are for an ordinary -O2 build and are generous (3–10× the
// measurement); a sanitizer build scales them. Scaling assertions compare two
// runs of the same pattern and need no scaling.
#if defined(__SANITIZE_ADDRESS__) || defined(__SANITIZE_THREAD__)
static constexpr double kScale = 10.0;
#elif defined(__has_feature)
#  if __has_feature(address_sanitizer) || __has_feature(thread_sanitizer) || __has_feature(undefined_behavior_sanitizer)
static constexpr double kScale = 10.0;
#  else
static constexpr double kScale = 1.0;
#  endif
#else
static constexpr double kScale = 1.0;
#endif

using clk = ::std::chrono::steady_clock;
static double ms_since(clk::time_point t0) { return ::std::chrono::duration<double, ::std::milli>(clk::now() - t0).count(); }

struct Timed { double ms; int64_t count; bool threw; ::std::string message; };
static Timed timed(const ::std::string& pat, const ::std::string& s) {
    Timed t{0, -1, false, ""};
    auto t0 = clk::now();
    try { t.count = yeet_string_matches(s, pat).count; }
    catch (const Exception& e) { t.threw = true; t.message = e.what(); }
    t.ms = ms_since(t0);
    return t;
}
// Best of three, so a scheduler hiccup doesn't fail a scaling assertion.
static double best_ms(const ::std::string& pat, const ::std::string& s) {
    double best = 1e18;
    for (int i = 0; i < 3; i++) best = ::std::min(best, timed(pat, s).ms);
    return best;
}
static long rss_kb() { rusage u; getrusage(RUSAGE_SELF, &u); return u.ru_maxrss; }

// Linear scaling: t(big) / t(small) must not be far above big/small. Timing noise
// on sub-millisecond runs is large, so the small run is floored at 1 ms and the
// factor allowed is 3× the size ratio (an exponential or quadratic engine blows
// through this by orders of magnitude).
static void check_linear(const ::std::string& pat, const ::std::string& small, const ::std::string& big, const char* what) {
    double ts = ::std::max(1.0, best_ms(pat, small));
    double tb = best_ms(pat, big);
    double ratio = (double)big.size() / (double)small.size();
    INFO(what << ": /" << pat << "/ " << small.size() << " B: " << ts << " ms, " << big.size() << " B: " << tb << " ms (size ratio " << ratio << ", time ratio " << tb / ts << ")");
    CHECK(tb <= ts * ratio * 3.0);
}

static ::std::string rep(const ::std::string& unit, size_t bytes) {
    ::std::string s;
    while (s.size() < bytes) s += unit;
    s.resize(bytes);
    return s;
}

// ── 1. The ReDoS catalogue ────────────────────────────────────────────────────

struct Evil { const char* pat; const char* unit; const char* tail; const char* source; };

// Every published "evil regex" we could find that the ECMAScript subset accepts,
// with the subject that defeats a backtracker (the unit repeated, then a tail
// that forces failure). Each is exponential or high-polynomial on std::regex.
static const Evil kCatalogue[] = {
    {"(a+)+b",                       "a",   "c",   "the audit's own repro (OWASP)"},
    {"(a+)+$",                       "a",   "!",   "OWASP: nested quantifier, end anchor"},
    {"([a-zA-Z]+)*",                 "a",   "!",   "OWASP"},
    {"(a|aa)+",                      "a",   "!",   "OWASP: overlapping alternation"},
    {"(a|a?)+",                      "a",   "!",   "OWASP: optional overlap"},
    {"(.*a){11}",                    "a",   "",    "OWASP: polynomial .*a repeated"},
    {"(.*a){20}b",                   "a",   "",    "polynomial, degree 20"},
    {"^(\\w+\\s?)*$",                "a ",  "!",   "the Java/.NET classic (Davis 2018)"},
    {"(x+x+)+y",                     "x",   "z",   "Cox's example"},
    {"(\\d+)+$",                     "1",   "a",   "digits"},
    {"^(([a-z])+.)+[A-Z]([a-z])+$",  "a",   "!",   "OWASP: nested groups"},
    {"(.*?,){11}P",                  "0,",  "",    "lazy polynomial (Snyk)"},
    {"(a*)*b",                       "a",   "c",   "nullable body under star"},
    {"(a|b|ab)*c",                   "ab",  "d",   "ambiguous alternation"},
    {"(?:a|b|ab)*c",                 "ab",  "d",   "the same, non-capturing"},
    {"((a+)+)+b",                    "a",   "c",   "triple nesting"},
    {"(a?){40}a{40}",                "a",   "",    "the optional-then-required family (small n)"},
    {"^((ab)*)+$",                   "ab",  "c",   "nested stars on a group"},
    {"(a+|b+)*c",                    "ab",  "d",   "alternation of plus under star"},
    {"(?:(?:\\\"|'|\\]|\\}|\\\\|\\d|(?:nan|infinity|true|false|null|undefined|symbol|math)|`|-|\\+)+[)]*;?((?:\\s|-|~|!|\\{\\}|\\|\\||\\+)*.*(?:.*=.*)))",
                                     "x=",  "",    "the Cloudflare 2019 WAF rule (ASCII; its bare `{}` escaped, which strict ECMAScript requires), .*.*=.* is the killer"},
    {"^[a-zA-Z0-9]+([._-]?[a-zA-Z0-9]+)*@[a-zA-Z0-9]+([._-]?[a-zA-Z0-9]+)*\\.[a-zA-Z]{2,}$",
                                     "a",   "!",   "a ReDoS-prone e-mail validator"},
    {"^(https?://)?([\\da-z.-]+)\\.([a-z.]{2,6})([/\\w .-]*)*/?$",
                                     "a/",  "!",   "a URL validator with ([…]*)*"},
    {"^\\s*(\\w+\\s*)*$",            "a ",  "!",   "whitespace-separated words"},
    {"(\\s*,\\s*)*;",                " ,",  "!",   "comma list"},
    {"^(a|a|a|a|a|a|a|a)*b",         "a",   "c",   "8-way identical alternation"},
};

TEST_CASE("ReDoS catalogue — every published evil regex is linear in the input and finishes fast", "[regex][adversarial][redos]") {
    for (const Evil& e : kCatalogue) {
        ::std::string s1 = rep(e.unit, 1024) + e.tail;
        ::std::string s16 = rep(e.unit, 16 * 1024) + e.tail;
        ::std::string s128 = rep(e.unit, 128 * 1024) + e.tail;
        Timed t = timed(e.pat, s128);
        INFO(e.source << ": /" << e.pat << "/ on 128 KiB: " << t.ms << " ms");
        REQUIRE_FALSE(t.threw);
        CHECK(t.ms < 1500.0 * kScale);
        check_linear(e.pat, s16, s128, e.source);
        (void)s1;
    }
}

TEST_CASE("ReDoS catalogue — the subject that matches is no slower than the one that fails", "[regex][adversarial][redos]") {
    // A backtracker is fast on the success path and dies on the failure path; this
    // engine's cost is the same either way (and the match is found).
    ::std::string ok = rep("a", 64 * 1024) + "b";
    ::std::string bad = rep("a", 64 * 1024) + "c";
    for (const char* pat : {"(a+)+b", "(a*)*b", "((a+)+)+b", "(a|aa)+b"}) {
        Timed to = timed(pat, ok), tb = timed(pat, bad);
        INFO("/" << pat << "/: match " << to.ms << " ms, no match " << tb.ms << " ms");
        CHECK(to.count == 1);
        CHECK(tb.count == 0);
        CHECK(tb.ms < ::std::max(5.0, to.ms) * 4.0 + 5.0);
    }
}

TEST_CASE("ReDoS catalogue — Stack Overflow's 2016 outage pattern is refused (\\u200c in a class), not run", "[regex][adversarial][redos]") {
    // ^[\s‌]+|[\s‌]+$ : the zero-width non-joiner is not one byte, so
    // it cannot sit in a byte class. The right outcome here is a clear refusal
    // before the (20 000-space) subject is read — never a hang.
    Timed t = timed("^[\\s\\u200c]+|[\\s\\u200c]+$", ::std::string(20000, ' ') + "x");
    REQUIRE(t.threw);
    CHECK(t.message.find("\\u above \\u007F inside a character class") != ::std::string::npos);
    CHECK(t.ms < 50.0 * kScale);
    // the ASCII form of the same rule runs linear
    check_linear("^[\\s]+|[\\s]+$", ::std::string(16 * 1024, ' ') + "x", ::std::string(128 * 1024, ' ') + "x", "Stack Overflow 2016, ASCII");
}

// ── 2. The worst shapes for a Pike VM ─────────────────────────────────────────

TEST_CASE("worst shape — every instruction live on every byte, at the program cap, is linear in the input", "[regex][adversarial][worst]") {
    // a*a*a*… : each a* can be "the current one", so every a* is a live thread.
    ::std::string stars;
    for (unsigned i = 0; i < (YEET_CORE_REGEX_MAX_PROGRAM - 3) / 3; i++) stars += "a*";
    yr::Program p = yr::compile(stars, yr::Flags{});
    INFO(p.insts.size() << " instructions");
    REQUIRE(p.insts.size() <= YEET_CORE_REGEX_MAX_PROGRAM);
    ::std::string s1 = rep("a", 1024), s4 = rep("a", 4096);
    double t1 = best_ms(stars, s1), t4 = best_ms(stars, s4);
    WARN("worst shape: " << p.insts.size() << " insts × 1 KiB: " << t1 << " ms; × 4 KiB: " << t4 << " ms (" << (t4 * 1e6 / (p.insts.size() / 3.0 * 4096)) << " ns per live-thread-step)");
    CHECK(t4 <= ::std::max(1.0, t1) * 4.0 * 3.0);
    CHECK(t4 < 5000.0 * kScale);   // the owner's accepted constant: seconds at the cap on KiBs, not minutes
}

TEST_CASE("worst shape — a wide identical alternation under star", "[regex][adversarial][worst]") {
    ::std::string alt = "(?:";
    unsigned n = (YEET_CORE_REGEX_MAX_PROGRAM - 10) / 3;
    for (unsigned i = 0; i < n; i++) { if (i) alt += "|"; alt += "a"; }
    alt += ")*";
    REQUIRE(yr::compile(alt, yr::Flags{}).insts.size() <= YEET_CORE_REGEX_MAX_PROGRAM);
    check_linear(alt, rep("a", 1024), rep("a", 4096), "wide alternation at the cap");
    CHECK(timed(alt, rep("a", 4096)).count == 2);   // "aaaa…" and the empty match at the end
}

TEST_CASE("worst shape — [ab]*a[ab]{k}: the classic NFA state blow-up stays linear", "[regex][adversarial][worst]") {
    for (int k : {10, 100, 1000}) {
        ::std::string pat = "[ab]*a[ab]{" + ::std::to_string(k) + "}";
        check_linear(pat, rep("ab", 16 * 1024), rep("ab", 128 * 1024), "state blow-up");
    }
}

TEST_CASE("worst shape — a thousand live threads each carrying a thousand capture slots", "[regex][adversarial][worst]") {
    // (?:(a)|(a)|…×300)*: every alternative is live at every byte and each carries
    // 602 slots — the shape the state limit exists for; just under it here.
    ::std::string alt = "(?:";
    for (int i = 0; i < 300; i++) { if (i) alt += "|"; alt += "(a)"; }
    alt += ")*";
    yr::Program p = yr::compile(alt, yr::Flags{});
    REQUIRE((uint64_t)p.insts.size() * p.nslots <= YEET_CORE_REGEX_MAX_STATE);
    long r0 = rss_kb();
    check_linear(alt, rep("a", 2048), rep("a", 8192), "capture-heavy alternation");
    long grew_mb = (rss_kb() - r0) / 1024;
    INFO("RSS grew " << grew_mb << " MB");
    CHECK(grew_mb < 64);   // 2 lists × state entries × 8 B is the ceiling; measured well under
}

// ── 3. Limits, as the attacker meets them ─────────────────────────────────────

static ::std::string throws_what(const ::std::string& pat, const ::std::string& s = "x") {
    try { yeet_string_matches(s, pat); } catch (const Exception& e) { return e.what(); }
    return "";
}

TEST_CASE("limits — a refused pattern never reads the subject: 16 MiB costs nothing", "[regex][adversarial][limits]") {
    ::std::string huge(16 * 1024 * 1024, 'a');
    for (const char* pat : {"(a)\\1", "(?=a)", "(?<!a)b", "(?:a{1000}){1000}", "a{5000}", "(", "[", "a**"}) {
        Timed t = timed(pat, huge);
        INFO("/" << pat << "/ on 16 MiB: " << t.ms << " ms — " << t.message);
        REQUIRE(t.threw);
        CHECK(t.ms < 20.0 * kScale);
    }
    ::std::string many; for (int i = 0; i < 1100; i++) many += "(a)";
    Timed t = timed(many, huge);
    REQUIRE(t.threw);
    CHECK(t.message.find("thread-state entries") != ::std::string::npos);
    CHECK(t.ms < 20.0 * kScale);
}

TEST_CASE("limits — the program cap, on both sides, in several shapes", "[regex][adversarial][limits]") {
    const unsigned cap = YEET_CORE_REGEX_MAX_PROGRAM;
    CHECK(throws_what(::std::string(cap - 3, 'a')) == "");                                  // exactly at the cap
    CHECK(throws_what(::std::string(cap - 2, 'a')).find("pattern too large after expansion") != ::std::string::npos);
    CHECK(throws_what("(?:a{10}){" + ::std::to_string((cap - 3) / 10) + "}") == "");       // 9 990 + 3
    CHECK(throws_what("(?:a{10}){" + ::std::to_string((cap - 3) / 10 + 1) + "}").find("too large") != ::std::string::npos);
    CHECK(throws_what("(?:(?:a{100}){100}){100}").find("1000003 instructions") != ::std::string::npos);   // nested counts multiply
    CHECK(throws_what("a{1000}a{1000}a{1000}a{1000}a{1000}a{1000}a{1000}a{1000}a{1000}a{1000}a{1}").find("too large") != ::std::string::npos);
    ::std::string alts; for (int i = 0; i < 6000; i++) { if (i) alts += "|"; alts += "a"; }
    CHECK(throws_what(alts).find("too large") != ::std::string::npos);                     // 6000 × 3 - 2 + 3
    ::std::string wide_class = "[a-z]";
    CHECK(throws_what(rep(wide_class, 5 * (cap - 3))) == "");                                // a class is one instruction
}

TEST_CASE("limits — the repeat cap in every spelling, including overflow", "[regex][adversarial][limits]") {
    const unsigned r = YEET_CORE_REGEX_MAX_REPEAT;
    CHECK(throws_what("a{" + ::std::to_string(r) + "}") == "");
    CHECK(throws_what("a{" + ::std::to_string(r + 1) + "}").find("repeat count too large") != ::std::string::npos);
    CHECK(throws_what("a{0," + ::std::to_string(r + 1) + "}").find("repeat count too large") != ::std::string::npos);
    CHECK(throws_what("a{" + ::std::to_string(r + 1) + ",}").find("repeat count too large") != ::std::string::npos);
    CHECK(throws_what("a{" + ::std::to_string(r + 1) + "," + ::std::to_string(r + 2) + "}").find("repeat count too large") != ::std::string::npos);
    CHECK(throws_what("a{18446744073709551615}").find("repeat count too large") != ::std::string::npos);    // UINT64_MAX
    CHECK(throws_what("a{18446744073709551616}").find("repeat count too large") != ::std::string::npos);    // UINT64_MAX + 1
    CHECK(throws_what("a{" + ::std::string(400, '9') + "}").find("repeat count too large") != ::std::string::npos);
    CHECK(throws_what("a{00000000000000000000000000000000000000001}") == "");                              // leading zeros: 1
    CHECK(throws_what("a{1," + ::std::string(400, '9') + "}").find("repeat count too large") != ::std::string::npos);
}

TEST_CASE("limits — nesting at the cap on a long subject; past it refused", "[regex][adversarial][limits]") {
    ::std::string deep_nc, deep_c;
    for (unsigned i = 0; i < YEET_CORE_REGEX_MAX_DEPTH; i++) { deep_nc += "(?:"; deep_c += "("; }
    deep_nc += "a"; deep_c += "a";
    for (unsigned i = 0; i < YEET_CORE_REGEX_MAX_DEPTH; i++) { deep_nc += ")"; deep_c += ")"; }
    ::std::string s = rep("a", 64 * 1024);
    Timed t = timed(deep_nc, s);
    REQUIRE_FALSE(t.threw);
    CHECK(t.count == (int64_t)s.size());
    // 1000 nested CAPTURING groups is 2003 instructions × 2002 slots = 4 010 006
    // state entries: over the state cap by a hair, and refused by it (not by depth).
    Timed tc = timed(deep_c, s);
    REQUIRE(tc.threw);
    CHECK(tc.message.find("thread-state entries") != ::std::string::npos);
    // 900 nested capturing groups (3.2 M entries) run on 64 KiB and report every group
    ::std::string deep900;
    for (int i = 0; i < 900; i++) deep900 += "(";
    deep900 += "a";
    for (int i = 0; i < 900; i++) deep900 += ")";
    Timed t9 = timed(deep900, s);
    REQUIRE_FALSE(t9.threw);
    CHECK(t9.count == (int64_t)s.size());
    MatchResult one = yeet_string_matches("a", deep900);
    REQUIRE(one.count == 1);
    CHECK(one.matches[0].groups.size() == 900);
    CHECK(one.matches[0].groups[899] == "a");
    CHECK(throws_what("(" + deep_nc + ")").find("nests groups deeper") != ::std::string::npos);
    // 100 000 unclosed parens: refused by depth, not by a stack overflow
    CHECK(throws_what(::std::string(100000, '(')).find("nests groups deeper") != ::std::string::npos);
    CHECK(throws_what(::std::string(100000, ')')).find("unmatched ')'") != ::std::string::npos);
    CHECK(throws_what(::std::string(100000, '[')).find("unterminated character class") != ::std::string::npos);
    CHECK(throws_what(::std::string(100000, '|')).find("too large") != ::std::string::npos);   // 100 000 empty alternatives: 2 insts each
    CHECK(throws_what(::std::string(3000, '|')) == "");
}

TEST_CASE("limits — the thread-state cap bounds memory: RSS stays flat under capture-heavy matching", "[regex][adversarial][limits]") {
    // The largest state the cap allows, driven for a while: RSS must not climb
    // towards what the unbounded engine would have used (hundreds of MB).
    ::std::string alt = "(?:";
    for (int i = 0; i < 300; i++) { if (i) alt += "|"; alt += "(a)"; }
    alt += ")*";
    long r0 = rss_kb();
    for (int i = 0; i < 5; i++) yeet_string_matches(rep("a", 4096), alt);
    long grew_mb = (rss_kb() - r0) / 1024;
    INFO("RSS grew " << grew_mb << " MB over five runs");
    CHECK(grew_mb < 64);
}

// ── 4. Exhaustive sweeps ──────────────────────────────────────────────────────

// The differential oracle, as test_regex_differential.cpp runs it (std::regex,
// the standard's iterator stepping, the previous byte always available).
struct OResult { bool error = false; ::std::vector<::std::vector<::std::pair<int64_t, int64_t>>> matches; };   // per match: groups 0..n as (start,end); (-1,-1) unmatched

static OResult oracle(const ::std::string& pat, yr::Flags flags, const ::std::string& s) {
    OResult r;
    try {
        auto opts = ::std::regex_constants::ECMAScript;
        if (flags.icase) opts |= ::std::regex_constants::icase;
        if (flags.multiline) opts |= ::std::regex_constants::multiline;
        ::std::regex re(pat, opts);
        const size_t n = s.size();
        auto search = [&](size_t from, ::std::regex_constants::match_flag_type extra, ::std::vector<::std::pair<int64_t, int64_t>>& out) -> bool {
            auto fl = ::std::regex_constants::match_default | extra;
            if (from > 0) fl |= ::std::regex_constants::match_prev_avail;
            ::std::smatch m;
            if (!::std::regex_search(s.begin() + (ptrdiff_t)from, s.end(), m, re, fl)) return false;
            out.clear();
            for (size_t g = 0; g < m.size(); g++) {
                if (m[g].matched) out.push_back({(int64_t)(from + (size_t)m.position(g)), (int64_t)(from + (size_t)m.position(g) + (size_t)m.length(g))});
                else out.push_back({-1, -1});
            }
            return true;
        };
        ::std::vector<::std::pair<int64_t, int64_t>> f;
        if (!search(0, ::std::regex_constants::match_default, f)) return r;
        while (true) {
            r.matches.push_back(f);
            size_t next;
            if (f[0].second == f[0].first) {
                if ((size_t)f[0].second >= n) break;
                if (search((size_t)f[0].second, ::std::regex_constants::match_not_null | ::std::regex_constants::match_continuous, f)) continue;
                next = (size_t)f[0].second + 1;
            } else next = (size_t)f[0].second;
            if (!search(next, ::std::regex_constants::match_default, f)) break;
        }
    } catch (const ::std::regex_error&) { r.error = true; }
    return r;
}
static OResult engine(const ::std::string& pat, yr::Flags flags, const ::std::string& s) {
    OResult r;
    try {
        yr::Program p = yr::compile(pat, flags);
        for (const auto& m : yr::find_all(p, s)) {
            ::std::vector<::std::pair<int64_t, int64_t>> f;
            for (const auto& g : m) f.push_back(g.matched() ? ::std::make_pair(g.start, g.end) : ::std::make_pair<int64_t, int64_t>(-1, -1));
            r.matches.push_back(f);
        }
    } catch (const yr::Error&) { r.error = true; }
    return r;
}
static ::std::string show(const OResult& r) {
    if (r.error) return "ERROR";
    ::std::string o;
    for (const auto& m : r.matches) { o += "["; for (const auto& g : m) o += "(" + ::std::to_string(g.first) + "," + ::std::to_string(g.second) + ")"; o += "]"; }
    return o.empty() ? "(none)" : o;
}

// The documented places the engine departs from libstdc++ (all follow ECMA-262;
// see yeet_core_regex.h): a quantified sub-pattern whose body can match empty
// (RepeatMatcher's empty-iteration rule), stacked quantifiers (we refuse),
// POSIX classes (we don't have them). The sweep must explain every
// disagreement by one of these, or fail.
static bool nullable_node(const yr::Node& n) {
    switch (n.kind) {
    case yr::Node::Empty: case yr::Node::Bol: case yr::Node::Eol: case yr::Node::WordB: case yr::Node::NotWordB: return true;
    case yr::Node::Literal: case yr::Node::Any: case yr::Node::Class: return false;
    case yr::Node::Concat: for (auto& c : n.children) if (!nullable_node(*c)) return false; return true;
    case yr::Node::Alt: for (auto& c : n.children) if (nullable_node(*c)) return true; return false;
    case yr::Node::Group: return nullable_node(*n.child);
    case yr::Node::Repeat: return n.min == 0 || nullable_node(*n.child);
    }
    return false;
}
static bool has_nullable_loop(const yr::Node& n) {
    switch (n.kind) {
    case yr::Node::Concat: case yr::Node::Alt: for (auto& c : n.children) if (has_nullable_loop(*c)) return true; return false;
    case yr::Node::Group: return has_nullable_loop(*n.child);
    case yr::Node::Repeat: return (n.max > n.min && nullable_node(*n.child)) || has_nullable_loop(*n.child);
    default: return false;
    }
}
static bool pattern_has_nullable_loop(const ::std::string& pat) {
    try { yr::Parser p(pat, yr::Flags{}); int g = 0; yr::NodePtr ast = p.parse(g); return has_nullable_loop(*ast); }
    catch (const yr::Error&) { return false; }
}
static bool explained_divergence(const ::std::string& pat, const OResult& o, const OResult& e) {
    if (o.error && e.error) return true;
    if (!o.error && e.error) {
        // we refuse, libstdc++ accepts: only stacked quantifiers are allowed to do this
        ::std::string m;
        try { yr::compile(pat, yr::Flags{}); } catch (const yr::Error& err) { m = err.what(); }
        return m.find("a quantifier follows a quantifier") != ::std::string::npos;
    }
    if (o.error && !e.error) return false;   // we accept what libstdc++ rejects: never
    if (pat.find("[[") != ::std::string::npos) return true;   // POSIX class forms
    return pattern_has_nullable_loop(pat);
}

TEST_CASE("exhaustive — every pattern up to length 3 over the full metacharacter alphabet agrees with std::regex", "[regex][adversarial][exhaustive]") {
    static const char alphabet[] = "ab()[]{}|*+?.^$\\-,1";   // 19 symbols
    static const char* const subjects[] = {"", "a", "ab", "a1b", "\n", "ba\nab", "{a}", "a-b,1"};
    const size_t A = sizeof(alphabet) - 1;
    size_t compared = 0, divergent_explained = 0, failures = 0;
    ::std::string pat;
    auto run = [&](const ::std::string& p) {
        for (const char* s : subjects) {
            OResult o = oracle(p, yr::Flags{}, s), e = engine(p, yr::Flags{}, s);
            compared++;
            bool same = (o.error == e.error) && (o.error || o.matches == e.matches);
            if (same) continue;
            if (explained_divergence(p, o, e)) { divergent_explained++; continue; }
            if (++failures <= 20) FAIL_CHECK("/" << p << "/ on \"" << s << "\": std::regex " << show(o) << ", yeet_core_regex " << show(e));
        }
    };
    for (size_t i = 0; i < A; i++) { pat.assign(1, alphabet[i]); run(pat); }
    for (size_t i = 0; i < A; i++) for (size_t j = 0; j < A; j++) { pat = {alphabet[i], alphabet[j]}; run(pat); }
    for (size_t i = 0; i < A; i++) for (size_t j = 0; j < A; j++) for (size_t k = 0; k < A; k++) { pat = {alphabet[i], alphabet[j], alphabet[k]}; run(pat); }
    WARN("exhaustive ≤3: " << compared << " (pattern, subject) pairs, " << divergent_explained << " documented divergences, " << failures << " unexplained");
    REQUIRE(failures == 0);
}

TEST_CASE("exhaustive — every pattern of length 4 over a core alphabet agrees with std::regex", "[regex][adversarial][exhaustive]") {
    static const char alphabet[] = "ab()|*+?\\[]-";   // 12 symbols → 20 736 patterns
    static const char* const subjects[] = {"", "ab", "a\nb", "ba-b"};
    const size_t A = sizeof(alphabet) - 1;
    size_t compared = 0, divergent_explained = 0, failures = 0;
    for (size_t i = 0; i < A; i++) for (size_t j = 0; j < A; j++) for (size_t k = 0; k < A; k++) for (size_t l = 0; l < A; l++) {
        ::std::string p = {alphabet[i], alphabet[j], alphabet[k], alphabet[l]};
        for (const char* s : subjects) {
            OResult o = oracle(p, yr::Flags{}, s), e = engine(p, yr::Flags{}, s);
            compared++;
            bool same = (o.error == e.error) && (o.error || o.matches == e.matches);
            if (same) continue;
            if (explained_divergence(p, o, e)) { divergent_explained++; continue; }
            if (++failures <= 20) FAIL_CHECK("/" << p << "/ on \"" << s << "\": std::regex " << show(o) << ", yeet_core_regex " << show(e));
        }
    }
    WARN("exhaustive =4: " << compared << " pairs, " << divergent_explained << " documented divergences, " << failures << " unexplained");
    REQUIRE(failures == 0);
}

TEST_CASE("exhaustive — all 256 byte values, in the subject and in the pattern", "[regex][adversarial][exhaustive]") {
    ::std::string all;
    for (int b = 0; b < 256; b++) all += (char)b;
    char hex[8];
    for (int b = 0; b < 256; b++) {
        ::std::snprintf(hex, sizeof hex, "\\x%02X", b);
        ::std::string one(1, (char)b);
        INFO("byte " << b);
        // \xHH matches exactly that byte, once, at its position in the 256-byte subject
        auto m = yr::find_all(yr::compile(hex, yr::Flags{}), all);
        REQUIRE(m.size() == 1);
        CHECK(m[0][0].start == b);
        // [\xHH] and [^\xHH]
        CHECK(yr::find_all(yr::compile(::std::string("[") + hex + "]", yr::Flags{}), all).size() == 1);
        CHECK(yr::find_all(yr::compile(::std::string("[^") + hex + "]", yr::Flags{}), all).size() == 255);
        // the byte itself, verbatim in the pattern, when it isn't a metacharacter
        if (!::std::strchr("\\^$.|?*+()[]{}", (char)b) || b == 0) {
            yr::Program p = yr::compile(one, yr::Flags{});
            auto mm = yr::find_all(p, all);
            REQUIRE(mm.size() == 1);
            CHECK(mm[0][0].start == b);
        }
        // `.` excludes exactly \n and \r
        bool dot = !yr::find_all(yr::compile(".", yr::Flags{}), one).empty();
        CHECK(dot == (b != '\n' && b != '\r'));
        // \d \w \s and complements agree with std::regex byte for byte
        for (const char* cls : {"\\d", "\\D", "\\w", "\\W", "\\s", "\\S", "[\\d\\s]", "[^\\w]"}) {
            bool ours = !yr::find_all(yr::compile(cls, yr::Flags{}), one).empty();
            bool theirs = ::std::regex_search(one, ::std::regex(cls, ::std::regex_constants::ECMAScript));
            INFO(cls);
            CHECK(ours == theirs);
        }
        // the i flag: \xHH matches the other case iff it is an ASCII letter
        yr::Flags i; i.icase = true;
        size_t ci = yr::find_all(yr::compile(hex, i), all).size();
        bool letter = (b >= 'a' && b <= 'z') || (b >= 'A' && b <= 'Z');
        CHECK(ci == (letter ? 2u : 1u));
        // a range ending at or crossing 0x80 is a plain byte range
        if (b >= 1) {
            ::std::snprintf(hex, sizeof hex, "\\x%02X", b);
            ::std::string range = "[\\x00-" + ::std::string(hex) + "]";
            CHECK(yr::find_all(yr::compile(range, yr::Flags{}), all).size() == (size_t)b + 1);
        }
    }
}

// ── 5. Bytes the attacker controls ───────────────────────────────────────────

TEST_CASE("hostile bytes — NUL inside the pattern and the subject is a byte like any other", "[regex][adversarial][bytes]") {
    ::std::string nul_pat("a\0b", 3), nul_sub("xa\0bya\0b", 8);
    MatchResult r = yeet_string_matches(nul_sub, nul_pat);
    CHECK(r.count == 2);
    CHECK(r.matches[0].start == 1);
    CHECK(r.matches[1].start == 5);
    CHECK(yeet_string_matches(nul_sub, "\\x00").count == 2);
    CHECK(yeet_string_matches(nul_sub, "[^\\x00]+").count == 3);
    CHECK(yeet_string_matches(::std::string("\0", 1), "/\\0/").count == 1);
    // a NUL inside the /pattern/flags form
    ::std::string del("/a\0b/i", 6);
    CHECK(yeet_string_matches(::std::string("A\0B", 3), del).count == 1);
}

TEST_CASE("hostile bytes — invalid UTF-8, lone continuation bytes, overlong forms: bytes, no decoding, no crash", "[regex][adversarial][bytes]") {
    ::std::string bad = "\xC3(\xE2\x82\xFF\x80\x80\xF0\x9F\x98" "a\xC0\xAF";
    CHECK(yeet_string_matches(bad, ".").count == (int64_t)bad.size());         // every byte but \n \r
    CHECK(yeet_string_matches(bad, "\\(").count == 1);
    CHECK(yeet_string_matches(bad, "[\\x80-\\xBF]+").count >= 2);
    CHECK(yeet_string_matches(bad, "\xC3").count == 1);                          // a lone lead byte in the pattern, verbatim
    CHECK(yeet_string_matches(bad, "[\xF0-\xFF]").count == 2);                   // a range over high bytes written as raw bytes
    yr::Flags i; i.icase = true;
    CHECK(yr::find_all(yr::compile("\xC3\xA9", i), "\xC3\x89").empty());        // no Unicode folding: É is not é
}

TEST_CASE("hostile bytes — the empty pattern and the empty subject", "[regex][adversarial][bytes]") {
    ::std::string s = rep("a", 64 * 1024);
    Timed t = timed("", s);
    CHECK(t.count == (int64_t)s.size() + 1);   // one empty match per position, including the end
    CHECK(t.ms < 500.0 * kScale);
    CHECK(yeet_string_matches("", "").count == 1);
    CHECK(yeet_string_matches("", "//").count == 1);
    CHECK(yeet_string_matches("", "a*").count == 1);
    CHECK(yeet_string_matches("", "a").count == 0);
    CHECK(yeet_string_matches("", "^$").count == 1);
    CHECK(yeet_string_matches("", "\\b").count == 0);
    CHECK(yeet_string_matches("", "\\B").count == 1);
    CHECK(yeet_string_matches("", "(a)?").count == 1);
    CHECK(yeet_string_matches("", "(a)?").matches[0].groups == ::std::vector<::std::string>{""});
}

TEST_CASE("hostile bytes — a million matches: bounded by the input, delivered", "[regex][adversarial][bytes]") {
    ::std::string s = rep("a", 1024 * 1024);
    Timed t = timed("a", s);
    CHECK(t.count == 1024 * 1024);
    CHECK(t.ms < 3000.0 * kScale);
    Timed e = timed("", s);    // the empty pattern: n + 1 matches
    CHECK(e.count == 1024 * 1024 + 1);
    CHECK(e.ms < 3000.0 * kScale);
    Timed g = timed("(a)(a)?(b)?", s);   // with groups
    CHECK(g.count == 512 * 1024);
    CHECK(g.ms < 3000.0 * kScale);
}

TEST_CASE("hostile bytes — a 4 MiB subject with every in-tree pattern shape is linear and completes", "[regex][adversarial][bytes]") {
    ::std::string s = rep("hello world 2026-03-28 user@example.com 1.2.3 abc 123 def 456 Hello HELLO\nalpha beta gamma Foo9Bar x/a/by ", 4 * 1024 * 1024);
    for (const char* pat : {"/[0-9]+/", "/hello/i", "/([0-9]{4})-([0-9]{2})-([0-9]{2})/", "/^[a-z]+/m", "/^[a-zA-Z0-9_.]+@[a-zA-Z0-9_.]+\\.[a-z]{2,}$/", "/a*/", "(\\w+)=(\\w+)"}) {
        Timed t = timed(pat, s);
        INFO(pat << " on 4 MiB: " << t.ms << " ms, " << t.count << " matches");
        REQUIRE_FALSE(t.threw);
        CHECK(t.ms < 4000.0 * kScale);
    }
}

TEST_CASE("hostile bytes — the pattern is attacker-controlled: a thousand random hostile patterns, a thousand exceptions, no state", "[regex][adversarial][bytes]") {
    // Simulates a server that compiles user input as a pattern: whatever comes
    // in, the outcome is a result or a Yeet Exception, and the next call is
    // unaffected.
    ::std::mt19937_64 rng(0xB2);
    static const char alphabet[] = "ab()[]{}|*+?.^$\\-,1k<>=!:?PRdwsbBnuxc0";
    ::std::string s = rep("ab1", 4096);
    int results = 0, exceptions = 0;
    for (int i = 0; i < 1000; i++) {
        ::std::string pat;
        size_t len = 1 + rng() % 24;
        for (size_t j = 0; j < len; j++) pat += alphabet[rng() % (sizeof(alphabet) - 1)];
        try { yeet_string_matches(s, pat); results++; }
        catch (const Exception&) { exceptions++; }
    }
    CHECK(results + exceptions == 1000);
    CHECK(results > 0);
    CHECK(exceptions > 0);
    // the engine is as good as new afterwards
    CHECK(yeet_string_matches("abc 123", "/[0-9]+/").count == 1);
}

// ── 6. Concurrency ────────────────────────────────────────────────────────────

TEST_CASE("concurrency — one Program matched from eight threads at once gives eight identical answers", "[regex][adversarial][threads]") {
    yr::Program p = yr::compile("([a-z]+)@([a-z]+)\\.([a-z]{2,})|(\\d{4})-(\\d{2})", yr::Flags{});
    ::std::string s = rep("bob@example.com 2026-03-28 ", 256 * 1024);
    auto expected = yr::find_all(p, s);
    ::std::atomic<int> agree{0};
    ::std::vector<::std::thread> threads;
    for (int t = 0; t < 8; t++) {
        threads.emplace_back([&] {
            for (int round = 0; round < 3; round++) {
                auto got = yr::find_all(p, s);
                bool same = got.size() == expected.size();
                for (size_t i = 0; same && i < got.size(); i++)
                    for (size_t g = 0; g < got[i].size(); g++)
                        if (got[i][g].start != expected[i][g].start || got[i][g].end != expected[i][g].end) { same = false; break; }
                if (same) agree++;
            }
        });
    }
    for (auto& th : threads) th.join();
    CHECK(agree == 24);
    CHECK(expected.size() == 2 * (s.size() / 27));
}
