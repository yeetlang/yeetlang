// yeet_core_value.h — Yeet Standard Library: Yeet.Core — the Value type (Project Onevalue).
// SPDX-License-Identifier: GPL-3.0-or-later WITH Yeet-Runtime-Library-Exception-1.0
// Part of the Yeet Runtime Library: GPLv3 with the Yeet Runtime Library Exception
// (LICENSE.RUNTIME-EXCEPTION at the repository root).
//
// Part of yeet_core.h: that header includes this one last, after its own namespace
// closes, because everything here builds on what it defines (the exception hierarchy,
// yeet_to_string, the B5 checked arithmetic, YTObject). Including this header first
// works too — it pulls yeet_core.h in — and the contract's T3 compiles it alone after
// Core's. Modules don't need to include it: yeet_core.h brings it.
//
// ── Why ─────────────────────────────────────────────────────────────────────────
// A Yeet value had four runtime representations in generated C++ — a raw primitive,
// std::optional<T>, std::shared_ptr<T>, std::any — and every helper (the yeet_or
// ladder, yeet_find_result, the any_cast paths, 44 value-vs-pointer branches in
// codegen) had to agree, by convention, on how each behaved. Audit findings A3, A5,
// A6, B5 and B12 were all that convention slipping somewhere. `Value` is ONE
// representation, 16 bytes, on which null, equality, hashing, toString, `??` and the
// checked arithmetic are each defined once. Since Onevalue phases 1–6 (landed
// … ) every Int, Float, Bool and String slot in generated code,
// every nullable primitive or enum, and every element of an untyped collection is a
// Value; a declared object (`Pet`, `Pet?`) stays a shared_ptr<T> (D10, decided
// ) and a typed primitive collection stays its vector<int64_t> /
// vector<std::string> (D7). platform/docs/ONEVALUE-design.md is the record; the §5
// table test (tests/cpp/test_value.cpp) proves for every operator and conversion that
// `raw op == unbox(Value op box)`.
//
// ── Representation ──
//   Int / Float / Bool / Enum   inline in the 8-byte payload. No heap, no refcount.
//   String                      immutable. ≤ 14 bytes live INLINE in the Value itself
//                               (Tag::SmallString; the lexer scans by charAt:, one
//                               1-byte String per character, and a heap allocation
//                               there cost 2× in the phase-0 benchmark). Longer strings
//                               are a refcounted heap block (Tag::String) from a
//                               per-lane freelist. The count is ATOMIC (D5 amended):
//                               the lane rules keep a Value from being mutated on two
//                               lanes, but an immutable String built on one lane is
//                               READ — copied, a count bump — on several at once.
//   Object                      the EXISTING shared_ptr<T>-managed instance. User
//                               classes share no base (only `: YTObject` ones do), so
//                               the Value holds a pointer to a small refcounted cell
//                               carrying the shared_ptr, its static type and a
//                               describe thunk (D9). Copying the Value bumps the cell's
//                               atomic count; unboxing copies the shared_ptr out, which
//                               is what a `T?` read costs. Only an object in an UNTYPED
//                               slot is boxed this way; a declared `Pet` / `Pet?` is the
//                               shared_ptr itself (D10).
//   Null                        a tag. Int?, String? and an untyped null are the same
//                               thing at runtime. The STATIC nullability rules are
//                               unchanged and stay in codegen.
// Checked arithmetic is B5's: yeet_int_add/sub/mul/divide/remainder/negate, moved onto
// the type. Equality (D4): value for Null/Int/Float/Bool/Enum/String, identity for
// Object — today's behaviour, now in one place. Int and Float compare numerically
// across tags, as C++ promotion made them today.
// The native boundary (phase 6) is generated from the manifests: a routed argument is
// passed through the seam its declared type names — yeet_arg_int / _float / _bool,
// yeet_arg_string (a YeetStrArg view: a heap String by reference, an inline one by
// copy, no promotion), yeet_arg_opt_* — never through overload resolution; the
// contract's R8 (T3 probes) keeps that seam intact after every module header.

#pragma once
#ifndef YEET_CORE_VALUE_H_INCLUDED   // a named guard too: see the note on the pragma in yeet_core.h
#define YEET_CORE_VALUE_H_INCLUDED 1
// Standalone use (this header first): bring Core in. Core includes this file at its end, which
// `#pragma once` then skips, and the definitions below follow Core's. When Core is already being
// parsed (the usual path: yeet_core.h includes this last) the macro is set and nothing is
// re-included — a compiler ignores `#pragma once` in its main file, so the pragma alone is not
// the guard here.
#ifndef YEET_CORE_H_INCLUDED
#include "yeet_core.h"
#endif

#include <atomic>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <memory>
#include <optional>
#include <ostream>
#include <sstream>
#include <string>
#include <string_view>
#include <typeinfo>
#include <type_traits>
#include <unordered_map>
#include <vector>

namespace Yeet::Core {

// ── heap payloads ──────────────────────────────────────────────────────────────

// An immutable string of more than Value::kSmallMax bytes: a refcounted block that
// holds a real std::string, so a Value hands any native that takes
// `const std::string&` a reference — no copy at the boundary — and adopts a native's
// std::string result by move. Blocks come from a per-lane freelist (phase 3: the
// malloc, not the bytes, was the cost on a 1-byte String), capped so an idle lane
// does not hoard.
//
// The count is ATOMIC. The lane rules keep a Value from being
// MUTATED on two lanes, but an immutable object built on one lane and run on another
// (a Coordinator's Invocation units, every one holding the round's `prev` String) is
// READ on several lanes at once, and with a Value a read is a copy — a count bump.
// yeetcoin's four Miners racing one count double-freed the block (found on the
// owner's box; TSan shows it on any). A relaxed increment and an acq_rel decrement,
// as shared_ptr does; the freelist stays per lane (a block released on any lane goes
// to that lane's list — memory is memory).
struct YeetHeapString {
    ::std::atomic<uint32_t> rc;
    YeetHeapString* next;   // freelist link while pooled
    ::std::string   str;

    static constexpr size_t kPoolCap = 4096;
    struct Pool { YeetHeapString* head = nullptr; size_t n = 0; ~Pool() { while (head) { auto* b = head; head = b->next; delete b; } } };
    static Pool& pool() { static thread_local Pool p; return p; }

    static YeetHeapString* make(const char* p, size_t n) {
        Pool& pl = pool();
        YeetHeapString* b = pl.head;
        if (b) { pl.head = b->next; --pl.n; b->str.assign(p, n); }
        else   { b = new YeetHeapString(::std::string(p, n)); }
        b->rc.store(1, ::std::memory_order_relaxed); b->next = nullptr;
        return b;
    }
    static YeetHeapString* adopt(::std::string&& s) {
        Pool& pl = pool();
        YeetHeapString* b = pl.head;
        if (b) { pl.head = b->next; --pl.n; b->str = ::std::move(s); }
        else   { b = new YeetHeapString(::std::move(s)); }
        b->rc.store(1, ::std::memory_order_relaxed); b->next = nullptr;
        return b;
    }
    explicit YeetHeapString(::std::string&& s) : rc(1), next(nullptr), str(::std::move(s)) {}
    static void retain(YeetHeapString* h) { h->rc.fetch_add(1, ::std::memory_order_relaxed); }
    static void release(YeetHeapString* h) {
        if (h->rc.fetch_sub(1, ::std::memory_order_acq_rel) != 1) {
            return;
        }
        Pool& pl = pool();
        if (pl.n >= kPoolCap || h->str.capacity() > 4096) { delete h; return; }   // big buffers go back to malloc
        h->str.clear(); h->next = pl.head; pl.head = h; ++pl.n;
    }
};

// The cell behind an Object Value (D9): the shared_ptr that owns the instance, the
// static type it was boxed as (what unboxing checks, as std::any does today), the
// YTObject view when the class has one (describe(), dynamic casts within that
// hierarchy), and a thunk that renders it for interpolation.
struct YeetObjectCell {
    ::std::atomic<uint32_t> rc;      // atomic: see YeetHeapString (D5 amended)
    const ::std::type_info* type;
    ::std::shared_ptr<void> obj;
    YTObject* yt;     // non-owning view; null unless the boxed class derives YTObject
    ::std::string (*describe)(const YeetObjectCell&);

    static void retain(YeetObjectCell* c) { c->rc.fetch_add(1, ::std::memory_order_relaxed); }
    static void release(YeetObjectCell* c) {
        if (c->rc.fetch_sub(1, ::std::memory_order_acq_rel) == 1) {
            delete c;
        }
    }
};

namespace _value_detail {
    template<typename T, typename = void>
    struct streamable : ::std::false_type {};
    template<typename T>
    struct streamable<T, ::std::void_t<decltype(::std::declval<::std::ostream&>() << ::std::declval<const T&>())>>
        : ::std::true_type {};

    template<typename T>
    ::std::string describe_cell(const YeetObjectCell& c) {
        const T* p = static_cast<const T*>(c.obj.get());
        if constexpr (::std::is_base_of_v<YTObject, T>) {
            return p->describe();
        } else if constexpr (streamable<T>::value) {
            ::std::ostringstream s; s << *p; return s.str();
        } else {
            ::std::ostringstream s; s << "<" << typeid(T).name() << "@" << static_cast<const void*>(p) << ">";
            return s.str();
        }
    }
    template<typename T> struct is_optional : ::std::false_type {};
    template<typename T> struct is_shared_ptr_t : ::std::false_type {};
    template<typename T>
    inline constexpr bool is_char_v = ::std::is_same_v<T, char> || ::std::is_same_v<T, signed char>
        || ::std::is_same_v<T, unsigned char> || ::std::is_same_v<T, wchar_t>
        || ::std::is_same_v<T, char16_t> || ::std::is_same_v<T, char32_t>;
    template<typename T> struct is_shared_ptr_t<::std::shared_ptr<T>> : ::std::true_type {};
    // What converts to a Value without being asked: the primitives, a String in any
    // spelling, an enum, and the two nullable representations being replaced.
    template<typename D>
    struct implicitly_boxable : ::std::bool_constant<
        ::std::is_arithmetic_v<D> || ::std::is_enum_v<D>
        || ::std::is_same_v<D, ::std::string> || ::std::is_same_v<D, ::std::string_view>
        || ::std::is_same_v<D, const char*> || ::std::is_same_v<D, char*>
        || is_optional<D>::value || is_shared_ptr_t<D>::value> {};
    template<typename T> struct is_optional<::std::optional<T>> : ::std::true_type {};
    template<typename T> struct is_shared_ptr : ::std::false_type {};
    template<typename T> struct is_shared_ptr<::std::shared_ptr<T>> : ::std::true_type {};
}

// ── the Value ──────────────────────────────────────────────────────────────────

struct Value {
    enum class Tag : uint8_t { Null = 0, Int, Float, Bool, Enum, String, SmallString, Object };
    static constexpr size_t kSmallMax = 14;   // bytes of String that fit inline

    union {
        int64_t         i;
        double          f;
        bool            b;
        YeetHeapString* s;
        YeetObjectCell* o;
        char            raw8[8];
    };
    char    ext[6];    // raw8 + ext = the 14 contiguous bytes of a small string
    uint8_t slen;      // small-string length
    Tag     tag;

