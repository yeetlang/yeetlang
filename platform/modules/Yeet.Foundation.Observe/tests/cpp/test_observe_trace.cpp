// test_observe_trace.cpp — Yeet.Foundation.Observe tracing (phase 1.5): spans, the in-lane
// parent rule, explicit context through a traceparent string, the bounded buffer, and the
// OTLP trace encoding. Also Meter describe:as:unit: (the HELP / description / unit of an
// instrument), which landed with it. The cross-thread proofs are in tests/tsan.

#include <catch2/catch_all.hpp>
#include "yeet_foundation_observe.h"

#include <cmath>
#include <limits>
#include <regex>
#include <set>
#include <thread>

using namespace ::Yeet::Foundation::Observe;

static bool is_hex(const std::string& s, size_t n) {
    return s.size() == n && s.find_first_not_of("0123456789abcdef") == std::string::npos;
}

// ── the traceparent value ────────────────────────────────────────────────────────────────

TEST_CASE("traceparent: formats as the W3C header value and parses back", "[trace][context]") {
    const std::string tp = format_traceparent(0x0af7651916cd43ddULL, 0x8448eb211c80319cULL, 0xb7ad6b7169203331ULL);
    REQUIRE(tp == "00-0af7651916cd43dd8448eb211c80319c-b7ad6b7169203331-01");
    uint64_t hi = 0, lo = 0, id = 0;
    REQUIRE(parse_traceparent(tp, hi, lo, id));
    REQUIRE(hi == 0x0af7651916cd43ddULL);
    REQUIRE(lo == 0x8448eb211c80319cULL);
    REQUIRE(id == 0xb7ad6b7169203331ULL);
    REQUIRE(parse_traceparent("00-0af7651916cd43dd8448eb211c80319c-b7ad6b7169203331-00", hi, lo, id));   // unsampled flag: still a parent
    REQUIRE(format_traceparent(0, 1, 2) == "00-00000000000000000000000000000001-0000000000000002-01");  // ids are zero-padded
}

TEST_CASE("traceparent: anything that is not one is refused, and leaves the outputs alone", "[trace][context]") {
    uint64_t hi = 7, lo = 7, id = 7;
    for (const char* bad : {
             "",
             "garbage",
             "00-0af7651916cd43dd8448eb211c80319c-b7ad6b7169203331",          // no flags
             "00-0af7651916cd43dd8448eb211c80319c-b7ad6b7169203331-01-extra", // too long
             "00-0AF7651916CD43DD8448EB211C80319C-b7ad6b7169203331-01",       // upper case: the header is lower-case
             "00-0af7651916cd43dd8448eb211c80319z-b7ad6b7169203331-01",       // not hex
             "00-00000000000000000000000000000000-b7ad6b7169203331-01",       // an all-zero trace id
             "00-0af7651916cd43dd8448eb211c80319c-0000000000000000-01",       // an all-zero span id
             "ff-0af7651916cd43dd8448eb211c80319c-b7ad6b7169203331-01",       // version ff is forbidden
             "00_0af7651916cd43dd8448eb211c80319c-b7ad6b7169203331-01",       // wrong separator
         }) {
        INFO(bad);
        REQUIRE_FALSE(parse_traceparent(bad, hi, lo, id));
    }
    REQUIRE((hi == 7 && lo == 7 && id == 7));
}

// ── spans in one thread ──────────────────────────────────────────────────────────────────

TEST_CASE("a span started with nothing open is a root; ids are well formed and distinct", "[trace]") {
    auto t = Tracer::init();
    auto a = t->start("a");
    REQUIRE(a->get_name() == "a");
    REQUIRE(is_hex(a->get_traceId(), 32));
    REQUIRE(is_hex(a->get_spanId(), 16));
    REQUIRE(a->get_parentSpanId().empty());
    REQUIRE(a->get_traceparent() == "00-" + a->get_traceId() + "-" + a->get_spanId() + "-01");
    REQUIRE_FALSE(a->get_ended());
    a->end();
    REQUIRE(a->get_ended());
    auto b = t->start("b");                                  // `a` has ended: nothing is open
    REQUIRE(b->get_parentSpanId().empty());
    REQUIRE(b->get_traceId() != a->get_traceId());           // … so this is another trace
    b->end();
    REQUIRE(t->get_started() == 2);
    REQUIRE(t->get_finished() == 2);
}

