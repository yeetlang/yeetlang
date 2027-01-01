// test_broker_fault_routing_tsan.cpp — under ThreadSanitizer: the per-subscription
// fault override replaced CONCURRENTLY with the faults it routes.
// ============================================================================
// Guards the data-race freedom of `Broker::onError` against the drain and the overflow path
// (BROKER-design §5a / §9.5 refinement):
//   • two off-lane publishers hammer one topic whose handler THROWS on every message, so every
//     delivery raises a fault from the drain on the main lane;
//   • a third thread flips the subscription's override all the while — handler A, handler B,
//     cleared (back to the Broker's handler) — through onError, which writes under the mailbox
//     mutex while the drain reads the override under the same mutex and calls it released;
//   • a fourth thread keeps subscribing short-lived Disconnect-policy subscriptions (capacity 1),
//     setting an override on each, and publishing twice so the second publish sheds it: the
//     overflow fault path (publisher's thread) racing the drain and the flipper.
//
// It ends with a CONSERVATION check: every delivered message faulted exactly once, to exactly one
// of {A, B, the Broker's handler} — faultsA + faultsB + faultsBroker == delivered — and no fault
// was lost or double-routed while the override changed under it. Under TSan a data race aborts the
// process (nonzero); a conservation failure exits 1; PASS exits 0.
//
// Build and run as its own step (the gate's "C++ TSan" phase compiles the module's sources in —
// see test_broker_mailbox_tsan.cpp for why the SDK's archive must NOT be linked here):
//
//   g++ -std=c++17 -fsanitize=thread -g -O1 \
//       -I"$HOME/.config/yeet/sdk/include/yeet" \
//       test_broker_fault_routing_tsan.cpp \
//       ../../extern/yeet_foundation_controlbus.cpp \
//       ../../../Yeet.Core/extern/yeet_core.cpp -lpthread \
//       -o test_broker_fault_routing_tsan
//   setarch -R ./test_broker_fault_routing_tsan

#include "yeet_foundation_controlbus.h"

#include <atomic>
#include <cstdio>
#include <memory>
#include <stdexcept>
#include <string>
#include <thread>

using namespace Yeet::Foundation::ControlBus;

int main() {
    (void)ControlBusImpl::instance();   // this thread is the main lane == the Broker's lane

    std::atomic<long> faultsBroker{0}, faultsA{0}, faultsB{0}, delivered{0};
    Broker b([&](BrokerFault) { faultsBroker.fetch_add(1, std::memory_order_relaxed); });
    b.setMailboxCapacity(0);            // unbounded: every publish is delivered, so faults == delivered

    auto sub = b.subscribe("faulty", std::make_shared<ClosurePacketHandler>([&](ControlBusPacket) {
        delivered.fetch_add(1, std::memory_order_relaxed);
        throw std::runtime_error("boom");
    }));

    const int kPublishers = 2, kEach = 5000;
    const long kTotal = static_cast<long>(kPublishers) * kEach;
    std::atomic<int>  pubsDone{0};
    std::atomic<bool> stop{false};

    std::thread pubs[kPublishers];
    for (int p = 0; p < kPublishers; ++p)
        pubs[p] = std::thread([&] {
            for (int i = 0; i < kEach; ++i) b.publish("faulty", "x");
            pubsDone.fetch_add(1, std::memory_order_release);
        });

    // The flipper: A -> B -> cleared, as fast as it can, until the publishers are done.
    std::atomic<long> flips{0};
    std::thread flipper([&] {
        auto onA = [&](BrokerFault) { faultsA.fetch_add(1, std::memory_order_relaxed); };
        auto onB = [&](BrokerFault) { faultsB.fetch_add(1, std::memory_order_relaxed); };
        // the first round holds each state until one fault has been routed in it
        // (or the publishers are done). The check below — "A, B and the Broker each saw
        // faults" — otherwise depended on the scheduler: flipping flat out, one state could
        // go the whole run without a fault landing in its window (about 1 run in 30 failed
        // that way, on the original sources as well). After that round it flips as fast as
        // it can, as before.
        auto hold_until_one = [&](std::atomic<long>& counter) {
            const long start = counter.load(std::memory_order_relaxed);
            while (counter.load(std::memory_order_relaxed) == start
                   && pubsDone.load(std::memory_order_acquire) < kPublishers
                   && !stop.load(std::memory_order_acquire))
                std::this_thread::yield();
        };
        b.onError(sub, onA);      hold_until_one(faultsA);
        b.onError(sub, onB);      hold_until_one(faultsB);
        b.onError(sub, nullptr);  hold_until_one(faultsBroker);
        flips.fetch_add(3, std::memory_order_relaxed);
        while (!stop.load(std::memory_order_acquire)) {
            b.onError(sub, onA);
            b.onError(sub, onB);
            b.onError(sub, nullptr);
            flips.fetch_add(3, std::memory_order_relaxed);
        }
    });

    // The shedder: short-lived Disconnect subscriptions with their own override, shed by overflow
    // on this thread (the publisher's) while the drain and the flipper run.
    std::atomic<long> sheds{0}, shedFaults{0};
    std::thread shedder([&] {
        while (!stop.load(std::memory_order_acquire)) {
            b.setMailboxCapacity(1);
            b.setOverflow(BrokerOverflow::Disconnect);
            auto s = b.subscribe("shed", std::make_shared<ClosurePacketHandler>([](ControlBusPacket) {}));
            b.onError(s, [&](BrokerFault) { shedFaults.fetch_add(1, std::memory_order_relaxed); });
            b.publish("shed", "1");
            b.publish("shed", "2");      // full -> Disconnect -> the override gets the fault
            if (!s.active()) sheds.fetch_add(1, std::memory_order_relaxed);
        }
    });

    while (pubsDone.load(std::memory_order_acquire) < kPublishers)
        ControlBus::drainMainLane();
    for (auto& t : pubs) t.join();
    stop.store(true, std::memory_order_release);
    flipper.join();
    shedder.join();
    while (ControlBus::drainMainLane() > 0) {}

    bool ok = true;
    auto check = [&](const char* what, bool cond) {
        if (!cond) { std::printf("FAIL  %s\n", what); ok = false; }
    };
    const long routed = faultsA.load() + faultsB.load() + faultsBroker.load();
    check("every publish was delivered (unbounded mailbox)", delivered.load() == kTotal);
    check("fault conservation: A + B + Broker == delivered (none lost, none double-routed)",
          routed == delivered.load());
    check("the override actually changed hands under load (A, B and the Broker each saw faults)",
          faultsA.load() > 0 && faultsB.load() > 0 && faultsBroker.load() > 0);
    check("every Disconnect shed routed its fault to that subscription's override",
          sheds.load() == shedFaults.load());
    check("the shedder exercised the overflow path", sheds.load() > 0);

    std::printf("%s  delivered=%ld  faults(A=%ld B=%ld broker=%ld)  flips=%ld  sheds=%ld shedFaults=%ld\n",
                ok ? "PASS" : "FAIL", delivered.load(), faultsA.load(), faultsB.load(),
                faultsBroker.load(), flips.load(), sheds.load(), shedFaults.load());
    return ok ? 0 : 1;
}
