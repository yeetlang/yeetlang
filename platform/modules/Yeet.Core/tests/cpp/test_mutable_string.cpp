// test_mutable_string.cpp — C++ unit tests for MutableString
// MutableString is the C++ backing for Yeet's mutable string type.
// It is shared_ptr-based; always construct via init() or initWithString().
// All methods are inline in yeet_core.h.

#include <catch2/catch_all.hpp>
#include "yeet_core.h"

using namespace ::Yeet::Core;

TEST_CASE("MutableString — init() produces empty string", "[mutable_string]") {
    auto ms = MutableString::init();
    REQUIRE(ms->get_isEmpty());
    REQUIRE(ms->get_length() == 0);
    REQUIRE(ms->toString() == "");
}

TEST_CASE("MutableString — initWithString seeds content", "[mutable_string]") {
    auto ms = MutableString::initWithString("hello");
    REQUIRE(ms->get_length() == 5);
    REQUIRE_FALSE(ms->get_isEmpty());
    REQUIRE(ms->toString() == "hello");
}

TEST_CASE("MutableString — append(string)", "[mutable_string]") {
    auto ms = MutableString::init();
    ms->append(std::string("foo"));
    ms->append(std::string("bar"));
    REQUIRE(ms->toString() == "foobar");
    REQUIRE(ms->get_length() == 6);
}

TEST_CASE("MutableString — append(int64_t)", "[mutable_string]") {
    auto ms = MutableString::init();
    ms->append(std::string("count="));
    ms->append((int64_t)42);
    REQUIRE(ms->toString() == "count=42");
}

TEST_CASE("MutableString — append(double)", "[mutable_string]") {
    auto ms = MutableString::init();
    ms->append((double)3.14);
    std::string result = ms->toString();
    REQUIRE(result.find("3.14") != std::string::npos);
}

TEST_CASE("MutableString — append(bool)", "[mutable_string]") {
    auto ms = MutableString::init();
    ms->append(true);
    ms->append(std::string("/"));
    ms->append(false);
    REQUIRE(ms->toString() == "true/false");
}

TEST_CASE("MutableString — appendLine appends string and newline", "[mutable_string]") {
    auto ms = MutableString::init();
    ms->appendLine(std::string("line1"));
    ms->appendLine(std::string("line2"));
    REQUIRE(ms->toString() == "line1\nline2\n");
}

TEST_CASE("MutableString — appendAll appends all strings without separators", "[mutable_string]") {
    auto ms = MutableString::init();
    ms->appendAll({"a", "b", "c"});
    REQUIRE(ms->toString() == "abc");
}

TEST_CASE("MutableString — appendLines appends each string with newline", "[mutable_string]") {
    auto ms = MutableString::init();
    ms->appendLines({"x", "y"});
    REQUIRE(ms->toString() == "x\ny\n");
}

TEST_CASE("MutableString — prepend inserts at the front", "[mutable_string]") {
    auto ms = MutableString::initWithString("world");
    ms->prepend(std::string("hello "));
    REQUIRE(ms->toString() == "hello world");
}

TEST_CASE("MutableString — setTo replaces all content", "[mutable_string]") {
    auto ms = MutableString::initWithString("old");
    ms->setTo(std::string("new content"));
    REQUIRE(ms->toString() == "new content");
    REQUIRE(ms->get_length() == 11);
}

TEST_CASE("MutableString — insert at position", "[mutable_string]") {
    auto ms = MutableString::initWithString("helo");
    ms->insert(std::string("l"), 3);
    REQUIRE(ms->toString() == "hello");
}

TEST_CASE("MutableString — insert at start", "[mutable_string]") {
    auto ms = MutableString::initWithString("world");
    ms->insert(std::string("hello "), 0);
    REQUIRE(ms->toString() == "hello world");
}

TEST_CASE("MutableString — deleteFrom removes sub-range", "[mutable_string]") {
    auto ms = MutableString::initWithString("hello world");
    ms->deleteFrom(5, 6);  // remove " world"
    REQUIRE(ms->toString() == "hello");
}

TEST_CASE("MutableString — deleteFrom with length 0 is a no-op", "[mutable_string]") {
    auto ms = MutableString::initWithString("hello");
    ms->deleteFrom(2, 0);
    REQUIRE(ms->toString() == "hello");
}

TEST_CASE("MutableString — clear produces empty string", "[mutable_string]") {
    auto ms = MutableString::initWithString("content");
    ms->clear();
    REQUIRE(ms->get_isEmpty());
    REQUIRE(ms->toString() == "");
}

TEST_CASE("MutableString — get_length tracks mutations", "[mutable_string]") {
    auto ms = MutableString::init();
    REQUIRE(ms->get_length() == 0);
    ms->append(std::string("abc"));
    REQUIRE(ms->get_length() == 3);
    ms->append(std::string("de"));
    REQUIRE(ms->get_length() == 5);
    ms->clear();
    REQUIRE(ms->get_length() == 0);
}

TEST_CASE("MutableString — building a string through multiple operations", "[mutable_string]") {
    auto ms = MutableString::init();
    ms->append(std::string("The answer is "));
    ms->append((int64_t)42);
    ms->append(std::string(", which is "));
    ms->append(true);
    REQUIRE(ms->toString() == "The answer is 42, which is true");
}
