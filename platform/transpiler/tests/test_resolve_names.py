#!/usr/bin/env python3
"""
test_resolve_names.py — a name is a value or a type by LOOKUP, never by spelling
.

The : capitalising a class is a coding convention, and "the parser
should not be using a coding convention as a parser rule". Until this change the
lexer turned every capitalised word into its own token (TYPE_NAME) and the parser
decided "type or value" from it — so `const WIDTH = 78;` read as a type wherever it
was used (and could not be captured by a closure), and `class thing` did not parse.

What is pinned here:
  • the lexer has one name token, and neither front end reads a name's case (the one
    case-keyed rule left, `init` + an uppercase letter naming an initialiser, is about
    a selector's spelling and is listed, so a new one cannot slip in);
  • the parser hands every bare name over as a NameExpr, and Parser.parse() leaves
    none behind;
  • the resolver's scope rules, one by one: what binds a value, from where, until where;
  • whole programs: types in lower case, values in upper case, shadowing in both
    directions, and the diagnostics for a name used as the wrong kind of thing;
  • a native parser binary built for an older grammar is not trusted;
  • the C++ oracle tool (tools/cpp_oracle.py) records, compares, and notices a change.

Pure Python, no g++. Standalone or via run_all_tests.py.
"""
import contextlib
import io
import json
import os
import re
import shutil
import stat
import subprocess
import sys
import tempfile

_HERE = os.path.dirname(os.path.abspath(__file__))
_TRANSPILER = os.path.dirname(_HERE)
_PLATFORM = os.path.dirname(_TRANSPILER)
sys.path.insert(0, _PLATFORM)
sys.path.insert(0, _HERE)
from _report import Reporter
from transpiler import yeetc, resolve_names, ast_nodes
from transpiler import parser as parser_mod
from transpiler.lexer import Lexer, TokenType
from transpiler.parser import Parser

R = Reporter("Name resolution       (a name is a value or a type by lookup, not by its case)")
_ANSI = re.compile(r"\x1b\[[0-9;]*m")
os.environ.pop("YEET_N3_OFF", None)


def eq(label, got, want):
    R.record(label, got == want, f"got {got!r}, want {want!r}")


def walk(node):
    if isinstance(node, (list, tuple)):
        for e in node:
            yield from walk(e)
    elif hasattr(node, "__dataclass_fields__"):
        yield node
        for f in node.__dataclass_fields__:
            yield from walk(getattr(node, f, None))


# ── 1. the lexer ────────────────────────────────────────────────────────────
R.section("the lexer: one kind of name")

toks = [(t.type.name, t.value) for t in Lexer("Apple apple ID _x int Window").tokenize()
        if t.type.name not in ("EOF", "NEWLINE")]
eq("every name is an IDENTIFIER, however it is spelt", toks,
   [("IDENTIFIER", v) for v in ("Apple", "apple", "ID", "_x", "int", "Window")])
R.record("there is no TYPE_NAME token", "TYPE_NAME" not in TokenType.__members__)


def case_tests(path, pattern):
    with open(os.path.join(_TRANSPILER, path), encoding="utf-8") as f:
        return [ln.strip() for ln in f if re.search(pattern, ln) and not ln.lstrip().startswith(("#", "//"))]


eq("lexer.py never reads a name's case", case_tests("lexer.py", r"\.isupper\(\)|\.islower\(\)|\.istitle\(\)"), [])
eq("the native lexer never reads a name's case",
   case_tests("yeet_lexer/src/YeetLex.yeet", r"isUppercase|isLowercase"), [])
py_case = case_tests("parser.py", r"\.isupper\(\)|\.islower\(\)|\.istitle\(\)")
R.record("parser.py reads case in one rule only: `init` + an uppercase letter is an initialiser's selector",
         len(py_case) == 2 and all("init" in ln for ln in py_case), "\n".join(py_case))
