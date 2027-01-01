#!/usr/bin/env python3
"""
test_docs_sync.py — the language reference agrees with the implementation.

Issue 2.4: the lexer reserved `in`, but the syntax reference's keyword list
didn't include it, so a program following the docs failed with a parse error
nobody could explain. Nothing compared the two. This suite does, for the facts
the docs state as lists:

  * the keyword list in docs/yeet_syntax_reference.md == lexer_tokens.json's
  * the prelude names the syntax reference lists == the registry's prelude
  * the String methods docs/yeet_stdlib_spec.md documents for conversion
    exist in core.manifest.json
  * Onevalue: the tag table names
    exactly the tags of Value::Tag; the inline-string limit it states is kSmallMax;
    every boundary helper its §4 table names exists in yeet_core_value.h and is the
    one codegen's _BOUNDARY_ARG emits; the FAQ's spelling line agrees with
    map_type; the contract and the tools README name R8 and B1

    python3 test_docs_sync.py
"""

import json
import os
import re
import sys

_HERE = os.path.dirname(os.path.abspath(__file__))
_TRANSPILER = os.path.dirname(_HERE)
_PLATFORM = os.path.dirname(_TRANSPILER)
_REPO = os.path.dirname(_PLATFORM)
sys.path.insert(0, _PLATFORM)
sys.path.insert(0, _HERE)
from _report import Reporter  # noqa: E402

R = Reporter("Docs sync       (language reference == implementation)")

SYNTAX = os.path.join(_REPO, "docs", "yeet_syntax_reference.md")
STDLIB = os.path.join(_REPO, "docs", "yeet_stdlib_spec.md")
TOKENS = os.path.join(_TRANSPILER, "yeet_lexer", "lexer_tokens.json")


def read(p):
    with open(p, encoding="utf-8") as f:
        return f.read()


R.section("keywords")
doc = read(SYNTAX)
m = re.search(r"### Keywords\s*```[A-Za-z]*\n(.*?)```", doc, re.S)   # the fence may carry a language (```text)
documented = set(m.group(1).split()) if m else set()
reserved = set(json.loads(read(TOKENS))["keywords"])
R.record("the syntax reference has a keyword list", bool(documented))
R.record("every reserved word is documented", not (reserved - documented),
         f"missing from the docs: {sorted(reserved - documented)}")
R.record("every documented keyword is reserved", not (documented - reserved),
         f"documented but not reserved: {sorted(documented - reserved)}")

R.section("operator precedence")
# the table ranked `&` `^` `|` ABOVE `==` and put `++` beside
# `+`; the parser ranks comparisons above the bitwise operators (as in C) and `++` below `+`.
# Each adjacent pair of binary levels in the table is parsed as `a HI b LO c` and
# `a LO b HI c`; the looser operator must come out as the root of the tree both times.
try:
    from transpiler.lexer import Lexer
    from transpiler.parser import Parser
    _rows = re.findall(r"^\| (\d+) \| (.+?) \|$", doc[doc.index("### Operator Precedence"):doc.index("### Message Sends")], re.M)
    _levels = []
    for _n, _cell in _rows:
        _ops = [o for o in re.findall(r"`([^`]+)`", _cell)]
        _binary = [o for o in _ops if o in ("*", "/", "%", "+", "-", "++", "<<", ">>", "==", "!=", "<", ">",
                                             "<=", ">=", "&", "^", "|", "&&", "||")]
        if _binary and "unary" not in _cell:
            _levels.append((int(_n), _binary))
    R.record("the syntax reference has a precedence table with the binary levels", len(_levels) >= 9,
             f"found {len(_levels)} binary levels")

    def _root_op(expr_src):
        src = "class P {\n    + (void) main {\n        const v = " + expr_src + ";\n    }\n}\n"
        prog = Parser(Lexer(src).tokenize()).parse()
        decl = prog.declarations[0]
        body = next(m for m in decl.members if getattr(m, "body", None) is not None).body
        return getattr(body[0].value, "op", type(body[0].value).__name__)

    _bad = []
    for (_hn, _hi), (_ln, _lo) in zip(_levels, _levels[1:]):
        for _h in _hi:
            for _l in _lo:
                for _src in (f"a {_h} b {_l} c", f"a {_l} b {_h} c"):
                    try:
                        _got = _root_op(_src)
                    except Exception as _e:
                        _got = f"{type(_e).__name__}"
                    if _got != _l:
                        _bad.append(f"`{_src}`: level {_hn} `{_h}` should bind tighter than level {_ln} `{_l}`, "
                                    f"but the parser's root is `{_got}`")
    R.record("every adjacent pair of levels in the table binds the way the parser does", not _bad,
             "; ".join(_bad[:4]))
    R.record("the table lists `? :` below `??`",
             bool(re.search(r"\| 13 \| `\?\?`.*\n\| 14 \| `\? :`", doc)))
