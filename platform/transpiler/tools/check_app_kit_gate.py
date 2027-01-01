#!/usr/bin/env python3
"""
check_app_kit_gate.py — K1 of the build-platform gate: the generated app kit
(app_kit/) is a fresh, self-consistent generation from the committed manifests.

It plugs into contract_report.py exactly like T1–T5 and O6 (a `run(dirs, a)` that
returns a native_contract.Report), so `yeet build-platform` runs it with the rest
of the gate. Two guarantees, mirroring O6's "committed == regenerated" drift check:

  stale      app_kit/ is NOT byte-identical to a fresh `gen_app_kit.py` run — the
             manifests (or docs/app_kit_src/) changed and the kit wasn't rebuilt.
             Fix: `python3 platform/transpiler/tools/gen_app_kit.py .` and commit.
  coldstart  the kit fails its own self-containment check (check_app_kit.py):
             a missing page, a count that disagrees with reference/census.md, or
             the size budget exceeded.
  missing    app_kit/ doesn't exist yet. Fix: run gen_app_kit.py once.

Pure Python — no clang and no SDK needed, so it runs in any environment (unlike
O6/T4/T5). It is a PLATFORM artifact check: it runs only when the gate is over the
platform's own modules (build-platform), and is a no-op for a third-party
`yeet wad check`, which neither owns nor ships the platform app kit.
"""

import os
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import native_contract as nc
import gen_app_kit
import check_app_kit

TOOL = "K1 check_app_kit"
TITLE = "app kit is a fresh, self-consistent generation (drift guarantee)"
RULES = {
    "stale": "app_kit/ is not what gen_app_kit.py regenerates — rebuild and commit it",
    "coldstart": "app_kit/ fails its self-containment check (completeness / consistency / budget)",
    "missing": "app_kit/ has not been generated — run gen_app_kit.py",
}


def _is_platform_run(dirs):
    """True when the gate is over the platform's own modules (build-platform),
    rather than a standalone third-party wad (yeet wad check)."""
    roots = [os.path.abspath(nc.MODULES)]
    for d, _origin in dirs:
        ad = os.path.abspath(d)
        if any(ad == r or ad.startswith(r + os.sep) for r in roots):
            return True
    return False


def run(dirs, a):
    rep = nc.Report(TOOL, TITLE, RULES)
    if not _is_platform_run(dirs):
        rep.skip("app kit", "not a platform run (no platform modules in scope)")
        return rep

    root = os.path.dirname(nc.PLATFORM)        # <repo>/platform -> <repo>
    out = os.path.join(root, "app_kit")
    rep.checked.append("app_kit/")

    if not os.path.isdir(out):
        rep.add("missing", "app_kit/",
                "not found — run `python3 platform/transpiler/tools/gen_app_kit.py .`")
        return rep

    # Drift: committed kit must equal a fresh generation (the O6 analogue).
    try:
        for status, path in gen_app_kit.drift(root, out):
            rep.add("stale", "app_kit/", f"{status}: {path}")
    except Exception as e:                      # a generator failure is itself a finding
        rep.add("stale", "app_kit/", f"gen_app_kit.py failed to run: {type(e).__name__}: {e}")
        return rep

    # Cold-start / budget: the kit stands alone and is internally consistent.
    problems, info = check_app_kit.check(out)
    for p in problems:
        rep.add("coldstart", "app_kit/", p)

    rep.note(f"{info['api_mods']} api pages, {info['api_sel_total']} selectors, "
             f"{info['examples']} examples, {info['total_kb']:.0f} KiB")
    return rep


if __name__ == "__main__":
    import argparse
    ap = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    ap.add_argument("dirs", nargs="*")
    a = ap.parse_args()
    a.sdk = None
    report = run(nc.resolve_dirs(a.dirs), a)
    report.print(verbose=True)
    sys.exit(1 if report.findings else 0)
