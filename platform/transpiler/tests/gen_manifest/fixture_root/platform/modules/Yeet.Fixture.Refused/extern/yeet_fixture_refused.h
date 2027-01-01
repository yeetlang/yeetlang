// yeet_fixture_refused.h — marks-audit fixture: every declaration shape the generator
// refuses. Declarations only — exercises the generator, not a build.
#pragma once

#if defined(YEET_GENERATING)
  #define YEET_API              [[clang::annotate("yeet:api")]]
  #define YEET_API_AS(sel)      [[clang::annotate("yeet:api:as=" sel)]]
  #define YEET_NULLABLE         [[clang::annotate("yeet:nullable")]]
  #define YEET_OPTIONAL         [[clang::annotate("yeet:optional")]]
  #define YEET_AS_DOUBLE(n)     [[clang::annotate("yeet:as_double=" #n)]]
  #define YEET_HANDLER_SELF(n)  [[clang::annotate("yeet:handler_self=" #n)]]
  #define YEET_THREAD_CLOSURE(n) [[clang::annotate("yeet:thread_closure=" #n)]]
#else
  #define YEET_API
  #define YEET_API_AS(sel)
  #define YEET_NULLABLE
  #define YEET_OPTIONAL
  #define YEET_AS_DOUBLE(n)
  #define YEET_HANDLER_SELF(n)
  #define YEET_THREAD_CLOSURE(n)
#endif

#include <string>
#include <memory>
#include <optional>
#include <functional>

namespace Yeet::Core { template <class T> class NonNull { ::std::shared_ptr<T> _p; public:
    NonNull(::std::shared_ptr<T> p) : _p(::std::move(p)) {} const ::std::shared_ptr<T>& shared() const { return _p; } }; }

namespace Yeet::Fixture::Refused {

using Handler = ::std::function<void(int64_t)>;   // an alias hiding a std::function

class Thing {
public:
    /// fine: a plain exported method (so the class is exported and the stub's sugar attaches)
    YEET_API void ok();
    /// refused: a ctor with parameters and no YEET_API_AS (no name to derive a selector from)
    YEET_API Thing(double v);

    /// refused: YEET_NULLABLE on a bare return (retired)
    YEET_API YEET_NULLABLE ::std::shared_ptr<Thing> maybe() const;
    /// refused: YEET_NULLABLE on a NonNull return (retired)
    YEET_API YEET_NULLABLE ::Yeet::Core::NonNull<Thing> contradiction() const;
    /// refused: YEET_OPTIONAL (retired — optional<T> is T? by type)
    YEET_API YEET_OPTIONAL ::std::optional<int64_t> count() const;
    /// refused: YEET_AS_DOUBLE (retired — derived from the double parameter)
    YEET_API_AS("scale:") YEET_AS_DOUBLE(0) void scale(double f);
    /// refused: YEET_HANDLER_SELF (retired — a self argument is a shared owner by codegen rule)
    YEET_API_AS("watch:") YEET_HANDLER_SELF(0) void watch(::std::shared_ptr<Thing> h);
    /// refused: YEET_THREAD_CLOSURE (retired — use YEET_LANE_CLOSURE)
    YEET_API_AS("later:") YEET_THREAD_CLOSURE(0) void later(::std::function<void()> cb);
    /// refused: an exported closure slot with no owner mark
    YEET_API_AS("onThing:") void onThing(::std::function<void(int64_t)> cb);
    /// refused: the same, hidden behind an alias (desugared)
    YEET_API_AS("onAlias:") void onAlias(Handler cb);
};

}  // namespace Yeet::Fixture::Refused

#undef YEET_API
#undef YEET_API_AS
#undef YEET_NULLABLE
#undef YEET_OPTIONAL
#undef YEET_AS_DOUBLE
#undef YEET_HANDLER_SELF
#undef YEET_THREAD_CLOSURE
