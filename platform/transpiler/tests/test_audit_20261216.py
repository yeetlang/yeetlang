#!/usr/bin/env python3
"""
test_audit_20261216.py — the front-end findings of the adversarial audit of
. Each case failed before its fix.

What is pinned:
  L1  a closure's body is a block: `do:5`, `do:x * 2`, `do:[self save]` and a closure with no
      `do:` are parse errors — they used to compile to a closure that ran nothing, reach g++,
      or crash the code generator;
  L2  a name that a C header defines as a macro (macro_guard.py): the names are found from the
      compiler, an `#undef` follows the include block, a program with no such name is emitted
      unchanged, and a macro the generated code itself needs is a Yeet diagnostic;
  L3  a type name where a value is needed is refused in every position, not only as an operand;
  N1  a non-optional reference property of a class with no initialiser is an error;
  D1  `??` chains, right-associative;       D2  a prefix operator may follow unary minus;
  D3  a size asked for under the other spelling gets the right hint;
  D6  "has no method / property" speaks of the type, not of the manifest;
  D8  a value that takes a visible type's name is a warning;
  M1  a flat chain of several hundred operands compiles;
  T1  the generated test main: seeded run order, a fresh suite per test, guarded setup and
      teardown, and `line:` stamped on a suite's asserts.

The run-time side (Observe, OTLP, Logging, OS) is in those modules' own tests.

Runs in-process through yeetc._parse_and_codegen. Standalone or via run_all_tests.py.
"""
import sys, os, io, re, contextlib, tempfile, shutil
_HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.dirname(os.path.dirname(_HERE)))   # platform/ for transpiler.*
from transpiler import yeetc, macro_guard
from transpiler.lexer import Lexer
from transpiler.parser import Parser, ParseError

sys.path.insert(0, _HERE)
from _report import Reporter
R = Reporter("Audit 2026-12-16      (closure bodies, macro names, type-as-value, null properties, test runner)")
_ANSI = re.compile(r"\x1b\[[0-9;]*m")
yeetc._raise_recursion_limit()


def run(src):
    """(ok, cpp, out): compile `src` in-process; `out` is everything printed."""
    d = tempfile.mkdtemp(prefix="yeet_audit1216_")
    path = os.path.join(d, "main.yeet")
    with open(path, "w") as f:
        f.write("// yeet:allow-multiclass\n" + src)
    buf, cpp, ok = io.StringIO(), "", True
    try:
        with contextlib.redirect_stdout(buf), contextlib.redirect_stderr(buf):
            res = yeetc._parse_and_codegen(path)
            cpp = res[3] or ""
    except SystemExit:
        ok = False
    except RecursionError:
        ok = False
        buf.write("\n__RECURSION__")
    except Exception as e:  # noqa: BLE001
        ok = False
        buf.write(f"\n__OTHER__ {type(e).__name__}: {e}")
    finally:
        shutil.rmtree(d, ignore_errors=True)
    return ok, cpp, _ANSI.sub("", buf.getvalue())


def main_with(body, classes="", imports=""):
    return f"{imports}\n{classes}\nclass App {{\n    + (void) main {{\n        ConsoleStream o = [Console stdout];\n{body}\n    }}\n}}\n"


def refused(name, src, *needles, absent=("__OTHER__",)):
    ok, _cpp, out = run(src)
    bad = [n for n in needles if n not in out] + [f"unexpected {a!r}" for a in absent if a in out]
    if ok:
        R.fail(name, "accepted; expected a diagnostic")
    elif bad:
        R.fail(name, f"missing {bad}; got: {out.strip()[-300:]}")
    else:
        R.ok(name)


def accepted(name, src, *in_cpp, warn=None, no_warn=None):
    ok, cpp, out = run(src)
    if not ok:
        R.fail(name, f"refused: {out.strip()[-300:]}")
    elif any(n not in cpp for n in in_cpp):
        R.fail(name, f"generated C++ lacks {[n for n in in_cpp if n not in cpp]}")
    elif warn and warn not in out:
        R.fail(name, f"expected a warning containing {warn!r}; got: {out.strip()[-200:]}")
    elif no_warn and no_warn in out:
        R.fail(name, f"unexpected warning containing {no_warn!r}")
    else:
        R.ok(name)


