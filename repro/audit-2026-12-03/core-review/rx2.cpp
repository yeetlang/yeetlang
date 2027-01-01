// First match of random patterns: Yeet's engine vs a real ECMAScript engine (node).
// Writes cases.tsv (pattern \t input-as-hex \t yeet-result); rx2.js adds node's result.
#include "yeet_core.h"
#include <random>
#include <cstdio>
#include <functional>
#include <chrono>
using namespace Yeet::Core;
int main(int argc, char** argv) {
    std::mt19937_64 rng(argc > 2 ? atoll(argv[2]) : 7);
    const char* atoms[] = {"a", "b", "c", ".", "\\d", "\\w", "\\s", "\\D", "\\W", "\\S", "[ab]", "[^a]", "[a-c1]", "(a)", "(b|c)", "(?:ab)", "(a|ab)", "(a*)", "()", "(|a)", "^", "$", "\\b", "\\B", "x", "1", " ", "\\.", "[\\d_]", "(a?)", "(a|b)*"};
    const char* quants[] = {"", "", "", "*", "+", "?", "*?", "+?", "??", "{2}", "{1,2}", "{0,1}?", "{2,}", "{0}"};
    std::function<std::string(int)> g = [&](int d) -> std::string {
        std::string out; int n = 1 + rng() % 4;
        for (int i = 0; i < n; ++i) {
            std::string a;
            if (d < 2 && rng() % 5 == 0) a = "(" + g(d + 1) + ")";
            else if (d < 2 && rng() % 9 == 0) a = "(?:" + g(d + 1) + "|" + g(d + 1) + ")";
            else a = atoms[rng() % (sizeof atoms / sizeof *atoms)];
            bool assertion = (a == "^" || a == "$" || a == "\\b" || a == "\\B");
            out += a + (assertion ? "" : quants[rng() % (sizeof quants / sizeof *quants)]);
        }
        if (rng() % 6 == 0) out += "|" + g(d + 1 > 2 ? 2 : d + 1);
        return out;
    };
    const char alphabet[] = "aabbc1x _\n.";
    int N = argc > 1 ? atoi(argv[1]) : 20000;
    FILE* f = fopen("cases.tsv", "w");
    for (int k = 0; k < N; ++k) {
        std::string pat = g(0), in; int len = rng() % 9; for (int i = 0; i < len; ++i) in += alphabet[rng() % 11];
        bool multi = rng() % 5 == 0, icase = rng() % 7 == 0;
        std::string flags = std::string(icase ? "i" : "") + (multi ? "m" : "");
        std::string res;
        if (getenv("RX_TRACE")) { fprintf(stderr, "%d /%s/ len %zu\n", k, pat.c_str(), in.size()); }
        auto t0 = std::chrono::steady_clock::now();
        try { auto r = yeet_string_matches(in, "/" + pat + "/" + flags); if (!r.isMatch) res = "none"; else { auto& m = r.matches[0]; res = std::to_string(m.start) + "," + std::to_string(m.end); for (auto& gr : m.groups) res += "|" + gr; } }
        catch (const Exception& e) { res = "ERROR"; }
        double el = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
        if (el > 0.2) fprintf(stderr, "SLOW %.2fs: /%s/ on %zu bytes\n", el, pat.c_str(), in.size());
        std::string hex; for (unsigned char c : in) { char b[3]; snprintf(b, 3, "%02x", c); hex += b; }
        for (auto& c : res) if (c == '\n') c = '~';
        fprintf(f, "%s\t%s\t%s\t%s\n", pat.c_str(), flags.c_str(), hex.c_str(), res.c_str());
    }
    fclose(f);
}
