"""
yeet_trivia.py — the shared comment/trivia primitive.

The compiler Lexer discards comments. `yeet fmt`, `yeet doc`, and the Guru `@how`
extractor all need them back, with positions. Rather than three private comment
scanners, this is the ONE place comments are recovered: it drives the real Lexer
in trivia-collecting mode (`collect_trivia=True`, a default-off, additive hook in
lexer.py — see the implementation plan §2), so there is never a second definition
of "what is a comment."

Assumption corrected vs. the original handoff: Yeet has BOTH `//` line comments
and `/* … */` (nestable) block comments (lexer.py::skip_block_comment). Both are
captured; `Comment.kind` distinguishes them.
"""
from __future__ import annotations
from dataclasses import dataclass
from typing import List, Optional

try:  # works imported as a package (transpiler.*) or top-level (tests in this dir)
    from transpiler.lexer import Lexer, LexerError
except ImportError:  # pragma: no cover
    from lexer import Lexer, LexerError


@dataclass
class Comment:
    """One comment, recovered with its source position (character offsets)."""
    text: str      # includes the leading `//` or the full `/*…*/`, excludes a trailing newline
    line: int      # 1-based line of the marker
    col: int       # 1-based column of the marker
    start: int     # char offset of the marker
    end: int       # char offset just past the comment
    kind: str      # 'line' or 'block'

    @property
    def is_doc(self) -> bool:
        """Exactly three slashes == doc comment. Four or more (`////` banners) is
        an ordinary comment (plan §0 banner carve-out). Line comments only; used
        by `doc`, not fmt."""
        if self.kind != "line":
            return False
        body = self.text.lstrip("/")
        return (len(self.text) - len(body)) == 3

    @property
    def is_annotation(self) -> bool:
        """`// @how:` and friends — the Guru extractor's hook."""
        return self.kind == "line" and self.text[2:].lstrip().startswith("@")


@dataclass
class Trivia:
    """Result of a trivia-aware lex: the normal token list plus the comments the
    compiler would have dropped. Tokens come from the real Lexer unchanged."""
    tokens: list            # List[lexer.Token] — parser-identical stream (incl. NEWLINE/EOF)
    comments: List[Comment]
    source: str


def tokenize_with_trivia(source: str) -> Trivia:
    """Single entry point for all three consumers. Drives the real Python lexer
    backend with the trivia hook on, so tokens are exactly what the parser sees
    and comments are recovered from the same scan. Raises LexerError on a lexing
    failure (the engine treats that as non-destructive parse failure)."""
    lx = Lexer(source)
    lx.collect_trivia = True
    tokens = lx._tokenize_python()   # force the Python backend so the hook runs
    comments = [Comment(t.text, t.line, t.col, t.start, t.end, t.kind) for t in lx.trivia]
    return Trivia(tokens=tokens, comments=comments, source=source)


def extract_comments(source: str) -> List[Comment]:
    """Just the comments — same single source of truth, for consumers that don't
    need the token stream (e.g. the Guru `@how` extractor)."""
    return tokenize_with_trivia(source).comments


# ---- attach helpers (shared by fmt's line model and doc's decl walker) ----

def leading_comments_of(comments: List[Comment], line: int) -> List[Comment]:
    """The contiguous run of own-line comments immediately above `line` (last one
    at line-1, each on its own consecutive line). doc uses this for `///` docs."""
    by_line = {c.line: c for c in comments}
    run: List[Comment] = []
    probe = line - 1
    while probe in by_line:
        run.append(by_line[probe])
        probe -= 1
    run.reverse()
    return run


def trailing_comment_on(comments: List[Comment], line: int) -> Optional[Comment]:
    """The `x = 1;  // note` comment sharing a code line, if any. Must stay on its
    line through all reflow (ruleset R11 / plan §3)."""
    for c in comments:
        if c.line == line:
            return c
    return None
