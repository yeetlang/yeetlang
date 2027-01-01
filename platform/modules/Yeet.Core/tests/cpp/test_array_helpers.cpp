// test_array_helpers.cpp — C++ unit tests for yeet_array_* free functions.
// All are inline templates in yeet_core.h — no link step needed.
//
// These functions underpin every Array method in a Yeet program.

#include <catch2/catch_all.hpp>
#include "yeet_core.h"

using namespace ::Yeet::Core;

// ── yeet_array_at (bounds-checked access) ─────────────────────────────────────

TEST_CASE("yeet_array_at — valid index returns element", "[array]") {
    std::vector<int64_t> v = {10, 20, 30};
    REQUIRE(yeet_array_at(v, 0, __FILE__, __LINE__) == 10);
    REQUIRE(yeet_array_at(v, 2, __FILE__, __LINE__) == 30);
}

TEST_CASE("yeet_array_at — negative index throws", "[array]") {
    std::vector<int64_t> v = {1, 2, 3};
    REQUIRE_THROWS_AS(yeet_array_at(v, -1, __FILE__, __LINE__), IndexOutOfBoundsException);
}

TEST_CASE("yeet_array_at — past-end index throws", "[array]") {
    std::vector<int64_t> v = {1, 2, 3};
    REQUIRE_THROWS_AS(yeet_array_at(v, 3, __FILE__, __LINE__), IndexOutOfBoundsException);
}

TEST_CASE("yeet_array_at — empty vector throws for any index", "[array]") {
    std::vector<int64_t> v;
    REQUIRE_THROWS_AS(yeet_array_at(v, 0, __FILE__, __LINE__), IndexOutOfBoundsException);
}

// ── yeet_array_sorted ─────────────────────────────────────────────────────────

TEST_CASE("yeet_array_sorted — integers", "[array]") {
    std::vector<int64_t> v = {5, 3, 1, 4, 2};
    auto sorted = yeet_array_sorted(v);
    REQUIRE(sorted == std::vector<int64_t>({1, 2, 3, 4, 5}));
    // original unchanged
    REQUIRE(v[0] == 5);
}

TEST_CASE("yeet_array_sorted — strings", "[array]") {
    std::vector<std::string> v = {"banana", "apple", "cherry"};
    auto sorted = yeet_array_sorted(v);
    REQUIRE(sorted[0] == "apple");
    REQUIRE(sorted[1] == "banana");
    REQUIRE(sorted[2] == "cherry");
}

TEST_CASE("yeet_array_sorted — empty and single-element", "[array]") {
    std::vector<int64_t> empty;
    REQUIRE(yeet_array_sorted(empty).empty());

    std::vector<int64_t> one = {42};
    REQUIRE(yeet_array_sorted(one) == std::vector<int64_t>({42}));
}

// ── yeet_array_reversed ───────────────────────────────────────────────────────

TEST_CASE("yeet_array_reversed — basic reversal", "[array]") {
    std::vector<int64_t> v = {1, 2, 3, 4, 5};
    auto rev = yeet_array_reversed(v);
    REQUIRE(rev == std::vector<int64_t>({5, 4, 3, 2, 1}));
    REQUIRE(v[0] == 1);  // original unchanged
}

TEST_CASE("yeet_array_reversed — single element is identity", "[array]") {
    std::vector<int64_t> v = {99};
    REQUIRE(yeet_array_reversed(v) == std::vector<int64_t>({99}));
}

TEST_CASE("yeet_array_reversed — empty stays empty", "[array]") {
    std::vector<int64_t> v;
    REQUIRE(yeet_array_reversed(v).empty());
}

// ── yeet_array_contains ───────────────────────────────────────────────────────

TEST_CASE("yeet_array_contains", "[array]") {
    std::vector<int64_t> v = {1, 2, 3};
    REQUIRE(yeet_array_contains(v, (int64_t)2));
    REQUIRE_FALSE(yeet_array_contains(v, (int64_t)99));
}

TEST_CASE("yeet_array_contains — empty vector always false", "[array]") {
    std::vector<std::string> v;
    REQUIRE_FALSE(yeet_array_contains(v, std::string("x")));
}

// ── yeet_array_indexOf ────────────────────────────────────────────────────────

