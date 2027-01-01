// test_observe_trace_tsan.cpp — Yeet.Foundation.Observe tracing under ThreadSanitizer
// (phase 1.5): 4 span-making threads, 1 drainer, and spans that end on a thread other than
// the one that started them.
// ============================================================================
// Guards data-race freedom and the bookkeeping of the tracer and the per-thread parent rule:
//   • four worker threads each take `Tracer::shared()` and, for many rounds, start a root
//     span, a child and a grandchild (the in-thread parent rule), give them attributes, and
//     end them — checking on the spot that each child's parent is the span opened before it;
//   • every eighth round a worker hands its root's `traceparent` STRING to a helper thread,
//     which starts a child from it there (context passed by hand) and ends it;
//   • every sixteenth round a worker hands a still-open span to a helper thread that ENDS it
//     there — the one cross-thread write a span's open flag sees — then checks its own thread
//     no longer treats that span as a parent;
//   • a drainer thread takes the finished spans out the whole time (drain / otlpJSON), and
//     reads the tracer's counters.
// CHECKS that only hold if nothing was lost, duplicated or mis-parented:
//   - started == drained + dropped                       (every span accounted for exactly once)
//   - every drained span id is distinct, and every span ends at or after it starts
//   - every parent mismatch counter is 0
//   - every span made from a handed-over context is in the trace it was handed
// Under TSan a data race aborts the process (nonzero); a failed check exits 1; PASS 0.
//
//   g++ -std=c++17 -fsanitize=thread -g -O1 -I../../../Yeet.Core/extern -I../../extern \
//       test_observe_trace_tsan.cpp ../../extern/yeet_foundation_observe.cpp \
//       ../../../Yeet.Core/extern/yeet_core.cpp -lpthread -o test_observe_trace_tsan
//   setarch -R ./test_observe_trace_tsan

#include "yeet_foundation_observe.h"

#include <atomic>
#include <cstdio>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_set>
#include <vector>

using namespace ::Yeet::Foundation::Observe;

