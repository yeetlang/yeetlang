#!/usr/bin/env python3
"""
test_project_layouts.py — multi-file projects, wads and `yeet test`, built and run.

The handoff's tooling issues (2.14, 2.16, 2.17) only showed up with more than
one file: a wad whose file names sort against its dependency order, a wad that
imports a module its consumer doesn't, two test files sharing an include
chain. The resolver tests check these builds' *shape* (which files, which
imports are kept) and some emit C++, but none built and ran such a project, so
the C++ ordering and include problems went unseen. Each case here is a small
project, built with yeetc (or run with `yeet test`) and executed.

The file names are chosen adversarially: dependencies sort *after* their users
in both alphabetical and reverse-alphabetical order somewhere in each project,
so a build that relies on file order instead of a dependency sort fails. Every
file imports what it uses (v0.14 M1), wads sit at flat dotted slots (M10).

Runs in build-platform's Codegen-compile phase (it invokes g++).
"""

import os
import re
import shutil
import subprocess
import sys
import tempfile

_HERE = os.path.dirname(os.path.abspath(__file__))
_YEETC = os.path.join(os.path.dirname(_HERE), "yeetc.py")
sys.path.insert(0, _HERE)
from _report import Reporter  # noqa: E402

R = Reporter("Project layouts  (multi-file apps, wads, yeet test — built and run)")
ENV = dict(os.environ, YEET_NO_SDK="1", MALLOC_PERTURB_="165",
           GLIBC_TUNABLES="glibc.malloc.perturb=165")


def project(files, namespace="Proj"):
    root = tempfile.mkdtemp(prefix="yeet_layout_")
    with open(os.path.join(root, "yeet.json"), "w") as f:
        f.write('{ "name": "proj", "namespace": "%s", "version": "0.1.0" }' % namespace)
    for rel, text in files.items():
        path = os.path.join(root, rel)
        os.makedirs(os.path.dirname(path), exist_ok=True)
        with open(path, "w") as f:
            f.write(text)
    return root


def yeetc(root, *args):
    r = subprocess.run([sys.executable, _YEETC, *args], cwd=root, capture_output=True,
                       text=True, env=ENV, timeout=600)
    out = re.sub(r"\x1b\[[0-9;]*m", "", r.stdout + r.stderr).replace("\r", "\n")
    out = "\n".join(l for l in out.splitlines() if l.strip() and not re.search(r"[⠋⠙⠹⠸⠼⠴⠦⠧⠇⠏]", l))
    return r.returncode, out


def build_run(root, main="main.yeet"):
    rc, out = yeetc(root, "build", main, "-o", "app_bin")
    if rc != 0:
        return False, out[-800:]
    r = subprocess.run([os.path.join(root, "app_bin")], capture_output=True, text=True,
                       env=ENV, timeout=60)
    return r.returncode == 0, r.stdout


def wad(author, pkg, files):
    """{relative path in the wad: text} -> project files, plus the wad's yeet.json."""
    base = f"vendor/local/{author}.{pkg}/"          # a flat dotted slot (M10)
    out = {base + "yeet.json": '{ "name": "%s", "namespace": "%s.%s", "version": "0.1.0" }' % (pkg, author, pkg)}
    out.update({base + k: v for k, v in files.items()})
    return out


# ── wads ────────────────────────────────────────────────────────────────────────

R.section("a wad's files in dependency order, whatever their names (2.17)")
files = wad("Acme", "Shapes", {
    # Area (used) sorts before Square (user); Zone (used) sorts after Yard (user)
    "src/Area.yeet": "class Area {\n    + (Int) of:(Int)w by:(Int)h { return w * h; }\n}\n",
    "src/Square.yeet": "import Acme.Shapes: Area, Zone;\n\nclass Square {\n    + (Int) area:(Int)s { return [Area of:s by:s]; }\n"
                       "    - (Int) zone { return [[Zone init] size]; }\n}\n",
    "src/Yard.yeet": "import Acme.Shapes: Zone;\n\nclass Yard : Zone {\n    - (Int) size { return 2; }\n}\n",
    "src/Zone.yeet": "class Zone {\n    - (Int) size { return 1; }\n}\n",
})
files["main.yeet"] = ("import Acme.Shapes: Square, Yard;\n\nclass Main {\n    + (void) main {\n"
                      "        Yard y = [Yard init];\n"
                      "        [[Console stdout] writeLine:[[Square area:3] toString] ++ \" \" ++ "
                      "[[[Square init] zone] toString] ++ \" \" ++ [[y size] toString]];\n    }\n}\n")
