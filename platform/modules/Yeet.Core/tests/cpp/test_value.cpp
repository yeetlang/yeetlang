// test_value.cpp — C++ unit tests for Yeet::Core::Value (Project Onevalue, phase 1).
//
// The §5 table test of the Onevalue handoff: for every operator and every conversion,
// `raw op == unbox(Value op box)` — or both throw — exhaustively over the tags, so the
// one representation is held to exactly the answers today's four give. Plus the
// contract the later phases build on:
//   * layout: 16 bytes, nothrow move; strings ≤ 14 bytes inline, longer ones on the heap;
//   * boxing/unboxing round-trips for Int, Float, Bool, Enum, String, Object, and from
//     today's optional<T> and shared_ptr<T>, including every null;
//   * the one null: Int?, String?, Pet? and an empty any all box to the same Value;
//   * `??` (Value::orElse / yeet_value_or) agrees with every rung of the yeet_or ladder,
//     the `std::string ?? "literal"` rung included;
//   * find:, Map get: and at: agree with yeet_array_find, YeetMap::get and yeet_array_at
//     on typed, pointer and any-element containers, nulls and bounds included;
//   * equality is value for primitives/strings and identity for objects (D4), hash is
//     consistent with it, toString spells everything as yeet_to_string does;
//   * refcounts: copies bump, destruction returns every count to where it was, boxing an
//     object holds exactly one shared_ptr reference and unboxing hands one out;
//   * a wrong tag is a loud Exception naming both types, never a default.

#include <catch2/catch_all.hpp>
#include "yeet_core.h"

#include <cmath>
#include <limits>
#include <memory>
#include <optional>
#include <string>
#include <thread>
#include <atomic>
#include <vector>

using namespace ::Yeet::Core;
using Tag = Value::Tag;

namespace {

enum class Suit { Hearts, Spades, Clubs };

struct Plain { int v; explicit Plain(int x) : v(x) {} };
struct PlainBase { virtual ~PlainBase() = default; int v = 1; };
struct PlainDerived : PlainBase { int w = 2; };
class Pet : public YTObject {
public:
    ::std::string name;
    explicit Pet(::std::string n) : name(::std::move(n)) {}
    ::std::string describe() const override { return "Pet(" + name + ")"; }
};
class Dog : public Pet { public: using Pet::Pet; };
// Generated classes get an operator<< that prints describe(); the test's do too, so
// yeet_to_string(shared_ptr<Pet>) compiles as it does for emitted code.
::std::ostream& operator<<(::std::ostream& os, const Pet& p) { return os << p.describe(); }

const int64_t I_MIN = ::std::numeric_limits<int64_t>::min();
const int64_t I_MAX = ::std::numeric_limits<int64_t>::max();

// The Int grid every arithmetic op is checked over: small, signed, and the overflow edges.
const ::std::vector<int64_t> kInts = {0, 1, -1, 2, -2, 7, -7, 10, 1000, -1000,
                                      I_MAX, I_MIN, I_MAX - 1, I_MIN + 1, 1LL << 32, -(1LL << 32), 3037000500LL};
const ::std::vector<double> kFloats = {0.0, -0.0, 1.0, -1.5, 2.5, 1e300, -1e300, 0.1, 3.0,
                                       ::std::numeric_limits<double>::infinity()};

// Run two computations and require the same outcome: the same value, or both throw.
template<typename A, typename B>
void same_outcome(A raw, B viaValue, const char* what) {
    INFO(what);
    bool rawThrew = false, valThrew = false;
    decltype(raw()) r{}; decltype(raw()) v{};
    try { r = raw(); } catch (const Exception&) { rawThrew = true; }
    try { v = viaValue(); } catch (const Exception&) { valThrew = true; }
    REQUIRE(rawThrew == valThrew);
    if (!rawThrew) {
        if constexpr (::std::is_floating_point_v<decltype(r)>) {
            if (::std::isnan(r)) REQUIRE(::std::isnan(v)); else REQUIRE(r == v);
        } else {
            REQUIRE(r == v);
        }
    }
}

} // namespace

// ───────────────────────── layout ─────────────────────────

TEST_CASE("Value is 16 bytes and moves without throwing", "[value][layout]") {
    STATIC_REQUIRE(sizeof(Value) == 16);
    STATIC_REQUIRE(::std::is_nothrow_move_constructible_v<Value>);
    STATIC_REQUIRE(::std::is_nothrow_move_assignable_v<Value>);
    STATIC_REQUIRE(::std::is_nothrow_copy_constructible_v<Value>);
    REQUIRE(Value().isNull());
    REQUIRE(Value::null_().kind() == Tag::Null);
}

TEST_CASE("Strings of up to 14 bytes are inline, longer ones are one heap block", "[value][string]") {
    for (size_t n = 0; n <= 40; ++n) {
        ::std::string s(n, 'a' + static_cast<char>(n % 26));
        Value v = Value::from(s);
        INFO("length " << n);
        REQUIRE(v.isString());
        REQUIRE(v.kind() == (n <= Value::kSmallMax ? Tag::SmallString : Tag::String));
        REQUIRE(v.asString() == s);
        REQUIRE(v.stringView() == s);
        REQUIRE(v.length() == static_cast<int64_t>(n));
        if (n > Value::kSmallMax) {
            REQUIRE(v.s->rc == 1);
            REQUIRE(v.s->str == s);                 // the block holds a real std::string
            REQUIRE(&static_cast<const ::std::string&>(v) == &v.s->str);   // a native gets it by reference
        }
    }
    // Embedded NULs survive both layouts.
    ::std::string z("a\0b", 3), zl("a\0b" "cdefghijklmnopqrstuvwxyz", 27);
    REQUIRE(Value::from(z).asString() == z);
    REQUIRE(Value::from(zl).asString() == zl);
    REQUIRE(Value::from(z) != Value::from(::std::string("a")));
}

