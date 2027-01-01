// test_homelane_tsan.cpp — the Homelane cross-lane call under ThreadSanitizer (HOMELANE-design §14,
// the  amendment: EVERY cross-lane call, void or not, is queued to the object's home lane
// and WAITED for; a parked lane serves the calls that reach it meanwhile, never its messages).
//
// Part 1 — many callers, one home. One `data`-shaped object (rt::Homed: a home word, a counter, no
// lock of its own) homed on a lane that a pump thread drains. Two reactor lanes each make 200 000
// void calls (rt::yeet_run_on — posted to the home lane, waited for, never touched on the caller),
// four pool threads interleave 2 000 value calls each, and at the end one pool call reads the total.
// The object's state is only ever touched on the pump thread; the hand-offs are Lane's mutex and the
// call slot's. The counterfactual (two lanes calling bump() directly) is the A5 race this closes.
//
// Part 2 — A→B→A across three lanes. Three lanes, each on its own
// thread, each home to one object. A's thread calls B's object; B's method, running on B, calls C's
// object; C's method calls A's object — while A is parked waiting for B. A serves the call (it is a
// call, not a message), the ring closes, every frame returns with the right value. 20 000 rounds,
// plus a backlog of plain messages on A that must NOT run during the park.
//
// Under TSan a data race aborts the process (nonzero); a wrong count exits 1; PASS exits 0.
//
// Build and run as its own step (the gate's "C++ TSan" phase compiles the module's sources in):
//
//   g++ -std=c++17 -fsanitize=thread -g -O1 -I../../extern \
//       test_homelane_tsan.cpp ../../extern/yeet_core.cpp -lpthread -o test_homelane_tsan
//   setarch -R ./test_homelane_tsan

#include "yeet_core.h"

#include <atomic>
#include <chrono>
#include <cstdio>
#include <memory>
#include <thread>
#include <vector>

using Yeet::Core::rt::Lane;
using Yeet::Core::rt::Homed;
using Yeet::Core::rt::yeet_run_on;

