// test_data_formats.cpp — FMT-1 (CSV, TOML) and FMT-2 (MessagePack, CBOR).
// All four formats parse into / serialize from the shared DataTree value type,
// reusing the same scalar/array conventions JSON and XML already use.

#include <catch2/catch_all.hpp>
#include "yeet_foundation_data.h"

using namespace ::Yeet::Core;
using namespace ::Yeet::Foundation::Data;

static std::string sv(const DataTreePtr& n) { auto o = n->stringValue(); return o ? *o : std::string("<none>"); }
static int64_t     iv(const DataTreePtr& n) { auto o = n->intValue();    return o ? *o : -999999; }
static double      fv(const DataTreePtr& n) { auto o = n->floatValue();  return o ? *o : -1; }
static bool        bv(const DataTreePtr& n) { auto o = n->boolValue();   return o ? *o : false; }

// ───────────────────────────── CSV ─────────────────────────────
TEST_CASE("CSV parses rows and fields", "[data][csv]") {
    auto t = CSV::parse("a,b,c\n1,2,3\n");
    REQUIRE(t->count() == 2);
    REQUIRE(sv(t->_get_child("0")->_get_child("0")) == "a");
    REQUIRE(sv(t->_get_child("0")->_get_child("2")) == "c");
    REQUIRE(sv(t->_get_child("1")->_get_child("1")) == "2");
}

TEST_CASE("CSV handles quoting, embedded commas, doubled quotes, newlines", "[data][csv]") {
    auto t = CSV::parse("\"hello, world\",\"say \"\"hi\"\"\",plain\r\n\"line\none\",x\r\n");
    REQUIRE(t->count() == 2);
    REQUIRE(sv(t->_get_child("0")->_get_child("0")) == "hello, world");
    REQUIRE(sv(t->_get_child("0")->_get_child("1")) == "say \"hi\"");
    REQUIRE(sv(t->_get_child("0")->_get_child("2")) == "plain");
    REQUIRE(sv(t->_get_child("1")->_get_child("0")) == "line\none");
}

TEST_CASE("CSV parseWithHeader keys rows by the header row", "[data][csv]") {
    auto t = CSV::parseWithHeader("name,age\nalice,30\nbob,25\n");
    REQUIRE(t->count() == 2);
    REQUIRE(sv(t->_get_child("0")->_get_child("name")) == "alice");
    REQUIRE(sv(t->_get_child("0")->_get_child("age")) == "30");
    REQUIRE(sv(t->_get_child("1")->_get_child("name")) == "bob");
}

TEST_CASE("CSV stringify quotes only when needed", "[data][csv]") {
    auto t = CSV::parse("a,b\n1,2\n");
    REQUIRE(CSV::stringify(t) == "a,b\r\n1,2\r\n");
    auto t2 = CSV::parse("x,\"has,comma\"\n");
    REQUIRE(CSV::stringify(t2) == "x,\"has,comma\"\r\n");
}

// ───────────────────────────── TOML ─────────────────────────────
TEST_CASE("TOML parses typed top-level scalars", "[data][toml]") {
    auto t = TOML::parse("title = \"hello\"\nport = 8080\nenabled = true\nratio = 3.14\n");
    REQUIRE(sv(t->_get_child("title")) == "hello");
    REQUIRE(iv(t->_get_child("port")) == 8080);
    REQUIRE(bv(t->_get_child("enabled")) == true);
    REQUIRE(fv(t->_get_child("ratio")) == Catch::Approx(3.14));
}

TEST_CASE("TOML parses tables and nested tables", "[data][toml]") {
    auto t = TOML::parse("[server]\nhost = \"localhost\"\nport = 9000\n\n[server.tls]\nenabled = false\n");
    REQUIRE(sv(t->_get_child("server")->_get_child("host")) == "localhost");
    REQUIRE(iv(t->_get_child("server")->_get_child("port")) == 9000);
    REQUIRE(bv(t->_get_child("server")->_get_child("tls")->_get_child("enabled")) == false);
}

