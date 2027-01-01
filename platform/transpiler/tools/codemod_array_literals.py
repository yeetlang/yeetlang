#!/usr/bin/env python3
"""
codemod_array_literals.py — rewrite bare `[...]` array literals to `@[...]`.

Yeet is moving array literals from the legacy bare form `[1, 2, 3]` to the
explicit `@[1, 2, 3]`. This codemod performs that rewrite across a source tree —
this repo, or any separate app written in Yeet.

WHY PARSER-DRIVEN (not regex): in an Objective-C-style language `[` is
overloaded. `[recv selector:arg]` is a message send; `[1, 2, 3]`, `[x]` and `[]`
are array literals; and only a parser can tell them apart. This tool lexes and
parses each file with the real Yeet front-end (the sibling transpiler) and
rewrites ONLY the brackets the parser classifies as array literals. Message sends
are never touched. Brackets already written `@[` are left alone, so the tool is
idempotent — running it twice changes nothing.

SAFETY
  * Dry-run by default. Prints what WOULD change (per-file counts, and with
    --show-sites a caret-marked preview of every edit). Pass --write to apply.
  * Every insertion is verified to land immediately before a `[`. If a computed
    position is not a `[`, the file is REFUSED, never silently mis-edited.
  * After rewriting a file in memory, it is re-parsed and re-scanned. If any bare
    array literal remains, or the file no longer parses, the change is refused and
    the file is left untouched — with a loud error and a non-zero exit.
  * Files that don't lex/parse (intentional negative-test fixtures, template
    stubs, files targeting a newer grammar, ...) are SKIPPED and reported, never
    guessed at.

USAGE
  # dry-run a tree
  python3 transpiler/tools/codemod_array_literals.py <dir>
  # apply
  python3 transpiler/tools/codemod_array_literals.py <dir> --write
  # preview every edit site with a caret
  python3 transpiler/tools/codemod_array_literals.py <dir> --show-sites
  # skip subtrees (repeatable; matched as a substring of the path relative to <dir>)
  python3 transpiler/tools/codemod_array_literals.py <dir> --write --exclude platform/transpiler/tests
  # analyze with a specific transpiler (defaults to the one this tool ships inside)
  python3 transpiler/tools/codemod_array_literals.py <dir> --transpiler /path/to/platform/transpiler

Exit status is non-zero if any file was refused (a verification failure), so the
tool is safe to gate on in CI.
"""

import argparse
import importlib.util
import os
import pathlib
import sys
import types
from collections import defaultdict


def load_frontend(transpiler_dir):
    """Load the sibling lexer/ast_nodes/parser as an importable package.

    The parser is Python-only (the native parser binary was removed), so its
    in-process instrumentation always applies. Mirrors the shim used by the
    parser golden-test harness.
    """
    # Force the Python lexer. This is not optional: the native lexer reports
    # *byte* columns, the Python lexer reports *code-point* columns, and rewrite()
    # inserts '@' by indexing a Python str (code points). If tokenize() picked up a
    # native lexer_app from the environment, columns on any line containing a
    # multi-byte UTF-8 character (✓, —, →, …) before a '[' would overshoot and the
    # edit would be refused. Pinning the lexer keeps the column basis consistent.
    os.environ["YEET_LEXER_BIN"] = "/nonexistent"
    td = pathlib.Path(transpiler_dir).resolve()
    if not (td / "parser.py").is_file():
        sys.exit(f"error: no parser.py under --transpiler {td}")
    if str(td) not in sys.path:
        sys.path.insert(0, str(td))
    lexer_mod = __import__("lexer")
    ast_mod = __import__("ast_nodes")
    pkg = types.ModuleType("ytp_codemod")
    pkg.__path__ = [str(td)]
    sys.modules["ytp_codemod"] = pkg
    sys.modules["ytp_codemod.lexer"] = lexer_mod
    sys.modules["ytp_codemod.ast_nodes"] = ast_mod
    spec = importlib.util.spec_from_file_location("ytp_codemod.parser", str(td / "parser.py"))
    parser_mod = importlib.util.module_from_spec(spec)
    sys.modules["ytp_codemod.parser"] = parser_mod
    spec.loader.exec_module(parser_mod)
    return lexer_mod, ast_mod, parser_mod


class Scanner:
    """Wraps the parser so each parse records the `[` positions of BARE array
    literals (those not already written `@[`)."""

    def __init__(self, lexer_mod, ast_mod, parser_mod):
        self.Lexer = lexer_mod.Lexer
        self.LexerError = lexer_mod.LexerError
        self.TokenType = lexer_mod.TokenType
        self.ArrayLiteral = ast_mod.ArrayLiteral
        self.Parser = parser_mod.Parser
        self.ParseError = parser_mod.ParseError
        self._hits = []
        original = self.Parser.parse_bracket_expr
        AT = self.TokenType.AT
        ArrayLiteral = self.ArrayLiteral
        hits = self._hits

        def wrapped(inner_self, *args, **kwargs):
            # Honour the real signature parse_bracket_expr(self, at_prefixed=False):
            # forward args, and take at_prefixed from the explicit argument when
            # present, else infer it from the token immediately before '['.
            if "at_prefixed" in kwargs:
                at_prefixed = kwargs["at_prefixed"]
            elif args:
                at_prefixed = args[0]
            else:
                pos = getattr(inner_self, "pos", None)
                toks = getattr(inner_self, "tokens", None)
                at_prefixed = (
                    pos is not None and toks is not None and pos > 0
                    and toks[pos - 1].type == AT
                )
            node = original(inner_self, *args, **kwargs)
            if isinstance(node, ArrayLiteral) and not at_prefixed:
                hits.append((node.line, node.col))
            return node

        self.Parser.parse_bracket_expr = wrapped

    def scan(self, source):
        """Return (list_of_(line,col), error_message_or_None)."""
        self._hits.clear()
        try:
            tokens = self.Lexer(source).tokenize()
            self.Parser(tokens).parse()
        except (self.LexerError, self.ParseError) as exc:
            return None, str(exc).splitlines()[0]
        except Exception as exc:  # defensive: any other front-end hiccup
            return None, f"{type(exc).__name__}: {str(exc).splitlines()[0]}"
        return list(self._hits), None


