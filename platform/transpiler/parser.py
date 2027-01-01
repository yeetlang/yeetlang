"""
Yeet Language Parser
Converts token stream into an AST.

Design notes (adversarial handoff):
  * §3.3 — fail-fast, single-error. The parser raises ParseError on the first
    unexpected token; there is no error recovery, so a file with several syntax
    errors reports only the first. This is deliberate for a transpiler and it
    eliminates the "recovery loop that fails to advance → infinite loop" bug
    class entirely. Forward progress is guaranteed: every top-level and list
    loop either consumes a token or raises.
  * §3.1 — the deep-nesting guard (raise the recursion limit on Python 3.11+,
    catch RecursionError → clean "input is nested too deeply") lives in the
    *driver* (yeetc.py). A caller that invokes Parser(tokens).parse() directly
    (tests, tooling) gets no such translation and may see a raw RecursionError on
    pathological input — which is still a clean failure, never a hang or segfault
    (see tests/test_parser_native_reconstruct.py).
"""

import os
import sys
import json
import subprocess
import tempfile
import dataclasses
from pathlib import Path
from typing import List, Optional, Tuple
from .lexer import Token, TokenType, LexerError
from .ast_nodes import *
from . import ast_nodes as _ast_nodes
from .native_divergence import _flag_native_divergence, _audit_signaling_enabled
from . import resolve_names as _resolve_names


TOKEN_ECHO_CAP = 40


def echo_token(text) -> str:
    """A token's text as a message quotes it: at most TOKEN_ECHO_CAP characters,
    so a diagnostic never echoes unbounded input (a megabyte string literal, a
    fuzzed identifier). C2 security gate,."""
    s = text if isinstance(text, str) else str(text)
    return s if len(s) <= TOKEN_ECHO_CAP else s[:TOKEN_ECHO_CAP] + "…"


class ParseError(Exception):
    def __init__(self, message: str, token: Token = None):
        self.raw_message = message
        self.token = token
        if token:
            super().__init__(f"Parse error at L{token.line}:{token.col}: {message} "
                             f"(got {token.type.name} '{echo_token(token.value)}')")
        else:
            super().__init__(f"Parse error: {message}")


# ── Native parser backend (platform modules design v0.1 §8.1 / P8) ───────────
# A compiled Yeet parser (yeet_parser/parser_app) parses the token stream and
# writes a JSON AST, which we reconstruct into ast_nodes objects — the parser
# mirror of lexer.py's native path. It is preferred when its binary is present
# (YEET_PARSER_BIN, else the active SDK's bin/parser_app when it was built from this tree's
# yeet_parser/ source — frontend_bins.py), with a Python
# fallback when the binary is absent, crashes, or emits output we can't use.
# Interpolated strings ($"…") re-lex each {slot}, which a token-stream parser
# has no lexer for, so a file whose tokens include an FSTRING is parsed in
# Python directly.
_parser_announced: set = set()


# Bound the native-subprocess call so a hung or infinite-looping binary can't
# hang the whole compiler (adversarial handoff §1.1). Unlike the lexer/ownership
# dispatchers, _parse_native's caller only catches _NativeParserError, so the
# TimeoutExpired is converted to one there. Override with YEET_NATIVE_TIMEOUT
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


# The token/AST contract this module speaks with the native parser; the binary
# answers `:abi` with the one it was built for (yeet_parser/src/App.yeet).
#   2: one name token (IDENTIFIER — no TYPE_NAME), bare names are NameExpr.
#   3: a closure's body must be a block and a closure must have one (L1);
#                   `??` chains, right-associative (D1); a prefix operator may follow
#                   unary minus (D2). A binary built for 2 accepts `do:5` and refuses
#                   `a ?? b ?? c`, so it must not be used.
PARSER_ABI = "yeet-parser-abi 3"
_parser_abi_checked: dict = {}


def _native_parser_is_current(binary) -> bool:
    """Does this binary speak PARSER_ABI? It is built separately from this file, so
    one left over from before a grammar change may still sit where it is looked
    for; its parse errors must not be reported as the program's. Asked once per
    binary per process. (A binary older than `:abi` fails the question, which is
    the right answer.)"""
    try:
        st = os.stat(binary)
        key = (str(binary), st.st_mtime_ns, st.st_size)
    except OSError:
        return False
    if key not in _parser_abi_checked:
        try:
            proc = subprocess.run([str(binary), ":abi"], capture_output=True, timeout=20)
            ok = proc.returncode == 0 and proc.stdout.decode("utf-8", "replace").strip() == PARSER_ABI
        except (OSError, subprocess.SubprocessError):
            ok = False
        _parser_abi_checked[key] = ok
        if not ok:
            _announce_parser(f"native binary {binary} was built for an older grammar; using python "
                             f"parser until it is rebuilt (yeet-platform build tools, then install)")
    return _parser_abi_checked[key]


def _native_parser_path():
    try:
        from . import frontend_bins
    except ImportError:
        import frontend_bins
    cand = frontend_bins.native_bin("parser")
    if cand is not None and _native_parser_is_current(cand):
        return cand
    return None


def _announce_parser(msg: str) -> None:
    if msg in _parser_announced:
        return
    _parser_announced.add(msg)
    print(f"[parser] {msg}", file=sys.stderr)


class _NativeParserError(Exception):
    """The native binary's output couldn't be used — triggers the Python fallback."""


# `include` left the language in imports v0.14 (M5): a file joins a namespace
# by its folder under src/, and every cross-file name is `import`ed. The word
# is an ordinary identifier now; at the top level it gets a targeted error for
# one release so the old form is explained rather than mis-parsed.
INCLUDE_WORD = "include"
INCLUDE_REMOVED = ("`include` was removed in v0.14; files join a module by folder — "
                   "use `import` (run `yeet migrate` to rewrite this project)")
# every class is homed on the lane that created it and
# every cross-lane call to it is marshalled; the keyword that used to opt a class in is gone.
SERIALIZED_REMOVED = ("`serialized` is no longer a keyword: every class is homed on the lane that created it "
                      "and calls from other lanes are marshalled to it (Homelane D17) — write `class X`")


def _escape_tok(v: str) -> str:
    return (v.replace("\\", "\\\\").replace("\n", "\\n")
             .replace("\r", "\\r").replace("\t", "\\t"))


def _tokens_to_stream(tokens) -> str:
    """Serialise tokens to the record form Tokens.yeet reads.

    Most tokens are one flat line:  TYPE<TAB>line<TAB>col<TAB>escapedValue

    An FSTRING carries structure a single line can't hold, so it expands into a
    small record group the native parser reassembles — crucially including each
    {slot}'s already-lexed tokens, so the native parser never has to re-lex:
        FSTRING<TAB>line<TAB>col<TAB>
        FLIT<TAB>0<TAB>0<TAB>escapedText          a literal chunk
        FEXPR<TAB>line<TAB>col<TAB>escapedSource   a {slot}; opens it
          <the slot's own tokens, each a flat line, ending in EOF>
        FEND<TAB>0<TAB>0<TAB>                      closes the slot
        ... further FLIT / FEXPR groups ...
        FDONE<TAB>0<TAB>0<TAB>                     closes the FSTRING
    """
    out = []
    for t in tokens:
        if t.type is TokenType.FSTRING:
            out.append(f"FSTRING\t{t.line}\t{t.col}\t")
            for part in t.value:
                if part[0] == 'lit':
                    out.append(f"FLIT\t0\t0\t{_escape_tok(part[1])}")
                else:  # ('expr', source, line, col) — an InterpExpr carrying .tokens
                    out.append(f"FEXPR\t{part[2]}\t{part[3]}\t{_escape_tok(part[1])}")
                    slot_tokens = getattr(part, 'tokens', None)
                    if not slot_tokens:
                        # A stale lexer that attached no tokens: lex the slot here
                        # so the native parser still receives a complete slot
                        # stream (ending in EOF). The normal path already carries
                        # the lexer's tokens, so this never runs once both halves
                        # are rebuilt.
                        from .lexer import Lexer
                        slot_tokens = Lexer(part[1]).tokenize()
                    for st in slot_tokens:
                        if not isinstance(st.value, str):
                            # an interpolated string inside a slot: the record form has no
                            # nesting, so this file is parsed in Python. (It used to crash
                            # here with an AttributeError — found by the fuzz suite once
                            # native binaries were in place,.)
                            raise _NativeParserError("an interpolated string nested in an interpolation slot")
                        out.append(f"{st.type.name}\t{st.line}\t{st.col}\t{_escape_tok(st.value)}")
                    out.append("FEND\t0\t0\t")
            out.append("FDONE\t0\t0\t")
        else:
            out.append(f"{t.type.name}\t{t.line}\t{t.col}\t{_escape_tok(t.value)}")
    return "\n".join(out) + "\n"


# §3.2 (adversarial handoff): the allowlist of classes _reconstruct_ast may
# instantiate from native-parser JSON — every dataclass defined in ast_nodes.
# That is the ASTNode subclasses plus the sub-component records that don't
# inherit it (MethodParam, MessagePart, EnumLiteralField, CaptureItem,
# EnumAssocValue). Without this, getattr(_ast_nodes, name) would happily fetch
# and call dataclasses.field, typing.List, or anything else in the module's
# namespace on a stale/buggy binary's output. Contained before by the broad
# `except Exception` in _parse_native, but a getattr-and-call on external data
# should not lean on that — a wrong-ABI-but-exit-0 binary must surface a clean
# _NativeParserError (→ Python fallback), not a surprising construction.
_AST_NODE_CLASSES = frozenset(
    _name for _name, _obj in vars(_ast_nodes).items()
    if isinstance(_obj, type) and dataclasses.is_dataclass(_obj)
)


def _reconstruct_ast(obj):
    """JSON value -> ast_nodes object / list / scalar. A dict with a `node` key is
    a dataclass instance (its name); other fields are reconstructed kwargs.

    The `node` name is validated against _AST_NODE_CLASSES and the field keys
    against the dataclass's own fields before construction (§3.2), so malformed
    or stale native output raises _NativeParserError rather than constructing an
    arbitrary callable or passing unexpected kwargs."""
    if isinstance(obj, dict) and "node" in obj:
        name = obj["node"]
        if not isinstance(name, str) or name not in _AST_NODE_CLASSES:
            raise _NativeParserError(f"unknown AST node {name!r}")
        cls = getattr(_ast_nodes, name)
        kwargs = {k: _reconstruct_ast(v) for k, v in obj.items() if k != "node"}
        unknown = [k for k in kwargs if k not in cls.__dataclass_fields__]
        if unknown:
            raise _NativeParserError(
                f"AST node {name!r} has no field(s): {', '.join(sorted(unknown))}")
        if name == "InterpolatedString" and isinstance(kwargs.get("parts"), list):
            # The native parser emits each part as a 2-element JSON array
            # ["lit"|"expr", node]; the Python parser builds (tag, node) tuples.
            # Normalise to tuples so a round-tripped AST serialises identically.
            kwargs["parts"] = [tuple(p) if isinstance(p, list) else p
                               for p in kwargs["parts"]]
        return cls(**kwargs)
    if isinstance(obj, list):
        return [_reconstruct_ast(x) for x in obj]
    return obj



