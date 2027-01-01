#!/usr/bin/env python3
"""
test_unknown_selector.py — N-3: a send that names a method the receiver's
type does not have is refused by the transpiler, in the program's terms.

Before, such a send passed `yeet check`, was emitted as a call of the C++ method with
the selector's name, and was refused by the C++ compiler — whose message the build
mapped back to the Yeet line, but which began with C++ ("'using
std::__shared_ptr_access<Button, …>::element_type = class Button' has no member named
'setLable'"). The owner's rule: a build never shows a C++ error.

What is pinned:
  • the program's own classes: a method that is not declared, inherited, a property, or
    added by an `extend` block is refused, with the near misses offered;
  • a class that derives from a native type — by `: Base` or by `<UIElement>` in its
    conformance list — may call that type's methods, and nothing else;
  • protocols and enums;
  • native types: the C++ method names come from the manifests' `members` table, which
    `gen_manifest.py` writes from the headers. A method the manifest does not route but
    the C++ class (or a base) has is still accepted — the table says what exists, not
    what is API;
  • what cannot be known is left alone: an untyped receiver, a type with no table;
  • every committed manifest carries the table, and it is complete for every exported
    pointer type (so the check has teeth).

Runs in-process through yeetc._parse_and_codegen. Standalone or via run_all_tests.py.
"""
import sys, os, io, re, glob, json, contextlib, tempfile, shutil
_HERE = os.path.dirname(os.path.abspath(__file__))
_PLATFORM = os.path.dirname(os.path.dirname(_HERE))
sys.path.insert(0, _PLATFORM)
from transpiler import yeetc
from transpiler import bandolier

sys.path.insert(0, _HERE)
from _report import Reporter
R = Reporter("Unknown selectors     (N-3: a method that does not exist is a Yeet error)")
_ANSI = re.compile(r"\x1b\[[0-9;]*m")
os.environ.pop("YEET_N3_OFF", None)


def run(src):
    d = tempfile.mkdtemp(prefix="yeet_n3_")
    path = os.path.join(d, "main.yeet")
    with open(path, "w") as f:
        f.write("// yeet:allow-multiclass\n" + src)
    buf, ok = io.StringIO(), True
    try:
        with contextlib.redirect_stdout(buf), contextlib.redirect_stderr(buf):
            yeetc._parse_and_codegen(path)
    except SystemExit:
        ok = False
    except Exception as e:  # noqa: BLE001
        ok = False
        buf.write(f"\n__OTHER__ {type(e).__name__}: {e}")
    finally:
        shutil.rmtree(d, ignore_errors=True)
    return ok, _ANSI.sub("", buf.getvalue())


def app(body, classes="", imports=""):
    return f"{imports}\n{classes}\nclass App {{\n    + (void) main {{\n{body}\n    }}\n}}\n"


def accepts(name, src):
    ok, out = run(src)
    return R.record(name, ok, out[-500:])


def refuses(name, src, *needles):
    ok, out = run(src)
    good = (not ok) and "__OTHER__" not in out and all(n in out for n in needles)
    return R.record(name, good, out[-600:] or "accepted")


# ── the program's own classes ──────────────────────────────────────────────────────
COUNTER = '''class Counter {
    Int n = 0;
    String label = "c";
    - (void) bump { self.n = self.n + 1; }
    - (void) bumpBy:(Int)k { self.n = self.n + k; }
    - (Int) twice { return self.n * 2; }
    + (Counter) fresh { return [Counter init]; }
}
class Tally : Counter {
    - (void) reset { self.n = 0; }
}
'''
accepts("a declared method, an inherited one, a static one and a property read as a message",
        app('        Tally t = [Tally init];\n        [t bump];\n        [t bumpBy:3];\n        [t reset];\n'
            '        Int a = [t twice];\n        Int b = [t n];\n        Counter c = [Counter fresh];', COUNTER))
refuses("a method the class does not have is refused, by name",
        app('        Counter c = [Counter init];\n        [c bumpTwice];', COUNTER),
        "'Counter' has no method 'bumpTwice'", "did you mean", "'bump'")
refuses("… with the line it is on, and no C++ in the message",
        app('        Counter c = [Counter init];\n        [c bumpTwice];', COUNTER),
        "line 18", "✖  'Counter' has no method 'bumpTwice'")
_ok, _out = run(app('        Counter c = [Counter init];\n        [c bumpTwice];', COUNTER))
R.record("… the message has nothing of C++ in it", not _ok and not re.search(r"std::|shared_ptr|element_type|->|__", _out), _out[-400:])
refuses("the same name with the wrong arguments is refused, and the right form offered",
        app('        Counter c = [Counter init];\n        [c bump:2];', COUNTER),
        "'Counter' has no method 'bump:'", "'bump'")
refuses("a keyword selector that is close to a real one",
        app('        Counter c = [Counter init];\n        [c bumpBy:1 times:2];', COUNTER),
        "'Counter' has no method 'bumpBy:times:'", "'bumpBy:'")
