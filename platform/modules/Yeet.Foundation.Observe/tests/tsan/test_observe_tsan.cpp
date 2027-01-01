// test_observe_tsan.cpp — Yeet.Foundation.Observe under ThreadSanitizer (observability
// phase 1): 4 writers × 2 readers on one meter, obtained with Meter::shared() from every thread.
// ============================================================================
// Guards data-race freedom and the claim the module makes about its hot path — a recording
// is an atomic add on a cell the instrument owns, with no lock:
//   • four writer threads each take `Meter::shared()` and ASK FOR THE SAME INSTRUMENTS BY NAME
//     (racing the registry), then for many rounds: bump an unlabelled counter, bump a labelled
//     counter across 16 label sets (racing the lock-free table's inserts), bump a series through
//     a `labelled:` bound counter, add to a gauge, record into a labelled histogram, and — on
//     their own thread — build an LogEvent and take its JSON;
//   • half the writers also hammer an instrument whose label limit is 8 with 64 distinct sets,
//     so inserts race AT the limit;
//   • two reader threads take snapshot / prometheusText / otlpJSON throughout, and check every
//     histogram series they see agrees with itself (count == the sum of its buckets);
//   • CONSERVATION checks that only hold if every recording was atomic and no series was lost
//     or created twice:
//       - unlabelled counter == writers × rounds
//       - the 16 labelled series sum to writers × rounds, and there are exactly 16 of them
//       - the bound series == writers × rounds
//       - gauge == writers × rounds                    (no lost compare-exchange add)
//       - histogram count == writers × rounds, sum == the exact total recorded
//       - the limited instrument holds at most its limit, and kept + dropped == attempts
//       - every LogEvent's JSON was well formed.
// Under TSan a data race aborts the process (nonzero); a conservation failure exits 1; PASS 0.
//
//   g++ -std=c++17 -fsanitize=thread -g -O1 -I../../../Yeet.Core/extern -I../../extern \
//       test_observe_tsan.cpp ../../extern/yeet_foundation_observe.cpp \
//       ../../../Yeet.Core/extern/yeet_core.cpp -lpthread -o test_observe_tsan
//   setarch -R ./test_observe_tsan

#include "yeet_foundation_observe.h"

#include <atomic>
#include <cstdio>
#include <string>
#include <thread>
#include <vector>

using namespace ::Yeet::Foundation::Observe;

