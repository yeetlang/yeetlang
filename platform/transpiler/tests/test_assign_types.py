#!/usr/bin/env python3
"""
test_assign_types.py — assignment type compatibility is a Yeet diagnostic, not raw g++
(diagnostics handoff §2a).

    self.stdout = [Console stdin];
    ✖  no match for 'operator=' (operand types are 'ConsoleStream' and 'ConsoleInputStream')

was the symptom: the transpiler had no assignment type checking at all, so every
mismatch leaked as C++. The check (`CppCodeGen._assignable` / `_check_assign_types`,
hooked at the three assignment sinks in codegen_statements: a typed declaration, a
reassignment, `self.prop = …`) is deliberately CONSERVATIVE — it flags only when both
sides are known and provably unrelated, and stays silent whenever anything is
uncertain. These pin both halves: what it catches, and what it must leave alone.

Transpiles in-process (no g++): the transpiler layer of run_all_tests.py.
"""
import os
import sys

_HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.dirname(os.path.dirname(_HERE)))  # platform/
sys.path.insert(0, _HERE)
from _report import Reporter
from transpiler.lexer import Lexer
from transpiler.parser import Parser
from transpiler.codegen import CppCodeGen
from transpiler.codegen_core import CodeGenError

R = Reporter("Assign types          (§2a: a provably unrelated assignment is a Yeet error; unsure stays silent)")

PRELUDE = '''enum Color {
    Red
    Green
}
enum Shade {
    Dark
}
protocol Speaker {
    - (String) speak
}
class Animal { - (String) name { return "a"; } }
class Dog : Animal <Speaker> { - (String) speak { return "woof"; } }
class Cat : Animal { }
class Late : Animal { }
extend Late+Talk <Speaker> { - (String) speak { return "late"; } }
class Gadget : Button { }
'''


def _run(body, extra=""):
    """Transpile PRELUDE + extra + App.main(body); the CodeGenError (message | hint) or None."""
    src = PRELUDE + extra + "class App {\n  + (void) main {\n" + body + "\n  }\n}\n"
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


def ok(name, body, extra=""):
    r = _run(body, extra)
    R.record(name, r is None, r or "")


def rejected(name, body, rhs, target, extra="", hint_has=None):
    r = _run(body, extra)
    want = f"cannot assign '{rhs}' to '" in (r or "") and f"', which is '{target}'" in (r or "")
    if want and hint_has:
        want = hint_has in r
    R.record(name, bool(r) and not r.startswith("__wrong__") and want, r or "accepted")


R.section("caught: known and provably unrelated")
rejected("two native types (the Tui.yeet:44 shape, as a declaration)",
         '    ConsoleStream out = [Console stdin];', "ConsoleInputStream", "ConsoleStream")
rejected("... and as a property assignment `self.prop = …`",
         '    Tui t = [Tui init];\n    [t wire];', "ConsoleInputStream", "ConsoleStream",
         extra='class Tui {\n    ConsoleStream stdout;\n    - (void) wire { self.stdout = [Console stdin]; }\n}\n')
rejected("sibling user classes", '    Dog d = [Cat init];', "Cat", "Dog", hint_has="unrelated types")
rejected("a base-class value into a subclass binding (no implicit downcast) — the hint says so",
         '    Animal a = [Animal init];\n    Dog d = a;', "Animal", "Dog", hint_has="base class of 'Dog'")
rejected("a class that neither declares nor extends into the protocol",
         '    Cat c = [Cat init];\n    Speaker s = c;', "Cat", "Speaker")
rejected("a String into an Int", '    Int n = "x";', "String", "Int")
rejected("a collection into a String", '    String s = [Array init];', "Array", "String")
rejected("a reassignment, not just a declaration", '    String s = "a";\n    s = [Array init];', "Array", "String")
rejected("an Int into a user class", '    Dog d = 3;', "Int", "Dog")
# Owner decision (tranche 1 / 2c): Float -> Int is not an implicit conversion
# at a store, as it never was at a send; its message names the explicit forms.
r = _run('    Float f = 1.5;\n    Int m = f;')
R.record("a Float into an Int (no implicit truncation; the hint names [x toInt] / [x rounded])",
         bool(r) and "cannot assign a Float to 'm', which is Int" in r and "[x toInt]" in r, r or "accepted")
r = _run('    Box b = [Box init];\n    [b put:2.5];',
         extra='class Box {\n    Int n;\n    - (void) put:(Float)f { self.n = f; }\n}\n')
R.record("... and into an Int property", bool(r) and "cannot assign a Float to 'self.n', which is Int" in r, r or "accepted")

R.section("left alone: related, or not enough known to be sure")
ok("a subclass into its base", '    Animal a = [Dog init];')
ok("... through a local", '    Dog d = [Dog init];\n    Animal a = d;')
ok("a class into a protocol it declares", '    Dog d = [Dog init];\n    Speaker s = d;')
ok("a class into a protocol an `extend` block gives it", '    Late l = [Late init];\n    Speaker s = l;')
ok("Int -> Float (the one widening)", '    Int n = 1;\n    Float f = n;\n    f = n;')
ok("the same native type", '    ConsoleStream out = [Console stdout];')
ok("an untyped `const` takes whatever it is given", '    const x = [Console stdin];\n    const y = [Dog init];')
ok("the literal null (nullability is the other check's job)", '    Dog? d = null;')
# enum↔scalar is now a CONFIDENT mismatch, not "unknowable" — an enum
# is its own value type, and C++ would otherwise convert its backing integer silently.
rejected("an enum into an Int (T1: now a confident mismatch)", '    Int n = Color.Red;', "Color", "Int")
ok("a collection literal into any collection (`Set#Int ids = @[]` is emitted as the declared type)",
   '    Set#Int ids = @[];\n    Array#String xs = @[];')
ok("an element read from a collection (typed by name; two same-named collections could mislead it)",
   '    Array#Dog dogs = [Array initWithType:Dog];\n    Cat c = [dogs at:0];')
ok("a user class whose chain leaves the user classes (a runtime widget base) into a native binding",
   '    Gadget g = [Gadget init];\n    Button b = g;')
ok("a protocol-typed value into a class (unknowable without a cast model)",
   '    Dog d = [Dog init];\n    Speaker s = d;\n    Dog back = s;')
ok("an Object target takes anything", '    Object o = [Dog init];\n    Object p = 3;')
# ADV-§2 (block scoping): a typed redeclaration whose type CONFLICTS with the
# existing (function-scoped) binding used to be silently lowered to an assignment
# — `Int s = 3;` under an outer `String s` emitted `s = (int64_t)3;` into a
# std::string. It is now a compile error. A same-type redeclaration stays a plain
# reassignment (the widely-used `ConsoleStream out` per-branch pattern).
_r_redecl = _run('    String s = "hi";\n    if (true) {\n      Int s = 3;\n      String inner = [s toString];\n    }')
R.record("a conflicting-type redeclaration in an inner block is now an error (was a silent miscompilation)",
         bool(_r_redecl) and "Redeclaration of 's'" in _r_redecl, _r_redecl or "accepted")
ok("a same-type redeclaration in an inner block is still a reassignment (function-scoped)",
   '    String s = "hi";\n    if (true) {\n      String s = "bye";\n    }')

sys.exit(R.finish())