    // ── construction ──
    Value() noexcept : i(0), ext{}, slen(0), tag(Tag::Null) {}
    static Value null_() noexcept { return Value(); }
    static Value from(int64_t v) noexcept { Value r; r.tag = Tag::Int;   r.i = v; return r; }
    static Value from(int v)     noexcept { return from(static_cast<int64_t>(v)); }
    static Value from(double v)  noexcept { Value r; r.tag = Tag::Float; r.f = v; return r; }
    static Value from(bool v)    noexcept { Value r; r.tag = Tag::Bool;  r.b = v; return r; }
    static Value from(const char* p, size_t n) {
        Value r;
        if (n <= kSmallMax) {
            r.tag = Tag::SmallString;
            r.slen = static_cast<uint8_t>(n);
            if (n) {
                ::std::memcpy(r.small_data(), p, n);
            }
        } else {
            r.tag = Tag::String;
            r.s = YeetHeapString::make(p, n);
        }
        return r;
    }
    static Value from(const ::std::string& v) { return from(v.data(), v.size()); }
    static Value from(::std::string&& v) {                       // a native's result: adopted, not copied
        if (v.size() <= kSmallMax) {
            return from(v.data(), v.size());
        }
        Value r; r.tag = Tag::String; r.s = YeetHeapString::adopt(::std::move(v)); return r;
    }
    static Value from(const char* v)          { return from(v, ::std::strlen(v)); }
    static Value from(::std::string_view v)   { return from(v.data(), v.size()); }

    template<typename E, typename = ::std::enable_if_t<::std::is_enum_v<E>>>
    static Value enum_(E e) noexcept {
        Value r; r.tag = Tag::Enum; r.i = static_cast<int64_t>(e); return r;
    }

    // A null shared_ptr boxes to Null — one null for everything.
    template<typename T>
    static Value object(const ::std::shared_ptr<T>& p) {
        if (!p) {
            return Value();
        }
        auto* c = new YeetObjectCell{1, &typeid(T), ::std::shared_ptr<void>(p), nullptr,
                                     &_value_detail::describe_cell<T>};
        if constexpr (::std::is_base_of_v<YTObject, T>) {
            c->yt = p.get();
        }
        Value r; r.tag = Tag::Object; r.o = c; return r;
    }

    // Implicit construction from what a nullable-primitive slot is assigned today —
    // `Int? n = 5;`, `return "s";`, `n = ::std::nullopt;`, a native's optional<T> result —
    // so codegen's emission for those slots does not change when the slot becomes a
    // Value (phase 2). Constrained to the Yeet value kinds: an arbitrary struct never
    // converts silently (A3 was C++ converting behind the language's back); it is
    // boxed on purpose with Value::box.
    Value(::std::nullopt_t) noexcept : Value() {}
    Value(::std::nullptr_t) noexcept : Value() {}      // `null` into a `T?` parameter or slot: the one null
    Value(::std::string&& v) : Value(from(::std::move(v))) {}   // a std::string temporary (a native's result, a literal): adopted
    template<typename T, typename = ::std::enable_if_t<_value_detail::implicitly_boxable<::std::decay_t<T>>::value>>
    Value(const T& v) : Value(box(v)) {}

    // Boxing from today's other representations.
    template<typename T> static Value from(const ::std::optional<T>& v) { return v.has_value() ? box(*v) : Value(); }
    template<typename T> static Value from(const ::std::shared_ptr<T>& p) { return object(p); }
    static Value from(const Value& v) { return v; }

    // The one entry codegen and the helpers use: box anything a Yeet slot can hold.
    template<typename T> static Value box(const T& v) {
        using D = ::std::decay_t<T>;
        if constexpr (::std::is_same_v<D, Value>) {
            return v;
        } else if constexpr (::std::is_same_v<D, bool>) {
            return from(static_cast<bool>(v));
        } else if constexpr (::std::is_enum_v<D>) {
            return enum_(v);
        } else if constexpr (::std::is_integral_v<D>) {
            return from(static_cast<int64_t>(v));
        } else if constexpr (::std::is_floating_point_v<D>) {
            return from(static_cast<double>(v));
        } else if constexpr (::std::is_same_v<D, ::std::string>) {
            return from(v);
        } else if constexpr (::std::is_same_v<D, ::std::string_view>) {
            return from(v);
        } else if constexpr (::std::is_same_v<D, const char*> || ::std::is_same_v<D, char*>) {
            return from(static_cast<const char*>(v));
        } else if constexpr (_value_detail::is_optional<D>::value) {
            return from(v);
        } else if constexpr (_value_detail::is_shared_ptr<D>::value) {
            return object(v);
        } else if constexpr (::std::is_copy_constructible_v<D>) {
            return object(::std::make_shared<D>(v)); // a value struct, held by copy
        } else {
            static_assert(sizeof(T) == 0, "Value::box: not a Yeet value type");
        }
    }

    // ── copy / move: a heap payload copy is one atomic count bump ──
    Value(const Value& x) noexcept { copy_bits(x); retain_(); }
    Value(Value&& x) noexcept { copy_bits(x); x.tag = Tag::Null; }
    Value& operator=(const Value& x) noexcept {
        if (this != &x) { release_(); copy_bits(x); retain_(); }
        return *this;
    }
    Value& operator=(Value&& x) noexcept {
        if (this != &x) { release_(); copy_bits(x); x.tag = Tag::Null; }
        return *this;
    }
    ~Value() { release_(); }

    // ── the tag ──
    Tag  kind() const noexcept { return tag; }
    bool isNull()   const noexcept { return tag == Tag::Null; }
    bool isInt()    const noexcept { return tag == Tag::Int; }
    bool isFloat()  const noexcept { return tag == Tag::Float; }
    bool isBool()   const noexcept { return tag == Tag::Bool; }
    bool isEnum()   const noexcept { return tag == Tag::Enum; }
    bool isString() const noexcept { return tag == Tag::String || tag == Tag::SmallString; }
    bool isObject() const noexcept { return tag == Tag::Object; }
    bool isNumber() const noexcept { return tag == Tag::Int || tag == Tag::Float; }

    // The std::optional surface codegen emits for a nullable primitive: presence.
    bool has_value() const noexcept { return tag != Tag::Null; }
    // Phase 5: an Int / Float / Bool slot is a Value, so a Value converts to the arithmetic
    // or enum type a native still takes — `int64_t`, `size_t`, `double`, `bool`, an `enum
    // class` — by unboxing, loudly on a wrong tag. In a condition (`if (b)`, `!b`, `a && b`)
    // this is the Bool's truth, NOT presence: the explicit operator bool that meant
    // has_value() is gone, and a null test is spelled `.has_value()` (it always was in
    // codegen). The arithmetic operators below take a Value and a number as exact matches,
    // so no expression is ambiguous between "box the number" and "unbox the Value".
    // (Not to a character type: a std::string assigned a Value would be ambiguous between
    // its `= char` and `= const std::string&`, and no Yeet Int is a char.)
    template<typename T, typename = ::std::enable_if_t<(::std::is_arithmetic_v<T> || ::std::is_enum_v<T>)
                                                        && !::std::is_same_v<T, Value> && !_value_detail::is_char_v<T>>>
    operator T() const {
        if constexpr (::std::is_same_v<T, bool>) {
            return truth();
        } else {
            return unbox<T>();
        }
    }
    // What a Value is in a CONDITION — `if (x)`, `!x`, `a && b`, a guard-dot's test. A Bool is
    // its truth. Anything else is its PRESENCE: Yeet lets a nullable stand as a condition
    // (`if ([self maybe:true])` on a String? is "present"), and before phase 5 that was the
    // explicit operator bool = has_value() while a Bool was a C++ bool. Both meanings in one
    // place, told apart by the tag; a `Bool?` in a condition is refused by codegen, so the
    // two never meet.
    bool truth() const noexcept { return tag == Tag::Bool ? b : tag != Tag::Null; }
    // A Value handed to a native that still takes optional<T> (the module boundary,
    // until phase 6 generates the box/unbox from the manifest).
    template<typename T> operator ::std::optional<T>() const { return unbox<::std::optional<T>>(); }
    static const char* tagName(Tag t) noexcept {
        switch (t) {
            case Tag::Null: return "null";   case Tag::Int: return "Int";    case Tag::Float: return "Float";
            case Tag::Bool: return "Bool";   case Tag::Enum: return "Enum";  case Tag::String: case Tag::SmallString: return "String";
            case Tag::Object: return "Object";
        }
        return "?";
    }
    const char* typeName() const noexcept { return tagName(tag); }