nat_case = case_tests("yeet_parser/src/YeetParse.yeet", r"isUppercase|isLowercase")
R.record("… and so does the native parser", len(nat_case) == 1 and "c5" in nat_case[0], "\n".join(nat_case))
for path in ("parser.py", "yeet_parser/src/YeetParse.yeet", "yeet_lexer/src/YeetLex.yeet"):
    with open(os.path.join(_TRANSPILER, path), encoding="utf-8") as f:
        code = [ln for ln in f if not ln.lstrip().startswith(("#", "//"))]
    R.record(f"{path} names no TYPE_NAME token", not any('TYPE_NAME' in ln for ln in code))


# ── 2. the parser decides shape, never kind ─────────────────────────────────
R.section("the parser: a bare name is a NameExpr; parse() leaves none")

SHAPE = """
class thing {
    Int n = LIMIT;
    - (Int) f:(Int)N {
        const WIDTH = 78;
        thing t = [thing init];
        return [t g:WIDTH] + N + $"{WIDTH}".length;
    }
}
"""
shape = Parser(Lexer(SHAPE).tokenize())._parse_python()
kinds = {type(n).__name__ for n in walk(shape.declarations)}
R.record("the parser makes NameExpr nodes", "NameExpr" in kinds)
R.record("the parser makes no IdentifierExpr or TypeRefExpr", not (kinds & {"IdentifierExpr", "TypeRefExpr"}),
         str(sorted(kinds)))
full = Parser(Lexer(SHAPE).tokenize()).parse()
R.record("Parser.parse() leaves no NameExpr (interpolation slots included)",
         not any(isinstance(n, ast_nodes.NameExpr) for n in walk(full.declarations)))


# ── 3. the scope rules ──────────────────────────────────────────────────────
R.section("the resolver: what binds a value, from where, until where")


def resolved(body, params="", member=None):
    """[(name, 'value'|'type')] for every bare name in a method body, in source order."""
    src = member or f"class A {{\n    - (void) f{params} {{\n{body}\n    }}\n}}\n"
    prog = Parser(Lexer(src).tokenize()).parse()
    out = []
    for n in walk(prog.declarations):
        if isinstance(n, ast_nodes.IdentifierExpr):
            out.append((n.line, n.col, n.name, "value"))
        elif isinstance(n, ast_nodes.TypeRefExpr):
            out.append((n.line, n.col, n.name, "type"))
    return [(nm, k) for _, _, nm, k in sorted(out)]


eq("a parameter is a value, whatever its case",
   resolved("        [Console log:N];", params=":(Int)N"), [("Console", "type"), ("N", "value")])
eq("a typed local, a const and a bare declaration are values from their declaration on",
   resolved("        Int ID = 1;\n        const WIDTH = ID;\n        Area = WIDTH;\n        [Area f];"),
   [("ID", "value"), ("WIDTH", "value"), ("Area", "value")])
eq("before its declaration a name is not the local",
   resolved("        [Cols f];\n        const Cols = 3;\n        [Cols f];"), [("Cols", "type"), ("Cols", "value")])
eq("an initialiser does not see the name it declares (`Window Window = [Window init];`)",
   resolved("        Window Window = [Window init];\n        [Window show];"),
   [("Window", "type"), ("Window", "value")])
eq("a lower-case name with no binding is a type reference (`thing t = [thing init];`)",
   resolved("        thing t = [thing init];\n        [t go];"), [("thing", "type"), ("t", "value")])
eq("a block's local ends with the block",
   resolved("        if (true) {\n            Int Row = 1;\n            [Row f];\n        }\n        [Row f];"),
   [("Row", "value"), ("Row", "type")])
eq("an inner block sees the enclosing block's locals",
   resolved("        Int Row = 1;\n        if (true) { [Row f]; } else { [Row g]; }"), [("Row", "value"), ("Row", "value")])
eq("a closure's parameter and captures are values in its body; so is an uncaptured local of the method",
   resolved("        const WIDTH = 1;\n        const Other = 2;\n"
            "        [xs forEach:@(Int)X with:<WIDTH as W> do:{ [X f]; [W f]; [WIDTH f]; [Other f]; }];\n"
            "        [X f];", params=":(Array)xs"),
   [("xs", "value"), ("X", "value"), ("W", "value"), ("WIDTH", "value"), ("Other", "value"), ("X", "type")])
