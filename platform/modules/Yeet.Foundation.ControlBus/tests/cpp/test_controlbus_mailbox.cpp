// test_controlbus_mailbox.cpp — : the Broker's bounded mailbox and its overflow
// policies (BROKER-design §5b / §9.6). A DETERMINISTIC policy matrix.
//
// Why it is deterministic: at the dark default (lane count 1) a Broker's lane is the main
// lane, and Broker::publish only ENQUEUES into the subscription's mailbox and posts ONE drain
// onto that lane — it never delivers inline. So publishing past capacity from the test thread
// (which binds as the main lane) fills the mailbox with nothing draining it; the policy decides
// what is kept; a single drainMainLane() then delivers exactly that. Every expectation below is
// an exact count or an exact payload sequence, not a timing window.
//
// Covered: the defaults; capacity 0 = unbounded; DropNewest (keeps oldest); DropOldest (keeps
// newest); Disconnect (sheds + deactivates + faults, droppedCount survives); Block's same-lane
// guard (faults + drops) and Block's cross-lane wait (nothing lost); defaults apply only to
// later subscriptions; a throwing handler faults from the drain without stopping it; and the
// raw bus is untouched (unbounded, droppedCount 0).

#include <catch2/catch_all.hpp>
#include "yeet_foundation_controlbus.h"

#include <atomic>
#include <chrono>
#include <memory>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

using namespace Yeet::Foundation::ControlBus;

namespace {

// Bind the test thread as the main lane (idempotent: whichever thread first touches the bus
// is main), so the Broker's lane == this thread and drainMainLane() pumps the drains publish
// posts.
void bind_main() { (void)ControlBusImpl::instance(); }

// Records each delivered payload. Delivery runs on the main lane (inside the drain), i.e. on
// the test thread, so a plain vector is safe.
struct Recorder {
    std::vector<std::string> got;
    std::shared_ptr<ClosurePacketHandler> handler() {
        return std::make_shared<ClosurePacketHandler>(
            [this](ControlBusPacket p) { got.push_back(p.payload); });
    }
};

// Publish payloads "0".."n-1" on `topic` with nothing draining in between.
void publish_n(Broker& b, const std::string& topic, int n) {
    for (int i = 0; i < n; ++i) b.publish(topic, std::to_string(i));
}

// Pump the main lane until it is quiet.
void pump() { while (ControlBus::drainMainLane() > 0) {} }

std::vector<std::string> seq(std::initializer_list<const char*> xs) {
    return std::vector<std::string>(xs.begin(), xs.end());
}

}  // namespace

TEST_CASE("defaults: 2048 / DropNewest; setters apply; capacity clamps at 0 (unbounded)", "[broker][mailbox]") {
    bind_main();
    Broker b;
    CHECK(b.mailboxCapacity() == static_cast<int64_t>(Broker::kDefaultMailboxCapacity));
    CHECK(b.mailboxCapacity() == 2048);
    CHECK(b.overflow() == BrokerOverflow::DropNewest);
    b.setMailboxCapacity(7);  CHECK(b.mailboxCapacity() == 7);
    b.setMailboxCapacity(-5); CHECK(b.mailboxCapacity() == 0);
    b.setOverflow(BrokerOverflow::Block);      CHECK(b.overflow() == BrokerOverflow::Block);
    b.setOverflow(BrokerOverflow::Disconnect); CHECK(b.overflow() == BrokerOverflow::Disconnect);
}

TEST_CASE("capacity 0 is unbounded: nothing is ever dropped", "[broker][mailbox]") {
    bind_main();
    Broker b;
    b.setMailboxCapacity(0);
    Recorder r;
    auto sub = b.subscribe("t", r.handler());
    publish_n(b, "t", 5000);
    pump();
    CHECK(r.got.size() == 5000);
    CHECK(sub.droppedCount() == 0);
}

