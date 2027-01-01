// yeet_fixture_style.h — B-4b fixture: value-struct field readers/setters + value init.
// Also B-5 (Geometry) ctor-with-args + YEET_PROP, exercised by the `Point` struct.
// Self-contained, declarations only — exercises the generator, not a build.
#pragma once

#if defined(YEET_GENERATING)
  #define YEET_API          [[clang::annotate("yeet:api")]]
  #define YEET_API_AS(sel)  [[clang::annotate("yeet:api:as=" sel)]]
  #define YEET_GET          [[clang::annotate("yeet:get")]]
  #define YEET_SET          [[clang::annotate("yeet:set")]]
  #define YEET_PROP         [[clang::annotate("yeet:prop")]]
#else
  #define YEET_API
  #define YEET_API_AS(sel)
  #define YEET_GET
  #define YEET_SET
  #define YEET_PROP
#endif

#include <string>
#include <cstdint>

namespace Yeet::Fixture::Style {

// A mutable value struct: marked ctor (value init) + reader and setter fields.
struct Palette {
    YEET_API Palette() {}                        // -> [Palette init] -> ::...::Palette{}
    YEET_GET ::std::string background = "";      // reader -> {recv}.background (String)
    YEET_GET int64_t      fontSize = 12;         // reader -> {recv}.fontSize   (Int)
    YEET_SET ::std::string accent = "";          // setter -> [p setAccent:v]
    ::std::string hidden = "";                    // unmarked -> stays hidden
};

// A read-only value type exported via a marked field ALONE (no ctor/methods),
// like Theme's ComponentStyle — exercises the field-only export gate.
class Readout {
public:
    YEET_GET ::std::string label = "";           // reader -> {recv}.label (String)
    ::std::string secret = "";                    // unmarked -> hidden
};

// B-5 (Geometry) ctor-with-args + YEET_PROP, the value-struct coordinate shape.
struct Point {
    YEET_PROP double x = 0.0;                     // -> property x -> {recv}.x (Float)
    YEET_PROP double y = 0.0;                     // -> property y -> {recv}.y (Float)
    // ctor-with-args: YEET_API_AS required -> [Point x:y:] -> ::...::Point({0}, {1}) (value, no param_types)
    YEET_API_AS("x:y:") Point(double x_, double y_) : x(x_), y(y_) {}
};

}  // namespace Yeet::Fixture::Style

#undef YEET_API
#undef YEET_API_AS
#undef YEET_GET
#undef YEET_SET
#undef YEET_PROP