eq("with:<self as Me> binds the alias",
   resolved("        [xs forEach:@(Int)x with:<self as Me> do:{ [Me f]; }];\n        [Me f];", params=":(Array)xs"),
   [("xs", "value"), ("Me", "value"), ("Me", "type")])
eq("a catch binding lives in its catch body",
   resolved("        try { [E f]; } catch:(Exception)E { [E f]; }\n        [E f];"),
   [("E", "type"), ("E", "value"), ("E", "type")])
eq("a repeat index lives in its body; the count is outside it",
   resolved("        repeat I as I { [I f]; }\n        [I f];"), [("I", "type"), ("I", "value"), ("I", "type")])
eq("a match binding lives in its arm",
   resolved("        match s {\n            .big Parts: { [Parts f]; }\n            _: { [Parts f]; }\n        }",
            params=":(Shape)s"), [("s", "value"), ("Parts", "value"), ("Parts", "type")])
eq("a bare name as a match arm is resolved like any expression",
   resolved("        const Red = 1;\n        match n {\n            Red: { return; }\n            Blue: { return; }\n            _: { return; }\n        }",
            params=":(Int)n"), [("n", "value"), ("Red", "value"), ("Blue", "type")])
eq("a computed setter's parameter is a value in the setter only",
   resolved("", member="class A {\n    computed Int x {\n        get { return V; }\n        set(V) { [V f]; }\n    }\n}\n"),
   [("V", "type"), ("V", "value")])
eq("a property initialiser has no locals: its names are types",
   resolved("", member="class A {\n    Int n = LIMIT;\n    const Thing T = [Thing init];\n}\n"),
   [("LIMIT", "type"), ("Thing", "type")])
eq("a name inside an interpolation slot is resolved in the scope of the string",
   resolved('        const WIDTH = 1;\n        String s = $"{WIDTH} of {Total}";'), [("WIDTH", "value"), ("Total", "type")])
eq("resolve_expression takes the names in scope",
   [type(resolve_names.resolve_expression(Parser(Lexer(src).tokenize()).parse_expression(), ["WIDTH"])).__name__
    for src in ("WIDTH", "Width")], ["IdentifierExpr", "TypeRefExpr"])


# ── 4. whole programs ───────────────────────────────────────────────────────
def run(src, files=None):
    d = tempfile.mkdtemp(prefix="yeet_names_")
    path = os.path.join(d, "main.yeet")
    with open(path, "w") as f:
        f.write("// yeet:allow-multiclass\n" + src)
    for rel, text in (files or {}).items():
        p = os.path.join(d, rel)
        os.makedirs(os.path.dirname(p), exist_ok=True)
        with open(p, "w") as f:
            f.write(text)
    buf, ok, cpp = io.StringIO(), True, None
    try:
        with contextlib.redirect_stdout(buf), contextlib.redirect_stderr(buf):
            cpp = yeetc._parse_and_codegen(path)[3]
    except SystemExit:
        ok = False
    except Exception as e:  # noqa: BLE001
        ok = False
        buf.write(f"\n__OTHER__ {type(e).__name__}: {e}")
    finally:
        shutil.rmtree(d, ignore_errors=True)
    return ok, _ANSI.sub("", buf.getvalue()), cpp


def same_cpp(a, b):
    """Two emitted programs, compared without the line that names the source file."""
    strip = lambda t: re.sub(r"^// yeetfile:.*$", "", t or "", flags=re.M)
    return a is not None and b is not None and strip(a) == strip(b)


def accepts(label, src, **kw):
    ok, out, _ = run(src, **kw)
    R.record(label, ok, out[-700:])


def refuses(label, src, *needles, **kw):
    ok, out, _ = run(src, **kw)
    flat = re.sub(r"\s+", " ", out)
    R.record(label, (not ok) and "__OTHER__" not in out and all(n in flat for n in needles),
             ("accepted" if ok else out[-700:]))


