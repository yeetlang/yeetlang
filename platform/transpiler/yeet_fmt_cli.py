"""
yeet_fmt_cli.py — the CLI envelope around the pure engine. File I/O only; zero
formatting logic. Registered from yeetc.py's subcommand dispatch (plan §4).

    yeet fmt                    filter: stdin -> stdout            (editors use this)
    yeet fmt FILE               read FILE -> stdout                (non-destructive default)
    yeet fmt -w FILE [FILE...]  format in place
    yeet fmt --check FILE [...] write nothing; 0 ok, 1 would-change (CI / pre-commit)
    yeet fmt --diff FILE [...]  unified diff, no write             (optional)

Exit: 0 ok · 1 --check found work · 2 parse error / could-not-format.
On 2: -w must not have written; filter must not have written to stdout; errors->stderr.
"""
from __future__ import annotations
import sys
import difflib

try:  # package (transpiler.*) or top-level
    from transpiler.yeet_fmt_engine import format, FormatOptions
except ImportError:  # pragma: no cover
    from yeet_fmt_engine import format, FormatOptions


def add_fmt_subparser(sub):
    """Call from yeetc.py where the other subparsers are built."""
    p = sub.add_parser("fmt", help="Format Yeet source (canonical formatter)")
    p.add_argument("input", nargs="*", help="Files; none = filter stdin->stdout")
    p.add_argument("-w", "--write", action="store_true", help="Format files in place")
    p.add_argument("--check", action="store_true", help="Exit 1 if any file is unformatted")
    p.add_argument("--diff", action="store_true", help="Print a unified diff; do not write")
    return p


def _safe_format(src):
    """Run the engine, converting any unexpected failure (incl. a tripped meaning
    guard) into a non-destructive error — the formatter never emits code it cannot
    prove it preserved."""
    try:
        return format(src, FormatOptions())
    except Exception as e:  # FormatterBug or anything unforeseen
        return (False, None, str(e))


def cmd_fmt(args) -> int:
    # Filter mode: no files -> stdin to stdout. The exact path editors use.
    if not args.input:
        src = sys.stdin.read()
        ok, out, err = _safe_format(src)
        if not ok:
            sys.stderr.write(f"yeet fmt: {err}\n")
            return 2
        sys.stdout.write(out)
        return 0

    exit_code = 0
    for path in args.input:
        try:
            with open(path, "r", encoding="utf-8") as f:
                src = f.read()
        except OSError as e:
            sys.stderr.write(f"yeet fmt: {e}\n")
            exit_code = 2
            continue

        ok, out, err = _safe_format(src)
        if not ok:
            sys.stderr.write(f"yeet fmt: {path}: {err}\n")
            exit_code = 2
            continue  # never write a file we could not format

        if args.check:
            if out != src:
                sys.stdout.write(f"{path}\n")
                exit_code = max(exit_code, 1)
        elif args.diff:
            _print_unified_diff(path, src, out)
        elif args.write:
            if out != src:
                with open(path, "w", encoding="utf-8") as f:
                    f.write(out)
        else:
            sys.stdout.write(out)   # default: non-destructive to stdout
    return exit_code


def _print_unified_diff(path: str, before: str, after: str) -> None:
    diff = difflib.unified_diff(
        before.splitlines(keepends=True),
        after.splitlines(keepends=True),
        fromfile=path, tofile=path,
    )
    sys.stdout.writelines(diff)
