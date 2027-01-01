// test_controlbus.cpp — C++ unit tests for ControlBus (yeet_foundation_controlbus.h/.cpp)
//
// ControlBus is the pub/sub backbone of Yeet's ControlBus module. It has two
// delivery paths: a synchronous one (subscribe / subscribeMain -> handlers
// invoked inline on publish) and an asynchronous one (subscribeBackground -> a
// per-subscription serial queue drained on a shared worker pool). These tests exercise
// BOTH paths. The synchronous path and the introspection surface are fully
// deterministic when publishing from the main thread (the test thread is the one
// that constructs the singleton, so publish dispatches handlers directly); the
// background path is asynchronous, so those cases (tagged [async]) publish and then
// poll for the expected observable state with a generous timeout (see wait_until)
// before asserting.
//
// The bus is a process-global singleton with a cumulative event log and no reset,
// so every test uses a UNIQUE topic to stay isolated, and log assertions are made
// as deltas (logCount before/after) or against a unique payload via recentLog.
//
// Pinned behaviours: the bus holds only weak references while the subscriber's
// Subscription owns the strong one (a subscription expires when its Subscription is
// dropped); synchronous dispatch matches both the exact topic and the "*" wildcard
// (a sync subscriber on "*" receives every publish); and every publish is logged
// regardless of subscribers.

#include <catch2/catch_all.hpp>
#include "yeet_foundation_controlbus.h"

#include <memory>
#include <vector>
#include <string>
#include <atomic>
#include <chrono>
#include <thread>
#include <mutex>

using namespace ::Yeet::Core;
using namespace ::Yeet::Foundation::ControlBus;

// A concrete handler that records what it receives.
struct RecordingHandler : public PacketHandler {
    std::vector<std::pair<std::string, std::string>> received;
    int calls = 0;
    void handlePacket(ControlBusPacket packet) override {
        received.push_back({packet.key, packet.payload});
        ++calls;
    }
};

// ── synchronous delivery ──────────────────────────────────────────────────────

TEST_CASE("ControlBus — a subscribed handler receives published messages", "[controlbus]") {
    auto h = std::make_shared<RecordingHandler>();
    ControlBus::subscribe("test.deliver.basic", h);
    ControlBus::publish("test.deliver.basic", "hello");

    REQUIRE(h->calls == 1);
    REQUIRE(h->received.size() == 1);
    REQUIRE(h->received[0].first  == "test.deliver.basic");
    REQUIRE(h->received[0].second == "hello");
}

TEST_CASE("ControlBus — ClosurePacketHandler carries topic and payload", "[controlbus]") {
    std::string gotTopic, gotPayload;
    auto h = std::make_shared<ClosurePacketHandler>([&](ControlBusPacket m) {
        gotTopic   = m.key;
        gotPayload = m.payload;
    });
    ControlBus::subscribe("test.deliver.closure", h);
    ControlBus::publish("test.deliver.closure", "payload-42");

    REQUIRE(gotTopic   == "test.deliver.closure");
    REQUIRE(gotPayload == "payload-42");
}

TEST_CASE("ControlBus — every subscriber on a topic receives the message", "[controlbus]") {
    auto a = std::make_shared<RecordingHandler>();
    auto b = std::make_shared<RecordingHandler>();
    ControlBus::subscribe("test.fanout", a);
    ControlBus::subscribe("test.fanout", b);
    ControlBus::publish("test.fanout", "x");

    REQUIRE(a->calls == 1);
    REQUIRE(b->calls == 1);
}

TEST_CASE("ControlBus — payload is delivered verbatim (empty and delimiter chars)", "[controlbus]") {
    auto h = std::make_shared<RecordingHandler>();
    ControlBus::subscribe("test.verbatim", h);
    ControlBus::publish("test.verbatim", "");          // empty payload
    ControlBus::publish("test.verbatim", "a|b|c");     // contains the recentLog delimiter

    REQUIRE(h->calls == 2);
    REQUIRE(h->received[0].second == "");
    REQUIRE(h->received[1].second == "a|b|c");
}

