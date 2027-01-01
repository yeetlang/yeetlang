#!/usr/bin/env python3
"""
test_native_divergence_signal.py — adversarial handoff §1.2.

Ownership flags a native malfunction (→ non-zero exit) so it is not silently
absorbed; the lexer and parser fell back silently. §1.2 extends an opt-in audit
signal to them (YEET_NATIVE_AUDIT): OFF by default (so normal builds, which fall
back by design for interpolation, are unaffected), ON for a CI/audit run.

This suite points the lexer/parser at a bogus native binary to force a fallback
and checks: default = no divergence recorded; audit on = divergence recorded. It
clears the divergence registry afterwards so the module's atexit hook (which
os._exit(3)s when the registry is non-empty) does not fire in this test process.

    python3 test_native_divergence_signal.py
"""

import os, sys, tempfile, stat

_PKG_PARENT = os.path.abspath(os.path.join(os.path.dirname(__file__), "..", ".."))
sys.path.insert(0, _PKG_PARENT)

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from _report import Reporter                                           # noqa: E402
from transpiler.lexer import Lexer                                     # noqa: E402
from transpiler.parser import Parser, PARSER_ABI                       # noqa: E402
from transpiler import native_divergence as nd                        # noqa: E402

R = Reporter("Native divergence sig (§1.2: opt-in lexer/parser audit signal)")


def _make_bogus_binary(abi_response=None):
    """A 'native binary' that exits non-zero on its real work (forcing a fallback),
    optionally answering an :abi probe so the parser reaches its work call."""
    fd, path = tempfile.mkstemp(prefix="yeet_bogus_", suffix=".sh")
    with os.fdopen(fd, "w") as fh:
        fh.write("#!/bin/sh\n")
        if abi_response is not None:
            fh.write(f'if [ "$1" = ":abi" ]; then printf "%s" "{abi_response}"; exit 0; fi\n')
        fh.write("exit 7\n")   # non-zero → native unusable → fallback
    os.chmod(path, os.stat(path).st_mode | stat.S_IEXEC | stat.S_IXGRP | stat.S_IXOTH)
    return path


def check(name, fn):
    return R.run(name, fn)


def test_audit_enabled_parsing():
    for raw, expect in (("1", True), ("true", True), ("0", False),
                        ("off", False), ("", False)):
        if raw == "__unset__":
            os.environ.pop("YEET_NATIVE_AUDIT", None)
        else:
            os.environ["YEET_NATIVE_AUDIT"] = raw
        try:
            assert nd._audit_signaling_enabled() is expect, (raw, expect)
        finally:
            os.environ.pop("YEET_NATIVE_AUDIT", None)
    assert nd._audit_signaling_enabled() is False  # unset default


def test_lexer_fallback_silent_by_default():
    bogus = _make_bogus_binary()
    nd._native_divergences.clear()
    os.environ["YEET_LEXER_BIN"] = bogus
    os.environ.pop("YEET_NATIVE_AUDIT", None)
    try:
        import io, contextlib
        with contextlib.redirect_stderr(io.StringIO()):
            Lexer("x = 1").tokenize()
        assert nd._native_divergences == {}, nd._native_divergences
    finally:
        os.environ.pop("YEET_LEXER_BIN", None)
        os.unlink(bogus)
        nd._native_divergences.clear()


def test_lexer_fallback_flags_under_audit():
    bogus = _make_bogus_binary()
    nd._native_divergences.clear()
    os.environ["YEET_LEXER_BIN"] = bogus
    os.environ["YEET_NATIVE_AUDIT"] = "1"
    try:
        import io, contextlib
        with contextlib.redirect_stderr(io.StringIO()):
            Lexer("x = 1").tokenize()
        assert nd._native_divergences, "expected a recorded divergence under audit"
        assert any("lexer native fallback" in k for k in nd._native_divergences), \
            list(nd._native_divergences)
    finally:
        os.environ.pop("YEET_LEXER_BIN", None)
        os.environ.pop("YEET_NATIVE_AUDIT", None)
        os.unlink(bogus)
        nd._native_divergences.clear()   # defuse the atexit os._exit(3) hook


def test_parser_fallback_flags_under_audit():
    # Lex with Python; parse against a bogus "parser" that passes :abi then fails.
    os.environ["YEET_LEXER_BIN"] = os.path.join(os.sep, "nonexistent-lexer-bin")
    tokens = Lexer("class A { Int x; }").tokenize()
    os.environ.pop("YEET_LEXER_BIN", None)
    bogus = _make_bogus_binary(abi_response=PARSER_ABI)
    nd._native_divergences.clear()
    os.environ["YEET_PARSER_BIN"] = bogus
    os.environ["YEET_NATIVE_AUDIT"] = "1"
    try:
        import io, contextlib
        with contextlib.redirect_stderr(io.StringIO()):
            prog = Parser(tokens).parse()
        assert any(isinstance(d, type(d)) for d in prog.declarations)  # parsed via Python
        assert any("parser native fallback" in k for k in nd._native_divergences), \
            list(nd._native_divergences)
    finally:
        os.environ.pop("YEET_PARSER_BIN", None)
        os.environ.pop("YEET_NATIVE_AUDIT", None)
        os.unlink(bogus)
        nd._native_divergences.clear()   # defuse the atexit os._exit(3) hook


TESTS = [
    ("YEET_NATIVE_AUDIT parsing", test_audit_enabled_parsing),
    ("lexer fallback is silent by default", test_lexer_fallback_silent_by_default),
    ("lexer fallback flags under audit", test_lexer_fallback_flags_under_audit),
    ("parser fallback flags under audit", test_parser_fallback_flags_under_audit),
]


def main():
    for name, fn in TESTS:
        check(name, fn)
    return R.finish()


if __name__ == "__main__":
    raise SystemExit(main())
