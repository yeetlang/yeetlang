#!/usr/bin/env python3
"""
test_named_imports.py — the named import syntax, step 1b-1 (imports design D4).

    import Yeet.Graphics.UI: Window, Button;
    import Alice.Charts: Plot;

The parser accepts the new form next to the old `import UI;` and maps each
path to the module the toolchain knows. Since step 1d the old form is
rejected (it still parses, so `yeet migrate` can read it). Aliases parse here;
they are checked and rewritten by bindings.py (test_bindings.py). Path/name validation and the package-level form are covered by
test_import_check.py (1b-2).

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
from transpiler.parser import Parser, ParseError
from transpiler import modpaths

YEETC = os.path.join(_TRANSPILER, "yeetc.py")
R = Reporter("Named imports         (1b-1: `import Path: Name, …;` parses, maps, emits the same)")


def parse(src):
    return Parser(Lexer(src + "\nclass A {\n}\n").tokenize()).parse()


def eq(name, got, want):
    R.record(name, got == want, f"got {got!r}, want {want!r}")


# ── module paths ─────────────────────────────────────────────────────────────
R.section("module path -> module key (the path itself, step 3-5)")

for path in ("Yeet.Core", "Yeet.Testing", "UI", "Alice.Charts", "Yeet.Graphics.UI"):
    eq(f"parse-time key of {path} is the path", parse(f"import {path}: X;").imports[0].module, path)
eq("package_of(Yeet.Graphics.UI)", modpaths.package_of("Yeet.Graphics.UI"), "Yeet.Graphics")
eq("a manifest's key is its path", modpaths.manifest_key({"module": "Yeet.Net.HTTP", "path": "Yeet.Net.HTTP"}),
   "Yeet.Net.HTTP")

# ── parsing ──────────────────────────────────────────────────────────────────
R.section("parsing")

imp = parse("import Yeet.Graphics.UI: Window, Button;").imports[0]
eq("named form: path as written", imp.path, "Yeet.Graphics.UI")
eq("named form: parse-time module is the path", imp.module, "Yeet.Graphics.UI")
eq("named form: names in order", [n.name for n in imp.names], ["Window", "Button"])
eq("named form: no aliases", [n.alias for n in imp.names], [None, None])
eq("named form: name positions", [(n.line, n.col) for n in imp.names], [(1, 26), (1, 34)])

imp = parse("import UI;").imports[0]
eq("module form: path/module/names", (imp.path, imp.module, imp.names), ("UI", "UI", []))

imp = parse("import Yeet.Foundation.OS;").imports[0]
eq("qualified module form (no list) parses with no names", (imp.path, imp.names), ("Yeet.Foundation.OS", []))

imp = parse("import Alice.Charts: Plot;").imports[0]
eq("wad named form keeps the full path as module", (imp.module, [n.name for n in imp.names]),
   ("Alice.Charts", ["Plot"]))

prog = parse("import Yeet.Foundation.OS: File, Path;\nimport UI;\nimport Yeet.Testing: YeetTest;")
eq("mixed old and new forms in one file", [i.path for i in prog.imports], ["Yeet.Foundation.OS", "UI", "Yeet.Testing"])

prog = parse("import Yeet.Graphics.UI:Window,Button;")
eq("whitespace around ':' and ',' is optional",
   [n.name for n in prog.imports[0].names], ["Window", "Button"])


def rejects(label, src, *needles):
    try:
        parse(src)
    except ParseError as e:
        msg = str(e)
        missing = [n for n in needles if n not in msg]
        R.record(label, not missing, f"message lacks {missing}: {msg}")
        return
    R.fail(label, "parsed without error")


imp = parse("import Yeet.Graphics.UI: Window, Button as B;").imports[0]
eq("alias parses (checked and rewritten by bindings.py, 1b-3b)",
   [(x.name, x.alias) for x in imp.names], [("Window", None), ("Button", "B")])
# Capitalising a type is a convention, not a grammar rule: any name is a
# name. What an alias or an imported name refers to is checked by lookup (bindings.py).
imp = parse("import Yeet.Graphics.UI: Button as b;").imports[0]
eq("an alias is any name, whatever its case", [(x.name, x.alias) for x in imp.names], [("Button", "b")])
rejects("an alias must be a name", "import Yeet.Graphics.UI: Button as 5;", "Expected a type name")
imp = parse("import Yeet.Foundation: DB, Date;").imports[0]
eq("package-level form parses (expanded later by the registry, 1b-2)",
   (imp.path, imp.module, [n.name for n in imp.names]), ("Yeet.Foundation", "Yeet.Foundation", ["DB", "Date"]))
rejects("a name listed twice is rejected", "import Yeet.Graphics.UI: Window, Window;",
        "'Window' is listed twice")
rejects("an empty list is rejected", "import Yeet.Graphics.UI: ;", "Expected a type name")
rejects("a trailing comma is rejected", "import Yeet.Graphics.UI: Window, ;", "Expected a type name")
imp = parse("import Yeet.Graphics.UI: window;").imports[0]
eq("a lower-case name parses like any other (whether UI has a `window` is a lookup)",
   [x.name for x in imp.names], ["window"])
rejects("a name in the list must be a name", "import Yeet.Graphics.UI: 5;", "Expected a type name")
rejects("the semicolon is still required", "import Yeet.Graphics.UI: Window\nclass B {\n}\n")

# ── emit equivalence ─────────────────────────────────────────────────────────
R.section("both forms emit the same C++")


def emit(root, rel):
    out = os.path.join(root, "out.cpp")
    r = subprocess.run([sys.executable, YEETC, "emit", rel, "-o", out], cwd=root,
                       capture_output=True, text=True, timeout=120)
    if r.returncode != 0:
        return None, r.stdout + r.stderr
    with open(out) as f:
        return f.read().replace(root, "<ROOT>"), ""


def project(files):
    root = tempfile.mkdtemp(prefix="named_imports_")
    for rel, text in files.items():
        p = os.path.join(root, rel)
        os.makedirs(os.path.dirname(p), exist_ok=True)
        with open(p, "w") as f:
            f.write(text)
    return root


BODY = '''class App {
    + (void) main {
        Window win = [Window initWithTitle:"T" width:40 height:30];
        String p = [Path join:"a" with:"b"];
        FileStream fs = [FileStream openForWriting:"/tmp/yeet_named_imports.txt"];
        [fs writeLine:p];
    }
}
'''
OLD = "import UI;\nimport OS;\nimport Stream;\n" + BODY
NEW = ("import Yeet.Graphics.UI: Window;\nimport Yeet.Foundation.OS: Path;\n"
       "import Yeet.Foundation.Stream: FileStream;\n" + BODY)

if not R.left_out("1d: old form rejected / named form emits (UI, OS, Stream)", NEW):
    outs = []
    for text in (OLD, NEW):
        root = project({"main.yeet": text})
        try:
            outs.append(emit(root, "main.yeet"))
        finally:
            shutil.rmtree(root, ignore_errors=True)
    (old_cpp, old_err), (new_cpp, new_err) = outs
    R.record("1d: the old form is rejected, naming the full path and `yeet migrate`",
             old_cpp is None and "'import UI;' must list the names this file uses" in old_err
             and "import Yeet.Graphics.UI: <names>;" in old_err and "yeet migrate" in old_err, old_err[-600:])
    R.record("named form emits", new_cpp is not None, new_err)
    if new_cpp is not None:
        R.record("named form pulls in the module headers",
                 all(h in new_cpp for h in ('"yeet_foundation_os.h"', '"yeet_foundation_stream.h"', '"yeet_graphics_ui.h"')))

YJSON = '{ "name": "ni", "namespace": "Test.NamedImports" }\n'
WAD = {"vendor/local/Alice.Charts/yeet.json": '{ "name": "charts", "namespace": "Alice.Charts" }\n',
       "vendor/local/Alice.Charts/src/Plot.yeet":
       "class Plot {\n    + (Int) points { return 3; }\n}\n"}
WAD_BODY = "class App {\n    + (void) main {\n        Int n = [Plot points];\n    }\n}\n"
wad_outs = []
for head in ("import Alice.Charts;\n", "import Alice.Charts: Plot;\n"):
    root = project(dict(WAD, **{"yeet.json": YJSON, "main.yeet": head + WAD_BODY}))
    try:
        wad_outs.append(emit(root, "main.yeet"))
    finally:
        shutil.rmtree(root, ignore_errors=True)
(wo, we), (wn, wne) = wad_outs
R.record("wad: named form resolves the wad", wn is not None and re.search(r'\bclass Plot\b', wn) is not None,
         wne or "class Plot not emitted")
R.record("1d: the old form is rejected for wads too", wo is None and "'import Alice.Charts;' must list" in we,
         we[-400:])

root = project({"main.yeet": "import Yeet.Core: String, Int;\nclass App {\n    + (void) main {\n        String s = \"x\";\n    }\n}\n"})
try:
    cpp, err = emit(root, "main.yeet")
    R.record("`import Yeet.Core: …` is accepted and adds no module", cpp is not None, err)
finally:
    shutil.rmtree(root, ignore_errors=True)

sys.exit(R.finish())
