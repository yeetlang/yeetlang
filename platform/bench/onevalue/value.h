// value.h — Project Onevalue, phase 0: the candidate tagged `Value`, benchmark edition.
// SPDX-License-Identifier: GPL-3.0-or-later
//
// NOT SHIPPED. This is the §4 sketch of the handoff made concrete enough to time:
// a 16-byte {payload, tag} with Int/Float/Bool inline, strings and objects behind
// a pointer, null a tag. It exists to answer D2 (keep a raw Int path?), D3 (heap
// string design) and D7 (typed collections) with numbers. Phase 1 writes the real
// one in yeet_core.h; nothing here is an API.
//
// Two string representations are measured side by side (handoff D3 did not
// separate them, and the lexer scans by charAt:, one 1-byte String per character):
//   Tag::String      — immutable, refcounted (non-atomic, D5) heap string.
//   Tag::SmallString — up to 14 bytes inline in the Value itself; no heap at all.
// Value::str(..., allow_small) picks; the benchmark runs both ways.
//
// Arithmetic is checked exactly as yeet_core.h's yeet_int_add/sub does today
//the plain instruction plus one branch on the overflow flag.

#pragma once
#include <cstdint>
#include <cstring>
#include <cstddef>
#include <string>
#include <stdexcept>
#include <new>

namespace ov {

struct Exception : std::runtime_error { using std::runtime_error::runtime_error; };

// ---- today's helpers, verbatim in spirit (yeet_core.h ~l.1855) -------------
inline int64_t raw_add(int64_t a, int64_t b) {
    int64_t r;
    if (__builtin_add_overflow(a, b, &r)) throw Exception("Integer overflow in +");
    return r;
}
inline int64_t raw_sub(int64_t a, int64_t b) {
    int64_t r;
    if (__builtin_sub_overflow(a, b, &r)) throw Exception("Integer overflow in -");
    return r;
}

// ---- heap string ----------------------------------------------------------
struct HeapString {
    uint32_t rc;      // non-atomic: Homelane's lane rules hold (D5)
    uint32_t len;
    char     data[1]; // len bytes + NUL follow

    static HeapString* make(const char* p, size_t n) {
        void* mem = ::operator new(offsetof(HeapString, data) + n + 1);
        auto* h = static_cast<HeapString*>(mem);
        h->rc = 1;
        h->len = static_cast<uint32_t>(n);
        if (n) std::memcpy(h->data, p, n);
        h->data[n] = '\0';
        return h;
    }
    static void release(HeapString* h) {
        if (--h->rc == 0) ::operator delete(h);
    }
};

// ---- pooled heap string holding a std::string (phase-3 candidate) -----------
// A real std::string inside the block, so a Value converts to `const std::string&`
// by reference for every native that takes one; blocks come from a thread-local
// freelist so a 1-byte String (charAt:) never reaches malloc (std::string's own SSO
// holds the bytes).
struct PooledString {
    uint32_t     rc;
    PooledString* next;   // freelist link while free
    std::string   s;

    static PooledString*& freelist() { static thread_local PooledString* head = nullptr; return head; }
    static PooledString* make(const char* p, size_t n) {
        PooledString* b = freelist();
        if (b) { freelist() = b->next; b->s.assign(p, n); }
        else   { b = new PooledString{1, nullptr, std::string(p, n)}; }
        b->rc = 1;
        return b;
    }
    static void release(PooledString* b) {
        if (--b->rc == 0) { b->s.clear(); b->next = freelist(); freelist() = b; }
    }
};

// ---- the Value ------------------------------------------------------------
struct Value {
    enum class Tag : uint8_t { Null = 0, Int, Float, Bool, String, SmallString, Object, Enum, PooledStr };
    static constexpr size_t kSmallMax = 14;

    union {
        int64_t     i;
        double      f;
        bool        b;
        HeapString* s;
        void*       p;
        PooledString* ps;
        char        raw8[8];
    };
    char    ext[6];   // raw8 + ext = 14 contiguous bytes for a small string
    uint8_t slen;     // small-string length
    Tag     tag;

    // -- construction --
    Value() : i(0), ext{}, slen(0), tag(Tag::Null) {}
    static Value null_() { return Value(); }
    static Value int_(int64_t v)  { Value r; r.tag = Tag::Int;   r.i = v; return r; }
    static Value float_(double v) { Value r; r.tag = Tag::Float; r.f = v; return r; }
    static Value bool_(bool v)    { Value r; r.tag = Tag::Bool;  r.b = v; return r; }

    // mode: 0 = heap-only (operator new), 1 = inline small strings, 2 = pooled std::string blocks
    static Value str(const char* p, size_t n, int mode) {
        Value r;
        if (mode == 2) { r.tag = Tag::PooledStr; r.ps = PooledString::make(p, n); return r; }
        if (mode == 1 && n <= kSmallMax) {
            r.tag = Tag::SmallString;
            r.slen = static_cast<uint8_t>(n);
            if (n) std::memcpy(r.small_data(), p, n);
        } else {
            r.tag = Tag::String;
            r.s = HeapString::make(p, n);
        }
        return r;
    }
    static Value str(const std::string& s, int mode) { return str(s.data(), s.size(), mode); }