    // ── unboxing to today's types. A wrong tag is a loud Exception, never a default. ──
    int64_t asInt() const {
        if (__builtin_expect(tag != Tag::Int, 0)) {
            wrong("Int");
        }
        return i;
    }
    double asFloat() const {                       // an Int widens, as C++ did for `Float f = someInt`
        if (tag == Tag::Float) {
            return f;
        }
        if (tag == Tag::Int) {
            return static_cast<double>(i);
        }
        wrong("Float"); return 0.0;
    }
    bool asBool() const {
        if (__builtin_expect(tag != Tag::Bool, 0)) {
            wrong("Bool");
        }
        return b;
    }
    template<typename E, typename = ::std::enable_if_t<::std::is_enum_v<E>>>
    E asEnum() const {
        if (__builtin_expect(tag != Tag::Enum, 0)) {
            wrong("Enum");
        }
        return static_cast<E>(i);
    }
    ::std::string asString() const {
        if (__builtin_expect(!isString(), 0)) {
            wrong("String");
        }
        return ::std::string(sdata(), slength());
    }
    ::std::string_view stringView() const {       // a view into the Value or its heap block; valid while this Value lives
        if (__builtin_expect(!isString(), 0)) {
            wrong("String");
        }
        return ::std::string_view(sdata(), slength());
    }
    // The std::string a native takes by `const std::string&`: a heap String hands its
    // block's own string by reference. An inline (small) string has no std::string
    // object; it is copied into a per-lane scratch slot and that is returned.
    //
    // It used to be promoted to a heap block IN PLACE through a const_cast — a write to
    // a const Value object: two non-atomic stores (`s`, then `tag`) where `s` aliases the
    // first eight inline bytes, so a second lane reading the same Value object in the
    // window saw tag == SmallString over pointer bytes. The lane rules say one Value
    // object is never read by two lanes at once, which made the race "outside the
    // rules" rather than impossible. This form does
    // not mutate `this`: no promotion, no race, nothing to assert.
    //
    // Lifetime, as yeet_key_view's: a reference to an inline string's bytes is valid
    // until this lane has made kStrScratch more str() calls on OTHER small Values — the
    // slots rotate, so `f(a.str(), b.str())` with both small is fine, and a native that
    // keeps the reference past its call was already outside what a view allows. The
    // manifest boundary (yeet_arg_string / YeetStrArg) and the Value-aware String routes
    // never come here; a small String read this way costs a ≤14-byte copy.
    //
    // YEET_CORE_STR_SCRATCH (default 8): the ring's size. A gate run with -DYEET_CORE_STR_SCRATCH=2
    // turns the eight-read cliff into a two-read one, which flushes a caller that keeps
    // the reference longer than one more small read (§3,
    // step 4). `f(a.str(), b.str())` is still fine at 2.
#ifndef YEET_CORE_STR_SCRATCH
#define YEET_CORE_STR_SCRATCH 8
#endif
    static constexpr unsigned kStrScratch = YEET_CORE_STR_SCRATCH;
    static_assert(kStrScratch >= 2, "the str() ring must hold at least two slots");
    const ::std::string& str() const {
        if (__builtin_expect(tag == Tag::String, 1)) {
            return s->str;
        }
        if (tag == Tag::SmallString) {
            static thread_local ::std::string scratch[kStrScratch];
            static thread_local unsigned next = 0;
            ::std::string& slot = scratch[next++ % kStrScratch];
            slot.assign(small_data(), slen);
            return slot;
        }
        wrong("String"); return s->str;
    }
    // The conversion to `const std::string&` is EXPLICIT
    // an implicit one let any `const std::string&` parameter bind a
    // scratch slot without the caller writing anything down (the §10 `self` corruption).
    // A caller that wants the view says so — `static_cast<const std::string&>(v)` or
    // `v.str()` — and owns the eight-read rule; everything else takes the Value or a
    // YeetStrArg. -DYEET_CORE_VALUE_STR_IMPLICIT=1 restores the implicit form for one release,
    // for a third-party native wad that has not moved yet.
#ifdef YEET_CORE_VALUE_STR_IMPLICIT
    operator const ::std::string&() const { return str(); }
#else
    explicit operator const ::std::string&() const { return str(); }
#endif
    // The {recv}.size() / {recv}.empty() shapes the String routes emit.
    size_t size() const { return static_cast<size_t>(length()); }
    bool empty() const { return length() == 0; }
    // Object → the shared_ptr it was boxed from. Null → an empty shared_ptr (the one
    // null). The static type must match the boxing type (std::any's rule today); a
    // YTObject hierarchy also unboxes to a base through a dynamic cast.
    template<typename T>
    ::std::shared_ptr<T> asObject() const {
        if (tag == Tag::Null) {
            return nullptr;
        }
        if (__builtin_expect(tag != Tag::Object, 0)) {
            wrong("Object");
        }
        if (*o->type == typeid(T)) {
            return ::std::static_pointer_cast<T>(o->obj);
        }
        if constexpr (::std::is_base_of_v<YTObject, T>) {
            if (o->yt) {
                ::std::shared_ptr<YTObject> base(o->obj, o->yt);   // aliasing: same owner, YTObject view
                if (auto d = ::std::dynamic_pointer_cast<T>(base)) {
                    return d;
                }
            }
        }
        throw Exception(::std::string("Value: object is a ") + o->type->name() + ", not a " + typeid(T).name());
    }
    const void* objectIdentity() const noexcept { return tag == Tag::Object ? o->obj.get() : nullptr; }

    // A deep copy for a lane hop (D5): a heap String gets its own block, an Object its
    // own cell (the shared_ptr copy inside is atomic), everything else is the same bits.
    // After it, no non-atomic count is shared with the origin lane.
    Value clone() const {
        if (tag == Tag::String) {
            return from(s->str.data(), s->str.size());
        }
        if (tag == Tag::Object) {
            Value r; r.tag = Tag::Object;
            r.o = new YeetObjectCell{1, o->type, o->obj, o->yt, o->describe};
            return r;
        }
        return *this;
    }

    // The generic inverse of box(): the T a slot of today's representation holds.
    template<typename T> T unbox() const {
        using D = ::std::decay_t<T>;
        if constexpr (::std::is_same_v<D, Value>) {
            return *this;
        } else if constexpr (::std::is_same_v<D, bool>) {
            return asBool();
        } else if constexpr (::std::is_enum_v<D>) {
            return asEnum<D>();
        } else if constexpr (::std::is_integral_v<D>) {
            return static_cast<D>(asInt());
        } else if constexpr (::std::is_floating_point_v<D>) {
            return static_cast<D>(asFloat());
        } else if constexpr (::std::is_same_v<D, ::std::string>) {
            return asString();
        } else if constexpr (_value_detail::is_optional<D>::value) {
            if (isNull()) {
                return D{};
            }
            return D(unbox<typename D::value_type>());
        } else if constexpr (_value_detail::is_shared_ptr<D>::value) {
            return asObject<typename D::element_type>();
        } else if constexpr (::std::is_copy_constructible_v<D>) { // a boxed value struct: a copy out
            auto p = asObject<D>();
            if (!p) {
                throw Exception(::std::string("Value: null where a ") + typeid(D).name() + " was expected");
            }
            return *p;
        } else {
            static_assert(sizeof(T) == 0, "Value::unbox: not a Yeet value type");
        }
    }

    // ── semantics, each defined ONCE here ──

    // `??` — the one yeet_or.
    const Value& orElse(const Value& d) const noexcept { return isNull() ? d : *this; }

    // Equality (D4): value for primitives/strings/enums, identity for objects.
    friend bool operator==(const Value& a, const Value& x) noexcept { return a.equals(x); }
    friend bool operator!=(const Value& a, const Value& x) noexcept { return !a.equals(x); }
    // `ch == "\n"`, `s == other` with a std::string: compared on the bytes, with no
    // temporary Value and no promotion (the lexer does this once per character).
    friend bool operator==(const Value& a, const char* lit) noexcept {
        if (!a.isString()) {
            return false;
        }
        size_t n = a.slength(); const char* d = a.sdata();
        for (size_t i = 0; i < n; ++i) {
            if (lit[i] == '\0' || lit[i] != d[i]) {
                return false; // bounded: no strlen of the literal
            }
        }
        return lit[n] == '\0';
    }
    friend bool operator==(const char* lit, const Value& a) noexcept { return a == lit; }
    friend bool operator!=(const Value& a, const char* lit) noexcept { return !(a == lit); }
    friend bool operator!=(const char* lit, const Value& a) noexcept { return !(a == lit); }
    friend bool operator==(const Value& a, const ::std::string& s) noexcept { return a.isString() && a.stringView() == s; }
    friend bool operator==(const ::std::string& s, const Value& a) noexcept { return a == s; }
    friend bool operator!=(const Value& a, const ::std::string& s) noexcept { return !(a == s); }
    friend bool operator!=(const ::std::string& s, const Value& a) noexcept { return !(a == s); }
    bool equals(const Value& x) const noexcept {
        if (isString()) {
            if (!x.isString()) {
                return false;
            }
            size_t n = slength();
            return n == x.slength() && ::std::memcmp(sdata(), x.sdata(), n) == 0;
        }
        if (tag != x.tag) {
            if (isNumber() && x.isNumber()) {
                return asFloat() == x.asFloat();
            }
            return false;
        }
        switch (tag) {
            case Tag::Null:   return true;
            case Tag::Int:    return i == x.i;
            case Tag::Enum:   return i == x.i;
            case Tag::Float:  return f == x.f;
            case Tag::Bool:   return b == x.b;
            case Tag::Object: return o->obj.get() == x.o->obj.get();
            default:          return false;
        }
    }

    // Hash, consistent with ==: Int and an integral Float hash alike.
    // (Known limit, documented in the language design, : an Int against a
    // Float is compared after widening the Int — as C++ does — so above 2^53, where a Float
    // no longer holds every integer, an Int can equal a Float it does not hash with, and ==
    // is not transitive across the two types. Owner's decision: document, do not change;
    // typed code compiles to the same C++ comparison, and the two must agree.)
    size_t hash() const noexcept {
        switch (tag) {
            case Tag::Null:   return 0x9e3779b97f4a7c15ull;
            case Tag::Int:    return ::std::hash<int64_t>{}(i);
            case Tag::Enum:   return ::std::hash<int64_t>{}(i) ^ 0x5bd1e995u;
            case Tag::Float: {
                double t;
                if (::std::modf(f, &t) == 0.0 && t >= -9.2e18 && t <= 9.2e18) {
                    return ::std::hash<int64_t>{}(static_cast<int64_t>(t));
                }
                return ::std::hash<double>{}(f);
            }
            case Tag::Bool:   return b ? 1231u : 1237u;
            case Tag::Object: return ::std::hash<const void*>{}(o->obj.get());
            case Tag::String: case Tag::SmallString:
                // keyed hash, so a String Value keys a Set#Value /
                // untyped Map the same way a std::string key does — and HashDoS-resistant.
                return yeet_seeded_hash_bytes(sdata(), slength());
        }
        return 0;
    }

    // What interpolation and Console print: exactly today's spellings
    // (yeet_to_string: "null", yeet_dtoa floats, true/false, describe() for objects).
    ::std::string toString() const {
        switch (tag) {
            case Tag::Null:   return "null";
            case Tag::Int:    return yeet_to_string(i);
            case Tag::Enum:   return ::std::to_string(i);    // the case NAME needs the static type; codegen renders enums with it
            case Tag::Float:  return yeet_to_string(f);
            case Tag::Bool:   return yeet_to_string(b);
            case Tag::Object: return o->describe(*o);
            case Tag::String: case Tag::SmallString: return asString();
        }
        return "";
    }