TEST_CASE("Phase 3: a String Value is a std::string to a native, adopts a result by move, pools its blocks", "[value][string][phase3]") {
    // a long std::string result is adopted, not copied
    ::std::string big(64, 'b');
    const char* bytes = big.data();
    Value v = ::std::move(big);
    REQUIRE(v.kind() == Tag::String);
    REQUIRE(v.s->str.data() == bytes);
    // by-reference view for `const std::string&` parameters, no copy
    // The conversion to const std::string& is EXPLICIT (
    // conversion step 5): a `const std::string&` parameter no longer binds a Value by
    // itself — the caller says `.str()` / static_cast (and owns the ring rule), or the
    // callee takes the Value / a YeetStrArg. The §10 `self` corruption was the implicit
    // form binding a scratch slot nobody had asked for.
    static_assert(!::std::is_convertible_v<Value, const ::std::string&>, "Value -> const std::string& is explicit");
    static_assert(::std::is_constructible_v<const ::std::string&, Value>, "...but still available on request");
    auto takes_ref = [](const ::std::string& s) { return &s; };
    REQUIRE(takes_ref(v.str()) == &v.s->str);
    REQUIRE(takes_ref(static_cast<const ::std::string&>(v)) == &v.s->str);
    REQUIRE(yeet_string_uppercased(v) == ::std::string(64, 'B'));        // a std::string route: its Value-aware form (step 2)
    // an inline string asked for as a std::string is NOT promoted (:
    // the in-place promotion was a write to a const Value through a const_cast, a data
    // race for two lanes reading one Value object). It is copied into a per-lane scratch
    // slot; the Value's bytes and tag are untouched, and the value is unchanged.
    Value small = Value::box("abc");
    REQUIRE(small.kind() == Tag::SmallString);
    const ::std::string& r = small.str();
    REQUIRE(r == "abc");
    REQUIRE(small.kind() == Tag::SmallString);                           // still inline
    REQUIRE(small == Value::box("abc"));
    REQUIRE(small.hash() == Value::box("abc").hash());
    // two small Values referenced in one call each get their own slot (the ring)
    Value small2 = Value::box("xyz");
    auto two = [](const ::std::string& a, const ::std::string& b) { return a + "|" + b; };
    REQUIRE(two(small.str(), small2.str()) == "abc|xyz");
    // a reference is good until the lane has made kStrScratch further small-str() calls
    const ::std::string& keep = small.str();
    for (unsigned i = 0; i < Value::kStrScratch - 2; ++i) (void)static_cast<const ::std::string&>(small2);
    REQUIRE(keep == "abc");
    // the hot helpers never promote
    Value ch = Value::box("x");
    REQUIRE(yeet_string_isLetter(ch)); REQUIRE_FALSE(yeet_string_isDigit(ch)); REQUIRE(ch.kind() == Tag::SmallString);
    Value line = Value::box("let x = 10; // c");
    REQUIRE(yeet_string_charAt(line, 4).asString() == "x");
    REQUIRE(yeet_string_charAt(line, 4).kind() == Tag::SmallString);
    REQUIRE(yeet_string_byteAt(line, 0) == 'l');
    REQUIRE(yeet_string_substringFrom_to(line, 4, 5).asString() == "x");
    REQUIRE(yeet_string_substring_length(line, 8, 2).asString() == "10");
    REQUIRE_THROWS_AS(yeet_string_substring_length(line, 8, 99), Exception);        // as the std::string body: no clamping
    REQUIRE(yeet_string_indexOf(line, Value::box("=")) == 6);
    REQUIRE(yeet_string_indexOf(line, ::std::string("=")) == 6);         // mixed forms are not ambiguous
    REQUIRE(yeet_string_indexOf(::std::string("a=b"), Value::box("=")) == 1);
    REQUIRE(yeet_string_lastIndexOf(line, Value::box(" ")) == 14);
    REQUIRE(yeet_string_contains(line, Value::box("10")));
    REQUIRE(yeet_string_startsWith(line, Value::box("let")));
    REQUIRE(yeet_string_endsWith(line, Value::box("// c")));
    REQUIRE_FALSE(yeet_string_startsWith(line, Value::box("lex")));
    REQUIRE(yeet_string_isWhitespace(Value::box(" "))); REQUIRE_FALSE(yeet_string_isWhitespace(Value::box("")));
    REQUIRE(yeet_string_isBlank(Value::box(" \t")));  REQUIRE_FALSE(yeet_string_isBlank(line));
    REQUIRE(yeet_string_asciiValue(Value::box("A")) == 65);
    REQUIRE(line.kind() == Tag::String);                                  // (long: a block from the start)
    REQUIRE(line.size() == 16); REQUIRE_FALSE(line.empty()); REQUIRE(Value::box("").empty());
    // the helpers agree with their std::string originals
    ::std::string ls = line.asString();
    REQUIRE(yeet_string_indexOf(ls, ::std::string("10")) == yeet_string_indexOf(line, Value::box("10")));
    REQUIRE(yeet_string_charAt(ls, 2) == yeet_string_charAt(line, 2).asString());
    REQUIRE(yeet_string_substring_length(ls, 8, 8) == yeet_string_substring_length(line, 8, 8).asString());
    REQUIRE_THROWS_AS(yeet_string_charAt(line, 99), Exception);
    REQUIRE_THROWS_AS(yeet_string_byteAt(line, -1), Exception);
    // `++` is `+` in the emitted C++: two Strings concatenate, a number and a String do not
    REQUIRE((Value::box("ab") + Value::box("cd")).asString() == "abcd");
    REQUIRE((Value::box("ab") + ::std::string("cd")).asString() == "abcd");
    REQUIRE((Value::box(::std::string(20, 'x')) + Value::box("!")).asString() == ::std::string(20, 'x') + "!");
    REQUIRE_THROWS_AS(Value::box("ab") + Value::box(int64_t(1)), Exception);
    // blocks are pooled: release, then make, reuses the block
    YeetHeapString* blk;
    { Value t = Value::box(::std::string(30, 'p')); blk = t.s; }
    Value again = Value::box(::std::string(31, 'q'));
    REQUIRE(again.s == blk);
    REQUIRE(again.asString() == ::std::string(31, 'q'));
}

// ───────────────────────── boxing / unboxing ─────────────────────────

TEST_CASE("Int, Float, Bool and Enum round-trip through box/unbox", "[value][box]") {
    for (int64_t x : kInts) {
        Value v = Value::box(x);
        REQUIRE(v.isInt()); REQUIRE(v.asInt() == x); REQUIRE(v.unbox<int64_t>() == x);
        REQUIRE(Value::from(x) == v);
    }
    REQUIRE(Value::box(42).isInt());                     // int → Int
    REQUIRE(Value::box(42).asInt() == 42);
    for (double d : kFloats) {
        Value v = Value::box(d);
        REQUIRE(v.isFloat());
        REQUIRE((v.asFloat() == d || (::std::isnan(v.asFloat()) && ::std::isnan(d))));
        REQUIRE(v.unbox<double>() == d);
    }
    REQUIRE(Value::box(true).isBool());  REQUIRE(Value::box(true).asBool());
    REQUIRE(Value::box(false).isBool()); REQUIRE_FALSE(Value::box(false).asBool());
    REQUIRE(Value::box(true).unbox<bool>());
    Value e = Value::box(Suit::Spades);
    REQUIRE(e.isEnum()); REQUIRE(e.asEnum<Suit>() == Suit::Spades); REQUIRE(e.unbox<Suit>() == Suit::Spades);
    REQUIRE(Value::enum_(Suit::Clubs) == Value::box(Suit::Clubs));
    REQUIRE(Value::box(Suit::Clubs) != Value::box(Suit::Spades));
    REQUIRE(Value::box(Suit::Hearts) != Value::box(int64_t(0)));   // an Enum is not an Int
}

TEST_CASE("An Int widens to Float on read, as C++ did; nothing else converts silently", "[value][box]") {
    REQUIRE(Value::box(int64_t(3)).asFloat() == 3.0);
    REQUIRE(Value::box(int64_t(3)).unbox<double>() == 3.0);
    REQUIRE_THROWS_AS(Value::box(3.0).asInt(), Exception);
    REQUIRE_THROWS_AS(Value::box(true).asInt(), Exception);
    REQUIRE_THROWS_AS(Value::box(int64_t(1)).asBool(), Exception);
    REQUIRE_THROWS_AS(Value::box(::std::string("1")).asInt(), Exception);
    REQUIRE_THROWS_AS(Value().asInt(), Exception);
    REQUIRE_THROWS_AS(Value().asString(), Exception);
    REQUIRE_THROWS_AS(Value::box(int64_t(1)).asEnum<Suit>(), Exception);
    REQUIRE_THROWS_WITH(Value::box(::std::string("x")).asInt(), Catch::Matchers::ContainsSubstring("expected Int")
                        && Catch::Matchers::ContainsSubstring("String"));
}

TEST_CASE("String boxes from std::string, const char*, string_view; unboxes to std::string", "[value][box]") {
    REQUIRE(Value::box(::std::string("hello")).asString() == "hello");
    REQUIRE(Value::box("hello").asString() == "hello");
    REQUIRE(Value::box(::std::string_view("hello")).asString() == "hello");
    REQUIRE(Value::box(::std::string("hello")).unbox<::std::string>() == "hello");
    REQUIRE(Value::box(::std::string("")).isString());
    REQUIRE(Value::box(::std::string("")).length() == 0);
}

