// yeet_foundation_logging.h — Yeet Standard Library: Yeet.Foundation.Logging
// Yeet usage: import Yeet.Foundation.Logging: <names>;
//
// Leveled text logging to any Stream. The logger does exactly one job: take a
// level and a string, drop it if it is below the logger's threshold, decorate it
// with metadata the logger owns (timestamp, level, name, and optional pid /
// thread-id), and write one line to its output stream.
//
// Structured records: `emit:level:` takes an
// LogEvent (Yeet.Foundation.Observe) instead of a string and writes it as ONE JSON
// object per line — the same threshold, the same stream, the same never-raises
// write, with the timestamp (nanosecond), level and logger name as fields of the
// object rather than a text prefix. One logger can carry both kinds of line.
//
// There is no ambient/global logger: every Logger is explicitly constructed with
// a name and an output stream. For zero-config printing, use Console directly.
// SPDX-License-Identifier: GPL-3.0-or-later WITH Yeet-Runtime-Library-Exception-1.0
// Part of the Yeet Runtime Library: GPLv3 with the Yeet Runtime Library Exception
// (LICENSE.RUNTIME-EXCEPTION at the repository root). A program built with Yeet may
// include this code and be distributed under terms of its author's choice.
#pragma once

#include "yeet_core.h"   // Stream, ConsoleStream, YeetBytes
#include "yeet_foundation_observe.h"   // LogEvent (emit:level:)
#include <string>
#include <memory>
#include <mutex>
#include <atomic>
#include <cstdint>

// Yeet API breadcrumb macros — defined inline so this header is self-contained
// (no shared macro header, no Core changes), and AFTER the includes (R3 / §5.9):
// yeet_core.h and yeet_foundation_observe.h #undef them at their ends, so defining
// ours earlier would let that #undef remove it. No-ops in a normal build; the
// generator compiles with -DYEET_GENERATING to turn each into a
// [[clang::annotate(...)]] it reads from the Clang AST.
//
// Return nullability (null-safety, Option A): this module's stub sets
// "derive_ptr_nullability", so a return's nullability is carried by its C++ TYPE, not
// by a mark — a bare ::std::shared_ptr<T> return is nullable (Yeet sees `T?`); a
// ::Yeet::Core::NonNull<T> return is non-optional (`T`). The one factory, initWithName:outputStream:, always
// constructs its Logger (NonNull).
#if defined(YEET_GENERATING)
  #define YEET_API          [[clang::annotate("yeet:api")]]
  #define YEET_API_AS(sel)  [[clang::annotate("yeet:api:as=" sel)]]
#else
  #define YEET_API
  #define YEET_API_AS(sel)
#endif

namespace Yeet::Foundation::Logging {

class Logger;
using LoggerPtr = ::std::shared_ptr<Logger>;

// Severity thresholds. A Yeet enum (manifest.enums, via the stub's `enums`): written
// `LogLevel.Info` etc.; `setLevel:` takes it typed.
enum class LogLevel : int {
    /// The most detailed level, for tracing execution step by step.
    Debug = 0,
    /// Routine informational messages about normal operation.
    Info = 1,
    /// Something unexpected that is not yet a failure.
    Warn = 2,
    /// A failure in the current operation.
    Error = 3,
    /// A fatal condition from which the program cannot continue.
    Fatal = 4
};

/// @lane service
class Logger {
public:
    ::std::string _name;
    // Homelane phase 1 (HOMELANE-design §6.3): a Logger is a `service` — called from every lane — so
    // the three settings a setter writes while _log reads them on another thread are atomics (the
    // sink write below is already under _mu; before, these three were a benign race TSan reports).
    ::std::atomic<int64_t> _level{static_cast<int64_t>(LogLevel::Info)};   // default: info
    ::std::shared_ptr<::Yeet::Core::Stream> _out;
    ::std::atomic<bool> _show_pid{false};
    ::std::atomic<bool> _show_tid{false};
    ::std::atomic<bool> _write_failing{false};   // W-3: the stream's last write raised (reported once per outage)
    ::std::mutex _mu;

    Logger(::std::string name, ::std::shared_ptr<::Yeet::Core::Stream> out)
        : _name(::std::move(name)), _out(::std::move(out)) {}

    /// Create a logger writing to the given stream; level starts at info. A log call never raises: if the stream fails to write, the failure is reported once on stderr and the line is lost.
    YEET_API_AS("initWithName:outputStream:")
    static ::Yeet::Core::NonNull<Logger> initWithName(const ::std::string& name, ::std::shared_ptr<::Yeet::Core::Stream> out) {
        return ::std::make_shared<Logger>(name, out);
    }

    // ── inspection (exposed as .name / .level) ──
    /// The logger's name.
    YEET_API ::std::string get_name()  const { return _name; }
    /// The current threshold level.
    YEET_API LogLevel      get_level() const { return static_cast<LogLevel>(_level.load(::std::memory_order_relaxed)); }

    // ── configuration ──
    /// Set the threshold; messages below it are dropped.
    YEET_API void setLevel(LogLevel level) { _level.store(static_cast<int64_t>(level), ::std::memory_order_relaxed); }
    /// Include the process id in each line.
    YEET_API void setShowPid(bool on)       { _show_pid.store(on, ::std::memory_order_relaxed); }
    /// Include the thread id in each line.
    YEET_API void setShowThreadId(bool on)  { _show_tid.store(on, ::std::memory_order_relaxed); }

    // ── emit ──
    /// Log at debug level.
    YEET_API void debug(const ::std::string& m) { _log(static_cast<int64_t>(LogLevel::Debug), "DEBUG", m); }
    /// Log at info level.
    YEET_API void info (const ::std::string& m) { _log(static_cast<int64_t>(LogLevel::Info),  "INFO",  m); }
    /// Log at warn level.
    YEET_API void warn (const ::std::string& m) { _log(static_cast<int64_t>(LogLevel::Warn),  "WARN",  m); }
    /// Log at error level.
    YEET_API void error(const ::std::string& m) { _log(static_cast<int64_t>(LogLevel::Error), "ERROR", m); }
    /// Log at fatal level.
    YEET_API void fatal(const ::std::string& m) { _log(static_cast<int64_t>(LogLevel::Fatal), "FATAL", m); }

    // ── structured ──
    /// Write a structured event at the given level, as one JSON object on one line: `ts` (UTC, to the nanosecond), `time_unix_nano`, `level`, `logger`, `event` (the event's name), `pid` / `tid` when those are switched on, then the event's fields in the order they were set. The threshold applies as it does to text, and like every log call it never raises. A field named like one of the logger's own keys is written as `field.<name>`.
    YEET_API_AS("emit:level:") void emit(::std::shared_ptr<::Yeet::Foundation::Observe::LogEvent> event, LogLevel level);

private:
    void _log(int64_t lvl, const char* label, const ::std::string& msg);
    void _write(const ::std::string& line);
};

}  // namespace Yeet::Foundation::Logging

// The breadcrumb macros are module-local scaffolding; undefine them so the
// header leaves no unprefixed macro behind (native wad contract R3).
#undef YEET_API
#undef YEET_API_AS
