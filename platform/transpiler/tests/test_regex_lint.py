#!/usr/bin/env python3
"""
test_regex_lint.py — the build warning for a [String matches:] pattern that is slow on
long input.

  * regex_lint.slow_all_matches / describe: which literal patterns are reported;
  * the warning itself, end to end through `yeetc.py check`: where it appears, what it
    says about where the string came from, and where it stays silent.

Pure Python plus `yeetc.py check` subprocesses (no g++).
"""
import os
import shutil
import subprocess
import sys
import tempfile
import time

_HERE = os.path.dirname(os.path.abspath(__file__))
_TRANSPILER = os.path.dirname(_HERE)
_PLATFORM = os.path.dirname(_TRANSPILER)
sys.path.insert(0, _PLATFORM)
sys.path.insert(0, _HERE)
from _report import Reporter
from transpiler import regex_lint

YEETC = os.path.join(_TRANSPILER, "yeetc.py")
R = Reporter("Regex lint (matches: patterns that are quadratic on long input)")

# ── the pattern check ──────────────────────────────────────────────────────────────
R.section("patterns that are reported")
SLOW = [r"\d+x|\d", r".*b|a", r"a*b|a", r"(?:a|aa)*c|a", r"(?:\w+=)?\w", r"a*?b|a", r"/\d+x|\d/i", r"\s*;|\s"]
for pat in SLOW:
    R.record(pat, regex_lint.slow_all_matches(pat) is not None, repr(regex_lint.slow_all_matches(pat)))

R.section("patterns that are not")
FINE = [r"\d+", r"\w+@\w+", r"\d+x|\d+", r"[ab]*[ab]|[ab]", r"a", r"(\d+)\.(\d+)\.(\d+)", r"/^\s*(\w+)\s*=\s*(.*)$/m",
        r"\s+", r"https?://[^\s]+", r"[A-Za-z0-9._%+-]+@[A-Za-z0-9.-]+\.[A-Za-z]{2,}", r"\b\d{3}-\d{4}\b", r"", r"a|b|c",
        r"(a|b)*c", r"\d{1,3}(?:,\d{3})*"]
for pat in FINE:
    R.record(pat or "(empty)", regex_lint.slow_all_matches(pat) is None, repr(regex_lint.slow_all_matches(pat)))

R.section("what it cannot examine is not reported, and nothing raises")
for pat in [r"(?=a)b", r"(a)\1", r"(?<n>a)", r"a{", r"[a", r"(a", r"a)", r"*a", "\\", r"a{1000}b|a", "(" * 200 + "a" + ")" * 200 + "+b|a"]:
    try:
        got = regex_lint.describe(pat)
        ok = got is None or isinstance(got, str)
    except Exception as e:                              # noqa: BLE001 — the point of the test
        ok, got = False, repr(e)
    R.record(pat[:40], ok, repr(got))

R.section("the description names an input that shows it")
d = regex_lint.describe(r"\d+x|\d")
R.record("a run of a digit is named", d is not None and 'a long run of "1"' in d and "square" in d, repr(d))

R.section("it is cheap")
t0 = time.time()
for pat in SLOW + FINE:
    regex_lint.slow_all_matches(pat)
elapsed = time.time() - t0
R.record(f"{len(SLOW) + len(FINE)} patterns in under 3 s ({elapsed:.2f} s)", elapsed < 3.0, f"{elapsed:.2f}s")

# ── end to end ─────────────────────────────────────────────────────────────────────
R.section("the build warning")
PROGRAM = r'''import Yeet.Foundation.OS: File;

class App {
    + (void) main {
        String text = [File readAll:"/etc/hostname"];
        MatchResult a = [text matches:"\\d+x|\\d"];
        String fixed = "abc";
        MatchResult b = [fixed matches:"\\d+x|\\d"];
        MatchResult c = [text matches:"\\d+"];
        MatchResult d = ["123" matches:"\\d+x|\\d"];
        MatchResult e = [[text trimmed] matches:"(?:\\w+=)?\\w"];
        [App scan:text];
    }

    + (void) scan:(String)given {
        MatchResult f = [given matches:"a*b|a"];
    }
}
'''
root = tempfile.mkdtemp(prefix="yeet_regex_lint_")
try:
    with open(os.path.join(root, "main.yeet"), "w") as fh:
        fh.write(PROGRAM)
    res = subprocess.run([sys.executable, YEETC, "check", "main.yeet"], cwd=root, capture_output=True, text=True, timeout=300)
    out = res.stdout + res.stderr
    lines = [ln for ln in out.splitlines() if "can be very slow on long input" in ln]

    def at(line_no):
        return next((ln for ln in lines if f"main.yeet:{line_no}:" in ln), "")

    R.record("`check` still succeeds: a warning, not an error", res.returncode == 0, out[-600:])
    R.record("a risky pattern on a string read from a file is reported, with the read named",
             "\\d+x|\\d" in at(6) and "comes from [File readAll:]" in at(6), at(6) or out[-600:])
    R.record("the read is found through a transformation of it ([[text trimmed] matches:…])",
             "(?:\\w+=)?\\w" in at(11) and "comes from [File readAll:]" in at(11), at(11) or out[-600:])
    R.record("a parameter is reported without a source (its origin is not known here)",
             "a*b|a" in at(16) and "comes from" not in at(16), at(16) or out[-600:])
    R.record("a local that holds a literal is not reported", at(8) == "", at(8))
    R.record("a harmless pattern is not reported", at(9) == "", at(9))
    R.record("a literal receiver is not reported", at(10) == "", at(10))
    R.record("exactly three warnings", len(lines) == 3, "\n".join(lines))
    R.record("the hint says what to do", all("limit the string's length before matching" in ln for ln in lines), "\n".join(lines))
finally:
    shutil.rmtree(root, ignore_errors=True)

sys.exit(R.finish())