TEST_CASE("ControlBus — synchronous dispatch matches the exact topic and the \"*\" wildcard", "[controlbus]") {
    // a sync subscriber on "*" receives every topic; an exact subscriber receives only its own
    auto star  = std::make_shared<RecordingHandler>();
    auto exact = std::make_shared<RecordingHandler>();
    auto other = std::make_shared<RecordingHandler>();
    ControlBus::subscribe("*", star);
    ControlBus::subscribe("test.exact.topic", exact);
    ControlBus::subscribe("test.other.topic", other);
    ControlBus::publish("test.exact.topic", "x");

    REQUIRE(exact->calls == 1);   // exact match delivered
    REQUIRE(star->calls  == 1);   // "*" wildcard also delivered
    REQUIRE(other->calls == 0);   // a different exact topic is not
}

// ── subscriberCount / unsubscribe ─────────────────────────────────────────────

TEST_CASE("ControlBus — subscriberCount reflects live subscriptions", "[controlbus]") {
    REQUIRE(ControlBus::subscriberCount("test.count") == 0);
    auto a = std::make_shared<RecordingHandler>();
    auto b = std::make_shared<RecordingHandler>();
    ControlBus::subscribe("test.count", a);
    REQUIRE(ControlBus::subscriberCount("test.count") == 1);
    ControlBus::subscribe("test.count", b);
    REQUIRE(ControlBus::subscriberCount("test.count") == 2);
}

TEST_CASE("ControlBus — unsubscribe stops delivery and drops the count", "[controlbus]") {
    auto h = std::make_shared<RecordingHandler>();
    ControlBus::subscribe("test.unsub", h);
    REQUIRE(ControlBus::subscriberCount("test.unsub") == 1);

    ControlBus::unsubscribe("test.unsub", h);
    REQUIRE(ControlBus::subscriberCount("test.unsub") == 0);

    ControlBus::publish("test.unsub", "x");
    REQUIRE(h->calls == 0);   // no longer delivered
}

// ── weak vs owned reference semantics ─────────────────────────────────────────

TEST_CASE("ControlBus — subscribe holds only a weak reference", "[controlbus]") {
    {
        auto tmp = std::make_shared<RecordingHandler>();
        ControlBus::subscribe("test.weak", tmp);
        REQUIRE(ControlBus::subscriberCount("test.weak") == 1);
    } // tmp dropped here — the bus held only a weak_ptr

    REQUIRE(ControlBus::subscriberCount("test.weak") == 0);   // expired
    REQUIRE_NOTHROW(ControlBus::publish("test.weak", "x"));   // no dangling call
}

TEST_CASE("ControlBus — the Subscription keeps the handler alive past the handler's own scope", "[controlbus]") {
    auto hits = std::make_shared<int>(0);
    Subscription r;
    {
        auto owned = std::make_shared<ClosurePacketHandler>(
            [hits](ControlBusPacket) { ++(*hits); });   // closure keeps `hits` alive
        r = ControlBus::subscribeMain("test.owned", owned);
    } // `owned` dropped — but the Subscription still owns the handler (bus holds only weak)

    REQUIRE(ControlBus::subscriberCount("test.owned") == 1);  // still live via the Subscription
    ControlBus::publish("test.owned", "x");
    REQUIRE(*hits == 1);                                      // still delivered
} // Subscription drops here — subscription torn down

// ── event log ─────────────────────────────────────────────────────────────────

TEST_CASE("ControlBus — publish with no subscribers is a no-op but is logged", "[controlbus]") {
    int64_t before = ControlBus::logCount();
    REQUIRE_NOTHROW(ControlBus::publish("test.nobody.listening", "x"));
    REQUIRE(ControlBus::logCount() == before + 1);
}

TEST_CASE("ControlBus — logCount increments once per publish", "[controlbus]") {
    int64_t before = ControlBus::logCount();
    ControlBus::publish("test.logcount", "a");
    ControlBus::publish("test.logcount", "b");
    ControlBus::publish("test.logcount", "c");
    REQUIRE(ControlBus::logCount() == before + 3);
}

TEST_CASE("ControlBus — recentLog formats the last entries as seq|topic|payload", "[controlbus]") {
    ControlBus::publish("test.recent", "uniquePayloadXYZ");
    std::vector<std::string> last = ControlBus::recentLog(1);
    REQUIRE(last.size() == 1);
    // format is "<seq>|<topic>|<payload>"
    const std::string& entry = last[0];
    REQUIRE(entry.find("|test.recent|uniquePayloadXYZ") != std::string::npos);
    REQUIRE(entry.find('|') != std::string::npos);
}

