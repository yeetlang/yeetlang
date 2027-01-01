#!/usr/bin/env python3
"""Ownership backends agree — the differential check as a gate suite.

The ownership analysis has two implementations that must give identical answers:
codegen.py (Python) and yeet_ownership/src/Own.yeet (native, preferred when built).
tests/ownership/diff_ownership.py runs both over every .yeet file in the repo and
compares decisions, reasons, notes and unresolved cycles. It existed but was not on
the gate; its single standing mismatch (OwnershipTests.yeet, Department/Manager) was
a real Python-side bug — `readonly` never counted as a Tier-2 const owner — that the
ARC suites could not see because the native binary was preferred.

Rule: when the native binary exists, mismatch=0 and native_err=0 are required.
When it does not (a fresh tree: products build after this stage), the check is
reported as skipped, loudly, and passes — the two-pass runs inside the ARC suites
still cover the Python path on their own.
"""
import os, sys, io, contextlib

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.abspath(os.path.join(HERE, "..", "..")))
sys.path.insert(0, HERE)
from _report import Reporter                                             # noqa: E402
from transpiler.codegen import _ownership_binary_path                    # noqa: E402

R = Reporter("Ownership backends    (native vs Python differential, mismatch=0)")


def test_native_and_python_ownership_agree_on_every_repo_file():
    binary = _ownership_binary_path()
    if not binary:
        print("  ⚠ native ownership binary not built (yeet_ownership/ownership_app) — "
              "differential check skipped; the ARC suites' python-forced pass still runs")
        return
    sys.path.insert(0, os.path.join(HERE, "ownership"))
    import diff_ownership                                                # noqa: E402
    out = io.StringIO()
    with contextlib.redirect_stdout(out):
        rc = diff_ownership.main()
    summary = [l for l in out.getvalue().splitlines() if l.startswith("ok=")]
    print("  " + (summary[-1] if summary else "(no summary line)"))
    if rc != 0:
        # show the mismatching files, not the whole run
        detail = [l for l in out.getvalue().splitlines() if l.startswith("MISMATCH") or l.startswith("NATIVE-ERR")]
        raise AssertionError("ownership backends diverge:\n  " + "\n  ".join(detail[:20]))


if __name__ == "__main__":
    R.run(test_native_and_python_ownership_agree_on_every_repo_file.__name__,
          test_native_and_python_ownership_agree_on_every_repo_file)
    sys.exit(R.finish())
