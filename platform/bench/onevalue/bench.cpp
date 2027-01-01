// bench.cpp — Project Onevalue, phase 0: raw representations vs the tagged Value.
// SPDX-License-Identifier: GPL-3.0-or-later
//
// NOT SHIPPED. Answers handoff §7 phase 0, which gates D2 / D3 / D7:
//   (a) fib(35)                 — call-heavy Int arithmetic
//   (b) a lexer-shaped loop     — what Cursor.advance / skipWhitespace / token slicing do:
//                                 charAt: (a 1-byte String per character), == "\n",
//                                 whitespace membership, substringFrom:to:, Int counters
//   (c) String pass-by-value    — today's std::string copy vs a refcounted / inline Value
//   (d) Array sum               — vector<int64_t> / vector<std::any> / vector<Value>
//
// Every variant in a group computes the same checksum; the run aborts if they differ.
// Results are ratios against today's representation. Absolute ns are printed for
// orientation only — the gate, if this ever joins one, must be on the ratio (§10).
//
// Build with the project's own flags (run.sh does): g++ -std=c++17 -fwrapv -O2 + hardening.

#include "value.h"
#include <any>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <functional>
#include <memory>
#include <string>
#include <vector>
#include <algorithm>

using ov::Value;
using ov::raw_add;
using ov::raw_sub;

#define NOINLINE __attribute__((noinline))

template <class T> inline void sink(const T& v) { asm volatile("" : : "g"(&v) : "memory"); }

static double time_ns(const std::function<uint64_t()>& f, uint64_t& out, int reps) {
    double best = 1e300;
    for (int r = 0; r < reps; ++r) {
        auto t0 = std::chrono::steady_clock::now();
        uint64_t c = f();
        auto t1 = std::chrono::steady_clock::now();
        sink(c);
        out = c;
        best = std::min(best, std::chrono::duration<double, std::nano>(t1 - t0).count());
    }
    return best;
}

struct Row { const char* name; double ns; uint64_t check; };

static void report(const char* group, const char* unit, const std::vector<Row>& rows, const char* baseline_note) {
    std::printf("\n### %s\n\n", group);
    std::printf("| variant | %s | ratio vs today |\n|---|---:|---:|\n", unit);
    double base = rows[0].ns;
    for (auto& r : rows)
        std::printf("| %s | %.1f | %.2fx |\n", r.name, r.ns, r.ns / base);
    bool ok = true;
    for (auto& r : rows) if (r.check != rows[0].check) ok = false;
    if (!ok) {
        std::printf("\n**CHECKSUM MISMATCH** in %s:\n", group);
        for (auto& r : rows) std::printf("  %s = %llu\n", r.name, (unsigned long long)r.check);
        std::exit(2);
    }
    std::printf("\n%s\n", baseline_note);
}

// ───────────────────────── (a) fib ─────────────────────────
NOINLINE static int64_t fib_unchecked(int64_t n) { return n < 2 ? n : fib_unchecked(n - 1) + fib_unchecked(n - 2); }
NOINLINE static int64_t fib_checked(int64_t n) {
    if (n < 2) return n;
    return raw_add(fib_checked(raw_sub(n, 1)), fib_checked(raw_sub(n, 2)));
}
static const Value V_ONE = Value::int_(1), V_TWO = Value::int_(2);
NOINLINE static Value fib_value(const Value& n) {
    if (n < V_TWO) return n;
    return fib_value(n - V_ONE) + fib_value(n - V_TWO);
}

static void bench_fib() {
    const int64_t N = 32;
    std::vector<Row> rows;
    uint64_t c;
    double ns;
    ns = time_ns([&] { return (uint64_t)fib_checked(N); }, c, 3);
    rows.push_back({"today: raw int64_t, checked + - (B5)", ns / 1e6, c});
    ns = time_ns([&] { return (uint64_t)fib_unchecked(N); }, c, 3);
    rows.push_back({"raw int64_t, unchecked (pre-B5, for scale)", ns / 1e6, c});
    ns = time_ns([&] { return (uint64_t)fib_value(Value::int_(N)).asInt(); }, c, 3);
    rows.push_back({"Value: tag check + checked + -", ns / 1e6, c});
    report("(a) fib(32) — recursive Int arithmetic", "ms per call", rows,
           "D2 input: the Value row vs the first row is the cost of boxing every Int.");
}

