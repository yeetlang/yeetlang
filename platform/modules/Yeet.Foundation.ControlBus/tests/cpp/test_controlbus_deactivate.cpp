// test_controlbus_deactivate.cpp — A.6 / L1.5: the sync lane consults `active` at
// delivery. A publish from another thread is marshalled to the main lane's mailbox;
// if the subscription is deactivated before that queued delivery runs, it is skipped
// (matching the background lane, which drops via `closed`).
//
// This test thread is the main lane, so a publish from a worker thread takes the
// marshalled path and the delivery waits in the mailbox until drained here.

#include <catch2/catch_all.hpp>
#include "yeet_foundation_controlbus.h"

#include <atomic>
#include <memory>
#include <string>
#include <thread>

using namespace Yeet::Foundation::ControlBus;

static void drain_main() { ::Yeet::Core::rt::LaneRegistry::instance().main().drain(); }

TEST_CASE("sync lane: deactivate before a marshalled delivery skips it", "[controlbus][deactivate]") {
    ::Yeet::Core::rt::LaneRegistry::instance().main().bind_current_thread();  // this thread = main lane

    const std::string topic = "deact.skip";
    std::atomic<int> calls{0};
    auto h = std::make_shared<ClosurePacketHandler>(
        [&](ControlBusPacket) { calls.fetch_add(1); });
    auto sub = ControlBusImpl::instance().subscribeMain(topic, h);

    // Publish from a worker: not the main lane, so it is queued to the main mailbox.
    std::thread([&] { ControlBus::publish(topic, "x"); }).join();
    CHECK(calls.load() == 0);          // queued, not yet delivered

    sub.deactivate();                   // deactivate before draining
    drain_main();
    CHECK(calls.load() == 0);          // skipped: inactive at delivery
}

TEST_CASE("sync lane: a still-active subscription IS delivered on drain", "[controlbus][deactivate]") {
    ::Yeet::Core::rt::LaneRegistry::instance().main().bind_current_thread();

    const std::string topic = "deact.live";
    std::atomic<int> calls{0};
    auto h = std::make_shared<ClosurePacketHandler>(
        [&](ControlBusPacket) { calls.fetch_add(1); });
    auto sub = ControlBusImpl::instance().subscribeMain(topic, h);

    std::thread([&] { ControlBus::publish(topic, "y"); }).join();
    CHECK(calls.load() == 0);          // queued
    drain_main();                       // still active
    CHECK(calls.load() == 1);          // delivered on the main lane
}