namespace {
struct Tally : public Homed {
    long n = 0;                       // plain: reached on the home lane only
    long asks = 0;
    void bump() { ++n; }
    long count() { ++asks; return n; }
};

// a lane with its own pump thread, draining calls and messages as a program's loop does
struct Pumped {
    Lane lane;
    std::atomic<bool> stop{false};
    std::thread thread;
    void start() {
        thread = std::thread([this] {
            lane.bind_current_thread();
            while (!stop.load(std::memory_order_acquire)) {
                if (lane.drain() == 0) std::this_thread::sleep_for(std::chrono::microseconds(20));
            }
            lane.drain();
        });
    }
    void finish() { stop.store(true, std::memory_order_release); thread.join(); }
};

static int part1_many_callers_one_home() {
    constexpr int kCalls = 200000, kSenders = 2, kAskers = 4, kAsks = 2000;
    Pumped home;
    auto tally = std::make_shared<Tally>();
    tally->_yeet_home_lane = &home.lane;
    home.start();

    std::vector<std::thread> threads;
    std::vector<std::unique_ptr<Lane>> reactors;
    for (int s = 0; s < kSenders; s++) {
        reactors.emplace_back(new Lane());
        Lane* mine = reactors.back().get();
        threads.emplace_back([&, mine] {
            mine->bind_current_thread();                       // a bound lane: it waits by parking (pump_until)
            for (int i = 0; i < kCalls; i++)
                yeet_run_on(tally, "bump", "Tally", [](const std::shared_ptr<Tally>& t) { t->bump(); });
        });
    }
    std::atomic<int> bad{0};
    for (int a = 0; a < kAskers; a++) {
        threads.emplace_back([&] {                             // the pool: not a lane, waits on the slot
            long last = -1;
            for (int i = 0; i < kAsks; i++) {
                long v = yeet_run_on(tally, "count", "Tally", [](const std::shared_ptr<Tally>& t) { return t->count(); });
                if (v < last) bad.fetch_add(1);                // the count never goes backwards
                last = v;
            }
        });
    }
    for (auto& t : threads) t.join();

    long total = -1;
    std::thread final_ask([&] {
        total = yeet_run_on(tally, "count", "Tally", [](const std::shared_ptr<Tally>& t) { return t->count(); });
    });
    final_ask.join();
    home.finish();

    const long want = (long)kCalls * kSenders;
    const long asks_want = (long)kAskers * kAsks + 1;
    if (total != want || tally->asks != asks_want || bad.load() != 0) {
        std::fprintf(stderr, "FAIL part 1: total=%ld (want %ld) asks=%ld (want %ld) backwards=%d\n",
                     total, want, tally->asks, asks_want, bad.load());
        return 1;
    }
    std::printf("PASS part 1: %d senders x %d waited void calls = %ld; %ld value calls answered on the home lane\n",
                kSenders, kCalls, total, tally->asks);
    return 0;
}

struct Node : public Homed {
    long hits = 0;
    std::shared_ptr<Node> next;        // the object this one calls in turn (null closes the ring)
    long ring(long v) {                // every frame runs on ITS home lane; the rest is hops
        ++hits;
        if (!next) return v + 1;
        return yeet_run_on(next, "ring", "Node", [v](const std::shared_ptr<Node>& n) { return n->ring(v + 1); });
    }
};

static int part2_ring_across_three_lanes() {
    constexpr int kRounds = 20000, kBacklog = 1000;
    Pumped a, b, c;
    auto na = std::make_shared<Node>(), nb = std::make_shared<Node>(), nc = std::make_shared<Node>();
    na->_yeet_home_lane = &a.lane; nb->_yeet_home_lane = &b.lane; nc->_yeet_home_lane = &c.lane;
    na->next = nb; nb->next = nc;      // A → B → C → (back to A, below)
    // C calls back to a SECOND object on A so the re-entry is onto a parked lane, not a recursion
    auto na2 = std::make_shared<Node>();
    na2->_yeet_home_lane = &a.lane;
    nc->next = na2;

    std::atomic<long> messages_run{0};
    a.start(); b.start(); c.start();

    // run the rounds FROM A's lane: post the driver to A as one message, so A is the caller and
    // the lane that must serve C's call-back while parked in B's answer
    std::atomic<bool> done{false};
    std::atomic<int> bad{0};
    a.lane.post([&] {
        for (int i = 0; i < kBacklog; i++) a.lane.post([&] { messages_run.fetch_add(1); });   // behind us
        for (int r = 0; r < kRounds; r++) {
            long v = na->ring(0);      // on A: inline; then B, C, A2 by hops; A serves the last one parked
            if (v != 4) bad.fetch_add(1);
            if (messages_run.load() != 0) bad.fetch_add(1);   // the backlog never ran inside a park
        }
        done.store(true, std::memory_order_release);
    });
    while (!done.load(std::memory_order_acquire)) std::this_thread::sleep_for(std::chrono::milliseconds(1));
    a.finish(); b.finish(); c.finish();

    if (bad.load() != 0 || na->hits != kRounds || nb->hits != kRounds || nc->hits != kRounds ||
        na2->hits != kRounds || messages_run.load() != kBacklog) {
        std::fprintf(stderr, "FAIL part 2: bad=%d hits=%ld/%ld/%ld/%ld (want %d) backlog=%ld (want %d)\n",
                     bad.load(), na->hits, nb->hits, nc->hits, na2->hits, kRounds, messages_run.load(), kBacklog);
        return 1;
    }
    std::printf("PASS part 2: %d rounds of A->B->C->A across three lanes; %d queued messages waited for the park to end\n",
                kRounds, kBacklog);
    return 0;
}
}  // namespace

int main() {
    if (int rc = part1_many_callers_one_home()) return rc;
    if (int rc = part2_ring_across_three_lanes()) return rc;
    return 0;
}
