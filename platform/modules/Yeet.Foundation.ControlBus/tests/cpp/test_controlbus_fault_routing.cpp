// test_controlbus_fault_routing.cpp — : the per-subscription fault override,
// `Broker::onError(subscription, handler)` (BROKER-design §5a / §9.5 refinement). A DETERMINISTIC
// routing matrix: who receives each kind of fault, and what the Broker refuses.
//
// Why it is deterministic: as in the mailbox matrix, at the dark default the Broker's lane is the
// main lane and publish only ENQUEUES; a single pump() then runs every drain on the test thread,
// so each throwing handler faults exactly once, in order, and every expectation is an exact count.
//
// Covered:
//   • the override wins over the Broker-level handler for a throwing handler;
//   • the override wins for the mailbox's own faults (Disconnect shed; Block's same-lane drop);
//   • the override is per subscription — a sibling on the same topic still routes to the Broker's;
//   • a Broker with NO construction-time handler can still get a per-subscription override;
//   • a second onError replaces the first; a null handler clears it (back to the Broker's);
//   • refused: a raw-bus subscription, another Broker's subscription, a default Subscription
//     (a ::Yeet::Core::Exception each time, with the explanation);
//   • a throwing override is log-and-continue — the drain keeps delivering;
//   • a throwing BROKER-level handler is log-and-continue too (hardened in this phase: before,
//     an exception from the fault handler escaped the drain onto the lane);
//   • the override delivers the same BrokerFault (topic + message) the Broker's handler would.

#include <catch2/catch_all.hpp>
#include "yeet_foundation_controlbus.h"

#include <memory>
#include <stdexcept>
#include <string>
#include <vector>

using namespace Yeet::Foundation::ControlBus;

namespace {

void bind_main() { (void)ControlBusImpl::instance(); }
void pump() { while (ControlBus::drainMainLane() > 0) {} }

// A packet handler that throws on payloads starting with "boom", counting deliveries.
struct Thrower {
    int delivered = 0;
    std::shared_ptr<ClosurePacketHandler> handler() {
        return std::make_shared<ClosurePacketHandler>([this](ControlBusPacket p) {
            ++delivered;
            if (p.payload.rfind("boom", 0) == 0) throw std::runtime_error(p.payload);
        });
    }
};

// A fault sink: records every BrokerFault it is handed.
struct Sink {
    std::vector<BrokerFault> got;
    std::function<void(BrokerFault)> fn() { return [this](BrokerFault f) { got.push_back(f); }; }
};

}  // namespace

TEST_CASE("the override wins over the Broker-level handler for a throwing handler", "[broker][fault]") {
    bind_main();
    Sink brokerSink, subSink;
    Broker b(brokerSink.fn());
    Thrower t;
    auto sub = b.subscribe("t", t.handler());
    b.onError(sub, subSink.fn());
    b.publish("t", "boom-1");
    b.publish("t", "ok");
    b.publish("t", "boom-2");
    pump();
    CHECK(t.delivered == 3);                       // faults never stop delivery
    REQUIRE(subSink.got.size() == 2);
    CHECK(subSink.got[0].topic == "t");
    CHECK(subSink.got[0].message == "boom-1");
    CHECK(subSink.got[1].message == "boom-2");
    CHECK(brokerSink.got.empty());                 // routed away from the Broker's handler
}

TEST_CASE("the override is per subscription: a sibling on the same topic keeps the Broker's handler", "[broker][fault]") {
    bind_main();
    Sink brokerSink, subSink;
    Broker b(brokerSink.fn());
    Thrower a, z;
    auto sa = b.subscribe("t", a.handler());
    auto sz = b.subscribe("t", z.handler());
    b.onError(sa, subSink.fn());                   // only `sa` is overridden
    b.publish("t", "boom");
    pump();
    CHECK(a.delivered == 1);
    CHECK(z.delivered == 1);
    REQUIRE(subSink.got.size() == 1);              // sa's fault
    REQUIRE(brokerSink.got.size() == 1);           // sz's fault
    CHECK(subSink.got[0].message == "boom");
    CHECK(brokerSink.got[0].message == "boom");
}

TEST_CASE("a Broker with no construction-time handler still honours a per-subscription override", "[broker][fault]") {
    bind_main();
    Broker b;                                      // default policy: log-and-continue
    Sink subSink;
    Thrower t;
    auto sub = b.subscribe("t", t.handler());
    b.onError(sub, subSink.fn());
    b.publish("t", "boom");
    pump();
    REQUIRE(subSink.got.size() == 1);
    CHECK(subSink.got[0].topic == "t");
    CHECK(subSink.got[0].message == "boom");
}

