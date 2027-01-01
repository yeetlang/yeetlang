// test_observe.cpp — Yeet.Foundation.Observe (observability phase 1): the LogEvent's JSON, the
// instruments' exact semantics, the drop-never-throw rules, the label table and its limit,
// and both encoders byte for byte. Pure C++; the cross-thread conservation proofs are the
// TSan test (tests/tsan/test_observe_tsan.cpp).

#include <catch2/catch_all.hpp>
#include "yeet_foundation_observe.h"

#include <cmath>
#include <limits>
#include <thread>

using namespace ::Yeet::Foundation::Observe;
using Strings = ::std::vector<::std::string>;

namespace {
struct Quiet {      // drops are counted, not printed, while a test provokes them on purpose
    Quiet() { Meter::setStderrWarnings(false); }
    ~Quiet() { Meter::setStderrWarnings(true); }
};
}

// ── helpers ──────────────────────────────────────────────────────────────────────────────

TEST_CASE("append_json_string: quotes, escapes control characters, repairs bytes that are not UTF-8", "[observe][json]") {
    auto q = [](const ::std::string& s) { ::std::string o; append_json_string(o, s); return o; };
    REQUIRE(q("plain") == "\"plain\"");
    REQUIRE(q("a\"b\\c") == "\"a\\\"b\\\\c\"");
    REQUIRE(q("l1\nl2\r\t") == "\"l1\\nl2\\r\\t\"");
    REQUIRE(q(::std::string("\x01\x1f\x7f", 3)) == "\"\\u0001\\u001f\\u007f\"");
    REQUIRE(q(::std::string("a\0b", 3)) == "\"a\\u0000b\"");                 // an embedded NUL
    REQUIRE(q("caf\xC3\xA9 \xE2\x82\xAC \xF0\x9F\x98\x80") == "\"caf\xC3\xA9 \xE2\x82\xAC \xF0\x9F\x98\x80\"");   // UTF-8 kept
    REQUIRE(q("bad\xFF" "end") == "\"bad\\ufffdend\"");                      // a byte that starts nothing
    REQUIRE(q("cut\xE2\x82") == "\"cut\\ufffd\\ufffd\"");                    // a sequence cut short
    REQUIRE(q("\xC0\xAF") == "\"\\ufffd\\ufffd\"");                          // an overlong form
    REQUIRE(q("\xED\xA0\x80") == "\"\\ufffd\\ufffd\\ufffd\"");               // a UTF-16 surrogate
}

TEST_CASE("append_json_double: shortest round-trip text; NaN and infinities are null", "[observe][json]") {
    auto d = [](double v) { ::std::string o; append_json_double(o, v); return o; };
    REQUIRE(d(0.0) == "0");
    REQUIRE(d(5.0) == "5");
    REQUIRE(d(88.2) == "88.2");
    REQUIRE(d(0.1 + 0.2) == "0.30000000000000004");
    REQUIRE(d(-1.5) == "-1.5");
    REQUIRE(d(1e21) == "1e+21");
    REQUIRE(::std::strtod(d(1.0 / 3.0).c_str(), nullptr) == 1.0 / 3.0);
    REQUIRE(d(::std::nan("")) == "null");
    REQUIRE(d(::std::numeric_limits<double>::infinity()) == "null");
}

TEST_CASE("rfc3339_nanos: UTC, nine fractional digits, epoch and before it", "[observe][clock]") {
    REQUIRE(rfc3339_nanos(0) == "1970-01-01T00:00:00.000000000Z");
    REQUIRE(rfc3339_nanos(1797373655605868734LL) == "2026-12-15T22:27:35.605868734Z");
    REQUIRE(rfc3339_nanos(1) == "1970-01-01T00:00:00.000000001Z");
    REQUIRE(rfc3339_nanos(-1) == "1969-12-31T23:59:59.999999999Z");
    const int64_t a = epoch_nanos();
    REQUIRE(a > 1700000000000000000LL);                       // after 2023: it is the wall clock, in nanoseconds
    REQUIRE(epoch_nanos() >= a);
}

// ── LogEvent ────────────────────────────────────────────────────────────────────────────────

