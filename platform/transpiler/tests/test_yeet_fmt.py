"""
test_yeet_fmt.py — the five test families from ruleset §7 / plan §6.

Lives at platform/transpiler/tests/. The repo's demos/ tree is the golden corpus
(made conformant once with `yeet fmt -w demos/`). Non-normalising fixtures guard
the pass-through rules (R2/R7/R8), banner comments and `// fmt: off` so a future
change can't start "tidying" them.
"""
from __future__ import annotations
import glob
import os
import sys

import pytest

# Make the transpiler package importable however pytest is invoked.
_HERE = os.path.dirname(os.path.abspath(__file__))
_TRANSPILER = os.path.dirname(_HERE)
_PLATFORM = os.path.dirname(_TRANSPILER)
for _p in (_PLATFORM, _TRANSPILER):
    if _p not in sys.path:
        sys.path.insert(0, _p)

try:
    from transpiler.yeet_fmt_engine import format, FormatOptions
    from transpiler.yeet_trivia import tokenize_with_trivia
except ImportError:  # pragma: no cover
    from yeet_fmt_engine import format, FormatOptions
    from yeet_trivia import tokenize_with_trivia

OPTS = FormatOptions()
FIXTURES = os.path.join(_HERE, "fixtures")


def _repo_root():
    """Walk up until a directory containing `demos/` is found."""
    d = _HERE
    while d != os.path.dirname(d):
        if os.path.isdir(os.path.join(d, "demos")):
            return d
        d = os.path.dirname(d)
    return None


def _demo_files():
    root = _repo_root()
    if not root:
        return []
    return sorted(glob.glob(os.path.join(root, "demos", "**", "*.yeet"), recursive=True))


@pytest.mark.parametrize("path", _demo_files())
def test_golden_demos_are_fixedpoints(path):
    """Conformant code must come out unchanged (proves fmt leaves good code alone —
    the property that drives adoption). Valid once `yeet fmt -w demos/` has run."""
    src = open(path, encoding="utf-8").read()
    ok, out, err = format(src, OPTS)
    assert ok, f"{path}: {err}"
    assert out == src, f"{path}: formatter changed already-conformant code"


@pytest.mark.parametrize("path", _demo_files())
def test_idempotence(path):
    src = open(path, encoding="utf-8").read()
    ok, once, _ = format(src, OPTS)
    assert ok
    ok2, twice, _ = format(once, OPTS)
    assert ok2 and twice == once, f"{path}: format not idempotent"


@pytest.mark.parametrize("path", _demo_files())
def test_meaning_and_comments_preserved(path):
    """Re-lex guard: non-whitespace tokens AND comment sequence identical in/out."""
    src = open(path, encoding="utf-8").read()
    ok, out, _ = format(src, OPTS)
    assert ok
    a, b = tokenize_with_trivia(src), tokenize_with_trivia(out)
    sig = lambda t: [x.type.name for x in t.tokens if x.type.name not in ("NEWLINE", "EOF")]
    assert sig(a) == sig(b), f"{path}: token stream changed"
    assert [(c.kind, c.text) for c in a.comments] == [(c.kind, c.text) for c in b.comments], \
        f"{path}: comment stream changed"


@pytest.mark.parametrize("path", sorted(glob.glob(os.path.join(FIXTURES, "preserve", "*.yeet"))))
def test_pass_through_untouched(path):
    """R2 grouping, R7 hand-split booleans, R8 decls, banner comments, // fmt: off."""
    src = open(path, encoding="utf-8").read()
    ok, out, _ = format(src, OPTS)
    assert ok and out == src, f"{path}: formatter altered a pass-through fixture"


@pytest.mark.parametrize("path", sorted(glob.glob(os.path.join(FIXTURES, "badparse", "*.yeet"))))
def test_parse_failure_is_nondestructive(path):
    src = open(path, encoding="utf-8").read()
    ok, out, err = format(src, OPTS)
    assert not ok and out is None and err


# --- R3 message-send wrapping / colon alignment --------------------------------
# fixtures/format/<name>.in.yeet  -> expected fixtures/format/<name>.out.yeet
_FORMAT_INPUTS = sorted(glob.glob(os.path.join(FIXTURES, "format", "*.in.yeet")))


@pytest.mark.parametrize("path", _FORMAT_INPUTS)
def test_format_matches_expected(path):
    """format(input) == the committed expected output (locks exact R3 reflow)."""
    src = open(path, encoding="utf-8").read()
    expected = open(path.replace(".in.yeet", ".out.yeet"), encoding="utf-8").read()
    ok, out, err = format(src, OPTS)
    assert ok, f"{path}: {err}"
    assert out == expected, f"{path}: output != expected\n--- got ---\n{out}"


@pytest.mark.parametrize("path", _FORMAT_INPUTS)
def test_format_output_is_fixedpoint(path):
    """The expected output must itself be a fixed point (idempotent reflow)."""
    expected = open(path.replace(".in.yeet", ".out.yeet"), encoding="utf-8").read()
    ok, out, err = format(expected, OPTS)
    assert ok and out == expected, f"{path}: expected output is not a fixed point"


def _first_top_level_colon_col(line):
    """Column of the first colon on `line` that is not inside (), [] or a string.
    Returns None if the line has no such colon (not a keyword line)."""
    depth = 0
    in_str = False
    esc = False
    for k, ch in enumerate(line):
        if in_str:
            if esc:
                esc = False
            elif ch == "\\":
                esc = True
            elif ch == '"':
                in_str = False
            continue
        if ch == '"':
            in_str = True
        elif ch in "([":
            depth += 1
        elif ch in ")]":
            depth -= 1
        elif ch == ":" and depth == 0:
            return k
    return None


@pytest.mark.parametrize("path", _FORMAT_INPUTS)
def test_wrapped_send_colons_are_aligned(path):
    """Every keyword colon in a wrapped send block — the first keyword included —
    shares one column. Computed from the output, so it can't silently rot."""
    expected = open(path.replace(".in.yeet", ".out.yeet"), encoding="utf-8").read()
    lines = expected.split("\n")
    # Collect contiguous runs of keyword-bearing lines that span >1 line (a wrap).
    runs, cur = [], []
    for ln in lines:
        if _first_top_level_colon_col(ln) is not None and ("[" in ln or ln.strip()[:1].isalpha()):
            cur.append(ln)
        else:
            if len(cur) > 1:
                runs.append(cur)
            cur = []
    if len(cur) > 1:
        runs.append(cur)
    for run in runs:
        cols = {_first_top_level_colon_col(ln) for ln in run}
        assert len(cols) == 1, (
            f"{path}: colons not aligned in wrapped send: columns {sorted(cols)}\n"
            + "\n".join(run)
        )
