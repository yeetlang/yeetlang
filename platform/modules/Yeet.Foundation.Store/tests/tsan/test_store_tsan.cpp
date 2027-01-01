// test_store_tsan.cpp — the Store under ThreadSanitizer: 4 writers
// × 4 readers on the same store, obtained BY NAME from every thread.
// ============================================================================
// Guards data-race freedom and the ATOMICITY of the Store's members:
//   • four writer threads each `Store::named("game")` (racing the registry) and, for many rounds:
//     add:by: a counter, tryTake:by: from a quota, race a setIfAbsent:to: claim per round through
//     a compareAndSet:from:to: cycle on an Int phase, cycle a String phase with
//     compareAndSetString:from:to:, and rewrite a String snapshot and a DataTree snapshot;
//   • four reader threads read every key throughout — typed reads, `or:` reads, has:, count,
//     keys, and the deep-copied tree — and check each value is well formed (never torn, never a
//     foreign value, a tree whose leaf matches its own header);
//   • CONSERVATION checks that only hold if every member was atomic:
//       - counter == writers × rounds              (no lost add:by:)
//       - successful takes == the initial quota, never more, and the quota ends at exactly 0
//       - no two writers ever hold the Int claim at once   (compareAndSet is a real CAS)
//       - exactly one writer per round wins setIfAbsent on a fresh key
//       - the String phase cycle never observed a torn or foreign value.
// Under TSan a data race aborts the process (nonzero); a conservation failure exits 1; PASS 0.
//
//   g++ -std=c++17 -fsanitize=thread -g -O1 -I"$HOME/.config/yeet/sdk/include/yeet" \
//       test_store_tsan.cpp ../../extern/yeet_foundation_store.cpp \
//       ../../../Yeet.Foundation.Data/extern/yeet_foundation_data.cpp \
//       ../../../Yeet.Core/extern/yeet_core.cpp -lpthread -o test_store_tsan
//   setarch -R ./test_store_tsan

#include "yeet_foundation_store.h"

#include <atomic>
#include <cstdio>
#include <string>
#include <thread>
#include <vector>

using ::Yeet::Foundation::Store::Store;
using ::Yeet::Foundation::Data::DataTree;

