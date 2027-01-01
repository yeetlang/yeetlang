#!/usr/bin/env python3
"""
Native-parser golden harness (scaffolding for P8 / design §8.1).

Drives the compiled Yeet parser (yeet_parser/parser_app) over the same
tests/parser/inputs/ fixtures as run_parser_tests.py and compares against the
same expected/ goldens — the ones the Python parser froze. For each input it:

  1. lexes with the Python lexer (the reference) → tokens,
  2. writes them to a temp token-stream file (TYPE<TAB>line<TAB>col<TAB>value,
     value escaped reversibly) — the format Tokens.yeet reads,
  3. runs parser_app <tokfile> → a JSON AST (or {"error":{...}}),
  4. reconstructs ast_nodes objects from the JSON generically (the `node` tag is
     the dataclass name; fields are kwargs), and
  5. serialises with run_parser_tests' frozen serializer and diffs vs expected/.

This is the measurement loop for bringing the native grammar to parity; it also
prototypes the bridge parser.py's native backend will use.

    YEET_PARSER_BIN=.../parser_app python3 run_native_parser_tests.py
    python3 run_native_parser_tests.py --only expr_calls   # one fixture
"""
import json
import os
import subprocess
import sys
import tempfile
import pathlib

HERE = pathlib.Path(__file__).resolve().parent
TRANSPILER_DIR = HERE.parents[1]
sys.path.insert(0, str(TRANSPILER_DIR))

import ast_nodes                      # noqa: E402
from lexer import Lexer, TokenType    # noqa: E402
import run_parser_tests as rp         # noqa: E402  (serializer + fixture helpers)

DEFAULT_BIN = TRANSPILER_DIR / "yeet_parser" / "parser_app"


def parser_bin() -> pathlib.Path:
    """YEET_PARSER_BIN, else the native parser the transpiler would use (the active SDK's, when
    current: frontend_bins.py), else where an old build left one in the tree."""
    if os.environ.get("YEET_PARSER_BIN"):
        return pathlib.Path(os.environ["YEET_PARSER_BIN"])
    sys.path.insert(0, str(TRANSPILER_DIR.parent))
    from transpiler import frontend_bins
    return frontend_bins.native_bin("parser") or DEFAULT_BIN


# Use the production bridge's serialization/reconstruction verbatim, so this
# harness drives the native parser over exactly the stream parser.py emits —
# including the FSTRING record group that carries each {slot}'s tokens — and
# reconstructs InterpolatedString parts identically (2-element arrays -> tuples).
tokens_to_stream = rp.parser_mod._tokens_to_stream
reconstruct = rp.parser_mod._reconstruct_ast


def native_serialize(source: str) -> str:
    """Run the native parser over `source` and return the frozen serialized form,
    or a one-line error record matching run_parser_tests' error serializer."""
    tokens = Lexer(source).tokenize()
    stream = tokens_to_stream(tokens)
    fd, tok_path = tempfile.mkstemp(suffix=".toks", prefix="yeetparse_")
    try:
        with os.fdopen(fd, "w", encoding="utf-8") as fh:
            fh.write(stream)
        proc = subprocess.run([str(parser_bin()), tok_path], capture_output=True)
    finally:
        os.unlink(tok_path)
    if proc.returncode != 0:
        return f"NATIVE-CRASH: exit {proc.returncode}: {proc.stderr.decode('utf-8','replace')[:200]}\n"
    out = proc.stdout.decode("utf-8", "surrogateescape")
    try:
        obj = json.loads(out)
    except json.JSONDecodeError as e:
        return f"NATIVE-BADJSON: {e}: {out[:200]!r}\n"
    if isinstance(obj, dict) and "error" in obj:
        err = obj["error"]
        # Mirror serialize_error's ParseError form:  msg @ Lline:col [TYPE 'value']
        return (f"ParseError: {err.get('msg')} @ L{err.get('line')}:{err.get('col')} "
                f"[{err.get('type')} {err.get('value')!r}]\n")
    try:
        program = reconstruct(obj)
    except Exception as e:
        return f"NATIVE-RECONSTRUCT: {type(e).__name__}: {e}\n"
    return rp.serialize_ast(program)


def main() -> int:
    only = None
    if "--only" in sys.argv:
        only = sys.argv[sys.argv.index("--only") + 1]
    b = parser_bin()
    if not (b.is_file() and os.access(b, os.X_OK)):
        print(f"FAIL: native parser binary not found/executable: {b}")
        return 1

    inputs = rp.input_files()
    if only:
        inputs = [p for p in inputs if p.stem == only]
    passed = failed = 0
    fail_names = []
    for inp in inputs:
        exp = rp.expected_path_for(inp)
        actual = native_serialize(inp.read_text())
        expected = exp.read_text() if exp.exists() else "<no golden>\n"
        if actual == expected:
            passed += 1
            if only:
                print(f"PASS {inp.name}")
        else:
            failed += 1
            fail_names.append(inp.stem)
            print(f"FAIL {inp.name}")
            if only:
                import difflib
                for line in difflib.unified_diff(
                        expected.splitlines(keepends=True),
                        actual.splitlines(keepends=True),
                        fromfile="expected", tofile="native"):
                    sys.stdout.write("    " + line)
    print(f"\nRESULT: {passed} passed, {failed} failed  ({passed + failed} fixtures)")
    if fail_names and not only:
        print("FAILING: " + ", ".join(fail_names))
    return 1 if failed else 0


if __name__ == "__main__":
    raise SystemExit(main())