// ───────────────────────── (b) lexer-shaped loop ─────────────────────────
static std::string make_source(size_t target_bytes) {
    // identifiers, operators, numbers, spaces, tabs, newlines — roughly Yeet-shaped
    static const char* words[] = {"self", "cur", "advance", "pos", "line", "col", "charAt", "String", "Int",
                                  "return", "if", "else", "until", "const", "ch", "len", "src", "tok", "x1", "y_2"};
    static const char* puncts[] = {" = ", " + ", "; ", ": ", "[", "]", "(", ")", " == ", " { ", " } "};
    std::string s;
    uint32_t seed = 12345;
    auto rnd = [&] { seed = seed * 1103515245u + 12345u; return seed >> 16; };
    while (s.size() < target_bytes) {
        for (int k = 0; k < 8; ++k) {
            s += words[rnd() % 20];
            s += puncts[rnd() % 11];
            if (rnd() % 5 == 0) s += std::to_string(rnd() % 1000);
            if (rnd() % 7 == 0) s += '\t';
        }
        s += '\n';
    }
    return s;
}

static inline bool is_ident_byte(char c) {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_';
}

// today: std::string everywhere, by value from charAt:/substringFrom:to:, Ints raw+checked
NOINLINE static std::string today_charAt(const std::string& s, int64_t idx) {
    int64_t sz = (int64_t)s.size();
    if (idx < 0 || idx >= sz) throw ov::Exception("String.charAt: index out of bounds");
    return std::string(1, s[(size_t)idx]);
}
NOINLINE static std::string today_substr(const std::string& s, int64_t a, int64_t b) {
    int64_t sz = (int64_t)s.size();
    if (a < 0 || a > sz) throw ov::Exception("start");
    if (b < a || b > sz) throw ov::Exception("end");
    return s.substr((size_t)a, (size_t)(b - a));
}
static uint64_t lex_today(const std::string& src) {
    const std::string ws = " \t\r\n";
    int64_t pos = 0, line = 1, col = 1, len = (int64_t)src.size();
    uint64_t check = 0;
    while (pos < len) {
        std::string ch = today_charAt(src, pos);
        pos = raw_add(pos, 1);
        if (ch == "\n") { line = raw_add(line, 1); col = 1; } else { col = raw_add(col, 1); }
        if (ws.find(ch) != std::string::npos) continue;
        if (is_ident_byte(ch[0])) {
            int64_t start = raw_sub(pos, 1);
            while (pos < len) {
                std::string c2 = today_charAt(src, pos);
                if (!is_ident_byte(c2[0])) break;
                pos = raw_add(pos, 1); col = raw_add(col, 1);
            }
            std::string tok = today_substr(src, start, pos);
            check = check * 31 + (uint64_t)tok.size() * 7 + (unsigned char)tok[0];
        } else {
            check = check * 31 + (unsigned char)ch[0];
        }
    }
    return check ^ ((uint64_t)line << 40) ^ ((uint64_t)col << 20);
}

// Value everywhere: Ints and Strings are Values. `small` selects inline small strings.
NOINLINE static Value v_charAt(const Value& s, const Value& idx, int small) { return s.charAt(idx.asInt(), small); }
NOINLINE static Value v_substr(const Value& s, const Value& a, const Value& b, int small) {
    return s.substringFromTo(a.asInt(), b.asInt(), small);
}
static uint64_t lex_value(const Value& src, int small) {
    const Value ws = Value::str(" \t\r\n", 4, small);
    const Value NL = Value::str("\n", 1, small);
    const Value one = Value::int_(1);
    Value pos = Value::int_(0), line = Value::int_(1), col = Value::int_(1);
    const Value len = Value::int_(src.length());
    uint64_t check = 0;
    while (pos < len) {
        Value ch = v_charAt(src, pos, small);
        pos = pos + one;
        if (ch == NL) { line = line + one; col = one; } else { col = col + one; }
        if (ws.containsByte(ch.sdata()[0])) continue;
        if (is_ident_byte(ch.sdata()[0])) {
            Value start = pos - one;
            while (pos < len) {
                Value c2 = v_charAt(src, pos, small);
                if (!is_ident_byte(c2.sdata()[0])) break;
                pos = pos + one; col = col + one;
            }
            Value tok = v_substr(src, start, pos, small);
            check = check * 31 + (uint64_t)tok.length() * 7 + (unsigned char)tok.sdata()[0];
        } else {
            check = check * 31 + (unsigned char)ch.sdata()[0];
        }
    }
    return check ^ ((uint64_t)line.asInt() << 40) ^ ((uint64_t)col.asInt() << 20);
}

