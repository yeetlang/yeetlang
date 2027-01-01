// test_regex_tsan.cpp — the regex engine under ThreadSanitizer: one compiled Program
// matched from many lanes at once (project "Sieve").
//
// A Program is immutable after compile(); every call to find_all() builds its own
// Vm (thread lists, slot pools, visit marks) on its own stack and heap, so there
// is nothing to synchronise and nothing shared but read-only data. This test is
// the proof: eight threads run the same Program over the same subject, plus
// eight more compiling and matching their own patterns, while the main thread
// matches too. Under TSan a data race aborts the process (nonzero); a wrong
// answer exits 1; PASS exits 0.
//
// Build and run as its own step (the gate's "C++ TSan" phase compiles the module's sources in):
//
//   g++ -std=c++17 -fsanitize=thread -g -O1 \
//       -I"$HOME/.config/yeet/sdk/include/yeet" \
//       test_regex_tsan.cpp ../../extern/yeet_core.cpp -lpthread -o test_regex_tsan
//   setarch -R ./test_regex_tsan

#include "yeet_core.h"

#include <atomic>
#include <cstdio>
#include <string>
#include <thread>
#include <vector>

namespace yr = ::Yeet::Core::regex;

int main() {
    yr::Program shared = yr::compile("([a-z]+)@([a-z]+)\\.([a-z]{2,})|(\\d{4})-(\\d{2})", yr::Flags{});
    std::string subject;
    while (subject.size() < 64 * 1024) subject += "bob@example.com 2026-03-28 ";
    const auto expected = yr::find_all(shared, subject);

    std::atomic<int> bad{0};
    std::vector<std::thread> threads;
    // eight lanes on the shared Program
    for (int t = 0; t < 8; t++) {
        threads.emplace_back([&] {
            for (int round = 0; round < 5; round++) {
                auto got = yr::find_all(shared, subject);
                if (got.size() != expected.size()) { bad++; return; }
                for (size_t i = 0; i < got.size(); i++)
                    for (size_t g = 0; g < got[i].size(); g++)
                        if (got[i][g].start != expected[i][g].start || got[i][g].end != expected[i][g].end) { bad++; return; }
            }
        });
    }
    // eight lanes compiling and matching their own, through the Yeet-facing helper
    for (int t = 0; t < 8; t++) {
        threads.emplace_back([&, t] {
            std::string pat = "(a+)+" + std::string(1, (char)('b' + t));
            std::string s(4096, 'a');
            s += (char)('b' + t);
            for (int round = 0; round < 5; round++) {
                ::Yeet::Core::MatchResult r = ::Yeet::Core::yeet_string_matches(s, pat);
                if (r.count != 1 || r.matches[0].end != (int64_t)s.size()) { bad++; return; }
            }
        });
    }
    // and the main thread
    for (int round = 0; round < 5; round++)
        if (yr::find_all(shared, subject).size() != expected.size()) bad++;
    for (auto& th : threads) th.join();

    if (bad != 0) { std::fprintf(stderr, "FAIL: %d lane(s) got a wrong answer\n", bad.load()); return 1; }
    std::printf("PASS: 17 lanes, %zu matches each, identical\n", expected.size());
    return 0;
}