root = project(files)
try:
    ok, out = build_run(root)
    R.record("class methods, construction and a superclass across wad files", ok and out.strip() == "9 1 2", out)
finally:
    shutil.rmtree(root, ignore_errors=True)

R.section("a wad's own imports reach the build (2.16)")
files = wad("Acme", "Util", {
    "src/Namer.yeet": "import Yeet.Foundation.Data: JSON;\n\nclass Namer {\n"
                      "    + (String) nameIn:(String)json {\n"
                      "        return [?[[JSON parse:json] at:\"name\"] stringValue] ?? \"\";\n    }\n}\n",
})
files["main.yeet"] = ("import Acme.Util: Namer;\n\nclass Main {\n    + (void) main {\n"
                      "        [[Console stdout] writeLine:[Namer nameIn:\"{\\\"name\\\":\\\"bob\\\"}\"]];\n    }\n}\n")
root = project(files)
try:
    ok, out = build_run(root)
    R.record("a wad using JSON builds and runs in an app that doesn't import Data", ok and out.strip() == "bob", out)
finally:
    shutil.rmtree(root, ignore_errors=True)

# ── apps ────────────────────────────────────────────────────────────────────────

R.section("an app's src/ files in dependency order")
root = project({
    "src/Alpha.yeet": "import Proj: Omega;\n\nclass Alpha : Omega {\n    - (String) who { return \"alpha\"; }\n"
                      "    + (String) make { return [[Omega init] who] ++ [Omega tag]; }\n}\n",
    "src/Omega.yeet": "class Omega {\n    - (String) who { return \"omega\"; }\n    + (String) tag { return \"!\"; }\n}\n",
    "main.yeet": "import Proj: Alpha;\n\nclass Main {\n    + (void) main {\n        Alpha a = [Alpha init];\n"
                 "        [[Console stdout] writeLine:[a who] ++ \" \" ++ [Alpha make]];\n    }\n}\n",
})
try:
    ok, out = build_run(root)
    R.record("a subclass and class-method calls on a class from a later file", ok and out.strip() == "alpha omega!", out)
finally:
    shutil.rmtree(root, ignore_errors=True)

# ── v0.14: namespaces ───────────────────────────────────────────────────────────

R.section("the two-backends case: two folders each declare a Client, both used, aliased only where juxtaposed (M2, M7, M9)")
root = project({
    "src/Backend/Primary/Client.yeet": "import Proj.Backend.Primary: Auth;\n\nclass Client {\n"
                                  "    - (String) name { return \"primary:\" ++ [Auth token]; }\n}\n",
    "src/Backend/Primary/Auth.yeet": "class Auth {\n    + (String) token { return \"t1\"; }\n}\n",
    "src/Backend/Secondary/Client.yeet": "class Client {\n    - (String) name { return \"secondary\"; }\n}\n",
    "src/Registry/Factory.yeet": "import Proj.Backend.Primary: Client as PrimaryClient;\nimport Proj.Backend.Secondary: Client as SecondaryClient;\n\n"
                                 "class Factory {\n    + (String) both {\n"
                                 "        PrimaryClient a = [PrimaryClient init];\n        SecondaryClient e = [SecondaryClient init];\n"
                                 "        return [a name] ++ \" \" ++ [e name];\n    }\n}\n",
    "main.yeet": "import Proj.Registry: Factory;\n\nclass Main {\n    + (void) main {\n"
                 "        [[Console stdout] writeLine:[Factory both]];\n    }\n}\n",
})
try:
    ok, out = build_run(root)
    R.record("both Clients coexist (::Proj::Backend::Primary::Client vs ::Proj::Backend::Secondary::Client) and run",
             ok and out.strip() == "primary:t1 secondary", out)
    rc, out = yeetc(root, "emit", "main.yeet", "-o", "out.cpp")
    cpp = open(os.path.join(root, "out.cpp")).read() if rc == 0 else ""
    R.record("each folder is its own C++ namespace", "namespace Proj::Backend::Primary {" in cpp.replace("namespace Proj {\nnamespace Backend {\nnamespace Primary {", "namespace Proj::Backend::Primary {")
             or re.search(r"namespace Proj\s*\{[^}]*namespace Backend\s*\{[^}]*namespace Primary", cpp) is not None
             or "::Proj::Backend::Primary::Client" in cpp, cpp[:1500])
    R.record("user code is not in ::app (M9: the glue only)", "::app::Client" not in cpp and "::app::Factory" not in cpp, cpp[:1500])