    // Int arithmetic is B5's: checked, a catchable Exception on overflow; Float and
    // mixed Int/Float keep IEEE semantics; anything else is a type error, loudly.
    //
    // Shape: the Int case is the whole hot path and
    // must inline into the caller as a two-tag test plus the checked op. With the Float /
    // concat / error paths in the same body GCC refused to inline at -O2 and the Int add
    // inherited their frame — six callee-saved pushes, 232 bytes of stack, a canary — for
    // 37 instructions where ten do the work. So each operator is the always-inline test
    // and a tail call to a cold, noinline `*_slow_` that owns everything else — the same
    // split release_() / release_slow_() already uses. Semantics are unchanged.
    __attribute__((always_inline)) friend Value operator+(const Value& a, const Value& x) {
        if (__builtin_expect(a.tag == Tag::Int && x.tag == Tag::Int, 1)) {
            return from(yeet_int_add(a.i, x.i));
        }
        return add_slow_(a, x);
    }
    __attribute__((always_inline)) friend Value operator-(const Value& a, const Value& x) {
        if (__builtin_expect(a.tag == Tag::Int && x.tag == Tag::Int, 1)) {
            return from(yeet_int_sub(a.i, x.i));
        }
        return sub_slow_(a, x);
    }
    __attribute__((always_inline)) friend Value operator*(const Value& a, const Value& x) {
        if (__builtin_expect(a.tag == Tag::Int && x.tag == Tag::Int, 1)) {
            return from(yeet_int_mul(a.i, x.i));
        }
        return mul_slow_(a, x);
    }
    __attribute__((always_inline)) friend Value operator/(const Value& a, const Value& x) {
        if (__builtin_expect(a.tag == Tag::Int && x.tag == Tag::Int, 1)) {
            return from(yeet_int_divide(a.i, x.i));
        }
        return div_slow_(a, x);
    }
    __attribute__((always_inline)) friend Value operator%(const Value& a, const Value& x) {
        if (__builtin_expect(a.tag == Tag::Int && x.tag == Tag::Int, 1)) {
            return from(yeet_int_remainder(a.i, x.i));
        }
        return rem_slow_(a, x);
    }
    __attribute__((noinline, cold)) static Value add_slow_(const Value& a, const Value& x) {
        if (a.isNumber() && x.isNumber()) {
            return from(a.asFloat() + x.asFloat());
        }
        if (a.isString() && x.isString()) {
            return concat(a, x); // `++` in Yeet, `+` in the emitted C++
        }
        return arith_error("+", a, x);
    }
    __attribute__((noinline, cold)) static Value sub_slow_(const Value& a, const Value& x) {
        if (a.isNumber() && x.isNumber()) {
            return from(a.asFloat() - x.asFloat());
        }
        return arith_error("-", a, x);
    }
    __attribute__((noinline, cold)) static Value mul_slow_(const Value& a, const Value& x) {
        if (a.isNumber() && x.isNumber()) {
            return from(a.asFloat() * x.asFloat());
        }
        return arith_error("*", a, x);
    }
    __attribute__((noinline, cold)) static Value div_slow_(const Value& a, const Value& x) {
        if (a.isNumber() && x.isNumber()) {
            return from(a.asFloat() / x.asFloat());
        }
        return arith_error("/", a, x);
    }
    __attribute__((noinline, cold)) static Value rem_slow_(const Value& a, const Value& x) {
        if (a.isNumber() && x.isNumber()) {
            return from(::std::fmod(a.asFloat(), x.asFloat()));
        }
        return arith_error("%", a, x);
    }
    Value operator-() const {
        if (tag == Tag::Int) {
            return from(yeet_int_negate(i));
        }
        if (tag == Tag::Float) {
            return from(-f);
        }
        return arith_error("unary -", *this, *this);
    }
    Value operator~() const {
        if (__builtin_expect(tag == Tag::Int, 1)) {
            return from(~i);
        }
        return arith_error("~", *this, *this);
    }
    // Ordering: numbers numerically (each comparison spelled out, so a NaN compares as
    // IEEE says and not as the negation of another test), strings bytewise; nothing
    // else orders.
    // Same split as the arithmetic operators: the Int/Int test inlines, the
    // Float / String / error paths live in one cold function per operator, so a loop
    // test like `i >= n` is a tag check and a compare. The `Value ⊕ int64_t` overloads
    // below keep a literal bound from being boxed per iteration.
#define YEET_VALUE_ORDER_(OP, NAME)                                                                      \
    __attribute__((always_inline)) friend bool operator OP(const Value& a, const Value& x) {              \
        if (__builtin_expect(a.tag == Tag::Int && x.tag == Tag::Int, 1)) return a.i OP x.i;               \
        return NAME##_slow_(a, x);                                                                        \
    }                                                                                                     \
    __attribute__((always_inline)) friend bool operator OP(const Value& a, int64_t x) {                   \
        if (__builtin_expect(a.tag == Tag::Int, 1)) return a.i OP x;                                      \
        return NAME##_slow_(a, Value(x));                                                                 \
    }                                                                                                     \
    __attribute__((always_inline)) friend bool operator OP(int64_t a, const Value& x) {                   \
        if (__builtin_expect(x.tag == Tag::Int, 1)) return a OP x.i;                                      \
        return NAME##_slow_(Value(a), x);                                                                 \
    }                                                                                                     \
    __attribute__((noinline, cold)) static bool NAME##_slow_(const Value& a, const Value& x) {            \
        if (a.isNumber() && x.isNumber()) return a.asFloat() OP x.asFloat();                              \
        if (a.isString() && x.isString()) return a.stringView() OP x.stringView();                        \
        arith_error(#OP, a, x); return false;                                                             \
    }
    YEET_VALUE_ORDER_(<,  lt)
    YEET_VALUE_ORDER_(>,  gt)
    YEET_VALUE_ORDER_(<=, le)
    YEET_VALUE_ORDER_(>=, ge)
#undef YEET_VALUE_ORDER_
    // Equality beside an Int literal: an Int compares by value; anything else goes through
    // equals(), which already handles the mixed-number and unlike-tag cases.
    __attribute__((always_inline)) friend bool operator==(const Value& a, int64_t x) noexcept {
        if (__builtin_expect(a.tag == Tag::Int, 1)) {
            return a.i == x;
        }
        return a.equals(Value(x));
    }
    __attribute__((always_inline)) friend bool operator==(int64_t a, const Value& x) noexcept { return x == a; }
    __attribute__((always_inline)) friend bool operator!=(const Value& a, int64_t x) noexcept { return !(a == x); }
    __attribute__((always_inline)) friend bool operator!=(int64_t a, const Value& x) noexcept { return !(x == a); }
    // Bitwise and shifts: Int only; the shifts are B5's checked ones.
    friend Value operator&(const Value& a, const Value& x) {
        if (__builtin_expect(a.tag == Tag::Int && x.tag == Tag::Int, 1)) {
            return from(a.i & x.i);
        }
        if (a.tag == Tag::Bool && x.tag == Tag::Bool) {
            return from(a.b && x.b);
        }
        return arith_error("&", a, x);
    }
    friend Value operator|(const Value& a, const Value& x) {
        if (__builtin_expect(a.tag == Tag::Int && x.tag == Tag::Int, 1)) {
            return from(a.i | x.i);
        }
        if (a.tag == Tag::Bool && x.tag == Tag::Bool) {
            return from(a.b || x.b);
        }
        return arith_error("|", a, x);
    }
    friend Value operator^(const Value& a, const Value& x) {
        if (__builtin_expect(a.tag == Tag::Int && x.tag == Tag::Int, 1)) {
            return from(a.i ^ x.i);
        }
        if (a.tag == Tag::Bool && x.tag == Tag::Bool) {
            return from(a.b != x.b);
        }
        return arith_error("^", a, x);
    }
    friend Value operator<<(const Value& a, const Value& x) {
        if (__builtin_expect(a.tag == Tag::Int && x.tag == Tag::Int, 1)) {
            return from(yeet_int_shl(a.i, x.i));
        }
        return arith_error("<<", a, x);
    }
    friend Value operator>>(const Value& a, const Value& x) {
        if (__builtin_expect(a.tag == Tag::Int && x.tag == Tag::Int, 1)) {
            return from(yeet_int_shr(a.i, x.i));
        }
        return arith_error(">>", a, x);
    }

    // ── Phase 5: a Value beside a plain number or enum, as exact matches ──
    // Without these, `i + 1` would be ambiguous between operator+(Value, Value) by
    // boxing the 1 and the built-in int64_t + int by unboxing the i. Each one boxes the
    // number and reuses the Value form above, so there is one set of semantics.
#define YEET_CORE_VALUE_MIXED_BINARY(op, ret)                                                                 \
    template<typename A, typename = ::std::enable_if_t<::std::is_arithmetic_v<A> || ::std::is_enum_v<A>>>    \
    friend ret operator op(const Value& v, A a) { return v op Value(a); }                                      \
    template<typename A, typename = ::std::enable_if_t<::std::is_arithmetic_v<A> || ::std::is_enum_v<A>>>    \
    friend ret operator op(A a, const Value& v) { return Value(a) op v; }
    YEET_CORE_VALUE_MIXED_BINARY(+, Value)
    YEET_CORE_VALUE_MIXED_BINARY(-, Value)
    YEET_CORE_VALUE_MIXED_BINARY(*, Value)
    YEET_CORE_VALUE_MIXED_BINARY(/, Value)
    YEET_CORE_VALUE_MIXED_BINARY(%, Value)
    YEET_CORE_VALUE_MIXED_BINARY(&, Value)
    YEET_CORE_VALUE_MIXED_BINARY(|, Value)
    YEET_CORE_VALUE_MIXED_BINARY(^, Value)
    YEET_CORE_VALUE_MIXED_BINARY(<<, Value)
    YEET_CORE_VALUE_MIXED_BINARY(>>, Value)
    YEET_CORE_VALUE_MIXED_BINARY(<, bool)
    YEET_CORE_VALUE_MIXED_BINARY(>, bool)
    YEET_CORE_VALUE_MIXED_BINARY(<=, bool)
    YEET_CORE_VALUE_MIXED_BINARY(>=, bool)
    YEET_CORE_VALUE_MIXED_BINARY(==, bool)
    YEET_CORE_VALUE_MIXED_BINARY(!=, bool)
#undef YEET_CORE_VALUE_MIXED_BINARY

    // Compound assignment and ++/--: the operator form, assigned back.
    Value& operator+=(const Value& x) { return *this = *this + x; }
    Value& operator-=(const Value& x) { return *this = *this - x; }
    Value& operator*=(const Value& x) { return *this = *this * x; }
    Value& operator/=(const Value& x) { return *this = *this / x; }
    Value& operator%=(const Value& x) { return *this = *this % x; }
    Value& operator&=(const Value& x) { return *this = *this & x; }
    Value& operator|=(const Value& x) { return *this = *this | x; }
    Value& operator^=(const Value& x) { return *this = *this ^ x; }
    Value& operator<<=(const Value& x) { return *this = *this << x; }
    Value& operator>>=(const Value& x) { return *this = *this >> x; }
    Value& operator++() {
        if (__builtin_expect(tag == Tag::Int, 1)) { i = yeet_int_add(i, 1); return *this; }
        return *this = *this + Value(1);
    }
    Value& operator--() {
        if (__builtin_expect(tag == Tag::Int, 1)) { i = yeet_int_sub(i, 1); return *this; }
        return *this = *this - Value(1);
    }
    Value operator++(int) { Value old = *this; ++*this; return old; }
    Value operator--(int) { Value old = *this; --*this; return old; }
    // `!v`: the condition's meaning, negated (see truth()).
    bool operator!() const noexcept { return !truth(); }

    // ── String helpers in the shape of yeet_core.h's, on the one representation ──
    int64_t length() const {                        // bytes (C4 decides the unit, here and nowhere else)
        if (__builtin_expect(!isString(), 0)) {
            wrong("String");
        }
        return static_cast<int64_t>(slength());
    }
    Value charAt(int64_t idx) const {
        int64_t sz = length();
        if (idx < 0 || idx >= sz) {
            throw Exception("String.charAt: index " + ::std::to_string(idx) + " out of bounds (length=" + ::std::to_string(sz) + ")");
        }
        return from(sdata() + idx, 1);
    }
    Value substringFromTo(int64_t start, int64_t end) const {
        int64_t sz = length();
        if (start < 0 || start > sz) {
            throw Exception("String.substringFrom: start " + ::std::to_string(start) + " out of bounds (length=" + ::std::to_string(sz) + ")");
        }
        if (end < start || end > sz) {
            throw Exception("String.substringFrom: end " + ::std::to_string(end) + " out of bounds (length=" + ::std::to_string(sz) + ")");
        }
        return from(sdata() + start, static_cast<size_t>(end - start));
    }
    static Value concat(const Value& a, const Value& x) {
        ::std::string_view l = a.stringView(), r = x.stringView();
        ::std::string tmp; tmp.reserve(l.size() + r.size()); tmp.append(l); tmp.append(r);
        return from(::std::move(tmp));
    }

