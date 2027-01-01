#!/usr/bin/env python3
"""
test_t1_value_crossings.py — T1 in-body value crossings are Yeet errors, not silent
C++ conversions.

Eight assignment/return/parameter crossings already called _check_assign_types; FIVE
reached a bare C++ slot unchecked, so a C++ implicit conversion or a brace-init quirk
fired silently:

  1. property default            `Int p = true;`            (enum/Bool/object into Int/…)
  2. typed array-literal element `Array#String xs = @[7]`   (count-ctor → 7 empty strings)
  3. `set:to:` on an Array#T     `[xs set:0 to:7]`
  4. enum payload field          `B { i: { name: 7 } }`
  5. `map:` closure return value `Array#Int = [xs map:{…return 0.9}]`

Each now routes through the covariance `_coerce`/`_assignable` hook: a CONFIDENT
mismatch is refused (Float→Int, enum↔scalar, Bool↔Int, object→Bool, Int→String…), the
one allowed widening still converts, and anything
uncertain is left alone (so nothing valid is refused). Position 5 is deliberately
conservative — refused only when the closure's result element is CERTAIN (a `return
<literal>` body), since a general closure result is not inferred.

Transpiles in-process (no g++): the transpiler layer of run_all_tests.py.
"""
import os
import sys

_HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.dirname(os.path.dirname(_HERE)))  # platform/
sys.path.insert(0, _HERE)
from _report import Reporter                                     # noqa: E402
from transpiler.lexer import Lexer                               # noqa: E402
from transpiler.parser import Parser                             # noqa: E402
from transpiler.codegen import CppCodeGen                        # noqa: E402
from transpiler.codegen_core import CodeGenError                 # noqa: E402

R = Reporter("T1 value crossings    (five unchecked in-body crossings are Yeet errors)")

PRELUDE = '''enum Color { Red Green }
enum Box { item: { String name; } }
enum NumBox { item: { Float r; } }
enum IntBox { item: { Int n; } }
class Animal { - (String) name { return "a"; } }
'''


def _run(body, extra=""):
    """Transpile PRELUDE + extra + App.main(body); return the CodeGenError text or None."""
    src = PRELUDE + extra + "class App {\n  + (Int) main {\n" + body + "\n    return 0;\n  }\n}\n"
    gen = CppCodeGen()
    gen.imported_modules = set()
    gen._strict_null = True
    try:
        gen.generate(Parser(Lexer(src).tokenize()).parse())
    except CodeGenError as e:
        return str(e) + " | " + (getattr(e, "hint", "") or "")
    except Exception as e:  # noqa: BLE001
        return f"__wrong__: {type(e).__name__}: {e}"
    return None


def refuses(name, body, needle, extra=""):
    r = _run(body, extra)
    passed = bool(r) and not r.startswith("__wrong__") and needle in r
    R.record(name, passed, r or "accepted")


def ok(name, body, extra=""):
    r = _run(body, extra)
    R.record(name, r is None, r or "")


# ── position 1: property default ──────────────────────────────────────────────
R.section("1. property default `T p = v;`")
refuses("Bool into Int", "", "cannot assign 'Bool' to 'p'", extra="class C { Int p = true; }\n")
refuses("enum into Int", "", "cannot assign 'Color' to 'p'", extra="class C { Int p = Color.Green; }\n")
refuses("Int into String", "", "cannot assign 'Int' to 's'", extra="class C { String s = 7; }\n")
refuses("object into Int", "", "cannot assign",
        extra="class C { Int p = [Animal init]; }\n")
ok("Int into Int", "", extra="class C { Int p = 3; }\n")
ok("Int into Float (the one widening)", "", extra="class C { Float f = 3; }\n")
ok("String into String", "", extra="class C { String s = \"x\"; }\n")

# ── position 2: typed array-literal element (the count-ctor trap) ─────────────
R.section("2. `Array#T xs = @[v]` element (closes array_literal_count_trap)")
refuses("Int into Array#String (was 7 empty strings)", "    Array#String xs = @[7];", "can't hold an Int")
refuses("String into Array#Int", "    Array#Int xs = @[\"a\"];", "can't hold a String")
ok("Array#Int = @[1,2,3]", "    Array#Int xs = @[1, 2, 3];")
ok("Array#String = @[\"a\",\"b\"]", "    Array#String xs = @[\"a\", \"b\"];")
ok("Array#Float = @[7] (Int element widens)", "    Array#Float xs = @[7];")

# ── position 3: `set:to:` element on an Array#T ──────────────────────────────
R.section("3. `[xs set:i to:v]` element on an Array#T")
refuses("Int into Array#String set:to:", "    Array#String xs = @[\"a\"];\n    [xs set:0 to:7];",
        "takes a String")
ok("String into Array#String set:to:", "    Array#String xs = @[\"a\"];\n    [xs set:0 to:\"b\"];")
ok("Int into Array#Int set:to:", "    Array#Int xs = @[1];\n    [xs set:0 to:2];")

# ── position 4: enum payload field ───────────────────────────────────────────
R.section("4. enum payload field `{ f: v }`")
refuses("Int into a String field", "    Box b = Box { item: { name: 7 } };", "field 'name' can't hold an Int")
refuses("enum into an Int field", "    IntBox b = IntBox { item: { n: Color.Green } };",
        "field 'n' can't hold a Color")
ok("String into a String field", "    Box b = Box { item: { name: \"ok\" } };")
ok("Int into a Float field (widens)", "    NumBox b = NumBox { item: { r: 7 } };")

# ── position 5: map: closure return value (conservative) ─────────────────────
R.section("5. `map:` closure return (refused only when the element is certain)")
refuses("Float literal result into Array#Int",
        "    Array#Int ys = [@[1,2,3] map:@(Int)x do:{ return 0.9; }];", "produces an Array#Float")
ok("Int literal result into Array#Int",
   "    Array#Int ys = [@[1,2,3] map:@(Int)x do:{ return 1; }];")
ok("Float result into Array#Float",
   "    Array#Float ys = [@[1,2,3] map:@(Int)x do:{ return 0.9; }];")
ok("param-dependent result stays silent (conservative, not inferred)",
   "    Array#Int ys = [@[1,2,3] map:@(Int)x do:{ return x + 1; }];")

# ── the _assignable enum extension (Int↔enum at the already-checked crossings) ─
R.section("enum↔scalar is now a confident mismatch at every checked crossing")
refuses("Int into an enum local (declaration)", "    Color c = 7;", "cannot assign 'Int' to 'c'")
ok("the enum case itself", "    Color c = Color.Red;")

raise SystemExit(R.finish())