int main() {
    const int  kWriters = 4;
    const int  kReaders = 4;
    const int  kRounds  = 20000;
    const long kQuota   = 30000;                 // fewer slots than the 80000 take attempts

    Store::resetNamed();
    {
        auto g = Store::named("game");
        g->setInt("quota", kQuota);
        g->setInt("phase", 0);
        g->setString("state", "idle");
        g->setString("snapshot", "0 0");
        auto t = DataTree::init();
        t->setInt("tick", 0); t->setInt("check", 0);
        g->setTree("tree", t.shared());
    }

    std::atomic<long> takes{0}, claimWins{0}, badClaim{0}, firstWins{0}, toBusy{0}, badState{0}, badRead{0}, reads{0};
    std::atomic<int>  holder{0};
    std::atomic<int>  arrived{0};
    std::atomic<bool> stopReaders{false};

    std::vector<std::thread> writers;
    for (int w = 0; w < kWriters; ++w) {
        writers.emplace_back([&, w] {
            auto g = Store::named("game");       // by name, from this thread: the same store
            arrived.fetch_add(1, std::memory_order_acq_rel);
            while (arrived.load(std::memory_order_acquire) < kWriters) std::this_thread::yield();
            for (int r = 0; r < kRounds; ++r) {
                g->add("hits", 1);
                if (g->tryTake("quota", 1)) takes.fetch_add(1, std::memory_order_relaxed);

                // one-winner claim through the Int CAS
                if (g->compareAndSet("phase", 0, 1)) {
                    claimWins.fetch_add(1, std::memory_order_relaxed);
                    int expected = 0;
                    if (!holder.compare_exchange_strong(expected, 1)) badClaim.fetch_add(1, std::memory_order_relaxed);
                    holder.store(0, std::memory_order_release);
                    g->compareAndSet("phase", 1, 0);
                }
                // exactly one winner per fresh key
                if (g->setIfAbsent("first-" + std::to_string(r), "w" + std::to_string(w)))
                    firstWins.fetch_add(1, std::memory_order_relaxed);

                // guarded String cycle
                if (g->compareAndSetString("state", "idle", "busy")) {
                    toBusy.fetch_add(1, std::memory_order_relaxed);
                    if (g->string_or("state", "?") != "busy") badState.fetch_add(1, std::memory_order_relaxed);
                    if (!g->compareAndSetString("state", "busy", "idle")) badState.fetch_add(1, std::memory_order_relaxed);
                }
                // the snapshots: a String and a tree whose leaves agree with each other
                if ((r & 63) == 0) {
                    std::string snap = std::to_string(w) + " " + std::to_string(r);
                    g->setString("snapshot", snap);
                    auto t = DataTree::init();
                    t->setInt("tick", r); t->setInt("check", r * 3 + w);
                    t->setInt("w", w);
                    g->setTree("tree", t.shared());
                }
            }
        });
    }

    std::vector<std::thread> readers;
    for (int rd = 0; rd < kReaders; ++rd) {
        readers.emplace_back([&] {
            auto g = Store::named("game");
            while (!stopReaders.load(std::memory_order_acquire)) {
                long h = g->int_or("hits", 0), q = g->int_or("quota", -1), p = g->int_or("phase", -1);
                if (h < 0 || q < 0 || q > kQuota || (p != 0 && p != 1)) badRead.fetch_add(1, std::memory_order_relaxed);
                std::string st = g->string_or("state", "?");
                if (st != "idle" && st != "busy") badRead.fetch_add(1, std::memory_order_relaxed);
                auto snap = g->string_("snapshot");
                if (!snap || snap->find(' ') == std::string::npos) badRead.fetch_add(1, std::memory_order_relaxed);
                auto t = g->tree_("tree");
                if (!t) { badRead.fetch_add(1, std::memory_order_relaxed); }
                else {
                    auto tick = t->at("tick"), check = t->at("check"), tw = t->at("w");
                    long tk = tick && tick->intValue() ? *tick->intValue() : -1;
                    long ck = check && check->intValue() ? *check->intValue() : -1;
                    long ww = tw && tw->intValue() ? *tw->intValue() : 0;
                    // the leaves of ONE tree must agree: a torn tree would fail this
                    if (tk < 0 || ck != tk * 3 + ww) badRead.fetch_add(1, std::memory_order_relaxed);
                    // the copy is the reader's own: writing it disturbs nothing
                    t->setInt("tick", -5);
                }
                if (!g->has("quota") || g->count() < 4 || g->keys().size() < 4) badRead.fetch_add(1, std::memory_order_relaxed);
                reads.fetch_add(1, std::memory_order_relaxed);
            }
        });
    }

    for (auto& w : writers) w.join();
    stopReaders.store(true, std::memory_order_release);
    for (auto& r : readers) r.join();

    auto g = Store::named("game");
    const long expectHits = static_cast<long>(kWriters) * kRounds;

    bool ok = true;
    auto check = [&](const char* what, bool cond) {
        if (!cond) { std::printf("FAIL  %s\n", what); ok = false; }
    };
    check("counter conservation: no lost add:by: under contention", g->int_or("hits", -1) == expectHits);
    check("quota: successful takes == the initial quota", takes.load() == kQuota);
    check("quota: ends at exactly 0", g->int_or("quota", -1) == 0);
    check("claim: never two simultaneous winners (compareAndSet:from:to: is a real CAS)", badClaim.load() == 0);
    check("claim: the race was exercised", claimWins.load() > 0);
    check("setIfAbsent:to:: exactly one winner per key", firstWins.load() == kRounds);
    check("state: the String cycle never tore", badState.load() == 0 && toBusy.load() > 0);
    check("readers: every read well formed (typed, or:, has:, count, keys, a consistent tree copy)", badRead.load() == 0);
    check("readers: ran", reads.load() > 0);
    check("the readers' writes to their tree copies never reached the Store",
          [&] { auto t = g->tree_("tree"); auto tk = t ? t->at("tick") : nullptr; return tk && tk->intValue() && *tk->intValue() >= 0; }());
    std::printf("%s  store tsan: hits=%ld takes=%ld claims=%ld firsts=%ld busy=%ld reads=%ld\n",
                ok ? "PASS" : "FAIL", g->int_or("hits", -1), takes.load(), claimWins.load(), firstWins.load(), toBusy.load(), reads.load());
    return ok ? 0 : 1;
}