TEST_CASE("LogEvent: typed fields in the order set, as one JSON object", "[observe][event]") {
    auto ev = LogEvent::named("auth_fail");
    REQUIRE(ev->get_name() == "auth_fail");
    REQUIRE(ev->count() == 0);
    REQUIRE(ev->toJSON() == "{\"event\":\"auth_fail\"}");
    ev->str("user", "u1");
    ev->int_("status", 500);
    ev->float_("latency_ms", 88.2);
    ev->bool_("retry", true);
    REQUIRE(ev->count() == 4);
    REQUIRE(ev->has("status"));
    REQUIRE_FALSE(ev->has("nope"));
    REQUIRE(ev->toJSON() == "{\"event\":\"auth_fail\",\"user\":\"u1\",\"status\":500,\"latency_ms\":88.2,\"retry\":true}");
}

TEST_CASE("LogEvent: setting a key again replaces the value (and its type) in place", "[observe][event]") {
    auto ev = LogEvent::named("e");
    ev->str("a", "x");
    ev->int_("b", 1);
    ev->int_("a", 7);                                         // was a String
    ev->bool_("b", false);                                    // was an Int
    REQUIRE(ev->count() == 2);
    REQUIRE(ev->toJSON() == "{\"event\":\"e\",\"a\":7,\"b\":false}");
}

TEST_CASE("LogEvent: nothing a field holds can break the object or forge a second line", "[observe][event]") {
    auto ev = LogEvent::named("na\"me\n");
    ev->str("k\"ey", "line1\nline2\",\"admin\":true");
    ev->float_("nan", ::std::nan(""));
    ev->float_("inf", -::std::numeric_limits<double>::infinity());
    ev->int_("min", ::std::numeric_limits<int64_t>::min());
    ev->str("event", "a field may not replace the envelope's key");
    const ::std::string j = ev->toJSON();
    REQUIRE(j.find('\n') == ::std::string::npos);             // one line, whatever went in
    REQUIRE(j == "{\"event\":\"na\\\"me\\n\",\"k\\\"ey\":\"line1\\nline2\\\",\\\"admin\\\":true\",\"nan\":null,\"inf\":null,"
                 "\"min\":-9223372036854775808,\"field.event\":\"a field may not replace the envelope's key\"}");
}

// ── MetricCounter ──────────────────────────────────────────────────────────────────────────────

TEST_CASE("MetricCounter: inc / incBy accumulate; the same name is the same counter", "[observe][counter]") {
    auto m = Meter::init();
    auto c = m->counter("hits");
    REQUIRE(c->get_name() == "hits");
    REQUIRE(c->value() == 0);
    c->inc();
    c->incBy(41);
    c->incBy(0);
    REQUIRE(c->value() == 42);
    auto again = m->counter("hits");
    again->inc();
    REQUIRE(c->value() == 43);                                // one total, two handles
    REQUIRE(m->get_instrumentCount() == 1);
    REQUIRE(m->get_dropped() == 0);
}

TEST_CASE("MetricCounter: a negative increment is dropped and counted, never applied, never thrown", "[observe][counter]") {
    Quiet q;
    auto m = Meter::init();
    auto c = m->counter("hits");
    c->incBy(5);
    REQUIRE_NOTHROW(c->incBy(-3));
    REQUIRE(c->value() == 5);
    REQUIRE(m->get_dropped() == 1);
    REQUIRE(m->get_lastWarning().find("only goes up") != ::std::string::npos);
    c->incBy(-1);
    REQUIRE(m->get_dropped() == 2);                           // every drop is counted, reported once
}

TEST_CASE("MetricCounter with labels: each value set is its own series", "[observe][counter][labels]") {
    auto m = Meter::init();
    auto c = m->counterLabels("http_requests_total", {"route", "method"});
    c->incByAt(1, {"/login", "POST"});
    c->incByAt(2, {"/login", "POST"});
    c->incByAt(5, {"/login", "GET"});
    c->incByAt(7, {"/", "GET"});
    REQUIRE(c->valueAt({"/login", "POST"}) == 3);
    REQUIRE(c->valueAt({"/login", "GET"}) == 5);
    REQUIRE(c->valueAt({"/", "GET"}) == 7);
    REQUIRE(c->valueAt({"/nope", "GET"}) == 0);               // reading creates nothing
    REQUIRE(c->valueAt({"POST", "/login"}) == 0);             // order is part of the identity
    REQUIRE(c->value() == 0);                                 // no unlabelled series on a labelled counter
    REQUIRE(m->get_dropped() == 0);
    auto snap = m->snapshot();
    REQUIRE(snap.instruments.size() == 1);
    REQUIRE(snap.instruments[0].series.size() == 3);          // … and the read above added none
}

