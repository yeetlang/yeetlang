// test_coordinator_shutdown.cpp — the pool's shutdown cannot hang a group (COORDINATOR-design
// v3 fact 1 / §4.9).
//
// Its own binary: the test shuts the worker pool down (terminal until restart), so it must not
// share a process with tests that keep using the pool afterwards.
//
// What it proves:
//   • a group executed AFTER [ControlBus shutdown] has every unit refused by the pool
//     (ControlBusImpl::offload returns false): each is `dropped` and counted down, the join is
//     reached at once, the continuation is posted to the owning lane — nobody pumps it unless the
//     program does (the §4.9 window, observed and documented, never a hang);
//   • a group whose units are RUNNING when shutdown is called still joins: shutdown drains the
//     queued tasks and joins the threads, so every unit completes first (the pool's own contract).

#include <catch2/catch_all.hpp>
#include "yeet_foundation_coordinator.h"

#include <atomic>
#include <chrono>
#include <thread>

using namespace ::Yeet::Foundation::Coordinator;
using ::Yeet::Core::Invocation;
using ::Yeet::Core::InvocationResultSet;
using ::Yeet::Foundation::ControlBus::Broker;
using ::Yeet::Foundation::ControlBus::ControlBus;
using ::Yeet::Foundation::EventLoop::EventLoop;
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
}  // namespace

TEST_CASE("C-1: shutdown while units run — the pool drains them first, the group joins with every value kept", "[coordinator][shutdown]") {
    rt::LaneRegistry::instance().main().bind_current_thread();
    ControlBus::restart();                       // the pool is live whatever ran before (shutdown is terminal otherwise)
    auto b = std::make_shared<Broker>();
    auto c = Coordinator::on(b).shared();
    std::atomic<int> started{0};
    for (int i = 0; i < 4; ++i)
        c->registerUnit(std::make_shared<Unit>("u" + std::to_string(i), [&] {
            ++started;
            std::this_thread::sleep_for(std::chrono::milliseconds(20));
            return std::string("done");
        }));
    c->execute();
    while (started.load() == 0) std::this_thread::sleep_for(std::chrono::milliseconds(1));
    ControlBus::shutdown();                     // drains queued tasks, joins the threads
    REQUIRE(c->isDone());                       // every unit completed before shutdown returned
    rt::LaneRegistry::instance().main().drain();
    auto r = c->resultSet();
    CHECK(r.get_succeeded() == 4);
    CHECK(r.get_dropped() == 0);
    CHECK(EventLoop::shared().liveHandleCount() == 0);
}

TEST_CASE("C-1: a group executed after shutdown — every unit dropped, the join immediate, the continuation posted (the §4.9 window)", "[coordinator][shutdown]") {
    rt::LaneRegistry::instance().main().bind_current_thread();
    // Make the pool exist, then shut it down (shutdown is a no-op on a never-started pool, so
    // this case stands on its own in any order).
    {
        auto ranOnce = std::make_shared<std::atomic<bool>>(false);
        if (::Yeet::Foundation::ControlBus::ControlBusImpl::instance().offload([ranOnce] { *ranOnce = true; }))
            while (!ranOnce->load()) std::this_thread::sleep_for(std::chrono::milliseconds(1));
        // false: the pool was already shut down by an earlier case — the state this case wants
    }
    ControlBus::shutdown();
    auto b = std::make_shared<Broker>();
    auto c = Coordinator::on(b).shared();
    std::atomic<int> ran{0};
    c->registerUnit(std::make_shared<Unit>("a", [&] { ++ran; return std::string("a"); }));
    c->registerUnit(std::make_shared<Unit>("b", [&] { ++ran; return std::string("b"); }));
    std::atomic<int> runs{0};
    c->executeThen(std::make_shared<Cont>([&](InvocationResultSet r) {
        ++runs;
        CHECK(r.get_dropped() == 2);
        CHECK(r.get_succeeded() == 0);
        CHECK_FALSE(r.get_cancelled());          // not cancelled: refused by the pool
    }));
    CHECK(c->isDone());                          // offload refused both: dropped and counted down at once
    CHECK(ran.load() == 0);
    auto r = c->resultSet();
    CHECK(r.get_dropped() == 2);
    CHECK(r.resultNamed("a").error == "dropped");
    // the continuation is posted to the owning lane: it runs when — and only when — someone pumps it
    CHECK(runs.load() == 0);
    rt::LaneRegistry::instance().main().drain();
    CHECK(runs.load() == 1);
    CHECK(EventLoop::shared().liveHandleCount() == 0);
}
