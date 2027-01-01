// Yeet.Core regex: (1) time of all-matches on inputs chosen to make each match expensive,
// (2) results compared with std::regex (ECMAScript), which the engine says it reproduces.
#include "yeet_core.h"
#include <regex>
#include <random>
#include <chrono>
#include <cstdio>
#include <map>
using namespace Yeet::Core;
static double secs(std::function<void()> f) { auto t0 = std::chrono::steady_clock::now(); f(); return std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count(); }
int main(int argc, char** argv) {
    setvbuf(stdout, nullptr, _IONBF, 0);
    printf("== time: [input matches:pattern] as the input grows (a linear engine doubles when the input doubles)\n");
    struct { const char* pat; char fill; } cases[] = { {".*b|a", 'a'}, {"a*b|a", 'a'}, {"(?:a|aa)*c|a", 'a'}, {"\\d+x|\\d", '7'}, {"a", 'a'} };
    for (auto& c : cases) {
        printf("   %-16s", c.pat);
        for (int n : {1000, 2000, 4000, 8000}) {
            std::string in(n, c.fill); int64_t count = 0;
            double t = secs([&] { count = yeet_string_matches(in, c.pat).count; });
            printf("  n=%-6d %7.3fs", n, t);
        }
        printf("\n");
    }
    printf("== results against std::regex (ECMAScript)\n");
    std::mt19937_64 rng(2026);
    const char* atoms[] = {"a", "b", "c", ".", "\\d", "\\w", "\\s", "[ab]", "[^a]", "(a)", "(b|c)", "(?:ab)", "(a|ab)", "(a*)", "()", "^", "$", "\\b", "x", "1", " "};
    const char* quants[] = {"", "", "", "*", "+", "?", "*?", "+?", "??", "{2}", "{1,2}", "{0,1}?"};
    auto gen = [&](int depth) -> std::string {
        std::function<std::string(int)> g = [&](int d) -> std::string {
            std::string out; int n = 1 + rng() % 4;
            for (int i = 0; i < n; ++i) {
                std::string a;
                if (d < 2 && rng() % 5 == 0) a = "(" + g(d + 1) + ")";
                else if (d < 2 && rng() % 9 == 0) a = "(?:" + g(d + 1) + "|" + g(d + 1) + ")";
                else a = atoms[rng() % (sizeof atoms / sizeof *atoms)];
                bool assertion = (a == "^" || a == "$" || a == "\\b");
                out += a + (assertion ? "" : quants[rng() % (sizeof quants / sizeof *quants)]);
            }
            if (d == 0 && rng() % 6 == 0) out += "|" + g(1);
            return out;
        };
        return g(depth);
    };
    const char alphabet[] = "aabbc1x _\n";
    long tried = 0, same = 0, differ = 0, bothErr = 0, onlyYeetErr = 0, onlyStdErr = 0; std::map<std::string, std::string> ex;
    int N = argc > 1 ? atoi(argv[1]) : 60000;
    for (int k = 0; k < N; ++k) {
        std::string pat = gen(0), in; int len = rng() % 9; for (int i = 0; i < len; ++i) in += alphabet[rng() % 10];
        std::string mine, theirs; bool mineErr = false, theirErr = false;
        try { auto r = yeet_string_matches(in, pat); for (auto& m : r.matches) { mine += "[" + std::to_string(m.start) + "," + std::to_string(m.end); for (auto& g : m.groups) mine += "|" + g; mine += "]"; } }
        catch (const Exception&) { mineErr = true; }
        try { std::regex re(pat, std::regex::ECMAScript); for (std::sregex_iterator it(in.begin(), in.end(), re), end; it != end; ++it) { theirs += "[" + std::to_string(it->position(0)) + "," + std::to_string(it->position(0) + it->length(0)); for (size_t g = 1; g < it->size(); ++g) theirs += "|" + (*it)[g].str(); theirs += "]"; } }
        catch (const std::regex_error&) { theirErr = true; }
        ++tried;
        if (mineErr && theirErr) { ++bothErr; continue; }
        if (mineErr) { ++onlyYeetErr; if (ex.size() < 12) ex["yeet refuses: " + pat] = ""; continue; }
        if (theirErr) { ++onlyStdErr; continue; }
        if (mine == theirs) ++same; else { ++differ; std::string key = pat; if (ex.size() < 12 || key.size() < 8) { std::string shown = in; for (auto& ch : shown) if (ch == '\n') ch = '~'; ex[key] = "on \"" + shown + "\": yeet " + mine + "  std " + theirs; } }
    }
    printf("   %ld pattern/input pairs: %ld identical, %ld DIFFERENT, %ld refused by both, %ld refused only by yeet, %ld only by std\n", tried, same, differ, bothErr, onlyYeetErr, onlyStdErr);
    int shown = 0; for (auto& e : ex) { if (shown++ >= 14) break; printf("   %-22s %s\n", e.first.c_str(), e.second.c_str()); }
}