def app(body, extra=""):
    return extra + "class App {\n    + (void) main {\n" + body + "\n    }\n}\n"


R.section("programs: types in lower case")
LOWER = """
protocol labelled {
    - (String) label
}
class thing <labelled> {
    Int n = 2;
    const Int LIMIT = 9;
    - (String) label { return "thing"; }
    - (Int) twice { return self.n * 2; }
    + (thing) make { return [thing init]; }
}
class smallThing : thing {
    - (String) label { return "small"; }
}
enum shade {
    dark
    light
}
enum paint {
    plain
    mixed: { Int percent; }
}
class oops : Exception {
    - initWithMessage:(String)m { [super initWithMessage:m]; }
}
"""
accepts("a lower-case class, subclass, protocol, enum and exception: declared and used every way",
        app('        thing t = [thing make];\n        thing? none = null;\n        smallThing s = [smallThing init];\n'
            '        labelled l = s;\n        Array#thing ts = [Array initWithType:thing];\n        [ts append:t];\n'
            '        Int n = [t twice] + thing.LIMIT;\n        shade d = shade.dark;\n'
            '        const lit = shade { light };\n        paint p = paint { mixed: { percent: 3 } };\n'
            '        match p {\n            paint.mixed parts : { n = parts.percent; }\n            .plain : { n = 0; }\n        }\n'
            '        try { throw [oops initWithMessage:"x"]; } catch:(oops)e { n = 1; }\n'
            '        [ts forEach:@(thing)each with:<n> do:{ n = n + each.n; }];', LOWER))
ok, out, cpp = run(app('        thing t = [thing init];\n        Int n = [t twice];', LOWER))
ok2, out2, cpp2 = run(app('        Thing t = [Thing init];\n        Int n = [t twice];',
                          LOWER.replace("smallThing", "SmallThing").replace("thing", "Thing").replace('"Thing"', '"thing"')))
R.record("the C++ for a lower-case class is the C++ for the capitalised one, under its own name",
         ok and ok2 and same_cpp(cpp.replace("smallThing", "SmallThing").replace("thing", "Thing"),
                                 cpp2.replace("thing", "Thing")), (out + out2)[-400:])
accepts("a lower-case type imported from another namespace, under a lower-case alias",
        "import Alice.Shapes: thing as item, shade;\n"
        + app('        item t = [item init];\n        shade s = shade.dark;\n        Int n = [t twice];'),
        files={"yeet.json": '{ "name": "t", "namespace": "Test", "targets": { "_": { "input": "main.yeet", "output": "t" } },'
                            ' "wad": { "dependencies": {} } }',
               "vendor/local/Alice.Shapes/yeet.json": '{ "name": "shapes", "namespace": "Alice.Shapes", "version": "1.0.0" }',
               "vendor/local/Alice.Shapes/src/thing.yeet": "class thing {\n    Int n = 2;\n    - (Int) twice { return self.n * 2; }\n}\n",
               "vendor/local/Alice.Shapes/src/shade.yeet": "enum shade {\n    dark\n    light\n}\n"})

R.section("programs: values in upper case")
accepts("const WIDTH, a typed Int ID, a nullable Int? MAYBE, a bare TOTAL; arithmetic and sends on them",
        app('        const WIDTH = 78;\n        Int ID = 7;\n        Int? MAYBE = null;\n        TOTAL = WIDTH + ID;\n'
            '        TOTAL = TOTAL - 1;\n        Int neg = -WIDTH;\n        String s = [TOTAL toString];\n'
            '        Bool b = (MAYBE == null);'))
accepts("a capitalised parameter, closure parameter, capture, aliased capture, and repeat / catch / match bindings",
        app('        Array#Int xs = @[1, 2];\n        const WIDTH = 10;\n        Int Total = 0;\n'
            '        [xs forEach:@(Int)X with:<WIDTH, Total> do:{ Total = Total + X * WIDTH; }];\n'
            '        [xs forEach:@(Int)x with:<WIDTH as W, Total as T> do:{ T = T + x + W; }];\n'
            '        repeat 3 as I { Total = Total + I; }\n'
            '        try { [App twice:Total]; } catch:(Exception)E { Total = 0; }\n'
            '        paint p = paint { mixed: { percent: 3 } };\n'
            '        match p {\n            .mixed Parts : { Total = Parts.percent; }\n            _ : { Total = 0; }\n        }',
            LOWER).replace("    + (void) main {", "    + (Int) twice:(Int)N { return N * 2; }\n    + (void) main {"))