TEST_CASE("in one thread the parent is the innermost span still open", "[trace][parent]") {
    auto t = Tracer::init();
    REQUIRE(t->currentTraceparent().empty());
    auto root = t->start("request");
    REQUIRE(t->currentTraceparent() == root->get_traceparent());
    auto db = t->start("db");
    REQUIRE(db->get_parentSpanId() == root->get_spanId());
    REQUIRE(db->get_traceId() == root->get_traceId());
    auto row = t->start("row");
    REQUIRE(row->get_parentSpanId() == db->get_spanId());    // three deep
    row->end();
    REQUIRE(t->currentTraceparent() == db->get_traceparent());
    db->end();
    auto cache = t->start("cache");                          // `db` ended: a sibling, not a grandchild
    REQUIRE(cache->get_parentSpanId() == root->get_spanId());
    cache->end();
    root->end();
    REQUIRE(t->currentTraceparent().empty());
}

TEST_CASE("spans ended out of order do not confuse the parent rule", "[trace][parent]") {
    auto t = Tracer::init();
    auto a = t->start("a");
    auto b = t->start("b");
    a->end();                                                // the OUTER one first
    REQUIRE(t->currentTraceparent() == b->get_traceparent());
    auto c = t->start("c");
    REQUIRE(c->get_parentSpanId() == b->get_spanId());
    c->end();
    b->end();
    b->end();                                                // ending twice does nothing
    REQUIRE(t->get_finished() == 3);
    REQUIRE(t->currentTraceparent().empty());
}

TEST_CASE("two tracers keep separate current spans", "[trace][parent]") {
    auto t1 = Tracer::init();
    auto t2 = Tracer::init();
    auto a = t1->start("a");
    auto x = t2->start("x");                                 // open on the same thread, another tracer
    REQUIRE(x->get_parentSpanId().empty());
    auto b = t1->start("b");
    REQUIRE(b->get_parentSpanId() == a->get_spanId());       // not x
    b->end(); x->end(); a->end();
    REQUIRE(t1->get_finished() == 2);
    REQUIRE(t2->get_finished() == 1);
}

TEST_CASE("a span let go without end is ended then, and is no longer current", "[trace][parent]") {
    auto t = Tracer::init();
    {
        auto forgotten = t->start("forgotten");
        forgotten->str("k", "v");
    }                                                        // destroyed un-ended
    REQUIRE(t->get_finished() == 1);
    REQUIRE(t->currentTraceparent().empty());
    auto next = t->start("next");
    REQUIRE(next->get_parentSpanId().empty());               // not a child of the forgotten one
    next->end();
    const auto spans = t->drain();
    REQUIRE(spans.size() == 2);
    REQUIRE(spans[0].name == "forgotten");
    REQUIRE(spans[0].end_ns >= spans[0].start_ns);
}

TEST_CASE("a span ended, or let go, on another thread is no longer a parent where it was started", "[trace][parent]") {
    auto t = Tracer::init();
    auto a = t->start("a").shared();
    std::thread([a] { a->end(); }).join();                   // ended elsewhere
    REQUIRE(t->currentTraceparent().empty());                // this thread no longer counts it as open
    auto b = t->start("b").shared();
    REQUIRE(b->get_parentSpanId().empty());
    auto c = t->start("c").shared();
    REQUIRE(c->get_parentSpanId() == b->get_spanId());
    std::thread([moved = std::move(c)]() mutable { moved.reset(); }).join();   // the last reference dropped elsewhere
    REQUIRE(t->currentTraceparent() == b->get_traceparent());                  // back to `b`, not the dead `c`
    b->end();
    REQUIRE(t->get_finished() == 3);
}

TEST_CASE("Tracer shared is one tracer; init is private", "[trace]") {
    Tracer::resetShared();
    REQUIRE(Tracer::shared().shared() == Tracer::shared().shared());
    REQUIRE(Tracer::init().shared() != Tracer::shared().shared());
    Tracer::resetShared();
}

