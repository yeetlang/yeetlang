// test_store.cpp — the Store: typed values under keys, the named
// registry, the deep-copied DataTree, and the atomic members' exact semantics. Pure C++;
// the cross-thread conservation proofs are the TSan test (tests/tsan/test_store_tsan.cpp).

#include <catch2/catch_all.hpp>
#include "yeet_foundation_store.h"

#include <algorithm>
#include <thread>

using ::Yeet::Foundation::Store::Store;
using ::Yeet::Foundation::Data::DataTree;
using ::Yeet::Core::Bytes;

TEST_CASE("typed set/get: a key holds the type last set; another type reads nil; or: falls back", "[store]") {
    auto s = Store::init();
    REQUIRE_FALSE(s->int_("n").has_value());
    REQUIRE(s->int_or("n", 7) == 7);
    s->setInt("n", 5);
    REQUIRE(*s->int_("n") == 5);
    REQUIRE_FALSE(s->string_("n").has_value());             // an Int is not a String
    REQUIRE(s->string_or("n", "x") == "x");
    s->setString("n", "now a string");                      // replaces, of any type
    REQUIRE_FALSE(s->int_("n").has_value());
    REQUIRE(*s->string_("n") == "now a string");
    s->setFloat("f", 0.25);   REQUIRE(*s->float_("f") == 0.25);   REQUIRE(s->float_or("g", 1.5) == 1.5);
    s->setBool("b", true);    REQUIRE(*s->bool_("b"));            REQUIRE_FALSE(s->bool_or("c", false));
    Bytes by; by._buf = {1, 2, 3};
    s->setBytes("y", by);
    REQUIRE(s->bytes_("y")->_buf == std::vector<uint8_t>{1, 2, 3});
    by._buf.push_back(4);                                   // the caller's copy is its own
    REQUIRE(s->bytes_("y")->_buf.size() == 3);
}

TEST_CASE("keys: has/remove/keys/count/clear", "[store]") {
    auto s = Store::init();
    REQUIRE(s->count() == 0);
    s->setInt("a", 1); s->setString("b", "x"); s->setBool("c", false);
    REQUIRE(s->count() == 3);
    REQUIRE(s->has("a"));
    REQUIRE_FALSE(s->has("zz"));
    auto ks = s->keys(); std::sort(ks.begin(), ks.end());
    REQUIRE(ks == std::vector<std::string>{"a", "b", "c"});
    REQUIRE(s->remove("b"));
    REQUIRE_FALSE(s->remove("b"));
    REQUIRE(s->count() == 2);
    s->clear();
    REQUIRE(s->count() == 0);
    REQUIRE_FALSE(s->has("a"));
}

TEST_CASE("named: the same name is the same store; different names differ; init is private", "[store]") {
    Store::resetNamed();
    auto a = Store::named("game");
    auto b = Store::named("game");
    auto c = Store::named("other");
    REQUIRE(a.shared() == b.shared());
    REQUIRE(a.shared() != c.shared());
    a->setInt("x", 9);
    REQUIRE(b->int_or("x", -1) == 9);
    REQUIRE_FALSE(c->has("x"));
    REQUIRE(Store::init().shared() != a.shared());
    // from another thread, by name: the same store
    int64_t seen = -1;
    std::thread([&] { seen = Store::named("game")->int_or("x", -2); }).join();
    REQUIRE(seen == 9);
    Store::resetNamed();
    REQUIRE(Store::named("game").shared() != a.shared());    // forgotten; a's handle still works
    REQUIRE(a->int_or("x", -1) == 9);
}

TEST_CASE("tree: deep copy in, deep copy out — neither side shares nodes with the Store", "[store]") {
    auto s = Store::init();
    auto t = DataTree::init();
    t->setInt("a.b", 3);
    t->setString("name", "x");
    s->setTree("snap", t.shared());
    t->setInt("a.b", 99);                                   // the caller's tree moves on …
    auto back = s->tree_("snap");
    REQUIRE(back);
    REQUIRE(back.get() != t.shared().get());
    REQUIRE(*back->at("a.b")->intValue() == 3);             // … the Store's copy did not
    REQUIRE(*back->at("name")->stringValue() == "x");
    back->setInt("a.b", -1);                                // the copy out is the reader's own
    REQUIRE(*s->tree_("snap")->at("a.b")->intValue() == 3);
    REQUIRE(s->tree_("snap").get() != back.get());          // every read is a fresh copy
    REQUIRE(back->_yeet_home_lane == nullptr);              // unhomed: whoever receives it adopts it
    REQUIRE_FALSE(s->int_("snap").has_value());             // a tree is not an Int
    REQUIRE(s->tree_("nope") == nullptr);
    s->setInt("snap", 1);
    REQUIRE(s->tree_("snap") == nullptr);                   // replaced by another type
}