TEST_CASE("The one null: Int?, String?, Pet? and a null object box to the same Value", "[value][null]") {
    Value a = Value::box(::std::optional<int64_t>{});
    Value b = Value::box(::std::optional<::std::string>{});
    Value c = Value::box(::std::shared_ptr<Pet>{});
    Value e = Value::from(::std::shared_ptr<Plain>{});
    for (const Value* v : {&a, &b, &c, &e}) {
        REQUIRE(v->isNull());
        REQUIRE(*v == Value());
        REQUIRE(v->hash() == Value().hash());
        REQUIRE(v->toString() == "null");
    }
    // …and unbox back to each representation's null.
    REQUIRE_FALSE(a.unbox<::std::optional<int64_t>>().has_value());
    REQUIRE_FALSE(b.unbox<::std::optional<::std::string>>().has_value());
    REQUIRE(c.unbox<::std::shared_ptr<Pet>>() == nullptr);
    REQUIRE(c.asObject<Plain>() == nullptr);
}

TEST_CASE("optional<T> round-trips for every value type", "[value][box]") {
    REQUIRE(Value::box(::std::optional<int64_t>(5)).asInt() == 5);
    REQUIRE(Value::box(::std::optional<int64_t>(5)).unbox<::std::optional<int64_t>>() == 5);
    REQUIRE(Value::box(::std::optional<double>(2.5)).unbox<::std::optional<double>>() == 2.5);
    REQUIRE(Value::box(::std::optional<bool>(true)).unbox<::std::optional<bool>>() == true);
    REQUIRE(Value::box(::std::optional<::std::string>("s")).unbox<::std::optional<::std::string>>() == "s");
    REQUIRE(Value::box(::std::optional<Suit>(Suit::Clubs)).unbox<::std::optional<Suit>>() == Suit::Clubs);
    auto p = ::std::make_shared<Pet>("rex");
    REQUIRE(Value::box(::std::optional<::std::shared_ptr<Pet>>(p)).asObject<Pet>() == p);
}

TEST_CASE("Objects: boxing holds one shared_ptr reference, copies don't, unboxing hands one out", "[value][object]") {
    auto p = ::std::make_shared<Pet>("rex");
    REQUIRE(p.use_count() == 1);
    {
        Value v = Value::box(p);
        REQUIRE(v.isObject());
        REQUIRE(p.use_count() == 2);              // the cell's one reference
        Value v2 = v;                              // a Value copy is a cell bump, not a shared_ptr copy
        Value v3 = ::std::move(v2);
        REQUIRE(p.use_count() == 2);
        REQUIRE(v.o->rc == 2);
        REQUIRE(v3.o == v.o);
        {
            ::std::shared_ptr<Pet> out = v.asObject<Pet>();
            REQUIRE(out == p);
            REQUIRE(p.use_count() == 3);
        }
        REQUIRE(p.use_count() == 2);
        REQUIRE(v.unbox<::std::shared_ptr<Pet>>() == p);
        REQUIRE(v.objectIdentity() == p.get());
        REQUIRE(v.toString() == "Pet(rex)");
    }
    REQUIRE(p.use_count() == 1);                   // every Value gone: back where it started
}

TEST_CASE("Objects: a YTObject hierarchy unboxes to a base; a plain class needs its boxing type", "[value][object]") {
    auto d = ::std::make_shared<Dog>("fido");
    Value asDog = Value::box(d);
    REQUIRE(asDog.asObject<Dog>() == d);
    REQUIRE(asDog.asObject<Pet>() == d);           // dynamic cast within the YTObject hierarchy
    REQUIRE(asDog.asObject<YTObject>() == d);
    ::std::shared_ptr<Pet> up = d;
    Value asPet = Value::box(up);                  // boxed through the base type
    REQUIRE(asPet.asObject<Pet>() == d);
    REQUIRE(asPet.asObject<Dog>() == d);
    REQUIRE(asPet == asDog);                       // identity, whatever the static type
    REQUIRE_THROWS_AS(asDog.asObject<Plain>(), Exception);

    auto pd = ::std::make_shared<PlainDerived>();
    Value v = Value::box(pd);
    REQUIRE(v.asObject<PlainDerived>() == pd);
    REQUIRE_THROWS_AS(v.asObject<PlainBase>(), Exception);   // the boxing type is the static type: exact
    ::std::shared_ptr<PlainBase> pb = pd;
    REQUIRE(Value::box(pb).asObject<PlainBase>() == pd);
    REQUIRE(Value::box(pb) == v);                  // still the same object
    auto plain = ::std::make_shared<Plain>(7);
    REQUIRE_THAT(Value::box(plain).toString(), Catch::Matchers::StartsWith("<"));   // no describe, no <<: a placeholder, not a crash
}

TEST_CASE("Int arithmetic: raw op == unbox(Value op box), overflow and zero throw alike", "[value][table]") {
    for (int64_t a : kInts) for (int64_t b : kInts) {
        Value va = Value::box(a), vb = Value::box(b);
        same_outcome([&] { return yeet_int_add(a, b); },       [&] { return (va + vb).asInt(); }, "+");
        same_outcome([&] { return yeet_int_sub(a, b); },       [&] { return (va - vb).asInt(); }, "-");
        same_outcome([&] { return yeet_int_mul(a, b); },       [&] { return (va * vb).asInt(); }, "*");
        same_outcome([&] { return yeet_int_divide(a, b); },    [&] { return (va / vb).asInt(); }, "/");
        same_outcome([&] { return yeet_int_remainder(a, b); }, [&] { return (va % vb).asInt(); }, "%");
        REQUIRE((a == b) == (va == vb));
        REQUIRE((a != b) == (va != vb));
        REQUIRE((a <  b) == (va <  vb));
        REQUIRE((a <= b) == (va <= vb));
        REQUIRE((a >  b) == (va >  vb));
        REQUIRE((a >= b) == (va >= vb));
    }
    for (int64_t a : kInts)
        same_outcome([&] { return yeet_int_negate(a); }, [&] { return (-Value::box(a)).asInt(); }, "unary -");
    // Results that overflow name the operands, like today's helpers do.
    REQUIRE_THROWS_WITH(Value::box(I_MAX) + Value::box(int64_t(1)), Catch::Matchers::ContainsSubstring("overflow"));
    REQUIRE_THROWS_WITH(Value::box(int64_t(1)) / Value::box(int64_t(0)), Catch::Matchers::ContainsSubstring("division by zero"));
}

TEST_CASE("Float and mixed arithmetic keep IEEE semantics, as C++ promotion gave them", "[value][table]") {
    for (double a : kFloats) for (double b : kFloats) {
        Value va = Value::box(a), vb = Value::box(b);
        same_outcome([&] { return a + b; }, [&] { return (va + vb).asFloat(); }, "f+");
        same_outcome([&] { return a - b; }, [&] { return (va - vb).asFloat(); }, "f-");
        same_outcome([&] { return a * b; }, [&] { return (va * vb).asFloat(); }, "f*");
        same_outcome([&] { return a / b; }, [&] { return (va / vb).asFloat(); }, "f/");
        REQUIRE((a == b) == (va == vb));
        REQUIRE((a <  b) == (va <  vb));
        REQUIRE((a >= b) == (va >= vb));
    }
    for (int64_t a : kInts) for (double b : kFloats) {
        Value va = Value::box(a), vb = Value::box(b);
        same_outcome([&] { return static_cast<double>(a) + b; }, [&] { return (va + vb).asFloat(); }, "mixed +");
        same_outcome([&] { return b * static_cast<double>(a); }, [&] { return (vb * va).asFloat(); }, "mixed *");
        REQUIRE((static_cast<double>(a) == b) == (va == vb));
        REQUIRE((static_cast<double>(a) <  b) == (va <  vb));
        REQUIRE((va + vb).isFloat());
    }
    REQUIRE((-Value::box(2.5)).asFloat() == -2.5);
}

