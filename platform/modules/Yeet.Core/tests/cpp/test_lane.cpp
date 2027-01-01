// test_lane.cpp — unit tests for the Core Lane primitive (A.1, L0.1).
//
// Lane is the internal runtime facility that gives the lane model one exact
// answer to "am I on this lane's thread?", plus a cross-thread mailbox and an
// injectable wake. These tests pin: exact thread identity (no false positives
// from another thread), FIFO cross-thread post/drain, the wake hook firing on
// post, and that drain runs on the calling thread only. Runs on the sanitizer
// lane too (the mailbox is cross-thread).

#include <catch2/catch_all.hpp>
#include "yeet_core.h"

#include <atomic>
#include <thread>
#include <vector>

using Yeet::Core::rt::Lane;
using Yeet::Core::rt::LaneRegistry;

TEST_CASE("Lane identity is exact and per-thread", "[lane]") {
    Lane lane;
    CHECK_FALSE(lane.has_thread());
    CHECK_FALSE(lane.is_current());   // nothing bound yet

    lane.bind_current_thread();
    CHECK(lane.has_thread());
    CHECK(lane.is_current());         // this thread is the lane thread

    // Another thread must NOT see itself as the lane thread.
    std::atomic<bool> other_is_current{true};
    std::thread t([&] { other_is_current.store(lane.is_current()); });
    t.join();
    CHECK_FALSE(other_is_current.load());
}

TEST_CASE("Lane mailbox delivers cross-thread posts in FIFO order on drain", "[lane]") {
    Lane lane;
    lane.bind_current_thread();   // this (test) thread owns the lane

    std::vector<int> order;
    const int N = 1000;
    std::thread producer([&] {
        for (int i = 0; i < N; ++i) lane.post([&order, i] { order.push_back(i); });
    });
    producer.join();

    CHECK(lane.pending() == static_cast<std::size_t>(N));
    std::size_t ran = lane.drain();
    CHECK(ran == static_cast<std::size_t>(N));
    CHECK(lane.pending() == 0);

    // FIFO: the closures ran in post order.
    REQUIRE(order.size() == static_cast<std::size_t>(N));
    bool in_order = true;
    for (int i = 0; i < N; ++i) if (order[i] != i) { in_order = false; break; }
    CHECK(in_order);
}

TEST_CASE("Lane wake hook fires on post", "[lane]") {
    Lane lane;
    lane.bind_current_thread();
    std::atomic<int> wakes{0};
    lane.set_wake([&] { wakes.fetch_add(1, std::memory_order_relaxed); });

    lane.post([] {});
    lane.post([] {});
    CHECK(wakes.load() == 2);

    lane.clear_wake();
    lane.post([] {});
    CHECK(wakes.load() == 2);   // no wake after clear
    CHECK(lane.pending() == 3); // but still enqueued
}

TEST_CASE("Lane drain lets a closure post more work (runs next drain)", "[lane]") {
    Lane lane;
    lane.bind_current_thread();
    std::atomic<int> ran{0};
    lane.post([&] {
        ran.fetch_add(1);
        lane.post([&] { ran.fetch_add(1); });   // re-entrant post during drain
    });
    std::size_t first = lane.drain();
    CHECK(first == 1);          // only the originally-queued closure
    CHECK(ran.load() == 1);
    std::size_t second = lane.drain();
    CHECK(second == 1);         // the one posted during the first drain
    CHECK(ran.load() == 2);
}

TEST_CASE("LaneRegistry::main is a stable singleton lane", "[lane]") {
    CHECK(&LaneRegistry::instance().main() == &LaneRegistry::instance().main());
}

TEST_CASE("LaneRegistry is a pointer-stable inventory: main is lane 0, growth never moves a lane (C1.2)",
          "[lane][c1]") {
    auto& reg = LaneRegistry::instance();

    // Lane 0 is the main lane, addressable by index, stable across calls.
    CHECK(&reg.main() == &reg.at(0));
    Lane* lane0 = &reg.main();

    // add_lane() appends worker lanes and hands back stable, distinct references.
    std::size_t before = reg.count();
    Lane& w1 = reg.add_lane();
    Lane& w2 = reg.add_lane();
    CHECK(reg.count() == before + 2);
    CHECK(&reg.at(before)     == &w1);
    CHECK(&reg.at(before + 1) == &w2);
    CHECK(&w1 != &w2);
    CHECK(&w1 != lane0);

    // The R2 guarantee: growing the inventory must not relocate any existing lane —
    // a home pointer captured by an earlier-created serialized object stays valid.
    CHECK(&reg.main() == lane0);
    CHECK(&reg.at(0)  == lane0);
}