// ── Subscription handle (deactivate) + ownership release ─────────────────────────

TEST_CASE("ControlBus — subscribeMain returns a Subscription whose deactivate() stops delivery", "[controlbus]") {
    auto hits = std::make_shared<int>(0);
    Subscription sub = ControlBus::subscribeMain("test.handle.cancel",
        std::make_shared<ClosurePacketHandler>([hits](ControlBusPacket) { ++(*hits); }));
    REQUIRE(ControlBus::subscriberCount("test.handle.cancel") == 1);

    ControlBus::publish("test.handle.cancel", "x");
    REQUIRE(*hits == 1);

    sub.deactivate();
    REQUIRE(ControlBus::subscriberCount("test.handle.cancel") == 0);

    ControlBus::publish("test.handle.cancel", "y");
    REQUIRE(*hits == 1);              // no delivery after deactivate

    REQUIRE_NOTHROW(sub.deactivate());    // idempotent — a second deactivate is a no-op
}

TEST_CASE("ControlBus — dropping the Subscription releases the handler (no leak)", "[controlbus]") {
    auto h = std::make_shared<ClosurePacketHandler>([](ControlBusPacket) {});
    long base = h.use_count();                       // 1: only this scope holds it
    {
        Subscription r = ControlBus::subscribeMain("test.retained.unsub", h);
        REQUIRE(h.use_count() == base + 1);          // the Subscription owns the strong ref
        REQUIRE(ControlBus::subscriberCount("test.retained.unsub") == 1);
    } // Subscription dropped — its strong ref goes with it
    REQUIRE(h.use_count() == base);                  // released, not leaked
    REQUIRE(ControlBus::subscriberCount("test.retained.unsub") == 0);
}

TEST_CASE("ControlBus — Subscription.deactivate() releases the handler reference", "[controlbus]") {
    auto h = std::make_shared<ClosurePacketHandler>([](ControlBusPacket) {});
    long base = h.use_count();
    Subscription sub = ControlBus::subscribeMain("test.retained.cancel", h);
    REQUIRE(h.use_count() == base + 1);              // the Subscription owns the strong ref

    sub.deactivate();
    REQUIRE(h.use_count() == base);                  // deactivate() dropped the strong ref
}

TEST_CASE("ControlBus — a discarded Subscription tears the subscription down at once", "[controlbus]") {
    // Ownership lives with the subscriber now: if the returned Subscription is
    // discarded, its temporary is destroyed at the end of the statement and the
    // subscription is gone. Callers must hold the Subscription to keep delivery.
    auto hits = std::make_shared<int>(0);
    ControlBus::subscribeMain("test.handle.discard",
        std::make_shared<ClosurePacketHandler>([hits](ControlBusPacket) { ++(*hits); }));
    // Subscription temporary destroyed here — subscription torn down
    REQUIRE(ControlBus::subscriberCount("test.handle.discard") == 0);
    ControlBus::publish("test.handle.discard", "x");
    REQUIRE(*hits == 0);   // nobody owns the subscription — no delivery
}

// ── asynchronous (background) delivery ────────────────────────────────────────
//
// The background lane (subscribeBackground) runs handlers on a shared worker pool
// via a per-subscription serial FIFO queue, so delivery is asynchronous: these
// cases publish, then poll for the expected observable state up to a generous
// timeout before asserting. Each uses a UNIQUE topic and a shared/atomic sink so
// the assertion races cleanly with the pool threads. These drive WorkerPool,
// SerialQueue, post_to_serial, drain_serial and closeSerialQueue — the newest and
// most concurrency-subtle code, and the code that replaced the thread-per-
// subscription model. (subscriberCount reflects only the synchronous registry, so
// background liveness is observed through delivery, not through the count.)

// Spin up to `budget` waiting for pred() to hold; returns pred()'s final value.
static bool wait_until(const ::std::function<bool()>& pred,
                       ::std::chrono::milliseconds budget = ::std::chrono::milliseconds(2000)) {
    auto deadline = ::std::chrono::steady_clock::now() + budget;
    while (::std::chrono::steady_clock::now() < deadline) {
        if (pred()) return true;
        ::std::this_thread::sleep_for(::std::chrono::milliseconds(5));
    }
    return pred();
}

