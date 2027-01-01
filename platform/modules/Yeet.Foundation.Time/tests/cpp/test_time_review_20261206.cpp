// Review of Yeet.Foundation.Time (M-1 … M-4). Each test failed before its fix.
#include <catch2/catch_all.hpp>
#include "yeet_foundation_time.h"
#include <atomic>
#include <cstdlib>
#include <thread>

using namespace ::Yeet::Foundation::Time;
using ::Yeet::Core::Exception;

static std::string show(const Date& d) { return d.format("yyyy-MM-dd HH:mm:ss"); }

// ── M-1 ─────────────────────────────────────────────────────────────────────────────────
TEST_CASE("M-1: dates outside 1677-2262 are themselves", "[time][review]") {
    for (int64_t y : { 1, 1600, 1677, 1900, 2262, 2263, 2300, 9999 }) {
        Date d = Date::year_month_day(y, 6, 15);
        INFO(y);
        REQUIRE(d.get_year() == y);                 // year 2300 read back as 1715, 9999 as 1815
        REQUIRE(d.get_month() == 6);
        REQUIRE(d.get_day() == 15);
    }
    REQUIRE(Date::year_month_day(2024, 1, 1).addDays(200000).get_year() == 2571);    // was 1987
    REQUIRE(Date::year_month_day(2024, 1, 1).addYears(300).get_year() == 2324);      // was 1739
    Date far = Date::year_month_day(9999, 12, 31), near = Date::year_month_day(2024, 1, 1);
    REQUIRE(far.isAfter(near));
    REQUIRE(far.durationSince(near).get_totalDays() > 2900000);
    REQUIRE_THROWS_AS(far.addDays(400), Exception);                                    // past year 9999
    REQUIRE_THROWS_AS(near.addDays(INT64_MAX), Exception);
    REQUIRE_THROWS_AS(near.addSeconds(INT64_MAX), Exception);
}

// ── M-2 ─────────────────────────────────────────────────────────────────────────────────
TEST_CASE("M-2: a zone conversion does not change what another thread reads", "[time][review]") {
    const Date fixed = Date::_at(1718452800);                 // 12:00:00 UTC
    const int64_t localHour = fixed.get_hour();
    std::atomic<bool> stop{false}; std::atomic<long> wrong{0}, total{0};
    std::thread other([&] { while (!stop) { if (fixed.get_hour() != localHour) ++wrong; ++total; } });
    for (int i = 0; i < 20000; ++i) {
        REQUIRE(fixed.formatSpecZone("%H:%M %Z %z", "Asia/Tokyo") == "21:00 JST +0900");
        (void)Date::ymdhmsZone(2024, 6, 15, 8, 0, 0, "America/New_York");
    }
    stop = true; other.join();
    REQUIRE(total > 0);
    REQUIRE(wrong == 0);                                       // about one read in seven was in the other zone
    const char* tz = ::getenv("TZ");                           // and the process's TZ is as it was
    REQUIRE((tz == nullptr || std::string(tz) != "Asia/Tokyo"));
}
TEST_CASE("M-2: zone conversions give the same answers as before", "[time][review]") {
    REQUIRE(Date::ymdhmsZone(2024, 6, 15, 8, 0, 0, "America/New_York").get_timestamp() == 1718452800);   // EDT, UTC-4
    REQUIRE(Date::ymdhmsZone(2024, 1, 15, 7, 0, 0, "America/New_York").get_timestamp() == 1705320000);   // EST, UTC-5
    REQUIRE(Date::ymdhmsZone(2024, 6, 15, 12, 0, 0, "UTC").get_timestamp() == 1718452800);
    REQUIRE(Date::_at(1705320000).formatSpecZone("%Y-%m-%d %H:%M:%S %Z", "America/New_York") == "2024-01-15 07:00:00 EST");
    REQUIRE(Date::_at(1718452800).formatSpecZone("%H %Z", "Europe/London") == "13 BST");
    auto p = Date::parseFormatZone("2024-06-15 21:00:00", "%Y-%m-%d %H:%M:%S", "Asia/Tokyo");
    REQUIRE(p.has_value());
    REQUIRE(p->get_timestamp() == 1718452800);
    REQUIRE_FALSE(Date::parseFormatZone("2024-02-30 00:00:00", "%Y-%m-%d %H:%M:%S", "UTC").has_value());
    REQUIRE_FALSE(Date::parseFormatZone("2024-06-15 21:00:00 x", "%Y-%m-%d %H:%M:%S", "UTC").has_value());
    REQUIRE_THROWS_AS(Date::_at(0).formatSpecZone("%H", "Not/AZone"), Exception);
    REQUIRE_THROWS_AS(Date::_at(0).formatSpecZone("%H", "../../etc/passwd"), Exception);
    // clocks going back: 01:30 happens twice in New York; the first is EDT
    REQUIRE(Date::ymdhmsZone(2024, 11, 3, 1, 30, 0, "America/New_York").get_timestamp() == 1730611800);
}

