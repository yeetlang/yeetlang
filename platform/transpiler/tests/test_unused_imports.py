#!/usr/bin/env python3
"""
test_unused_imports.py — unused imports, step 2-4 (imports design D12).

An import entry the file doesn't use — a name in a list, or a `Type+` — is
reported once per import statement, naming the unused entries, with the
statement rewritten without them (or "remove this import") as the hint:

  * a name is used when it (or its alias) appears in a type position of the
    file: the D5 collector, before aliases are rewritten;
  * `Type+` is used when a send reaches the wad's extensions on Type, or an
    unresolved send names one of their selectors (D10);
  * package-level imports are judged per name and rewritten as written;
  * wads follow the same rule (D8);
  * severity follows the build mode: an error in release mode (`build
    --release`, `run --release`, `release`), a warning otherwise (`check`,
    `emit`, debug `build`, `release --debug`, `yeet test`) that says a release
    build rejects it;
  * `yeet migrate` removes unused entries.

Pure Python plus `yeetc.py` subprocesses that stop before compiling, no g++.
"""
import argparse
import contextlib
import io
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
sys.path.insert(0, os.path.join(_TRANSPILER, "tools"))
from _report import Reporter
from transpiler.registry import Registry
from transpiler.bindings import unused_imports
from transpiler import yeetc as yeetc_mod
import receiver_report as rr

YEETC = os.path.join(_TRANSPILER, "yeetc.py")
REG = Registry.for_platform(_PLATFORM, present=True)   # the tree's source: every present module (§3.10)
R = Reporter("Unused imports        (2-4: D12, error in release builds)")


def eq(name, got, want):
    R.record(name, got == want, f"got {got!r}, want {want!r}")


def project(files):
    root = tempfile.mkdtemp(prefix="unused_")
    files = dict({"yeet.json": '{ "name": "t", "namespace": "Test.Unused" }\n'}, **files)
    for rel in list(files):                 # every wad slot declares its root (M10)
        m = re.match(r"(vendor/(?:local|remote)/([A-Za-z0-9.]+)/)", rel)
        if m and m.group(1) + "yeet.json" not in files:
            files[m.group(1) + "yeet.json"] = '{ "name": "w", "namespace": "%s" }\n' % m.group(2)
    for rel, text in files.items():
        p = os.path.join(root, rel)
        os.makedirs(os.path.dirname(p), exist_ok=True)
        with open(p, "w") as f:
            f.write(text)
    return root


def unused_of(root, entries=("main.yeet",), testing=False):
    proj = yeetc_mod._load_project(root)
    b, _, issues = rr.resolve(proj, [os.path.join(root, e) for e in entries], testing, REG)
    if issues:
        return [("ISSUES", [i.message for i in issues])]
    return [(os.path.basename(i.file), i.line, i.col, i.message, i.hint) for i in unused_imports(b)]


def yeetc(root, *args):
    env = dict(os.environ, YEET_NO_SDK="1")
    r = subprocess.run([sys.executable, YEETC, *args], cwd=root, capture_output=True, text=True,
                       timeout=180, env=env)
    return r.returncode, re.sub(r"\x1b\[[0-9;]*m", "", r.stdout + r.stderr)


def unused_case(label, files, want, entries=("main.yeet",), testing=False):
    root = project(files)
    try:
        eq(label, unused_of(root, entries, testing), want)
    finally:
        shutil.rmtree(root, ignore_errors=True)


WAD = "vendor/local/Alice.Strings/src/Strings.yeet"
STRINGS = """\
extend String+Shouting {
    - (String) shout { return [self uppercased]; }
}

class Banner {
    String text;
}

extend Banner+Metrics {
    - (Int) width { return 3; }
}
"""

# ── which entries are used ───────────────────────────────────────────────────
R.section("what counts as used")
unused_case("an unused name in a list: one report, the statement without it as the hint",
            {"main.yeet": "import Yeet.Graphics.UI: Button, Label, Window;\n\nclass App {\n    + (void) main {\n"
                          "        Window w = [Window initWithTitle:\"t\" width:10 height:10];\n"
                          "        Label l = [Label initWithText:\"x\"];\n    }\n}\n"},
            [("main.yeet", 1, 26, "'Button' is imported but not used",
              "write: import Yeet.Graphics.UI: Label, Window;")])
