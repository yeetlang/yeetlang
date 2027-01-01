"""
yeet_fmt_engine.py — the pure formatting engine.

    format(source, opts) -> (ok, formatted_text_or_None, error_or_None)

Pure: no filesystem, no filename, no cursor. Deterministic, idempotent,
meaning-preserving. The CLI (yeet_fmt_cli.py) and any editor wrap this; they add
no formatting logic of their own.

See yeet_fmt_rules.py for why the transform operates on source text (the compiler
lexer decodes string values and carries no per-token offsets), while the real
lexer stays the single source of truth for comments and the meaning guard.
"""
from __future__ import annotations
from dataclasses import dataclass
from typing import List, Optional, Tuple

try:  # package (transpiler.*) or top-level (tests run in this dir)
    from transpiler.yeet_trivia import tokenize_with_trivia
    from transpiler.lexer import Lexer, LexerError
    from transpiler.parser import Parser, ParseError
    from transpiler import yeet_fmt_rules as rules
except ImportError:  # pragma: no cover
    from yeet_trivia import tokenize_with_trivia
    from lexer import Lexer, LexerError
    from parser import Parser, ParseError
    import yeet_fmt_rules as rules


@dataclass
class FormatOptions:
    indent_width: int = 4
    use_tabs: bool = False
    line_width: int = 160   # ratified width


class FormatterBug(AssertionError):
    """Raised when the meaning guard trips — the formatter changed a non-whitespace
    token or a comment. Never silently emitted; the CLI treats it as 'do not write'."""


# Ordered pipeline. Pass-through rules R2 (statement grouping) and R7 (boolean
# breaks) are absent by design — the engine simply doesn't transform those spans.
_PIPELINE = [
    rules.expand_blocks,            # R1
    rules.wrap_sends_and_decls,     # R3
    rules.wrap_arrays,              # R6
    rules.space_colons,             # R4
    rules.space_interpolation,      # R5
    rules.space_intra_line,         # R9
    rules.normalise_decl_spacing,   # R8
    rules.collapse_blank_lines,     # R10
    rules.comments_and_hygiene,     # R11
]


def format(source: str, opts: FormatOptions = FormatOptions()
           ) -> Tuple[bool, Optional[str], Optional[str]]:
    """Returns (ok, formatted_text, error). On parse failure: (False, None, msg),
    and the caller must leave the original untouched."""
    # 1. Parse gate — exactly what the compiler front end accepts. If it does not
    #    lex+parse, emit nothing (non-destructive contract).
    try:
        tokens = Lexer(source).tokenize()
        Parser(tokens).parse()
    except (LexerError, ParseError) as e:
        return (False, None, str(e))
    except RecursionError:
        return (False, None, "input nested too deeply to parse")

    # 2. Transform source text through the rule pipeline (honouring // fmt: off).
    out = _run_pipeline(source, opts)

    # 3. Meaning guard: re-lex both; non-whitespace tokens AND comments must match.
    _assert_meaning_preserved(source, out)
    return (True, out, None)


def _run_pipeline(source: str, opts: FormatOptions) -> str:
    if "// fmt: off" not in source:
        return _apply_rules(source, opts)
    # Segment into active / verbatim(off) line-blocks and format only active ones.
    out_segments = []
    active: List[str] = []
    off = False
    for line in source.split("\n"):
        stripped = line.strip()
        if not off and stripped == "// fmt: off":
            if active:
                out_segments.append(_apply_rules("\n".join(active), opts).rstrip("\n"))
                active = []
            out_segments.append(line)
            off = True
            continue
        if off:
            out_segments.append(line)
            if stripped == "// fmt: on":
                off = False
            continue
        active.append(line)
    if active:
        out_segments.append(_apply_rules("\n".join(active), opts).rstrip("\n"))
    result = "\n".join(out_segments)
    if not result.endswith("\n"):
        result += "\n"
    return result


def _apply_rules(text: str, opts: FormatOptions) -> str:
    for rule in _PIPELINE:
        text = rule(text, opts)
    return text


def _significant(source: str):
    """(token-type list without NEWLINE/EOF, comment (kind,text) list) via the real
    lexer — the single source of truth the guard compares."""
    triv = tokenize_with_trivia(source)
    toks = [t.type.name for t in triv.tokens if t.type.name not in ("NEWLINE", "EOF")]
    coms = [(c.kind, c.text) for c in triv.comments]
    return toks, coms


def _assert_meaning_preserved(src: str, out: str) -> None:
    """Re-tokenize both; assert identical non-whitespace token sequence AND
    identical comment sequence. Only possible because the trivia primitive makes
    comments visible (plan §0)."""
    st, sc = _significant(src)
    ot, oc = _significant(out)
    if st != ot:
        i = _first_diff(st, ot)
        raise FormatterBug(f"token stream changed near index {i}: "
                           f"{st[max(0, i-2):i+3]} -> {ot[max(0, i-2):i+3]}")
    if sc != oc:
        i = _first_diff(sc, oc)
        raise FormatterBug(f"comment stream changed near index {i}: "
                           f"{sc[max(0, i-1):i+2]} -> {oc[max(0, i-1):i+2]}")


def _first_diff(a, b) -> int:
    for i in range(min(len(a), len(b))):
        if a[i] != b[i]:
            return i
    return min(len(a), len(b))
