// yeet_net_otlp.h — Yeet Standard Library: Yeet.Net.OTLP
// Yeet usage: import Yeet.Net.OTLP: OTLPExporter;
//
// The network half of observability (phase 1): push a Meter's metrics to an OpenTelemetry
// collector. Yeet.Foundation.Observe records and encodes and does no I/O; this module sends.
//
//   OTLPExporter x = [OTLPExporter to:"http://localhost:4318/v1/metrics"];   // [Meter shared]
//   [x setHeader:"Authorization" to:"Bearer …"];
//   [x exportTraces:[Tracer shared] to:"http://localhost:4318/v1/traces"];   // spans too (phase 1.5)
//   [x start];                 // every 10 seconds, on the exporter's own thread
//   …
//   [x stop];                  // one last export, then the thread is gone
//
// THE REQUEST LANES NEVER WAIT ON THE COLLECTOR. `start` runs a native worker thread that,
// once per interval, snapshots the meter's cells (atomic reads; recording carries on
// meanwhile), encodes OTLP/JSON and POSTs it with the blocking HTTP client. It touches no
// Yeet object, so it has no home lane and needs none. `flush` does one export on the
// calling thread and waits for it — for a test, or just before a short program ends.
//
// LETTING GO OF A RUNNING EXPORTER does not wait for the collector: a request in flight is
// cancelled and the thread is gone within about a second. `stop` is the call that lets the
// request finish and then sends the last interval.
//
// WHEN THE COLLECTOR IS DOWN the interval's export is DROPPED: counted in `failed`, described
// in `lastError`, reported once per outage on stderr. Nothing is queued — the metrics are
// cumulative, so the next successful export carries every total anyway — and nothing raises:
// an exporter that could take down the program it observes would be worse than none.
// Spans are different in one respect: they are not cumulative, so the spans of a failed
// export are gone. They are counted in `spansDropped`; they are still never queued without
// bound (the tracer's own buffer limit is the only place spans wait).
//
// SPDX-License-Identifier: GPL-3.0-or-later WITH Yeet-Runtime-Library-Exception-1.0
// Part of the Yeet Runtime Library: GPLv3 with the Yeet Runtime Library Exception
// (LICENSE.RUNTIME-EXCEPTION at the repository root). A program built with Yeet may
// include this code and be distributed under terms of its author's choice.
#pragma once

#include "yeet_core.h"                 // NonNull
#include "yeet_foundation_observe.h"   // Meter
#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <utility>
#include <vector>

// Yeet API breadcrumb macros — defined AFTER the includes (R3 / §5.9): the headers above
// #undef YEET_API at their ends. No-ops in a normal build; the generator compiles with
// -DYEET_GENERATING to turn each into a [[clang::annotate(...)]] it reads from the Clang AST.
// Return nullability (null-safety, Option A): the stub sets "derive_ptr_nullability"; both
// factories return ::Yeet::Core::NonNull<OTLPExporter>, so nothing here is `T?`.
#if defined(YEET_GENERATING)
  #define YEET_API          [[clang::annotate("yeet:api")]]
  #define YEET_API_AS(sel)  [[clang::annotate("yeet:api:as=" sel)]]
#else
  #define YEET_API
  #define YEET_API_AS(sel)
#endif

// yeet_net_http.h declares it; only the .cpp needs the client itself.
namespace Yeet::Net::HTTP {
struct CancelToken;
}  // namespace Yeet::Net::HTTP

namespace Yeet::Net::OTLP {

/// Pushes a Meter's metrics to an OpenTelemetry collector as OTLP/JSON over HTTP, on a timer, from its own thread. A failed export is dropped and counted, never raised and never queued.
/// @lane service
class OTLPExporter {
public:
    OTLPExporter(::std::string url, ::std::shared_ptr<::Yeet::Foundation::Observe::Meter> meter);
    ~OTLPExporter();
    OTLPExporter(const OTLPExporter&) = delete;
    OTLPExporter& operator=(const OTLPExporter&) = delete;

    // ── construction ──
    /// An exporter for the process-wide meter (`[Meter shared]`), posting to `url` — a collector's OTLP/HTTP metrics endpoint, usually `http://host:4318/v1/metrics`. Nothing is sent until `start` or `flush`.
    YEET_API_AS("to:") static ::Yeet::Core::NonNull<OTLPExporter> to(const ::std::string& url);
    /// An exporter for the given meter, posting to `url`.
    YEET_API_AS("to:meter:") static ::Yeet::Core::NonNull<OTLPExporter> toMeter(const ::std::string& url, ::std::shared_ptr<::Yeet::Foundation::Observe::Meter> meter);