// ── Closures as objects, Phase 1: the handler knows its subscription ───────────
//
// `self` inside a closure-form subscription is the Subscription the handler
// belongs to: ClosurePacketHandler::subscription() locks a WEAK back-reference
// to the owning SubscriptionState. Pinned: the back-reference is set on both
// lanes; it is weak (dropping the Subscription frees the state and the handler —
// no cycle); a handler can deactivate itself from inside handlePacket and no
// second delivery follows; and once the state is gone subscription() is an
// inactive Subscription whose deactivate() is a no-op.

// A handler that, like a generated callback class, acts on its own subscription.
struct SelfAwareHandler : public ClosurePacketHandler {
    // Atomic: in the [async] case these are written on a pool thread and polled on
    // the test thread (wait_until), so a plain int/bool would be a data race the
    // TSan lane rightly flags (landmines §6.2). Atomic is behaviour-identical for
    // the sync cases, which run inline on the test thread.
    ::std::atomic<int> calls{0};
    ::std::atomic<bool> active_seen{false};
    bool one_shot;
    explicit SelfAwareHandler(bool one_shot_) : one_shot(one_shot_) {}
    void handlePacket(ControlBusPacket) override {
        ++calls;
        active_seen = subscription().active();
        if (one_shot) subscription().deactivate();   // [self deactivate] from inside the body
    }
};

TEST_CASE("ControlBus — a closure handler's subscription() is the Subscription that owns it (sync lane)", "[controlbus]") {
    auto h = std::make_shared<SelfAwareHandler>(false);
    REQUIRE_FALSE(h->subscription().active());        // not yet subscribed: a default Subscription
    Subscription sub = ControlBus::subscribeMain("test.self.sync", h);
    REQUIRE(h->subscription().active());
    ControlBus::publish("test.self.sync", "x");
    REQUIRE(h->calls == 1);
    REQUIRE(h->active_seen);
    sub.deactivate();
    REQUIRE_FALSE(h->subscription().active());        // self.active follows the owning state
}

TEST_CASE("ControlBus — the handler's back-reference is weak: dropping the Subscription frees state and handler", "[controlbus]") {
    auto h = std::make_shared<SelfAwareHandler>(false);
    std::weak_ptr<SelfAwareHandler> wh = h;
    long base = h.use_count();
    {
        Subscription sub = ControlBus::subscribeMain("test.self.weak", h);
        REQUIRE(h.use_count() == base + 1);           // the state owns the handler…
        REQUIRE(h->subscription().active());          // …and the handler reaches the state
    }                                                 // …but only weakly: no cycle
    REQUIRE(h.use_count() == base);
    REQUIRE_FALSE(h->subscription().active());        // the state is gone: inactive
    REQUIRE_NOTHROW(h->subscription().deactivate());  // and deactivate on it is a no-op
    h.reset();
    REQUIRE(wh.expired());
}

TEST_CASE("ControlBus — a handler that deactivates itself mid-delivery gets no second delivery (sync lane)", "[controlbus]") {
    auto h = std::make_shared<SelfAwareHandler>(true);
    Subscription sub = ControlBus::subscribeMain("test.self.oneshot", h);
    ControlBus::publish("test.self.oneshot", "first");
    REQUIRE(h->calls == 1);
    REQUIRE_FALSE(sub.active());
    REQUIRE(ControlBus::subscriberCount("test.self.oneshot") == 0);
    ControlBus::publish("test.self.oneshot", "second");
    REQUIRE(h->calls == 1);
}

TEST_CASE("ControlBus — subscribeBackground takes a handler object; it knows its subscription and can end it (background lane)", "[controlbus][async]") {
    auto h = std::make_shared<SelfAwareHandler>(true);
    Subscription sub = ControlBus::subscribeBackground("test.self.bg", h);
    REQUIRE(h->subscription().active());
    ControlBus::publish("test.self.bg", "first");
    REQUIRE(wait_until([&]{ return h->calls == 1; }));
    REQUIRE(wait_until([&]{ return !sub.active(); }));
    ControlBus::publish("test.self.bg", "second");
    std::this_thread::sleep_for(std::chrono::milliseconds(150));
    REQUIRE(h->calls == 1);                           // the queue was closed by the self-deactivate
}


