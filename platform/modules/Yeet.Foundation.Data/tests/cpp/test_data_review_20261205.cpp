// Review of Yeet.Foundation.Data (D-1 … D-7). One test per finding; each
// failed before its fix. See the  adversarial review, "Data, MySQL, SQLite".
#include <catch2/catch_test_macros.hpp>
#include "yeet_foundation_data.h"
#include <string>
#include <vector>

using namespace Yeet::Foundation::Data;
using namespace Yeet::Core;

static Bytes B(std::initializer_list<int> xs) { Bytes b; for (int x : xs) b._buf.push_back((uint8_t)x); return b; }
static std::string viaMsgPack(const std::string& json) { return JSON::stringify(MessagePack::decode(MessagePack::encode(JSON::parse(json)))); }
static std::string viaCbor(const std::string& json)    { return JSON::stringify(CBOR::decode(CBOR::encode(JSON::parse(json)))); }
static std::string viaToml(const std::string& json)    { return JSON::stringify(TOML::parse(TOML::stringify(JSON::parse(json)))); }

// ── D-1: a value keeps its type across formats ───────────────────────────────────────────
TEST_CASE("D-1: strings that look like numbers, booleans or null stay strings", "[data][review]") {
    const std::string doc = R"({"zip":"02134","flag":"true","nothing":"null","sci":"1e3","id":"9007199254740993","n":42,"f":1.5,"ok":true,"none":null})";
    REQUIRE(viaMsgPack(doc) == doc);
    REQUIRE(viaCbor(doc) == doc);
}
TEST_CASE("D-1: TOML keeps strings and numbers apart", "[data][review]") {
    REQUIRE(viaToml(R"({"zip":"02134","flag":"true","n":42,"ok":true})") == R"({"zip":"02134","flag":"true","n":42,"ok":true})");
    REQUIRE(JSON::stringify(TOML::parse("a = \"true\"\nb = true\nc = \"42\"\nd = 42\n")) == R"({"a":"true","b":true,"c":"42","d":42})");
}
TEST_CASE("D-1: a decoded MessagePack/CBOR string is a string", "[data][review]") {
    // fixstr "42" / text(2) "42"
    REQUIRE(JSON::stringify(MessagePack::decode(B({0xA2, '4', '2'}))) == "\"42\"");
    REQUIRE(JSON::stringify(CBOR::decode(B({0x62, '4', '2'}))) == "\"42\"");
    REQUIRE(JSON::stringify(MessagePack::decode(B({0x2A}))) == "42");
    REQUIRE(JSON::stringify(CBOR::decode(B({0x18, 0x2A}))) == "42");
}

// ── D-2: the binary decoders take a whole, well-formed value or throw ─────────────────────
TEST_CASE("D-2: MessagePack refuses truncated and undefined input", "[data][review]") {
    REQUIRE_THROWS_AS(MessagePack::decode(B({})), ParseException);
    REQUIRE_THROWS_AS(MessagePack::decode(B({0xA5, 'a', 'b'})), ParseException);          // str(5), 2 bytes present
    REQUIRE_THROWS_AS(MessagePack::decode(B({0x92, 0x01})), ParseException);              // array(2), 1 item
    REQUIRE_THROWS_AS(MessagePack::decode(B({0x81, 0xA1, 'a'})), ParseException);         // map(1), key and no value
    REQUIRE_THROWS_AS(MessagePack::decode(B({0xCD, 0x01})), ParseException);              // uint16, 1 byte
    REQUIRE_THROWS_AS(MessagePack::decode(B({0xC1})), ParseException);                    // never used
    REQUIRE_THROWS_AS(MessagePack::decode(B({0x01, 0x02})), ParseException);              // a second value
    REQUIRE_THROWS_AS(MessagePack::decode(B({0xA2, 0xC3, 0x28})), ParseException);        // str that is not UTF-8
    REQUIRE_THROWS_AS(MessagePack::decode(B({0xDD, 0xFF, 0xFF, 0xFF, 0xFF})), ParseException);   // array of 4 billion, no items
}
TEST_CASE("D-2: CBOR refuses truncated and malformed input", "[data][review]") {
    REQUIRE_THROWS_AS(CBOR::decode(B({})), ParseException);
    REQUIRE_THROWS_AS(CBOR::decode(B({0x65, 'a', 'b'})), ParseException);                 // text(5), 2 bytes
    REQUIRE_THROWS_AS(CBOR::decode(B({0x82, 0x01})), ParseException);                     // array(2), 1 item
    REQUIRE_THROWS_AS(CBOR::decode(B({0xA1, 0x61, 'a'})), ParseException);                // map(1), no value
    REQUIRE_THROWS_AS(CBOR::decode(B({0x19, 0x01})), ParseException);                     // uint16, 1 byte
    REQUIRE_THROWS_AS(CBOR::decode(B({0x1C})), ParseException);                           // reserved additional info
    REQUIRE_THROWS_AS(CBOR::decode(B({0xFF})), ParseException);                           // break with nothing open
    REQUIRE_THROWS_AS(CBOR::decode(B({0x9F, 0x01})), ParseException);                     // indefinite array, never ended
    REQUIRE_THROWS_AS(CBOR::decode(B({0x7F, 0x41, 'a', 0xFF})), ParseException);          // text built from a byte chunk
    REQUIRE_THROWS_AS(CBOR::decode(B({0x01, 0x02})), ParseException);                     // a second value
    REQUIRE_THROWS_AS(CBOR::decode(B({0x62, 0xC3, 0x28})), ParseException);               // text that is not UTF-8
    // well-formed indefinite forms still decode
    REQUIRE(JSON::stringify(CBOR::decode(B({0x9F, 0x01, 0x02, 0xFF}))) == "[1,2]");
    REQUIRE(JSON::stringify(CBOR::decode(B({0x7F, 0x61, 'a', 0x61, 'b', 0xFF}))) == "\"ab\"");
}