    // The bytes of a String payload (either layout).
    const char* sdata() const noexcept { return tag == Tag::SmallString ? small_data() : s->str.data(); }
    size_t slength() const noexcept { return tag == Tag::SmallString ? slen : s->str.size(); }

private:
    char*       small_data()       noexcept { return reinterpret_cast<char*>(this); }
    const char* small_data() const noexcept { return reinterpret_cast<const char*>(this); }
    void copy_bits(const Value& x) noexcept { ::std::memcpy(static_cast<void*>(this), &x, sizeof(Value)); }
    // Inline primitives and small strings are the common case: one tag test, nothing
    // else; the refcount work is out of line so copies and destructors stay tiny.
    bool hasHeap_() const noexcept { return tag == Tag::String || tag == Tag::Object; }
    void retain_() noexcept {
        if (__builtin_expect(hasHeap_(), 0)) {
            retain_slow_();
        }
    }
    // always_inline: GCC was outlining this two-instruction test into an .isra clone and
    // paying a call per temporary to learn it held an Int (bench/onevalue/scalar).
    __attribute__((always_inline)) void release_() noexcept {
        if (__builtin_expect(hasHeap_(), 0)) {
            release_slow_();
        }
    }
    __attribute__((noinline)) void retain_slow_() noexcept {
        if (tag == Tag::String) {
            YeetHeapString::retain(s);
        } else {
            YeetObjectCell::retain(o);
        }
    }
    __attribute__((noinline)) void release_slow_() noexcept {
        if (tag == Tag::String) {
            YeetHeapString::release(s);
        } else {
            YeetObjectCell::release(o);
        }
    }
    [[noreturn]] void wrong(const char* want) const {
        throw Exception(::std::string("Value: expected ") + want + ", found " + typeName()
                        + (isNull() ? "" : " (" + toString() + ")"));
    }
    [[noreturn]] static Value arith_error(const char* op, const Value& a, const Value& x) {
        throw Exception(::std::string("Value: `") + op + "` on " + a.typeName() + " and " + x.typeName());
    }
};

static_assert(sizeof(Value) == 16, "Value is 16 bytes (handoff §4)");
static_assert(offsetof(Value, ext) == 8 && offsetof(Value, slen) == 14 && offsetof(Value, tag) == 15,
              "Value layout: payload, 6 small-string bytes, small length, tag");
static_assert(::std::is_nothrow_move_constructible_v<Value>, "Value moves without throwing");

}  // namespace Yeet::Core

// std::hash<Value>, so Map<Value, Value> / Set<Value> are std::unordered_* over the one
// type; declared here, before the helpers below instantiate a YeetSet<Value>.
namespace std {
template<> struct hash<::Yeet::Core::Value> {
    size_t operator()(const ::Yeet::Core::Value& v) const noexcept { return v.hash(); }
};
}  // namespace std

namespace Yeet::Core {

// (The std::any ↔ Value bridge that carried phase 2 is gone — phase 4: no std::any is
// emitted or held anywhere; an untyped element is a Value and nothing else.)

inline ::std::string yeet_to_string(const Value& v) { return v.toString(); }

// A std::string COPY of a String in any spelling — for a slot that must hold a
// std::string (an element of a typed String array literal): a Value's bytes are
// copied out without promoting it, a std::string passes through.
inline ::std::string yeet_std_string(const Value& v) { return v.asString(); }
inline ::std::string yeet_std_string(::std::string&& s) { return ::std::move(s); }
inline ::std::string yeet_std_string(const ::std::string& s) { return s; }
inline ::std::string yeet_std_string(const char* s) { return ::std::string(s); }

// A String Value as a std::string key with no promotion (declared in yeet_core.h):
// a heap String hands its block's std::string; an inline String is copied into a
// per-lane scratch — SSO, no allocation — good until the next call on this lane.
inline const ::std::string& yeet_key_view(const Value& v) {
    if (__builtin_expect(v.tag == Value::Tag::String, 1)) {
        return v.s->str;
    }
    if (v.tag == Value::Tag::SmallString) {
        static thread_local ::std::string scratch;
        scratch.assign(v.sdata(), v.slen);
        return scratch;
    }
    return v.str();   // not a String: str() raises the type error
}

// The key a Value spells into a primitive-keyed container (declared in yeet_core.h).
template<typename K> struct yeet_key_conv { static K get(const Value& v) { return v.unbox<K>(); } };
template<> struct yeet_key_conv<::std::string> { static const ::std::string& get(const Value& v) { return yeet_key_view(v); } };

// Phase 5: B5's checked Int helpers, on Values. Codegen emits `yeet_int_add(a, b)` when
// both operands are Int; the operands are Values now (or a literal beside one), and the
// operator forms above carry B5's checks for Int/Int, IEEE for Float, the type error
// for the rest — so these are the operators under the names codegen already spells.
template<typename A, typename B, typename = ::std::enable_if_t<::std::is_same_v<A, Value> || ::std::is_same_v<B, Value>>>
inline Value yeet_int_add(const A& a, const B& b) { return Value(a) + Value(b); }
template<typename A, typename B, typename = ::std::enable_if_t<::std::is_same_v<A, Value> || ::std::is_same_v<B, Value>>>
inline Value yeet_int_sub(const A& a, const B& b) { return Value(a) - Value(b); }
template<typename A, typename B, typename = ::std::enable_if_t<::std::is_same_v<A, Value> || ::std::is_same_v<B, Value>>>
inline Value yeet_int_mul(const A& a, const B& b) { return Value(a) * Value(b); }
template<typename A, typename B, typename = ::std::enable_if_t<::std::is_same_v<A, Value> || ::std::is_same_v<B, Value>>>
inline Value yeet_int_divide(const A& a, const B& b) { return Value(a) / Value(b); }
template<typename A, typename B, typename = ::std::enable_if_t<::std::is_same_v<A, Value> || ::std::is_same_v<B, Value>>>
inline Value yeet_int_remainder(const A& a, const B& b) { return Value(a) % Value(b); }
// `unchecked { }`: the wrapping operators on Values, in the three shapes codegen emits
// (Value/Value, Value/literal, literal/Value). Int/Int wraps; anything else is the same
// as the checked operator (Float arithmetic has no overflow to wrap; a type error is a
// type error inside unchecked too) — so the slow paths are shared.
#define YEET_VALUE_WRAPPING_(NAME, RAW, SLOW)                                                                  \
    __attribute__((always_inline)) inline Value NAME(const Value& a, const Value& b) {                           \
        if (__builtin_expect(a.tag == Value::Tag::Int && b.tag == Value::Tag::Int, 1)) return Value::from(RAW(a.i, b.i)); \
        return Value::SLOW(a, b);                                                                              \
    }                                                                                                          \
    __attribute__((always_inline)) inline Value NAME(const Value& a, int64_t b) {                                \
        if (__builtin_expect(a.tag == Value::Tag::Int, 1)) return Value::from(RAW(a.i, b));                      \
        return Value::SLOW(a, Value(b));                                                                       \
    }                                                                                                          \
    __attribute__((always_inline)) inline Value NAME(int64_t a, const Value& b) {                                \
        if (__builtin_expect(b.tag == Value::Tag::Int, 1)) return Value::from(RAW(a, b.i));                      \
        return Value::SLOW(Value(a), b);                                                                       \
    }
YEET_VALUE_WRAPPING_(yeet_int_add_wrapping, yeet_int_add_wrapping, add_slow_)
YEET_VALUE_WRAPPING_(yeet_int_sub_wrapping, yeet_int_sub_wrapping, sub_slow_)
YEET_VALUE_WRAPPING_(yeet_int_mul_wrapping, yeet_int_mul_wrapping, mul_slow_)
#undef YEET_VALUE_WRAPPING_
inline Value yeet_int_shl_wrapping(const Value& a, const Value& b) {
    if (__builtin_expect(a.tag == Value::Tag::Int && b.tag == Value::Tag::Int, 1)) {
        return Value::from(yeet_int_shl_wrapping(a.i, b.i));
    }
    return a << b;                                                   // the checked operator's type error
}
inline Value yeet_int_shl_wrapping(const Value& a, int64_t b) { return yeet_int_shl_wrapping(a, Value(b)); }
inline Value yeet_int_shr_wrapping(const Value& a, const Value& b) {
    if (__builtin_expect(a.tag == Value::Tag::Int && b.tag == Value::Tag::Int, 1)) {
        return Value::from(yeet_int_shr_wrapping(a.i, b.i));
    }
    return a >> b;
}
inline Value yeet_int_shr_wrapping(const Value& a, int64_t b) { return yeet_int_shr_wrapping(a, Value(b)); }
inline Value yeet_int_negate_wrapping(const Value& a) {
    if (__builtin_expect(a.tag == Value::Tag::Int, 1)) {
        return Value::from(yeet_int_negate_wrapping(a.i));
    }
    return -a;                                                       // Float negates; else the type error
}
template<typename A, typename = ::std::enable_if_t<::std::is_arithmetic_v<A>>> inline A yeet_int_negate_wrapping(A a) { return yeet_int_negate_wrapping((int64_t)a); }

// A Value beside an Int literal (`i * 7`, `sum % 1000003`, `i + 1`): the five hot
// operators with the literal already an int64_t, so no temporary Value is built, copied
// and released for it each time round a loop (bench/onevalue/scalar, : one such
// temporary cost a 16-byte store, a reload, a tag extract and the retain/release test).
// Same checks, same slow path as the Value/Value form — the literal is just boxed late.
#define YEET_VALUE_INT_FAST_(NAME, RAW, SLOW)                                                                 \
    __attribute__((always_inline)) inline Value NAME(const Value& a, int64_t b) {                             \
        if (__builtin_expect(a.tag == Value::Tag::Int, 1)) return Value::from(RAW(a.i, b));                   \
        return Value::SLOW(a, Value(b));                                                                      \
    }                                                                                                         \
    __attribute__((always_inline)) inline Value NAME(int64_t a, const Value& b) {                             \
        if (__builtin_expect(b.tag == Value::Tag::Int, 1)) return Value::from(RAW(a, b.i));                   \
        return Value::SLOW(Value(a), b);                                                                      \
    }
YEET_VALUE_INT_FAST_(yeet_int_add,       yeet_int_add,       add_slow_)
YEET_VALUE_INT_FAST_(yeet_int_sub,       yeet_int_sub,       sub_slow_)
YEET_VALUE_INT_FAST_(yeet_int_mul,       yeet_int_mul,       mul_slow_)
YEET_VALUE_INT_FAST_(yeet_int_divide,    yeet_int_divide,    div_slow_)
YEET_VALUE_INT_FAST_(yeet_int_remainder, yeet_int_remainder, rem_slow_)
#undef YEET_VALUE_INT_FAST_
template<typename A, typename B, typename = ::std::enable_if_t<::std::is_same_v<A, Value> || ::std::is_same_v<B, Value>>>
inline Value yeet_int_shl(const A& a, const B& b) { return Value(a) << Value(b); }
template<typename A, typename B, typename = ::std::enable_if_t<::std::is_same_v<A, Value> || ::std::is_same_v<B, Value>>>
inline Value yeet_int_shr(const A& a, const B& b) { return Value(a) >> Value(b); }
inline Value yeet_int_negate(const Value& a) { return -a; }

// Float `%` (tranche 1, session 2b). Value % Value already does fmod for a Float
// operand (rem_slow_); a raw double has no C++ `%`, so codegen routes `%` here whenever
// either operand infers Float. Both-arithmetic: fmod on doubles; anything with a Value:
// the Value operator, same semantics, same type error for a non-number.
template<typename A, typename B, typename = ::std::enable_if_t<::std::is_arithmetic_v<A> && ::std::is_arithmetic_v<B>>>
inline double yeet_float_remainder(A a, B b) { return ::std::fmod(static_cast<double>(a), static_cast<double>(b)); }
inline Value yeet_float_remainder(const Value& a, const Value& b) { return a % b; }
template<typename B, typename = ::std::enable_if_t<::std::is_arithmetic_v<B>>>
inline Value yeet_float_remainder(const Value& a, B b) { return a % Value(b); }
template<typename A, typename = ::std::enable_if_t<::std::is_arithmetic_v<A>>>
inline Value yeet_float_remainder(A a, const Value& b) { return Value(a) % b; }

// A Float slot holds a Float: the store into a
// declared non-nullable Float local that stays a Value goes through this, so `Float f =
// 3;` holds 3.0 — as the raw `double` carrier does through yeet_arg_float — and `f / 2`
// is 1.5 in both representations. Identity on a Float Value; a type error for a
// non-number, which the checker already keeps out.
inline Value yeet_float_box(const Value& v) {
    if (__builtin_expect(v.tag == Value::Tag::Float, 1)) {
        return v;
    }
    return Value::from(v.asFloat());
}
inline double yeet_float_box(double a) { return a; }                 // a raw double slot: identity

// Float-loop barrier. The transpiler calls this on a raw Float local just before
// and just after a loop that accumulates into it. The value goes through a volatile copy, so
// the compiler must treat what the loop works on as a new value that lives nowhere else —
// and gives it a register. Without it g++ keeps a double that is live across any call with
// an unwind cleanup in a stack slot for its whole life (x86-64 has no callee-saved
// floating-point register and g++ does not split the value's life at the loop), and the
// loop carries its sum through memory: 2.26x the time of the same loop in C++. The value
// is unchanged; the cost is one store and one load. See codegen_statements.py
// (_float_settle_names) for where it is emitted, and tests/cpp/test_float_settle.cpp.
inline void yeet_float_settle(double& x) noexcept { volatile double keep = x; x = keep; }
template<typename A, typename = ::std::enable_if_t<::std::is_arithmetic_v<A> && !::std::is_same_v<A, double>>>
inline Value yeet_float_box(A a) { return Value::from(static_cast<double>(a)); }

// The Int / Float property routes codegen spells on a number slot (phase 5: the slot is
// a Value; a raw number still works, for a typed element read straight off a vector).
inline Value yeet_num_abs(const Value& v) {
    if (__builtin_expect(v.tag == Value::Tag::Int, 1)) {
        return Value(Math::abs(v.i));
    }
    return Value(Math::abs(v.asFloat()));
}
inline int64_t yeet_num_abs(int64_t x) { return Math::abs(x); }
inline double  yeet_num_abs(double x)  { return Math::abs(x); }
inline bool yeet_float_isnan(const Value& v) { return ::std::isnan(v.asFloat()); }
inline bool yeet_float_isnan(double x) { return ::std::isnan(x); }
inline bool yeet_float_isinf(const Value& v) { return ::std::isinf(v.asFloat()); }
inline bool yeet_float_isinf(double x) { return ::std::isinf(x); }

// ── Phase 6: the module boundary, spelled ──────────────────────────────────────────
// A native route whose manifest declares `param_types` gets each argument through one
// of these, chosen by the DECLARED Yeet type — not by C++ overload resolution. The
// seam is then visible in generated code, one helper per declared type, and a tool
// can refuse a route without a declaration. A plain number or std::string passes
// through (a literal never crosses the seam: codegen leaves it bare).
inline int64_t yeet_arg_int(const Value& v) { return v.asInt(); }
inline double  yeet_arg_float(const Value& v) { return v.asFloat(); }      // an Int widens, as Yeet does
inline bool    yeet_arg_bool(const Value& v) { return v.asBool(); }
template<typename A, typename = ::std::enable_if_t<::std::is_arithmetic_v<A>>> inline A yeet_arg_int(A a) { return a; }
template<typename A, typename = ::std::enable_if_t<::std::is_arithmetic_v<A>>> inline A yeet_arg_float(A a) { return a; }
template<typename A, typename = ::std::enable_if_t<::std::is_arithmetic_v<A>>> inline A yeet_arg_bool(A a) { return a; }
// A String argument as a VIEW: the native's `const std::string&` binds to the heap
// block's string, or to a copy of the inline bytes held in this object for the length
// of the call — no promotion of the Value, any number of String arguments per call.
struct YeetStrArg {
    const ::std::string* ext = nullptr;
    ::std::string own;
    YeetStrArg(const Value& v) {
        if (v.tag == Value::Tag::String) {
            ext = &v.s->str;
        } else if (v.tag == Value::Tag::SmallString) {
            own.assign(v.sdata(), v.slen);
        } else {
            (void)v.str(); // the type error
        }
    }
    YeetStrArg(const ::std::string& s) : ext(&s) {}
    YeetStrArg(::std::string&& s) : own(::std::move(s)) {}
    YeetStrArg(const char* s) : own(s) {}
    YeetStrArg(const YeetStrArg&) = delete;                  // a view: never copied past the call
    YeetStrArg(YeetStrArg&& o) noexcept : ext(o.ext), own(::std::move(o.own)) {}
    operator const ::std::string&() const noexcept { return ext ? *ext : own; }
    operator ::std::string_view() const noexcept { const ::std::string& r = *this; return ::std::string_view(r); }
    const ::std::string& str() const noexcept { return *this; }
};
// A route template may use a declared String argument in an EXPRESSION rather than a
// call — `({recv} + {0})` is `cat:` — so the view takes part in the String operators
// a std::string would: concatenation (a Value on the left stays a Value), equality.
// (Exact-match templates: a non-template taking `const YeetStrArg&` would make
// `value + "lit"` ambiguous between boxing the literal and viewing it.)
#define YEET_CORE_STRARG_ONLY template<typename S, typename = ::std::enable_if_t<::std::is_same_v<S, YeetStrArg>>>
YEET_CORE_STRARG_ONLY inline Value operator+(const Value& a, const S& b) { return a + Value::from(b.str()); }
YEET_CORE_STRARG_ONLY inline ::std::string operator+(const ::std::string& a, const S& b) { return a + b.str(); }
YEET_CORE_STRARG_ONLY inline ::std::string operator+(const S& a, const ::std::string& b) { return a.str() + b; }
YEET_CORE_STRARG_ONLY inline ::std::string operator+(const char* a, const S& b) { return a + b.str(); }
YEET_CORE_STRARG_ONLY inline bool operator==(const Value& a, const S& b) { return a == b.str(); }
YEET_CORE_STRARG_ONLY inline bool operator!=(const Value& a, const S& b) { return a != b.str(); }
YEET_CORE_STRARG_ONLY inline bool operator==(const ::std::string& a, const S& b) { return a == b.str(); }
YEET_CORE_STRARG_ONLY inline bool operator!=(const ::std::string& a, const S& b) { return a != b.str(); }
#undef YEET_CORE_STRARG_ONLY
inline YeetStrArg yeet_arg_string(const Value& v) { return YeetStrArg(v); }
inline YeetStrArg yeet_arg_string(const ::std::string& s) { return YeetStrArg(s); }
inline YeetStrArg yeet_arg_string(::std::string&& s) { return YeetStrArg(::std::move(s)); }
inline YeetStrArg yeet_arg_string(const char* s) { return YeetStrArg(s); }
// Anything that is not a String passes through yeet_arg_string unchanged (as an arithmetic
// value does through yeet_arg_int): an `as_string` slot whose argument the transpiler could
// not type — an enum member, an object — keeps the call it always had instead of a bad view.
// An lvalue passes by reference (the same object); an rvalue is moved out by value, so the
// result never refers to a temporary that ended with the call's full expression.
#define YEET_CORE_NOT_A_STRING_(X) (!::std::is_same_v<::std::decay_t<X>, Value> \
    && !::std::is_same_v<::std::decay_t<X>, ::std::string> \
    && !::std::is_same_v<::std::decay_t<X>, YeetStrArg> && !::std::is_convertible_v<X, const char*>)
