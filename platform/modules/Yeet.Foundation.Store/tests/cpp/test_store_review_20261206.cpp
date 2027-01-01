// Review of Yeet.Foundation.Store (T-1, T-2, T-4 … T-6). One test per finding; each failed
// before its fix. See the  adversarial review, "Store and Coordinator".
//
//   T-1  add:by: wrapped past the ends of Int
//   T-2  tryTake:by: with a negative amount added to the key
//   T-4  setTree:to: nil stored a key that exists and reads nil as every type
//   T-5  setTree:to: / tree: on a deeply nested tree ended the process (stack)
//   T-6  setTree:to: a tree that contains itself ended the process
#include <catch2/catch_all.hpp>
#include "yeet_foundation_store.h"

#include <climits>
#include <memory>
#include <string>

using ::Yeet::Foundation::Store::Store;
using ::Yeet::Foundation::Data::DataTree;
using ::Yeet::Foundation::Data::DataTreePtr;

namespace {
DataTreePtr nest(int depth) {
    DataTreePtr t = std::make_shared<DataTree>();
    t->setInt("leaf", 1);
    for (int i = 0; i < depth; ++i) { auto p = std::make_shared<DataTree>(); p->appendChild(t); t = p; }
    return t;
}
int depth_of(DataTreePtr t) { int d = 0; while (t && !t->_children.empty() && t->_children[0].first == "0") { t = t->_children[0].second; ++d; } return d; }
}  // namespace

TEST_CASE("T-1: add:by: raises instead of wrapping, and changes nothing", "[store][review-20261206]") {
    auto s = Store::init();
    s->setInt("hi", INT64_MAX);
    CHECK_THROWS_AS(s->add("hi", 1), ::Yeet::Core::Exception);
    CHECK(*s->int_("hi") == INT64_MAX);
    s->setInt("lo", INT64_MIN);
    CHECK_THROWS_AS(s->add("lo", -1), ::Yeet::Core::Exception);
    CHECK(*s->int_("lo") == INT64_MIN);
    CHECK(s->add("hi", -1) == INT64_MAX - 1);
    CHECK(s->add("fresh", 5) == 5);               // an absent key still starts at 0
    CHECK(s->add("fresh", -7) == -2);
    CHECK(s->add("edge", INT64_MAX) == INT64_MAX);
    CHECK_FALSE(s->has("never"));
    s->setString("str", "x");
    CHECK_THROWS_AS(s->add("str", 1), ::Yeet::Core::Exception);
    CHECK(*s->string_("str") == "x");
}

TEST_CASE("T-2: tryTake:by: refuses a negative amount", "[store][review-20261206]") {
    auto s = Store::init();
    s->setInt("q", 10);
    CHECK_THROWS_AS(s->tryTake("q", -5), ::Yeet::Core::Exception);
    CHECK_THROWS_AS(s->tryTake("q", INT64_MIN), ::Yeet::Core::Exception);
    CHECK(*s->int_("q") == 10);
    CHECK(s->tryTake("q", 0));
    CHECK(s->tryTake("q", 10));
    CHECK_FALSE(s->tryTake("q", 1));
    CHECK(*s->int_("q") == 0);
}

TEST_CASE("T-4: setTree:to: nil raises", "[store][review-20261206]") {
    auto s = Store::init();
    CHECK_THROWS_AS(s->setTree("t", nullptr), ::Yeet::Core::Exception);
    CHECK_FALSE(s->has("t"));                     // was true, reading nil as every type
}

TEST_CASE("T-5: a deeply nested tree goes in, comes out and is released", "[store][review-20261206]") {
    const int depth = 200000;                     // was a stack overflow (three ways: copy in, copy out, release)
    auto s = Store::init();
    {
        auto t = nest(depth);
        s->setTree("deep", t);
    }                                             // the caller's tree is released here
    auto back = s->tree_("deep");
    REQUIRE(back != nullptr);
    CHECK(depth_of(back) == depth);
    back.reset();
    CHECK(s->remove("deep"));                     // the Store's copy is released here
}

TEST_CASE("T-6: setTree:to: a tree that contains itself raises", "[store][review-20261206]") {
    auto s = Store::init();
    auto t = std::make_shared<DataTree>();
    t->appendChild(t);                            // [t appendChild:t]
    CHECK_THROWS_AS(s->setTree("loop", t), ::Yeet::Core::Exception);
    CHECK_FALSE(s->has("loop"));
    auto a = std::make_shared<DataTree>(); auto b = std::make_shared<DataTree>();
    a->appendChild(b); b->appendChild(a);         // a longer way round
    CHECK_THROWS_AS(s->setTree("loop", a), ::Yeet::Core::Exception);
    // the same subtree in two places is not a loop
    auto shared = std::make_shared<DataTree>(); shared->setInt("n", 1);
    auto top = std::make_shared<DataTree>(); top->appendChild(shared); top->appendChild(shared);
    s->setTree("twice", top);
    CHECK(s->tree_("twice")->_children.size() == 2);
    // break the loops so the test leaves nothing behind
    t->_children.clear(); t->_child_map.clear();
    a->_children.clear(); a->_child_map.clear();
}
