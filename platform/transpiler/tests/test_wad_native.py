#!/usr/bin/env python3
"""
test_wad_native.py — native modules shipped inside wads, step 1b-3c (L13, N1).

A wad may carry an extern/ folder (manifests/*.manifest.json + C++ shims), the
same format as platform/extern. The resolver finds it; its modules join the
build's registry (so `import Alice.Native.Tally: Tally;` validates),
codegen routes them, and the shim is compiled into the app, both
monolithically and against the SDK.

The test wad (tests/native_wad) follows the native wad contract under
third-party names (::Alice::Native::Tally, alice_native_tally_*), and its
Counter is a handle that needs no hardware, so R5 is tested end to end: copies
share it, it is released once (at close or with its last reference), a second
close is harmless, and use after close throws HandleClosedException (imports
step 3-4). So is Serial's closed port when its open fails.

A project loads its own extern/ too, beside its src/ (imports step 3-10): the
wad's own code and tests use its native module when it is checked or tested
on its own, and an app may ship a native module of its own. A path under the
project's namespace that none of its native modules has says so; a native
module both the project and a wad it vendors provide is an error. A wad of
native modules only, with no src/, is found and built (imports step 3-12a).

This suite builds and RUNS a program with g++, so it belongs to build-platform's
Codegen-compile phase, not run_all_tests.py.
"""
import os
import re
import shutil
import subprocess
import sys
import tempfile

_HERE = os.path.dirname(os.path.abspath(__file__))
_TRANSPILER = os.path.dirname(_HERE)
_PLATFORM = os.path.dirname(_TRANSPILER)
sys.path.insert(0, _PLATFORM)
sys.path.insert(0, _HERE)
from _report import Reporter

YEETC = os.path.join(_TRANSPILER, "yeetc.py")
R = Reporter("Wad native modules    (1b-3c: <wad>/extern loads, links, runs; 3-10: a project's own; 3-12a)")

WAD = "vendor/local/Alice.Native/"          # a flat dotted slot (imports v0.14 M10)
# The native test wad lives in tests/native_wad/ (a wad root: yeet.json, src/,
# extern/); the contract tools run over it too (imports step 3-3).
FIXTURE = os.path.join(_HERE, "native_wad")


def _fixture_files():
    out = {}
    for dirpath, _, names in os.walk(FIXTURE):
        for name in sorted(names):
            path = os.path.join(dirpath, name)
            with open(path) as f:
                out[WAD + os.path.relpath(path, FIXTURE)] = f.read()
    return out


WAD_FILES = _fixture_files()
MAIN = ("import Alice.Native: Summer;\n"
        "import Alice.Native.Tally: Tally;\n"
        "class App {\n    + (void) main {\n"
        "        Int n = [Summer sumOf:2 and:3];\n"
        "        Int m = [Tally add:n to:10];\n"
        "        [[Console stdout] writeLine:([Tally label] ++ \"=\" ++ [m toString])];\n"
        "    }\n}\n")


def project(files):
    root = tempfile.mkdtemp(prefix="wad_native_")
    files = dict({"yeet.json": '{ "name": "wn", "namespace": "Test.WadNative" }\n'}, **files)
    for rel, text in files.items():
        p = os.path.join(root, rel)
        os.makedirs(os.path.dirname(p), exist_ok=True)
        with open(p, "w") as f:
            f.write(text)
    return root


def yeetc(root, *args, env=None):
    e = dict(os.environ)
    e.update(env or {})
    r = subprocess.run([sys.executable, YEETC, *args], cwd=root, capture_output=True, text=True,
                       timeout=300, env=e)
    return r.returncode, re.sub(r"\x1b\[[0-9;]*m", "", r.stdout + r.stderr)


# ── emit ─────────────────────────────────────────────────────────────────────
root = project(dict(WAD_FILES, **{"main.yeet": MAIN}))
try:
    rc, out = yeetc(root, "emit", "main.yeet", "-o", "out.cpp")
    R.record("a program using a wad's native module transpiles", rc == 0, out[-800:])
    if rc == 0:
        cpp = open(os.path.join(root, "out.cpp")).read()
        R.record("the wad module's header is included", '#include "alice_native_tally.h"' in cpp)
        R.record("its selectors route through the wad manifest, in the wad's namespace",
                 "::Alice::Native::Tally::Tally::add(" in cpp)

    # ── monolithic build + run ───────────────────────────────────────────────
    rc, out = yeetc(root, "build", "main.yeet", env={"YEET_NO_SDK": "1"})
    binary = os.path.join(root, "main")
    R.record("monolithic build compiles and links the wad's shim", rc == 0 and os.path.exists(binary), out[-1200:])
    if os.path.exists(binary):
        run = subprocess.run([binary], capture_output=True, text=True, timeout=30)
        R.record("... and runs: native code from the wad executes", run.stdout.strip() == "tally=15",
                 f"stdout={run.stdout!r} stderr={run.stderr[-300:]!r}")