refuses("a subclass's method asked of the base class",
        app('        Counter c = [Counter init];\n        [c reset];', COUNTER), "'Counter' has no method 'reset'")
refuses("an unknown method on self",
        app('        Int x = 1;', COUNTER + 'class Other {\n    - (void) go { [self nothingLikeThis]; }\n}\n'),
        "'Other' has no method 'nothingLikeThis'", "check the spelling")
refuses("a nullable receiver, once narrowed, is checked like any other",
        app('        Counter? c = [Counter init];\n        if (c != null) { [c bumpTwice]; }', COUNTER),
        "'Counter' has no method 'bumpTwice'")

EXT = COUNTER + '''extend Counter+Thrice {
    - (Int) thrice { return self.n * 3; }
}
'''
accepts("a method added by an `extend` block exists", app('        Counter c = [Counter init];\n        Int x = [c thrice];', EXT))
refuses("… and a near miss of it is offered",
        app('        Counter c = [Counter init];\n        Int x = [c thrise];', EXT), "'Counter' has no method 'thrise'", "'thrice'")

# ── protocols and enums ────────────────────────────────────────────────────────────
PROTO = '''protocol Shape {
    - (Float) area
}
class Sq <Shape> {
    Float s = 2.0;
    - (Float) area { return self.s * self.s; }
    - (Float) side { return self.s; }
}
enum Coin {
    Penny
    Dime

    - (Int) cents { return 1; }
}
'''
accepts("a protocol's method, through a protocol-typed value; an enum's method",
        app('        Shape sh = [Sq init];\n        Float a = [sh area];\n        Coin c = Coin.Dime;\n        Int n = [c cents];', PROTO))
refuses("a method no conforming class has, through a protocol-typed value",
        app('        Shape sh = [Sq init];\n        Float a = [sh perimeter];', PROTO), "'Shape' has no method 'perimeter'")
refuses("a method the enum does not have",
        app('        Coin c = Coin.Dime;\n        Int n = [c dollars];', PROTO), "'Coin' has no method 'dollars'")

# ── native types ───────────────────────────────────────────────────────────────────
UI = "import Yeet.Graphics.UI: Button, ScrollView, Splitter, TextInput, UIElement, VerticalList, Window;\n"
accepts("methods the manifest routes, and C++ methods it does not route but the class or a base has",
        app('        Window w = [Window headlessWidth:200 height:100];\n        Button b = [Button init];\n'
            '        [b setLabel:"OK"];\n        [b setTooltip:"tip"];\n        VerticalList v = [VerticalList init];\n'
            '        [v applyRole:"panel"];\n        [v addChild:b];\n        Splitter sp = [Splitter initHorizontal];\n'
            '        [sp setSplitRatio:0.4];', imports=UI))
refuses("a misspelt method on a widget",
        app('        Button b = [Button init];\n        [b setLable:"OK"];', imports=UI),
        "'Button' has no method 'setLable:'", "did you mean", "'setLabel:'")
refuses("the method the platform's own tests had wrong (setRatio: for setSplitRatio:)",
        app('        Splitter sp = [Splitter initHorizontal];\n        [sp setRatio:0.4];', imports=UI),
        "'Splitter' has no method 'setRatio:'", "'setSplitRatio:'")
OS = "import Yeet.Foundation.OS: File;\n"
accepts("a File's methods", app('        File f = [File openForWriting:"/tmp/yeet_n3.txt"];\n        [f writeLine:"x"];\n        [f close];', imports=OS))
refuses("a method a File does not have",
        app('        File f = [File openForWriting:"/tmp/yeet_n3.txt"];\n        [f flushAndSync];', imports=OS),
        "'File' has no method 'flushAndSync'")
_ok, _out = run(app('        File f = [File openForWriting:"/tmp/yeet_n3.txt"];\n        [f flushAndSync];', imports=OS))
R.record("… again with no C++ in the message", not _ok and not re.search(r"std::|shared_ptr|element_type|__", _out), _out[-400:])

# the right name with the wrong number of arguments (both were a Python traceback or a
# C++ "no matching function" before)
refuses("a routed method sent without its argument",
        app('        Button b = [Button init];\n        [b setTooltip];', imports=UI),
        "'Button' has no method 'setTooltip'", "'setTooltip:' takes 1 argument")
refuses("an unrouted C++ method sent with an argument it does not take",
        app('        Button b = [Button init];\n        [b markDirty:5];', imports=UI),
        "'Button' has no method 'markDirty:'", "'markDirty'")
_ok, _out = run(app('        Button b = [Button init];\n        [b setTooltip];', imports=UI))
R.record("… and the transpiler does not die with a traceback", not _ok and "Traceback" not in _out and "__OTHER__" not in _out, _out[-300:])
got = None