except Exception as e:
    R.fail("the precedence table can be checked against the parser", f"{type(e).__name__}: {e}")

R.section("prelude")
m = re.search(r"\*\*Prelude\*\* \(no import\): exactly the (\d+) names `Yeet.Core` exports — (.*?)\n- \*\*",
              doc, re.S)
if m:
    names_text = m.group(2).split("Under `yeet test`")[0]     # Yeet.Testing is separate
    listed = set(re.findall(r"`([A-Z]\w*)`", names_text)) - {"Yeet"}
    count = int(m.group(1))
    try:
        from transpiler.registry import Registry
        prelude = set(Registry.for_platform(_PLATFORM, present=True).prelude)
        core = {n for n in prelude if not n.startswith("Yeet")}
        R.record("the prelude count the docs give matches the registry", count == len(core),
                 f"docs say {count}, registry has {len(core)}")
        R.record("every prelude name the docs list is in the prelude", not (listed - core),
                 f"{sorted(listed - core)}")
    except Exception as e:                    # the registry API is the thing under test
        R.fail("the registry's prelude can be read", f"{type(e).__name__}: {e}")
else:
    R.fail("the syntax reference states the prelude", "no 'Prelude (no import): exactly the N names' line")

# String conversion signatures were spot-checked here against core.manifest.json, because the
# stdlib spec hand-listed them and could drift. The spec no longer lists signatures — they live
# in the generated Yeet.<Module>.yeeti interfaces, kept in sync with the manifests by
# `yeet wad check` (test_wad_check.py) — so there is nothing to cross-check here.

R.section("Standard exceptions: the spec lists exactly the prelude's exception types")
# The stdlib spec names its standard exceptions in two hand-maintained places — the §15.4 fenced
# list and the §15.32 "small set of standard exceptions" decision-log sentence. Both drifted once
# (FilesystemException was missing from each). Source of truth: the prelude (Core's exports, D9) —
# every prelude type whose name ends in "Exception", minus the base `Exception`.
try:
    from transpiler.registry import Registry
    _prelude = set(Registry.for_platform(_PLATFORM, present=True).prelude)
    _expected = {n for n in _prelude if n.endswith("Exception")} - {"Exception"}
    _spec = read(STDLIB)
    R.record("the prelude defines standard exceptions to check", bool(_expected), str(sorted(_expected)))

    _blk = re.search(r"### Standard Exceptions.*?\n```\n(.*?)\n```", _spec, re.S)
    if _blk:
        _l154 = set(re.findall(r"(?m)^([A-Z]\w*Exception)\b", _blk.group(1)))
        R.record("§15.4 Standard Exceptions lists exactly the prelude's exceptions",
                 _l154 == _expected,
                 f"missing {sorted(_expected - _l154)}, extra {sorted(_l154 - _expected)} "
                 f"(regenerate from the prelude: Core's *Exception exports)")
    else:
        R.fail("the §15.4 Standard Exceptions block is present", "heading or fenced block not found")

    _sent = re.search(r"exceptions it actually throws:\s*(.*?)\.\s", _spec)
    if _sent:
        _l1532 = set(re.findall(r"`([A-Z]\w*Exception)`", _sent.group(1)))
        R.record("§15.32 decision-log lists exactly the prelude's exceptions",
                 _l1532 == _expected,
                 f"missing {sorted(_expected - _l1532)}, extra {sorted(_l1532 - _expected)}")
    else:
        R.fail("the §15.32 standard-exceptions sentence is present", "sentence not found")