ok, out, cpp = run(app('        const WIDTH = 78;\n        Int a = WIDTH - 1;'))
ok2, out2, cpp2 = run(app('        const width = 78;\n        Int a = width - 1;'))
R.record("a capitalised local compiles to exactly what the lower-case one does",
         ok and ok2 and same_cpp(cpp.replace("WIDTH", "width"), cpp2), (out + out2)[-400:])
accepts("match and repeat on a capitalised local: `match Subject {` is the name, then the block",
        app('        const Subject = shade.light;\n        Int n = 0;\n'
            '        match Subject {\n            .dark : { n = 1; }\n            .light : { n = 2; }\n        }\n'
            '        const Count = 3;\n        repeat Count { n = n + 1; }\n'
            '        match (shade { dark }) {\n            .dark : { n = 0; }\n            _ : { n = 1; }\n        }', LOWER))

R.section("programs: one spelling, two things")
accepts("`Window window`-style: a type and a local that differ only in case",
        app('        ID id = [ID init];\n        Int n = id.value;', "class ID {\n    Int value = 7;\n}\n"))
accepts("a local with the very spelling of a type: the initialiser names the type, later uses the local",
        app('        Int thing = [thing make].n;\n        String s = [thing toString];', LOWER))
accepts("…and after the block that declared it, the name is the type again",
        app('        Int n = 0;\n        if (true) {\n            Int thing = 3;\n            n = thing;\n        }\n'
            '        thing t = [thing init];', LOWER))
accepts("a local constant that shares an imported alias's spelling is the constant (innermost value wins)",
        "import Yeet.Foundation.Time: Date as Cols;\n" + app('        const Cols = 3;\n        Int n = Cols + 1;'))

R.section("diagnostics: a name used as the wrong kind of thing, or as nothing")
refuses("a value where a type is required: a local as a declared type",
        app('        Int n = 1;\n        n x = [n init];'), "'n' is not a type this program knows")
refuses("a value where a type is required: `[local init]`",
        app('        Int width = 1;\n        Int x = [width init];'), "width")
refuses("a type where a value is required: an operand",
        app('        Int x = thing + 1;', LOWER), "'thing' is a type, not a value", "needs a value on each side")
refuses("… a unary operand",
        app('        Bool b = !thing;', LOWER), "'thing' is a type, not a value")
refuses("a name that is neither: one diagnostic, whatever its case — lower case, nearest value",
        app('        Int total = 1;\n        Int x = totl + 1;'),
        "'totl' is not declared", "no type is called 'totl'", "did you mean 'total'")
refuses("… upper case, nearest type",
        app('        x = [Thnig init];', "class Thing {\n}\n"),
        "'Thnig' is not declared", "no type is called 'Thnig'", "did you mean the type 'Thing'")
refuses("… both a value and a type are near",
        app('        Int counter = 1;\n        Int x = Countr + 1;', "class Counter {\n}\n"),
        "'Countr' is not declared", "did you mean 'counter', or the type 'Counter'")
refuses("a bare property name still asks for self.",
        "class App {\n    Int count = 0;\n    - (Int) f { return count; }\n    + (void) main { }\n}\n",
        "must be accessed as 'self.count'")
refuses("a bare class constant still asks for its class, whatever its case",
        "class App {\n    const Int LIMIT = 4;\n    - (Int) f { return LIMIT; }\n    + (void) main { }\n}\n",
        "Class constant 'LIMIT' must be accessed as 'App.LIMIT'")
