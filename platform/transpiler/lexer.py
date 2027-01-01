"""
Yeet Language Lexer
Tokenizes .yeet source files into a stream of tokens.

This file exposes the same public contract it always has — ``TokenType``,
``Token``, ``LexerError`` and ``Lexer(source).tokenize()`` — but the scanning
*work* is now preferentially done by a compiled, Yeet-native lexer binary. If
that binary is present and runs cleanly, ``tokenize()`` reconstructs the token
stream from its output. If the binary is missing, crashes, or emits anything
unparseable, ``tokenize()`` transparently falls back to the in-process Python
engine that lives in this file (unchanged).

Either path produces byte-for-byte identical tokens; the golden-master harness
(tests/lexer) passes against both.

Which backend served a given call is announced on stderr (stdout is left clean
for the script chain) and recorded on the ``Lexer`` instance as ``self.backend``
(``"native"`` or ``"python"``).

The token *definitions* (keywords, single/multi-char operators, string escapes,
whitespace, comment markers) are declared in ``lexer_tokens.json`` and loaded at
construction time. This file holds the scanning *engine* plus the ``TokenType``
contract the parser consumes.
"""

import json
import os
import subprocess
import sys
import tempfile
from enum import Enum, auto
from dataclasses import dataclass
from functools import lru_cache
from pathlib import Path
from typing import List, Optional

# lexer.py is imported both as the package submodule (transpiler.lexer) and, by a
# couple of test harnesses, as a top-level module (`from lexer import …`), so the
# divergence helpers are imported either way. §1.2 audit signalling is opt-in.
try:
    from .native_divergence import _flag_native_divergence, _audit_signaling_enabled
except ImportError:  # pragma: no cover - bare-module import path
    from native_divergence import _flag_native_divergence, _audit_signaling_enabled


# ── ASCII character classification (adversarial handoff §2.1) ─────────────────
# Yeet identifiers and numbers are ASCII. The native lexer walks the source one
# byte at a time and classifies with C's std::isdigit / isalpha / isalnum on that
# byte (yeet_core.h:2008-2012), so a byte ≥ 0x80 is never a digit, letter or
# alnum there. Python's str.isdigit()/isalpha()/isalnum() are Unicode-aware, so
# they used to (a) crash on code points like '²' that are isdigit()-True but not
# int()-parseable, and (b) silently accept non-ASCII digits/identifiers the
# native backend rejects — a byte-for-byte divergence. These predicates restore
# ASCII-only classification, matching the native lexer: a stray non-ASCII char in
# code position becomes a clean "Unexpected character" LexerError on both paths.
# Each tolerates None (the EOF sentinel from peek()).
def _is_ascii_digit(ch: Optional[str]) -> bool:
    return ch is not None and "0" <= ch <= "9"


def _is_ascii_alpha(ch: Optional[str]) -> bool:
    return ch is not None and (("a" <= ch <= "z") or ("A" <= ch <= "Z"))


def _is_ascii_alnum(ch: Optional[str]) -> bool:
    return _is_ascii_digit(ch) or _is_ascii_alpha(ch)


def _unexpected_char_repr(ch: str) -> str:
    """The character to name in an "Unexpected character" error, chosen so the
    Python engine's message is byte-for-byte identical to the native lexer's.

    The native lexer walks bytes and reports the FIRST byte of the offending
    input (YeetLex.yeet: `const a = ch` with ch a single byte), which surfaces
    through the surrogateescape-decoded protocol as that byte's lone surrogate
    (e.g. '²' → '\\udcc2'). The Python engine holds the whole code point, so to
    agree it reports that same first UTF-8 byte for any non-ASCII character.
    ASCII characters (and raw bytes already carried as surrogates) are returned
    unchanged — they are a single byte and both engines name them identically.
    """
    if ch and ord(ch[0]) > 0x7F:
        first_byte = ch.encode("utf-8", "surrogateescape")[0]
        return chr(0xDC00 + first_byte)
    return ch


class TokenType(Enum):
    # Literals
    INTEGER = auto()
    FLOAT = auto()
    STRING = auto()
    FSTRING = auto()         # Interpolated string $"...{expr}..." (value: list of parts)
    TRUE = auto()
    FALSE = auto()
    NULL = auto()

    # Names. One kind: a class, a local, a constant and a selector are all an
    # IDENTIFIER. Whether a name is a type or a value is decided by looking it
    # up (resolve_names.py), never by how it is spelt — `Window window`, `ID`
    # and `int` are all just names. (Until a capitalised word was a
    # separate TYPE_NAME token, which made a coding convention a grammar rule.)
    IDENTIFIER = auto()

    # Keywords - declarations
    CLASS = auto()
    ENUM = auto()
    PROTOCOL = auto()
    EXTEND = auto()
    CONST = auto()
    READONLY = auto()   # B12: `readonly Type name;` — an instance property set once, in init
    COMPUTED = auto()
    PRIVATE = auto()
    PROTECTED = auto()
    WEAK = auto()
    UNCHECKED = auto()   # `unchecked { }` — wrapping Int arithmetic
    STRONG = auto()
    INIT = auto()
    SELF = auto()
    SUPER = auto()

    # Keywords - control flow
    IF = auto()
    ELSE = auto()
    MATCH = auto()
    GUARD = auto()
    TRY = auto()
    CATCH = auto()
    THROW = auto()
    RETURN = auto()
    BREAK = auto()
    CONTINUE = auto()

    # Keywords - iteration
    IN = auto()
    REPEAT = auto()
    UNTIL = auto()
    AS = auto()

    # Keywords - closures
    DO = auto()
    WITH = auto()

    # Keywords - modules
    IMPORT = auto()

    # Keywords - other
    VOID = auto()
    AND = auto()        # boolean and (&&)
    BOOL_OR = auto()    # boolean or  (||)

    # Method prefixes
    MINUS = auto()          # - (instance method prefix or subtraction)
    PLUS = auto()           # + (class method prefix or addition)
    PLUS_PLUS = auto()      # ++ (string concatenation)

    # Delimiters
    LBRACE = auto()         # {
    RBRACE = auto()         # }
    LBRACKET = auto()       # [
    RBRACKET = auto()       # ]
    LPAREN = auto()         # (
    RPAREN = auto()         # )
    LANGLE = auto()         # <
    RANGLE = auto()         # >
    HASH = auto()           # #  — typed-collection element separator (Array#Animal)

    # Punctuation
    DOT = auto()            # .
    COMMA = auto()          # ,
    COLON = auto()          # :
    SEMICOLON = auto()      # ;
    QUESTION = auto()       # ?
    QUESTION_DOT = auto()   # ?. — retired alias; still lexed as a tombstone so the parser rejects it with a clear "use .?" message
    QUESTION_QUESTION = auto()  # ?? (nil coalescing)
    UNDERSCORE = auto()     # _ (wildcard)

    # Operators
    STAR = auto()           # *
    SLASH = auto()           # /
    PERCENT = auto()         # % (modulo)
    EQUALS = auto()         # =
    EQUAL_EQUAL = auto()    # ==
    NOT_EQUAL = auto()      # !=
    GREATER_EQUAL = auto()  # >=
    LESS_EQUAL = auto()     # <=
    BANG = auto()            # !
    AMPERSAND = auto()       # &  (bitwise AND)
    PIPE = auto()            # |  (bitwise OR)
    CARET = auto()           # ^  (bitwise XOR)
    TILDE = auto()           # ~  (bitwise NOT)
    LSHIFT = auto()          # << (left shift)
    RSHIFT = auto()          # >> (right shift)
    AT = auto()              # @ (closure element binding marker)

    # Special
    EOF = auto()
    NEWLINE = auto()


