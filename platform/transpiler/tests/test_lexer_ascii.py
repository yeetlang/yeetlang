#!/usr/bin/env python3
"""
test_lexer_ascii.py — adversarial handoff §2.1 / §2.4.

§2.1: Yeet identifiers and numbers are ASCII. The native lexer walks bytes and
classifies with C's std::isdigit/isalpha/isalnum, so non-ASCII in code position
is "Unexpected character". The Python engine used Unicode-aware str methods,
which (a) CRASHED with a bare ValueError on '²' (isdigit()-True, not int()-able)
and (b) silently ACCEPTED non-ASCII digits/identifiers the native rejects. This
suite pins that both are fixed, and that the two backends are byte-for-byte
identical (type, position AND message) on non-ASCII in identifier and number
position — the gap the only non-ASCII golden fixture (strings only) missed.

§2.4: a Python-level fuzz target — arbitrary code points and arbitrary bytes
must produce a LexerError or a clean token stream, never a bare traceback.

    python3 test_lexer_ascii.py

Backends are selected with the YEET_LEXER_BIN env var, which Lexer reads on every
tokenize(); no module reloading needed.
"""

import os, sys, random

_PKG_PARENT = os.path.abspath(os.path.join(os.path.dirname(__file__), "..", ".."))
sys.path.insert(0, _PKG_PARENT)

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from _report import Reporter                                       # noqa: E402
from transpiler.lexer import Lexer, LexerError                     # noqa: E402

R = Reporter("Lexer ASCII classes   (§2.1/§2.4: non-ASCII code position, fuzz)")

_TRANSPILER = os.path.abspath(os.path.join(os.path.dirname(__file__), ".."))
# the native lexer the transpiler would use: YEET_LEXER_BIN, else the active SDK's when it is
# current; the tools phase reruns this suite with the fresh build
from transpiler import frontend_bins                               # noqa: E402
_NATIVE_LEXER = str(frontend_bins.native_bin("lexer") or "")
_NO_BIN = os.path.join(os.sep, "nonexistent-lexer-bin")
_SAVED_LEXER_BIN = os.environ.get("YEET_LEXER_BIN")


def serialize(src, *, force_python):
    """(backend, text): text is the token stream or the frozen error line."""
    if force_python:
        os.environ["YEET_LEXER_BIN"] = _NO_BIN
    elif _NATIVE_LEXER:
        os.environ["YEET_LEXER_BIN"] = _NATIVE_LEXER     # the one found above (an override, or the SDK's)
    else:
        os.environ.pop("YEET_LEXER_BIN", None)
    lx = Lexer(src)
    try:
        toks = lx.tokenize()
        return lx.backend, "".join(repr(t) + "\n" for t in toks)
    except LexerError as e:
        return lx.backend, f"LexerError: {e.raw_message} @ L{e.line}:{e.col}\n"
    finally:
        if _SAVED_LEXER_BIN is None:
            os.environ.pop("YEET_LEXER_BIN", None)
        else:
            os.environ["YEET_LEXER_BIN"] = _SAVED_LEXER_BIN


def check(name, fn):
    return R.run(name, fn)


# The handoff's four inputs plus mid-identifier and mid-number placements:
# superscript two (crash), Arabic-Indic & fullwidth digits (silent accept), and
# π as an identifier (silent accept / divergence).
NONASCII_CODE_INPUTS = [
    ("superscript two", "x = \u00b2"),
    ("arabic-indic digit", "x = \u0663"),
    ("fullwidth digit", "x = \uff11"),
    ("greek pi identifier", "\u03c0 = 3"),
    ("non-ascii mid-identifier", "foo\u03c0bar"),
    ("non-ascii digit after number", "x = 12\u06634"),
]


