// yeet_foundation_observe.cpp — Yeet.Foundation.Observe implementation.
//
// Layout of the metrics side:
//   Meter       name → Instrument, under a mutex (registration and readout only)
//   Instrument  what was declared (kind, label keys, bucket bounds) and its series:
//               `base` for an instrument without labels, else a fixed-size open-addressing
//               table of atomic<Series*> — lock-free to read and to insert
//   Series      the cells: atomics, written with fetch_add / compare-exchange
// A recording touches only an Instrument and a Series, never the Meter's mutex.
//
// Linux-only (the project targets Linux): clock_gettime and gmtime_r.
// SPDX-License-Identifier: GPL-3.0-or-later WITH Yeet-Runtime-Library-Exception-1.0
// Part of the Yeet Runtime Library: GPLv3 with the Yeet Runtime Library Exception
// (LICENSE.RUNTIME-EXCEPTION at the repository root). A program built with Yeet may
// include this code and be distributed under terms of its author's choice.
#include "yeet_foundation_observe.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <random>
#include <unordered_set>

namespace Yeet::Foundation::Observe {

// ── clock and text helpers ───────────────────────────────────────────────────────────────

int64_t epoch_nanos() noexcept {
    struct timespec ts{};
    clock_gettime(CLOCK_REALTIME, &ts);
    return static_cast<int64_t>(ts.tv_sec) * 1000000000LL + static_cast<int64_t>(ts.tv_nsec);
}

::std::string rfc3339_nanos(int64_t epoch_ns) {
    int64_t secs = epoch_ns / 1000000000LL;
    int64_t frac = epoch_ns % 1000000000LL;
    if (frac < 0) { frac += 1000000000LL; secs -= 1; }       // before 1970: floor, not truncate
    ::std::time_t t = static_cast<::std::time_t>(secs);
    ::std::tm tm{};
    gmtime_r(&t, &tm);
    char buf[64];
    ::std::snprintf(buf, sizeof(buf), "%04d-%02d-%02dT%02d:%02d:%02d.%09lldZ",
                    tm.tm_year + 1900, tm.tm_mon + 1, tm.tm_mday, tm.tm_hour, tm.tm_min, tm.tm_sec,
                    static_cast<long long>(frac));
    return ::std::string(buf);
}

// The length of the well-formed UTF-8 sequence starting at s[i], or 0 when the bytes there
// are not one (a stray continuation byte, an overlong form, a surrogate, past U+10FFFF, or
// cut off by the end of the string).
static size_t utf8_len_(const ::std::string& s, size_t i) {
    const unsigned char c = static_cast<unsigned char>(s[i]);
    const size_t n = s.size();
    auto cont = [&](size_t k) { return k < n && (static_cast<unsigned char>(s[k]) & 0xC0) == 0x80; };
    if (c < 0x80) return 1;
    if (c >= 0xC2 && c <= 0xDF) return cont(i + 1) ? 2 : 0;
    if (c >= 0xE0 && c <= 0xEF) {
        if (!cont(i + 1) || !cont(i + 2)) return 0;
        const unsigned char c1 = static_cast<unsigned char>(s[i + 1]);
        if (c == 0xE0 && c1 < 0xA0) return 0;                // overlong
        if (c == 0xED && c1 > 0x9F) return 0;                // a UTF-16 surrogate
        return 3;
    }
    if (c >= 0xF0 && c <= 0xF4) {
        if (!cont(i + 1) || !cont(i + 2) || !cont(i + 3)) return 0;
        const unsigned char c1 = static_cast<unsigned char>(s[i + 1]);
        if (c == 0xF0 && c1 < 0x90) return 0;                // overlong
        if (c == 0xF4 && c1 > 0x8F) return 0;                // past U+10FFFF
        return 4;
    }
    return 0;
}

// The code point of the well-formed sequence at s[i] (of length len) when it is a C1 control
// or a bidirectional control, else 0.
static unsigned display_control_(const ::std::string& s, size_t i, size_t len) {
    const unsigned char c0 = static_cast<unsigned char>(s[i]);
    if (len == 2 && c0 == 0xC2) {
        const unsigned char c1 = static_cast<unsigned char>(s[i + 1]);
        if (c1 >= 0x80 && c1 <= 0x9F) return c1;
    }
    if (len == 3 && c0 == 0xE2) {
        const unsigned char c1 = static_cast<unsigned char>(s[i + 1]);
        const unsigned char c2 = static_cast<unsigned char>(s[i + 2]);
        if (c1 == 0x80 && c2 >= 0xAA && c2 <= 0xAE) return 0x2000u + c2 - 0x80u;
        if (c1 == 0x81 && c2 >= 0xA6 && c2 <= 0xA9) return 0x2040u + c2 - 0x80u;
    }
    return 0;
}

// `s` with every byte sequence that is not UTF-8 replaced by U+FFFD: what a text format
// that requires UTF-8 (the Prometheus exposition) can carry.
static ::std::string valid_utf8_(const ::std::string& s) {
    ::std::string out;
    out.reserve(s.size());
    for (size_t i = 0; i < s.size();) {
        const size_t len = utf8_len_(s, i);
        if (len == 0) { out += "\xEF\xBF\xBD"; ++i; continue; }
        out.append(s, i, len);
        i += len;
    }
    return out;
}

void append_json_string(::std::string& out, const ::std::string& s) {
    out += '"';
    for (size_t i = 0; i < s.size();) {
        const unsigned char c = static_cast<unsigned char>(s[i]);
        if (c < 0x80) {
            switch (c) {
                case '"':  out += "\\\""; break;
                case '\\': out += "\\\\"; break;
                case '\n': out += "\\n";  break;
                case '\r': out += "\\r";  break;
                case '\t': out += "\\t";  break;
                case '\b': out += "\\b";  break;
                case '\f': out += "\\f";  break;
                default:
                    if (c < 0x20 || c == 0x7F) {
                        char buf[8];
                        ::std::snprintf(buf, sizeof(buf), "\\u%04x", static_cast<unsigned>(c));
                        out += buf;
                    } else {
                        out += static_cast<char>(c);
                    }
            }
            ++i;
            continue;
        }
        const size_t len = utf8_len_(s, i);
        if (len == 0) { out += "\\ufffd"; ++i; continue; }  // not UTF-8: the replacement character
        // the C1 controls (U+0080–U+009F: an 8-bit terminal reads U+009B
        // as CSI) and the bidirectional controls (U+202A–U+202E, U+2066–U+2069: they reorder
        // what a reader sees) are written as \uXXXX escapes, like the C0 controls above. The
        // JSON still decodes to the same string; a terminal showing the line is not driven by it.
        if (const unsigned cp = display_control_(s, i, len)) {
            char buf[8];
            ::std::snprintf(buf, sizeof(buf), "\\u%04x", cp);
            out += buf;
            i += len;
            continue;
        }
        out.append(s, i, len);
        i += len;
    }
    out += '"';
}

// The shortest decimal text that reads back as exactly `v` (v is finite).
static void append_shortest_(::std::string& out, double v) {
    char buf[40];
    for (int precision = 15; precision <= 17; ++precision) {
        ::std::snprintf(buf, sizeof(buf), "%.*g", precision, v);
        if (precision == 17 || ::std::strtod(buf, nullptr) == v) break;
    }
    out += buf;
}

void append_json_double(::std::string& out, double v) {
    if (!::std::isfinite(v)) { out += "null"; return; }
    append_shortest_(out, v);
}

static void append_int_(::std::string& out, int64_t v) {
    char buf[24];
    ::std::snprintf(buf, sizeof(buf), "%lld", static_cast<long long>(v));
    out += buf;
}

// ── LogEvent ────────────────────────────────────────────────────────────────────────────────

::Yeet::Core::NonNull<LogEvent> LogEvent::named(const ::std::string& name) {
    return ::std::make_shared<LogEvent>(name);
}

LogEvent::Field& LogEvent::slot(const ::std::string& key) {
    for (auto& f : _fields) if (f.key == key) return f;
    _fields.emplace_back();
    _fields.back().key = key;
    return _fields.back();
}

void LogEvent::str(const ::std::string& key, const ::std::string& value) { Field& f = slot(key); f.kind = Kind::Str; f.s = value; }
void LogEvent::int_(const ::std::string& key, int64_t value)             { Field& f = slot(key); f.kind = Kind::Int; f.i = value; f.s.clear(); }
void LogEvent::float_(const ::std::string& key, double value)            { Field& f = slot(key); f.kind = Kind::Float; f.f = value; f.s.clear(); }
void LogEvent::bool_(const ::std::string& key, bool value)               { Field& f = slot(key); f.kind = Kind::Bool; f.b = value; f.s.clear(); }

bool LogEvent::has(const ::std::string& key) const {
    for (const auto& f : _fields) if (f.key == key) return true;
    return false;
}

void LogEvent::appendFields(::std::string& out, const ::std::vector<::std::string>& reserved) const {
    for (const auto& f : _fields) {
        out += ',';
        if (::std::find(reserved.begin(), reserved.end(), f.key) != reserved.end()) {
            // `field.<key>` must not land on a key the event also has
            // (fields `event` and `field.event` both came out as "field.event", a duplicate
            // key). Prefix again until the name is the event's alone.
            ::std::string renamed = "field." + f.key;
            while (has(renamed)) renamed = "field." + renamed;
            append_json_string(out, renamed);
        } else {
            append_json_string(out, f.key);
        }
        out += ':';
        switch (f.kind) {
            case Kind::Str:   append_json_string(out, f.s); break;
            case Kind::Int:   append_int_(out, f.i); break;
            case Kind::Float: append_json_double(out, f.f); break;
            case Kind::Bool:  out += f.b ? "true" : "false"; break;
        }
    }
}

::std::string LogEvent::toJSON() const {
    ::std::string out = "{\"event\":";
    append_json_string(out, _name);
    appendFields(out, {"event"});
    out += '}';
    return out;
}

// ── metrics: the cells ───────────────────────────────────────────────────────────────────

namespace detail {

static ::std::atomic<bool> g_stderr_warnings{true};

// Drops: counted always, reported on stderr once per reason. Shared by a meter and its
// instruments, so an instrument that outlives a private meter still has somewhere to count.
struct Diagnostics {
    ::std::atomic<int64_t> dropped{0};
    ::std::mutex mu;
    ::std::unordered_set<::std::string> warned;
    ::std::string last;