# Path to the declarative token tables. Resolved relative to this file so the
# config is found regardless of the importing module's working directory.
LEXER_CONFIG_PATH = Path(__file__).resolve().parent / "yeet_lexer" / "lexer_tokens.json"


@lru_cache(maxsize=None)
def load_lexer_config(path: str = str(LEXER_CONFIG_PATH)) -> dict:
    """Load and validate the lexer token tables once, mapping the string
    token-type names in the JSON to ``TokenType`` enum members.

    Fails loudly if a name in the config has no matching ``TokenType`` member —
    a cheap correctness guard keeping the config and the enum in lockstep.
    """
    with open(path, "r", encoding="utf-8") as f:
        raw = json.load(f)

    def to_token_type(name: str, section: str) -> "TokenType":
        try:
            return TokenType[name]
        except KeyError:
            raise ValueError(
                f"{path}: token type {name!r} in section {section!r} "
                f"has no matching TokenType enum member"
            )

    keywords = {k: to_token_type(v, "keywords") for k, v in raw["keywords"].items()}
    single_char = {k: to_token_type(v, "single_char") for k, v in raw["single_char"].items()}
    multi_char = {k: to_token_type(v, "multi_char") for k, v in raw["multi_char"].items()}

    comments = raw["comments"]
    block = comments["block"]

    return {
        "keywords": keywords,
        "single_char": single_char,
        "multi_char": multi_char,
        # Longest pattern first, so e.g. '==' is tried before '=' (longest-match).
        "multi_char_order": tuple(sorted(multi_char, key=len, reverse=True)),
        "escapes": dict(raw["escapes"]),
        "whitespace": tuple(raw["whitespace"]),
        "comment_line": comments["line"],
        "comment_block_open": block[0],
        "comment_block_close": block[1],
    }


@dataclass
class Token:
    type: TokenType
    value: str
    line: int
    col: int

    def __repr__(self):
        return f"Token({self.type.name}, {self.value!r}, L{self.line}:{self.col})"


class InterpExpr(tuple):
    """One `{expr}` slot of an interpolated string.

    It *is* the 4-tuple ('expr', source, line, col) — same indexing, length and
    repr as the plain tuples used for 'lit' parts — so an FSTRING token's value
    serializes to the exact same text as before (the lexer goldens are frozen on
    that repr). The slot's already-lexed tokens ride alongside, out of band, in
    ``.tokens`` (a mutable list, filled by whichever lexer backend produced the
    FSTRING). The native parser is handed these tokens directly, so it never has
    to re-lex a slot — which is the whole reason interpolation used to fall back
    to the Python parser.
    """
    def __new__(cls, source, line, col, tokens):
        self = super().__new__(cls, ('expr', source, line, col))
        # Held on the instance, never as a tuple element, so repr/len/indexing
        # stay the plain-4-tuple contract every existing consumer relies on.
        self._tokens = tokens
        return self

    @property
    def tokens(self):
        return self._tokens


class _TriviaComment:
    """A comment the Lexer recovers only in trivia-collecting mode (yeet fmt /
    doc / Guru). The compiler never builds these — `collect_trivia` defaults
    False — so the compiler hot path and its frozen goldens are unaffected. The
    core lexer stays free of any fmt dependency: yeet_trivia wraps these into its
    public `Comment` type. `kind` is 'line' (`//…`) or 'block' (`/*…*/`)."""
    __slots__ = ('text', 'line', 'col', 'start', 'end', 'kind')

    def __init__(self, text, line, col, start, end, kind):
        self.text = text
        self.line = line
        self.col = col
        self.start = start
        self.end = end
        self.kind = kind


LAST_SOURCE = None   # see Lexer.__init__ (YEET_DOT_QUERY_REPORT)


class LexerError(Exception):
    def __init__(self, message: str, line: int, col: int):
        super().__init__(f"Lexer error at L{line}:{col}: {message}")
        self.raw_message = message
        self.line = line
        self.col = col


def _escape_byte_char(value: int, line: int, col: int) -> str:
    """The character a \\xNN or \\NNN escape denotes.

    an escape names a BYTE. Below 0x80 that is the ASCII character;
    0x80..0xFF used to become chr(value) — a Unicode code point (U+00FF for \\xFF)
    that codegen then wrote as its two-byte UTF-8 form, so "\\xFF" was 2 bytes long
    and binary protocol literals were wrong. Such a byte is now carried as the
    surrogateescape character U+DC80..U+DCFF (Python's own lossless convention for
    a raw byte in a str, and what the native lexer path already decodes with), and
    codegen emits it back as a single octal escape. An octal escape above \\377 is
    not a byte and is an error."""
    if value < 0x80:
        return chr(value)
    if value <= 0xFF:
        return chr(0xDC00 + value)
    raise LexerError(f"octal escape \\{value:o} is out of range (a byte is at most \\377)", line, col)