TEST_CASE("DropNewest (the default) keeps the oldest, sheds the incoming, and counts the drops", "[broker][mailbox]") {
    bind_main();
    Broker b;
    b.setMailboxCapacity(4);
    Recorder r;
    auto sub = b.subscribe("t", r.handler());
    publish_n(b, "t", 10);                       // 0..3 kept; 4..9 shed on arrival
    CHECK(sub.droppedCount() == 6);              // the signal is visible before anything drains
    CHECK(r.got.empty());                        // enqueue-then-drain: nothing delivered yet
    pump();
    REQUIRE(r.got.size() == 4);
    CHECK(r.got == seq({"0", "1", "2", "3"}));
    CHECK(sub.droppedCount() == 6);
}

TEST_CASE("DropOldest evicts the oldest to make room, keeping the newest", "[broker][mailbox]") {
    bind_main();
    Broker b;
    b.setMailboxCapacity(4);
    b.setOverflow(BrokerOverflow::DropOldest);
    Recorder r;
    auto sub = b.subscribe("t", r.handler());
    publish_n(b, "t", 10);                       // 0..5 evicted as 4..9 arrive
    pump();
    REQUIRE(r.got.size() == 4);
    CHECK(r.got == seq({"6", "7", "8", "9"}));
    CHECK(sub.droppedCount() == 6);
}

TEST_CASE("Disconnect sheds the subscription: inactive, faulted, nothing delivered, droppedCount kept", "[broker][mailbox]") {
    bind_main();
    std::vector<BrokerFault> faults;
    Broker b([&](BrokerFault f) { faults.push_back(f); });
    b.setMailboxCapacity(4);
    b.setOverflow(BrokerOverflow::Disconnect);
    Recorder r;
    auto sub = b.subscribe("t", r.handler());
    REQUIRE(sub.active());
    publish_n(b, "t", 10);                       // the 5th publish finds it full -> disconnect
    CHECK_FALSE(sub.active());                   // shed
    CHECK(sub.droppedCount() == 5);              // the incoming one + the 4 still queued; later
                                                 // publishes meet a closed mailbox (not counted)
    REQUIRE(faults.size() == 1);
    CHECK(faults[0].topic == "t");
    CHECK(faults[0].message.find("disconnected") != std::string::npos);
    pump();
    CHECK(r.got.empty());                        // the queue was cleared on disconnect
    CHECK(sub.droppedCount() == 5);              // the signal survives: not zeroed by the shed
    sub.deactivate();                            // a later deactivate is a harmless no-op
    CHECK_FALSE(sub.active());
}

TEST_CASE("Block on the Broker's own lane cannot wait: it faults and drops instead of deadlocking", "[broker][mailbox]") {
    bind_main();
    std::vector<BrokerFault> faults;
    Broker b([&](BrokerFault f) { faults.push_back(f); });
    b.setMailboxCapacity(4);
    b.setOverflow(BrokerOverflow::Block);
    Recorder r;
    auto sub = b.subscribe("t", r.handler());
    publish_n(b, "t", 5);                        // the 5th would wait on the very lane that drains
    REQUIRE(faults.size() == 1);
    CHECK(faults[0].topic == "t");
    CHECK(faults[0].message.find("Block") != std::string::npos);
    CHECK(sub.droppedCount() == 1);
    pump();
    CHECK(r.got.size() == 4);
}

TEST_CASE("Block from another lane: the publisher waits for room and nothing is lost", "[broker][mailbox]") {
    bind_main();
    Broker b;
    b.setMailboxCapacity(4);
    b.setOverflow(BrokerOverflow::Block);
    Recorder r;
    auto sub = b.subscribe("t", r.handler());
    publish_n(b, "t", 4);                        // full, nothing drained

    std::atomic<bool> publishing{false}, done{false};
    std::thread worker([&] {
        publishing.store(true);
        b.publish("t", "x");                     // full + off-lane -> waits on the mailbox's cv
        done.store(true);
    });
    while (!publishing.load()) std::this_thread::yield();
    std::this_thread::sleep_for(std::chrono::milliseconds(30));
    CHECK_FALSE(done.load());                    // it cannot have proceeded: no slot has freed
    pump();                                      // drains the 4 -> frees slots -> the waiter enqueues
    worker.join();
    CHECK(done.load());
    pump();                                      // deliver what the worker enqueued
    REQUIRE(r.got.size() == 5);
    CHECK(r.got.back() == "x");
    CHECK(sub.droppedCount() == 0);
}

