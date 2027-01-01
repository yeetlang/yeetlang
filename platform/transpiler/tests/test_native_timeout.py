#!/usr/bin/env python3
"""
test_native_timeout.py — adversarial handoff §1.1.

The three native front-ends (lexer, parser, ownership) ran their work
subprocess with no timeout, so a native binary that hangs or infinite-loops hung
the whole compiler — the fallback only fired on a non-zero exit or unparseable
output, never on a hang. Each call now passes a bounded timeout= (overridable
with YEET_NATIVE_TIMEOUT), and subprocess.TimeoutExpired folds into the existing
"native unusable → Python" path. This suite points each backend at a binary that
just sleeps, sets a 1s bound, and asserts the compiler falls back to Python
quickly instead of blocking.

    python3 test_native_timeout.py
"""

import os, sys, time, tempfile, stat

_PKG_PARENT = os.path.abspath(os.path.join(os.path.dirname(__file__), "..", ".."))
sys.path.insert(0, _PKG_PARENT)

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from _report import Reporter                                           # noqa: E402
from transpiler.lexer import Lexer                                     # noqa: E402
from transpiler.parser import Parser, PARSER_ABI                       # noqa: E402
from transpiler.codegen import CppCodeGen                              # noqa: E402
from transpiler.ast_nodes import ClassDecl                            # noqa: E402

R = Reporter("Native timeouts       (§1.1: a hung native binary falls back)")

# A long sleep stands in for a hung / looping native binary; the 1s bound must
# fire well before it, and the whole call must finish in a few seconds.
_SLEEP_SECONDS = 60
_BOUND = "1"
_CEILING = 20  # the call must complete far under _SLEEP_SECONDS


def _make_sleeper(abi_response=None):
    """A stand-in native binary that hangs on its real work. If abi_response is
    given, the binary answers an `:abi` probe (first arg ":abi") with that string
    and exits 0, so the work call — not the probe — is what the timeout must
    catch (the parser probes before parsing; the probe has its own 20s bound)."""
    fd, path = tempfile.mkstemp(prefix="yeet_sleeper_", suffix=".sh")
    with os.fdopen(fd, "w") as fh:
        fh.write("#!/bin/sh\n")
        if abi_response is not None:
            fh.write(f'if [ "$1" = ":abi" ]; then printf "%s" "{abi_response}"; exit 0; fi\n')
        fh.write(f"exec sleep {_SLEEP_SECONDS}\n")
    os.chmod(path, os.stat(path).st_mode | stat.S_IEXEC | stat.S_IXGRP | stat.S_IXOTH)
    return path


def check(name, fn):
    return R.run(name, fn)


def test_lexer_times_out_and_falls_back():
    sleeper = _make_sleeper()
    os.environ["YEET_LEXER_BIN"] = sleeper
    os.environ["YEET_NATIVE_TIMEOUT"] = _BOUND
    try:
        lx = Lexer("x = 1 + 2")
        t0 = time.time()
        toks = lx.tokenize()
        elapsed = time.time() - t0
        assert lx.backend == "python", lx.backend
        assert [t.type.name for t in toks if t.type.name != "EOF"] == \
            ["IDENTIFIER", "EQUALS", "INTEGER", "PLUS", "INTEGER"], toks
        assert elapsed < _CEILING, f"took {elapsed:.1f}s (should be ~1s)"
    finally:
        os.environ.pop("YEET_LEXER_BIN", None)
        os.environ.pop("YEET_NATIVE_TIMEOUT", None)
        os.unlink(sleeper)


def test_parser_times_out_and_falls_back():
    # The parser ABI-probes the binary before parsing; answer the probe quickly
    # so the WORK call is what the 1s bound must catch (the probe has its own 20s).
    sleeper = _make_sleeper(abi_response=PARSER_ABI)
    # Lex with Python (no lexer bin), parse against the sleeping "parser".
    os.environ["YEET_LEXER_BIN"] = os.path.join(os.sep, "nonexistent-lexer-bin")
    tokens = Lexer("class A { Int x; }").tokenize()
    os.environ.pop("YEET_LEXER_BIN", None)
    os.environ["YEET_PARSER_BIN"] = sleeper
    os.environ["YEET_NATIVE_TIMEOUT"] = _BOUND
    try:
        t0 = time.time()
        prog = Parser(tokens).parse()
        elapsed = time.time() - t0
        assert any(isinstance(d, ClassDecl) for d in prog.declarations), prog
        assert elapsed < _CEILING, f"took {elapsed:.1f}s (should be ~1s)"
    finally:
        os.environ.pop("YEET_PARSER_BIN", None)
        os.environ.pop("YEET_NATIVE_TIMEOUT", None)
        os.unlink(sleeper)


def test_ownership_times_out_and_falls_back():
    import io, contextlib
    sleeper = _make_sleeper()
    os.environ["YEET_LEXER_BIN"] = os.path.join(os.sep, "nonexistent-lexer-bin")
    src = "class Zoo { Array#Beast all; } class Beast { Zoo? z; }"
    prog = Parser(Lexer(src).tokenize()).parse()
    os.environ.pop("YEET_LEXER_BIN", None)
    os.environ["YEET_OWNERSHIP_BIN"] = sleeper
    os.environ["YEET_NATIVE_TIMEOUT"] = _BOUND
    os.environ["YEET_PARSER_STRICT"] = "0"   # don't flag divergence in this unit test
    try:
        cg = CppCodeGen()
        for d in prog.declarations:
            if isinstance(d, ClassDecl):
                cg.classes[d.name] = d
        t0 = time.time()
        with contextlib.redirect_stderr(io.StringIO()):
            cg._analyse_ownership(prog)
        elapsed = time.time() - t0
        weak = sorted(k for k, v in cg._ownership.items() if v == "weak")
        assert weak == ["Beast.z"], weak  # Python fallback still produced the answer
        assert elapsed < _CEILING, f"took {elapsed:.1f}s (should be ~1s)"
    finally:
        os.environ.pop("YEET_OWNERSHIP_BIN", None)
        os.environ.pop("YEET_NATIVE_TIMEOUT", None)
        os.environ.pop("YEET_PARSER_STRICT", None)
        os.unlink(sleeper)


def test_timeout_env_override_parses():
    # A malformed YEET_NATIVE_TIMEOUT must not crash; it falls back to the default
    # bound (the helper returns 120.0). "0" disables the bound (returns None).
    from transpiler import lexer as L
    for raw, expect_none in (("abc", False), ("0", True), ("", False), ("5", False)):
        os.environ["YEET_NATIVE_TIMEOUT"] = raw
        try:
            val = L._native_timeout()
        finally:
            os.environ.pop("YEET_NATIVE_TIMEOUT", None)
        if expect_none:
            assert val is None, (raw, val)
        else:
            assert isinstance(val, float) and val > 0, (raw, val)


TESTS = [
    ("lexer: hung native binary → Python fallback, fast", test_lexer_times_out_and_falls_back),
    ("parser: hung native binary → Python fallback, fast", test_parser_times_out_and_falls_back),
    ("ownership: hung native binary → Python fallback, fast", test_ownership_times_out_and_falls_back),
    ("YEET_NATIVE_TIMEOUT override parsing", test_timeout_env_override_parses),
]


def main():
    for name, fn in TESTS:
        check(name, fn)
    return R.finish()


if __name__ == "__main__":
    raise SystemExit(main())