TEST_CASE("Arithmetic on a non-number is a type error, not a conversion", "[value][table]") {
    Value s = Value::box("1"), n, t = Value::box(true), one = Value::box(int64_t(1));
    for (const Value* bad : {&s, &n, &t}) {
        REQUIRE_THROWS_AS(*bad + one, Exception);
        REQUIRE_THROWS_AS(one - *bad, Exception);
        REQUIRE_THROWS_AS(*bad * *bad, Exception);
        REQUIRE_THROWS_AS(*bad < one, Exception);
        REQUIRE_THROWS_AS(-*bad, Exception);
    }
    REQUIRE_THROWS_WITH(s + one, Catch::Matchers::ContainsSubstring("String") && Catch::Matchers::ContainsSubstring("Int"));
    // Strings order bytewise; that is the one non-numeric ordering.
    REQUIRE(Value::box("abc") < Value::box("abd"));
    REQUIRE(Value::box("a long string beyond fourteen") > Value::box("a long"));
}

TEST_CASE("?? agrees with every rung of the yeet_or ladder", "[value][table][or]") {
    // optional<T>
    ::std::optional<int64_t> none, some = 5;
    REQUIRE(yeet_or(none, (int64_t)7) == yeet_value_or(Value::box(none), (int64_t)7).asInt());
    REQUIRE(yeet_or(some, (int64_t)7) == yeet_value_or(Value::box(some), (int64_t)7).asInt());
    ::std::optional<::std::string> sn, ss = "x";
    REQUIRE(yeet_or(sn, ::std::string("d")) == yeet_value_or(Value::box(sn), ::std::string("d")).asString());
    REQUIRE(yeet_or(ss, ::std::string("d")) == yeet_value_or(Value::box(ss), ::std::string("d")).asString());
    // shared_ptr<T>
    auto p = ::std::make_shared<Pet>("a"), q = ::std::make_shared<Pet>("b");
    ::std::shared_ptr<Pet> np;
    REQUIRE(yeet_or(np, q) == yeet_value_or(Value::box(np), q).asObject<Pet>());
    REQUIRE(yeet_or(p, q)  == yeet_value_or(Value::box(p), q).asObject<Pet>());
    // the fifth rung: a non-null std::string with a C-string default is the identity
    ::std::string lit = "text";
    REQUIRE(yeet_or(lit, "") == yeet_value_or(Value::box(lit), "").asString());
    REQUIRE(yeet_or(::std::string(""), "dflt") == yeet_value_or(Value::box(::std::string("")), "dflt").asString());
    // the std::any rung is gone (phase 2; the bridge itself in phase 4): an untyped element
    // is a Value, and `??` on it is typed — a present value of another type is a loud
    // error, never the default
    REQUIRE(yeet_or(Value(), (int64_t)9) == 9);
    REQUIRE(yeet_or(Value::box(int64_t(3)), (int64_t)9) == 3);
    REQUIRE(yeet_or_as<int64_t>(Value::box(int64_t(3)), 9) == 3);
    REQUIRE_THROWS_AS(yeet_or(Value::box("text"), (int64_t)9), Exception);   // the any rung returned 9 here
    // identity on a concrete value
    REQUIRE(yeet_or((int64_t)4, (int64_t)9) == yeet_value_or(Value::box((int64_t)4), (int64_t)9).asInt());
    // orElse is a reference to one side or the other, never a copy of a heap payload
    Value big = Value::box(::std::string(40, 'z')), d = Value::box(::std::string(40, 'y'));
    REQUIRE(&big.orElse(d) == &big);
    REQUIRE(&Value().orElse(d) == &d);
    REQUIRE(big.s->rc == 1);
}

TEST_CASE("find: agrees with yeet_array_find on every element representation", "[value][table][find]") {
    ::std::vector<int64_t> ints = {1, 2, 3, 4};
    auto gt2 = [](int64_t x) { return x > 2; };
    auto gt9 = [](int64_t x) { return x > 9; };
    auto isZero = [](int64_t x) { return x == 0; };
    REQUIRE(yeet_array_find(ints, gt2).value() == yeet_value_find(ints, gt2).asInt());
    REQUIRE_FALSE(yeet_array_find(ints, gt9).has_value()); REQUIRE(yeet_value_find(ints, gt9).isNull());
    ::std::vector<int64_t> withZero = {0, 1};
    REQUIRE(yeet_array_find(withZero, isZero).value() == 0);                    // A6: a found zero is not a miss…
    REQUIRE(yeet_value_find(withZero, isZero) == Value::box(int64_t(0)));
    REQUIRE_FALSE(yeet_value_find(withZero, isZero).isNull());                  // …under Value either

    ::std::vector<::std::string> strs = {"a", "bb", "a long one beyond fourteen bytes"};
    auto long_ = [](const ::std::string& s) { return s.size() > 2; };
    REQUIRE(yeet_array_find(strs, long_).value() == yeet_value_find(strs, long_).asString());

    ::std::vector<bool> bools = {false, true};
    auto id = [](bool x) { return x; };
    REQUIRE(yeet_array_find(bools, id).value() == yeet_value_find(bools, id).asBool());

    auto p = ::std::make_shared<Pet>("rex");
    ::std::vector<::std::shared_ptr<Pet>> pets = {::std::make_shared<Pet>("a"), p};
    auto rex = [](const ::std::shared_ptr<Pet>& x) { return x->name == "rex"; };
    auto nobody = [](const ::std::shared_ptr<Pet>& x) { return x->name == "nobody"; };
    REQUIRE(yeet_array_find(pets, rex) == yeet_value_find(pets, rex).asObject<Pet>());
    REQUIRE(yeet_array_find(pets, nobody) == nullptr); REQUIRE(yeet_value_find(pets, nobody).isNull());

    // an untyped property array: vector<Value> (it was vector<any>); the routed form
    // names the element type and the helper unboxes it (yeet_elem_as)
    ::std::vector<Value> untyped = {Value::box(int64_t(1)), Value::box(int64_t(5))};
    auto big = [](int64_t x) { return x > 3; };
    REQUIRE(yeet_array_find<int64_t>(untyped, big).value() == 5);
    REQUIRE(yeet_array_find<int64_t>(untyped, big).value() ==
            yeet_value_find(untyped, [&](const Value& v) { return big(v.asInt()); }).asInt());
    REQUIRE_FALSE(yeet_array_find<int64_t>(untyped, [](int64_t x) { return x > 9; }).has_value());
    REQUIRE(yeet_array_find(untyped, [](const Value& v) { return v.asInt() == 5; }).asInt() == 5);   // unrouted: the Value itself
    REQUIRE(yeet_array_find(untyped, [](const Value& v) { return v.asInt() == 7; }).isNull());
    REQUIRE(yeet_array_at<int64_t>(untyped, 1, "f", 1) == 5);
    REQUIRE_THROWS_AS(yeet_array_at<::std::string>(untyped, 1, "f", 1), Exception);                 // a wrong element type is loud
    REQUIRE(yeet_array_map<int64_t>(untyped, [](int64_t x) { return x * 2; }) == ::std::vector<int64_t>{2, 10});
    REQUIRE(yeet_array_filter<int64_t>(untyped, big).size() == 1);
    REQUIRE(yeet_array_any<int64_t>(untyped, big));
    REQUIRE_FALSE(yeet_array_all<int64_t>(untyped, big));

    ::std::vector<Value> vals = {Value::box(int64_t(1)), Value::box("two"), Value()};
    REQUIRE(yeet_value_find(vals, [](const Value& v) { return v.isString(); }).asString() == "two");
    REQUIRE(yeet_value_find(vals, [](const Value& v) { return v.isBool(); }).isNull());
}

