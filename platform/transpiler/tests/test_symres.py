#!/usr/bin/env python3
"""
test_symres.py — the per-file import checker (symres.py).

Phase 0 changed the checker in two ways, and both are pinned here:
  - 2a: no stdlib name has two owning manifests (FileStream / NetworkStream used
    to be claimed by Stream AND by OS / Sockets), and Style is owned by UI.
  - 2d: names a file binds locally (e.g. `const COLS = 78;`) are values, not
    type references, even though a capitalised identifier parses as a TypeRefExpr.

It also covers classify() / enforce() end to end on a throwaway project, so the
checker's findings stay stable until the phase 1 resolver replaces it.

Pure Python, no g++: the transpiler layer of run_all_tests.py.
"""
import os
import shutil
import sys
import tempfile

_HERE = os.path.dirname(os.path.abspath(__file__))
_PLATFORM = os.path.dirname(os.path.dirname(_HERE))
sys.path.insert(0, _PLATFORM)
sys.path.insert(0, _HERE)
from _report import Reporter
from transpiler import symres
from transpiler.lexer import Lexer
from transpiler.parser import Parser

from transpiler import platform_dirs  # noqa: E402
# every PRESENT module's manifests/ directory: this suite tests the checker against the
# tree's source, so an exclusion does not change it (module selection design §3.10)
MANIFEST_DIR = [os.path.join(d, "manifests") for d, _ in platform_dirs.present_extern_dirs()]

R = Reporter("symres checker        (type-ref collection + stdlib ownership)")


def parse(src):
    return Parser(Lexer(src).tokenize()).parse()


def eq(name, got, want):
    R.record(name, got == want, f"got {got!r}, want {want!r}")


# ── collect_bound_names / collect_type_refs (2d) ─────────────────────────────
R.section("collection: locally bound names are not type references (2d)")

SRC_LOCALS = '''
import UI;
class Grid {
    const Int WIDTH = 4;
    - (Int) cells:(Int)rows {
        const COLS = 78;
        const FIRST_ROW = 2;
        Int total = ((rows * COLS) + FIRST_ROW);
        repeat 3 as idx { total = (total + idx); }
        return (total + Grid.WIDTH);
    }
    - (void) show:(Window)win {
        Label title = [Label initWithText:"x"];
        try { [win addChild:title]; } catch:(Exception)err { return; }
    }
}
'''
prog = parse(SRC_LOCALS)
bound = symres.collect_bound_names(prog.declarations)
refs = symres.collect_type_refs(prog.declarations)

for n in ("COLS", "FIRST_ROW", "WIDTH", "rows", "idx", "err", "total", "title", "win"):
    R.record(f"collect_bound_names binds {n}", n in bound, f"bound={sorted(bound)}")
for n in ("COLS", "FIRST_ROW", "WIDTH"):
    R.record(f"locally bound {n} is not a type reference", n not in refs,
             f"refs={sorted(refs)}")
for n in ("Window", "Label", "Int", "Exception"):
    R.record(f"type annotation / receiver {n} is a type reference", n in refs,
             f"refs={sorted(refs)}")

# An unbound ALL_CAPS name is still reported: only *local* bindings are exempt.
SRC_UNBOUND = '''
class A {
    - (Int) f { return MAX_ROWS; }
}
'''
refs2 = symres.collect_type_refs(parse(SRC_UNBOUND).declarations)
R.record("an unbound capitalised name is still collected", "MAX_ROWS" in refs2,
         f"refs={sorted(refs2)}")

# ── Resolver ownership on the real manifests (2a / 2b) ───────────────────────
R.section("ownership on the real manifests (2a / 2b)")

res = symres.Resolver(MANIFEST_DIR)
multi = sorted(k for k, v in res.sym2mod.items() if len(v) > 1)
eq("no stdlib name has more than one owning module", multi, [])

for name, owner in (("FileStream", "Yeet.Foundation.Stream"), ("NetworkStream", "Yeet.Foundation.Stream"),
                    ("Style", "Yeet.Graphics.UI"), ("UIStyleable", "Yeet.Graphics.UI"),
                    ("Window", "Yeet.Graphics.UI"), ("Args", "Yeet.Foundation.OS"), ("SerialPort", "Yeet.Hardware.Serial"),
                    ("MySQL", "Yeet.Database.MySQL"), ("ThemeRegistry", "Yeet.Graphics.Theme"),
                    ("YeetTest", "Yeet.Testing")):
    eq(f"{name} is owned by {owner} (modules by path, step 3-5)", res.sym2mod.get(name), {owner})

