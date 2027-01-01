// test_json.cpp — C++ unit tests for JSON and DataTree (yeet_foundation_data.h)
//
// JSON and XML classes are INLINE_CLASSES — all methods stay in the header
// due to mutual recursion in the parsers (noted in handoff doc).
// DataTree non-template methods live in yeet_foundation_data.cpp — link required.

#include <catch2/catch_all.hpp>
#include "yeet_foundation_data.h"

using namespace ::Yeet::Core;
using namespace ::Yeet::Foundation::Data;

// ── DataTree construction ─────────────────────────────────────────────────────

TEST_CASE("DataTree::init creates empty branch node", "[json]") {
    auto dt = DataTree::init();
    REQUIRE(dt != nullptr);
    REQUIRE(dt->get_isBranch());
    REQUIRE(dt->count() == 0);
}

// ── DataTree set/get ──────────────────────────────────────────────────────────

TEST_CASE("DataTree — set_to and at for simple key", "[json]") {
    auto dt = DataTree::init();
    dt->set_to("name", "Alice");

    auto node = dt->at("name");
    REQUIRE(node != nullptr);
    REQUIRE(node->stringValue().has_value());
    REQUIRE(node->stringValue().value() == "Alice");
}

TEST_CASE("DataTree — has returns true for existing, false for missing", "[json]") {
    auto dt = DataTree::init();
    dt->set_to("key", "val");

    REQUIRE(dt->has("key"));
    REQUIRE_FALSE(dt->has("missing"));
}

TEST_CASE("DataTree — at returns nullptr for missing path", "[json]") {
    auto dt = DataTree::init();
    REQUIRE(dt->at("nope") == nullptr);
}

TEST_CASE("DataTree — nested path with dot notation", "[json]") {
    auto dt = DataTree::init();
    dt->set_to("user.name", "Bob");
    dt->set_to("user.age", "30");

    REQUIRE(dt->has("user"));
    REQUIRE(dt->has("user.name"));
    auto name = dt->at("user.name");
    REQUIRE(name != nullptr);
    REQUIRE(name->stringValue().value() == "Bob");
}

TEST_CASE("DataTree — count and keys", "[json]") {
    auto dt = DataTree::init();
    dt->set_to("a", "1");
    dt->set_to("b", "2");
    dt->set_to("c", "3");

    REQUIRE(dt->count() == 3);
    auto keys = dt->keys();
    REQUIRE(keys.size() == 3);
    REQUIRE(std::find(keys.begin(), keys.end(), "a") != keys.end());
    REQUIRE(std::find(keys.begin(), keys.end(), "c") != keys.end());
}

TEST_CASE("DataTree — remove deletes a key", "[json]") {
    auto dt = DataTree::init();
    dt->set_to("x", "10");
    dt->set_to("y", "20");
    dt->remove("x");

    REQUIRE_FALSE(dt->has("x"));
    REQUIRE(dt->has("y"));
    REQUIRE(dt->count() == 1);
}

// ── JSON::parse — values ──────────────────────────────────────────────────────

TEST_CASE("JSON::parse — empty object", "[json]") {
    auto tree = JSON::parse("{}");
    REQUIRE(tree != nullptr);
    REQUIRE(tree->get_isBranch());
    REQUIRE(tree->count() == 0);
}

TEST_CASE("JSON::parse — simple string values", "[json]") {
    auto tree = JSON::parse(R"({"name":"Alice","city":"Portland"})");
    REQUIRE(tree->at("name")->stringValue().value() == "Alice");
    REQUIRE(tree->at("city")->stringValue().value() == "Portland");
}

TEST_CASE("JSON::parse — integer value", "[json]") {
    auto tree = JSON::parse(R"({"count":42})");
    auto node = tree->at("count");
    REQUIRE(node != nullptr);
    REQUIRE(node->intValue().has_value());
    REQUIRE(node->intValue().value() == 42);
}

