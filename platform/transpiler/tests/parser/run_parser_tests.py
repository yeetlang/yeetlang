#!/usr/bin/env python3
"""
Golden-master test harness for the Yeet parser.

Mirrors tests/lexer/run_lexer_tests.py, but for trees. Each input in inputs/ is
lexed and parsed; the resulting AST is serialized to a stable, indented text form
and compared byte-for-byte against the committed golden in expected/. Any diff is
a regression.

Usage:
    python3 run_parser_tests.py              # compare against committed golden
    python3 run_parser_tests.py --generate   # (re)write expected/ from current parser

--generate is a one-time bootstrap; the expected/ files are the frozen baseline
and must be committed. A failing compare means behaviour changed — investigate,
don't blindly regenerate.

Serialization:
  - Each AST node prints as `NodeName scalar=... @line:col`, with child nodes and
    node-lists indented beneath. Scalar fields (and empty lists) stay inline;
    None and [] are distinguished (None -> `f=None`, empty list -> `f=[]`).
  - Positions (@line:col) are part of the frozen contract: the parser stamps node
    positions from specific tokens, and a refactor must preserve them.
  - A parse/lex error serializes to a single line recording the error type,
    message, and (for parse errors) the offending token + position.
"""

import sys
import pathlib
import dataclasses
import re

# tests/parser/run_parser_tests.py -> parents[2] == platform/transpiler
TRANSPILER_DIR = pathlib.Path(__file__).resolve().parents[2]
sys.path.insert(0, str(TRANSPILER_DIR))

from lexer import Lexer, LexerError       # noqa: E402
import ast_nodes                          # noqa: E402

# parser.py uses package-relative imports (from .lexer / from .ast_nodes). Load it
# as a module whose package context is satisfied by the absolute modules above.
import importlib.util  # noqa: E402
import types  # noqa: E402

def _load_parser():
    # Provide a synthetic package so `from .lexer import ...` resolves.
    pkg = types.ModuleType("yeet_transpiler_pkg")
    pkg.__path__ = [str(TRANSPILER_DIR)]
    sys.modules["yeet_transpiler_pkg"] = pkg
    sys.modules["yeet_transpiler_pkg.lexer"] = __import__("lexer")
    sys.modules["yeet_transpiler_pkg.ast_nodes"] = __import__("ast_nodes")
    sys.modules["yeet_transpiler_pkg.resolve_names"] = __import__("resolve_names")
    spec = importlib.util.spec_from_file_location(
        "yeet_transpiler_pkg.parser", str(TRANSPILER_DIR / "parser.py")
    )
    mod = importlib.util.module_from_spec(spec)
    sys.modules["yeet_transpiler_pkg.parser"] = mod
    spec.loader.exec_module(mod)
    return mod

parser_mod = _load_parser()
Parser = parser_mod.Parser
ParseError = parser_mod.ParseError

HERE = pathlib.Path(__file__).resolve().parent
INPUTS = HERE / "inputs"
EXPECTED = HERE / "expected"

SCALARS = (str, int, float, bool, type(None))

# Abstract bases that are never instantiated directly.
_ABSTRACT = {"ASTNode", "Expression", "Statement", "Pattern"}
# Nodes the parser never makes: a bare name leaves the parser as a NameExpr, and
# resolve_names.py turns it into one of these (tests/test_resolve_names.py).
_RESOLVER_MADE = {"IdentifierExpr", "TypeRefExpr"}


def _is_node(value) -> bool:
    return dataclasses.is_dataclass(value) and not isinstance(value, type)


def _is_scalar_list(value) -> bool:
    return isinstance(value, list) and all(isinstance(e, SCALARS) for e in value)


