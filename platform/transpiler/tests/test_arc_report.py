#!/usr/bin/env python3
"""
test_arc_report.py — ARC Gap C: cycle reporting & CI enforcement

Drives the real `yeetc.py` CLI and checks:
  - unresolved cycles are aggregated into one end-of-build report section
    (not scattered per-edge warnings);
  - `--cycle-report` dumps the full inferred ownership graph (edges + decisions);
  - `--strict-cycles` turns unresolved cycles into a non-zero exit (for CI),
    while an auto-resolved cycle or a clean program still exits zero.

    python3 test_arc_report.py
    python3 test_arc_report.py -v
"""

import os, sys, subprocess, tempfile

_HERE = os.path.dirname(os.path.abspath(__file__))
_YEETC = os.path.join(_HERE, "..", "yeetc.py")

VERBOSE = "-v" in sys.argv
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from _report import Reporter
R = Reporter("ARC cycle reporting   (aggregated report + CI flags, Gap C)")

# A 3-node cycle of plain scalar refs: genuinely ambiguous, left unresolved.
AMBIGUOUS = (
    "class A { B? b; - initWithB:(B)x { self.b = x; } }\n"
    "class B { C? c; - initWithC:(C)x { self.c = x; } }\n"
    "class C { A? a; - initWithA:(A)x { self.a = x; } }\n"
    "class Main { + (void) main { [[Console stdout] writeText:\"hi\"]; } }\n"
)
# A typed container/item cycle: auto-resolved (not unresolved).
RESOLVED = (
    "class Zoo { Array#Beast all; - init { self.all = @[]; } }\n"
    "class Beast { Zoo? z; - init { self.z = null; } }\n"
    "class Main { + (void) main { [[Console stdout] writeText:\"hi\"]; } }\n"
)
CLEAN = "class Main { + (void) main { [[Console stdout] writeText:\"ok\"]; } }\n"


def emit(src, *flags):
    """Run `yeetc emit src -o out [flags]`; return (returncode, stderr)."""
    with tempfile.TemporaryDirectory() as d:
        yf = os.path.join(d, "in.yeet")
        cf = os.path.join(d, "out.cpp")
        with open(yf, "w") as f:
            f.write(src)
        r = subprocess.run(
            [sys.executable, _YEETC, "emit", yf, "-o", cf, *flags],
            capture_output=True, text=True)
        return r.returncode, r.stderr


def check(name, fn):
    return R.run(name, fn)


def test_aggregated_report_lists_the_cycle():
    rc, err = emit(AMBIGUOUS)
    assert rc == 0, rc
    assert "could not be auto-resolved" in err, err   # single aggregated header
    assert "cycle among [A, B, C]" in err, err          # the cycle is listed


def test_aggregated_report_is_one_section():
    # Exactly one header line, regardless of how many edges are involved.
    _, err = emit(AMBIGUOUS)
    headers = [ln for ln in err.splitlines() if "could not be auto-resolved" in ln]
    assert len(headers) == 1, headers


def test_cycle_report_dumps_graph():
    rc, err = emit(AMBIGUOUS, "--cycle-report")
    assert rc == 0, rc
    assert "Inferred ownership graph" in err, err
    assert "A.b -> B" in err, err            # edges with decisions
    assert "Unresolved cycles: 1" in err, err


def test_strict_cycles_fails_on_unresolved():
    rc, err = emit(AMBIGUOUS, "--strict-cycles")
    assert rc != 0, (rc, err)
    assert "unresolved retain cycle" in err, err


def test_strict_cycles_passes_when_resolved():
    # The typed container/item cycle is auto-broken, so strict mode is happy.
    rc, _ = emit(RESOLVED, "--strict-cycles")
    assert rc == 0, rc


def test_strict_cycles_passes_on_clean_program():
    rc, _ = emit(CLEAN, "--strict-cycles")
    assert rc == 0, rc


if __name__ == "__main__":
    for fn in (
        test_aggregated_report_lists_the_cycle,
        test_aggregated_report_is_one_section,
        test_cycle_report_dumps_graph,
        test_strict_cycles_fails_on_unresolved,
        test_strict_cycles_passes_when_resolved,
        test_strict_cycles_passes_on_clean_program,
    ):
        check(fn.__name__, fn)
    sys.exit(R.finish())