TEST_CASE("yeet_array_indexOf — found returns first index", "[array]") {
    std::vector<int64_t> v = {10, 20, 30, 20};
    REQUIRE(yeet_array_indexOf(v, (int64_t)20) == 1);  // first occurrence
    REQUIRE(yeet_array_indexOf(v, (int64_t)10) == 0);
    REQUIRE(yeet_array_indexOf(v, (int64_t)30) == 2);
}

TEST_CASE("yeet_array_indexOf — not found returns -1", "[array]") {
    std::vector<int64_t> v = {1, 2, 3};
    REQUIRE(yeet_array_indexOf(v, (int64_t)99) == -1);
}

// ── yeet_array_equals ─────────────────────────────────────────────────────────

TEST_CASE("yeet_array_equals — equal vectors", "[array]") {
    std::vector<int64_t> a = {1, 2, 3};
    std::vector<int64_t> b = {1, 2, 3};
    REQUIRE(yeet_array_equals(a, b));
}

TEST_CASE("yeet_array_equals — different content", "[array]") {
    std::vector<int64_t> a = {1, 2, 3};
    std::vector<int64_t> b = {1, 2, 4};
    REQUIRE_FALSE(yeet_array_equals(a, b));
}

TEST_CASE("yeet_array_equals — different sizes", "[array]") {
    std::vector<int64_t> a = {1, 2};
    std::vector<int64_t> b = {1, 2, 3};
    REQUIRE_FALSE(yeet_array_equals(a, b));
}

TEST_CASE("yeet_array_equals — both empty", "[array]") {
    std::vector<int64_t> a, b;
    REQUIRE(yeet_array_equals(a, b));
}

// ── yeet_array_slice_length ───────────────────────────────────────────────────

TEST_CASE("yeet_array_slice_length — basic slice", "[array]") {
    std::vector<int64_t> v = {0, 1, 2, 3, 4};
    auto s = yeet_array_slice_length(v, 1, 3);
    REQUIRE(s == std::vector<int64_t>({1, 2, 3}));
}

TEST_CASE("yeet_array_slice_length — from start", "[array]") {
    std::vector<int64_t> v = {10, 20, 30};
    auto s = yeet_array_slice_length(v, 0, 2);
    REQUIRE(s == std::vector<int64_t>({10, 20}));
}

TEST_CASE("yeet_array_slice_length — zero length gives empty", "[array]") {
    std::vector<int64_t> v = {1, 2, 3};
    auto s = yeet_array_slice_length(v, 1, 0);
    REQUIRE(s.empty());
}

// ── yeet_array_sliceFrom_to ───────────────────────────────────────────────────

TEST_CASE("yeet_array_sliceFrom_to — half-open range start..end", "[array]") {
    std::vector<int64_t> v = {0, 1, 2, 3, 4};
    auto s = yeet_array_sliceFrom_to(v, 2, 4);
    REQUIRE(s == std::vector<int64_t>({2, 3}));
}

TEST_CASE("yeet_array_sliceFrom_to — full range", "[array]") {
    std::vector<int64_t> v = {1, 2, 3};
    auto s = yeet_array_sliceFrom_to(v, 0, 3);
    REQUIRE(s == std::vector<int64_t>({1, 2, 3}));
}

// ── yeet_array_join ───────────────────────────────────────────────────────────

TEST_CASE("yeet_array_join — string array", "[array]") {
    std::vector<std::string> v = {"a", "b", "c"};
    REQUIRE(yeet_array_join(v, ",") == "a,b,c");
    REQUIRE(yeet_array_join(v, "") == "abc");
    REQUIRE(yeet_array_join(v, " | ") == "a | b | c");
}

TEST_CASE("yeet_array_join — single element no separator", "[array]") {
    std::vector<std::string> v = {"only"};
    REQUIRE(yeet_array_join(v, ",") == "only");
}

TEST_CASE("yeet_array_join — empty array produces empty string", "[array]") {
    std::vector<std::string> v;
    REQUIRE(yeet_array_join(v, ",") == "");
}

TEST_CASE("yeet_array_join — int64_t array via template overload", "[array]") {
    std::vector<int64_t> v = {1, 2, 3};
    REQUIRE(yeet_array_join(v, "-") == "1-2-3");
}