R.record("no module is named Text", all(not m.endswith(".Text") for v in res.sym2mod.values() for m in v)
         and not any(m.endswith(".Text") for m in res.deps), f"modules={sorted(res.deps)}")
for n in ("YeetArgs", "AppWindow", "Assert"):
    R.record(f"{n} is not a stdlib name", n not in res.all_symbols() and n not in symres.INCUMBENTS)

for n in ("String", "MutableString", "StringBuilder", "Match", "MatchResult", "Stream"):
    eq(f"{n} classifies as a prelude incumbent",
       res.classify(n, set(), set()), ("incumbent", None))

# ── classify ─────────────────────────────────────────────────────────────────
R.section("classify")

UI, OS, STREAM, THEME = "Yeet.Graphics.UI", "Yeet.Foundation.OS", "Yeet.Foundation.Stream", "Yeet.Graphics.Theme"
eq("Window without an import is missing UI", res.classify("Window", set(), set()),
   ("missing", [UI]))
eq("Window with an import of Yeet.Graphics.UI is ok", res.classify("Window", {UI}, set()), ("ok", [UI]))
eq("FileStream with an import of Yeet.Foundation.Stream is ok", res.classify("FileStream", {STREAM}, set()),
   ("ok", [STREAM]))
eq("FileStream with only an import of Yeet.Foundation.OS is missing Stream",
   res.classify("FileStream", {OS}, set()), ("missing", [STREAM]))
eq("ThemeRegistry is reachable through UI's build.dependencies (re-export closure)",
   res.classify("ThemeRegistry", {UI}, set()), ("ok", [THEME]))
eq("a user-declared class classifies as user", res.classify("Grid", set(), {"Grid"}),
   ("user", None))
eq("an unattributable name is unknown (never flagged)",
   res.classify("SomethingElse", set(), set()), ("unknown", None))

# ── enforce end to end ───────────────────────────────────────────────────────
R.section("enforce on a throwaway project")


def enforce_on(files, entry="main.yeet"):
    root = tempfile.mkdtemp(prefix="symres_test_")
    try:
        for rel, text in files.items():
            p = os.path.join(root, rel)
            os.makedirs(os.path.dirname(p), exist_ok=True)
            with open(p, "w") as f:
                f.write(text)
        entry_path = os.path.join(root, entry)
        prog = parse(open(entry_path).read())
        return symres.enforce(entry_path, prog.declarations, MANIFEST_DIR)
    finally:
        shutil.rmtree(root, ignore_errors=True)


YJSON = '{ "name": "symres_test", "namespace": "Test.Symres" }\n'

f_missing = enforce_on({"yeet.json": YJSON, "main.yeet": '''
class App {
    + (void) main {
        const COLS = 78;
        Window w = [Window initWithTitle:"t" width:COLS height:10];
    }
}
'''})
imports = [b for k, b in f_missing if k == "import"]
R.record("missing import yields exactly one finding", len(imports) == 1, f"findings={f_missing}")
R.record("the finding names Window and the fix `import Yeet.Graphics.UI: Window;`",
         len(imports) == 1 and "'Window'" in imports[0] and "import Yeet.Graphics.UI: Window;" in imports[0],
         f"findings={f_missing}")
R.record("the local constant COLS produces no finding",
         not any("COLS" in b for _, b in f_missing), f"findings={f_missing}")

f_ok = enforce_on({"yeet.json": YJSON, "main.yeet": '''
import Yeet.Graphics.UI: Window;
class App {
    + (void) main {
        Window w = [Window initWithTitle:"t" width:10 height:10];
        StringBuilder sb = [StringBuilder init];
    }
}
'''})
eq("imported and prelude names produce no findings", f_ok, [])

f_collide = enforce_on({"yeet.json": YJSON, "main.yeet": '''
class Style {
}
class App {
    + (void) main { }
}
'''})
coll = [b for k, b in f_collide if k == "collision"]
R.record("a local class named like a stdlib type is a collision naming its module",
         len(coll) == 1 and "'Style'" in coll[0] and "UI" in coll[0], f"findings={f_collide}")

sys.exit(R.finish())