TEST_CASE("TOML parses arrays, arrays-of-tables, and inline tables", "[data][toml]") {
    auto t = TOML::parse(
        "vals = [1, 2, 3]\n"
        "point = { x = 1, y = 2 }\n"
        "[[items]]\nname = \"x\"\n[[items]]\nname = \"y\"\n");
    auto vals = t->_get_child("vals");
    REQUIRE(vals->count() == 3);
    REQUIRE(iv(vals->_get_child("0")) == 1);
    REQUIRE(iv(vals->_get_child("2")) == 3);
    REQUIRE(iv(t->_get_child("point")->_get_child("x")) == 1);
    auto items = t->_get_child("items");
    REQUIRE(items->count() == 2);
    REQUIRE(sv(items->_get_child("0")->_get_child("name")) == "x");
    REQUIRE(sv(items->_get_child("1")->_get_child("name")) == "y");
}

TEST_CASE("TOML handles hex ints, multiline strings, and comments", "[data][toml]") {
    auto t = TOML::parse(
        "flags = 0xFF   # a comment\n"
        "big = 1_000_000\n"
        "blob = \"\"\"\nline1\nline2\"\"\"\n");
    REQUIRE(iv(t->_get_child("flags")) == 255);
    REQUIRE(iv(t->_get_child("big")) == 1000000);
    REQUIRE(sv(t->_get_child("blob")) == "line1\nline2");
}

TEST_CASE("TOML round-trips through stringify", "[data][toml]") {
    const char* src =
        "name = \"app\"\nport = 8080\ndebug = true\ntags = [\"a\", \"b\"]\n"
        "[db]\nhost = \"localhost\"\npool = 16\n";
    auto a = TOML::parse(src);
    auto b = TOML::parse(TOML::stringify(a));
    REQUIRE(sv(b->_get_child("name")) == "app");
    REQUIRE(iv(b->_get_child("port")) == 8080);
    REQUIRE(bv(b->_get_child("debug")) == true);
    REQUIRE(sv(b->_get_child("tags")->_get_child("1")) == "b");
    REQUIRE(sv(b->_get_child("db")->_get_child("host")) == "localhost");
    REQUIRE(iv(b->_get_child("db")->_get_child("pool")) == 16);
}

// ──────────────────── MessagePack / CBOR (binary) ────────────────────
// a leaf says what it is. These fixtures used to build every
// leaf as untyped text and rely on the encoders guessing ("5" -> integer, "true" ->
// boolean); the encoders no longer guess, so a number is built as a number.
static DataTreePtr leaf(const std::string& s) { return std::make_shared<DataTree>(s); }
static DataTreePtr num(const std::string& s) { auto n = leaf(s); n->_leaf_kind = DataTree::LeafKind::Number; return n; }
static DataTreePtr boolean(const std::string& s) { auto n = leaf(s); n->_leaf_kind = DataTree::LeafKind::Bool; return n; }
static DataTreePtr branch() { auto n = std::make_shared<DataTree>(); n->_type = DataTree::NodeType::Branch; return n; }
// Second -12-05 (R-1): a list says it is a list (appendX: and every decoder set
// this); these fixtures built one by hand from keys "0","1","2" alone.
static DataTreePtr list() { auto n = branch(); n->_is_array_hint = true; return n; }
static DataTreePtr nullnode() { auto n = std::make_shared<DataTree>(); n->_type = DataTree::NodeType::Null; return n; }
static std::vector<uint8_t> vec(std::initializer_list<int> xs) { std::vector<uint8_t> v; for (int x : xs) v.push_back((uint8_t)x); return v; }
static Bytes bytesOf(std::initializer_list<int> xs) { Bytes b; for (int x : xs) b._buf.push_back((uint8_t)x); return b; }

static DataTreePtr mixedTree() {
    auto root = branch();
    root->_set_child("i", num("42"));
    root->_set_child("neg", num("-7"));
    root->_set_child("f", num("3.5"));
    root->_set_child("yes", boolean("true"));
    root->_set_child("no", boolean("false"));
    root->_set_child("nil", nullnode());
    root->_set_child("name", leaf("hello"));
    auto arr = list(); arr->_set_child("0", num("1")); arr->_set_child("1", num("2")); arr->_set_child("2", num("3"));
    root->_set_child("arr", arr);
    auto nest = branch(); nest->_set_child("x", num("10")); nest->_set_child("y", leaf("z"));
    root->_set_child("nested", nest);
    return root;
}

