// Third pass: the DataTree path API, and XML / CSV round trips.
#include "yeet_foundation_data.h"
#include <cstdio>
#include <random>
using namespace Yeet::Foundation::Data;
static std::string J(const DataTreePtr& t) { try { return JSON::stringify(t); } catch (const Yeet::Core::Exception& e) { return std::string("THROWS ") + e.what(); } }
template <class F> static void step(const char* what, DataTreePtr d, F f) {
    std::string r; try { f(); r = J(d); } catch (const Yeet::Core::Exception& e) { r = std::string("THROWS ") + e.what(); }
    printf("   %-52s -> %s\n", what, r.c_str());
}
int main(int argc, char** argv) {
    printf("== set through an existing value\n");
    { DataTreePtr d = DataTree::init(); d->set_to("a", "x"); step("set a=x; set a.b=y", d, [&] { d->set_to("a.b", "y"); });
      auto got = d->at("a.b"); printf("   %-52s -> %s\n", "   at a.b", got ? got->_leaf_value.c_str() : "nil"); }
    { DataTreePtr d = DataTree::init(); d->setInt("a", 1); step("setInt a=1; setInt a.b=2", d, [&] { d->setInt("a.b", 2); }); }
    printf("== remove from a list\n");
    { DataTreePtr d = JSON::parse(R"({"l":["a","b","c"]})"); step("remove l.1 from [a,b,c]", d, [&] { d->remove("l.1"); });
      step("   then append d", d, [&] { d->at("l")->appendString("d"); }); }
    printf("== append to something that is not a list\n");
    { DataTreePtr d = JSON::parse(R"({"m":{"a":1,"b":2}})"); step("appendInt 9 to the map {a,b}", d, [&] { d->at("m")->appendInt(9); }); }
    { DataTreePtr d = JSON::parse(R"({"v":"text"})"); step("appendInt 9 to the value \"text\"", d, [&] { d->at("v")->appendInt(9); }); }
    printf("== a key that contains a dot\n");
    { DataTreePtr d = JSON::parse(R"({"a.b":"literal"})"); step("set a.b=new on {\"a.b\":\"literal\"}", d, [&] { d->set_to("a.b", "new"); });
      printf("   %-52s -> %s\n", "   at a.b", d->at("a.b")->_leaf_value.c_str());
      step("   remove a.b", d, [&] { d->remove("a.b"); }); }
    printf("== empty and odd paths\n");
    { DataTreePtr d = DataTree::init(); step("set \"\"=x", d, [&] { d->set_to("", "x"); }); step("set \"a..b\"=x", d, [&] { d->set_to("a..b", "x"); }); step("set \".\"=x", d, [&] { d->set_to(".", "x"); }); }
    printf("== number conversions on a leaf\n");
    for (const char* v : {"42", " 42", "42 ", "0x10", "1e3", "inf", "nan", "0x1p3", "1_000", "+5", ""}) {
        DataTree l(v); auto i = l.intValue(); auto f = l.floatValue();
        printf("   %-8s int: %-8s float: %s\n", (std::string("\"") + v + "\"").c_str(), i ? std::to_string(*i).c_str() : "nil", f ? std::to_string(*f).c_str() : "nil");
    }
    printf("== XML round trip (strings only, one root)\n");
    for (const char* doc : { R"({"r":"x"})", R"({"r":""})", R"({"r":{}})", R"({"r":" padded "})", R"({"r":"a\nb"})", R"({"r":{"a":"1","b":{"c":"2"}}})", R"({"r":{"l":["1","2"]}})", R"({"r":{"l":["1"]}})", R"({"r":{"l":[]}})",
                             R"({"r":{"a":"","b":"x"}})", R"({"r":"<&>\"'"})", R"({"r":{"l":[{"a":"1"},"2"]}})", R"({"r":{"#text":"t","a":"1"}})", R"({"r":"]]>"})", R"({"r":{"a":null}})", R"({"r":{"a":1,"b":true}})" }) {
        std::string out;
        try { auto t = JSON::parse(doc); out = J(XML::parse(XML::stringify(t))); } catch (const Yeet::Core::Exception& e) { out = std::string("THROWS ") + e.what(); }
        if (out != doc) printf("   %-34s -> %s\n", doc, out.c_str());
    }
    printf("== CSV round trip (random cells)\n");
    { std::mt19937_64 rng(5); const char* cells[] = {"", "a", "a,b", "\"q\"", "line\nbreak", "\r", " sp ", "x\r\ny", "\"", ",", "é", "a\"b,c\n"};
      long same = 0, differ = 0; std::string ex;
      for (int n = 0; n < 20000; ++n) {
          auto t = std::make_shared<DataTree>(); t->_type = DataTree::NodeType::Branch; t->_is_array_hint = true;
          int rows = rng() % 4; for (int r = 0; r < rows; ++r) { auto row = std::make_shared<DataTree>(); row->_type = DataTree::NodeType::Branch; row->_is_array_hint = true; int c = 1 + rng() % 3; for (int k = 0; k < c; ++k) row->appendString(cells[rng() % 12]); t->appendChild(row); }
          std::string a = J(t), b; try { b = J(CSV::parse(CSV::stringify(t))); } catch (const Yeet::Core::Exception& e) { b = std::string("THROWS ") + e.what(); }
          if (a == b) ++same; else { ++differ; if (ex.empty() || a.size() < ex.size()) ex = a + "   ->   " + b; }
      }
      printf("   same %ld, differs %ld%s%s\n", same, differ, differ ? "; smallest: " : "", ex.c_str()); }
}