# ── L1: a closure's body is a block ──────────────────────────────────────────
R.section("L1  a closure's body is a block")
ARR = "        Array#Int xs = @[1, 2];\n"
refused("do: followed by a literal", main_with(ARR + "        [xs forEach:@(Int)x do:5];"),
        "a closure's body is a block")
refused("do: followed by a send (it was never sent)", main_with(ARR + "        [xs forEach:@(Int)x do:[o writeLine:\"x\"]];"),
        "a closure's body is a block")
refused("do: followed by an expression (reached g++)", main_with(ARR + "        Array#Int ys = [xs map:@(Int)x do:x * 2];"),
        "a closure's body is a block", "return x * 2")
refused("async: followed by a value", main_with(ARR + "        [xs forEach:@(Int)x async:5];"),
        "'async:' must be followed by")
refused("a closure with no do: at all", main_with(ARR + "        [xs forEach:@(Int)x];"),
        "this closure has no body")
refused("@with:<> with no body", main_with("        Int n = 1;\n        [o writeLine:@with:<n>];"),
        "this closure has no body")
accepted("the block form still parses", main_with(ARR + "        [xs forEach:@(Int)x with:<o> do:{ [o writeLine:$\"{x}\"]; }];"))
accepted("a captureless closure after a `do:` selector",
         main_with("        Int n = 1;\n        [OS after:1 do:@with:<n> do:{ Int m = n; }];", imports="import Yeet.Foundation.OS: OS;"))
accepted("a two-parameter closure", main_with(ARR + "        Array#Int s = [xs sortedBy:@(Int)a compare:(Int)b do:{ return a < b; }];"))
accepted("`do:` as an ordinary selector of a user method is untouched",
         main_with("        [App run:1 do:5];", classes="") .replace("class App {", "class App {\n    + (void) run:(Int)a do:(Int)b { }"))

# ── L3: a type name where a value is needed ─────────────────────────────────
R.section("L3  a type name where a value is needed")
PRE = "        Array#Int xs = @[1, 2];\n        Map#Int m = [Map init];\n"
for label, stmt, where in [
    ("an argument to a platform method", '[o writeLine:String];', "the argument of 'writeLine:'"),
    ("an argument to a user method", '[o writeLine:$"{[App take:Int]}"];', "the argument of 'take:'"),
    ("a collection element argument", '[xs append:Int];', "the argument of 'append:'"),
    ("a class as a Map value", '[m set:"k" to:App];', "the argument of 'to:'"),
    ("an array element", 'Array#Int ys = @[1, Int];', "an array element"),
    ("an interpolation slot", '[o writeLine:$"{String}"];', "an interpolation slot"),
    ("an operand of ??", 'Int d = App ?? 3;', "an operand of '??'"),
]:
    refused(label, main_with(PRE + "        " + stmt).replace("class App {", "class App {\n    + (Int) take:(Int)n { return n; }"),
            "is a type, not a value", where)
refused("an instance method sent to a built-in type", main_with('        [o writeLine:[String uppercased]];'),
        "'uppercased' is a method of a String value")
refused("a property read through a built-in type", main_with('        [o writeLine:$"{String.length}"];'),
        "reads a property through the type name")
refused("an operand keeps its own message", main_with(PRE + "        Int c = xs.count + Int;"),
        "'+' needs a value on each side")
refused("an undeclared name is still 'not declared'", main_with("        [o writeLine:Nodee];"),
        "'Nodee' is not declared", absent=("is a type, not a value", "__OTHER__"))
refused("a send with no selector on a value", main_with("        Array#Int xs = @[1];\n        Int v = [xs :0];"),
        "this send has no selector")
accepted("the type slots of typed collections",
         main_with("        Array a = [Array initWithType:Thing];\n        Set s = [Set initWithType:String];\n"
                   "        Map mm = [Map initWithKeys:String withValues:Int];\n        Int k = [Int: 42];",
                   classes="class Thing { Int v = 1; }"))
accepted("class-level sends and constants", main_with('        [o writeLine:[String fromAscii:65]];\n        [o writeLine:$"{Thing.SIDES}"];',
                                                      classes="class Thing { const Int SIDES = 4; }"))

# ── N1: a non-optional reference property with no initialiser ───────────────
R.section("N1  a non-optional reference property")
HOLDER = "class Node { Int v = 1; }\nclass Holder { %s - (void) adopt:(Node)n { self.child = n; } }"
refused("assigned only by a method, class has no initialiser", main_with("        Holder h = [Holder init];", classes=HOLDER % "Node child;"),
        "declares the non-optional reference property 'child'", "has no initialiser")
