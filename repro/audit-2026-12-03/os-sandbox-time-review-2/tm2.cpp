#include "yeet_foundation_time.h"
#include <cstdio>
#include <cstdlib>
#include <functional>
using namespace Yeet::Foundation::Time;
static void t(const char* what, std::function<std::string()> f) {
    try { printf("   %-54s -> %s\n", what, f().c_str()); }
    catch (const Yeet::Core::Exception& e) { printf("   %-54s -> RAISES %s\n", what, std::string(e.what()).substr(0, 80).c_str()); }
    catch (const std::exception& e) { printf("   %-54s -> NATIVE %s\n", what, std::string(e.what()).substr(0, 80).c_str()); }
}
static std::string P(const char* s, const char* f) { auto d = Date::parse_format(s, f); return d ? d->format("yyyy-MM-dd HH:mm:ss") : "nil"; }
int main() {
    setenv("TZ", "America/New_York", 1); tzset();
    printf("== formatting\n");
    t("year 5, format yyyy-MM-dd", [] { return Date::year_month_day(5, 3, 9).format("yyyy-MM-dd"); });
    t("year 5, toString", [] { return Date::year_month_day(5, 3, 9).toString(); });
    t("format \"dd 'Add' mm\" (letters inside words)", [] { return Date::year_month_day_hour_minute_second(2024, 3, 9, 4, 5, 6).format("Address: dd, Summary: mm"); });
    t("format with a bare % at the end", [] { return "\"" + Date::year_month_day(2024, 3, 9).format("100%") + "\""; });
    t("formatSpec \"%\"", [] { return "\"" + Date::year_month_day(2024, 3, 9).formatSpec("%") + "\""; });
    t("format \"\"", [] { return "\"" + Date::year_month_day(2024, 3, 9).format("") + "\""; });
    printf("== parsing\n");
    t("parse \"2024-3-9\" as yyyy-MM-dd", [] { return P("2024-3-9", "yyyy-MM-dd"); });
    t("parse \" 2024-03-09\"", [] { return P(" 2024-03-09", "yyyy-MM-dd"); });
    t("parse \"2024-03-09\" as HH:mm (wrong pattern)", [] { return P("2024-03-09", "HH:mm"); });
    t("parse \"12:30\" as HH:mm (no date in the pattern)", [] { return P("12:30", "HH:mm"); });
    t("parse \"24:00:00\" time", [] { return P("2024-03-09 24:00:00", "yyyy-MM-dd HH:mm:ss"); });
    t("parse \"0000-01-01\"", [] { return P("0000-01-01", "yyyy-MM-dd"); });
    t("parse \"99999-01-01\"", [] { return P("99999-01-01", "yyyy-MM-dd"); });
    printf("== daylight saving (New York: clocks forward 2024-03-10 02:00, back 2024-11-03 02:00)\n");
    t("2024-03-09 12:00 addDays:1", [] { return Date::year_month_day_hour_minute_second(2024, 3, 9, 12, 0, 0).addDays(1).format("yyyy-MM-dd HH:mm"); });
    t("2024-03-10 02:30 (does not exist)", [] { return Date::year_month_day_hour_minute_second(2024, 3, 10, 2, 30, 0).format("yyyy-MM-dd HH:mm"); });
    t("2024-01-31 12:00 addMonths:1", [] { return Date::year_month_day_hour_minute_second(2024, 1, 31, 12, 0, 0).addMonths(1).format("yyyy-MM-dd HH:mm"); });
    t("2024-02-10 02:30 addMonths:1 (lands in the gap)", [] { return Date::year_month_day_hour_minute_second(2024, 2, 10, 2, 30, 0).addMonths(1).format("yyyy-MM-dd HH:mm"); });
    t("dayOfWeek of 2024-03-10 (a Sunday → 7)", [] { return std::to_string(Date::year_month_day(2024, 3, 10).get_dayOfWeek()); });
    printf("== durations\n");
    t("Duration seconds:-90 toString", [] { return Duration::seconds(-90).toString(); });
    t("Duration seconds:-90  minutes / totalMinutes", [] { auto d = Duration::seconds(-90); return std::to_string(d.get_minutes()) + " / " + std::to_string(d.get_totalMinutes()); });
}
