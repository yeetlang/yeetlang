// yeet_foundation_time.h — Yeet Standard Library: Yeet.Foundation.Time
// Yeet usage: import Yeet.Foundation.Time: <names>;
// Part of the Yeet stdlib: module Yeet.Foundation.Time. Compiles on its own after yeet_core.h.
// SPDX-License-Identifier: GPL-3.0-or-later WITH Yeet-Runtime-Library-Exception-1.0
// Part of the Yeet Runtime Library: GPLv3 with the Yeet Runtime Library Exception
// (LICENSE.RUNTIME-EXCEPTION at the repository root). A program built with Yeet may
// include this code and be distributed under terms of its author's choice.

#pragma once

// Yeet API breadcrumb macros — inline so the header is self-contained; no-ops in a
// normal build, [[clang::annotate]] under -DYEET_GENERATING. The /// above a marked
// member is harvested as its documentation (behaviour only).
#if defined(YEET_GENERATING)
  #define YEET_API          [[clang::annotate("yeet:api")]]
  #define YEET_API_AS(sel)  [[clang::annotate("yeet:api:as=" sel)]]
#else
  #define YEET_API
  #define YEET_API_AS(sel)
#endif

#include "yeet_core.h"

// System headers must be included OUTSIDE the module's namespace. On modern libstdc++
// (GCC 13+) <chrono> transitively pulls <format>/<charconv>/<span>; if included
// inside the namespace, those templates resolve as Yeet::Foundation::Time::std::* and fail to compile.
#include <chrono>
#include <ctime>
#include <time.h>     // strptime, tzset (POSIX)
#include <iomanip>
#include <sstream>
#include <mutex>      // TIME-2: guard global TZ swap (fallback path only)
#include <cstdint>
#include <cstdlib>    // setenv/unsetenv/getenv
#include <optional>   // parse:format: is a Date?
#include <sys/stat.h> // the zone name must be a file under the tz database

namespace Yeet::Foundation::Time {

// ---- Module: Time ----

class Duration {
public:
int64_t _total_seconds;

Duration() : _total_seconds(0) {}
explicit Duration(int64_t secs) : _total_seconds(secs) {}
// a count that does not fit in 64-bit seconds raises. The
// multiplication used to overflow — [Duration days:200000000000000] was a negative
// duration (and signed overflow is undefined behaviour besides).
[[noreturn]] static void _too_large() { throw ::Yeet::Core::Exception("Duration: the value does not fit (more than 2^63 seconds)"); }
static int64_t _scaled(int64_t n, int64_t unit) { int64_t r; if (__builtin_mul_overflow(n, unit, &r)) _too_large(); return r; }
static int64_t _sum(int64_t a, int64_t b) { int64_t r; if (__builtin_add_overflow(a, b, &r)) _too_large(); return r; }
static int64_t _abs(int64_t v) { if (v == INT64_MIN) _too_large(); return v < 0 ? -v : v; }

/// A duration of the given whole seconds.
YEET_API static Duration seconds(int64_t s) { return Duration(s); }
/// A duration of the given whole minutes.
YEET_API static Duration minutes(int64_t m) { return Duration(_scaled(m, 60)); }
/// A duration of the given whole hours.
YEET_API static Duration hours(int64_t h) { return Duration(_scaled(h, 3600)); }
/// A duration of the given whole days.
YEET_API static Duration days(int64_t d) { return Duration(_scaled(d, 86400)); }
/// A duration combining whole hours and minutes.
YEET_API_AS("hours:minutes:") static Duration hours_minutes(int64_t h, int64_t m) { return Duration(_sum(_scaled(h, 3600), _scaled(m, 60))); }

/// The whole duration expressed in seconds.
YEET_API int64_t get_totalSeconds() const { return _total_seconds; }
/// The whole duration expressed in minutes, truncated toward zero.
YEET_API int64_t get_totalMinutes() const { return _total_seconds / 60; }
/// The whole duration expressed in hours, truncated toward zero.
YEET_API int64_t get_totalHours() const { return _total_seconds / 3600; }
/// The whole duration expressed in days, truncated toward zero.
YEET_API int64_t get_totalDays() const { return _total_seconds / 86400; }

/// The seconds component of the broken-down duration.
YEET_API int64_t get_seconds() const { return _abs(_total_seconds) % 60; }
/// The minutes component of the broken-down duration.
YEET_API int64_t get_minutes() const { return (_abs(_total_seconds) / 60) % 60; }
/// The hours component of the broken-down duration.
YEET_API int64_t get_hours() const { return (_abs(_total_seconds) / 3600) % 24; }
/// The whole-days component of the broken-down duration.
YEET_API int64_t get_days() const { return _abs(_total_seconds) / 86400; }

/// A new duration that is this one plus another.
YEET_API Duration add(const Duration& other) const { return Duration(_sum(_total_seconds, other._total_seconds)); }
/// A new duration that is this one minus another.
YEET_API Duration subtract(const Duration& other) const {
    int64_t r; if (__builtin_sub_overflow(_total_seconds, other._total_seconds, &r)) _too_large();
    return Duration(r);
}