# ─────────────────────────────────────────────────────────────────────────────
# Native lexer binary integration
#
# The compiled Yeet lexer (built from yeet_lexer/lexer_app.yeet) reads a source
# file path as its first argument and writes a neutral, line-based protocol to
# stdout. One record per line, tab-separated, with the value/payload field
# escaped so it never contains a literal tab or newline:
#
#   T<TAB>TYPE<TAB>line<TAB>col<TAB>escapedValue      a token
#   E<TAB>CODE<TAB>line<TAB>col<TAB>escapedPayload     a lexer error (then stop)
#
# Escaping (reversible): backslash -> \\,  newline -> \n,  CR -> \r,  TAB -> \t
#
# The binary never formats the final error message or repr() — that stays here,
# so the frozen golden output is reproduced byte-for-byte regardless of backend.
# ─────────────────────────────────────────────────────────────────────────────

# Where to find the compiled binary: YEET_LEXER_BIN when set, else the active SDK's
# bin/lexer_app when it was built from this tree's yeet_lexer/ source (frontend_bins.py;
# yeet-platform commands spec). Nothing builds one beside this file any more.

# Bound the native-subprocess call so a hung or infinite-looping binary can't
# hang the whole compiler (adversarial handoff §1.1). TimeoutExpired is a
# subprocess.SubprocessError, so it folds into the existing "native unusable →
# fall back to Python" path in tokenize(). Override with YEET_NATIVE_TIMEOUT
# (seconds); 0 or a bad value disables the bound.
def _native_timeout() -> Optional[float]:
    raw = os.environ.get("YEET_NATIVE_TIMEOUT")
    if raw is None:
        return 120.0
    try:
        val = float(raw)
    except ValueError:
        return 120.0
    return val if val > 0 else None


def _native_binary_path() -> Optional[Path]:
    """Return the path to the native lexer binary if it exists, else None."""
    try:
        from . import frontend_bins
    except ImportError:
        import frontend_bins
    return frontend_bins.native_bin("lexer")


# Interpolated-string ($"...{expr}...") error messages. Both engines raise
# exactly these: the Python engine directly, the native one through the
# FSTRING_* codes below.
_MSG_FSTRING_UNTERMINATED = "Unterminated interpolated string"
_MSG_FSTRING_STRAY_CLOSE = "Unexpected '}' in interpolated string; use '}}' for a literal '}'"
_MSG_FSTRING_SLOT_QUOTE = ("Unexpected '\"' inside an interpolation slot — nested string literals "
                           "aren't supported yet, and a slot must be closed with '}' before the string ends")
_MSG_FSTRING_SLOT_EMPTY = "Empty interpolation slot '{}'"
_MSG_FSTRING_SLOT_UNTERMINATED = "Unterminated interpolation slot (missing '}')"

# Error codes emitted by the native binary -> the canonical raw message. For
# UNEXPECTED_CHAR the message embeds repr() of the offending character, so the
# payload field carries that character and the message is composed here.
_NATIVE_ERROR_MESSAGES = {
    "BLOCK_COMMENT": lambda payload: "Unterminated block comment",
    "STRING_ESCAPE_EOF": lambda payload: "Unterminated string escape",
    "STRING_UNTERMINATED": lambda payload: "Unterminated string",
    "STRING_ESCAPE_RANGE": lambda payload: f"octal escape \\{payload} is out of range (a byte is at most \\377)",
    "HEX_NO_DIGITS": lambda payload: "Invalid hex literal: no digits after 0x",
    "HEX_RANGE": lambda payload: "Hex integer literal out of range for a 64-bit Int",
    "OCT_NO_DIGITS": lambda payload: "Invalid octal literal: no digits after 0o",
    "BIN_NO_DIGITS": lambda payload: "Invalid binary literal: no digits after 0b",
    "DIGIT_SEP": lambda payload: "digit separator '_' must appear between digits",
    "OCT_RANGE": lambda payload: ("Octal integer literal out of range for Int "
        "(max 9223372036854775807); use a 0x bit pattern for the high bit"),
    "BIN_RANGE": lambda payload: ("Binary integer literal out of range for Int "
        "(max 9223372036854775807); use a 0x bit pattern for the high bit"),
    "STRING_HEX_NO_DIGITS": lambda payload: "'\\x' needs at least one hex digit (\\xNN)",
    "STRING_UNKNOWN_ESCAPE": lambda payload: (f"unknown escape sequence '\\{payload}' "
        "(valid: \\n \\t \\r \\\\ \\\" \\xNN \\NNN)"),
    "INT_RANGE": lambda payload: ("Integer literal out of range for Int "
        "(max 9223372036854775807); only -9223372036854775808 (INT64_MIN) is valid"),
    "UNEXPECTED_CHAR": lambda payload: f"Unexpected character: {payload!r}",
    "FSTRING_UNTERMINATED": lambda payload: _MSG_FSTRING_UNTERMINATED,
    "FSTRING_STRAY_CLOSE": lambda payload: _MSG_FSTRING_STRAY_CLOSE,
    "FSTRING_SLOT_QUOTE": lambda payload: _MSG_FSTRING_SLOT_QUOTE,
    "FSTRING_SLOT_EMPTY": lambda payload: _MSG_FSTRING_SLOT_EMPTY,
    "FSTRING_SLOT_UNTERMINATED": lambda payload: _MSG_FSTRING_SLOT_UNTERMINATED,
}


class _NativeProtocolError(Exception):
    """Raised internally when the binary's output cannot be parsed — triggers
    the Python fallback. Never escapes ``tokenize()``."""


