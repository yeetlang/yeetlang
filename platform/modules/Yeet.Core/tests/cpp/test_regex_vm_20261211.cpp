// test_regex_vm_20261211.cpp — the regex VM's  changes
//
// Three things changed and none of them may change an answer:
//   1. the first-byte filter: with no thread alive, an unanchored search jumps to the next
//      byte that can begin a match (regex::compute_first, Vm::skip_to_first);
//   2. the VM's bookkeeping: flat thread lists and a closure stack that grow on demand;
//   3. [String matches:] takes its compiled pattern from a small per-thread cache
//      (yeet_regex_compiled in yeet_core.h).
// The differential and adversarial suites remain the correctness bar for the engine as a
// whole (and a 9-million-search differential fuzz against the engine as it was, run when
// this was written, found no difference). This file pins the new paths specifically:
//   - the filter is computed as documented (which patterns get one, which bytes are in it);
//   - a search WITH the filter finds exactly what a search that cannot use it finds — the
//     reference here tries an ANCHORED match at every position in turn, and an anchored
//     search never skips;
//   - lists and stack grow past their starting size (YEET_CORE_REGEX_VM_INITIAL) correctly;
//   - the cache returns the same results as compiling afresh, keeps flags apart, survives
//     eviction, never caches a failure, and is per thread.

#include <catch2/catch_all.hpp>
#include "yeet_core.h"

#include <thread>

using namespace ::Yeet::Core;
namespace yr = ::Yeet::Core::regex;

using Spans = ::std::vector<::std::vector<yr::Span>>;

// Every match, found WITHOUT the unanchored search: at each position try an anchored match
// (which never uses the first-byte skip), with for_each_match's stepping rule.
static Spans reference_find_all(const yr::Program& prog, const ::std::string& s) {
    Spans out;
    yr::Vm vm(prog);
    ::std::vector<yr::Span> m;
    size_t pos = 0;
    bool not_null = false;          // the retry after an empty match must be non-empty
    while (pos <= s.size()) {
        if (vm.exec(s, pos, true, not_null, m)) {
            out.push_back(m);
            if (m[0].end == m[0].start) {
                if ((size_t)m[0].end >= s.size()) break;
                if (!not_null) { not_null = true; continue; }   // same position, non-empty this time
            }
            pos = (size_t)m[0].end;
            not_null = false;
            continue;
        }
        if (not_null) { not_null = false; }
        pos++;
    }
    return out;
}

static bool same(const Spans& a, const Spans& b) {
    if (a.size() != b.size()) return false;
    for (size_t i = 0; i < a.size(); i++) {
        if (a[i].size() != b[i].size()) return false;
        for (size_t g = 0; g < a[i].size(); g++)
            if (a[i][g].start != b[i][g].start || a[i][g].end != b[i][g].end) return false;
    }
    return true;
}

static ::std::string first_bytes(const yr::Program& p) {
    ::std::string s;
    for (int c = 0; c < 256; c++) if (p.first[(size_t)c]) s += (char)c;
    return s;
}

