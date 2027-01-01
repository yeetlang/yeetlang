// test_set.cpp — C++ unit tests for YeetSet<T>
// Tests the set collection in yeet_core.h.
//
// YeetSet is the C++ backing for Yeet's Set type.
// Backed by std::unordered_set — add/contains/remove are O(1) average.
// Set operations (union, intersection, difference) return new sets.

#include <catch2/catch_all.hpp>
#include "yeet_core.h"

using namespace ::Yeet::Core;

TEST_CASE("YeetSet — default construction is empty", "[set]") {
    YeetSet<std::string> s;
    REQUIRE(s.get_isEmpty());
    REQUIRE(s.get_count() == 0);
}

TEST_CASE("YeetSet — add and contains", "[set]") {
    YeetSet<std::string> s;
    s.add("alpha");
    s.add("beta");

    REQUIRE(s.contains("alpha"));
    REQUIRE(s.contains("beta"));
    REQUIRE_FALSE(s.contains("gamma"));
}

TEST_CASE("YeetSet — duplicate add does not increase count", "[set]") {
    YeetSet<int64_t> s;
    s.add(42);
    s.add(42);
    s.add(42);

    REQUIRE(s.get_count() == 1);
    REQUIRE(s.contains(42));
}

TEST_CASE("YeetSet — count and isEmpty track adds correctly", "[set]") {
    YeetSet<std::string> s;
    REQUIRE(s.get_isEmpty());

    s.add("x");
    REQUIRE_FALSE(s.get_isEmpty());
    REQUIRE(s.get_count() == 1);

    s.add("y");
    s.add("z");
    REQUIRE(s.get_count() == 3);
}

TEST_CASE("YeetSet — remove present element returns true", "[set]") {
    YeetSet<std::string> s;
    s.add("hello");
    s.add("world");

    bool removed = s.remove("hello");
    REQUIRE(removed);
    REQUIRE(s.get_count() == 1);
    REQUIRE_FALSE(s.contains("hello"));
    REQUIRE(s.contains("world"));
}

TEST_CASE("YeetSet — remove absent element returns false", "[set]") {
    YeetSet<std::string> s;
    s.add("a");

    bool removed = s.remove("nope");
    REQUIRE_FALSE(removed);
    REQUIRE(s.get_count() == 1);
}

TEST_CASE("YeetSet — removeAll clears everything", "[set]") {
    YeetSet<int64_t> s;
    s.add(1); s.add(2); s.add(3);
    s.removeAll();

    REQUIRE(s.get_isEmpty());
    REQUIRE(s.get_count() == 0);
    REQUIRE_FALSE(s.contains(1));
}

TEST_CASE("YeetSet — union_op produces all elements from both sets", "[set]") {
    YeetSet<int64_t> a, b;
    a.add(1); a.add(2); a.add(3);
    b.add(3); b.add(4); b.add(5);

    auto u = a.union_op(b);
    REQUIRE(u.get_count() == 5);
    REQUIRE(u.contains(1));
    REQUIRE(u.contains(2));
    REQUIRE(u.contains(3));
    REQUIRE(u.contains(4));
    REQUIRE(u.contains(5));
}

TEST_CASE("YeetSet — union_op with empty set returns copy of other", "[set]") {
    YeetSet<int64_t> a, empty;
    a.add(7); a.add(8);

    auto u = a.union_op(empty);
    REQUIRE(u.get_count() == 2);
    REQUIRE(u.contains(7));
    REQUIRE(u.contains(8));
}

TEST_CASE("YeetSet — intersection keeps only shared elements", "[set]") {
    YeetSet<int64_t> a, b;
    a.add(1); a.add(2); a.add(3);
    b.add(2); b.add(3); b.add(4);

    auto inter = a.intersection(b);
    REQUIRE(inter.get_count() == 2);
    REQUIRE(inter.contains(2));
    REQUIRE(inter.contains(3));
    REQUIRE_FALSE(inter.contains(1));
    REQUIRE_FALSE(inter.contains(4));
}

TEST_CASE("YeetSet — intersection with disjoint set is empty", "[set]") {
    YeetSet<int64_t> a, b;
    a.add(1); a.add(2);
    b.add(3); b.add(4);

    auto inter = a.intersection(b);
    REQUIRE(inter.get_isEmpty());
}

TEST_CASE("YeetSet — difference removes elements in other", "[set]") {
    YeetSet<int64_t> a, b;
    a.add(1); a.add(2); a.add(3);
    b.add(2); b.add(3); b.add(4);

    auto diff = a.difference(b);
    REQUIRE(diff.get_count() == 1);
    REQUIRE(diff.contains(1));
    REQUIRE_FALSE(diff.contains(2));
    REQUIRE_FALSE(diff.contains(3));
}

TEST_CASE("YeetSet — isSubset", "[set]") {
    YeetSet<int64_t> sub, super_s, unrelated;
    sub.add(1); sub.add(2);
    super_s.add(1); super_s.add(2); super_s.add(3);
    unrelated.add(4); unrelated.add(5);

    REQUIRE(sub.isSubset(super_s));
    REQUIRE_FALSE(super_s.isSubset(sub));
    REQUIRE_FALSE(sub.isSubset(unrelated));

    // A set is a subset of itself
    REQUIRE(sub.isSubset(sub));
}

TEST_CASE("YeetSet — isSuperset", "[set]") {
    YeetSet<int64_t> big, small;
    big.add(1); big.add(2); big.add(3);
    small.add(1); small.add(2);

    REQUIRE(big.isSuperset(small));
    REQUIRE_FALSE(small.isSuperset(big));
}

TEST_CASE("YeetSet — toArray contains all elements", "[set]") {
    YeetSet<int64_t> s;
    s.add(10); s.add(20); s.add(30);

    auto arr = s.toArray();
    REQUIRE(arr.size() == 3);
    REQUIRE(std::find(arr.begin(), arr.end(), 10LL) != arr.end());
    REQUIRE(std::find(arr.begin(), arr.end(), 20LL) != arr.end());
    REQUIRE(std::find(arr.begin(), arr.end(), 30LL) != arr.end());
}

TEST_CASE("YeetSet — initWithArray", "[set]") {
    std::vector<int64_t> v = {1, 2, 3, 2, 1};  // duplicates deduped
    auto s = YeetSet<int64_t>::initWithArray(v);

    REQUIRE(s.get_count() == 3);
    REQUIRE(s.contains(1));
    REQUIRE(s.contains(2));
    REQUIRE(s.contains(3));
}

TEST_CASE("YeetSet — works with string type", "[set]") {
    YeetSet<std::string> s;
    s.add("foo"); s.add("bar"); s.add("foo");

    REQUIRE(s.get_count() == 2);
    REQUIRE(s.contains("foo"));
    REQUIRE(s.contains("bar"));
    REQUIRE_FALSE(s.contains("baz"));
}

TEST_CASE("YeetSet — operations do not mutate original sets", "[set]") {
    YeetSet<int64_t> a, b;
    a.add(1); a.add(2);
    b.add(2); b.add(3);

    auto u = a.union_op(b);
    auto i = a.intersection(b);
    auto d = a.difference(b);

    // originals unchanged
    REQUIRE(a.get_count() == 2);
    REQUIRE(b.get_count() == 2);
    (void)u; (void)i; (void)d;
}
