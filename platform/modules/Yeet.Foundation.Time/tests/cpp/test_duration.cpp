// test_duration.cpp — C++ unit tests for Duration (yeet_foundation_time.h)
//
// Duration is a simple signed-integer seconds counter.
// get_seconds/minutes/hours/days are COMPONENT accessors (not totals).
// get_totalSeconds/totalMinutes etc. are full-value conversions.

#include <catch2/catch_all.hpp>
#include "yeet_foundation_time.h"

using namespace ::Yeet::Core;
using namespace ::Yeet::Foundation::Time;

// ── construction ──────────────────────────────────────────────────────────────

TEST_CASE("Duration — default construction is zero", "[duration]") {
    Duration d;
    REQUIRE(d.get_totalSeconds() == 0);
}

TEST_CASE("Duration::seconds factory", "[duration]") {
    auto d = Duration::seconds(90);
    REQUIRE(d.get_totalSeconds() == 90);
}

TEST_CASE("Duration::minutes factory converts to seconds", "[duration]") {
    auto d = Duration::minutes(2);
    REQUIRE(d.get_totalSeconds() == 120);
}

TEST_CASE("Duration::hours factory", "[duration]") {
    auto d = Duration::hours(3);
    REQUIRE(d.get_totalSeconds() == 10800);
}

TEST_CASE("Duration::days factory", "[duration]") {
    auto d = Duration::days(1);
    REQUIRE(d.get_totalSeconds() == 86400);
}

TEST_CASE("Duration::hours_minutes factory", "[duration]") {
    auto d = Duration::hours_minutes(1, 30);
    REQUIRE(d.get_totalSeconds() == 5400);
}

// ── total accessors ───────────────────────────────────────────────────────────

TEST_CASE("Duration — get_totalMinutes truncates to whole minutes", "[duration]") {
    auto d = Duration::seconds(150);  // 2m 30s
    REQUIRE(d.get_totalMinutes() == 2);
}

TEST_CASE("Duration — get_totalHours truncates to whole hours", "[duration]") {
    auto d = Duration::minutes(90);
    REQUIRE(d.get_totalHours() == 1);
}

TEST_CASE("Duration — get_totalDays truncates to whole days", "[duration]") {
    auto d = Duration::hours(50);
    REQUIRE(d.get_totalDays() == 2);
}

// ── component accessors (not totals) ─────────────────────────────────────────

TEST_CASE("Duration — component accessors for 1h 30m 45s", "[duration]") {
    int64_t secs = 1*3600 + 30*60 + 45;
    Duration d(secs);

    REQUIRE(d.get_hours()   == 1);
    REQUIRE(d.get_minutes() == 30);
    REQUIRE(d.get_seconds() == 45);
    REQUIRE(d.get_days()    == 0);
}

TEST_CASE("Duration — component accessors for 2d 3h 5m 10s", "[duration]") {
    int64_t secs = 2*86400 + 3*3600 + 5*60 + 10;
    Duration d(secs);

    REQUIRE(d.get_days()    == 2);
    REQUIRE(d.get_hours()   == 3);
    REQUIRE(d.get_minutes() == 5);
    REQUIRE(d.get_seconds() == 10);
}

// ── arithmetic ────────────────────────────────────────────────────────────────

TEST_CASE("Duration::add", "[duration]") {
    auto a = Duration::minutes(30);
    auto b = Duration::minutes(45);
    auto c = a.add(b);
    REQUIRE(c.get_totalMinutes() == 75);
    REQUIRE(c.get_totalSeconds() == 4500);
}

TEST_CASE("Duration::subtract", "[duration]") {
    auto a = Duration::hours(2);
    auto b = Duration::minutes(30);
    auto c = a.subtract(b);
    REQUIRE(c.get_totalSeconds() == 5400);
}

TEST_CASE("Duration — negative duration from subtraction", "[duration]") {
    auto a = Duration::minutes(10);
    auto b = Duration::minutes(30);
    auto c = a.subtract(b);
    REQUIRE(c.get_totalSeconds() == -1200);
}

// ── comparisons ───────────────────────────────────────────────────────────────

TEST_CASE("Duration — comparison operators", "[duration]") {
    auto a = Duration::seconds(100);
    auto b = Duration::seconds(200);
    auto c = Duration::seconds(100);

    REQUIRE(a < b);
    REQUIRE(b > a);
    REQUIRE(a == c);
    REQUIRE(a != b);
}

// ── toString ─────────────────────────────────────────────────────────────────

TEST_CASE("Duration::toString — zero seconds", "[duration]") {
    auto d = Duration::seconds(0);
    std::string s = d.toString();
    // Should contain 0h 0m 0s
    REQUIRE(s.find("0h") != std::string::npos);
    REQUIRE(s.find("0m") != std::string::npos);
    REQUIRE(s.find("0s") != std::string::npos);
}

TEST_CASE("Duration::toString — under one day", "[duration]") {
    auto d = Duration::hours_minutes(1, 30);
    std::string s = d.toString();
    REQUIRE(s.find("1h") != std::string::npos);
    REQUIRE(s.find("30m") != std::string::npos);
    // No day component for under-24h durations
    REQUIRE(s.find("d") == std::string::npos);
}

TEST_CASE("Duration::toString — with days", "[duration]") {
    auto d = Duration::days(2);
    std::string s = d.toString();
    REQUIRE(s.find("2d") != std::string::npos);
}

TEST_CASE("Duration::toString — negative duration shows minus prefix", "[duration]") {
    Duration d(-3600);  // -1 hour
    std::string s = d.toString();
    REQUIRE(s[0] == '-');
    REQUIRE(s.find("1h") != std::string::npos);
}