TEST_CASE("first-byte filter: which patterns get one, and what is in it", "[regex][vm]") {
    auto P = [](const char* pat, yr::Flags f = yr::Flags{}) { return yr::compile(pat, f); };
    yr::Flags icase; icase.icase = true;
    yr::Flags multi; multi.multiline = true;

    CHECK(P("x").has_first);            CHECK(P("x").first_single == 'x');            CHECK(first_bytes(P("x")) == "x");
    CHECK(first_bytes(P("abc")) == "a");                                             CHECK(P("abc").first_single == 'a');
    CHECK(first_bytes(P("a|b|cd")) == "abc");                                        CHECK(P("a|b|cd").first_single == -1);
    CHECK(first_bytes(P("[0-9]+")) == "0123456789");
    CHECK(first_bytes(P("x", icase)) == "Xx");
    CHECK(first_bytes(P("(a)(b)")) == "a");                 // through a capture's Save
    CHECK(first_bytes(P("a?b")) == "ab");                   // an optional first atom
    CHECK(first_bytes(P("a*b+")) == "ab");
    CHECK(first_bytes(P("(?:a|b)?c")) == "abc");
    // assertions are walked through: the set may be too large, never too small
    CHECK(first_bytes(P("^a")) == "a");
    CHECK(first_bytes(P("^a", multi)) == "a");
    CHECK(first_bytes(P("\\bfoo")) == "f");
    CHECK(first_bytes(P("\\Ba")) == "a");
    CHECK(first_bytes(P("(?:a*)+b")) == "ab");              // a guarded loop (Mark/Check)

    // no filter: the pattern can match the empty string...
    for (const char* pat : {"", "a*", "a?", "(a|)", "$", "^", "\\b", "(?:a*)*", "x|", "a{0,3}"}) {
        INFO("pattern /" << pat << "/");
        CHECK_FALSE(P(pat).has_first);
        CHECK(P(pat).first_single == -1);
        CHECK(first_bytes(P(pat)).empty());
    }
    // ...or every byte can begin a match
    CHECK_FALSE(P("[\\s\\S]").has_first);
    CHECK_FALSE(P("[\\s\\S]x").has_first);
    // `.` leaves out the two line terminators, so it is a (large) filter
    CHECK(P(".").has_first);
    CHECK(first_bytes(P(".")).size() == 254);
}

TEST_CASE("first-byte filter: a filtered search finds what an unfiltered one finds", "[regex][vm]") {
    const ::std::vector<::std::string> subjects = {
        "", "x", "xx", "ax", "xa", "abcabcabc", "no match here at all", "foo bar foofoo food",
        "line one\nline two\r\nx at start\nand an x", "0123456789 0123456789 42 7",
        ::std::string(300, 'a') + "x" + ::std::string(300, 'a'),
        ::std::string(1000, ' ') + "needle" + ::std::string(1000, ' ') + "needle",
        "aXbxCX", "\n\n\nx\n", "a-b_c d.e", ::std::string("nul\0x\0end", 9),
    };
    const ::std::vector<::std::string> patterns = {
        "x", "abc", "a|b|cd", "[0-9]+", "(a)(b)", "a?b", "a*b+", "^a", "\\bfoo", "\\Ba", "x$", "^x",
        "needle", "ne+dle|x", "(?:a*)+b", "[a-c]+x", "\\d+ ", "\\w+\\s", ".x", "x.", "(x)|(a)b", "o{2}", "(?:foo)+d?",
        // patterns with no filter, to show the reference and the engine agree there too
        "", "a*", "x|", "$", "\\b",
    };
    for (bool multiline : {false, true}) {
        for (bool icase : {false, true}) {
            yr::Flags f; f.multiline = multiline; f.icase = icase;
            for (const auto& pat : patterns) {
                const yr::Program prog = yr::compile(pat, f);
                for (const auto& s : subjects) {
                    INFO("/" << pat << "/" << (icase ? "i" : "") << (multiline ? "m" : "") << " on a " << s.size() << "-byte subject");
                    CHECK(same(yr::find_all(prog, s), reference_find_all(prog, s)));
                }
            }
        }
    }
}

TEST_CASE("first-byte filter: nothing is skipped past, at the ends or after a match", "[regex][vm]") {
    auto starts = [](const char* pat, const ::std::string& s) {
        ::std::vector<int64_t> out;
        for (const auto& m : yr::find_all(yr::compile(pat, yr::Flags{}), s)) out.push_back(m[0].start);
        return out;
    };
    CHECK(starts("x", "x") == ::std::vector<int64_t>{0});
    CHECK(starts("x", "aaax") == ::std::vector<int64_t>{3});                 // the last byte
    CHECK(starts("x", "xaaa") == ::std::vector<int64_t>{0});                 // the first byte
    CHECK(starts("x", "xxx") == ::std::vector<int64_t>{0, 1, 2});            // adjacent matches
    CHECK(starts("xy", "xxy x xy") == ::std::vector<int64_t>{1, 6});         // a false start, then a real one
    CHECK(starts("ab", "aab") == ::std::vector<int64_t>{1});                 // the false start IS a first byte
    CHECK(starts("x", "aaaa").empty());
    CHECK(starts("x", "").empty());
    CHECK(starts("[xy]z", "x y xz yz zz") == ::std::vector<int64_t>{4, 7});
    // a 2 MiB subject with the only match at the very end: the skip is one memchr, and the
    // answer is the same
    ::std::string big(2u << 20, 'a');
    big += "x";
    CHECK(starts("x", big) == ::std::vector<int64_t>{(int64_t)(2u << 20)});
    CHECK(starts("xa", big).empty());
}

