// what deep and self-containing DataTrees do.
// See the  adversarial review, "Store and Coordinator". Each failed before its fix.
//
//   T-5  releasing, deep-copying or handing over a deeply nested tree ended the process
//   T-6  deep-copying a tree that contains itself ended the process
//   T-7  MessagePack / CBOR encode had no nesting limit (the text writers have one)
#include <catch2/catch_all.hpp>
#include "yeet_foundation_data.h"

#include <memory>
#include <string>

using namespace Yeet::Foundation::Data;

namespace {
DataTreePtr nest(int depth) {
    DataTreePtr t = std::make_shared<DataTree>();
    t->setInt("leaf", 1);
    for (int i = 0; i < depth; ++i) { auto p = std::make_shared<DataTree>(); p->appendChild(t); t = p; }
    return t;
}
int depth_of(DataTreePtr t) { int d = 0; while (t && !t->_children.empty() && t->_children[0].first == "0") { t = t->_children[0].second; ++d; } return d; }
const int kDeep = 200000;
}  // namespace

TEST_CASE("T-5: a deeply nested tree is released without recursion", "[data][review-20261206]") {
    auto t = nest(kDeep);
    t.reset();                                    // was a stack overflow
    SUCCEED();
}

TEST_CASE("T-5: one set:to: with a very long dotted path, then release", "[data][review-20261206]") {
    std::string path;
    for (int i = 0; i < kDeep; ++i) path += "a.";
    path += "a";
    auto t = std::make_shared<DataTree>();
    t->set_to(path, "v");
    t.reset();                                    // was a stack overflow
    SUCCEED();
}

TEST_CASE("T-5: teardown leaves a subtree someone else still holds", "[data][review-20261206]") {
    auto held = nest(50);
    held->setString("mark", "still here");
    std::weak_ptr<DataTree> inner;
    {
        auto top = std::make_shared<DataTree>();
        auto mid = std::make_shared<DataTree>();
        mid->setInt("x", 1);
        inner = mid;
        top->appendChild(mid);
        top->appendChild(held);
    }                                             // top and mid go; `held` is ours
    CHECK(inner.expired());
    CHECK(depth_of(held) == 50);
    REQUIRE(held->at("mark") != nullptr);
    CHECK(JSON::stringify(held->at("mark")) == "\"still here\"");
}

TEST_CASE("T-5: the deep copy of a deeply nested tree", "[data][review-20261206]") {
    auto t = nest(kDeep);
    auto c = t->yeet_deep_copy();                 // was a stack overflow
    CHECK(depth_of(c) == kDeep);
    CHECK(c.get() != t.get());
}

TEST_CASE("T-5: the deep copy is equal and shares nothing", "[data][review-20261206]") {
    auto t = JSON::parse(R"({"a":[1,"two",{"b":null,"c":true}],"d":{"e":1.5},"f":[],"g":{}})");
    auto c = t->yeet_deep_copy();
    CHECK(JSON::stringify(c) == JSON::stringify(t));
    c->setInt("d.e", 99);
    c->set_to("a.1", "changed");
    CHECK(JSON::stringify(t) == R"({"a":[1,"two",{"b":null,"c":true}],"d":{"e":1.5},"f":[],"g":{}})");
    REQUIRE(c->at("a.2.c") != nullptr);           // the copy's own lookup maps are in place
    CHECK(c->at("a.2.c").get() != t->at("a.2.c").get());
}

TEST_CASE("T-5: handing a deeply nested tree to a lane", "[data][review-20261206]") {
    auto t = nest(kDeep);
    auto* lane = &::Yeet::Core::rt::LaneRegistry::instance().main();
    ::Yeet::Core::rt::yeet_adopt_to(t, lane);
    DataTreePtr n = t; int homed = 0;
    while (n) { if (n->_yeet_home_lane == lane) ++homed; n = n->_children.empty() ? nullptr : n->_children[0].second; }
    CHECK(homed == kDeep + 2);                    // every level, and the leaf under the last
}

TEST_CASE("T-6: the deep copy of a tree that contains itself raises", "[data][review-20261206]") {
    auto t = std::make_shared<DataTree>();
    t->appendChild(t);
    CHECK_THROWS_AS(t->yeet_deep_copy(), ::Yeet::Core::Exception);     // was a stack overflow
    auto a = std::make_shared<DataTree>(); auto b = std::make_shared<DataTree>();
    a->appendChild(b); b->appendChild(a);
    CHECK_THROWS_AS(a->yeet_deep_copy(), ::Yeet::Core::Exception);
    auto* lane = &::Yeet::Core::rt::LaneRegistry::instance().main();
    ::Yeet::Core::rt::yeet_adopt_to(t, lane);                          // the adoption walk ends
    CHECK(t->_yeet_home_lane == lane);
    // the same subtree in two places is not a loop
    auto shared = std::make_shared<DataTree>(); shared->setInt("n", 1);
    auto top = std::make_shared<DataTree>(); top->appendChild(shared); top->appendChild(shared);
    CHECK(JSON::stringify(top->yeet_deep_copy()) == R"([{"n":1},{"n":1}])");
    t->_children.clear(); t->_child_map.clear();
    a->_children.clear(); a->_child_map.clear();
}

TEST_CASE("T-7: MessagePack and CBOR refuse nesting past the limit", "[data][review-20261206]") {
    auto deep = nest(kDeep);
    CHECK_THROWS_AS(MessagePack::encode(deep), ::Yeet::Core::ParseException);   // was a stack overflow
    CHECK_THROWS_AS(CBOR::encode(deep), ::Yeet::Core::ParseException);
    auto loop = std::make_shared<DataTree>();
    loop->appendChild(loop);
    CHECK_THROWS_AS(MessagePack::encode(loop), ::Yeet::Core::ParseException);
    CHECK_THROWS_AS(CBOR::encode(loop), ::Yeet::Core::ParseException);
    loop->_children.clear(); loop->_child_map.clear();
    // well inside the limit still round-trips
    auto ok = nest(500);
    CHECK(JSON::stringify(MessagePack::decode(MessagePack::encode(ok))) == JSON::stringify(ok));
    CHECK(JSON::stringify(CBOR::decode(CBOR::encode(ok))) == JSON::stringify(ok));
}