// ── M-3 ─────────────────────────────────────────────────────────────────────────────────
TEST_CASE("M-3: components that name no date raise; strings that name no date are nil", "[time][review]") {
    REQUIRE_THROWS_AS(Date::year_month_day(2024, 2, 30), Exception);                   // was March 1
    REQUIRE_THROWS_AS(Date::year_month_day(2023, 2, 29), Exception);
    REQUIRE_THROWS_AS(Date::year_month_day(2024, 13, 1), Exception);                   // was January 2025
    REQUIRE_THROWS_AS(Date::year_month_day(2024, 0, 1), Exception);
    REQUIRE_THROWS_AS(Date::year_month_day(2024, 4, 31), Exception);
    REQUIRE_THROWS_AS(Date::year_month_day(2024, 1, 0), Exception);
    REQUIRE_THROWS_AS(Date::year_month_day_hour_minute_second(2024, 1, 1, 24, 0, 0), Exception);
    REQUIRE_THROWS_AS(Date::year_month_day_hour_minute_second(2024, 1, 1, 0, 60, 0), Exception);
    REQUIRE_THROWS_AS(Date::year_month_day_hour_minute_second(2024, 1, 1, 0, 0, -1), Exception);
    REQUIRE_THROWS_AS(Date::year_month_day(4294969320LL, 6, 15), Exception);           // was 2024 (low 32 bits)
    REQUIRE_THROWS_AS(Date::year_month_day(0, 1, 1), Exception);
    REQUIRE_THROWS_AS(Date::ymdhmsZone(2024, 2, 30, 0, 0, 0, "UTC"), Exception);
    REQUIRE_NOTHROW(Date::year_month_day(2024, 2, 29));
    REQUIRE_FALSE(Date::parse_format("2024-02-30", "yyyy-MM-dd").has_value());         // was March 1
    REQUIRE_FALSE(Date::parse_format("2023-02-29", "yyyy-MM-dd").has_value());
    REQUIRE_FALSE(Date::parse_format("2024-04-31", "yyyy-MM-dd").has_value());
    auto ok = Date::parse_format("2024-02-29 13:45:10", "yyyy-MM-dd HH:mm:ss");
    REQUIRE(ok.has_value());
    REQUIRE(show(*ok) == "2024-02-29 13:45:10");
}

// ── M-4 ─────────────────────────────────────────────────────────────────────────────────
TEST_CASE("M-4: counts that do not fit raise instead of wrapping", "[time][review]") {
    REQUIRE_THROWS_AS(Duration::days(200000000000000LL), Exception);                   // was a negative duration
    REQUIRE_THROWS_AS(Duration::hours(INT64_MAX), Exception);
    REQUIRE_THROWS_AS(Duration::minutes(INT64_MIN), Exception);
    REQUIRE_THROWS_AS(Duration::seconds(INT64_MAX).add(Duration::seconds(1)), Exception);
    REQUIRE_THROWS_AS(Duration::seconds(INT64_MIN).subtract(Duration::seconds(1)), Exception);
    REQUIRE(Duration::days(2).get_totalSeconds() == 172800);
    REQUIRE(Duration::hours_minutes(1, 30).get_totalMinutes() == 90);
    Date d = Date::year_month_day(2024, 1, 31);
    REQUIRE_THROWS_AS(d.addMonths(4294967297LL), Exception);                           // was 1 month
    REQUIRE_THROWS_AS(d.addYears(INT64_MAX), Exception);
    REQUIRE(show(d.addMonths(1)) == "2024-02-29 00:00:00");
    REQUIRE(show(d.addMonths(-2)) == "2023-11-30 00:00:00");
    REQUIRE(show(d.addMonths(13)) == "2025-02-28 00:00:00");
    REQUIRE(show(Date::year_month_day(2024, 2, 29).addYears(1)) == "2025-02-28 00:00:00");
    REQUIRE(show(Date::year_month_day(2024, 2, 29).addYears(-4)) == "2020-02-29 00:00:00");
}