template<typename X, typename = ::std::enable_if_t<YEET_CORE_NOT_A_STRING_(X&)>>
inline X& yeet_arg_string(X& x) noexcept { return x; }
template<typename X, typename = ::std::enable_if_t<YEET_CORE_NOT_A_STRING_(X) && !::std::is_lvalue_reference_v<X>>>
inline X yeet_arg_string(X&& x) { return ::std::move(x); }
#undef YEET_CORE_NOT_A_STRING_
// A hop-prelude binding (codegen _lane_hop_args): an argument evaluated on the caller and
// captured by value into the posted body. A YeetStrArg is a view that must not outlive the
// call, so it is materialised as an owned std::string; anything else binds as itself.
inline ::std::string yeet_hop_bind(YeetStrArg&& a) { return ::std::string(a.str()); }
template<typename A, typename = ::std::enable_if_t<!::std::is_same_v<::std::decay_t<A>, YeetStrArg>>>
inline ::std::decay_t<A> yeet_hop_bind(A&& a) { return ::std::forward<A>(a); }
// A nullable primitive argument into a native's optional<T>.
inline ::std::optional<int64_t> yeet_arg_opt_int(const Value& v) { return v.unbox<::std::optional<int64_t>>(); }
inline ::std::optional<double>  yeet_arg_opt_float(const Value& v) { return v.unbox<::std::optional<double>>(); }
inline ::std::optional<bool>    yeet_arg_opt_bool(const Value& v) { return v.unbox<::std::optional<bool>>(); }
inline ::std::optional<::std::string> yeet_arg_opt_string(const Value& v) { return v.unbox<::std::optional<::std::string>>(); }
template<typename T> inline ::std::optional<T> yeet_arg_opt_int(const ::std::optional<T>& o) { return o; }
template<typename T> inline ::std::optional<T> yeet_arg_opt_float(const ::std::optional<T>& o) { return o; }
template<typename T> inline ::std::optional<T> yeet_arg_opt_bool(const ::std::optional<T>& o) { return o; }
template<typename T> inline ::std::optional<T> yeet_arg_opt_string(const ::std::optional<T>& o) { return o; }
inline ::std::optional<int64_t> yeet_arg_opt_int(::std::nullopt_t) { return ::std::nullopt; }
inline ::std::optional<double>  yeet_arg_opt_float(::std::nullopt_t) { return ::std::nullopt; }
inline ::std::optional<bool>    yeet_arg_opt_bool(::std::nullopt_t) { return ::std::nullopt; }
inline ::std::optional<::std::string> yeet_arg_opt_string(::std::nullopt_t) { return ::std::nullopt; }

// Math on Values (declared in the class; phase 5).
template<typename V, typename>
inline V Math::abs(const V& x) { return yeet_num_abs(x); }
template<typename V, typename W, typename>
inline Value Math::min_b(const V& a, const W& b) { Value x(a), y(b); return (x < y) ? x : y; }
template<typename V, typename W, typename>
inline Value Math::max_b(const V& a, const W& b) { Value x(a), y(b); return (x > y) ? x : y; }