finally:
    shutil.rmtree(root, ignore_errors=True)

R.section("an import cycle between two files of a package is allowed (M13)")
root = project({
    "src/Node.yeet": "import Proj: Tree;\n\nclass Node {\n    Tree? owner;\n    Int value = 1;\n"
                     "    - (Int) depth { return [?self.owner depthOf:self.value] ?? 0; }\n}\n",
    "src/Tree.yeet": "import Proj: Node;\n\nclass Tree {\n    - (Int) depthOf:(Int)v { return v + 1; }\n"
                     "    - (Node) make { Node n = [Node init]; n.owner = self; return n; }\n}\n",
    "main.yeet": "import Proj: Tree;\n\nclass Main {\n    + (void) main {\n        Tree t = [Tree init];\n"
                 "        [[Console stdout] writeLine:[[[t make] depth] toString]];\n    }\n}\n",
})
try:
    ok, out = build_run(root)
    R.record("Node imports Tree and Tree imports Node; the program builds and runs", ok and out.strip() == "2", out)
finally:
    shutil.rmtree(root, ignore_errors=True)

R.section("a sibling used without an import is an error with the line to add (M1)")
root = project({"src/Helper.yeet": "class Helper {\n    + (Int) one { return 1; }\n}\n",
                "main.yeet": "class Main {\n    + (void) main {\n        [[Console stdout] writeLine:[[Helper one] toString]];\n    }\n}\n"})
try:
    rc, out = yeetc(root, "check", "main.yeet")
    R.record("`check` refuses it and names the import", rc != 0 and "'Helper' is not imported" in out
             and "import Proj: Helper;" in out, out[-600:])
finally:
    shutil.rmtree(root, ignore_errors=True)

# ── yeet test ───────────────────────────────────────────────────────────────────

R.section("yeet test: test files sharing src/ files (2.14; M15)")
TEST = ("import Proj: Shared;\n\nclass {N}Tests : YeetTest {\n    - (void) testTwo {\n"
        "        [self assert:([Shared two] == 2) message:\"two\"];\n    }\n}\n")
root = project({
    "src/Helper.yeet": "class Helper {\n    + (Int) one { return 1; }\n}\n",
    "src/Shared.yeet": "import Proj: Helper;\n\nclass Shared {\n    + (Int) two { return [Helper one] + 1; }\n}\n",
    "tests/ATests.yeet": TEST.replace("{N}", "A"),
    "tests/BTests.yeet": TEST.replace("{N}", "B"),
})
try:
    rc, out = yeetc(root, "test")
    R.record("both test files build together and pass", rc == 0 and "All 2 tests passed" in out, out[-800:])
    R.record("... with no warning (each file imports what it uses, M1)", "warning" not in out, out[-800:])
    rc, out = yeetc(root, "test", "tests/BTests.yeet")
    R.record("one of them runs on its own", rc == 0 and "All 1 tests passed" in out, out[-800:])
finally:
    shutil.rmtree(root, ignore_errors=True)

R.section("yeet test: a local named like Testing.yeet's properties (2.13)")
root = project({
    "src/Search.yeet": "import Yeet.Foundation.Data: DataTree, JSON;\n\nclass Search {\n"
                       "    + (String) first {\n"
                       "        const results = [[JSON parse:\"{\\\"d\\\":[{\\\"n\\\":\\\"a\\\"}]}\"] childrenAt:\"d\"];\n"
                       "        String out = \"\";\n"
                       "        [results forEach:@(DataTree)d with:<out> do:{ out = [?[d at:\"n\"] stringValue] ?? \"\"; }];\n"
                       "        return out;\n    }\n}\n",
    "tests/SearchTests.yeet": "import Proj: Search;\n\nclass SearchTests : YeetTest {\n    - (void) testFirst {\n"
                              "        [self assert:([Search first] == \"a\") message:\"first\"];\n    }\n}\n",
})
try:
    rc, out = yeetc(root, "test")
    R.record("`results` in the code under test isn't typed by YeetTest's `results`",
             rc == 0 and "All 1 tests passed" in out, out[-800:])