TEST_CASE("label values that only differ in where they split are different series", "[observe][labels]") {
    auto m = Meter::init();
    auto c = m->counterLabels("c", {"a", "b"});
    c->incByAt(1, {"ab", "c"});
    c->incByAt(10, {"a", "bc"});
    c->incByAt(100, {"", "abc"});
    REQUIRE(c->valueAt({"ab", "c"}) == 1);
    REQUIRE(c->valueAt({"a", "bc"}) == 10);
    REQUIRE(c->valueAt({"", "abc"}) == 100);
}

TEST_CASE("the wrong number of label values is dropped and counted — never thrown", "[observe][labels]") {
    Quiet q;
    auto m = Meter::init();
    auto c = m->counterLabels("c", {"route", "method"});
    REQUIRE_NOTHROW(c->incByAt(1, {"/only-one"}));
    REQUIRE_NOTHROW(c->incByAt(1, {"a", "b", "c"}));
    REQUIRE_NOTHROW(c->inc());                                // no values at all on a labelled counter
    REQUIRE(m->get_dropped() == 3);
    REQUIRE(m->get_lastWarning().find("takes 2 label value(s)") != ::std::string::npos);
    REQUIRE(m->snapshot().instruments[0].series.empty());
    auto plain = m->counter("plain");
    REQUIRE_NOTHROW(plain->incByAt(1, {"unexpected"}));       // values on a counter without labels
    REQUIRE(plain->value() == 0);
    REQUIRE(m->get_dropped() == 4);
    plain->incByAt(2, {});                                    // … but none at all is the unlabelled series
    REQUIRE(plain->value() == 2);
}

TEST_CASE("labelled: binds one series; the bound instrument records with no lookup", "[observe][labels]") {
    Quiet q;
    auto m = Meter::init();
    auto c = m->counterLabels("c", {"route"});
    auto home = c->labelled({"/home"});
    REQUIRE(home->get_name() == "c");
    home->inc();
    home->incBy(4);
    REQUIRE(home->value() == 5);
    REQUIRE(c->valueAt({"/home"}) == 5);                      // the same cell
    c->incByAt(1, {"/home"});
    REQUIRE(home->value() == 6);
    auto bad = c->labelled({"too", "many"});                  // does not fit: records nothing
    REQUIRE(bad->get_name().empty());
    REQUIRE_NOTHROW(bad->inc());
    REQUIRE(bad->value() == 0);
    REQUIRE(m->get_dropped() == 1);
}

TEST_CASE("the label limit caps the series of one instrument; past it is dropped, the rest keep working", "[observe][labels][limit]") {
    Quiet q;
    auto m = Meter::init();
    m->setLabelLimit(3);
    auto c = m->counterLabels("c", {"user"});
    c->incByAt(1, {"a"});
    c->incByAt(1, {"b"});
    c->incByAt(1, {"c"});
    REQUIRE(m->get_dropped() == 0);
    c->incByAt(1, {"d"});                                     // the fourth distinct set
    c->incByAt(1, {"e"});
    REQUIRE(m->get_dropped() == 2);
    REQUIRE(m->get_lastWarning().find("label limit") != ::std::string::npos);
    REQUIRE(c->valueAt({"d"}) == 0);
    c->incByAt(9, {"a"});                                     // an existing series is unaffected
    REQUIRE(c->valueAt({"a"}) == 10);
    REQUIRE(m->snapshot().instruments[0].series.size() == 3);
    auto other = m->counterLabels("other", {"user"});         // the limit is per instrument
    other->incByAt(1, {"x"});
    REQUIRE(other->valueAt({"x"}) == 1);
    m->setLabelLimit(0);                                      // below 1 is treated as 1
    auto one = m->counterLabels("one", {"k"});
    one->incByAt(1, {"p"});
    one->incByAt(1, {"q"});
    REQUIRE(one->valueAt({"p"}) == 1);
    REQUIRE(one->valueAt({"q"}) == 0);
}

TEST_CASE("the default label limit is 2000 series", "[observe][labels][limit]") {
    Quiet q;
    auto m = Meter::init();
    auto c = m->counterLabels("c", {"id"});
    for (int i = 0; i < 2100; ++i) c->incByAt(1, {::std::to_string(i)});
    REQUIRE(m->snapshot().instruments[0].series.size() == 2000);
    REQUIRE(m->get_dropped() == 100);
    for (int i = 0; i < 2000; ++i) REQUIRE(c->valueAt({::std::to_string(i)}) == 1);   // every kept series is findable
}

// ── MetricGauge ────────────────────────────────────────────────────────────────────────────────

