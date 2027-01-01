# Yeet.Net.OTLP — a platform module

A wad of native modules only, hosted by the platform (platform modules design v0.1; `Yeet.Hardware.Serial/README.md` describes the shape and the rules). An **optional** module in the Net package, new in observability phase 1. It depends on `Yeet.Net.HTTP` and `Yeet.Foundation.Observe`.

**The network half of observability:** push a meter's metrics to an OpenTelemetry collector as OTLP/JSON over HTTP. `Yeet.Foundation.Observe` records and encodes and does no I/O; this module sends — which keeps the HTTP client, libcurl and the event loop out of every program that does not export.

```yeet
import Yeet.Net.OTLP: OTLPExporter;

OTLPExporter x = [OTLPExporter to:"http://localhost:4318/v1/metrics"];   // exports [Meter shared]
[x setHeader:"Authorization" to:"Bearer …"];
[x start];                      // every 10 seconds, on the exporter's own thread
…
[x stop];                       // one last export, then the thread is gone
```

**Traces too (phase 1.5).** `[x exportTraces:[Tracer shared] to:"http://localhost:4318/v1/traces"]` makes each export also take the tracer's finished spans and post them, after the metrics, with the same headers. An export with no finished spans posts nothing. `spansSent` and `spansDropped` count them.

`[OTLPExporter to:url meter:m]` exports a meter of your choosing. `setIntervalMs:` (default 10000; at most one day) and `setTimeoutMs:` (default 5000; at most ten minutes) tune it. With traces on, a tracer whose buffer is half full is exported early — its spans alone — without waiting for the interval. `flush` exports once, now, on the calling thread, and returns whether the collector accepted — for a test, or just before a short program ends. `running`, `sent`, `failed`, `lastError`, `url` and `intervalMs` are readable at any time.

**The request lanes never wait on the collector.** `start` runs a native worker thread. Once per interval it snapshots the meter's cells (atomic reads — recording carries on meanwhile), encodes, and POSTs with the blocking HTTP client. It touches no Yeet object, so it has no home lane and needs none.

**When the collector is down** the interval's export is dropped: counted in `failed`, described in `lastError`, reported once per outage on stderr. Nothing is queued — the metrics are cumulative, so the next export that succeeds carries every total anyway — and nothing raises. Spans differ in one way: they are not cumulative, so the spans of a failed export are gone (counted in `spansDropped`); they are not put back, because that would let a dead collector grow the tracer's buffer without end.

**Shutting down.** Call `stop` to send the final interval; it may be called from any lane, also while another lane calls `start`. An exporter that is simply let go while running stops its thread without a last export, and cancels a request that is in flight: a destructor that waits on the network is a program that hangs at exit.

Not here yet: a Prometheus scrape endpoint (the platform has no HTTP server; serve `[Meter prometheusText]` from your own) and OTLP for logs.

`yeet test` runs its Yeet suite; `yeet-platform test Yeet.Net.OTLP` runs it and `tests/cpp` (a collector on localhost: the request, its headers and body, the timer, stop's last export, every failure) against the scratch SDK; the TSan lane runs `tests/tsan/test_otlp_tsan.cpp`.
