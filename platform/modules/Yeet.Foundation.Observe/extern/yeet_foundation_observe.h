// yeet_foundation_observe.h — Yeet Standard Library: Yeet.Foundation.Observe
// Yeet usage: import Yeet.Foundation.Observe: LogEvent, Meter, MetricCounter, MetricGauge, MetricHistogram, Tracer, TraceSpan;
//
// Observability: what a running program needs to be understood from the outside. Three
// things, all machine-readable rather than prose (events and metrics here; traces — spans,
// phase 1.5 — further down, at `Tracing`):
//
//   Events   a named record of typed fields, written as ONE JSON object — what a log line
//            becomes when it has to be filtered and aggregated instead of read:
//              LogEvent ev = [LogEvent named:"auth_fail"];
//              [ev str:"user" is:userId];
//              [ev int:"status" is:500];
//              [log emit:ev level:LogLevel.Warn];      // Yeet.Foundation.Logging
//
//   Metrics  numbers that accumulate while the program runs, read out on demand:
//              Meter m = [Meter shared];
//              MetricCounter reqs = [m counter:"http_requests_total" labels:@["route", "method"]];
//              [reqs incBy:1 at:@["/login", "POST"]];
//              MetricGauge inflight = [m gauge:"inflight_requests"];      [inflight set:3.0];
//              MetricHistogram lat = [m histogram:"request_ms"];          [lat record:88.2];
//              String text = [m prometheusText];       // or [m otlpJSON]
//
// THE HOT PATH. A Meter and its instruments are `service` types: any lane calls them
// directly, with no hop. Each instrument OWNS its cells — a counter or a histogram bucket is
// a std::atomic<int64_t>, a gauge a std::atomic<double> — so a recording is an atomic add:
// no lock, and no contention between lanes beyond the cache line. (Not the Store: the Store
// is one mutex around a string-keyed map, which is the wrong shape for a number every lane
// bumps on every request.)
//
// LABELS. An instrument declares an ordered set of label KEYS; each recording supplies the
// VALUES. Each distinct value set is a series with its own cells, found through the
// instrument's own lock-free table. That table has a fixed size — the label limit (2,000
// series per instrument unless setLabelLimit: says otherwise) — because an unbounded label
// (a user id, a URL with an id in it) is how a metrics library eats a server's memory.
// `labelled:` resolves a value set ONCE and returns an instrument bound to that series, so
// a hot loop pays one atomic add and no lookup.
//
// NEVER THROWS, NEVER CRASHES THE PROGRAM IT OBSERVES. A recording with the wrong number of
// label values, a series past the limit, a negative counter increment, a name registered
// twice as different things — or a name or label key the Prometheus text could not tell
// from one already declared: each is DROPPED, counted in `dropped`, and reported once on
// stderr (`lastWarning` holds the text of the most recent kind of drop). A dropped
// registration returns an instrument that records nothing.
//
// EXPORT. This module produces the payloads — `prometheusText` (the Prometheus text
// exposition format) and `otlpJSON` (an OpenTelemetry OTLP/JSON metrics request) — and does
// no I/O. Pushing OTLP to a collector over HTTP is Yeet.Net.OTLP, an optional module, so
// a small program that only counts things links no HTTP client.
//
// SPDX-License-Identifier: GPL-3.0-or-later WITH Yeet-Runtime-Library-Exception-1.0
// Part of the Yeet Runtime Library: GPLv3 with the Yeet Runtime Library Exception
// (LICENSE.RUNTIME-EXCEPTION at the repository root). A program built with Yeet may
// include this code and be distributed under terms of its author's choice.
#pragma once

#include "yeet_core.h"   // NonNull, rt::Homed
#include <atomic>
#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