TEST_CASE("Map get: agrees with YeetMap::get; at: agrees with yeet_array_at, bounds included", "[value][table]") {
    YeetMap<::std::string, int64_t> m;
    m.set_to("a", 1); m.set_to("zero", 0);
    // yeet_value_map_get boxes a value out of a raw unordered_map; YeetMap no longer
    // exposes one (P2-9 one-table layout), so cross-check against an equivalent raw map.
    ::std::unordered_map<::std::string, int64_t> raw{{"a", 1}, {"zero", 0}};
    REQUIRE(m.get("a").value() == yeet_value_map_get(raw, ::std::string("a")).asInt());
    REQUIRE(m.get("zero").value() == yeet_value_map_get(raw, ::std::string("zero")).asInt());
    REQUIRE_FALSE(m.get("none").has_value()); REQUIRE(yeet_value_map_get(raw, ::std::string("none")).isNull());
    YeetMap<::std::string, ::std::shared_ptr<Pet>> pm;
    auto p = ::std::make_shared<Pet>("x"); pm.set_to("p", p);
    ::std::unordered_map<::std::string, ::std::shared_ptr<Pet>> rawp{{"p", p}};
    REQUIRE(pm.get("p").value() == yeet_value_map_get(rawp, ::std::string("p")).asObject<Pet>());

    ::std::vector<int64_t> ints = {10, 20};
    ::std::vector<Value> vals = {Value::box(int64_t(10)), Value::box(int64_t(20))};
    for (int64_t i : ::std::vector<int64_t>{-1, 0, 1, 2, 99}) {
        INFO("index " << i);
        same_outcome([&] { return yeet_array_at(ints, i, "f", 1); }, [&] { return yeet_value_at(ints, i).asInt(); }, "at typed");
        same_outcome([&] { return yeet_array_at(ints, i, "f", 1); }, [&] { return yeet_value_at(vals, i).asInt(); }, "at Value");
    }
    REQUIRE_THROWS_AS(yeet_value_at(vals, 2), IndexOutOfBoundsException);
}

TEST_CASE("String helpers agree with yeet_string_* on the one representation", "[value][table][string]") {
    for (const ::std::string& s : {::std::string("short"), ::std::string("a string longer than fourteen bytes")}) {
        Value v = Value::box(s);
        for (int64_t i : ::std::vector<int64_t>{-1, 0, 2, (int64_t)s.size() - 1, (int64_t)s.size(), 99}) {
            same_outcome([&] { return yeet_string_charAt(s, i); }, [&] { return v.charAt(i).asString(); }, "charAt");
            for (int64_t j : ::std::vector<int64_t>{-1, 0, 3, (int64_t)s.size(), 99})
                same_outcome([&] { return yeet_string_substringFrom_to(s, i, j); },
                             [&] { return v.substringFromTo(i, j).asString(); }, "substringFrom:to:");
        }
        REQUIRE(Value::concat(v, v).asString() == s + s);
        REQUIRE(v.charAt(0).kind() == Tag::SmallString);          // a 1-byte String never allocates
    }
}

// ───────────────────────── equality, hash, toString ─────────────────────────

TEST_CASE("Equality is value for primitives and strings, identity for objects (D4)", "[value][eq]") {
    REQUIRE(Value::box(int64_t(2)) == Value::box(2.0));                 // numbers compare numerically across tags
    REQUIRE(Value::box(int64_t(2)) != Value::box(2.5));
    REQUIRE(Value::box(int64_t(1)) != Value::box(true));
    REQUIRE(Value::box(int64_t(0)) != Value());
    REQUIRE(Value::box("") != Value());
    REQUIRE(Value::box(false) != Value());
    REQUIRE(Value::box("same") == Value::box(::std::string("same")));
    REQUIRE(Value::box(::std::string(20, 'q')) == Value::box(::std::string(20, 'q')));   // two heap blocks, equal bytes
    REQUIRE(Value::box(::std::string(20, 'q')) != Value::box(::std::string(21, 'q')));
    REQUIRE(Value::box("1") != Value::box(int64_t(1)));
    auto a = ::std::make_shared<Pet>("same"), b = ::std::make_shared<Pet>("same");
    REQUIRE(Value::box(a) == Value::box(a));
    REQUIRE(Value::box(a) != Value::box(b));                              // identity, even with equal fields
    REQUIRE(Value::box(a) != Value());
    REQUIRE(Value::box(::std::numeric_limits<double>::quiet_NaN()) != Value::box(::std::numeric_limits<double>::quiet_NaN()));
}

TEST_CASE("Hash is consistent with equality", "[value][hash]") {
    auto h = [](const Value& v) { return v.hash(); };
    REQUIRE(h(Value::box(int64_t(2))) == h(Value::box(2.0)));
    REQUIRE(h(Value::box("same")) == h(Value::box(::std::string("same"))));
    REQUIRE(h(Value::box(::std::string(30, 'k'))) == h(Value::box(::std::string(30, 'k'))));
    auto a = ::std::make_shared<Pet>("x");
    REQUIRE(h(Value::box(a)) == h(Value::box(a)));
    REQUIRE(h(Value()) == h(Value::box(::std::optional<int64_t>{})));
    REQUIRE(h(Value::box(true)) != h(Value::box(false)));
    ::std::unordered_map<Value, int, ::std::hash<Value>> m;   // Map<Value, Value>'s shape
    m[Value::box(int64_t(1))] = 1; m[Value::box("k")] = 2; m[Value()] = 3;
    REQUIRE(m.at(Value::box(1.0)) == 1);
    REQUIRE(m.at(Value::box(::std::string("k"))) == 2);
    REQUIRE(m.at(Value::box(::std::optional<bool>{})) == 3);
}

TEST_CASE("toString spells every tag as yeet_to_string does today", "[value][tostring]") {
    for (int64_t x : kInts) REQUIRE(Value::box(x).toString() == yeet_to_string(x));
    for (double d : kFloats) REQUIRE(Value::box(d).toString() == yeet_to_string(d));
    REQUIRE(Value::box(1.0).toString() == "1.0");
    REQUIRE(Value::box(true).toString() == yeet_to_string(true));
    REQUIRE(Value::box(false).toString() == "false");
    REQUIRE(Value::box("s").toString() == "s");
    REQUIRE(Value().toString() == yeet_to_string(::std::optional<int64_t>{}));
    REQUIRE(Value().toString() == yeet_to_string(::std::shared_ptr<Pet>{}));
    REQUIRE(Value::box(::std::optional<int64_t>(3)).toString() == yeet_to_string(::std::optional<int64_t>(3)));
    auto p = ::std::make_shared<Pet>("rex");
    REQUIRE(Value::box(p).toString() == p->describe());
    REQUIRE(yeet_to_string(Value::box(int64_t(7))) == "7");   // interpolation of a Value slot
    ::std::ostringstream os; os << Value::box("v");
    REQUIRE(os.str() == "v");
}