TEST_CASE("Block: a publisher waiting on a full mailbox is released when the subscription closes", "[broker][mailbox]") {
    // Liveness: the drain is one way a Block wait ends; closing the mailbox (deactivate / drop)
    // is the other. Without notify-on-close the worker below would hang forever.
    bind_main();
    Broker b;
    b.setMailboxCapacity(2);
    b.setOverflow(BrokerOverflow::Block);
    Recorder r;
    auto sub = b.subscribe("t", r.handler());
    publish_n(b, "t", 2);                        // full, nothing drained
    std::atomic<bool> done{false};
    std::thread worker([&] { b.publish("t", "x"); done.store(true); });   // full + off-lane -> waits
    std::this_thread::sleep_for(std::chrono::milliseconds(30));
    CHECK_FALSE(done.load());                    // no slot has freed: it must still be waiting
    sub.deactivate();                            // closes the mailbox -> must wake the waiter
    worker.join();                               // hangs here if close does not notify
    CHECK(done.load());
    pump();
    CHECK(r.got.empty());                        // closed before anything drained: nothing delivers
}

TEST_CASE("mailbox defaults apply to subscriptions made AFTER the setter, not before", "[broker][mailbox]") {
    bind_main();
    Broker b;
    b.setMailboxCapacity(4);
    Recorder ra;
    auto sa = b.subscribe("t", ra.handler());    // capacity 4
    b.setMailboxCapacity(2);
    Recorder rb;
    auto sb = b.subscribe("t", rb.handler());    // capacity 2
    publish_n(b, "t", 10);
    pump();
    CHECK(ra.got.size() == 4); CHECK(sa.droppedCount() == 6);
    CHECK(rb.got.size() == 2); CHECK(sb.droppedCount() == 8);
}

TEST_CASE("a throwing handler routes to the fault handler from the drain and delivery continues", "[broker][mailbox]") {
    bind_main();
    std::vector<BrokerFault> faults;
    Broker b([&](BrokerFault f) { faults.push_back(f); });
    int delivered = 0;
    auto h = std::make_shared<ClosurePacketHandler>([&](ControlBusPacket p) {
        ++delivered;
        if (p.payload == "1") throw std::runtime_error("boom");
    });
    auto sub = b.subscribe("t", h);
    publish_n(b, "t", 3);
    pump();
    CHECK(delivered == 3);                       // the throw did not stop the drain
    REQUIRE(faults.size() == 1);
    CHECK(faults[0].topic == "t");
    CHECK(faults[0].message == "boom");
}

TEST_CASE("the raw bus is untouched: a background subscription stays unbounded with droppedCount 0", "[broker][mailbox][bus]") {
    bind_main();
    std::atomic<int> hits{0};
    auto h = std::make_shared<ClosurePacketHandler>(
        [&](ControlBusPacket) { hits.fetch_add(1, std::memory_order_relaxed); });
    auto sub = ControlBusImpl::instance().subscribeBackground("bus.unbounded", h);
    CHECK(sub.droppedCount() == 0);
    for (int i = 0; i < 3000; ++i) ControlBus::publish("bus.unbounded", "x");
    for (int i = 0; i < 600 && hits.load() < 3000; ++i)
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    CHECK(hits.load() == 3000);                  // capacity 0: nothing shed
    CHECK(sub.droppedCount() == 0);
    sub.deactivate();                            // close the queue before `hits` leaves scope
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
}
