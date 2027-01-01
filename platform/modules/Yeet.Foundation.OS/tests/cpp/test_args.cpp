// test_args.cpp — C++ unit tests for Args (yeet_foundation_os.h / os.cpp)
//
// Args is the command-line parser behind Yeet's Args API: it splits an argv
// vector into positionals, --options (with values), and flags. Two entry points
// with different argv[0] handling are exercised here:
//   • the constructor Args(argv) — used by OS::args(); skips argv[0] (program
//     name) and stores the rest as _raw.
//   • the static parse(argv) — used by [Args parse:array]; skips nothing.
//
// The classification is greedy: a "--key" followed by a token that does NOT start
// with '-' consumes that token as the option's value. So a long flag only stays a
// flag when it is last or followed by another '-' argument. These tests pin that
// rule along with the at/first/rawFrom boundary behaviour.

#include <catch2/catch_all.hpp>
#include "yeet_foundation_os.h"

using namespace ::Yeet::Core;
using namespace ::Yeet::Foundation::OS;

using Argv = std::vector<std::string>;

// ── constructor: positionals, flags, options ──────────────────────────────────

TEST_CASE("Args — constructor skips argv[0] and collects positionals", "[args]") {
    Args a(Argv{"prog", "file1", "file2"});
    REQUIRE(a.get_count() == 2);
    REQUIRE(a.first()     == "file1");
    REQUIRE(a.at(0)       == "file1");
    REQUIRE(a.at(1)       == "file2");
    REQUIRE(a.positionals() == Argv{"file1", "file2"});
}

TEST_CASE("Args — trailing long/short tokens become flags", "[args]") {
    // --force is last (no value follows); -v is a single-dash token
    Args a(Argv{"prog", "--force", "-v"});
    REQUIRE(a.flag("--force"));
    REQUIRE(a.flag("-v"));
    REQUIRE(a.has("--force"));        // has is an alias for flag
    REQUIRE(a.get_count() == 0);
}

TEST_CASE("Args — --key value is captured as an option", "[args]") {
    Args a(Argv{"prog", "--output", "out.txt"});
    REQUIRE(a.option("--output") == "out.txt");
    REQUIRE_FALSE(a.flag("--output"));
    REQUIRE(a.get_count() == 0);      // the value is consumed, not a positional
}

TEST_CASE("Args — intOption:or: parses, defaults when absent, and refuses a non-number (audit C1)", "[args][c1]") {
    Args a(Argv{"prog", "--jobs", "4", "--pace", "x7", "--zero", "0"});
    REQUIRE(a.intOption("--jobs", 1) == 4);
    REQUIRE(a.intOption("--zero", 1) == 0);                      // a parsed zero is a zero
    REQUIRE(a.intOption("--absent", 9) == 9);                    // not given: the default
    REQUIRE_THROWS_AS(a.intOption("--pace", 1), ::Yeet::Core::Exception);   // given, not a number: never a silent 0
    try { a.intOption("--pace", 1); } catch (const ::Yeet::Core::Exception& e) {
        REQUIRE(std::string(e.what()).find("--pace") != std::string::npos);
        REQUIRE(std::string(e.what()).find("x7") != std::string::npos);
    }
}

TEST_CASE("Args — --key followed by a dash token stays a flag", "[args]") {
    // next token "-x" starts with '-', so --mode does not consume it
    Args a(Argv{"prog", "--mode", "-x"});
    REQUIRE(a.flag("--mode"));
    REQUIRE(a.flag("-x"));
    REQUIRE(a.option("--mode") == "");
}

TEST_CASE("Args — greedy consume: a long flag eats a following bare word", "[args]") {
    // documents the greedy rule: "--verbose task" -> option, value "task"
    Args a(Argv{"prog", "--verbose", "task"});
    REQUIRE(a.option("--verbose") == "task");
    REQUIRE_FALSE(a.flag("--verbose"));
    REQUIRE(a.get_count() == 0);       // "task" was consumed as the value
}

TEST_CASE("Args — mixed positional, flag, and option", "[args]") {
    // build  --verbose  --output o.txt
    // --verbose is followed by --output (a dash token) so it stays a flag
    Args a(Argv{"prog", "build", "--verbose", "--output", "o.txt"});
    REQUIRE(a.get_count() == 1);
    REQUIRE(a.first() == "build");
    REQUIRE(a.flag("--verbose"));
    REQUIRE(a.option("--output") == "o.txt");
}