TEST_CASE("MetricGauge: a Float that is set and added to; NaN is dropped", "[observe][gauge]") {
    Quiet q;
    auto m = Meter::init();
    auto g = m->gauge("inflight");
    REQUIRE(g->value() == 0.0);
    g->set(3.5);
    g->add(1.25);
    g->add(-2.0);
    REQUIRE(g->value() == 2.75);
    g->set(::std::nan(""));
    g->add(::std::nan(""));
    REQUIRE(g->value() == 2.75);
    REQUIRE(m->get_dropped() == 2);
    g->set(-::std::numeric_limits<double>::infinity());       // an infinity is a reading
    REQUIRE(::std::isinf(g->value()));
    auto lg = m->gaugeLabels("temp", {"room"});
    lg->setAt(20.5, {"kitchen"});
    lg->addAt(0.5, {"kitchen"});
    lg->labelled({"attic"})->set(31.0);
    REQUIRE(lg->valueAt({"kitchen"}) == 21.0);
    REQUIRE(lg->valueAt({"attic"}) == 31.0);
    REQUIRE(lg->valueAt({"cellar"}) == 0.0);
}

// ── MetricHistogram ────────────────────────────────────────────────────────────────────────────

TEST_CASE("MetricHistogram: a value counts toward the first bucket whose bound is at least it", "[observe][histogram]") {
    auto m = Meter::init();
    auto h = m->histogramBuckets("ms", {5, 10, 25});
    REQUIRE(h->bounds() == ::std::vector<double>{5, 10, 25});
    REQUIRE(h->bucketCounts() == ::std::vector<int64_t>{0, 0, 0, 0});
    h->record(-1);          // below everything: the first bucket
    h->record(5);           // exactly a bound: that bucket (le semantics)
    h->record(5.0001);
    h->record(10);
    h->record(25);
    h->record(25.5);        // past every bound: overflow
    h->record(1e9);
    REQUIRE(h->bucketCounts() == ::std::vector<int64_t>{2, 2, 1, 2});
    REQUIRE(h->count() == 7);
    REQUIRE(h->sum() == Catch::Approx(-1 + 5 + 5.0001 + 10 + 25 + 25.5 + 1e9));
}

TEST_CASE("MetricHistogram: bounds are sorted and de-duplicated; unusable ones fall back to the default ladder", "[observe][histogram]") {
    Quiet q;
    auto m = Meter::init();
    auto h = m->histogramBuckets("a", {100, 5, 50, 5, ::std::nan(""), ::std::numeric_limits<double>::infinity()});
    REQUIRE(h->bounds() == ::std::vector<double>{5, 50, 100});
    REQUIRE(m->get_dropped() == 0);
    const ::std::vector<double> ladder{5, 10, 25, 50, 100, 250, 500, 1000, 2500, 5000, 10000};
    REQUIRE(m->histogram("default")->bounds() == ladder);
    REQUIRE(m->histogramBuckets("empty", {})->bounds() == ladder);
    REQUIRE(m->get_dropped() == 1);                           // … and says so
    REQUIRE(m->get_lastWarning().find("default buckets") != ::std::string::npos);
    h->record(::std::nan(""));
    REQUIRE(h->count() == 0);
    REQUIRE(m->get_dropped() == 2);
}

TEST_CASE("MetricHistogram with labels: per-series buckets, count and sum", "[observe][histogram][labels]") {
    auto m = Meter::init();
    auto h = m->histogramBucketsLabels("ms", {10, 100}, {"route"});
    h->recordAt(3, {"/a"});
    h->recordAt(30, {"/a"});
    h->recordAt(300, {"/b"});
    auto a = h->labelled({"/a"});
    a->record(7);
    REQUIRE(a->count() == 3);
    REQUIRE(a->sum() == 40.0);
    REQUIRE(a->bucketCounts() == ::std::vector<int64_t>{2, 1, 0});
    REQUIRE(h->countAt({"/b"}) == 1);
    REQUIRE(h->countAt({"/c"}) == 0);
    REQUIRE(h->count() == 0);                                 // no unlabelled series
    auto d = m->histogramLabels("dflt", {"route"});
    d->recordAt(1, {"/a"});
    REQUIRE(d->bounds().size() == 11);
}

// ── registration ─────────────────────────────────────────────────────────────────────────