accepted("declared optional", main_with("        Holder h = [Holder init];", classes=HOLDER % "Node? child;"))
accepted("given a default", main_with("        Holder h = [Holder init];", classes=HOLDER % "Node child = [Node init];"))
accepted("assigned by its initialiser", main_with("        Holder h = [Holder initWith:[Node init]];",
         classes="class Node { Int v = 1; }\nclass Holder { Node child; - initWith:(Node)n { self.child = n; } }"))
accepted("a weak property is exempt", main_with("        Holder h = [Holder init];",
         classes="class Node { Int v = 1; }\nclass Holder { weak { Node child; } - (void) adopt:(Node)n { self.child = n; } }"))
accepted("a value-typed property needs nothing", main_with("        Holder h = [Holder init];",
         classes="class Holder { String name; Array#Int xs; Int n; }"))

# ── D1 / D2 / M1: the parser ─────────────────────────────────────────────────
R.section("D1 D2 M1  ?? chains, prefix operators, long flat chains")
OPT = "class Src { + (Int?) none { return null; } }"
accepted("a ?? b ?? c", main_with("        Int? p = [Src none]; Int? q = [Src none];\n        Int c = p ?? q ?? 3;", classes=OPT))


def parse_expr(text):
    return Parser(Lexer("class A { - (void) f { x = " + text + "; } }").tokenize()).parse()


try:
    prog = parse_expr("a ?? b ?? c")
    stmt = prog.declarations[0].members[0].body[0]
    val = stmt.value
    right_assoc = (type(val).__name__ == "OrExpr" and type(val.default).__name__ == "OrExpr"
                   and type(val.value).__name__ != "OrExpr")
    R.ok("?? is right-associative: a ?? (b ?? c)") if right_assoc else R.fail("?? is right-associative", repr(val)[:200])
except Exception as e:  # noqa: BLE001
    R.fail("?? is right-associative", f"{type(e).__name__}: {e}")
accepted("- -1, -~n and 10 - -n", main_with("        Int n = 5;\n        Int a = - -1;\n        Int b = -~n;\n        Int c = 10 - -n;"))
accepted("!! and ~~ as before", main_with("        Bool t = !!true;\n        Int d = ~~5;"))
if sys.version_info >= (3, 11):
    accepted("a flat ++ chain of 1000 operands", main_with('        String s = "a"' + ' ++ "a"' * 1000 + ";"))
else:
    R.fail("a flat ++ chain of 1000 operands", "needs Python 3.11+ (the recursion limit is only raised there)")  # a missing dependency fails (module selection design §6)
ok, _cpp, out = run(main_with("        Int x = " + "(" * 3000 + "1" + ")" * 3000 + ";"))
R.ok("real nesting 3000 deep is still one clean diagnostic") if (not ok and "nested too deeply" in out and "__OTHER__" not in out) \
    else R.fail("real nesting 3000 deep", out.strip()[-200:])

# ── D3 / D6 / D8: diagnostics ────────────────────────────────────────────────
R.section("D3 D6 D8  diagnostics")
refused("[array length] suggests count", main_with("        Array#Int xs = @[1];\n        [o writeLine:$\"{[xs length]}\"];"),
        "'Array' has no method 'length'", "did you mean 'count'")
refused("a property that is really a method says so", main_with('        Bytes b = [Bytes fromString:"ab"];\n        [o writeLine:$"{b.count}"];'),
        "'count' is a method of 'Bytes', not a property", "[b count]", absent=("manifest", "__OTHER__"))
# a Bytes size is `count` only (it had `length` as a property beside it)
refused("Bytes' size is count, not length — as a dot", main_with('        Bytes b = [Bytes fromString:"ab"];\n        [o writeLine:$"{b.length}"];'),
        "'Bytes' has no property 'length': its size is `count`", "[b count]", absent=("manifest", "__OTHER__"))
refused("... and as a send", main_with('        Bytes b = [Bytes fromString:"ab"];\n        [o writeLine:$"{[b length]}"];'),
        "'Bytes' has no method 'length'", "count", absent=("manifest", "__OTHER__"))
