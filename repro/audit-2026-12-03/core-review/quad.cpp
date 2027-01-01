// For each pattern on stdin: is [input matches:pattern] quadratic on some simple long input?
// Measured, not reasoned: runs of one byte, and two-byte alternations, at n and 2n.
#include "yeet_core.h"
#include <chrono>
#include <iostream>
using namespace Yeet::Core;
static double run(const std::string& in, const std::string& pat) {
    auto t0 = std::chrono::steady_clock::now();
    try { (void)yeet_string_matches(in, pat); } catch (const Exception&) { return -1; }
    return std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
}
int main() {
    std::string pat; const char alphabet[] = "a1 x=b";
    while (std::getline(std::cin, pat)) {
        bool quad = false, bad = false;
        for (int i = 0; i < 6 && !quad && !bad; ++i) for (int j = 0; j < 6 && !quad; ++j) {
            std::string unit = (i == j) ? std::string(1, alphabet[i]) : std::string(1, alphabet[i]) + alphabet[j];
            if (i > j) continue;
            std::string a, b; while (a.size() < 1500) a += unit; while (b.size() < 3000) b += unit;
            double t1 = run(a, pat); if (t1 < 0) { bad = true; break; }
            if (t1 < 0.004) continue;                 // far too fast to be the slow case
            double t2 = run(b, pat);
            if (t2 > 3.2 * t1) quad = true;
        }
        std::cout << (bad ? "ERR" : quad ? "QUAD" : "ok") << "\t" << pat << "\n";
    }
}
