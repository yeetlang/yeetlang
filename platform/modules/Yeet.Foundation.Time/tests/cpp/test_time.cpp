// test_time.cpp — Date civil-time basics and TIME-2 timezone/DST behaviour.
// Ambient TZ is pinned to UTC so the non-zone getters are deterministic; the
// zone-aware calls save/restore TZ around themselves.

#include <catch2/catch_all.hpp>
#include "yeet_foundation_time.h"
#include <cstdlib>
#include <ctime>

using namespace ::Yeet::Core;
using namespace ::Yeet::Foundation::Time;

namespace { struct TzInit { TzInit() { ::setenv("TZ", "UTC", 1); ::tzset(); } } _tz_init; }

static Date ymd(int y,int mo,int d,int h,int mi,int s) {
    return Date::year_month_day_hour_minute_second(y,mo,d,h,mi,s);   // ambient UTC
}

// ── civil basics (ambient UTC) ──────────────────────────────────────────────
TEST_CASE("Date components round-trip through the getters", "[time]") {
    auto d = ymd(2021, 6, 15, 12, 30, 45);
    REQUIRE(d.get_year() == 2021);
    REQUIRE(d.get_month() == 6);
    REQUIRE(d.get_day() == 15);
    REQUIRE(d.get_hour() == 12);
    REQUIRE(d.get_minute() == 30);
    REQUIRE(d.get_second() == 45);
}

TEST_CASE("Date day-of-week is ISO (1=Mon..7=Sun)", "[time]") {
    REQUIRE(ymd(2021, 6, 15, 0, 0, 0).get_dayOfWeek() == 2);   // a Tuesday
}

TEST_CASE("addMonths clamps to the last valid day", "[time]") {
    auto jan31 = ymd(2021, 1, 31, 0, 0, 0);
    auto feb   = jan31.addMonths(1);
    REQUIRE(feb.get_month() == 2);
    REQUIRE(feb.get_day() == 28);                              // 2021 not a leap year
}

TEST_CASE("addYears clamps Feb 29 to Feb 28", "[time]") {
    auto leap = ymd(2020, 2, 29, 0, 0, 0);
    auto next = leap.addYears(1);
    REQUIRE(next.get_month() == 2);
    REQUIRE(next.get_day() == 28);
}

TEST_CASE("format with the friendly pattern", "[time]") {
    REQUIRE(ymd(2021, 6, 15, 9, 5, 0).format("yyyy-MM-dd HH:mm") == "2021-06-15 09:05");
}

TEST_CASE("parse then format round-trips", "[time]") {
    auto d = Date::parse_format("2021-06-15 09:05:00", "yyyy-MM-dd HH:mm:ss");
    REQUIRE(d.has_value());
    REQUIRE(d->get_year() == 2021);
    REQUIRE(d->get_hour() == 9);
}

TEST_CASE("parse_format — a string that does not match the pattern is nullopt, never 1899 (review)", "[time][review]") {
    REQUIRE_FALSE(Date::parse_format("garbage", "yyyy-MM-dd").has_value());
    REQUIRE_FALSE(Date::parse_format("", "yyyy-MM-dd").has_value());
    REQUIRE_FALSE(Date::parse_format("2021-06-15 tail", "yyyy-MM-dd").has_value());   // trailing text
    REQUIRE(Date::parse_format("2021-06-15", "yyyy-MM-dd").has_value());
}

// ── TIME-2: timezones & DST ─────────────────────────────────────────────────
TEST_CASE("formatSpecZone renders a UTC instant in IANA zones", "[time][tz]") {
    auto summer = ymd(2021, 6, 15, 12, 0, 0);                  // 12:00 UTC
    REQUIRE(summer.formatSpecZone("%Y-%m-%d %H:%M:%S", "America/New_York") == "2021-06-15 08:00:00"); // EDT
    REQUIRE(summer.formatSpecZone("%H:%M", "Asia/Tokyo")    == "21:00");                              // +0900
    REQUIRE(summer.formatSpecZone("%H:%M", "Europe/London") == "13:00");                              // BST

    auto winter = ymd(2021, 1, 15, 12, 0, 0);
    REQUIRE(winter.formatSpecZone("%H:%M", "America/New_York") == "07:00");                           // EST
}

TEST_CASE("formatSpecZone emits the correct UTC offset", "[time][tz]") {
    auto d = ymd(2021, 6, 15, 12, 0, 0);
    REQUIRE(d.formatSpecZone("%z", "America/New_York") == "-0400");
    REQUIRE(d.formatSpecZone("%z", "Asia/Tokyo")       == "+0900");
    REQUIRE(d.formatSpecZone("%z", "UTC")              == "+0000");
}

TEST_CASE("DST spring-forward boundary is honoured", "[time][tz]") {
    // US Eastern jumps 02:00 EST -> 03:00 EDT at 07:00 UTC.
    REQUIRE(ymd(2021, 3, 14,  6, 59, 0).formatSpecZone("%H:%M", "America/New_York") == "01:59"); // EST
    REQUIRE(ymd(2021, 3, 14,  7,  0, 0).formatSpecZone("%H:%M", "America/New_York") == "03:00"); // EDT
}

TEST_CASE("constructing a wall-clock time in a zone yields the right UTC instant", "[time][tz]") {
    // 08:00 in New York (EDT) == 12:00 UTC.
    auto d = Date::ymdhmsZone(2021, 6, 15, 8, 0, 0, "America/New_York");
    REQUIRE(d.formatSpecZone("%Y-%m-%d %H:%M:%S", "UTC") == "2021-06-15 12:00:00");
}

TEST_CASE("parsing a wall-clock time in a zone yields the right UTC instant", "[time][tz]") {
    auto d = Date::parseFormatZone("2021-06-15 08:00:00", "%Y-%m-%d %H:%M:%S", "America/New_York");
    REQUIRE(d.has_value());
    REQUIRE(d->formatSpecZone("%H:%M", "UTC") == "12:00");
}

TEST_CASE("parseFormatZone — no match or trailing text is nullopt (review)", "[time][tz][review]") {
    REQUIRE_FALSE(Date::parseFormatZone("nope", "%Y-%m-%d", "UTC").has_value());
    REQUIRE_FALSE(Date::parseFormatZone("2021-06-15 08:00:00 x", "%Y-%m-%d %H:%M:%S", "UTC").has_value());
}

TEST_CASE("a zone must be a file under the tz database: filename forms and unknown names throw (review)", "[time][tz][review]") {
    auto d = ymd(2021, 6, 15, 12, 0, 0);
    REQUIRE(d.formatSpecZone("%H:%M", "Asia/Tokyo") == "21:00");
    REQUIRE(d.formatSpecZone("%H:%M", "EST5EDT") == "08:00");                 // a POSIX-named file in the database
    for (const char* z : {":/etc/passwd", "/etc/passwd", "../../etc/passwd", "America/../../etc/passwd",
                          "Mars/Olympus", "", "America//New_York", "./UTC"}) {
        INFO(z);
        REQUIRE_THROWS_AS(d.formatSpecZone("%H:%M", z), ::Yeet::Core::Exception);
        REQUIRE_THROWS_AS(Date::parseFormatZone("2021-06-15 08:00:00", "%Y-%m-%d %H:%M:%S", z), ::Yeet::Core::Exception);
    }
}