    // A drop whose reason this instrument has already reported: counted, nothing else.
    void count() noexcept { dropped.fetch_add(1, ::std::memory_order_relaxed); }

    void warn(const ::std::string& key, const ::std::string& message) {
        dropped.fetch_add(1, ::std::memory_order_relaxed);
        bool first = false;
        {
            ::std::lock_guard<::std::mutex> lk(mu);
            last = message;
            first = warned.insert(key).second;
        }
        if (first && g_stderr_warnings.load(::std::memory_order_relaxed)) {
            ::std::fprintf(stderr, "yeet: observe: %s (reported once; later ones are only counted)\n", message.c_str());
        }
    }
};

struct Series {
    ::std::vector<::std::string> labels;
    uint64_t hash = 0;
    ::std::atomic<int64_t> count{0};                       // counter total / histogram recordings
    ::std::atomic<double> value{0.0};                      // gauge reading / histogram sum
    ::std::unique_ptr<::std::atomic<int64_t>[]> buckets;   // histogram only: bounds.size() + 1

    Series(::std::vector<::std::string> l, uint64_t h, size_t nbuckets) : labels(::std::move(l)), hash(h) {
        if (nbuckets > 0) {
            buckets.reset(new ::std::atomic<int64_t>[nbuckets]);
            for (size_t i = 0; i < nbuckets; ++i) buckets[i].store(0, ::std::memory_order_relaxed);
        }
    }
};

// FNV-1a over the values, each followed by a separator byte no string content can forge
// the boundary of ("ab","c" and "a","bc" hash apart; equality is checked on the strings).
static uint64_t hash_values(const ::std::vector<::std::string>& values) noexcept {
    uint64_t h = 1469598103934665603ULL;
    for (const auto& v : values) {
        for (unsigned char c : v) { h ^= c; h *= 1099511628211ULL; }
        h ^= 0xFFu; h *= 1099511628211ULL;
    }
    return h;
}

struct Instrument {
    ::std::string name;
    InstrumentKind kind = InstrumentKind::Counter;
    ::std::vector<::std::string> keys;
    ::std::vector<double> bounds;                 // histogram: ascending upper bounds
    ::std::shared_ptr<Diagnostics> diag;
    int64_t limit = 2000;                         // most labelled series

    // Without labels: the one series. With labels: the table.
    ::std::unique_ptr<Series> base;
    size_t cap = 0;                               // a power of two, at least 2 × limit
    ::std::unique_ptr<::std::atomic<Series*>[]> slots;
    ::std::atomic<int64_t> used{0};

    size_t nbuckets() const { return kind == InstrumentKind::Histogram ? bounds.size() + 1 : 0; }

    void prepare() {
        if (keys.empty()) {
            base.reset(new Series({}, 0, nbuckets()));
            return;
        }
        cap = 16;
        while (cap < static_cast<size_t>(limit) * 2) cap <<= 1;
        slots.reset(new ::std::atomic<Series*>[cap]);
        for (size_t i = 0; i < cap; ++i) slots[i].store(nullptr, ::std::memory_order_relaxed);
    }

    ~Instrument() {
        for (size_t i = 0; i < cap; ++i) delete slots[i].load(::std::memory_order_relaxed);
    }

    void warn(const char* reason, const ::std::string& message) const {
        if (diag) diag->warn(name + "\x1f" + reason, message);
    }

    // a drop on the recording path. The first drop for a reason builds
    // its message and takes the diagnostics lock (it is reported, and becomes lastWarning);
    // every later one for the same reason is a single atomic add. Before, EVERY dropped
    // recording built the message string and took that lock — and "past the label limit" is
    // the path an unbounded label puts every request on, from every lane at once.
    enum Reason : uint32_t { R_COUNT = 1, R_LIMIT = 2, R_NEGATIVE = 4, R_NAN = 8, R_OVERFLOW = 16, R_NONFINITE = 32 };
    mutable ::std::atomic<uint32_t> reported{0};
    template <typename MakeMessage>
    void drop(Reason r, const char* reason, MakeMessage&& message) const {
        if (!diag) return;
        if (reported.load(::std::memory_order_relaxed) & r) { diag->count(); return; }
        reported.fetch_or(r, ::std::memory_order_relaxed);
        diag->warn(name + "\x1f" + reason, message());
    }

    // The series for these label values. Lock-free: a reader probes atomics; an insert is one
    // compare-exchange on an empty slot, and the loser of a race adopts the winner's series.
    // nullptr when the values do not fit — reported when `create` (a recording), silent for a read.
    Series* series(const ::std::vector<::std::string>& values, bool create) {
        if (values.size() != keys.size()) {
            if (create) {
                drop(R_COUNT, "count", [&] {
                    return "`" + name + "` takes " + ::std::to_string(keys.size()) + " label value(s) and was given " +
                           ::std::to_string(values.size()) + "; the recording was dropped";
                });
            }
            return nullptr;
        }
        if (keys.empty()) return base.get();
        const uint64_t h = hash_values(values);
        const size_t mask = cap - 1;
        for (size_t probe = 0; probe < cap; ++probe) {
            const size_t idx = (static_cast<size_t>(h) + probe) & mask;
            Series* s = slots[idx].load(::std::memory_order_acquire);
            if (s == nullptr) {
                if (!create) return nullptr;
                if (used.fetch_add(1, ::std::memory_order_relaxed) >= limit) {
                    used.fetch_sub(1, ::std::memory_order_relaxed);
                    drop(R_LIMIT, "limit", [&] {
                        return "`" + name + "` already has " + ::std::to_string(limit) +
                               " label value sets (the label limit); a new one was dropped. A label should have few "
                               "distinct values: a route or a status, not a user id";
                    });
                    return nullptr;
                }
                Series* fresh = new Series(values, h, nbuckets());
                Series* expected = nullptr;
                if (slots[idx].compare_exchange_strong(expected, fresh, ::std::memory_order_acq_rel, ::std::memory_order_acquire)) {
                    return fresh;
                }
                delete fresh;                                   // another lane took the slot first
                used.fetch_sub(1, ::std::memory_order_relaxed);
                s = expected;                                   // … maybe with this very series
            }
            if (s->hash == h && s->labels == values) return s;
        }
        return nullptr;                                         // unreachable: cap ≥ 2 × limit
    }