// Yeet API breadcrumb macros — defined AFTER the includes (R3 / §5.9): yeet_core.h #undefs
// YEET_API at its end. No-ops in a normal build; the generator compiles with
// -DYEET_GENERATING to turn each into a [[clang::annotate(...)]] it reads from the Clang AST.
// Return nullability (null-safety, Option A): the stub sets "derive_ptr_nullability"; every
// factory here returns ::Yeet::Core::NonNull<T> (it always constructs), so nothing is `T?`.
#if defined(YEET_GENERATING)
  #define YEET_API          [[clang::annotate("yeet:api")]]
  #define YEET_API_AS(sel)  [[clang::annotate("yeet:api:as=" sel)]]
#else
  #define YEET_API
  #define YEET_API_AS(sel)
#endif

namespace Yeet::Foundation::Observe {

// ── C++-side helpers (no Yeet surface; Logging and Yeet.Net.OTLP use them) ─────────────
// Nanoseconds since the Unix epoch, from the wall clock (CLOCK_REALTIME).
int64_t epoch_nanos() noexcept;
// "5T22:20:01.123456789Z" for an epoch-nanosecond reading (UTC).
::std::string rfc3339_nanos(int64_t epoch_ns);
// Append `s` as a JSON string literal, quotes included. Control characters are escaped and a
// byte sequence that is not UTF-8 becomes U+FFFD, so the output is always valid JSON.
void append_json_string(::std::string& out, const ::std::string& s);
// Append a JSON number: the shortest text that reads back as `v`. NaN and the infinities,
// which JSON cannot spell, are written as null.
void append_json_double(::std::string& out, double v);

// ── LogEvent ────────────────────────────────────────────────────────────────────────────────

class LogEvent;
using LogEventPtr = ::std::shared_ptr<LogEvent>;

/// A structured event: a name and typed fields, written as one JSON object. Build it, then hand it to a Logger with `emit:level:` or take `toJSON` yourself. Fields keep the order they were set in; setting a key again replaces its value.
/// @lane data
class LogEvent : public ::Yeet::Core::rt::Homed {
public:
    enum class Kind { Str, Int, Float, Bool };
    struct Field {
        ::std::string key;
        Kind kind = Kind::Str;
        ::std::string s;
        int64_t i = 0;
        double f = 0.0;
        bool b = false;
    };

    explicit LogEvent(::std::string name) : _name(::std::move(name)) {}

    /// A new event called `name`, with no fields yet.
    YEET_API_AS("named:") static ::Yeet::Core::NonNull<LogEvent> named(const ::std::string& name);

    /// Set a String field.
    YEET_API_AS("str:is:") void str(const ::std::string& key, const ::std::string& value);
    /// Set an Int field.
    YEET_API_AS("int:is:") void int_(const ::std::string& key, int64_t value);
    /// Set a Float field. A NaN or infinite value is written as null, since JSON has no spelling for it.
    YEET_API_AS("float:is:") void float_(const ::std::string& key, double value);
    /// Set a Bool field.
    YEET_API_AS("bool:is:") void bool_(const ::std::string& key, bool value);

    /// The event's name.
    YEET_API ::std::string get_name() const { return _name; }
    /// The number of fields.
    YEET_API int64_t count() const { return static_cast<int64_t>(_fields.size()); }
    /// True when a field called `key` has been set.
    YEET_API_AS("has:") bool has(const ::std::string& key) const;
    /// The event as one JSON object on one line: `{"event":"<name>", …fields}`. A field whose key is `event` is written as `field.event`.
    YEET_API ::std::string toJSON() const;