TEST_CASE("the override receives the mailbox's own faults: a Disconnect shed", "[broker][fault][mailbox]") {
    bind_main();
    Sink brokerSink, subSink;
    Broker b(brokerSink.fn());
    b.setMailboxCapacity(2);
    b.setOverflow(BrokerOverflow::Disconnect);
    Thrower t;
    auto sub = b.subscribe("t", t.handler());
    b.onError(sub, subSink.fn());
    for (int i = 0; i < 5; ++i) b.publish("t", "x");   // the 3rd finds it full -> disconnect
    CHECK_FALSE(sub.active());
    REQUIRE(subSink.got.size() == 1);
    CHECK(subSink.got[0].topic == "t");
    CHECK(subSink.got[0].message.find("disconnected") != std::string::npos);
    CHECK(brokerSink.got.empty());
    CHECK(sub.droppedCount() == 3);
}

TEST_CASE("the override receives Block's same-lane drop", "[broker][fault][mailbox]") {
    bind_main();
    Sink brokerSink, subSink;
    Broker b(brokerSink.fn());
    b.setMailboxCapacity(1);
    b.setOverflow(BrokerOverflow::Block);
    Thrower t;
    auto sub = b.subscribe("t", t.handler());
    b.onError(sub, subSink.fn());
    b.publish("t", "x");
    b.publish("t", "y");                           // full, on the Broker's own lane -> fault + drop
    REQUIRE(subSink.got.size() == 1);
    CHECK(subSink.got[0].message.find("Block") != std::string::npos);
    CHECK(brokerSink.got.empty());
    CHECK(sub.droppedCount() == 1);
}

TEST_CASE("a second onError replaces the first; a null handler clears it back to the Broker's", "[broker][fault]") {
    bind_main();
    Sink brokerSink, first, second;
    Broker b(brokerSink.fn());
    Thrower t;
    auto sub = b.subscribe("t", t.handler());
    b.onError(sub, first.fn());
    b.publish("t", "boom-1");
    pump();
    b.onError(sub, second.fn());                   // replace
    b.publish("t", "boom-2");
    pump();
    b.onError(sub, nullptr);                       // clear
    b.publish("t", "boom-3");
    pump();
    REQUIRE(first.got.size() == 1);  CHECK(first.got[0].message == "boom-1");
    REQUIRE(second.got.size() == 1); CHECK(second.got[0].message == "boom-2");
    REQUIRE(brokerSink.got.size() == 1); CHECK(brokerSink.got[0].message == "boom-3");
}

TEST_CASE("refused: a raw-bus subscription is not the Broker's (fault routing is a Broker feature)", "[broker][fault][bus]") {
    bind_main();
    Broker b;
    Sink sink;
    auto h = std::make_shared<ClosurePacketHandler>([](ControlBusPacket) {});
    auto mainSub = ControlBusImpl::instance().subscribeMain("raw.main", h);          // no mailbox at all
    auto bgSub   = ControlBusImpl::instance().subscribeBackground("raw.bg", h);      // a bus mailbox, no owner
    CHECK_THROWS_AS(b.onError(mainSub, sink.fn()), ::Yeet::Core::Exception);
    CHECK_THROWS_AS(b.onError(bgSub, sink.fn()), ::Yeet::Core::Exception);
    try { b.onError(bgSub, sink.fn()); FAIL("expected a throw"); }
    catch (const ::Yeet::Core::Exception& e) {
        CHECK(e.message.find("Broker") != std::string::npos);                       // says why
    }
    mainSub.deactivate(); bgSub.deactivate();
}

TEST_CASE("refused: another Broker's subscription, and a default Subscription", "[broker][fault]") {
    bind_main();
    Broker b1, b2;
    Sink sink;
    auto h = std::make_shared<ClosurePacketHandler>([](ControlBusPacket) {});
    auto s2 = b2.subscribe("t", h);
    CHECK_THROWS_AS(b1.onError(s2, sink.fn()), ::Yeet::Core::Exception);           // b2's, not b1's
    CHECK_NOTHROW(b2.onError(s2, sink.fn()));                                      // its own: fine
    Subscription none;
    CHECK_THROWS_AS(b1.onError(none, sink.fn()), ::Yeet::Core::Exception);
}