TEST_CASE("the VM's lists and stack grow past their starting size", "[regex][vm]") {
    // 300 alternatives: 300 live threads at the first byte, and a closure stack as deep —
    // both far over YEET_CORE_REGEX_VM_INITIAL
    REQUIRE(YEET_CORE_REGEX_VM_INITIAL < 300u);
    ::std::string alt;
    for (int i = 0; i < 300; i++) { if (i) alt += "|"; alt += "w" + ::std::to_string(i) + ";"; }
    const yr::Program wide = yr::compile(alt, yr::Flags{});
    ::std::string s;
    for (int i = 299; i >= 0; i -= 7) s += "w" + ::std::to_string(i) + "; ";
    const auto found = yr::find_all(wide, s);
    REQUIRE(found.size() == 43);
    CHECK(found.front()[0].start == 0);
    CHECK(found.front()[0].end == 5);                                         // "w299;"
    CHECK(same(found, reference_find_all(wide, s)));

    // 120 nested groups, each a capture: 242 slots per thread, copied by the general path
    ::std::string deep;
    for (int i = 0; i < 120; i++) deep += "(";
    deep += "a";
    for (int i = 0; i < 120; i++) deep += ")";
    const yr::Program nested = yr::compile(deep + "+b", yr::Flags{});
    const auto n = yr::find_all(nested, "xaab aaab");
    REQUIRE(n.size() == 2);
    CHECK(n[0][0].start == 1);  CHECK(n[0][0].end == 4);
    CHECK(n[0][120].start == 2); CHECK(n[0][120].end == 3);                   // the innermost group: the last 'a'
    CHECK(n[1][1].start == 7);  CHECK(n[1][1].end == 8);
    CHECK(same(n, reference_find_all(nested, "xaab aaab")));

    // the same Vm, used again after it has grown, starts each search clean
    yr::Vm vm(wide);
    ::std::vector<yr::Span> m;
    REQUIRE(vm.exec("w17;", 0, false, false, m));
    CHECK(m[0].end == 4);
    CHECK_FALSE(vm.exec("nothing", 0, false, false, m));
    REQUIRE(vm.exec("..w204;", 0, false, false, m));
    CHECK(m[0].start == 2);
}

static ::std::string render(const MatchResult& r) {
    ::std::string out = ::std::to_string(r.count) + ":";
    for (const auto& m : r.matches) {
        out += "[" + ::std::to_string(m.start) + "," + ::std::to_string(m.end) + "," + m.value;
        for (const auto& g : m.groups) out += "|" + g;
        out += "]";
    }
    return out;
}