    // ── C++-side ──
    const ::std::vector<Field>& fields() const { return _fields; }
    // Append `,"key":value` for every field. A key in `reserved` is written as `field.<key>`,
    // so a field can never overwrite what the envelope around it says.
    void appendFields(::std::string& out, const ::std::vector<::std::string>& reserved) const;

private:
    Field& slot(const ::std::string& key);
    ::std::string _name;
    ::std::vector<Field> _fields;
};

// ── Metrics ──────────────────────────────────────────────────────────────────────────────

namespace detail { struct Instrument; struct Series; struct Diagnostics; }

enum class InstrumentKind { Counter, Gauge, Histogram };

// A point-in-time copy of a meter, for the encoders (and for Yeet.Net.OTLP's exporter).
struct SeriesSnapshot {
    ::std::vector<::std::string> labels;     // one value per key of the instrument
    int64_t count = 0;                       // counter: the total; histogram: the number of recordings
    double value = 0.0;                      // gauge: the reading; histogram: the sum of recordings
    ::std::vector<int64_t> buckets;          // histogram: per-bucket counts (bounds.size() + 1; not cumulative)
};
struct InstrumentSnapshot {
    ::std::string name;
    InstrumentKind kind = InstrumentKind::Counter;
    ::std::vector<::std::string> keys;       // label keys, in declaration order
    ::std::vector<double> bounds;            // histogram: upper bounds, ascending
    ::std::string help;                      // what it measures (describe:as:unit:); "" when unset
    ::std::string unit;                      // its unit ("ms", "By", "1"); "" when unset
    ::std::vector<SeriesSnapshot> series;    // sorted by label values
};
struct Snapshot {
    ::std::string service;                   // the meter's service name ("" when unset)
    int64_t start_ns = 0;                    // when the meter was created (epoch nanoseconds)
    ::std::vector<InstrumentSnapshot> instruments;   // sorted by name
};
// The Prometheus text exposition format for a snapshot. Names are made legal for
// Prometheus (a character outside [a-zA-Z0-9_:] becomes `_`).
::std::string prometheus_text(const Snapshot& snap);
// An OTLP/JSON ExportMetricsServiceRequest for a snapshot, timestamped `now_ns`. Sums are
// cumulative and monotonic; 64-bit integers are strings, as the OTLP JSON mapping requires.
::std::string otlp_json(const Snapshot& snap, int64_t now_ns);

class Meter;
class MetricCounter;
class MetricGauge;
class MetricHistogram;

/// A count that only goes up: requests served, bytes sent, errors seen. Recording is an atomic add, from any lane, with no lock.
/// @lane service
class MetricCounter {
public:
    MetricCounter(::std::shared_ptr<detail::Instrument> inst, detail::Series* bound) : _inst(::std::move(inst)), _bound(bound) {}

    /// Add one. On a counter declared with labels, use `incBy:at:` or a `labelled:` counter instead: a recording without its label values is dropped.
    YEET_API void inc();
    /// Add `n`. A negative `n` is dropped (a counter only goes up) and reported once. A counter that reaches the largest Int stays there; the increment that would pass it is dropped and reported once.
    YEET_API_AS("incBy:") void incBy(int64_t n);
    /// Add `n` to the series with these label values — one per label key, in the order the keys were declared. The wrong number of values, or a new series past the meter's label limit, is dropped and reported once; it never raises.
    YEET_API_AS("incBy:at:") void incByAt(int64_t n, const ::std::vector<::std::string>& values);
    /// This counter bound to one series: the label values are resolved once, and every `inc` / `incBy:` after that is a single atomic add with no lookup. Use it on a hot path. If the values do not fit (wrong count, or past the label limit) the result records nothing.
    YEET_API_AS("labelled:") ::Yeet::Core::NonNull<MetricCounter> labelled(const ::std::vector<::std::string>& values) const;
    /// The current total (of the bound series, or of the unlabelled counter).
    YEET_API int64_t value() const;
    /// The current total of the series with these label values; 0 when there is no such series.
    YEET_API_AS("valueAt:") int64_t valueAt(const ::std::vector<::std::string>& values) const;
    /// The counter's name ("" for a counter that records nothing).
    YEET_API ::std::string get_name() const;

private:
    // Both set at construction and never again: an instrument object is an immutable handle
    // onto cells that are themselves atomics, which is what makes every member callable
    // from any lane.
    const ::std::shared_ptr<detail::Instrument> _inst;   // null: a no-op counter
    detail::Series* const _bound;                        // owned by _inst; null: resolve per call
};

/// A reading that goes up and down: requests in flight, queue depth, a temperature. A Float; setting and adding are atomic, from any lane.
/// @lane service
class MetricGauge {
public:
    MetricGauge(::std::shared_ptr<detail::Instrument> inst, detail::Series* bound) : _inst(::std::move(inst)), _bound(bound) {}

