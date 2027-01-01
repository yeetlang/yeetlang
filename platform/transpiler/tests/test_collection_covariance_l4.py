#!/usr/bin/env python3
"""
test_collection_covariance_l4.py — Set and Map follow Array's covariance rule, a closure's
element binding is checked, and g++'s nested type names translate whole (1.0 readiness
handoff L4).

Before:
  - Set#Dog → Set#Speaks / Set#Animal and the same for Map passed `check`, then failed in g++
    as "conversion from 'Set>' to non-scalar type 'Set>'" (the translator's `[^>]+` patterns
    could not nest);
  - `[xs forEach:@(String)x do:{…}]` over an Array#Int passed `check` (the lambda takes
    `auto&`), then failed in g++;
  - a local's recorded element type outlived it: another method's `animals` lent its
    Array#Animal to a `const animals = @[…]` of other objects.

The decision: a collection of a class converts to a collection of a
protocol it conforms to, by copy, for Array, Set and Map alike; a collection of a subclass
never converts to one of its base class. Runtime behaviour of the copies is in
Yeet.Core/tests/CollectionCovarianceTests.yeet.
"""
import os
import sys

_HERE = os.path.dirname(os.path.abspath(__file__))
_TRANSPILER = os.path.dirname(_HERE)
sys.path.insert(0, os.path.dirname(_TRANSPILER))
sys.path.insert(0, _HERE)
from _report import Reporter  # noqa: E402
from transpiler.lexer import Lexer  # noqa: E402
from transpiler.parser import Parser  # noqa: E402
from transpiler.codegen import CppCodeGen, CodeGenError  # noqa: E402
from transpiler.yeetc import translate_cpp_type  # noqa: E402

R = Reporter("L4 covariance         (Set/Map like Array; closure bindings checked; nested names)")

PRELUDE = """// yeet:allow-multiclass
protocol Speaks { - (String) speak }
class Animal { - (String) name { return "a"; } }
class Dog : Animal <Speaks> { - (String) speak { return "woof"; } }
class Sink {
    - (Int) setP:(Set#Speaks)s { return [s count]; }
    - (Int) setA:(Set#Animal)s { return [s count]; }
    - (Int) mapP:(Map#Speaks)m { return [m count]; }
    - (Int) mapA:(Map#Animal)m { return [m count]; }
}
"""
LOCALS = """        Set#Dog ds = [Set initWithType:Dog];
        Map#Dog dm = [Map initWithKeys:String withValues:Dog];
        Array#Dog da = @[[Dog init]];
        Array#Int xs = @[1, 2];
        Set#String ss = [Set initWithType:String];
        Sink k = [Sink init];
"""


def gen(body, extra=""):
    """(C++ or None, CodeGenError text or None) for PRELUDE + extra + App.main(LOCALS + body)."""
    src = PRELUDE + extra + "class App {\n    + (void) main {\n" + LOCALS + body + "\n    }\n}\n"
    try:
        program = Parser(Lexer(src).tokenize()).parse()
        cg = CppCodeGen()
        return cg.generate(program), None
    except CodeGenError as e:
        return None, f"{e}  → {getattr(e, 'hint', '') or ''}"


def refused(label, body, *words):
    cpp, err = gen(body)
    R.record(label, err is not None and all(w in err for w in words), err or "(accepted)")


def accepted(label, body, *in_cpp):
    cpp, err = gen(body)
    R.record(label, err is None and all(w in cpp for w in in_cpp), err or "(missing: %s)" % [
        w for w in in_cpp if w not in (cpp or "")])


R.section("a collection of a class converts to one of a protocol it conforms to, by copy")
accepted("Set#Dog → Set#Speaks at a declaration", "        Set#Speaks sp = ds;", "yeet_set_upcast<")
accepted("... as an argument", "        Int n = [k setP:ds];", "yeet_set_upcast<")
cpp, err = gen("", extra="class Back { - (Set#Speaks) of:(Set#Dog)s { return s; } }\n")
R.record("... as a return", err is None and "yeet_set_upcast<" in cpp, err or "")
accepted("Map#Dog → Map#Speaks at a declaration", "        Map#Speaks mp = dm;", "yeet_map_upcast<")
accepted("... as an argument", "        Int n = [k mapP:dm];", "yeet_map_upcast<")
cpp, err = gen("", extra="class Back { - (Map#Speaks) of:(Map#Dog)m { return m; } }\n")
R.record("... as a return", err is None and "yeet_map_upcast<" in cpp, err or "")
cpp, err = gen("")
R.record("no crossing, no copy", err is None and "_upcast<" not in cpp, err or "")
accepted("Array#Dog → Array#Speaks, as before", "        Array#Speaks ap = da;", "yeet_array_upcast<")