// ── context passed by hand ───────────────────────────────────────────────────────────────

TEST_CASE("start:from: continues a trace on another thread", "[trace][context]") {
    auto t = Tracer::init();
    auto root = t->start("request");
    const std::string ctx = root->get_traceparent();         // a string: a value, safe to hand over
    std::string childTrace, childParent, grandParent, childSpan, openOnWorker = "unset";
    std::thread worker([&, ctx] {
        openOnWorker = t->currentTraceparent();              // the other thread has nothing open
        auto child = t->startFrom("work", ctx);
        childTrace = child->get_traceId();
        childParent = child->get_parentSpanId();
        childSpan = child->get_spanId();
        auto grand = t->start("step");                       // … and from here on its own stack applies
        grandParent = grand->get_parentSpanId();
        grand->end();
        child->end();
    });
    worker.join();
    REQUIRE(openOnWorker.empty());
    REQUIRE(childTrace == root->get_traceId());
    REQUIRE(childParent == root->get_spanId());
    REQUIRE(grandParent == childSpan);
    REQUIRE(t->currentTraceparent() == root->get_traceparent());   // this thread's stack is untouched
    root->end();
    REQUIRE(t->get_finished() == 3);
}

TEST_CASE("start:from: an empty or malformed context starts a new trace — it never raises", "[trace][context]") {
    auto t = Tracer::init();
    auto open = t->start("open");
    for (const char* bad : {"", "nonsense", "00-00000000000000000000000000000000-0000000000000000-01"}) {
        std::shared_ptr<TraceSpan> s;
        REQUIRE_NOTHROW(s = t->startFrom("x", bad).shared());
        REQUIRE(s->get_parentSpanId().empty());              // a root — NOT a child of `open`
        REQUIRE(s->get_traceId() != open->get_traceId());
        s->end();
    }
    open->end();
}

TEST_CASE("a context from another process continues its trace", "[trace][context]") {
    auto t = Tracer::init();
    auto s = t->startFrom("handler", "00-0af7651916cd43dd8448eb211c80319c-b7ad6b7169203331-01");
    REQUIRE(s->get_traceId() == "0af7651916cd43dd8448eb211c80319c");
    REQUIRE(s->get_parentSpanId() == "b7ad6b7169203331");
    REQUIRE(s->get_spanId() != "b7ad6b7169203331");
    s->end();
}

// ── attributes, errors, timing ───────────────────────────────────────────────────────────

TEST_CASE("attributes are typed, keep their order, replace on repeat, and stop at end", "[trace][attributes]") {
    auto t = Tracer::init();
    auto s = t->start("s");
    s->str("route", "/login");
    s->int_("rows", 3);
    s->float_("ms", 1.5);
    s->bool_("cached", false);
    s->int_("route", 7);                                     // replaces the String, in place
    s->end();
    s->str("late", "ignored");                               // after end: nothing
    s->setError("ignored too");
    const auto spans = t->drain();
    REQUIRE(spans.size() == 1);
    const auto& a = spans[0].attributes;
    REQUIRE(a.size() == 4);
    REQUIRE((a[0].key == "route" && a[0].kind == LogEvent::Kind::Int && a[0].i == 7));
    REQUIRE((a[1].key == "rows" && a[1].i == 3));
    REQUIRE((a[2].key == "ms" && a[2].f == 1.5));
    REQUIRE((a[3].key == "cached" && a[3].kind == LogEvent::Kind::Bool && !a[3].b));
    REQUIRE_FALSE(spans[0].error);
}

TEST_CASE("a span's times: epoch nanoseconds, end never before start", "[trace][time]") {
    auto t = Tracer::init();
    const int64_t before = epoch_nanos();
    auto s = t->start("s");
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
    s->end();
    const auto spans = t->drain();
    REQUIRE(spans[0].start_ns >= before);
    REQUIRE(spans[0].end_ns - spans[0].start_ns >= 4000000);         // at least ~the sleep
    REQUIRE(spans[0].end_ns - spans[0].start_ns < 5000000000LL);
}

