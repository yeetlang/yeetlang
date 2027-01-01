"""H6 check_blocking — every blocking stdlib selector carries `/// @blocking` (Homelane H6, §6.4).

Thin gate adapter over ../check_blocking.py (the clang call-graph verifier). A MISSING selector —
one that reaches a thread-parking primitive, is not marked @blocking, and is not waived in
platform/docs/blocking-waivers.json — is a finding that fails the gate. Settled waivers
(not-blocking / blocking-verified) and tracked `known-gap` entries produce no findings, so the gate
is green once the set is reconciled; the known gaps stay visible in `check_blocking`'s own report.
"""
import json
import os
import subprocess
import sys

import native_contract as nc

TOOL = "H6 check_blocking"
TITLE = "every blocking selector carries @blocking"
RULES = {
    "missing": "a selector reaches a thread-parking primitive but is not marked `/// @blocking` (§6.4) and is not waived",
    "tool": "check_blocking.py could not run (libclang binding missing? see its header)",
}

_CB = os.path.join(os.path.dirname(os.path.dirname(os.path.abspath(__file__))), "check_blocking.py")


def run(dirs, args=None):
    rep = nc.Report(TOOL, TITLE, RULES)
    try:
        r = subprocess.run([sys.executable, _CB, "--json"], capture_output=True, text=True)
    except Exception as e:
        rep.add("tool", "-", f"check_blocking could not run: {type(e).__name__}: {e}")
        return rep
    if not r.stdout:
        rep.add("tool", "-", (r.stderr.strip().splitlines() or ["check_blocking produced no output"])[-1])
        return rep
    try:
        data = json.loads(r.stdout)
    except Exception as e:
        rep.add("tool", "-", f"check_blocking output wasn't JSON: {e}")
        return rep
    for mod, disp, ev in data.get("missing", []):
        rep.add("missing", mod, f"{disp}: reaches {ev} but is not marked @blocking")
    return rep
