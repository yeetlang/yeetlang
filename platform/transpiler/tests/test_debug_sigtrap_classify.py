#!/usr/bin/env python3
"""
test_debug_sigtrap_classify.py — unit test for debug_session._breakpoint_hit_from_frame,
the recovery of a breakpoint hit with no attached id.

A breakpoint set on an already-running process can reach the session, under load,
before lldb-dap resolves the trap — with no breakpoint id attached. It surfaces two
ways: a bare `signal SIGTRAP` (reason "exception", misread as a signal), or reason
"breakpoint" with an empty hit. In both the program is stopped exactly on the
breakpoint line. The race reproduces only under load, so this test does not drive a
live engine: it feeds the recovery synthetic stop kinds + frames and pins,
deterministically, that

  * a bare SIGTRAP on a verified breakpoint line recovers that breakpoint's number
    (so the DAP report becomes reason "breakpoint" with the id),
  * a "breakpoint" stop with no id on a verified breakpoint line recovers the id too,
  * every other signal (SIGSEGV, SIGABRT, …) is left a signal,
  * a SIGTRAP away from any breakpoint line is left a signal,
  * an unverified breakpoint on the line does not match,
  * no readable Yeet frame means no guess,
  * a non-breakpoint, non-signal stop (step/pause/entry) is never touched.

This complements the integration case in test_debug_server.py ("a breakpoint set
while the program runs takes effect"), which exercises the whole path but can only
hit the race under parallel load.
"""
import os
import sys

_HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, _HERE)
sys.path.insert(0, os.path.dirname(os.path.dirname(_HERE)))
from _report import Reporter

from transpiler.debug_session import DebugSession, Breakpoint

R = Reporter("Debug SIGTRAP classify (debugger: a breakpoint hit with no id is recovered from the frame)")


class _FakeFrame:
    """Just the three attributes _breakpoint_hit_from_frame reads off a Frame."""
    def __init__(self, path, line, is_yeet=True):
        self.path = path
        self.line = line
        self.is_yeet = is_yeet


def _session():
    """A DebugSession with no engine: __new__ skips __init__, and we set only the
    breakpoint bookkeeping the recovery touches (`self.breakpoints` → `self._bps`)."""
    s = DebugSession.__new__(DebugSession)
    s._bps = []
    return s


def _bp(session, number, path, line, verified=True, actual_line=None):
    bp = Breakpoint(number, path, line)
    bp.verified = verified
    bp.actual_line = actual_line if actual_line is not None else (line if verified else None)
    session._bps.append(bp)
    return bp


def _call(session, stop_kind, description, body, frames):
    return session._breakpoint_hit_from_frame(stop_kind, description, body, frames)


SRC = "/work/app.yeet"

# ── a stop with no id on a verified breakpoint line → that breakpoint ───────
R.section("a breakpoint hit with no id on a verified breakpoint line is recovered")

s = _session(); _bp(s, 7, SRC, 37)
R.record("a bare SIGTRAP on the breakpoint line recovers [bp.number]",
         _call(s, "signal", "signal SIGTRAP", {}, [_FakeFrame(SRC, 37)]) == [7],
         "signal SIGTRAP @37")

s = _session(); _bp(s, 3, SRC, 37)
R.record("reason-exception SIGTRAP carried only in body.text is recovered too",
         _call(s, "signal", "", {"text": "signal SIGTRAP"}, [_FakeFrame(SRC, 37)]) == [3],
         "text SIGTRAP @37")

s = _session(); _bp(s, 5, SRC, 37)
R.record("a `breakpoint` stop with no hitBreakpointId recovers the id from the frame",
         _call(s, "breakpoint", "", {}, [_FakeFrame(SRC, 37)]) == [5],
         "reason breakpoint, empty hit @37")

s = _session(); _bp(s, 9, SRC, 36, actual_line=37)        # asked 36, landed 37 (where the frame is)
R.record("matches the engine's resolved line (actual_line), not only the asked line",
         _call(s, "signal", "signal SIGTRAP", {}, [_FakeFrame(SRC, 37)]) == [9],
         "actual_line 37")

s = _session(); _bp(s, 4, SRC, 37)
frames = [_FakeFrame("/usr/lib/libc.so", 0, is_yeet=False), _FakeFrame(SRC, 37)]
R.record("the top Yeet frame is matched even with a runtime frame innermost",
         _call(s, "signal", "signal SIGTRAP", {}, frames) == [4], "runtime frame innermost")

# ── signals and lines that must NOT be reclassified ─────────────────────────
R.section("only SIGTRAP (or an engine `breakpoint`), only at a known breakpoint line")

for sig in ("signal SIGSEGV", "signal SIGABRT", "signal SIGILL", "signal SIGBUS", "signal SIGFPE"):
    s = _session(); _bp(s, 1, SRC, 37)
    R.record(f"{sig} on a breakpoint line is left a signal ([] returned)",
             _call(s, "signal", sig, {}, [_FakeFrame(SRC, 37)]) == [], sig)

s = _session(); _bp(s, 1, SRC, 37)
R.record("a SIGTRAP not on a breakpoint line is left a signal",
         _call(s, "signal", "signal SIGTRAP", {}, [_FakeFrame(SRC, 99)]) == [], "line 99")

s = _session(); _bp(s, 1, SRC, 37)
R.record("a SIGTRAP on the same line number in another file is left a signal",
         _call(s, "signal", "signal SIGTRAP", {}, [_FakeFrame("/work/other.yeet", 37)]) == [], "other file")

s = _session(); _bp(s, 1, SRC, 37, verified=False)
R.record("an unverified breakpoint on the line does not match",
         _call(s, "signal", "signal SIGTRAP", {}, [_FakeFrame(SRC, 37)]) == [], "unverified")

s = _session(); _bp(s, 7, SRC, 37)
R.record("no Yeet frame on the stack means no breakpoint is guessed",
         _call(s, "signal", "signal SIGTRAP", {}, []) == []
         and _call(s, "breakpoint", "", {}, [_FakeFrame("/usr/lib/libc.so", 0, is_yeet=False)]) == [],
         "no yeet frame")

s = _session(); _bp(s, 7, SRC, 37)
R.record("a non-breakpoint, non-signal stop (step/pause/entry) is never touched",
         _call(s, "step", "", {}, [_FakeFrame(SRC, 37)]) == []
         and _call(s, "pause", "", {}, [_FakeFrame(SRC, 37)]) == []
         and _call(s, "entry", "", {}, [_FakeFrame(SRC, 37)]) == [],
         "step/pause/entry")

raise SystemExit(R.finish())