# a program class deriving from a native type
WIDGET = '''class Blinker <UIElement> {
    Bool on = false;
    - (void) flip { self.on = !self.on; [self markDirty]; }
}
'''
accepts("a class deriving from a native type calls that type's methods on itself",
        app('        Blinker b = [Blinker init];\n        [b flip];\n        [b markDirty];', WIDGET, imports=UI))
refuses("… and is refused a method neither it nor the native type has",
        app('        Blinker b = [Blinker init];\n        [b markDirtyNow];', WIDGET, imports=UI),
        "'Blinker' has no method 'markDirtyNow'", "'markDirty'")

# ── what cannot be known is left alone ─────────────────────────────────────────────
accepts("a receiver whose type is not declared is not second-guessed",
        app('        Array xs = @[[Counter init]];\n        [[xs at:0] bump];', COUNTER))
os.environ["YEET_N3_OFF"] = "1"
_ok, _out = run(app('        Counter c = [Counter init];\n        [c bumpTwice];', COUNTER))
os.environ.pop("YEET_N3_OFF")
R.record("YEET_N3_OFF=1 turns the check off (the form tests send made-up selectors on purpose)", _ok, _out[-300:])

# ── the table behind the native half ───────────────────────────────────────────────
reg = bandolier.ManifestRegistry()
from transpiler import platform_dirs as _pdirs  # noqa: E402
paths = sorted(p for r in _pdirs.present_roots(_PLATFORM)   # the tree's source (§3.10)
               for p in glob.glob(os.path.join(r, "extern", "manifests", "*.manifest.json")))
for p in paths:
    reg.load_file(p)
missing = [os.path.basename(p) for p in paths if "members" not in json.load(open(p))]
R.record("every module's manifest carries the members table", len(paths) >= 30 and not missing, f"{len(paths)} manifests; without: {missing}")
got = reg.cpp_method_names("Button")
R.record("a widget's methods include its bases' (Button: setLabel, and UIElement's markDirty / applyRole)",
         got is not None and got[1] and {"setLabel", "markDirty", "applyRole"} <= set(got[0]), str(got)[:200])
got = reg.cpp_method_names("FileStream")
R.record("a stream's methods include Stream's (FileStream: writeLine, close)",
         got is not None and got[1] and {"writeLine", "close"} <= set(got[0]), str(got)[:200])
R.record("a type no manifest knows is unknown, not empty", reg.cpp_method_names("NoSuchTypeAnywhere") is None, "")
ptr_types = [t for t, e in reg.types.items() if e.get("form") == "ptr"]
unknown = sorted(t for t in ptr_types if reg.cpp_method_names(t) is None)
incomplete = sorted(t for t in ptr_types if (reg.cpp_method_names(t) or (0, True))[1] is False)
R.record("the table answers for (nearly) every exported pointer type",
         len(ptr_types) > 40 and len(unknown) + len(incomplete) <= 4,
         f"{len(ptr_types)} pointer types; no table: {unknown}; a base it cannot see: {incomplete}")
# the generator writes what the header has: a method added to a header shows up
gen = open(os.path.join(_PLATFORM, "transpiler", "tools", "gen_manifest.py")).read()
R.record("gen_manifest.py writes the table (and the regeneration gate, O6, keeps it true)",
         'manifest["members"]' in gen and "_class_members" in gen, "")

# ── the examples a program is written from ─────────────────────────────────────────
# The check found the app kit's two example suites calling assertions YeetTest does not
# have (`assert:equals:`, `assert:isLessThan:` …) — left from an early design with an
# assertion per type and operator. There is one: `assert:<Bool> message:` (and
# assertNot:); the test writes the comparison. No example or demo may show the old forms.
_REPO = os.path.dirname(_PLATFORM)
_old = re.compile(r"\[self assert(Not)?:[^(\]\[]+ (equals|isGreaterThan|isLessThan|isNot|contains):")
_stale = []
for _d in ("demos", os.path.join("docs", "app_kit_src", "examples"), os.path.join("app_kit", "examples")):
    for _f in glob.glob(os.path.join(_REPO, _d, "**", "*.yeet"), recursive=True):
        if "/build/" in _f:
            continue
        for _n, _line in enumerate(open(_f, errors="replace"), 1):
            if _old.search(_line):
                _stale.append(f"{os.path.relpath(_f, _REPO)}:{_n}")
R.record("no example or demo uses a typed assertion (assert:equals: and its kin do not exist)",
         not _stale, "; ".join(_stale[:8]))
_core = open(os.path.join(_REPO, "docs", "app_kit_src", "examples", "CoreTests.yeet")).read()
R.record("the example suite shows the one assertion there is",
         "[self assert:(result == 5) message:" in _core and "[self assertNot:" in _core, _core[:200])


