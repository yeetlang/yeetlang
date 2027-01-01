#!/usr/bin/env python3
"""
test_module_names.py — the same name in several modules, built and run (imports
D6, D10, D13; step 3-7).

Since the bindings key types by module and name (step 3-7a: every type the app
or a wad declares carries its module from canonicalisation on, and an alias
canonicalises to the qualified type):

  * the app and a wad may each declare a type of one name; each module's code
    uses its own;
  * a module's own type may shadow a prelude type (with D6's warning), and
    other modules keep the prelude's;
  * a file may import a type under an alias although its module declares a
    type of that name.

Since extensions are emitted in their module's namespace and called through
the receiver pass's attribution (step 3-7b), several modules may add one
selector to one type (D10's clash rule):

  * each module's code calls its own, and a file the one it imports;
  * the file's own module's wins over an imported one (and an import it
    shadows is unused, D12);
  * two imported ones are an error at the call site naming both modules, and
    so is a send that reaches several wads' when the file imports none;
  * two in one module are an error at the second declaration.

This suite builds and RUNS programs with g++, so it belongs to build-platform's
Codegen-compile phase, not run_all_tests.py (test_qualify checks the names
without a compiler).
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
R = Reporter("Module names       (3-7: the same name in several modules, built and run)")


def project(files):
    """The app's files, plus a yeet.json for every wad slot they mention
    (vendor/local/<Namespace>/, flat and dotted, declaring that root; M4/M10)."""
    root = tempfile.mkdtemp(prefix="module_names_")
    files = dict({"yeet.json": '{ "name": "mn", "namespace": "Test.ModuleNames" }\n'}, **files)
    for rel in list(files):
        m = re.match(r"(vendor/local/([A-Za-z0-9.]+)/)", rel)
        if m:
            files.setdefault(m.group(1) + "yeet.json", '{ "name": "w", "namespace": "%s", "version": "0.1.0" }\n' % m.group(2))
    for rel, text in files.items():
        p = os.path.join(root, rel)
        os.makedirs(os.path.dirname(p), exist_ok=True)
        with open(p, "w") as f:
            f.write(text)
    return root


def yeetc(root, *args):
    env = dict(os.environ, YEET_NO_SDK="1")
    r = subprocess.run([sys.executable, YEETC, *args], cwd=root, capture_output=True, text=True,
                       timeout=600, env=env)
    return r.returncode, re.sub(r"\x1b\[[0-9;]*m", "", r.stdout + r.stderr)


def build_and_run(label, files, want, warning=None):
    """Build main.yeet monolithically, run it, and compare its output."""
    root = project(files)
    try:
        rc, out = yeetc(root, "build", "main.yeet")
        binary = os.path.join(root, "main")
        R.record(f"{label}: builds", rc == 0 and os.path.exists(binary), out[-1500:])
        if warning is not None:
            R.record(f"{label}: warns", warning in out, out[-600:])
        if os.path.exists(binary):
            run = subprocess.run([binary], capture_output=True, text=True, timeout=30)
            R.record(f"{label}: runs", run.returncode == 0 and run.stdout == want,
                     f"stdout={run.stdout!r} stderr={run.stderr[-300:]!r}")
    finally:
        shutil.rmtree(root, ignore_errors=True)


def build_fails(label, files, *wants):
    """Build main.yeet; it must fail, its output containing each of `wants`."""
    root = project(files)
    try:
        rc, out = yeetc(root, "build", "main.yeet")
        R.record(f"{label}: fails", rc != 0, out[-1500:])
        for w in wants:
            R.record(f"{label}: says {w!r}", w in out, out[-1500:])
    finally:
        shutil.rmtree(root, ignore_errors=True)


CHARTS = "vendor/local/Alice.Charts/src/"
CALC = "vendor/local/Alice.Calc/src/"
ALICE = "vendor/local/Alice.Strings/src/"
BOB = "vendor/local/Bob.Strings/src/"
OWN = "Test.ModuleNames"


def shout(suffix, extra=""):
    """An `extend String` block whose `shout` appends `suffix`."""
    return (f"extend String+Shouting {{\n    - (String) shout {{\n        return self ++ \"{suffix}\";\n    }}\n"
            f"{extra}}}\n")


def tool(name, word):
    """A class whose `run` shouts `word` with its own module's extension."""
    return f"\nclass {name} {{\n    + (String) run {{\n        return [\"{word}\" shout];\n    }}\n}}\n"


WHISPER = "\n    - (String) whisper {\n        return self ++ \"...\";\n    }\n"