refused("an unknown selector names the nearest ones, not the manifest", main_with('        [o writeLin:"x"];'),
        "'ConsoleStream' has no method 'writeLin'", "writeLine", absent=("manifest", "routed", "__OTHER__"))
refused("an unknown class-level selector", main_with('        [Console printLine:"x"];'),
        "'Console' has no method 'printLine", absent=("manifest", "routed", "__OTHER__"))
accepted("a local named like its type warns", main_with("        Counter Counter = [Counter init];", classes="class Counter { Int n = 0; }"),
         warn="has the name of the type Counter")
accepted("a parameter named like a prelude type warns",
         main_with("        Int a = [App twice:2];").replace("class App {", "class App {\n    + (Int) twice:(Int)Console { return Console * 2; }"),
         warn="the parameter 'Console' has the name of the type Console")
accepted("an ordinary camelCase local does not", main_with("        Counter counter = [Counter init];", classes="class Counter { Int n = 0; }"),
         no_warn="has the name of the type")

# ── L2: header macros ────────────────────────────────────────────────────────
R.section("L2  a name that is a C header's macro")
import shutil as _sh
if not _sh.which("g++"):
    R.fail("macro guard", "no g++ on PATH: the macro set cannot be read")  # a missing dependency fails (module selection design §6)
else:
    ok, cpp, out = run("enum Signal { SIGINT SIGTERM }\n" + main_with(
        "        Signal s = Signal.SIGINT;\n        match s { .SIGINT : { [o writeLine:\"a\"]; }, .SIGTERM : { [o writeLine:\"b\"]; } }"))
    lines, cut = macro_guard.split_include_block(cpp) if ok else ([], None)
    undefs = [l for l in lines if l.startswith("#undef ")]
    if not ok:
        R.fail("an enum case named SIGINT", out.strip()[-200:])
    elif "#undef SIGINT" not in undefs or "#undef SIGTERM" not in undefs:
        R.fail("an enum case named SIGINT", f"no #undef for it; got {undefs}")
    elif lines.index("#undef SIGINT") < cut:
        R.fail("the #undef follows the include block", "it is inside it")
    elif 'os << "SIGINT"' not in cpp:
        R.fail("the case keeps its own name", "toString no longer prints SIGINT")
    else:
        R.ok("an enum case named SIGINT: undefined after the includes, its name unchanged")
    accepted("a class, a selector and a local named like macros",
             "class EINTR { - (Int) M_PI { return 3; } }\n" + main_with("        EINTR e = [EINTR init];\n        Int NAN = [e M_PI];\n        Int INT64_MAX = NAN + 1;"),
             "#undef EINTR", "#undef M_PI", "#undef NAN", "#undef INT64_MAX")
    ok, cpp, out = run(main_with('        Int count = 3;\n        [o writeLine:$"{count}"];'))
    R.ok("a program with no such name is emitted without an #undef") if (ok and "#undef" not in cpp) \
        else R.fail("a program with no such name is emitted without an #undef", out.strip()[-200:] or "found an #undef")
    refused("an enum case the generated code itself needs (EOF) is a Yeet diagnostic",
            "enum Mark { EOF Other }\n" + main_with("        Mark k = Mark.Other;"),
            "'EOF' can't be used as a name here", "rename it")
    accepted("the same word as a local is still fine (renamed)", main_with('        Int EOF = 26;\n        Int errno = 5;\n        [o writeLine:$"{EOF} {errno}"];'),
             "EOF_", "errno_")
    os.environ["YEET_MACRO_GUARD"] = "0"
    ok, cpp, out = run("enum Signal { SIGINT SIGTERM }\n" + main_with("        Signal s = Signal.SIGINT;"))
    del os.environ["YEET_MACRO_GUARD"]
    R.ok("YEET_MACRO_GUARD=0 turns it off") if (ok and "#undef" not in cpp) else R.fail("YEET_MACRO_GUARD=0 turns it off", "still guarded")

    # the scanner: only what the preprocessor would look at
    ids = macro_guard.body_identifiers(['int EOF_x = 1; // SIGINT in a comment', 'const char* s = "NAN in a string";',
                                        '#define M_PI 3', "char c = 'E'; /* INFINITY */ auto r = R\"x(RAND_MAX)x\"; BUFSIZ;"])
    want_in, want_out = {"EOF_x", "BUFSIZ"}, {"SIGINT", "NAN", "M_PI", "INFINITY", "RAND_MAX"}
    R.ok("the scanner skips comments, strings, raw strings and directive lines") if (want_in <= ids and not (want_out & ids)) \
        else R.fail("the scanner skips comments, strings, raw strings and directive lines", f"{sorted(ids)}")

    # the floor list is honest: every header macro the generator's own strings spell is protected
    table = macro_guard.macro_table('#include "yeet_core.h"', [d for d, _o in __import__("transpiler.platform_dirs", fromlist=["x"]).platform_extern_dirs()])
    if not table:
        R.fail("the generator's own macros are protected", "the runtime header did not preprocess here")   # a real error (§6)
    else:
        keep = macro_guard.protected_macros(table, None, with_generator=True)
        R.ok("the generator's own macros are protected (STDERR_FILENO, EOF, NULL, errno)") if {"STDERR_FILENO", "EOF", "NULL", "errno"} <= keep \
            else R.fail("the generator's own macros are protected", f"{sorted(keep)[:20]}")
        R.ok("ordinary macros are not (SIGINT, NAN, EINTR)") if not ({"SIGINT", "NAN", "EINTR"} & keep) \
            else R.fail("ordinary macros are not protected", f"{sorted({'SIGINT', 'NAN', 'EINTR'} & keep)}")

