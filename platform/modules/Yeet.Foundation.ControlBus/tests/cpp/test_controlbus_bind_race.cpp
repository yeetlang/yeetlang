// test_controlbus_bind_race.cpp — regression for L0.8 (bind-before-register).
//
// The bug: subscribeMain/subscribeBackground pushed the handler's weak ref into
// the bus registry BEFORE binding the handler's `_state` back-reference
// (bind_handler_state). A publish from another thread could then deliver to the
// handler — and read `_state` via subscription() — in the window after the handler
// was registered but before `_state` was written. That is a data race on the
// non-atomic weak_ptr `_state` (and the reason a `[self deactivate]` inside such a
// delivery would silently no-op).
//
// This is inherently a race, so the authoritative regression runs on the
// ThreadSanitizer lane: two threads drive the register->bind window — one churns
// subscriptions (the WRITER of `_state`), one hammers publish on the same topic
// (the READER of `_state`, through a closure body that touches `self`). TSan
// reports a data race on the UNFIXED code and is clean once bind precedes
// registration. On a plain build the test simply exercises the paths (no crash /
// no UB); it makes no timing-dependent assertion, since the symptom cannot be
// observed deterministically without the sanitizer.
//
// Keep this file tagged [tsan] so the sanitizer gate runs it; the plain C++ gate
// runs it too (as a smoke/stress of the subscribe<->publish race paths).

#include <catch2/catch_all.hpp>
#include "yeet_foundation_controlbus.h"

#include <atomic>
#include <memory>
#include <string>
#include <thread>
#include <vector>

using namespace Yeet::Foundation::ControlBus;

namespace {
// Drive the register->bind window hard: a small live set (so publish stays cheap
// and the publisher keeps hitting freshly-registered handlers) churned against a
// publisher hammering the same topic. `reader` is what the closure body reads on
// delivery — the same `_state` the subscribe path writes under the bug.
void run_bind_race(bool background) {
    const std::string topic = background ? "bind.race.bg" : "bind.race.main";
    std::atomic<bool> stop{false};
    std::atomic<long> deliveries{0};

    // Several publishers so a freshly-registered-but-not-yet-bound handler is far
    // more likely to be collected and delivered to inside the register->bind window.
    std::vector<std::thread> pubs;
    for (int t = 0; t < 4; ++t)
        pubs.emplace_back([&] {
            while (!stop.load(std::memory_order_relaxed))
                ControlBus::publish(topic, "x");
        });

    std::vector<Subscription> keep;
    for (int i = 0; i < 20000; ++i) {
        auto ch = std::make_shared<ClosurePacketHandler>();
        auto* raw = ch.get();
        ch->_fn = [raw, &deliveries](ControlBusPacket) {
            // Read side of the race: reach for `self` (reads _state).
            if (raw->subscription().active()) deliveries.fetch_add(1, std::memory_order_relaxed);
        };
        if (background)
            keep.push_back(ControlBusImpl::instance().subscribeBackground(topic, ch));
        else
            keep.push_back(ControlBusImpl::instance().subscribeMain(topic, ch));
        // Bounded live set: drop older subscriptions so publish stays cheap. The
        // publisher may hold a strong handler ref across a drop; that is fine and
        // is NOT the bug under test (it is ordinary teardown-during-delivery, which
        // is separately lifetime-safe). TSan does not flag it — only the
        // register->bind write/read race.
        if (keep.size() > 24) keep.erase(keep.begin(), keep.begin() + 12);
    }

    stop.store(true, std::memory_order_relaxed);
    for (auto& p : pubs) p.join();
    keep.clear();
    SUCCEED();  // the assertion is TSan's: a clean run = no register->bind data race
}
}  // namespace

TEST_CASE("L0.8: subscribeMain binds _state before the bus can deliver", "[async][tsan][bind]") {
    run_bind_race(/*background=*/false);
}

TEST_CASE("L0.8: subscribeBackground binds _state before the bus can deliver", "[async][tsan][bind]") {
    run_bind_race(/*background=*/true);
}