TEST_CASE("JSON::parse — float value", "[json]") {
    auto tree = JSON::parse(R"({"pi":3.14})");
    auto node = tree->at("pi");
    REQUIRE(node != nullptr);
    REQUIRE(node->floatValue().has_value());
    REQUIRE(node->floatValue().value() == Catch::Approx(3.14));
}

TEST_CASE("JSON::parse — bool values", "[json]") {
    auto tree = JSON::parse(R"({"yes":true,"no":false})");
    REQUIRE(tree->at("yes")->boolValue().value() == true);
    REQUIRE(tree->at("no")->boolValue().value() == false);
}

TEST_CASE("JSON::parse — null value", "[json]") {
    auto tree = JSON::parse(R"({"x":null})");
    auto node = tree->at("x");
    REQUIRE(node != nullptr);
    REQUIRE(node->get_isNull());
}

TEST_CASE("JSON::parse — nested object", "[json]") {
    auto tree = JSON::parse(R"({"user":{"name":"Bob","age":25}})");
    REQUIRE(tree->has("user"));
    REQUIRE(tree->at("user.name")->stringValue().value() == "Bob");
    REQUIRE(tree->at("user.age")->intValue().value() == 25);
}

TEST_CASE("JSON::parse — array: elements stored by index string", "[json]") {
    auto tree = JSON::parse(R"([10,20,30])");
    REQUIRE(tree->at("0")->intValue().value() == 10);
    REQUIRE(tree->at("1")->intValue().value() == 20);
    REQUIRE(tree->at("2")->intValue().value() == 30);
    REQUIRE(tree->count() == 3);
}

TEST_CASE("JSON::parse — whitespace is ignored", "[json]") {
    auto tree = JSON::parse("  {  \"key\"  :  \"value\"  }  ");
    REQUIRE(tree->at("key")->stringValue().value() == "value");
}

TEST_CASE("JSON::parse — escaped characters in strings", "[json]") {
    auto tree = JSON::parse(R"({"q":"say \"hi\""})");
    REQUIRE(tree->at("q")->stringValue().value() == "say \"hi\"");
}

TEST_CASE("JSON::parse — negative numbers", "[json]") {
    auto tree = JSON::parse(R"({"v":-42})");
    REQUIRE(tree->at("v")->intValue().value() == -42);
}

// ── JSON::parse — error handling ──────────────────────────────────────────────

TEST_CASE("JSON::parse — empty input throws", "[json]") {
    REQUIRE_THROWS_AS(JSON::parse(""), ParseException);
}

TEST_CASE("JSON::parse — malformed JSON throws", "[json]") {
    REQUIRE_THROWS_AS(JSON::parse("{bad}"),      ParseException);
    REQUIRE_THROWS_AS(JSON::parse("{\"k\":}"),   ParseException);
    REQUIRE_THROWS_AS(JSON::parse("[1,2,"),      ParseException);
}

TEST_CASE("JSON::parse — trailing content throws", "[json]") {
    REQUIRE_THROWS_AS(JSON::parse("{} extra"), ParseException);
}

// ── JSON::stringify ───────────────────────────────────────────────────────────

TEST_CASE("JSON::stringify — null node", "[json]") {
    REQUIRE(JSON::stringify(nullptr) == "null");
}

TEST_CASE("JSON::stringify — round-trip simple object", "[json]") {
    std::string input = R"({"name":"Alice","score":100})";
    auto tree = JSON::parse(input);
    std::string out = JSON::stringify(tree);

    // Re-parse the stringified output and check values
    auto tree2 = JSON::parse(out);
    REQUIRE(tree2->at("name")->stringValue().value() == "Alice");
    REQUIRE(tree2->at("score")->intValue().value() == 100);
}

TEST_CASE("JSON::stringify — round-trip nested object", "[json]") {
    std::string input = R"({"a":{"b":"deep"}})";
    auto tree = JSON::parse(input);
    std::string out = JSON::stringify(tree);
    auto tree2 = JSON::parse(out);
    REQUIRE(tree2->at("a.b")->stringValue().value() == "deep");
}

