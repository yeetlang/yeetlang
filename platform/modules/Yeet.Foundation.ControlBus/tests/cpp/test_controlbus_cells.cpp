// test_controlbus_cells.cpp —  as narrowed by §9.10: the Broker's values-only
// coordination cells (BrokerCounter / BrokerFlag / BrokerStatus) and the §9.4 lock guard. A DETERMINISTIC matrix.
//
// Covered:
//   • BrokerCounter: get/set/add/tryTake (the quota primitive: exact at the boundary) /update (RMW,
//     returns the new value, body sees the current one);
//   • BrokerFlag: get/set/compareAndSet (one-winner claim)/toggle;
//   • BrokerStatus: get/set/compareAndSet (guarded transition)/update;
//   • the registry (§4 rule 3): first ask creates with `initial`; every later ask by that name
//     returns the SAME cell (initial ignored) — two handles, one value; a name held by another
//     kind throws; names are per Broker (two Brokers, same name, two cells); a handle keeps its
//     cell alive after the Broker drops; a default-constructed handle throws on use;
//   • the §9.4 guard, each forbidden act inside an update body throwing a ::Yeet::Core::Exception
//     to the caller: touching the SAME cell (re-entry), touching ANOTHER cell, a cell lookup,
//     Lane::post (a cross-lane send), ControlBus::publish, Broker::publish — and after the throw
//     the value is unchanged, the lock is released (the next operation works) and the thread
//     is no longer marked (a publish outside the body works);
//   • a body that throws its own exception: propagated, value unchanged, lock released;
//   • the guard is scoped to the body: a cell operation from a packet handler (not inside any
//     body) is fine.

#include <catch2/catch_all.hpp>
#include "yeet_foundation_controlbus.h"

#include <memory>
#include <stdexcept>
#include <string>

using namespace Yeet::Foundation::ControlBus;

namespace {
void bind_main() { (void)ControlBusImpl::instance(); }
void pump() { while (ControlBus::drainMainLane() > 0) {} }
}  // namespace

TEST_CASE("BrokerCounter: get/set/add/update, and tryTake is exact at the boundary", "[broker][cell]") {
    bind_main();
    Broker b;
    BrokerCounter c = b.counter("hits", 10);
    CHECK(c.get() == 10);
    CHECK(c.add(5) == 15);
    CHECK(c.add(-3) == 12);
    c.set(3);
    CHECK(c.get() == 3);
    CHECK(c.tryTake(2));           // 3 -> 1
    CHECK(c.get() == 1);
    CHECK_FALSE(c.tryTake(2));     // 1 < 2: refused, unchanged
    CHECK(c.get() == 1);
    CHECK(c.tryTake(1));           // exactly the last slot
    CHECK_FALSE(c.tryTake(1));     // empty
    CHECK(c.get() == 0);
    int64_t seen = -1;
    CHECK(c.update([&](int64_t n) { seen = n; return n + 42; }) == 42);   // returns the NEW value
    CHECK(seen == 0);                                                      // the body saw the current one
    CHECK(c.get() == 42);
}

TEST_CASE("BrokerFlag: get/set/compareAndSet is a one-winner claim/toggle", "[broker][cell]") {
    bind_main();
    Broker b;
    BrokerFlag f = b.flag("claimed", false);
    CHECK_FALSE(f.get());
    CHECK(f.compareAndSet(false, true));        // the claim
    CHECK_FALSE(f.compareAndSet(false, true));  // a second claimant loses
    CHECK(f.get());
    CHECK_FALSE(f.toggle());                    // true -> false, returns the new value
    CHECK(f.toggle());
    f.set(false);
    CHECK_FALSE(f.get());
}

TEST_CASE("BrokerStatus: get/set/compareAndSet is a guarded transition/update", "[broker][cell]") {
    bind_main();
    Broker b;
    BrokerStatus s = b.status("phase", "idle");
    CHECK(s.get() == "idle");
    CHECK(s.compareAndSet("idle", "running"));
    CHECK_FALSE(s.compareAndSet("idle", "running"));   // already left idle
    CHECK(s.get() == "running");
    CHECK(s.update([](std::string cur) { return cur + "!"; }) == "running!");
    s.set("done");
    CHECK(s.get() == "done");
}

TEST_CASE("registry: first ask creates, later asks return the SAME cell, initial ignored", "[broker][cell][registry]") {
    bind_main();
    Broker b;
    BrokerCounter a = b.counter("n", 7);
    BrokerCounter z = b.counter("n", 999);           // same name -> same cell; 999 ignored
    CHECK(z.get() == 7);
    a.add(1);
    CHECK(z.get() == 8);                       // two handles, one value
    BrokerFlag f1 = b.flag("f", true), f2 = b.flag("f", false);
    CHECK(f2.get());                           // the first initial stuck
    f1.set(false);
    CHECK_FALSE(f2.get());
    BrokerStatus s1 = b.status("s", "a"), s2 = b.status("s", "b");
    CHECK(s2.get() == "a");
}