# ── : the other ways a wrong name used to reach the C++ compiler ───────────────
# Found by mutating a working program 240 ways and building each (repro/audit-/
# cpp-error-gaps): 44 mutants passed the check and failed in g++. Each family is pinned here.
R.section("pass43: properties, class methods, built-in receivers, duplicates, order")
NODE = COUNTER + """class Link {
    Int v = 0;
    weak { Link back; }
    Link? next;
    - (Int) size { return 1; }
    - (Int) helper:(Int)k { return k; }
    - (Int) viaSelf { return [self helper:2]; }
}
"""
accepts("a declared property, an inherited one, one in a weak block, and a no-argument method read with a dot",
        app('        Tally t = [Tally init];\n        Int a = t.n;\n        t.n = 4;\n        Int b = [t twice];\n'
            '        Link k = [Link init];\n        Link? o = k.back;\n        Int c = [k size];\n        Int d = [k viaSelf];', NODE))
refuses("a property the class does not have is refused (read)",
        app('        Counter c = [Counter init];\n        Int a = c.m;', COUNTER), "'Counter' has no property 'm'")
refuses("… and written",
        app('        Counter c = [Counter init];\n        c.nn = 4;', COUNTER), "'Counter' has no property 'nn'", "did you mean 'n'")
refuses("… and through self",
        app('        Int z = 0;', COUNTER.replace("return self.n * 2;", "return self.nX * 2;")),
        "'Counter' has no property 'nX'", "did you mean 'n'")
_ok, _out = run(app('        Counter c = [Counter init];\n        Int a = c.m;', COUNTER))
R.record("… with nothing of C++ in the message", not _ok and not re.search(r"std::|shared_ptr|element_type|->|__", _out), _out[-400:])
refuses("a class method the class does not have is refused",
        app('        Counter c = [Counter freshh];', COUNTER), "'Counter' has no class method 'freshh'", "'fresh'")
refuses("an initialiser the class does not have is refused",
        app('        Counter c = [Counter initX];', COUNTER), "'Counter' has no class method 'initX'")
refuses("an instance method sent to the class is refused, and says what it is",
        app('        Int a = [Link helper:2];', NODE), "'helper:' is an instance method of 'Link', and this sends it to the class")

# `self` (design §3): the instance inside an instance method, the class inside a class method.
SELF = """class K {
    Int n = 3;
    - (Int) inst { return self.n; }
    + (Int) stat { return 7; }
    + (Int) viaSelf { return [self stat]; }
    + (K) make { return [self init]; }
    - (Int) fine { return [self inst] + [K stat]; }
%s
}
"""
accepts("self is the instance in an instance method and the class in a class method",
        app('        K k = [K make];\n        Int a = [k fine] + [K viaSelf];', SELF % ""))
refuses("[self instanceMethod] inside a class method is refused: self is the class",
        app('        Int z = 0;', SELF % "    + (Int) bad { return [self inst]; }"),
        "'inst' is an instance method of 'K', and inside a class method 'self' is the class")
refuses("[self classMethod] inside an instance method is refused: self is the instance",
        app('        Int z = 0;', SELF % "    - (Int) bad { return [self stat]; }"),
        "'stat' is a class method of 'K', and this sends it to an object", "[K stat]")
refuses("[Class instanceMethod] inside an instance method of that class is refused too",
        app('        Int z = 0;', SELF % "    - (Int) bad { return [K inst]; }"),
        "'inst' is an instance method of 'K', and this sends it to the class")
refuses("a class method sent to an object is refused",
        app('        K k = [K init];\n        Int a = [k stat];', SELF % ""),
        "'stat' is a class method of 'K', and this sends it to an object")
refuses("a constructor of a built-in type that does not exist is refused",
        app('        Map#Int ages = [Map initWithKeys:String];'), "'Map' has no class method 'initWithKeys:'",
        "initWithKeys:withValues:")
refuses("an unknown method on an Array is refused",
        app('        Array#String ws = ["a b" split:" "];\n        String j = [ws joinX:"-"];'),
        "'Array' has no method 'joinX:'", "'join:'")
refuses("an unknown method on a String is refused",
        app('        String s = "abc";\n        String u = [s upperX];'), "'String' has no method 'upperX'")
refuses("any unrouted send to a Bool / Int is refused",
        app('        Bool big = true;\n        [big close];'), "'Bool' has no method 'close'")
refuses("L2: a Map query read with a dot says to send it",
        app('        Map#Int m = [Map initWithKeys:String withValues:Int];\n        Array ks = m.keys;'),
        "'keys' is a method of 'Map', not a property", "[m keys]")
accepts("L2: ... and sent, it is accepted",
        app('        Map#Int m = [Map initWithKeys:String withValues:Int];\n        Array ks = [m keys]; Int n = [m count];'))
accepts("the Map / Set methods that exist are accepted",
        app('        Map#Int m = [Map initWithKeys:String withValues:Int];\n        [m set:"a" to:1];\n'
            '        Bool h = [m containsKey:"a"];\n        Int n = [m count];\n        [m remove:"a"];'))
refuses("a method declared twice with the same parameter types is refused",
        app('        Int z = 0;', COUNTER.replace("    - (Int) twice {", "    - (void) bump { self.n = 2; }\n    - (Int) twice {")),
        "Class Counter declares the method 'bump' twice (first on line")