TEST_CASE("a name reused as something else gives an instrument that records nothing", "[observe][meter]") {
    Quiet q;
    auto m = Meter::init();
    auto c = m->counter("x");
    c->inc();
    auto g = m->gauge("x");                                   // another kind
    REQUIRE(g->get_name().empty());
    REQUIRE_NOTHROW(g->set(9));
    REQUIRE(g->value() == 0.0);
    REQUIRE(m->get_dropped() == 1);
    REQUIRE(m->get_lastWarning().find("already a counter") != ::std::string::npos);
    auto c2 = m->counterLabels("x", {"k"});                   // other label keys
    REQUIRE(c2->get_name().empty());
    REQUIRE(m->get_dropped() == 2);
    auto h = m->histogramBuckets("h", {1, 2});
    REQUIRE(m->histogramBuckets("h", {2, 1})->get_name() == "h");      // the same buckets, any order: the same histogram
    REQUIRE(m->histogram("h")->get_name() == "h");                     // asked for without buckets: whatever it has
    REQUIRE(m->histogramBuckets("h", {1, 2, 3})->get_name().empty());  // other buckets
    REQUIRE(m->get_dropped() == 3);
    REQUIRE(c->value() == 1);                                 // the original is untouched throughout
    REQUIRE(m->get_instrumentCount() == 2);
}

TEST_CASE("an empty name, or an empty or repeated label key, records nothing", "[observe][meter]") {
    Quiet q;
    auto m = Meter::init();
    REQUIRE(m->counter("")->get_name().empty());
    REQUIRE(m->counterLabels("a", {"k", ""})->get_name().empty());
    REQUIRE(m->counterLabels("b", {"k", "k"})->get_name().empty());
    REQUIRE(m->get_dropped() == 3);
    REQUIRE(m->get_instrumentCount() == 0);
}

TEST_CASE("Meter shared is one meter; init is private; an instrument outlives its meter", "[observe][meter]") {
    Meter::resetShared();
    auto a = Meter::shared();
    auto b = Meter::shared();
    REQUIRE(a.shared() == b.shared());
    a->counter("n")->incBy(2);
    REQUIRE(b->counter("n")->value() == 2);
    auto p = Meter::init();
    REQUIRE(p.shared() != a.shared());
    REQUIRE(p->counter("n")->value() == 0);
    Meter::resetShared();
    ::std::shared_ptr<MetricCounter> orphan;
    {
        auto tmp = Meter::init();
        orphan = tmp->counterLabels("c", {"k"}).shared();
    }
    Quiet q;
    orphan->incByAt(3, {"v"});                                // the meter is gone; the cells are not
    orphan->incByAt(1, {"too", "many"});                      // … and a drop still has somewhere to be counted
    REQUIRE(orphan->valueAt({"v"}) == 3);
}

// ── encoders ─────────────────────────────────────────────────────────────────────────────

static ::Yeet::Core::NonNull<Meter> sample_() {
    auto m = Meter::init();
    m->setServiceName("api");
    auto reqs = m->counterLabels("http_requests_total", {"route", "method"});
    reqs->incByAt(3, {"/login", "POST"});
    reqs->incByAt(1, {"/home", "GET"});
    m->gauge("inflight_requests")->set(2);
    auto lat = m->histogramBuckets("request_ms", {5, 10, 25});
    lat->record(88.2);
    lat->record(7);
    m->counter("zero_total");
    return m;
}

TEST_CASE("prometheusText: the exposition format, instruments and series in a fixed order", "[observe][prometheus]") {
    REQUIRE(sample_()->prometheusText() ==
        "# TYPE http_requests_total counter\n"
        "http_requests_total{route=\"/home\",method=\"GET\"} 1\n"
        "http_requests_total{route=\"/login\",method=\"POST\"} 3\n"
        "# TYPE inflight_requests gauge\n"
        "inflight_requests 2\n"
        "# TYPE request_ms histogram\n"
        "request_ms_bucket{le=\"5\"} 0\n"
        "request_ms_bucket{le=\"10\"} 1\n"
        "request_ms_bucket{le=\"25\"} 1\n"
        "request_ms_bucket{le=\"+Inf\"} 2\n"
        "request_ms_sum 95.2\n"
        "request_ms_count 2\n"
        "# TYPE zero_total counter\n"
        "zero_total 0\n");
    REQUIRE(Meter::init()->prometheusText().empty());
}