R.section("a collection of a subclass is not one of its base class")
refused("Set#Dog → Set#Animal at a declaration", "        Set#Animal sa = ds;",
        "a Set#Dog can't be used where a Set#Animal is expected", "protocol")
refused("... as an argument", "        Int n = [k setA:ds];", "argument 1", "Set#Animal")
refused("Map#Dog → Map#Animal at a declaration", "        Map#Animal ma = dm;",
        "a Map#Dog can't be used where a Map#Animal is expected")
refused("... as an argument", "        Int n = [k mapA:dm];", "argument 1", "Map#Animal")
refused("Array#Dog → Array#Animal, with the decision's reason (not 'a shared array')",
        "        Array#Animal aa = da;", "typed by a protocol they share")
for kind in ("Set", "Map"):
    cpp, err = gen("", extra=f"class Back {{ - ({kind}#Animal) of:({kind}#Dog)c {{ return c; }} }}\n")
    R.record(f"a {kind}#Dog returned as a {kind}#Animal is refused",
             err is not None and "the return value" in err and f"{kind}#Animal" in err, err or "(accepted)")

R.section("a closure's element binding must be able to hold the element")
refused("@(String)x over an Array#Int", "        [xs forEach:@(String)x do:{ String s = x; }];",
        "binding @(String)x can't hold an Int", "@(Int)x")
refused("@(Int)x over a Set#String", "        [ss forEach:@(Int)x do:{ Int n = x; }];",
        "this Set#String", "can't hold a String")
refused("sortedBy:'s second binding too", "        Array#Int ys = [xs sortedBy:@(Int)a compare:(String)b do:{ return a < 1; }];",
        "(String)b can't hold an Int", "(Int)b")
refused("@(String)x over an Array#Dog", "        [da forEach:@(String)x do:{ }];", "can't hold a Dog")
accepted("@(Dog)d, @(Speaks)s and @(Animal)a over an Array#Dog are fine",
         "        [da forEach:@(Dog)d do:{ }];\n        [da forEach:@(Speaks)s do:{ }];\n"
         "        [da forEach:@(Animal)a do:{ }];")
accepted("@(Float)f over an Array#Int (the one widening)", "        [xs forEach:@(Float)f do:{ }];")
accepted("an untyped Array's elements bind as anything (they are Values)",
         "        Array u = @[1, \"a\"];\n        [u forEach:@(Int)x do:{ }];")
refused("@(TypeRef)x is refused (L3: TypeRef is not a type a program declares)",
        "        [xs forEach:@(TypeRef)x do:{ }];", "'TypeRef' is not a type a program declares")

R.section("a local's element type does not outlive it")
STALE = """class Other {
    - (void) first {
        Array#Animal animals = [Array initWithType:Animal];
    }
    - (void) second {
        const animals = @[[Sink init], [Sink init]];
        [animals forEach:@(Sink)s do:{ }];
    }
}
"""
src_err = None
try:
    _p = Parser(Lexer(PRELUDE + STALE + "class App { + (void) main { } }\n").tokenize()).parse()
    CppCodeGen().generate(_p)
except CodeGenError as e:
    src_err = str(e)
R.record("a second method's `animals` is not the first one's Array#Animal", src_err is None, src_err or "")

R.section("g++'s nested type names translate whole")
for raw, want in [
    ("conversion from 'Yeet::Core::YeetSet<std::shared_ptr<app::Dog> >' to non-scalar type "
     "'Yeet::Core::YeetSet<std::shared_ptr<app::Animal> >' requested",
     "conversion from 'Set#Dog' to non-scalar type 'Set#Animal' requested"),
    ("'Yeet::Core::YeetMap<std::__cxx11::basic_string<char>, std::shared_ptr<app::Dog> >'", "'Map#Dog'"),
    ("cannot convert 'std::vector<long int, std::allocator<long int> >' to 'std::vector<std::shared_ptr<app::Dog> >'",
     "cannot convert 'Array#Int' to 'Array#Dog'"),
    ("'std::optional<std::shared_ptr<app::Dog> >'", "'Dog?'"),
    ("std::vector<Yeet::Core::Value>", "Array"),
]:
    got = translate_cpp_type(raw)
    R.record(f"→ {want}", got == want, got)

sys.exit(R.finish())
