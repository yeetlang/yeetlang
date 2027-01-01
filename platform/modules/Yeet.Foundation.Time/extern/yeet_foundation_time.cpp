// yeet_foundation_time.cpp
// SPDX-License-Identifier: GPL-3.0-or-later WITH Yeet-Runtime-Library-Exception-1.0
// Part of the Yeet Runtime Library: GPLv3 with the Yeet Runtime Library Exception
// (LICENSE.RUNTIME-EXCEPTION at the repository root). A program built with Yeet may
// include this code and be distributed under terms of its author's choice.
#include "yeet_foundation_time.h"
#include <cctype>
#include <vector>
#include <memory>
#include <algorithm>
#include <unordered_map>
#include <fstream>

namespace Yeet::Foundation::Time {

::std::string Duration::toString() const {
    int64_t abs_secs = _abs(_total_seconds);
    int64_t d = abs_secs / 86400;
    int64_t h = (abs_secs / 3600) % 24;
    int64_t m = (abs_secs / 60) % 60;
    int64_t s = abs_secs % 60;
    ::std::string result = (_total_seconds < 0) ? "-" : "";
    if (d > 0) result += ::std::to_string(d) + "d ";
    result += ::std::to_string(h) + "h " + ::std::to_string(m) + "m " + ::std::to_string(s) + "s";
    return result;
}

::std::tm Date::_to_tm() const {
    ::time_t tt = static_cast<::time_t>(_secs());
    ::std::tm tm_buf;
    localtime_r(&tt, &tm_buf);
    return tm_buf;
}

static bool _leap(int64_t y) { return (y % 4 == 0 && y % 100 != 0) || y % 400 == 0; }
static int _month_days(int64_t y, int64_t mo) {   // mo: 1..12
    static const int days[] = {31,28,31,30,31,30,31,31,30,31,30,31};
    return (mo == 2 && _leap(y)) ? 29 : days[mo - 1];
}

// The components must name a date and time that exist. They
// were handed to mktime, which "normalises": February 30 became March 1, month 13 the
// next January, hour 25 the next day — and a year that did not fit an int was cut to its
// low 32 bits (year 4294969320 was 2024). A wrong date, no error.
void Date::_check_components(int64_t y, int64_t mo, int64_t d, int64_t h, int64_t mi, int64_t s) {
    auto bad = [&](const char* what) {
        throw ::Yeet::Core::Exception(::std::string("Date: ") + what + " (" + ::std::to_string(y) + "-" + ::std::to_string(mo) + "-" + ::std::to_string(d)
                                      + " " + ::std::to_string(h) + ":" + ::std::to_string(mi) + ":" + ::std::to_string(s) + ")");
    };
    if (y < 1 || y > 9999) bad("the year must be 1 to 9999");
    if (mo < 1 || mo > 12) bad("the month must be 1 to 12");
    if (d < 1 || d > _month_days(y, mo)) bad("that month has no such day");
    if (h < 0 || h > 23) bad("the hour must be 0 to 23");
    if (mi < 0 || mi > 59) bad("the minute must be 0 to 59");
    if (s < 0 || s > 59) bad("the second must be 0 to 59");
}

Date::Seconds Date::_from_components(int64_t y, int64_t mo, int64_t d, int64_t h, int64_t mi, int64_t s) {
    _check_components(y, mo, d, h, mi, s);
    ::std::tm tm_buf = {};
    tm_buf.tm_year = static_cast<int>(y - 1900);
    tm_buf.tm_mon = static_cast<int>(mo - 1);
    tm_buf.tm_mday = static_cast<int>(d);
    tm_buf.tm_hour = static_cast<int>(h);
    tm_buf.tm_min = static_cast<int>(mi);
    tm_buf.tm_sec = static_cast<int>(s);
    tm_buf.tm_isdst = -1;
    auto tt = ::std::mktime(&tm_buf);
    return _in_range(static_cast<int64_t>(tt));
}

// After strptime/get_time: does the parsed day exist in the parsed month? (They check
// each field's own range — day 1..31 — and nothing more.)
static bool _tm_date_exists(const ::std::tm& tm) {
    int64_t y = (int64_t)tm.tm_year + 1900;
    if (y < 1 || y > 9999 || tm.tm_mon < 0 || tm.tm_mon > 11) return false;
    return tm.tm_mday >= 1 && tm.tm_mday <= _month_days(y, tm.tm_mon + 1);
}

::std::string Date::_convert_format(const ::std::string& pattern) {
    ::std::string fmt = pattern;
    auto replace_all = [](::std::string& s, const ::std::string& from, const ::std::string& to) {
      size_t pos = 0;
      while ((pos = s.find(from, pos)) != ::std::string::npos) {
        s.replace(pos, from.length(), to); pos += to.length();
      }};
    replace_all(fmt, "yyyy", "%04Y");   // N-1: yyyy is four digits; %Y alone wrote year 5 as "5", which is not ISO 8601
    replace_all(fmt, "MM", "%m");
    replace_all(fmt, "dd", "%d");
    replace_all(fmt, "HH", "%H");
    replace_all(fmt, "mm", "%M");
    replace_all(fmt, "ss", "%S");
    return fmt;
}

// strftime into a std::string, whatever the output length. Audit (interpolation
// review): the three callers used a fixed char[256] and ignored the
// return value. When the rendering does not fit, strftime returns 0 and the
// buffer's contents are INDETERMINATE (C11 7.27.3.5/4): there may be no NUL, and
// `std::string(buf)` then reads past the end of the stack buffer until it finds
// one — reproduced with a 12-×-"%c" spec (returned 0, no NUL within 256, 254
// bytes of stack returned to the caller). The spec is a runtime String, so a
// program that formats with a string it did not write was handing an attacker a
// stack read. Now: grow until it fits; an empty spec, or one whose expansion is
// empty, is "" — never uninitialised memory.
static ::std::string _strftime_string(const ::std::string& spec, const ::std::tm& tm) {
    if (spec.empty()) return ::std::string();
    for (size_t cap = 256; cap <= (1u << 20); cap *= 4) {
        ::std::string buf(cap, '\0');
        size_t n = ::std::strftime(&buf[0], cap, spec.c_str(), &tm);
        if (n > 0) { buf.resize(n); return buf; }
    }
    return ::std::string();   // nothing a sane spec produces; never garbage
}

::std::optional<Date> Date::parse_format(const ::std::string& s, const ::std::string& fmt) {
    ::std::tm tm = {};
    ::std::string cpp_fmt = fmt;
    auto _rep = [](::std::string& str, const ::std::string& from, const ::std::string& to) {
        size_t p = 0;
        while ((p = str.find(from, p)) != ::std::string::npos) { str.replace(p, from.size(), to); p += to.size(); }
    };
    _rep(cpp_fmt, "yyyy", "%Y"); _rep(cpp_fmt, "MM", "%m"); _rep(cpp_fmt, "dd", "%d");
    _rep(cpp_fmt, "HH", "%H"); _rep(cpp_fmt, "mm", "%M"); _rep(cpp_fmt, "ss", "%S");
    ::std::istringstream ss(s);
    ss >> ::std::get_time(&tm, cpp_fmt.c_str());
    if (ss.fail()) return ::std::nullopt;                       // the pattern did not match
    if (ss.peek() != ::std::char_traits<char>::eof()) return ::std::nullopt;   // trailing text
    if (tm.tm_mday == 0) tm.tm_mday = 1;                        // a pattern with no day: the first
    if (!_tm_date_exists(tm)) return ::std::nullopt;            // "" is not a date
    tm.tm_isdst = -1;
    return _at(static_cast<int64_t>(::std::mktime(&tm)));
}

// Second -12-06 (N-2). addMonths: and addYears: keep the local wall-clock time;
// addDays: added 86,400 seconds instead, so noon plus one day was 13:00 (or 11:00) on
// the two days a year the clocks change. A day is a calendar day here too now.
Date Date::addDays(int64_t days) const {
    if (days < -3700000 || days > 3700000)
        throw ::Yeet::Core::Exception("Date: the result is outside the supported range (years 1 to 9999)");
    auto tm = _to_tm();
    tm.tm_mday += static_cast<int>(days);     // mktime carries the overflow into months and years
    tm.tm_isdst = -1;
    return _at(static_cast<int64_t>(::std::mktime(&tm)));
}

Date Date::addMonths(int64_t months) const {
    // M-4: the count was cast to int (4294967297 months was 1 month) and added to an int.
    if (months < -120000 || months > 120000)
        throw ::Yeet::Core::Exception("Date: the result is outside the supported range (years 1 to 9999)");
    auto tm = _to_tm();
    int orig_day = tm.tm_mday;
    int64_t total = ((int64_t)tm.tm_year + 1900) * 12 + tm.tm_mon + months;
    int64_t year = total / 12, mon = total % 12;
    if (mon < 0) { mon += 12; year -= 1; }
    if (year < 1 || year > 9999)
        throw ::Yeet::Core::Exception("Date: the result is outside the supported range (years 1 to 9999)");
    tm.tm_year = static_cast<int>(year - 1900);
    tm.tm_mon = static_cast<int>(mon);
    // Clamp to the last day of the target month (Jan 31 + 1 month → Feb 28 or 29).
    tm.tm_mday = ::std::min(orig_day, _month_days(year, mon + 1));
    tm.tm_isdst = -1;
    return _at(static_cast<int64_t>(::std::mktime(&tm)));
}

Date Date::addYears(int64_t years) const {
    if (years < -10000 || years > 10000)
        throw ::Yeet::Core::Exception("Date: the result is outside the supported range (years 1 to 9999)");
    return addMonths(years * 12);   // Feb 29 + 1 year → Feb 28, by the same clamp
}

bool Date::isSameDay(const Date& other) const {
    auto a = _to_tm(); auto b = other._to_tm();
    return a.tm_year == b.tm_year && a.tm_mon == b.tm_mon && a.tm_mday == b.tm_mday;
}

Duration Date::durationSince(const Date& other) const {
    return Duration((_tp - other._tp).count());
}

::std::string Date::format(const ::std::string& pattern) const {
    auto fmt = _convert_format(pattern);
    auto tm = _to_tm();
    return _strftime_string(fmt, tm);
}

// --- TIME-2: timezone-aware helpers -----------------------------------------
//
// We render/parse against the system tz database by temporarily setting the
// POSIX TZ environment variable and calling tzset(), then restoring it. This is
// process-global state, so a mutex serialises the swap. localtime_r/mktime then
// apply the zone's UTC offset and DST rules from /usr/share/zoneinfo.

namespace {
::std::mutex& _tz_mutex() {
    static ::std::mutex m;
    return m;
}

// The zone names a file under the system tz database, and nothing else. glibc reads
// TZ three ways — a name looked up under /usr/share/zoneinfo, a POSIX rule string,
// or (leading ':') a FILENAME, absolute paths included — so an unchecked zone string
// let a caller make the process open any file ("::/etc/shadow", "../../etc/x"). It
// was parsed as tzdata and nothing came back, but it was a file open driven by a
// string, and an unknown zone silently became UTC. Now: no ':' / '/' lead, no '..'
// component, and the file must exist under the database; otherwise an Exception.
static void _check_zone(const ::std::string& zone) {
    bool ok = !zone.empty() && zone[0] != ':' && zone[0] != '/' && zone.size() < 256;
    if (ok) {
        size_t i = 0;
        while (i <= zone.size()) {
            size_t j = zone.find('/', i); if (j == ::std::string::npos) j = zone.size();
            if (j == i || zone.compare(i, j - i, "..") == 0 || zone.compare(i, j - i, ".") == 0) { ok = false; break; }
            i = j + 1;
        }
    }
    if (ok) {
        const char* dir = ::getenv("TZDIR");
        ::std::string path = ::std::string(dir && *dir ? dir : "/usr/share/zoneinfo") + "/" + zone;
        struct ::stat st;
        ok = (::stat(path.c_str(), &st) == 0) && S_ISREG(st.st_mode);
    }
    if (!ok) throw ::Yeet::Core::Exception("unknown time zone '" + zone + "' (expected a name from the system tz database, e.g. \"America/New_York\" or \"UTC\")");
}

// Run fn() with TZ pinned to `zone`, restoring the previous TZ afterwards.
template <typename F>
auto _with_tz(const ::std::string& zone, F&& fn) -> decltype(fn()) {
    _check_zone(zone);
    ::std::lock_guard<::std::mutex> lock(_tz_mutex());
    const char* prev = ::getenv("TZ");
    ::std::string saved = prev ? prev : "";
    bool had = (prev != nullptr);

    ::setenv("TZ", zone.c_str(), 1);
    ::tzset();

    struct Restore {
        bool had; ::std::string saved;
        ~Restore() {
            if (had) ::setenv("TZ", saved.c_str(), 1);
            else     ::unsetenv("TZ");
            ::tzset();
        }
    } restore{had, saved};

    return fn();
}
}  // namespace

::std::string Date::formatSpec(const ::std::string& spec) const {
    auto tm = _to_tm();
    return _strftime_string(spec, tm);
}

// The three zone functions used to work by setting the
// process's TZ environment variable, calling tzset(), doing the conversion, and putting
// TZ back. A mutex kept two zone conversions apart — but every OTHER reader of local
// time in the process (another lane's [date hour], a log timestamp, the plain
// formatSpec: above) takes no such mutex, and read the hour in the wrong zone while a
// conversion was in flight: about one read in seven in the review's probe. And setenv()
// is not safe against a concurrent getenv() in another thread at all.
//
// They now read the zone's file from the tz database (the TZif format, RFC 8536) and
// compute with its rules directly; nothing process-wide is touched. A file this reader
// cannot use (unreadable, malformed, or one of the "right/" zones that count leap
// seconds) still goes the old way, with its hazard.
namespace {
struct ZoneType { int64_t off = 0; bool dst = false; ::std::string abbr; };
struct ZoneRule {                       // the POSIX rule in a TZif footer: what applies after the last transition
    bool valid = false, has_dst = false;
    ZoneType std_, dst_;
    struct When { char kind = 'M'; int a = 0, b = 0, c = 0; int64_t time = 7200; } start, end;
};
struct ZoneData {
    ::std::vector<int64_t> at;          // transition instants, ascending
    ::std::vector<uint8_t> idx;         // the type in force from at[i]
    ::std::vector<ZoneType> types;
    ZoneRule rule;
};

int64_t _days_from_civil(int64_t y, int64_t m, int64_t d) {   // days since 1970-01-01 (proleptic Gregorian)
    y -= m <= 2;
    const int64_t era = (y >= 0 ? y : y - 399) / 400;
    const int64_t yoe = y - era * 400;
    const int64_t doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
    const int64_t doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    return era * 146097 + doe - 719468;
}
int64_t _year_of(int64_t t) {           // the UTC year containing instant t
    int64_t z = (t >= 0 ? t : t - 86399) / 86400 + 719468;
    const int64_t era = (z >= 0 ? z : z - 146096) / 146097;
    const int64_t doe = z - era * 146097;
    const int64_t yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    const int64_t doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
    const int64_t mp = (5 * doy + 2) / 153;
    const int64_t m = mp + (mp < 10 ? 3 : -9);
    return yoe + era * 400 + (m <= 2);
}

// --- the footer: "EST5EDT,M3.2.0,M11.1.0", "<+0330>-3:30", "CET-1CEST,M3.5.0,M10.5.0/3" ---
bool _rule_name(const ::std::string& s, size_t& i, ::std::string& out) {
    out.clear();
    if (i < s.size() && s[i] == '<') { size_t j = s.find('>', i); if (j == ::std::string::npos) return false; out = s.substr(i + 1, j - i - 1); i = j + 1; return !out.empty(); }
    while (i < s.size() && ::std::isalpha((unsigned char)s[i])) out += s[i++];
    return out.size() >= 3;
}
bool _rule_hms(const ::std::string& s, size_t& i, int64_t& out) {   // [+-]h[:mm[:ss]]
    int sign = 1;
    if (i < s.size() && (s[i] == '+' || s[i] == '-')) { if (s[i] == '-') sign = -1; i++; }
    int64_t v[3] = {0, 0, 0}; int n = 0;
    for (; n < 3; ++n) {
        if (i >= s.size() || !::std::isdigit((unsigned char)s[i])) { if (n == 0) return false; break; }
        int64_t x = 0; int digits = 0;
        while (i < s.size() && ::std::isdigit((unsigned char)s[i]) && digits < 4) { x = x * 10 + (s[i++] - '0'); digits++; }
        v[n] = x;
        if (i < s.size() && s[i] == ':') i++; else { n++; break; }
    }
    out = sign * (v[0] * 3600 + v[1] * 60 + v[2]);
    return true;
}
bool _rule_when(const ::std::string& s, size_t& i, ZoneRule::When& w) {
    auto num = [&](int& out) { if (i >= s.size() || !::std::isdigit((unsigned char)s[i])) return false; out = 0; int n = 0; while (i < s.size() && ::std::isdigit((unsigned char)s[i]) && n < 4) { out = out * 10 + (s[i++] - '0'); n++; } return true; };
    if (i < s.size() && s[i] == 'M') {
        i++; w.kind = 'M';
        if (!num(w.a) || i >= s.size() || s[i++] != '.' || !num(w.b) || i >= s.size() || s[i++] != '.' || !num(w.c)) return false;
        if (w.a < 1 || w.a > 12 || w.b < 1 || w.b > 5 || w.c > 6) return false;
    } else if (i < s.size() && s[i] == 'J') { i++; w.kind = 'J'; if (!num(w.a) || w.a < 1 || w.a > 365) return false; }
    else { w.kind = 'N'; if (!num(w.a) || w.a > 365) return false; }
    w.time = 7200;
    if (i < s.size() && s[i] == '/') { i++; if (!_rule_hms(s, i, w.time)) return false; }
    return true;
}
ZoneRule _parse_rule(const ::std::string& s) {
    ZoneRule r; size_t i = 0; int64_t off = 0;
    if (!_rule_name(s, i, r.std_.abbr) || !_rule_hms(s, i, off)) return r;
    r.std_.off = -off;                                   // POSIX counts west of Greenwich as positive
    if (i == s.size()) { r.valid = true; return r; }
    if (!_rule_name(s, i, r.dst_.abbr)) return r;
    r.dst_.dst = true; r.dst_.off = r.std_.off + 3600;
    if (i < s.size() && s[i] != ',') { if (!_rule_hms(s, i, off)) return r; r.dst_.off = -off; }
    if (i >= s.size() || s[i++] != ',' || !_rule_when(s, i, r.start) || i >= s.size() || s[i++] != ',' || !_rule_when(s, i, r.end) || i != s.size()) return r;
    r.has_dst = true; r.valid = true;
    return r;
}
int64_t _rule_instant(const ZoneRule::When& w, int64_t year, int64_t offBefore) {   // the UTC instant of a change in `year`
    int64_t day;
    const bool leap = (year % 4 == 0 && year % 100 != 0) || year % 400 == 0;
    if (w.kind == 'J') day = _days_from_civil(year, 1, 1) + (w.a - 1) + ((leap && w.a >= 60) ? 1 : 0);
    else if (w.kind == 'N') day = _days_from_civil(year, 1, 1) + w.a;
    else {
        int64_t first = _days_from_civil(year, w.a, 1);
        int64_t wd = ((first % 7) + 11) % 7;             // weekday of the 1st (1970-01-01 was a Thursday = 4)
        day = first + ((w.c - wd) % 7 + 7) % 7 + (w.b - 1) * 7;
        static const int mdays[] = {31,28,31,30,31,30,31,31,30,31,30,31};
        int64_t last = first + mdays[w.a - 1] + ((w.a == 2 && leap) ? 1 : 0) - 1;
        while (day > last) day -= 7;                     // week 5 means "the last"
    }
    return day * 86400 + w.time - offBefore;
}
const ZoneType& _rule_at(const ZoneRule& r, int64_t t) {
    if (!r.has_dst) return r.std_;
    const int64_t y = _year_of(t + r.std_.off);          // the year on the zone's own calendar
    const int64_t s = _rule_instant(r.start, y, r.std_.off), e = _rule_instant(r.end, y, r.dst_.off);
    // Northern hemisphere: DST runs from s to e within the year. Southern: it starts late
    // in the year and ends early in the next, so within one year it is "before e or from s".
    const bool dst = (s < e) ? (t >= s && t < e) : (t < e || t >= s);
    return dst ? r.dst_ : r.std_;
}

uint32_t _be32(const ::std::string& b, size_t at) { return ((uint32_t)(uint8_t)b[at] << 24) | ((uint32_t)(uint8_t)b[at + 1] << 16) | ((uint32_t)(uint8_t)b[at + 2] << 8) | (uint8_t)b[at + 3]; }
int64_t _be64(const ::std::string& b, size_t at) { return (int64_t)(((uint64_t)_be32(b, at) << 32) | _be32(b, at + 4)); }

// Parse a TZif file's bytes. Returns false for anything this reader will not vouch for.
bool _parse_tzif(const ::std::string& b, ZoneData& z) {
    auto header = [&](size_t at, uint32_t cnt[6]) {
        if (at + 44 > b.size() || b.compare(at, 4, "TZif") != 0) return false;
        for (int k = 0; k < 6; ++k) cnt[k] = _be32(b, at + 20 + 4 * (size_t)k);
        return true;
    };
    uint32_t c[6];                                        // isut, isstd, leap, time, type, char
    if (!header(0, c)) return false;
    const char version = b[4];
    if (version < '2') return false;                      // 32-bit-only files: let the C library handle them
    size_t v1 = 44 + (size_t)c[3] * 4 + c[3] + (size_t)c[4] * 6 + c[5] + (size_t)c[2] * 8 + c[1] + c[0];
    if (!header(v1, c)) return false;
    const uint32_t isut = c[0], isstd = c[1], leap = c[2], timecnt = c[3], typecnt = c[4], charcnt = c[5];
    if (leap != 0 || typecnt == 0 || typecnt > 256 || timecnt > 100000 || charcnt > 4096) return false;
    size_t p = v1 + 44;
    const size_t need = (size_t)timecnt * 8 + timecnt + (size_t)typecnt * 6 + charcnt + isstd + isut;
    if (p + need > b.size()) return false;
    z.at.resize(timecnt); z.idx.resize(timecnt);
    for (uint32_t k = 0; k < timecnt; ++k) z.at[k] = _be64(b, p + 8 * (size_t)k);
    p += (size_t)timecnt * 8;
    for (uint32_t k = 0; k < timecnt; ++k) { z.idx[k] = (uint8_t)b[p + k]; if (z.idx[k] >= typecnt) return false; }
    p += timecnt;
    const size_t chars = p + (size_t)typecnt * 6;
    z.types.resize(typecnt);
    for (uint32_t k = 0; k < typecnt; ++k) {
        z.types[k].off = (int32_t)_be32(b, p + 6 * (size_t)k);
        z.types[k].dst = b[p + 6 * (size_t)k + 4] != 0;
        uint8_t ai = (uint8_t)b[p + 6 * (size_t)k + 5];
        if (ai >= charcnt) return false;
        size_t e = chars + ai; while (e < chars + charcnt && b[e] != '\0') e++;
        z.types[k].abbr = b.substr(chars + ai, e - (chars + ai));
    }
    for (size_t k = 1; k < z.at.size(); ++k) if (z.at[k] <= z.at[k - 1]) return false;
    p = chars + charcnt + isstd + isut;
    if (p < b.size() && b[p] == '\n') {
        size_t e = b.find('\n', p + 1);
        if (e != ::std::string::npos && e > p + 1) { z.rule = _parse_rule(b.substr(p + 1, e - p - 1)); if (!z.rule.valid) return false; }
    }
    return true;
}

const ZoneType& _type_at(const ZoneData& z, int64_t t) {
    if (z.at.empty() || t < z.at.front()) {
        if (z.at.empty() && z.rule.valid) return _rule_at(z.rule, t);
        return z.types[0];                                // RFC 8536 §3.2: before the first transition, type 0
    }
    if (t >= z.at.back() && z.rule.valid) return _rule_at(z.rule, t);
    size_t i = (size_t)(::std::upper_bound(z.at.begin(), z.at.end(), t) - z.at.begin()) - 1;
    return z.types[z.idx[i]];
}

// The zone's data, read once per zone. nullptr: not usable here (the caller falls back).
::std::shared_ptr<const ZoneData> _zone_data(const ::std::string& zone) {
    _check_zone(zone);
    static ::std::mutex m;
    static ::std::unordered_map<::std::string, ::std::shared_ptr<const ZoneData>> cache;
    const char* dir = ::getenv("TZDIR");
    const ::std::string path = ::std::string(dir && *dir ? dir : "/usr/share/zoneinfo") + "/" + zone;
    ::std::lock_guard<::std::mutex> lock(m);
    auto it = cache.find(path);
    if (it != cache.end()) return it->second;
    ::std::shared_ptr<const ZoneData> result;
    ::std::ifstream f(path, ::std::ios::binary);
    if (f.is_open()) {
        ::std::string bytes((::std::istreambuf_iterator<char>(f)), ::std::istreambuf_iterator<char>());
        auto z = ::std::make_shared<ZoneData>();
        if (bytes.size() <= (1u << 20) && _parse_tzif(bytes, *z)) result = z;
    }
    cache[path] = result;
    return result;
}

// Wall-clock fields → the instant, in the zone. A wall time that occurs twice (clocks
// going back) is the first of the two; one that does not occur (clocks going forward) is
// read with the offset in force before the change, as mktime does.
int64_t _wall_to_instant(const ZoneData& z, ::std::tm tm) {
    const int64_t wall = static_cast<int64_t>(::timegm(&tm));   // the fields as if UTC: no zone, no global state
    const int64_t before = _type_at(z, wall - 86400).off, after = _type_at(z, wall + 86400).off;
    const int64_t t1 = wall - before, t2 = wall - after;
    const bool ok1 = _type_at(z, t1).off == before, ok2 = _type_at(z, t2).off == after;
    if (ok1 && ok2) return ::std::min(t1, t2);
    if (ok1) return t1;
    if (ok2) return t2;
    return t1;
}
}  // namespace

::std::string Date::formatSpecZone(const ::std::string& spec, const ::std::string& zone) const {
    if (auto z = _zone_data(zone)) {
        const ZoneType type = _type_at(*z, _secs());
        ::time_t wall = static_cast<::time_t>(_secs() + type.off);
        ::std::tm tm_buf;
        gmtime_r(&wall, &tm_buf);                         // the zone's wall-clock fields
        tm_buf.tm_isdst  = type.dst ? 1 : 0;
        tm_buf.tm_gmtoff = static_cast<long>(type.off);   // %z
        tm_buf.tm_zone   = type.abbr.c_str();             // %Z
        return _strftime_string(spec, tm_buf);
    }
    ::time_t tt = static_cast<::time_t>(_secs());
    return _with_tz(zone, [&]() -> ::std::string {
        ::std::tm tm_buf;
        localtime_r(&tt, &tm_buf);
        return _strftime_string(spec, tm_buf);
    });
}

::std::optional<Date> Date::parseFormatZone(const ::std::string& s, const ::std::string& fmt, const ::std::string& zone) {
    auto z = _zone_data(zone);
    if (z) {
        ::std::tm tm = {};
        const char* end = ::strptime(s.c_str(), fmt.c_str(), &tm);
        if (end == nullptr || *end != '\0') return ::std::nullopt;   // no match, or trailing text
        if (tm.tm_mday == 0) tm.tm_mday = 1;
        if (!_tm_date_exists(tm)) return ::std::nullopt;             // M-3
        return _at(_wall_to_instant(*z, tm));
    }
    return _with_tz(zone, [&]() -> ::std::optional<Date> {
        ::std::tm tm = {};
        tm.tm_isdst = -1;  // let the zone decide whether DST is in effect
        const char* end = ::strptime(s.c_str(), fmt.c_str(), &tm);
        if (end == nullptr || *end != '\0') return ::std::nullopt;   // no match, or trailing text
        if (tm.tm_mday == 0) tm.tm_mday = 1;
        if (!_tm_date_exists(tm)) return ::std::nullopt;
        ::time_t tt = ::mktime(&tm);  // interprets tm in the active TZ
        return _at(static_cast<int64_t>(tt));
    });
}

Date Date::ymdhmsZone(int64_t y, int64_t mo, int64_t d, int64_t h, int64_t mi, int64_t s, const ::std::string& zone) {
    _check_components(y, mo, d, h, mi, s);
    ::std::tm tm_buf = {};
    tm_buf.tm_year = static_cast<int>(y - 1900);
    tm_buf.tm_mon  = static_cast<int>(mo - 1);
    tm_buf.tm_mday = static_cast<int>(d);
    tm_buf.tm_hour = static_cast<int>(h);
    tm_buf.tm_min  = static_cast<int>(mi);
    tm_buf.tm_sec  = static_cast<int>(s);
    if (auto z = _zone_data(zone)) return _at(_wall_to_instant(*z, tm_buf));
    return _with_tz(zone, [&]() -> Date {
        tm_buf.tm_isdst = -1;
        ::time_t tt = ::mktime(&tm_buf);
        return _at(static_cast<int64_t>(tt));
    });
}

}  // namespace Yeet::Foundation::Time