TEST_CASE("Args — option on a missing key returns empty", "[args]") {
    Args a(Argv{"prog", "--output", "o.txt"});
    REQUIRE(a.option("--nope") == "");
}

// ── raw / rawFrom ─────────────────────────────────────────────────────────────

TEST_CASE("Args — raw returns argv without the program name", "[args]") {
    Args a(Argv{"prog", "a", "b", "c"});
    REQUIRE(a.raw() == Argv{"a", "b", "c"});
}

TEST_CASE("Args — rawFrom slices, clamping at the ends", "[args]") {
    Args a(Argv{"prog", "a", "b", "c"});   // _raw == {a, b, c}
    REQUIRE(a.rawFrom(0)  == Argv{"a", "b", "c"});   // n<=0 -> all
    REQUIRE(a.rawFrom(-1) == Argv{"a", "b", "c"});   // negative -> all
    REQUIRE(a.rawFrom(1)  == Argv{"b", "c"});
    REQUIRE(a.rawFrom(2)  == Argv{"c"});
    REQUIRE(a.rawFrom(3).empty());                   // at size -> empty
    REQUIRE(a.rawFrom(99).empty());                  // past the end -> empty
}

// ── at / first boundaries ─────────────────────────────────────────────────────

TEST_CASE("Args — at is bounds-checked, first handles empty", "[args]") {
    Args a(Argv{"prog", "only"});
    REQUIRE(a.at(0)  == "only");
    REQUIRE(a.at(5)  == "");     // past the end
    REQUIRE(a.at(-1) == "");     // negative

    Args empty(Argv{"prog"});
    REQUIRE(empty.get_count() == 0);
    REQUIRE(empty.first() == "");
    REQUIRE(empty.at(0)   == "");
}

TEST_CASE("Args — an empty argv yields no positionals", "[args]") {
    Args a(Argv{});           // no program name, nothing
    REQUIRE(a.get_count() == 0);
    REQUIRE(a.first() == "");
    REQUIRE(a.raw().empty());
}

// ── static parse (no argv[0] skip) ────────────────────────────────────────────

TEST_CASE("Args::parse — does not skip the first element", "[args]") {
    // unlike the constructor, parse treats element 0 as real input.
    // --flag is placed last so it stays a flag (a trailing bare word would be
    // greedily consumed as its value).
    Args a = Args::parse(Argv{"file1", "file2", "--flag"});
    REQUIRE(a.get_count() == 2);
    REQUIRE(a.at(0) == "file1");
    REQUIRE(a.at(1) == "file2");
    REQUIRE(a.flag("--flag"));
    REQUIRE(a.raw() == Argv{"file1", "file2", "--flag"});
}

// ── "--" end-of-options, lone "-", and text with spaces ───────────────────────

TEST_CASE("Args — '--' ends options; everything after it is positional", "[args]") {
    Args a(Argv{"prog", "-v", "--", "--not-a-flag", "-x"});
    REQUIRE(a.flag("-v"));
    REQUIRE_FALSE(a.flag("--"));
    REQUIRE_FALSE(a.flag("--not-a-flag"));
    REQUIRE_FALSE(a.flag("-x"));
    REQUIRE(a.get_count() == 2);
    REQUIRE(a.at(0) == "--not-a-flag");
    REQUIRE(a.at(1) == "-x");
    REQUIRE(a.raw().size() == 4);     // raw keeps the "--"
}

TEST_CASE("Args — '--' after an option name is not taken as its value", "[args]") {
    Args a = Args::parse(Argv{"--mode", "--", "x"});
    REQUIRE(a.flag("--mode"));
    REQUIRE(a.option("--mode") == "");
    REQUIRE(a.at(0) == "x");
}

TEST_CASE("Args — a lone '-' is positional", "[args]") {
    Args a = Args::parse(Argv{"cat", "-"});
    REQUIRE_FALSE(a.flag("-"));
    REQUIRE(a.get_count() == 2);
    REQUIRE(a.at(1) == "-");
}

TEST_CASE("Args — text containing whitespace is positional even with a leading '-'", "[args]") {
    Args a(Argv{"prog", "say", "- be brief"});
    REQUIRE(a.get_count() == 2);
    REQUIRE(a.at(1) == "- be brief");
    REQUIRE_FALSE(a.flag("- be brief"));
}

TEST_CASE("Args — an option's value may start with '-' if it contains whitespace", "[args]") {
    Args a = Args::parse(Argv{"--prompt", "- be brief"});
    REQUIRE(a.option("--prompt") == "- be brief");
}
