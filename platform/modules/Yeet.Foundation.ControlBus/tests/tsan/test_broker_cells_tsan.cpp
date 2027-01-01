// test_broker_cells_tsan.cpp — the Broker's coordination cells under ThreadSanitizer: many
// lanes reading and read-modify-writing the same cells by name, concurrently.
// ============================================================================
// Guards the data-race freedom and the ATOMICITY of the cells (BROKER-design §4 / §9.10):
//   • four worker threads each obtain the cells BY NAME from the Broker (the rendezvous, racing
//     the registry) and then, for many rounds: add to a counter, run an update:do: RMW on it,
//     take from a quota counter, race a BrokerFlag claim, and transition a BrokerStatus through a guarded
//     compareAndSet cycle — while the main thread reads every cell (the sanctioned cross-lane
//     read) throughout;
//   • CONSERVATION checks that only hold if every operation was atomic:
//       - counter == threads × rounds × (1 add + 1 update)        (no lost increments)
//       - successful takes == initial quota, never more, and the quota ends at exactly 0
//       - no two threads ever hold the claim at once         (compareAndSet is a real CAS)
//       - the BrokerStatus cycle idle -> busy -> idle never observed a torn or foreign value, and
//         exactly one thread per round made each transition.
// Under TSan a data race aborts the process (nonzero); a conservation failure exits 1; PASS 0.
//
// Build and run as its own step (the gate's "C++ TSan" phase compiles the module's sources in):
//
//   g++ -std=c++17 -fsanitize=thread -g -O1 \
//       -I"$HOME/.config/yeet/sdk/include/yeet" \
//       test_broker_cells_tsan.cpp \
//       ../../extern/yeet_foundation_controlbus.cpp \
//       ../../../Yeet.Core/extern/yeet_core.cpp -lpthread \
//       -o test_broker_cells_tsan
//   setarch -R ./test_broker_cells_tsan

#include "yeet_foundation_controlbus.h"

#include <atomic>
#include <cstdio>
#include <string>
#include <thread>
#include <vector>

using namespace Yeet::Foundation::ControlBus;

int main() {
    (void)ControlBusImpl::instance();

    const int  kThreads = 4;
    const int  kRounds  = 20000;
    const long kQuota   = 30000;                 // fewer slots than the 80000 take attempts

    Broker b;
    b.counter("quota", kQuota);                  // created up front; workers rendezvous by name

    std::atomic<long> takes{0}, claimWins{0}, badClaim{0}, toBusy{0}, toIdle{0}, badStatus{0}, badRead{0};
    std::atomic<int>  holder{0};                 // who holds the claim: proves the CAS excludes
    std::atomic<int>  arrived{0};
    std::atomic<bool> stopReader{false};

    std::vector<std::thread> workers;
    for (int t = 0; t < kThreads; ++t) {
        workers.emplace_back([&, t] {
            // By name, from this thread: the same cells every other thread gets.
            BrokerCounter hits  = b.counter("hits", 0);
            BrokerCounter quota = b.counter("quota", -1);          // initial ignored: it exists
            BrokerFlag    claim = b.flag("claim", false);
            BrokerStatus  phase = b.status("phase", "idle");
            arrived.fetch_add(1, std::memory_order_acq_rel);
            while (arrived.load(std::memory_order_acquire) < kThreads) std::this_thread::yield();

            for (int r = 0; r < kRounds; ++r) {
                hits.add(1);
                hits.update([](int64_t n) { return n + 1; });
                if (quota.tryTake(1)) takes.fetch_add(1, std::memory_order_relaxed);

                // One-winner claim: whoever flips false->true wins the round and resets it.
                if (claim.compareAndSet(false, true)) {
                    claimWins.fetch_add(1, std::memory_order_relaxed);
                    int expected = 0;            // a second simultaneous "winner" would find 1
                    if (!holder.compare_exchange_strong(expected, 1)) badClaim.fetch_add(1, std::memory_order_relaxed);
                    holder.store(0, std::memory_order_release);
                    claim.set(false);
                }

                // Guarded transition cycle: only idle->busy and busy->idle ever succeed.
                if (phase.compareAndSet("idle", "busy")) {
                    toBusy.fetch_add(1, std::memory_order_relaxed);
                    std::string cur = phase.get();
                    if (cur != "busy") badStatus.fetch_add(1, std::memory_order_relaxed);
                    if (!phase.compareAndSet("busy", "idle")) badStatus.fetch_add(1, std::memory_order_relaxed);
                    else toIdle.fetch_add(1, std::memory_order_relaxed);
                }
            }
            (void)t;
        });
    }

    // The sanctioned cross-lane read, all the while.
    std::thread reader([&] {
        BrokerCounter hits = b.counter("hits", 0);
        BrokerCounter quota = b.counter("quota", 0);
        BrokerStatus phase = b.status("phase", "idle");
        while (!stopReader.load(std::memory_order_acquire)) {
            long h = hits.get(), q = quota.get();
            std::string p = phase.get();
            if (h < 0 || q < 0 || q > kQuota) badRead.fetch_add(1, std::memory_order_relaxed);
            if (p != "idle" && p != "busy")   badRead.fetch_add(1, std::memory_order_relaxed);
        }
    });

    for (auto& w : workers) w.join();
    stopReader.store(true, std::memory_order_release);
    reader.join();

    const long expectHits = static_cast<long>(kThreads) * kRounds * 2;
    const long finalHits  = b.counter("hits", 0).get();
    const long finalQuota = b.counter("quota", 0).get();

    bool ok = true;
    auto check = [&](const char* what, bool cond) {
        if (!cond) { std::printf("FAIL  %s\n", what); ok = false; }
    };
    check("counter conservation: no lost add:/update:do: under contention", finalHits == expectHits);
    check("quota: successful takes == the initial quota", takes.load() == kQuota);
    check("quota: ends at exactly 0", finalQuota == 0);
    check("claim: never two simultaneous winners (a real compare-and-set)", badClaim.load() == 0);
    check("claim: the race was exercised", claimWins.load() > 0);
    check("status: every transition paired, none torn", toBusy.load() == toIdle.load() && badStatus.load() == 0);
    check("status: the cycle actually ran", toBusy.load() > 0);
    check("reader: every cross-lane read saw a whole, in-range value", badRead.load() == 0);
    check("status ends idle", b.status("phase", "").get() == "idle");

    std::printf("%s  hits=%ld/%ld  takes=%ld/%ld  claimWins=%ld badClaim=%ld  transitions=%ld  badStatus=%ld  badRead=%ld\n",
                ok ? "PASS" : "FAIL", finalHits, expectHits, takes.load(), kQuota, claimWins.load(), badClaim.load(),
                toBusy.load(), badStatus.load(), badRead.load());
    return ok ? 0 : 1;
}
