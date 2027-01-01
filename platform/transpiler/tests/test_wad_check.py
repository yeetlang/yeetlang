#!/usr/bin/env python3
"""
test_wad_check.py — T6, `yeet wad check`
(native wad contract §3; imports step 3-8c).

`yeetc.py wad check [dir]` (the CLI's `yeet wad check` hands it over) runs the
contract tools T1–T5 over a wad's native modules as the gate
(contract_report.py --strict) and exits 1 if they find anything:
  * a wad whose native module follows the contract (_contract_fixtures:
    Bob.Gizmo.Counter) passes, from inside it or given as a directory;
  * one with a finding (an unprefixed macro, T3) fails, and the report says
    which rule;
  * a wad without native modules passes (nothing to check); a directory that
    isn't a wad, or a wad whose namespace breaks the rules, is an error;
  * a project loads its own extern/ (imports step 3-10): a wad whose Yeet code
    imports its own native module is published, and an app's native modules,
    beside its entry with no src/, are checked like a wad's (T5 builds each
    module as its project's own);
  * an export another module exports too (BackgroundTimer, Timer's) fails the gate with
    findings, T2's R0.unique and T5's T5.module, not with a tool that fails to
    run (imports step 3-11);
  * a wad of native modules only, with no src/, is checked: one with neither sources nor native
    modules is an error (imports step 3-12a);
  * `yeetc.py wad interface` writes the wad's generated interface,
    extern/interfaces/<Namespace>.yeeti, and says when it is current; `yeet wad
    check` fails without it, or when the manifests changed since (imports step
    3-13).

The checks compile C++ (T3–T5), so this runs in build-platform's
Codegen-compile phase, without an SDK (YEET_NO_SDK=1: T5 compiles its smoke
programs but doesn't link them). test_contract_sdk.py checks a wad against the
installed SDK. The suite pins the no-SDK wording, so it clears the gate's
YEET_SDK_OVERRIDE (the scratch SDK the other phases link, COMPILE_REUSE W2) as
well — otherwise `yeet wad check` would find that SDK and link against it.
"""
import json
import os
import re
import shutil
import subprocess
import sys
import tarfile
import tempfile

_HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, _HERE)
os.environ["YEET_NO_SDK"] = "1"
os.environ.pop("YEET_SDK_OVERRIDE", None)   # the no-SDK path is what this suite checks
from _report import Reporter
import _contract_fixtures as fx

R = Reporter("Wad check         (3-8c: T6 `yeet wad check`; 3-10 … 3-13)")
YEETC = os.path.join(os.path.dirname(_HERE), "yeetc.py")
_DIRS = []


def yeetc(args, cwd):
    """(exit status, stdout and stderr, colours stripped)."""
    r = subprocess.run([sys.executable, YEETC] + args, cwd=cwd, capture_output=True, text=True,
                       env={**os.environ, "NO_COLOR": "1"})
    return r.returncode, re.sub(r"\x1b\[[0-9;]*m", "", r.stdout + r.stderr)


def scratch():
    d = tempfile.mkdtemp(prefix="wad_check_")
    _DIRS.append(d)
    return d


GIZMO_USES_COUNTER = """import Bob.Gizmo.Counter: Counter;

class Gizmo {
    + (Int) five {
        return [Counter add:2 to:3];
    }
}
"""
APP_MAIN = """import Bob.Gizmo.Counter: Counter;

class App {
    + (void) main {
        [[Console stdout] writeLine:[[Counter add:2 to:3] toString]];
    }
}
"""


def bad_macro_wad():
    """The conforming wad with one finding: a macro without the module's prefix (T3)."""
    header = fx.HEADER.replace("int64_t scaled(int64_t n);", "int64_t scaled(int64_t n);\n#define COUNTER_MAX 10")
    return fx.wad(files={"bob_gizmo_counter.h": header})[0]