// ══ Second pass (N-1, N-2) ══════════════════════════════════════════════════════════════
TEST_CASE("N-1: yyyy is four digits", "[time][review]") {
    REQUIRE(Date::year_month_day(5, 3, 9).format("yyyy-MM-dd") == "0005-03-09");       // was "5-03-09"
    REQUIRE(Date::year_month_day(987, 12, 31).toString() == "0987-12-31T00:00:00");
    REQUIRE(Date::year_month_day(2024, 3, 9).format("yyyy-MM-dd") == "2024-03-09");
    auto back = Date::parse_format("0005-03-09", "yyyy-MM-dd");
    REQUIRE(back.has_value());
    REQUIRE(back->get_year() == 5);
}
TEST_CASE("N-2: addDays: keeps the wall-clock time across a daylight-saving change", "[time][review]") {
    // In New York the clocks go forward and back.
    Date noon = Date::ymdhmsZone(2024, 3, 9, 12, 0, 0, "America/New_York");
    const char* old = ::getenv("TZ"); std::string saved = old ? old : "";
    ::setenv("TZ", "America/New_York", 1); ::tzset();
    Date next = noon.addDays(1), prev = Date::year_month_day_hour_minute_second(2024, 11, 3, 12, 0, 0).addDays(-1);
    std::string a = show(next), b = show(prev), c = show(noon.addDays(30)), d = show(noon.addHours(24));
    if (old) ::setenv("TZ", saved.c_str(), 1); else ::unsetenv("TZ");
    ::tzset();
    REQUIRE(a == "2024-03-10 12:00:00");                           // was 13:00
    REQUIRE(b == "2024-11-02 12:00:00");
    REQUIRE(c == "2024-04-08 12:00:00");
    REQUIRE(d == "2024-03-10 13:00:00");                           // addHours: is elapsed time, unchanged
    REQUIRE_THROWS_AS(noon.addDays(INT64_MAX), Exception);
}

// ── : Date had `timestamp` but no way back ───────────────
TEST_CASE("handoff: fromTimestamp: is the inverse of timestamp", "[time][handoff]") {
    CHECK(Date::fromTimestamp(0).formatSpecZone("%Y-%m-%d %H:%M:%S", "UTC") == "1970-01-01 00:00:00");
    // the HTTP date the handoff needed: Sun, 06 Nov 1994 08:49:37 GMT (RFC 9110's example)
    CHECK(Date::fromTimestamp(784111777).formatSpecZone("%a, %d %b %Y %H:%M:%S GMT", "UTC") == "Sun, 06 Nov 1994 08:49:37 GMT");
    for (int64_t t : { (int64_t)-62135596800LL, (int64_t)-1, (int64_t)0, (int64_t)1765000000LL, (int64_t)253402300799LL })
        CHECK(Date::fromTimestamp(t).get_timestamp() == t);
    Date now = Date::now();
    CHECK(Date::fromTimestamp(now.get_timestamp()).get_timestamp() == now.get_timestamp());
    CHECK_THROWS_AS(Date::fromTimestamp(INT64_MAX), Exception);               // outside years 1..9999
    CHECK_THROWS_AS(Date::fromTimestamp(INT64_MIN), Exception);
    CHECK_THROWS_WITH(Date::fromTimestamp(999999999999999LL), Catch::Matchers::ContainsSubstring("999999999999999"));
}