def rewrite(source, hits):
    """Insert '@' before each recorded bare-array '[' . Returns (new_source, err)."""
    lines = source.split("\n")
    by_line = defaultdict(list)
    for (line_no, col) in hits:
        by_line[line_no].append(col)
    for line_no, cols in by_line.items():
        idx = line_no - 1
        if idx < 0 or idx >= len(lines):
            return None, f"line {line_no} out of range"
        line = lines[idx]
        # descending so earlier columns keep their positions as we insert
        for col in sorted(set(cols), reverse=True):
            cidx = col - 1
            ch = line[cidx] if 0 <= cidx < len(line) else ""
            if ch != "[":
                return None, f"expected '[' at L{line_no}:C{col}, found {ch!r}"
            line = line[:cidx] + "@" + line[cidx:]
        lines[idx] = line
    return "\n".join(lines), None


def caret_line(source, line_no, col):
    lines = source.split("\n")
    if not (1 <= line_no <= len(lines)):
        return ""
    text = lines[line_no - 1]
    return f"      {text}\n      {' ' * (col - 1)}^ insert @ here"


def main():
    ap = argparse.ArgumentParser(description="Rewrite bare [...] array literals to @[...].")
    ap.add_argument("path", help="file or directory to scan")
    ap.add_argument("--write", action="store_true", help="apply changes in place (default: dry-run)")
    ap.add_argument("--exclude", action="append", default=[],
                    help="skip paths containing this substring (relative to <path>); repeatable")
    ap.add_argument("--show-sites", action="store_true", help="print a caret preview of every edit site")
    ap.add_argument("--quiet", action="store_true", help="only print the summary")
    ap.add_argument("--transpiler", default=str(pathlib.Path(__file__).resolve().parents[1]),
                    help="path to platform/transpiler (default: the one this tool ships inside)")
    args = ap.parse_args()

    root = pathlib.Path(args.path).resolve()
    lexer_mod, ast_mod, parser_mod = load_frontend(args.transpiler)
    # The codemod must RECOGNISE bare array literals in order to rewrite them, so it
    # always parses leniently: otherwise a parser that has the cutover applied would
    # reject them and every file would be skipped. Harmless on a pre-cutover parser
    # (which accepts bare arrays anyway). Genuine syntax errors still surface and the
    # affected file is skipped, as before.
    parser_mod.Parser.reject_bare_arrays = False
    scanner = Scanner(lexer_mod, ast_mod, parser_mod)

    if root.is_file():
        files = [root]
    else:
        files = sorted(root.rglob("*.yeet"))

    def excluded(p):
        rel = str(p.relative_to(root)) if p != root else p.name
        return any(x in rel for x in args.exclude)

    files = [f for f in files if not excluded(f)]

    changed, skipped, refused = [], [], []
    total_sites = 0

    for f in files:
        try:
            src = f.read_text()
        except Exception as exc:
            skipped.append((f, f"read failed: {exc}"))
            continue
        hits, err = scanner.scan(src)
        if err is not None:
            skipped.append((f, err))
            continue
        if not hits:
            continue
        new_src, rerr = rewrite(src, hits)
        if rerr is not None:
            refused.append((f, rerr))
            continue
        # verify: rewritten file parses and has zero bare array literals left
        vhits, verr = scanner.scan(new_src)
        if verr is not None:
            refused.append((f, f"rewritten file no longer parses: {verr}"))
            continue
        if vhits:
            refused.append((f, f"{len(vhits)} bare array literal(s) still present after rewrite"))
            continue
        changed.append((f, len(hits), src, new_src, hits))
        total_sites += len(hits)

    rel = lambda p: p.relative_to(root) if p != root else p.name
    verb = "rewrote" if args.write else "would rewrite"

    if not args.quiet:
        for (f, n, src, new_src, hits) in changed:
            print(f"{verb} {n:>4}  {rel(f)}")
            if args.show_sites:
                for (ln, col) in sorted(hits):
                    print(caret_line(src, ln, col))
        if skipped:
            print("\nskipped (did not parse — not modified):")
            for (f, why) in skipped:
                print(f"  {rel(f)}  [{why}]")
        if refused:
            print("\nREFUSED (verification failed — not modified):")
            for (f, why) in refused:
                print(f"  {rel(f)}  [{why}]")

    if args.write:
        for (f, n, src, new_src, hits) in changed:
            f.write_text(new_src)

    print(
        f"\nsummary: {verb} {total_sites} site(s) across {len(changed)} file(s); "
        f"skipped {len(skipped)}; refused {len(refused)}"
        + ("" if args.write else "   (dry-run — pass --write to apply)")
    )
    return 1 if refused else 0


if __name__ == "__main__":
    sys.exit(main())