// ───────────────────────── ownership ─────────────────────────

TEST_CASE("Heap strings: copies bump the count, every path returns it", "[value][refcount]") {
    Value v = Value::box(::std::string(32, 'h'));
    YeetHeapString* blk = v.s;
    REQUIRE(blk->rc.load() == 1);
    {
        Value c1 = v;              REQUIRE(blk->rc.load() == 2);
        Value c2; c2 = v;          REQUIRE(blk->rc.load() == 3);
        Value m1 = ::std::move(c1); REQUIRE(blk->rc.load() == 3); REQUIRE(c1.isNull());
        Value m2; m2 = ::std::move(c2); REQUIRE(blk->rc.load() == 3); REQUIRE(c2.isNull());
        m2 = m2;                   REQUIRE(blk->rc.load() == 3);     // self-assignment is a no-op
        m2 = Value::box(int64_t(1)); REQUIRE(blk->rc.load() == 2);   // overwritten: released
        ::std::vector<Value> vec; for (int i = 0; i < 10; ++i) vec.push_back(v);
        REQUIRE(blk->rc.load() == 12);
        vec.clear();               REQUIRE(blk->rc.load() == 2);
    }
    REQUIRE(blk->rc.load() == 1);
    REQUIRE(v.asString() == ::std::string(32, 'h'));
    // Small strings carry no count at all: a copy is 16 bytes.
    Value s = Value::box("tiny"); Value s2 = s; s = Value(); REQUIRE(s2.asString() == "tiny");
}

// D5 amended: an object built on one
// lane and run on another is READ on several lanes at once, and a Value read is a copy —
// a count bump. Four threads copying and dropping one heap String and one Object a
// hundred thousand times each must leave the count exactly where it started and the
// bytes intact; with a non-atomic count this double-frees (TSan flags it at once).
TEST_CASE("Heap payloads: one block copied on several threads keeps an exact count (D5 amended)", "[value][refcount][lanes]") {
    Value shared = Value::box(::std::string(64, 'p'));           // the round's `prev`: a heap String
    struct Big { int a[8]; };
    Value obj = Value::box(::std::make_shared<Big>());            // and an Object cell
    YeetHeapString* blk = shared.s;
    YeetObjectCell* cell = obj.o;
    REQUIRE(blk->rc.load() == 1);
    REQUIRE(cell->rc.load() == 1);
    {
        ::std::vector<::std::thread> miners;
        ::std::atomic<int> ok{0};
        for (int t = 0; t < 4; ++t) {
            miners.emplace_back([&, t] {
                int good = 0;
                for (int i = 0; i < 100000; ++i) {
                    Value h = shared;                             // what `header:prev:self.prev` copies
                    Value o = obj;
                    Value k = h;                                  // and a second copy on the lane
                    if (h.asString().size() == 64 && o.asObject<Big>() != nullptr) ++good;
                    (void)k; (void)t;
                }
                if (good == 100000) ok.fetch_add(1);
            });
        }
        for (auto& th : miners) th.join();
        REQUIRE(ok.load() == 4);
    }
    REQUIRE(blk->rc.load() == 1);
    REQUIRE(cell->rc.load() == 1);
    REQUIRE(shared.asString() == ::std::string(64, 'p'));
}

// Phase 4: a String Value into a Map#String / Set#String goes through yeet_key_view —
// the lookup never promotes an inline key (the last per-identifier cost in the lexer
// profile), a heap key lends its block's std::string, and the result is the same as
// keying on the std::string itself.
TEST_CASE("Map#String / Set#String take a String Value key without promoting it (phase 4)", "[value][collections]") {
    YeetMap<::std::string, int64_t> m;
    YeetSet<::std::string> s;
    Value small = Value::box("alpha");                       // inline
    Value big   = Value::box(::std::string(40, 'b'));        // heap
    m.set_to(small, 1); m.set_to(big, 2); s.add(small); s.add(big);
    REQUIRE(m._index.count("alpha") == 1);
    REQUIRE(m._index.count(::std::string(40, 'b')) == 1);
    REQUIRE(small.kind() == Value::Tag::SmallString);        // set_to did not promote it
    REQUIRE(m.get(small).value() == 1);
    REQUIRE(m.get(big).value() == 2);
    REQUIRE(m.containsKey(small));
    REQUIRE(m.getOrDefault_default(Value::box("zeta"), int64_t(7)) == 7);
    REQUIRE(s.contains(small));
    REQUIRE(s.contains(big));
    REQUIRE_FALSE(s.contains(Value::box("gamma")));
    REQUIRE(small.kind() == Value::Tag::SmallString);        // nor did any lookup
    REQUIRE(m.remove(small).value() == 1);
    REQUIRE(s.remove(big));
    REQUIRE_FALSE(m.containsKey(small));
    REQUIRE_FALSE(s.contains(big));
    // the std::string overloads still take a std::string or a literal unambiguously
    m.set_to(::std::string("lit"), 3);
    REQUIRE(m.get(::std::string("lit")).value() == 3);
    REQUIRE(m.containsKey("lit"));
    // a non-String key is the type error, not a silent miss
    REQUIRE_THROWS_AS(m.get(Value::box(int64_t(1))), Exception);
    // two lookups in one expression are fine: each argument is consumed before the next call
    REQUIRE((m.containsKey(Value::box("lit")) && !m.containsKey(Value::box("nope"))));
}