unused_case("a statement nothing in is used: all its entries, and remove it",
            {"main.yeet": "import Yeet.Foundation.OS: File, Path;\n\nclass App {\n    + (void) main { }\n}\n"},
            [("main.yeet", 1, 28, "'File' and 'Path' are imported but not used", "remove this import")])
unused_case("an alias counts by the name the file writes",
            {"main.yeet": "import Yeet.Graphics.UI: Window as Win, Label as Tag;\n\nclass App {\n    + (void) main {\n"
                          "        Win w = [Win initWithTitle:\"t\" width:10 height:10];\n    }\n}\n"},
            [("main.yeet", 1, 41, "'Label as Tag' is imported but not used",
              "write: import Yeet.Graphics.UI: Window as Win;")])
unused_case("a package-level import is judged per name and rewritten as written",
            {"main.yeet": "import Yeet.Foundation: Date, File;\n\nclass App {\n    + (void) main {\n"
                          "        String s = [File readAll:\"x\"];\n    }\n}\n"},
            [("main.yeet", 1, 25, "'Date' is imported but not used", "write: import Yeet.Foundation: File;")])
unused_case("each statement is reported on its own",
            {"main.yeet": "import Yeet.Foundation.OS: File;\nimport Yeet.Foundation.Time: Date;\n\n"
                          "class App {\n    + (void) main { }\n}\n"},
            [("main.yeet", 1, 28, "'File' is imported but not used", "remove this import"),
             ("main.yeet", 2, 30, "'Date' is imported but not used", "remove this import")])
unused_case("a name used only as a superclass, in a catch, or in an enum pattern is used",
            {"main.yeet": "import Yeet.Graphics.UI: VerticalList;\nimport Yeet.Net.HTTP: NetworkException;\n\n"
                          "class Col : VerticalList {\n}\n\nclass App {\n    + (void) main {\n"
                          "        try { } catch:(NetworkException)e { Bool caught = true; }\n    }\n}\n"},
            [])

R.section("`Type+` entries")
USE_EXT = ("import Alice.Strings: {imports};\n\nclass App {{\n    + (void) main {{\n{body}    }}\n}}\n")
unused_case("used when a send reaches the extension",
            {"main.yeet": USE_EXT.format(imports="String+Shouting", body="        String s = [\"a\" shout];\n"), WAD: STRINGS}, [])
unused_case("used when an unresolved send names one of its selectors",
            {"main.yeet": USE_EXT.format(imports="String+Shouting", body="        Array ys = @[];\n"
                                                                    "        String s = [[ys get:0] shout];\n"),
             WAD: STRINGS}, [])
unused_case("unused otherwise",
            {"main.yeet": USE_EXT.format(imports="Banner+Metrics, String+Shouting", body="        String s = [\"a\" shout];\n"),
             WAD: STRINGS},
            [("main.yeet", 1, 23, "'Banner+Metrics' is imported but not used", "write: import Alice.Strings: String+Shouting;")])
unused_case("wads follow the same rule (D8)",
            {"main.yeet": "import Alice.Strings: Banner;\n\nclass App {\n    + (void) main {\n"
                          "        Banner b = [Banner init];\n    }\n}\n",
             WAD: "import Yeet.Foundation.OS: File;\n\n" + STRINGS},
            [("Strings.yeet", 1, 28, "'File' is imported but not used", "remove this import")])

# ── categories (D12) ──────────────────────────────────────────────────────
R.section("`Type+Category` entries")
CATWAD = "vendor/local/Alice.Cats/src/Cats.yeet"
CATS = ("extend String+Trunc {\n    - (String) ellipsize:(Int)n { return self; }\n}\n\n"
        "extend String+Case {\n    - (String) titlecase { return self; }\n}\n")


def cat_files(imports, body):
    return {"main.yeet": f"import Alice.Cats: {imports};\n\nclass App {{\n    + (void) main {{\n{body}    }}\n}}\n",
            CATWAD: CATS}


unused_case("a category import a send reaches is used",
            cat_files("String+Trunc", '        String e = ["a" ellipsize:3];\n'), [])