static void checkMixed(const DataTreePtr& d) {
    REQUIRE(iv(d->_get_child("i")) == 42);
    REQUIRE(iv(d->_get_child("neg")) == -7);
    REQUIRE(fv(d->_get_child("f")) == Catch::Approx(3.5));
    REQUIRE(bv(d->_get_child("yes")) == true);
    REQUIRE(bv(d->_get_child("no")) == false);
    REQUIRE(d->_get_child("nil")->get_isNull());
    REQUIRE(sv(d->_get_child("name")) == "hello");
    REQUIRE(d->_get_child("arr")->count() == 3);
    REQUIRE(iv(d->_get_child("arr")->_get_child("0")) == 1);
    REQUIRE(iv(d->_get_child("arr")->_get_child("2")) == 3);
    REQUIRE(iv(d->_get_child("nested")->_get_child("x")) == 10);
    REQUIRE(sv(d->_get_child("nested")->_get_child("y")) == "z");
}

TEST_CASE("MessagePack round-trips a mixed tree", "[data][msgpack]") {
    checkMixed(MessagePack::decode(MessagePack::encode(mixedTree())));
}

TEST_CASE("MessagePack emits correct wire bytes", "[data][msgpack]") {
    REQUIRE(MessagePack::encode(num("5"))._buf    == vec({0x05}));
    REQUIRE(MessagePack::encode(num("-1"))._buf   == vec({0xFF}));
    REQUIRE(MessagePack::encode(nullnode())._buf   == vec({0xC0}));
    REQUIRE(MessagePack::encode(boolean("true"))._buf == vec({0xC3}));
    REQUIRE(MessagePack::encode(leaf("abc"))._buf  == vec({0xA3, 'a', 'b', 'c'}));
    auto arr = list(); arr->_set_child("0", num("1")); arr->_set_child("1", num("2")); arr->_set_child("2", num("3"));
    REQUIRE(MessagePack::encode(arr)._buf == vec({0x93, 0x01, 0x02, 0x03}));
}

TEST_CASE("MessagePack decodes an externally-produced map", "[data][msgpack]") {
    // fixmap{2}: "a"->1, "b"->true
    auto d = MessagePack::decode(bytesOf({0x82, 0xA1, 'a', 0x01, 0xA1, 'b', 0xC3}));
    REQUIRE(iv(d->_get_child("a")) == 1);
    REQUIRE(bv(d->_get_child("b")) == true);
}

TEST_CASE("CBOR round-trips a mixed tree", "[data][cbor]") {
    checkMixed(CBOR::decode(CBOR::encode(mixedTree())));
}

TEST_CASE("CBOR emits correct wire bytes", "[data][cbor]") {
    REQUIRE(CBOR::encode(num("5"))._buf    == vec({0x05}));
    REQUIRE(CBOR::encode(num("-1"))._buf   == vec({0x20}));
    REQUIRE(CBOR::encode(num("10"))._buf   == vec({0x0A}));
    REQUIRE(CBOR::encode(boolean("true"))._buf == vec({0xF5}));
    REQUIRE(CBOR::encode(nullnode())._buf   == vec({0xF6}));
    REQUIRE(CBOR::encode(leaf("abc"))._buf  == vec({0x63, 'a', 'b', 'c'}));
    auto arr = list(); arr->_set_child("0", num("1")); arr->_set_child("1", num("2")); arr->_set_child("2", num("3"));
    REQUIRE(CBOR::encode(arr)._buf == vec({0x83, 0x01, 0x02, 0x03}));
}

TEST_CASE("CBOR decodes externally-produced data incl. indefinite + float", "[data][cbor]") {
    // map{1}: "k"->1
    auto m = CBOR::decode(bytesOf({0xA1, 0x61, 'k', 0x01}));
    REQUIRE(iv(m->_get_child("k")) == 1);
    // indefinite-length array [1,2]
    auto a = CBOR::decode(bytesOf({0x9F, 0x01, 0x02, 0xFF}));
    REQUIRE(a->count() == 2);
    REQUIRE(iv(a->_get_child("1")) == 2);
    // float64 1.5  (0xFB then 8 bytes)
    auto f = CBOR::decode(bytesOf({0xFB, 0x3F, 0xF8, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00}));
    REQUIRE(fv(f) == Catch::Approx(1.5));
}