// A primitive in any spelling AS a Value, for the two arms of a `?:` to agree on: a
// Value passes through by reference (no copy, no retain), a std::string, a literal
// or a plain number is boxed. Without this `c ? ("@" ++ v) : ""` and `c ? n / 2 : 0`
// are ambiguous — a Value and the raw type each convert to the other (the first
// found by the yeet CLI build, the second by the Life demo).
inline const Value& yeet_as_value(const Value& v) noexcept { return v; }
inline Value yeet_as_value(::std::string&& s) { return Value(::std::move(s)); }
inline Value yeet_as_value(const ::std::string& s) { return Value::from(s); }
inline Value yeet_as_value(const char* s) { return Value::from(s); }
template<typename A, typename = ::std::enable_if_t<::std::is_arithmetic_v<A> || ::std::is_enum_v<A>>>
inline Value yeet_as_value(A a) { return Value(a); }

// StringBuilder / MutableString taking a String Value: its bytes, straight into the
// buffer — a one-byte Value appended per character (the lexer's token builder) never
// becomes a std::string. Off the home lane a MutableString copies the bytes into the
// queued send, as the std::string form does.
// `append:` of a Value: a String's bytes as they are; any other tag — an Int, a Float, a
// Bool, an enum (phase 5: all Values now) — its text, exactly as the int64_t / double /
// bool overloads spelled it (std::to_string, yeet_dtoa, "true"/"false").
inline void _value_append_text(::std::string& buf, const Value& v) {
    if (v.isString()) { auto sv = v.stringView(); buf.append(sv.data(), sv.size());
    } else {
        buf += v.toString();
    }
}
inline void StringBuilder::append(const Value& v)     { _value_append_text(_buf, v); }
inline void StringBuilder::appendLine(const Value& v) { _value_append_text(_buf, v); _buf += '\n'; }
inline void MutableString::append(const Value& v) {
    if (!_yeet_home_lane->has_thread() || _yeet_home_lane->is_current()) { _value_append_text(_buf, v); return; }
    marshal([s = v.toString()](MutableString* m){ m->_buf += s; });
}
inline void MutableString::appendLine(const Value& v) {
    if (!_yeet_home_lane->has_thread() || _yeet_home_lane->is_current()) { _value_append_text(_buf, v); _buf += '\n'; return; }
    marshal([s = v.toString()](MutableString* m){ m->_buf += s; m->_buf += '\n'; });
}

// ── lane boundaries (D5) ──────────────────────────────────────────────────────
// What a trampoline captures into a hop, hands back from one, or a `copy` capture
// snapshots. With the counts atomic (D5 amended, see YeetHeapString) a Value's copy
// is lane-safe as it stands, so this is the same copy as for a primitive, a
// std::string or a homed object's shared_ptr: one count bump, no new block. The
// seam stays in codegen (every lane boundary spells it) so a per-lane treatment —
// a clone, a marshal — has one place to go if a payload ever needs it.
template<typename T>
inline T yeet_lane_copy(const T& v) { return v; }

// ── the hot String routes on a Value (phase 3) ───────────────────────────────
// The lexer and parser scan by charAt:, compare one-byte Strings, test whitespace and
// slice tokens; on a Value these work on the bytes in place — an inline String never
// becomes a std::string — and return a Value (inline when short). Everything else on
// the String route list reaches its yeet_string_* body through the const std::string&
// conversion.
namespace _value_detail {
    template<typename T> struct is_value : ::std::is_same<::std::decay_t<T>, Value> {};
    template<typename A> using if_value = ::std::enable_if_t<is_value<A>::value, int>;
}
// Each is a template viable only for a Value receiver, so a std::string or literal
// receiver still selects the std::string body (no ambiguity), and a Value receiver
// never converts.
template<typename A, _value_detail::if_value<A> = 0>
inline Value yeet_string_charAt(const A& s, int64_t index) { return s.charAt(index); }
template<typename A, _value_detail::if_value<A> = 0>
inline int64_t yeet_string_byteAt(const A& s, int64_t index) {
    int64_t sz = s.length();
    if (index < 0 || index >= sz) {
        throw Exception("String.byteAt: index " + ::std::to_string(index) + " out of bounds (length=" + ::std::to_string(sz) + ")");
    }
    return static_cast<int64_t>(static_cast<unsigned char>(s.sdata()[index]));
}
template<typename A, _value_detail::if_value<A> = 0>
inline Value yeet_string_substringFrom_to(const A& s, int64_t start, int64_t end) { return s.substringFromTo(start, end); }
template<typename A, _value_detail::if_value<A> = 0>
inline Value yeet_string_substring_length(const A& s, int64_t start, int64_t len) {
    int64_t sz = s.length();
    if (start < 0 || start > sz) {
        throw Exception("String.substring: start " + ::std::to_string(start) + " out of bounds (length=" + ::std::to_string(sz) + ")");
    }
    if (len < 0 || len > sz - start) {   // Finding 2: overflow-safe (no start+len wrap), matching yeet_string_substring_length
        throw Exception("String.substring: length " + ::std::to_string(len) + " exceeds available characters from index " + ::std::to_string(start));
    }
    return s.substringFromTo(start, start + len);
}
#define YEET_VALUE_FIRST_BYTE_PREDICATE(name, test) \
    template<typename A, _value_detail::if_value<A> = 0> \
    inline bool name(const A& s) { return s.length() > 0 && test(static_cast<unsigned char>(s.sdata()[0])); }
YEET_VALUE_FIRST_BYTE_PREDICATE(yeet_string_isWhitespace,   ::std::isspace)
YEET_VALUE_FIRST_BYTE_PREDICATE(yeet_string_isDigit,        ::std::isdigit)
YEET_VALUE_FIRST_BYTE_PREDICATE(yeet_string_isLetter,       ::std::isalpha)
YEET_VALUE_FIRST_BYTE_PREDICATE(yeet_string_isAlphanumeric, ::std::isalnum)
YEET_VALUE_FIRST_BYTE_PREDICATE(yeet_string_isUppercase,    ::std::isupper)
YEET_VALUE_FIRST_BYTE_PREDICATE(yeet_string_isLowercase,    ::std::islower)
YEET_VALUE_FIRST_BYTE_PREDICATE(yeet_string_isPunctuation,  ::std::ispunct)
#undef YEET_VALUE_FIRST_BYTE_PREDICATE
template<typename A, _value_detail::if_value<A> = 0>
inline Value yeet_string_first(const A& s) { return s.length() == 0 ? Value::from("", 0) : Value::from(s.sdata(), 1); }
template<typename A, _value_detail::if_value<A> = 0>
inline Value yeet_string_last(const A& s)  { return s.length() == 0 ? Value::from("", 0) : Value::from(s.sdata() + s.slength() - 1, 1); }
template<typename A, _value_detail::if_value<A> = 0>
inline int64_t yeet_string_asciiValue(const A& s) { return s.length() == 0 ? 0 : static_cast<int64_t>(static_cast<unsigned char>(s.sdata()[0])); }
template<typename A, _value_detail::if_value<A> = 0>
inline bool yeet_string_isBlank(const A& s) { return s.stringView().find_first_not_of(" \t\n\r") == ::std::string_view::npos; }
// The two-argument routes: one template each, viable only when a side IS a Value, so a
// call with two std::strings or two literals still picks the std::string body and a
// call with a Value on either side never has to convert the other side to a Value.
namespace _value_detail {
    template<typename A, typename B> using if_either_value =
        ::std::enable_if_t<is_value<A>::value || is_value<B>::value, int>;
    inline ::std::string_view sv(const Value& v) { return v.stringView(); }
    inline ::std::string_view sv(const ::std::string& s) { return s; }
    inline ::std::string_view sv(::std::string_view s) { return s; }
    inline ::std::string_view sv(const char* s) { return s; }
    inline ::std::string_view sv(const YeetStrArg& a) { return a.str(); }     // phase 6: a declared String argument
}
template<typename A, typename B, _value_detail::if_either_value<A, B> = 0>
inline int64_t yeet_string_indexOf(const A& s, const B& sub) {
    size_t pos = _value_detail::sv(s).find(_value_detail::sv(sub));
    return pos == ::std::string_view::npos ? -1 : static_cast<int64_t>(pos);
}
template<typename A, typename B, _value_detail::if_either_value<A, B> = 0>
inline int64_t yeet_string_lastIndexOf(const A& s, const B& sub) {
    size_t pos = _value_detail::sv(s).rfind(_value_detail::sv(sub));
    return pos == ::std::string_view::npos ? -1 : static_cast<int64_t>(pos);
}
template<typename A, typename B, _value_detail::if_either_value<A, B> = 0>
inline bool yeet_string_contains(const A& s, const B& sub) {
    return _value_detail::sv(s).find(_value_detail::sv(sub)) != ::std::string_view::npos;
}
template<typename A, typename B, _value_detail::if_either_value<A, B> = 0>
inline bool yeet_string_startsWith(const A& s, const B& p) {
    auto a = _value_detail::sv(s), b = _value_detail::sv(p);
    return a.size() >= b.size() && a.compare(0, b.size(), b) == 0;
}
template<typename A, typename B, _value_detail::if_either_value<A, B> = 0>
inline bool yeet_string_endsWith(const A& s, const B& p) {
    auto a = _value_detail::sv(s), b = _value_detail::sv(p);
    return a.size() >= b.size() && a.compare(a.size() - b.size(), b.size(), b) == 0;
}
inline ::std::ostream& operator<<(::std::ostream& os, const Value& v) { return os << v.toString(); }

// ── the single-definition helpers the ladders become (handoff §4, "what each row becomes") ──

// `??` on a Value: Value::orElse. The default is boxed, so `[m get:k] ?? 0` is one call.
template<typename D>
inline Value yeet_value_or(const Value& v, const D& def) { return v.isNull() ? Value::box(def) : v; }

// `a ?? b` where `a` is a nullable primitive — a Value since phase 2, or still an
// optional<T> from a native / the Core ladders. The result has the Yeet type of `a`,
// which codegen names as R when it knows it (yeet_or_as<R>); when it does not, the
// default's own type decides (yeet_or): an Int literal gives Int, a Float literal
// Float, a string literal String. A Float Value coalesced with an Int default through
// the deduced form is a type error, not a truncation.
template<typename R, typename D>
inline R yeet_or_as(const Value& v, D&& def) {
    if (v.isNull()) {
        return static_cast<R>(::std::forward<D>(def));
    }
    return v.unbox<R>();
}
template<typename R, typename T, typename D>
inline R yeet_or_as(const ::std::optional<T>& v, D&& def) {
    return v.has_value() ? static_cast<R>(*v) : static_cast<R>(::std::forward<D>(def));
}
template<typename R, typename D>
inline R yeet_or_as(const R& v, D&& /*def*/) { return v; }         // a non-nullable left: identity, as today
namespace _value_detail {
    template<typename D> struct or_result { using type = D; };
    template<> struct or_result<const char*> { using type = ::std::string; };
    template<> struct or_result<char*>       { using type = ::std::string; };
    template<> struct or_result<int>         { using type = int64_t; };
    template<> struct or_result<long>        { using type = int64_t; };
    template<> struct or_result<long long>   { using type = int64_t; };
    template<> struct or_result<unsigned>    { using type = int64_t; };
    template<> struct or_result<float>       { using type = double; };
    template<> struct or_result<::std::string_view> { using type = ::std::string; };
}
template<typename D>
inline auto yeet_or(const Value& v, D&& def) {
    using R = typename _value_detail::or_result<::std::decay_t<D>>::type;
    return yeet_or_as<R>(v, ::std::forward<D>(def));
}
inline ::std::string yeet_or(const Value& v, const char* def) { return yeet_or_as<::std::string>(v, def); }

