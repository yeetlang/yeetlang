// test_controlbus_offload.cpp — C1.5 offload lane.
//
// [ControlBus offload:do:{…}] runs a blocking job on the worker pool, off the hot reactor
// lanes. The caller does not block on it; the job returns its result itself — here by a
// void send to a serialized object homed on the main lane, which marshals to that lane. Since
// Homelane (D18) the job WAITS for that send to run: main must be draining, as a
// program's loop is, and the job's next line sees the result applied.
//
// Its own binary: the test shuts the pool down at the end (terminal until restart), so it
// must not share a process with tests that keep using the background lane afterwards.

#include <catch2/catch_all.hpp>
#include "yeet_foundation_controlbus.h"

#include <atomic>
#include <thread>
#include <chrono>
#include <memory>

using namespace ::Yeet::Foundation::ControlBus;
namespace rt = ::Yeet::Core::rt;

namespace {
// (Named SerializedTally, not Counter: `Counter` is now the module's exported cell type, and this
// file has `using namespace`.) A serialized test fixture: a counter homed on its creating lane.
struct SerializedTally : rt::Serialized<SerializedTally> {
    int n = 0;
    void bump() { marshal([](SerializedTally* c) { c->n++; }); }
};
}  // namespace

TEST_CASE("C1.5: offload runs a blocking job off the caller, result marshals to a home-laned object",
          "[controlbus][offload][c1]") {
    rt::LaneRegistry::instance().main().bind_current_thread();   // this thread = main lane
    auto ctr = std::make_shared<SerializedTally>();                      // homed on the main lane

    auto caller = std::this_thread::get_id();
    std::atomic<std::thread::id> job_thread{};
    std::atomic<bool> done{false};

    auto t0 = std::chrono::steady_clock::now();
    bool submitted = ControlBus::offload([&]() {
        job_thread.store(std::this_thread::get_id());
        std::this_thread::sleep_for(std::chrono::milliseconds(120));   // blocking work
        ctr->bump();                                                    // result → home lane (queued)
        done.store(true);
    });
    auto call_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                       std::chrono::steady_clock::now() - t0).count();

    REQUIRE(submitted);
    CHECK(call_ms < 50);                        // the caller did NOT block on the 120ms job

    // main drains while the job runs — the job's bump() is queued here and waited for there (D18)
    for (int i = 0; i < 400 && !done.load(); ++i) {
        rt::LaneRegistry::instance().main().drain();
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    REQUIRE(done.load());

    CHECK(job_thread.load() != caller);         // the job ran on a pool thread, off the caller
    CHECK(ctr->n == 1);                         // applied on the home lane, before the job went on
    CHECK(rt::LaneRegistry::instance().main().pending() == 0);

    ControlBus::shutdown();                      // join the pool
}
