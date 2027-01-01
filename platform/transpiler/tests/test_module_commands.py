#!/usr/bin/env python3
"""
test_module_commands.py — `yeet-platform modules` and `yeet-platform deps` (module selection
design v0.1, §3.2, §3.5, §3.6).

Why this suite exists
---------------------
`modules` is the one command that changes the selection, and `deps` is what install_deps.sh and
check_deps.sh will install and check. A wrong package list leaves a machine without what a
selected module needs; a change written despite failing validation leaves the tree with a
selection every later command refuses. This suite pins both, on a temporary copy of the module
tree, and checks that every library any real manifest names has a package.

    python3 test_module_commands.py
"""

import argparse
import contextlib
import glob
import io
import json
import os
import shutil
import sys
import tempfile

_HERE = os.path.dirname(os.path.abspath(__file__))
_TRANSPILER = os.path.dirname(_HERE)
sys.path.insert(0, _HERE)
sys.path.insert(0, _TRANSPILER)
from _report import Reporter  # noqa: E402
import platform_dirs  # noqa: E402
import module_selection as ms  # noqa: E402

R = Reporter("Module commands    (yeet-platform modules / deps: show, change, packages)")


def make_tree():
    plat = tempfile.mkdtemp(prefix="yeet_cmd_")
    for root in platform_dirs.present_roots():
        name = os.path.basename(root)
        for src in glob.glob(os.path.join(root, "extern", "manifests", "*.json")) + \
                glob.glob(os.path.join(root, "tests", "**", "*.yeet"), recursive=True):
            dst = os.path.join(plat, "modules", name, os.path.relpath(src, root))
            os.makedirs(os.path.dirname(dst), exist_ok=True)
            shutil.copyfile(src, dst)
    return plat


def ns(**kw):
    base = dict(all=False, json=False, exclude=None, include=None, include_all=False, config=None,
                apt=False, source=False, libraries=False)
    base.update(kw)
    return argparse.Namespace(**base)


def run(fn, args, plat):
    out, err = io.StringIO(), io.StringIO()
    exc = None
    with contextlib.redirect_stdout(out), contextlib.redirect_stderr(err):
        try:
            fn(args, plat)
        except platform_dirs.SelectionError as e:
            exc = str(e)
        except SystemExit as e:
            exc = f"exit {e.code}"
    return out.getvalue(), err.getvalue(), exc


def roots_except(plat, *paths):
    return [r for r in platform_dirs.present_roots(plat) if platform_dirs.module_path(r) not in paths]


PLAT = make_tree()
SEL = platform_dirs.selection_file(PLAT)

# ── The package table covers the real tree ───────────────────────────────────
R.section("Every library a manifest names has a package")
unknown = ms.unknown_libraries(platform_dirs.present_roots())
if not unknown:
    R.ok("every build.system_libraries entry in every real manifest is in LIBRARY_PACKAGES")
else:
    R.fail("every library has a package", ", ".join(f"{lib} ({p})" for p, lib in unknown))
present_paths = {platform_dirs.module_path(r) for r in platform_dirs.present_roots()}
bad_extras = sorted(set(ms.SYSTEM_EXTRAS) - present_paths)
if not bad_extras:
    R.ok("every SYSTEM_EXTRAS key is a real module")
else:
    R.fail("SYSTEM_EXTRAS names real modules", ", ".join(bad_extras))
unused = sorted(set(ms.LIBRARY_PACKAGES) - {lib for r in platform_dirs.present_roots()
                                            for lib in ms.system_libraries(r)})
if not unused:
    R.ok("no LIBRARY_PACKAGES entry is unused")
else:
    R.fail("every LIBRARY_PACKAGES entry is used by some module", ", ".join(unused))

# ── packages() and what_changes() ────────────────────────────────────────────
R.section("Packages follow the selection")
every = platform_dirs.present_roots(PLAT)
apt, source = ms.packages(every)
toolchain = [p for p, _ in ms.TOOLCHAIN_PACKAGES]
if apt[:len(toolchain)] == toolchain:
    R.ok("the toolchain comes first, whatever is selected")