refuses("a property declared twice is refused",
        app('        Int z = 0;', COUNTER.replace('    String label = "c";', '    String label = "c";\n    Int n = 1;')),
        "Class Counter declares the property 'n' twice")
refuses("a method declared twice in an enum is refused",
        app('        Int z = 0;', "enum Mode {\n    Fast\n    Slow\n    - (Int) w { return 1; }\n    - (Int) w { return 2; }\n}\n"),
        "Enum Mode declares the method 'w' twice")
# No method overloading: a selector names one method.
refuses("two methods with one selector and parameters of two classes are refused (no overloading)",
        app('        Int z = 0;', "class PA { Int v = 0; }\nclass PB { Int v = 0; }\n"
            "class O {\n    - (Int) put:(PA)k { return 1; }\n    - (Int) put:(PB)s { return 2; }\n}\n"),
        "Class O declares the method 'put:' twice", "no method overloading")
refuses("… and with parameters of two value types",
        app('        Int z = 0;', "class O {\n    - (Int) put:(Int)k { return k; }\n    - (Int) put:(String)s { return 1; }\n}\n"),
        "Class O declares the method 'put:' twice", "no method overloading")
accepts("a class method and an instance method may share a selector; so may `bump` and `bump:`",
        app('        Int z = 0;', "class O {\n    - (Int) put { return 1; }\n    + (Int) put { return 2; }\n"
            "    - (Int) put:(Int)k { return k; }\n}\n"))
refuses("a local read before its declaration is refused",
        app('        Int k = later + 1;\n        Int later = 4;'), "'later' is used before it is declared")
accepts("a local read after its declaration, in a loop and in a closure capture",
        app('        Int total = 0;\n        Array#Int xs = @[1, 2];\n'
            '        [xs forEach:@(Int)x with:<total> do:{ total = total + x; }];\n        Int y = total + 1;'))

accepts("a local read inside an interpolation after its declaration (the fragment has its own line numbers)",
        "class App {\n    + (void) main {\n\n\n\n        String input = \"a\";\n"
        "        String b = $\"{[input uppercased]}/{input}\";\n        String c = \"${input}\";\n    }\n}\n")
# The Python parser (which builds the CLIs) numbers an interpolation's nodes from line 1 of
# the fragment; the native one from the file. Neither may make a later read look "early".
import subprocess as _sp
_d = tempfile.mkdtemp(prefix="yeet_n3_py_")
with open(os.path.join(_d, "main.yeet"), "w") as _f:
    _f.write("class App {\n    + (void) main {\n\n\n\n        String input = \"a\";\n"
             "        String b = $\"{[input uppercased]}/{input}\";\n    }\n}\n")
_force = os.path.join(os.path.dirname(_HERE), ".force-python-frontend")
_r = _sp.run([sys.executable, os.path.join(os.path.dirname(_HERE), "yeetc.py"), "check", "main.yeet"], cwd=_d,
             capture_output=True, text=True,
             env=dict(os.environ, YEET_LEXER_BIN=_force, YEET_PARSER_BIN=_force, YEET_OWNERSHIP_BIN=_force))
shutil.rmtree(_d, ignore_errors=True)
R.record("… and with the Python front-ends, whose fragment positions start at line 1",
         _r.returncode == 0 and "used before" not in (_r.stdout + _r.stderr), (_r.stdout + _r.stderr)[-400:])
accepts("a <Serializable> class has the toJSON / fromJSON: the compiler writes for it",
        app('        SerP p = [SerP init];\n        String j = [p toJSON];\n        SerP q = [SerP fromJSON:j];',
            "class SerP <Serializable> {\n    String host;\n    Int port;\n}\n",
            "import Yeet.Foundation.Data: Serializable;"))
refuses("… and nothing else it does not declare",
        app('        SerP p = [SerP init];\n        String j = [p toYAML];',
            "class SerP <Serializable> {\n    String host;\n    Int port;\n}\n",
            "import Yeet.Foundation.Data: Serializable;"), "'SerP' has no method 'toYAML'")


# ── : the last five of the mutation survey ─────────────────────────────────────
R.section("pass45: collection elements, return types, protocol signatures, the entry point")
CNT = "class Counter {\n    Int n = 0;\n}\n"
refuses("a String appended to an Array#Int is refused",
        app('        Array#Int xs = @[1];\n        [xs append:"s"];'), "'append:' on an Array#Int takes an Int, and this is a String")
refuses("an object set into a Map#Int is refused",
        app('        Map#Int ages = [Map initWithKeys:String withValues:Int];\n        [ages set:"ann" to:[Counter init]];', CNT),
        "'set:to:' on a Map#Int takes an Int, and this is a Counter")
refuses("an object as a Map key is refused",
        app('        Map#Int ages = [Map initWithKeys:String withValues:Int];\n        [ages set:[Counter init] to:30];', CNT),
        "a Map key is a String, and this is a Counter")
