#!/usr/bin/env python3
"""
check_feature_tests.py — F1 of the build-platform gate: every named feature
still has its guard test (FAQ Q18.4).

The test tiers (T1-T5, O6, K1, N1, the unit suites) exercise MECHANISMS. They
do not notice when a user-visible FEATURE quietly loses the one test that pins
it — a test deleted, renamed, or commented out leaves every remaining suite
green. That is the hole the computed-property regression fell through
: "tiers test mechanisms, not features; a feature->
test manifest checked in CI would have caught the computed-property break."

This tool closes it. `transpiler/tests/feature_tests.json` maps each feature to
the test(s) that would fail if it regressed; F1 verifies, for every entry, that
the guard file still exists and still contains its marker:

  missing    a feature's guard-test file is gone — restore the test or update
             the manifest.
  unguarded  the guard file exists but no longer contains its marker (the test
             was renamed, removed, or skipped) — the feature is now unpinned.
  manifest   the feature->test manifest itself is missing or invalid.

It does NOT run the tests (the suites already do that) and it does NOT judge
whether a guard is a good one — it only keeps the map honest, so adding a
feature without a guard, or dropping a guard without noticing, fails the gate.

Pure Python, no clang or SDK: it reads checked-in files, so it runs anywhere.
It plugs into contract_report.py like T1-T5, O6, K1 and N1 (a `run(dirs, a)`
returning a native_contract.Report). It is a PLATFORM check: it runs when the
gate is over the platform's own modules (build-platform) and is a no-op for a
third-party `yeet wad check`.

    python3 transpiler/tools/check_feature_tests.py        # the platform's features
    python3 transpiler/tools/contract_report.py --only F1 -v
"""

import json
import os
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import native_contract as nc

TOOL = "F1 check_feature_tests"
TITLE = "every named feature still has its guard test (FAQ Q18.4)"
RULES = {
    "missing": "a feature's guard-test file is gone — restore the test or update the manifest",
    "unguarded": "a feature's guard test no longer contains its marker — the test was renamed, removed, or skipped",
    "manifest": "the feature->test manifest itself is missing or invalid",
}

# The manifest lives next to the tests it points at; paths inside it are
# relative to the platform/ root (nc.PLATFORM), like every other tool here.
MANIFEST = os.path.join(nc.PLATFORM, "transpiler", "tests", "feature_tests.json")


def load_manifest(path=MANIFEST):
    """The parsed manifest, or raises (FileNotFoundError / ValueError / OSError)."""
    with open(path, encoding="utf-8") as f:
        return json.load(f)


def evaluate(manifest, root):
    """Pure check over an already-loaded manifest: returns a list of
    (rule, feature, detail). `root` is what the entries' `file` paths resolve
    against. No I/O beyond reading the referenced guard files — so a test can
    hand it a synthetic manifest and a temp root."""
    out = []
    features = (manifest or {}).get("features") or {}
    for feature, spec in features.items():
        for t in (spec or {}).get("tests") or []:
            rel = t.get("file")
            marker = t.get("contains")
            if not rel:
                out.append(("manifest", feature, "a test entry has no `file`"))
                continue
            fpath = os.path.join(root, rel)
            if not os.path.isfile(fpath):
                out.append(("missing", feature, f"{rel} (guard file is gone)"))
                continue
            if not marker:
                continue
            try:
                text = open(fpath, encoding="utf-8", errors="replace").read()
            except OSError as e:
                out.append(("missing", feature, f"{rel} is unreadable ({e})"))
                continue
            if marker not in text:
                out.append(("unguarded", feature,
                            f"{rel} no longer contains {marker!r}"))
    return out


def _is_platform_run(dirs):
    roots = [os.path.abspath(nc.MODULES)]
    for d, _origin in dirs:
        ad = os.path.abspath(d)
        if any(ad == r or ad.startswith(r + os.sep) for r in roots):
            return True
    return False


def run(dirs, a):
    rep = nc.Report(TOOL, TITLE, RULES)
    if not _is_platform_run(dirs):
        rep.skip("feature tests", "not a platform run (the feature->test guards are the platform's own)")
        return rep
    try:
        manifest = load_manifest()
    except FileNotFoundError:
        rep.add("manifest", "feature_tests.json",
                f"not found at {os.path.relpath(MANIFEST, nc.PLATFORM)}")
        return rep
    except (ValueError, OSError) as e:
        rep.add("manifest", "feature_tests.json", f"invalid: {e}")
        return rep
    features = manifest.get("features") or {}
    for feature in features:
        rep.checked.append(feature)
    for rule, feature, detail in evaluate(manifest, nc.PLATFORM):
        rep.add(rule, feature, detail)
    n_tests = sum(len((s or {}).get("tests") or []) for s in features.values())
    rep.note(f"{len(features)} features, {n_tests} guard references")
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