else:
    R.fail("the toolchain comes first")
want = {"libssl-dev", "libcurl4-openssl-dev", "libsqlite3-dev", "libasound2-dev", "libxcb1-dev",
        "libxcb-xinput-dev", "socat"}
if want <= set(apt) and source == ["blend2d"] and len(apt) == len(set(apt)):
    R.ok("everything selected: each module's packages once, Blend2D from source")
else:
    R.fail("everything selected", f"missing {sorted(want - set(apt))}, source {source}")
apt2, source2 = ms.packages(roots_except(PLAT, "Yeet.Graphics.UI"))
# Render was pruned, so UI is XCB's only user: excluding UI drops XCB too.
if source2 == [] and "libxcb-xinput-dev" not in apt2 and "libxcb1-dev" not in apt2 \
        and "libssl-dev" in apt2:
    R.ok("UI excluded: no Blend2D, no XInput, no XCB (nothing else uses them); the rest stays")
else:
    R.fail("UI excluded", f"source {source2}")
lines = ms.what_changes(every, roots_except(PLAT, "Yeet.Graphics.UI"))
text = "\n".join(lines)
if "excluded Yeet.Graphics.UI" in text and "blend2d (built from source)" in text \
        and "libxcb1-dev" in text and "libssl-dev" not in text:
    R.ok("what_changes names the module and only the packages nothing else needs")
else:
    R.fail("what_changes", text)
try:
    ms.LIBRARY_PACKAGES.pop("curl")
    try:
        ms.packages(every)
        R.fail("a library with no package is an error", "accepted")
    except ValueError as e:
        R.ok("a library with no package is an error naming it") if "curl" in str(e) else \
            R.fail("the error names the library", str(e))
finally:
    ms.LIBRARY_PACKAGES["curl"] = ["libcurl4-openssl-dev"]

# ── modules: changing ────────────────────────────────────────────────────────
R.section("modules: changing the selection")
_, err, exc = run(ms.cmd_modules, ns(exclude=["Yeet.Graphics.Theme"]), PLAT)
if exc and not os.path.exists(SEL):
    R.ok("a refused change (Theme while UI needs it) writes nothing")
else:
    R.fail("a refused change writes nothing", exc or "accepted")
_, err, exc = run(ms.cmd_modules, ns(exclude=["Yeet.Graphics.UI", "Yeet.Graphics.Theme"]), PLAT)
if not exc and platform_dirs.read_exclusions(SEL) == ["Yeet.Graphics.Theme", "Yeet.Graphics.UI"]:
    R.ok("--exclude writes the file")
else:
    R.fail("--exclude writes the file", exc or "")
if "Wrote" in err and "excluded Yeet.Graphics.UI" in err and "yeet-platform test all" in err:
    R.ok("--exclude says what changes and what to run next")
else:
    R.fail("--exclude reports", err)
# Theme can come back while UI stays out: UI depends on Theme, not the other way round.
_, err, exc = run(ms.cmd_modules, ns(include=["Yeet.Graphics.Theme"]), PLAT)
if not exc and platform_dirs.read_exclusions(SEL) == ["Yeet.Graphics.UI"]:
    R.ok("--include selects a module again")
else:
    R.fail("--include selects a module again", exc or str(platform_dirs.read_exclusions(SEL)))
_, err, exc = run(ms.cmd_modules, ns(include=["Yeet.Graphics.Nope"]), PLAT)
if exc and "no such module" in exc and platform_dirs.read_exclusions(SEL) == ["Yeet.Graphics.UI"]:
    R.ok("--include of an unknown name fails and writes nothing")
else:
    R.fail("--include of an unknown name", exc or "accepted")
_, err, exc = run(ms.cmd_modules, ns(include_all=True), PLAT)
if not exc and platform_dirs.read_exclusions(SEL) == []:
    R.ok("--include-all clears every exclusion")
else:
    R.fail("--include-all", exc or "")