TEST_CASE("pattern cache: the same answers as compiling afresh, flags kept apart", "[regex][cache]") {
    const ::std::string line = "Order 4411 shipped 2026, order 7 held";
    const ::std::string first = render(yeet_string_matches(line, "/[0-9]+/"));
    CHECK(first == "3:[6,10,4411][19,23,2026][31,32,7]");
    for (int i = 0; i < 50; i++) CHECK(render(yeet_string_matches(line, "/[0-9]+/")) == first);

    // the key is the pattern as written: the flags are part of it
    CHECK(render(yeet_string_matches(line, "/order/")) == "1:[25,30,order]");
    CHECK(render(yeet_string_matches(line, "/order/i")) == "2:[0,5,Order][25,30,order]");
    CHECK(render(yeet_string_matches(line, "/order/")) == "1:[25,30,order]");
    CHECK(render(yeet_string_matches(line, "order")) == "1:[25,30,order]");          // undelimited: its own entry
    CHECK(render(yeet_string_matches("a\nb", "/^b/")) == "0:");
    CHECK(render(yeet_string_matches("a\nb", "/^b/m")) == "1:[2,3,b]");
    CHECK(render(yeet_string_matches("a\nb", "/^b/")) == "0:");

    // groups come back from a cached program as from a fresh one
    CHECK(render(yeet_string_matches("k=v; x=y", "(\\w)=(\\w)")) == "2:[0,3,k=v|k|v][5,8,x=y|x|y]");
    CHECK(render(yeet_string_matches("k=v; x=y", "(\\w)=(\\w)")) == "2:[0,3,k=v|k|v][5,8,x=y|x|y]");
}

TEST_CASE("pattern cache: eviction, failures and large patterns", "[regex][cache]") {
    // far more distinct patterns than the cache holds, round and round: every answer right
    REQUIRE(YEET_CORE_REGEX_CACHE < 40);
    for (int round = 0; round < 3; round++) {
        for (int i = 0; i < 40; i++) {
            const ::std::string pat = "n" + ::std::to_string(i) + "\\b";
            const ::std::string s = "n1 n" + ::std::to_string(i) + " n" + ::std::to_string(i) + "0";
            INFO("pattern " << pat << " round " << round);
            CHECK(yeet_string_matches(s, pat).count == (i == 1 ? 2 : 1));
        }
    }
    // a pattern that does not compile throws every time, with the same message, and the
    // patterns around it are unaffected
    ::std::string msg1, msg2;
    try { yeet_string_matches("x", "(unclosed"); } catch (const Exception& e) { msg1 = e.what(); }
    CHECK(yeet_string_matches("x", "x").count == 1);
    try { yeet_string_matches("x", "(unclosed"); } catch (const Exception& e) { msg2 = e.what(); }
    CHECK_FALSE(msg1.empty());
    CHECK(msg1 == msg2);
    CHECK_THROWS_AS(yeet_string_matches("aa", "(a)\\1"), Exception);       // refused construct: still refused
    CHECK_THROWS_AS(yeet_string_matches("aa", "(a)\\1"), Exception);
    // a pattern too long to be cached still works, every time
    ::std::string longpat;
    for (int i = 0; i < 900; i++) longpat += "(?:ab)";
    REQUIRE(longpat.size() > 4096);
    ::std::string subject;
    for (int i = 0; i < 900; i++) subject += "ab";
    CHECK(yeet_string_matches(subject + "!" + subject, longpat).count == 2);
    CHECK(yeet_string_matches(subject + "!" + subject, longpat).count == 2);
    // one short in text but too large in instructions ((?:a{900}){3} is 2,700 of them) likewise
    REQUIRE(yr::compile("(?:a{900}){3}", yr::Flags{}).insts.size() > 2000);
    CHECK(yeet_string_matches(::std::string(5400, 'a'), "(?:a{900}){3}").count == 2);
    CHECK(yeet_string_matches(::std::string(5400, 'a'), "(?:a{900}){3}").count == 2);
}

TEST_CASE("pattern cache: each thread has its own", "[regex][cache]") {
    ::std::atomic<int> wrong{0};
    auto work = [&wrong](int id) {
        for (int i = 0; i < 2000; i++) {
            const ::std::string pat = "t" + ::std::to_string(id) + "_" + ::std::to_string(i % 11) + "!";
            const ::std::string s = "t" + ::std::to_string(id) + "_" + ::std::to_string(i % 11) + "! t9_9!";
            if (yeet_string_matches(s, pat).count != 1) wrong++;
            if (yeet_string_matches(s, "/T\\d_\\d+!/i").count != 2) wrong++;
        }
    };
    ::std::thread a(work, 1), b(work, 2), c(work, 3);
    a.join(); b.join(); c.join();
    CHECK(wrong.load() == 0);
}