int main() {
    const int  kWriters = 4;
    const int  kReaders = 2;
    const int  kRounds  = 20000;
    const int  kSets    = 16;
    const int  kLimit   = 8;
    const int  kWide    = 64;

    Meter::resetShared();
    Meter::setStderrWarnings(false);             // the limit test drops on purpose, thousands of times
    {
        auto m = Meter::shared();
        m->setLabelLimit(kLimit);
        (void)m->counterLabels("limited_total", {"id"});   // created while the limit is 8 …
        m->setLabelLimit(2000);                             // … everything after it gets the default
    }

    std::atomic<int>  arrived{0};
    std::atomic<bool> stopReaders{false};
    std::atomic<long> badEvent{0}, badSnapshot{0}, reads{0}, limitedAttempts{0};

    std::vector<std::thread> writers;
    for (int w = 0; w < kWriters; ++w) {
        writers.emplace_back([&, w] {
            auto m = Meter::shared();                                        // by ask, from this thread
            auto hits    = m->counter("hits_total");                         // the same instruments, raced by name
            auto reqs    = m->counterLabels("requests_total", {"route", "method"});
            auto bound   = reqs->labelled({"/bound", "GET"});
            auto load    = m->gauge("load");
            auto lat     = m->histogramBucketsLabels("latency_ms", {1, 2, 4, 8}, {"route"});
            auto limited = m->counterLabels("limited_total", {"id"});
            arrived.fetch_add(1, std::memory_order_acq_rel);
            while (arrived.load(std::memory_order_acquire) < kWriters) std::this_thread::yield();
            for (int r = 0; r < kRounds; ++r) {
                hits->inc();
                reqs->incByAt(1, {"/r" + std::to_string(r % kSets), "POST"});
                bound->inc();
                load->add(1.0);
                lat->recordAt(static_cast<double>(r % 10), {"/r" + std::to_string(r % 4)});
                if ((w & 1) == 0) {
                    limited->incByAt(1, {std::to_string((r + w) % kWide)});
                    limitedAttempts.fetch_add(1, std::memory_order_relaxed);
                }
                if ((r & 255) == 0) {
                    auto ev = LogEvent::named("tick");                          // an LogEvent is its builder's own
                    ev->int_("w", w);
                    ev->int_("r", r);
                    ev->str("note", "line\nbreak");
                    const std::string j = ev->toJSON();
                    const std::string want = "{\"event\":\"tick\",\"w\":" + std::to_string(w) + ",\"r\":" +
                                             std::to_string(r) + ",\"note\":\"line\\nbreak\"}";
                    if (j != want) badEvent.fetch_add(1, std::memory_order_relaxed);
                }
            }
        });
    }

    std::vector<std::thread> readers;
    for (int rd = 0; rd < kReaders; ++rd) {
        readers.emplace_back([&] {
            auto m = Meter::shared();
            while (!stopReaders.load(std::memory_order_acquire)) {
                const Snapshot snap = m->snapshot();
                for (const auto& inst : snap.instruments) {
                    if (inst.kind != InstrumentKind::Histogram) continue;
                    for (const auto& s : inst.series) {
                        int64_t total = 0;
                        for (int64_t b : s.buckets) total += b;
                        if (total != s.count || s.buckets.size() != inst.bounds.size() + 1)
                            badSnapshot.fetch_add(1, std::memory_order_relaxed);
                    }
                }
                const std::string text = m->prometheusText();
                const std::string json = m->otlpJSON();
                if (json.compare(0, 20, "{\"resourceMetrics\":[") != 0 || json.back() != '}')
                    badSnapshot.fetch_add(1, std::memory_order_relaxed);
                (void)text;
                reads.fetch_add(1, std::memory_order_relaxed);
            }
        });
    }

    for (auto& t : writers) t.join();
    stopReaders.store(true, std::memory_order_release);
    for (auto& t : readers) t.join();

    auto m = Meter::shared();
    const long expect = static_cast<long>(kWriters) * kRounds;
    int failures = 0;
    auto check = [&](bool ok, const char* what, long got, long want) {
        if (!ok) { std::fprintf(stderr, "FAIL: %s (got %ld, want %ld)\n", what, got, want); ++failures; }
    };

    const long hits = static_cast<long>(m->counter("hits_total")->value());
    check(hits == expect, "unlabelled counter lost an increment", hits, expect);

    auto reqs = m->counterLabels("requests_total", {"route", "method"});
    long sumSets = 0;
    for (int k = 0; k < kSets; ++k) sumSets += static_cast<long>(reqs->valueAt({"/r" + std::to_string(k), "POST"}));
    check(sumSets == expect, "labelled series do not sum to the recordings", sumSets, expect);
    const long bound = static_cast<long>(reqs->valueAt({"/bound", "GET"}));
    check(bound == expect, "the bound series lost an increment", bound, expect);

    const Snapshot snap = m->snapshot();
    long seriesOfReqs = -1, limitedSeries = -1, limitedKept = 0, latCount = 0;
    double latSum = 0.0;
    for (const auto& inst : snap.instruments) {
        if (inst.name == "requests_total") seriesOfReqs = static_cast<long>(inst.series.size());
        if (inst.name == "limited_total") {
            limitedSeries = static_cast<long>(inst.series.size());
            for (const auto& s : inst.series) limitedKept += static_cast<long>(s.count);
        }
        if (inst.name == "latency_ms") {
            for (const auto& s : inst.series) { latCount += static_cast<long>(s.count); latSum += s.value; }
        }
    }
    check(seriesOfReqs == kSets + 1, "a labelled series was created twice or lost", seriesOfReqs, kSets + 1);

    const double load = m->gauge("load")->value();
    check(load == static_cast<double>(expect), "the gauge lost an add", static_cast<long>(load), expect);

    check(latCount == expect, "the histogram lost a recording", latCount, expect);
    // each writer records r % 10 for r in [0, kRounds): kRounds / 10 full cycles of 0..9 (= 45)
    const long wantSum = static_cast<long>(kWriters) * (kRounds / 10) * 45;
    check(latSum == static_cast<double>(wantSum), "the histogram's sum lost an add", static_cast<long>(latSum), wantSum);

    const long attempts = limitedAttempts.load();
    const long dropped = static_cast<long>(m->get_dropped());
    check(limitedSeries >= 1 && limitedSeries <= kLimit, "the label limit was exceeded", limitedSeries, kLimit);
    check(limitedKept + dropped == attempts, "a recording at the label limit was neither kept nor counted as dropped",
          limitedKept + dropped, attempts);

    check(badEvent.load() == 0, "an LogEvent's JSON was malformed", badEvent.load(), 0);
    check(badSnapshot.load() == 0, "a reader saw a snapshot that disagrees with itself", badSnapshot.load(), 0);
    check(reads.load() > 0, "the readers never ran", reads.load(), 1);

    Meter::setStderrWarnings(true);
    Meter::resetShared();
    if (failures) return 1;
    std::printf("PASS: %d writers x %d rounds, %ld reader passes, %ld series at a limit of %d (%ld dropped)\n",
                kWriters, kRounds, reads.load(), limitedSeries, kLimit, dropped);
    return 0;
}
