#!/usr/bin/env python3
"""
Golden-master test harness for the Yeet lexer (Phase 0).

Purpose: freeze EXACTLY what lexer.py does today, so a later refactor can prove
it changed nothing. The serialized token stream for each input in inputs/ is
compared byte-for-byte against the committed golden in expected/. Any diff is a
regression.

Usage:
    python3 run_lexer_tests.py              # compare against committed golden (CI mode)
    python3 run_lexer_tests.py --generate   # (re)write expected/ from the current lexer

IMPORTANT: --generate is a one-time bootstrap. The expected/ files are the frozen
baseline and must be committed. They are NOT regenerated on every run; if a compare
fails after a refactor, that is a behaviour change to investigate, not a golden to
overwrite.

Serialization format (one token per line):
    Token(TYPE, 'value', Lline:col)
which is exactly the Token.__repr__ in lexer.py. repr() of the value keeps STRING
tokens whose value contains newlines/tabs/spaces on a single, unambiguous line.

Error inputs serialize to a single line:
    LexerError: <raw message> @ Lline:col
Error position fidelity (line:col) is part of the contract being frozen.
"""

import sys
import pathlib

# tests/lexer/run_lexer_tests.py  ->  parents[2] == platform/transpiler
TRANSPILER_DIR = pathlib.Path(__file__).resolve().parents[2]
sys.path.insert(0, str(TRANSPILER_DIR))

from lexer import Lexer, LexerError, TokenType  # noqa: E402

HERE = pathlib.Path(__file__).resolve().parent
INPUTS = HERE / "inputs"
EXPECTED = HERE / "expected"


def serialize(source: str) -> str:
    """Run the current lexer over source and return its frozen text form."""
    try:
        tokens = Lexer(source).tokenize()
    except LexerError as e:
        return f"LexerError: {e.raw_message} @ L{e.line}:{e.col}\n"
    return "".join(repr(t) + "\n" for t in tokens)


def input_files():
    return sorted(INPUTS.glob("*.yeet"))


def expected_path_for(input_file: pathlib.Path) -> pathlib.Path:
    return EXPECTED / (input_file.stem + ".txt")


def generate() -> int:
    EXPECTED.mkdir(parents=True, exist_ok=True)
    count = 0
    for inp in input_files():
        out = serialize(inp.read_text())
        expected_path_for(inp).write_text(out)
        count += 1
    print(f"Wrote {count} golden file(s) to {EXPECTED}")
    print("Eyeball them, then commit as the frozen baseline.")
    return 0


def coverage_report(seen_text: str) -> list:
    """Return TokenType names that never appear in any golden output."""
    import re
    names = [t.name for t in TokenType]
    present = set(re.findall(r"Token\(([A-Z_]+),", seen_text))
    return [n for n in names if n not in present]


def compare() -> int:
    inputs = input_files()
    if not inputs:
        print("FAIL: no input fixtures found in", INPUTS)
        return 1

    failures = 0
    all_golden = []
    for inp in inputs:
        exp_file = expected_path_for(inp)
        actual = serialize(inp.read_text())
        if not exp_file.exists():
            print(f"FAIL {inp.name}: no golden file ({exp_file.name}). Run --generate.")
            failures += 1
            continue
        expected = exp_file.read_text()
        all_golden.append(expected)
        if actual == expected:
            print(f"PASS {inp.name}")
        else:
            failures += 1
            print(f"FAIL {inp.name}: output differs from golden")
            _print_diff(expected, actual)

    # Coverage: every TokenType must appear in at least one golden file.
    untested = coverage_report("".join(all_golden))
    print()
    if untested:
        print("FAIL coverage: TokenType(s) never exercised:", ", ".join(untested))
        failures += 1
    else:
        print("PASS coverage: every TokenType appears in a fixture")

    print()
    if failures:
        print(f"RESULT: {failures} failure(s)")
        return 1
    print(f"RESULT: green ({len(inputs)} fixtures)")
    return 0


def _print_diff(expected: str, actual: str):
    import difflib
    diff = difflib.unified_diff(
        expected.splitlines(keepends=True),
        actual.splitlines(keepends=True),
        fromfile="expected",
        tofile="actual",
    )
    sys.stdout.writelines("    " + line for line in diff)


def main() -> int:
    if "--generate" in sys.argv:
        return generate()
    return compare()


if __name__ == "__main__":
    raise SystemExit(main())
