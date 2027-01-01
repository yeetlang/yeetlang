// yeet_fixture_sink.h — B-5 fixture: bare exports + emit_types:false (the Stream/Timer shape).
// Self-contained, declarations only — exercises the generator, not a build.
#pragma once

#if defined(YEET_GENERATING)
  #define YEET_API          [[clang::annotate("yeet:api")]]
  #define YEET_API_AS(sel)  [[clang::annotate("yeet:api:as=" sel)]]
  #define YEET_PROP         [[clang::annotate("yeet:prop")]]
#else
  #define YEET_API
  #define YEET_API_AS(sel)
  #define YEET_PROP
#endif

#include <string>
#include <memory>

namespace Yeet::Fixture::Sink {

// A bare export: an abstract protocol, exported as a named type with no selectors
// (like Timer's TimerHandler or Stream's NullStream). Listed in the stub bare_exports.
class Drainable {
public:
    virtual ~Drainable() = default;
    virtual void drain() = 0;
};

// A ptr class with queries (L2, : a method is sent, never read with a dot, so
// YEET_PROP marks fields only). emit_types:false suppresses the whole `types` table (the
// Stream shape). `make` is unmarked.
class Jar {
public:
    static ::std::shared_ptr<Jar> make() { return ::std::make_shared<Jar>(); }
    // a marked const no-argument get_X getter: the query selector `label`
    YEET_API ::std::string get_label() const { return "jar"; }
    // a plain-named read: a query only with the directive
    /// @query
    YEET_API bool ready() const { return true; }
    // without the directive: an ordinary selector, not a query
    YEET_API int64_t size() const { return 0; }
    // YEET_API_AS renames the selector (itemCount -> count)
    /// @query
    YEET_API_AS("count") int64_t itemCount() const { return 0; }
};

}  // namespace Yeet::Fixture::Sink

#undef YEET_API
#undef YEET_API_AS
#undef YEET_PROP
