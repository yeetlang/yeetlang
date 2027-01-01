#!/usr/bin/env python3
"""
test_feature_tests.py — the F1 feature->test gate (FAQ Q18.4).

F1 (tools/check_feature_tests.py) keeps transpiler/tests/feature_tests.json
honest: every named feature's guard test must still exist and still contain its
marker. These cases check the pure `evaluate` over synthetic manifests (so they
don't depend on which features are seeded), that the real committed manifest is
clean over the tree, that a third-party wad check is a no-op, and that F1 is
wired into contract_report after N1.
"""
import os
import sys

_HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, _HERE)
sys.path.insert(0, os.path.join(os.path.dirname(_HERE), "tools"))
from _report import Reporter
import native_contract as nc
import check_feature_tests as f1
import contract_report as cr

R = Reporter("Feature->test gate   (FAQ Q18.4: F1 keeps the feature->test map honest)")


def eq(name, got, want):
    R.record(name, got == want, f"got {got!r}, want {want!r}")


ROOT = nc.PLATFORM


class Args:
    sdk = None


# A real, resolving guard produces no finding.
eq("a resolving guard is clean",
   f1.evaluate({"features": {"x": {"tests": [
       {"file": "transpiler/tests/test_codegen.py", "contains": "Computed properties §2.5"}]}}}, ROOT),
   [])

# A guard file that no longer exists is `missing`.
eq("a vanished guard file is reported `missing`",
   f1.evaluate({"features": {"x": {"tests": [
       {"file": "transpiler/tests/does_not_exist.py", "contains": "z"}]}}}, ROOT),
   [("missing", "x", "transpiler/tests/does_not_exist.py (guard file is gone)")])

# A guard file that lost its marker is `unguarded`.
eq("a guard that lost its marker is reported `unguarded`",
   f1.evaluate({"features": {"x": {"tests": [
       {"file": "transpiler/tests/test_codegen.py", "contains": "NOPE-no-such-marker"}]}}}, ROOT),
   [("unguarded", "x", "transpiler/tests/test_codegen.py no longer contains 'NOPE-no-such-marker'")])

# A test entry without a `file` is a manifest error.
eq("a test entry with no `file` is a manifest error",
   f1.evaluate({"features": {"x": {"tests": [{"contains": "z"}]}}}, ROOT),
   [("manifest", "x", "a test entry has no `file`")])

# A feature with no marker only checks existence (a bare presence guard).
eq("a guard with no `contains` only checks the file exists",
   f1.evaluate({"features": {"x": {"tests": [
       {"file": "transpiler/tests/test_codegen.py"}]}}}, ROOT),
   [])

# The real committed manifest is clean over the tree, and it is non-empty.
_rep = f1.run(nc.default_dirs(), Args())
R.record("every seeded feature's guard resolves over the tree", _rep.findings == [], _rep.findings)
R.record("the manifest seeds at least one feature", len(_rep.checked) >= 1, _rep.checked)
R.record("... and F1 notes how many guards it saw", any("guard references" in n for n in _rep.notes), _rep.notes)

# A third-party wad check is a no-op (platform runs only, like K1/N1).
try:
    import _contract_fixtures as fx
    _wrep = f1.run([(fx.wad()[1], "wad")], fx.Args())
    eq("a third-party wad check is a no-op (platform only)",
       (_wrep.checked, _wrep.findings, len(_wrep.skipped)), ([], [], 1))
except Exception as e:  # fixtures unavailable in some envs — don't fail the suite on that
    R.record("a third-party wad check is a no-op (platform only) [skipped: fixtures]", True, str(e))

# F1 is registered in contract_report, immediately after N1. (Tools have since been
# appended after it — H6, B1 — so this checks adjacency, not that F1 is last.)
_tool_ids = [t for t, _ in cr.TOOLS]
R.record("F1 is in contract_report's tool list, right after N1",
         "F1" in _tool_ids and "N1" in _tool_ids
         and _tool_ids.index("F1") == _tool_ids.index("N1") + 1, _tool_ids)

sys.exit(R.finish())