// ── DataTree — isLeaf / isBranch / isNull ─────────────────────────────────────

TEST_CASE("DataTree — node type predicates", "[json]") {
    auto tree = JSON::parse(R"({"s":"hello","n":42})");
    REQUIRE(tree->get_isBranch());

    auto s_node = tree->at("s");
    REQUIRE(s_node->get_isLeaf());
    REQUIRE_FALSE(s_node->get_isBranch());
    REQUIRE_FALSE(s_node->get_isNull());
}

// ── DataTree — literal dotted-key children (setChild / removeChild) ────────────
// Namespaces like "Alice.Charts" must be storable as a single literal key.
// Path-mode set_to would split on the dot; _set_child stores it verbatim, and
// stringify/parse round-trips it. This guards the package-manager lock/manifest
// writers, which key entries by dotted namespace.

TEST_CASE("DataTree — _set_child stores a dotted key literally", "[json]") {
    auto root = DataTree::init();
    auto pkgs = DataTree::init();

    auto entry = DataTree::init();
    entry->set_to("source", "git+https://example.com/a.git");
    entry->set_to("ref", "v1.2.0");

    pkgs->_set_child("Alice.Charts", entry);   // dotted key, verbatim
    root->_set_child("packages", pkgs);

    // Literal read sees the dotted key as one child…
    auto got = pkgs->_get_child("Alice.Charts");
    REQUIRE(got != nullptr);
    REQUIRE(got->at("source")->stringValue().value() == "git+https://example.com/a.git");

    // …and it is enumerable as a single key.
    auto keys = pkgs->keys();
    REQUIRE(keys.size() == 1);
    REQUIRE(keys[0] == "Alice.Charts");

    // Path-mode traversal must NOT find it (dot is a separator there) — by design.
    REQUIRE(pkgs->_get_child("Alice") == nullptr);
}

TEST_CASE("DataTree — dotted literal key round-trips through JSON", "[json]") {
    auto root = DataTree::init();
    auto entry = DataTree::init();
    entry->set_to("commit", "a1b2c3");
    root->_set_child("Alice.Charts", entry);

    std::string out = JSON::stringify(root);
    auto reparsed = JSON::parse(out);

    auto back = reparsed->_get_child("Alice.Charts");
    REQUIRE(back != nullptr);
    REQUIRE(back->_get_child("commit")->stringValue().value() == "a1b2c3");
}

TEST_CASE("DataTree — _remove_child drops a dotted key", "[json]") {
    auto root = DataTree::init();
    auto entry = DataTree::init();
    entry->set_to("ref", "main");
    root->_set_child("Bob.Utils", entry);
    REQUIRE(root->_get_child("Bob.Utils") != nullptr);

    root->_remove_child("Bob.Utils");
    REQUIRE(root->_get_child("Bob.Utils") == nullptr);
    REQUIRE(root->count() == 0);
}

// ── Typed construction (leaf-kind: setInt/setFloat/setBool/setNull/append*) ───
// These guard the typed DataTree construction API and the leaf-kind model that
// lets stringify emit the correct JSON type instead of guessing from the text.

TEST_CASE("DataTree — typed setters stringify with correct JSON types", "[json]") {
    auto obj = DataTree::init();
    obj->setString("name", "Ada");
    obj->setInt("tier", 1);
    obj->setBool("present", true);
    obj->setNull("cause");
    REQUIRE(JSON::stringify(obj) == R"({"name":"Ada","tier":1,"present":true,"cause":null})");
}

TEST_CASE("DataTree — setInt on a dotted path builds a nested object", "[json]") {
    auto o = DataTree::init();
    o->setInt("mods.anger", 2);
    o->setInt("mods.joy", 3);
    REQUIRE(JSON::stringify(o) == R"({"mods":{"anger":2,"joy":3}})");
}

