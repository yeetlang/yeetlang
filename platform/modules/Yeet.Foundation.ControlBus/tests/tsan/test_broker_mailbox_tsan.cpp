// test_broker_mailbox_tsan.cpp —  under ThreadSanitizer: the Broker's bounded
// mailboxes with concurrent publishers against the draining lane.
// ============================================================================
// Guards the data-race freedom of the mailbox protocol (BROKER-design §5b / §9.6):
//   • four off-lane publisher threads hammer one topic while the main lane drains;
//   • three long-lived subscriptions on that topic, one per policy that off-lane
//     publishers can exercise — DropNewest, DropOldest, Block (Block waits for room,
//     which the draining main thread supplies: a producer/consumer handshake on the
//     mailbox's condition variable);
//   • a churn thread makes and drops short-lived subscriptions throughout, exercising
//     subscribe under the Broker mutex, publish's prune of expired weak mailboxes, and a
//     mailbox closing while deliveries for it may be queued.
//
// It ends with a CONSERVATION check, the invariant a bounded mailbox must keep under any
// interleaving: for every long-lived subscription, delivered + droppedCount == published;
// and the Block subscription loses nothing (no publisher runs on the Broker's own lane, so
// the same-lane guard never fires). Under TSan a data race aborts the process (nonzero);
// a conservation failure exits 1; PASS exits 0.
//
// Build and run as its own step (the gate's "C++ TSan" phase does this for tests/tsan/*.cpp).
// The module's sources must be COMPILED IN, not linked from the SDK's archives: TSan only
// sees synchronization in instrumented code, and linking the uninstrumented
// libyeet_foundation_controlbus.a makes it report a spurious race on every shared_ptr handoff
// whose last strong release happens inside Broker::publish (in the archive) and last weak
// release in the drain lambda (in this TU).
//
//   g++ -std=c++17 -fsanitize=thread -g -O1 \
//       -I"$HOME/.config/yeet/sdk/include/yeet" \
//       test_broker_mailbox_tsan.cpp \
//       ../../extern/yeet_foundation_controlbus.cpp \
//       ../../../Yeet.Core/extern/yeet_core.cpp -lpthread \
//       -o test_broker_mailbox_tsan
//   setarch -R ./test_broker_mailbox_tsan

#include "yeet_foundation_controlbus.h"

#include <atomic>
#include <cstdio>
#include <memory>
#include <string>
#include <thread>
#include <vector>

using namespace Yeet::Foundation::ControlBus;

int main() {
    // This thread binds as the main lane; at the dark default it is the Broker's lane too, so
    // the drains publish posts land here and drainMainLane() runs them.
    (void)ControlBusImpl::instance();

    std::atomic<long> faults{0};
    Broker b([&](BrokerFault) { faults.fetch_add(1, std::memory_order_relaxed); });
    b.setMailboxCapacity(64);

    // Delivery runs on the main lane (inside the drain), i.e. on this thread; the counters are
    // atomics so the final cross-thread reads are race-free by construction.
    std::atomic<long> gotNewest{0}, gotOldest{0}, gotBlock{0};
    auto counting = [](std::atomic<long>& c) {
        return std::make_shared<ClosurePacketHandler>(
            [&c](ControlBusPacket) { c.fetch_add(1, std::memory_order_relaxed); });
    };

    // Long-lived subscriptions, all registered BEFORE any publisher starts so each sees every
    // publish — the premise of the conservation check.
    b.setOverflow(BrokerOverflow::DropNewest);
    auto sNewest = b.subscribe("stress", counting(gotNewest));
    b.setOverflow(BrokerOverflow::DropOldest);
    auto sOldest = b.subscribe("stress", counting(gotOldest));
    b.setOverflow(BrokerOverflow::Block);
    auto sBlock  = b.subscribe("stress", counting(gotBlock));
    b.setOverflow(BrokerOverflow::DropNewest);   // churn subscriptions below get the default

    const int  kPublishers = 4;
    const int  kEach       = 10000;
    const long kTotal      = static_cast<long>(kPublishers) * kEach;

    std::atomic<int>  pubsDone{0};
    std::atomic<bool> stop{false};

    std::vector<std::thread> pubs;
    for (int p = 0; p < kPublishers; ++p) {
        pubs.emplace_back([&, p] {
            for (int i = 0; i < kEach; ++i)
                b.publish("stress", std::to_string(p) + ":" + std::to_string(i));
            pubsDone.fetch_add(1, std::memory_order_release);
        });
    }

    std::atomic<long> churned{0};
    std::thread churn([&] {
        while (!stop.load(std::memory_order_acquire)) {
            auto s = b.subscribe("stress",
                std::make_shared<ClosurePacketHandler>([](ControlBusPacket) {}));
            (void)s.droppedCount();
            (void)s.active();
            churned.fetch_add(1, std::memory_order_relaxed);
        }   // ~Subscription closes the mailbox while deliveries for it may be queued
    });

    // Main lane: drain continuously while publishers run — this is what frees room for the
    // Block waiters — then settle everything and drain to quiescence.
    while (pubsDone.load(std::memory_order_acquire) < kPublishers)
        ControlBus::drainMainLane();
    for (auto& t : pubs) t.join();
    stop.store(true, std::memory_order_release);
    churn.join();
    while (ControlBus::drainMainLane() > 0) {}

    const long dNewest = sNewest.droppedCount();
    const long dOldest = sOldest.droppedCount();
    const long dBlock  = sBlock.droppedCount();

    bool ok = true;
    auto check = [&](const char* what, bool cond) {
        if (!cond) { std::printf("FAIL  %s\n", what); ok = false; }
    };
    check("DropNewest conservation: delivered + dropped == published",
          gotNewest.load() + dNewest == kTotal);
    check("DropOldest conservation: delivered + dropped == published",
          gotOldest.load() + dOldest == kTotal);
    check("Block loses nothing: delivered == published",  gotBlock.load() == kTotal);
    check("Block dropped nothing (no publisher on the Broker's lane)", dBlock == 0);
    check("bounded mailboxes actually shed under this load (the test exercised overflow)",
          dNewest > 0 && dOldest > 0);
    check("no fault was raised (nothing threw; Block's same-lane guard never fired)",
          faults.load() == 0);

    std::printf("%s  published=%ld  newest(got=%ld dropped=%ld)  oldest(got=%ld dropped=%ld)  "
                "block(got=%ld dropped=%ld)  churned=%ld\n",
                ok ? "PASS" : "FAIL", kTotal, gotNewest.load(), dNewest, gotOldest.load(), dOldest,
                gotBlock.load(), dBlock, churned.load());
    return ok ? 0 : 1;
}