TEST_CASE("ControlBus — subscribeBackground delivers on the worker pool", "[controlbus][async]") {
    auto hits = std::make_shared<std::atomic<int>>(0);
    Subscription sub = ControlBus::subscribeBackground("test.bg.basic",
        [hits](ControlBusPacket) { hits->fetch_add(1); });
    ControlBus::publish("test.bg.basic", "x");
    REQUIRE(wait_until([&] { return hits->load() == 1; }));
}

TEST_CASE("ControlBus — a background subscription preserves per-subscription FIFO order", "[controlbus][async]") {
    // One serial queue drains strictly in order, even though it runs on the pool.
    auto sink = std::make_shared<std::string>();
    auto mtx  = std::make_shared<std::mutex>();
    Subscription sub = ControlBus::subscribeBackground("test.bg.order",
        [sink, mtx](ControlBusPacket m) {
            std::lock_guard<std::mutex> lk(*mtx);
            *sink += m.payload;
        });
    for (const char* p : {"a", "b", "c", "d", "e"}) ControlBus::publish("test.bg.order", p);
    REQUIRE(wait_until([&] { std::lock_guard<std::mutex> lk(*mtx); return sink->size() == 5; }));
    std::lock_guard<std::mutex> lk(*mtx);
    REQUIRE(*sink == "abcde");
}

TEST_CASE("ControlBus — deactivate() on a background subscription closes the queue and stops delivery", "[controlbus][async]") {
    auto hits = std::make_shared<std::atomic<int>>(0);
    Subscription sub = ControlBus::subscribeBackground("test.bg.deact",
        [hits](ControlBusPacket) { hits->fetch_add(1); });
    ControlBus::publish("test.bg.deact", "x");
    REQUIRE(wait_until([&] { return hits->load() == 1; }));

    sub.deactivate();   // closes the SerialQueue and drops the weak from _async
    ControlBus::publish("test.bg.deact", "y");
    ControlBus::publish("test.bg.deact", "z");
    // Give any erroneously-scheduled drain time to run, then assert nothing arrived.
    std::this_thread::sleep_for(std::chrono::milliseconds(150));
    REQUIRE(hits->load() == 1);
    REQUIRE_NOTHROW(sub.deactivate());   // idempotent — a second deactivate is a no-op
}

TEST_CASE("ControlBus — dropping a background Subscription mid-flight is safe (no crash/UAF)", "[controlbus][async]") {
    // A drain task holds a strong ref to its serial queue for the drain's duration,
    // so dropping the owning Subscription while messages are in flight must neither
    // crash nor use-after-free. The handler widens the in-flight window on purpose.
    auto hits = std::make_shared<std::atomic<int>>(0);
    {
        Subscription sub = ControlBus::subscribeBackground("test.bg.ownerdrop",
            [hits](ControlBusPacket) {
                hits->fetch_add(1);
                std::this_thread::sleep_for(std::chrono::milliseconds(2));
            });
        for (int i = 0; i < 50; ++i) ControlBus::publish("test.bg.ownerdrop", "m");
        // `sub` goes out of scope here — teardown closes the queue mid-drain.
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(150));
    int n = hits->load();
    REQUIRE(n >= 0);
    REQUIRE(n <= 50);   // bounded by what was published; the rest were dropped at close
    // The registry entry is gone; a later publish to the same topic must be a clean no-op.
    REQUIRE_NOTHROW(ControlBus::publish("test.bg.ownerdrop", "after"));
}

TEST_CASE("ControlBus — a discarded background Subscription delivers nothing", "[controlbus][async]") {
    // Ownership lives with the subscriber on the background lane too: discard the
    // returned Subscription and the queue is closed at once, before any publish.
    auto hits = std::make_shared<std::atomic<int>>(0);
    ControlBus::subscribeBackground("test.bg.discard",
        [hits](ControlBusPacket) { hits->fetch_add(1); });
    // Subscription temporary destroyed here — queue closed.
    ControlBus::publish("test.bg.discard", "x");
    std::this_thread::sleep_for(std::chrono::milliseconds(100));
    REQUIRE(hits->load() == 0);
}