cfg = os.path.join(PLAT, "no-mysql.json")
with open(cfg, "w") as f:
    f.write('{"exclude": ["Yeet.Database.MySQL"]}')
_, err, exc = run(ms.cmd_modules, ns(config=cfg), PLAT)
if not exc and platform_dirs.read_exclusions(SEL) == ["Yeet.Database.MySQL"]:
    R.ok("--config makes the file's selection current")
else:
    R.fail("--config", exc or "")
with open(cfg, "w") as f:
    f.write('{"exclude": ["Yeet.Core"]}')
_, err, exc = run(ms.cmd_modules, ns(config=cfg), PLAT)
if exc and platform_dirs.read_exclusions(SEL) == ["Yeet.Database.MySQL"]:
    R.ok("--config with a selection that fails validation writes nothing")
else:
    R.fail("--config validates", exc or "accepted")
_, err, exc = run(ms.cmd_modules, ns(config=os.path.join(PLAT, "missing.json")), PLAT)
if exc and "no such file" in exc:
    R.ok("--config with a missing file fails")
else:
    R.fail("--config with a missing file", exc or "accepted")

# ── modules: showing ─────────────────────────────────────────────────────────
R.section("modules: showing the selection")
n_present = len(platform_dirs.present_roots(PLAT))
out, _, exc = run(ms.cmd_modules, ns(), PLAT)
rows = [ln for ln in out.splitlines() if ln.startswith("  Yeet.")]
if f"{n_present - 1} of {n_present} modules selected" in out and len(rows) == n_present - 1 \
        and "Yeet.Database.MySQL" not in out:
    R.ok("plain `modules` lists the selected modules only")
else:
    R.fail("plain modules", out[:200])
out, _, exc = run(ms.cmd_modules, ns(all=True), PLAT)
rows = [ln for ln in out.splitlines() if ln.startswith("  Yeet.")]
tagged = [ln for ln in rows if " excluded " in ln]
if len(rows) == n_present and len(tagged) == 1 and "Yeet.Database.MySQL" in tagged[0]:
    R.ok("--all lists every present module and tags the excluded one")
else:
    R.fail("--all tags excluded modules", out[:200])
out, _, exc = run(ms.cmd_modules, ns(all=True, json=True), PLAT)
try:
    d = json.loads(out)
    mysql = [m for m in d["modules"] if m["path"] == "Yeet.Database.MySQL"][0]
    core = [m for m in d["modules"] if m["path"] == "Yeet.Core"][0]
    if d["excluded"] == ["Yeet.Database.MySQL"] and mysql["selected"] is False and core["compulsory"]:
        R.ok("--json carries the same facts")
    else:
        R.fail("--json facts", out[:200])
except (ValueError, IndexError, KeyError) as e:
    R.fail("--json is valid JSON", str(e))

# ── deps ─────────────────────────────────────────────────────────────────────
R.section("deps: what a script reads")
out, _, _ = run(ms.cmd_deps, ns(apt=True), PLAT)
if out.splitlines() == ms.packages(platform_dirs.module_roots(PLAT))[0]:
    R.ok("--apt is packages(), one per line")
else:
    R.fail("--apt")
out, _, _ = run(ms.cmd_deps, ns(source=True), PLAT)
if out.split() == ["blend2d"]:
    R.ok("--source names Blend2D while UI is selected")
else:
    R.fail("--source", out)
platform_dirs.write_exclusions(SEL, ["Yeet.Graphics.UI", "Yeet.Graphics.Theme"])
out, _, _ = run(ms.cmd_deps, ns(source=True), PLAT)
if out.strip() == "":
    R.ok("--source is empty once UI is excluded")
else:
    R.fail("--source with UI excluded", out)
out, _, _ = run(ms.cmd_deps, ns(libraries=True), PLAT)
if "curl" in out.split() and "blend2d" not in out.split():
    R.ok("--libraries lists the selected modules' libraries")
else:
    R.fail("--libraries", out)

shutil.rmtree(PLAT, ignore_errors=True)
sys.exit(R.finish())
