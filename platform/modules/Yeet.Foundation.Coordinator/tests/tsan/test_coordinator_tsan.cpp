// test_coordinator_tsan.cpp — the Coordinator under ThreadSanitizer (COORDINATOR-design v3 §9,
// ): many groups, many pool threads, cancels racing executes, snapshots read mid-run,
// two groups contending for one unit.
// ============================================================================
// Guards the data-race freedom and the EXACTLY-ONCE accounting of the group:
//   • hundreds of groups of immediate-return units run back to back on ≥ 4 pool threads; the main
//     thread reads `isDone` / `resultSet` (the snapshot) throughout — the sanctioned reads;
//   • `execute` racing `cancel` from another thread, on many groups: each group still reaches its
//     join exactly once, with a continuation that runs exactly once, and
//         succeeded + failed + dropped == count                        (no unit lost, none counted twice)
//   • two groups contending for ONE unit from two threads: exactly one claim wins per round, the
//     loser is refused with an Exception, never a double run;
//   • units that void-send to a serialized object: proposals == succeeded by the join
//     (the §4.3 happens-before);
//   • every group has joined — and every liveness handle has been released — before main returns.
// Under TSan a data race aborts the process (nonzero); a conservation failure exits 1; PASS 0.
//
// Build and run as its own step (the gate's "C++ TSan" phase compiles the module's sources in):
//
//   g++ -std=c++17 -fsanitize=thread -g -O1 \
//       -I"$HOME/.config/yeet/sdk/include/yeet" \
//       test_coordinator_tsan.cpp \
//       ../../extern/yeet_foundation_coordinator.cpp \
//       ../../../Yeet.Foundation.ControlBus/extern/yeet_foundation_controlbus.cpp \
//       ../../../Yeet.Foundation.EventLoop/extern/yeet_foundation_eventloop.cpp \
//       ../../../Yeet.Core/extern/yeet_core.cpp -lpthread \
//       -o test_coordinator_tsan
//   setarch -R ./test_coordinator_tsan

#include "yeet_foundation_coordinator.h"

#include <atomic>
#include <chrono>
#include <cstdio>
#include <functional>
#include <memory>
#include <string>
#include <thread>
#include <vector>

using namespace ::Yeet::Foundation::Coordinator;
using ::Yeet::Core::Invocation;
using ::Yeet::Core::InvocationResultSet;
using ::Yeet::Foundation::ControlBus::Broker;
using ::Yeet::Foundation::ControlBus::ControlBus;
using ::Yeet::Foundation::EventLoop::EventLoop;
namespace rt = ::Yeet::Core::rt;

namespace {

struct Unit : Invocation {
    std::function<std::string(Unit&)> body;
    Unit(std::string label, std::function<std::string(Unit&)> b) : body(std::move(b)) { setLabel(label); }
    std::string run() override { return body(*this); }
};
struct Cont : CoordinatorContinuation {
    std::function<void(InvocationResultSet)> body;
    explicit Cont(std::function<void(InvocationResultSet)> b) : body(std::move(b)) {}
    void run(InvocationResultSet r) override { body(std::move(r)); }
};
struct SerializedTally : rt::Serialized<SerializedTally> {
    long n = 0;
    void bump() { marshal([](SerializedTally* t) { t->n++; }); }
};

int failures = 0;
void check(bool ok, const char* what) {
    if (!ok) { std::fprintf(stderr, "FAIL: %s\n", what); ++failures; }
}

std::size_t drain_main() { return rt::LaneRegistry::instance().main().drain(); }

bool await_done(const std::shared_ptr<Coordinator>& c, int ms = 20000) {
    auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(ms);
    while (!c->isDone()) {
        drain_main();
        if (std::chrono::steady_clock::now() > deadline) return false;
        std::this_thread::yield();
    }
    drain_main();
    return true;
}

}  // namespace