TEST_CASE("prometheusText: illegal name characters become `_`; label values are escaped", "[observe][prometheus]") {
    auto m = Meter::init();
    m->counterLabels("http.server-requests", {"http.route"})->incByAt(1, {"a\"b\\c\nd"});
    m->gauge("9lives")->set(0.5);
    auto g = m->gauge("weird");
    g->set(::std::numeric_limits<double>::infinity());
    const ::std::string t = m->prometheusText();
    REQUIRE(t.find("# TYPE http_server_requests counter\nhttp_server_requests{http_route=\"a\\\"b\\\\c\\nd\"} 1\n") != ::std::string::npos);
    REQUIRE(t.find("_9lives 0.5\n") != ::std::string::npos);
    REQUIRE(t.find("weird +Inf\n") != ::std::string::npos);
    auto h = m->histogramBucketsLabels("lat", {1}, {"k"});
    h->recordAt(0.5, {"v"});
    REQUIRE(m->prometheusText().find("lat_bucket{k=\"v\",le=\"1\"} 1\nlat_bucket{k=\"v\",le=\"+Inf\"} 1\nlat_sum{k=\"v\"} 0.5\nlat_count{k=\"v\"} 1\n") != ::std::string::npos);
}

TEST_CASE("otlpJSON: an OTLP/JSON metrics request, byte for byte", "[observe][otlp]") {
    auto m = sample_();
    const int64_t start = m->snapshot().start_ns;
    const ::std::string s = "\"" + ::std::to_string(start) + "\"";
    const ::std::string expect =
        "{\"resourceMetrics\":[{\"resource\":{\"attributes\":[{\"key\":\"service.name\",\"value\":{\"stringValue\":\"api\"}}]},"
        "\"scopeMetrics\":[{\"scope\":{\"name\":\"Yeet.Foundation.Observe\"},\"metrics\":["
        "{\"name\":\"http_requests_total\",\"sum\":{\"aggregationTemporality\":2,\"isMonotonic\":true,\"dataPoints\":["
        "{\"attributes\":[{\"key\":\"route\",\"value\":{\"stringValue\":\"/home\"}},{\"key\":\"method\",\"value\":{\"stringValue\":\"GET\"}}],"
        "\"startTimeUnixNano\":" + s + ",\"timeUnixNano\":\"1234\",\"asInt\":\"1\"},"
        "{\"attributes\":[{\"key\":\"route\",\"value\":{\"stringValue\":\"/login\"}},{\"key\":\"method\",\"value\":{\"stringValue\":\"POST\"}}],"
        "\"startTimeUnixNano\":" + s + ",\"timeUnixNano\":\"1234\",\"asInt\":\"3\"}]}},"
        "{\"name\":\"inflight_requests\",\"gauge\":{\"dataPoints\":[{\"attributes\":[],\"timeUnixNano\":\"1234\",\"asDouble\":2}]}},"
        "{\"name\":\"request_ms\",\"histogram\":{\"aggregationTemporality\":2,\"dataPoints\":[{\"attributes\":[],"
        "\"startTimeUnixNano\":" + s + ",\"timeUnixNano\":\"1234\",\"count\":\"2\",\"sum\":95.2,"
        "\"bucketCounts\":[\"0\",\"1\",\"0\",\"1\"],\"explicitBounds\":[5,10,25]}]}},"
        "{\"name\":\"zero_total\",\"sum\":{\"aggregationTemporality\":2,\"isMonotonic\":true,\"dataPoints\":["
        "{\"attributes\":[],\"startTimeUnixNano\":" + s + ",\"timeUnixNano\":\"1234\",\"asInt\":\"0\"}]}}"
        "]}]}]}";
    REQUIRE(m->otlpJSONAt(1234) == expect);
    REQUIRE(start > 1700000000000000000LL);
    REQUIRE(m->otlpJSON().find("\"resourceMetrics\"") == 1);
}

TEST_CASE("otlpJSON: no service name is an empty resource; names and values are escaped", "[observe][otlp]") {
    auto m = Meter::init();
    REQUIRE(m->otlpJSONAt(1) == "{\"resourceMetrics\":[{\"resource\":{\"attributes\":[]},\"scopeMetrics\":[{\"scope\":{\"name\":\"Yeet.Foundation.Observe\"},\"metrics\":[]}]}]}");
    m->setServiceName("a\"b");
    m->counterLabels("c\"x", {"k\n"})->incByAt(1, {"v\\"});
    const ::std::string j = m->otlpJSONAt(1);
    REQUIRE(j.find("\"stringValue\":\"a\\\"b\"") != ::std::string::npos);
    REQUIRE(j.find("\"name\":\"c\\\"x\"") != ::std::string::npos);
    REQUIRE(j.find("{\"key\":\"k\\n\",\"value\":{\"stringValue\":\"v\\\\\"}}") != ::std::string::npos);
    REQUIRE(j.find('\n') == ::std::string::npos);
}

