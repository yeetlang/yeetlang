// Mixed stress: groups with failing / slow units, failFast, maxParallel, timeouts, cancels from
// other threads, handles dropped early, units re-registered across groups — under a sanitizer.
#include "yeet_foundation_coordinator.h"
#include <cstdio>
#include <functional>
#include <thread>
#include <chrono>
#include <random>
#include <atomic>
using namespace Yeet::Foundation::Coordinator;
using Yeet::Core::Invocation; using Yeet::Core::InvocationResultSet;
using Yeet::Foundation::ControlBus::Broker; using Yeet::Foundation::ControlBus::BrokerFault;
namespace rt = Yeet::Core::rt;
struct Unit : Invocation { std::function<std::string(Unit&)> body; Unit(std::function<std::string(Unit&)> b) : body(std::move(b)) {} std::string run() override { return body(*this); } };
struct Cont : CoordinatorContinuation { std::function<void(InvocationResultSet)> body; Cont(std::function<void(InvocationResultSet)> b) : body(std::move(b)) {} void run(InvocationResultSet r) override { body(std::move(r)); } };
int main() {
    rt::LaneRegistry::instance().main().bind_current_thread();
    std::atomic<long> joins{0}, faults{0}, ran{0}, refused{0};
    auto broker = std::make_shared<Broker>([&](BrokerFault) { faults++; });
    std::mt19937 rng(12345);
    std::vector<std::shared_ptr<Unit>> pool;      // units reused across groups
    for (int i = 0; i < 12; ++i) pool.push_back(std::make_shared<Unit>([&, i](Unit& u) {
        ran++; if (i % 5 == 0) throw Yeet::Core::Exception("unit failed");
        for (int k = 0; k < (i % 4) * 3 && !u.isCancelled(); ++k) std::this_thread::sleep_for(std::chrono::microseconds(300));
        return std::string("ok"); }));
    std::vector<std::thread> cancellers;
    const auto end = std::chrono::steady_clock::now() + std::chrono::seconds(6);
    long groups = 0;
    while (std::chrono::steady_clock::now() < end) {
        auto c = Coordinator::on(broker); ++groups;
        const int n = rng() % 6;
        for (int i = 0; i < n; ++i) {
            auto& u = pool[rng() % pool.size()];
            try { if (rng() % 2) c->registerNamed(u, "u" + std::to_string(i)); else { u->setLabel(""); c->registerUnit(u); } }
            catch (const Yeet::Core::Exception&) { refused++; }
        }
        if (rng() % 3 == 0) c->setFailFast(true);
        if (rng() % 3 == 0) c->setMaxParallel(1 + rng() % 2);
        if (rng() % 8 == 0) c->cancel();
        if (rng() % 10 == 0) continue;                              // dropped without execute
        auto k = std::make_shared<Cont>([&](InvocationResultSet) { joins++; });
        switch (rng() % 4) { case 0: c->execute(); break; case 1: c->executeThen(k); break; case 2: c->executeWithTimeout(1 + rng() % 3); break; default: c->executeWithTimeoutThen(rng() % 2 ? 1 : INT64_MAX, k); }
        if (rng() % 4 == 0) cancellers.emplace_back([c = c.shared()] { c->cancel(); (void)c->isDone(); (void)c->resultSet(); });
        if (rng() % 3 == 0) { for (int i = 0; i < 200 && !c->isDone(); ++i) Yeet::Foundation::ControlBus::ControlBus::pumpMainLaneMs(1); }
        else Yeet::Foundation::ControlBus::ControlBus::pumpMainLaneMs(rng() % 2);
        if (cancellers.size() > 64) { for (auto& t : cancellers) t.join(); cancellers.clear(); }
    }
    for (auto& t : cancellers) t.join();
    for (int i = 0; i < 300; ++i) Yeet::Foundation::ControlBus::ControlBus::pumpMainLaneMs(2);
    // every unit must be free again: all groups have joined or gone
    long stuck = 0; auto last = Coordinator::on(broker);
    for (size_t i = 0; i < pool.size(); ++i) { try { last->registerNamed(pool[i], "z" + std::to_string(i)); } catch (const Yeet::Core::Exception&) { stuck++; } }
    printf("   stress finished: %ld groups, %ld continuations, %ld unit runs, %ld faults routed, %ld registers refused; units still claimed at the end: %ld\n", groups, joins.load(), ran.load(), faults.load(), refused.load(), stuck);
}
