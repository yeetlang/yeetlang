// yeet_fixture_lanerefused.h — Homelane fixture: every `@lane` shape the generator refuses.
#pragma once

#if defined(YEET_GENERATING)
  #define YEET_API              [[clang::annotate("yeet:api")]]
  #define YEET_API_AS(sel)      [[clang::annotate("yeet:api:as=" sel)]]
  #define YEET_PROP             [[clang::annotate("yeet:prop")]]
#else
  #define YEET_API
  #define YEET_API_AS(sel)
  #define YEET_PROP
#endif

#include <string>
#include <cstdint>

namespace Yeet::Fixture::LaneRefused {

/// refused: not one of the four kinds
/// @lane actor
class Thing {
public:
    YEET_API Thing() {}
    /// refused: a member override other than service
    /// @lane handle
    YEET_API_AS("poke") void poke();
    /// refused: an override on a static member
    /// @lane service
    YEET_API_AS("make") static void make();
};

/// refused: two directives
/// @lane handle
/// @lane service
class Twice {
public:
    YEET_API Twice() {}
    YEET_API_AS("go") void go();
};

/// refused: a value type carries no lane kind
/// @lane record
class Vec {
public:
    /// refused: a field carries no lane kind
    /// @lane service
    YEET_PROP int64_t x = 0;
};

}  // namespace Yeet::Fixture::LaneRefused

#undef YEET_API
#undef YEET_API_AS
#undef YEET_PROP
