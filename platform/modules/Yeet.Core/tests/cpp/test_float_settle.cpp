// test_float_settle.cpp — yeet_float_settle, the Float-loop barrier.
//
// The transpiler calls yeet_float_settle(x) on a raw Float local just before and just after
// an outermost loop that assigns it (codegen_statements.py, _float_settle_names), so that
// g++ keeps the value in a register inside the loop instead of a stack slot. Its whole
// contract is that the value comes back bit for bit; why it exists is in yeet_core_value.h.
#include <catch2/catch_all.hpp>
#include "yeet_core.h"
#include <cmath>
#include <cstring>
#include <limits>

using namespace ::Yeet::Core;

static uint64_t bits(double d) { uint64_t u; std::memcpy(&u, &d, sizeof u); return u; }

TEST_CASE("yeet_float_settle returns the value bit for bit", "[float][settle]") {
    const double values[] = {
        0.0, -0.0, 1.0, -1.0, 0.1, 1.0 / 3.0, 9007199254740993.0,
        std::numeric_limits<double>::max(), std::numeric_limits<double>::lowest(),
        std::numeric_limits<double>::min(), std::numeric_limits<double>::denorm_min(),
        std::numeric_limits<double>::infinity(), -std::numeric_limits<double>::infinity(),
        std::numeric_limits<double>::quiet_NaN(),
    };
    for (double v : values) {
        double x = v;
        yeet_float_settle(x);
        REQUIRE(bits(x) == bits(v));
    }
}

TEST_CASE("a loop between two settles accumulates what the plain loop does", "[float][settle]") {
    double plain = 0.0;
    for (int64_t i = 0; i < 100000; ++i) plain = plain + i * 0.5;
    double settled = 0.0;
    yeet_float_settle(settled);
    for (int64_t i = 0; i < 100000; ++i) settled = settled + i * 0.5;
    yeet_float_settle(settled);
    REQUIRE(bits(settled) == bits(plain));
    REQUIRE(settled == 0.25 * 100000 * 99999);
}
