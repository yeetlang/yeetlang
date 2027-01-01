#!/usr/bin/env python3
"""
test_typeref_l3.py — TypeRef is not a type a program declares (1.0 readiness handoff L3,
).

A class name IS a TypeRef, in the one place a type is a value: the type slot of a typed
collection's constructor (`[Array initWithType:Dog]`). A TypeRef local, parameter, property,
return type, element type or closure binding could never hold anything: a String is refused,
and a type name anywhere else is "a type, not a value". `@(TypeRef)x` compiled only because a
closure's binding type was not checked (L4). Each is now refused where it is written.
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

R = Reporter("L3 TypeRef            (a class name is a TypeRef; TypeRef is not declarable)")

WORDS = "'TypeRef' is not a type a program declares"


def gen(src):
    try:
        CppCodeGen().generate(Parser(Lexer(src).tokenize()).parse())
        return None
    except CodeGenError as e:
        return f"{e}  → {getattr(e, 'hint', '') or ''}"


def main_of(body):
    return "// yeet:allow-multiclass\nclass Dog { }\nclass App {\n    + (void) main {\n" + body + "\n    }\n}\n"


R.section("every declared-type position refuses TypeRef")
for label, src in [
    ("a local", main_of("        TypeRef t = null;")),
    ("a parameter", "class A { - (void) take:(TypeRef)t { } }\n" + main_of("")),
    ("a property", "class A { TypeRef t; }\n" + main_of("")),
    ("a return type", "class A { - (TypeRef) kind { return null; } }\n" + main_of("")),
    ("an element type", main_of("        Array#TypeRef xs = [Array initWithType:Dog];")),
    ("a closure binding", main_of("        Array#Int xs = @[1];\n        [xs forEach:@(TypeRef)x do:{ }];")),
]:
    err = gen(src)
    R.record(f"{label}: refused, pointing at the type slot", err is not None and WORDS in err
             and "initWithType:Dog" in err, err or "(accepted)")

R.section("a class name in a type slot is still fine")
for label, body in [
    ("[Array initWithType:Dog]", "        Array#Dog xs = [Array initWithType:Dog];"),
    ("[Set initWithType:Dog]", "        Set#Dog s = [Set initWithType:Dog];"),
    ("[Map initWithKeys:String withValues:Dog]", "        Map#Dog m = [Map initWithKeys:String withValues:Dog];"),
]:
    err = gen(main_of(body))
    R.record(label, err is None, err or "")

sys.exit(R.finish())