# ── the app and a wad declare one name ───────────────────────────────────────
R.section("the app and a wad each declare a Chart")
build_and_run("each module uses its own Chart", {
    CHARTS + "Chart.yeet": "class Chart {\n    - (String) title {\n        return \"wad chart\";\n    }\n}\n",
    CHARTS + "Plotter.yeet": ("import Alice.Charts: Chart;\n\nclass Plotter {\n    + (String) make {\n        Chart c = [Chart init];\n"
                              "        return [c title];\n    }\n}\n"),
    "src/Chart.yeet": "class Chart {\n    - (String) title {\n        return \"app chart\";\n    }\n}\n",
    "main.yeet": (f"import Alice.Charts: Plotter;\nimport {OWN}: Chart;\n\nclass App {{\n    + (void) main {{\n"
                  "        ConsoleStream out = [Console stdout];\n        Chart c = [Chart init];\n"
                  "        [out writeLine:[c title]];\n        [out writeLine:[Plotter make]];\n    }\n}\n"),
}, "app chart\nwad chart\n")

# The receiver pass types each module's sends with its own Chart: the wad's
# `[c size]` is an Int, so `[… dbl]` reaches the wad's extension on Int, not
# the app's on String (keyed by name alone, the pass took the wad's Chart for
# the app's and reported the app's extension as one a wad can't use, D8).
build_and_run("the receiver pass types each module's sends with its own Chart", {
    CHARTS + "Chart.yeet": ("class Chart {\n    - (Int) size {\n        return 21;\n    }\n}\n\n"
                            "extend Int+Doubling {\n    - (Int) dbl {\n        return self * 2;\n    }\n}\n"),
    CHARTS + "Plotter.yeet": ("import Alice.Charts: Chart, Int+Doubling;\n\nclass Plotter {\n    + (Int) make {\n        Chart c = [Chart init];\n"
                              "        return [[c size] dbl];\n    }\n}\n"),
    "src/Chart.yeet": ("class Chart {\n    - (String) size {\n        return \"big\";\n    }\n}\n\n"
                       "extend String+Doubling {\n    - (String) dbl {\n        return self ++ self;\n    }\n}\n"),
    "main.yeet": (f"import Alice.Charts: Plotter;\nimport {OWN}: Chart, String+Doubling;\n\nclass App {{\n    + (void) main {{\n"
                  "        ConsoleStream out = [Console stdout];\n        Chart c = [Chart init];\n"
                  "        [out writeLine:[[c size] dbl]];\n        [out writeLine:[[Plotter make] toString]];\n"
                  "    }\n}\n"),
}, "bigbig\n42\n")

# ── a module type shadows a prelude type ─────────────────────────────────────
R.section("the app's Math shadows the prelude's; a wad keeps Core's")
build_and_run("the app's own Math, Core's in the wad", {
    CALC + "Calc.yeet": "class Calc {\n    + (Int) down:(Float)x {\n        return [Math floor:x];\n    }\n}\n",
    "src/Math.yeet": "class Math {\n    + (Int) twice:(Int)n {\n        return n * 2;\n    }\n}\n",
    "main.yeet": (f"import Alice.Calc: Calc;\nimport {OWN}: Math;\n\nclass App {{\n    + (void) main {{\n"
                  "        ConsoleStream out = [Console stdout];\n"
                  "        [out writeLine:[[Math twice:21] toString]];\n"
                  "        [out writeLine:[[Calc down:4.6] toString]];\n    }\n}\n"),
}, "42\n4\n", warning="'Math' shadows the prelude type Math (Yeet.Core)")

# ── an alias beside a type of its canonical name ─────────────────────────────
R.section("an alias of Time's Date beside the app's own Date")
build_and_run("the alias names Time's Date, the plain name the app's", {
    "src/Date.yeet": ("class Date {\n    Int day;\n    - initWithDay:(Int)d {\n        self.day = d;\n"
                      "    }\n}\n"),
    "main.yeet": (f"import Yeet.Foundation.Time: Date as Clock;\nimport {OWN}: Date;\n\nclass App {{\n    + (void) main {{\n"
                  "        ConsoleStream out = [Console stdout];\n        Date d = [Date initWithDay:3];\n"
                  "        Int t = [Clock monotonicMicros];\n"
                  "        [out writeLine:([d.day toString] ++ \" \" ++ [(t > 0) toString])];\n    }\n}\n"),
}, "3 true\n")

