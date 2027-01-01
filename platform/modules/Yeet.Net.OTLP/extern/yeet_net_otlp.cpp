// yeet_net_otlp.cpp — Yeet.Net.OTLP implementation: the OTLP/HTTP push.
//
// SPDX-License-Identifier: GPL-3.0-or-later WITH Yeet-Runtime-Library-Exception-1.0
// Part of the Yeet Runtime Library: GPLv3 with the Yeet Runtime Library Exception
// (LICENSE.RUNTIME-EXCEPTION at the repository root). A program built with Yeet may
// include this code and be distributed under terms of its author's choice.
#include "yeet_net_otlp.h"
#include "yeet_net_http.h"

#include <chrono>
#include <cstdio>

namespace Yeet::Net::OTLP {

namespace obs = ::Yeet::Foundation::Observe;

static ::std::atomic<bool> g_stderr_warnings{true};
void OTLPExporter::setStderrWarnings(bool on) noexcept { g_stderr_warnings.store(on, ::std::memory_order_relaxed); }

// A header value or name may not carry a line break: it would start a header of its own.
static ::std::string one_line_(const ::std::string& s) {
    ::std::string out;
    out.reserve(s.size());
    for (char c : s) if (c != '\r' && c != '\n') out += c;
    return out;
}

OTLPExporter::OTLPExporter(::std::string url, ::std::shared_ptr<obs::Meter> meter)
    : _url(::std::move(url)), _meter(meter ? ::std::move(meter) : obs::Meter::shared().shared()) {}

OTLPExporter::~OTLPExporter() {
    // The thread must not outlive the object it runs on. No last export here: a destructor
    // that blocks on the network is a program that hangs at exit. `stop` is the way to
    // flush the final interval.
    //
    // and it must not wait out a request already in flight either. The
    // worker may be inside a POST to a collector that accepted the connection and never
    // answers: joining it used to block whoever let go of the exporter for up to two timeouts
    // (9.9 s measured with the defaults). The request is cancelled through the HTTP client's
    // own CancelToken — the worker's call unwinds as a failed export — and no further request
    // may start, so the join below is short.
    ::std::thread t;
    {
        ::std::lock_guard<::std::mutex> lk(_mu);
        ++_generation;
        _abandon = true;
        if (_in_flight) _in_flight->cancel();
        t = ::std::move(_thread);
    }
    _cv.notify_all();
    // The join carries its reason on its own line (R8): the worker touches no Yeet object and
    // never calls into a lane — it is waiting on _cv, or inside one HTTP request that has just
    // been cancelled — so it cannot be parked on a call into the joiner's lane (Homelane D18).
    if (t.joinable()) t.join();   // @join-ok: the worker makes no call into any lane; it waits on _cv or one cancelled HTTP request
}

::Yeet::Core::NonNull<OTLPExporter> OTLPExporter::to(const ::std::string& url) {
    return ::std::make_shared<OTLPExporter>(url, nullptr);
}
::Yeet::Core::NonNull<OTLPExporter> OTLPExporter::toMeter(const ::std::string& url, ::std::shared_ptr<obs::Meter> meter) {
    return ::std::make_shared<OTLPExporter>(url, ::std::move(meter));
}

// both are clamped above as well as below. The worker adds the interval
// to a steady_clock time point; past about 9.2e12 ms that addition overflows, the deadline
// lands in the past, and the "wait" returned at once — `setIntervalMs:` with a very large
// number, which is how one says "never, I will flush by hand", exported in a tight loop.
static const int64_t kMaxIntervalMs = 24LL * 60 * 60 * 1000;   // one day
static const int64_t kMaxTimeoutMs = 10LL * 60 * 1000;         // ten minutes
// How often a waiting worker looks at the tracer's buffer (see run()).
static const int64_t kSpanPollMs = 250;

void OTLPExporter::setIntervalMs(int64_t ms) {
    { ::std::lock_guard<::std::mutex> lk(_mu); _interval_ms = ms < 10 ? 10 : (ms > kMaxIntervalMs ? kMaxIntervalMs : ms); }
    _cv.notify_all();                              // a waiting worker re-reads the interval
}
void OTLPExporter::setTimeoutMs(int64_t ms) {
    ::std::lock_guard<::std::mutex> lk(_mu);
    _timeout_ms = ms < 1 ? 1 : (ms > kMaxTimeoutMs ? kMaxTimeoutMs : ms);
}
void OTLPExporter::setHeader(const ::std::string& name, const ::std::string& value) {
    const ::std::string n = one_line_(name);
    if (n.empty()) return;
    ::std::lock_guard<::std::mutex> lk(_mu);
    for (auto& h : _headers) if (h.first == n) { h.second = one_line_(value); return; }
    _headers.emplace_back(n, one_line_(value));
}

bool OTLPExporter::get_running() const { ::std::lock_guard<::std::mutex> lk(_mu); return _thread.joinable(); }
int64_t OTLPExporter::get_sent() const { return _sent.load(::std::memory_order_relaxed); }
int64_t OTLPExporter::get_failed() const { return _failed.load(::std::memory_order_relaxed); }
::std::string OTLPExporter::get_lastError() const { ::std::lock_guard<::std::mutex> lk(_mu); return _last_error; }
::std::string OTLPExporter::get_url() const { return _url; }
int64_t OTLPExporter::get_intervalMs() const { ::std::lock_guard<::std::mutex> lk(_mu); return _interval_ms; }

void OTLPExporter::exportTraces(::std::shared_ptr<obs::Tracer> tracer, const ::std::string& url) {
    ::std::lock_guard<::std::mutex> lk(_mu);
    _tracer = ::std::move(tracer);
    _traces_url = url;
}
int64_t OTLPExporter::get_spansSent() const { return _spans_sent.load(::std::memory_order_relaxed); }
int64_t OTLPExporter::get_spansDropped() const { return _spans_dropped.load(::std::memory_order_relaxed); }

::std::string OTLPExporter::post(const ::std::string& url, const ::std::string& body,
                                 const ::std::vector<::std::string>& headers, int64_t timeout_ms) {
    // The request is registered as the one in flight, so the destructor can cancel it; an
    // exporter that has been let go starts no request at all.
    auto token = ::std::make_shared<::Yeet::Net::HTTP::CancelToken>();
    {
        ::std::lock_guard<::std::mutex> lk(_mu);
        if (_abandon) return "the exporter was released";
        _in_flight = token;
    }
    ::std::string outcome;
    try {
        auto opts = ::std::make_shared<::Yeet::Net::HTTP::HTTPOptions>();
        opts->timeoutMs = timeout_ms;
        opts->connectTimeoutMs = timeout_ms;
        opts->stallTimeoutMs = 0;                  // the overall timeout already bounds the attempt
        opts->followRedirects = false;             // a collector endpoint does not redirect; do not carry credentials elsewhere
        opts->cancelToken = token;
        const auto resp = ::Yeet::Net::HTTP::HTTPImpl::request("POST", url, body, headers, opts);
        if (!(resp.status >= 200 && resp.status < 300)) outcome = "the collector answered HTTP " + ::std::to_string(resp.status);
    } catch (const ::std::exception& e) {
        const ::std::string what = e.what();
        outcome = what.empty() ? ::std::string("the export failed") : what;
    } catch (...) {
        outcome = "the export failed";
    }
    {
        ::std::lock_guard<::std::mutex> lk(_mu);
        if (_in_flight == token) _in_flight.reset();
    }
    return outcome;
}

bool OTLPExporter::exportOnce(bool with_metrics) {
    ::std::lock_guard<::std::mutex> one(_export_mu);
    ::std::vector<::std::string> headers{"Content-Type: application/json"};
    int64_t timeout_ms;
    ::std::shared_ptr<obs::Tracer> tracer;
    ::std::string traces_url;
    {
        ::std::lock_guard<::std::mutex> lk(_mu);
        timeout_ms = _timeout_ms;
        for (const auto& h : _headers) headers.push_back(h.first + ": " + h.second);
        tracer = _tracer;
        traces_url = _traces_url;
    }

    bool all_ok = true;
    ::std::string error, failed_url;
    if (with_metrics) {                            // an early export for a filling span buffer sends the spans alone
        ::std::string body;
        try { body = _meter->otlpJSON(); } catch (...) { body.clear(); }
        const ::std::string e = body.empty() ? ::std::string("the metrics could not be encoded") : post(_url, body, headers, timeout_ms);
        if (e.empty()) {
            _sent.fetch_add(1, ::std::memory_order_relaxed);
        } else {
            all_ok = false; error = e; failed_url = _url;
            _failed.fetch_add(1, ::std::memory_order_relaxed);
        }
    }
    if (tracer) {
        // The spans leave the tracer here. If the POST fails they are lost — counted, not
        // put back: putting them back would let a dead collector grow the buffer forever.
        ::std::vector<obs::SpanRecord> spans;
        try { spans = tracer->drain(); } catch (...) {}
        if (!spans.empty()) {
            const int64_t n = static_cast<int64_t>(spans.size());
            ::std::string e;
            try { e = post(traces_url, obs::otlp_traces_json(tracer->get_serviceName(), spans), headers, timeout_ms); }
            catch (...) { e = "the spans could not be encoded"; }
            if (e.empty()) {
                _spans_sent.fetch_add(n, ::std::memory_order_relaxed);
            } else {
                all_ok = false;
                if (error.empty()) { error = e; failed_url = traces_url; }
                _failed.fetch_add(1, ::std::memory_order_relaxed);
                _spans_dropped.fetch_add(n, ::std::memory_order_relaxed);
            }
        }
    }

    if (all_ok) {
        _failing.store(false, ::std::memory_order_relaxed);            // the outage is over: report the next one
        return true;
    }
    bool abandoned = false;
    { ::std::lock_guard<::std::mutex> lk(_mu); _last_error = error; abandoned = _abandon; }
    if (abandoned) return false;                   // cancelled by the destructor: not an outage to report
    if (!_failing.exchange(true, ::std::memory_order_relaxed) && g_stderr_warnings.load(::std::memory_order_relaxed)) {
        ::std::fprintf(stderr, "yeet: observe: cannot export to %s: %s (this interval is dropped; reported once until an export succeeds)\n",
                       one_line_(failed_url).c_str(), one_line_(error).c_str());
    }
    return false;
}

void OTLPExporter::run(uint64_t generation) {
    for (;;) {
        bool spans_only = false;
        {
            ::std::unique_lock<::std::mutex> lk(_mu);
            auto deadline = ::std::chrono::steady_clock::now() + ::std::chrono::milliseconds(_interval_ms);
            int64_t waiting_for = _interval_ms;
            // This worker runs only while it is still the current one (O3).
            while (_generation == generation) {
                // with traces on, the wait is taken in short steps and the
                // tracer's buffer is looked at between them — half full, and it is exported now.
                // Spans are not cumulative: the tracer keeps at most its limit (4,096) between
                // exports and drops what ends after that, so "once per interval" capped a
                // program at limit/interval spans a second (about 410 with the defaults).
                const auto tracer = _tracer;
                auto until = deadline;
                if (tracer) {
                    const auto step = ::std::chrono::steady_clock::now() + ::std::chrono::milliseconds(kSpanPollMs);
                    if (step < until) until = step;
                }
                const bool timed_out = _cv.wait_until(lk, until) == ::std::cv_status::timeout;
                if (_generation != generation) return;
                if (_interval_ms != waiting_for) {               // setIntervalMs: while we waited
                    waiting_for = _interval_ms;
                    deadline = ::std::chrono::steady_clock::now() + ::std::chrono::milliseconds(_interval_ms);
                    continue;
                }
                if (timed_out && ::std::chrono::steady_clock::now() >= deadline) break;
                if (tracer) {
                    lk.unlock();                                 // the tracer has its own lock; never hold ours across it
                    const bool half_full = tracer->get_finished() * 2 >= tracer->bufferLimit();
                    lk.lock();
                    if (_generation != generation) return;
                    if (half_full) { spans_only = true; break; }
                }
            }
            if (_generation != generation) return;
        }
        exportOnce(!spans_only);
    }
}

void OTLPExporter::start() {
    ::std::lock_guard<::std::mutex> lk(_mu);
    if (_thread.joinable() || _abandon) return;
    const uint64_t generation = ++_generation;
    _thread = ::std::thread([this, generation] { run(generation); });
}

void OTLPExporter::stop() {
    ::std::thread t;
    {
        ::std::lock_guard<::std::mutex> lk(_mu);
        if (!_thread.joinable()) return;
        ++_generation;                              // retires that worker, whatever a concurrent start does next
        t = ::std::move(_thread);
    }
    _cv.notify_all();
    t.join();   // @join-ok: as in the destructor — the worker makes no call into any lane; the wait is at most one export (its HTTP timeouts)
    exportOnce();                                   // the last interval
}

bool OTLPExporter::flush() { return exportOnce(); }

}  // namespace Yeet::Net::OTLP
