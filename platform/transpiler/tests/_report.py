#!/usr/bin/env python3
"""
_report.py — shared reporting for the Yeet Python test suites.

Every suite renders results the same way and emits the same machine-readable
summary line, so run_all_tests.py can aggregate real per-test totals instead of
only suite-level pass/fail.

Usage in a suite:

    from _report import Reporter

    R = Reporter("Codegen unit tests")
    R.ok("string literal")
    R.fail("nil coalescing", "expected ?? lowering, got <none>")
    R.skip("mysql roundtrip", "no server")
    ...
    raise SystemExit(R.finish())

Sections (optional, for suites that group checks):

    R.section("R1  module identity")
    R.ok("ast_nodes importable")

Output is colorized only on a TTY (and never when NO_COLOR is set). When stdout
is not a TTY — e.g. captured by run_all_tests.py — a final summary line is
printed for the parent to parse:

    ##YEETTEST passed=12 failed=1 skipped=0 title="Codegen unit tests"
"""

import os
import re
import sys
import time

WIDTH = 72
_MARKER = "##YEETTEST"


def _use_colour(stream) -> bool:
    if os.environ.get("NO_COLOR"):
        return False
    if os.environ.get("FORCE_COLOR"):
        return True
    return hasattr(stream, "isatty") and stream.isatty()


class Reporter:
    """Collects pass/fail/skip results and renders them consistently."""

    def __init__(self, title: str, width: int = WIDTH, stream=None):
        self.title = title
        self.width = width
        self.stream = stream or sys.stdout
        self.colour = _use_colour(self.stream)
        self.passed: list = []
        self.failed: list = []     # list of (name, detail)
        self.skipped: list = []    # list of (name, reason)
        self.n_left_out_ = 0       # of the skips, those left out by the module selection
        self._start = time.time()
        self._header()

    # ── colour helpers ────────────────────────────────────────────────────────

    def _c(self, code: str, text: str) -> str:
        return f"\033[{code}m{text}\033[0m" if self.colour else text

    def _green(self, t): return self._c("1;32", t)
    def _red(self, t):   return self._c("1;31", t)
    def _yellow(self, t): return self._c("1;33", t)
    def _dim(self, t):   return self._c("2", t)
    def _bold(self, t):  return self._c("1", t)

    def _print(self, *args):
        print(*args, file=self.stream)

    # ── structure ──────────────────────────────────────────────────────────────

    def _header(self):
        self._print()
        self._print("─" * self.width)
        self._print(f"  {self._bold(self.title)}")
        self._print("─" * self.width)

    def section(self, title: str):
        """Print a subheader to group related checks."""
        self._print()
        self._print(f"  {self._dim('──')} {title}")

    def info(self, msg: str):
        """A neutral, indented progress line (e.g. a setup phase)."""
        self._print(f"  {self._dim(msg)}")

    # ── result recording ────────────────────────────────────────────────────────

    def ok(self, name: str):
        self.passed.append(name)
        self._print(f"  {self._green('✓')} {name}")
        return True

    def fail(self, name: str, detail: str = ""):
        # A program refused because it imports a module the selection excludes is
        # not part of this platform build: left out, not failed (module selection
        # design §3.8). Only the compiler's own refusal counts, and only for a
        # module the selection really excludes, so with no selection file this
        # never applies.
        mods = _excluded_in(detail)
        if mods:
            return self.leave_out(name, mods)
        self.failed.append((name, detail))
        self._print(f"  {self._red('✗')} {name}")
        if detail:
            for line in str(detail).splitlines() or [""]:
                self._print(f"      {self._dim(line)}")
        return False

    def skip(self, name: str, reason: str = ""):
        self.skipped.append((name, reason))
        suffix = f"  ({reason})" if reason else ""
        self._print(f"  {self._yellow('~')} {name}{self._dim(suffix)}")
        return None

    def left_out(self, name: str, source: str) -> bool:
        """True (and recorded) when `source` needs a module the selection excludes:
        that test is not part of this platform build, so it is left out by name with
        the module named (module selection design §3.8). It is counted with the
        skips in the summary marker and listed apart in the footer. With no
        selection file this is always False, so a full build leaves nothing out."""
        mods = _uses_excluded(source)
        if not mods:
            return False
        self.leave_out(name, mods)
        return True

    def leave_out(self, name: str, modules) -> None:
        """Record `name` as left out because it needs the excluded `modules`
        (from left_out, or a LeftOut raised by require_selected)."""
        reason = _excluded_note(list(modules))
        self.skipped.append((name, "left out — " + reason))
        self.n_left_out_ += 1
        self._print(f"  {self._yellow('–')} {name}{self._dim('  (left out — ' + reason + ')')}")

    def record(self, name: str, passed: bool, detail: str = ""):
        """Convenience: route a boolean result through ok()/fail()."""
        return self.ok(name) if passed else self.fail(name, detail)

    def run(self, name: str, fn):
        """Run fn(); record pass on no exception, fail with the message on one.

        Lets assert-based checks flow through the same accounting.
        """
        try:
            fn()
        except LeftOut as e:
            return self.leave_out(name, e.modules)
        except Exception as e:  # noqa: BLE001 — report any failure uniformly
            return self.fail(name, f"{type(e).__name__}: {e}")
        return self.ok(name)

    # ── counts / summary ─────────────────────────────────────────────────────────

    @property
    def n_passed(self) -> int:
        return len(self.passed)

    @property
    def n_failed(self) -> int:
        return len(self.failed)

    @property
    def n_skipped(self) -> int:
        return len(self.skipped)

    def finish(self) -> int:
        """Print the footer (+ machine-readable line when captured). Returns the
        process exit code: 0 if nothing failed, else 1."""
        elapsed = time.time() - self._start
        total = self.n_passed + self.n_failed + self.n_skipped

        self._print()
        self._print("─" * self.width)
        parts = [
            f"passed: {self.n_passed}",
            f"failed: {self.n_failed}",
        ]
        if self.n_skipped - self.n_left_out_:
            parts.append(f"skipped: {self.n_skipped - self.n_left_out_}")
        if self.n_left_out_:
            parts.append(f"left out: {self.n_left_out_} (excluded modules)")
        parts.append(f"total: {total}")
        line = "   ".join(parts)
        line = self._green(line) if self.n_failed == 0 else self._red(line)
        self._print(f"  {line}   ({elapsed:.1f}s)")

        if self.n_failed:
            self._print()
            self._print(f"  {self._red('Failed:')}")
            for name, _ in self.failed:
                self._print(f"    {self._red('✗')} {name}")
        self._print("─" * self.width)
        self._print()

        # When captured (piped), emit a parseable summary for run_all.
        if not (hasattr(self.stream, "isatty") and self.stream.isatty()):
            safe_title = self.title.replace('"', "'")
            self._print(
                f'{_MARKER} passed={self.n_passed} failed={self.n_failed} '
                f'skipped={self.n_skipped} title="{safe_title}"'
            )

        return 0 if self.n_failed == 0 else 1


