#!/usr/bin/env python3
"""
test_bench_fixtures.py — every scorecard fixture is a valid program today.

Why this suite exists
---------------------
The scorecard's workloads (platform/bench/scorecard/workloads/**/*.yeet.in) are Yeet programs
with placeholders (@N@, @P@) that `yeet-platform bench run` fills in, builds and times. Nothing
in the gate built them, so when L2 made a method read with a dot an error (`text.length` →
`[text length]`), nine of them stopped compiling and only `bench run` found out,
recording them as skipped. This suite checks every fixture with the placeholders filled, so a
language change that breaks one fails here, in the transpiler phase, instead.

Pure Python: `yeetc.py check` per fixture, no g++.

    python3 test_bench_fixtures.py
"""

import os
import re
import shutil
import subprocess
import sys
import tempfile

_HERE = os.path.dirname(os.path.abspath(__file__))
_TRANSPILER = os.path.dirname(_HERE)
sys.path.insert(0, _HERE)
from _report import Reporter  # noqa: E402

R = Reporter("Bench fixtures        (every scorecard workload checks clean with its placeholders filled)")

WORKLOADS = os.path.join(os.path.dirname(_TRANSPILER), "bench", "scorecard", "workloads")
YEETC = os.path.join(_TRANSPILER, "yeetc.py")

fixtures = sorted(os.path.join(dp, f) for dp, _d, fs in os.walk(WORKLOADS) for f in fs if f.endswith(".yeet.in"))
if not fixtures:
    R.fail("there are scorecard fixtures to check", f"none under {WORKLOADS}")
    raise SystemExit(R.finish())

tmp = tempfile.mkdtemp(prefix="yeet_bench_fixtures_")
try:
    for path in fixtures:
        rel = os.path.relpath(path, WORKLOADS)
        with open(path, encoding="utf-8") as f:
            src = f.read()
        # every placeholder is a count (iterations, lanes): any small number fills it
        filled = re.sub(r"@[A-Z_]+@", "2", src)
        out = os.path.join(tmp, rel[:-len(".in")])
        os.makedirs(os.path.dirname(out), exist_ok=True)
        with open(out, "w", encoding="utf-8") as f:
            f.write(filled)
        p = subprocess.run([sys.executable, YEETC, "check", out], capture_output=True, text=True, timeout=300,
                           env=dict(os.environ, NO_COLOR="1"))
        text = (p.stdout + p.stderr)
        errors = [l.strip() for l in text.splitlines() if "✖" in l or "error" in l.lower() and "0 error" not in l]
        R.record(f"{rel} checks clean", p.returncode == 0, "\n".join(errors[:6]) or text[-800:])
finally:
    shutil.rmtree(tmp, ignore_errors=True)

raise SystemExit(R.finish())