finally:
    shutil.rmtree(root, ignore_errors=True)

# ── a handle (contract R5): the wad's Counter needs no hardware ──────────────
R.section("R5: a handle is released once, with its last reference or at close")
HANDLE_MAIN = """import Alice.Native.Tally: Counter;

class App {
    + (void) main {
        ConsoleStream out = [Console stdout];
        Counter a = [Counter open];
        [a add:5];
        Counter b = a;
        [b add:2];
        [out writeLine:("shared=" ++ [[a total] toString])];
        [out writeLine:("live=" ++ [[Counter live] toString])];
        [a close];
        [out writeLine:("closed=" ++ [[Counter live] toString])];
        [b close];
        [out writeLine:("again=" ++ [[Counter live] toString])];
        try {
            [b total];
            [out writeLine:"used"];
        } catch:(HandleClosedException)e {
            [out writeLine:("refused=" ++ e.message)];
        }
        [App openAndDrop];
        [out writeLine:("dropped=" ++ [[Counter live] toString])];
    }

    + (void) openAndDrop {
        Counter c = [Counter open];
        [c add:1];
        ConsoleStream out = [Console stdout];
        [out writeLine:("inner=" ++ [[Counter live] toString])];
    }
}
"""
HANDLE_EXPECTED = {
    "shared=7": "copies share the counter",
    "live=1": "one counter is open",
    "closed=0": "close releases it now, for every copy",
    "again=0": "closing again is harmless: no second release",
    "refused=Counter: the handle is closed": "using it after close throws HandleClosedException",
    "inner=1": "a counter opened in a method is open there",
    "dropped=0": "and released with its last reference",
}
root = project(dict(WAD_FILES, **{"main.yeet": HANDLE_MAIN}))
try:
    rc, out = yeetc(root, "build", "main.yeet", env={"YEET_NO_SDK": "1"})
    binary = os.path.join(root, "main")
    R.record("a program using the wad's handle type builds", rc == 0 and os.path.exists(binary), out[-1200:])
    if os.path.exists(binary):
        run = subprocess.run([binary], capture_output=True, text=True, timeout=30)
        lines = run.stdout.split("\n")
        for want, what in HANDLE_EXPECTED.items():
            R.record(what, want in lines, f"stdout={run.stdout!r} stderr={run.stderr[-300:]!r}")
        R.record("... and the program exits cleanly", run.returncode == 0, f"rc={run.returncode}")
finally:
    shutil.rmtree(root, ignore_errors=True)

# ── registry / import checks ─────────────────────────────────────────────────
root = project(dict(WAD_FILES, **{"main.yeet": "import Alice.Native.Tally: Nope;\n" + MAIN.split("\n", 2)[2]}))
try:
    rc, out = yeetc(root, "check", "main.yeet")
    R.record("names are checked against the wad module's exports",
             rc == 1 and "'Nope' is not in Alice.Native.Tally" in out, out[-600:])
finally:
    shutil.rmtree(root, ignore_errors=True)

root = project({"main.yeet": "import Tally;\n" + MAIN.split("\n", 2)[2].replace("[Summer sumOf:2 and:3]", "5")})
try:
    rc, out = yeetc(root, "check", "main.yeet")
    R.record("without the wad, its native module is not found", rc == 1 and "module 'Tally' not found" in out,
             out[-600:])
finally:
    shutil.rmtree(root, ignore_errors=True)

clash = dict(WAD_FILES)
clash[WAD + "extern/manifests/tally.manifest.json"] = WAD_FILES[WAD + "extern/manifests/tally.manifest.json"].replace(
    '"exports": ["Counter", "Tally"]', '"exports": ["BackgroundTimer", "Counter", "Tally"]')
