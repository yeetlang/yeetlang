// test_timer_async.cpp — ASYNC-1: BackgroundTimer rebased onto timerfd+EventLoop.
// Confirms timers fire through the loop (no dedicated thread) and that a
// cancelled timer releases its loop handle.

#include <catch2/catch_all.hpp>
#include "yeet_foundation_timer.h"
#include "yeet_foundation_eventloop.h"

#include <atomic>
#include <thread>
#include <chrono>
#include <memory>

using namespace ::Yeet::Core;
using namespace ::Yeet::Foundation::EventLoop;
using namespace ::Yeet::Foundation::Timer;

namespace {
struct CountingHandler : public TimerHandler {
    ::std::atomic<int> ticks{0};
    void onTick() override { ticks++; }
};
}

TEST_CASE("BackgroundTimer fires onTick through the EventLoop") {
    auto& loop = EventLoop::shared();
    REQUIRE(loop.liveHandleCount() == 0);

    auto h = ::std::make_shared<CountingHandler>();
    auto timer = BackgroundTimer::start(h, 10);   // 10ms periodic
    REQUIRE(loop.liveHandleCount() == 1);          // ref'd timerfd handle

    // Drive the loop until we've seen a few ticks (or give up after ~5s).
    for (int i = 0; i < 200 && h->ticks.load() < 3; ++i) loop.runOnce(50);
    REQUIRE(h->ticks.load() >= 3);

    BackgroundTimer::cancel(h);
    REQUIRE(loop.liveHandleCount() == 0);          // handle released
}

TEST_CASE("register then start arms the timer; cancel stops it") {
    auto& loop = EventLoop::shared();
    REQUIRE(loop.liveHandleCount() == 0);

    auto h = ::std::make_shared<CountingHandler>();
    BackgroundTimer::register_withInterval(h, 10);
    REQUIRE(loop.liveHandleCount() == 0);          // registered, not armed yet
    BackgroundTimer::start(h);
    REQUIRE(loop.liveHandleCount() == 1);

    for (int i = 0; i < 200 && h->ticks.load() < 2; ++i) loop.runOnce(50);
    REQUIRE(h->ticks.load() >= 2);

    BackgroundTimer::cancel(h);
    REQUIRE(loop.liveHandleCount() == 0);
}

TEST_CASE("stop(handler) disarms but keeps the registration; start re-arms; cancel drops it (A5)") {
    auto& loop = EventLoop::shared();
    REQUIRE(loop.liveHandleCount() == 0);

    auto h = ::std::make_shared<CountingHandler>();
    BackgroundTimer::register_withInterval(h, 10);
    BackgroundTimer::start(h);
    REQUIRE(loop.liveHandleCount() == 1);
    for (int i = 0; i < 200 && h->ticks.load() < 1; ++i) loop.runOnce(50);
    REQUIRE(h->ticks.load() >= 1);

    BackgroundTimer::stop(h);                      // the static the manifest routes stop: to
    REQUIRE(loop.liveHandleCount() == 0);          // disarmed: the timerfd is gone
    int after_stop = h->ticks.load();
    for (int i = 0; i < 5; ++i) loop.runOnce(20);
    REQUIRE(h->ticks.load() == after_stop);        // no ticks while stopped

    BackgroundTimer::start(h);                     // the registration survived stop()
    REQUIRE(loop.liveHandleCount() == 1);
    for (int i = 0; i < 200 && h->ticks.load() <= after_stop; ++i) loop.runOnce(50);
    REQUIRE(h->ticks.load() > after_stop);

    BackgroundTimer::cancel(h);
    REQUIRE(loop.liveHandleCount() == 0);
    BackgroundTimer::stop(h);                      // unregistered: harmless no-ops
    BackgroundTimer::start(h);
    REQUIRE(loop.liveHandleCount() == 0);
}

// Found by the Relay demo: a slow onTick lets expirations accumulate on the timerfd;
// the handler then fired once per expiration — kept firing after a tick CANCELLED its own timer
// ("tick 107 of 100", six finishes) and starved the loop. Ruled: ticks are COALESCED — one onTick
// per readiness — and a cancelling tick is the last.
namespace {
struct SelfCancelling : public TimerHandler {
    int ticks = 0;
    int cancelAt = 3;
    void onTick() override {
        ++ticks;
        if (ticks == 1) ::std::this_thread::sleep_for(::std::chrono::milliseconds(80));   // let ~8 expirations pile up
        if (ticks == cancelAt) BackgroundTimer::cancel(::std::static_pointer_cast<TimerHandler>(shared_from_this()));
    }
    ::std::shared_ptr<TimerHandler> shared_from_this() { return _self.lock(); }
    ::std::weak_ptr<TimerHandler> _self;
};
}

TEST_CASE("a tick that cancels its timer is the last tick, even with expirations piled up") {
    auto& loop = EventLoop::shared();
    auto h = ::std::make_shared<SelfCancelling>();
    h->_self = h;
    BackgroundTimer::register_withInterval(h, 10);
    BackgroundTimer::start(h);
    for (int i = 0; i < 100 && loop.liveHandleCount() > 0; ++i) loop.runOnce(20);
    CHECK(h->ticks == 3);                           // not 3 + the piled-up remainder
    CHECK(loop.liveHandleCount() == 0);
}

namespace {
struct SlowOnce : public TimerHandler {
    int ticks = 0;
    void onTick() override {
        ++ticks;
        if (ticks == 1) ::std::this_thread::sleep_for(::std::chrono::milliseconds(85));   // ~8 expirations pile up
    }
};
}

TEST_CASE("ticks are coalesced: expirations piled up during a slow tick fire ONE onTick") {
    auto& loop = EventLoop::shared();
    auto h = ::std::make_shared<SlowOnce>();
    BackgroundTimer::register_withInterval(h, 10);
    BackgroundTimer::start(h);
    for (int i = 0; i < 20 && h->ticks < 2; ++i) loop.runOnce(20);   // the slow tick, then the next readiness
    REQUIRE(h->ticks >= 2);
    const int after = h->ticks;
    // the second tick covered the pile-up: it did not fire ~8 times in a row
    CHECK(after <= 3);
    BackgroundTimer::cancel(h);
    CHECK(loop.liveHandleCount() == 0);
}
