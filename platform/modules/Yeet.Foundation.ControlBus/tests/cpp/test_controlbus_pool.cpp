// test_controlbus_pool.cpp — regression for L0.9 (worker-pool sizing).
//
// Before: the pool width was min(hardware_concurrency(), 4) — an 8-core box got 4,
// and there was no way to change it. After: the default is the core count (no cap)
// and [ControlBus setWorkers:] configures it, read when the pool is (re)spawned.
//
// Standalone file (compiled alone) so the process starts with an unconstructed
// pool and these checks are deterministic.

#include <catch2/catch_all.hpp>
#include "yeet_foundation_controlbus.h"

#include <atomic>
#include <chrono>
#include <memory>
#include <string>
#include <thread>

using namespace Yeet::Foundation::ControlBus;

TEST_CASE("L0.9: pool defaults to core count; setWorkers: configures it", "[pool]") {
    unsigned hc = std::thread::hardware_concurrency();
    if (hc == 0) hc = 2;

    // Pool not yet constructed: workerCount() reports the width it WOULD spawn with
    // — the core count, with no cap at 4.
    CHECK(ControlBus::workerCount() == static_cast<int64_t>(hc));

    // Configure before the pool spawns; the getter reflects it without spawning.
    ControlBus::setWorkers(3);
    CHECK(ControlBus::workerCount() == 3);

    // Clamped to at least 1.
    ControlBus::setWorkers(0);
    CHECK(ControlBus::workerCount() == 1);

    // Settle on 3 and force the pool to actually construct via a background
    // subscription + publish; confirm the live pool adopted the configured width.
    ControlBus::setWorkers(3);
    const std::string topic = "pool.size.topic";
    std::atomic<int> hits{0};
    auto h = std::make_shared<ClosurePacketHandler>(
        [&](ControlBusPacket) { hits.fetch_add(1, std::memory_order_relaxed); });
    auto sub = ControlBusImpl::instance().subscribeBackground(topic, h);
    ControlBus::publish(topic, "x");
    for (int i = 0; i < 200 && hits.load() == 0; ++i)
        std::this_thread::sleep_for(std::chrono::milliseconds(5));

    CHECK(hits.load() >= 1);                  // pool really ran the handler
    CHECK(ControlBus::workerCount() == 3);    // live pool width == configured
}