root = project(dict(clash, **{"main.yeet": MAIN}))
try:
    rc, out = yeetc(root, "check", "main.yeet")
    R.record("a wad's native export another module exports too (BackgroundTimer, Timer's) stops the build, naming both "
             "modules by path (3-11: it printed Module(...))",
             rc == 1 and "'BackgroundTimer' is exported by both Yeet.Foundation.Timer and Alice.Native.Tally "
                         "(a name a manifest exports belongs to one module)" in out and "Module(" not in out,
             out[-600:])
finally:
    shutil.rmtree(root, ignore_errors=True)

# A second wad, rooted Bob.Other (its own yeet.json says so, M4), shipping a
# native module with the same manifest path, Alice.Native.Tally.
dup = dict(WAD_FILES)
for k, v in WAD_FILES.items():
    dup[k.replace("Alice.Native/", "Bob.Other/")] = (v.replace("alice_native_tally_add", "bob_other_tally_add")
                                                       .replace('"namespace": "Alice.Native"', '"namespace": "Bob.Other"'))
root = project(dict(dup, **{"main.yeet": "import Alice.Native;\nimport Bob.Other;\n" + MAIN.split("\n", 2)[2]}))
try:
    rc, out = yeetc(root, "check", "main.yeet")
    R.record("two wads providing the same native module name is an error (N1)",
             rc == 1 and "Tally" in out and ("provided twice" in out or "already provided" in out), out[-600:])
finally:
    shutil.rmtree(root, ignore_errors=True)

# ── a project's own native modules (imports step 3-10) ───────────────────────
R.section("A project's own native modules: its extern/, loaded as a wad's is (3-10)")
AS_PROJECT = {k[len(WAD):]: v for k, v in WAD_FILES.items()}          # the test wad as a project
OWN_EXTERN = {k: v for k, v in AS_PROJECT.items() if k.startswith("extern/")}
TALLY_TESTS = """import Alice.Native: Summer;
import Alice.Native.Tally: Tally;

class TallyTests : YeetTest {
    - (void) testTheWadsCodeUsesItsNativeModule {
        [self assert:([Summer sumOf:2 and:3] == 5) message:"Summer calls Tally"];
        [self assert:([Tally add:1 to:2] == 3) message:"a test calls Tally"];
    }
}
"""
root = project(dict(AS_PROJECT, **{"tests/TallyTests.yeet": TALLY_TESTS}))
try:
    rc, out = yeetc(root, "check", os.path.join("src", "Summer.yeet"))
    R.record("a wad's own code imports its native module, checked in the wad itself "
             "(the import was looked for under the wad's own vendor/)",
             rc == 0 and "Summer.yeet — OK" in out, out[-800:])
    rc, out = yeetc(root, "test", env={"YEET_NO_SDK": "1"})
    R.record("... and its tests use it: `yeet test` in the wad",
             rc == 0 and "All 1 tests passed" in out, out[-1500:])
finally:
    shutil.rmtree(root, ignore_errors=True)

APP_JSON = '{ "name": "tally-app", "namespace": "Alice.Native", "entry": "main.yeet" }\n'
APP_MAIN = ("import Alice.Native.Tally: Tally;\n"
            "class App {\n    + (void) main {\n"
            "        [[Console stdout] writeLine:([Tally label] ++ \"=\" ++ [[Tally add:4 to:5] toString])];\n"
            "    }\n}\n")
root = project(dict(OWN_EXTERN, **{"yeet.json": APP_JSON, "main.yeet": APP_MAIN}))
try:
    rc, out = yeetc(root, "build", "main.yeet", env={"YEET_NO_SDK": "1"})
    binary = os.path.join(root, "main")
    R.record("an app ships a native module of its own: its extern/, beside main.yeet, builds into it",
             rc == 0 and os.path.exists(binary), out[-1200:])
    if os.path.exists(binary):
        run = subprocess.run([binary], capture_output=True, text=True, timeout=30)
        R.record("... and runs", run.stdout.strip() == "tally=9", f"stdout={run.stdout!r} stderr={run.stderr[-300:]!r}")
finally:
    shutil.rmtree(root, ignore_errors=True)

root = project(dict(OWN_EXTERN, **{"yeet.json": APP_JSON,
                                   "main.yeet": APP_MAIN.replace("Alice.Native.Tally:", "Alice.Native.Tallyy:")}))
try:
    rc, out = yeetc(root, "check", "main.yeet")
    R.record("a path under the project's namespace that none of its native modules has says so, and names them",
             rc == 1 and "import Alice.Native.Tallyy - no such namespace in package Alice.Native, and not one of "
                         "this project's native modules" in out
             and "this project's native modules (extern/manifests): Alice.Native.Tally" in out, out[-800:])