// ── the buffer ───────────────────────────────────────────────────────────────────────────

TEST_CASE("finished spans wait in a bounded buffer; past the limit they are dropped and counted", "[trace][buffer]") {
    auto t = Tracer::init();
    t->setBufferLimit(3);
    for (int i = 0; i < 5; ++i) t->start("s" + std::to_string(i))->end();
    REQUIRE(t->get_finished() == 3);
    REQUIRE(t->get_dropped() == 2);
    REQUIRE(t->get_started() == 5);
    auto first = t->drain();
    REQUIRE(first.size() == 3);
    REQUIRE(first[0].name == "s0");                          // the earliest are the ones kept
    REQUIRE(t->get_finished() == 0);
    t->start("after")->end();                                // room again once drained
    REQUIRE(t->get_finished() == 1);
    REQUIRE(t->get_dropped() == 2);
    t->setBufferLimit(0);                                    // below 1 is treated as 1
    t->start("x")->end();
    REQUIRE(t->get_finished() == 1);
    REQUIRE(t->get_dropped() == 3);
}

TEST_CASE("the default buffer holds 4096 spans", "[trace][buffer]") {
    auto t = Tracer::init();
    for (int i = 0; i < 4100; ++i) t->start("s")->end();
    REQUIRE(t->get_finished() == 4096);
    REQUIRE(t->get_dropped() == 4);
}

// ── the OTLP trace request ───────────────────────────────────────────────────────────────

TEST_CASE("otlp_traces_json: an OTLP/JSON trace request, byte for byte", "[trace][otlp]") {
    SpanRecord root;
    root.trace_hi = 0x0af7651916cd43ddULL; root.trace_lo = 0x8448eb211c80319cULL;
    root.span_id = 0xb7ad6b7169203331ULL;
    root.name = "GET /login";
    root.start_ns = 1797373655000000000LL; root.end_ns = 1797373655000250000LL;
    SpanRecord child = root;
    child.span_id = 0x00f067aa0ba902b7ULL; child.parent_id = root.span_id;
    child.name = "db \"query\"";
    child.attributes.resize(5);
    child.attributes[0].key = "table"; child.attributes[0].kind = LogEvent::Kind::Str;   child.attributes[0].s = "users";
    child.attributes[1].key = "rows";  child.attributes[1].kind = LogEvent::Kind::Int;   child.attributes[1].i = 3;
    child.attributes[2].key = "ms";    child.attributes[2].kind = LogEvent::Kind::Float; child.attributes[2].f = 1.5;
    child.attributes[3].key = "hit";   child.attributes[3].kind = LogEvent::Kind::Bool;  child.attributes[3].b = true;
    child.attributes[4].key = "nan";   child.attributes[4].kind = LogEvent::Kind::Float; child.attributes[4].f = std::nan("");
    child.error = true; child.error_message = "timeout\nafter 5s";

    REQUIRE(otlp_traces_json("api", {root, child}) ==
        "{\"resourceSpans\":[{\"resource\":{\"attributes\":[{\"key\":\"service.name\",\"value\":{\"stringValue\":\"api\"}}]},"
        "\"scopeSpans\":[{\"scope\":{\"name\":\"Yeet.Foundation.Observe\"},\"spans\":["
        "{\"traceId\":\"0af7651916cd43dd8448eb211c80319c\",\"spanId\":\"b7ad6b7169203331\",\"name\":\"GET /login\",\"kind\":1,"
        "\"startTimeUnixNano\":\"1797373655000000000\",\"endTimeUnixNano\":\"1797373655000250000\",\"attributes\":[]},"
        "{\"traceId\":\"0af7651916cd43dd8448eb211c80319c\",\"spanId\":\"00f067aa0ba902b7\",\"parentSpanId\":\"b7ad6b7169203331\","
        "\"name\":\"db \\\"query\\\"\",\"kind\":1,"
        "\"startTimeUnixNano\":\"1797373655000000000\",\"endTimeUnixNano\":\"1797373655000250000\",\"attributes\":["
        "{\"key\":\"table\",\"value\":{\"stringValue\":\"users\"}},"
        "{\"key\":\"rows\",\"value\":{\"intValue\":\"3\"}},"
        "{\"key\":\"ms\",\"value\":{\"doubleValue\":1.5}},"
        "{\"key\":\"hit\",\"value\":{\"boolValue\":true}},"
        "{\"key\":\"nan\",\"value\":{\"doubleValue\":\"NaN\"}}],"
        "\"status\":{\"code\":2,\"message\":\"timeout\\nafter 5s\"}}"
        "]}]}]}");
    REQUIRE(otlp_traces_json("", {}) ==
        "{\"resourceSpans\":[{\"resource\":{\"attributes\":[]},\"scopeSpans\":[{\"scope\":{\"name\":\"Yeet.Foundation.Observe\"},\"spans\":[]}]}]}");
}