def _unescape_field(s: str) -> str:
    """Reverse the binary's value/payload escaping."""
    out = []
    i = 0
    n = len(s)
    while i < n:
        c = s[i]
        if c == "\\" and i + 1 < n:
            nxt = s[i + 1]
            out.append({"\\": "\\", "n": "\n", "r": "\r", "t": "\t"}.get(nxt, nxt))
            i += 2
        else:
            out.append(c)
            i += 1
    return "".join(out)


_announced: set = set()


def _announce(message: str) -> None:
    """Tell the operator which backend served this call, on stderr — but only
    once per process. A multi-file build lexes many files; without this the same
    banner is echoed for every one of them."""
    if message in _announced:
        return
    _announced.add(message)
    print(f"[lexer] {message}", file=sys.stderr)


class Lexer:
    def __init__(self, source: str):
        # yeet migrate's dot-query rewrite (L2) locates a site in a source that is no file
        # (a test's string) by its line's text: keep the last source lexed while it runs.
        if os.environ.get("YEET_DOT_QUERY_REPORT"):
            global LAST_SOURCE
            LAST_SOURCE = source
        self.source = source
        self.pos = 0
        self.line = 1
        self.col = 1
        self.tokens: List[Token] = []
        # Trivia (comments) recovery — OFF by default, so the compiler and every
        # existing caller are byte-for-byte unaffected. Only fmt/doc/Guru set this
        # True (via the python backend) and then read `self.trivia`. See
        # yeet_trivia.py and the fmt implementation plan §2.
        self.collect_trivia: bool = False
        self.trivia: List[_TriviaComment] = []
        # Set by tokenize() to "native" or "python" so callers can verify which
        # path ran. None until tokenize() is called.
        self.backend: Optional[str] = None
        # Lazily-filled cache of source lines, used to normalise the native
        # lexer's byte columns to code-point columns (see
        # _byte_col_to_codepoint_col). None until first needed.
        self._source_lines_cache: Optional[List[str]] = None

        cfg = load_lexer_config()
        self.keywords = cfg["keywords"]
        self.single_char = cfg["single_char"]
        self.multi_char = cfg["multi_char"]
        self.multi_char_order = cfg["multi_char_order"]
        self.escapes = cfg["escapes"]
        self.whitespace = cfg["whitespace"]
        self.comment_line = cfg["comment_line"]
        self.comment_block_open = cfg["comment_block_open"]
        self.comment_block_close = cfg["comment_block_close"]

    # ── public entry point: prefer the native binary, fall back to Python ─────

    def tokenize(self) -> List[Token]:
        """Tokenize ``self.source``.

        Prefers the compiled native lexer when its binary is present. Falls back
        to the in-process Python engine if the binary is absent, or if it runs
        but crashes / produces output we cannot parse. The chosen backend is
        announced on stderr and stored on ``self.backend``.
        """
        binary = _native_binary_path()
        if binary is not None:
            try:
                tokens = self._tokenize_native(binary)
            except LexerError:
                # A genuine lexing error reported by the native binary — this is
                # a real result, not a binary failure. Surface it; the native
                # backend did its job.
                self.backend = "native"
                _announce(f"using native binary: {binary}")
                raise
            except (_NativeProtocolError, OSError, subprocess.SubprocessError) as e:
                _announce(f"native binary unusable ({e}); falling back to python lexer")
                # §1.2: a native binary that is present but malfunctions (crash,
                # timeout, unparseable output) is otherwise only an stderr note.
                # Under the opt-in audit flag, record it so CI exits non-zero.
                if _audit_signaling_enabled():
                    _flag_native_divergence(f"lexer native fallback: {e}")
                self.backend = "python"
                return self._tokenize_python()
            else:
                self.backend = "native"
                _announce(f"using native binary: {binary}")
                self.tokens = tokens
                return tokens

        # no notice when there is simply no native lexer
        # to use. An install without one (the distributed zip, a fresh checkout before
        # `build-platform`) printed "[lexer] native binary not found; using python lexer"
        # on every build — nothing is wrong and the tokens are the same. The parser has
        # always been silent in the same situation. A native binary that IS present and
        # cannot be used is still reported, above.
        self.backend = "python"
        return self._tokenize_python()

    def _byte_col_to_codepoint_col(self, line_no: int, byte_col: int) -> int:
        """Map a 1-based UTF-8 *byte* column to a 1-based *code-point* column.

        The native lexer (Cursor.yeet) walks the source one byte at a time, so
        the columns it reports are byte offsets. The Python engine and the caret
        renderer (yeetc._source_snippet) both count code points. On a line that
        has a multi-byte character (✓, —, →, …) before the token, these disagree
        and error carets land past the real position. Normalising here keeps both
        lexer backends — and every column downstream, including native-parser
        errors, which are reconstructed from these very tokens — on one
        code-point basis. Pure-ASCII lines (the overwhelming majority) are a
        no-op fast path.
        """
        if self._source_lines_cache is None:
            self._source_lines_cache = self.source.split("\n")
        lines = self._source_lines_cache
        if not (1 <= line_no <= len(lines)):
            return byte_col
        line = lines[line_no - 1]
        if line.isascii():
            return byte_col
        n = byte_col - 1
        if n <= 0:
            return byte_col
        raw = line.encode("utf-8", "surrogateescape")
        if n >= len(raw):
            return len(line) + 1
        return len(raw[:n].decode("utf-8", "surrogateescape")) + 1

    def _tokenize_native(self, binary: Path) -> List[Token]:
        """Run the native binary over ``self.source`` and reconstruct tokens.

        Raises ``LexerError`` if the binary reports a lexing error,
        ``_NativeProtocolError`` if its output is malformed (caller falls back).
        """
        tmp_path = None
        try:
            fd, tmp_path = tempfile.mkstemp(suffix=".yeet", prefix="yeetlex_")
            with os.fdopen(fd, "w", encoding="utf-8", errors="surrogateescape") as fh:
                fh.write(self.source)

            proc = subprocess.run(
                [str(binary), tmp_path, str(LEXER_CONFIG_PATH)],
                capture_output=True,
                timeout=_native_timeout(),
            )
        finally:
            if tmp_path is not None:
                try:
                    os.unlink(tmp_path)
                except OSError:
                    pass

        if proc.returncode != 0:
            raise _NativeProtocolError(f"exit code {proc.returncode}")

        # Decode losslessly; surrogateescape lets arbitrary bytes round-trip.
        stdout = proc.stdout.decode("utf-8", "surrogateescape")
        tokens: List[Token] = []
        # The slot-token list of the FSTRING 'expr' part currently being filled.
        # A `Q` record appends to it; an `X` record closes it. None between parts.
        cur_slot_tokens: Optional[List[Token]] = None

        for raw_line in stdout.split("\n"):
            if raw_line == "":
                continue
            parts = raw_line.split("\t")
            tag = parts[0]

            if tag == "T":
                cur_slot_tokens = None
                if len(parts) < 4:
                    raise _NativeProtocolError(f"short token record: {raw_line!r}")
                type_name, line_s, col_s = parts[1], parts[2], parts[3]
                value = _unescape_field(parts[4]) if len(parts) >= 5 else ""
                try:
                    ttype = TokenType[type_name]
                    line = int(line_s)
                    col = int(col_s)
                except (KeyError, ValueError) as e:
                    raise _NativeProtocolError(f"bad token record {raw_line!r}: {e}")
                col = self._byte_col_to_codepoint_col(line, col)
                if ttype is TokenType.FSTRING:
                    # Its parts arrive as the P records that follow.
                    value = []
                tokens.append(Token(ttype, value, line, col))

            elif tag == "P":
                # One part of the FSTRING token just before it:
                #   P<TAB>lit<TAB>0<TAB>0<TAB>text
                #   P<TAB>expr<TAB>line<TAB>col<TAB>source
                # An 'expr' part is followed by the slot's own tokens, each a
                #   Q<TAB>TYPE<TAB>line<TAB>col<TAB>value
                # record, and closed by a bare `X` — so the slot arrives already
                # lexed and the parser never re-lexes it.
                if len(parts) < 5:
                    raise _NativeProtocolError(f"short part record: {raw_line!r}")
                if not tokens or tokens[-1].type is not TokenType.FSTRING:
                    raise _NativeProtocolError(f"part record without an FSTRING token: {raw_line!r}")
                kind = parts[1]
                text = _unescape_field(parts[4])
                if kind == "lit":
                    tokens[-1].value.append(('lit', text))
                    cur_slot_tokens = None
                elif kind == "expr":
                    try:
                        line = int(parts[2])
                        col = int(parts[3])
                    except ValueError as e:
                        raise _NativeProtocolError(f"bad part record {raw_line!r}: {e}")
                    col = self._byte_col_to_codepoint_col(line, col)
                    # The slot's tokens arrive as the Q records that follow, up to
                    # an X record. Start with an empty (mutable) list the native
                    # lexer fills; the Python fallback in _build_interpolation
                    # re-lexes from the source if a stale binary emits no Q records.
                    cur_slot_tokens = []
                    tokens[-1].value.append(InterpExpr(text, line, col, cur_slot_tokens))
                else:
                    raise _NativeProtocolError(f"unknown part kind {kind!r}")

            elif tag == "Q":
                # One token of the current FSTRING 'expr' slot:
                #   Q<TAB>TYPE<TAB>line<TAB>col<TAB>value
                # Slots are ASCII-only and lexed standalone, so the columns are
                # slot-relative and need no byte->code-point remap.
                if len(parts) < 4:
                    raise _NativeProtocolError(f"short slot-token record: {raw_line!r}")
                if cur_slot_tokens is None:
                    raise _NativeProtocolError(f"slot-token record outside an expr part: {raw_line!r}")
                stype_name, sline_s, scol_s = parts[1], parts[2], parts[3]
                svalue = _unescape_field(parts[4]) if len(parts) >= 5 else ""
                try:
                    sttype = TokenType[stype_name]
                    sline = int(sline_s)
                    scol = int(scol_s)
                except (KeyError, ValueError) as e:
                    raise _NativeProtocolError(f"bad slot-token record {raw_line!r}: {e}")
                cur_slot_tokens.append(Token(sttype, svalue, sline, scol))

            elif tag == "X":
                # End of the current expr part's slot tokens.
                cur_slot_tokens = None

            elif tag == "E":
                if len(parts) < 4:
                    raise _NativeProtocolError(f"short error record: {raw_line!r}")
                code, line_s, col_s = parts[1], parts[2], parts[3]
                payload = _unescape_field(parts[4]) if len(parts) >= 5 else ""
                make_msg = _NATIVE_ERROR_MESSAGES.get(code)
                if make_msg is None:
                    raise _NativeProtocolError(f"unknown error code {code!r}")
                try:
                    line = int(line_s)
                    col = int(col_s)
                except ValueError as e:
                    raise _NativeProtocolError(f"bad error record {raw_line!r}: {e}")
                col = self._byte_col_to_codepoint_col(line, col)
                raise LexerError(make_msg(payload), line, col)

            else:
                raise _NativeProtocolError(f"unknown record tag {tag!r}")

        if not tokens or tokens[-1].type is not TokenType.EOF:
            raise _NativeProtocolError("token stream did not end with EOF")

        return tokens

    # ── cursor primitives (Python engine / fallback) ─────────────────────────

    def peek(self, offset=0) -> Optional[str]:
        idx = self.pos + offset
        if idx < len(self.source):
            return self.source[idx]
        return None

    def _matches_at(self, s: str) -> bool:
        """True if the literal ``s`` appears in the source at the current pos."""
        return self.source[self.pos:self.pos + len(s)] == s

    def advance(self) -> str:
        ch = self.source[self.pos]
        self.pos += 1
        if ch == '\n':
            self.line += 1
            self.col = 1
        else:
            self.col += 1
        return ch

    def advance_n(self, n: int):
        for _ in range(n):
            self.advance()

    def match(self, expected: str) -> bool:
        if self.pos < len(self.source) and self.source[self.pos] == expected:
            self.advance()
            return True
        return False

    def add_token(self, token_type: TokenType, value: str, line: int, col: int):
        self.tokens.append(Token(token_type, value, line, col))

    def skip_whitespace(self):
        while self.pos < len(self.source) and self.source[self.pos] in self.whitespace:
            self.advance()

    def skip_line_comment(self):
        while self.pos < len(self.source) and self.source[self.pos] != '\n':
            self.advance()

    def skip_block_comment(self):
        open_marker = self.comment_block_open
        close_marker = self.comment_block_close
        depth = 1
        while self.pos < len(self.source) and depth > 0:
            if self._matches_at(open_marker):
                depth += 1
                self.advance_n(len(open_marker))
            elif self._matches_at(close_marker):
                depth -= 1
                self.advance_n(len(close_marker))
            else:
                self.advance()
        if depth != 0:
            raise LexerError("Unterminated block comment", self.line, self.col)

    def read_string(self) -> str:
        start_line = self.line
        start_col = self.col
        result = []
        while self.pos < len(self.source):
            ch = self.advance()
            if ch == '"':
                return ''.join(result)
            elif ch == '\\':
                if self.pos >= len(self.source):
                    raise LexerError("Unterminated string escape", self.line, self.col)
                esc = self.advance()
                if esc in self.escapes:
                    result.append(self.escapes[esc])
                elif esc == 'x':
                    # Hex escape \xNN
                    hex_chars = ''
                    for _ in range(2):
                        if self.pos < len(self.source) and self.source[self.pos] in '0123456789abcdefABCDEF':
                            hex_chars += self.advance()
                    if hex_chars:
                        result.append(_escape_byte_char(int(hex_chars, 16), self.line, self.col))
                    else:
                        raise LexerError("'\\x' needs at least one hex digit (\\xNN)", self.line, self.col)
                elif esc in '01234567':
                    # Octal escape \NNN (up to 3 digits)
                    oct_chars = esc
                    for _ in range(2):
                        if self.pos < len(self.source) and self.source[self.pos] in '01234567':
                            oct_chars += self.advance()
                    result.append(_escape_byte_char(int(oct_chars, 8), self.line, self.col))
                else:
                    # an undefined escape was kept literally
                    # (\q -> \q), silently. The escape set is closed, so it is an error.
                    raise LexerError(
                        f"unknown escape sequence '\\{esc}' "
                        f"(valid: \\n \\t \\r \\\\ \\\" \\xNN \\NNN)",
                        self.line, self.col)
            else:
                result.append(ch)
        raise LexerError("Unterminated string", start_line, start_col)

    def _process_escape(self) -> str:
        """Consume one escape sequence (backslash already consumed) and return
        the resulting character(s). Mirrors read_string's escape handling."""
        if self.pos >= len(self.source):
            raise LexerError("Unterminated string escape", self.line, self.col)
        esc = self.advance()
        if esc in self.escapes:
            return self.escapes[esc]
        elif esc == 'x':
            hex_chars = ''
            for _ in range(2):
                if self.pos < len(self.source) and self.source[self.pos] in '0123456789abcdefABCDEF':
                    hex_chars += self.advance()
            if not hex_chars:
                raise LexerError("'\\x' needs at least one hex digit (\\xNN)", self.line, self.col)
            return _escape_byte_char(int(hex_chars, 16), self.line, self.col)
        elif esc in '01234567':
            oct_chars = esc
            for _ in range(2):
                if self.pos < len(self.source) and self.source[self.pos] in '01234567':
                    oct_chars += self.advance()
            return _escape_byte_char(int(oct_chars, 8), self.line, self.col)
        else:
            raise LexerError(
                f"unknown escape sequence '\\{esc}' "
                f"(valid: \\n \\t \\r \\\\ \\\" \\xNN \\NNN)",
                self.line, self.col)

    def read_interpolated_string(self, start_line, start_col):
        """Lex the body of a $"..." string (opening quote already consumed).

        Returns an ordered list of parts: ('lit', text) for a literal chunk and
        ('expr', source, line, col) for a {slot}. '{{' and '}}' are literal
        braces; a lone '{' opens a slot and the matching '}' closes it. Nested
        string literals inside a slot are not supported in v1 (clear error)."""
        parts = []
        lit = []

        def flush_lit():
            if lit:
                parts.append(('lit', ''.join(lit)))
                lit.clear()

        while self.pos < len(self.source):
            ch = self.peek()
            if ch == '"':
                self.advance()
                flush_lit()
                return parts
            if ch == '\\':
                self.advance()
                lit.append(self._process_escape())
                continue
            if ch == '{':
                if self.peek(1) == '{':          # {{ -> literal {
                    self.advance(); self.advance()
                    lit.append('{')
                    continue
                self.advance()                    # consume '{'
                flush_lit()
                slot_line, slot_col = self.line, self.col
                slot = self._read_interp_slot(slot_line, slot_col)
                # Lex the slot once, here, so the parser (native or Python) is
                # handed real tokens and never has to re-lex. A slot is ASCII-only
                # by construction (identifiers are ASCII; nested string literals
                # are rejected), lexed standalone so its tokens carry slot-relative
                # positions (line 1) — exactly what the frozen goldens pin. A
                # malformed slot is left untokenized so _build_interpolation raises
                # the same parse-time error as before, rather than a lex error here.
                try:
                    slot_tokens = Lexer(slot)._tokenize_python()
                except LexerError:
                    slot_tokens = None
                parts.append(InterpExpr(slot, slot_line, slot_col, slot_tokens))
                continue
            if ch == '}':
                if self.peek(1) == '}':          # }} -> literal }
                    self.advance(); self.advance()
                    lit.append('}')
                    continue
                raise LexerError(_MSG_FSTRING_STRAY_CLOSE, self.line, self.col)
            self.advance()
            lit.append(ch)
        raise LexerError(_MSG_FSTRING_UNTERMINATED, start_line, start_col)

    def _read_interp_slot(self, start_line, start_col) -> str:
        """Capture the raw source of one {slot} expression (opening brace already
        consumed) up to its matching '}'. Tracks brace depth and captures nested
        string literals verbatim.

        ADV-§2 Low: a slot may now contain a string literal (e.g.
        `{[s contains:"x"]}` or `{v ?? "none"}`). A quote opens a nested string
        that is consumed whole — honoring backslash escapes — so quotes and any
        braces inside it neither close the slot nor skew the brace depth. The slot
        source is re-lexed standalone afterwards, which tokenizes the nested string
        correctly. An unterminated nested string is still an error."""
        depth = 1
        src = []
        while self.pos < len(self.source):
            ch = self.peek()
            if ch == '"':
                src.append(self.advance())                 # opening quote
                closed = False
                while self.pos < len(self.source):
                    c = self.peek()
                    if c == '\n':
                        break                              # strings don't span lines
                    if c == '\\':
                        src.append(self.advance())         # backslash
                        if self.pos < len(self.source):
                            src.append(self.advance())     # the escaped char
                        continue
                    src.append(self.advance())
                    if c == '"':
                        closed = True
                        break
                if not closed:
                    raise LexerError(_MSG_FSTRING_SLOT_UNTERMINATED, start_line, start_col)
                continue
            if ch == '{':
                depth += 1
                src.append(self.advance())
                continue
            if ch == '}':
                depth -= 1
                if depth == 0:
                    self.advance()                # consume closing '}'
                    s = ''.join(src).strip()
                    if not s:
                        raise LexerError(_MSG_FSTRING_SLOT_EMPTY, start_line, start_col)
                    return s
                src.append(self.advance())
                continue
            src.append(self.advance())
        raise LexerError(_MSG_FSTRING_SLOT_UNTERMINATED, start_line, start_col)

    def _read_digit_run(self, charset: str, prefix: str, start_col: int) -> str:
        """Read a run of `charset` digits for a 0x/0o/0b literal, allowing a single
        '_' between digits. Rejects no digits, and a leading / trailing / doubled '_'."""
        out = []
        while self.pos < len(self.source):
            ch = self.peek()
            if ch and ch in charset:
                out.append(self.advance())
            elif ch == '_':
                if out and out[-1] in charset and self.peek(1) and self.peek(1) in charset:
                    self.advance()
                else:
                    raise LexerError("digit separator '_' must appear between digits",
                                     self.line, self.col)
            else:
                break
        if not out:
            raise LexerError(f"Invalid {('hex' if prefix[1] in 'xX' else 'octal' if prefix[1] in 'oO' else 'binary')} "
                             f"literal: no digits after {prefix}", self.line, start_col)
        return ''.join(out)

    def read_number(self, first_char: str) -> Token:
        start_col = self.col - 1  # already advanced past first char

        # Hex / octal / binary literal: 0x.. 0o.. 0b.. (and uppercase). Each is a
        # 64-bit two's-complement BIT PATTERN, like hex (so the full 64-bit range is
        # allowed); a '_' may separate digits. (: octal and
        # binary used to lex as 0 followed by an identifier — 0o17 -> 0, o17.)
        if first_char == '0' and self.peek() in ('x', 'X', 'o', 'O', 'b', 'B'):
            kind = self.advance().lower()                        # x / o / b
            base, charset, word = ({'x': (16, '0123456789abcdefABCDEF', 'hex'),
                                    'o': (8,  '01234567',               'octal'),
                                    'b': (2,  '01',                     'binary')})[kind]
            digits = self._read_digit_run(charset, f"0{kind}", start_col)
            val = int(digits, base)
            if kind == 'x':
                # Hex is a 64-bit bit pattern (0xFFFFFFFFFFFFFFFF is -1), as documented:
                # the high bit is the sign, so carry the SIGNED two's-complement value
                # (N-6 — it used to be the unsigned decimal, which
                # the parser then read as 0 or an out-of-range bignum).
                if val > 0xFFFFFFFFFFFFFFFF:
                    raise LexerError("Hex integer literal out of range for a 64-bit Int",
                                     self.line, start_col)
                if val >= 0x8000000000000000:
                    val -= 0x10000000000000000
                return Token(TokenType.INTEGER, str(val), self.line, start_col)
            else:
                # Octal / binary are NUMBERS in [0, 2^63-1] (0o755, bit flags); use 0x for a
                # full-width bit pattern.
                if val > 9223372036854775807:
                    raise LexerError(
                        f"{word.capitalize()} integer literal out of range for Int "
                        f"(max 9223372036854775807); use a 0x bit pattern for the high bit",
                        self.line, start_col)
            return Token(TokenType.INTEGER, str(val), self.line, start_col)

        result = [first_char]
        is_float = False

        while self.pos < len(self.source):
            ch = self.peek()
            if _is_ascii_digit(ch):
                result.append(self.advance())
            elif ch == '_':
                # A digit separator is allowed only between two digits (1_000); a
                # leading, trailing or doubled '_' in a number is an error, not a
                # silent split into a number and an identifier.
                if result and _is_ascii_digit(result[-1]) and _is_ascii_digit(self.peek(1)):
                    self.advance()                              # consume '_', drop it
                else:
                    raise LexerError("digit separator '_' must appear between digits",
                                     self.line, self.col)
            elif ch == '.' and not is_float:
                # Check if next char is digit (not a method call like 3.toString)
                if _is_ascii_digit(self.peek(1)):
                    is_float = True
                    result.append(self.advance())
                else:
                    break
            else:
                break

        # ADV-§2 Low: scientific-notation exponent (1e9, 1.5e-3, 2E+10). Only
        # consumed when well-formed — 'e'/'E', an optional sign, then at least one
        # digit — so a method call like `1.toE` or an identifier boundary is left
        # alone. A bare integer mantissa with an exponent (1e9) becomes a Float.
        ch = self.peek()
        if ch in ('e', 'E'):
            sign_len = 1 if self.peek(1) in ('+', '-') else 0
            after = self.peek(1 + sign_len)
            if _is_ascii_digit(after):
                is_float = True
                result.append(self.advance())        # 'e'/'E'
                if sign_len:
                    result.append(self.advance())    # '+' or '-'
                while _is_ascii_digit(self.peek()):
                    result.append(self.advance())

        value = ''.join(result)
        if is_float:
            return Token(TokenType.FLOAT, value.replace("_", ""), self.line, start_col)
        else:
            # ADV-§2 Med / : a decimal integer literal that
            # overflows int64 used to wrap silently (99999999999999999999999 ->
            # garbage; 9223372036854775808 -> INT64_MIN). Reject anything above
            # 2^63. Exactly 2^63 (9223372036854775808) has no positive int64 value
            # and is accepted ONLY as the operand of a unary minus, where
            # -9223372036854775808 denotes INT64_MIN. (Hex literals are handled
            # above and may still use the full 64-bit pattern.)
            iv = int(value.replace("_", ""))
            if iv > 9223372036854775808 or (
                    iv == 9223372036854775808 and not self._prev_is_unary_minus()):
                raise LexerError(
                    "Integer literal out of range for Int (max 9223372036854775807); "
                    "only -9223372036854775808 (INT64_MIN) is valid",
                    self.line, start_col)
            return Token(TokenType.INTEGER, value.replace("_", ""), self.line, start_col)

    # Tokens after which a '-' is subtraction (binary), not a unary sign. Used to
    # tell `-9223372036854775808` (INT64_MIN, legal) from a bare 2^63 literal.
    _VALUE_END_TOKENS = frozenset({
        TokenType.INTEGER, TokenType.FLOAT, TokenType.STRING, TokenType.FSTRING,
        TokenType.IDENTIFIER, TokenType.SELF, TokenType.SUPER,
        TokenType.TRUE, TokenType.FALSE, TokenType.NULL,
        TokenType.RPAREN, TokenType.RBRACKET, TokenType.RBRACE,
    })

    def _prev_is_unary_minus(self) -> bool:
        # True when the just-emitted token is a MINUS that is unary: it begins the
        # input or follows a non-value token (so a following 2^63 is INT64_MIN).
        if not self.tokens or self.tokens[-1].type != TokenType.MINUS:
            return False
        prev = self.tokens[-2] if len(self.tokens) >= 2 else None
        return prev is None or prev.type not in self._VALUE_END_TOKENS

    def read_identifier(self, first_char: str) -> Token:
        start_col = self.col - 1
        result = [first_char]

        while self.pos < len(self.source):
            ch = self.peek()
            if _is_ascii_alnum(ch) or ch == '_':
                result.append(self.advance())
            else:
                break

        value = ''.join(result)

        # ADV-§2 Low (reverted): reserving the `_yeet` prefix was proposed to avoid
        # collisions with generated C++ names (`_yeet_frame`, `_YeetFrameGuard`), but
        # the codebase legitimately uses many `_yeet_*` identifiers (`_yeetc`,
        # `_yeet_rc`, `_yeet_dropdown`, …) that do NOT collide with the specific
        # generated names. A blanket reservation breaks that real code, so it is not
        # applied. (The narrow collision set is the handful of exact generated names.)

        # Check for keywords
        if value in self.keywords:
            return Token(self.keywords[value], value, self.line, start_col)

        # Check for underscore wildcard
        if value == '_':
            return Token(TokenType.UNDERSCORE, value, self.line, start_col)

        return Token(TokenType.IDENTIFIER, value, self.line, start_col)

    def _tokenize_python(self) -> List[Token]:
        # Reset scan state so this engine is correct whether called fresh or as
        # a fallback after a native attempt.
        self.pos = 0
        self.line = 1
        self.col = 1
        self.tokens = []

        while self.pos < len(self.source):
            self.skip_whitespace()

            if self.pos >= len(self.source):
                break

            ch = self.peek()
            line = self.line
            col = self.col

            # Newlines
            if ch == '\n':
                self.advance()
                self.add_token(TokenType.NEWLINE, '\\n', line, col)
                continue

            # Comments
            if self._matches_at(self.comment_line):
                c_line, c_col, c_start = line, col, self.pos
                self.advance_n(len(self.comment_line))
                self.skip_line_comment()
                if self.collect_trivia:
                    self.trivia.append(_TriviaComment(
                        self.source[c_start:self.pos], c_line, c_col, c_start, self.pos, 'line'))
                continue
            if self._matches_at(self.comment_block_open):
                c_line, c_col, c_start = line, col, self.pos
                self.advance_n(len(self.comment_block_open))
                self.skip_block_comment()
                if self.collect_trivia:
                    self.trivia.append(_TriviaComment(
                        self.source[c_start:self.pos], c_line, c_col, c_start, self.pos, 'block'))
                continue

            # Interpolated strings:  $"...{expr}..."
            if ch == '$' and self.peek(1) == '"':
                self.advance()   # consume '$'
                self.advance()   # consume opening '"'
                parts = self.read_interpolated_string(line, col)
                self.add_token(TokenType.FSTRING, parts, line, col)
                continue

            # Strings
            if ch == '"':
                self.advance()
                value = self.read_string()
                self.add_token(TokenType.STRING, value, line, col)
                continue

            # Numbers
            if _is_ascii_digit(ch):
                self.advance()
                tok = self.read_number(ch)
                self.tokens.append(tok)
                continue

            # Identifiers and keywords
            if _is_ascii_alpha(ch) or ch == '_':
                self.advance()
                tok = self.read_identifier(ch)
                self.tokens.append(tok)
                continue

            # Multi-character tokens, longest pattern first (so '==' beats '=').
            matched = False
            for pattern in self.multi_char_order:
                if self._matches_at(pattern):
                    self.advance_n(len(pattern))
                    self.add_token(self.multi_char[pattern], pattern, line, col)
                    matched = True
                    break
            if matched:
                continue

            # Single-character tokens
            self.advance()
            if ch in self.single_char:
                self.add_token(self.single_char[ch], ch, line, col)
            else:
                raise LexerError(f"Unexpected character: {_unexpected_char_repr(ch)!r}", line, col)

        self.add_token(TokenType.EOF, '', self.line, self.col)
        return self.tokens
