#!/usr/bin/env python3
"""
check_manifest_regen.py — O6 of the native wad contract: a module whose stub
declares `"generated": true` must have a committed manifest that is byte-for-byte
(dict-equal) what `gen_manifest.py` produces from its marked C++ header. This is
the drift guarantee — if the C++ marks and the committed manifest disagree, the
gate fails, so the interfaces can always be reproduced on demand.

Only the manifest is checked: T2 (R4.yeeti) already proves the committed `.yeeti`
matches the committed manifest, so marks -> manifest -> .yeeti is closed.

    python3 transpiler/tools/check_manifest_regen.py                 # stdlib, extern, test wad
    python3 transpiler/tools/check_manifest_regen.py --only O6 ...    # via contract_report

Scope: only modules whose stub (`<mod>.module.json`) sets `"generated": true`;
every other module is left alone (its manifest is still hand-authored, which is
fine). Coverage grows as modules are converted to marks.

Requires `clang++` (the generator parses the header's Clang AST). Without it on
PATH every generated module is a `toolchain` finding: a missing dependency fails
the build, it is never skipped (module selection design §6).

Rules reported:
  regen      the regenerated manifest differs from the committed one (drift)
  generator  gen_manifest.py failed to run for the module (clang error, etc.)
  stub       `"generated": true` but the module isn't in a standard platform
             layout the generator can regenerate
"""

import glob
import json
import os
import shutil
import subprocess
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import native_contract as nc

TOOL = "O6 check_manifest_regen"
TITLE = "regenerate from C++ marks == committed manifest (drift guarantee)"
RULES = {
    "regen": "the committed manifest is not what the marks regenerate (drift)",
    "generator": "gen_manifest.py failed to run for the module",
    "stub": "`generated: true` but the module isn't in a regeneratable layout",
    "toolchain": "clang++ is not installed, so the manifest cannot be regenerated (install clang)",
}

_GEN = os.path.join(os.path.dirname(os.path.abspath(__file__)), "gen_manifest.py")


def _stub_is_generated(mod):
    """The module's stub, if it opts into regeneration via "generated": true."""
    stubs = glob.glob(os.path.join(mod.dir, "*.module.json"))
    for p in stubs:
        try:
            if json.load(open(p)).get("generated") is True:
                return True
        except (OSError, ValueError):
            continue
    return False


def _repo_root(mod):
    """The repo root R such that R/platform/modules/<path>/extern == mod.dir, or None."""
    root = mod.dir
    for _ in range(4):                       # extern -> module -> modules -> platform -> root
        root = os.path.dirname(root)
    want = os.path.join(root, "platform", "modules", mod.path or "", "extern")
    return root if os.path.normpath(want) == os.path.normpath(mod.dir) else None


def _diff_paths(a, b, path="", out=None, cap=12):
    """Up to `cap` human-readable paths where JSON value `a` (committed) and `b`
    (generated) differ."""
    if out is None:
        out = []
    if len(out) >= cap:
        return out
    if isinstance(a, dict) and isinstance(b, dict):
        for k in sorted(set(a) | set(b)):
            if k not in a:
                out.append(f"{path}.{k}: only in generated")
            elif k not in b:
                out.append(f"{path}.{k}: only in committed")
            else:
                _diff_paths(a[k], b[k], f"{path}.{k}", out, cap)
            if len(out) >= cap:
                break
    elif isinstance(a, list) and isinstance(b, list):
        if len(a) != len(b):
            out.append(f"{path}: committed has {len(a)} items, generated {len(b)}")
        for i in range(min(len(a), len(b))):
            _diff_paths(a[i], b[i], f"{path}[{i}]", out, cap)
            if len(out) >= cap:
                break
    elif a != b:
        out.append(f"{path or '(root)'}: {json.dumps(a)} != {json.dumps(b)}")
    return out


def run(dirs, args=None):
    rep = nc.Report(TOOL, TITLE, RULES)
    generated = []
    for mod in nc.load_modules(dirs)[0]:
        if _stub_is_generated(mod):
            generated.append(mod)
    if not generated:
        return rep                                   # nothing opted in; clean
    if shutil.which("clang++") is None:               # a missing dependency fails (§6)
        for mod in generated:
            rep.checked.append(mod.name)
            rep.add("toolchain", mod.name, "clang++ not found: install clang to regenerate this manifest (O6)")
        return rep
    for mod in generated:
        rep.checked.append(mod.name)
        root = _repo_root(mod)
        if root is None:
            rep.add("stub", mod.name, "not under <root>/platform/modules/<path>/extern; cannot regenerate")
            continue
        r = subprocess.run([sys.executable, "-I", _GEN, root, mod.path],
                           capture_output=True, text=True)
        if r.returncode != 0:
            rep.add("generator", mod.name, (r.stderr.strip().splitlines() or ["gen_manifest failed"])[-1])
            continue
        try:
            gen = json.loads(r.stdout)
        except ValueError as e:
            rep.add("generator", mod.name, f"gen_manifest output wasn't JSON: {e}")
            continue
        if gen != mod.m:
            for d in _diff_paths(mod.m, gen):
                rep.add("regen", mod.name, d)
    return rep


if __name__ == "__main__":
    sys.exit(nc.main_for(run, __doc__.split("\n\n")[0]))