try:
    # ── yeet wad check ─────────────────────────────────────────────────────────
    R.section("`yeet wad check` runs T1–T5 on a wad's native modules, as the gate")
    root = fx.wad()[0]
    rc, out = yeetc(["wad", "check"], cwd=root)
    R.record("a wad whose native module follows the contract passes",
             rc == 0 and "the native wad contract gate passes" in out
             and all(f"{t} " in out and "clean" in out for t in ("T1", "T2", "T3", "T4", "T5")), out[-1500:])
    R.record("... it says what it checks, and that without an SDK T5 compiles but doesn't link",
             "Checking Bob.Gizmo's native modules (1 manifest)" in out
             and "no SDK installed: T5 compiles its programs but doesn't link or run them" in out, out[:600])
    rc, out = yeetc(["wad", "check", root], cwd=scratch())
    R.record("... given as a directory, from elsewhere", rc == 0 and "gate passes" in out, out[-600:])
    rc, out = yeetc(["wad", "check"], cwd=os.path.join(root, "src"))
    R.record("... or from a directory inside it (the project at or above)", rc == 0 and "gate passes" in out,
             out[-600:])

    rc, out = yeetc(["wad", "check"], cwd=bad_macro_wad())
    R.record("a wad with a finding fails, and the report names the rule",
             rc == 1 and "R3.macros" in out and "COUNTER_MAX" in out
             and "the native wad contract gate fails: 1 finding" in out, out[-1500:])

    m = fx.manifest()
    m["exports"].append("BackgroundTimer")
    clash = fx.wad(m, files={"bob_gizmo_counter.h": fx.HEADER.replace(
        "int64_t scaled(int64_t n);", "int64_t scaled(int64_t n);\nclass BackgroundTimer {};")})[0]
    rc, out = yeetc(["wad", "check"], cwd=clash)
    R.record("a wad exporting a name another module exports (BackgroundTimer, Timer's) fails with findings: T2 names "
             "the other module, and T5 says no build can load it (3-11; T5 failed to run)",
             rc == 1 and "R0.unique" in out and "BackgroundTimer is exported by Yeet.Foundation.Timer too" in out
             and "T5.module" in out and "no build can load the module" in out
             and "the native wad contract gate fails: 2 findings" in out and "failed to run" not in out
             and "Traceback" not in out, out[-2000:])

    pure = scratch()
    os.makedirs(os.path.join(pure, "src"))
    with open(os.path.join(pure, "yeet.json"), "w") as f:
        json.dump({"name": "pure", "namespace": "Carol.Pure", "version": "1.0.0"}, f)
    with open(os.path.join(pure, "src", "Pure.yeet"), "w") as f:
        f.write("class Pure {\n    + (Int) one {\n        return 1;\n    }\n}\n")
    rc, out = yeetc(["wad", "check"], cwd=pure)
    R.record("a wad without native modules passes: nothing for T1–T5 to check",
             rc == 0 and "Carol.Pure has no native modules (extern/manifests): nothing for T1–T5 to check" in out,
             out[-600:])

    rc, out = yeetc(["wad", "check"], cwd=scratch())
    R.record("a directory that isn't a wad (no yeet.json) is an error", rc == 1 and "not a wad" in out, out[-600:])

    R.section("`yeet wad interface` writes the generated interface, and `yeet wad check` requires it (3-13)")
    root, ext = fx.wad(yeeti=False)
    rc, out = yeetc(["wad", "check"], cwd=root)
    R.record("a wad without its generated interface fails the check, which says how to write it",
             rc == 1 and "R4.yeeti" in out and "interfaces/Bob.Gizmo.yeeti is missing: write it with `yeet wad interface`"
             in out and "the native wad contract gate fails: 1 finding" in out, out[-1500:])
    rc, out = yeetc(["wad", "interface"], cwd=os.path.join(root, "src"))
    yeeti = os.path.join(ext, "interfaces", "Bob.Gizmo.yeeti")
    R.record("`yeet wad interface` writes extern/interfaces/<Namespace>.yeeti, from a directory inside the wad too",
             rc == 0 and "✓ wrote extern/interfaces/Bob.Gizmo.yeeti" in out and os.path.exists(yeeti), out[-600:])
    rc, out = yeetc(["wad", "interface"], cwd=root)
    R.record("... and says when it is current", rc == 0 and "✓ extern/interfaces/Bob.Gizmo.yeeti is current" in out,
             out[-600:])
    rc, out = yeetc(["wad", "check"], cwd=root)
    R.record("... then the check passes", rc == 0 and "gate passes" in out, out[-1500:])
    mpath = os.path.join(ext, "manifests", "counter.manifest.json")
    m = json.load(open(mpath))
    m["routing"][0]["selectors"][1]["returns"] = "Int"
    with open(mpath, "w") as f:
        json.dump(m, f, indent=2)
    rc, out = yeetc(["wad", "check"], cwd=root)
    R.record("a manifest changed since fails it: the interface doesn't match",
             rc == 1 and "interfaces/Bob.Gizmo.yeeti doesn't match the manifests" in out, out[-1500:])
    rc, out = yeetc(["wad", "interface"], cwd=root)
    R.record("... until it is written again", rc == 0 and "✓ wrote" in out
             and "+ (Int) name;   // @call" in open(yeeti).read(), out[-600:])
    rc, out = yeetc(["wad", "interface"], cwd=pure)
    R.record("a wad without native modules has no interface to write",
             rc == 0 and "has no native modules (extern/manifests): no interface to write" in out
             and not os.path.exists(os.path.join(pure, "extern")), out[-600:])

    app = fx.wad()[0]
    shutil.rmtree(os.path.join(app, "src"))
    with open(os.path.join(app, "yeet.json"), "w") as f:
        json.dump({"name": "gizmo-app", "namespace": "Bob.Gizmo", "version": "0.1.0", "entry": "main.yeet"}, f)
    with open(os.path.join(app, "main.yeet"), "w") as f:
        f.write(APP_MAIN)
    rc, out = yeetc(["wad", "check"], cwd=app)
    R.record("an app's own native modules are checked like a wad's, with no src/: T5 builds the module "
             "as its project's own (3-10)",
             rc == 0 and "gate passes" in out and "4 compiled (g++ -fsyntax-only), 0 failed" in out, out[-1500:])
    rc, out = yeetc(["wad", "check"], cwd=fx.wad(namespace="Bob.gizmo")[0])
    R.record("a wad whose namespace breaks the rules is an error, as for publish (§11)",
             rc == 1 and "'gizmo' is not a capitalised identifier" in out, out[-600:])

    # `yeet publish` (validate + bundle a tarball) was retired: imports target a
    # git repo + commit, so nothing ever consumed a tarball. The publishable-
    # source gate it exercised lives on as `yeet wad check` (above); publishing
    # to git is now the CLI's interactive `yeet publish` (cli/src/CmdPublish.yeet).
finally:
    for d in _DIRS:
        shutil.rmtree(d, ignore_errors=True)

sys.exit(R.finish())
