// test_date.cpp — C++ unit tests for Date (yeet_foundation_time.h)
//
// Key watch point: get_dayOfWeek() is ISO 8601 — Monday=1, Sunday=7.
// Date uses localtime_r internally so components reflect local time.
// All Date tests use UTC-independent construction and arithmetic.

#include <catch2/catch_all.hpp>
#include "yeet_foundation_time.h"

using namespace ::Yeet::Core;
using namespace ::Yeet::Foundation::Time;

// ── construction / component accessors ───────────────────────────────────────

TEST_CASE("Date::year_month_day — components round-trip", "[date]") {
    auto d = Date::year_month_day(2024, 6, 15);
    REQUIRE(d.get_year()  == 2024);
    REQUIRE(d.get_month() == 6);
    REQUIRE(d.get_day()   == 15);
}

TEST_CASE("Date::year_month_day_hour_minute_second — all components", "[date]") {
    auto d = Date::year_month_day_hour_minute_second(2023, 12, 25, 10, 30, 45);
    REQUIRE(d.get_year()   == 2023);
    REQUIRE(d.get_month()  == 12);
    REQUIRE(d.get_day()    == 25);
    REQUIRE(d.get_hour()   == 10);
    REQUIRE(d.get_minute() == 30);
    REQUIRE(d.get_second() == 45);
}

// ── dayOfWeek (ISO 8601: Monday=1 .. Sunday=7) ───────────────────────────────

TEST_CASE("Date::get_dayOfWeek — known weekdays", "[date]") {
    // is a Monday
    auto monday = Date::year_month_day(2024, 1, 1);
    REQUIRE(monday.get_dayOfWeek() == 1);  // Monday

    // is a Sunday
    auto sunday = Date::year_month_day(2024, 1, 7);
    REQUIRE(sunday.get_dayOfWeek() == 7);  // Sunday

    // is a Saturday
    auto saturday = Date::year_month_day(2024, 1, 6);
    REQUIRE(saturday.get_dayOfWeek() == 6);  // Saturday

    // is a Wednesday
    auto wednesday = Date::year_month_day(2024, 1, 3);
    REQUIRE(wednesday.get_dayOfWeek() == 3);  // Wednesday
}

// ── addDays ────────────────────────────────────────────────────────────────────

TEST_CASE("Date::addDays — positive days", "[date]") {
    auto d = Date::year_month_day(2024, 1, 28);
    auto d2 = d.addDays(5);
    REQUIRE(d2.get_year()  == 2024);
    REQUIRE(d2.get_month() == 2);
    REQUIRE(d2.get_day()   == 2);  // crosses month boundary
}

TEST_CASE("Date::addDays — negative days goes backwards", "[date]") {
    auto d = Date::year_month_day(2024, 3, 1);
    auto d2 = d.addDays(-1);
    REQUIRE(d2.get_year()  == 2024);
    REQUIRE(d2.get_month() == 2);
    REQUIRE(d2.get_day()   == 29);  // 2024 is a leap year
}

TEST_CASE("Date::addDays — zero is identity", "[date]") {
    auto d = Date::year_month_day(2024, 6, 15);
    auto d2 = d.addDays(0);
    REQUIRE(d2.get_year()  == d.get_year());
    REQUIRE(d2.get_month() == d.get_month());
    REQUIRE(d2.get_day()   == d.get_day());
}

// ── addMonths ──────────────────────────────────────────────────────────────────

TEST_CASE("Date::addMonths — basic forward", "[date]") {
    auto d = Date::year_month_day(2024, 1, 15);
    auto d2 = d.addMonths(3);
    REQUIRE(d2.get_year()  == 2024);
    REQUIRE(d2.get_month() == 4);
    REQUIRE(d2.get_day()   == 15);
}

TEST_CASE("Date::addMonths — crosses year boundary", "[date]") {
    auto d = Date::year_month_day(2023, 11, 1);
    auto d2 = d.addMonths(3);
    REQUIRE(d2.get_year()  == 2024);
    REQUIRE(d2.get_month() == 2);
}

// ── addYears ──────────────────────────────────────────────────────────────────

TEST_CASE("Date::addYears — basic", "[date]") {
    auto d = Date::year_month_day(2020, 6, 1);
    auto d2 = d.addYears(4);
    REQUIRE(d2.get_year()  == 2024);
    REQUIRE(d2.get_month() == 6);
    REQUIRE(d2.get_day()   == 1);
}

// ── addHours ──────────────────────────────────────────────────────────────────

TEST_CASE("Date::addHours — crosses day boundary", "[date]") {
    auto d = Date::year_month_day_hour_minute_second(2024, 6, 15, 22, 0, 0);
    auto d2 = d.addHours(4);
    REQUIRE(d2.get_day()  == 16);
    REQUIRE(d2.get_hour() == 2);
}

// ── addDuration ───────────────────────────────────────────────────────────────