    /// A human-readable rendering of the duration.
    YEET_API ::std::string toString() const;

bool operator==(const Duration& o) const { return _total_seconds == o._total_seconds; }
bool operator!=(const Duration& o) const { return _total_seconds != o._total_seconds; }
bool operator<(const Duration& o) const { return _total_seconds < o._total_seconds; }
bool operator>(const Duration& o) const { return _total_seconds > o._total_seconds; }

friend ::std::ostream& operator<<(::std::ostream& os, const Duration& d) { os << d.toString(); return os; }
};

class Date {
public:
// the instant, in whole seconds since the Unix epoch. It was a
// system_clock::time_point, which counts NANOSECONDS in 64 bits and so spans only the
// years 1677–2262: [Date year:2300 …] came back as 1715, and year 9999 — the usual
// "never expires" date — as 1815, without a word. Seconds in 64 bits cover every date
// the calendar functions can express; this class accepts years 1 through 9999 and
// raises outside them.
using Seconds = ::std::chrono::time_point<::std::chrono::system_clock, ::std::chrono::seconds>;
Seconds _tp;

Date() : _tp(::std::chrono::time_point_cast<::std::chrono::seconds>(::std::chrono::system_clock::now())) {}
explicit Date(Seconds tp) : _tp(_in_range(tp.time_since_epoch().count())) {}
explicit Date(::std::chrono::system_clock::time_point tp) : _tp(::std::chrono::time_point_cast<::std::chrono::seconds>(tp)) {}
    static Date _at(int64_t unixSeconds) { return Date(Seconds(::std::chrono::seconds(unixSeconds))); }
    int64_t _secs() const { return _tp.time_since_epoch().count(); }
    // 0001-01-01T00:00:00Z .. 9999-12-31T23:59:59Z, with a day's margin for the local offset
    static Seconds _in_range(int64_t s) {
        if (s < -62135596800LL - 86400 || s > 253402300799LL + 86400)
            throw ::Yeet::Core::Exception("Date: the result is outside the supported range (years 1 to 9999)");
        return Seconds(::std::chrono::seconds(s));
    }
    Date _plus(int64_t n, int64_t unit) const {
        int64_t delta, r;
        if (__builtin_mul_overflow(n, unit, &delta) || __builtin_add_overflow(_secs(), delta, &r))
            throw ::Yeet::Core::Exception("Date: the result is outside the supported range (years 1 to 9999)");
        return _at(r);
    }

    ::std::tm _to_tm() const;

