#!/usr/bin/env python3
"""
Yeet codegen functional tests — the live codegen, driven with real AST nodes.

CppCodeGen (codegen.py) is assembled from the codegen_*.py modules: its methods
delegate to module-level functions, plus the TypeMappingModule and
ModuleEmissionSystem objects. These tests drive those live paths through a real
CppCodeGen. (Until imports step 3-2 they exercised vestigial
*GenerationModule class copies that codegen never called.)
"""

import os
import sys

_HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.dirname(os.path.dirname(_HERE)))   # platform/
sys.path.insert(0, _HERE)

from _report import Reporter
from transpiler.ast_nodes import (MessageSend, MessagePart, BinaryOp, BoolLiteral, DotAccess, EnumCase, EnumDecl, EnumLiteral, MethodDecl,
                                  Expression, IdentifierExpr, IntLiteral, NullLiteral, StringLiteral,
                                  TypeAnnotation, TypeRefExpr)
from transpiler.codegen import CppCodeGen
from transpiler import codegen_core, codegen_classes, codegen_expressions, codegen_statements
from transpiler.codegen_modules import ModuleEmissionSystem
from transpiler.codegen_types import TypeMappingModule

R = Reporter("Functional unit tests   (live codegen paths)")


def eq(name, got, want):
    R.record(name, got == want, f"got {got!r}, want {want!r}")


# ── how CppCodeGen is assembled ───────────────────────────────────────────────
R.section("CppCodeGen delegates to the codegen modules")
cg = CppCodeGen()
for m in ("gen_expr", "gen_expr_as_string", "gen_expr_as_double", "gen_dot_access", "gen_enum_literal",
          "gen_throw_expr", "gen_message_send", "gen_statement", "gen_class", "gen_init", "gen_method",
          "gen_computed_property", "map_type", "is_ref_type", "emit_module_build", "emit_module_testing"):
    R.record(f"CppCodeGen.{m}", callable(getattr(cg, m, None)))
R.record("TypeMappingModule maps types", all(hasattr(TypeMappingModule(), a) for a in ("map_type", "is_ref_type")))
R.record("ModuleEmissionSystem emits Payload and Testing",
         all(hasattr(ModuleEmissionSystem(), a) for a in ("emit_module_build", "emit_module_testing")))
R.record("the vestigial *GenerationModule copies are gone",
         not any(hasattr(mod, n) for mod, n in ((codegen_classes, "ClassGenerationModule"),
                                                 (codegen_expressions, "ExpressionGenerationModule"),
                                                 (codegen_statements, "StatementGenerationModule"))))
R.record("codegen_core holds only CodeGenError", not hasattr(codegen_core, "CppCodeGen"))

# ── expressions ───────────────────────────────────────────────────────────────
R.section("expressions")
eq("a string literal as a std::string", cg.gen_expr_as_string(StringLiteral(value="test")), '::std::string("test")')
eq("an Int literal as a double", cg.gen_expr_as_double(IntLiteral(value=42)), "42.0")
eq("a Bool literal", cg.gen_expr(BoolLiteral(value=True)), "true")
eq("quotes in a string literal are escaped", cg.gen_expr(StringLiteral(value='hello "world"')), '"hello \\"world\\""')
eq("Int arithmetic (audit B5: checked, throws on overflow)", cg.gen_expr(BinaryOp(left=IntLiteral(value=5), op="+", right=IntLiteral(value=10))),
   "::Yeet::Core::yeet_int_add((int64_t)5, (int64_t)10)")
eq("a type reference", cg.gen_expr(TypeRefExpr(name="String")), "String")
eq("null", cg.gen_expr(NullLiteral()), "nullptr")
cg._var_types["s"] = "String"
eq("[s length] (L2: a query is sent, not read with a dot)",
   cg.gen_expr(MessageSend(receiver=IdentifierExpr(name="s"), parts=[MessagePart(selector="length", argument=None)])),
   "static_cast<int64_t>(s.size())")
cg.enums["Shape"] = EnumDecl(name="Shape", cases=[EnumCase(name="point")])
# a bare-case enum is a plain `enum class`: it has enumerators, no `point_case()` factory
#
eq("an enum case with no values", cg.gen_expr(EnumLiteral(type_name="Shape", case_name="point")), "Shape::point")
cg.enums["Tagged"] = EnumDecl(name="Tagged", cases=[EnumCase(name="point")],
                              methods=[MethodDecl(selector_parts=["size"])])
eq("... of an enum with a method, which has the class shape", cg.gen_expr(EnumLiteral(type_name="Tagged", case_name="point")),
   "Tagged::point_case()")


class _Unknown(Expression):
    pass


eq("an expression codegen doesn't know is marked, not dropped", cg.gen_expr(_Unknown()), "/* TODO: _Unknown */")

# ── types ─────────────────────────────────────────────────────────────────────
R.section("types")
eq("Int (a Value since Onevalue phase 5)", cg.map_type(TypeAnnotation(name="Int")), "::Yeet::Core::Value")
eq("String (a Value since Onevalue phase 3)", cg.map_type(TypeAnnotation(name="String")), "::Yeet::Core::Value")
eq("Int? (a Value since Onevalue phase 2)", cg.map_type(TypeAnnotation(name="Int", nullable=True)), "::Yeet::Core::Value")
eq("String?", cg.map_type(TypeAnnotation(name="String", nullable=True)), "::Yeet::Core::Value")

# ── per-program emission ──────────────────────────────────────────────────────
R.section("per-program emission")
cg.build_constants["version"] = "1.0"
cg.emit_module_build()
build = "\n".join(cg.outputs["build"])
R.record("Payload's data carries the build constants (Core declares Payload)",
         "::Yeet::Core::Payload::_constants()" in build and '{"version", "1.0"},' in build
         and "class Payload" not in build, build[:300])

sys.exit(R.finish())
