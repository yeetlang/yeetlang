# SPDX-License-Identifier: GPL-3.0-or-later
"""Category: transpile throughput.

Metric: what the native lexer, parser and ownership analyzer cost per unit of input —
instructions per line (exact) and lines per second (wall). The products are built from the
tree, standalone, on every run, so the number is the current sources', not an installed binary's.

Lexer and parser read a frozen corpus (workloads/transpile/corpus.yeet.txt: four real programs
from the tree, concatenated, 5 902 lines) and the same corpus repeated, which gives the two
input sizes a slope needs. The corpus is a snapshot: it does not move when the programs it
was taken from do. The facts pinned below are facts about that snapshot; if the language
changes so that the snapshot lexes or parses differently, the checksum fails and the corpus
(and these numbers) are refreshed on purpose.

The ownership analyzer reads a class graph, so its input is generated: groups of four classes
in a reference ring, each with a collection edge. Every group is independent, so the answer is
known by construction. See Ownership below for the sizes and why they are what they are.
"""
import json
import os

from .. import fingerprint, runner
from ..registry import FIXTURES, ScaledWorkload

CORPUS = os.path.join(FIXTURES, "transpile", "corpus.yeet.txt")
CORPUS_LINES = 5902
CORPUS_TOKENS = 56681            # tokens the lexer emits for one copy, EOF included

_T = fingerprint.TRANSPILER_DIR


def _corpus(k):
    with open(CORPUS, encoding="utf-8") as f:
        return f.read() * k


def _write(ctx, name, text):
    path = os.path.join(ctx.workdir, name)
    if not os.path.exists(path):
        with open(path, "w", encoding="utf-8", errors="surrogateescape") as f:
            f.write(text)
    return path


def _fail(name, why):
    raise runner.ChecksumMismatch(f"{name}: {why}")


class Lexer(ScaledWorkload):
    name, category, unit = "transpile.lexer", "transpile", "line"
    rationale = "Native lexer cost per source line."

    def binary(self, ctx):
        return runner.build_project(ctx, os.path.join(_T, "yeet_lexer", "lexer_app.yeet"))

    def units(self):
        return CORPUS_LINES

    def argv(self, ctx, k):
        return [_write(ctx, f"corpus-x{k}.yeet.txt", _corpus(k)),
                os.path.join(_T, "yeet_lexer", "lexer_tokens.json")]

    def checker(self, k):
        def check(stdout):
            lines = stdout.splitlines()
            tokens = sum(1 for l in lines if l.startswith("T\t"))
            errors = sum(1 for l in lines if l.startswith("E\t"))
            want = k * (CORPUS_TOKENS - 1) + 1
            last = lines[-1].split("\t") if lines else []
            if errors or tokens != want or last[:3] != ["T", "EOF", str(k * CORPUS_LINES + 1)]:
                _fail(self.name, f"x{k}: {tokens} tokens ({want} expected), {errors} errors, last {last[:3]}")
        return check


def _token_stream(k):
    """The corpus as the token-stream file the native parser reads (the parser.py bridge's format)."""
    try:
        from transpiler.lexer import Lexer as PyLexer
        from transpiler.parser import _tokens_to_stream
    except ImportError:
        from lexer import Lexer as PyLexer
        from parser import _tokens_to_stream
    import contextlib
    import io
    with contextlib.redirect_stderr(io.StringIO()):      # the lexer announces which backend it uses
        return _tokens_to_stream(PyLexer(_corpus(k)).tokenize())


class Parser(ScaledWorkload):
    name, category, unit = "transpile.parser", "transpile", "line"
    rationale = "Native parser cost per source line (token stream in, JSON AST out)."
    declarations = 45                # top-level declarations in one copy of the corpus

    def binary(self, ctx):
        return runner.build_project(ctx, os.path.join(_T, "yeet_parser", "parser_app.yeet"))

    def units(self):
        return CORPUS_LINES

    def argv(self, ctx, k):
        path = os.path.join(ctx.workdir, f"corpus-x{k}.toks")
        if not os.path.exists(path):
            _write(ctx, f"corpus-x{k}.toks", _token_stream(k))
        return [path]

    def checker(self, k):
        def check(stdout):
            try:
                ast = json.loads(stdout)
            except ValueError:
                _fail(self.name, f"x{k}: output is not JSON")
            if not isinstance(ast, dict) or "error" in ast:
                _fail(self.name, f"x{k}: parse error {str(ast.get('error') if isinstance(ast, dict) else ast)[:120]}")
            got = len(ast.get("declarations") or [])
            if got != k * self.declarations:
                _fail(self.name, f"x{k}: {got} declarations ({k * self.declarations} expected)")
        return check


def ownership_digest(groups):
    """`groups` independent rings of four classes: Gg_j.next → Gg_(j+1), plus a collection
    Gg_j.items of Gg_(j+2). The analyzer must weaken exactly one edge per ring."""
    out = []
    for g in range(groups):
        for j in range(4):
            c = f"G{g}_{j}"
            out.append(f"C\t{c}")
            out.append(f"P\t{c}\tnext\tG{g}_{(j + 1) % 4}\t\t0\t0")
            out.append(f"P\t{c}\titems\tArray\tG{g}_{(j + 2) % 4}\t0\t1")
    return "\n".join(out) + "\n"


class Ownership(ScaledWorkload):
    name, category, unit, unit_plural = "transpile.ownership", "transpile", "class", "classes"
    rationale = ("Native ownership analyzer cost per class (cycle detection and weak inference); "
                 "the marginal cost between a 4,000- and an 8,000-class program.")
    # Until  the analyzer's cost grew with the square of the class count (56 ms for
    # 500 classes, 3.6 s for 4 000, 55 s for 16 000), and this workload was pinned at 400 and
    # 800 classes to stay runnable. It is n log n now (0.17 s for 16 000), so the sizes are ten
    # times larger: big enough that the two-point slope is not start-up noise, and big enough
    # that a return of the quadratic behaviour shows as a number several times this one.
    groups = 1000
    wall_k = 2
    revisions = {"icount": 2, "wall": 2}     # the sizes changed: a figure at 400/800 classes is another measurement

    def binary(self, ctx):
        return runner.build_project(ctx, os.path.join(_T, "yeet_ownership", "ownership_app.yeet"))

    def units(self):
        return 4 * self.groups

    def argv(self, ctx, k):
        return [_write(ctx, f"rings-x{k}.own", ownership_digest(k * self.groups))]

    def checker(self, k):
        g = k * self.groups

        def check(stdout):
            try:
                d = json.loads(stdout)
            except ValueError:
                _fail(self.name, f"x{k}: output is not JSON")
            got = (len(d.get("ownership") or {}), len(d.get("ref_edges") or []), len(d.get("unresolved") or []))
            if got != (g, 8 * g, 0):
                _fail(self.name, f"x{k}: (weak, edges, unresolved) = {got}, expected {(g, 8 * g, 0)}")
        return check


def workloads():
    return [Lexer(), Parser(), Ownership()]
