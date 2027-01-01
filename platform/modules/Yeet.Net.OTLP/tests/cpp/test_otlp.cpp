// test_otlp.cpp — Yeet.Net.OTLP (observability phase 1): the OTLP/HTTP push against
// a collector that is a socket on localhost. What a real collector would see is pinned here:
// the method, path, content type and headers of the request, and that its body is the
// meter's OTLP/JSON payload; then the timer, stop's last export, and every way an export can
// fail — refused, an error status, a collector that never answers — each dropped, counted and
// never raised.

#include <catch2/catch_all.hpp>
#include "yeet_net_otlp.h"

#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>

#include <atomic>
#include <cstdlib>
#include <limits>
#include <chrono>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

using ::Yeet::Foundation::Observe::Meter;
using ::Yeet::Foundation::Observe::Tracer;
using ::Yeet::Net::OTLP::OTLPExporter;

namespace {

// A one-thread HTTP collector: accepts connections until stopped, records each request, and
// answers with `status`. `hang` makes it accept and then say nothing.
class Collector {
public:
    explicit Collector(int status = 200, bool hang = false) : _status(status), _hang(hang) {
        _lfd = ::socket(AF_INET, SOCK_STREAM, 0);
        int one = 1;
        ::setsockopt(_lfd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
        sockaddr_in addr{};
        addr.sin_family = AF_INET;
        addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        addr.sin_port = 0;                                   // any free port
        REQUIRE(::bind(_lfd, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) == 0);
        REQUIRE(::listen(_lfd, 16) == 0);
        socklen_t len = sizeof(addr);
        ::getsockname(_lfd, reinterpret_cast<sockaddr*>(&addr), &len);
        _port = ntohs(addr.sin_port);
        timeval tv{0, 50000};                                // accept wakes up to notice `stop`
        ::setsockopt(_lfd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
        _thread = std::thread([this] { serve(); });
    }
    ~Collector() {
        _stop.store(true);
        if (_thread.joinable()) _thread.join();
        ::close(_lfd);
    }
    std::string url(const std::string& path = "/v1/metrics") const { return "http://127.0.0.1:" + std::to_string(_port) + path; }
    void setStatus(int s) { _status.store(s); }
    size_t count() const { std::lock_guard<std::mutex> lk(_mu); return _requests.size(); }
    std::string request(size_t i) const { std::lock_guard<std::mutex> lk(_mu); return _requests.at(i); }
    bool waitFor(size_t n, int ms = 5000) const {
        for (int waited = 0; waited < ms; waited += 5) {
            if (count() >= n) return true;
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
        return count() >= n;
    }

private:
    void serve() {
        std::vector<int> held;                               // `hang`: keep the connections open, silent
        while (!_stop.load()) {
            int fd = ::accept(_lfd, nullptr, nullptr);
            if (fd < 0) continue;
            if (_hang) { held.push_back(fd); continue; }
            timeval tv{2, 0};
            ::setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
            std::string req;
            char buf[4096];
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
            { std::lock_guard<std::mutex> lk(_mu); _requests.push_back(req); }
            const int status = _status.load();
            const std::string resp = "HTTP/1.1 " + std::to_string(status) + (status == 200 ? " OK" : " Nope") +
                                     "\r\nContent-Type: application/json\r\nContent-Length: 2\r\nConnection: close\r\n\r\n{}";
            (void)!::send(fd, resp.data(), resp.size(), MSG_NOSIGNAL);
            ::close(fd);
        }
        for (int fd : held) ::close(fd);
    }
    int _lfd = -1;
    int _port = 0;
    std::atomic<int> _status;
    bool _hang;
    std::atomic<bool> _stop{false};
    mutable std::mutex _mu;
    std::vector<std::string> _requests;
    std::thread _thread;
};

std::string body_of(const std::string& request) {
    const size_t head = request.find("\r\n\r\n");
    return head == std::string::npos ? std::string() : request.substr(head + 4);
}

// A port nothing listens on: bind one, read its number, close it.
std::string dead_url() {
    int fd = ::socket(AF_INET, SOCK_STREAM, 0);
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    ::bind(fd, reinterpret_cast<sockaddr*>(&addr), sizeof(addr));
    socklen_t len = sizeof(addr);
    ::getsockname(fd, reinterpret_cast<sockaddr*>(&addr), &len);
    const int port = ntohs(addr.sin_port);
    ::close(fd);
    return "http://127.0.0.1:" + std::to_string(port) + "/v1/metrics";
}

struct Quiet {
    Quiet() { OTLPExporter::setStderrWarnings(false); }
    ~Quiet() { OTLPExporter::setStderrWarnings(true); }
};

::Yeet::Core::NonNull<Meter> sample() {
    auto m = Meter::init();
    m->setServiceName("api");
    m->counterLabels("http_requests_total", {"route"})->incByAt(3, {"/login"});
    m->gauge("inflight")->set(2.5);
    m->histogramBuckets("ms", {5, 10})->record(7);
    return m;
}

}  // namespace

TEST_CASE("flush: one POST of the meter's OTLP/JSON to the collector's endpoint", "[otlp]") {
    Collector c;
    auto m = sample();
    auto x = OTLPExporter::toMeter(c.url(), m.shared());
    x->setHeader("Authorization", "Bearer t0ken");
    x->setHeader("X-Tenant", "old");
    x->setHeader("X-Tenant", "acme");                        // set again: replaced
    REQUIRE(x->get_url() == c.url());
    REQUIRE_FALSE(x->get_running());
    REQUIRE(x->get_sent() == 0);
    REQUIRE(c.count() == 0);                                 // nothing is sent until asked

    REQUIRE(x->flush());
    REQUIRE(x->get_sent() == 1);
    REQUIRE(x->get_failed() == 0);
    REQUIRE(x->get_lastError().empty());
    REQUIRE(c.count() == 1);

    const std::string req = c.request(0);
    REQUIRE(req.rfind("POST /v1/metrics HTTP/1.1\r\n", 0) == 0);
    REQUIRE(req.find("Content-Type: application/json\r\n") != std::string::npos);
    REQUIRE(req.find("Authorization: Bearer t0ken\r\n") != std::string::npos);
    REQUIRE(req.find("X-Tenant: acme\r\n") != std::string::npos);
    REQUIRE(req.find("X-Tenant: old") == std::string::npos);

    const std::string body = body_of(req);
    REQUIRE(body.rfind("{\"resourceMetrics\":[{\"resource\":{\"attributes\":[{\"key\":\"service.name\",\"value\":{\"stringValue\":\"api\"}}]}", 0) == 0);
    REQUIRE(body.find("\"name\":\"http_requests_total\",\"sum\":{\"aggregationTemporality\":2,\"isMonotonic\":true") != std::string::npos);
    REQUIRE(body.find("{\"key\":\"route\",\"value\":{\"stringValue\":\"/login\"}}") != std::string::npos);
    REQUIRE(body.find("\"asInt\":\"3\"") != std::string::npos);
    REQUIRE(body.find("\"name\":\"inflight\",\"gauge\"") != std::string::npos);
    REQUIRE(body.find("\"asDouble\":2.5") != std::string::npos);
    REQUIRE(body.find("\"bucketCounts\":[\"0\",\"1\",\"0\"],\"explicitBounds\":[5,10]") != std::string::npos);
    REQUIRE(body.back() == '}');
}

TEST_CASE("each export carries the totals as they stand (cumulative)", "[otlp]") {
    Collector c;
    auto m = Meter::init();
    auto hits = m->counter("hits_total");
    auto x = OTLPExporter::toMeter(c.url(), m.shared());
    hits->incBy(2);
    REQUIRE(x->flush());
    hits->incBy(5);
    REQUIRE(x->flush());
    REQUIRE(body_of(c.request(0)).find("\"asInt\":\"2\"") != std::string::npos);
    REQUIRE(body_of(c.request(1)).find("\"asInt\":\"7\"") != std::string::npos);
}

TEST_CASE("to: exports the shared meter", "[otlp]") {
    Collector c;
    Meter::resetShared();
    Meter::shared()->counter("shared_marker_total")->inc();
    auto x = OTLPExporter::to(c.url());
    REQUIRE(x->flush());
    REQUIRE(body_of(c.request(0)).find("shared_marker_total") != std::string::npos);
    Meter::resetShared();
}

TEST_CASE("start: exports on a timer from its own thread; stop joins it and exports once more", "[otlp][timer]") {
    Collector c;
    auto m = Meter::init();
    auto hits = m->counter("hits_total");
    auto x = OTLPExporter::toMeter(c.url(), m.shared());
    x->setIntervalMs(30);
    REQUIRE(x->get_intervalMs() == 30);
    x->start();
    x->start();                                              // a second start does nothing
    REQUIRE(x->get_running());
    REQUIRE(c.waitFor(3));                                   // three intervals went out with no one asking
    hits->incBy(41);                                         // recorded while the exporter runs
    x->stop();
    REQUIRE_FALSE(x->get_running());
    const size_t after_stop = c.count();
    REQUIRE(body_of(c.request(after_stop - 1)).find("\"asInt\":\"41\"") != std::string::npos);   // stop's last export has it
    REQUIRE(x->get_sent() == static_cast<int64_t>(after_stop));
    std::this_thread::sleep_for(std::chrono::milliseconds(120));
    REQUIRE(c.count() == after_stop);                        // the thread is gone: nothing more arrives
    x->stop();                                               // stopping a stopped exporter does nothing
    REQUIRE(c.count() == after_stop);
    x->start();                                              // … and it can be started again
    REQUIRE(c.waitFor(after_stop + 1));
    x->stop();
}

TEST_CASE("setIntervalMs: a running exporter takes a shorter interval without waiting out the long one", "[otlp][timer]") {
    Collector c;
    auto x = OTLPExporter::toMeter(c.url(), Meter::init().shared());
    x->setIntervalMs(60000);                                 // a minute: nothing would arrive in this test
    x->start();
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
    REQUIRE(c.count() == 0);
    x->setIntervalMs(20);
    REQUIRE(c.waitFor(2));
    x->stop();
    x->setIntervalMs(-5);
    REQUIRE(x->get_intervalMs() == 10);                      // below 10 is treated as 10
}

TEST_CASE("an exporter destroyed while running stops its thread and does not hang", "[otlp][timer]") {
    Collector c;
    const auto t0 = std::chrono::steady_clock::now();
    {
        auto x = OTLPExporter::toMeter(c.url(), Meter::init().shared());
        x->setIntervalMs(60000);
        x->start();
    }                                                        // destructor: join, no last export
    REQUIRE(std::chrono::steady_clock::now() - t0 < std::chrono::seconds(3));
    REQUIRE(c.count() == 0);
}

TEST_CASE("a refused connection is a dropped export: counted, described, never raised", "[otlp][failure]") {
    Quiet q;
    auto x = OTLPExporter::toMeter(dead_url(), sample().shared());
    x->setTimeoutMs(2000);
    bool ok = true;
    REQUIRE_NOTHROW(ok = x->flush());
    REQUIRE_FALSE(ok);
    REQUIRE(x->get_failed() == 1);
    REQUIRE(x->get_sent() == 0);
    REQUIRE_FALSE(x->get_lastError().empty());
    REQUIRE_NOTHROW(x->flush());
    REQUIRE(x->get_failed() == 2);
}

TEST_CASE("an error status is a failed export; the exporter recovers when the collector does", "[otlp][failure]") {
    Quiet q;
    Collector c(503);
    auto m = Meter::init();
    auto hits = m->counter("hits_total");
    auto x = OTLPExporter::toMeter(c.url(), m.shared());
    hits->incBy(4);
    REQUIRE_FALSE(x->flush());
    REQUIRE(x->get_failed() == 1);
    REQUIRE(x->get_lastError().find("503") != std::string::npos);
    hits->incBy(6);
    c.setStatus(200);
    REQUIRE(x->flush());                                     // nothing was queued while it was down …
    REQUIRE(x->get_sent() == 1);
    REQUIRE(body_of(c.request(1)).find("\"asInt\":\"10\"") != std::string::npos);   // … and nothing was lost: totals are cumulative
    REQUIRE(c.count() == 2);
}

TEST_CASE("a collector that never answers costs one timeout, not a hang", "[otlp][failure]") {
    Quiet q;
    Collector c(200, /*hang=*/true);
    auto x = OTLPExporter::toMeter(c.url(), sample().shared());
    x->setTimeoutMs(300);
    const auto t0 = std::chrono::steady_clock::now();
    REQUIRE_FALSE(x->flush());
    const auto took = std::chrono::steady_clock::now() - t0;
    REQUIRE(took >= std::chrono::milliseconds(250));
    REQUIRE(took < std::chrono::seconds(5));
    REQUIRE(x->get_failed() == 1);
}

TEST_CASE("a running exporter survives an outage and counts every failed interval", "[otlp][failure][timer]") {
    Quiet q;
    auto x = OTLPExporter::toMeter(dead_url(), sample().shared());
    x->setIntervalMs(20);
    x->setTimeoutMs(500);
    x->start();
    for (int waited = 0; waited < 5000 && x->get_failed() < 3; waited += 10) std::this_thread::sleep_for(std::chrono::milliseconds(10));
    REQUIRE(x->get_failed() >= 3);
    REQUIRE(x->get_running());                               // it keeps trying
    x->stop();
    REQUIRE_FALSE(x->get_running());
}

TEST_CASE("a header cannot smuggle a second header in", "[otlp]") {
    Collector c;
    auto x = OTLPExporter::toMeter(c.url(), Meter::init().shared());
    x->setHeader("X-A", "one\r\nX-Injected: yes");
    x->setHeader("X-B\r\nX-Also: yes", "two");
    x->setHeader("", "ignored");
    REQUIRE(x->flush());
    const std::string req = c.request(0);
    REQUIRE(req.find("\r\nX-Injected: yes") == std::string::npos);
    REQUIRE(req.find("\r\nX-Also: yes") == std::string::npos);
    REQUIRE(req.find("X-A: oneX-Injected: yes\r\n") != std::string::npos);
}

// ── traces (phase 1.5) ───────────────────────────────────────────────────────────────────

TEST_CASE("exportTraces: finished spans are posted to the traces endpoint, after the metrics", "[otlp][traces]") {
    Collector c;
    auto m = Meter::init();
    auto t = Tracer::init();
    t->setServiceName("api");
    auto x = OTLPExporter::toMeter(c.url("/v1/metrics"), m.shared());
    x->setHeader("Authorization", "Bearer t0ken");
    x->exportTraces(t.shared(), c.url("/v1/traces"));

    REQUIRE(x->flush());
    REQUIRE(c.count() == 1);                                 // no finished spans: only the metrics went out
    REQUIRE(c.request(0).rfind("POST /v1/metrics ", 0) == 0);

    auto root = t->start("GET /login");
    auto db = t->start("db");
    db->int_("rows", 3);
    db->end();
    root->end();
    auto open = t->start("still running");                   // not finished: not exported
    REQUIRE(x->flush());
    REQUIRE(c.count() == 3);
    REQUIRE(c.request(1).rfind("POST /v1/metrics ", 0) == 0);
    const std::string req = c.request(2);
    REQUIRE(req.rfind("POST /v1/traces HTTP/1.1\r\n", 0) == 0);
    REQUIRE(req.find("Content-Type: application/json\r\n") != std::string::npos);
    REQUIRE(req.find("Authorization: Bearer t0ken\r\n") != std::string::npos);   // the same headers
    const std::string body = body_of(req);
    REQUIRE(body.rfind("{\"resourceSpans\":[{\"resource\":{\"attributes\":[{\"key\":\"service.name\",\"value\":{\"stringValue\":\"api\"}}]}", 0) == 0);
    REQUIRE(body.find("\"spanId\":\"" + db->get_spanId() + "\",\"parentSpanId\":\"" + root->get_spanId() + "\",\"name\":\"db\"") != std::string::npos);
    REQUIRE(body.find("{\"key\":\"rows\",\"value\":{\"intValue\":\"3\"}}") != std::string::npos);
    REQUIRE(body.find("\"name\":\"GET /login\"") != std::string::npos);
    REQUIRE(body.find("still running") == std::string::npos);
    REQUIRE(x->get_spansSent() == 2);
    REQUIRE(x->get_spansDropped() == 0);
    REQUIRE(t->get_finished() == 0);                         // taken out of the tracer

    open->end();
    REQUIRE(x->flush());
    REQUIRE(c.count() == 5);
    REQUIRE(body_of(c.request(4)).find("still running") != std::string::npos);   // each span goes out once
    REQUIRE(x->get_spansSent() == 3);
}

TEST_CASE("spans of a failed export are dropped and counted, never queued; metrics are unaffected", "[otlp][traces][failure]") {
    Quiet q;
    Collector metrics;                                       // the metrics endpoint works …
    auto m = Meter::init();
    auto t = Tracer::init();
    auto x = OTLPExporter::toMeter(metrics.url(), m.shared());
    x->setTimeoutMs(2000);
    x->exportTraces(t.shared(), dead_url());                 // … the traces endpoint does not
    t->start("a")->end();
    t->start("b")->end();
    bool ok = true;
    REQUIRE_NOTHROW(ok = x->flush());
    REQUIRE_FALSE(ok);                                       // not everything was accepted
    REQUIRE(x->get_sent() == 1);                             // the metrics were
    REQUIRE(x->get_failed() == 1);
    REQUIRE(x->get_spansDropped() == 2);
    REQUIRE(x->get_spansSent() == 0);
    REQUIRE_FALSE(x->get_lastError().empty());
    REQUIRE(t->get_finished() == 0);                         // not put back
    REQUIRE(x->flush());                                     // nothing left to send: metrics only, and they succeed
    REQUIRE(x->get_spansDropped() == 2);
}

TEST_CASE("a running exporter ships spans on its timer, and stop sends the last ones", "[otlp][traces][timer]") {
    Collector c;
    auto t = Tracer::init();
    auto x = OTLPExporter::toMeter(c.url("/v1/metrics"), Meter::init().shared());
    x->exportTraces(t.shared(), c.url("/v1/traces"));
    x->setIntervalMs(20);
    x->start();
    t->start("first")->end();
    for (int waited = 0; waited < 5000 && x->get_spansSent() < 1; waited += 5) std::this_thread::sleep_for(std::chrono::milliseconds(5));
    REQUIRE(x->get_spansSent() == 1);
    t->start("last")->end();
    x->stop();                                               // the last export takes it
    REQUIRE(x->get_spansSent() == 2);
    bool sawLast = false;
    for (size_t i = 0; i < c.count(); ++i) sawLast = sawLast || body_of(c.request(i)).find("\"name\":\"last\"") != std::string::npos;
    REQUIRE(sawLast);
}

// ── ─────────────────────────────────────────────────────────────────────

// O4: the interval was added to a steady_clock time point unclamped; past ~9.2e12 ms the sum
// overflowed, the deadline lay in the past, and the worker exported in a tight loop.
TEST_CASE("a very large interval is a long wait, not a busy loop", "[otlp][timer][audit20261216]") {
    Collector c;
    auto x = OTLPExporter::toMeter(c.url(), sample().shared());
    x->setIntervalMs(std::numeric_limits<int64_t>::max());
    REQUIRE(x->get_intervalMs() == 24LL * 60 * 60 * 1000);       // one day
    x->start();
    std::this_thread::sleep_for(std::chrono::milliseconds(300));
    REQUIRE(c.count() == 0);                                     // nothing exported while it waits
    x->stop();
    REQUIRE(c.count() == 1);                                     // stop's own last export
}

// O3: stop set one shared flag that a start on another lane could clear before the worker
// woke; the worker then never stopped and stop sat in join.
TEST_CASE("stop returns while another thread keeps calling start", "[otlp][timer][audit20261216]") {
    Quiet q;
    Collector c;
    auto x = OTLPExporter::toMeter(c.url(), sample().shared());
    x->setIntervalMs(60000);
    std::atomic<bool> done{false};
    std::atomic<int> rounds{0};
    std::thread starter([&] {
        while (!done.load()) { x->start(); std::this_thread::sleep_for(std::chrono::microseconds(20)); }
    });
    std::thread stopper([&] {
        for (int i = 0; i < 40; ++i) {
            x->start();
            std::this_thread::sleep_for(std::chrono::microseconds(300));
            x->stop();
            rounds.fetch_add(1);
        }
        done.store(true);
    });
    for (int waited = 0; waited < 30000 && !done.load(); waited += 10) std::this_thread::sleep_for(std::chrono::milliseconds(10));
    const bool finished = done.load();
    if (!finished) { done.store(true); std::_Exit(3); }          // a hung stop cannot be joined: fail the run outright
    starter.join();
    stopper.join();
    x->stop();
    REQUIRE(finished);
    REQUIRE(rounds.load() == 40);
    REQUIRE_FALSE(x->get_running());
}

// O5: the destructor joined a worker that was inside a request to a collector that never
// answers — two timeouts (metrics, then traces) on whoever let go of the exporter.
TEST_CASE("letting go of a running exporter does not wait out a silent collector", "[otlp][timer][failure][audit20261216]") {
    Quiet q;
    Collector c(200, /*hang=*/true);
    auto t = Tracer::init();
    t->start("s")->end();
    const auto t0 = std::chrono::steady_clock::now();
    {
        auto x = OTLPExporter::toMeter(c.url(), sample().shared());
        x->exportTraces(t.shared(), c.url("/v1/traces"));
        x->setTimeoutMs(8000);
        x->setIntervalMs(10);
        x->start();
        std::this_thread::sleep_for(std::chrono::milliseconds(200));   // the worker is inside a request by now
    }
    const auto took = std::chrono::steady_clock::now() - t0;
    REQUIRE(took < std::chrono::seconds(4));                     // not 8 s, and not 16
}

// O6: once per interval capped a program at limit/interval spans a second; a tracer whose
// buffer is half full is now exported without waiting for the interval.
TEST_CASE("a filling span buffer is exported before the interval is up", "[otlp][traces][timer][audit20261216]") {
    Collector c;
    auto t = Tracer::init();
    t->setBufferLimit(8);
    auto x = OTLPExporter::toMeter(c.url(), sample().shared());
    x->exportTraces(t.shared(), c.url("/v1/traces"));
    x->setIntervalMs(60000);                                     // far longer than the test
    x->start();
    for (int i = 0; i < 4; ++i) t->start("s")->end();            // half of 8
    REQUIRE(c.waitFor(1, 3000));
    for (int waited = 0; waited < 2000 && x->get_spansSent() < 4; waited += 5) std::this_thread::sleep_for(std::chrono::milliseconds(5));
    REQUIRE(x->get_spansSent() == 4);
    REQUIRE(t->get_dropped() == 0);
    REQUIRE(c.request(0).rfind("POST /v1/traces", 0) == 0);      // the spans alone: the metrics wait for the interval
    x->stop();
}
