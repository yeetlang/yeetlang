#!/usr/bin/env python3
"""
test_bindings.py — per-file name bindings and import aliases, imports v0.14 §9
(M1, M6, M7; step 1b-3b; D4–D6, D8, L1, L5).

  * each file's bindings: the prelude, its own declarations, its named imports
    — and nothing else: a sibling in the same folder needs an import (M1);
  * a type a file uses must be visible — otherwise an error whose hint is the
    exact import line, computed from the build index; prelude shadowing warns;
  * `import M: X as Y;` rewrites Y to X in every type position of that file only,
    so a program written with aliases emits exactly the C++ of the same program
    written with canonical names;
  * collisions between named imports, with the file's own module, and aliases
    that would hide a name are errors; wad names must exist in the wad.

Pure Python, no g++: the transpiler layer of run_all_tests.py.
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
from transpiler.lexer import Lexer
from transpiler.parser import Parser
from transpiler.resolver import Resolver
from transpiler.registry import Registry
from transpiler.import_check import check
from transpiler.bindings import bind_build

YEETC = os.path.join(_TRANSPILER, "yeetc.py")
REG = Registry.for_platform(_PLATFORM, present=True)   # the tree's source: every present module (§3.10)
R = Reporter("Bindings              (1b-3b: per-file names, aliases, collisions)")


def eq(name, got, want):
    R.record(name, got == want, f"got {got!r}, want {want!r}")


def project(files):
    root = tempfile.mkdtemp(prefix="bindings_")
    files = dict({"yeet.json": '{ "name": "t", "namespace": "Test.Bindings" }\n'}, **files)
    for rel, text in files.items():
        p = os.path.join(root, rel)
        os.makedirs(os.path.dirname(p), exist_ok=True)
        with open(p, "w") as f:
            f.write(text)
    return root


def build_of(root, testing=False):
    def parse(path):
        with open(path) as f:
            return Parser(Lexer(f.read()).tokenize()).parse()

    state = {}

    def chk(fu):
        fu.program.imports, _ = check(fu.program.imports, REG, index=state["b"].index)

    proj = {"_project_file": os.path.join(root, "yeet.json"), "_project_root": root,
            "src": "src", "namespace": "Test.Bindings", "name": "t"}
    b = Resolver(parse, chk, on_discovered=lambda b: state.__setitem__("b", b)).resolve(
        [os.path.join(root, "main.yeet")], proj, testing=testing)
    return b, bind_build(b, REG, testing=testing)


def file_of(build, rel):
    return next(fu for fu in build.files.values() if fu.path.endswith(rel))


MAIN = "class App {\n    + (void) main { }\n}\n"

# ── bindings ─────────────────────────────────────────────────────────────────
R.section("what each file sees")

root = project({"main.yeet": "import Yeet.Graphics.UI: Window, Label as Tag;\nimport Yeet.Foundation.OS: File;\n"
                             "import Test.Bindings: Helper;\n" + MAIN,
                "src/Helper.yeet": "class Helper {\n}\n", "src/Unused.yeet": "class Unused {\n}\n"})
try:
    b, issues = build_of(root)
    eq("no issues", issues, [])
    fb = file_of(b, "main.yeet").bindings
    eq("prelude name", (fb["String"].source, fb["String"].module), ("prelude", "Yeet.Core"))
    eq("the file's own declaration", (fb["App"].source, fb["App"].module), ("file", "Test.Bindings"))
    eq("a sibling of the same namespace, imported (M1)", (fb["Helper"].source, fb["Helper"].module),
       ("import", "Test.Bindings"))
    eq("a sibling not imported is not bound (M1: no ambient visibility)", "Unused" in fb, False)
    eq("named import (a module's key is its path, step 3-5)", (fb["Window"].source, fb["Window"].module,
                                                                fb["Window"].name),
       ("import", "Yeet.Graphics.UI", "Window"))
    eq("alias binds the alias to the canonical name", (fb["Tag"].name, fb["Tag"].module), ("Label", "Yeet.Graphics.UI"))
    eq("alias does not also bind the original name (D4)", "Label" in fb, False)
    eq("a second named import", (fb["File"].source, fb["File"].module), ("import", "Yeet.Foundation.OS"))
    eq("other names of an imported module are not bound", "Path" in fb, False)
    eq("names not imported are not bound", "DB" in fb, False)
    eq("Yeet.Testing is not in the prelude outside `yeet test`", "YeetTest" in fb, False)
    b, _ = build_of(root, testing=True)
    eq("... and is under `yeet test` (D9)",
       (file_of(b, "main.yeet").bindings["YeetTest"].source, file_of(b, "main.yeet").bindings["YeetTest"].module),
       ("prelude", "Yeet.Testing"))
    eq("an alias belongs to its file only", "Tag" in file_of(b, "src/Helper.yeet").bindings, False)
finally:
    shutil.rmtree(root, ignore_errors=True)

# ── collisions (D6) ──────────────────────────────────────────────────────────
R.section("collisions (D6, L1)")


def one_issue(label, files, needles):
    root = project(files)
    try:
        _, issues = build_of(root)
        if len(issues) != 1:
            R.fail(label, f"expected 1 issue, got {issues}")
            return
        text = issues[0].message + " | " + (issues[0].hint or "")
        missing = [n for n in needles if n not in text]
        R.record(label, not missing, f"missing {missing}: {text}")
    finally:
        shutil.rmtree(root, ignore_errors=True)


one_issue("the same name from two modules is an error; the hint suggests `as`",
          {"main.yeet": "import Yeet.Graphics.UI: Window as Box;\nimport Yeet.Graphics.UI: Label as Box;\n" + MAIN},
          ["'Box' is imported twice", "Yeet.Graphics.UI.Window", "Yeet.Graphics.UI.Label", "Label as UILabel"])
one_issue("importing a name the file declares is an error",
          {"main.yeet": "import Yeet.Graphics.UI: Window;\nclass Window {\n}\n" + MAIN},
          ["'Window' is declared in this file", "as"])
root = project({"main.yeet": "import Yeet.Graphics.UI: Window;\n" + MAIN, "src/Window.yeet": "class Window {\n}\n"})
try:
    _, issues = build_of(root)
    eq("a sibling file declaring an imported name is no collision (the file doesn't see it, M1)", issues, [])
finally:
    shutil.rmtree(root, ignore_errors=True)
one_issue("an alias that would hide a prelude name is an error",
          {"main.yeet": "import Yeet.Graphics.UI: Window as String;\n" + MAIN},
          ["alias 'String' would hide", "prelude"])
one_issue("an alias that would hide another import is an error",
          {"main.yeet": "import Yeet.Graphics.UI: Window as Label, Label;\n" + MAIN},
          ["Label"])
one_issue("an alias equal to a name the file declares is an error",
          {"main.yeet": "import Yeet.Graphics.UI: Label as Helper;\nclass Helper {\n}\n" + MAIN},
          ["'Helper' is declared in this file"])
one_issue("an alias equal to a name another import binds is an error",
          {"main.yeet": "import Yeet.Graphics.UI: Label as Helper;\nimport Test.Bindings: Helper;\n" + MAIN,
           "src/Helper.yeet": "class Helper {\n}\n"},
          ["'Helper' is imported twice"])
root = project({"main.yeet": "import Yeet.Graphics.UI: Window;\nimport Yeet.Graphics.UI: Window, Label;\n" + MAIN})
try:
    _, issues = build_of(root)
    eq("importing the same name twice from the same module is fine", issues, [])
finally:
    shutil.rmtree(root, ignore_errors=True)

WAD = "vendor/local/Alice.Charts/src/"
WADJ = {"vendor/local/Alice.Charts/yeet.json": '{ "name": "w", "namespace": "Alice.Charts" }\n'}
one_issue("a name the wad doesn't declare is an error (D8)",
          {"main.yeet": "import Alice.Charts: Plot, Chart;\n" + MAIN, WAD + "Plot.yeet": "class Plot {\n}\n", **WADJ},
          ["'Chart' is not declared in Alice.Charts"])
one_issue("a name declared in a child namespace is not reachable from the parent (M6: no prefix expansion)",
          {"main.yeet": "import Test.Bindings: Deep;\n" + MAIN, "src/Sub/Deep.yeet": "class Deep {\n}\n"},
          ["'Deep' is not declared in Test.Bindings", "add: import Test.Bindings.Sub: Deep;"])
one_issue("... nor a parent's from a child",
          {"main.yeet": "import Test.Bindings.Sub: Helper;\n" + MAIN, "src/Sub/Deep.yeet": "class Deep {\n}\n",
           "src/Helper.yeet": "class Helper {\n}\n"},
          ["'Helper' is not declared in Test.Bindings.Sub", "add: import Test.Bindings: Helper;"])

# ── canonicalisation (L5) ────────────────────────────────────────────────────
R.section("aliases emit the same C++ as canonical names (L5)")


def yeetc(root, *args):
    r = subprocess.run([sys.executable, YEETC, *args], cwd=root, capture_output=True, text=True, timeout=120)
    return r.returncode, re.sub(r"\x1b\[[0-9;]*m", "", r.stdout + r.stderr)


def emit(files, entry="main.yeet"):
    root = project(files)
    try:
        rc, out = yeetc(root, "emit", entry, "-o", "out.cpp")
        if rc != 0:
            return None, out
        return open(os.path.join(root, "out.cpp")).read().replace(root, "<ROOT>"), out
    finally:
        shutil.rmtree(root, ignore_errors=True)


CANON = '''import Yeet.Graphics.UI: Window, Label, VerticalList;
import Yeet.Net.HTTP: HTTP, NetworkException;
class MyList : VerticalList {
}
class App {
    - (Label) make:(Window)w {
        Label t = [Label initWithText:"x"];
        return t;
    }
    + (void) main {
        const COLS = 3;
        Window w = [Window initWithTitle:"T" width:40 height:30];
        Array#Label tags = @[];
        try {
            const r = [HTTP get:"http://x"];
        } catch:(NetworkException)e {
            [[Console stdout] writeLine:e.message];
        }
    }
}
'''
ALIASED = (CANON
           .replace("import Yeet.Graphics.UI: Window, Label, VerticalList;",
                    "import Yeet.Graphics.UI: Window as Win, Label as Tag, VerticalList as VList;")
           .replace("import Yeet.Net.HTTP: HTTP, NetworkException;",
                    "import Yeet.Net.HTTP: HTTP as Web, NetworkException as NetErr;")
           .replace("VerticalList {", "VList {")
           .replace("(Label)", "(Tag)").replace("(Window)", "(Win)")
           .replace("Label t = [Label", "Tag t = [Tag").replace("Window w = [Window", "Win w = [Win")
           .replace("Array#Label", "Array#Tag").replace("[HTTP get", "[Web get")
           .replace("(NetworkException)", "(NetErr)"))
a, ea = emit({"main.yeet": CANON})
b, eb = emit({"main.yeet": ALIASED})
R.record("canonical program emits", a is not None, ea[-500:])
R.record("aliased program emits", b is not None, eb[-500:])
if a is not None and b is not None:
    R.record("identical C++ (superclass, param/return, local, receiver, Array#T, catch)", a == b,
             next((f"{x!r} != {y!r}" for x, y in zip(a.splitlines(), b.splitlines()) if x != y), "length differs"))
    R.record("no alias name reaches the C++", not re.search(r"\b(Win|Tag|VList|Web|NetErr)\b", b))

WADF = {WAD + "Plot.yeet": "class Plot {\n    + (Int) points { return 3; }\n}\n", **WADJ}
CANON_W = ("import Alice.Charts: Plot;\nextend Plot+Twice {\n    - (Int) twice { return 2; }\n}\n"
           "class App {\n    + (void) main {\n        Int n = [Plot points];\n    }\n}\n")
ALIASED_W = CANON_W.replace("Alice.Charts: Plot;", "Alice.Charts: Plot as Chart;") \
                   .replace("extend Plot", "extend Chart").replace("[Plot points]", "[Chart points]")
a, ea = emit(dict(WADF, **{"main.yeet": CANON_W}))
b, eb = emit(dict(WADF, **{"main.yeet": ALIASED_W}))
R.record("wad alias (incl. `extend` target) emits the same C++", a is not None and a == b, (ea + eb)[-600:])

LOCAL = ("import Yeet.Graphics.UI: Label as Cols;\nclass App {\n    + (void) main {\n"
         "        const Cols = 3;\n        Int n = Cols;\n    }\n}\n")
b, eb = emit({"main.yeet": LOCAL})
R.record("a local constant with the alias's name is a value, not rewritten", b is not None
         and re.search(r"\bn = [^;\n]*\bCols\b", b) is not None and "Label" not in re.sub(r"#include.*", "", b.split("int main")[0][-3000:]),
         eb[-500:])

root = project({"main.yeet": "import Yeet.Graphics.UI: Window as Box;\nimport Yeet.Graphics.UI: Label as Box;\n" + MAIN})
try:
    rc, out = yeetc(root, "check", "main.yeet")
    R.record("`yeetc check` reports a collision with its location", rc == 1 and "main.yeet  line 2" in out
             and "'Box' is imported twice" in out, out[-600:])
finally:
    shutil.rmtree(root, ignore_errors=True)

# ── enforcement (1d, D5) ─────────────────────────────────────────────────────
R.section("1d: every type a file uses must be visible (D5)")


def issues_of(files, testing=False):
    root = project(files)
    try:
        b, issues = build_of(root, testing=testing)
        return b, issues
    finally:
        shutil.rmtree(root, ignore_errors=True)


USE = "class App {\n    + (void) main {\n        %s\n    }\n}\n"
_, iss = issues_of({"main.yeet": USE % 'Window w = [Window initWithTitle:"t" width:1 height:1];'})
eq("a stdlib type used without an import is an error",
   [(i.message, i.hint, i.line) for i in iss],
   [("'Window' is not imported", "add: import Yeet.Graphics.UI: Window;", 3)])
_, iss = issues_of({"main.yeet": "import Yeet.Graphics.UI: Window;\n"
                                 + USE % 'Window w = [Window initWithTitle:"t" width:1 height:1];'})
eq("... imported: no issue", iss, [])
_, iss = issues_of({"main.yeet": USE % "String s = \"a\"; App a = [App init];"})
eq("prelude names and the file's own types need no import", iss, [])
_, iss = issues_of({"main.yeet": USE % "Helper h = [Helper init];", "src/Helper.yeet": "class Helper {\n}\n"})
eq("a sibling of the same namespace needs one (M1), and the hint is its namespace (M17)",
   [(i.message, i.hint) for i in iss], [("'Helper' is not imported", "add: import Test.Bindings: Helper;")])
_, iss = issues_of({"main.yeet": USE % "Deep d = [Deep init];", "src/Sub/Deep.yeet": "class Deep {\n}\n"})
eq("... a type of a sub-namespace: the hint names the full namespace",
   [(i.message, i.hint) for i in iss], [("'Deep' is not imported", "add: import Test.Bindings.Sub: Deep;")])
_, iss = issues_of({"main.yeet": USE % "Client c = [Client init];", "src/Backend/Primary/Client.yeet": "class Client {\n}\n",
                    "src/Backend/Secondary/Client.yeet": "class Client {\n}\n"})
eq("... a name two namespaces declare: the hint lists both",
   [(i.message, i.hint) for i in iss],
   [("'Client' is not imported", "it is declared in Test.Bindings.Backend.Primary, Test.Bindings.Backend.Secondary — import it from one of "
                                 "them, e.g. import Test.Bindings.Backend.Primary: Client;")])
_, iss = issues_of({"main.yeet": "import Yeet.Foundation.OS: File;\n" + USE % "Path p;",
                    "src/Helper.yeet": "class Helper {\n    Window w;\n}\n"})
eq("each file is checked on its own; imports are never shared (D5)",
   sorted((os.path.basename(i.file), i.message) for i in iss),
   [("Helper.yeet", "'Window' is not imported"), ("main.yeet", "'Path' is not imported")])
_, iss = issues_of({"main.yeet": "class T : YeetTest {\n}\n"})
eq("Yeet.Testing names need an import outside `yeet test`",
   [(i.message, i.hint) for i in iss], [("'YeetTest' is not imported", "add: import Yeet.Testing: YeetTest;")])
_, iss = issues_of({"main.yeet": "class T : YeetTest {\n}\n"}, testing=True)
eq("... and none under `yeet test` (D9)", iss, [])
_, iss = issues_of({"main.yeet": "import Alice.Charts: Plot;\n" + USE % "Plot p; Axis a;",
                    WAD + "Plot.yeet": "class Plot {\n}\nclass Axis {\n}\n", **WADJ})
eq("a wad's type used without an import names the wad",
   [(i.message, i.hint) for i in iss], [("'Axis' is not imported", "add: import Alice.Charts: Axis;")])
_, iss = issues_of({"main.yeet": USE % "Mystery m;"})
eq("a name no module declares is left to the compiler", iss, [])
_, iss = issues_of({"main.yeet": "import Yeet.Graphics.UI: Button as B;\n" + USE % "B b;"})
eq("a type used through its alias is visible", iss, [])
_, iss = issues_of({"main.yeet": "import Test.Bindings: Color;\n" + USE % "Color c = Color { red };",
                    "src/Color.yeet": "enum Color {\n    red\n}\n"})
eq("enum literals count as uses (and an imported enum is visible)", iss, [])
_, iss = issues_of({"main.yeet": "enum Color {\n    red\n}\n" + USE % "Color c = Color { red };"})
eq("... as is the file's own", iss, [])

R.section("warnings (D6 prelude shadowing)")
b, iss = issues_of({"main.yeet": MAIN, "src/String.yeet": "class String {\n}\n"})
eq("a module type named like a prelude type warns",
   [(os.path.basename(p), line, m) for p, line, m, h in b.warnings],
   [("String.yeet", 1, "'String' shadows the prelude type String (Yeet.Core)")])

sys.exit(R.finish())