except Exception as e:
    R.fail("the standard-exception lists can be checked against the prelude", f"{type(e).__name__}: {e}")

VALUE_H = os.path.join(_PLATFORM, "modules", "Yeet.Core", "extern", "yeet_core_value.h")

# ── Value ABI: the generated doc is in sync with its source ───────────────────
# The Value tag table, kSmallMax, sizeof and the native boundary helpers are
# generated into docs/yeet_value_abi.md from yeet_core_value.h and codegen's
# _BOUNDARY_ARG (tools/gen_docs.py). We regenerate and diff — the app-kit K1
# pattern — so the doc cannot drift from the source, and no design doc is read.
import importlib.util as _ilu
R.section("Value ABI: docs/yeet_value_abi.md is regenerated from source")
try:
    _gd = os.path.join(_TRANSPILER, "tools", "gen_docs.py")
    _spec = _ilu.spec_from_file_location("gen_docs", _gd)
    gen_docs = _ilu.module_from_spec(_spec)
    _spec.loader.exec_module(gen_docs)
    want = gen_docs.render_value_abi()
    have = read(gen_docs.ABI_MD) if os.path.exists(gen_docs.ABI_MD) else ""
    R.record("docs/yeet_value_abi.md exists", bool(have),
             "run: python3 platform/transpiler/tools/gen_docs.py --write")
    R.record("docs/yeet_value_abi.md matches the source (no drift)", have == want,
             "stale — regenerate with gen_docs.py --write")
except SystemExit as e:
    R.fail("the ABI doc can be generated from source", str(e))
except Exception as e:
    R.fail("the ABI doc can be generated from source", f"{type(e).__name__}: {e}")

# ── Value boundary: code-only invariants (no doc involved) ────────────────────
R.section("Value boundary: codegen and the header agree")
try:
    from transpiler.codegen_messages import _BOUNDARY_ARG
    declared = set(re.findall(r"\b(yeet_arg_\w+)\s*\(", read(VALUE_H)))
    emitted = set(_BOUNDARY_ARG.values())
    R.record("every helper codegen emits is declared in yeet_core_value.h", not (emitted - declared),
             f"{sorted(emitted - declared)}")
    R.record("codegen keys the seam by the four primitives and their nullables",
             set(_BOUNDARY_ARG) == {"Int", "Float", "Bool", "String", "Int?", "Float?", "Bool?", "String?"})
except Exception as e:
    R.fail("codegen_messages._BOUNDARY_ARG can be read", f"{type(e).__name__}: {e}")

R.section("map_type: the four primitives (and nullables) are a Value")
try:
    from transpiler.codegen import CppCodeGen
    from transpiler.codegen_types import VALUE_CPP
    from transpiler.ast_nodes import TypeAnnotation
    cg = CppCodeGen()
    for prim in ("Int", "Float", "Bool", "String"):
        R.record(f"map_type({prim}) is Value", cg.map_type(TypeAnnotation(name=prim)) == VALUE_CPP)
        R.record(f"map_type({prim}?) is Value", cg.map_type(TypeAnnotation(name=prim, nullable=True)) == VALUE_CPP)
except Exception as e:
    R.fail("map_type can be driven", f"{type(e).__name__}: {e}")

R.section("the boundary is enforced in code, not prose")
_hi = read(os.path.join(_TRANSPILER, "tools", "check_header_isolation.py"))
R.record("check_header_isolation reports R8.value_abi", "R8.value_abi" in _hi)
R.record("check_header_isolation no longer says R6.value_abi", "R6.value_abi" not in _hi)

sys.exit(R.finish())
