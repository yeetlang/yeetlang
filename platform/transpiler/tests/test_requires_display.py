#!/usr/bin/env python3
"""
test_requires_display.py — `[self requiresDisplay]`, the one skip a Yeet test has
(module selection design §6).

A test that needs a real window or real input calls [self requiresDisplay] first. With
no display (neither DISPLAY nor WAYLAND_DISPLAY set) the test stops there and is
reported as skipped, with the reason, and the run still succeeds. With a display the
test runs on, so its failures are failures.
"""
import os
import re
import shutil
import subprocess
import sys
import tempfile

_HERE = os.path.dirname(os.path.abspath(__file__))
_TRANSPILER = os.path.dirname(_HERE)
YEETC = os.path.join(_TRANSPILER, "yeetc.py")
sys.path.insert(0, _HERE)
from _report import Reporter  # noqa: E402

R = Reporter("requiresDisplay   (the one skip a Yeet test has, §6)")

SUITE = """class DisplayTests : YeetTest {
    - (void) testNeedsDisplay {
        [self requiresDisplay];
        [self assert:false message:"ran on past requiresDisplay"];
    }
    - (void) testPlain {
        [self assert:(1 == 1) message:"one"];
    }
}
"""


def run(display):
    d = tempfile.mkdtemp(prefix="yeet_reqdisp_")
    try:
        os.makedirs(os.path.join(d, "tests"))
        with open(os.path.join(d, "yeet.json"), "w") as f:
            f.write('{ "name": "rd", "namespace": "Test.RequiresDisplay" }\n')
        with open(os.path.join(d, "tests", "DisplayTests.yeet"), "w") as f:
            f.write(SUITE)
        env = {k: v for k, v in os.environ.items() if k not in ("DISPLAY", "WAYLAND_DISPLAY")}
        if display:
            env["DISPLAY"] = display
        p = subprocess.run([sys.executable, YEETC, "test"], cwd=d, env=env,
                           capture_output=True, text=True, timeout=600)
        return p.returncode, re.sub(r"\x1b\[[0-9;]*m", "", p.stdout + p.stderr)
    finally:
        shutil.rmtree(d, ignore_errors=True)


rc, out = run(None)
R.record("no display: the run succeeds", rc == 0, out[-800:])
R.record("... the test that needs one is reported as skipped, with the reason",
         re.search(r"–\s+testNeedsDisplay\s+skipped: no display", out) is not None, out[-800:])
R.record("... and the summary counts it apart", "1 passed  1 skipped (no display)" in out, out[-400:])
R.record("... the other test ran and passed", re.search(r"✓\s+testPlain", out) is not None, out[-400:])

rc, out = run(":99")
R.record("with a display the test runs on, so its failure fails the run",
         rc != 0 and "ran on past requiresDisplay" in out, out[-800:])

sys.exit(R.finish())