    /// Set the reading. A NaN is dropped and reported once.
    YEET_API_AS("set:") void set(double v);
    /// Set the reading of the series with these label values (one per label key, in declaration order).
    YEET_API_AS("set:at:") void setAt(double v, const ::std::vector<::std::string>& values);
    /// Add `delta` (negative to subtract) to the reading, atomically. An add that would leave NaN (+Inf plus -Inf) is dropped and reported once.
    YEET_API_AS("add:") void add(double delta);
    /// Add `delta` to the reading of the series with these label values.
    YEET_API_AS("add:at:") void addAt(double delta, const ::std::vector<::std::string>& values);
    /// This gauge bound to one series (see MetricCounter `labelled:`).
    YEET_API_AS("labelled:") ::Yeet::Core::NonNull<MetricGauge> labelled(const ::std::vector<::std::string>& values) const;
    /// The current reading.
    YEET_API double value() const;
    /// The current reading of the series with these label values; 0.0 when there is no such series.
    YEET_API_AS("valueAt:") double valueAt(const ::std::vector<::std::string>& values) const;
    /// The gauge's name ("" for a gauge that records nothing).
    YEET_API ::std::string get_name() const;

private:
    const ::std::shared_ptr<detail::Instrument> _inst;
    detail::Series* const _bound;
};

/// A distribution: how long requests took, how large payloads were. Each recording lands in one of a fixed set of buckets (a recording counts toward the first bucket whose upper bound is at least the value; larger than every bound is the overflow bucket), and the count and sum are kept. Recording is atomic adds, from any lane.
/// @lane service
class MetricHistogram {
public:
    MetricHistogram(::std::shared_ptr<detail::Instrument> inst, detail::Series* bound) : _inst(::std::move(inst)), _bound(bound) {}

    /// Record one value. A NaN or an infinite value is dropped and reported once.
    YEET_API_AS("record:") void record(double v);
    /// Record one value in the series with these label values (one per label key, in declaration order).
    YEET_API_AS("record:at:") void recordAt(double v, const ::std::vector<::std::string>& values);
    /// This histogram bound to one series (see MetricCounter `labelled:`).
    YEET_API_AS("labelled:") ::Yeet::Core::NonNull<MetricHistogram> labelled(const ::std::vector<::std::string>& values) const;
    /// The number of recordings so far.
    YEET_API int64_t count() const;
    /// The sum of every recorded value.
    YEET_API double sum() const;
    /// The number of recordings in the series with these label values; 0 when there is no such series.
    YEET_API_AS("countAt:") int64_t countAt(const ::std::vector<::std::string>& values) const;
    /// The bucket upper bounds, ascending. The overflow bucket above the last one is not listed.
    YEET_API ::std::vector<double> bounds() const;
    /// The per-bucket counts: one per bound, then the overflow bucket. Not cumulative.
    YEET_API ::std::vector<int64_t> bucketCounts() const;
    /// The histogram's name ("" for a histogram that records nothing).
    YEET_API ::std::string get_name() const;

private:
    const ::std::shared_ptr<detail::Instrument> _inst;
    detail::Series* const _bound;
};

/// Where instruments are made and read out. `[Meter shared]` is the process-wide meter every part of a program reaches by asking; `[Meter init]` is a private one. Asking for an instrument by a name that already exists returns the SAME instrument, so two places that name `http_requests_total` count into one total. Keep the instrument you get: asking by name takes a lock, recording on it does not.
/// @lane service
class Meter {
public:
    Meter();
    ~Meter();
    Meter(const Meter&) = delete;
    Meter& operator=(const Meter&) = delete;

    // ── construction ──
    /// The process-wide meter: every ask returns the same one.
    YEET_API static ::Yeet::Core::NonNull<Meter> shared();
    /// A new, private meter.
    YEET_API static ::Yeet::Core::NonNull<Meter> init();