// ── shutdown / restart ────────────────────────────────────────────────────────
//
// shutdown() is terminal on purpose: a publish to a background subscriber is
// dropped (never queued for a pool that could respawn itself), and only an
// explicit restart() brings the lane back. A subscription made while the lane
// is down must deliver after the restart — the dropped drain must not leave its
// serial queue marked `scheduled` forever. This case runs LAST in the file: it
// shuts the process-wide pool down, and restores it before returning.

TEST_CASE("ControlBus — shutdown() drops background delivery until an explicit restart()", "[controlbus][async]") {
    auto hits = std::make_shared<std::atomic<int>>(0);
    Subscription before = ControlBus::subscribeBackground("test.bg.restart.before",
        [hits](ControlBusPacket) { hits->fetch_add(1); });
    ControlBus::publish("test.bg.restart.before", "x");
    REQUIRE(wait_until([&] { return hits->load() == 1; }));

    ControlBus::shutdown();
    REQUIRE_NOTHROW(ControlBus::shutdown());   // idempotent

    // Made while shut down: its first publish is dropped, not queued.
    auto late = std::make_shared<std::atomic<int>>(0);
    Subscription during = ControlBus::subscribeBackground("test.bg.restart.during",
        [late](ControlBusPacket) { late->fetch_add(1); });
    ControlBus::publish("test.bg.restart.before", "dropped");
    ControlBus::publish("test.bg.restart.during", "dropped");
    std::this_thread::sleep_for(std::chrono::milliseconds(100));
    REQUIRE(hits->load() == 1);
    REQUIRE(late->load() == 0);

    ControlBus::restart();
    REQUIRE_NOTHROW(ControlBus::restart());    // idempotent
    ControlBus::publish("test.bg.restart.before", "back");
    ControlBus::publish("test.bg.restart.during", "back");
    REQUIRE(wait_until([&] { return hits->load() == 2 && late->load() == 1; }));
    // Nothing published while shut down was replayed.
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
    REQUIRE(hits->load() == 2);
    REQUIRE(late->load() == 1);

    // Direct pool contract: a submit while stopped is refused, not queued.
    ControlBus::shutdown();
    REQUIRE_FALSE(WorkerPool::instance().submit([] {}));
    REQUIRE(WorkerPool::instance().restart());
    REQUIRE(WorkerPool::instance().submit([] {}));
}

TEST_CASE("ControlBus — shutdown() called from a pool thread neither deadlocks nor crashes", "[controlbus][async]") {
    // A background handler may itself call [ControlBus shutdown]. The calling
    // worker can't join itself, so shutdown() detaches that one thread and
    // joins the rest; the handler returns and its worker leaves the loop.
    // A restart is refused while the join is in flight and succeeds once the
    // pool is stopped, so this polls for it. The whole case is bounded by
    // wait_until's budget: a deadlock here would surface as a failed REQUIRE,
    // not a hung suite (shutdown's joins would block, but we're not on them).
    ControlBus::restart();   // make sure the lane is up after the previous case
    auto done = std::make_shared<std::atomic<bool>>(false);
    Subscription sub = ControlBus::subscribeBackground("test.bg.selfshutdown",
        [done](ControlBusPacket) {
            ControlBus::shutdown();
            done->store(true);
        });
    ControlBus::publish("test.bg.selfshutdown", "x");
    REQUIRE(wait_until([&] { return done->load(); }));
    // The pool refuses new work from the moment the shutdown began.
    REQUIRE_FALSE(WorkerPool::instance().submit([] {}));
    // ...and comes back once an explicit restart succeeds (false only while
    // the shutdown is still joining the other workers).
    REQUIRE(wait_until([&] { return WorkerPool::instance().restart(); }));
    auto hits = std::make_shared<std::atomic<int>>(0);
    Subscription after = ControlBus::subscribeBackground("test.bg.selfshutdown.after",
        [hits](ControlBusPacket) { hits->fetch_add(1); });
    ControlBus::publish("test.bg.selfshutdown.after", "y");
    REQUIRE(wait_until([&] { return hits->load() == 1; }));
}