TEST_CASE("cloneTree copies every node field: kinds, leaves, order, array hint, attributes", "[store]") {
    auto t = std::make_shared<DataTree>();
    t->_type = DataTree::NodeType::Branch;
    t->_is_array_hint = true;
    t->_attributes["id"] = "7";
    t->appendInt(1); t->appendString("s"); t->appendBool(true);
    auto c = Store::cloneTree(t);
    REQUIRE(c->_type == DataTree::NodeType::Branch);
    REQUIRE(c->_is_array_hint);
    REQUIRE(c->_attributes.at("id") == "7");
    REQUIRE(c->_children.size() == 3);
    for (size_t i = 0; i < 3; ++i) {
        REQUIRE(c->_children[i].first == t->_children[i].first);
        REQUIRE(c->_children[i].second.get() != t->_children[i].second.get());
        REQUIRE(c->_children[i].second->_leaf_value == t->_children[i].second->_leaf_value);
        REQUIRE(c->_children[i].second->_leaf_kind == t->_children[i].second->_leaf_kind);
        REQUIRE(c->_child_map.at(c->_children[i].first).ptr.get() == c->_children[i].second.get());
    }
    REQUIRE(Store::cloneTree(nullptr) == nullptr);
}

TEST_CASE("add:by: — absent starts at 0, returns the new value, negative subtracts; wrong type throws", "[store]") {
    auto s = Store::init();
    REQUIRE(s->add("n", 3) == 3);
    REQUIRE(s->add("n", -5) == -2);
    REQUIRE(*s->int_("n") == -2);
    s->setString("w", "x");
    REQUIRE_THROWS_AS(s->add("w", 1), ::Yeet::Core::Exception);
    try { s->add("w", 1); FAIL("no throw"); }
    catch (const ::Yeet::Core::Exception& e) {
        std::string m = e.what();
        REQUIRE(m.find("add:by:") != std::string::npos);
        REQUIRE(m.find("\"w\"") != std::string::npos);
        REQUIRE(m.find("String") != std::string::npos);
    }
    REQUIRE(*s->string_("w") == "x");                       // untouched by the refused add
}

TEST_CASE("tryTake:by: — takes only when enough remains; absent is 0; wrong type throws", "[store]") {
    auto s = Store::init();
    REQUIRE_FALSE(s->tryTake("slots", 1));                  // absent: 0, nothing to take
    REQUIRE(*s->int_("slots") == 0);                        // … and the key now exists at 0
    s->setInt("slots", 5);
    REQUIRE(s->tryTake("slots", 3));
    REQUIRE_FALSE(s->tryTake("slots", 3));
    REQUIRE(s->tryTake("slots", 2));
    REQUIRE(*s->int_("slots") == 0);
    REQUIRE_FALSE(s->tryTake("slots", 1));
    s->setBool("flag", true);
    REQUIRE_THROWS_AS(s->tryTake("flag", 1), ::Yeet::Core::Exception);
}

TEST_CASE("compareAndSet:from:to: (Int) and compareAndSetString:from:to: — absent matches nothing; wrong type throws", "[store]") {
    auto s = Store::init();
    REQUIRE_FALSE(s->compareAndSet("phase", 0, 1));         // absent: no match, no creation
    REQUIRE_FALSE(s->has("phase"));
    s->setInt("phase", 0);
    REQUIRE(s->compareAndSet("phase", 0, 1));
    REQUIRE_FALSE(s->compareAndSet("phase", 0, 2));
    REQUIRE(*s->int_("phase") == 1);
    s->setString("state", "idle");
    REQUIRE(s->compareAndSetString("state", "idle", "busy"));
    REQUIRE_FALSE(s->compareAndSetString("state", "idle", "x"));
    REQUIRE(*s->string_("state") == "busy");
    REQUIRE_FALSE(s->compareAndSetString("missing", "a", "b"));
    REQUIRE_THROWS_AS(s->compareAndSet("state", 1, 2), ::Yeet::Core::Exception);
    REQUIRE_THROWS_AS(s->compareAndSetString("phase", "1", "2"), ::Yeet::Core::Exception);
}

TEST_CASE("setIfAbsent:to: / setIntIfAbsent:to: — one winner; a key of ANY type counts as present", "[store]") {
    auto s = Store::init();
    REQUIRE(s->setIfAbsent("leader", "a"));
    REQUIRE_FALSE(s->setIfAbsent("leader", "b"));
    REQUIRE(*s->string_("leader") == "a");
    REQUIRE(s->setIntIfAbsent("n", 4));
    REQUIRE_FALSE(s->setIntIfAbsent("n", 5));
    REQUIRE(*s->int_("n") == 4);
    REQUIRE_FALSE(s->setIntIfAbsent("leader", 1));          // present as a String: not absent
    REQUIRE_FALSE(s->setIfAbsent("n", "x"));
}

TEST_CASE("get then set is not a transaction; add:by: is — the documented contrast", "[store]") {
    auto s = Store::init();
    s->setInt("n", 0);
    const int kThreads = 4, kRounds = 5000;
    // the racy idiom loses updates …
    std::vector<std::thread> ts;
    for (int t = 0; t < kThreads; ++t)
        ts.emplace_back([&] { for (int i = 0; i < kRounds; ++i) s->setInt("n", s->int_or("n", 0) + 1); });
    for (auto& t : ts) t.join();
    const int64_t racy = s->int_or("n", -1);
    // … the atomic member does not
    s->setInt("m", 0);
    ts.clear();
    for (int t = 0; t < kThreads; ++t)
        ts.emplace_back([&] { for (int i = 0; i < kRounds; ++i) s->add("m", 1); });
    for (auto& t : ts) t.join();
    REQUIRE(s->int_or("m", -1) == int64_t(kThreads) * kRounds);
    REQUIRE(racy <= int64_t(kThreads) * kRounds);           // (usually strictly less; never more)
}