refuses("an uncaptured capitalised local in a closure is the ordinary capture error",
        app('        const WIDTH = 78;\n        Array#Int xs = @[1];\n        [xs forEach:@(Int)x with:<> do:{ Int r = x + WIDTH; }];'),
        "'WIDTH' is a local of the enclosing scope that this closure doesn't capture", "add with:<WIDTH>")
refuses("a type that is declared elsewhere but not imported keeps its import hint, in lower case too",
        "import Alice.Shapes: other;\n" + app('        other o = [other init];\n        t = [thing init];'),
        "'thing' is not imported", "import Alice.Shapes: thing;",
        files={"yeet.json": '{ "name": "t", "namespace": "Test", "targets": { "_": { "input": "main.yeet", "output": "t" } },'
                            ' "wad": { "dependencies": {} } }',
               "vendor/local/Alice.Shapes/yeet.json": '{ "name": "shapes", "namespace": "Alice.Shapes", "version": "1.0.0" }',
               "vendor/local/Alice.Shapes/src/thing.yeet": "class thing {\n}\n",
               "vendor/local/Alice.Shapes/src/other.yeet": "class other {\n}\n"})
refuses("a removed standard-library type keeps its migration hint",
        app('        [Assert that:true];'), "'Assert' was removed from the standard library")

R.section("found on the way: two enum shapes that reached the C++ compiler")
accepts("an enum literal has its enum's type: `const m = E { … }; match m { .case … }`",
        app('        const m = paint { mixed: { percent: 7 } };\n        Int n = 0;\n'
            '        match m {\n            .mixed parts : { n = parts.percent; }\n            _ : { n = 0; }\n        }', LOWER))
refuses("`.case` arms on a subject that is no enum are a Yeet error",
        app('        Int x = 5;\n        match x {\n            .big : { return; }\n            _ : { return; }\n        }'),
        "enum-case arm ('.big')", "not known to be an enum")
refuses("`Type.case` arms naming something that is not an enum are a Yeet error",
        app('        Int x = 5;\n        match x {\n            thing.big : { return; }\n            _ : { return; }\n        }', LOWER),
        "'thing' is not an enum")
refuses("comparing an enum whose cases carry values is a Yeet error",
        app('        paint p = paint { plain };\n        Bool b = (p == paint { plain });', LOWER),
        "'paint' has cases that carry values", "tell its cases apart with match")
accepts("…and a bare-case enum still compares",
        app('        shade s = shade.dark;\n        Bool b = (s != shade.light);', LOWER))


R.section("found by the case-flip mutation survey: a wrong name in a type position")
refuses("an unknown superclass is a Yeet error, with the nearest name",
        app('        Int n = 1;', "class Base {\n}\nclass Kid : Bse {\n}\n"),
        "'Bse' is not a type this program knows", "did you mean 'Base'")
refuses("an unknown protocol in a conformance list is a Yeet error",
        app('        Int n = 1;', "protocol Shape {\n    - (Int) sides\n}\nclass Sq <shape> {\n    - (Int) sides { return 4; }\n}\n"),
        "'shape' is not a type this program knows", "did you mean 'Shape'")
refuses("an unknown exception type in catch:(T) is a Yeet error, at the catch",
        app('        try { Int x = 1; } catch:(Nope)e { return; }'), "'Nope' is not a type this program knows")
refuses("an unknown enum in a literal is a Yeet error",
        app('        const s = shde { dark };', LOWER), "'shde' is not a type this program knows", "did you mean 'shade'")
accepts("…and every such position takes a known name in any case",
        app('        try { throw [oops initWithMessage:"x"]; } catch:(oops)e { return; }', LOWER))