finally:
    shutil.rmtree(root, ignore_errors=True)


# ── A release is built AND tested; `yeet build` tests only when asked ──────────
# `yeet release` runs the project's tests after the build (`yeet test`, in its own
# process) — always. `yeet build` does not, unless `--test`. A failing test exits
# non-zero and KEEPS the build. A file build (`yeet release app.yeet`) has no
# project, and a project without tests has nothing to run.
R.section("build + test: `yeet release` always, `yeet build --test` on request")


def _tested_project(expect):
    root = project({
        "main.yeet": "import Proj: Adder;\n\nclass Main {\n    + (void) main {\n"
                     "        [[Console stdout] writeLine:$\"{[Adder add:2 to:3]}\"];\n    }\n}\n",
        "src/Adder.yeet": "class Adder {\n    + (Int) add:(Int)a to:(Int)b { return a + b; }\n}\n",
        "tests/AdderTests.yeet": "import Proj: Adder;\n\nclass AdderTests : YeetTest {\n    - (void) testAdd {\n"
                                 "        [self assert:([Adder add:2 to:3] == %d) message:\"adds\"];\n    }\n}\n" % expect,
    })
    with open(os.path.join(root, "yeet.json"), "w") as f:
        f.write('{ "name": "proj", "namespace": "Proj", "version": "0.1.0",\n'
                '  "targets": { "_": { "input": "main.yeet", "output": "adder" } } }')
    return root


root = _tested_project(5)
try:
    rc, out = yeetc(root, "release")
    R.record("`yeet release` builds, then runs the project's tests",
             rc == 0 and "Release ready" in out and "Running the project's tests" in out
             and "All 1 tests passed" in out and "Built and tested" in out, out[-800:])
    R.record("… the tests run after the build, not before it",
             0 <= out.find("Release ready") < out.find("Running the project's tests"), out[-800:])

    rc, out = yeetc(root, "build")
    R.record("`yeet build` does not run tests",
             rc == 0 and "Running the project's tests" not in out, out[-800:])

    rc, out = yeetc(root, "build", "--test")
    R.record("`yeet build --test` builds, then runs them",
             rc == 0 and "Running the project's tests" in out and "All 1 tests passed" in out, out[-800:])

    rc, out = yeetc(root, "release", "main.yeet")
    R.record("a file build (`yeet release main.yeet`) has no project tests to run",
             rc == 0 and "Running the project's tests" not in out, out[-800:])
finally:
    shutil.rmtree(root, ignore_errors=True)

root = _tested_project(6)                       # the test expects 6; add:2 to:3 is 5
try:
    rc, out = yeetc(root, "release")
    R.record("a failing test makes `yeet release` exit non-zero",
             rc != 0 and "its tests failed" in out, f"rc={rc}\n" + out[-800:])
    R.record("… and the release it built is kept",
             os.access(os.path.join(root, "release", "adder"), os.X_OK), out[-400:])
    rc, out = yeetc(root, "build", "--test")
    R.record("a failing test makes `yeet build --test` exit non-zero, binary kept",
             rc != 0 and os.access(os.path.join(root, "adder"), os.X_OK), f"rc={rc}\n" + out[-800:])
    rc, out = yeetc(root, "build")
    R.record("… while a plain `yeet build` of the same project succeeds", rc == 0, out[-800:])
finally:
    shutil.rmtree(root, ignore_errors=True)

root = _tested_project(5)
try:
    shutil.rmtree(os.path.join(root, "tests"))
    rc, out = yeetc(root, "release")
    R.record("a project without tests releases without a test step",
             rc == 0 and "Release ready" in out and "Running the project's tests" not in out, out[-800:])
finally:
    shutil.rmtree(root, ignore_errors=True)


# ── Sanitizers: --sanitize=asan|tsan, yeet.json "sanitize", build-only ──
R.section("sanitizers (build --sanitize / yeet.json sanitize; never on release)")

