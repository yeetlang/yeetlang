// test_timer_exit_teardown.cpp — L1.3c: a BackgroundTimer still registered at
// process exit must tear down against a LIVE EventLoop.
//
// The _timers() registry holds the BackgroundTimer; at exit its entry is released
// and ~BackgroundTimer -> stop() -> EventLoop::shared().removeFd(). Static locals are
// destroyed in reverse construction order, so the loop must be constructed BEFORE the
// registry or it is destroyed first and removeFd() runs against a dead singleton. The
// fix forces that order inside _timers() (it touches EventLoop::shared() before the map).
//
// NOTE ON WHAT THIS TEST CAN AND CANNOT DO: the failure is a use of a destroyed
// static object at process exit. ASan does not poison static storage, so it does not
// deterministically flag the broken order (verified: the pre-fix code exits 0 under
// ASan). The deterministic proof is a destruction-ORDER observation (see the handoff:
// instrument ~EventLoop and BackgroundTimer::stop(); pre-fix prints ~EventLoop first,
// post-fix prints stop() first). This case is therefore a TEARDOWN CRASH-GUARD, run in
// its own process so the deliberately-uncancelled timer cannot leak state into other
// cases: it arms a real timerfd, confirms it fires through the loop, and then returns
// WITHOUT cancelling, so normal process-exit destruction runs the teardown path.

#include <catch2/catch_all.hpp>
#include "yeet_foundation_timer.h"
#include "yeet_foundation_eventloop.h"

#include <atomic>
#include <memory>

using namespace ::Yeet::Foundation::EventLoop;
using namespace ::Yeet::Foundation::Timer;

namespace {
struct Ticker : public TimerHandler {
    ::std::atomic<int> ticks{0};
    void onTick() override { ticks.fetch_add(1); }
};
}

TEST_CASE("a timer left registered at exit tears down cleanly (L1.3c order)", "[timer][teardown]") {
    auto& loop = EventLoop::shared();
    auto h = ::std::make_shared<Ticker>();

    // Keep only the registry's strong ref (don't hold the returned handle), so the
    // timer is released by the _timers() registry at process exit — the path L1.3c is about.
    BackgroundTimer::start(h, 10);
    REQUIRE(loop.liveHandleCount() == 1);          // the timerfd is registered on the loop

    for (int i = 0; i < 20 && h->ticks.load() == 0; ++i) loop.runOnce(50);
    REQUIRE(h->ticks.load() >= 1);                  // armed and firing through the loop

    // Intentionally no cancel(): the timer stays in _timers(). On process exit the
    // registry releases it and ~BackgroundTimer -> stop() -> removeFd() must run against
    // the still-live loop. A broken construction order would tear down against a dead
    // EventLoop here. (Run under the ASan gate as a crash-guard; see the file header.)
}