# ── the module selection (module selection design §3.8) ─────────────────────────

def _platform_dirs():
    import os as _os, sys as _sys
    here = _os.path.dirname(_os.path.abspath(__file__))
    tr = _os.path.dirname(here)
    if tr not in _sys.path:
        _sys.path.insert(0, tr)
    import platform_dirs
    return platform_dirs


def load_platform_dirs():
    """platform_dirs (platform/transpiler/platform_dirs.py), importable from any suite:
    present_roots() for the tree's source, module_roots() for what builds (§3.10)."""
    return _platform_dirs()


def _uses_excluded(source):
    return _platform_dirs().uses_excluded(source)


_EXCLUDED_MSG = re.compile(r"module '([A-Za-z0-9.]+)' is excluded from this platform build")


def _excluded_in(detail):
    """The excluded modules the compiler's refusal in `detail` names: [] unless
    the selection excludes them."""
    named = set(_EXCLUDED_MSG.findall(re.sub(r"\x1b\[[0-9;]*m", "", str(detail or ""))))
    if not named:
        return []
    excl = set(_platform_dirs().selection()["excluded"])
    return sorted(named & excl)


class LeftOut(Exception):
    """Raised by require_selected inside a test: the program it builds needs a
    module the selection excludes. Reporter.run, and a suite's own loop, record
    the test as left out (Reporter.leave_out) rather than failed."""
    def __init__(self, modules):
        self.modules = list(modules)
        super().__init__(_excluded_note(self.modules))


def require_selected(source):
    """Raise LeftOut when `source` needs an excluded module; else return it.
    Never raises with no selection file."""
    mods = _uses_excluded(source)
    if mods:
        raise LeftOut(mods)
    return source


def _excluded_note(mods):
    return _platform_dirs().excluded_note(mods)


# ── parsing helper for run_all_tests.py ─────────────────────────────────────────

_SUMMARY_RE = re.compile(
    r'^' + re.escape(_MARKER) +
    r' passed=(\d+) failed=(\d+) skipped=(\d+)(?: title="(.*)")?\s*$'
)


def parse_summary(text: str):
    """Return (passed, failed, skipped, title) from the last summary marker in
    `text`, or None if the suite emitted no marker."""
    found = None
    for line in text.splitlines():
        m = _SUMMARY_RE.match(line.strip())
        if m:
            found = (int(m.group(1)), int(m.group(2)), int(m.group(3)), m.group(4) or "")
    return found


# ── emitted-text pins and the receiver null check ───────────────────────────────
# a send or property access on a program object is
# emitted as `::Yeet::Core::yeet_nn(<recv>, "Type", "sel")->…`. Suites that pin the
# SHAPE of emitted C++ (the operator, the routing, the lane hop, the optional
# lowering) read it through this, so `t->count()` still names what they are about;
# the check itself is pinned in test_codegen ("P2-7 — …") and run in
# AuditRegressionTests.yeet.
import re as _re
_NN_CALL = _re.compile(r'::Yeet::Core::yeet_nn\(([^()]*?), "[^"]*", "[^"]*"\)')


def without_nil_checks(cpp):
    """`::Yeet::Core::yeet_nn(<recv>, "Type", "sel")` -> `<recv>`, innermost first."""
    prev = None
    while prev != cpp:
        prev = cpp
        cpp = _NN_CALL.sub(r"\1", cpp or "")
    return cpp