def _rebase_positions(node, slot_line: int, slot_col: int) -> None:
    """Shift every (line, col) in an AST subtree parsed from an interpolation
    slot — positions relative to the slot (line 1, col 1) — to the file: a node on
    slot line 1 lands at (slot_line, slot_col + col - 1); a later slot line keeps
    its column. Walks dataclass fields, lists and tuples; shared nodes are visited once."""
    seen = set()
    stack = [node]
    while stack:
        n = stack.pop()
        if n is None or id(n) in seen:
            continue
        seen.add(id(n))
        if isinstance(n, (list, tuple)):
            stack.extend(n)
            continue
        if not isinstance(n, ASTNode):
            continue
        ln = getattr(n, 'line', 0) or 0
        cl = getattr(n, 'col', 0) or 0
        if ln > 0:
            n.line = slot_line + ln - 1
            n.col = (slot_col + cl - 1) if ln == 1 and cl > 0 else cl
        dl = getattr(n, 'dot_line', 0) or 0                 # a DotAccess's `.` (L2's rewrite)
        if dl > 0:
            dc = getattr(n, 'dot_col', 0) or 0
            n.dot_line = slot_line + dl - 1
            n.dot_col = (slot_col + dc - 1) if dl == 1 and dc > 0 else dc
        for f in getattr(n, '__dataclass_fields__', {}):
            v = getattr(n, f, None)
            if isinstance(v, (ASTNode, list, tuple)):
                stack.append(v)