// Phase 5 (D2: the raw path is dropped): an Int / Float / Bool slot is a Value. What
// generated code does with one — arithmetic beside a literal, compound assignment, a
// loop counter, a condition, a native taking int64_t / size_t / double / bool / an
// enum — and what it must mean: B5's checks, IEEE for Float, C++'s int-to-double
// promotion for a mixed pair, a NaN comparing as IEEE says.
TEST_CASE("Primitive slots: a Value beside a number, as the raw type behaved (phase 5)", "[value][primitives]") {
    Value i = 0, n = 10, acc = 0;
    while (i < n) { acc = yeet_int_add(acc, i); i = i + 1; }        // what a `until` loop emits
    REQUIRE(acc == 45);
    REQUIRE(45 == acc);
    REQUIRE(acc.kind() == Value::Tag::Int);
    acc += 5; acc -= 1; acc *= 2; acc /= 7; acc %= 10;                // compound forms
    REQUIRE(acc == 4);
    Value c = 3; ++c; c++; --c; REQUIRE(c == 4); REQUIRE(c-- == 4); REQUIRE(c == 3);
    // the B5 helpers under their codegen names, on Values and beside a literal
    REQUIRE(yeet_int_divide(n, 3) == 3);
    REQUIRE(yeet_int_remainder(n, 3) == 1);
    REQUIRE(yeet_int_negate(n) == -10);
    REQUIRE(yeet_int_shl(n, 2) == 40);
    REQUIRE(yeet_int_shr(n, 1) == 5);
    REQUIRE((n & 3) == 2); REQUIRE((n | 1) == 11); REQUIRE((n ^ 2) == 8); REQUIRE(~n == -11);
    REQUIRE_THROWS_AS(yeet_int_divide(n, 0), Exception);
    REQUIRE_THROWS_AS(yeet_int_remainder(n, Value(0)), Exception);
    REQUIRE_THROWS_AS(yeet_int_add(Value(INT64_MAX), 1), Exception);
    REQUIRE_THROWS_AS(yeet_int_shl(n, 64), Exception);
    // Float: IEEE, and a mixed pair promotes as C++ did
    Value f = 1.5;
    REQUIRE((f * 2) == 3.0);
    REQUIRE((f * 2).kind() == Value::Tag::Float);
    REQUIRE((n + f) == 11.5);
    REQUIRE(::std::isinf((f / 0).asFloat()));
    Value nan = Value(::std::nan(""));
    REQUIRE_FALSE(nan < 1.0); REQUIRE_FALSE(nan > 1.0); REQUIRE_FALSE(nan <= 1.0); REQUIRE_FALSE(nan >= 1.0);
    REQUIRE_FALSE(nan == nan); REQUIRE(nan != nan);
    REQUIRE(yeet_float_isnan(nan)); REQUIRE_FALSE(yeet_float_isnan(f));
    REQUIRE(yeet_float_isinf(f / 0)); REQUIRE(yeet_num_abs(Value(-2.5)) == 2.5); REQUIRE(yeet_num_abs(Value(-7)) == 7);
    // the native boundary: conversions a native's parameter asks for
    auto takesInt = [](int64_t x) { return x + 1; };
    auto takesSize = [](size_t x) { return x; };
    auto takesDouble = [](double x) { return x * 2; };
    auto takesBool = [](bool x) { return !x; };
    enum class Suit { hearts, spades };
    auto takesSuit = [](Suit s) { return s; };
    REQUIRE(takesInt(n) == 11);
    REQUIRE(takesSize(n) == 10u);
    REQUIRE(takesDouble(f) == 3.0);
    REQUIRE(takesBool(Value(false)) == true);
    REQUIRE(takesSuit(Value::enum_(Suit::spades)) == Suit::spades);
    REQUIRE(Value::enum_(Suit::spades) == Suit::spades);
    REQUIRE(Value::enum_(Suit::spades) != Suit::hearts);
    ::std::vector<int64_t> vec{1, 2, 3};
    REQUIRE(vec[Value(1)] == 2);                                      // an index
    vec.push_back(n);                                                  // an element of a typed vector
    REQUIRE(vec.back() == 10);
    ::std::string pad(n, 'x');                                         // a count
    REQUIRE(pad.size() == 10);
    ::std::optional<int64_t> o = n;                                    // the optional<T> boundary still
    REQUIRE(o.value() == 10);
    REQUIRE_THROWS_AS(takesInt(f), Exception);                         // a Float where an Int is asked: loud
    REQUIRE(takesBool(n) == false);                                    // an Int to `bool` is its PRESENCE (the condition
                                                                       // rule below); Yeet's types never pass one
    // a condition: a Bool is its truth, anything else is its presence (Yeet lets a nullable
    // stand as a condition); `!` is the negation of the same
    REQUIRE(Value(true)); REQUIRE_FALSE(Value(false)); REQUIRE(!Value(false));
    REQUIRE(Value::box("present")); REQUIRE(Value(0)); REQUIRE_FALSE(Value()); REQUIRE(!Value());
    // a std::string takes a String Value on request (the conversion is explicit,;
    // asString() is the copy, str() the view)
    ::std::string s; s = Value::box("abc").asString(); REQUIRE(s == "abc");
    static_assert(!::std::is_assignable_v<::std::string&, Value>, "no implicit Value -> std::string");
    // text: what `append:` of each spells
    StringBuilder sb; sb.append(Value(7)); sb.append(Value(2.5)); sb.append(Value(true)); sb.append(Value::box("!"));
    REQUIRE(sb.toString() == "72.5true!");
    // the `?:` helper with a number
    REQUIRE(yeet_as_value(Value(1)) == 1);
    // typed keys: an Int Value into a Map keyed on int64_t
    YeetMap<int64_t, ::std::string> byId; byId.set_to(Value(7), "seven");
    REQUIRE(byId.get(Value(7)).value() == "seven");
    REQUIRE(byId.containsKey(Value(7)));
    REQUIRE_FALSE(byId.containsKey(Value(8)));
}

// Phase 6: the module boundary, spelled. A route with declared param_types gets each
// argument through the helper its declared type names; the String one is a VIEW.
TEST_CASE("Boundary helpers: a declared type converts, a String argument is a view (phase 6)", "[value][boundary]") {
    Value n = 7, f = 2.5, b = true;
    REQUIRE(yeet_arg_int(n) == 7);
    REQUIRE(yeet_arg_float(f) == 2.5);
    REQUIRE(yeet_arg_float(n) == 7.0);                       // an Int widens to a Float parameter, as Yeet does
    REQUIRE(yeet_arg_bool(b) == true);
    REQUIRE(yeet_arg_int(int64_t(3)) == 3);                  // a plain number passes through
    REQUIRE_THROWS_AS(yeet_arg_int(f), Exception);           // a Float where an Int is declared: loud
    REQUIRE_THROWS_AS(yeet_arg_bool(n), Exception);          // an Int where a Bool is declared: loud (not presence)
    REQUIRE_THROWS_AS(yeet_arg_string(n), Exception);
    // the String view: a heap String lends its block, an inline one is copied into the view;
    // neither promotes the Value, and two views in one call are independent
    Value small = Value::box("key");
    Value big   = Value::box(::std::string(40, 'k'));
    auto takes2 = [](const ::std::string& a, const ::std::string& b) { return a + "|" + b; };
    REQUIRE(takes2(yeet_arg_string(small), yeet_arg_string(big)) == "key|" + ::std::string(40, 'k'));
    REQUIRE(small.kind() == Value::Tag::SmallString);
    {
        YeetStrArg view = yeet_arg_string(big);
        REQUIRE(&view.str() == &big.s->str);                  // the block's string itself, no copy
    }
    REQUIRE(yeet_arg_string("lit").str() == "lit");
    REQUIRE(yeet_arg_string(::std::string("s")).str() == "s");
    // a view in a String route's expression templates
    REQUIRE((Value::box("a") + yeet_arg_string(small)) == "akey");
    REQUIRE((::std::string("a") + yeet_arg_string(small)) == "akey");
    REQUIRE(yeet_string_contains(big, yeet_arg_string(Value::box("kk"))));
    REQUIRE(yeet_string_indexOf(Value::box("xkey"), yeet_arg_string(small)) == 1);
    // nullable declared types
    REQUIRE(yeet_arg_opt_int(Value()) == ::std::nullopt);
    REQUIRE(yeet_arg_opt_int(n).value() == 7);
    REQUIRE(yeet_arg_opt_string(small).value() == "key");
    REQUIRE(yeet_arg_opt_float(::std::optional<double>(1.5)).value() == 1.5);
}