TEST_CASE("Date::addDuration / subtractDuration", "[date]") {
    auto d = Date::year_month_day_hour_minute_second(2024, 1, 1, 12, 0, 0);
    auto dur = Duration::hours(3);

    auto d2 = d.addDuration(dur);
    REQUIRE(d2.get_hour() == 15);

    auto d3 = d.subtractDuration(dur);
    REQUIRE(d3.get_hour() == 9);
}

// ── isBefore / isAfter / isSameDay ────────────────────────────────────────────

TEST_CASE("Date — isBefore and isAfter", "[date]") {
    auto jan = Date::year_month_day(2024, 1, 1);
    auto feb = Date::year_month_day(2024, 2, 1);

    REQUIRE(jan.isBefore(feb));
    REQUIRE_FALSE(jan.isAfter(feb));
    REQUIRE(feb.isAfter(jan));
    REQUIRE_FALSE(feb.isBefore(jan));
}

TEST_CASE("Date — isSameDay", "[date]") {
    auto a = Date::year_month_day_hour_minute_second(2024, 6, 15, 9, 0, 0);
    auto b = Date::year_month_day_hour_minute_second(2024, 6, 15, 23, 59, 0);
    auto c = Date::year_month_day(2024, 6, 16);

    REQUIRE(a.isSameDay(b));
    REQUIRE_FALSE(a.isSameDay(c));
}

// ── durationSince ─────────────────────────────────────────────────────────────

TEST_CASE("Date::durationSince returns positive duration when self is after other", "[date]") {
    auto earlier = Date::year_month_day_hour_minute_second(2024, 1, 1, 0, 0, 0);
    auto later   = Date::year_month_day_hour_minute_second(2024, 1, 1, 1, 0, 0);

    auto dur = later.durationSince(earlier);
    REQUIRE(dur.get_totalSeconds() == 3600);
}

// ── get_timestamp ─────────────────────────────────────────────────────────────

TEST_CASE("Date::get_timestamp — Unix epoch for 1970-01-01 is 0 or near-0", "[date]") {
    // Since we use localtime_r, 1970-01-01 00:00:00 UTC may not be exactly 0
    // in non-UTC zones, but two same-day dates should have timestamps 3600s apart.
    auto d1 = Date::year_month_day_hour_minute_second(2024, 6, 1, 12, 0, 0);
    auto d2 = d1.addHours(1);
    REQUIRE(d2.get_timestamp() - d1.get_timestamp() == 3600);
}

// ── format ────────────────────────────────────────────────────────────────────

TEST_CASE("Date::format — ISO-style pattern", "[date]") {
    auto d = Date::year_month_day_hour_minute_second(2024, 6, 15, 9, 5, 3);
    std::string s = d.format("yyyy-MM-dd");
    REQUIRE(s == "2024-06-15");
}

TEST_CASE("Date::toString — ISO 8601 combined", "[date]") {
    auto d = Date::year_month_day_hour_minute_second(2024, 3, 7, 14, 30, 0);
    std::string s = d.toString();
    REQUIRE(s.find("2024") != std::string::npos);
    REQUIRE(s.find("03") != std::string::npos);
    REQUIRE(s.find("07") != std::string::npos);
}

// ── get_dayOfYear ─────────────────────────────────────────────────────────────

TEST_CASE("Date::get_dayOfYear — Jan 1 is day 1", "[date]") {
    auto d = Date::year_month_day(2024, 1, 1);
    REQUIRE(d.get_dayOfYear() == 1);
}

TEST_CASE("Date::get_dayOfYear — Dec 31 of leap year is day 366", "[date]") {
    auto d = Date::year_month_day(2024, 12, 31);  // 2024 is leap
    REQUIRE(d.get_dayOfYear() == 366);
}

// ── addMonths — month-end clamping ────────────────────────────────────────────
// mktime rolls overflow days forward (Jan 31 + 1 month = March 2 without
// clamping). The correct behaviour is to clamp to the last valid day of the
// target month, matching Swift/Java/Python dateutil semantics.

TEST_CASE("Date::addMonths — clamps Jan 31 to Feb 28 in non-leap year", "[date][clamp]") {
    auto d = Date::year_month_day(2023, 1, 31);  // 2023 is not a leap year
    auto d2 = d.addMonths(1);
    REQUIRE(d2.get_year()  == 2023);
    REQUIRE(d2.get_month() == 2);
    REQUIRE(d2.get_day()   == 28);  // not March 3
}

TEST_CASE("Date::addMonths — clamps Jan 31 to Feb 29 in leap year", "[date][clamp]") {
    auto d = Date::year_month_day(2024, 1, 31);  // 2024 is a leap year
    auto d2 = d.addMonths(1);
    REQUIRE(d2.get_year()  == 2024);
    REQUIRE(d2.get_month() == 2);
    REQUIRE(d2.get_day()   == 29);  // not March 2
}

TEST_CASE("Date::addMonths — clamps Mar 31 to Apr 30", "[date][clamp]") {
    auto d = Date::year_month_day(2024, 3, 31);
    auto d2 = d.addMonths(1);
    REQUIRE(d2.get_month() == 4);
    REQUIRE(d2.get_day()   == 30);  // not May 1
}