def _san_project(sanitize=None, target="_"):
    root = tempfile.mkdtemp(prefix="yeet_san_")
    tj = {"input": "main.yeet", "output": "app"}
    if sanitize is not None:
        tj["sanitize"] = sanitize
    import json as _json
    cfg = {"name": "proj", "namespace": "Proj", "version": "0.1.0", "targets": {target: tj}}
    with open(os.path.join(root, "yeet.json"), "w") as f:
        f.write(_json.dumps(cfg))
    with open(os.path.join(root, "main.yeet"), "w") as f:
        f.write('class Main {\n    + (void) main { [[Console stdout] writeLine:"ok"]; }\n}\n')
    return root

# release never sanitizes — these error/ignore before the (slow) C++ build, so they are cheap
root = _san_project(sanitize="asan")
try:
    rc, out = yeetc(root, "release", "--sanitize", "asan")
    R.record("`yeet release --sanitize` is refused",
             rc != 0 and "aren't allowed on a release build" in out, out[-400:])
    R.record("… and points at the build command instead",
             "yeet build --sanitize=asan" in out, out[-400:])
finally:
    shutil.rmtree(root, ignore_errors=True)

root = _san_project(sanitize="nope")
try:
    rc, out = yeetc(root, "build")
    R.record("an invalid yeet.json \"sanitize\" value is a clean error",
             rc != 0 and 'must be "asan" or "tsan"' in out, out[-400:])
finally:
    shutil.rmtree(root, ignore_errors=True)

# the env the build reads is set/cleared correctly — unit-level, no C++ build
import types as _types
_saved = dict(os.environ)
try:
    _cwd = os.getcwd()
    root = _san_project(sanitize="asan")
    os.chdir(root)
    try:
        import importlib.util as _ilu
        _spec = _ilu.spec_from_file_location("yeetc", _YEETC)
        yeetc_mod = _ilu.module_from_spec(_spec); _spec.loader.exec_module(yeetc_mod)
        # CLI flag wins and maps to YEET_ASAN
        a = _types.SimpleNamespace(sanitize="asan", input=None)
        yeetc_mod._apply_sanitize(yeetc_mod._resolve_sanitize(a))
        R.record("--sanitize=asan sets YEET_ASAN, not YEET_TSAN",
                 os.environ.get("YEET_ASAN") == "1" and "YEET_TSAN" not in os.environ, dict(os.environ))
        a = _types.SimpleNamespace(sanitize="tsan", input=None)
        yeetc_mod._apply_sanitize(yeetc_mod._resolve_sanitize(a))
        R.record("--sanitize=tsan sets YEET_TSAN, clears YEET_ASAN",
                 os.environ.get("YEET_TSAN") == "1" and "YEET_ASAN" not in os.environ, dict(os.environ))
        # no flag → fall back to the target's yeet.json property
        a = _types.SimpleNamespace(sanitize=None, input=None)
        R.record("yeet.json target \"sanitize\" is used when no flag is given",
                 yeetc_mod._resolve_sanitize(a) == "asan", "")
        # a file build ignores the project property
        a = _types.SimpleNamespace(sanitize=None, input="main.yeet")
        R.record("an explicit-file build ignores the project property",
                 yeetc_mod._resolve_sanitize(a) is None, "")
        yeetc_mod._apply_sanitize(None)
        R.record("_apply_sanitize(None) clears both env vars",
                 "YEET_ASAN" not in os.environ and "YEET_TSAN" not in os.environ, dict(os.environ))
    finally:
        os.chdir(_cwd)
        shutil.rmtree(root, ignore_errors=True)
finally:
    os.environ.clear(); os.environ.update(_saved)

# one real end-to-end asan build, to prove the flag reaches the compiler
root = _san_project(sanitize=None)
try:
    rc, out = yeetc(root, "build", "--sanitize", "asan")
    R.record("`yeet build --sanitize=asan` builds and announces the sanitizer",
             rc == 0 and "Sanitizer: asan" in out, out[-500:])
    rc, out = yeetc(root, "build")
    R.record("a plain `yeet build` announces no sanitizer",
             rc == 0 and "Sanitizer:" not in out, out[-500:])
finally:
    shutil.rmtree(root, ignore_errors=True)

sys.exit(R.finish())