TEST_CASE("a snapshot's histogram count is the sum of its buckets", "[observe][snapshot]") {
    auto m = Meter::init();
    auto h = m->histogramBuckets("h", {1, 2});
    for (int i = 0; i < 10; ++i) h->record(i);
    const auto snap = m->snapshot();
    const auto& s = snap.instruments[0].series[0];
    REQUIRE(s.buckets == ::std::vector<int64_t>{2, 1, 7});
    REQUIRE(s.count == 10);
    REQUIRE(s.value == 45.0);
}

// ── a smoke of the cross-thread shape (the proofs are under TSan) ─────────────────────────

TEST_CASE("increments from several threads are all counted", "[observe][threads]") {
    auto m = Meter::init();
    auto c = m->counterLabels("c", {"t"});
    auto g = m->gauge("g");
    ::std::vector<::std::thread> ts;
    for (int t = 0; t < 4; ++t) {
        ts.emplace_back([&, t] {
            for (int i = 0; i < 20000; ++i) { c->incByAt(1, {::std::to_string(i % 8)}); g->add(1.0); }
            (void)t;
        });
    }
    for (auto& t : ts) t.join();
    int64_t total = 0;
    for (int k = 0; k < 8; ++k) total += c->valueAt({::std::to_string(k)});
    REQUIRE(total == 80000);
    REQUIRE(g->value() == 80000.0);
    REQUIRE(m->snapshot().instruments[0].series.size() == 8);
}

// ── ─────────────────────────────────────────────────────────────────────

static size_t count_of(const ::std::string& text, const ::std::string& needle) {
    size_t n = 0;
    for (size_t at = text.find(needle); at != ::std::string::npos; at = text.find(needle, at + 1)) ++n;
    return n;
}

// O1: two names that Prometheus spells alike were two `# TYPE` lines for one family.
TEST_CASE("an instrument whose Prometheus name is taken records nothing", "[observe][prometheus][audit20261216]") {
    Quiet q;
    auto m = Meter::init();
    auto a = m->counter("http.requests");
    auto b = m->counter("http_requests");                        // the same family in the text
    a->incBy(1);
    b->incBy(2);
    REQUIRE(a->value() == 1);
    REQUIRE(b->value() == 0);
    REQUIRE(b->get_name().empty());
    REQUIRE(m->get_dropped() >= 1);
    REQUIRE(m->get_lastWarning().find("http_requests") != ::std::string::npos);
    REQUIRE(count_of(m->prometheusText(), "# TYPE http_requests ") == 1);
    REQUIRE(m->counter("http.requests")->value() == 1);          // asking again by the first name is still the same instrument

    // a histogram also owns x_bucket, x_sum and x_count
    auto h = m->histogram("lat");
    auto clash = m->counter("lat_count");
    clash->inc();
    REQUIRE(clash->get_name().empty());
    auto g = m->gauge("req_sum");
    auto clash2 = m->histogram("req");
    REQUIRE(clash2->get_name().empty());
    (void)h; (void)g;
}

// O1: label keys that sanitise to one, and the label a histogram's buckets already carry.
TEST_CASE("label keys that would repeat in the Prometheus text are refused at declaration", "[observe][prometheus][audit20261216]") {
    Quiet q;
    auto m = Meter::init();
    auto g = m->gaugeLabels("g", {"a-b", "a_b"});
    g->setAt(1.0, {"x", "y"});
    REQUIRE(g->get_name().empty());
    auto h = m->histogramLabels("lat", {"le"});
    h->recordAt(7.0, {"boom"});
    REQUIRE(h->get_name().empty());
    auto ok = m->counterLabels("c", {"le"});                     // `le` means nothing special on a counter
    ok->incByAt(1, {"x"});
    REQUIRE(ok->valueAt({"x"}) == 1);
    const ::std::string text = m->prometheusText();
    REQUIRE(text.find("a_b=\"x\",a_b=") == ::std::string::npos);
    REQUIRE(text.find("le=\"boom\"") == ::std::string::npos);
}