class Parser:
    # Class-level default for the array-literal cutover. When True (the default),
    # bare `[...]` array literals and `@[...]` message sends are rejected. Migration
    # tooling that must still *recognise* bare array literals in order to rewrite
    # them sets this False (e.g. `Parser.reject_bare_arrays = False`) to parse
    # leniently (pre-cutover behaviour). Nothing else should touch it — all normal
    # compiles reject.
    reject_bare_arrays = True

    def __init__(self, tokens: List[Token]):
        # Filter out newlines for simpler parsing — Yeet is not whitespace-sensitive
        self.tokens = [t for t in tokens if t.type != TokenType.NEWLINE]
        self.pos = 0
        # False only while parsing an expression a block follows directly
        # (see _parse_block_header_expression).
        self._enum_literal_ok = True

    # ── public entry point ────────────────────────────────────────────────────

    def parse(self) -> Program:
        """Parse the token stream into a Program: its shape (parse_shape), then
        every bare name settled as a value or a type by lookup (resolve_names.py)
        — the same lookup whichever parser produced the shape."""
        return _resolve_names.resolve(self.parse_shape())

    def parse_shape(self) -> Program:
        """The program as the parser alone sees it: declarations, statements and
        expressions, with every bare name in an expression still a NameExpr. The
        parser decides shape and never kind — it does not know, and does not ask
        the spelling, whether `Animal`, `dog` or `WIDTH` is a type or a value.

        Prefers the compiled native parser (yeet_parser/parser_app) when its
        binary is present and current; falls back to this Python parser if the
        binary is absent, out of date, errors out, or emits output we can't use.
        Interpolation is handled natively: each {slot}'s tokens are carried in the
        stream (see _tokens_to_stream), so the native parser needs no lexer."""
        binary = _native_parser_path()
        if binary is not None:
            try:
                prog = self._parse_native(binary)
                _announce_parser(f"using native binary: {binary}")
                return prog
            except _NativeParserError as e:
                _announce_parser(f"native parser unusable ({e}); using python parser")
                # §1.2: opt-in audit signal so a native parser fallback is not
                # silently absorbed in a CI/audit run (YEET_NATIVE_AUDIT).
                if _audit_signaling_enabled():
                    _flag_native_divergence(f"parser native fallback: {e}")
        return self._parse_python()

    def _parse_native(self, binary) -> Program:
        """Run the native parser over this token stream and reconstruct a Program.
        Raises ParseError for a genuine syntax error the binary reports (a real
        result, surfaced), or _NativeParserError if its output is unusable (the
        caller falls back to Python)."""
        stream = _tokens_to_stream(self.tokens)
        fd, path = tempfile.mkstemp(suffix=".toks", prefix="yeetparse_")
        try:
            # a token value may carry a raw byte 0x80..0xFF (a "\xFF" escape,
            # held as a surrogateescape char); write it back as that byte, the same
            # lossless convention the native lexer's output is decoded with.
            with os.fdopen(fd, "w", encoding="utf-8", errors="surrogateescape") as fh:
                fh.write(stream)
            try:
                proc = subprocess.run([str(binary), path], capture_output=True,
                                      timeout=_native_timeout())
            except subprocess.TimeoutExpired as e:
                raise _NativeParserError(f"timed out after {e.timeout}s")
        finally:
            try:
                os.unlink(path)
            except OSError:
                pass
        if proc.returncode != 0:
            raise _NativeParserError(f"exit code {proc.returncode}")
        out = proc.stdout.decode("utf-8", "surrogateescape")
        try:
            obj = json.loads(out)
        except json.JSONDecodeError as e:
            raise _NativeParserError(f"bad JSON: {e}")
        if isinstance(obj, dict) and "error" in obj:
            err = obj["error"]
            ttype = TokenType.__members__.get(err.get("type", "EOF"), TokenType.EOF)
            tok = Token(ttype, err.get("value", ""), err.get("line", 0), err.get("col", 0))
            raise ParseError(err.get("msg", "parse error"), tok)
        try:
            prog = _reconstruct_ast(obj)
        except Exception as e:
            raise _NativeParserError(f"reconstruct: {type(e).__name__}: {e}")
        if not isinstance(prog, Program):
            raise _NativeParserError("top node is not a Program")
        return prog

    # ------------------------------------------------------------------
    # Utilities
    # ------------------------------------------------------------------

    def current(self) -> Token:
        if self.pos < len(self.tokens):
            return self.tokens[self.pos]
        return self.tokens[-1]  # EOF

    def peek(self, offset=0) -> Token:
        idx = self.pos + offset
        if idx < len(self.tokens):
            return self.tokens[idx]
        return self.tokens[-1]

    def advance(self) -> Token:
        tok = self.current()
        self.pos += 1
        return tok

    def expect(self, token_type: TokenType, value: str = None) -> Token:
        tok = self.current()
        if tok.type != token_type:
            raise ParseError(f"Expected {token_type.name}" + (f" '{value}'" if value else ""), tok)
        if value is not None and tok.value != value:
            raise ParseError(f"Expected '{value}'", tok)
        return self.advance()

    def expect_name(self, what: str = "a type name") -> Token:
        """A name where the grammar wants one — `what` says which (a type name, a
        namespace name, …). Any identifier is a name: how it is spelt is the
        programmer's business (a class is TitleCase by convention only)."""
        tok = self.current()
        if tok.type != TokenType.IDENTIFIER:
            raise ParseError(f"Expected {what}", tok)
        return self.advance()

    def take_word(self) -> str:
        """Consume the token that stands where a word is wanted — a property's or a
        local's name, a selector part, a case, a binding — and return its text. The
        grammar is lenient about which word (a keyword may be a selector part), but
        an interpolated string is not one: its value is a list of parts, and a
        "name" that is a list crashed a later pass with a Python traceback
."""
        tok = self.current()
        if tok.type == TokenType.FSTRING:
            raise ParseError("Expected IDENTIFIER", tok)
        return self.advance().value

    def is_name(self, offset: int = 0, value: str = None) -> bool:
        tok = self.peek(offset)
        return tok.type == TokenType.IDENTIFIER and (value is None or tok.value == value)

    def check(self, token_type: TokenType, value: str = None) -> bool:
        tok = self.current()
        if tok.type != token_type:
            return False
        if value is not None and tok.value != value:
            return False
        return True

    def match(self, token_type: TokenType, value: str = None) -> Optional[Token]:
        if self.check(token_type, value):
            return self.advance()
        return None

    def at_end(self) -> bool:
        return self.current().type == TokenType.EOF

    def expect_semicolon(self):
        """Require a semicolon statement terminator."""
        self.expect(TokenType.SEMICOLON)

    # ------------------------------------------------------------------
    # Top-level
    # ------------------------------------------------------------------

    def _parse_python(self) -> Program:
        prog = Program()
        while not self.at_end():
            if self.check(TokenType.IDENTIFIER, INCLUDE_WORD):
                raise ParseError(INCLUDE_REMOVED, self.current())
            elif self.check(TokenType.IMPORT):
                prog.imports.append(self.parse_import())
            elif self.check(TokenType.CLASS):
                prog.declarations.append(self.parse_class())
            elif (self.check(TokenType.IDENTIFIER, "serialized")
                  and self.peek(1).type == TokenType.CLASS):
                # `serialized class X` — removed by D17: the
                # keyword's only meaning (a home lane + marshalled calls) is now every class's.
                raise ParseError(SERIALIZED_REMOVED, self.current())
            elif self.check(TokenType.ENUM):
                prog.declarations.append(self.parse_enum())
            elif self.check(TokenType.PROTOCOL):
                prog.declarations.append(self.parse_protocol())
            elif self.check(TokenType.EXTEND):
                prog.declarations.append(self.parse_extend())
            else:
                raise ParseError("Expected top-level declaration (class, enum, protocol, extend, import)", self.current())
        return prog

    def parse_import(self) -> ImportDecl:
        """`import Path;` or `import Path: Name, Name as Alias, Type+Category;`
        (imports design D4, D10).

        The colon form lists the names the file uses from that module. The
        registry validates paths and names and expands the package-level form
        (`import Yeet.Foundation: DB;`) after parsing (import_check.py, 1b-2);
        `as` aliases are checked and rewritten to canonical names by bindings.py (1b-3b).
        `Type+Category` imports one category of the module's extensions on Type
        (step 2-3); it binds no name and takes no alias. A bare `Type+` is
        rejected — extensions are imported by category.
        """
        tok = self.expect(TokenType.IMPORT)
        name = self.expect_name("a namespace name").value
        # Dotted paths: import Alice.Charts, import Yeet.Foundation.UI
        while self.check(TokenType.DOT):
            self.advance()  # consume the dot
            part = self.expect_name("a namespace name").value
            name = name + '.' + part

        names = []
        if self.match(TokenType.COLON):
            seen = set()
            while True:
                ntok = self.current()
                if not self.is_name():
                    raise ParseError(
                        f"Expected a type name in the import list of '{name}'", ntok)
                nm = self.take_word()
                ext = bool(self.match(TokenType.PLUS))
                # Extensions are imported by category: `Type+Category`. A bare
                # `Type+` is rejected — every extension names a category.
                category = None
                if ext:
                    if not self.is_name():
                        raise ParseError(
                            f"'{nm}+' must name a category, e.g. {nm}+Truncation; "
                            f"extensions are imported by category", self.current())
                    category = self.take_word()
                shown = f"{nm}+{category}" if category else nm
                alias = None
                if self.check(TokenType.AS) and ext:
                    raise ParseError(f"'{shown}' imports extensions and takes no alias", self.current())
                if self.match(TokenType.AS):
                    alias = self.expect_name().value
                if (nm, ext, category) in seen:
                    raise ParseError(f"'{shown}' is listed twice in the import of '{name}'", ntok)
                seen.add((nm, ext, category))
                names.append(ImportName(name=nm, alias=alias, extensions=ext, category=category,
                                        line=ntok.line, col=ntok.col))
                if not self.match(TokenType.COMMA):
                    break

        self.expect_semicolon()
        return ImportDecl(module=name, path=name, names=names, line=tok.line, col=tok.col)

    # ------------------------------------------------------------------
    # Class
    # ------------------------------------------------------------------

    def parse_class(self) -> ClassDecl:
        tok = self.expect(TokenType.CLASS)
        name = self.expect_name("a class name").value
        superclass = None
        protocols = []

        # Superclass: class Foo : Bar
        if self.match(TokenType.COLON):
            superclass = self.expect_name().value

        # Protocol conformance: class Foo <Proto1, Proto2>
        if self.match(TokenType.LANGLE):
            protocols.append(self.expect_name("a protocol name").value)
            while self.match(TokenType.COMMA):
                protocols.append(self.expect_name("a protocol name").value)
            self.expect(TokenType.RANGLE)

        self.expect(TokenType.LBRACE)
        members = self.parse_class_body()
        self.expect(TokenType.RBRACE)

        return ClassDecl(name=name, superclass=superclass, protocols=protocols, members=members,
                         line=tok.line, col=tok.col)

    def parse_class_body(self) -> List[ASTNode]:
        members = []
        while not self.check(TokenType.RBRACE) and not self.at_end():
            member = self.parse_class_member("public")
            if member is not None:
                members.append(member)
        return members

    def parse_class_member(self, visibility: str) -> Optional[ASTNode]:
        # Visibility blocks
        if self.check(TokenType.PRIVATE) or self.check(TokenType.PROTECTED):
            return self.parse_visibility_block()

        # Weak / strong reference blocks
        if self.check(TokenType.WEAK) or self.check(TokenType.STRONG):
            return self.parse_weak_strong_block()

        # Method or init: starts with - or +
        if self.check(TokenType.MINUS) or self.check(TokenType.PLUS):
            is_class = self.check(TokenType.PLUS)
            if self.peek(1).type == TokenType.LPAREN:
                m = self.parse_method(is_class_method=is_class)
                m.visibility = visibility
                return m
            elif self.peek(1).type in (TokenType.IDENTIFIER, TokenType.INIT):
                # No return-type parens follow the sigil. Two shapes are left:
                #   * a constructor — selector is exactly 'init' or 'init' + an
                #     uppercase letter (initWithName). A constructor initialises
                #     the new instance's own properties, so it must be an
                #     instance method ('-'); '+ init...' is rejected.
                #   * anything else — a method with its return type omitted,
                #     which is no longer allowed: declare it, even '(void)'.
                # ('initialize' has a lowercase letter after 'init', so it is
                # not a constructor — it falls into the second case.)
                next_val = self.peek(1).value
                is_init = (next_val == "init" or
                           (next_val.startswith("init") and len(next_val) > 4 and next_val[4].isupper()))
                if is_init:
                    if is_class:
                        raise ParseError(
                            f"a constructor ('{next_val}') must be declared with "
                            f"'-' (an instance method) — it initialises the new "
                            f"instance's own properties. Change the '+' to '-'.",
                            self.current())
                    init = self.parse_init_method()
                    init.visibility = visibility
                    return init
                sigil = '+' if is_class else '-'
                raise ParseError(
                    f"method '{next_val}' has no return type. Declare it "
                    f"explicitly — use '(void)' if it returns nothing "
                    f"(e.g. '{sigil} (void) {next_val}'), or name the type it "
                    f"returns.",
                    self.current())

        # Computed property
        if self.check(TokenType.COMPUTED):
            return self.parse_computed_property()

        # Property: [const|readonly] Type name;  or  [const|readonly] Type? name;
        # A property starts with const/readonly, or with its type: a name followed
        # by the property's name or by `?`.
        if self.check(TokenType.CONST) or self.check(TokenType.READONLY):
            return self.parse_property()
        if self.is_name() and self.peek(1).type in (
            TokenType.IDENTIFIER, TokenType.QUESTION
        ):
            return self.parse_property()
        # Typed collection property, canonical '#' form: Array#Animal xs; etc.
        if (self.is_name()
                and self.current().value in ("Array", "Set", "Map")
                and self.peek(1).type == TokenType.HASH):
            return self.parse_property()

        raise ParseError("Unexpected token in class body", self.current())

    def parse_visibility_block(self) -> VisibilityBlock:
        tok = self.advance()  # private or protected
        vis = tok.value
        self.expect(TokenType.LBRACE)
        members = []
        while not self.check(TokenType.RBRACE) and not self.at_end():
            # Nesting visibility blocks is not allowed — private inside protected
            # or protected inside private is a confusing ambiguity and is rejected.
            if self.check(TokenType.PRIVATE) or self.check(TokenType.PROTECTED):
                bad = self.current()
                raise ParseError(
                    f"'{bad.value}' block cannot be nested inside a '{vis}' block — "
                    f"use separate top-level blocks instead",
                    bad
                )
            m = self.parse_class_member(vis)
            if m is not None:
                members.append(m)
        self.expect(TokenType.RBRACE)
        return VisibilityBlock(visibility=vis, members=members, line=tok.line, col=tok.col)

    def parse_weak_strong_block(self) -> ASTNode:
        """Parse weak { ... } or strong { ... } reference annotation blocks."""
        tok = self.advance()  # consume 'weak' or 'strong'
        is_weak = tok.type == TokenType.WEAK
        self.expect(TokenType.LBRACE)
        members = []
        while not self.check(TokenType.RBRACE) and not self.at_end():
            m = self.parse_class_member("public")
            if m is not None:
                members.append(m)
        self.expect(TokenType.RBRACE)
        if is_weak:
            return WeakBlock(members=members, line=tok.line, col=tok.col)
        else:
            return StrongBlock(members=members, line=tok.line, col=tok.col)

    def parse_property(self) -> PropertyDecl:
        """Parse property: [const|readonly] Type name [= expr];

        B12: two immutability shapes, two keywords —
          const Type name = expr;   bound to its value AT the declaration; the
                                    initialiser is required and the property is
                                    never an assignment target;
          readonly Type name;       fixed per INSTANCE: set exactly once, as
                                    `self.name = …`, in every `init…` of the
                                    declaring class, then frozen. No initialiser.
        The former `const Type name;` (set in init) is an error pointing at readonly."""
        kw = self.current()
        is_const = bool(self.match(TokenType.CONST))
        is_readonly = (not is_const) and bool(self.match(TokenType.READONLY))
        tok = self.current()
        # Every property states its type — there is no inferred form (a local
        # `const x = …;` infers; a class member is a contract other code reads).
        # `const NAME = 7;` / `readonly name;` used to fall through to a
        # misleading "Expected SEMICOLON"; name the real problem instead.
        if (is_const or is_readonly) and self.peek(1).type in (
                TokenType.EQUALS, TokenType.SEMICOLON):
            _kw = "const" if is_const else "readonly"
            _what = "class constant" if is_const else "readonly property"
            _shape = (f"const Type {tok.value} = …;" if is_const
                      else f"readonly Type {tok.value};")
            raise ParseError(
                f"{_what} '{tok.value}' has no type. A {_kw} declared in a class states "
                f"its type explicitly: {_shape}",
                kw)
        type_ann = self.parse_type_annotation()
        name = self.take_word()
        default = None
        if self.match(TokenType.EQUALS):
            default = self.parse_expression()
        self.expect_semicolon()
        _tn = getattr(type_ann, 'name', None) or 'Type'
        if is_const and default is None:
            raise ParseError(
                f"const property '{name}' has no value. A const is bound to its value at the "
                f"declaration (const {_tn} {name} = …;). A value set once in init and never "
                f"changed is a readonly property: readonly {_tn} {name};",
                kw)
        if is_readonly and default is not None:
            raise ParseError(
                f"readonly property '{name}' takes no initialiser — it is set once, in init "
                f"(self.{name} = …). A value fixed at the declaration is a const: "
                f"const {_tn} {name} = …;",
                kw)
        # Class-level constant: a value-typed `const` WITH an initialiser becomes
        # a class (static) constant. An object-typed const (`const Manager x = …`)
        # remains a per-instance property, initialised from its expression.
        _CLASS_CONST_TYPES = {"Int", "Float", "Bool", "String", "Array", "Map", "Set"}
        is_class_const = (
            is_const
            and default is not None
            and type_ann is not None
            and getattr(type_ann, "name", None) in _CLASS_CONST_TYPES
        )
        return PropertyDecl(name=name, type_annotation=type_ann, is_const=is_const,
                            is_readonly=is_readonly,
                            default_value=default, is_class_const=is_class_const,
                            line=tok.line, col=tok.col)

    def parse_computed_property(self) -> ComputedPropertyDecl:
        """Parse: computed Type name { get { ... } set(value) { ... } }"""
        tok = self.expect(TokenType.COMPUTED)
        type_ann = self.parse_type_annotation()
        name = self.take_word()
        self.expect(TokenType.LBRACE)

        getter = []
        setter_param = None
        setter = None

        while not self.check(TokenType.RBRACE) and not self.at_end():
            if self.check(TokenType.IDENTIFIER, 'get'):
                self.advance()
                self.expect(TokenType.LBRACE)
                getter = self.parse_block()
                self.expect(TokenType.RBRACE)
            elif self.check(TokenType.IDENTIFIER, 'set'):
                self.advance()
                self.expect(TokenType.LPAREN)
                setter_param = self.take_word()
                self.expect(TokenType.RPAREN)
                self.expect(TokenType.LBRACE)
                setter = self.parse_block()
                self.expect(TokenType.RBRACE)
            else:
                raise ParseError("Expected 'get' or 'set' in computed property", self.current())

        self.expect(TokenType.RBRACE)
        return ComputedPropertyDecl(name=name, type_annotation=type_ann, getter=getter,
                                     setter_param=setter_param, setter=setter, line=tok.line, col=tok.col)

    # ------------------------------------------------------------------
    # Methods
    # ------------------------------------------------------------------

    def _at_keyword_selector(self) -> bool:
        """A reserved word used as a selector keyword (`find:x in:s`,
        `extend:`): any word token directly followed by ':'. Selector keywords
        are labels, so like Objective-C, Yeet lets a reserved word be one
        (issue 2.4). Locals and parameter names still can't be reserved words."""
        tok = self.current()
        val = tok.value if isinstance(tok.value, str) else ""
        return bool(val) and val.isidentifier() and self.peek(1).type == TokenType.COLON

    def parse_init_method(self) -> InitDecl:
        """
        Parse ObjC-style init declaration (no return type = constructor):
        - initWithSpecies:(String)species name:(String)name age:(Int)age { ... }
        - init { ... }
        """
        tok = self.advance()  # - or +
        name_tok = self.advance()  # init or initWithXxx
        first_selector = name_tok.value

        selector_parts = [first_selector]
        params = []

        if self.match(TokenType.COLON):
            self.expect(TokenType.LPAREN)
            param_type = self.parse_type_annotation()
            self.expect(TokenType.RPAREN)
            param_name = self.take_word()
            params.append(MethodParam(keyword=first_selector, type_annotation=param_type, name=param_name))

            while not self.check(TokenType.LBRACE) and not self.at_end():
                if (self.current().type == TokenType.IDENTIFIER
                        or self._at_keyword_selector()):
                    kw = self.take_word()
                    self.expect(TokenType.COLON)
                    selector_parts.append(kw)
                    self.expect(TokenType.LPAREN)
                    pt = self.parse_type_annotation()
                    self.expect(TokenType.RPAREN)
                    pn = self.take_word()
                    params.append(MethodParam(keyword=kw, type_annotation=pt, name=pn))
                else:
                    break

        self.expect(TokenType.LBRACE)
        body = self.parse_block()
        self.expect(TokenType.RBRACE)

        return InitDecl(selector_parts=selector_parts, params=params, body=body,
                        line=tok.line, col=tok.col)

    def parse_method(self, is_class_method: bool) -> MethodDecl:
        tok = self.advance()  # - or +
        self.expect(TokenType.LPAREN)
        return_type = self.parse_type_annotation()
        self.expect(TokenType.RPAREN)

        selector_parts = []
        params = []

        name_tok = self.advance()
        first_selector = name_tok.value

        if self.match(TokenType.COLON):
            selector_parts.append(first_selector)
            self.expect(TokenType.LPAREN)
            param_type = self.parse_type_annotation()
            self.expect(TokenType.RPAREN)
            param_name = self.take_word()
            params.append(MethodParam(keyword=first_selector, type_annotation=param_type, name=param_name))

            while not self.check(TokenType.LBRACE) and not self.at_end():
                if (self.current().type == TokenType.IDENTIFIER
                        or self._at_keyword_selector()):
                    kw = self.take_word()
                    self.expect(TokenType.COLON)
                    selector_parts.append(kw)
                    self.expect(TokenType.LPAREN)
                    pt = self.parse_type_annotation()
                    self.expect(TokenType.RPAREN)
                    pn = self.take_word()
                    params.append(MethodParam(keyword=kw, type_annotation=pt, name=pn))
                else:
                    break
        else:
            selector_parts.append(first_selector)

        self.expect(TokenType.LBRACE)
        body = self.parse_block()
        self.expect(TokenType.RBRACE)

        return MethodDecl(is_class_method=is_class_method, return_type=return_type,
                          selector_parts=selector_parts, params=params, body=body,
                          line=tok.line, col=tok.col)


    def parse_init_params(self) -> List[MethodParam]:
        params = []
        name = self.take_word()
        self.expect(TokenType.COLON)
        type_ann = self.parse_type_annotation()
        params.append(MethodParam(keyword=name, type_annotation=type_ann, name=name))
        while self.match(TokenType.COMMA):
            name = self.take_word()
            self.expect(TokenType.COLON)
            type_ann = self.parse_type_annotation()
            params.append(MethodParam(keyword=name, type_annotation=type_ann, name=name))
        return params

    # ------------------------------------------------------------------
    # Enum
    # ------------------------------------------------------------------

    def parse_enum(self) -> EnumDecl:
        tok = self.expect(TokenType.ENUM)
        name = self.expect_name("an enum name").value
        self.expect(TokenType.LBRACE)
        cases = []
        methods = []

        while not self.check(TokenType.RBRACE) and not self.at_end():
            if self.check(TokenType.MINUS) and self.peek(1).type == TokenType.LPAREN:
                methods.append(self.parse_method(is_class_method=False))
            elif self.check(TokenType.PLUS) and self.peek(1).type == TokenType.LPAREN:
                methods.append(self.parse_method(is_class_method=True))
            else:
                if self.check(TokenType.COMMA):
                    raise ParseError(
                        "enum cases are newline-separated, not comma-separated; "
                        "remove the ','",
                        self.current(),
                    )
                case_tok = self.current()
                _cv = case_tok.value
                if not (isinstance(_cv, str) and (_cv[:1].isalpha() or _cv[:1] == "_")):
                    raise ParseError("Expected an enum case name", case_tok)
                case_name = self.take_word()
                if self.check(TokenType.LPAREN):
                    # `circle(Float radius)` read '(' as the next case and
                    # was reported as "has case '(' more than once".
                    raise ParseError(
                        f"an enum case's associated values are written "
                        f"'{echo_token(case_name)}: {{ Type name; }}', not '{echo_token(case_name)}(...)'",
                        self.current())
                assoc = []
                if self.match(TokenType.COLON):
                    # Associated values: caseName: { Type name; ... }
                    self.expect(TokenType.LBRACE)
                    while not self.check(TokenType.RBRACE) and not self.at_end():
                        av_type = self.parse_type_annotation()
                        av_name = self.take_word()
                        assoc.append(EnumAssocValue(name=av_name, type_annotation=av_type))
                        self.match(TokenType.SEMICOLON)
                    self.expect(TokenType.RBRACE)
                cases.append(EnumCase(name=case_name, associated_values=assoc))

        self.expect(TokenType.RBRACE)
        return EnumDecl(name=name, cases=cases, methods=methods, line=tok.line, col=tok.col)

    # ------------------------------------------------------------------
    # Protocol
    # ------------------------------------------------------------------

    def parse_protocol(self) -> ProtocolDecl:
        tok = self.expect(TokenType.PROTOCOL)
        name = self.expect_name("a protocol name").value
        self.expect(TokenType.LBRACE)
        methods = []
        while not self.check(TokenType.RBRACE) and not self.at_end():
            # any token used to be taken as the sigil, so a ';' after a
            # signature became the next method's sigil ("Expected LPAREN (got rbrace)") and
            # `foo (Int) make` was accepted.
            if self.check(TokenType.SEMICOLON):
                raise ParseError("a protocol's method signature has no ';' — remove it", self.current())
            if not (self.check(TokenType.MINUS) or self.check(TokenType.PLUS)):
                raise ParseError("a protocol lists method signatures, each starting with '-'", self.current())
            is_class = self.check(TokenType.PLUS)
            prefix_tok = self.advance()  # - or + (a program's `+` is refused by codegen; interfaces/*.yeet keep it)
            self.expect(TokenType.LPAREN)
            return_type = self.parse_type_annotation()
            self.expect(TokenType.RPAREN)

            selector_parts = []
            params = []
            name_tok = self.advance()
            first = name_tok.value

            if self.match(TokenType.COLON):
                selector_parts.append(first)
                self.expect(TokenType.LPAREN)
                pt = self.parse_type_annotation()
                self.expect(TokenType.RPAREN)
                pn = self.take_word()
                params.append(MethodParam(keyword=first, type_annotation=pt, name=pn))
                while not self.check(TokenType.RBRACE) and not self.at_end():
                    if ((self.current().type == TokenType.IDENTIFIER
                            and self.peek(1).type == TokenType.COLON) or self._at_keyword_selector()):
                        kw = self.take_word()
                        self.expect(TokenType.COLON)
                        selector_parts.append(kw)
                        self.expect(TokenType.LPAREN)
                        pt2 = self.parse_type_annotation()
                        self.expect(TokenType.RPAREN)
                        pn2 = self.take_word()
                        params.append(MethodParam(keyword=kw, type_annotation=pt2, name=pn2))
                    else:
                        break
            else:
                selector_parts.append(first)

            methods.append(MethodDecl(is_class_method=is_class, return_type=return_type,
                                       selector_parts=selector_parts, params=params, body=[],
                                       line=prefix_tok.line, col=prefix_tok.col))

        self.expect(TokenType.RBRACE)
        return ProtocolDecl(name=name, methods=methods, line=tok.line, col=tok.col)

    # ------------------------------------------------------------------
    # Extend (extension methods / retroactive trait conformance)
    # ------------------------------------------------------------------

    def parse_extend(self) -> ExtendDecl:
        """
        extend Target+Category { instance-methods... }
        extend Target+Category <Proto1, Proto2> { instance-methods... }

        Header mirrors a class header minus the `:` superclass clause. Every
        extension names a `+Category` after the target (imports D10) — a bare
        `extend Target` is rejected. The body accepts instance methods only.
        """
        tok = self.expect(TokenType.EXTEND)
        target = self.expect_name().value

        # Every extension belongs to a named category: extend Target+Category { ... }
        if not self.match(TokenType.PLUS):
            raise ParseError(
                f"'extend {target}' must name a category: write "
                f"'extend {target}+Category {{ … }}'; every extension belongs to a category",
                self.current())
        if not self.is_name():
            raise ParseError(
                f"'extend {target}+' needs a category name after '+', e.g. "
                f"extend {target}+Truncation", self.current())
        category = self.take_word()

        protocols = []
        # Conformance list: extend Target <Proto1, Proto2>
        if self.match(TokenType.LANGLE):
            protocols.append(self.expect_name("a protocol name").value)
            while self.match(TokenType.COMMA):
                protocols.append(self.expect_name("a protocol name").value)
            self.expect(TokenType.RANGLE)

        self.expect(TokenType.LBRACE)
        members = []
        while not self.check(TokenType.RBRACE) and not self.at_end():
            members.append(self.parse_extend_member())
        self.expect(TokenType.RBRACE)

        return ExtendDecl(target=target, category=category, protocols=protocols, members=members,
                          line=tok.line, col=tok.col)

    def parse_extend_member(self) -> MethodDecl:
        """Parse a single extension member. Instance methods only — no stored
        properties, computed properties, initialisers, class (+) methods, or
        visibility/ownership blocks (extensions cannot grow object layout or
        add statics)."""
        if self.check(TokenType.PLUS):
            raise ParseError(
                "class (+) methods are not allowed in an extend block; "
                "extensions add instance methods only",
                self.current())

        if self.check(TokenType.MINUS):
            # Reject initialisers: - init / - initWith...
            if self.peek(1).type == TokenType.INIT:
                raise ParseError(
                    "initialisers are not allowed in an extend block",
                    self.current())
            if self.peek(1).type == TokenType.IDENTIFIER:
                nv = self.peek(1).value
                if nv == "init" or (nv.startswith("init") and len(nv) > 4 and nv[4].isupper()):
                    raise ParseError(
                        "initialisers are not allowed in an extend block",
                        self.current())

            # Typed instance method: - (Type) sel { ... }
            if self.peek(1).type == TokenType.LPAREN:
                return self.parse_method(is_class_method=False)
            # A bare instance method with no return-type parens — no longer
            # allowed; the return type must be declared (even '(void)').
            if self.peek(1).type == TokenType.IDENTIFIER:
                raise ParseError(
                    f"method '{self.peek(1).value}' has no return type. "
                    f"Declare it explicitly — use '(void)' if it returns "
                    f"nothing (e.g. '- (void) {self.peek(1).value}'), or name "
                    f"the type it returns.",
                    self.current())

        raise ParseError(
            "extensions add instance methods only; properties, computed "
            "properties, and visibility/ownership blocks are not allowed",
            self.current())

    def parse_type_annotation(self) -> TypeAnnotation:
        tok = self.current()
        if tok.type == TokenType.VOID:
            self.advance()
            return TypeAnnotation(name="void", line=tok.line, col=tok.col)
        name = self.expect_name().value
        # Check for Do block type: either plain "Do" or "Animal Do"
        if name == "Do":
            # Plain Do — no bound element
            return TypeAnnotation(name="Do", is_do=True, element_type="",
                                  line=tok.line, col=tok.col)
        # Peek: if the next token is the name "Do", this is "(Animal Do)"
        if self.is_name(0, "Do"):
            self.advance()  # consume "Do"
            return TypeAnnotation(name="Do", is_do=True, element_type=name,
                                  line=tok.line, col=tok.col)
        nullable = bool(self.match(TokenType.QUESTION))
        # Typed collection element type: Array#Animal, Set#Int, Map#Value.
        # '#' is unambiguous in type position (unlike '<', which collides with
        # comparison), so this form works everywhere a type may appear — local
        # vars, params, return types, and properties. The element lives in the
        # existing element_type field (also consumed by the ownership analyzer for
        # exact collection edges). Map#V names the *value* type; the key is always
        # String. Bare Array/Set/Map still parse with element_type == "".
        element_type = ""
        if name in ("Array", "Set", "Map") and self.current().type == TokenType.HASH:
            self.advance()  # consume '#'
            element_type = self.expect_name().value
            if not nullable:
                nullable = bool(self.match(TokenType.QUESTION))
            return TypeAnnotation(name=name, nullable=nullable,
                                  element_type=element_type,
                                  line=tok.line, col=tok.col)
        return TypeAnnotation(name=name, nullable=nullable,
                              element_type=element_type,
                              line=tok.line, col=tok.col)

    # ------------------------------------------------------------------
    # Statements (block body)
    # ------------------------------------------------------------------

    def parse_block(self) -> List[Statement]:
        stmts = []
        while not self.check(TokenType.RBRACE) and not self.at_end():
            stmts.append(self.parse_statement())
        return stmts

    def parse_statement(self) -> Statement:
        tok = self.current()

        # --- Statements terminated by semicolons ---
        if tok.type == TokenType.RETURN:
            stmt = self.parse_return()
            self.expect_semicolon()
            return stmt
        if tok.type == TokenType.THROW:
            stmt = self.parse_throw()
            self.expect_semicolon()
            return stmt
        if tok.type == TokenType.BREAK:
            stmt = self.parse_break()
            self.expect_semicolon()
            return stmt
        if tok.type == TokenType.CONTINUE:
            self.advance()
            stmt = ContinueStatement(line=tok.line, col=tok.col)
            self.expect_semicolon()
            return stmt

        # --- Block statements (terminated by }) — no semicolon ---
        if tok.type == TokenType.IF:
            return self.parse_if()
        if tok.type == TokenType.GUARD:
            return self.parse_guard()
        if tok.type == TokenType.MATCH:
            return self.parse_match()
        if tok.type == TokenType.TRY:
            return self.parse_try_catch()
        if tok.type == TokenType.REPEAT:
            return self.parse_repeat()
        if tok.type == TokenType.UNTIL:
            return self.parse_until()
        if tok.type == TokenType.UNCHECKED:
            return self.parse_unchecked()

        # B12: `readonly` is a property modifier, never a local's.
        if tok.type == TokenType.READONLY:
            raise ParseError(
                "readonly is for instance properties (readonly Type name; in a class body, "
                "set once in init). An immutable local is a const: const name = expr;",
                tok)
        # const declaration: const name = expr  OR  const Type name = expr
        if tok.type == TokenType.CONST:
            stmt = self.parse_var_decl()
            self.expect_semicolon()
            return stmt

        # A declaration is recognised by its SHAPE — never by how a name is spelt.
        #
        # Typed-collection declaration, canonical '#' form: Array#Animal xs = ...;
        # '#' only appears in type position, so Array/Set/Map '#' name at statement
        # start is unambiguously a declaration — including here in
        # expression-statement position, where the '<' form could not be (it
        # collides with comparison). This is what gives typed collections their
        # reach into locals, not just properties.
        if (tok.type == TokenType.IDENTIFIER
                and tok.value in ("Array", "Set", "Map")
                and self.peek(1).type == TokenType.HASH
                and self.peek(2).type == TokenType.IDENTIFIER):
            stmt = self.parse_var_decl()
            self.expect_semicolon()
            return stmt

        # Typed variable declaration: Type name = expr;   Type name;
        # Two names in a row followed by '=' or ';'. Yeet has no juxtaposition
        # (a send is bracketed), so this shape is a declaration and nothing else:
        # `Window window = [Window init];`, `Int ID = 7;`, `thing t;`.
        if tok.type == TokenType.IDENTIFIER and self.peek(1).type == TokenType.IDENTIFIER:
            if self.peek(2).type in (TokenType.EQUALS, TokenType.SEMICOLON):
                stmt = self.parse_var_decl()
                self.expect_semicolon()
                return stmt

        # Nullable typed declaration: Type? name = expr;  (issue 2.5)
        # name '?' name then '=' or ';' — a ternary has a ':' and is never
        # followed by '=' at statement level.
        if (tok.type == TokenType.IDENTIFIER and self.peek(1).type == TokenType.QUESTION
                and self.peek(2).type == TokenType.IDENTIFIER
                and self.peek(3).type in (TokenType.EQUALS, TokenType.SEMICOLON)):
            stmt = self.parse_var_decl()
            self.expect_semicolon()
            return stmt

        # Variable declaration or assignment or expression statement
        if tok.type == TokenType.IDENTIFIER:
            if self.peek(1).type == TokenType.EQUALS:
                stmt = self.parse_assignment_or_decl()
                self.expect_semicolon()
                return stmt

        # Expression statement (message send, dot access assignment, etc.)
        expr = self.parse_expression()

        # Check if this is an assignment: expr = value
        if self.match(TokenType.EQUALS):
            value = self.parse_expression()
            stmt = Assignment(target=expr, value=value, line=tok.line, col=tok.col)
            self.expect_semicolon()
            return stmt

        stmt = ExprStatement(expression=expr, line=tok.line, col=tok.col)
        self.expect_semicolon()
        return stmt

    def parse_return(self) -> ReturnStatement:
        tok = self.expect(TokenType.RETURN)
        value = None
        if not self.check(TokenType.SEMICOLON) and not self.check(TokenType.RBRACE) and not self.check(TokenType.EOF):
            value = self.parse_expression()
        return ReturnStatement(value=value, line=tok.line, col=tok.col)

    def parse_throw(self) -> ThrowStatement:
        tok = self.expect(TokenType.THROW)
        value = self.parse_expression()
        return ThrowStatement(value=value, line=tok.line, col=tok.col)

    def parse_break(self) -> BreakStatement:
        tok = self.expect(TokenType.BREAK)
        label = None
        if self.check(TokenType.IDENTIFIER):
            label = self.take_word()
        return BreakStatement(label=label, line=tok.line, col=tok.col)

    def parse_var_decl(self) -> VarDecl:
        """
        Parse variable declarations:
        - const name = expr;          (type inferred)
        - const Type name = expr;     (type explicit)
        - Type name = expr;           (typed mutable)
        - Type name;                  (typed mutable, no init)
        - name = expr;                (type inferred, handled by parse_assignment_or_decl)
        """
        tok = self.current()
        is_const = bool(self.match(TokenType.CONST))
        type_ann = None

        # A type is written when the name is followed by the variable's name
        # (`Type x`, `Type? x`, `Array#T x`); a lone name is the variable (`const x = …`).
        _collection = self.is_name() and self.current().value in ("Array", "Set", "Map")
        if self.is_name() and (
                self.peek(1).type == TokenType.IDENTIFIER
                or (self.peek(1).type == TokenType.QUESTION
                    and self.peek(2).type == TokenType.IDENTIFIER)
                or (_collection and self.peek(1).type == TokenType.HASH)):
            type_ann = self.parse_type_annotation()

        name = self.take_word()
        value = None

        if self.match(TokenType.EQUALS):
            value = self.parse_expression()

        # B12: a const is one thing — a name bound to a value at its declaration.
        # `const Int x;` with the value supplied later is not a const (the C++ it
        # emitted, `const int64_t x;`, was rejected by g++ anyway); say so here.
        if is_const and value is None:
            raise ParseError(
                f"const '{name}' has no value. A const is bound to its value at the declaration: "
                f"const {name} = …;  Use a plain declaration "
                f"({getattr(type_ann, 'name', None) or 'Type'} {name};) for a variable assigned later.",
                tok)

        return VarDecl(name=name, type_annotation=type_ann, is_const=is_const,
                       value=value, line=tok.line, col=tok.col)

    def parse_assignment_or_decl(self) -> Statement:
        tok = self.current()
        name = self.take_word()
        self.expect(TokenType.EQUALS)
        value = self.parse_expression()
        return VarDecl(name=name, value=value, line=tok.line, col=tok.col)

    # ------------------------------------------------------------------
    # Control Flow
    # ------------------------------------------------------------------

    def parse_if(self) -> IfStatement:
        tok = self.expect(TokenType.IF)
        self.expect(TokenType.LPAREN)
        condition = self.parse_expression()
        self.expect(TokenType.RPAREN)
        self.expect(TokenType.LBRACE)
        body = self.parse_block()
        self.expect(TokenType.RBRACE)

        else_ifs = []
        else_body = None

        while self.check(TokenType.ELSE):
            self.advance()
            if self.check(TokenType.IF):
                self.advance()
                self.expect(TokenType.LPAREN)
                cond = self.parse_expression()
                self.expect(TokenType.RPAREN)
                self.expect(TokenType.LBRACE)
                b = self.parse_block()
                self.expect(TokenType.RBRACE)
                else_ifs.append(ElseIf(condition=cond, body=b))
            else:
                self.expect(TokenType.LBRACE)
                else_body = self.parse_block()
                self.expect(TokenType.RBRACE)
                break

        return IfStatement(condition=condition, body=body, else_ifs=else_ifs,
                           else_body=else_body, line=tok.line, col=tok.col)

    def parse_guard(self) -> GuardStatement:
        tok = self.expect(TokenType.GUARD)
        self.expect(TokenType.LPAREN)
        condition = self.parse_expression()
        self.expect(TokenType.RPAREN)

        cleanup = None
        throw_expr = None
        else_body = None

        # guard (cond) else { body } — Swift-style, no trailing semicolon needed
        if self.match(TokenType.ELSE):
            self.expect(TokenType.LBRACE)
            else_body = self.parse_block()
            self.expect(TokenType.RBRACE)
            return GuardStatement(condition=condition, else_body=else_body,
                                  line=tok.line, col=tok.col)

        if self.match(TokenType.LBRACE):
            cleanup = self.parse_block()
            self.expect(TokenType.RBRACE)

        if self.match(TokenType.COLON):
            self.expect(TokenType.THROW)
            throw_expr = self.parse_expression()

        # Guard always ends with semicolon
        self.expect_semicolon()

        return GuardStatement(condition=condition, cleanup=cleanup, throw_expr=throw_expr,
                              line=tok.line, col=tok.col)

    def parse_match(self) -> MatchStatement:
        tok = self.expect(TokenType.MATCH)
        subject = self._parse_block_header_expression()
        self.expect(TokenType.LBRACE)
        arms = []
        while not self.check(TokenType.RBRACE) and not self.at_end():
            arms.append(self.parse_match_arm())
        self.expect(TokenType.RBRACE)
        return MatchStatement(subject=subject, arms=arms, line=tok.line, col=tok.col)

    def parse_match_arm(self) -> MatchArm:
        tok = self.current()

        def parse_single_pattern():
            # Wildcard: _ -> ...
            if self.check(TokenType.UNDERSCORE):
                self.advance()
                return WildcardPattern(line=tok.line, col=tok.col)
            # Dot-shorthand enum pattern: .Case binding -> ...
            elif self.check(TokenType.DOT):
                self.advance()
                case_name = self.take_word()
                binding = None
                if not self.check(TokenType.COLON) and not self.check(TokenType.PIPE):
                    binding = self.take_word()
                return EnumPattern(type_name=None, case_name=case_name,
                                   binding=binding, line=tok.line, col=tok.col)
            # Qualified enum pattern: TypeName.Case binding -> ...
            elif self.is_name() and self.peek(1).type == TokenType.DOT:
                type_name = self.take_word()
                self.expect(TokenType.DOT)
                case_name = self.take_word()
                binding = None
                if not self.check(TokenType.COLON) and not self.check(TokenType.PIPE):
                    binding = self.take_word()
                return EnumPattern(type_name=type_name, case_name=case_name,
                                   binding=binding, line=tok.line, col=tok.col)
            else:
                value = self.parse_primary()
                return LiteralPattern(value=value, line=tok.line, col=tok.col)

        # Collect one or more patterns separated by |
        patterns = [parse_single_pattern()]
        while self.check(TokenType.PIPE):
            self.advance()  # consume |
            patterns.append(parse_single_pattern())

        self.expect(TokenType.COLON)

        # Arm body — can be single statement or block
        if self.check(TokenType.LBRACE):
            self.advance()
            body = self.parse_block()
            self.expect(TokenType.RBRACE)
        else:
            body = [self.parse_statement()]

        # Optional trailing comma between arms
        self.match(TokenType.COMMA)

        return MatchArm(patterns=patterns, body=body, line=tok.line, col=tok.col)

    def parse_try_catch(self) -> TryCatchStatement:
        tok = self.expect(TokenType.TRY)
        self.expect(TokenType.LBRACE)
        try_body = self.parse_block()
        self.expect(TokenType.RBRACE)

        catches = []
        while self.check(TokenType.CATCH):
            ctok = self.advance()
            # catch:(ExceptionType)name { ... } — method signature syntax
            self.expect(TokenType.COLON)
            self.expect(TokenType.LPAREN)
            exc_type = self.expect_name("an exception type").value
            self.expect(TokenType.RPAREN)
            exc_name = self.take_word()
            self.expect(TokenType.LBRACE)
            catch_body = self.parse_block()
            self.expect(TokenType.RBRACE)
            # positioned at its `catch`, so a diagnostic about the clause (an unknown
            # exception type, say) points at it and not at the `try`
            catches.append(CatchClause(exception_type=exc_type, binding=exc_name, body=catch_body,
                                       line=ctok.line, col=ctok.col))


        return TryCatchStatement(try_body=try_body, catches=catches,
                                  line=tok.line, col=tok.col)

    # ------------------------------------------------------------------
    # Iteration
    # ------------------------------------------------------------------

    def parse_repeat(self) -> RepeatStatement:
        tok = self.expect(TokenType.REPEAT)
        count = self._parse_block_header_expression()
        index_name = None
        if self.match(TokenType.AS):
            index_name = self.take_word()
        self.expect(TokenType.LBRACE)
        body = self.parse_block()
        self.expect(TokenType.RBRACE)
        return RepeatStatement(count=count, index_name=index_name, body=body,
                               line=tok.line, col=tok.col)

    def parse_unchecked(self) -> UncheckedBlock:
        """unchecked { statements }"""
        tok = self.expect(TokenType.UNCHECKED)
        self.expect(TokenType.LBRACE)
        body = self.parse_block()
        self.expect(TokenType.RBRACE)
        return UncheckedBlock(body=body, line=tok.line, col=tok.col)

    def parse_until(self) -> UntilStatement:
        tok = self.expect(TokenType.UNTIL)
        self.expect(TokenType.LPAREN)
        condition = self.parse_expression()
        self.expect(TokenType.RPAREN)

        self.expect(TokenType.LBRACE)
        body = self.parse_block()
        self.expect(TokenType.RBRACE)

        return UntilStatement(condition=condition, body=body,
                              line=tok.line, col=tok.col)

    # ------------------------------------------------------------------
    # Expressions — precedence climbing
    # ------------------------------------------------------------------

    def _parse_block_header_expression(self) -> Expression:
        """The subject of `match x {` and the count of `repeat n {`: an expression
        that is directly followed by a block. Here a bare `name {` is the name and
        then the block — never the start of an enum literal `E { case }` (which a
        subject may still be, in parentheses: `match (Shape { point }) {`). The
        rule is about position only, so the parser needs to know nothing about
        which names are enums. Inside any ( ), [ ] or { } the literal is back."""
        saved = self._enum_literal_ok
        self._enum_literal_ok = False
        try:
            return self.parse_expression()
        finally:
            self._enum_literal_ok = saved

    def parse_expression(self) -> Expression:
        left = self.parse_or_expr()
        # Ternary: condition ? true_val : false_val
        if self.match(TokenType.QUESTION):
            true_val  = self.parse_or_expr()
            self.expect(TokenType.COLON)
            false_val = self.parse_expression()  # right-associative
            return TernaryExpr(condition=left, true_val=true_val,
                               false_val=false_val, line=left.line, col=left.col)
        return left

    def parse_or_expr(self) -> Expression:
        left = self.parse_bool_or()
        if self.match(TokenType.QUESTION_QUESTION):
            # `??` chains, right-associative — `a ?? b ?? c` is
            # `a ?? (b ?? c)`: the first present value, else c. Before, the right operand was
            # one `||`-level expression, so a second `??` was "Expected SEMICOLON".
            right = self.parse_or_expr()
            return OrExpr(value=left, default=right, line=left.line, col=left.col)
        return left

    def parse_bool_or(self) -> Expression:
        left = self.parse_bool_and()
        while self.check(TokenType.BOOL_OR):
            tok = self.advance()
            right = self.parse_bool_and()
            left = BinaryOp(left=left, op='||', right=right, line=tok.line, col=tok.col)
        return left

    def parse_bool_and(self) -> Expression:
        left = self.parse_bitwise_or()
        while self.check(TokenType.AND):
            tok = self.advance()
            right = self.parse_bitwise_or()
            left = BinaryOp(left=left, op='&&', right=right, line=tok.line, col=tok.col)
        return left

    def parse_bitwise_or(self) -> Expression:
        left = self.parse_bitwise_xor()
        while self.check(TokenType.PIPE):
            tok = self.advance()
            right = self.parse_bitwise_xor()
            left = BinaryOp(left=left, op='|', right=right, line=tok.line, col=tok.col)
        return left

    def parse_bitwise_xor(self) -> Expression:
        left = self.parse_bitwise_and()
        while self.check(TokenType.CARET):
            tok = self.advance()
            right = self.parse_bitwise_and()
            left = BinaryOp(left=left, op='^', right=right, line=tok.line, col=tok.col)
        return left

    def parse_bitwise_and(self) -> Expression:
        left = self.parse_comparison()
        while self.check(TokenType.AMPERSAND):
            tok = self.advance()
            right = self.parse_comparison()
            left = BinaryOp(left=left, op='&', right=right, line=tok.line, col=tok.col)
        return left

    def parse_comparison(self) -> Expression:
        left = self.parse_shift()
        while True:
            tok = self.current()
            if tok.type == TokenType.EQUAL_EQUAL:
                self.advance()
                right = self.parse_shift()
                left = BinaryOp(left=left, op='==', right=right, line=tok.line, col=tok.col)
            elif tok.type == TokenType.NOT_EQUAL:
                self.advance()
                right = self.parse_shift()
                left = BinaryOp(left=left, op='!=', right=right, line=tok.line, col=tok.col)
            elif tok.type == TokenType.RANGLE:
                self.advance()
                if self.match(TokenType.EQUALS):
                    right = self.parse_shift()
                    left = BinaryOp(left=left, op='>=', right=right, line=tok.line, col=tok.col)
                else:
                    right = self.parse_shift()
                    left = BinaryOp(left=left, op='>', right=right, line=tok.line, col=tok.col)
            elif tok.type == TokenType.GREATER_EQUAL:
                self.advance()
                right = self.parse_shift()
                left = BinaryOp(left=left, op='>=', right=right, line=tok.line, col=tok.col)
            elif tok.type == TokenType.LANGLE:
                self.advance()
                right = self.parse_shift()
                left = BinaryOp(left=left, op='<', right=right, line=tok.line, col=tok.col)
            elif tok.type == TokenType.LESS_EQUAL:
                self.advance()
                right = self.parse_shift()
                left = BinaryOp(left=left, op='<=', right=right, line=tok.line, col=tok.col)
            else:
                break
        return left

    def parse_shift(self) -> Expression:
        left = self.parse_concat()
        while True:
            tok = self.current()
            if tok.type == TokenType.LSHIFT:
                self.advance()
                right = self.parse_concat()
                left = BinaryOp(left=left, op='<<', right=right, line=tok.line, col=tok.col)
            elif tok.type == TokenType.RSHIFT:
                self.advance()
                right = self.parse_concat()
                left = BinaryOp(left=left, op='>>', right=right, line=tok.line, col=tok.col)
            else:
                break
        return left

    def parse_concat(self) -> Expression:
        left = self.parse_addition()
        while self.check(TokenType.PLUS_PLUS):
            tok = self.advance()
            right = self.parse_addition()
            left = BinaryOp(left=left, op='++', right=right, line=tok.line, col=tok.col)
        return left

    def parse_addition(self) -> Expression:
        left = self.parse_multiplication()
        while True:
            tok = self.current()
            if tok.type == TokenType.PLUS:
                self.advance()
                right = self.parse_multiplication()
                left = BinaryOp(left=left, op='+', right=right, line=tok.line, col=tok.col)
            elif tok.type == TokenType.MINUS:
                self.advance()
                right = self.parse_multiplication()
                left = BinaryOp(left=left, op='-', right=right, line=tok.line, col=tok.col)
            else:
                break
        return left

    def parse_multiplication(self) -> Expression:
        left = self.parse_unary()
        while True:
            tok = self.current()
            if tok.type == TokenType.STAR:
                self.advance()
                right = self.parse_unary()
                left = BinaryOp(left=left, op='*', right=right, line=tok.line, col=tok.col)
            elif tok.type == TokenType.SLASH:
                self.advance()
                right = self.parse_unary()
                left = BinaryOp(left=left, op='/', right=right, line=tok.line, col=tok.col)
            elif tok.type == TokenType.PERCENT:
                self.advance()
                right = self.parse_unary()
                left = BinaryOp(left=left, op='%', right=right, line=tok.line, col=tok.col)
            else:
                break
        return left

    def parse_unary(self) -> Expression:
        tok = self.current()
        if tok.type == TokenType.BANG:
            self.advance()
            operand = self.parse_unary()
            return UnaryOp(op='!', operand=operand, line=tok.line, col=tok.col)
        if tok.type == TokenType.TILDE:
            self.advance()
            operand = self.parse_unary()
            return UnaryOp(op='~', operand=operand, line=tok.line, col=tok.col)
        if tok.type == TokenType.MINUS:
            # Unary minus — only if followed by a number or expression
            # Must not consume the '-' that is an instance method prefix
            next_tok = self.peek(1)
            # another prefix operator may follow (`- -1`, `-~x`), as it
            # may after `!` and `~`.
            if next_tok.type in (TokenType.INTEGER, TokenType.FLOAT, TokenType.IDENTIFIER,
                                  TokenType.SELF, TokenType.LPAREN, TokenType.LBRACKET,
                                  TokenType.MINUS, TokenType.TILDE):
                self.advance()
                operand = self.parse_unary()
                return UnaryOp(op='-', operand=operand, line=tok.line, col=tok.col)
        return self.parse_postfix()

    def parse_postfix(self) -> Expression:
        expr = self.parse_primary()
        while True:
            if self.check(TokenType.DOT):
                _dot = self.advance()
                # `.?prop` — a nil-guarded hop: if the receiver is null the chain
                # short-circuits to null. (A plain `.prop` is unguarded.)
                opt = bool(self.match(TokenType.QUESTION))
                prop = self.take_word()
                expr = DotAccess(receiver=expr, property_name=prop, optional=opt, line=expr.line, col=expr.col,
                                 dot_line=getattr(_dot, "line", 0) or 0, dot_col=getattr(_dot, "col", 0) or 0)
            elif self.check(TokenType.QUESTION_DOT):
                # `recv?.prop` is retired — the optional operator is a prefix now:
                # write `recv.?prop`. The token is still lexed (a tombstone) so a
                # stray `?.` gets this clear message rather than a cryptic ternary
                # parse failure. `yeet migrate` rewrites `?.` → `.?` automatically.
                raise ParseError(
                    "'?.' is retired; write '.?' instead (e.g. `recv.?prop`) — "
                    "run `yeet migrate` to convert", self.current())
            else:
                break
        return expr

    def _build_interpolation(self, tok) -> Expression:
        """Build an InterpolatedString from a FSTRING token's parts. Literal
        chunks become StringLiteral; each {slot} is parsed from the tokens the
        lexer already produced for it (an InterpExpr part carries them in
        ``.tokens``), so the slot is never re-lexed here — which is what lets the
        native parser handle interpolation too. A stale lexer that attached no
        tokens is still handled by lexing the slot source as a fallback."""
        built = []
        for part in tok.value:
            if part[0] == 'lit':
                built.append(('lit', StringLiteral(value=part[1], line=tok.line, col=tok.col)))
            else:  # ('expr', source, line, col) — an InterpExpr carrying .tokens
                src = part[1]
                sub_tokens = getattr(part, 'tokens', None)
                if not sub_tokens:
                    from .lexer import Lexer  # lazy import to avoid an import cycle
                    try:
                        sub_tokens = Lexer(src).tokenize()
                    except Exception as e:
                        raise ParseError(f"malformed expression in interpolation slot {{{src}}}: {e}", tok)
                sub = Parser(sub_tokens)
                expr = sub.parse_expression()
                leftover = [t for t in sub.tokens[sub.pos:] if t.type != TokenType.EOF]
                if leftover:
                    raise ParseError(f"interpolation slot must be a single expression: {{{src}}}", tok)
                # the slot's tokens carry SLOT-RELATIVE positions (line 1,
                # col 1 = the slot's first character — the lexer goldens pin that), so
                # every node parsed from them pointed at line 1 of the FILE: a null-send
                # error inside $"…{[t at:"n"] intValue}…" was reported at line 1, col 1.
                # Rebase the subtree onto the slot's own position in the source. (The
                # native parser does the same by rebasing the slot's tokens as it reads
                # the FEXPR group — yeet_parser/src/Tokens.yeet.)
                slot_line = part[2] if len(part) > 2 and part[2] else tok.line
                slot_col = part[3] if len(part) > 3 and part[3] else tok.col
                _rebase_positions(expr, slot_line, slot_col)
                built.append(('expr', expr))
        return InterpolatedString(parts=built, line=tok.line, col=tok.col)

    def parse_primary(self) -> Expression:
        tok = self.current()

        if tok.type == TokenType.INTEGER:
            self.advance()
            return IntLiteral(value=int(tok.value), line=tok.line, col=tok.col)
        if tok.type == TokenType.FLOAT:
            self.advance()
            _fv = float(tok.value)
            # row 3: a float literal that overflows a 64-bit
            # double (`1e400`) parsed to +inf and leaked g++'s "'inf' was not
            # declared … did you mean 'ynf'". Reject it here, in the parser, so the
            # diagnostic is identical whichever lexer backend tokenized it.
            # (Underflow — `1e-400` — is a valid 0.0 and left alone.)
            if _fv in (float('inf'), float('-inf')):
                raise ParseError(
                    f"Float literal out of range for Float (a 64-bit double): {tok.value}",
                    tok)
            return FloatLiteral(value=_fv, line=tok.line, col=tok.col)
        if tok.type == TokenType.STRING:
            self.advance()
            return StringLiteral(value=tok.value, line=tok.line, col=tok.col)
        if tok.type == TokenType.FSTRING:
            self.advance()
            return self._build_interpolation(tok)
        if tok.type == TokenType.TRUE:
            self.advance()
            return BoolLiteral(value=True, line=tok.line, col=tok.col)
        if tok.type == TokenType.FALSE:
            self.advance()
            return BoolLiteral(value=False, line=tok.line, col=tok.col)
        if tok.type == TokenType.NULL:
            self.advance()
            return NullLiteral(line=tok.line, col=tok.col)
        if tok.type == TokenType.SELF:
            self.advance()
            return SelfExpr(line=tok.line, col=tok.col)
        if tok.type == TokenType.SUPER:
            self.advance()
            return SuperExpr(line=tok.line, col=tok.col)
        if tok.type == TokenType.LPAREN:
            self.advance()
            saved, self._enum_literal_ok = self._enum_literal_ok, True
            try:
                expr = self.parse_expression()
            finally:
                self._enum_literal_ok = saved
            self.expect(TokenType.RPAREN)
            return expr
        if tok.type == TokenType.LBRACKET:
            return self._delimited(self.parse_bracket_expr, at_prefixed=False)
        if tok.type == TokenType.IDENTIFIER:
            # Enum literal: Name { caseName: { ... } } or Name { caseName }
            # Token sequence: name '{' name (':' | '}'). The shape is the literal's
            # alone — except straight after `match` / `repeat`, where a block
            # follows the expression (_parse_block_header_expression).
            if (self._enum_literal_ok and
                self.peek(1).type == TokenType.LBRACE and
                self.peek(2).type == TokenType.IDENTIFIER and
                self.peek(3).type in (TokenType.COLON, TokenType.RBRACE)):
                return self.parse_enum_literal()
            # Any other bare name: a value or a type — decided by lookup, after
            # parsing (resolve_names.py), not here and not by its first letter.
            self.advance()
            return NameExpr(name=tok.value, line=tok.line, col=tok.col)

        if tok.type == TokenType.AT:
            nxt = self.peek(1).type
            if nxt == TokenType.LBRACKET:
                self.advance()  # consume @ ; @[...] must be an array literal
                return self._delimited(self.parse_bracket_expr, at_prefixed=True)
            if nxt == TokenType.LBRACE:
                return self._delimited(self.parse_keyed_literal)
            raise ParseError(
                "'@' here must begin an array (@[...]) or tree/map (@{...}) literal; "
                "closures are only valid as message arguments", tok)

        raise ParseError(f"Unexpected token in expression", tok)

    def _delimited(self, parse, **kw):
        """Parse something that sits inside its own brackets: an enum literal is
        allowed there whatever the enclosing position was."""
        saved, self._enum_literal_ok = self._enum_literal_ok, True
        try:
            return parse(**kw)
        finally:
            self._enum_literal_ok = saved

    def parse_enum_literal(self) -> EnumLiteral:
        """
        Parse: TypeName { caseName { field: val, field: val } }
               TypeName { caseName }
        """
        tok = self.current()
        type_name = self.expect_name("an enum name").value
        self.expect(TokenType.LBRACE)
        case_name = self.take_word()  # identifier — the case name
        fields = []
        if self.check(TokenType.COLON):
            # Associated values block: caseName: { field: val, ... }
            self.advance()  # consume :
            self.expect(TokenType.LBRACE)
            while not self.check(TokenType.RBRACE) and not self.at_end():
                field_name = self.take_word()
                self.expect(TokenType.COLON)
                field_value = self.parse_expression()
                fields.append(EnumLiteralField(name=field_name, value=field_value))
                self.match(TokenType.COMMA)
            self.expect(TokenType.RBRACE)
        self.expect(TokenType.RBRACE)
        return EnumLiteral(type_name=type_name, case_name=case_name, fields=fields,
                           line=tok.line, col=tok.col)

    def parse_keyed_literal(self) -> Expression:
        """
        Parse @{ "key": value, ... }  ->  DataTree literal (':' separator).
        Keys are string literals; nested @[...] and @{...} are allowed as values.
        (Map literals via '->' arrive in a following increment.)
        """
        start = self.current()
        self.expect(TokenType.AT)
        self.expect(TokenType.LBRACE)
        pairs = []
        if self.check(TokenType.RBRACE):
            self.advance()
            return DataTreeLiteral(pairs=pairs, line=start.line, col=start.col)
        while not self.check(TokenType.RBRACE) and not self.at_end():
            key_tok = self.expect(TokenType.STRING)
            key_node = StringLiteral(value=key_tok.value, line=key_tok.line, col=key_tok.col)
            if not self.check(TokenType.COLON):
                raise ParseError("expected ':' after key in @{ ... } literal", self.current())
            self.advance()  # consume :
            value = self.parse_expression()
            pairs.append(DataTreePair(key=key_node, value=value,
                                      line=key_tok.line, col=key_tok.col))
            if not self.match(TokenType.COMMA):
                break
        self.expect(TokenType.RBRACE)
        return DataTreeLiteral(pairs=pairs, line=start.line, col=start.col)

    def parse_bracket_expr(self, at_prefixed: bool = False) -> Expression:
        """
        Parse a message send [receiver message:arg ...] or an array literal.

        `at_prefixed` records whether an '@' preceded the '[' (the caller saw `@[`).
        The '@' is a promise about which of the two this is, and it is enforced:
          - array-literal contents ([], [x], [x, y, ...]) are legal ONLY with `@[`;
            a bare `[ ... ]` array literal is rejected (write `@[ ... ]`).
          - message-send contents ([recv sel ...]) are legal ONLY without '@';
            an `@[ ... ]` that turns out to hold a message send is rejected — the
            '@' promised an array, so we honour it rather than ignore it.
        Commas inside [] exclusively mean array literal — never variadic args.
        """
        start_tok = self.expect(TokenType.LBRACKET)
        # `[?recv sel:arg]` — a nil-guarded send: if recv is null the whole send
        # yields null and the result type becomes optional. The `?` sits right
        # after `[` (before the receiver, which may itself be a bracket), the one
        # spot that can't be mistaken for the ternary operator.
        optional_send = bool(self.match(TokenType.QUESTION))
        _opt_not_array_msg = (
            "`?` marks a nil-guarded message send `[?recv sel]`; it can't precede "
            "an array literal"
        )
        _bare_array_msg = (
            "array literals are written `@[...]`; a bare `[ ... ]` is parsed as a "
            "message send, not an array"
        )
        _at_not_array_msg = (
            "`@[...]` is an array literal and cannot contain a message send; remove "
            "the `@` to send a message, or give comma-separated array elements"
        )

        # Empty array: []  (array outcome — legal only with @[)
        if self.check(TokenType.RBRACKET):
            if optional_send:
                raise ParseError(_opt_not_array_msg, start_tok)
            if not at_prefixed and self.reject_bare_arrays:
                raise ParseError(_bare_array_msg, start_tok)
            self.advance()
            return ArrayLiteral(elements=[], line=start_tok.line, col=start_tok.col)

        first = self.parse_expression()

        # Comma → array literal  (array outcome — legal only with @[)
        if self.check(TokenType.COMMA):
            if optional_send:
                raise ParseError(_opt_not_array_msg, start_tok)
            if not at_prefixed and self.reject_bare_arrays:
                raise ParseError(_bare_array_msg, start_tok)
            elements = [first]
            while self.match(TokenType.COMMA):
                if self.check(TokenType.RBRACKET):
                    break
                elements.append(self.parse_expression())
            self.expect(TokenType.RBRACKET)
            return ArrayLiteral(elements=elements, line=start_tok.line, col=start_tok.col)

        # ] → single-element array literal: [x]
        # Exception: if `first` is a binary operation (e.g. [cur + 1]) this is
        # almost certainly a mistake — the user meant [(cur + 1) message].
        # A BinaryOp has no selector following it, so it can't be a message send,
        # and it makes no sense as a deliberate single-element array.  Raise a
        # clear error rather than silently producing a wrong array literal.
        if self.check(TokenType.RBRACKET):
            if optional_send:
                raise ParseError(_opt_not_array_msg, start_tok)
            from .ast_nodes import BinaryOp
            # Reject [a + b], [a - b], [a * b], [a / b] as bare bracket expressions —
            # these are never valid array literals (who makes a 1-element int array of
            # an arithmetic result?) and silently mis-parse nested sends like
            # [[x + 1] toString].  Comparisons and logical ops ARE valid array elements
            # (e.g. formatWith:[now.timestamp > 0]) so we leave those alone.
            _arith_ops = {'+', '-', '*', '/', '%'}
            if isinstance(first, BinaryOp) and first.op in _arith_ops:
                raise ParseError(
                    f"'[a {first.op} b]' is not valid syntax — arithmetic expressions "
                    f"cannot be message receivers or single-element array literals.  "
                    f"Did you mean '[(a {first.op} b) message]'?",
                    start_tok
                )
            # single-element array outcome — legal only with @[
            if not at_prefixed and self.reject_bare_arrays:
                raise ParseError(_bare_array_msg, start_tok)
            self.advance()
            return ArrayLiteral(elements=[first], line=start_tok.line, col=start_tok.col)

        # Otherwise: message-send outcome — legal only WITHOUT '@'.
        # An `@[` that reaches here promised an array but holds a message send.
        if at_prefixed and self.reject_bare_arrays:
            raise ParseError(_at_not_array_msg, start_tok)
        parts = self.parse_message_parts()
        self.expect(TokenType.RBRACKET)

        return MessageSend(receiver=first, parts=parts, optional=optional_send,
                           line=start_tok.line, col=start_tok.col)

    def parse_message_parts(self) -> List[MessagePart]:
        """
        Parse the message parts after the receiver.
        Handles: unary (just a name), keyword (name:arg ...), and closures.

        Closure syntax:
            forEach:@(Animal)animal do:{ ... }
            forEach:@(Animal)animal with:<captures> do:{ ... }

        The @ marker signals a closure element binding. The with: and do:
        keywords are part of the closure definition. All pieces are assembled
        into a single ClosureExpr on the forEach: message part.

        IMPORTANT: No commas inside message sends. Commas are exclusively for
        array literals.
        """
        parts = []

        tok = self.current()

        # Unary message: [receiver messageName]
        # Check if next token is a name-like token followed by ]
        UNARY_SELECTOR_TOKENS = {
            TokenType.IDENTIFIER, TokenType.INIT, TokenType.REPEAT,
        }
        if tok.type in UNARY_SELECTOR_TOKENS and self.peek(1).type == TokenType.RBRACKET:
            name = self.take_word()
            parts.append(MessagePart(selector=name))
            return parts

        # Tokens that can be used as message selectors — includes keywords
        # that could also be method names (e.g., repeat:, contains:, remove:)
        SELECTOR_TOKENS = {
            TokenType.IDENTIFIER, TokenType.INIT,
            TokenType.DO, TokenType.WITH,
            TokenType.CATCH, TokenType.REPEAT, TokenType.RETURN,
            TokenType.BREAK, TokenType.CONTINUE,
            TokenType.AS, TokenType.IN, TokenType.IMPORT,
        }

        # the closure this send has opened (`@(Type)name` / `@with:<…>`)
        # and not yet given its body. While one is open, the `do:` / `async:` that follows is
        # ITS body and must be a block. Before, `[xs forEach:@(Int)x do:5]` parsed `5` as an
        # ordinary argument, the assembly below found no body, and the send compiled to a
        # closure that ran nothing (`do:[self save]` never called save) — or reached g++
        # (`do:x * 2`), or crashed the code generator (`[btn onClick:@(UIEvent)e do:160]`).
        open_closure_tok = None

        # Keyword message(s)
        while not self.check(TokenType.RBRACKET) and not self.at_end():
            tok = self.current()

            if tok.type in SELECTOR_TOKENS or self._at_keyword_selector():
                selector = self.take_word()
                self.expect(TokenType.COLON)

                if (open_closure_tok is not None and selector in ('do', 'async')
                        and not self.check(TokenType.LBRACE)):
                    raise ParseError(
                        f"a closure's body is a block: '{selector}:' must be followed by '{{ ... }}' "
                        f"— write '{selector}:{{ ... }}' with the statements inside (a value is "
                        f"given back with 'return', e.g. '{selector}:{{ return x * 2; }}')",
                        self.current())

                # @ marker — closure element binding: selector:@(Type)name
                # or captureless callback: selector:@with:<captures> do:{}
                # Only @( and @with are closures; @[ and @{ are literal arguments
                # and fall through to the normal argument expression parse below.
                if self.check(TokenType.AT) and self.peek(1).type in (TokenType.LPAREN, TokenType.WITH):
                    self.advance()  # consume @
                    # @with:<captures> — captureless Do block (no bound element)
                    if self.current().type == TokenType.WITH:
                        # Emit a bare closure stub with no param — captures + body
                        # will be assembled in post-processing
                        stub = ClosureExpr(param_name=None, param_type=None,
                                           line=tok.line, col=tok.col)
                        parts.append(MessagePart(selector=selector, argument=stub))
                        open_closure_tok = open_closure_tok or tok
                    else:
                        # @(Type)name — bound element closure
                        self.expect(TokenType.LPAREN)
                        param_type = self.parse_type_annotation()
                        self.expect(TokenType.RPAREN)
                        param_name = self.take_word()
                        closure = ClosureExpr(param_name=param_name, param_type=param_type,
                                              line=tok.line, col=tok.col)
                        parts.append(MessagePart(selector=selector, argument=closure))
                        open_closure_tok = open_closure_tok or tok
                # Second closure param without @: compare:(Type)name or ancestors:(Type)name
                elif selector in ('compare', 'ancestors') and self.check(TokenType.LPAREN):
                    self.advance()  # consume (
                    param_type = self.parse_type_annotation()
                    self.expect(TokenType.RPAREN)
                    param_name = self.take_word()
                    stub = ClosureExpr(param_name=param_name, param_type=param_type,
                                       line=tok.line, col=tok.col)
                    parts.append(MessagePart(selector=selector, argument=stub))
                # Closure body: do:{ ... } (consumed as part of closure assembly). ONLY after the
                # `do:` keyword: a closure argument begins with `@` — `@(Type)name [with:<…>] do:{}`,
                # or `@with:<…> do:{}` when there is nothing to bind — and the `do:` part belongs to
                # that closure, which is why one send carries one closure. A bare block after any
                # other keyword (`[c executeThen:{ … }]`, `[self didThrow:{ … }]`) used to parse
                # here as a closure with neither `@` nor `do:`; it is a parse error
                #the fix is in the message.
                elif self.check(TokenType.LBRACE):
                    if selector not in ('do', 'async'):
                        raise ParseError(
                            f"a bare '{{' after '{selector}:' — a closure argument begins with '@': write "
                            f"'{selector}:@(Type)name do:{{ ... }}' to bind a parameter, or "
                            f"'{selector}:@with:<captures> do:{{ ... }}' when there is nothing to bind "
                            f"(the 'do:'/'async:' belongs to the closure)", tok)
                    self.advance()
                    body = self.parse_block()
                    self.expect(TokenType.RBRACE)
                    # `async:{...}` marks a body that runs on another lane; `do:{...}` is synchronous.
                    closure = ClosureExpr(body=body, is_async=(selector == 'async'),
                                          line=tok.line, col=tok.col)
                    parts.append(MessagePart(selector=selector, argument=closure))
                    open_closure_tok = None
                # Capture list: with:<captures>
                elif self.check(TokenType.LANGLE):
                    captures = self.parse_capture_list()
                    # Store captures temporarily — will be attached to closure in post-processing
                    parts.append(MessagePart(selector=selector, argument=None))
                    parts[-1]._captures = captures
                else:
                    arg = self.parse_expression()
                    parts.append(MessagePart(selector=selector, argument=arg))
            # [Int: 42] style construction
            elif tok.type == TokenType.COLON:
                self.advance()
                arg = self.parse_expression()
                parts.append(MessagePart(selector="", argument=arg))
            else:
                break

        if open_closure_tok is not None:
            raise ParseError(
                "this closure has no body: a closure argument ends with 'do:{ ... }' "
                "(or 'async:{ ... }' for a body that runs on another lane)", open_closure_tok)

        # Post-process: assemble closure from its parts
        # Pattern: forEach:@closure  [with:<captures>]  do:{body}
        # The @closure part has param_name and param_type set.
        # with: part has _captures. do: part has a ClosureExpr with body.
        # Merge captures and body into the @closure.
        self._assemble_closure_parts(parts)

        return parts

    def _assemble_closure_parts(self, parts: List[MessagePart]):
        """
        Post-process message parts to assemble closure definitions.
        Finds the @-marked closure, attaches captures from with: and body from do:.
        Removes the with: and do: parts from the message part list.

        Also handles two-parameter comparator closures:
            sortedBy:@(T)a compare:(T)b do:{ ... }
        The compare: part's (Type)name binding becomes param2 on the first closure.
        """
        closure_part = None
        closure_part_idx = None
        compare_idx = None
        captures_idx = None
        do_idx = None

        for i, part in enumerate(parts):
            if part.selector in ('compare', 'ancestors') and isinstance(part.argument, ClosureExpr) and part.argument.param_name is not None:
                # compare:(Type)name / ancestors:(Type)name — second closure param, no @ sigil
                compare_idx = i
            elif (isinstance(part.argument, ClosureExpr) and part.argument.param_name is None
                  and not part.argument.body and closure_part is None):
                # Captureless @with:<> closure stub (no bound element, not yet assembled). It is
                # the FIRST closure-shaped part of the send; its selector may be anything, `do:`
                # included (`[OS after:1 do:@with:<flag> do:{ … }]`).
                closure_part = part
                closure_part_idx = i
            elif part.selector in ('do', 'async') and isinstance(part.argument, ClosureExpr) and part.argument.param_name is None:
                # The body part — recognised by coming AFTER the closure it belongs to. An EMPTY
                # `do:{ }` body has the stub's shape (no param, no body) and used to be mistaken
                # for one when no stub preceded it… and, worse, when one did: the do: part was
                # then never folded in, the send became `offload:with:do:`, and the C++ step failed
                # on a selector `offload_do` that exists nowhere.
                do_idx = i
            elif isinstance(part.argument, ClosureExpr) and part.argument.param_name is not None:
                if closure_part is None:
                    # First @-marked closure definition (with bound element)
                    closure_part = part
                    closure_part_idx = i
            elif hasattr(part, '_captures'):
                captures_idx = i

        if closure_part is not None:
            # Attach second param from compare: part
            if compare_idx is not None:
                compare_closure = parts[compare_idx].argument
                closure_part.argument.param2_name = compare_closure.param_name
                closure_part.argument.param2_type = compare_closure.param_type

            # Attach captures
            if captures_idx is not None:
                closure_part.argument.captures = parts[captures_idx]._captures
                delattr(parts[captures_idx], '_captures')
            # Attach body from do:/async: (and carry which keyword introduced it)
            if do_idx is not None:
                closure_part.argument.body = parts[do_idx].argument.body
                closure_part.argument.is_async = parts[do_idx].argument.is_async

            # Remove the compare:, with:, and do: parts — they've been merged into the closure
            to_remove = []
            if compare_idx is not None:
                to_remove.append(compare_idx)
            if captures_idx is not None:
                to_remove.append(captures_idx)
            if do_idx is not None:
                to_remove.append(do_idx)
            for idx in sorted(to_remove, reverse=True):
                parts.pop(idx)


    def parse_capture_list(self) -> List[CaptureItem]:
        """Parse a closure's capture list:

            capture_list := '<' [ capture (',' capture)* ] '>'
            capture      := [ 'weak' | 'copy' ] name [ 'as' IDENTIFIER ]
            name         := IDENTIFIER | 'self'

        The ownership qualifier leads because it describes the captured thing, not
        the alias: no qualifier = a strong (owning) capture; `weak` = a non-owning
        capture (cycle break); `copy` = a detached snapshot (D21). Both apply to any
        capture; `self` still requires an alias. Everything else is a parse error
        with the fix in the message: a bare `self` (the body's `self` is the
        closure's own object, so the enclosing one must be named), `name = expr`
        (not capture syntax — `as` is the alias form), and any non-name token.
        `copy` stays a normal identifier elsewhere — it is the qualifier only when
        it directly precedes a capture name.
        """
        self.expect(TokenType.LANGLE)
        captures: List[CaptureItem] = []
        while not self.check(TokenType.RANGLE) and not self.at_end():
            captures.append(self._parse_capture_item())
            if self.match(TokenType.COMMA):
                if self.check(TokenType.RANGLE):
                    raise ParseError("trailing ',' in capture list", self.current())
                continue
            if not self.check(TokenType.RANGLE):
                raise ParseError("expected ',' or '>' after a capture", self.current())
        self.expect(TokenType.RANGLE)
        return captures

    def _parse_capture_item(self) -> CaptureItem:
        # `[weak|copy] name [as alias]` — the qualifier binds to the captured thing (so it leads),
        # the alias is the body-local name. weak = non-owning (cycle break); copy = detached snapshot.
        # `weak` is a keyword (WEAK token); `copy` stays a normal identifier elsewhere, so it is the
        # qualifier only when it directly precedes a capture name (an IDENTIFIER or `self`).
        weak = self.match(TokenType.WEAK) is not None
        copy = False
        if not weak and self.check(TokenType.IDENTIFIER) and self.current().value == "copy" \
                and self.peek(1).type in (TokenType.IDENTIFIER, TokenType.SELF):
            self.advance()
            copy = True
        tok = self.current()
        if tok.type == TokenType.SELF:
            self.advance()
            if not self.match(TokenType.AS):
                raise ParseError(
                    "a closure's `self` is the closure's own object; name the enclosing "
                    "object instead: with:<self as app>", tok)
            alias_tok = self.current()
            if alias_tok.type != TokenType.IDENTIFIER:
                raise ParseError("expected a name after `self as`", alias_tok)
            self.advance()
            return CaptureItem(name="self", alias=alias_tok.value, weak=weak, copy=copy)
        if tok.type != TokenType.IDENTIFIER:
            raise ParseError(
                "a capture is a local's name, `name as alias`, or `self as alias`, "
                "optionally led by `weak` or `copy`", tok)
        self.advance()
        if self.check(TokenType.EQUALS):
            raise ParseError(
                f"'=' is not capture syntax; a capture is named with `as`: "
                f"with:<self as {tok.value}>", self.current())
        alias = None
        if self.match(TokenType.AS):
            alias_tok = self.current()
            if alias_tok.type != TokenType.IDENTIFIER:
                raise ParseError("expected a name after `as`", alias_tok)
            self.advance()
            alias = alias_tok.value
        return CaptureItem(name=tok.value, alias=alias, weak=weak, copy=copy)