    // ── instruments ──
    /// The counter called `name`, with no labels (created on first ask).
    YEET_API_AS("counter:") ::Yeet::Core::NonNull<MetricCounter> counter(const ::std::string& name);
    /// The counter called `name` with these label keys. Asking again must name the same keys in the same order.
    YEET_API_AS("counter:labels:") ::Yeet::Core::NonNull<MetricCounter> counterLabels(const ::std::string& name, const ::std::vector<::std::string>& keys);
    /// The gauge called `name`, with no labels.
    YEET_API_AS("gauge:") ::Yeet::Core::NonNull<MetricGauge> gauge(const ::std::string& name);
    /// The gauge called `name` with these label keys.
    YEET_API_AS("gauge:labels:") ::Yeet::Core::NonNull<MetricGauge> gaugeLabels(const ::std::string& name, const ::std::vector<::std::string>& keys);
    /// The histogram called `name`, with the default buckets (5, 10, 25, 50, 100, 250, 500, 1000, 2500, 5000, 10000 — a millisecond ladder) and no labels.
    YEET_API_AS("histogram:") ::Yeet::Core::NonNull<MetricHistogram> histogram(const ::std::string& name);
    /// The histogram called `name` with these bucket upper bounds (sorted and de-duplicated for you) and no labels. An empty or unusable list falls back to the default buckets, reported once.
    YEET_API_AS("histogram:buckets:") ::Yeet::Core::NonNull<MetricHistogram> histogramBuckets(const ::std::string& name, const ::std::vector<double>& bounds);
    /// The histogram called `name` with the default buckets and these label keys.
    YEET_API_AS("histogram:labels:") ::Yeet::Core::NonNull<MetricHistogram> histogramLabels(const ::std::string& name, const ::std::vector<::std::string>& keys);
    /// The histogram called `name` with these bucket upper bounds and these label keys.
    YEET_API_AS("histogram:buckets:labels:") ::Yeet::Core::NonNull<MetricHistogram> histogramBucketsLabels(const ::std::string& name, const ::std::vector<double>& bounds, const ::std::vector<::std::string>& keys);

    // ── configuration ──
    /// Say what the instrument called `name` measures and in what unit ("ms", "By", "1" for a plain count; "" for none): the `# HELP` line in Prometheus text, `description` and `unit` in OTLP. It may be called before or after the instrument is created; calling it again replaces both.
    YEET_API_AS("describe:as:unit:") void describe(const ::std::string& name, const ::std::string& help, const ::std::string& unit);
    /// Name the service this process is, for exports (`service.name` in OTLP).
    YEET_API_AS("setServiceName:") void setServiceName(const ::std::string& name);
    /// The most series (distinct label value sets) one instrument may hold; the default is 2000. It applies to instruments created AFTER the call. Past the limit a new series is dropped and reported once — an unbounded label is the classic way a metrics library exhausts memory. Values below 1 are treated as 1.
    YEET_API_AS("setLabelLimit:") void setLabelLimit(int64_t limit);

    // ── readout ──
    /// Every instrument in the Prometheus text exposition format.
    YEET_API ::std::string prometheusText() const;
    /// Every instrument as an OpenTelemetry OTLP/JSON metrics request, timestamped now. Post it to a collector's `/v1/metrics` (Yeet.Net.OTLP does that on a timer).
    YEET_API ::std::string otlpJSON() const;
    /// How many recordings and registrations have been dropped (bad label values, past the label limit, a negative counter increment, a name reused as something else).
    YEET_API int64_t get_dropped() const;
    /// The text of the most recent kind of drop, or "" when nothing has been dropped. (A reason an instrument has already reported is only counted when it happens again.)
    YEET_API ::std::string get_lastWarning() const;
    /// The number of instruments.
    YEET_API int64_t get_instrumentCount() const;
    /// The service name set with `setServiceName:` ("" when unset).
    YEET_API ::std::string get_serviceName() const;

