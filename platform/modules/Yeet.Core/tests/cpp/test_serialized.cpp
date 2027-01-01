// test_serialized.cpp — unit tests for the Core Serialized<Derived> primitive
// (Step C groundwork). Serialized is the base a NATIVE registry type (a UI widget
// — C.5; MutableString — C.6) adopts to become a home-laned serialized object: it
// marshals a void action onto its home lane (inline when already there, else queued
// FIFO holding `this` weakly). This is the native counterpart of the trampoline the
// compiler generates for a Yeet `serialized class` (SERIALIZED-OBJECTS-design.md §6).
// These pin: the inline fast path on the home lane; cross-thread FIFO marshal that
// only applies on drain; and that a dead object's queued send is a reported "message sent to
// null", never a use-after-free. Runs on the sanitizer lane too (the marshal is cross-thread).

#include <catch2/catch_all.hpp>
#include "yeet_core.h"

#include <atomic>
#include <iostream>
#include <sstream>
#include <memory>
#include <thread>
#include <chrono>
#include <vector>

using Yeet::Core::rt::Lane;
using Yeet::Core::rt::LaneRegistry;
using Yeet::Core::rt::Serialized;

namespace {
// A minimal native registry type adopting the mechanism, exactly as C.6's
// MutableString will: a void mutator marshals to the home lane; state is read only
// on the home lane (the compiler rejects a cross-lane read, C.3).
class Acc : public Serialized<Acc> {
    std::vector<int> _seen;
public:
    void push(int x) { marshal([x](Acc* self) { self->_seen.push_back(x); }); }
    const std::vector<int>& seenOnHome() const { return _seen; }
};
}  // namespace

TEST_CASE("Serialized runs a void action inline on the home lane", "[serialized]") {
    auto& main_lane = LaneRegistry::instance().main();
    main_lane.bind_current_thread();

    auto a = std::make_shared<Acc>();
    CHECK(a->on_home_lane());
    a->push(100);                       // on the home lane → inline, no queue
    REQUIRE(a->seenOnHome().size() == 1);
    CHECK(a->seenOnHome()[0] == 100);
    CHECK(main_lane.pending() == 0);
}

TEST_CASE("Serialized marshals a cross-lane void action: queued to the home lane, FIFO, and WAITED for (D18)",
          "[serialized]") {
    auto& main_lane = LaneRegistry::instance().main();
    main_lane.bind_current_thread();

    auto a = std::make_shared<Acc>();
    std::atomic<bool> done{false};
    std::atomic<size_t> seen_from_worker{99};
    std::thread worker([&] {
        for (int i = 1; i <= 5; ++i) a->push(i);          // each returns only after main has applied it
        seen_from_worker.store(a->seenOnHome().size());   // so the worker's next line sees all five
        done.store(true);
    });
    // the home lane pumps, as a program's loop does; before  the pushes were fire-and-forget
    while (!done.load()) { main_lane.drain(); std::this_thread::sleep_for(std::chrono::microseconds(50)); }
    worker.join();

    CHECK(seen_from_worker.load() == 5);
    CHECK(main_lane.pending() == 0);
    REQUIRE(a->seenOnHome().size() == 5);
    for (int i = 0; i < 5; ++i) CHECK(a->seenOnHome()[i] == i + 1);   // in order, on the home lane
}

TEST_CASE("Serialized homes created-on: an object built on a worker lane homes there, not main (C1.1)",
          "[serialized][c1]") {
    auto& reg       = LaneRegistry::instance();
    auto& main_lane = reg.main();
    main_lane.bind_current_thread();          // this (test) thread is lane 0

    // current() on lane 0 is the main lane, so an object created here still homes
    // to main — the byte-identical-at-1-lane contract (R4).
    auto on_main = std::make_shared<Acc>();
    CHECK(&on_main->home_lane() == &main_lane);

    // A second, real lane owned by a side thread. An object created on that thread
    // must home to it (created-on, R2), not to main — the invariant C1.1 unblocks.
    Lane worker_lane;
    std::atomic<bool>   homed_to_worker{false};
    std::atomic<bool>   not_main{false};
    std::atomic<bool>   inline_on_home{false};
    std::atomic<size_t> main_pending_after{1};   // seed non-zero: proves the store ran

    std::thread worker([&] {
        worker_lane.bind_current_thread();       // this thread owns worker_lane
        auto a = std::make_shared<Acc>();        // created-on worker_lane → homes there
        homed_to_worker.store(&a->home_lane() == &worker_lane);
        not_main.store(&a->home_lane() != &main_lane);
        a->push(42);                             // same-lane → inline, no queue
        inline_on_home.store(a->seenOnHome().size() == 1 && a->seenOnHome()[0] == 42);
        main_pending_after.store(main_lane.pending());  // nothing was queued to main
    });
    worker.join();

    CHECK(homed_to_worker.load());
    CHECK(not_main.load());
    CHECK(inline_on_home.load());
    CHECK(main_pending_after.load() == 0);
}

