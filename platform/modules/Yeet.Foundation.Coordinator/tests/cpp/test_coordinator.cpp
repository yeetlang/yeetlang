// test_coordinator.cpp — the Coordinator's C++ matrix.
//
// What this binary proves, against the module's own sources (the gate's scratch SDK):
//   • the join is reached exactly once, in both the poll form and the continuation form, and
//     isDone means "join reached" — true BEFORE any continuation has been delivered;
//   • the result set: by index and by label, strict lookups throw, duplicate labels throw at
//     register, zero units join at once, a snapshot before the join says so;
//   • the one-shot rules: register after execute / execute twice / a claimed unit; the claim and
//     the cancel flag are reset at the join so a unit is reusable in the next round;
//   • cancel: before execute (everything dropped, immediate join), mid-run (a running unit keeps
//     its value and sees isCancelled; a queued one is dropped and never runs user code), after the
//     join (a no-op); the join still happens exactly once;
//   • the continuation runs on the Broker's lane with a COMPLETE set equal to resultSet, and its
//     `self` (coordinator()) is a handle over the same group; a throwing continuation is routed to
//     the Broker's fault handler and the group still reaches Done; a throwing unit is routed as
//     "coordinator:<label>" and its siblings run; dropping the handle does not cancel the group;
//   • the liveness handle: ref'd on shared() from execute until the wrapper has run, released
//     (removeFd then close) after the user body, and runUntilEmpty returns once the continuation
//     has run on each pump path (busy loop / the loop itself / no pump at all);
//   • guard_no_cell_lock on execute and on cancel; a unit's void sends are drainable once isDone.
//
// Determinism: the main thread binds the main lane (so the Broker's lane is main); units that
// must be observed mid-run block on an atomic gate; completion is awaited with isDone.

#include <catch2/catch_all.hpp>
#include "yeet_foundation_coordinator.h"

#include <atomic>
#include <mutex>
#include <chrono>
#include <functional>
#include <memory>
#include <string>
#include <thread>
#include <vector>

using namespace ::Yeet::Foundation::Coordinator;
using ::Yeet::Core::Invocation;
using ::Yeet::Core::InvocationResultSet;
using ::Yeet::Foundation::ControlBus::Broker;
using ::Yeet::Foundation::ControlBus::BrokerFault;
using ::Yeet::Foundation::ControlBus::ControlBusImpl;
using ::Yeet::Foundation::EventLoop::EventLoop;
namespace rt = ::Yeet::Core::rt;