TEST_CASE("registry: a name held by another kind throws; names are per Broker", "[broker][cell][registry]") {
    bind_main();
    Broker b1, b2;
    b1.counter("x", 0);
    CHECK_THROWS_AS(b1.flag("x", false), ::Yeet::Core::Exception);
    CHECK_THROWS_AS(b1.status("x", ""), ::Yeet::Core::Exception);
    try { b1.flag("x", false); FAIL("expected a throw"); }
    catch (const ::Yeet::Core::Exception& e) {
        CHECK(e.message.find("BrokerCounter") != std::string::npos);   // says what it already is
        CHECK(e.message.find("BrokerFlag") != std::string::npos);      // and what was asked
    }
    b1.flag("y", true);
    CHECK_THROWS_AS(b1.counter("y", 0), ::Yeet::Core::Exception);
    CHECK_NOTHROW(b1.counter("x", 0));                           // the right kind is fine
    BrokerCounter other = b2.counter("x", 100);                        // another Broker: its own "x"
    CHECK(other.get() == 100);
    CHECK(b1.counter("x", 0).get() == 0);
}

TEST_CASE("registry: a handle keeps its cell alive after the Broker drops; an empty handle throws on use", "[broker][cell][registry]") {
    bind_main();
    BrokerCounter survivor;
    {
        Broker b;
        survivor = b.counter("n", 5);
    }                                           // the Broker (and its registry) is gone
    CHECK(survivor.add(1) == 6);                // the handle still owns the cell
    BrokerCounter none;
    CHECK_THROWS_AS(none.get(), ::Yeet::Core::Exception);
    BrokerFlag noFlag;
    CHECK_THROWS_AS(noFlag.toggle(), ::Yeet::Core::Exception);
    BrokerStatus noStatus;
    CHECK_THROWS_AS(noStatus.get(), ::Yeet::Core::Exception);
}

TEST_CASE("§9.4 guard: re-entering the same cell inside an update body throws; value unchanged; lock released", "[broker][cell][guard]") {
    bind_main();
    Broker b;
    BrokerCounter c = b.counter("n", 1);
    CHECK_THROWS_AS(c.update([&](int64_t n) { (void)c.get(); return n + 100; }), ::Yeet::Core::Exception);
    CHECK(c.get() == 1);                        // the body's result was never stored
    CHECK(c.add(1) == 2);                       // the lock was released on the throw
    try { c.update([&](int64_t n) { c.set(0); return n; }); FAIL("expected a throw"); }
    catch (const ::Yeet::Core::Exception& e) {
        CHECK(e.message.find("update:do:") != std::string::npos);   // names the rule
        CHECK(e.message.find("9.4") != std::string::npos);
    }
}

TEST_CASE("§9.4 guard: touching another cell, or looking one up, inside a body throws", "[broker][cell][guard]") {
    bind_main();
    Broker b;
    BrokerCounter c = b.counter("n", 0);
    BrokerFlag f = b.flag("f", false);
    BrokerStatus s = b.status("s", "idle");
    CHECK_THROWS_AS(c.update([&](int64_t n) { f.set(true); return n; }), ::Yeet::Core::Exception);
    CHECK_FALSE(f.get());
    CHECK_THROWS_AS(s.update([&](std::string cur) { (void)c.get(); return cur; }), ::Yeet::Core::Exception);
    CHECK_THROWS_AS(c.update([&](int64_t n) { (void)b.counter("other", 0); return n; }), ::Yeet::Core::Exception);
    CHECK(c.get() == 0);
}

TEST_CASE("§9.4 guard: a send inside a body throws — Lane::post, ControlBus::publish, Broker::publish", "[broker][cell][guard]") {
    bind_main();
    Broker b;
    BrokerCounter c = b.counter("n", 0);
    auto& main = ::Yeet::Core::rt::LaneRegistry::instance().main();
    CHECK_THROWS_AS(c.update([&](int64_t n) { main.post([] {}); return n + 1; }), ::Yeet::Core::Exception);
    CHECK_THROWS_AS(c.update([&](int64_t n) { ControlBus::publish("t", "x"); return n + 1; }), ::Yeet::Core::Exception);
    CHECK_THROWS_AS(c.update([&](int64_t n) { b.publish("t", "x"); return n + 1; }), ::Yeet::Core::Exception);
    CHECK(c.get() == 0);
    // Outside the body the thread is unmarked again: the same sends work.
    CHECK_NOTHROW(main.post([] {}));
    CHECK_NOTHROW(ControlBus::publish("t", "x"));
    CHECK_NOTHROW(b.publish("t", "x"));
    pump();
}

TEST_CASE("a body's own exception propagates; value unchanged; lock released", "[broker][cell][guard]") {
    bind_main();
    Broker b;
    BrokerCounter c = b.counter("n", 3);
    CHECK_THROWS_AS(c.update([](int64_t) -> int64_t { throw std::runtime_error("mine"); }), std::runtime_error);
    CHECK(c.get() == 3);
    CHECK(c.update([](int64_t n) { return n * 2; }) == 6);
}

TEST_CASE("the guard is scoped to the body: a cell operation from a packet handler is fine", "[broker][cell]") {
    bind_main();
    Broker b;
    BrokerCounter c = b.counter("delivered", 0);
    auto sub = b.subscribe("t", std::make_shared<ClosurePacketHandler>([&](ControlBusPacket) { c.add(1); }));
    for (int i = 0; i < 5; ++i) b.publish("t", "x");
    pump();
    CHECK(c.get() == 5);
}
