// test_otlp_tsan.cpp — Yeet.Net.OTLP under ThreadSanitizer (observability phase 1).
// ============================================================================
// The exporter is a `service`: its worker thread exports on a timer while any other thread
// may reconfigure it, flush it, read its counters, or stop it. This harness does all of that
// at once against a collector on localhost:
//   • the worker exports every 10 ms;
//   • two threads call flush in a loop (racing the timer for the one-export-at-a-time lock);
//   • one thread keeps setting headers, the interval and the timeout, and reading every
//     property;
//   • three threads record into the meter being exported throughout;
//   • then the exporter is stopped, restarted and stopped again while the others still run.
// CHECKS that only hold if the bookkeeping is right:
//   - every request the collector received is one the exporter counted as sent, and the
//     reverse (sent == received): no export was double-counted or lost;
//   - no export failed (the collector always answers 200);
//   - every body is a whole OTLP request (never two interleaved);
//   - the last export carries the final counter total.
// Under TSan a data race aborts the process (nonzero); a failed check exits 1; PASS 0.
//
//   g++ -std=c++17 -fsanitize=thread -g -O1 -I<each module's extern> test_otlp_tsan.cpp \
//       <yeet_net_otlp.cpp yeet_net_http.cpp yeet_foundation_eventloop.cpp
//        yeet_foundation_observe.cpp yeet_core.cpp> -lcurl -lpthread -o test_otlp_tsan
//   setarch -R ./test_otlp_tsan

#include "yeet_net_otlp.h"

#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>

#include <atomic>
#include <chrono>
#include <cstdio>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

using ::Yeet::Foundation::Observe::Meter;
using ::Yeet::Net::OTLP::OTLPExporter;