int main() {
    rt::LaneRegistry::instance().main().bind_current_thread();
    ControlBus::setWorkers(4);                    // ≥ 4 pool threads
    auto& loop = EventLoop::shared();
    auto broker = std::make_shared<Broker>();

    // ── 1. hundreds of groups, snapshots read mid-run, conservation per group ──
    {
        const int groups = 300, units = 6;
        long contRuns = 0;
        for (int g = 0; g < groups; ++g) {
            auto c = Coordinator::on(broker).shared();
            for (int u = 0; u < units; ++u)
                c->registerUnit(std::make_shared<Unit>("u" + std::to_string(u), [u](Unit&) {
                    if (u == 3) throw ::Yeet::Core::Exception("unit 3 fails on purpose");
                    return std::to_string(u);
                }));
            std::atomic<int> runs{0};
            c->executeThen(std::make_shared<Cont>([&](InvocationResultSet r) {
                ++runs;
                check(r.get_complete(), "continuation set is complete");
                check(r.get_succeeded() + r.get_failed() + r.get_dropped() == r.get_count(), "conservation (continuation)");
            }));
            // snapshots while it runs: the sanctioned reads
            for (int k = 0; k < 3; ++k) { auto snap = c->resultSet(); (void)snap.get_count(); (void)c->isDone(); }
            if (!await_done(c)) { check(false, "group joined in time"); break; }
            while (runs.load() == 0) drain_main();
            auto r = c->resultSet();
            check(r.get_count() == units, "count");
            check(r.get_succeeded() == units - 1 && r.get_failed() == 1 && r.get_dropped() == 0, "5 ok, 1 failed, 0 dropped");
            check(r.valueNamed("u2") == "2", "value by label");
            check(runs.load() == 1, "continuation exactly once");
            contRuns += runs.load();
        }
        check(contRuns == groups, "one continuation per group");
    }

    // ── 2. execute racing cancel from another thread ──
    {
        const int groups = 200, units = 8;
        std::atomic<long> dropped{0}, succeeded{0}, continuations{0};
        for (int g = 0; g < groups; ++g) {
            auto c = Coordinator::on(broker).shared();
            for (int u = 0; u < units; ++u)
                c->registerUnit(std::make_shared<Unit>("u" + std::to_string(u), [](Unit& me) {
                    return me.isCancelled() ? std::string("saw-cancel") : std::string("ran");
                }));
            std::atomic<int> runs{0};
            std::thread canceller([&] { c->cancel(); });
            try {
                c->executeThen(std::make_shared<Cont>([&](InvocationResultSet) { ++runs; }));
            } catch (const ::Yeet::Core::Exception&) {
                check(false, "execute must not throw when racing cancel");
            }
            canceller.join();
            if (!await_done(c)) { check(false, "racing group joined in time"); break; }
            while (runs.load() == 0) drain_main();
            auto r = c->resultSet();
            // the cancel either landed before the join (cancelled, some dropped) or after it (a
            // no-op: every unit ran) — never anything in between
            check(r.get_cancelled() || r.get_succeeded() == units, "cancelled, or joined first with every unit run");
            check(!r.get_cancelled() || r.get_dropped() + r.get_succeeded() == units, "cancelled: the rest were dropped");
            check(r.get_succeeded() + r.get_failed() + r.get_dropped() == units, "conservation (racing cancel)");
            check(r.get_failed() == 0, "no failures");
            check(runs.load() == 1, "continuation exactly once (racing cancel)");
            dropped += r.get_dropped();
            succeeded += r.get_succeeded();
            continuations += runs.load();
        }
        check(continuations == groups, "one continuation per racing group");
        std::fprintf(stderr, "racing cancel: %ld ran, %ld dropped over %d groups\n", succeeded.load(), dropped.load(), groups);
    }

    // ── 3. two groups contending for one unit, from two threads ──
    {
        const int rounds = 200;
        long wins = 0, refusals = 0, ran = 0;
        auto shared = std::make_shared<Unit>("shared", [&](Unit&) { return std::string("x"); });
        for (int r = 0; r < rounds; ++r) {
            auto a = Coordinator::on(broker).shared();
            auto b = Coordinator::on(broker).shared();
            std::atomic<int> claims{0}, refused{0};
            auto claim = [&](const std::shared_ptr<Coordinator>& c) {
                try { c->registerUnit(shared); ++claims; } catch (const ::Yeet::Core::Exception&) { ++refused; }
            };
            std::thread t1([&] { claim(a); });
            std::thread t2([&] { claim(b); });
            t1.join(); t2.join();
            check(claims.load() == 1 && refused.load() == 1, "exactly one claim wins per round");
            wins += claims.load(); refusals += refused.load();
            a->execute(); b->execute();           // the loser is an empty group: joins at once
            if (!await_done(a) || !await_done(b)) { check(false, "contending groups joined"); break; }
            ran += a->resultSet().get_succeeded() + b->resultSet().get_succeeded();
        }
        check(ran == rounds, "the shared unit ran exactly once per round");
        std::fprintf(stderr, "contention: %ld wins, %ld refusals over %d rounds\n", wins, refusals, rounds);
    }

    // ── 4. void-sending units: proposals == succeeded by the join ──
    // a unit's send to the main-homed tally is WAITED for, so main must
    // pump while the group runs (await_done does); a poll of isDone with no drain would park every
    // worker on a send main never serves. By the join every proposal has already run.
    {
        auto tally = std::make_shared<SerializedTally>();
        const int groups = 50, units = 10;
        long expected = 0;
        for (int g = 0; g < groups; ++g) {
            auto c = Coordinator::on(broker).shared();
            for (int u = 0; u < units; ++u)
                c->registerUnit(std::make_shared<Unit>("p" + std::to_string(u), [tally](Unit&) { tally->bump(); return std::string("p"); }));
            c->execute();
            check(await_done(c), "void-sending group joined");
            expected += c->resultSet().get_succeeded();
            check(tally->n == expected, "proposals == succeeded by the join (each send ran before its unit went on)");
        }
    }

    // ── 4b. deadlines racing the join: short timeouts on groups of short units ──
    // The timer fires from main's loop (runOnce) while units finish on the pool and the poll
    // path compares the deadline too — three parties racing to cancel/join; every group still
    // joins exactly once, conserves its units, and times out iff it was cancelled by the deadline.
    {
        const int groups = 150, units = 6;
        long timedOut = 0, inTime = 0;
        for (int g = 0; g < groups; ++g) {
            auto c = Coordinator::on(broker).shared();
            for (int u = 0; u < units; ++u)
                c->registerUnit(std::make_shared<Unit>("u" + std::to_string(u), [g, u](Unit&) {
                    if ((g + u) % 3 == 0) std::this_thread::sleep_for(std::chrono::microseconds(300));
                    return std::string("v");
                }));
            std::atomic<int> runs{0};
            c->executeWithTimeoutThen(1 + (g % 2), std::make_shared<Cont>([&](InvocationResultSet r) {
                ++runs;
                check(r.get_complete(), "timed group: set complete");
                check(r.get_succeeded() + r.get_failed() + r.get_dropped() == r.get_count(), "conservation (timeouts)");
                check(!r.get_timedOut() || r.get_cancelled(), "timedOut implies cancelled");
            }));
            auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(20);
            while (!c->isDone() && std::chrono::steady_clock::now() < deadline) { loop.runOnce(0); drain_main(); std::this_thread::yield(); }
            check(c->isDone(), "timed group joined");
            while (runs.load() == 0) { loop.runOnce(0); drain_main(); }
            check(runs.load() == 1, "timed group: continuation exactly once");
            auto r = c->resultSet();
            if (r.get_timedOut()) ++timedOut; else ++inTime;
        }
        std::fprintf(stderr, "deadlines: %ld timed out, %ld in time over %d groups\n", timedOut, inTime, groups);
    }

    // ── 4c. the knobs under contention: maxParallel hand-offs from pool threads racing
    // cancels and fail-fast cancels; the cap is never exceeded, every unit is accounted for once ──
    {
        const int groups = 150, units = 10;
        long capViolations = 0;
        for (int g = 0; g < groups; ++g) {
            auto c = Coordinator::on(broker).shared();
            const int cap = 1 + (g % 3);
            c->setMaxParallel(cap);
            c->setFailFast(g % 2 == 0);
            auto running = std::make_shared<std::atomic<int>>(0);
            auto peak = std::make_shared<std::atomic<int>>(0);
            for (int u = 0; u < units; ++u)
                c->registerUnit(std::make_shared<Unit>("u" + std::to_string(u), [=](Unit&) -> std::string {
                    int now = ++*running;
                    int p = peak->load();
                    while (now > p && !peak->compare_exchange_weak(p, now)) {}
                    if (u == 4) { --*running; throw ::Yeet::Core::Exception("unit 4 fails"); }
                    --*running;
                    return "v";
                }));
            std::atomic<int> runs{0};
            std::thread canceller;
            if (g % 5 == 0) canceller = std::thread([&] { std::this_thread::yield(); c->cancel(); });
            c->executeThen(std::make_shared<Cont>([&](InvocationResultSet r) {
                ++runs;
                check(r.get_succeeded() + r.get_failed() + r.get_dropped() == r.get_count(), "conservation (knobs)");
            }));
            if (canceller.joinable()) canceller.join();
            if (!await_done(c)) { check(false, "knobs group joined"); break; }
            while (runs.load() == 0) drain_main();
            check(runs.load() == 1, "knobs: continuation exactly once");
            if (peak->load() > cap) ++capViolations;
            auto r = c->resultSet();
            if (c->failFast() && r.get_failed() == 1 && !(g % 5 == 0)) check(r.get_cancelled(), "fail-fast: a failure cancelled the group");
            if (!c->failFast() && !(g % 5 == 0)) check(r.get_dropped() == 0 && r.get_failed() == 1, "collect: every unit ran, one failed");
        }
        check(capViolations == 0, "maxParallel never exceeded");
    }

    // ── 5. everything joined, every handle released ──
    drain_main();
    check(loop.liveHandleCount() == 0, "every liveness handle released before exit");

    ControlBus::shutdown();
    if (failures) { std::fprintf(stderr, "test_coordinator_tsan: %d failure(s)\n", failures); return 1; }
    std::fprintf(stderr, "test_coordinator_tsan: PASS\n");
    return 0;
}