    // M-3: components must name a real date and time; see the .cpp.
    static void _check_components(int64_t y, int64_t mo, int64_t d, int64_t h, int64_t mi, int64_t s);
    static Seconds _from_components(int64_t y, int64_t mo, int64_t d, int64_t h, int64_t mi, int64_t s);

/// The current instant, from the system clock.
YEET_API static Date now() { return Date(); }

// `timestamp` had no inverse, so an instant stored as an
// integer (a database column, a file's mtime) could not be turned back into a Date to
// format it — an HTTP Last-Modified header had to be computed by hand.
/// The instant the given number of seconds after the Unix epoch (1970-01-01 00:00:00 UTC): the inverse of timestamp. Raises when the instant is outside the years 1 to 9999.
YEET_API static Date fromTimestamp(int64_t seconds) {
    if (seconds < -62135596800LL - 86400 || seconds > 253402300799LL + 86400)
        throw ::Yeet::Core::Exception("Date fromTimestamp: " + ::std::to_string(seconds) + " is outside the supported range (years 1 to 9999)");
    return _at(seconds);
}

/// A microsecond reading from a monotonic clock; only differences between readings are meaningful.
YEET_API static int64_t monotonicMicros() {
    return ::std::chrono::duration_cast<::std::chrono::microseconds>(
        ::std::chrono::steady_clock::now().time_since_epoch()).count();
}

/// A nanosecond reading from a monotonic clock, for finer timing; only differences between readings are meaningful.
YEET_API static int64_t monotonicNanos() {
    return ::std::chrono::duration_cast<::std::chrono::nanoseconds>(
        ::std::chrono::steady_clock::now().time_since_epoch()).count();
}

/// Nanoseconds since the Unix epoch (1970-01-01T00:00:00Z) from the wall clock: a timestamp for a record that another system will read, at the resolution OpenTelemetry uses. The wall clock can be stepped (NTP, an administrator), so measure durations with `monotonicNanos` instead.
YEET_API static int64_t epochNanos() {
    return ::std::chrono::duration_cast<::std::chrono::nanoseconds>(
        ::std::chrono::system_clock::now().time_since_epoch()).count();
}

/// A date at midnight on the given calendar day, in local time. Raises when the components do not name a real date (month 13, February 30) or the year is outside 1 to 9999.
YEET_API_AS("year:month:day:") static Date year_month_day(int64_t y, int64_t mo, int64_t d) {
    return Date(_from_components(y, mo, d, 0, 0, 0));
}

/// A date at the given local wall-clock time. Raises when the components do not name a real date and time, or the year is outside 1 to 9999.
YEET_API_AS("year:month:day:hour:minute:second:") static Date year_month_day_hour_minute_second(int64_t y, int64_t mo, int64_t d, int64_t h, int64_t mi, int64_t s) {
    return Date(_from_components(y, mo, d, h, mi, s));
}

    static ::std::string _convert_format(const ::std::string& pattern);

/// The calendar year.
YEET_API int64_t get_year() const { auto tm = _to_tm(); return tm.tm_year + 1900; }
/// The calendar month, 1 through 12.
YEET_API int64_t get_month() const { auto tm = _to_tm(); return tm.tm_mon + 1; }
/// The day of the month.
YEET_API int64_t get_day() const { auto tm = _to_tm(); return tm.tm_mday; }
/// The hour of the day, 0 through 23.
YEET_API int64_t get_hour() const { auto tm = _to_tm(); return tm.tm_hour; }
/// The minute of the hour.
YEET_API int64_t get_minute() const { auto tm = _to_tm(); return tm.tm_min; }
/// The second of the minute.
YEET_API int64_t get_second() const { auto tm = _to_tm(); return tm.tm_sec; }
/// Seconds since the Unix epoch.
YEET_API int64_t get_timestamp() const { return _secs(); }
/// The ISO weekday, 1 for Monday through 7 for Sunday.
YEET_API int64_t get_dayOfWeek() const { auto tm = _to_tm(); return ((int64_t)tm.tm_wday + 6) % 7 + 1; }  // ISO 8601: 1=Mon..7=Sun
/// The day of the year, 1 for January 1st.
YEET_API int64_t get_dayOfYear() const { auto tm = _to_tm(); return tm.tm_yday + 1; }
// parse:format: — a Date?, like every parse in the library (String toInt,
// toIntWithRadix:, hexValue): a string that does not match the pattern is absence,
// not a date. Before the failed std::get_time was
// ignored and the zeroed tm became 1899-12-31T00:00:00, silently.
/// A date parsed from a string according to a pattern of yyyy/MM-style tokens, or nil when the string does not match the pattern in full or names a date that does not exist (February 30).
YEET_API_AS("parse:format:") static ::std::optional<Date> parse_format(const ::std::string& s, const ::std::string& fmt);


Date addDuration(const Duration& d) const {
    return _plus(d._total_seconds, 1);
}

Date subtractDuration(const Duration& d) const {
    if (d._total_seconds == INT64_MIN) throw ::Yeet::Core::Exception("Date: the result is outside the supported range (years 1 to 9999)");
    return _plus(-d._total_seconds, 1);
}


/// A new date this many calendar days later, at the same local wall-clock time (so across a daylight-saving change the elapsed time is 23 or 25 hours; use addHours: for elapsed time).
YEET_API Date addDays(int64_t days) const;

