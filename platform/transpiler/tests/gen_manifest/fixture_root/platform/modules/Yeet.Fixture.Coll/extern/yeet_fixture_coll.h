// yeet_fixture_coll.h — B-4c fixture: per-arg hint marks + (via the stub) sugar.
// Self-contained, declarations only.
#pragma once

#if defined(YEET_GENERATING)
  #define YEET_API              [[clang::annotate("yeet:api")]]
  #define YEET_API_AS(sel)      [[clang::annotate("yeet:api:as=" sel)]]
  #define YEET_SELF             [[clang::annotate("yeet:self")]]
  #define YEET_AS_STRING(n)     [[clang::annotate("yeet:as_string=" #n)]]
  #define YEET_SPREAD(n)        [[clang::annotate("yeet:spread=" #n)]]
#else
  #define YEET_API
  #define YEET_API_AS(sel)
  #define YEET_SELF
  #define YEET_AS_STRING(n)
  #define YEET_SPREAD(n)
#endif

#include <string>
#include <cstdint>
#include <vector>
#include <memory>

namespace Yeet::Fixture::Coll {

class Bag {
public:
    YEET_API Bag() {}
    // ptr-form ctor-with-args -> [Bag withCapacity:] -> make_shared<...::Bag>({0})
    YEET_API_AS("withCapacity:") Bag(int64_t cap);
    // element coerced to String (hint coexists with the derived param_type)
    YEET_API_AS("add:") YEET_AS_STRING(0)
    void add(const ::std::string& x);
    // a Float arg (index 1): as_double is DERIVED from the double parameter
    YEET_API_AS("scale:by:")
    void scale(int64_t id, double factor);
    // static factory whose handler arg (index 1) is an object slot; a `self` there is a shared owner
    // by codegen rule
    YEET_API_AS("watch:handler:")
    static void watch(const ::std::string& key, ::std::shared_ptr<Bag> handler);
};

// Receiver-first free function whose arg 0 is an array spread into the call.
YEET_API_AS("formatWith:") YEET_SELF YEET_SPREAD(0)
::std::string yeet_coll_format(const ::std::string& fmt, const ::std::vector<::std::string>& args);

}  // namespace Yeet::Fixture::Coll

#undef YEET_API
#undef YEET_API_AS
#undef YEET_SELF
#undef YEET_AS_STRING
#undef YEET_SPREAD