TEST_CASE("Tracer otlpJSON takes the finished spans out, with the service name", "[trace][otlp]") {
    auto t = Tracer::init();
    t->setServiceName("api");
    REQUIRE(t->get_serviceName() == "api");
    auto root = t->start("request");
    auto child = t->start("db");
    child->setError("boom");
    child->end();
    root->end();
    const std::string j = t->otlpJSON();
    REQUIRE(j.find("\"service.name\",\"value\":{\"stringValue\":\"api\"}") != std::string::npos);
    REQUIRE(j.find("\"spanId\":\"" + child->get_spanId() + "\",\"parentSpanId\":\"" + root->get_spanId() + "\",\"name\":\"db\"") != std::string::npos);
    REQUIRE(j.find("\"spanId\":\"" + root->get_spanId() + "\",\"name\":\"request\"") != std::string::npos);
    REQUIRE(j.find("\"status\":{\"code\":2,\"message\":\"boom\"}") != std::string::npos);
    REQUIRE(j.find('\n') == std::string::npos);
    REQUIRE(t->get_finished() == 0);                         // taken out
    REQUIRE(t->otlpJSON().find("\"spans\":[]") != std::string::npos);
}

TEST_CASE("span ids from many threads do not collide", "[trace][ids]") {
    auto t = Tracer::init();
    t->setBufferLimit(100000);
    std::vector<std::thread> ts;
    for (int i = 0; i < 4; ++i) ts.emplace_back([&] { for (int k = 0; k < 5000; ++k) t->start("s")->end(); });
    for (auto& th : ts) th.join();
    const auto spans = t->drain();
    REQUIRE(spans.size() == 20000);
    std::set<uint64_t> ids;
    for (const auto& s : spans) { REQUIRE(s.span_id != 0); REQUIRE((s.trace_hi | s.trace_lo) != 0); ids.insert(s.span_id); }
    REQUIRE(ids.size() == 20000);
}

// ── Meter describe:as:unit: ──────────────────────────────────────────────────────────────

TEST_CASE("describe: a HELP line in Prometheus text, description and unit in OTLP", "[observe][describe]") {
    auto m = Meter::init();
    m->describe("request_ms", "Time to serve a request", "ms");      // before the instrument exists
    m->histogramBuckets("request_ms", {5})->record(1);
    m->counter("hits_total")->inc();
    m->describe("hits_total", "Requests\\served\nso far", "1");      // after; the text needs escaping
    m->gauge("plain")->set(1);                                       // never described
    m->describe("nobody", "an instrument that does not exist", "");  // harmless

    const std::string text = m->prometheusText();
    REQUIRE(text.find("# HELP hits_total Requests\\\\served\\nso far\n# TYPE hits_total counter\nhits_total 1\n") != std::string::npos);
    REQUIRE(text.find("# HELP request_ms Time to serve a request\n# TYPE request_ms histogram\n") != std::string::npos);
    REQUIRE(text.find("# TYPE plain gauge\nplain 1\n") != std::string::npos);
    REQUIRE(text.find("# HELP plain") == std::string::npos);
    REQUIRE(text.find("nobody") == std::string::npos);

    const std::string j = m->otlpJSONAt(1);
    REQUIRE(j.find("{\"name\":\"request_ms\",\"description\":\"Time to serve a request\",\"unit\":\"ms\",\"histogram\":") != std::string::npos);
    REQUIRE(j.find("{\"name\":\"hits_total\",\"description\":\"Requests\\\\served\\nso far\",\"unit\":\"1\",\"sum\":") != std::string::npos);
    REQUIRE(j.find("{\"name\":\"plain\",\"gauge\":") != std::string::npos);     // nothing added when undescribed

    m->describe("hits_total", "", "");                               // described again: both replaced
    REQUIRE(m->prometheusText().find("# HELP hits_total") == std::string::npos);
    REQUIRE(m->otlpJSONAt(1).find("{\"name\":\"hits_total\",\"sum\":") != std::string::npos);
}