TEST_CASE("a throwing override is log-and-continue: the drain keeps delivering", "[broker][fault]") {
    bind_main();
    Sink brokerSink;
    Broker b(brokerSink.fn());
    Thrower t;
    auto sub = b.subscribe("t", t.handler());
    int overrideCalls = 0;
    b.onError(sub, [&](BrokerFault) { ++overrideCalls; throw std::runtime_error("handler of handlers"); });
    b.publish("t", "boom-1");
    b.publish("t", "ok");
    b.publish("t", "boom-2");
    pump();                                        // must not throw out of the drain
    CHECK(t.delivered == 3);
    CHECK(overrideCalls == 2);
    CHECK(brokerSink.got.empty());                 // no fallback to the Broker's handler: logged instead
}

TEST_CASE("a throwing Broker-level handler is log-and-continue too (nothing escapes the drain)", "[broker][fault]") {
    bind_main();
    int brokerCalls = 0;
    Broker b([&](BrokerFault) { ++brokerCalls; throw std::runtime_error("fault handler threw"); });
    Thrower t;
    auto sub = b.subscribe("t", t.handler());
    b.publish("t", "boom");
    b.publish("t", "ok");
    CHECK_NOTHROW(pump());
    CHECK(t.delivered == 2);
    CHECK(brokerCalls == 1);
}

TEST_CASE("a throwing handler on a Disconnect fault path does not escape publish either", "[broker][fault][mailbox]") {
    bind_main();
    Broker b([](BrokerFault) { throw std::runtime_error("fault handler threw"); });
    b.setMailboxCapacity(1);
    b.setOverflow(BrokerOverflow::Disconnect);
    auto h = std::make_shared<ClosurePacketHandler>([](ControlBusPacket) {});
    auto sub = b.subscribe("t", h);
    b.publish("t", "x");
    CHECK_NOTHROW(b.publish("t", "y"));            // the shed's fault handler throws; publish survives
    CHECK_FALSE(sub.active());
}

// ── Closures as objects, : the closure-object form of the override ──────────────
// `onErrorHandler(s, object)`: the object's `subscription()` is the overridden subscription
// (its `self`), reached through a WEAK back-reference — so dropping the Subscription tears
// the state down and releases the handler object (no cycle), and the object's view of its
// subscription reads inactive once the state is gone.
namespace {
struct Deactivator : ClosureFaultHandler {
    int faults = 0;
    bool wasActive = false;
    void handleFault(BrokerFault) override {
        ++faults;
        wasActive = subscription().active();
        subscription().deactivate();            // `[self deactivate]` from the closure body
    }
};
}  // namespace

TEST_CASE("I-3: the override object's subscription() is the overridden subscription; it can deactivate itself", "[broker][fault][owner]") {
    bind_main();
    Broker b;
    Thrower t;
    auto sub = b.subscribe("t", t.handler());
    auto h = std::make_shared<Deactivator>();
    b.onErrorHandler(sub, h);
    b.publish("t", "boom-1");
    pump();
    b.publish("t", "boom-2");
    pump();
    CHECK(h->faults == 1);
    CHECK(h->wasActive);
    CHECK(t.delivered == 1);                    // deactivated from inside the override: no second delivery
    CHECK_FALSE(sub.active());
}

TEST_CASE("I-3: the back-reference is weak — dropping the Subscription releases the handler object", "[broker][fault][owner]") {
    bind_main();
    Broker b;
    Thrower t;
    std::weak_ptr<Deactivator> probe;
    {
        auto sub = b.subscribe("t", t.handler());
        auto h = std::make_shared<Deactivator>();
        probe = h;
        b.onErrorHandler(sub, h);
        CHECK(h->subscription().active());      // bound: the object sees its live subscription
        h.reset();
        CHECK_FALSE(probe.expired());           // the mailbox's override holds it while the subscription lives
    }                                           // the last Subscription copy drops: teardown
    pump();
    CHECK(probe.expired());                     // ...and the handler object went with it: no cycle
}

TEST_CASE("I-3: a refused subscription leaves the object unbound (its subscription() reads inactive)", "[broker][fault][owner]") {
    bind_main();
    Broker b;
    Subscription none;                          // a default Subscription: not this Broker's
    auto h = std::make_shared<Deactivator>();
    CHECK_THROWS_AS(b.onErrorHandler(none, h), ::Yeet::Core::Exception);
    CHECK_FALSE(h->subscription().active());
}