    // ── C++-side ──
    Snapshot snapshot() const;
    ::std::string otlpJSONAt(int64_t now_ns) const;
    // Count a drop and report it once per `key` on stderr (when stderr reporting is on).
    void warn(const ::std::string& key, const ::std::string& message) const;
    // Tests: silence the once-per-reason stderr lines (drops are still counted).
    static void setStderrWarnings(bool on) noexcept;
    // Tests: forget the shared meter, so the next `shared()` is a fresh one.
    static void resetShared();

private:
    ::std::shared_ptr<detail::Instrument> obtain(const ::std::string& name, InstrumentKind kind,
                                                 const ::std::vector<::std::string>& keys,
                                                 const ::std::vector<double>* bounds);
    mutable ::std::mutex _mu;                    // registration and readout only — never a recording
    ::std::unordered_map<::std::string, ::std::shared_ptr<detail::Instrument>> _instruments;
    ::std::unordered_map<::std::string, ::std::pair<::std::string, ::std::string>> _described;   // name → (help, unit)
    ::std::string _service;
    int64_t _label_limit = 2000;
    int64_t _start_ns = 0;
    ::std::shared_ptr<detail::Diagnostics> _diag;   // shared with every instrument: they outlive a private meter
};


// ── Tracing (phase 1.5) ──────────────────────────────────────────────────────────────────
//
// A span is one timed piece of work; a trace is the tree of spans one request produced.
//
//   Tracer t = [Tracer shared];
//   TraceSpan req = [t start:"GET /login"];          // a root: a new trace
//   TraceSpan db = [t start:"db.query"];             // started on the same lane while `req`
//   [db int:"rows" is:3];                            //   is open: its child, automatically
//   [db end];
//   [req end];
//
// IN ONE LANE the parent is the span most recently started on that lane and not yet ended —
// each thread keeps its own stack of open spans, so nothing has to be passed around.
// That holds inside ONE uninterrupted piece of work. A lane that interleaves several (a
// reactor lane with two requests in flight) has "the span opened last", which is not "the
// span of this request": there each piece of work begins with `startRoot:` and passes its
// context by hand, as across lanes below.
//
// ACROSS LANES the context is passed BY HAND (phase 1.5; the runtime does not carry it yet).
// A span's `traceparent` is a String — the W3C Trace Context header value,
// `00-<trace id>-<span id>-01` — so it is a value, crosses a lane like any other value, and
// is also exactly what goes in an HTTP `traceparent` header to continue the trace in another
// process:
//
//   String ctx = req.traceparent;
//   [coord register:"work" usingInvocation:@with:<ctx> do:{
//       TraceSpan s = [[Tracer shared] start:"work" from:ctx];      // a child of `req`
//       …
//       [s end];
//       return "";
//   }];
//
// A `from:` string that is empty or not a traceparent starts a new trace: "no parent" is
// not an error.
//
// FINISHED SPANS wait in the tracer, in a buffer with a limit (4,096 unless setBufferLimit:
// says otherwise). `otlpJSON` takes them all out as one OpenTelemetry OTLP/JSON trace
// request; Yeet.Net.OTLP's exporter does that on its timer. When nobody takes them the
// buffer fills and later spans are DROPPED and counted — never an unbounded queue, never
// an error. A span that is let go without `end` is ended at that moment.

// One finished span, as the encoder and an exporter see it.
struct SpanRecord {
    uint64_t trace_hi = 0, trace_lo = 0;     // the 128-bit trace id
    uint64_t span_id = 0;
    uint64_t parent_id = 0;                  // 0: a root span
    ::std::string name;
    int64_t start_ns = 0, end_ns = 0;        // epoch nanoseconds
    ::std::vector<LogEvent::Field> attributes;
    bool error = false;
    ::std::string error_message;
    bool sampled = true;                     // false: its trace is not being recorded (an inbound `-00` context); never exported
};
// An OTLP/JSON ExportTraceServiceRequest for these spans. Ids are lower-case hex; 64-bit
// integers are strings, as the OTLP JSON mapping requires.
::std::string otlp_traces_json(const ::std::string& service, const ::std::vector<SpanRecord>& spans);
// `00-<32 hex>-<16 hex>-<2 hex>` → the ids; false for anything else (or all-zero ids).
bool parse_traceparent(const ::std::string& text, uint64_t& trace_hi, uint64_t& trace_lo, uint64_t& span_id);
// The same, and `sampled`: bit 0 of the trace-flags (01 = the caller is recording this trace).
bool parse_traceparent(const ::std::string& text, uint64_t& trace_hi, uint64_t& trace_lo, uint64_t& span_id, bool& sampled);
::std::string format_traceparent(uint64_t trace_hi, uint64_t trace_lo, uint64_t span_id, bool sampled = true);

class Tracer;
class TraceSpan;

/// One timed piece of work in a trace. Made by a Tracer's `start:`; give it attributes, then `end` it. It belongs to the lane that started it. A span let go without `end` is ended at that moment.
/// @lane data
class TraceSpan : public ::Yeet::Core::rt::Homed {
public:
    TraceSpan(::std::shared_ptr<Tracer> tracer, SpanRecord record, int64_t monotonic_start_ns,
              ::std::shared_ptr<::std::atomic<bool>> open);
    ~TraceSpan();
    TraceSpan(const TraceSpan&) = delete;
    TraceSpan& operator=(const TraceSpan&) = delete;