refuses("an object added to a Set#String is refused",
        app('        Set#String ss = [Set initWithType:String];\n        [ss add:[Counter init]];', CNT),
        "'add:' on a Set#String takes a String, and this is a Counter")
accepts("the right element, a subclass element, an Int into Array#Float, and an untyped Array take anything",
        app('        Array#Int xs = @[1];\n        [xs append:2];\n        Array#Float fs = [Array initWithType:Float];\n        [fs append:2];\n'
            '        Array#Counter cs = [Array initWithType:Counter];\n        [cs append:[Tally2 init]];\n'
            '        Array any = [Array init];\n        [any append:"s"];\n        [any append:[Counter init]];\n'
            '        Map#Int ages = [Map initWithKeys:String withValues:Int];\n        [ages set:"ann" to:30];',
            CNT + "class Tally2 : Counter {\n    Int k = 0;\n}\n"))
accepts("a name declared two ways in one method is not judged (the element table is keyed by name)",
        app('        if (true) { Array#Int parts = @[1]; [parts append:2]; }\n'
            '        if (true) { Array parts = [Array init]; [parts append:"s"]; }'))
refuses("a return of an unrelated type from a method returning a class is refused",
        app('        Int z = 0;', "class Counter {\n    Int n = 0;\n    - (Counter?) maybe:(Bool)yes { if (yes) { return @[1]; } return null; }\n}\n"),
        "cannot return 'Array' from a method that returns 'Counter'")
refuses("… and a class from a method returning a collection",
        app('        Int z = 0;', "class Counter {\n    Int n = 0;\n    - (Array) all { return self; }\n}\n"), "cannot return")
accepts("self, a subclass, null and a collection literal are still returned",
        app('        Int z = 0;', "class Counter {\n    Int n = 0;\n    - (Counter) me { return self; }\n"
            "    - (Counter?) none { return null; }\n    - (Array#Int) xs { return @[1, 2]; }\n"
            "    - (Counter) sub { return [Tally2 init]; }\n}\nclass Tally2 : Counter {\n    Int k = 0;\n}\n"))
PROTO = "protocol Shape {\n    - (Float) area\n    - (String) name\n    - (Bool) fits:(Int)w\n}\n"
refuses("a protocol method implemented with another return type is refused",
        app('        Int z = 0;', PROTO + "class Sq <Shape> {\n    - (Map) area { return [Map init]; }\n"
            "    - (String) name { return \"s\"; }\n    - (Bool) fits:(Int)w { return true; }\n}\n"),
        "'area' in class 'Sq' returns Map, and 'Shape' declares it as returning Float")
refuses("… and with another parameter type",
        app('        Int z = 0;', PROTO + "class Sq <Shape> {\n    - (Float) area { return 1.0; }\n"
            "    - (String) name { return \"s\"; }\n    - (Bool) fits:(String)w { return true; }\n}\n"),
        "'fits:' in class 'Sq' takes 'w' as String, and 'Shape' declares that parameter as Int")
accepts("a protocol implemented with the protocol's types conforms",
        app('        Int z = 0;', PROTO + "class Sq <Shape> {\n    - (Float) area { return 1.0; }\n"
            "    - (String) name { return \"s\"; }\n    - (Bool) fits:(Int)w { return true; }\n}\n"))
_ok, _out = run("class Main {\n    - (void) main {\n        Int z = 0;\n    }\n}\n")
R.record("an instance `main` is refused: the entry point is a class method",
         not _ok and "is declared as an instance method" in _out and "+ (void) main" in _out, _out[-400:])
_d = tempfile.mkdtemp(prefix="yeet_n3_nomain_")
with open(os.path.join(_d, "lib.yeet"), "w") as _f:
    _f.write("class Lonely {\n    - (Int) f { return 1; }\n}\n")
_r = _sp.run([sys.executable, os.path.join(os.path.dirname(_HERE), "yeetc.py"), "build", "lib.yeet", "-o", os.path.join(_d, "out")],
             cwd=_d, capture_output=True, text=True, env=dict(os.environ, YEET_NO_SDK="1"))
shutil.rmtree(_d, ignore_errors=True)
_o = _ANSI.sub("", _r.stdout + _r.stderr)
R.record("a build with no `+ main` anywhere says so, before the compiler and the linker run",
         _r.returncode != 0 and "has no entry point" in _o and "undefined reference" not in _o and "Compiling" not in _o, _o[-400:])


# ── : a Map is keyed by String; conversions are written ──
R.section("pass46: Map keys are Strings; no implied conversion")
refuses("a Map asked for Int keys is refused",
        app('        Map m = [Map initWithKeys:Int withValues:Int];'), "a Map's keys are Strings, and this asks for Int keys")
refuses("an Int used as a key is refused, with the conversion named — on an untyped Map too",
        app('        Map m = [Map initWithKeys:String withValues:Int];\n        Int id = 4;\n        [m set:id to:1];'),
        "a Map key is a String, and this is an Int", "[n toString]")