root = project(cat_files("String+Trunc, String+Case", '        String e = ["a" ellipsize:3];\n'))
try:
    eq("a category import nothing reaches is unused, named precisely",
       [(r[3], r[4]) for r in unused_of(root)],
       [("'String+Case' is imported but not used", "write: import Alice.Cats: String+Trunc;")])
finally:
    shutil.rmtree(root, ignore_errors=True)

# ── severity ─────────────────────────────────────────────────────────────────
R.section("an error in release mode, a warning otherwise")
UNUSED = ("import Yeet.Graphics.UI: Button, Window;\n\nclass App {\n    + (void) main {\n"
          "        Window w = [Window initWithTitle:\"t\" width:10 height:10];\n    }\n}\n")
WARNING = ("warning: main.yeet:1: 'Button' is imported but not used (an error in a release build) "
           "— write: import Yeet.Graphics.UI: Window;")
# The severity and migrate cases build a UI program: with Yeet.Graphics.UI excluded they are
# not part of this platform build, and are left out by name (module selection design §3.8).
if not R.left_out("severity and `yeet migrate` cases (a UI program)", UNUSED):
    root = project({"main.yeet": UNUSED})
    try:
        for cmd in (["check", "main.yeet"], ["emit", "main.yeet", "-o", "out.cpp"]):
            rc, out = yeetc(root, *cmd)
            R.record(f"`{cmd[0]}` warns and carries on", rc == 0 and WARNING in out and
                     WARNING + "." not in out, out[-800:])
        for label, cmd in (("build --release", ["build", "main.yeet", "--release", "-o", "app"]),
                           ("release", ["release", "main.yeet"])):
            rc, out = yeetc(root, *cmd)
            R.record(f"`{label}` stops with an import error before compiling", rc == 1 and "import error" in out and
                     "'Button' is imported but not used" in out and "write: import Yeet.Graphics.UI: Window;" in out
                     and "Transpiled" not in out and "Build mode" not in out, out[-800:])

        # debug builds (`build`, `release --debug`) warn and go on to compile: stop at the compiler
        compiled = []
        real_mono, real_sdk = yeetc_mod._compile_monolithic, yeetc_mod._compile_sdk
        yeetc_mod._compile_monolithic = lambda *a, **k: compiled.append(k.get("build_mode"))
        yeetc_mod._compile_sdk = lambda *a, **k: compiled.append(k.get("build_mode"))
        cwd = os.getcwd()
        try:
            os.chdir(root)
            err = io.StringIO()
            with contextlib.redirect_stderr(err):
                yeetc_mod._do_build(os.path.join(root, "main.yeet"), os.path.join(root, "app"),
                                    argparse.Namespace(headless=True), "debug")
            text = re.sub(r"\x1b\[[0-9;]*m", "", err.getvalue())
            R.record("a debug-mode build (`build`, `release --debug`) warns and compiles",
                     WARNING in text and compiled == ["debug"], text[-600:])
            err = io.StringIO()
            with contextlib.redirect_stderr(err):
                yeetc_mod._resolve_build([os.path.join(root, "main.yeet")], yeetc_mod._load_project(root), testing=True)
            R.record("`yeet test` builds warn", WARNING in re.sub(r"\x1b\[[0-9;]*m", "", err.getvalue()),
                     err.getvalue()[-600:])
        finally:
            os.chdir(cwd)
            yeetc_mod._compile_monolithic, yeetc_mod._compile_sdk = real_mono, real_sdk
    finally:
        shutil.rmtree(root, ignore_errors=True)

    # ── yeet migrate ─────────────────────────────────────────────────────────────
    R.section("`yeet migrate` removes unused entries")
    root = project({"main.yeet": UNUSED.replace("import Yeet.Graphics.UI: Button, Window;",
                                                "import Yeet.Graphics.UI: Button, Window;\nimport Yeet.Foundation.OS: File;"),
                    WAD: STRINGS})
    try:
        rc, out = yeetc(root, "migrate")
        eq("the unused entries and the statement nothing in is used are gone",
           open(os.path.join(root, "main.yeet")).read().split("\n")[:2], ["import Yeet.Graphics.UI: Window;", ""])
        rc, out = yeetc(root, "check", "main.yeet")
        R.record("... and `check` has nothing left to warn about", rc == 0 and "warning" not in out, out[-600:])
    finally:
        shutil.rmtree(root, ignore_errors=True)

sys.exit(R.finish())