int main() {
    const int kWorkers = 4;
    const int kRounds  = 3000;

    Tracer::resetShared();
    Tracer::shared()->setBufferLimit(2000);      // small enough that the drainer and the limit both matter
    Tracer::shared()->setServiceName("tsan");

    std::atomic<int>  arrived{0};
    std::atomic<bool> stopDrainer{false};
    std::atomic<long> badParent{0}, badTrace{0}, badStale{0}, drainedCount{0}, badTimes{0}, badJson{0};
    std::mutex idsMu;
    std::unordered_set<uint64_t> ids;
    std::atomic<long> duplicateIds{0};

    auto take = [&](const std::vector<SpanRecord>& spans) {
        std::lock_guard<std::mutex> lk(idsMu);
        for (const auto& s : spans) {
            if (!ids.insert(s.span_id).second) duplicateIds.fetch_add(1, std::memory_order_relaxed);
            if (s.end_ns < s.start_ns || s.span_id == 0) badTimes.fetch_add(1, std::memory_order_relaxed);
        }
        drainedCount.fetch_add(static_cast<long>(spans.size()), std::memory_order_relaxed);
    };

    std::thread drainer([&] {
        auto t = Tracer::shared();
        int pass = 0;
        while (!stopDrainer.load(std::memory_order_acquire)) {
            if ((++pass & 3) == 0) {
                // the Yeet-facing form: it drains too, so count what it took by its span entries
                const std::string j = t->otlpJSON();
                if (j.compare(0, 18, "{\"resourceSpans\":[") != 0 || j.back() != '}') badJson.fetch_add(1, std::memory_order_relaxed);
                long n = 0;
                for (size_t at = j.find("\"spanId\":\""); at != std::string::npos; at = j.find("\"spanId\":\"", at + 1)) ++n;
                drainedCount.fetch_add(n, std::memory_order_relaxed);
            } else {
                take(t->drain());
            }
            (void)t->get_finished(); (void)t->get_dropped(); (void)t->get_started(); (void)t->get_serviceName();
            std::this_thread::yield();
        }
    });

    std::vector<std::thread> workers;
    for (int w = 0; w < kWorkers; ++w) {
        workers.emplace_back([&, w] {
            auto t = Tracer::shared();
            arrived.fetch_add(1, std::memory_order_acq_rel);
            while (arrived.load(std::memory_order_acquire) < kWorkers) std::this_thread::yield();
            for (int r = 0; r < kRounds; ++r) {
                auto root = t->start("request").shared();
                root->int_("w", w);
                auto child = t->start("db").shared();
                if (child->get_parentSpanId() != root->get_spanId() || child->get_traceId() != root->get_traceId())
                    badParent.fetch_add(1, std::memory_order_relaxed);
                auto grand = t->start("row").shared();
                if (grand->get_parentSpanId() != child->get_spanId()) badParent.fetch_add(1, std::memory_order_relaxed);
                grand->str("k", "v");
                grand->end();
                child->end();

                if ((r & 7) == 0) {                                   // context passed by hand
                    const std::string ctx = root->get_traceparent();
                    const std::string trace = root->get_traceId();
                    const std::string parent = root->get_spanId();
                    std::thread([&, ctx, trace, parent] {
                        auto there = Tracer::shared()->startFrom("handoff", ctx);
                        if (there->get_traceId() != trace || there->get_parentSpanId() != parent)
                            badTrace.fetch_add(1, std::memory_order_relaxed);
                        there->end();
                    }).join();
                }
                if ((r & 15) == 0) {                                  // a span ended on another thread
                    auto away = t->start("ended elsewhere").shared();
                    std::thread([away] { away->end(); }).join();
                    if (t->currentTraceparent() != root->get_traceparent()) badStale.fetch_add(1, std::memory_order_relaxed);
                }
                root->end();
                if (!t->currentTraceparent().empty()) badStale.fetch_add(1, std::memory_order_relaxed);
            }
        });
    }

    for (auto& t : workers) t.join();
    stopDrainer.store(true, std::memory_order_release);
    drainer.join();
    take(Tracer::shared()->drain());             // whatever finished after the drainer's last pass

    auto t = Tracer::shared();
    int failures = 0;
    auto check = [&](bool ok, const char* what, long got, long want) {
        if (!ok) { std::fprintf(stderr, "FAIL: %s (got %ld, want %ld)\n", what, got, want); ++failures; }
    };
    const long started = static_cast<long>(t->get_started());
    const long dropped = static_cast<long>(t->get_dropped());
    const long perRound = 3;
    const long handoffs = static_cast<long>(kWorkers) * ((kRounds + 7) / 8);
    const long elsewhere = static_cast<long>(kWorkers) * ((kRounds + 15) / 16);
    const long expectStarted = static_cast<long>(kWorkers) * kRounds * perRound + handoffs + elsewhere;
    check(started == expectStarted, "the started count is off", started, expectStarted);
    check(drainedCount.load() + dropped == started, "a span was lost or counted twice (drained + dropped != started)",
          drainedCount.load() + dropped, started);
    check(duplicateIds.load() == 0, "two spans share an id", duplicateIds.load(), 0);
    check(badTimes.load() == 0, "a span ended before it started, or has no id", badTimes.load(), 0);
    check(badParent.load() == 0, "a child's parent was not the span opened before it on its thread", badParent.load(), 0);
    check(badTrace.load() == 0, "a span made from a handed-over context left its trace", badTrace.load(), 0);
    check(badStale.load() == 0, "a span that ended was still treated as open", badStale.load(), 0);
    check(badJson.load() == 0, "an OTLP trace request was malformed", badJson.load(), 0);
    check(t->get_finished() == 0, "spans were left in the tracer", static_cast<long>(t->get_finished()), 0);

    Tracer::resetShared();
    if (failures) return 1;
    std::printf("PASS: %ld spans from %d threads (%ld drained, %ld dropped at a buffer of 2000), %ld handed over, %ld ended elsewhere\n",
                started, kWorkers, drainedCount.load(), dropped, handoffs, elsewhere);
    return 0;
}