// ── ─────────────────────────────────────────────────────────────────────

// O2: on a lane that interleaves two pieces of work, `start:` made the second a child of the
// first. `startRoot:` is how a handler says "this is a new piece of work".
TEST_CASE("startRoot begins a new trace whatever the lane has open", "[trace][audit20261216]") {
    auto t = Tracer::init();
    auto reqA = t->start("GET /a");
    auto reqB = t->startRoot("GET /b");                          // another client's request, same lane
    REQUIRE(reqB->get_parentSpanId().empty());
    REQUIRE(reqB->get_traceId() != reqA->get_traceId());
    auto child = t->startFrom("db for A", reqA->get_traceparent());   // A's continuation names its parent
    REQUIRE(child->get_traceId() == reqA->get_traceId());
    REQUIRE(child->get_parentSpanId() == reqA->get_spanId());
    child->end(); reqB->end(); reqA->end();
}

// M5: an inbound context that says "not recorded" was recorded here and passed on as recorded.
TEST_CASE("an unsampled inbound context stays unsampled, and its spans are not exported", "[trace][audit20261216]") {
    auto t = Tracer::init();
    auto s = t->startFrom("x", "00-0af7651916cd43dd8448eb211c80319c-b7ad6b7169203331-00");
    const ::std::string tp = s->get_traceparent();
    REQUIRE(tp.substr(0, 36) == "00-0af7651916cd43dd8448eb211c80319c-");
    REQUIRE(tp.substr(tp.size() - 3) == "-00");
    auto child = t->start("inner");                              // inherits the decision
    REQUIRE(child->get_traceparent().substr(child->get_traceparent().size() - 3) == "-00");
    child->end();
    s->end();
    REQUIRE(t->get_finished() == 0);
    REQUIRE(t->get_dropped() == 0);                              // not a loss: nobody asked for them
    auto on = t->startFrom("y", "00-0af7651916cd43dd8448eb211c80319c-b7ad6b7169203331-01");
    REQUIRE(on->get_traceparent().substr(on->get_traceparent().size() - 3) == "-01");
    on->end();
    REQUIRE(t->get_finished() == 1);

    uint64_t hi = 0, lo = 0, id = 0; bool sampled = true;
    REQUIRE(parse_traceparent("00-0af7651916cd43dd8448eb211c80319c-b7ad6b7169203331-00", hi, lo, id, sampled));
    REQUIRE_FALSE(sampled);
    REQUIRE(format_traceparent(hi, lo, id, false).substr(52) == "-00");
    REQUIRE(format_traceparent(hi, lo, id).substr(52) == "-01");
}

// O6: a full buffer dropped spans with nothing on stderr. The line is printed once each time
// the buffer fills; taking the spans out re-arms it. (Counting is unchanged.)
TEST_CASE("spans dropped at a full buffer are counted, and draining lets the buffer fill again", "[trace][audit20261216]") {
    Meter::setStderrWarnings(false);
    auto t = Tracer::init();
    t->setBufferLimit(3);
    REQUIRE(t->bufferLimit() == 3);
    for (int i = 0; i < 10; ++i) t->startRoot("s")->end();
    REQUIRE(t->get_finished() == 3);
    REQUIRE(t->get_dropped() == 7);
    REQUIRE(t->drain().size() == 3);
    for (int i = 0; i < 5; ++i) t->startRoot("s")->end();
    REQUIRE(t->get_finished() == 3);
    REQUIRE(t->get_dropped() == 9);
    Meter::setStderrWarnings(true);
}