    // ── configuration ──
    /// How often to export, in milliseconds (default 10000; values below 10 are treated as 10, values above one day as one day). A running exporter takes the new interval from its next wait. When traces are exported, a tracer whose buffer is half full is exported early, without waiting for the interval.
    YEET_API_AS("setIntervalMs:") void setIntervalMs(int64_t ms);
    /// How long one export may take, in milliseconds, before it is given up as failed (default 5000; values below 1 are treated as 1, values above ten minutes as ten minutes).
    YEET_API_AS("setTimeoutMs:") void setTimeoutMs(int64_t ms);
    /// Send this header with every export — an API key or a tenant id. Setting a name again replaces its value.
    YEET_API_AS("setHeader:to:") void setHeader(const ::std::string& name, const ::std::string& value);
    /// Also export this tracer's finished spans, to `url` — a collector's OTLP/HTTP traces endpoint, usually `http://host:4318/v1/traces`. Each export takes the spans out of the tracer and posts them after the metrics; an export with no finished spans posts nothing. Spans whose export fails are dropped and counted in `spansDropped`: unlike metric totals, a span is not carried by a later export.
    YEET_API_AS("exportTraces:to:") void exportTraces(::std::shared_ptr<::Yeet::Foundation::Observe::Tracer> tracer, const ::std::string& url);

    // ── running ──
    /// Begin exporting on the exporter's own thread, once per interval. Starting a running exporter does nothing.
    YEET_API void start();
    /// Stop the thread, then do one last export on the calling thread so the final interval is not lost. Stopping a stopped exporter does nothing. Returns when the thread is gone. Safe to call from any lane, also while another lane calls `start`.
    /// @blocking
    YEET_API void stop();
    /// Export once, now, on the calling thread, and wait for the collector's answer: true when it accepted everything sent (a 2xx status for the metrics and, when traces are exported and there were spans, for those too). Works whether or not the exporter is running.
    /// @blocking
    YEET_API bool flush();

    // ── inspection ──
    /// Whether the exporter's thread is running.
    YEET_API bool get_running() const;
    /// How many exports the collector has accepted.
    YEET_API int64_t get_sent() const;
    /// How many exports have failed (and were dropped).
    YEET_API int64_t get_failed() const;
    /// What went wrong with the most recent failed export, or "" when none has failed.
    YEET_API ::std::string get_lastError() const;
    /// The collector endpoint this exporter posts to.
    YEET_API ::std::string get_url() const;
    /// The export interval in milliseconds.
    YEET_API int64_t get_intervalMs() const;
    /// How many spans the collector has accepted.
    YEET_API int64_t get_spansSent() const;
    /// How many spans were lost because their export failed.
    YEET_API int64_t get_spansDropped() const;

    // ── C++-side ──
    // Tests: silence the once-per-outage stderr line (failures are still counted).
    static void setStderrWarnings(bool on) noexcept;

private:
    // One snapshot and POST (unless !with_metrics), then the spans if a tracer is set; never throws.
    bool exportOnce(bool with_metrics = true);
    // One POST; "" when the collector accepted, else what went wrong. Never throws.
    ::std::string post(const ::std::string& url, const ::std::string& body,
                       const ::std::vector<::std::string>& headers, int64_t timeout_ms);
    void run(uint64_t generation);   // the worker thread's body

    const ::std::string _url;
    const ::std::shared_ptr<::Yeet::Foundation::Observe::Meter> _meter;

    mutable ::std::mutex _mu;                     // configuration, lastError, the thread handle, the generation
    ::std::condition_variable _cv;
    int64_t _interval_ms = 10000;
    int64_t _timeout_ms = 5000;
    ::std::vector<::std::pair<::std::string, ::std::string>> _headers;
    ::std::string _last_error;
    ::std::shared_ptr<::Yeet::Foundation::Observe::Tracer> _tracer;   // null: metrics only
    ::std::string _traces_url;
    ::std::thread _thread;
    // Which worker is the current one. `start` and `stop` each advance
    // it; a worker runs only while it still equals the value it was started with. One shared
    // `_stopping` flag could be set by `stop` and cleared again by a `start` on another lane
    // before the worker woke — the worker then never saw it, and `stop` waited in `join`
    // for a whole interval, or for ever.
    uint64_t _generation = 0;
    // The request in flight, so the destructor can end it: letting go
    // of an exporter must not wait out a collector that does not answer.
    ::std::shared_ptr<::Yeet::Net::HTTP::CancelToken> _in_flight;
    bool _abandon = false;                        // the destructor has run: no further request may start

    ::std::mutex _export_mu;                      // one export at a time (the timer and a flush never overlap)
    ::std::atomic<bool> _failing{false};          // in an outage: the next failure is not reported again
    ::std::atomic<int64_t> _sent{0};
    ::std::atomic<int64_t> _failed{0};
    ::std::atomic<int64_t> _spans_sent{0};
    ::std::atomic<int64_t> _spans_dropped{0};
};

}  // namespace Yeet::Net::OTLP

// The breadcrumb macros are module-local scaffolding; undefine them so the header leaves no
// unprefixed macro behind (native wad contract R3).
#undef YEET_API
#undef YEET_API_AS
