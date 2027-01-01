// test_controlbus_exceptions.cpp — A.5 / L1.1: a throwing handler is caught, logged,
// and delivery continues; the process is never taken down by one bad handler.
// (The diagnostic line goes to stderr; these tests assert the survival + continued
// delivery behaviour, not the log text.)

#include <catch2/catch_all.hpp>
#include "yeet_foundation_controlbus.h"

#include <atomic>
#include <chrono>
#include <memory>
#include <stdexcept>
#include <string>
#include <thread>

using namespace Yeet::Foundation::ControlBus;

namespace {
struct ThrowingHandler : public PacketHandler {
    void handlePacket(ControlBusPacket) override { throw std::runtime_error("boom"); }
};
struct RecordingHandler : public PacketHandler {
    std::atomic<int> calls{0};
    void handlePacket(ControlBusPacket) override { calls.fetch_add(1); }
};
}  // namespace

TEST_CASE("sync lane: a throwing handler is survived; later subscribers still get the message", "[controlbus][exceptions]") {
    const std::string topic = "exc.sync";
    auto bad  = std::make_shared<ThrowingHandler>();
    auto good = std::make_shared<RecordingHandler>();
    ControlBus::subscribe(topic, bad);    // registered first: it throws
    ControlBus::subscribe(topic, good);   // must still be delivered to

    REQUIRE_NOTHROW(ControlBus::publish(topic, "x"));   // publisher is not taken down
    CHECK(good->calls.load() == 1);                      // delivery continued past the thrower
}

TEST_CASE("background lane: a throwing handler is survived; the queue keeps draining", "[controlbus][async][exceptions]") {
    const std::string topic = "exc.bg";
    auto bad = std::make_shared<ThrowingHandler>();
    auto rec = std::make_shared<RecordingHandler>();
    auto subBad = ControlBus::subscribeBackground(topic, bad);
    auto subRec = ControlBus::subscribeBackground(topic, rec);

    // Two publishes: the bad handler throws on each (caught on the pool thread,
    // process survives); the recorder must receive both.
    ControlBus::publish(topic, "1");
    ControlBus::publish(topic, "2");
    for (int i = 0; i < 200 && rec->calls.load() < 2; ++i)
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    CHECK(rec->calls.load() == 2);   // the pool worker kept running past the throws
}
