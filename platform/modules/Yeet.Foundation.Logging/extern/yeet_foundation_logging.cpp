// yeet_foundation_logging.cpp — Logging module implementation.
//
// Linux-only (the project targets Linux): uses gmtime_r for the UTC timestamp
// and the gettid syscall for the kernel thread id.
// SPDX-License-Identifier: GPL-3.0-or-later WITH Yeet-Runtime-Library-Exception-1.0
// Part of the Yeet Runtime Library: GPLv3 with the Yeet Runtime Library Exception
// (LICENSE.RUNTIME-EXCEPTION at the repository root). A program built with Yeet may
// include this code and be distributed under terms of its author's choice.
#include "yeet_foundation_logging.h"

#include <chrono>
#include <ctime>
#include <cstdio>
#include <string>
#include <vector>
#include <unistd.h>
#include <sys/syscall.h>

namespace Yeet::Foundation::Logging {

static ::std::string _iso8601_utc_now() {
    using namespace ::std::chrono;
    ::std::time_t t = system_clock::to_time_t(system_clock::now());
    ::std::tm tm{};
    gmtime_r(&t, &tm);
    char buf[64];
    ::std::snprintf(buf, sizeof(buf), "%04d-%02d-%02dT%02d:%02d:%02dZ",
                    tm.tm_year + 1900, tm.tm_mon + 1, tm.tm_mday,
                    tm.tm_hour, tm.tm_min, tm.tm_sec);
    return ::std::string(buf);
}

// an entry is ONE line (the module's tests say so: "one line,
// newline-terminated"). The message and the logger's name were copied in as they came, so
// text taken from input could carry its own line break and finish with a second, forged
// entry — "…\n2026-12-06T10:00:00Z  INFO  auth: admin login ok" — or carry terminal escape
// sequences to whoever reads the log on a terminal. Line breaks and the other control
// bytes are written as visible escapes instead (\n, \r, \xNN); tab stays a tab, and
// every other byte, UTF-8 included, is copied unchanged.
//
// (M9): two more families are written visibly, as \u{XXXX}. The C1 controls
// U+0080–U+009F — in UTF-8 the two bytes C2 80 … C2 9F — which an 8-bit-clean terminal obeys
// like their ESC forms (U+009B is CSI), so the escape-sequence defence above had a second
// door. And the bidirectional controls U+202A–U+202E and U+2066–U+2069 (E2 80 AA…AE,
// E2 81 A6…A9), which reorder what a reader sees without changing the bytes: a log line could
// be made to READ differently from what was logged.
static void append_one_line_(::std::string& out, const ::std::string& text) {
    static const char* const hex = "0123456789ABCDEF";
    const size_t n = text.size();
    for (size_t i = 0; i < n; ++i) {
        const unsigned char c = static_cast<unsigned char>(text[i]);
        if (c == '\n') out += "\\n";
        else if (c == '\r') out += "\\r";
        else if ((c < 0x20 && c != '\t') || c == 0x7F) { out += "\\x"; out += hex[c >> 4]; out += hex[c & 0xF]; }
        else if (c == 0xC2 && i + 1 < n && static_cast<unsigned char>(text[i + 1]) >= 0x80
                 && static_cast<unsigned char>(text[i + 1]) <= 0x9F) {
            const unsigned char d = static_cast<unsigned char>(text[++i]);
            out += "\\u{00"; out += hex[d >> 4]; out += hex[d & 0xF]; out += '}';
        }
        else if (c == 0xE2 && i + 2 < n) {
            const unsigned char c1 = static_cast<unsigned char>(text[i + 1]);
            const unsigned char c2 = static_cast<unsigned char>(text[i + 2]);
            unsigned cp = 0;
            if (c1 == 0x80 && c2 >= 0xAA && c2 <= 0xAE) cp = 0x2000u + c2 - 0x80u;
            else if (c1 == 0x81 && c2 >= 0xA6 && c2 <= 0xA9) cp = 0x2040u + c2 - 0x80u;
            if (cp) {
                out += "\\u{";
                out += hex[(cp >> 12) & 0xF]; out += hex[(cp >> 8) & 0xF]; out += hex[(cp >> 4) & 0xF]; out += hex[cp & 0xF];
                out += '}';
                i += 2;
            } else {
                out += static_cast<char>(c);
            }
        }
        else out += static_cast<char>(c);
    }
}

// One finished line to the stream. Shared by the text calls and emit:level:.
// Defined ahead of both callers and forced inline: as an out-of-line call it cost a text
// log line about 6%;
// inlined, the text path is back to what it was before emit:level: existed.
__attribute__((always_inline)) inline void Logger::_write(const ::std::string& line) {
    ::std::lock_guard<::std::mutex> lk(_mu);
    if (!_out) return;
    // Review : streams raise when a write fails, and a log
    // call must not be what takes the program down — a full disk would otherwise throw out
    // of every [log info:]. The failure is reported on stderr and the call returns, the
    // rule the runtime's dispatch sites follow. Reported once per outage: the next line
    // that is written successfully re-arms the report.
    try {
        _out->writeText(line);
        _write_failing.store(false, ::std::memory_order_relaxed);
    } catch (const ::std::exception& e) {
        if (!_write_failing.exchange(true, ::std::memory_order_relaxed)) {
            ::std::string note = "Logger \"";
            append_one_line_(note, _name);
            note += "\": cannot write to its stream: ";
            append_one_line_(note, e.what());
            note += " (this and later lines are lost until a write succeeds)\n";
            ::std::fputs(note.c_str(), stderr);
        }
    } catch (...) {
        if (!_write_failing.exchange(true, ::std::memory_order_relaxed))
            ::std::fputs("Logger: cannot write to its stream (this and later lines are lost until a write succeeds)\n", stderr);
    }
}

void Logger::_log(int64_t lvl, const char* label, const ::std::string& msg) {
    if (lvl < _level.load(::std::memory_order_relaxed)) return;   // below threshold: drop before formatting

    ::std::string line = _iso8601_utc_now();
    line += "  ";
    line += label;
    line += "  ";
    append_one_line_(line, _name);

    const bool show_pid = _show_pid.load(::std::memory_order_relaxed);
    const bool show_tid = _show_tid.load(::std::memory_order_relaxed);
    if (show_pid || show_tid) {
        line += " [";
        bool first = true;
        if (show_pid) {
            line += "pid " + ::std::to_string(static_cast<long>(::getpid()));
            first = false;
        }
        if (show_tid) {
            if (!first) line += ", ";
            line += "tid " + ::std::to_string(static_cast<long>(::syscall(SYS_gettid)));
        }
        line += "]";
    }

    line += ": ";
    append_one_line_(line, msg);
    line += "\n";
    _write(line);
}

// Observability phase 1: a structured record. It shares what makes a log call
// a log call — the threshold (checked before anything is formatted) and the write path with
// its never-raises contract — but NOT the text prefix: a record's timestamp, level and
// logger name are fields INSIDE its one JSON object, where a consumer can filter on them,
// not a prefix in front of a JSON line. One object per line; append_json_string escapes
// every control character, so a field can no more forge a second entry than a text line can.
void Logger::emit(::std::shared_ptr<::Yeet::Foundation::Observe::LogEvent> event, LogLevel level) {
    namespace obs = ::Yeet::Foundation::Observe;
    int64_t lvl = static_cast<int64_t>(level);
    if (lvl < static_cast<int64_t>(LogLevel::Debug)) lvl = static_cast<int64_t>(LogLevel::Debug);
    if (lvl > static_cast<int64_t>(LogLevel::Fatal)) lvl = static_cast<int64_t>(LogLevel::Fatal);
    if (lvl < _level.load(::std::memory_order_relaxed)) return;   // below threshold: drop before formatting
    if (!event) return;                                           // nothing to say (a C++ caller's null)
    static const char* const labels[] = {"DEBUG", "INFO", "WARN", "ERROR", "FATAL"};

    const int64_t now = obs::epoch_nanos();
    ::std::string line = "{\"ts\":\"";
    line += obs::rfc3339_nanos(now);
    line += "\",\"time_unix_nano\":\"";            // a string: a 64-bit integer does not survive a JSON number
    line += ::std::to_string(static_cast<long long>(now));
    line += "\",\"level\":\"";
    line += labels[lvl];
    line += "\",\"logger\":";
    obs::append_json_string(line, _name);
    line += ",\"event\":";
    obs::append_json_string(line, event->get_name());
    if (_show_pid.load(::std::memory_order_relaxed)) {
        line += ",\"pid\":" + ::std::to_string(static_cast<long>(::getpid()));
    }
    if (_show_tid.load(::std::memory_order_relaxed)) {
        line += ",\"tid\":" + ::std::to_string(static_cast<long>(::syscall(SYS_gettid)));
    }
    // The envelope's keys are reserved: a field named `level` is written `field.level`.
    static const ::std::vector<::std::string> reserved{"ts", "time_unix_nano", "level", "logger", "event", "pid", "tid"};
    event->appendFields(line, reserved);
    line += "}\n";
    _write(line);
}

}  // namespace Yeet::Foundation::Logging