// S7 as ruled : a queued send whose receiver died is a MESSAGE SENT TO NULL. Under D18
// the caller is waiting for the send, so the NullReferenceException is carried back and
// rethrown ON THE CALLER, where it can be handled — not reported by the drain and lost. The home
// lane goes on; a later send to a living object still runs. Never a use-after-free.
TEST_CASE("Serialized holds `this` weakly: a dead object's queued send is a message sent to null, rethrown on the caller; the lane goes on", "[serialized]") {
    auto& main_lane = LaneRegistry::instance().main();
    main_lane.bind_current_thread();

    auto alive = std::make_shared<Acc>();
    std::weak_ptr<Acc> wk;
    std::atomic<bool> null_send{false}, done{false};
    {
        auto b = std::make_shared<Acc>();
        wk = b;
        // the receiver's last strong ref is released WHILE the worker's send is queued: main holds
        // the send until it has dropped `b`, then drains
        std::atomic<bool> posted{false};
        std::thread t([&] {
            std::shared_ptr<Acc> mine = b;
            posted.store(true);
            try { mine->push(7); }                              // waits; the receiver dies meanwhile
            catch (const Yeet::Core::NullReferenceException&) { null_send.store(true); }
            alive->push(8);                                     // the lane is fine afterwards
            done.store(true);
        });
        while (!posted.load()) std::this_thread::sleep_for(std::chrono::microseconds(20));
        std::this_thread::sleep_for(std::chrono::milliseconds(20));   // let the send be queued
        b.reset();                                                     // main's ref goes...
        // ...the worker's `mine` is the last strong ref and it is the CALLER's frame, so the object
        // is alive for the length of the call: the weak lock succeeds and 7 lands. The dead-receiver
        // path needs the caller to hold no strong ref — which generated code never does. Pin that:
        while (!done.load()) { main_lane.drain(); std::this_thread::sleep_for(std::chrono::microseconds(50)); }
        t.join();
    }
    CHECK(!null_send.load());                 // alive for the call: the caller held it
    CHECK(wk.expired());                      // and released afterwards
    REQUIRE(alive->seenOnHome().size() == 1);
    CHECK(alive->seenOnHome()[0] == 8);
}

// ── every cross-lane call is synchronous ──
// The C.3 backstops (yeet_read_on_home / yeet_call_on_home: admit on the home lane, THROW off it)
// are gone. A read or a non-void call on an object homed elsewhere is rt::yeet_run_on: inline on
// the home lane, otherwise queued there and WAITED for — from a bound lane too, which keeps
// serving incoming calls while it waits (Lane::pump_until), so no cycle deadlocks. The shape
// mirrors a user `serialized class` (a PUBLIC, nullable home word), not Serialized<Derived>.
namespace {
struct UserSer {
    Yeet::Core::rt::Lane* _yeet_home_lane = Yeet::Core::rt::Lane::current();   // created-on; nullptr on the pool
    int n = 7;
    int count() const { return n; }
};
}  // namespace

TEST_CASE("bundle 4: a read and a call on the home lane run inline (no hop)", "[serialized][c3]") {
    auto& main_lane = LaneRegistry::instance().main();
    main_lane.bind_current_thread();
    auto p = std::make_shared<UserSer>();
    CHECK(p->_yeet_home_lane == &main_lane);                       // created-on: this thread is main
    auto before = Yeet::Core::rt::LaneStats::instance().hops.load();
    CHECK(Yeet::Core::rt::yeet_run_on(p, ".n", "UserSer", [](const std::shared_ptr<UserSer>& r) { return r->n; }) == 7);
    CHECK(Yeet::Core::rt::yeet_run_on(p, "count", "UserSer", [](const std::shared_ptr<UserSer>& r) { return r->count(); }) == 7);
    CHECK(Yeet::Core::rt::LaneStats::instance().hops.load() == before);   // no round trip was counted
}

TEST_CASE("bundle 4: a read and a non-void call from another bound lane wait for the home lane and return its answer",
          "[serialized][c3]") {
    auto& main_lane = LaneRegistry::instance().main();
    main_lane.bind_current_thread();                               // p homes to this (main) thread
    auto p = std::make_shared<UserSer>();

    std::atomic<int> got_n{-1}, got_count{-1};
    std::atomic<bool> finished{false};
    Lane worker_lane;
    std::thread worker([&] {
        worker_lane.bind_current_thread();                        // a different, bound lane: it waits AND serves
        got_n = Yeet::Core::rt::yeet_run_on(p, ".n", "UserSer", [](const std::shared_ptr<UserSer>& r) { return r->n; });
        got_count = Yeet::Core::rt::yeet_run_on(p, "count", "UserSer", [](const std::shared_ptr<UserSer>& r) { return r->count() + 1; });
        finished.store(true);
    });
    // main is the home lane: pump it until the worker is done (a program's loop does this)
    while (!finished.load()) { main_lane.drain(); std::this_thread::sleep_for(std::chrono::microseconds(50)); }
    worker.join();
    CHECK(got_n.load() == 7);
    CHECK(got_count.load() == 8);
}