    /// Set a String attribute. Setting a key again replaces its value; after `end` it does nothing.
    YEET_API_AS("str:is:") void str(const ::std::string& key, const ::std::string& value);
    /// Set an Int attribute.
    YEET_API_AS("int:is:") void int_(const ::std::string& key, int64_t value);
    /// Set a Float attribute.
    YEET_API_AS("float:is:") void float_(const ::std::string& key, double value);
    /// Set a Bool attribute.
    YEET_API_AS("bool:is:") void bool_(const ::std::string& key, bool value);
    /// Mark the span as failed, with a message saying why.
    YEET_API_AS("setError:") void setError(const ::std::string& message);
    /// Finish the span: its end time is taken now and it is handed to its tracer. Ending it again does nothing.
    YEET_API void end();

    /// The span's name.
    YEET_API ::std::string get_name() const { return _rec.name; }
    /// The trace this span belongs to: 32 lower-case hex digits.
    YEET_API ::std::string get_traceId() const;
    /// This span's own id: 16 lower-case hex digits.
    YEET_API ::std::string get_spanId() const;
    /// The parent span's id, or "" for a root span.
    YEET_API ::std::string get_parentSpanId() const;
    /// This span as a W3C `traceparent` value (`00-<trace id>-<span id>-01`): pass it to another lane and start a child there with the tracer's `start:from:`, or send it as an HTTP `traceparent` header.
    YEET_API ::std::string get_traceparent() const;
    /// Whether the span has ended.
    YEET_API bool get_ended() const { return _ended; }

private:
    LogEvent::Field& slot(const ::std::string& key);
    ::std::shared_ptr<Tracer> _tracer;
    SpanRecord _rec;
    int64_t _mono_start = 0;
    bool _ended = false;
    // Shared with this span's entry in its lane's stack of open spans: cleared when the span
    // ends, WHEREVER that happens, so an entry left behind by a span that ended (or was let
    // go) on another thread is never taken for a parent.
    ::std::shared_ptr<::std::atomic<bool>> _open;
};

/// Starts spans and holds the finished ones until they are exported. `[Tracer shared]` is the process-wide tracer; `[Tracer init]` is a private one. Any lane may call it.
/// @lane service
class Tracer : public ::std::enable_shared_from_this<Tracer> {
public:
    Tracer() = default;
    Tracer(const Tracer&) = delete;
    Tracer& operator=(const Tracer&) = delete;

    // ── construction ──
    /// The process-wide tracer: every ask returns the same one.
    YEET_API static ::Yeet::Core::NonNull<Tracer> shared();
    /// A new, private tracer.
    YEET_API static ::Yeet::Core::NonNull<Tracer> init();