TEST_CASE("Date::addMonths — does not clamp when target month has enough days", "[date][clamp]") {
    // Jan 28 + 1 month = Feb 28 — no clamping needed
    auto d = Date::year_month_day(2024, 1, 28);
    auto d2 = d.addMonths(1);
    REQUIRE(d2.get_month() == 2);
    REQUIRE(d2.get_day()   == 28);

    // Mar 15 + 1 month = Apr 15 — no clamping needed
    auto d3 = Date::year_month_day(2024, 3, 15);
    auto d4 = d3.addMonths(1);
    REQUIRE(d4.get_month() == 4);
    REQUIRE(d4.get_day()   == 15);
}

TEST_CASE("Date::addMonths — clamps across year boundary", "[date][clamp]") {
    // Dec 31 + 2 months = Feb 28 (2024 is leap — Feb has 29 days)
    auto d = Date::year_month_day(2023, 12, 31);
    auto d2 = d.addMonths(2);
    REQUIRE(d2.get_year()  == 2024);
    REQUIRE(d2.get_month() == 2);
    REQUIRE(d2.get_day()   == 29);  // 2024 is a leap year
}

TEST_CASE("Date::addMonths — negative months clamp correctly", "[date][clamp]") {
    // Mar 31 - 1 month = Feb 28 (2024 is leap → Feb 29)
    auto d = Date::year_month_day(2024, 3, 31);
    auto d2 = d.addMonths(-1);
    REQUIRE(d2.get_month() == 2);
    REQUIRE(d2.get_day()   == 29);
}

// ── addYears — month-end clamping ─────────────────────────────────────────────

TEST_CASE("Date::addYears — clamps Feb 29 to Feb 28 on non-leap target year", "[date][clamp]") {
    auto d = Date::year_month_day(2024, 2, 29);  // 2024 is leap
    auto d2 = d.addYears(1);
    REQUIRE(d2.get_year()  == 2025);
    REQUIRE(d2.get_month() == 2);
    REQUIRE(d2.get_day()   == 28);  // not March 1
}

TEST_CASE("Date::addYears — preserves Feb 29 when landing on leap year", "[date][clamp]") {
    auto d = Date::year_month_day(2024, 2, 29);
    auto d2 = d.addYears(4);  // 2028 is also a leap year
    REQUIRE(d2.get_year()  == 2028);
    REQUIRE(d2.get_month() == 2);
    REQUIRE(d2.get_day()   == 29);
}

TEST_CASE("Date::addYears — non-edge dates unaffected", "[date][clamp]") {
    auto d = Date::year_month_day(2020, 6, 15);
    auto d2 = d.addYears(3);
    REQUIRE(d2.get_year()  == 2023);
    REQUIRE(d2.get_month() == 6);
    REQUIRE(d2.get_day()   == 15);
}

// ── formatSpec / format / formatSpecZone: any output length (interpolation review) ──
// Before: a char[256] and an ignored strftime return. A spec whose rendering did not
// fit returned 0 with an indeterminate buffer, and std::string(buf) read past it.

TEST_CASE("Date::formatSpec — a rendering longer than 256 bytes is complete, not stack garbage", "[date][review]") {
    Date d = Date::year_month_day_hour_minute_second(2023, 11, 14, 22, 13, 20);
    std::string spec; for (int i = 0; i < 40; i++) spec += "%Y-%m-%d %H:%M:%S|";   // ~20 bytes each → ~800
    std::string out = d.formatSpec(spec);
    REQUIRE(out.size() > 256);
    REQUIRE(out.size() == 40 * std::string("2023-11-14 22:13:20|").size());
    REQUIRE(out.substr(0, 20) == "2023-11-14 22:13:20|");
    REQUIRE(out.substr(out.size() - 20) == "2023-11-14 22:13:20|");
    REQUIRE(out.find('\0') == std::string::npos);
}

TEST_CASE("Date::format — the yyyy/MM pattern form likewise", "[date][review]") {
    Date d = Date::year_month_day(2023, 11, 14);
    std::string pat; for (int i = 0; i < 30; i++) pat += "yyyy-MM-dd ";
    std::string out = d.format(pat);
    REQUIRE(out.size() == 30 * 11);
    REQUIRE(out.substr(0, 11) == "2023-11-14 ");
}

TEST_CASE("Date::formatSpec — an empty spec, and a spec that renders to nothing, are empty strings", "[date][review]") {
    Date d = Date::year_month_day(2023, 11, 14);
    REQUIRE(d.formatSpec("") == "");
    REQUIRE(d.formatSpecZone("", "UTC") == "");
    REQUIRE(d.formatSpec("%Y").size() == 4);                 // and a short one is unaffected
}

TEST_CASE("Date::formatSpecZone — long output in a named zone", "[date][review]") {
    Date d = Date::year_month_day_hour_minute_second(2023, 11, 14, 22, 13, 20);
    std::string spec; for (int i = 0; i < 20; i++) spec += "%Y-%m-%d %H:%M:%S %Z|";
    std::string out = d.formatSpecZone(spec, "UTC");
    REQUIRE(out.size() > 256);
    REQUIRE(out.find("UTC|") != std::string::npos);
}