int main() {
    // ── a collector: accept, read one request, answer 200 ──
    int lfd = ::socket(AF_INET, SOCK_STREAM, 0);
    int one = 1;
    ::setsockopt(lfd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    if (::bind(lfd, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) != 0 || ::listen(lfd, 64) != 0) {
        std::fprintf(stderr, "FAIL: cannot listen on localhost\n");
        return 1;
    }
    socklen_t len = sizeof(addr);
    ::getsockname(lfd, reinterpret_cast<sockaddr*>(&addr), &len);
    const std::string url = "http://127.0.0.1:" + std::to_string(ntohs(addr.sin_port)) + "/v1/metrics";
    timeval tv{0, 20000};
    ::setsockopt(lfd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));

    std::atomic<bool> stopCollector{false};
    std::mutex bodiesMu;
    std::vector<std::string> bodies;
    std::thread collector([&] {
        while (!stopCollector.load(std::memory_order_acquire)) {
            int fd = ::accept(lfd, nullptr, nullptr);
            if (fd < 0) continue;
            timeval rtv{2, 0};
            ::setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &rtv, sizeof(rtv));
            std::string req;
            char buf[8192];
            size_t need = std::string::npos;
            for (;;) {
                const ssize_t n = ::recv(fd, buf, sizeof(buf), 0);
                if (n <= 0) break;
                req.append(buf, static_cast<size_t>(n));
                const size_t head = req.find("\r\n\r\n");
                if (head == std::string::npos) continue;
                if (need == std::string::npos) {
                    size_t cl = 0;
                    const size_t at = req.find("Content-Length: ");
                    if (at != std::string::npos && at < head) cl = static_cast<size_t>(std::stoul(req.substr(at + 16)));
                    need = head + 4 + cl;
                }
                if (req.size() >= need) break;
            }
            const size_t head = req.find("\r\n\r\n");
            {
                std::lock_guard<std::mutex> lk(bodiesMu);
                bodies.push_back(head == std::string::npos ? std::string() : req.substr(head + 4));
            }
            static const char resp[] = "HTTP/1.1 200 OK\r\nContent-Length: 2\r\nConnection: close\r\n\r\n{}";
            (void)!::send(fd, resp, sizeof(resp) - 1, MSG_NOSIGNAL);
            ::close(fd);
        }
    });

    // ── the exporter, and everything that can touch it at once ──
    auto meter = Meter::init();
    auto hits = meter->counter("hits_total");
    auto byWorker = meter->counterLabels("by_worker_total", {"w"});
    auto x = OTLPExporter::toMeter(url, meter.shared());
    x->setIntervalMs(10);
    x->setTimeoutMs(5000);
    x->start();

    std::atomic<bool> stopAll{false};
    std::atomic<long> flushOk{0}, flushBad{0};
    std::vector<std::thread> threads;
    for (int f = 0; f < 2; ++f) {
        threads.emplace_back([&] {
            while (!stopAll.load(std::memory_order_acquire)) {
                if (x->flush()) flushOk.fetch_add(1, std::memory_order_relaxed);
                else flushBad.fetch_add(1, std::memory_order_relaxed);
            }
        });
    }
    threads.emplace_back([&] {
        int i = 0;
        while (!stopAll.load(std::memory_order_acquire)) {
            x->setHeader("X-Round", std::to_string(i));
            x->setIntervalMs(10 + (i % 3));
            x->setTimeoutMs(5000 + (i % 7));
            (void)x->get_running(); (void)x->get_sent(); (void)x->get_failed();
            (void)x->get_lastError(); (void)x->get_url(); (void)x->get_intervalMs();
            ++i;
            std::this_thread::yield();
        }
    });
    const int kRecorders = 3;
    const int kRounds = 30000;
    std::vector<std::thread> recorders;
    for (int w = 0; w < kRecorders; ++w) {
        recorders.emplace_back([&, w] {
            auto mine = byWorker->labelled({std::to_string(w)});
            for (int r = 0; r < kRounds; ++r) { hits->inc(); mine->inc(); }
        });
    }

    std::this_thread::sleep_for(std::chrono::milliseconds(150));
    x->stop();                                    // while flushers and the configurer still run
    x->start();
    for (auto& t : recorders) t.join();
    std::this_thread::sleep_for(std::chrono::milliseconds(60));
    stopAll.store(true, std::memory_order_release);
    for (auto& t : threads) t.join();
    x->stop();                                    // its last export carries the final totals

    stopCollector.store(true, std::memory_order_release);
    collector.join();
    ::close(lfd);

    int failures = 0;
    auto check = [&](bool ok, const char* what, long got, long want) {
        if (!ok) { std::fprintf(stderr, "FAIL: %s (got %ld, want %ld)\n", what, got, want); ++failures; }
    };
    const long sent = static_cast<long>(x->get_sent());
    const long received = static_cast<long>(bodies.size());
    check(sent == received, "exports counted as sent != requests the collector received", sent, received);
    check(x->get_failed() == 0 && flushBad.load() == 0, "an export failed against a collector that always answers",
          static_cast<long>(x->get_failed()) + flushBad.load(), 0);
    check(flushOk.load() > 0, "the flushers never ran", flushOk.load(), 1);
    long malformed = 0;
    for (const auto& b : bodies) {
        if (b.compare(0, 20, "{\"resourceMetrics\":[") != 0 || b.back() != '}' ||
            b.find("{\"resourceMetrics\"", 1) != std::string::npos) ++malformed;
    }
    check(malformed == 0, "a request body was not one whole OTLP request", malformed, 0);
    const std::string want = "\"asInt\":\"" + std::to_string(static_cast<long>(kRecorders) * kRounds) + "\"";
    check(!bodies.empty() && bodies.back().find(want) != std::string::npos,
          "the last export does not carry the final total", 0, static_cast<long>(kRecorders) * kRounds);

    if (failures) return 1;
    std::printf("PASS: %ld exports (%ld by flush) while 3 threads recorded and 1 reconfigured\n", sent, flushOk.load());
    return 0;
}
