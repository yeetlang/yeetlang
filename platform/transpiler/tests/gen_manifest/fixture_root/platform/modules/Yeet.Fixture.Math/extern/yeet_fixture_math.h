// yeet_fixture_math.h — B-4a test fixture for the YEET_SELF receiver-first
// free-function shape. Self-contained (inline macros, #undef'd), no Core include,
// declarations only — exercises the generator, not a real build.
#pragma once

#if defined(YEET_GENERATING)
  #define YEET_API          [[clang::annotate("yeet:api")]]
  #define YEET_API_AS(sel)  [[clang::annotate("yeet:api:as=" sel)]]
  #define YEET_SELF         [[clang::annotate("yeet:self")]]
#else
  #define YEET_API
  #define YEET_API_AS(sel)
  #define YEET_SELF
#endif

#include <string>
#include <cstdint>

namespace Yeet::Fixture::Math {

// Receiver-first free functions: first param is the Yeet receiver (Float).

/// Square root.
YEET_API_AS("sqrt") YEET_SELF
double yeet_float_sqrt(double x);

/// Raise to a power.
YEET_API_AS("pow:") YEET_SELF
double yeet_float_pow(double base, double exponent);

/// Clamp into [lo, hi].
YEET_API_AS("clamp:max:") YEET_SELF
double yeet_float_clamp_max(double x, double lo, double hi);

/// Decimal string form.
YEET_API_AS("toString") YEET_SELF
::std::string yeet_float_toString(double x);

// An Int receiver helper, to prove grouping by receiver type.
/// Remainder.
YEET_API_AS("mod:") YEET_SELF
int64_t yeet_int_mod(int64_t a, int64_t m);

// Unmarked free function: must stay hidden (no YEET_SELF, no YEET_API).
double yeet_float_internal_helper(double x);

}  // namespace Yeet::Fixture::Math

#undef YEET_API
#undef YEET_API_AS
#undef YEET_SELF