# ── extensions: one selector on one type in several modules (3-7b) ──────────
R.section("extensions: two wads and the app add shout to String")
build_and_run("each wad calls its own, the app the one it imports", {
    ALICE + "Shout.yeet": shout("!") + tool("AliceTool", "alice"),
    BOB + "Shout.yeet": shout("!!") + tool("BobTool", "bob"),
    "src/Twice.yeet": "extend Int+Twice {\n    - (Int) twice {\n        return self * 2;\n    }\n}\n",
    "main.yeet": (f"import Alice.Strings: AliceTool, String+Shouting;\nimport Bob.Strings: BobTool;\nimport {OWN}: Int+Twice;\n\n"
                  "class App {\n    + (void) main {\n        ConsoleStream out = [Console stdout];\n"
                  "        [out writeLine:[\"main\" shout]];\n        [out writeLine:[AliceTool run]];\n"
                  "        [out writeLine:[BobTool run]];\n        Int n = [21 twice];\n"
                  "        [out writeLine:[n toString]];\n    }\n}\n"),
}, "main!\nalice!\nbob!!\n42\n")

# v0.14 (M8): a file reaches the extension it imports — its own namespace's
# `shout` is a sibling file's, imported like a wad's; the wad's files keep theirs.
build_and_run("the app imports its own namespace's shout; the wad calls its own", {
    ALICE + "Shout.yeet": shout("!", WHISPER) + tool("AliceTool", "alice"),
    "src/Shout.yeet": shout("?"),
    "main.yeet": (f"import Alice.Strings: AliceTool;\nimport {OWN}: String+Shouting;\n\n"
                  "class App {\n    + (void) main {\n        ConsoleStream out = [Console stdout];\n"
                  "        [out writeLine:[\"a\" shout]];\n"
                  "        [out writeLine:[AliceTool run]];\n    }\n}\n"),
}, "a?\nalice!\n")

# An extension declared in the file itself needs no import and wins over an
# imported one, which is then unused (D12).
build_and_run("an import the file's own extension shadows is unused (D12)", {
    ALICE + "Shout.yeet": shout("!"),
    "main.yeet": ("import Alice.Strings: String+Shouting;\n\n" + shout("?") +
                  "\nclass App {\n    + (void) main {\n        ConsoleStream out = [Console stdout];\n"
                  "        [out writeLine:[\"a\" shout]];\n    }\n}\n"),
}, "a?\n", warning="'String+Shouting' is imported but not used")

R.section("extensions: the clash errors (D10)")
build_fails("two imported ones clash at the call site", {
    ALICE + "Shout.yeet": shout("!"),
    BOB + "Shout.yeet": shout("!!"),
    "main.yeet": ("import Alice.Strings: String+Shouting;\nimport Bob.Strings: String+Shouting;\n\n"
                  "class App {\n    + (void) main {\n        ConsoleStream out = [Console stdout];\n"
                  "        [out writeLine:[\"x\" shout]];\n    }\n}\n"),
}, "main.yeet  line 7, col 24", "'shout' is an extension on String from Alice.Strings and Bob.Strings, "
                                "and this file imports both", "import String's extension from only one of them in this file")

build_fails("with none imported, the error names every wad that declares it", {
    ALICE + "Shout.yeet": shout("!") + tool("AliceTool", "alice"),
    BOB + "Shout.yeet": shout("!!") + tool("BobTool", "bob"),
    "main.yeet": ("import Alice.Strings: AliceTool;\nimport Bob.Strings: BobTool;\n\n"
                  "class App {\n    + (void) main {\n        ConsoleStream out = [Console stdout];\n"
                  "        [out writeLine:[\"x\" shout]];\n        [out writeLine:[AliceTool run]];\n"
                  "        [out writeLine:[BobTool run]];\n    }\n}\n"),
}, "main.yeet  line 7, col 24", "'shout' is an extension on String from Alice.Strings and Bob.Strings, "
                                "and this file imports neither",
   "add it from one of them, e.g. import Alice.Strings: String+Shouting;")

build_fails("two in one module: an error at the second declaration", {
    "src/A.yeet": shout("!"),
    "src/B.yeet": "\n\n" + shout("?"),
    "main.yeet": (f"import {OWN}: String+Shouting;\n\nclass App {{\n    + (void) main {{\n        ConsoleStream out = [Console stdout];\n"
                  "        [out writeLine:[\"x\" shout]];\n    }\n}\n"),
}, "B.yeet  line 4, col 5", "extension method 'shout' on 'String' is defined more than once in this module")

sys.exit(R.finish())