finally:
    shutil.rmtree(root, ignore_errors=True)

# The vendored wad is rooted Bob.Other (a wad rooted like the app would be the
# app's own namespace, M4) and ships the same native module path.
OTHER_WAD = {k.replace("Alice.Native/", "Bob.Other/"): v.replace('"namespace": "Alice.Native"', '"namespace": "Bob.Other"')
             for k, v in WAD_FILES.items()}
root = project(dict(OTHER_WAD, **OWN_EXTERN, **{"yeet.json": APP_JSON,
                                                "main.yeet": "import Bob.Other: Summer;\n" + APP_MAIN}))
try:
    rc, out = yeetc(root, "check", "main.yeet")
    R.record("a native module both the project and a wad it vendors provide is an error",
             rc == 1 and "'Alice.Native.Tally' is provided twice" in out, out[-600:])
finally:
    shutil.rmtree(root, ignore_errors=True)

# ── a wad of native modules only (imports step 3-12a) ────────────────────────
R.section("A wad of native modules only: no src/ (3-12a)")
NATIVE_ONLY = {k: v for k, v in WAD_FILES.items() if not k.startswith(WAD + "src/")}
root = project(dict(NATIVE_ONLY, **{"main.yeet": APP_MAIN}))
try:
    rc, out = yeetc(root, "build", "main.yeet", env={"YEET_NO_SDK": "1"})
    binary = os.path.join(root, "main")
    R.record("an app builds against a wad with native modules and no Yeet sources (it was 'no .yeet sources')",
             rc == 0 and os.path.exists(binary), out[-1200:])
    if os.path.exists(binary):
        run = subprocess.run([binary], capture_output=True, text=True, timeout=30)
        R.record("... and runs", run.stdout.strip() == "tally=9", f"stdout={run.stdout!r} stderr={run.stderr[-300:]!r}")
finally:
    shutil.rmtree(root, ignore_errors=True)

# ── a platform module's own tests, without the SDK too ───────────────────────
# Serial is the first platform module (platform/modules/Yeet.Hardware.Serial,
# design v0.1 P2): a wad of native modules only, hosted by the platform, with
# its tests in its own directory. `yeet test` run there links the SDK's library
# when there is one, and compiles the module's sources in when there isn't —
# the resolver doesn't add the module's extern/ a second time as the
# project's own (§4.2), so neither path reports it "provided twice".
R.section("a platform module's tests run from its directory (Serial, design v0.1 P2)")
serial_mod = os.path.join(_PLATFORM, "modules", "Yeet.Hardware.Serial")
if os.path.isdir(os.path.join(serial_mod, "tests")):
    rc, out = yeetc(serial_mod, "test", env={"YEET_NO_SDK": "1"})
    R.record("`yeet test` in platform/modules/Yeet.Hardware.Serial passes without the SDK (monolithic)",
             rc == 0 and "All 12 tests passed" in out, out[-800:])
    R.record("... the suite is SerialPortTests: a port that failed to open is closed, close is harmless "
             "twice, a write throws HandleClosedException",
             all(t in out for t in ("testOpenOfMissingDeviceIsClosed", "testCloseIsOptionalAndHarmlessTwice",
                                    "testUseAfterCloseThrowsHandleClosed")), out[-800:])
    # and SerialLineTests: the same port on real ttys, two pseudo-terminals joined by socat.
    R.record("... and SerialLineTests: bytes both ways, every byte value, every standard rate, a quiet "
             "read, shared copies, a closed port, a pulled cable",
             all(t in out for t in ("testBytesCrossTheLineBothWays", "testEveryByteValueArrivesUnchanged", "testAFullLineTakesNoBytesButIsNoError",
                                    "testEveryStandardRateOpensARealTty", "testAQuietLineReadsEmpty",
                                    "testCopiesShareThePort", "testAClosedRealPortRefusesUse",
                                    "testAPulledCableRaisesOnRead")), out[-800:])
    R.record("... and nothing was provided twice (the module's extern/ is the platform's, not the project's)",
             "provided twice" not in out and "exported by both" not in out, out[-400:])
elif not R.left_out("a platform module's tests run from its directory", "import Yeet.Hardware.Serial;\n"):
    R.fail("a platform module's tests run from its directory", "platform/modules/Yeet.Hardware.Serial/tests not present")   # §6

sys.exit(R.finish())
