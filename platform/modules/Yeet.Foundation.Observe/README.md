# Yeet.Foundation.Observe — a platform module (compulsory (Foundation))

A wad of native modules only, hosted by the platform (platform modules design v0.1). Yeet.Foundation.Observe is a Foundation module: part of the compulsory set (Core + Foundation, §7.4), always installed. New in observability phase 1; tracing added in phase 1.5 the same day. It depends on Core only.

**What a running program needs to be understood from the outside**, as data rather than prose: structured events, metrics, and traces.

```yeet
import Yeet.Foundation.Observe: LogEvent, Meter, MetricCounter, MetricGauge, MetricHistogram;   // and Tracer, TraceSpan (below)
import Yeet.Foundation.Logging: Logger, LogLevel;

// An event: a name and typed fields, written as ONE JSON object.
LogEvent ev = [LogEvent named:"auth_fail"];
[ev str:"user" is:userId];
[ev int:"status" is:500];
[ev float:"latency_ms" is:88.2];
[log emit:ev level:LogLevel.Warn];
// {"ts":"5T22:27:35.605868734Z","time_unix_nano":"1797373655605868734","level":"WARN",
//  "logger":"api","event":"auth_fail","user":"u1","status":500,"latency_ms":88.2}

// Metrics: numbers that accumulate while the program runs.
Meter m = [Meter shared];                                    // process-wide; [Meter init] is a private one
MetricCounter reqs = [m counter:"http_requests_total" labels:@["route", "method"]];
[reqs incBy:1 at:@["/login", "POST"]];
MetricGauge inflight = [m gauge:"inflight_requests"];
[inflight set:3.0];
MetricHistogram lat = [m histogram:"request_ms" buckets:@[5.0, 10.0, 25.0, 50.0, 100.0]];
[lat record:88.2];

String text = [m prometheusText];                            // the Prometheus text exposition format
String otlp = [m otlpJSON];                                  // an OpenTelemetry OTLP/JSON metrics request
```

**The hot path.** `Meter`, `MetricCounter`, `MetricGauge` and `MetricHistogram` are `service` types: any lane calls them directly, with no hop. Each instrument owns its cells — a counter or a histogram bucket is a `std::atomic<int64_t>`, a gauge a `std::atomic<double>` — so a recording is an atomic add with no lock. (Not the `Store`: that is one mutex around a string-keyed map, the wrong shape for a number every lane bumps on every request.) Asking a meter for an instrument by name does take a lock, so keep the instrument you are given.

**Labels.** An instrument declares its label *keys*; each recording supplies the *values*, one per key, in the same order. Each distinct value set is a series with its own cells, found through the instrument's own lock-free table. `[reqs labelled:@["/login", "POST"]]` resolves a value set once and returns an instrument bound to that series — one atomic add per recording and no lookup, the form for a hot loop.

**The label limit.** One instrument holds at most 2,000 series (`setLabelLimit:` changes it for instruments created afterwards). A label should have few distinct values — a route, a status — not a user id: an unbounded label is how a metrics library exhausts a server's memory.

**It never raises.** Observability must not take down the program it observes. The wrong number of label values, a series past the label limit, a negative counter increment, a NaN (or an add that would make one: +Inf then -Inf), an infinite value given to a histogram, an increment past the largest value a counter holds (it stays there), a name reused as a different kind of instrument: each is **dropped**, counted in `m.dropped`, and reported once on stderr; `m.lastWarning` describes the most recent *kind* of drop (a reason already reported for an instrument is only counted after that — the path past the label limit is one atomic add). A dropped registration returns an instrument that records nothing.

**What the Prometheus text can carry.** A metric or label name is written with `[a-zA-Z0-9_]` (and `:` in a metric name), so two instruments whose names differ only in another character (`http.requests`, `http_requests`), two label keys that do (`a-b`, `a_b`), a histogram label key `le`, and a name that runs into a histogram's `_bucket` / `_sum` / `_count` series are each one name twice in the exposition. The second declaration is refused — dropped, counted, reported — so `prometheusText` is always a page a scraper accepts. A label value or help text that is not UTF-8 is written with U+FFFD in place of the bad bytes, as `otlpJSON` writes it.

**Details worth knowing.**

- A histogram recording counts toward the first bucket whose upper bound is at least the value; larger than every bound is the overflow bucket. Bucket bounds are Floats — write `@[5.0, 10.0]`, since an `Array` of `Int` does not convert. `[m histogram:name]` uses the default ladder 5, 10, 25, 50, 100, 250, 500, 1000, 2500, 5000, 10000 (milliseconds).
- A field of an event set twice keeps its place and takes the later value. A field named like one of the envelope's own keys (`event`; with a logger also `ts`, `time_unix_nano`, `level`, `logger`, `pid`, `tid`) is written as `field.<name>`.
- Every string is escaped, and bytes that are not UTF-8 become U+FFFD, so the output is always one line of valid JSON whatever a field holds.
- Counters export as cumulative monotonic sums. In OTLP JSON a 64-bit integer is a string, as that format requires.