refuses("… and in get: / containsKey: / remove:",
        app('        Map#Int m = [Map initWithKeys:String withValues:Int];\n        Bool h = [m containsKey:4];'),
        "a Map key is a String, and this is an Int")
accepts("a String key, and a number converted where it is used",
        app('        Map#Int m = [Map initWithKeys:String withValues:Int];\n        Int id = 4;\n'
            '        [m set:[id toString] to:1];\n        [m set:"k" to:2];\n        Bool h = [m containsKey:"4"];\n'
            '        Int? v = [m get:[id toString]];'))
refuses("a Bool is not an Int: into a Map#Int",
        app('        Map#Int m = [Map initWithKeys:String withValues:Int];\n        [m set:"a" to:true];'),
        "'set:to:' on a Map#Int takes an Int, and this is a Bool")
refuses("… into an Array#Int",
        app('        Array#Int xs = @[1];\n        [xs append:false];'), "'append:' on an Array#Int takes an Int, and this is a Bool")
refuses("… and into an Int variable",
        app('        Int n = true;'), "Bool")
_spec = open(os.path.join(_REPO, "docs", "yeet_stdlib_spec.md")).read()
R.record("the stdlib spec says a Map's keys are Strings",
         "Keys are Strings" in _spec and "Keys must be String, Int, or any type" not in _spec, "")


# ── : what two older GUI apps hit ──────────
R.section("pass47: native subtypes, handler copies, capitalised locals, unknown types, text routes")
UI = "import Yeet.Graphics.UI: Button, Label, UIControl, UIElement, VerticalList, Window, UIEvent;"
accepts("a native widget is returned and assigned as its native base (VerticalList -> UIElement, Button -> UIControl)",
        app('        UIElement a = [Mk list];\n        UIControl c = [Mk button];\n'
            '        VerticalList v = [VerticalList init];\n        UIElement e = v;',
            "class Mk {\n    + (UIElement) list { VerticalList v = [VerticalList init]; return v; }\n"
            "    + (UIControl) button { Button b = [Button initWithRole:\"primaryButton\"]; return b; }\n}\n", UI))
refuses("a sibling native type is still refused (Label returned as Button)",
        app('        Int z = 0;', "class Mk {\n    + (Button) wrong { Label l = [Label initWithText:\"x\"]; return l; }\n}\n", UI),
        "cannot return 'Label' from a method that returns 'Button'")
refuses("a native base is not its subtype (UIElement into a Button)",
        app('        UIElement e = [VerticalList init];\n        Button b = e;', "", UI), "cannot assign 'UIElement' to 'b'")
refuses("an Array changed inside a widget handler is refused: the handler holds a read-only copy",
        app('        Window win = [Window headlessWidth:100 height:100];\n        Button b = [Button initWithRole:"primaryButton"];\n'
            '        Array#Int counts = [Array initWithType:Int];\n        [counts append:0];\n'
            '        [b onClick:@(UIEvent)ev with:<counts> do:{ [counts set:1 at:0]; }];', "", UI),
        "'counts' is an Array captured into a handler that runs later", "keep the state in an object")
accepts("… and state kept in a captured object is the way",
        app('        Button b = [Button initWithRole:"primaryButton"];\n        Cell c = [Cell init];\n'
            '        [b onClick:@(UIEvent)ev with:<c> do:{ c.v = c.v + 1; }];', "class Cell {\n    Int v = 0;\n}\n", UI))
# `const WIDTH` is a local like any other: a name is a value or a type
# by lookup, never by its first letter. The stopgap message ("a capitalised name reads as a
# type, so with:<...> cannot list it") is gone with the rule that needed it.
refuses("a capitalised const local used in a closure that does not capture it gets the ordinary capture error",
        app('        const WIDTH = 78;\n        Array#Int xs = @[1];\n        [xs forEach:@(Int)x with:<> do:{ Int r = x + WIDTH; }];'),
        "'WIDTH' is a local of the enclosing scope that this closure doesn't capture", "add with:<WIDTH>")
accepts("… and with:<WIDTH> captures it",
        app('        const WIDTH = 78;\n        Array#Int xs = @[1];\n        [xs forEach:@(Int)x with:<WIDTH> do:{ Int r = x + WIDTH; }];'))
accepts("… under an alias too",
        app('        const WIDTH = 78;\n        Array#Int xs = @[1];\n        [xs forEach:@(Int)x with:<WIDTH as w> do:{ Int r = x + w; }];'))
accepts("… a lower-case one is captured",
        app('        const width = 78;\n        Array#Int xs = @[1];\n        [xs forEach:@(Int)x with:<width> do:{ Int r = x + width; }];'))
accepts("a typed capitalised local, a bare one, and a send to it",
        app('        Int ID = 7;\n        TOTAL = ID + 1;\n        String s = [TOTAL toString];'))
accepts("a lower-case class is declared, constructed and sent to",
        app('        thing t = [thing init];\n        Int n = [t twice];', "class thing {\n    Int n = 2;\n    - (Int) twice { return self.n * 2; }\n}\n"))
