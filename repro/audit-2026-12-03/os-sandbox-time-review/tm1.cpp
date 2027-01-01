#include "yeet_foundation_time.h"
#include <cstdio>
#include <thread>
#include <atomic>
#include <cstdlib>
using namespace Yeet::Foundation::Time;
static std::string show(const Date& d) { return d.format("yyyy-MM-dd HH:mm:ss"); }
#include <functional>
static std::string tryShow(std::function<Date()> f) { try { return show(f()); } catch (const Yeet::Core::Exception& e) { return std::string("RAISES ") + e.what(); } }
int main() {
    setenv("TZ", "UTC", 1); tzset();
    printf("== dates that do not exist\n");
    printf("   year:2024 month:2 day:30           -> %s\n", tryShow([&] { return Date::year_month_day(2024, 2, 30); }).c_str());
    printf("   year:2024 month:13 day:1           -> %s\n", tryShow([&] { return Date::year_month_day(2024, 13, 1); }).c_str());
    printf("   year:2024 month:0 day:0            -> %s\n", tryShow([&] { return Date::year_month_day(2024, 0, 0); }).c_str());
    printf("   ... hour:25 minute:61 second:61    -> %s\n", tryShow([&] { return Date::year_month_day_hour_minute_second(2024, 1, 1, 25, 61, 61); }).c_str());
    auto p = Date::parse_format("2024-02-30", "yyyy-MM-dd"); printf("   parse \"2024-02-30\"                 -> %s\n", p ? show(*p).c_str() : "nil");
    p = Date::parse_format("2023-02-29", "yyyy-MM-dd"); printf("   parse \"2023-02-29\"                 -> %s\n", p ? show(*p).c_str() : "nil");
    p = Date::parse_format("2024-04-31", "yyyy-MM-dd"); printf("   parse \"2024-04-31\"                 -> %s\n", p ? show(*p).c_str() : "nil");
    printf("== far dates\n");
    for (long y : {1600L, 1677L, 1970L, 2262L, 2263L, 2300L, 9999L, 4294969320L /* 2^32 + 2024 */, 3000000000L}) {
        printf("   year:%-11ld month:6 day:15    -> %s\n", y, tryShow([&] { return Date::year_month_day(y, 6, 15); }).c_str());
    }
    printf("   2024-01-01 addDays:200000          -> %s\n", tryShow([&] { return Date::year_month_day(2024, 1, 1).addDays(200000); }).c_str());
    printf("   2024-01-01 addYears:300            -> %s\n", tryShow([&] { return Date::year_month_day(2024, 1, 1).addYears(300); }).c_str());
    printf("   2024-01-31 addMonths:4294967297    -> %s\n", tryShow([&] { return Date::year_month_day(2024, 1, 31).addMonths(4294967297LL); }).c_str());
    printf("== durations\n");
    printf("   Duration days:200000000000000       -> totalSeconds %ld\n", 0L); try { printf("      %ld\n", (long)Duration::days(200000000000000LL).get_totalSeconds()); } catch (const Yeet::Core::Exception& e) { printf("      RAISES %s\n", e.what()); }
    printf("== another lane's clock while a zone conversion runs\n");
    { Date fixed = Date::year_month_day_hour_minute_second(2024, 6, 15, 12, 0, 0);   // 12:00 UTC
      std::atomic<bool> stop{false}; std::atomic<long> wrong{0}, total{0};
      std::thread other([&] { while (!stop) { long h = fixed.get_hour(); ++total; if (h != 12) ++wrong; } });
      for (int i = 0; i < 200000; ++i) (void)fixed.formatSpecZone("%H", "Asia/Tokyo");
      stop = true; other.join();
      printf("   the other lane read the hour of a fixed 12:00 UTC date %ld times; %ld of them were not 12\n", total.load(), wrong.load()); }
}