**Describing an instrument.** `[m describe:"request_ms" as:"Time to serve a request" unit:"ms"]` says what an instrument measures: the `# HELP` line in Prometheus text, `description` and `unit` in OTLP. It can come before or after the instrument is created.

## Tracing (phase 1.5)

A span is one timed piece of work; a trace is the tree of spans one request produced.

```yeet
import Yeet.Foundation.Observe: Tracer, TraceSpan;

Tracer t = [Tracer shared];                       // [Tracer init] is a private one
TraceSpan req = [t start:"GET /login"];           // nothing open on this lane: a root, a new trace
TraceSpan db = [t start:"db.query"];              // started while `req` is open: its child
[db int:"rows" is:3];
[db end];
[req setError:"upstream timed out"];              // optional: mark it failed
[req end];
String otlp = [t otlpJSON];                       // the finished spans, as one OTLP/JSON trace request
```

**In one lane the parent is automatic:** it is the span most recently started on that lane and not yet ended. Each lane keeps its own record of open spans, so nothing is passed around.

**Across lanes the context is passed by hand.** The runtime does not carry it yet (that is phase 2). A span's `traceparent` is a `String` — the W3C Trace Context header value, `00-<trace id>-<span id>-01` — so it crosses a lane like any other value:

```yeet
String ctx = req.traceparent;
[coord register:"work" usingInvocation:@with:<ctx> do:{
    TraceSpan s = [[Tracer shared] start:"work" from:ctx];   // a child of `req`, on the pool
    …
    [s end];
    return "";
}];
```

It is also exactly what goes in an HTTP `traceparent` header, so the same two calls continue a trace into, or out of, another process. A `from:` string that is empty or not a traceparent starts a new trace: "no parent" is not an error. A span started on another lane *without* a passed context is a root there.

**Finished spans wait in the tracer**, in a buffer with a limit (4,096; `setBufferLimit:`). `otlpJSON` takes them all out; `Yeet.Net.OTLP`'s exporter does that on its timer (`exportTraces:to:`), and earlier whenever the buffer is half full. When nobody takes them the buffer fills and later spans are dropped and counted in `t.dropped` — never an unbounded queue, never an error — and the first drop each time the buffer fills is reported on stderr. `t.started` and `t.finished` are readable too.

**Which span is the parent.** `start:` takes the span this lane opened last and has not ended. That is right inside one uninterrupted piece of work. On a lane that interleaves several — a reactor lane with two requests in flight — "opened last" is whichever request touched the lane last, not this one's. There, begin each piece of work with `[t startRoot:"GET /login"]` (or `start:from:` when it continues a trace from a header) and give its later spans their parent by hand: `[t start:"db.query" from:req.traceparent]`.

**Sampling.** A `traceparent` ending `-00` says its sender is not recording that trace. `start:from:` keeps that: the span is not exported, and its own `traceparent` ends `-00`. A `traceparent` that arrives from outside your system is input — its sender chooses the trace id your spans are filed under — so at an edge you may prefer `startRoot:`.

**Details worth knowing.**

- A span belongs to the lane that started it. One let go without `end` is ended at that moment; one that ends on another thread stops being a parent on its own lane at once.
- Attributes are typed like a `LogEvent`'s fields (`str:is:`, `int:is:`, `float:is:`, `bool:is:`); after `end` they are ignored.
- A span's duration comes from the monotonic clock, so a wall clock stepped mid-span cannot make it end before it starts.
- Every span is recorded: there is no sampling yet. The buffer limit is the only brake.
- Span kind is always `INTERNAL`; span events and links are not modelled.

**Export.** This module produces the payloads and does no I/O. `Yeet.Net.OTLP` — optional, so a program that only counts things links no HTTP client — pushes OTLP to a collector on a timer. For Prometheus, serve `[m prometheusText]` from whatever HTTP endpoint the program has.

`yeet test` runs its Yeet suites (`tests/ObserveTests.yeet`, `tests/TraceTests.yeet`); `yeet-platform test Yeet.Foundation.Observe` runs them and `tests/cpp` against the scratch SDK; the TSan lane runs `tests/tsan/test_observe_tsan.cpp` (4 writers × 2 readers, conservation checked, inserts raced at the label limit) and `tests/tsan/test_observe_trace_tsan.cpp` (4 span-making threads and a drainer; every span accounted for once, contexts handed between threads, spans ended away from home); the gate runs all three.
