// test_coordinator_lanes.cpp — the Coordinator under YEET_LANES (COORDINATOR-design v3 §4.4
// step 3 / §4.9): a Broker that owns a WORKER lane, and the window's worker-lane half.
//
// Its own binary: it raises the lane count (YEET_LANES=2, set before the reactor host starts) and
// stops the host at the end; nothing else in this process may depend on the dark default.
//
// What it proves:
//   • with the Broker on a worker lane, the continuation runs on THAT lane's thread (not main);
//     the eventfd handler on main does not drain (the owner is not main() — §4.4 step 3), the
//     worker's reactor delivers the wrapper, the wrapper releases the handle, and removeFd's wake
//     makes main's runUntilEmpty return — the guarantee of §4.9 under YEET_LANES;
//   • the §4.9 WINDOW, worker-lane half: a group started after its owning worker lane has stopped
//     (ReactorPool::stop joined the thread; the lane's wake is cleared) runs its units (the pool is
//     alive) and reaches its join, but its wrapper is posted to a lane nobody pumps — so the
//     continuation does not run and the liveness handle stays held, and the handle NAMES itself:
//     "Coordinator: 0 of 1 still running (joined; continuation pending)". Observed, as the design
//     says: it is not a promise, and it is attributable.

#include <catch2/catch_all.hpp>
#include "yeet_foundation_coordinator.h"

#include <atomic>
#include <chrono>
#include <cstdlib>
#include <thread>

using namespace ::Yeet::Foundation::Coordinator;
using ::Yeet::Core::Invocation;
using ::Yeet::Core::InvocationResultSet;
using ::Yeet::Foundation::ControlBus::Broker;
using ::Yeet::Foundation::ControlBus::ControlBus;
using ::Yeet::Foundation::EventLoop::EventLoop;
using ::Yeet::Foundation::EventLoop::ReactorPool;
namespace rt = ::Yeet::Core::rt;

namespace {
struct Unit : Invocation {
    std::function<std::string()> body;
    Unit(std::string label, std::function<std::string()> b) : body(std::move(b)) { setLabel(label); }
    std::string run() override { return body(); }
};
struct Cont : CoordinatorContinuation {
    std::function<void(InvocationResultSet)> body;
    explicit Cont(std::function<void(InvocationResultSet)> b) : body(std::move(b)) {}
    void run(InvocationResultSet r) override { body(std::move(r)); }
};

// A Broker whose lane is a WORKER lane (pick_broker_lane round-robins over the workers once the
// registry has more than one lane). Asserted, not assumed.
std::shared_ptr<Broker> worker_broker() {
    for (int i = 0; i < 8; ++i) {
        auto b = std::make_shared<Broker>();
        if (b->lane() != &rt::LaneRegistry::instance().main()) return b;
    }
    return nullptr;
}
}  // namespace

// Found by the YeetCoin demo: round N's continuation, on the WORKER lane, void-sends
// to a main-homed object (here: a closure posted to main) that starts round N+1 — then releases
// round N's handle. Between the release and main draining its mailbox, the loop had no ref'd
// handle and runUntilEmpty returned: the program ended between two rounds. runUntilEmpty now
// drains the current lane's queued work before concluding "empty". Three chained rounds must run.
// The race is made deterministic by giving main's lane a wake that does NOT poke the loop: the
// release's own wake is then the only thing that rouses main, with the next round already queued
// — exactly the window the demo fell through (with the real postToLoop wake it is a timing race).
TEST_CASE("YeetCoin: a continuation on a worker lane that queues the NEXT group to main keeps runUntilEmpty alive", "[coordinator][lanes]") {
    rt::LaneRegistry::instance().main().bind_current_thread();
    ::setenv("YEET_LANES", "2", 1);
    ReactorPool::instance().start();
    auto& loop = EventLoop::shared();
    auto& mainLane = rt::LaneRegistry::instance().main();
    mainLane.set_wake([] {});
    auto b = worker_broker();
    REQUIRE(b);
    REQUIRE(b->lane() != &mainLane);

    std::atomic<int> rounds{0};
    std::shared_ptr<Coordinator> keep;                 // the current round (as a Mint would hold it)
    std::function<void()> startRound;
    startRound = [&] {
        auto c = Coordinator::on(b).shared();
        keep = c;
        c->registerUnit(std::make_shared<Unit>("m", [] { std::this_thread::sleep_for(std::chrono::milliseconds(5)); return std::string("block"); }));
        c->executeThen(std::make_shared<Cont>([&](InvocationResultSet r) {
            CHECK(r.get_succeeded() == 1);
            int n = ++rounds;
            if (n < 3) mainLane.post([&] { startRound(); });   // the Mint's roundDone: → next round, on main
        }));
    };
    startRound();
    loop.runUntilEmpty();
    CHECK(rounds.load() == 3);
    CHECK(loop.liveHandleCount() == 0);
    mainLane.clear_wake();
}

