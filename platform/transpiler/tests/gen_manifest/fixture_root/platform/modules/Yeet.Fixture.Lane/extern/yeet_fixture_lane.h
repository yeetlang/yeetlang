// yeet_fixture_lane.h — Homelane fixture (bundles 1 and 3): the `/// @lane` directive, the `/// @blocking`
// directive and the `pool` closure lane. Declarations only.
#pragma once

#if defined(YEET_GENERATING)
  #define YEET_API              [[clang::annotate("yeet:api")]]
  #define YEET_API_AS(sel)      [[clang::annotate("yeet:api:as=" sel)]]
  #define YEET_PROP             [[clang::annotate("yeet:prop")]]
  #define YEET_LANE_CLOSURE(n, lane)  [[clang::annotate("yeet:closure_lane=" #n ":" #lane)]]
  #define YEET_CLOSURE_OWNER(n, T)    [[clang::annotate("yeet:closure_owner=" #n ":" #T)]]
#else
  #define YEET_API
  #define YEET_API_AS(sel)
  #define YEET_PROP
  #define YEET_LANE_CLOSURE(n, lane)
  #define YEET_CLOSURE_OWNER(n, T)
#endif

#include <string>
#include <cstdint>
#include <memory>
#include <atomic>
#include <functional>

namespace Yeet::Fixture::Lane {

// A plain `//` note above the class is not a doc and not a directive.
/// A connection that one lane owns at a time.
/// @lane handle
class Port {
public:
    YEET_API Port() {}
    /// Read the next line (home lane only).
    /// @blocking
    YEET_API_AS("readLine") ::std::string readLine();
    /// Wait for the peer to hang up (a static that blocks).
    /// @blocking
    YEET_API_AS("drain:") static void drain(int64_t fd);
    /// Run a job on the offload pool: its body is never on a lane.
    YEET_API_AS("offload:") YEET_LANE_CLOSURE(0, pool) YEET_CLOSURE_OWNER(0, Invocation) static bool offload(::std::function<void()> job);
    /// Run a job on a worker: a background slot that may be a reactor lane.
    YEET_API_AS("later:") YEET_LANE_CLOSURE(0, background) YEET_CLOSURE_OWNER(0, Invocation) static bool later(::std::function<void()> job);
    /// Write a line; the C++ posts to the owning lane when called off it.
    /// @lane service
    YEET_API_AS("writeLine:") void writeLine(const ::std::string& s);
    /// Bytes still queued for the peer.
    /// @lane service
    /// @query
    YEET_API int64_t pending() const;
    /// The descriptor (home lane only).
    /// @query
    YEET_API int64_t fd() const;
    /// A reader query (home lane only).
    YEET_API bool get_isOpen() const;
};

/// @lane record
class Snapshot {
public:
    /// The value captured.
    YEET_API_AS("value") int64_t value() const;
};

/// @lane data
class Note {
public:
    YEET_API Note() {}
    /// Append text (a mutator: tells queue to the home lane).
    YEET_API_AS("append:") void append(const ::std::string& s);
};

// Sugar-only surface (the stub routes it); marked so it is materialized into `types`.
/// @lane handle
class Ledger {
public:
    int64_t total() const;
    bool isSealed() const { return _sealed.load(); }
private:
    ::std::atomic<bool> _sealed{false};
};

// Unmarked ptr type: the generator is silent (absence is T2's R7.lane business).
class Pair {
public:
    /// First.
    YEET_PROP int64_t a = 0;
};

}  // namespace Yeet::Fixture::Lane

#undef YEET_API
#undef YEET_API_AS
#undef YEET_PROP
#undef YEET_LANE_CLOSURE
#undef YEET_CLOSURE_OWNER