// Hybrid (D2 "keep the raw path"): Ints raw+checked, Strings are Values.
NOINLINE static Value h_charAt(const Value& s, int64_t idx, int small) { return s.charAt(idx, small); }
NOINLINE static Value h_substr(const Value& s, int64_t a, int64_t b, int small) { return s.substringFromTo(a, b, small); }
static uint64_t lex_hybrid(const Value& src, int small) {
    const Value ws = Value::str(" \t\r\n", 4, small);
    const Value NL = Value::str("\n", 1, small);
    int64_t pos = 0, line = 1, col = 1, len = src.length();
    uint64_t check = 0;
    while (pos < len) {
        Value ch = h_charAt(src, pos, small);
        pos = raw_add(pos, 1);
        if (ch == NL) { line = raw_add(line, 1); col = 1; } else { col = raw_add(col, 1); }
        if (ws.containsByte(ch.sdata()[0])) continue;
        if (is_ident_byte(ch.sdata()[0])) {
            int64_t start = raw_sub(pos, 1);
            while (pos < len) {
                Value c2 = h_charAt(src, pos, small);
                if (!is_ident_byte(c2.sdata()[0])) break;
                pos = raw_add(pos, 1); col = raw_add(col, 1);
            }
            Value tok = h_substr(src, start, pos, small);
            check = check * 31 + (uint64_t)tok.length() * 7 + (unsigned char)tok.sdata()[0];
        } else {
            check = check * 31 + (unsigned char)ch.sdata()[0];
        }
    }
    return check ^ ((uint64_t)line << 40) ^ ((uint64_t)col << 20);
}

static void bench_lexer() {
    const size_t BYTES = 2u << 20; // 2 MiB of source
    std::string src = make_source(BYTES);
    Value vsrc = Value::str(src, 0);
    std::vector<Row> rows;
    uint64_t c; double ns;
    const double per_mb = 1e6 / (double)src.size() * 1.048576e6 / 1e6; // → ms per MiB
    ns = time_ns([&] { return lex_today(src); }, c, 5);
    rows.push_back({"today: std::string by value (SSO), raw checked Ints", ns * per_mb / 1e6, c});
    ns = time_ns([&] { return lex_value(vsrc, 0); }, c, 5);
    rows.push_back({"Value everywhere, heap-only strings (D3 as written)", ns * per_mb / 1e6, c});
    ns = time_ns([&] { return lex_value(vsrc, 1); }, c, 5);
    rows.push_back({"Value everywhere, inline small strings (<=14 B)", ns * per_mb / 1e6, c});
    ns = time_ns([&] { return lex_value(vsrc, 2); }, c, 5);
    rows.push_back({"Value everywhere, pooled std::string blocks (phase-3 candidate)", ns * per_mb / 1e6, c});
    ns = time_ns([&] { return lex_hybrid(vsrc, 0); }, c, 5);
    rows.push_back({"raw Ints + Value heap-only strings", ns * per_mb / 1e6, c});
    ns = time_ns([&] { return lex_hybrid(vsrc, 1); }, c, 5);
    rows.push_back({"raw Ints + Value inline-small strings (D2 keep)", ns * per_mb / 1e6, c});
    ns = time_ns([&] { return lex_hybrid(vsrc, 2); }, c, 5);
    rows.push_back({"raw Ints + Value pooled std::string blocks", ns * per_mb / 1e6, c});
    report("(b) lexer-shaped loop — charAt:, == \"\\n\", whitespace, substringFrom:to:, counters", "ms per MiB", rows,
           "D2 + D3 input: row 3 vs row 1 is all-Value with a sane string; row 2 shows what heap-only costs on charAt:.");
}

// ───────────────────────── (c) String pass-by-value ─────────────────────────
NOINLINE static size_t take_by_value(std::string s) { sink(s); return s.size(); }
NOINLINE static size_t take_by_cref(const std::string& s) { sink(s); return s.size(); }
NOINLINE static size_t take_value(Value v) { sink(v); return v.slength(); }