// ── D-3: JSON follows RFC 8259 for strings and numbers ───────────────────────────────────
TEST_CASE("D-3: JSON refuses what the grammar does not allow", "[data][review]") {
    for (const char* bad : { "01", "-", "1.", ".5", "1e", "1e+", "+1", "-01", "0x10", "1.e3",
                             "\"a\nb\"", "\"\\q\"", "\"\\u12\"", "\"\\uZZZZ\"", "\"\\ud800\"", "\"\\udc00\"", "\"\\ud800\\u0041\"",
                             "\"\xff\"", "\"\xc3\"", "\"\xed\xa0\x80\"" })
        REQUIRE_THROWS_AS(JSON::parse(bad), ParseException);
    REQUIRE_THROWS_AS(JSON::parse(std::string("\"a\0b\"", 5)), ParseException);
}
TEST_CASE("D-3: JSON still reads everything the grammar does allow", "[data][review]") {
    for (const char* ok : { "0", "-0", "10", "1.5", "-1.5e10", "1E-2", "0.0", "\"\\u00e9\"", "\"\\ud83d\\ude00\"", "\"\\/\\b\\f\\n\\r\\t\\\\\\\"\"", "\"é😀\"" })
        REQUIRE_NOTHROW(JSON::parse(ok));
    REQUIRE(JSON::parse("\"\\ud83d\\ude00\"")->_leaf_value == "\xF0\x9F\x98\x80");
    REQUIRE(JSON::stringify(JSON::parse(R"({"a":1,"a":2})")) == R"({"a":2})");   // duplicate keys: last wins (RFC 8259 leaves it open)
}

// ── D-4: TOML ───────────────────────────────────────────────────────────────────────────
TEST_CASE("D-4: TOML refuses redefinition and malformed values", "[data][review]") {
    for (const char* bad : { "a = 1\na = 2\n", "[t]\nx = 1\n[t]\ny = 2\n", "a = 1\n[a]\nb = 2\n", "a = 1\na.b = 2\n",
                             "a =\n", "a = 1 2\n", "a = hello\n", "a = 01\n", "a = 1__0\n", "a = _1\n", "a = 1_\n", "a = 0x\n", "a = 0b12\n",
                             "a = 1.\n", "a = 1e\n", "a = \"\\q\"\n", "a = \"\\u12G4\"\n", "a = \"\\ud800\"\n", "a = \"x\ny\"\n",
                             "a = \"\"\"never closed\n", "a = '''never closed\n", "[t] junk\n", "a = \"x\" junk\n", "a = \"\xff\"\n" })
    {
        INFO(bad);
        REQUIRE_THROWS_AS(TOML::parse(bad), ParseException);
    }
}
TEST_CASE("D-4: TOML still reads valid documents", "[data][review]") {
    auto t = TOML::parse("# c\ntitle = \"x\" # c\nn = 1_000\nh = 0xFF\nf = 1.5e3\nneg = -7\nd = 1979-05-27T07:32:00Z\nb = false\narr = [1, 2,\n 3]\n"
                         "pt = { x = 1, y = 2 }\n[db]\nhost = 'h'\n[db.pool]\nsize = 4\n[[srv]]\nn = \"a\"\n[[srv]]\nn = \"b\"\n");
    REQUIRE(JSON::stringify(t) == R"({"title":"x","n":1000,"h":255,"f":1.5e3,"neg":-7,"d":"1979-05-27T07:32:00Z","b":false,"arr":[1,2,3],"pt":{"x":1,"y":2},"db":{"host":"h","pool":{"size":4}},"srv":[{"n":"a"},{"n":"b"}]})");
}