    /// A new date this many calendar months later.
    YEET_API Date addMonths(int64_t months) const;

    /// A new date this many years later.
    YEET_API Date addYears(int64_t years) const;

/// A new date this many hours later.
YEET_API Date addHours(int64_t hours) const {
    return _plus(hours, 3600);
}

/// A new date this many minutes later.
YEET_API Date addMinutes(int64_t minutes) const {
    return _plus(minutes, 60);
}

/// A new date this many seconds later.
YEET_API Date addSeconds(int64_t seconds) const {
    return _plus(seconds, 1);
}

/// Whether this instant precedes another.
YEET_API bool isBefore(const Date& other) const { return _tp < other._tp; }
/// Whether this instant follows another.
YEET_API bool isAfter(const Date& other) const { return _tp > other._tp; }
    /// Whether two instants fall on the same calendar day.
    YEET_API bool isSameDay(const Date& other) const;

    /// The duration elapsed from another instant to this one.
    YEET_API Duration durationSince(const Date& other) const;

bool operator==(const Date& o) const { return _tp == o._tp; }
bool operator!=(const Date& o) const { return _tp != o._tp; }
bool operator<(const Date& o) const { return _tp < o._tp; }
bool operator>(const Date& o) const { return _tp > o._tp; }

    /// A rendering of this date using yyyy/MM-style pattern tokens.
    YEET_API ::std::string format(const ::std::string& pattern) const;

    // --- TIME-2: timezone-aware (IANA) formatting, parsing, and construction ---
    // These use raw strftime/strptime specifiers (e.g. "%Y-%m-%d %H:%M:%S %Z"),
    // not the yyyy/MM tokens of format:/parse:format:. Timezone handling is done
    // from the system tz database: this module reads the zone's file itself and no
    // longer touches the process-wide TZ variable, so DST
    // is applied correctly. The zone must name a file under that database
    // ("America/New_York", "UTC", "EST5EDT"): anything else — an unknown name, or the
    // forms glibc would read as a filename (a leading ':' or '/', a '..' component) —
    // throws an Exception rather than opening a file of the caller's choosing or
    // silently falling back to UTC.

    /// A rendering of this date using strftime specifiers, in system-local time.
    YEET_API ::std::string formatSpec(const ::std::string& spec) const;

    /// A rendering of this date using strftime specifiers, as observed in the named zone.
    YEET_API_AS("formatSpec:zone:") ::std::string formatSpecZone(const ::std::string& spec, const ::std::string& zone) const;

    /// A date parsed from a wall-clock string interpreted in the named time zone (DST-correct), or nil when the string does not match the format in full; throws on an unknown zone.
    YEET_API_AS("parse:format:zone:") static ::std::optional<Date> parseFormatZone(const ::std::string& s, const ::std::string& fmt, const ::std::string& zone);

    /// A date from wall-clock components interpreted in the named time zone. Raises when the components do not name a real date and time, or on an unknown zone.
    YEET_API_AS("year:month:day:hour:minute:second:zone:") static Date ymdhmsZone(int64_t y, int64_t mo, int64_t d, int64_t h, int64_t mi, int64_t s, const ::std::string& zone);

/// The date in ISO-8601 form.
YEET_API ::std::string toString() const { return format("yyyy-MM-ddTHH:mm:ss"); }

/// A human-readable rendering of the date.
YEET_API ::std::string describe() const { return toString(); }

friend ::std::ostream& operator<<(::std::ostream& os, const Date& d) { os << d.toString(); return os; }
};


}  // namespace Yeet::Foundation::Time

// Module-local scaffolding; leave no unprefixed macro behind (contract R3).
#undef YEET_API
#undef YEET_API_AS
