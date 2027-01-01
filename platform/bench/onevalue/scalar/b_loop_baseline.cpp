// b_loop_baseline.cpp — the C++ the auditor measured b_loop.yeet against:
// the same loop with the same checked arithmetic (__builtin_*_overflow, as
// yeet_int_add/mul do), so the only difference from the Yeet build is the
// carrier of `sum` and `i` — int64_t here, ::Yeet::Core::Value there (D2).
#include <cstdint>
#include <cstdio>
#include <cstdlib>

static inline int64_t add(int64_t a, int64_t b) { int64_t r; if (__builtin_add_overflow(a, b, &r)) std::abort(); return r; }
static inline int64_t mul(int64_t a, int64_t b) { int64_t r; if (__builtin_mul_overflow(a, b, &r)) std::abort(); return r; }
static inline int64_t rem(int64_t a, int64_t b) { if (b == 0 || (b == -1 && a == INT64_MIN)) std::abort(); return a % b; }

int main() {
    int64_t sum = 0, i = 0;
    while (!(i >= 100000000)) { sum = rem(add(sum, mul(i, 7)), 1000003); i = add(i, 1); }
    std::printf("loop %lld\n", (long long)sum);
    return 0;
}
