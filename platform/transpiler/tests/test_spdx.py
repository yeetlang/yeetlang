#!/usr/bin/env python3
"""
test_spdx.py — every shipped runtime source carries the SPDX license line.

The runtime inlines into the programs people build, so each shipped source
declares its license in place: a one-line SPDX header,
`SPDX-License-Identifier: GPL-3.0-or-later WITH Yeet-Runtime-Library-Exception-1.0`
(LICENSING.md). This suite guards that claim — if a future edit drops the line
from a shipped file, or a new shipped file lands without it, the gate goes red
instead of the marker drifting silently.

Scope: the C++ and Yeet sources under platform/modules/** that ship as a
module's runtime surface — including the generated `.yeeti` interface files
(extern/interfaces/), which are the Yeet surface of a module's native modules and
ship with it — plus platform/Testing.yeet and platform/Coverage.yeet. Test,
parked and live-harness files (tests/, parked/, live/) are not part of the
runtime and are covered by the repository LICENSE without a per-file marker.

(`.yeeti` is checked explicitly: it does not end in `.yeet`, so the str.endswith
test below would otherwise skip it. The files are generated — wad_interface.py
emits the line for the reserved `Yeet` namespace — so a regenerate keeps it.)

Pure Python, no g++: the transpiler layer of run_all_tests.py.
"""
import os
import sys

_HERE = os.path.dirname(os.path.abspath(__file__))
_PLATFORM = os.path.dirname(os.path.dirname(_HERE))
sys.path.insert(0, _HERE)
from _report import Reporter  # noqa: E402

SPDX = "SPDX-License-Identifier: GPL-3.0-or-later WITH Yeet-Runtime-Library-Exception-1.0"
EXTS = (".h", ".cpp", ".yeet", ".yeeti")
SKIP_DIRS = {"tests", "parked", "live"}

R = Reporter("SPDX headers          (every shipped runtime source carries the license line)")


def runtime_sources():
    for dp, dns, fns in os.walk(os.path.join(_PLATFORM, "modules")):
        dns[:] = [d for d in dns if d not in SKIP_DIRS]
        for fn in fns:
            if fn.endswith(EXTS):
                yield os.path.join(dp, fn)
    for name in ("Testing.yeet", "Coverage.yeet"):
        p = os.path.join(_PLATFORM, name)
        if os.path.exists(p):
            yield p


files = sorted(runtime_sources())
# Guard against the walk going vacuous (a layout change finding nothing).
R.record("found runtime sources to check", len(files) > 50, f"found {len(files)}")

missing = [os.path.relpath(p, _PLATFORM) for p in files
           if SPDX not in open(p, encoding="utf-8").read()]
R.record("every shipped runtime source carries the SPDX line", not missing,
         "missing the line:\n  " + "\n  ".join(missing))

sys.exit(R.finish())
