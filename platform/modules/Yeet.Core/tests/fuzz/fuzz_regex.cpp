// fuzz_regex.cpp — a libFuzzer target for yeet_core_regex.h (project "Sieve")
//
// The regex engine is attacker-facing by definition: a request body can reach a
// `matches:` with a hostile pattern or a hostile subject. This target hands it
// both at once. The input is split at its first NUL byte into the pattern (with
// an optional /…/flags form) and the subject; the engine must never crash, hang
// or allocate past a bound — a refused or malformed pattern is a regex::Error,
// which is caught here and is a fine outcome.
//
// Outside the gate (tests/fuzz/ is not a tests/cpp/ phase): build and run by hand
// with clang and libFuzzer, from the module's extern/ dir on the include path:
//
//   clang++ -std=c++17 -g -O1 -fsanitize=fuzzer,address,undefined \
//       -I platform/modules/Yeet.Core/extern \
//       platform/modules/Yeet.Core/tests/fuzz/fuzz_regex.cpp -o fuzz_regex
//   ./fuzz_regex -max_len=4096 -timeout=5 corpus/
//
// -timeout=5 is the hang detector: linear time means no input may take seconds.
// Without libFuzzer (-DYEET_CORE_REGEX_FUZZ_MAIN) it compiles to a program that
// runs one input file per argument, for reproducing a crash by hand.

#include "yeet_core_regex.h"

#include <cstddef>
#include <cstdint>
#include <string>

namespace yr = ::Yeet::Core::regex;

extern "C" int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size) {
    const char* p = reinterpret_cast<const char*>(data);
    size_t nul = 0;
    while (nul < size && p[nul] != '\0') nul++;
    ::std::string pattern(p, nul);
    ::std::string subject = nul < size ? ::std::string(p + nul + 1, size - nul - 1) : ::std::string();
    try {
        yr::Delimited d = yr::split_delimited(pattern);
        yr::Program prog = yr::compile(d.pattern, d.flags);
        // The one bound the engine itself doesn't impose is the number of matches
        // (one per byte at most): find_all is called on subjects the harness keeps
        // under -max_len, so its result is at most max_len vectors of spans.
        auto all = yr::find_all(prog, subject);
        // Every reported span must lie inside the subject and be well-ordered.
        for (const auto& m : all) {
            if (m[0].start < 0 || m[0].end < m[0].start || (size_t)m[0].end > subject.size()) __builtin_trap();
            for (size_t g = 1; g < m.size(); g++) {
                if (!m[g].matched()) continue;
                if (m[g].end < m[g].start || (size_t)m[g].end > subject.size()) __builtin_trap();
            }
        }
    } catch (const yr::Error&) {
        // refused or malformed: the documented outcome
    }
    return 0;
}

#ifdef YEET_CORE_REGEX_FUZZ_MAIN
#include <fstream>
#include <iterator>
#include <vector>
int main(int argc, char** argv) {
    for (int i = 1; i < argc; i++) {
        ::std::ifstream f(argv[i], ::std::ios::binary);
        ::std::vector<uint8_t> bytes((::std::istreambuf_iterator<char>(f)), ::std::istreambuf_iterator<char>());
        LLVMFuzzerTestOneInput(bytes.data(), bytes.size());
    }
    return 0;
}
#endif