// ── D-5: XML must be well-formed ────────────────────────────────────────────────────────
TEST_CASE("D-5: XML refuses documents that are not well-formed", "[data][review]") {
    for (const char* bad : { "<a>", "<a></b>", "<a><b></a></b>", "<+/>", "<a/><b/>", "text only", "<a x=1/>", "<a x/>", "<a x=\"1\" x=\"2\"/>",
                             "<a>&bogus;</a>", "<a>&#x110000;</a>", "<a>&#0;</a>", "<a>x</a>trailing", "<a b=\"<\"/>", "<a>& b</a>",
                             "<a><!-- never closed</a>", "<a><![CDATA[never closed</a>", "<a><?pi never closed</a>", "</a>", "<a", "<a b=\"1",
                             "<!DOCTYPE a [<!ENTITY x \"y\">]><a>&x;</a>", "<a>\xff</a>", "" })
    {
        INFO(bad);
        REQUIRE_THROWS_AS(XML::parse(bad), ParseException);
    }
}
TEST_CASE("D-5: XML reads character references, CDATA and mixed content", "[data][review]") {
    REQUIRE(JSON::stringify(XML::parse("<r>&#65;&#x42;&amp;&lt;</r>")) == R"({"r":"AB&<"})");
    REQUIRE(JSON::stringify(XML::parse("<r><![CDATA[a&amp;b<c]]></r>")) == R"({"r":"a&amp;b<c"})");   // CDATA is literal
    REQUIRE(JSON::stringify(XML::parse("<r>a<b/>c</r>")) == R"({"r":{"#text":"ac","b":{}}})");        // the second run of text is kept
    REQUIRE_NOTHROW(XML::parse("<?xml version=\"1.0\"?>\n<!DOCTYPE r>\n<!-- c -->\n<r a='1' b=\"2\"><x/><x/></r>\n<!-- after -->\n"));
}

// ── D-6: XML.stringify writes lists ─────────────────────────────────────────────────────
TEST_CASE("D-6: a document with repeated elements can be written back", "[data][review]") {
    auto t = XML::parse("<r><e>1</e><e>2</e><x/></r>");
    std::string out;
    REQUIRE_NOTHROW(out = XML::stringify(t));
    REQUIRE(JSON::stringify(XML::parse(out)) == JSON::stringify(t));
    REQUIRE_NOTHROW(XML::stringify(JSON::parse(R"({"r":{"list":[1,2,3]}})")));
    REQUIRE_THROWS_AS(XML::stringify(JSON::parse(R"({"r":{"list":[[1],[2]]}})")), ParseException);
    // an attribute's line break survives a round trip
    auto a = XML::parse("<r a=\"1&#10;2\"/>");
    REQUIRE(XML::parse(XML::stringify(a))->_get_child("r")->_attributes["a"] == "1\n2");
}

// ── D-7: CSV ────────────────────────────────────────────────────────────────────────────
TEST_CASE("D-7: CSV refuses an unclosed quote, a repeated header, an over-long row", "[data][review]") {
    REQUIRE_THROWS_AS(CSV::parse("a,\"b\nc,d\n"), ParseException);
    REQUIRE_THROWS_AS(CSV::parseWithHeader("id,name,id\n1,x,2\n"), ParseException);
    REQUIRE_THROWS_AS(CSV::parseWithHeader("a,b\n1,2,3\n"), ParseException);
    REQUIRE_NOTHROW(CSV::parseWithHeader("a,b\n1\n1,\"x,\"\"y\"\"\"\n"));
}


// ══ Second pass (R-1 … R-3) ═════════════════════════════════════════════════════════════
// ── R-1: lists and maps are told apart the same way by every codec ───────────────────────
TEST_CASE("R-1: an empty list stays a list, a map with numeric keys stays a map", "[data][review]") {
    for (const char* doc : { "[]", "{}", "[[]]", R"({"a":[]})", R"({"0":1})", R"({"0":1,"1":2})", R"({"a":{"0":"x"}})", R"([{"0":[]}])" }) {
        INFO(doc);
        REQUIRE(viaMsgPack(doc) == doc);
        REQUIRE(viaCbor(doc) == doc);
    }
    REQUIRE(viaToml(R"({"a":[],"b":{"0":"x"}})") == R"({"a":[],"b":{"0":"x"}})");
}

// ── R-2: a number is stored as what it is, or the encoder says it cannot ─────────────────
TEST_CASE("R-2: numbers at the edges keep their value or raise", "[data][review]") {
    REQUIRE(viaMsgPack("18446744073709551615") == "18446744073709551615");     // was …616, as a float
    REQUIRE(viaCbor("18446744073709551615") == "18446744073709551615");
    REQUIRE(viaMsgPack("9223372036854775808") == "9223372036854775808");
    REQUIRE(viaMsgPack("-9223372036854775808") == "-9223372036854775808");
    REQUIRE(viaMsgPack("5e-324") == "5e-324");                                 // was the string "5e-324"
    REQUIRE(viaCbor("5e-324") == "5e-324");
    for (const char* doc : { "1e999", "-1e999", "123456789012345678901234567890", "-9223372036854775809" }) {
        INFO(doc);
        REQUIRE_THROWS_AS(MessagePack::encode(JSON::parse(doc)), ParseException);   // was a string, or a rounded float
        REQUIRE_THROWS_AS(CBOR::encode(JSON::parse(doc)), ParseException);
    }
    REQUIRE_THROWS_AS(TOML::stringify(JSON::parse(R"({"n":18446744073709551615})")), ParseException);   // TOML integers are signed 64-bit
}

// ── R-3: TOML.stringify writes what the tree means ──────────────────────────────────────
TEST_CASE("R-3: TOML round-trips lists, inline tables and awkward keys", "[data][review]") {
    for (const char* doc : { R"({"a":[]})", R"({"a":[{},1]})", R"({"a":[[{}]]})", R"({"a":[{"x":1},[2,{"y":[]}]]})", R"({"a":[{"x":1},{"x":2}]})",
                             R"({"\r\n":1})", R"({"k":"\u0001\b\f"})", R"({"a.b":{"c d":[1,"two"]}})", R"({"":{"":""}})" }) {
        INFO(doc);
        REQUIRE(viaToml(doc) == doc);
    }    // DEL (0x7F) is escaped in TOML and comes back as the same byte
    auto del = JSON::parse("{\"k\":\"a\x7f" "b\"}");
    REQUIRE(TOML::stringify(del).find("\\u007F") != std::string::npos);
    REQUIRE(TOML::parse(TOML::stringify(del))->_get_child("k")->_leaf_value == "a\x7f" "b");
}
TEST_CASE("R-3: TOML.stringify raises for what TOML cannot say", "[data][review]") {
    REQUIRE_THROWS_AS(TOML::stringify(JSON::parse(R"({"a":null})")), ParseException);        // was a = ""
    REQUIRE_THROWS_AS(TOML::stringify(JSON::parse(R"({"a":[1,null]})")), ParseException);
    REQUIRE_THROWS_AS(TOML::stringify(JSON::parse("[1,2]")), ParseException);                // was ""
    REQUIRE_THROWS_AS(TOML::stringify(JSON::parse("\"x\"")), ParseException);
    REQUIRE(TOML::stringify(JSON::parse("{}")) == "");
}


// ── Owner's decision : XML.stringify writes one document, with one root ───────
TEST_CASE("XML.stringify requires exactly one top-level element", "[data][review]") {
    REQUIRE_THROWS_AS(XML::stringify(JSON::parse(R"({"a":1,"b":2})")), ParseException);       // was <a>1</a><b>2</b>
    REQUIRE_THROWS_AS(XML::stringify(JSON::parse(R"({"a":[1,2]})")), ParseException);         // a list at the top is several roots
    REQUIRE_THROWS_AS(XML::stringify(JSON::parse("{}")), ParseException);
    REQUIRE_THROWS_AS(XML::stringify(JSON::parse(R"({"a":[]})")), ParseException);
    REQUIRE_THROWS_AS(XML::stringify(JSON::parse("\"text\"")), ParseException);
    std::string what;
    try { XML::stringify(JSON::parse(R"({"a":1,"b":2})")); } catch (const ParseException& e) { what = e.what(); }
    REQUIRE(what.find("single key") != std::string::npos);
    // one root — including a one-item list — is written, and reads back
    for (const char* doc : { R"({"r":{"a":"1","b":"2"}})", R"({"r":"x"})", R"({"r":{}})", R"({"r":[{"a":"1"}]})" }) {
        INFO(doc);
        std::string out;
        REQUIRE_NOTHROW(out = XML::stringify(JSON::parse(doc)));
        REQUIRE_NOTHROW(XML::parse(out));
    }
}


// ══ Third pass (P-1 … P-6): the DataTree path API ═══════════════════════════════════════
TEST_CASE("P-1: setting through an existing value raises instead of losing the new value", "[data][review]") {
    auto d = DataTree::init();
    d->set_to("a", "x");
    REQUIRE_THROWS_AS(d->set_to("a.b", "y"), Exception);          // was: accepted, and unreachable
    REQUIRE_THROWS_AS(d->setInt("a.b.c", 1), Exception);
    REQUIRE_THROWS_AS(d->setNull("a.b"), Exception);
    REQUIRE(JSON::stringify(d) == R"({"a":"x"})");
    REQUIRE(d->at("a")->_children.empty());                        // nothing hung on the value
    d->setNull("n"); d->set_to("n.k", "v");                        // a null is still filled in
    REQUIRE(JSON::stringify(d) == R"({"a":"x","n":{"k":"v"}})");
}
TEST_CASE("P-2: removing a list item closes the gap; append then adds, not replaces", "[data][review]") {
    auto d = JSON::parse(R"({"l":["a","b","c"]})");
    d->remove("l.1");
    REQUIRE(JSON::stringify(d) == R"({"l":["a","c"]})");            // was {"l":{"0":"a","2":"c"}}
    d->at("l")->appendString("d");
    REQUIRE(JSON::stringify(d) == R"({"l":["a","c","d"]})");        // was: "c" replaced by "d"
    d->remove("l.0"); d->remove("l.0"); d->remove("l.0");
    REQUIRE(JSON::stringify(d) == R"({"l":[]})");
    auto m = JSON::parse(R"({"m":{"0":"a","1":"b","2":"c"}})");     // a map with numeric keys is left alone
    m->remove("m.1");
    REQUIRE(JSON::stringify(m) == R"({"m":{"0":"a","2":"c"}})");
}
TEST_CASE("P-3: append works on lists only", "[data][review]") {
    auto d = JSON::parse(R"({"m":{"a":1},"v":"text","e":{},"l":[]})");
    REQUIRE_THROWS_AS(d->at("m")->appendInt(9), Exception);         // was a new key "1"
    REQUIRE_THROWS_AS(d->at("v")->appendInt(9), Exception);         // was lost
    d->at("e")->appendInt(1); d->at("l")->appendInt(2);
    REQUIRE(JSON::stringify(d) == R"({"m":{"a":1},"v":"text","e":[1],"l":[2]})");
}
TEST_CASE("P-4, P-5: set, at and remove agree on dotted and empty keys", "[data][review]") {
    auto d = JSON::parse(R"({"a.b":"literal"})");
    d->set_to("a.b", "new");
    REQUIRE(JSON::stringify(d) == R"({"a.b":"new"})");              // was {"a.b":"literal","a":{"b":"new"}}
    REQUIRE(d->at("a.b")->_leaf_value == "new");
    d->remove("a.b");
    REQUIRE(JSON::stringify(d) == "{}");
    d->set_to("", "x");                                             // was dropped without a word
    REQUIRE(d->at("")->_leaf_value == "x");
    d->set_to("p.q", "1");
    REQUIRE(JSON::stringify(d) == R"({"":"x","p":{"q":"1"}})");
}
TEST_CASE("P-6: XML mixed content keeps its text exactly across write and read", "[data][review]") {
    auto t = XML::parse("<r>one<b>bold</b>two</r>");
    std::string once = XML::stringify(t);
    auto t2 = XML::parse(once);
    REQUIRE(t2->at("r")->_get_child("#text")->_leaf_value == "onetwo");   // was "\n  onetwo\n  ", growing each cycle
    REQUIRE(XML::stringify(t2) == once);
}