static void bench_strings() {
    const size_t lens[] = {1, 8, 24, 64, 256, 4096};
    const int CALLS = 2'000'000;
    for (size_t L : lens) {
        std::string s(L, 'x');
        Value vh = Value::str(s, 0);
        Value vs = Value::str(s, 1);
        Value vp = Value::str(s, 2);
        std::vector<Row> rows;
        uint64_t c; double ns;
        ns = time_ns([&] { uint64_t t = 0; for (int i = 0; i < CALLS; ++i) t += take_by_value(s); return t; }, c, 5);
        rows.push_back({"today: std::string by value", ns / CALLS, c});
        ns = time_ns([&] { uint64_t t = 0; for (int i = 0; i < CALLS; ++i) t += take_by_cref(s); return t; }, c, 5);
        rows.push_back({"std::string const& (A-§7 predicates only)", ns / CALLS, c});
        ns = time_ns([&] { uint64_t t = 0; for (int i = 0; i < CALLS; ++i) t += take_value(vh); return t; }, c, 5);
        rows.push_back({"Value, refcounted heap string", ns / CALLS, c});
        ns = time_ns([&] { uint64_t t = 0; for (int i = 0; i < CALLS; ++i) t += take_value(vs); return t; }, c, 5);
        rows.push_back({L <= Value::kSmallMax ? "Value, inline small string" : "Value, inline-small policy (falls back to heap)", ns / CALLS, c});
        ns = time_ns([&] { uint64_t t = 0; for (int i = 0; i < CALLS; ++i) t += take_value(vp); return t; }, c, 5);
        rows.push_back({"Value, pooled std::string block", ns / CALLS, c});
        char title[96];
        std::snprintf(title, sizeof title, "(c) String argument, %zu bytes, passed to a callee", L);
        report(title, "ns per call", rows, "D3 input: a refcounted String must not lose to std::string's SSO on short strings.");
    }
}

// ───────────────────────── (d) Array sum ─────────────────────────
template <class T>
static inline const T& at_checked(const std::vector<T>& v, int64_t i) {
    if (i < 0 || i >= (int64_t)v.size()) throw ov::Exception("index out of bounds");
    return v[(size_t)i];
}

static void bench_arrays() {
    const int64_t N = 4'000'000;
    std::vector<int64_t> vi; vi.reserve(N);
    std::vector<std::any> va; va.reserve(N);
    std::vector<Value> vv; vv.reserve(N);
    for (int64_t k = 0; k < N; ++k) { int64_t x = (k * 7919) % 1000; vi.push_back(x); va.emplace_back(x); vv.push_back(Value::int_(x)); }
    std::vector<Row> rows;
    uint64_t c; double ns;
    ns = time_ns([&] { int64_t acc = 0; for (int64_t i = 0; i < N; ++i) acc = raw_add(acc, at_checked(vi, i)); return (uint64_t)acc; }, c, 5);
    rows.push_back({"today Array#Int: vector<int64_t>, at: checked, checked +", ns / N, c});
    ns = time_ns([&] { int64_t acc = 0; for (int64_t i = 0; i < N; ++i) acc = raw_add(acc, std::any_cast<int64_t>(at_checked(va, i))); return (uint64_t)acc; }, c, 5);
    rows.push_back({"today untyped Array: vector<std::any> + any_cast", ns / N, c});
    ns = time_ns([&] { Value acc = Value::int_(0); for (int64_t i = 0; i < N; ++i) acc = acc + at_checked(vv, i); return (uint64_t)acc.asInt(); }, c, 5);
    rows.push_back({"Value: vector<Value>, Value accumulator", ns / N, c});
    ns = time_ns([&] { int64_t acc = 0; for (int64_t i = 0; i < N; ++i) acc = raw_add(acc, at_checked(vv, i).asInt()); return (uint64_t)acc; }, c, 5);
    rows.push_back({"Value: vector<Value>, element tag checked at at:, raw accumulator", ns / N, c});
    report("(d) sum of a 4M-element Int array", "ns per element", rows,
           "D7 input: row 3/4 vs row 1 is the cost of Array#Int as vector<Value>; row 2 is what untyped Array pays today.");
}

int main(int argc, char** argv) {
    std::printf("# Onevalue phase-0 benchmark\n\n");
    std::printf("sizeof(Value) = %zu, sizeof(std::string) = %zu, sizeof(std::any) = %zu, sizeof(shared_ptr<void>) = %zu\n",
                sizeof(Value), sizeof(std::string), sizeof(std::any), sizeof(std::shared_ptr<void>));
    std::printf("best of N runs; ratios are against the first row of each table (today's representation).\n");
    bool all = argc < 2;
    auto want = [&](const char* k) { if (all) return true; for (int i = 1; i < argc; ++i) if (std::string(argv[i]) == k) return true; return false; };
    if (want("fib")) bench_fib();
    if (want("lexer")) bench_lexer();
    if (want("strings")) bench_strings();
    if (want("arrays")) bench_arrays();
    return 0;
}