// O1: a label value that is not UTF-8 went out raw; a scraper that checks rejects the page.
TEST_CASE("the Prometheus text is UTF-8 whatever a label value or help text holds", "[observe][prometheus][audit20261216]") {
    auto m = Meter::init();
    m->counterLabels("c", {"k"})->incByAt(1, {::std::string("a\x80") + "b\xff" + "\xE2\x82\xAC"});   // two bad bytes, then a real euro sign
    m->describe("c", ::std::string("help \xC3\x28"), "");
    const ::std::string text = m->prometheusText();
    REQUIRE(text.find("c{k=\"a\xEF\xBF\xBD" "b\xEF\xBF\xBD\xE2\x82\xAC\"} 1") != ::std::string::npos);
    REQUIRE(text.find('\x80') == ::std::string::npos);
    REQUIRE(text.find('\xff') == ::std::string::npos);
    REQUIRE(text.find("# HELP c help \xEF\xBF\xBD(") != ::std::string::npos);
}

// M2: the add wrapped and a counter read as a large negative number, with nothing dropped.
TEST_CASE("a counter stops at the largest value instead of wrapping", "[observe][audit20261216]") {
    Quiet q;
    auto m = Meter::init();
    auto c = m->counter("big");
    c->incBy(std::numeric_limits<int64_t>::max());
    c->incBy(5);
    REQUIRE(c->value() == std::numeric_limits<int64_t>::max());
    REQUIRE(m->get_dropped() == 1);
    REQUIRE(m->get_lastWarning().find("largest value") != ::std::string::npos);
    c->incBy(0);                                                 // adding nothing is not a drop
    REQUIRE(m->get_dropped() == 1);
}

// M3: "a NaN is dropped" had a back door, +Inf then -Inf; and one infinite recording made a
// histogram's sum infinite for good.
TEST_CASE("no sequence of recordings leaves NaN in a gauge or a histogram's sum", "[observe][audit20261216]") {
    Quiet q;
    const double inf = std::numeric_limits<double>::infinity();
    auto m = Meter::init();
    auto g = m->gauge("g");
    g->add(inf);
    g->add(-inf);                                                // the add that would make NaN is the one dropped
    REQUIRE(g->value() == inf);
    g->set(3.0);
    REQUIRE(g->value() == 3.0);
    auto h = m->histogram("h");
    h->record(inf);
    h->record(-inf);
    h->record(7.0);
    REQUIRE(h->count() == 1);
    REQUIRE(h->sum() == 7.0);
    REQUIRE(m->get_dropped() == 3);
    // and what OTLP is given for a gauge that IS infinite is proto3 JSON's spelling, not null
    g->set(inf);
    REQUIRE(m->otlpJSON().find("\"asDouble\":\"Infinity\"") != ::std::string::npos);
    REQUIRE(m->otlpJSON().find("null") == ::std::string::npos);
}

// M4: fields `event` and `field.event` both came out under the key "field.event".
TEST_CASE("a reserved field name is moved aside to a key the event does not already have", "[observe][event][audit20261216]") {
    auto ev = LogEvent::named("x");
    ev->str("event", "a");
    ev->str("field.event", "b");
    REQUIRE(ev->toJSON() == "{\"event\":\"x\",\"field.field.event\":\"a\",\"field.event\":\"b\"}");
}

// M6: every drop past the label limit built its message and took the diagnostics lock.
TEST_CASE("repeated drops for one reason are counted without being re-reported", "[observe][labels][audit20261216]") {
    Quiet q;
    auto m = Meter::init();
    m->setLabelLimit(2);
    auto c = m->counterLabels("c", {"k"});
    c->incByAt(1, {"a"});
    c->incByAt(1, {"b"});
    for (int i = 0; i < 1000; ++i) c->incByAt(1, {"over-" + ::std::to_string(i)});
    REQUIRE(m->get_dropped() == 1000);
    REQUIRE(m->get_lastWarning().find("label limit") != ::std::string::npos);
    REQUIRE(c->valueAt({"a"}) == 1);
    c->incBy(-1);                                                // a different reason is still reported
    REQUIRE(m->get_lastWarning().find("only goes up") != ::std::string::npos);
    REQUIRE(m->get_dropped() == 1001);
}

// M9: C1 and bidirectional controls in a JSON string are escaped, and still decode the same.
TEST_CASE("append_json_string escapes the C1 and bidirectional controls", "[observe][json][audit20261216]") {
    ::std::string out;
    append_json_string(out, ::std::string("a\xC2\x9B" "31mb\xE2\x80\xAE" "c\xE2\x81\xA6" "d\xC3\xA9"));
    REQUIRE(out == "\"a\\u009b31mb\\u202ec\\u2066d\xC3\xA9\"");
}