refuses("a bare name that is neither a value nor a type is one error, offering the nearest type",
        app('        c = [Countr init];', COUNTER), "'Countr' is not declared", "no type is called 'Countr'",
        "did you mean the type 'Counter'")
refuses("a type no one declares is refused",
        app('        Nope x = [Nope init];'), "'Nope' is not a type this program knows")
refuses("… with the near name offered",
        app('        Countr c = [Countr init];', COUNTER), "'Countr' is not a type this program knows", "did you mean 'Counter'")
refuses("a window-rectangle click handler that binds a parameter is refused: it receives nothing",
        app('        Window win = [Window headlessWidth:100 height:100];\n'
            '        [win fillRect:0 y:0 width:10 height:10 color:"#fff" onClick:@(UIEvent)ev do:{ Int z = 1; }];', "", UI),
        "receives nothing", "@with:")
refuses("… and so is any handler slot a manifest declares payload-free ([OS after:do:])",
        app('        [OS after:10 do:@(Int)x with:<> do:{ Int z = x; }];', "", "import Yeet.Foundation.OS: OS;"),
        "the handler of 'after:do:' receives nothing, and this one binds 'x'")
accepts("… while the parameter-less forms are what it takes",
        app('        Window win = [Window headlessWidth:100 height:100];\n'
            '        [win fillRect:0 y:0 width:10 height:10 color:"#fff" onClick:@with:<win> do:{ [win setBackground:"#000"]; }];\n'
            '        [OS after:10 do:{ Int z = 1; }];', "", UI.replace("import Yeet.Graphics.UI", "import Yeet.Foundation.OS: OS;\nimport Yeet.Graphics.UI")))
import json as _json, glob as _glob
_mods = os.path.join(_REPO, "platform", "modules")
_ui = _json.load(open(os.path.join(_mods, "Yeet.Graphics.UI", "extern", "manifests", "ui.manifest.json")))
def _routes(o, rt=""):
    if isinstance(o, dict):
        rt = o.get("receiver_type", rt)
        if "selector" in o and "call" in o:
            yield rt, o
        for v in o.values():
            yield from _routes(v, rt)
    elif isinstance(o, list):
        for v in o:
            yield from _routes(v, rt)
_text = {r["selector"]: r.get("param_types") for rt, r in _routes(_ui)
         if r["selector"].startswith(("drawText", "textWidth"))}
R.record("every text route of RenderContext declares the type of every slot (a String slot is what converts a Value)",
         len(_text) >= 5 and all(pt and None not in pt and pt[0] == "String" for pt in _text.values()), str(_text))
# An untyped slot is unchecked and unconverted: `yeet check` passes whatever is put in it
# and the C++ compiler has the last word. Each one is listed here with its reason; a new
# one fails this test until it is typed or added with a reason.
_UNTYPED_OK = {
    ("Array", "insert:at:"): "the element: generic",
    ("Array", "set:to:"): "the element: generic",
    ("Array", "set:at:"): "the element: generic",
    ("Array", "initWithType:count:value:"): "a type name and a generic element",
    ("ControlBus", "subscribeMain:do:"): "a closure",
    ("ControlBus", "subscribe:closureHandler:"): "a closure",
    ("Broker", "subscribe:closureHandler:"): "a closure",
    ("Broker", "onError:handler:"): "a handler object",
    ("OS", "after:do:"): "a closure",
    ("Window", "fillRect:y:width:height:color:onClick:"): "a closure",
}
_bad = []
for _f in sorted(p for r in _pdirs.present_roots(os.path.join(_REPO, "platform"))
                 for p in _glob.glob(os.path.join(r, "extern", "manifests", "*.manifest.json"))):
    for _rt, _r in _routes(_json.load(open(_f))):
        _pt = _r.get("param_types")
        if not isinstance(_pt, list) or None not in _pt:
            continue
        if (_rt, _r["selector"]) in _UNTYPED_OK or (_rt == "FileDialogOverlay" and _pt[0] is None and None not in _pt[1:]):   # slot 0 is the Window
            continue
        _bad.append(f"{os.path.basename(_f)}: [{_rt} {_r['selector']}] {_pt}")
R.record("no route has an untyped slot that is not on the reviewed list", not _bad, "\n".join(_bad))
_yp = open(os.path.join(os.path.dirname(_HERE), "yeetp.py")).read()
sys.path.insert(0, _HERE)
import run_demo_builds as _rdb
_items = _rdb.discover()
R.record("the Demos phase of the platform build runs run_demo_builds.py",
         "run_demo_builds.py" in _yp and "r2.returncode" in _yp, "")
R.record("it finds the GUI demos (built headless and opened) and the console ones (built)",
         sum(1 for _n, _p, _g in _items if _g) >= 60 and sum(1 for _n, _p, _g in _items if not _g) >= 20,
         f"{len(_items)} demos")

sys.exit(R.finish())