// The guard-send / guard-dot helpers on a Value: already nullable, so a pass-through
// (as yeet_make_opt is for an optional<T>), and the one null when the chain stops.
inline Value yeet_make_opt(const Value& v) { return v; }
template<> struct yeet_null_like<Value>        { using type = Value; static type make() { return Value(); } };
template<> struct yeet_null_like<Value&>       : yeet_null_like<Value> {};
template<> struct yeet_null_like<const Value&> : yeet_null_like<Value> {};
template<> struct yeet_null_like<Value&&>      : yeet_null_like<Value> {};
template<> struct yeet_null_like<const Value>  : yeet_null_like<Value> {};

// A typed primitive collection built from a Value-element result (`Array#String xs =
// [ys map:…]`, where the closure returned a String Value): element by element into
// the declared vector; a vector of the declared type passes straight through.
template<typename T, typename U>
inline ::std::vector<T> yeet_array_as(::std::vector<U>&& v) {
    if constexpr (::std::is_same_v<T, U>) {
        return ::std::move(v);
    } else {
        ::std::vector<T> r; r.reserve(v.size());
        for (auto& x : v) {
            r.push_back(yeet_elem_as<T>(x));
        }
        return r;
    }
}
template<typename T, typename U>
inline ::std::vector<T> yeet_array_as(const ::std::vector<U>& v) {
    if constexpr (::std::is_same_v<T, U>) {
        return v;
    } else {
        ::std::vector<T> r; r.reserve(v.size());
        for (const auto& x : v) {
            r.push_back(yeet_elem_as<T>(x));
        }
        return r;
    }
}

// `find:` — ONE function for every element representation: the matching element boxed,
// or Null. The typed ladder (yeet_find_result × 5) stays for today's emission; this is
// what phase 2 emits.
template<typename C, typename F>
inline Value yeet_value_find(const C& arr, F fn) {
    for (auto&& el : arr) {
        if (fn(el)) {
            return Value::box(el);
        }
    }
    return Value();
}
template<typename F>
inline Value yeet_value_find(const ::std::vector<Value>& arr, F fn) {
    for (const Value& el : arr) {
        if (fn(el)) {
            return el;
        }
    }
    return Value();
}

// `Map get:` — the value boxed, or Null; no optional<V> per value type.
// ADV-§1: the trailing pack absorbs the map's Hash/KeyEqual/Allocator, so this
// accepts a YeetMap whose hash is the per-process-seeded YeetSeededHash as well
// as a plain std::unordered_map.
template<typename K, typename V, typename Key, typename... MapRest>
inline Value yeet_value_map_get(const ::std::unordered_map<K, V, MapRest...>& m, const Key& key) {
    auto it = m.find(key);
    return it == m.end() ? Value() : Value::box(it->second);
}

// `at:` on a Value collection — bounds checked as yeet_array_at is, no any_cast.
inline const Value& yeet_value_at(const ::std::vector<Value>& v, int64_t idx) {
    if (idx < 0 || idx >= static_cast<int64_t>(v.size())) {
        throw IndexOutOfBoundsException(idx, static_cast<int64_t>(v.size()));
    }
    return v[static_cast<size_t>(idx)];
}
// Array#Int / #Float / #Bool stay specialised (D7): the element is boxed at the boundary.
template<typename T>
inline Value yeet_value_at(const ::std::vector<T>& v, int64_t idx) {
    if (idx < 0 || idx >= static_cast<int64_t>(v.size())) {
        throw IndexOutOfBoundsException(idx, static_cast<int64_t>(v.size()));
    }
    return Value::box(v[static_cast<size_t>(idx)]);
}

// ── Collection writes with an element that may be a Value ─────────────────────────
// `Array#String xs; [xs append:v]` stores a
// Value into a std::vector<std::string>; the implicit conversion that used to do it is
// explicit now. yeet_elem_as<T> is the one conversion (unbox for a Value, identity for a
// typed element), so these are the same for every element type and every carrier.
/// Adds an element to the end of the array.
template<typename T, typename X>
inline void yeet_array_append(::std::vector<T>& v, X&& x) { v.push_back(yeet_elem_as<T>(::std::forward<X>(x))); }
/// Inserts a string at the given index; raises if the index is out of bounds (0..length inclusive).
template<typename T, typename X>
inline void yeet_array_prepend(::std::vector<T>& v, X&& x) { v.insert(v.begin(), yeet_elem_as<T>(::std::forward<X>(x))); }
/// Inserts a string at the given index; raises if the index is out of bounds (0..length inclusive).
template<typename T, typename X>
inline void yeet_array_insert_at(::std::vector<T>& v, X&& x, int64_t at) {
    if (at < 0 || at > static_cast<int64_t>(v.size())) {
        throw IndexOutOfBoundsException(at, static_cast<int64_t>(v.size()));
    }
    v.insert(v.begin() + at, yeet_elem_as<T>(::std::forward<X>(x)));
}
/// Replaces the element at the given index with a new value.
template<typename T, typename X>
inline void yeet_array_set_at(::std::vector<T>& v, int64_t at, X&& x) {
    if (at < 0 || at >= static_cast<int64_t>(v.size())) {
        throw IndexOutOfBoundsException(at, static_cast<int64_t>(v.size()));
    }
    v[static_cast<size_t>(at)] = yeet_elem_as<T>(::std::forward<X>(x));
}
// A YeetEmptyArray (`@[]` with no element type yet) is a vector<int> that converts to any
// vector: appending to it in place has no element type to convert to — keep today's shape.
template<typename X> inline void yeet_array_append(YeetEmptyArray& v, X&& x) { v.push_back(::std::forward<X>(x)); }

// ── Value-aware forms of the String routes that take `const std::string&` ──────────
// With Value's conversion to
// `const std::string&` explicit, a String slot (a Value) reaching one of these routes
// needs a form that takes the Value itself. Each goes through YeetStrArg: a heap String
// by reference, an inline one copied into the view for the length of the call — never
// the str() scratch ring. Enabled when any argument is a Value, so the std::string forms
// above keep every call that was already a std::string.
namespace _value_detail {
    template<typename... Ts> struct any_value : ::std::bool_constant<(is_value<Ts>::value || ...)> {};
    template<typename... Ts> using if_any_value = ::std::enable_if_t<any_value<Ts...>::value, int>;
    // the view for one argument: an existing YeetStrArg by reference, anything else
    // (a Value, a std::string, a literal) through a YeetStrArg that lives for the call
    inline const YeetStrArg& sa(const YeetStrArg& a) { return a; }
    template<typename T, ::std::enable_if_t<!::std::is_same_v<::std::decay_t<T>, YeetStrArg>, int> = 0>
    inline YeetStrArg sa(const T& x) { return YeetStrArg(x); }
}
#define YEET_STR_ROUTE_1_(NAME)                                                                   \
    template<typename S, _value_detail::if_any_value<S> = 0>                                     \
    inline auto NAME(const S& s) { return NAME(_value_detail::sa(s).str()); }
#define YEET_STR_ROUTE_2S_(NAME)                                                                  \
    template<typename S, typename T, _value_detail::if_any_value<S, T> = 0>                      \
    inline auto NAME(const S& s, const T& t) { return NAME(_value_detail::sa(s).str(), _value_detail::sa(t).str()); }
#define YEET_STR_ROUTE_3S_(NAME)                                                                  \
    template<typename S, typename T, typename U, _value_detail::if_any_value<S, T, U> = 0>       \
    inline auto NAME(const S& s, const T& t, const U& u) {                                        \
        return NAME(_value_detail::sa(s).str(), _value_detail::sa(t).str(), _value_detail::sa(u).str()); }
YEET_STR_ROUTE_1_(yeet_string_codepoints)
YEET_STR_ROUTE_1_(yeet_string_hexValue)
YEET_STR_ROUTE_1_(yeet_string_jsonEscaped)
YEET_STR_ROUTE_1_(yeet_string_lines)
YEET_STR_ROUTE_1_(yeet_string_lowercased)
YEET_STR_ROUTE_1_(yeet_string_reversed)
YEET_STR_ROUTE_1_(yeet_string_toFloat)
YEET_STR_ROUTE_1_(yeet_string_toInt)
YEET_STR_ROUTE_1_(yeet_string_trimmed)
YEET_STR_ROUTE_1_(yeet_string_uppercased)
YEET_STR_ROUTE_1_(yeet_string_urlDecoded)
YEET_STR_ROUTE_1_(yeet_string_urlEncoded)
YEET_STR_ROUTE_1_(yeet_string_words)
YEET_STR_ROUTE_1_(yeet_string_display_width)   // TERM-3
YEET_STR_ROUTE_1_(yeet_string_graphemes)       // TERM-3
// TERM-3: truncatedToWidth: takes the String receiver plus an Int column count, so it is not
// one of the all-String shapes the macros cover — forward the receiver through sa().str().
template<typename S, _value_detail::if_any_value<S> = 0>
inline ::std::string yeet_string_truncated_to_width(const S& s, int64_t n) {
    return yeet_string_truncated_to_width(_value_detail::sa(s).str(), n);
}
YEET_STR_ROUTE_2S_(yeet_string_split)
YEET_STR_ROUTE_2S_(yeet_string_matches)
YEET_STR_ROUTE_3S_(yeet_string_replaceAll_with)
YEET_STR_ROUTE_3S_(yeet_string_replace_with)
template<typename S, typename C, _value_detail::if_any_value<S, C> = 0>
inline ::std::string yeet_string_padLeft_with(const S& s, int64_t width, const C& ch) { return yeet_string_padLeft_with(_value_detail::sa(s).str(), width, _value_detail::sa(ch).str()); }
template<typename S, typename C, _value_detail::if_any_value<S, C> = 0>
inline ::std::string yeet_string_padRight_with(const S& s, int64_t width, const C& ch) { return yeet_string_padRight_with(_value_detail::sa(s).str(), width, _value_detail::sa(ch).str()); }
template<typename S, _value_detail::if_any_value<S> = 0>
inline ::std::string yeet_string_repeat(const S& s, int64_t count) { return yeet_string_repeat(_value_detail::sa(s).str(), count); }
template<typename S, _value_detail::if_any_value<S> = 0>
inline ::std::optional<int64_t> yeet_string_toIntWithRadix(const S& s, int64_t radix) { return yeet_string_toIntWithRadix(_value_detail::sa(s).str(), radix); }
#undef YEET_STR_ROUTE_1_
#undef YEET_STR_ROUTE_2S_
#undef YEET_STR_ROUTE_3S_

}  // namespace Yeet::Core

#endif  // YEET_CORE_VALUE_H_INCLUDED
