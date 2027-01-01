# Yeet.Foundation.Logging — a platform module (compulsory (Foundation))

A wad of native modules only, hosted by the platform (platform modules design v0.1). Yeet.Foundation.Logging is a Foundation module: part of the compulsory set (Core + Foundation, §7.4), always installed. Moved out of `platform/stdlib` in step P6, which emptied and removed the stdlib.

**Structured records.** `[log emit:ev level:LogLevel.Warn]` takes a `LogEvent` (`Yeet.Foundation.Observe`) instead of a string and writes it as one JSON object per line — `ts` (UTC, to the nanosecond), `time_unix_nano`, `level`, `logger`, `event`, `pid` / `tid` when switched on, then the event's fields. The threshold, the stream and the never-raises write are the text calls' own; one logger can carry both kinds of line. Logging depends on `Yeet.Foundation.Observe` for the event type.

`yeet test` runs its Yeet suites; `yeet-platform test Yeet.Foundation.Logging` runs them and `tests/cpp` against the scratch SDK; the gate runs both for every installed module.