    template <typename F>
    void eachSeries(F&& f) const {
        if (base) { f(*base); return; }
        for (size_t i = 0; i < cap; ++i) {
            if (const Series* s = slots[i].load(::std::memory_order_acquire)) f(*s);
        }
    }
};

// Add `delta`; false — and the cell is left as it was — when the sum would be NaN (+Inf plus
// -Inf). : "a NaN is dropped" had a back door here.
static bool add_double(::std::atomic<double>& cell, double delta) noexcept {
    double cur = cell.load(::std::memory_order_relaxed);
    for (;;) {
        const double next = cur + delta;
        if (::std::isnan(next)) return false;
        if (cell.compare_exchange_weak(cur, next, ::std::memory_order_relaxed, ::std::memory_order_relaxed)) return true;
    }
}

// Add `n` (>= 0) to a counter cell. A counter that would pass INT64_MAX stays at INT64_MAX:
// false then. (: the add wrapped, and a counter read as a large negative
// number with nothing counted in `dropped`.) One atomic add on the ordinary path; the
// repair is a second store, so a reader may see the wrapped value for an instant.
static bool add_count(::std::atomic<int64_t>& cell, int64_t n) noexcept {
    const int64_t before = cell.fetch_add(n, ::std::memory_order_relaxed);
    if (before <= INT64_MAX - n) return true;
    cell.store(INT64_MAX, ::std::memory_order_relaxed);
    return false;
}

static void record_into(const Instrument& inst, Series& s, double v) noexcept {
    // The first bucket whose upper bound is >= v; past every bound is the overflow bucket.
    const size_t idx = static_cast<size_t>(::std::lower_bound(inst.bounds.begin(), inst.bounds.end(), v) - inst.bounds.begin());
    s.buckets[idx].fetch_add(1, ::std::memory_order_relaxed);
    add_double(s.value, v);                              // v is finite here (histogram_ok_)
    s.count.fetch_add(1, ::std::memory_order_relaxed);
}

}  // namespace detail

using detail::Instrument;
using detail::Series;

// One rule for "which series does this call mean": the bound one, else the unlabelled one.
static Series* target_(const ::std::shared_ptr<Instrument>& inst, Series* bound) {
    if (!inst) return nullptr;
    if (bound) return bound;
    static const ::std::vector<::std::string> none;
    return inst->series(none, true);
}
static Series* peek_(const ::std::shared_ptr<Instrument>& inst, Series* bound) {
    if (!inst) return nullptr;
    if (bound) return bound;
    return inst->base.get();
}

// ── MetricCounter ──────────────────────────────────────────────────────────────────────────────

void MetricCounter::inc() { incBy(1); }
static bool counter_ok_(const ::std::shared_ptr<Instrument>& inst, int64_t n) {
    if (!inst) return false;
    if (n < 0) {
        inst->drop(Instrument::R_NEGATIVE, "negative", [&] {
            return "`" + inst->name + "` is a counter and only goes up; an increment of " + ::std::to_string(n) +
                   " was dropped (a gauge goes both ways)";
        });
        return false;
    }
    return true;
}
static void counter_add_(const ::std::shared_ptr<Instrument>& inst, Series& s, int64_t n) {
    if (detail::add_count(s.count, n)) return;
    inst->drop(Instrument::R_OVERFLOW, "overflow", [&] {
        return "`" + inst->name + "` reached the largest value a counter can hold (9223372036854775807) and stays "
               "there; the increment that would have passed it was dropped";
    });
}
void MetricCounter::incBy(int64_t n) {
    if (!counter_ok_(_inst, n)) return;
    if (Series* s = target_(_inst, _bound)) counter_add_(_inst, *s, n);
}
void MetricCounter::incByAt(int64_t n, const ::std::vector<::std::string>& values) {
    if (!counter_ok_(_inst, n)) return;
    if (Series* s = _inst->series(values, true)) counter_add_(_inst, *s, n);
}
::Yeet::Core::NonNull<MetricCounter> MetricCounter::labelled(const ::std::vector<::std::string>& values) const {
    if (!_inst) return ::std::make_shared<MetricCounter>(nullptr, nullptr);
    Series* s = _inst->series(values, true);
    return s ? ::std::make_shared<MetricCounter>(_inst, s) : ::std::make_shared<MetricCounter>(nullptr, nullptr);
}
int64_t MetricCounter::value() const {
    const Series* s = peek_(_inst, _bound);
    return s ? s->count.load(::std::memory_order_relaxed) : 0;
}
int64_t MetricCounter::valueAt(const ::std::vector<::std::string>& values) const {
    const Series* s = _inst ? _inst->series(values, false) : nullptr;
    return s ? s->count.load(::std::memory_order_relaxed) : 0;
}
::std::string MetricCounter::get_name() const { return _inst ? _inst->name : ::std::string(); }

// ── MetricGauge ────────────────────────────────────────────────────────────────────────────────

static void nan_drop_(const ::std::shared_ptr<Instrument>& inst) {
    inst->drop(Instrument::R_NAN, "nan", [&] { return "`" + inst->name + "` was given NaN; the reading was dropped"; });
}
static bool gauge_ok_(const ::std::shared_ptr<Instrument>& inst, double v) {
    if (!inst) return false;
    if (::std::isnan(v)) { nan_drop_(inst); return false; }
    return true;
}
// A gauge's add: +Inf then -Inf would leave NaN in the cell, so that add is the one dropped.
static void gauge_add_(const ::std::shared_ptr<Instrument>& inst, Series& s, double delta) {
    if (detail::add_double(s.value, delta)) return;
    inst->drop(Instrument::R_NAN, "nan", [&] {
        return "`" + inst->name + "`: adding an infinite value to its opposite would leave NaN; the add was dropped";
    });
}
// A histogram takes finite values only: one infinite recording makes its sum infinite for
// good, and an opposite one makes it NaN.
static bool histogram_ok_(const ::std::shared_ptr<Instrument>& inst, double v) {
    if (!gauge_ok_(inst, v)) return false;
    if (::std::isinf(v)) {
        inst->drop(Instrument::R_NONFINITE, "nonfinite", [&] {
            return "`" + inst->name + "` was given an infinite value; a histogram records finite values, and the recording was dropped";
        });
        return false;
    }
    return true;
}
void MetricGauge::set(double v) {
    if (!gauge_ok_(_inst, v)) return;
    if (Series* s = target_(_inst, _bound)) s->value.store(v, ::std::memory_order_relaxed);
}
void MetricGauge::setAt(double v, const ::std::vector<::std::string>& values) {
    if (!gauge_ok_(_inst, v)) return;
    if (Series* s = _inst->series(values, true)) s->value.store(v, ::std::memory_order_relaxed);
}
void MetricGauge::add(double delta) {
    if (!gauge_ok_(_inst, delta)) return;
    if (Series* s = target_(_inst, _bound)) gauge_add_(_inst, *s, delta);
}
void MetricGauge::addAt(double delta, const ::std::vector<::std::string>& values) {
    if (!gauge_ok_(_inst, delta)) return;
    if (Series* s = _inst->series(values, true)) gauge_add_(_inst, *s, delta);
}
::Yeet::Core::NonNull<MetricGauge> MetricGauge::labelled(const ::std::vector<::std::string>& values) const {
    if (!_inst) return ::std::make_shared<MetricGauge>(nullptr, nullptr);
    Series* s = _inst->series(values, true);
    return s ? ::std::make_shared<MetricGauge>(_inst, s) : ::std::make_shared<MetricGauge>(nullptr, nullptr);
}
double MetricGauge::value() const {
    const Series* s = peek_(_inst, _bound);
    return s ? s->value.load(::std::memory_order_relaxed) : 0.0;
}
double MetricGauge::valueAt(const ::std::vector<::std::string>& values) const {
    const Series* s = _inst ? _inst->series(values, false) : nullptr;
    return s ? s->value.load(::std::memory_order_relaxed) : 0.0;
}
::std::string MetricGauge::get_name() const { return _inst ? _inst->name : ::std::string(); }

// ── MetricHistogram ────────────────────────────────────────────────────────────────────────────

void MetricHistogram::record(double v) {
    if (!histogram_ok_(_inst, v)) return;
    if (Series* s = target_(_inst, _bound)) detail::record_into(*_inst, *s, v);
}
void MetricHistogram::recordAt(double v, const ::std::vector<::std::string>& values) {
    if (!histogram_ok_(_inst, v)) return;
    if (Series* s = _inst->series(values, true)) detail::record_into(*_inst, *s, v);
}
::Yeet::Core::NonNull<MetricHistogram> MetricHistogram::labelled(const ::std::vector<::std::string>& values) const {
    if (!_inst) return ::std::make_shared<MetricHistogram>(nullptr, nullptr);
    Series* s = _inst->series(values, true);
    return s ? ::std::make_shared<MetricHistogram>(_inst, s) : ::std::make_shared<MetricHistogram>(nullptr, nullptr);
}
int64_t MetricHistogram::count() const {
    const Series* s = peek_(_inst, _bound);
    return s ? s->count.load(::std::memory_order_relaxed) : 0;
}
double MetricHistogram::sum() const {
    const Series* s = peek_(_inst, _bound);
    return s ? s->value.load(::std::memory_order_relaxed) : 0.0;
}
int64_t MetricHistogram::countAt(const ::std::vector<::std::string>& values) const {
    const Series* s = _inst ? _inst->series(values, false) : nullptr;
    return s ? s->count.load(::std::memory_order_relaxed) : 0;
}
::std::vector<double> MetricHistogram::bounds() const { return _inst ? _inst->bounds : ::std::vector<double>(); }
::std::vector<int64_t> MetricHistogram::bucketCounts() const {
    ::std::vector<int64_t> out;
    const Series* s = peek_(_inst, _bound);
    if (!s || !s->buckets) return out;
    const size_t n = _inst->nbuckets();
    out.reserve(n);
    for (size_t i = 0; i < n; ++i) out.push_back(s->buckets[i].load(::std::memory_order_relaxed));
    return out;
}
::std::string MetricHistogram::get_name() const { return _inst ? _inst->name : ::std::string(); }

// ── Meter ────────────────────────────────────────────────────────────────────────────────

static const ::std::vector<double>& default_bounds_() {
    static const ::std::vector<double> ladder{5, 10, 25, 50, 100, 250, 500, 1000, 2500, 5000, 10000};
    return ladder;
}

Meter::Meter() : _start_ns(epoch_nanos()), _diag(::std::make_shared<detail::Diagnostics>()) {}
Meter::~Meter() = default;

static ::std::mutex& shared_mu_() { static ::std::mutex m; return m; }
static ::std::shared_ptr<Meter>& shared_slot_() { static ::std::shared_ptr<Meter> m; return m; }

::Yeet::Core::NonNull<Meter> Meter::shared() {
    ::std::lock_guard<::std::mutex> lk(shared_mu_());
    auto& slot = shared_slot_();
    if (!slot) slot = ::std::make_shared<Meter>();
    return slot;
}
::Yeet::Core::NonNull<Meter> Meter::init() { return ::std::make_shared<Meter>(); }
void Meter::resetShared() {
    ::std::lock_guard<::std::mutex> lk(shared_mu_());
    shared_slot_().reset();
}
void Meter::setStderrWarnings(bool on) noexcept { detail::g_stderr_warnings.store(on, ::std::memory_order_relaxed); }

void Meter::warn(const ::std::string& key, const ::std::string& message) const { _diag->warn(key, message); }

static ::std::string prom_name_(const ::std::string& s, bool label);   // below, with the encoders

static const char* kind_name_(InstrumentKind k) {
    switch (k) {
        case InstrumentKind::Counter:   return "counter";
        case InstrumentKind::Gauge:     return "gauge";
        case InstrumentKind::Histogram: return "histogram";
    }
    return "instrument";
}

// The name of an existing instrument whose Prometheus text would run into that of a new
// instrument `name` of kind `kind`, or "". Two things collide: the sanitised names
// themselves, and a histogram's three series names (`x_bucket`, `x_sum`, `x_count`) with
// another instrument called exactly that.
static ::std::string prom_twin_(const ::std::unordered_map<::std::string, ::std::shared_ptr<Instrument>>& have,
                                const ::std::string& name, InstrumentKind kind) {
    auto spellings = [](const ::std::string& n, InstrumentKind k) {
        ::std::vector<::std::string> out{prom_name_(n, false)};
        if (k == InstrumentKind::Histogram) {
            out.push_back(out[0] + "_bucket"); out.push_back(out[0] + "_sum"); out.push_back(out[0] + "_count");
        }
        return out;
    };
    const auto mine = spellings(name, kind);
    for (const auto& kv : have) {
        for (const auto& theirs : spellings(kv.first, kv.second->kind)) {
            if (::std::find(mine.begin(), mine.end(), theirs) != mine.end()) return kv.first;
        }
    }
    return ::std::string();
}

// The instrument called `name`, created on first ask. nullptr — the caller then hands back an
// instrument that records nothing — when the name is empty or already means something else.
::std::shared_ptr<Instrument> Meter::obtain(const ::std::string& name, InstrumentKind kind,
                                            const ::std::vector<::std::string>& keys,
                                            const ::std::vector<double>* bounds) {
    if (name.empty()) {
        warn("\x1f" "empty", ::std::string("a ") + kind_name_(kind) + " needs a name; one asked for with an empty name records nothing");
        return nullptr;
    }
    {
        ::std::unordered_set<::std::string> seen;
        for (const auto& k : keys) {
            if (k.empty() || !seen.insert(k).second) {
                warn(name + "\x1f" "keys", "`" + name + "` was declared with an empty or repeated label key; it records nothing");
                return nullptr;
            }
        }
        // the Prometheus text spells a label key with [a-zA-Z0-9_] only,
        // so two keys that differ in another character ("a-b", "a_b") are ONE label there,
        // twice — and `le` is the label a histogram's buckets already carry. Either makes
        // the whole exposition invalid, so the declaration is refused here, where it can be
        // reported, rather than discovered by a scraper that rejects the page.
        ::std::unordered_set<::std::string> spelt;
        for (const auto& k : keys) {
            const ::std::string as = prom_name_(k, true);
            if (!spelt.insert(as).second) {
                warn(name + "\x1f" "keys", "`" + name + "` was declared with two label keys that are both written `" + as +
                                           "` in the Prometheus text; it records nothing");
                return nullptr;
            }
            if (kind == InstrumentKind::Histogram && as == "le") {
                warn(name + "\x1f" "keys", "`" + name + "` is a histogram, and `le` is the label its buckets carry; "
                                           "a histogram declared with a label key `" + k + "` records nothing");
                return nullptr;
            }
        }
    }
    // A histogram's buckets: finite, ascending, distinct. Anything unusable → the default ladder.
    ::std::vector<double> clean;
    bool fell_back = false;
    if (kind == InstrumentKind::Histogram) {
        if (bounds) {
            for (double b : *bounds) if (::std::isfinite(b)) clean.push_back(b);
            ::std::sort(clean.begin(), clean.end());
            clean.erase(::std::unique(clean.begin(), clean.end()), clean.end());
            if (clean.empty()) { clean = default_bounds_(); fell_back = true; }
        } else {
            clean = default_bounds_();
        }
    }

    ::std::shared_ptr<Instrument> inst;
    ::std::string clash;
    {
        ::std::lock_guard<::std::mutex> lk(_mu);
        auto it = _instruments.find(name);
        if (it != _instruments.end()) {
            const Instrument& have = *it->second;
            if (have.kind != kind) {
                clash = "`" + name + "` is already a " + kind_name_(have.kind) + "; asking for it as a " + kind_name_(kind) + " gives an instrument that records nothing";
            } else if (have.keys != keys) {
                clash = "`" + name + "` was first declared with different label keys; the second declaration records nothing";
            } else if (kind == InstrumentKind::Histogram && bounds && !fell_back && have.bounds != clean) {
                clash = "`" + name + "` was first declared with different buckets; the second declaration records nothing";
            } else {
                return it->second;
            }
        } else if (const ::std::string twin = prom_twin_(_instruments, name, kind); !twin.empty()) {
            // "http.requests" and "http_requests" are one metric family
            // in the Prometheus text; the second would be a duplicate `# TYPE` line.
            clash = "`" + name + "` is written `" + prom_name_(name, false) + "` in the Prometheus text, the same as the "
                    "existing `" + twin + "`; the second one records nothing";
        } else {
            inst = ::std::make_shared<Instrument>();
            inst->name = name;
            inst->kind = kind;
            inst->keys = keys;
            inst->bounds = ::std::move(clean);
            inst->diag = _diag;
            inst->limit = _label_limit;
            inst->prepare();
            _instruments.emplace(name, inst);
        }
    }
    if (!clash.empty()) { warn(name + "\x1f" "clash", clash); return nullptr; }
    if (fell_back) warn(name + "\x1f" "buckets", "`" + name + "` was given no usable bucket bounds; it uses the default buckets");
    return inst;
}

static const ::std::vector<::std::string>& no_keys_() { static const ::std::vector<::std::string> none; return none; }

::Yeet::Core::NonNull<MetricCounter> Meter::counter(const ::std::string& name) { return counterLabels(name, no_keys_()); }
::Yeet::Core::NonNull<MetricCounter> Meter::counterLabels(const ::std::string& name, const ::std::vector<::std::string>& keys) {
    return ::std::make_shared<MetricCounter>(obtain(name, InstrumentKind::Counter, keys, nullptr), nullptr);
}
::Yeet::Core::NonNull<MetricGauge> Meter::gauge(const ::std::string& name) { return gaugeLabels(name, no_keys_()); }
::Yeet::Core::NonNull<MetricGauge> Meter::gaugeLabels(const ::std::string& name, const ::std::vector<::std::string>& keys) {
    return ::std::make_shared<MetricGauge>(obtain(name, InstrumentKind::Gauge, keys, nullptr), nullptr);
}
::Yeet::Core::NonNull<MetricHistogram> Meter::histogram(const ::std::string& name) {
    return ::std::make_shared<MetricHistogram>(obtain(name, InstrumentKind::Histogram, no_keys_(), nullptr), nullptr);
}
::Yeet::Core::NonNull<MetricHistogram> Meter::histogramBuckets(const ::std::string& name, const ::std::vector<double>& bounds) {
    return ::std::make_shared<MetricHistogram>(obtain(name, InstrumentKind::Histogram, no_keys_(), &bounds), nullptr);
}
::Yeet::Core::NonNull<MetricHistogram> Meter::histogramLabels(const ::std::string& name, const ::std::vector<::std::string>& keys) {
    return ::std::make_shared<MetricHistogram>(obtain(name, InstrumentKind::Histogram, keys, nullptr), nullptr);
}
::Yeet::Core::NonNull<MetricHistogram> Meter::histogramBucketsLabels(const ::std::string& name, const ::std::vector<double>& bounds, const ::std::vector<::std::string>& keys) {
    return ::std::make_shared<MetricHistogram>(obtain(name, InstrumentKind::Histogram, keys, &bounds), nullptr);
}

void Meter::describe(const ::std::string& name, const ::std::string& help, const ::std::string& unit) {
    ::std::lock_guard<::std::mutex> lk(_mu);
    _described[name] = {help, unit};
}
void Meter::setServiceName(const ::std::string& name) { ::std::lock_guard<::std::mutex> lk(_mu); _service = name; }
void Meter::setLabelLimit(int64_t limit) {
    ::std::lock_guard<::std::mutex> lk(_mu);
    _label_limit = limit < 1 ? 1 : (limit > 1000000 ? 1000000 : limit);
}
int64_t Meter::get_dropped() const { return _diag->dropped.load(::std::memory_order_relaxed); }
::std::string Meter::get_lastWarning() const { ::std::lock_guard<::std::mutex> lk(_diag->mu); return _diag->last; }
int64_t Meter::get_instrumentCount() const { ::std::lock_guard<::std::mutex> lk(_mu); return static_cast<int64_t>(_instruments.size()); }
::std::string Meter::get_serviceName() const { ::std::lock_guard<::std::mutex> lk(_mu); return _service; }

Snapshot Meter::snapshot() const {
    Snapshot snap;
    ::std::vector<::std::shared_ptr<Instrument>> insts;
    ::std::unordered_map<::std::string, ::std::pair<::std::string, ::std::string>> described;
    {
        ::std::lock_guard<::std::mutex> lk(_mu);
        snap.service = _service;
        snap.start_ns = _start_ns;
        insts.reserve(_instruments.size());
        for (const auto& kv : _instruments) insts.push_back(kv.second);
        described = _described;
    }
    // The cells are read WITHOUT the meter's lock: recordings carry on while we copy.
    for (const auto& inst : insts) {
        InstrumentSnapshot is;
        is.name = inst->name;
        is.kind = inst->kind;
        is.keys = inst->keys;
        is.bounds = inst->bounds;
        if (auto d = described.find(inst->name); d != described.end()) { is.help = d->second.first; is.unit = d->second.second; }
        const size_t nb = inst->nbuckets();
        inst->eachSeries([&](const Series& s) {
            SeriesSnapshot ss;
            ss.labels = s.labels;
            ss.value = s.value.load(::std::memory_order_relaxed);
            if (nb > 0) {
                // A histogram's count is the sum of the buckets AS READ, so the snapshot agrees
                // with itself while other lanes keep recording (the sum may lead or lag by the
                // recordings in flight).
                ss.buckets.reserve(nb);
                int64_t total = 0;
                for (size_t i = 0; i < nb; ++i) {
                    const int64_t c = s.buckets[i].load(::std::memory_order_relaxed);
                    ss.buckets.push_back(c);
                    total += c;
                }
                ss.count = total;
            } else {
                ss.count = s.count.load(::std::memory_order_relaxed);
            }
            is.series.push_back(::std::move(ss));
        });
        ::std::sort(is.series.begin(), is.series.end(),
                    [](const SeriesSnapshot& a, const SeriesSnapshot& b) { return a.labels < b.labels; });
        snap.instruments.push_back(::std::move(is));
    }
    ::std::sort(snap.instruments.begin(), snap.instruments.end(),
                [](const InstrumentSnapshot& a, const InstrumentSnapshot& b) { return a.name < b.name; });
    return snap;
}

::std::string Meter::prometheusText() const { return prometheus_text(snapshot()); }
::std::string Meter::otlpJSON() const { return otlp_json(snapshot(), epoch_nanos()); }
::std::string Meter::otlpJSONAt(int64_t now_ns) const { return otlp_json(snapshot(), now_ns); }

// ── encoders ─────────────────────────────────────────────────────────────────────────────

// A legal Prometheus metric or label name: [a-zA-Z_:][a-zA-Z0-9_:]* (no `:` in a label name).
static ::std::string prom_name_(const ::std::string& s, bool label) {
    ::std::string out;
    out.reserve(s.size() + 1);
    for (size_t i = 0; i < s.size(); ++i) {
        const char c = s[i];
        const bool alpha = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_' || (!label && c == ':');
        const bool digit = (c >= '0' && c <= '9');
        if (i == 0 && digit) out += '_';
        out += (alpha || digit) ? c : '_';
    }
    if (out.empty()) out = "_";
    return out;
}

static void prom_value_(::std::string& out, double v) {
    if (::std::isnan(v)) { out += "NaN"; return; }
    if (::std::isinf(v)) { out += v > 0 ? "+Inf" : "-Inf"; return; }
    append_shortest_(out, v);
}

// `{k="v",…}` — values escaped as the format requires (backslash, quote, newline). `extra_key`
// adds one more pair (a histogram's `le`). Nothing at all when there are no pairs.
static void prom_labels_(::std::string& out, const ::std::vector<::std::string>& keys,
                         const ::std::vector<::std::string>& values,
                         const char* extra_key = nullptr, const ::std::string& extra_value = ::std::string()) {
    if (keys.empty() && !extra_key) return;
    out += '{';
    bool first = true;
    auto pair = [&](const ::std::string& k, const ::std::string& v) {
        if (!first) out += ',';
        first = false;
        out += k;
        out += "=\"";
        // the format requires UTF-8. A label value is often taken from
        // input (a route, a user agent); one byte that is not UTF-8 used to go out as it
        // came, and a scraper that checks rejects the whole page — every metric, not that
        // series. Such bytes are written as U+FFFD, as the OTLP encoder already does.
        const ::std::string clean = valid_utf8_(v);
        for (char c : clean) {
            if (c == '\\') out += "\\\\";
            else if (c == '"') out += "\\\"";
            else if (c == '\n') out += "\\n";
            else out += c;
        }
        out += '"';
    };
    for (size_t i = 0; i < keys.size() && i < values.size(); ++i) pair(prom_name_(keys[i], true), values[i]);
    if (extra_key) pair(extra_key, extra_value);
    out += '}';
}

::std::string prometheus_text(const Snapshot& snap) {
    ::std::string out;
    for (const auto& inst : snap.instruments) {
        const ::std::string name = prom_name_(inst.name, false);
        if (!inst.help.empty()) {
            out += "# HELP ";
            out += name;
            out += ' ';
            const ::std::string help = valid_utf8_(inst.help);
            for (char c : help) {                            // the format's escapes for a HELP line
                if (c == '\\') out += "\\\\";
                else if (c == '\n') out += "\\n";
                else out += c;
            }
            out += '\n';
        }
        out += "# TYPE ";
        out += name;
        out += ' ';
        out += kind_name_(inst.kind);
        out += '\n';
        for (const auto& s : inst.series) {
            if (inst.kind == InstrumentKind::Histogram) {
                int64_t running = 0;
                for (size_t i = 0; i < inst.bounds.size(); ++i) {
                    running += i < s.buckets.size() ? s.buckets[i] : 0;
                    ::std::string le;
                    prom_value_(le, inst.bounds[i]);
                    out += name; out += "_bucket";
                    prom_labels_(out, inst.keys, s.labels, "le", le);
                    out += ' '; append_int_(out, running); out += '\n';
                }
                out += name; out += "_bucket";
                prom_labels_(out, inst.keys, s.labels, "le", "+Inf");
                out += ' '; append_int_(out, s.count); out += '\n';
                out += name; out += "_sum";
                prom_labels_(out, inst.keys, s.labels);
                out += ' '; prom_value_(out, s.value); out += '\n';
                out += name; out += "_count";
                prom_labels_(out, inst.keys, s.labels);
                out += ' '; append_int_(out, s.count); out += '\n';
            } else {
                out += name;
                prom_labels_(out, inst.keys, s.labels);
                out += ' ';
                if (inst.kind == InstrumentKind::Counter) append_int_(out, s.count);
                else prom_value_(out, s.value);
                out += '\n';
            }
        }
    }
    return out;
}

// OTLP JSON (the proto3 JSON mapping) spells the doubles a JSON number cannot as strings.
// metrics wrote `null` for them while spans wrote these strings.
static void otlp_double_(::std::string& out, double v) {
    if (::std::isnan(v)) out += "\"NaN\"";
    else if (::std::isinf(v)) out += v > 0 ? "\"Infinity\"" : "\"-Infinity\"";
    else append_json_double(out, v);
}

// OTLP JSON spells a 64-bit integer as a string.
static void otlp_int_(::std::string& out, int64_t v) { out += '"'; append_int_(out, v); out += '"'; }

static void otlp_attributes_(::std::string& out, const ::std::vector<::std::string>& keys, const ::std::vector<::std::string>& values) {
    out += "\"attributes\":[";
    for (size_t i = 0; i < keys.size() && i < values.size(); ++i) {
        if (i) out += ',';
        out += "{\"key\":";
        append_json_string(out, keys[i]);
        out += ",\"value\":{\"stringValue\":";
        append_json_string(out, values[i]);
        out += "}}";
    }
    out += ']';
}

::std::string otlp_json(const Snapshot& snap, int64_t now_ns) {
    ::std::string out = "{\"resourceMetrics\":[{\"resource\":{\"attributes\":[";
    if (!snap.service.empty()) {
        out += "{\"key\":\"service.name\",\"value\":{\"stringValue\":";
        append_json_string(out, snap.service);
        out += "}}";
    }
    out += "]},\"scopeMetrics\":[{\"scope\":{\"name\":\"Yeet.Foundation.Observe\"},\"metrics\":[";
    bool first_metric = true;
    for (const auto& inst : snap.instruments) {
        if (!first_metric) out += ',';
        first_metric = false;
        out += "{\"name\":";
        append_json_string(out, inst.name);
        if (!inst.help.empty()) { out += ",\"description\":"; append_json_string(out, inst.help); }
        if (!inst.unit.empty()) { out += ",\"unit\":"; append_json_string(out, inst.unit); }
        switch (inst.kind) {
            case InstrumentKind::Counter:   out += ",\"sum\":{\"aggregationTemporality\":2,\"isMonotonic\":true,\"dataPoints\":["; break;
            case InstrumentKind::Gauge:     out += ",\"gauge\":{\"dataPoints\":["; break;
            case InstrumentKind::Histogram: out += ",\"histogram\":{\"aggregationTemporality\":2,\"dataPoints\":["; break;
        }
        bool first_point = true;
        for (const auto& s : inst.series) {
            if (!first_point) out += ',';
            first_point = false;
            out += '{';
            otlp_attributes_(out, inst.keys, s.labels);
            if (inst.kind != InstrumentKind::Gauge) { out += ",\"startTimeUnixNano\":"; otlp_int_(out, snap.start_ns); }
            out += ",\"timeUnixNano\":"; otlp_int_(out, now_ns);
            if (inst.kind == InstrumentKind::Counter) {
                out += ",\"asInt\":"; otlp_int_(out, s.count);
            } else if (inst.kind == InstrumentKind::Gauge) {
                out += ",\"asDouble\":"; otlp_double_(out, s.value);
            } else {
                out += ",\"count\":"; otlp_int_(out, s.count);
                out += ",\"sum\":"; otlp_double_(out, s.value);
                out += ",\"bucketCounts\":[";
                for (size_t i = 0; i < s.buckets.size(); ++i) { if (i) out += ','; otlp_int_(out, s.buckets[i]); }
                out += "],\"explicitBounds\":[";
                for (size_t i = 0; i < inst.bounds.size(); ++i) { if (i) out += ','; append_json_double(out, inst.bounds[i]); }
                out += ']';
            }
            out += '}';
        }
        out += "]}}";
    }
    out += "]}]}]}";
    return out;
}


// ── tracing (phase 1.5) ──────────────────────────────────────────────────────────────────

namespace {

// Ids: a per-thread splitmix64 stream, seeded once per thread from the OS's entropy, the
// clock and the thread's own address. Ids need to be unique, not unguessable.
uint64_t next_id_() noexcept {
    static thread_local uint64_t state = 0;
    static thread_local bool seeded = false;
    if (!seeded) {
        uint64_t seed = static_cast<uint64_t>(epoch_nanos());
        try {
            ::std::random_device rd;
            seed ^= (static_cast<uint64_t>(rd()) << 32) ^ static_cast<uint64_t>(rd());
        } catch (...) {}
        seed ^= reinterpret_cast<uintptr_t>(&state) * 0x9E3779B97F4A7C15ULL;
        state = seed;
        seeded = true;
    }
    uint64_t z;
    do {
        state += 0x9E3779B97F4A7C15ULL;
        z = state;
        z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ULL;
        z = (z ^ (z >> 27)) * 0x94D049BB133111EBULL;
        z ^= z >> 31;
    } while (z == 0);                                    // an all-zero id means "none"
    return z;
}

int64_t monotonic_nanos_() noexcept {
    struct timespec ts{};
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return static_cast<int64_t>(ts.tv_sec) * 1000000000LL + static_cast<int64_t>(ts.tv_nsec);
}

void append_hex64_(::std::string& out, uint64_t v) {
    char buf[20];
    ::std::snprintf(buf, sizeof(buf), "%016llx", static_cast<unsigned long long>(v));
    out += buf;
}

bool parse_hex_(const ::std::string& s, size_t at, size_t digits, uint64_t& out) noexcept {
    uint64_t v = 0;
    for (size_t i = 0; i < digits; ++i) {
        const char c = s[at + i];
        uint64_t d;
        if (c >= '0' && c <= '9') d = static_cast<uint64_t>(c - '0');
        else if (c >= 'a' && c <= 'f') d = static_cast<uint64_t>(c - 'a' + 10);
        else return false;                               // the header is lower-case hex only
        v = (v << 4) | d;
    }
    out = v;
    return true;
}

// The spans open on THIS thread, innermost last. Ids only — never a pointer to a span — so
// an entry can go stale but can never dangle.
struct OpenSpan {
    const Tracer* tracer;
    uint64_t trace_hi, trace_lo, span_id;
    bool sampled;                                        // children take the trace's sampling decision
    ::std::shared_ptr<::std::atomic<bool>> open;         // false once the span has ended, on any thread
};
::std::vector<OpenSpan>& open_spans_() {
    static thread_local ::std::vector<OpenSpan> stack;
    return stack;
}
// The innermost span of `tracer` still open on this thread, or nullptr. Entries whose span
// has ended elsewhere (ended or let go on another thread) are swept out on the way.
const OpenSpan* current_open_(const Tracer* tracer) {
    auto& stack = open_spans_();
    for (size_t i = stack.size(); i-- > 0;) {
        if (!stack[i].open->load(::std::memory_order_acquire)) {
            stack.erase(stack.begin() + static_cast<::std::ptrdiff_t>(i));
            continue;
        }
        if (stack[i].tracer == tracer) return &stack[i];
    }
    return nullptr;
}

}  // namespace

::std::string format_traceparent(uint64_t trace_hi, uint64_t trace_lo, uint64_t span_id, bool sampled) {
    ::std::string out = "00-";
    append_hex64_(out, trace_hi);
    append_hex64_(out, trace_lo);
    out += '-';
    append_hex64_(out, span_id);
    out += sampled ? "-01" : "-00";
    return out;
}

bool parse_traceparent(const ::std::string& text, uint64_t& trace_hi, uint64_t& trace_lo, uint64_t& span_id) {
    bool sampled = true;
    return parse_traceparent(text, trace_hi, trace_lo, span_id, sampled);
}

bool parse_traceparent(const ::std::string& text, uint64_t& trace_hi, uint64_t& trace_lo, uint64_t& span_id, bool& sampled) {
    // version(2) - trace id(32) - parent id(16) - flags(2)  =  55 characters
    if (text.size() != 55 || text[2] != '-' || text[35] != '-' || text[52] != '-') return false;
    uint64_t version = 0, flags = 0, hi = 0, lo = 0, id = 0;
    if (!parse_hex_(text, 0, 2, version) || version == 0xff) return false;
    if (!parse_hex_(text, 3, 16, hi) || !parse_hex_(text, 19, 16, lo) || !parse_hex_(text, 36, 16, id)) return false;
    if (!parse_hex_(text, 53, 2, flags)) return false;
    if ((hi == 0 && lo == 0) || id == 0) return false;   // all-zero ids are invalid by definition
    trace_hi = hi; trace_lo = lo; span_id = id;
    sampled = (flags & 0x01u) != 0;                      // bit 0 of trace-flags: the caller recorded this trace
    return true;
}

// ── TraceSpan ──

TraceSpan::TraceSpan(::std::shared_ptr<Tracer> tracer, SpanRecord record, int64_t monotonic_start_ns,
                     ::std::shared_ptr<::std::atomic<bool>> open)
    : _tracer(::std::move(tracer)), _rec(::std::move(record)), _mono_start(monotonic_start_ns), _open(::std::move(open)) {}

TraceSpan::~TraceSpan() {
    if (!_ended) end();                                  // let go without `end`: it ends here
}

LogEvent::Field& TraceSpan::slot(const ::std::string& key) {
    for (auto& f : _rec.attributes) if (f.key == key) return f;
    _rec.attributes.emplace_back();
    _rec.attributes.back().key = key;
    return _rec.attributes.back();
}
void TraceSpan::str(const ::std::string& key, const ::std::string& value) { if (_ended) return; auto& f = slot(key); f.kind = LogEvent::Kind::Str; f.s = value; }
void TraceSpan::int_(const ::std::string& key, int64_t value)             { if (_ended) return; auto& f = slot(key); f.kind = LogEvent::Kind::Int; f.i = value; f.s.clear(); }
void TraceSpan::float_(const ::std::string& key, double value)            { if (_ended) return; auto& f = slot(key); f.kind = LogEvent::Kind::Float; f.f = value; f.s.clear(); }
void TraceSpan::bool_(const ::std::string& key, bool value)               { if (_ended) return; auto& f = slot(key); f.kind = LogEvent::Kind::Bool; f.b = value; f.s.clear(); }
void TraceSpan::setError(const ::std::string& message) {
    if (_ended) return;
    _rec.error = true;
    _rec.error_message = message;
}

void TraceSpan::end() {
    if (_ended) return;
    _ended = true;
    if (_open) _open->store(false, ::std::memory_order_release);   // no longer anyone's parent, on any thread
    // The duration comes from the monotonic clock, so a wall clock stepped mid-span cannot
    // produce a span that ends before it starts.
    int64_t elapsed = monotonic_nanos_() - _mono_start;
    if (elapsed < 0) elapsed = 0;
    _rec.end_ns = _rec.start_ns + elapsed;
    if (!_tracer) return;
    _tracer->closed(_rec.span_id);
    if (!_rec.sampled) return;                           // its trace is not being recorded: nothing to export
    SpanRecord out;
    out.trace_hi = _rec.trace_hi; out.trace_lo = _rec.trace_lo;
    out.span_id = _rec.span_id;   out.parent_id = _rec.parent_id;
    out.name = _rec.name;                                // kept: the getters still answer after end
    out.start_ns = _rec.start_ns; out.end_ns = _rec.end_ns;
    out.attributes = ::std::move(_rec.attributes);
    _rec.attributes.clear();
    out.error = _rec.error;
    out.error_message = _rec.error_message;
    _tracer->finish(::std::move(out));
}

::std::string TraceSpan::get_traceId() const { ::std::string o; append_hex64_(o, _rec.trace_hi); append_hex64_(o, _rec.trace_lo); return o; }
::std::string TraceSpan::get_spanId() const { ::std::string o; append_hex64_(o, _rec.span_id); return o; }
::std::string TraceSpan::get_parentSpanId() const {
    ::std::string o;
    if (_rec.parent_id != 0) append_hex64_(o, _rec.parent_id);
    return o;
}
::std::string TraceSpan::get_traceparent() const { return format_traceparent(_rec.trace_hi, _rec.trace_lo, _rec.span_id, _rec.sampled); }

// ── Tracer ──

static ::std::mutex& shared_tracer_mu_() { static ::std::mutex m; return m; }
static ::std::shared_ptr<Tracer>& shared_tracer_slot_() { static ::std::shared_ptr<Tracer> t; return t; }

::Yeet::Core::NonNull<Tracer> Tracer::shared() {
    ::std::lock_guard<::std::mutex> lk(shared_tracer_mu_());
    auto& slot = shared_tracer_slot_();
    if (!slot) slot = ::std::make_shared<Tracer>();
    return slot;
}
::Yeet::Core::NonNull<Tracer> Tracer::init() { return ::std::make_shared<Tracer>(); }
void Tracer::resetShared() {
    ::std::lock_guard<::std::mutex> lk(shared_tracer_mu_());
    shared_tracer_slot_().reset();
}

::Yeet::Core::NonNull<TraceSpan> Tracer::begin(const ::std::string& name, uint64_t trace_hi, uint64_t trace_lo, uint64_t parent_id, bool sampled) {
    _started.fetch_add(1, ::std::memory_order_relaxed);
    SpanRecord rec;
    rec.trace_hi = trace_hi; rec.trace_lo = trace_lo;
    rec.span_id = next_id_();
    rec.parent_id = parent_id;
    rec.name = name;
    rec.start_ns = epoch_nanos();
    rec.sampled = sampled;
    auto open = ::std::make_shared<::std::atomic<bool>>(true);
    open_spans_().push_back(OpenSpan{this, trace_hi, trace_lo, rec.span_id, sampled, open});
    // weak_from_this: a Tracer a C++ caller put on the stack has no owner to share; its
    // spans then record nothing rather than throw.
    return ::std::make_shared<TraceSpan>(weak_from_this().lock(), ::std::move(rec), monotonic_nanos_(), ::std::move(open));
}

::Yeet::Core::NonNull<TraceSpan> Tracer::start(const ::std::string& name) {
    if (const OpenSpan* parent = current_open_(this)) {
        const uint64_t hi = parent->trace_hi, lo = parent->trace_lo, id = parent->span_id;   // copied: begin() grows the stack
        const bool sampled = parent->sampled;
        return begin(name, hi, lo, id, sampled);
    }
    return begin(name, next_id_(), next_id_(), 0, true);  // nothing open here: a root, a new trace
}

// a root span whatever is open on this lane. `start:` takes its parent
// from the lane's most recent open span, which is right inside one uninterrupted piece of
// work and wrong on a lane that interleaves several (a reactor serving two requests: the
// second request's span became a child of the first). A handler that begins a new piece of
// work says so with this.
::Yeet::Core::NonNull<TraceSpan> Tracer::startRoot(const ::std::string& name) {
    return begin(name, next_id_(), next_id_(), 0, true);
}

::Yeet::Core::NonNull<TraceSpan> Tracer::startFrom(const ::std::string& name, const ::std::string& traceparent) {
    uint64_t hi = 0, lo = 0, parent = 0;
    bool sampled = true;
    // the caller's sampling decision is kept. A context that says "not
    // recorded" (flags 00) gives a span that is not exported and that passes `-00` on; it
    // used to be recorded here and handed on as `-01`.
    if (parse_traceparent(traceparent, hi, lo, parent, sampled)) return begin(name, hi, lo, parent, sampled);
    return begin(name, next_id_(), next_id_(), 0, true); // "" or not a traceparent: no parent, not an error
}

::std::string Tracer::currentTraceparent() const {
    if (const OpenSpan* cur = current_open_(this)) return format_traceparent(cur->trace_hi, cur->trace_lo, cur->span_id, cur->sampled);
    return ::std::string();
}

void Tracer::closed(uint64_t span_id) noexcept {
    auto& stack = open_spans_();
    for (size_t i = stack.size(); i-- > 0;) {            // innermost first: the usual case is the top
        if (stack[i].tracer == this && stack[i].span_id == span_id) {
            stack.erase(stack.begin() + static_cast<::std::ptrdiff_t>(i));
            return;
        }
    }
}

void Tracer::finish(SpanRecord&& record) {
    int64_t limit = 0;
    {
        ::std::lock_guard<::std::mutex> lk(_mu);
        if (static_cast<int64_t>(_finished.size()) < _limit) {
            _finished.push_back(::std::move(record));
            return;
        }
        limit = _limit;
    }
    _dropped.fetch_add(1, ::std::memory_order_relaxed);
    // say so, once per time the buffer fills (the next drain re-arms it).
    // A dropped metric recording was reported on stderr; a dropped span was only counted, so
    // a service past the buffer's rate lost most of its traces with nothing to notice it by.
    if (!_drop_reported.exchange(true, ::std::memory_order_relaxed) &&
        detail::g_stderr_warnings.load(::std::memory_order_relaxed)) {
        ::std::fprintf(stderr, "yeet: observe: the tracer's buffer is full (%lld finished spans waiting); spans that end "
                               "now are dropped until it is exported. Export more often, raise setBufferLimit:, or "
                               "record fewer spans (reported once each time the buffer fills; `dropped` counts them)\n",
                       static_cast<long long>(limit));
    }
}

::std::vector<SpanRecord> Tracer::drain() {
    ::std::vector<SpanRecord> out;
    ::std::lock_guard<::std::mutex> lk(_mu);
    out.swap(_finished);
    _drop_reported.store(false, ::std::memory_order_relaxed);
    return out;
}

int64_t Tracer::bufferLimit() const { ::std::lock_guard<::std::mutex> lk(_mu); return _limit; }

void Tracer::setServiceName(const ::std::string& name) { ::std::lock_guard<::std::mutex> lk(_mu); _service = name; }
void Tracer::setBufferLimit(int64_t limit) {
    ::std::lock_guard<::std::mutex> lk(_mu);
    _limit = limit < 1 ? 1 : (limit > 10000000 ? 10000000 : limit);
}
int64_t Tracer::get_finished() const { ::std::lock_guard<::std::mutex> lk(_mu); return static_cast<int64_t>(_finished.size()); }
int64_t Tracer::get_dropped() const { return _dropped.load(::std::memory_order_relaxed); }
int64_t Tracer::get_started() const { return _started.load(::std::memory_order_relaxed); }
::std::string Tracer::get_serviceName() const { ::std::lock_guard<::std::mutex> lk(_mu); return _service; }

::std::string Tracer::otlpJSON() {
    const ::std::string service = get_serviceName();
    return otlp_traces_json(service, drain());
}

::std::string otlp_traces_json(const ::std::string& service, const ::std::vector<SpanRecord>& spans) {
    ::std::string out = "{\"resourceSpans\":[{\"resource\":{\"attributes\":[";
    if (!service.empty()) {
        out += "{\"key\":\"service.name\",\"value\":{\"stringValue\":";
        append_json_string(out, service);
        out += "}}";
    }
    out += "]},\"scopeSpans\":[{\"scope\":{\"name\":\"Yeet.Foundation.Observe\"},\"spans\":[";
    bool first = true;
    for (const auto& s : spans) {
        if (!first) out += ',';
        first = false;
        out += "{\"traceId\":\"";
        append_hex64_(out, s.trace_hi);
        append_hex64_(out, s.trace_lo);
        out += "\",\"spanId\":\"";
        append_hex64_(out, s.span_id);
        out += '"';
        if (s.parent_id != 0) {
            out += ",\"parentSpanId\":\"";
            append_hex64_(out, s.parent_id);
            out += '"';
        }
        out += ",\"name\":";
        append_json_string(out, s.name);
        out += ",\"kind\":1,\"startTimeUnixNano\":";     // 1 = SPAN_KIND_INTERNAL
        otlp_int_(out, s.start_ns);
        out += ",\"endTimeUnixNano\":";
        otlp_int_(out, s.end_ns);
        out += ",\"attributes\":[";
        bool first_attr = true;
        for (const auto& f : s.attributes) {
            if (!first_attr) out += ',';
            first_attr = false;
            out += "{\"key\":";
            append_json_string(out, f.key);
            out += ",\"value\":{";
            switch (f.kind) {
                case LogEvent::Kind::Str:  out += "\"stringValue\":"; append_json_string(out, f.s); break;
                case LogEvent::Kind::Int:  out += "\"intValue\":"; otlp_int_(out, f.i); break;
                case LogEvent::Kind::Bool: out += f.b ? "\"boolValue\":true" : "\"boolValue\":false"; break;
                case LogEvent::Kind::Float:
                    out += "\"doubleValue\":";
                    otlp_double_(out, f.f);
                    break;
            }
            out += "}}";
        }
        out += ']';
        if (s.error) {
            out += ",\"status\":{\"code\":2,\"message\":";   // 2 = STATUS_CODE_ERROR
            append_json_string(out, s.error_message);
            out += '}';
        }
        out += '}';
    }
    out += "]}]}]}";
    return out;
}

}  // namespace Yeet::Foundation::Observe