# ── 5. a native parser built for an older grammar is not trusted ────────────
R.section("the native parser's contract number")
d = tempfile.mkdtemp(prefix="yeet_abi_")
try:
    def fake(name, body):
        p = os.path.join(d, name)
        with open(p, "w") as f:
            f.write("#!/bin/sh\n" + body + "\n")
        os.chmod(p, os.stat(p).st_mode | stat.S_IXUSR)
        return p
    old = fake("old_parser", 'echo \'{"error":{"msg":"Expected TYPE_NAME","type":"IDENTIFIER","value":"A","line":1,"col":7}}\'')
    cur = fake("cur_parser", f'[ "$1" = ":abi" ] && echo "{parser_mod.PARSER_ABI}" && exit 0\nexit 3')
    R.record("a binary that does not answer :abi with this grammar's number is not current",
             parser_mod._native_parser_is_current(old) is False)
    R.record("a binary that does is", parser_mod._native_parser_is_current(cur) is True)
    saved = os.environ.get("YEET_PARSER_BIN")
    os.environ["YEET_PARSER_BIN"] = old
    try:
        with contextlib.redirect_stderr(io.StringIO()):
            prog = Parser(Lexer("class A {\n}\n").tokenize()).parse()
        R.record("with a stale binary in place the Python parser is used: its errors are not the program's",
                 prog.declarations[0].name == "A")
    except Exception as e:  # noqa: BLE001
        R.fail("with a stale binary in place the Python parser is used", f"{type(e).__name__}: {e}")
    finally:
        if saved is None:
            os.environ.pop("YEET_PARSER_BIN", None)
        else:
            os.environ["YEET_PARSER_BIN"] = saved
finally:
    shutil.rmtree(d, ignore_errors=True)


# ── 6. the oracle tool ──────────────────────────────────────────────────────
R.section("tools/cpp_oracle.py: record, compare, notice a change")
ORACLE = os.path.join(_TRANSPILER, "tools", "cpp_oracle.py")
d = tempfile.mkdtemp(prefix="yeet_oracle_")
try:
    # a tree shaped like the repo, as far as the tool cares: <root>/platform/transpiler is the compiler
    root = os.path.join(d, "tree")
    os.makedirs(os.path.join(root, "demo"))
    os.symlink(_PLATFORM, os.path.join(root, "platform"))
    GOOD = "class Main {\n    + (Int) main {\n        const WIDTH = 78;\n        return WIDTH - 78;\n    }\n}\n"
    with open(os.path.join(root, "demo", "good.yeet"), "w") as f:
        f.write(GOOD)
    with open(os.path.join(root, "demo", "bad.yeet"), "w") as f:
        f.write("class Main {\n    + (Int) main { return totl; }\n}\n")

    def record(out):
        r = subprocess.run([sys.executable, ORACLE, "record", root, out, "--only", os.sep + "demo" + os.sep, "--jobs", "2"],
                           capture_output=True, text=True)
        return r.returncode, r.stdout + r.stderr

    def compare(a, b):
        r = subprocess.run([sys.executable, ORACLE, "compare", a, b], capture_output=True, text=True)
        return r.returncode, r.stdout

    a, b, c = (os.path.join(d, n) for n in ("a.json", "b.json", "c.json"))
    rc, out = record(a)
    res = json.load(open(a))["results"] if rc == 0 and os.path.exists(a) else {}
    eq("each file is recorded twice (emit, headless), by its path under the root",
       sorted(res), ["emit:demo/bad.yeet", "emit:demo/good.yeet", "headless:demo/bad.yeet", "headless:demo/good.yeet"])
    eq("a program that compiles is recorded ok, one that is refused is recorded refused, with the diagnostic",
       (res.get("emit:demo/good.yeet", {}).get("status"), res.get("emit:demo/bad.yeet", {}).get("status"),
        "'totl' is not declared" in res.get("emit:demo/bad.yeet", {}).get("text", "")), ("ok", "refused", True))
    record(b)
    eq("the same tree recorded twice compares identical", compare(a, b)[0], 0)
    with open(os.path.join(root, "demo", "good.yeet"), "w") as f:
        f.write(GOOD.replace("WIDTH - 78", "WIDTH - 77"))
    record(c)
    rc, out = compare(a, c)
    R.record("a change in the emitted C++ is reported, and the comparison fails",
             rc == 1 and "demo/good.yeet" in out and "demo/bad.yeet" not in out, out)
finally:
    shutil.rmtree(d, ignore_errors=True)

sys.exit(R.finish())
