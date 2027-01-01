// Review of Yeet.Foundation.Timer (U-1 … U-3). Each failed before its fix.
// See the  adversarial review, "Stream, Timer, Logging, Reflect, Geometry".
//
//   U-1  an interval of 0 or less registered and "started" a timer that never fires
//   U-2  a timer the system could not create returned as if started
//   U-3  the registry was shared by every lane without a lock
#include <catch2/catch_all.hpp>
#include "yeet_foundation_timer.h"
#include "yeet_foundation_eventloop.h"

#include <atomic>
#include <memory>
#include <sys/resource.h>
#include <thread>
#include <vector>

using namespace ::Yeet::Foundation::EventLoop;
using namespace ::Yeet::Foundation::Timer;

namespace {
struct Count : TimerHandler { std::atomic<int> ticks{0}; void onTick() override { ticks++; } };
}  // namespace

TEST_CASE("U-1: an interval below 1 ms is refused where it is given", "[timer][review-20261206]") {
    auto& loop = EventLoop::shared();
    const auto before = loop.liveHandleCount();
    auto h = std::make_shared<Count>();
    for (int64_t ms : { (int64_t)0, (int64_t)-1, (int64_t)-5000, (int64_t)INT64_MIN }) {
        CHECK_THROWS_AS(BackgroundTimer::register_withInterval(h, ms), ::Yeet::Core::Exception);   // was accepted; never fired
        CHECK_THROWS_AS(BackgroundTimer::start(h, ms), ::Yeet::Core::Exception);
    }
    BackgroundTimer::start(h);                    // nothing was registered by the refused calls
    CHECK(loop.liveHandleCount() == before);
    BackgroundTimer::register_withInterval(h, 1); // 1 ms is the smallest interval
    BackgroundTimer::start(h);
    for (int i = 0; i < 200 && h->ticks.load() < 2; ++i) loop.runOnce(20);
    CHECK(h->ticks.load() >= 2);
    BackgroundTimer::cancel(h);
    CHECK(loop.liveHandleCount() == before);
}

TEST_CASE("U-2: a timer that cannot be created raises, and can be started later", "[timer][review-20261206]") {
    auto& loop = EventLoop::shared();
    const auto before = loop.liveHandleCount();
    auto h = std::make_shared<Count>();
    BackgroundTimer::register_withInterval(h, 5);
    struct rlimit saved{};
    REQUIRE(::getrlimit(RLIMIT_NOFILE, &saved) == 0);
    struct rlimit none = saved;
    none.rlim_cur = 0;                            // no new descriptor can be opened
    REQUIRE(::setrlimit(RLIMIT_NOFILE, &none) == 0);
    bool raised = false;
    try { BackgroundTimer::start(h); } catch (const ::Yeet::Core::Exception&) { raised = true; }
    REQUIRE(::setrlimit(RLIMIT_NOFILE, &saved) == 0);
    CHECK(raised);                                // was: returned as if started
    CHECK(loop.liveHandleCount() == before);
    BackgroundTimer::start(h);                    // the registration survived; now it arms
    for (int i = 0; i < 200 && h->ticks.load() < 2; ++i) loop.runOnce(20);
    CHECK(h->ticks.load() >= 2);
    BackgroundTimer::cancel(h);
    CHECK(loop.liveHandleCount() == before);
}

TEST_CASE("U-3: registering and cancelling from several threads at once", "[timer][review-20261206]") {
    // The registry only (no timer is armed): under ThreadSanitizer this reported a race on
    // the map; without it, it could corrupt the map.
    std::vector<std::thread> ts;
    std::atomic<int> rounds{0};
    for (int t = 0; t < 4; ++t) ts.emplace_back([&] {
        for (int i = 0; i < 2000; ++i) {
            auto h = std::make_shared<Count>();
            BackgroundTimer::register_withInterval(h, 10);
            BackgroundTimer::stop(h);
            BackgroundTimer::cancel(h);
            rounds++;
        }
    });
    for (auto& t : ts) t.join();
    CHECK(rounds.load() == 8000);
}