TEST_CASE("C-2: a Broker on a worker lane — the continuation runs on that lane's thread and main's runUntilEmpty still returns", "[coordinator][lanes]") {
    rt::LaneRegistry::instance().main().bind_current_thread();
    ::setenv("YEET_LANES", "2", 1);
    ReactorPool::instance().start();
    REQUIRE(ReactorPool::instance().count() == 2);
    auto b = worker_broker();
    REQUIRE(b);
    auto& loop = EventLoop::shared();
    REQUIRE(loop.liveHandleCount() == 0);

    auto c = Coordinator::on(b).shared();
    c->registerUnit(std::make_shared<Unit>("a", [] { return std::string("1"); }));
    c->registerUnit(std::make_shared<Unit>("slow", [] { std::this_thread::sleep_for(std::chrono::milliseconds(30)); return std::string("2"); }));
    std::atomic<int> runs{0};
    std::thread::id contThread{};
    c->executeThen(std::make_shared<Cont>([&](InvocationResultSet r) { ++runs; contThread = std::this_thread::get_id(); CHECK(r.get_succeeded() == 2); }));
    loop.runUntilEmpty();                         // nobody drains main: the worker delivers, the release wakes us
    CHECK(runs.load() == 1);
    CHECK(contThread != std::this_thread::get_id());
    CHECK(c->isDone());
    CHECK(loop.liveHandleCount() == 0);
}

TEST_CASE("C-2: the §4.9 window, worker-lane half — a group started after its worker lane stopped keeps its handle, and the handle says so", "[coordinator][lanes][window]") {
    rt::LaneRegistry::instance().main().bind_current_thread();
    ::setenv("YEET_LANES", "2", 1);
    ReactorPool::instance().start();
    auto b = worker_broker();
    REQUIRE(b);
    rt::Lane* lane = b->lane();
    ReactorPool::instance().stop();               // the lane's thread is joined; its wake cleared
    auto& loop = EventLoop::shared();
    REQUIRE(loop.liveHandleCount() == 0);

    auto c = Coordinator::on(b).shared();
    std::atomic<int> ran{0};
    c->registerUnit(std::make_shared<Unit>("a", [&] { ++ran; return std::string("1"); }));
    std::atomic<int> runs{0};
    c->executeThen(std::make_shared<Cont>([&](InvocationResultSet) { ++runs; }));
    auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    while (!c->isDone() && std::chrono::steady_clock::now() < deadline) std::this_thread::sleep_for(std::chrono::milliseconds(1));
    REQUIRE(c->isDone());                         // the pool is alive: the unit ran and the join was reached
    CHECK(ran.load() == 1);
    // ...but the wrapper sits in a lane nobody pumps: a pass of main's loop does not deliver it
    loop.runOnce(50);
    CHECK(runs.load() == 0);
    CHECK(loop.liveHandleCount() == 1);
    auto lines = loop.liveHandleDescriptions();
    REQUIRE(lines.size() == 1);
    CHECK(lines[0] == "Coordinator: 0 of 1 still running (joined; continuation pending)");
    // the program's exit would hang here; a Coordinator with a timeout would have had its deadline
    // fire the cancel — but the wrapper is the same post. Test-only cleanup: pump the dead lane
    // from this thread (its mailbox is a plain FIFO), which runs the wrapper and releases the ref.
    lane->drain();
    CHECK(runs.load() == 1);
    CHECK(loop.liveHandleCount() == 0);
}