def test_nonascii_is_lexererror_not_crash():
    # Force the Python engine; every non-ASCII-in-code input must be a LexerError,
    # never a bare ValueError / traceback, and never an accepted token stream.
    os.environ["YEET_LEXER_BIN"] = _NO_BIN
    try:
        for label, src in NONASCII_CODE_INPUTS:
            try:
                Lexer(src).tokenize()
                raise AssertionError(f"{label}: expected LexerError, got a token stream")
            except LexerError:
                pass  # correct; any OTHER exception propagates and fails the test
    finally:
        os.environ.pop("YEET_LEXER_BIN", None)


def test_ascii_still_lexes():
    os.environ["YEET_LEXER_BIN"] = _NO_BIN
    try:
        toks = Lexer("name_1 = 3.5e-2 + 0xFF").tokenize()
    finally:
        os.environ.pop("YEET_LEXER_BIN", None)
    kinds = [t.type.name for t in toks if t.type.name != "EOF"]
    assert kinds == ["IDENTIFIER", "EQUALS", "FLOAT", "PLUS", "INTEGER"], kinds


def test_backends_byte_for_byte_identical_on_nonascii():
    # The whole point of §2.1: Python and native agree on type, position AND the
    # error message (both name the same first UTF-8 byte).
    if not (_NATIVE_LEXER and os.path.isfile(_NATIVE_LEXER) and os.access(_NATIVE_LEXER, os.X_OK)):
        R.skip("both backends byte-for-byte identical on non-ASCII",
               "no current native lexer (the tools phase reruns this suite with the one it builds)")
        return
    for label, src in NONASCII_CODE_INPUTS:
        bpy, spy = serialize(src, force_python=True)
        bnat, snat = serialize(src, force_python=False)
        assert bpy == "python", (label, bpy)
        assert bnat == "native", (label, bnat)
        assert spy == snat, f"{label}: python={spy!r} native={snat!r}"


def test_fuzz_arbitrary_codepoints_never_traceback():
    os.environ["YEET_LEXER_BIN"] = _NO_BIN  # fuzz the engine under test (Python)
    try:
        rng = random.Random(0xA5C11)
        for _ in range(4000):
            n = rng.randint(0, 12)
            src = "".join(chr(rng.randint(0, 0x2FFF)) for _ in range(n))
            try:
                Lexer(src).tokenize()
            except (LexerError, RecursionError):
                pass  # expected rejections; nesting is caught at the driver
            except Exception as e:  # noqa: BLE001 — a bare exception here is the bug
                raise AssertionError(f"non-LexerError on {src!r}: {type(e).__name__}: {e}")
    finally:
        os.environ.pop("YEET_LEXER_BIN", None)


def test_fuzz_arbitrary_bytes_never_traceback():
    # Raw bytes 0x00..0xFF carried as surrogateescape chars — the shape the driver
    # hands the lexer for a non-UTF-8 source. Must not crash.
    os.environ["YEET_LEXER_BIN"] = _NO_BIN
    try:
        rng = random.Random(0xB17E5)
        for _ in range(4000):
            n = rng.randint(0, 16)
            raw = bytes(rng.randint(0, 255) for _ in range(n))
            src = raw.decode("utf-8", "surrogateescape")
            try:
                Lexer(src).tokenize()
            except (LexerError, RecursionError):
                pass
            except Exception as e:  # noqa: BLE001
                raise AssertionError(f"non-LexerError on bytes {raw!r}: {type(e).__name__}: {e}")
    finally:
        os.environ.pop("YEET_LEXER_BIN", None)


TESTS = [
    ("non-ASCII in code position is a LexerError (not a crash/accept)", test_nonascii_is_lexererror_not_crash),
    ("ASCII identifiers / floats / hex still lex", test_ascii_still_lexes),
    ("both backends byte-for-byte identical on non-ASCII", test_backends_byte_for_byte_identical_on_nonascii),
    ("fuzz: arbitrary code points never traceback", test_fuzz_arbitrary_codepoints_never_traceback),
    ("fuzz: arbitrary bytes never traceback", test_fuzz_arbitrary_bytes_never_traceback),
]


def main():
    for name, fn in TESTS:
        check(name, fn)
    return R.finish()


if __name__ == "__main__":
    raise SystemExit(main())