TEST_CASE("DataTree — typed appends produce a JSON array", "[json]") {
    auto arr = DataTree::init();
    arr->appendInt(1);
    arr->appendString("two");
    arr->appendBool(false);
    arr->appendNull();
    REQUIRE(JSON::stringify(arr) == R"([1,"two",false,null])");
}

TEST_CASE("DataTree — string values that look like number/bool/null stay quoted", "[json]") {
    auto s = DataTree::init();
    s->setString("a", "1");
    s->setString("b", "true");
    s->setString("c", "null");
    REQUIRE(JSON::stringify(s) == R"({"a":"1","b":"true","c":"null"})");
}

TEST_CASE("DataTree — set_to writes a string leaf", "[json]") {
    auto d = DataTree::init();
    d->set_to("k", "1");
    REQUIRE(JSON::stringify(d) == R"({"k":"1"})");
}

TEST_CASE("DataTree — setFloat emits numbers; whole floats drop the decimal", "[json]") {
    auto d = DataTree::init();
    d->setFloat("pi", 3.5);
    d->setFloat("whole", 5.0);
    REQUIRE(JSON::stringify(d) == R"({"pi":3.5,"whole":5})");
}

TEST_CASE("DataTree — parse preserves number/bool/null/string on round-trip", "[json]") {
    std::string in = R"({"n":42,"f":true,"z":null,"s":"hi"})";
    REQUIRE(JSON::stringify(JSON::parse(in)) == in);
}

TEST_CASE("DataTree — typed values read back through typed accessors", "[json]") {
    auto o = DataTree::init();
    o->setInt("n", 7);
    o->setBool("b", true);
    REQUIRE(o->at("n")->intValue().value() == 7);
    REQUIRE(o->at("b")->boolValue().value() == true);
}

// ── empty arrays round-trip as [] ─────────────────────────────────────────────

TEST_CASE("JSON::stringify — empty array stays an array", "[json]") {
    REQUIRE(JSON::stringify(JSON::parse(R"({"list": []})")) == R"({"list":[]})");
    REQUIRE(JSON::stringify(JSON::parse("[]")) == "[]");
    REQUIRE(JSON::stringify(JSON::parse(R"({"a":[[],{}]})")) == R"({"a":[[],{}]})");
}

TEST_CASE("JSON::stringify — empty object stays an object", "[json]") {
    REQUIRE(JSON::stringify(JSON::parse(R"({"o": {}})")) == R"({"o":{}})");
    REQUIRE(JSON::stringify(DataTree::init()) == "{}");
}

// ── round trip: stringify(parse(s)) == s for canonical JSON ──────────────────
// The handoff's issue 2.11 ({"list": []} came back as {"list":{}}) lived in the
// one shape no test parsed and wrote back: an empty container. A round-trip
// identity over a corpus of canonical documents covers every shape at once.

TEST_CASE("JSON — canonical documents round-trip unchanged", "[json]") {
    const char* corpus[] = {
        R"({})", R"([])", R"({"a":[]})", R"({"a":{}})", R"([[],{}])", R"([[[]]])",
        R"({"a":[1,2,3]})", R"({"a":[{"b":[]}]})", R"({"s":"x","n":1,"f":1.5,"t":true,"z":null})",
        R"(["a",1,true,null,[],{}])", R"({"nested":{"deeper":{"deepest":[]}}})",
        R"({"q":"say \"hi\""})", R"({"e":"","list":[""]})", R"([0,-1,2.5])",
    };
    for (const char* doc : corpus) {
        INFO("document: " << doc);
        REQUIRE(JSON::stringify(JSON::parse(doc)) == std::string(doc));
    }
}

TEST_CASE("JSON — a second round trip is a fixed point", "[json]") {
    const char* corpus[] = { R"({ "a" : [ ] , "b" : { } })", R"([ 1 , [ ] ])" };
    for (const char* doc : corpus) {
        INFO("document: " << doc);
        std::string once = JSON::stringify(JSON::parse(doc));
        REQUIRE(JSON::stringify(JSON::parse(once)) == once);
    }
}