    // -- copy / move: the whole point. A heap string copy is a count bump. --
    Value(const Value& o) { std::memcpy(static_cast<void*>(this), &o, sizeof(Value)); if (tag == Tag::String) ++s->rc; else if (tag == Tag::PooledStr) ++ps->rc; }
    Value(Value&& o) noexcept { std::memcpy(static_cast<void*>(this), &o, sizeof(Value)); o.tag = Tag::Null; }
    Value& operator=(const Value& o) {
        if (this != &o) { Value tmp(o); swap(tmp); }
        return *this;
    }
    Value& operator=(Value&& o) noexcept {
        if (this != &o) { drop(); std::memcpy(static_cast<void*>(this), &o, sizeof(Value)); o.tag = Tag::Null; }
        return *this;
    }
    ~Value() { drop(); }
    void swap(Value& o) noexcept {
        alignas(Value) char buf[sizeof(Value)];
        std::memcpy(buf, static_cast<void*>(this), sizeof(Value));
        std::memcpy(static_cast<void*>(this), &o, sizeof(Value));
        std::memcpy(static_cast<void*>(&o), buf, sizeof(Value));
    }

    // -- queries, each defined once --
    bool isNull() const { return tag == Tag::Null; }
    bool isString() const { return tag == Tag::String || tag == Tag::SmallString || tag == Tag::PooledStr; }

    int64_t asInt() const {
        if (__builtin_expect(tag != Tag::Int, 0)) throw Exception("Value: not an Int");
        return i;
    }
    const char* sdata() const { return tag == Tag::SmallString ? small_data() : tag == Tag::PooledStr ? ps->s.data() : s->data; }
    size_t      slength() const { return tag == Tag::SmallString ? slen : tag == Tag::PooledStr ? ps->s.size() : s->len; }

    // String.length as Yeet sees it (bytes, C4 pending)
    int64_t length() const {
        if (__builtin_expect(!isString(), 0)) throw Exception("Value: not a String");
        return static_cast<int64_t>(slength());
    }

    // -- the ONE yeet_or --
    const Value& orElse(const Value& d) const { return isNull() ? d : *this; }

    // -- equality: value for primitives and strings, identity for objects (D4) --
    bool operator==(const Value& o) const {
        if (isString()) {
            if (!o.isString()) return false;
            size_t n = slength();
            return n == o.slength() && std::memcmp(sdata(), o.sdata(), n) == 0;
        }
        if (tag != o.tag) return false;
        switch (tag) {
            case Tag::Null:  return true;
            case Tag::Int:   return i == o.i;
            case Tag::Float: return f == o.f;
            case Tag::Bool:  return b == o.b;
            case Tag::Enum:  return i == o.i;
            case Tag::Object: return p == o.p;
            default: return false;
        }
    }
    bool operator!=(const Value& o) const { return !(*this == o); }

    // -- checked arithmetic, B5's helpers moved onto the type --
    friend Value operator+(const Value& a, const Value& b) {
        if (__builtin_expect(a.tag == Tag::Int && b.tag == Tag::Int, 1)) return Value::int_(raw_add(a.i, b.i));
        return slow_add(a, b);
    }
    friend Value operator-(const Value& a, const Value& b) {
        if (__builtin_expect(a.tag == Tag::Int && b.tag == Tag::Int, 1)) return Value::int_(raw_sub(a.i, b.i));
        return slow_sub(a, b);
    }
    friend bool operator<(const Value& a, const Value& b) {
        if (__builtin_expect(a.tag == Tag::Int && b.tag == Tag::Int, 1)) return a.i < b.i;
        return slow_lt(a, b);
    }
    friend bool operator>=(const Value& a, const Value& b) { return !(a < b); }

    // -- String helpers shaped like yeet_core.h's --
    Value charAt(int64_t idx, int mode) const {
        int64_t sz = length();
        if (idx < 0 || idx >= sz) throw Exception("String.charAt: index out of bounds");
        return str(sdata() + idx, 1, mode);
    }
    Value substringFromTo(int64_t start, int64_t end, int mode) const {
        int64_t sz = length();
        if (start < 0 || start > sz) throw Exception("String.substringFrom: start out of bounds");
        if (end < start || end > sz) throw Exception("String.substringFrom: end out of bounds");
        return str(sdata() + start, static_cast<size_t>(end - start), mode);
    }
    // s.indexOf(c) != -1 for a 1-byte c — what isWhitespace: does via wsChars
    bool containsByte(char c) const {
        const char* d = sdata(); size_t n = slength();
        return std::memchr(d, c, n) != nullptr;
    }
    std::string toStdString() const { return std::string(sdata(), slength()); }

private:
    char*       small_data()       { return reinterpret_cast<char*>(this); }
    const char* small_data() const { return reinterpret_cast<const char*>(this); }
    void drop() { if (tag == Tag::String) HeapString::release(s); else if (tag == Tag::PooledStr) PooledString::release(ps); }

    static Value slow_add(const Value& a, const Value& b) {
        if (a.tag == Tag::Float || b.tag == Tag::Float) return float_(num(a) + num(b));
        throw Exception("Value: + on non-numbers");
    }
    static Value slow_sub(const Value& a, const Value& b) {
        if (a.tag == Tag::Float || b.tag == Tag::Float) return float_(num(a) - num(b));
        throw Exception("Value: - on non-numbers");
    }
    static bool slow_lt(const Value& a, const Value& b) {
        if (a.tag == Tag::Float || b.tag == Tag::Float) return num(a) < num(b);
        throw Exception("Value: < on non-numbers");
    }
    static double num(const Value& v) {
        if (v.tag == Tag::Int) return static_cast<double>(v.i);
        if (v.tag == Tag::Float) return v.f;
        throw Exception("Value: not a number");
    }
};

static_assert(sizeof(Value) == 16, "Value must be 16 bytes");
static_assert(offsetof(Value, ext) == 8, "small-string bytes must be contiguous");
static_assert(offsetof(Value, slen) == 14 && offsetof(Value, tag) == 15, "layout");

} // namespace ov