TEST_CASE("String routes and collection writes take the Value itself (value-string conversion, steps 2-3)", "[value][strings]") {
    Value s = Value::box("a,b,c");
    Value comma = Value::box(",");
    REQUIRE(yeet_string_split(s, comma).size() == 3);                     // both arguments Values
    REQUIRE(yeet_string_split(s, ",").size() == 3);                       // a literal beside a Value
    REQUIRE(yeet_string_replaceAll_with(s, comma, Value::box(";")) == "a;b;c");
    REQUIRE(yeet_string_trimmed(Value::box("  x ")) == "x");
    REQUIRE(yeet_string_padLeft_with(Value::box("7"), 3, Value::box("0")) == "007");
    REQUIRE(yeet_string_toInt(Value::box("42")).value() == 42);
    REQUIRE(yeet_string_matches(Value::box("abc"), Value::box("b")).isMatch);
    // an inline (small) Value through a route: no slot of the str() ring is touched —
    // the view owns its copy — so a reference taken before stays good
    Value small = Value::box("k");
    const ::std::string& keep = small.str();
    for (unsigned i = 0; i < Value::kStrScratch + 2; ++i) (void)yeet_string_uppercased(Value::box("z"));
    REQUIRE(keep == "k");
    // typed collection writes with a Value element
    ::std::vector<::std::string> xs;
    yeet_array_append(xs, Value::box("one"));
    yeet_array_prepend(xs, Value::box("zero"));
    yeet_array_insert_at(xs, Value::box("half"), 1);
    yeet_array_set_at(xs, 2, Value::box("ONE"));
    REQUIRE(xs == ::std::vector<::std::string>{"zero", "half", "ONE"});
    REQUIRE_THROWS_AS(yeet_array_insert_at(xs, Value::box("x"), 9), IndexOutOfBoundsException);
    ::std::vector<int64_t> ns;
    yeet_array_append(ns, Value::box(int64_t(5)));
    REQUIRE(ns.size() == 1);
    REQUIRE(ns[0] == 5);
    YeetMap<::std::string, ::std::string> m;
    m.set_to(Value::box("k"), Value::box("v"));
    m.set_to("lit", Value::box("w"));
    REQUIRE(m.get(::std::string("k")).value() == "v");
    REQUIRE(m.get(::std::string("lit")).value() == "w");
    // a typed closure parameter over Value elements converts per element
    ::std::vector<Value> vals = {Value::box("p"), Value::box("q")};
    ::std::string joined;
    yeet_array_forEach(vals, [&](const ::std::string& e) { joined += e; });
    REQUIRE(joined == "pq");
    auto mapped = yeet_array_map(vals, [](const ::std::string& e) { return e + "!"; });
    REQUIRE(mapped.size() == 2);
}

TEST_CASE("yeet_narrow_int: a native int parameter refuses what does not fit (audit §9)", "[value][boundary]") {
    REQUIRE(yeet_narrow_int(7, "x") == 7);
    REQUIRE(yeet_narrow_int(-2147483648LL, "x") == INT32_MIN);
    REQUIRE_THROWS_AS(yeet_narrow_int(4294967296LL, "runOnce: timeoutMs"), Exception);
    try { yeet_narrow_int(-4294967296LL, "GPIOChip open: chipNumber"); FAIL("no throw"); }
    catch (const Exception& e) { REQUIRE(::std::string(e.what()).find("chipNumber") != ::std::string::npos); }
}

TEST_CASE("yeet_arg_string passes a non-String argument through unchanged (an as_string slot the transpiler could not type)", "[value][boundary]") {
    enum class Dir { north, south };
    auto d = yeet_arg_string(Dir::south);                // an rvalue comes back BY VALUE (no dangling)
    static_assert(::std::is_same_v<decltype(yeet_arg_string(Dir::south)), Dir>);
    REQUIRE(d == Dir::south);
    Dir held = Dir::north;
    auto&& dr = yeet_arg_string(held);                   // an lvalue comes back as itself
    static_assert(::std::is_same_v<decltype(yeet_arg_string(held)), Dir&>);
    REQUIRE(&dr == &held);
    const Dir cheld = Dir::south;
    static_assert(::std::is_same_v<decltype(yeet_arg_string(cheld)), const Dir&>);
    auto moved = yeet_arg_string(::std::make_shared<Pet>("m"));   // a moved-in object is returned, alive
    static_assert(::std::is_same_v<decltype(moved), ::std::shared_ptr<Pet>>);
    REQUIRE(moved->name == "m");
    auto pet = ::std::make_shared<Pet>("k");
    auto&& p = yeet_arg_string(pet);                      // an lvalue object: the same object, by reference
    static_assert(::std::is_same_v<::std::decay_t<decltype(p)>, ::std::shared_ptr<Pet>>);
    REQUIRE(p.get() == pet.get());
    // The String spellings still take the view.
    static_assert(::std::is_same_v<decltype(yeet_arg_string(Value())), YeetStrArg>);
    static_assert(::std::is_same_v<decltype(yeet_arg_string(::std::string("s"))), YeetStrArg>);
    static_assert(::std::is_same_v<decltype(yeet_arg_string("lit")), YeetStrArg>);
    Value v = Value::box(::std::string("abc"));
    REQUIRE(yeet_arg_string(v).str() == "abc");
    const Value cv = v;
    REQUIRE(yeet_arg_string(cv).str() == "abc");
}

TEST_CASE("yeet_hop_bind: a hop prelude's String view is materialised; other arguments bind as themselves (zip 18)", "[value][boundary]") {
    // A YeetStrArg is a view (its copy constructor is deleted) and a hop's `[=]` body copies its
    // prelude locals, so the binding of a String argument must own its bytes.
    Value small = Value::box(::std::string("hop"));
    Value heap  = Value::box(::std::string(64, 'h'));
    auto b1 = yeet_hop_bind(yeet_arg_string(small));
    auto b2 = yeet_hop_bind(yeet_arg_string(heap));
    static_assert(::std::is_same_v<decltype(b1), ::std::string>);
    REQUIRE(b1 == "hop");
    REQUIRE(b2 == ::std::string(64, 'h'));
    auto copy = b2;                                    // the whole point: copyable past the call
    heap = Value();                                    // the source Value is gone; the binding is not a dangling view
    REQUIRE(copy == ::std::string(64, 'h'));
    // Everything else passes through by value, in its own type.
    auto i = yeet_hop_bind(int64_t(7));
    static_assert(::std::is_same_v<decltype(i), int64_t>);
    REQUIRE(i == 7);
    auto v = yeet_hop_bind(Value::box(int64_t(3)));
    static_assert(::std::is_same_v<decltype(v), Value>);
    REQUIRE(v.asInt() == 3);
    auto p = yeet_hop_bind(::std::make_shared<Pet>("p"));
    static_assert(::std::is_same_v<decltype(p), ::std::shared_ptr<Pet>>);
    REQUIRE(p->name == "p");
}

TEST_CASE("Object cells: the shared_ptr lives exactly as long as some Value or caller holds it", "[value][refcount]") {
    ::std::weak_ptr<Pet> w;
    {
        Value outer;
        {
            auto p = ::std::make_shared<Pet>("tmp");
            w = p;
            outer = Value::box(p);
        }                                             // the original shared_ptr is gone…
        REQUIRE_FALSE(w.expired());                   // …the Value keeps the object
        REQUIRE(outer.asObject<Pet>()->name == "tmp");
        Value copy = outer;
        outer = Value();
        REQUIRE_FALSE(w.expired());
        copy = Value::box(int64_t(0));
        REQUIRE(w.expired());                         // last Value released: object freed
    }
}

TEST_CASE("Values in standard containers behave: vector growth, map keys, swap", "[value][containers]") {
    ::std::vector<Value> v;
    for (int i = 0; i < 1000; ++i) {
        if (i % 3 == 0) v.push_back(Value::box(int64_t(i)));
        else if (i % 3 == 1) v.push_back(Value::box(::std::string(i % 40, 'x')));   // mixes inline and heap
        else v.push_back(Value::box(::std::make_shared<Pet>(::std::to_string(i))));
    }
    REQUIRE(v.size() == 1000);
    REQUIRE(v[999].isInt());
    REQUIRE(v[997].asString().size() == 997 % 40);
    REQUIRE(v[998].asObject<Pet>()->name == "998");
    ::std::swap(v[0], v[1]);
    REQUIRE(v[0].isString()); REQUIRE(v[1].asInt() == 0);
    v.erase(v.begin(), v.begin() + 500);
    REQUIRE(v.size() == 500);
}