namespace {

// A unit whose run is a lambda.
struct Unit : Invocation {
    std::function<std::string(Unit&)> body;
    explicit Unit(std::string label, std::function<std::string(Unit&)> b) : body(std::move(b)) { setLabel(label); }
    std::string run() override { return body(*this); }
};
std::shared_ptr<Unit> unit(std::string label, std::function<std::string(Unit&)> b) {
    return std::make_shared<Unit>(std::move(label), std::move(b));
}
std::shared_ptr<Unit> constant(std::string label, std::string value) {
    return unit(std::move(label), [value](Unit&) { return value; });
}

// A continuation whose run is a lambda.
struct Cont : CoordinatorContinuation {
    std::function<void(Cont&, InvocationResultSet)> body;
    explicit Cont(std::function<void(Cont&, InvocationResultSet)> b) : body(std::move(b)) {}
    void run(InvocationResultSet r) override { body(*this, std::move(r)); }
};
std::shared_ptr<Cont> cont(std::function<void(Cont&, InvocationResultSet)> b) { return std::make_shared<Cont>(std::move(b)); }

void bind_main() { rt::LaneRegistry::instance().main().bind_current_thread(); }
std::size_t drain_main() { return rt::LaneRegistry::instance().main().drain(); }

// Poll the join the way a loop-driven program does (bounded, so a hang fails instead of stalling
// CI), then drain the main lane once more so a group that joined at once (zero units, cancelled
// before execute) still gets its release wrapper delivered — a later test's handle count must not
// see this test's pending release.
bool await_done(const std::shared_ptr<Coordinator>& c, int ms = 5000) {
    auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(ms);
    while (!c->isDone()) {
        drain_main();
        if (std::chrono::steady_clock::now() > deadline) return false;
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    drain_main();
    return true;
}
// Wait for the join WITHOUT draining (so a pending continuation / release stays pending).
bool await_join_no_drain(const std::shared_ptr<Coordinator>& c, int ms = 5000) {
    auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(ms);
    while (!c->isDone()) {
        if (std::chrono::steady_clock::now() > deadline) return false;
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    return true;
}
bool await_flag(const std::atomic<int>& v, int atLeast, int ms = 5000) {
    auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(ms);
    while (v.load() < atLeast) {
        if (std::chrono::steady_clock::now() > deadline) return false;
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    return true;
}

// After a group settled (continuation delivered), its handle is released: the loop holds nothing of ours.
bool loop_live_count_is_zero_after(const std::shared_ptr<Coordinator>& c) {
    drain_main();
    return c->isDone() && EventLoop::shared().liveHandleCount() == 0;
}

}  // namespace

// ── the join, both forms ──────────────────────────────────────────────────────

TEST_CASE("C-1: execute runs every unit on the pool and joins exactly once (poll form)", "[coordinator][join]") {
    bind_main();
    auto b = std::make_shared<Broker>();
    auto c = Coordinator::on(b).shared();
    std::atomic<int> ran{0};
    std::vector<std::thread::id> threads(3);
    for (int i = 0; i < 3; ++i)
        c->registerUnit(unit("u" + std::to_string(i), [&, i](Unit&) { threads[i] = std::this_thread::get_id(); ++ran; return "v" + std::to_string(i); }));
    REQUIRE(c->count() == 3);
    REQUIRE_FALSE(c->isDone());
    c->execute();
    REQUIRE(await_done(c));
    REQUIRE(ran.load() == 3);
    for (auto& t : threads) CHECK(t != std::this_thread::get_id());   // on the pool, not the caller
    auto r = c->resultSet();
    CHECK(r.get_complete());
    CHECK(r.get_count() == 3);
    CHECK(r.get_succeeded() == 3);
    CHECK(r.get_failed() == 0);
    CHECK(r.get_dropped() == 0);
    CHECK_FALSE(r.get_cancelled());
    CHECK(r.valueNamed("u1") == "v1");
    CHECK(r.valueAt(2) == "v2");
    CHECK(r.resultAt(0).index == 0);
    CHECK(r.resultAt(0).label == "u0");
    CHECK(r.okNamed("u0"));
    CHECK(r.get_labels() == std::vector<std::string>{"u0", "u1", "u2"});
    CHECK(r.get_results().size() == 3);
    // isDone stays true; resultSet stays complete and identical
    CHECK(c->isDone());
    CHECK(c->resultSet().valueNamed("u0") == "v0");
}

TEST_CASE("C-1: isDone means join reached — true before any continuation has been delivered", "[coordinator][join]") {
    bind_main();
    auto b = std::make_shared<Broker>();
    auto c = Coordinator::on(b).shared();
    c->registerUnit(constant("a", "1"));
    std::atomic<int> contRuns{0};
    c->executeThen(cont([&](Cont&, InvocationResultSet) { ++contRuns; }));
    // wait for the join WITHOUT draining the main lane: the continuation cannot have run
    auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    while (!c->isDone() && std::chrono::steady_clock::now() < deadline) std::this_thread::sleep_for(std::chrono::milliseconds(1));
    REQUIRE(c->isDone());
    CHECK(contRuns.load() == 0);
    CHECK(c->resultSet().get_complete());
    // one drain of the Broker's lane (main) delivers it, exactly once
    drain_main();
    CHECK(contRuns.load() == 1);
    drain_main();
    CHECK(contRuns.load() == 1);
}

TEST_CASE("C-1: the continuation runs once on the Broker's lane with the complete set; self is a handle over the same group", "[coordinator][continuation]") {
    bind_main();
    auto b = std::make_shared<Broker>();
    auto c = Coordinator::on(b).shared();
    c->registerUnit(constant("north", "swept"));
    c->registerUnit(constant("east", "looked"));
    std::atomic<int> runs{0};
    std::thread::id contThread{};
    InvocationResultSet seen;
    bool sameGroup = false, selfDone = false;
    c->executeThen(cont([&](Cont& self, InvocationResultSet r) {
        ++runs;
        contThread = std::this_thread::get_id();
        seen = r;
        auto me = self.coordinator();
        sameGroup = me->_group() == c->_group();
        selfDone = me->isDone();
    }));
    REQUIRE(await_done(c));
    drain_main();
    REQUIRE(runs.load() == 1);
    CHECK(contThread == std::this_thread::get_id());   // the Broker's lane is main here
    CHECK(seen.get_complete());
    CHECK(seen.get_count() == 2);
    CHECK(seen.valueNamed("north") == "swept");
    CHECK(seen.valueNamed("east") == "looked");
    CHECK(sameGroup);
    CHECK(selfDone);
    // the set handed in equals resultSet
    auto r = c->resultSet();
    CHECK(r.get_results().size() == seen.get_results().size());
    CHECK(r.valueAt(1) == seen.valueAt(1));
}

TEST_CASE("C-1: zero units join at once; the continuation still runs exactly once", "[coordinator][join]") {
    bind_main();
    auto b = std::make_shared<Broker>();
    auto c = Coordinator::on(b).shared();
    std::atomic<int> runs{0};
    int count = -1;
    c->executeThen(cont([&](Cont&, InvocationResultSet r) { ++runs; count = static_cast<int>(r.get_count()); }));
    CHECK(c->isDone());
    drain_main();
    CHECK(runs.load() == 1);
    CHECK(count == 0);
    CHECK(c->resultSet().get_complete());
}

// ── the result set ────────────────────────────────────────────────────────────

TEST_CASE("C-1: strict lookups throw; a duplicate label throws at register", "[coordinator][results]") {
    bind_main();
    auto b = std::make_shared<Broker>();
    auto c = Coordinator::on(b).shared();
    c->registerUnit(constant("only", "x"));
    CHECK_THROWS_AS(c->registerUnit(constant("only", "y")), ::Yeet::Core::Exception);
    c->execute();
    REQUIRE(await_done(c));
    auto r = c->resultSet();
    CHECK_THROWS_AS(r.valueNamed("typo"), ::Yeet::Core::Exception);
    CHECK_THROWS_AS(r.resultNamed("typo"), ::Yeet::Core::Exception);
    CHECK_THROWS_AS(r.okNamed("typo"), ::Yeet::Core::Exception);
    CHECK_THROWS_AS(r.resultAt(1), ::Yeet::Core::IndexOutOfBoundsException);
    CHECK_THROWS_AS(r.valueAt(-1), ::Yeet::Core::IndexOutOfBoundsException);
    CHECK(r.valueNamed("only") == "x");
}

TEST_CASE("C-1: an unlabelled unit is named by its index, on the unit too; register:named: labels it", "[coordinator][results]") {
    bind_main();
    auto b = std::make_shared<Broker>();
    auto c = Coordinator::on(b).shared();
    auto u0 = unit("", [](Unit& me) { return "I am " + me.label(); });
    auto u1 = unit("", [](Unit& me) { return "I am " + me.label(); });
    c->registerUnit(u0);
    c->registerNamed(u1, "second");
    CHECK(u0->label() == "0");
    CHECK(u1->label() == "second");
    c->execute();
    REQUIRE(await_done(c));
    CHECK(c->resultSet().valueNamed("0") == "I am 0");
    CHECK(c->resultSet().valueNamed("second") == "I am second");
}

TEST_CASE("C-1: a snapshot before the join says so; a pending unit reads neither ok, dropped nor failed", "[coordinator][results]") {
    bind_main();
    auto b = std::make_shared<Broker>();
    auto c = Coordinator::on(b).shared();
    std::atomic<bool> gate{false};
    std::atomic<int> started{0};
    c->registerUnit(unit("w", [&](Unit&) { ++started; while (!gate.load()) std::this_thread::sleep_for(std::chrono::milliseconds(1)); return "done"; }));
    c->execute();
    REQUIRE(await_flag(started, 1));
    auto early = c->resultSet();
    CHECK_FALSE(early.get_complete());
    CHECK(early.get_count() == 1);
    CHECK_FALSE(early.resultAt(0).ok);
    CHECK_FALSE(early.resultAt(0).dropped);
    CHECK(early.resultAt(0).error.empty());
    CHECK(early.get_succeeded() == 0);
    gate = true;
    REQUIRE(await_done(c));
    CHECK(c->resultSet().get_complete());
    CHECK(c->resultSet().valueNamed("w") == "done");
}

// ── one-shot rules, the claim ─────────────────────────────────────────────────

TEST_CASE("C-1: register after execute, execute twice, a claimed unit — all Exceptions; the claim is released at the join and the cancel flag reset", "[coordinator][oneshot]") {
    bind_main();
    auto b = std::make_shared<Broker>();
    auto shared = constant("agent", "round");
    auto first = Coordinator::on(b).shared();
    first->registerUnit(shared);
    auto rival = Coordinator::on(b).shared();
    CHECK_THROWS_AS(rival->registerUnit(shared), ::Yeet::Core::Exception);   // claimed
    first->cancel();                                                           // raises the token
    CHECK(shared->isCancelled());
    first->execute();
    CHECK_THROWS_AS(first->registerUnit(constant("late", "x")), ::Yeet::Core::Exception);
    CHECK_THROWS_AS(first->execute(), ::Yeet::Core::Exception);
    REQUIRE(await_done(first));
    CHECK(first->resultSet().resultNamed("agent").dropped);                   // cancelled before it ran
    // round two: the same unit, claim released at the join; the claim resets the cancel flag
    auto second = Coordinator::on(b).shared();
    second->registerUnit(shared);
    CHECK_FALSE(shared->isCancelled());
    second->execute();
    REQUIRE(await_done(second));
    CHECK(second->resultSet().valueNamed("agent") == "round");
}

// ── cancellation (§4.6, ruled: drop-only + advisory token) ───────────────────

TEST_CASE("C-1: cancel before execute drops everything; the join is immediate; the continuation still fires", "[coordinator][cancel]") {
    bind_main();
    auto b = std::make_shared<Broker>();
    auto c = Coordinator::on(b).shared();
    std::atomic<int> ran{0};
    c->registerUnit(unit("a", [&](Unit&) { ++ran; return "a"; }));
    c->registerUnit(unit("b", [&](Unit&) { ++ran; return "b"; }));
    c->cancel();
    CHECK(c->isCancelled());
    CHECK_FALSE(c->isDone());
    std::atomic<int> runs{0};
    c->executeThen(cont([&](Cont&, InvocationResultSet r) { ++runs; CHECK(r.get_cancelled()); CHECK(r.get_dropped() == 2); }));
    CHECK(c->isDone());
    drain_main();
    CHECK(runs.load() == 1);
    CHECK(ran.load() == 0);
    auto r = c->resultSet();
    CHECK(r.get_dropped() == 2);
    CHECK(r.get_succeeded() == 0);
    CHECK(r.resultNamed("a").error == "dropped");
    CHECK(r.resultNamed("a").dropped);
    c->cancel();   // after the join: a no-op
    CHECK(c->isDone());
}

TEST_CASE("C-1: cancel mid-run — a running unit finishes, keeps its value and sees the token; queued units are dropped and never run", "[coordinator][cancel]") {
    bind_main();
    auto b = std::make_shared<Broker>();
    auto c = Coordinator::on(b).shared();
    const int workers = static_cast<int>(::Yeet::Foundation::ControlBus::ControlBus::workerCount());
    REQUIRE(workers >= 1);
    std::atomic<bool> gate{false};
    std::atomic<int> started{0}, userCode{0};
    const int total = workers + 2;
    for (int i = 0; i < total; ++i)
        c->registerUnit(unit("w" + std::to_string(i), [&](Unit& me) {
            ++started; ++userCode;
            while (!gate.load()) std::this_thread::sleep_for(std::chrono::milliseconds(1));
            return me.isCancelled() ? std::string("saw-cancel") : std::string("ran");
        }));
    std::atomic<int> runs{0};
    c->executeThen(cont([&](Cont&, InvocationResultSet) { ++runs; }));
    REQUIRE(await_flag(started, 1));
    c->cancel();
    CHECK(c->isCancelled());
    CHECK_FALSE(c->isDone());                  // a running unit cannot be yanked
    const int runningAtCancel = started.load();
    gate = true;
    REQUIRE(await_done(c));
    drain_main();
    auto r = c->resultSet();
    CHECK(r.get_cancelled());
    CHECK(r.get_succeeded() + r.get_dropped() == total);
    CHECK(r.get_succeeded() == runningAtCancel);
    CHECK(r.get_succeeded() <= workers);
    CHECK(r.get_dropped() >= 2);
    CHECK(userCode.load() == runningAtCancel);  // a dropped unit never ran user code
    for (const auto& x : r.get_results())
        if (x.ok) CHECK(x.value == "saw-cancel");
    CHECK(runs.load() == 1);                    // the join happened exactly once
}

// ── faults ────────────────────────────────────────────────────────────────────

// The Broker's fault handler is called on the FAULTING thread (a unit's pool thread here; a
// publisher's thread for a mailbox fault — BROKER-design §5a), so two units throwing at once call it
// concurrently: the collector is guarded. (Unguarded, this test segfaulted on an 8-core machine on
//  a test race, not a platform one; a Yeet handler's captures are values or serialized.)
TEST_CASE("C-1: a throwing unit is reported in its result and routed to the Broker's handler; siblings run", "[coordinator][faults]") {
    bind_main();
    std::mutex fm;
    std::vector<BrokerFault> faults;
    auto b = std::make_shared<Broker>([&](BrokerFault f) { std::lock_guard<std::mutex> lk(fm); faults.push_back(f); });
    auto c = Coordinator::on(b).shared();
    c->registerUnit(constant("ok", "fine"));
    c->registerUnit(unit("bad", [](Unit&) -> std::string { throw ::Yeet::Core::Exception("blew up"); }));
    c->registerUnit(unit("worse", [](Unit&) -> std::string { throw std::runtime_error("std blew up"); }));
    c->execute();
    REQUIRE(await_done(c));
    auto r = c->resultSet();
    CHECK(r.get_succeeded() == 1);
    CHECK(r.get_failed() == 2);
    CHECK_FALSE(r.okNamed("bad"));
    CHECK(r.resultNamed("bad").error == "blew up");
    CHECK(r.resultNamed("worse").error == "std blew up");
    CHECK_FALSE(r.resultNamed("bad").dropped);
    std::lock_guard<std::mutex> lk(fm);
    REQUIRE(faults.size() == 2);
    std::vector<std::string> topics{faults[0].topic, faults[1].topic};
    std::sort(topics.begin(), topics.end());
    CHECK(topics == std::vector<std::string>{"coordinator:bad", "coordinator:worse"});
}

TEST_CASE("C-1: a throwing continuation is routed to the Broker's handler; the group still reaches Done and releases its handle", "[coordinator][faults][liveness]") {
    bind_main();
    std::vector<BrokerFault> faults;
    auto b = std::make_shared<Broker>([&](BrokerFault f) { faults.push_back(f); });
    auto& loop = EventLoop::shared();
    drain_main();                                // settle: no other group's release is pending
    const auto base = loop.liveHandleCount();
    auto c = Coordinator::on(b).shared();
    c->registerUnit(constant("a", "1"));
    c->executeThen(cont([](Cont&, InvocationResultSet) { throw ::Yeet::Core::Exception("continuation blew up"); }));
    REQUIRE(await_join_no_drain(c));
    CHECK(loop.liveHandleCount() == base + 1);   // still held: the wrapper has not run
    drain_main();
    REQUIRE(faults.size() == 1);
    CHECK(faults[0].message == "continuation blew up");
    CHECK(faults[0].topic.rfind("coordinator:", 0) == 0);
    CHECK(loop.liveHandleCount() == base);       // released after the body threw
}

TEST_CASE("C-1: dropping the Coordinator handle does not cancel the group; the continuation still fires", "[coordinator][ownership]") {
    bind_main();
    auto b = std::make_shared<Broker>();
    std::atomic<bool> gate{false};
    std::atomic<int> started{0}, runs{0};
    std::string seen;
    {
        auto c = Coordinator::on(b).shared();
        c->registerUnit(unit("a", [&](Unit&) { ++started; while (!gate.load()) std::this_thread::sleep_for(std::chrono::milliseconds(1)); return "kept"; }));
        c->executeThen(cont([&](Cont& self, InvocationResultSet r) { ++runs; seen = r.valueNamed("a"); CHECK_FALSE(self.coordinator()->isCancelled()); }));
    }   // the handle is gone
    REQUIRE(await_flag(started, 1));
    gate = true;
    auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    while (runs.load() == 0 && std::chrono::steady_clock::now() < deadline) { drain_main(); std::this_thread::sleep_for(std::chrono::milliseconds(1)); }
    CHECK(runs.load() == 1);
    CHECK(seen == "kept");
}

// ── liveness at exit (§4.4) ───────────────────────────────────────────────────

TEST_CASE("C-1: the liveness handle is held from execute until the wrapper has run — the busy-loop pump path", "[coordinator][liveness]") {
    bind_main();
    auto b = std::make_shared<Broker>();
    auto& loop = EventLoop::shared();
    drain_main();                                // settle
    const auto base = loop.liveHandleCount();
    auto c = Coordinator::on(b).shared();
    c->registerUnit(constant("a", "1"));
    CHECK(loop.liveHandleCount() == base);
    std::atomic<int> runs{0};
    c->executeThen(cont([&](Cont&, InvocationResultSet) { ++runs; }));
    CHECK(loop.liveHandleCount() == base + 1);   // ref'd at execute
    REQUIRE(await_done(c));                      // the drain inside delivered the wrapper early
    while (runs.load() == 0) drain_main();
    CHECK(runs.load() == 1);
    CHECK(loop.liveHandleCount() == base);       // released by the wrapper
    loop.runOnce(0);                             // the eventfd write is consumed / the fd is gone: no spin, no crash
}

TEST_CASE("C-1: no pump at all — runUntilEmpty runs the continuation inline and returns", "[coordinator][liveness]") {
    bind_main();
    auto b = std::make_shared<Broker>();
    auto& loop = EventLoop::shared();
    drain_main();                                // settle: deliver any pending release
    REQUIRE(loop.liveHandleCount() == 0);        // this binary registers nothing else on shared()
    auto c = Coordinator::on(b).shared();
    c->registerUnit(constant("a", "1"));
    c->registerUnit(unit("slow", [](Unit&) { std::this_thread::sleep_for(std::chrono::milliseconds(30)); return "late"; }));
    std::atomic<int> runs{0};
    std::thread::id contThread{};
    c->executeThen(cont([&](Cont&, InvocationResultSet r) { ++runs; contThread = std::this_thread::get_id(); CHECK(r.get_succeeded() == 2); }));
    // nobody drains the main lane: the eventfd handler must drain main() inline and the
    // wrapper must release the ref, or this call never returns
    loop.runUntilEmpty();
    CHECK(runs.load() == 1);
    CHECK(contThread == std::this_thread::get_id());
    CHECK(c->isDone());
    CHECK(loop.liveHandleCount() == 0);
}

TEST_CASE("C-1: the loop path — a wake hook that drains main delivers the continuation and the loop empties", "[coordinator][liveness]") {
    bind_main();
    auto& main = rt::LaneRegistry::instance().main();
    auto& loop = EventLoop::shared();
    drain_main();
    REQUIRE(loop.liveHandleCount() == 0);
    // the generated main's shape: a post to the main lane schedules a drain on the loop
    main.set_wake([&] { loop.postToLoop([&] { main.drain(); }); });
    auto b = std::make_shared<Broker>();
    auto c = Coordinator::on(b).shared();
    c->registerUnit(constant("a", "1"));
    std::atomic<int> runs{0};
    c->executeThen(cont([&](Cont&, InvocationResultSet) { ++runs; }));
    loop.runUntilEmpty();
    main.clear_wake();
    CHECK(runs.load() == 1);
    CHECK(loop.liveHandleCount() == 0);
}

TEST_CASE("C-1: execute without a continuation also holds and releases the handle (the release alone is the wrapper)", "[coordinator][liveness]") {
    bind_main();
    auto b = std::make_shared<Broker>();
    auto& loop = EventLoop::shared();
    drain_main();
    REQUIRE(loop.liveHandleCount() == 0);
    auto c = Coordinator::on(b).shared();
    c->registerUnit(constant("a", "1"));
    c->execute();
    CHECK(loop.liveHandleCount() == 1);
    loop.runUntilEmpty();                        // returns once the release wrapper has run
    CHECK(c->isDone());
    CHECK(loop.liveHandleCount() == 0);
}

// ── guards and happens-before ─────────────────────────────────────────────────

TEST_CASE("C-1: execute and cancel inside a cell's update:do: body are the §9.4 guard error", "[coordinator][guard]") {
    bind_main();
    auto b = std::make_shared<Broker>();
    auto c = Coordinator::on(b).shared();
    c->registerUnit(constant("a", "1"));
    {
        rt::CellLockScope inBody;
        CHECK_THROWS_AS(c->execute(), ::Yeet::Core::Exception);
        CHECK_THROWS_AS(c->cancel(), ::Yeet::Core::Exception);
    }
    CHECK_FALSE(c->isDone());
    CHECK_FALSE(c->isCancelled());
    c->execute();                                // fine outside the body
    REQUIRE(await_done(c));
}

namespace {
struct SerializedTally : rt::Serialized<SerializedTally> {
    int n = 0;
    void bump() { marshal([](SerializedTally* t) { t->n++; }); }
};
}

// a unit's void send to a main-homed object is WAITED for: the unit does
// not complete until main has run it, so main must pump while the group runs (await_done does; a
// plain poll of isDone would starve the pool — every worker parked on a send main never serves).
// The happens-before is therefore stronger than before: by the join every send has already run.
TEST_CASE("C-1: a unit's void sends to a serialized object have RUN before its completion is visible — nothing is left to drain at the join", "[coordinator][happens-before]") {
    bind_main();
    auto tally = std::make_shared<SerializedTally>();   // homed on the main lane
    auto b = std::make_shared<Broker>();
    auto c = Coordinator::on(b).shared();
    for (int i = 0; i < 8; ++i)
        c->registerUnit(unit("p" + std::to_string(i), [tally](Unit&) { tally->bump(); return "proposed"; }));
    c->execute();
    REQUIRE(await_done(c));                              // main pumps while the units' sends land here
    CHECK(tally->n == 8);                                // each bump ran before its unit went on
    CHECK(c->resultSet().get_succeeded() == 8);          // proposals == succeeded
}

// ── timeouts ────────────────────────────────────────────────

namespace {
// `total` units that sleep `ms` and report whether they saw the token; with workers + 2 of them,
// at least two are queued when the deadline fires.
void register_sleepers(const std::shared_ptr<Coordinator>& c, int total, int ms) {
    for (int i = 0; i < total; ++i)
        c->registerUnit(unit("s" + std::to_string(i), [ms](Unit& me) {
            std::this_thread::sleep_for(std::chrono::milliseconds(ms));
            return me.isCancelled() ? std::string("late") : std::string("on time");
        }));
}
int pool_workers() { return static_cast<int>(::Yeet::Foundation::ControlBus::ControlBus::workerCount()); }
}

TEST_CASE("C-2: the poll path fires the deadline — a loop-driven program that never pumps the loop still times out", "[coordinator][timeout]") {
    bind_main();
    auto b = std::make_shared<Broker>();
    auto c = Coordinator::on(b).shared();
    const int total = pool_workers() + 2;
    register_sleepers(c, total, 150);
    c->executeWithTimeout(30);
    // poll isDone only — no loop, no timerfd dispatch
    auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    while (!c->isDone() && std::chrono::steady_clock::now() < deadline) std::this_thread::sleep_for(std::chrono::milliseconds(2));
    REQUIRE(c->isDone());
    drain_main();
    auto r = c->resultSet();
    CHECK(r.get_timedOut());
    CHECK(r.get_cancelled());
    CHECK(c->isCancelled());
    CHECK(r.get_dropped() >= 2);                                   // queued at the deadline: dropped
    CHECK(r.get_succeeded() >= 1);                                 // running at the deadline: finished, kept
    CHECK(r.get_succeeded() + r.get_dropped() == total);
    for (const auto& x : r.get_results()) if (x.ok) CHECK(x.value == "late");   // they saw the token
}

TEST_CASE("C-2: the timerfd fires the deadline inside runUntilEmpty — the loop-pumped program, continuation form", "[coordinator][timeout][liveness]") {
    bind_main();
    auto b = std::make_shared<Broker>();
    auto& loop = EventLoop::shared();
    drain_main();
    REQUIRE(loop.liveHandleCount() == 0);
    auto c = Coordinator::on(b).shared();
    const int total = pool_workers() + 2;
    register_sleepers(c, total, 150);
    std::atomic<int> runs{0};
    bool timedOut = false; int dropped = 0;
    c->executeWithTimeoutThen(30, cont([&](Cont&, InvocationResultSet r) { ++runs; timedOut = r.get_timedOut(); dropped = static_cast<int>(r.get_dropped()); }));
    CHECK(loop.liveHandleCount() == 1);                            // the timer is unref'd: one handle, the eventfd
    auto t0 = std::chrono::steady_clock::now();
    loop.runUntilEmpty();                                           // the timer fires here, then the join, then the wrapper
    auto elapsed = std::chrono::steady_clock::now() - t0;
    CHECK(runs.load() == 1);
    CHECK(timedOut);
    CHECK(dropped >= 2);
    CHECK(elapsed < std::chrono::milliseconds(150 * (total + 1)));  // the queued units were NOT run
    CHECK(loop.liveHandleCount() == 0);
}

TEST_CASE("C-2: a group that joins before its deadline is not timed out; the timer is torn down with the join", "[coordinator][timeout]") {
    bind_main();
    auto b = std::make_shared<Broker>();
    auto& loop = EventLoop::shared();
    drain_main();
    auto c = Coordinator::on(b).shared();
    c->registerUnit(constant("quick", "x"));
    std::atomic<int> runs{0};
    bool timedOut = true;
    c->executeWithTimeoutThen(5000, cont([&](Cont&, InvocationResultSet r) { ++runs; timedOut = r.get_timedOut(); }));
    loop.runUntilEmpty();                                           // returns long before 5 s: the timer adds no liveness
    CHECK(runs.load() == 1);
    CHECK_FALSE(timedOut);
    CHECK_FALSE(c->resultSet().get_cancelled());
    CHECK(loop.liveHandleCount() == 0);
}

TEST_CASE("C-2: a cancel the program makes before the deadline is not a timeout; the first cause stands", "[coordinator][timeout]") {
    bind_main();
    auto b = std::make_shared<Broker>();
    auto c = Coordinator::on(b).shared();
    std::atomic<bool> gate{false};
    std::atomic<int> started{0};
    c->registerUnit(unit("w", [&](Unit&) { ++started; while (!gate.load()) std::this_thread::sleep_for(std::chrono::milliseconds(1)); return "kept"; }));
    c->executeWithTimeout(40);
    REQUIRE(await_flag(started, 1));
    c->cancel();                                                    // before the deadline
    std::this_thread::sleep_for(std::chrono::milliseconds(60));     // the deadline passes while the unit runs
    gate = true;
    REQUIRE(await_done(c));
    auto r = c->resultSet();
    CHECK(r.get_cancelled());
    CHECK_FALSE(r.get_timedOut());
    CHECK(r.valueNamed("w") == "kept");
}

TEST_CASE("C-2: executeWithTimeout: 0 is no timeout; a negative timeout throws", "[coordinator][timeout]") {
    bind_main();
    auto b = std::make_shared<Broker>();
    auto c = Coordinator::on(b).shared();
    c->registerUnit(constant("a", "1"));
    CHECK_THROWS_AS(c->executeWithTimeout(-1), ::Yeet::Core::Exception);
    CHECK_FALSE(c->isDone());                                       // the refused call changed nothing
    c->executeWithTimeout(0);
    REQUIRE(await_done(c));
    CHECK_FALSE(c->resultSet().get_timedOut());
}

TEST_CASE("C-2: the liveness handle names itself while the group runs", "[coordinator][liveness]") {
    bind_main();
    auto b = std::make_shared<Broker>();
    auto& loop = EventLoop::shared();
    drain_main();
    auto c = Coordinator::on(b).shared();
    std::atomic<bool> gate{false};
    std::atomic<int> started{0};
    c->registerUnit(unit("w1", [&](Unit&) { ++started; while (!gate.load()) std::this_thread::sleep_for(std::chrono::milliseconds(1)); return "x"; }));
    c->registerUnit(unit("w2", [&](Unit&) { ++started; while (!gate.load()) std::this_thread::sleep_for(std::chrono::milliseconds(1)); return "y"; }));
    c->registerUnit(constant("done-fast", "z"));
    c->execute();
    REQUIRE(await_flag(started, 1));
    // the fast unit may or may not have finished yet: the line says what is still running
    auto lines = loop.liveHandleDescriptions();
    REQUIRE(lines.size() == 1);
    CHECK(lines[0].rfind("Coordinator: ", 0) == 0);
    CHECK(lines[0].find(" of 3 still running") != std::string::npos);
    gate = true;
    REQUIRE(await_done(c));
    CHECK(loop.liveHandleDescriptions().empty());
}

// ── the knobs ────────────────────────────────────────

TEST_CASE("C-3: the default is collect — a failure does not cancel its siblings", "[coordinator][knobs]") {
    bind_main();
    auto b = std::make_shared<Broker>();
    auto c = Coordinator::on(b).shared();
    CHECK_FALSE(c->failFast());
    std::atomic<int> ran{0};
    c->registerUnit(unit("bad", [](Unit&) -> std::string { throw ::Yeet::Core::Exception("boom"); }));
    for (int i = 0; i < 6; ++i)
        c->registerUnit(unit("u" + std::to_string(i), [&](Unit&) { std::this_thread::sleep_for(std::chrono::milliseconds(5)); ++ran; return "v"; }));
    c->execute();
    REQUIRE(await_done(c));
    auto r = c->resultSet();
    CHECK(r.get_failed() == 1);
    CHECK(r.get_succeeded() == 6);
    CHECK(r.get_dropped() == 0);
    CHECK_FALSE(r.get_cancelled());
    CHECK(ran.load() == 6);
}

TEST_CASE("C-3: setFailFast: — the first failure cancels the rest; running units finish and keep their outcome, queued ones are dropped", "[coordinator][knobs]") {
    bind_main();
    auto b = std::make_shared<Broker>();
    auto c = Coordinator::on(b).shared();
    c->setFailFast(true);
    CHECK(c->failFast());
    c->setMaxParallel(1);                         // one at a time, so "the rest" is well defined
    std::atomic<int> ran{0};
    c->registerUnit(unit("first", [&](Unit&) { ++ran; return "ok"; }));
    c->registerUnit(unit("bad", [&](Unit&) -> std::string { ++ran; throw ::Yeet::Core::Exception("boom"); }));
    for (int i = 0; i < 5; ++i)
        c->registerUnit(unit("after" + std::to_string(i), [&](Unit&) { ++ran; return "v"; }));
    std::atomic<int> runs{0};
    c->executeThen(cont([&](Cont&, InvocationResultSet r) { ++runs; CHECK(r.get_cancelled()); CHECK_FALSE(r.get_timedOut()); }));
    REQUIRE(await_done(c));
    while (runs.load() == 0) drain_main();
    auto r = c->resultSet();
    CHECK(r.get_succeeded() == 1);                // "first" ran and kept its value
    CHECK(r.get_failed() == 1);                   // the failure itself is reported
    CHECK(r.get_dropped() == 5);                  // nothing after it ran
    CHECK(r.get_cancelled());
    CHECK(ran.load() == 2);
    CHECK(r.valueNamed("first") == "ok");
    CHECK(r.resultNamed("bad").error == "boom");
    CHECK(r.resultNamed("after0").dropped);
    CHECK(runs.load() == 1);
}

TEST_CASE("C-3: setFailFast: with every unit succeeding changes nothing", "[coordinator][knobs]") {
    bind_main();
    auto b = std::make_shared<Broker>();
    auto c = Coordinator::on(b).shared();
    c->setFailFast(true);
    for (int i = 0; i < 4; ++i) c->registerUnit(constant("u" + std::to_string(i), "v"));
    c->execute();
    REQUIRE(await_done(c));
    auto r = c->resultSet();
    CHECK(r.get_succeeded() == 4);
    CHECK_FALSE(r.get_cancelled());
}

TEST_CASE("C-3: setMaxParallel: caps how many of the group's units run at once; all run, in registration order", "[coordinator][knobs]") {
    bind_main();
    auto b = std::make_shared<Broker>();
    auto c = Coordinator::on(b).shared();
    CHECK(c->maxParallel() == 0);
    c->setMaxParallel(2);
    CHECK(c->maxParallel() == 2);
    std::atomic<int> running{0}, peak{0}, ran{0};
    std::mutex orderM; std::vector<int> startOrder;
    const int total = 9;
    for (int i = 0; i < total; ++i)
        c->registerUnit(unit("u" + std::to_string(i), [&, i](Unit&) {
            int now = ++running;
            int p = peak.load();
            while (now > p && !peak.compare_exchange_weak(p, now)) {}
            { std::lock_guard<std::mutex> lk(orderM); startOrder.push_back(i); }
            std::this_thread::sleep_for(std::chrono::milliseconds(8));
            --running; ++ran;
            return "v" + std::to_string(i);
        }));
    c->execute();
    REQUIRE(await_done(c, 10000));
    auto r = c->resultSet();
    CHECK(r.get_succeeded() == total);
    CHECK(ran.load() == total);
    CHECK(peak.load() <= 2);
    CHECK(peak.load() >= 1);
    // hand-off is in registration order: no unit starts before every lower index has been handed off
    REQUIRE(startOrder.size() == static_cast<std::size_t>(total));
    for (std::size_t k = 0; k < startOrder.size(); ++k) CHECK(startOrder[k] <= static_cast<int>(k) + 1);   // within the cap's slack
    CHECK(r.valueNamed("u8") == "v8");
}

TEST_CASE("C-3: setMaxParallel:1 is strictly sequential", "[coordinator][knobs]") {
    bind_main();
    auto b = std::make_shared<Broker>();
    auto c = Coordinator::on(b).shared();
    c->setMaxParallel(1);
    std::atomic<int> running{0}; std::atomic<bool> overlap{false};
    std::vector<int> order; std::mutex m;
    for (int i = 0; i < 6; ++i)
        c->registerUnit(unit("u" + std::to_string(i), [&, i](Unit&) {
            if (++running > 1) overlap = true;
            { std::lock_guard<std::mutex> lk(m); order.push_back(i); }
            std::this_thread::sleep_for(std::chrono::milliseconds(3));
            --running;
            return "v";
        }));
    c->execute();
    REQUIRE(await_done(c));
    CHECK_FALSE(overlap.load());
    CHECK(order == std::vector<int>{0, 1, 2, 3, 4, 5});
    CHECK(c->resultSet().get_succeeded() == 6);
}

TEST_CASE("C-3: cancel under setMaxParallel: drops the units still waiting their turn and the join still happens once", "[coordinator][knobs][cancel]") {
    bind_main();
    auto b = std::make_shared<Broker>();
    auto c = Coordinator::on(b).shared();
    c->setMaxParallel(1);
    std::atomic<bool> gate{false};
    std::atomic<int> started{0}, ran{0};
    for (int i = 0; i < 5; ++i)
        c->registerUnit(unit("u" + std::to_string(i), [&](Unit& me) {
            ++started; while (!gate.load()) std::this_thread::sleep_for(std::chrono::milliseconds(1)); ++ran;
            return me.isCancelled() ? std::string("saw-cancel") : std::string("ran");
        }));
    std::atomic<int> runs{0};
    c->executeThen(cont([&](Cont&, InvocationResultSet) { ++runs; }));
    REQUIRE(await_flag(started, 1));
    c->cancel();
    gate = true;
    REQUIRE(await_done(c));
    drain_main();
    auto r = c->resultSet();
    CHECK(r.get_succeeded() == 1);                // the one running unit finished (and saw the token)
    CHECK(r.valueAt(0) == "saw-cancel");
    CHECK(r.get_dropped() == 4);                  // the four waiting their turn never ran
    CHECK(ran.load() == 1);
    CHECK(runs.load() == 1);
    CHECK(loop_live_count_is_zero_after(c));
}

TEST_CASE("C-3: the knobs are set before execute; afterwards they throw; a negative cap throws", "[coordinator][knobs]") {
    bind_main();
    auto b = std::make_shared<Broker>();
    auto c = Coordinator::on(b).shared();
    CHECK_THROWS_AS(c->setMaxParallel(-1), ::Yeet::Core::Exception);
    c->registerUnit(constant("a", "1"));
    c->execute();
    CHECK_THROWS_AS(c->setFailFast(true), ::Yeet::Core::Exception);
    CHECK_THROWS_AS(c->setMaxParallel(2), ::Yeet::Core::Exception);
    REQUIRE(await_done(c));
    CHECK_FALSE(c->failFast());
    CHECK(c->maxParallel() == 0);
}

TEST_CASE("C-3: a timeout under setMaxParallel: drops the units still waiting their turn", "[coordinator][knobs][timeout]") {
    bind_main();
    auto b = std::make_shared<Broker>();
    auto c = Coordinator::on(b).shared();
    c->setMaxParallel(1);
    for (int i = 0; i < 4; ++i)
        c->registerUnit(unit("s" + std::to_string(i), [](Unit& me) { std::this_thread::sleep_for(std::chrono::milliseconds(60)); return me.isCancelled() ? std::string("late") : std::string("on time"); }));
    c->executeWithTimeout(20);
    REQUIRE(await_done(c));
    auto r = c->resultSet();
    CHECK(r.get_timedOut());
    CHECK(r.get_succeeded() == 1);                // the one running at the deadline
    CHECK(r.get_dropped() == 3);
    CHECK(r.valueAt(0) == "late");
}

TEST_CASE("C-1: on: refuses a null Broker; register refuses a null unit", "[coordinator][guard]") {
    bind_main();
    CHECK_THROWS_AS(Coordinator::on(nullptr), ::Yeet::Core::Exception);
    auto c = Coordinator::on(std::make_shared<Broker>()).shared();
    CHECK_THROWS_AS(c->registerUnit(nullptr), ::Yeet::Core::Exception);
    CHECK_THROWS_AS(c->executeThen(nullptr), ::Yeet::Core::Exception);
}