    // ── spans ──
    /// Start a span. If this lane has a span of this tracer open, the new one is its child in the same trace; otherwise it is a root span and begins a new trace. It becomes this lane's current span until it ends. This is right inside ONE uninterrupted piece of work. A lane that interleaves several — a reactor lane serving many requests — has "the span opened last", not "the span of this request": there, begin each piece of work with `startRoot:` (or `start:from:` when it continues a trace) and give its later spans their parent with `start:from:`.
    YEET_API_AS("start:") ::Yeet::Core::NonNull<TraceSpan> start(const ::std::string& name);
    /// Start a root span — the first span of a new trace — whatever this lane has open. Use it where a new piece of work begins on a lane that may be in the middle of another: a request handler on a reactor lane, a timer callback, a subscriber. (`start:` there would make the new span a child of whichever unrelated span that lane opened last.)
    YEET_API_AS("startRoot:") ::Yeet::Core::NonNull<TraceSpan> startRoot(const ::std::string& name);
    /// Start a span as the child of the span a `traceparent` value names — one taken from a span on another lane, or from an incoming request's header. An empty string, or one that is not a traceparent, starts a new trace instead. The context's sampling flag is kept: a context ending `-00` (its caller is not recording the trace) gives a span that is not exported and whose own `traceparent` ends `-00`. A `traceparent` from outside your system is input: whoever sends it chooses the trace id your spans are filed under.
    YEET_API_AS("start:from:") ::Yeet::Core::NonNull<TraceSpan> startFrom(const ::std::string& name, const ::std::string& traceparent);
    /// The `traceparent` of this lane's current span of this tracer, or "" when it has none open.
    YEET_API ::std::string currentTraceparent() const;

    // ── configuration ──
    /// Name the service this process is, for exports (`service.name` in OTLP).
    YEET_API_AS("setServiceName:") void setServiceName(const ::std::string& name);
    /// The most finished spans the tracer holds while waiting to be exported (default 4096; values below 1 are treated as 1). Past it, a finishing span is dropped and counted.
    YEET_API_AS("setBufferLimit:") void setBufferLimit(int64_t limit);

    // ── readout ──
    /// Take every finished span out of the tracer, as one OpenTelemetry OTLP/JSON trace request. The spans are gone from the tracer afterwards: post the result to a collector's `/v1/traces` (Yeet.Net.OTLP does that on a timer).
    YEET_API ::std::string otlpJSON();
    /// How many finished spans are waiting to be exported.
    YEET_API int64_t get_finished() const;
    /// How many spans have been dropped because the buffer was full.
    YEET_API int64_t get_dropped() const;
    /// How many spans this tracer has started.
    YEET_API int64_t get_started() const;
    /// The service name set with `setServiceName:` ("" when unset).
    YEET_API ::std::string get_serviceName() const;

    // ── C++-side ──
    void finish(SpanRecord&& record);                 // a span ended: buffer it, or count (and once report) the drop
    int64_t bufferLimit() const;                      // the limit setBufferLimit: set (an exporter drains early at half of it)
    ::std::vector<SpanRecord> drain();                // take every finished span
    void closed(uint64_t span_id) noexcept;           // a span ended on this thread: it is no longer current
    static void resetShared();                        // tests

private:
    ::Yeet::Core::NonNull<TraceSpan> begin(const ::std::string& name, uint64_t trace_hi, uint64_t trace_lo, uint64_t parent_id, bool sampled);
    mutable ::std::mutex _mu;
    ::std::vector<SpanRecord> _finished;
    ::std::string _service;
    int64_t _limit = 4096;
    ::std::atomic<int64_t> _dropped{0};
    ::std::atomic<int64_t> _started{0};
    ::std::atomic<bool> _drop_reported{false};        // the buffer-full line is on stderr; re-armed by drain()
};

}  // namespace Yeet::Foundation::Observe

// The breadcrumb macros are module-local scaffolding; undefine them so the header leaves no
// unprefixed macro behind (native wad contract R3).
#undef YEET_API
#undef YEET_API_AS