# ── T1: the generated test main ─────────────────────────────────────────────
R.section("T1  the test runner")
main_src = yeetc._generate_test_main([{"class": "FooTests", "tests": ["testA", "testB"], "file": "/x/tests/FooTests.yeet"},
                                      {"class": "EmptyTests", "tests": [], "file": None}])
checks = [
    ("tests run in the order the seed gives", "[runner orderFor:2]" in main_src and "if (which0 == 1)" in main_src),
    ("each test gets its own suite object", main_src.count("FooTests s") == 2 and main_src.count("[FooTests init]") == 2),
    ("setup is inside the try", "try { [s0 setup]; began0 = true; [s0 testA]; }" in main_src),
    ("teardown is guarded and always attempted", "try { [s0 teardown]; }" in main_src and "teardown threw: " in main_src),
    ("a failure carries its file", 'file:"FooTests.yeet"' in main_src),
    ("a suite with no tests emits nothing", "EmptyTests" not in main_src),
]
for name, cond in checks:
    R.ok(name) if cond else R.fail(name, main_src[:400])
try:
    Parser(Lexer(main_src).tokenize()).parse()
    R.ok("the generated main parses")
except ParseError as e:
    R.fail("the generated main parses", str(e))

from transpiler.ast_nodes import MessageSend
suite = Parser(Lexer(
    "class FooTests : YeetTest {\n"
    "    - (void) testA {\n"
    "        [self assert:(1 == 1)];\n"
    "        [self assert:(1 == 2) message:\"m\"];\n"
    "        [self assertNot:false];\n"
    "        [self assertNot:false message:\"m\"];\n"
    "        [self helper:3];\n"
    "    }\n"
    "    - (void) helper:(Int)n { }\n"
    "}\n"
    "class NotATest { - (void) assert:(Bool)b { } - (void) f { [self assert:true]; } }\n").tokenize()).parse()
yeetc._stamp_assert_lines(suite.declarations, {"FooTests"})
import dataclasses


def sends(node, out):
    if isinstance(node, (list, tuple)):
        for x in node:
            sends(x, out)
    elif dataclasses.is_dataclass(node) and not isinstance(node, type):
        if isinstance(node, MessageSend):
            out.append([p.selector for p in node.parts] + [getattr(node.parts[-1].argument, "value", None)])
        for f in dataclasses.fields(node):
            sends(getattr(node, f.name, None), out)
    return out


got = sends(suite.declarations[0], [])
want = [["assert", "line", 3], ["assert", "message", "line", 4], ["assertNot", "line", 5], ["assertNot", "message", "line", 6]]
R.ok("a suite's asserts are stamped with their line") if all(w in got for w in want) else R.fail("a suite's asserts are stamped with their line", f"{got}")
R.ok("other sends are left alone") if ["helper", 3] in got else R.fail("other sends are left alone", f"{got}")
other = sends(suite.declarations[1], [])
R.ok("a class that is not a suite is left alone") if all("line" not in s for s in other) else R.fail("a class that is not a suite is left alone", f"{other}")

raise SystemExit(R.finish())
