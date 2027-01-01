// test_controlbus_headless_drain.cpp — A.2 (L0.2): continuous delivery of an
// off-main sync publish in a loop-driven, windowless program.
//
// A sync subscriber must run on the MAIN thread whatever thread published. With a
// window, Window::create installs a main-lane wake that pumps the thread. Without a
// window — a headless program that drives the EventLoop (sockets/timers) — the
// generated main installs the equivalent wake:
//
//     main().set_wake([]{ EventLoop::shared().postToLoop([]{ main().drain(); }); });
//
// so an off-main publish's post() rouses the loop, which drains the mailbox on the
// main thread each turn, rather than the handler waiting for the single exit drain.
//
// This test exercises that runtime mechanism directly, and shows BOTH directions in
// one case: with no wake installed the off-main publish sits undelivered across a
// loop turn (the pre-fix behaviour); once the wake is installed it is delivered on
// the main thread by the loop.

#include <catch2/catch_all.hpp>
#include "yeet_foundation_controlbus.h"
#include "yeet_foundation_eventloop.h"
#include "yeet_core.h"

#include <atomic>
#include <memory>
#include <string>
#include <thread>
#include <chrono>
#include <vector>
#include <mutex>
#include <cstdlib>

using namespace Yeet::Foundation::ControlBus;
using ::Yeet::Foundation::EventLoop::EventLoop;
using ::Yeet::Foundation::EventLoop::ReactorPool;
namespace rt = ::Yeet::Core::rt;

TEST_CASE("off-main publish is delivered on the main thread by the loop (continuous drain)",
          "[controlbus][lane]") {
    auto& lane = rt::LaneRegistry::instance().main();
    lane.bind_current_thread();           // this test thread IS the main lane
    lane.clear_wake();                    // start from a known, wake-less state
    lane.drain();                         // clear any stragglers from earlier cases

    auto& loop = EventLoop::shared();

    std::atomic<int>  delivered{0};
    std::atomic<bool> on_main{false};
    const std::string topic = "headless.drain.topic";

    auto h = std::make_shared<ClosurePacketHandler>([&](ControlBusPacket) {
        on_main.store(rt::LaneRegistry::instance().main().is_current());
        delivered.fetch_add(1);
    });
    // subscribeMain (the closure-form the generated `[ControlBus subscribe:…]` lowers
    // to) binds the handler's Subscription — required for the off-main delivery's A.6
    // active-check to pass. Hold the Subscription so it stays live for the test.
    auto sub = ControlBus::subscribeMain(topic, h);   // sync-lane subscriber

    auto publish_off_main = [&] {
        std::thread worker([&] { ControlBus::publish(topic, ""); });
        worker.join();                    // publish ran entirely off the main thread
    };

    SECTION("without the wake, the loop does not deliver it (pre-fix behaviour)") {
        publish_off_main();               // queued to the main mailbox, no wake fired
        loop.runOnce(20);                 // nothing was posted to the loop
        REQUIRE(delivered.load() == 0);   // still sitting in the mailbox

        // Installing the wake and running the loop now delivers it — on the main thread.
        lane.set_wake([&] { loop.postToLoop([] { rt::LaneRegistry::instance().main().drain(); }); });
        publish_off_main();               // post() now also fires the wake -> postToLoop(drain)
        loop.runOnce(50);                 // loop runs the posted drain -> delivers handler(s)
        REQUIRE(delivered.load() >= 1);
        REQUIRE(on_main.load());          // the handler ran on the main lane's thread
    }

    lane.clear_wake();
    lane.drain();                         // leave the shared lane clean for other cases
}

namespace {
// A serialized counter: bumps route through marshal (inline on its home lane).
// (Named SerializedTally, not Counter: `Counter` is now the module's exported cell type, and this
// file has `using namespace`.) A serialized test fixture: a counter homed on its creating lane.
struct SerializedTally : rt::Serialized<SerializedTally> {
    int n = 0;
    void bump() { marshal([](SerializedTally* c){ c->n++; }); }
};
}  // namespace

TEST_CASE("C1.3 loop-aware bus: an async subscriber is homed to a worker lane and delivered there",
          "[controlbus][lane][c1]") {
    // Bring up two worker reactor lanes so subscribeBackground homes onto one of them.
    ::setenv("YEET_LANES", "2", 1);
    ReactorPool::instance().start();
    REQUIRE(ReactorPool::instance().count() == 2);

    auto main_id = std::this_thread::get_id();
    std::atomic<int>  runs{0};
    std::atomic<bool> on_worker{false}, created_on_home{false}, bumped_inline{false};
    std::mutex seqm; std::vector<int> seq;
    std::shared_ptr<SerializedTally> ctr;   // created inside the handler, on its home worker lane

    auto sub = ControlBus::subscribeBackground("c13.evt",
        [&](ControlBusPacket p) {
            runs.fetch_add(1);
            on_worker.store(std::this_thread::get_id() != main_id);   // ran off the main thread
            if (!ctr) {
                ctr = std::make_shared<SerializedTally>();        // created-on: homes to THIS worker lane
                created_on_home.store(ctr->on_home_lane());
            }
            int before = ctr->n;
            ctr->bump();                                  // same-lane -> inline, applied now, nothing queued
            bumped_inline.store(ctr->n == before + 1 && ctr->home_lane().pending() == 0);
            std::lock_guard<std::mutex> lk(seqm); seq.push_back(std::stoi(p.payload));
        });

    for (int i = 0; i < 5; ++i) ControlBus::publish("c13.evt", std::to_string(i));
    for (int s = 0; s < 500 && runs.load() < 5; ++s)
        std::this_thread::sleep_for(std::chrono::milliseconds(2));

    CHECK(runs.load() == 5);
    CHECK(on_worker.load());          // delivered on a worker lane's thread, not main
    CHECK(created_on_home.load());    // a serialized object made in the handler homes to that lane
    CHECK(bumped_inline.load());      // and its mutation is inline (no marshal queue) — the C.6 win
    {
        std::lock_guard<std::mutex> lk(seqm);
        REQUIRE(seq.size() == 5);
        for (int i = 0; i < 5; ++i) CHECK(seq[i] == i);   // per-subscriber FIFO holds across the lane
    }

    sub.deactivate();
    ReactorPool::instance().stop();
    ::unsetenv("YEET_LANES");
}

// Note: the back-compat / dark path (async via the SerialQueue pool at LaneRegistry::count()
// == 1) is covered by test_controlbus_pool and the other ControlBus suites, which run in
// their own binaries where no ReactorPool is ever started. It cannot be re-tested in THIS
// binary: worker lanes are process-lifetime (C1.2, R8), so once the case above mints them
// the registry never returns to count() == 1.