def _serialize(value, indent, out, label):
    pad = "  " * indent
    prefix = f"{pad}{label}: " if label else pad

    if _is_node(value):
        cls = type(value).__name__
        inline = []
        children = []  # (field_name, field_value)
        for f in dataclasses.fields(value):
            if f.name in ("line", "col", "dot_line", "dot_col"):   # positions, not shape
                continue
            fv = getattr(value, f.name)
            if isinstance(fv, SCALARS) or _is_scalar_list(fv):
                inline.append(f"{f.name}={fv!r}")
            else:
                children.append((f.name, fv))

        header = prefix + cls
        if inline:
            header += " " + " ".join(inline)
        if hasattr(value, "line") and hasattr(value, "col"):
            header += f" @L{value.line}:{value.col}"
        out.append(header)

        for fname, fv in children:
            if isinstance(fv, list):
                out.append(f'{"  " * (indent + 1)}{fname}:')
                for elem in fv:
                    _serialize(elem, indent + 2, out, None)
            else:
                _serialize(fv, indent + 1, out, fname)
    else:
        out.append(f"{prefix}{value!r}")


def serialize_ast(program) -> str:
    out = []
    _serialize(program, 0, out, None)
    return "\n".join(out) + "\n"


def serialize_error(exc) -> str:
    if isinstance(exc, LexerError):
        return f"LexerError: {exc.raw_message} @ L{exc.line}:{exc.col}\n"
    tok = getattr(exc, "token", None)
    if tok is not None:
        return (f"ParseError: {exc.raw_message} @ L{tok.line}:{tok.col} "
                f"[{tok.type.name} {tok.value!r}]\n")
    return f"ParseError: {exc.raw_message}\n"


def serialize(source: str) -> str:
    try:
        tokens = Lexer(source).tokenize()
        # The parser's own output — the SHAPE of the program, every bare name a
        # NameExpr. Telling values from types is resolve_names' job, tested in
        # tests/test_resolve_names.py; a parser golden never depends on it.
        program = Parser(tokens).parse_shape()
    except (LexerError, ParseError) as e:
        return serialize_error(e)
    return serialize_ast(program)


def input_files():
    return sorted(INPUTS.glob("*.yeet"))


def expected_path_for(inp: pathlib.Path) -> pathlib.Path:
    return EXPECTED / (inp.stem + ".txt")


def generate() -> int:
    EXPECTED.mkdir(parents=True, exist_ok=True)
    n = 0
    for inp in input_files():
        expected_path_for(inp).write_text(serialize(inp.read_text()))
        n += 1
    print(f"Wrote {n} golden file(s) to {EXPECTED}")
    print("Eyeball them, then commit as the frozen baseline.")
    return 0


def concrete_node_names() -> list:
    names = []
    for name in dir(ast_nodes):
        obj = getattr(ast_nodes, name)
        if (isinstance(obj, type) and dataclasses.is_dataclass(obj)
                and name not in _ABSTRACT and name not in _RESOLVER_MADE):
            names.append(name)
    return sorted(names)


def coverage_report(golden_text: str) -> list:
    missing = []
    for name in concrete_node_names():
        if not re.search(rf"\b{name}\b", golden_text):
            missing.append(name)
    return missing


def compare() -> int:
    inputs = input_files()
    if not inputs:
        print("FAIL: no input fixtures in", INPUTS)
        return 1

    failures = 0
    all_golden = []
    for inp in inputs:
        exp = expected_path_for(inp)
        actual = serialize(inp.read_text())
        if not exp.exists():
            print(f"FAIL {inp.name}: no golden file. Run --generate.")
            failures += 1
            continue
        expected = exp.read_text()
        all_golden.append(expected)
        if actual == expected:
            print(f"PASS {inp.name}")
        else:
            failures += 1
            print(f"FAIL {inp.name}: AST differs from golden")
            import difflib
            for line in difflib.unified_diff(
                expected.splitlines(keepends=True),
                actual.splitlines(keepends=True),
                fromfile="expected", tofile="actual",
            ):
                sys.stdout.write("    " + line)

    missing = coverage_report("".join(all_golden))
    print()
    if missing:
        print("FAIL coverage: AST node types never exercised:", ", ".join(missing))
        failures += 1
    else:
        print(f"PASS coverage: all {len(concrete_node_names())} AST node types appear in a fixture")

    print()
    if failures:
        print(f"RESULT: {failures} failure(s)")
        return 1
    print(f"RESULT: green ({len(inputs)} fixtures)")
    return 0


def main() -> int:
    if "--generate" in sys.argv:
        return generate()
    return compare()


if __name__ == "__main__":
    raise SystemExit(main())
