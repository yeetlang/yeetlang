"""dot_queries.py — rewrite the dot form of a method as a send.

"If it's a function make it bracket notation, no voodoo": `xs.count` is `[xs count]`, and
`x.?name` is `[?x name]`. Which dots name a method is a fact about types — `b.count` is a field
of one class and a method of another — so the compiler finds the sites: under
YEET_DOT_QUERY_REPORT=<file> codegen records each one (its receiver's start, its `.`, the name,
whether it was `.?`) and compiles it as the send, so one pass over a program finds them all.
This module turns such a record into edits on the source text.

    python3 dot_queries.py apply <report.jsonl> [--root DIR]     rewrite the files named
    yeet migrate                                                runs it on a project (migrate.py,
                                                                migrate_unit below)
"""
import json
import os
import subprocess
import sys
import tempfile

_PLATFORM = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))


def load(report, root=None):
    """The report's sites, deduplicated, grouped by absolute file path."""
    sites = {}
    with open(report) as f:
        for line in f:
            line = line.strip()
            if not line:
                continue
            r = json.loads(line)
            path = r.get("file") or ""
            if not path:
                continue
            if not os.path.isabs(path):
                path = os.path.join(root or os.getcwd(), path)
            path = os.path.realpath(path)
            key = (r["line"], r["col"], r["dot_line"], r["dot_col"], r["prop"], bool(r.get("optional")),
                   r.get("send") or r["prop"])
            sites.setdefault(path, set()).add(key)
    return sites


def _offset(lines_start, line, col):
    return lines_start[line - 1] + (col - 1)


def _match_open(text, close):
    depth = 0
    for i in range(close, -1, -1):
        if text[i] == ")":
            depth += 1
        elif text[i] == "(":
            depth -= 1
            if depth == 0:
                return i
    return None


def rewrite(text, sites):
    """`text` with every site rewritten: `recv.prop` → `[recv prop]`, `recv.?prop` →
    `[?recv prop]`. A site whose text is not what the record says is skipped (and returned in
    the second value), so a stale report never corrupts a file."""
    starts, pos = [0], 0
    for ln in text.split("\n"):
        pos += len(ln) + 1
        starts.append(pos)
    edits, skipped = [], []
    for (line, col, dline, dcol, prop, opt, send) in sorted(sites):
        if not (line and col and dline and dcol) or line > len(starts) - 1 or dline > len(starts) - 1:
            skipped.append((line, col, prop))
            continue
        r0 = _offset(starts, line, col)
        d0 = _offset(starts, dline, dcol)
        lead = ".?" if opt else "."
        if text[d0:d0 + len(lead)] != lead or text[d0 + len(lead):d0 + len(lead) + len(prop)] != prop:
            skipped.append((line, col, prop))
            continue
        # A parenthesised receiver: the node's position is its inner expression's, after the
        # `(` — `(s.uppercased).length` must open before the `(`. The `)` next to the `.` closes
        # the outermost group, so one match finds its `(`.
        j = d0 - 1
        while j >= 0 and text[j] in " \t":
            j -= 1
        if j >= 0 and text[j] == ")":
            m = _match_open(text, j)
            if m is not None and m < r0:
                r0 = m
        end = d0 + len(lead) + len(prop)
        if end < len(text) and (text[end].isalnum() or text[end] == "_"):
            skipped.append((line, col, prop))         # `.prop` was only a prefix of a longer name
            continue
        edits.append((r0, 0, "[?" if opt else "["))
        edits.append((d0, end - d0, f" {send}]"))
    # apply from the end, so earlier offsets stay right; at one position, replacements
    # (which follow the receiver) before insertions (which open it)
    for at, n, new in sorted(edits, key=lambda e: (e[0], e[1]), reverse=True):
        text = text[:at] + new + text[at + n:]
    return text, skipped


def apply(report, root=None, out=sys.stdout):
    """Rewrite every file the report names. Returns (files changed, sites rewritten, skipped)."""
    changed, done, skipped_all = 0, 0, []
    for path, sites in sorted(load(report, root).items()):
        if not os.path.exists(path):
            skipped_all.append((path, "missing"))
            continue
        with open(path, encoding="utf-8") as f:
            text = f.read()
        new, skipped = rewrite(text, sites)
        skipped_all += [(path, s) for s in skipped]
        if new != text:
            with open(path, "w", encoding="utf-8") as f:
                f.write(new)
            changed += 1
            done += len(sites) - len(skipped)
            print(f"  rewrote {len(sites) - len(skipped)} dot quer{'y' if len(sites) - len(skipped) == 1 else 'ies'}"
                  f" in {os.path.relpath(path)}", file=out)
    return changed, done, skipped_all


# ── yeet migrate, ─────────────────────────────────────────────────────

# One build in its own process (codegen keeps module state): compile `target` with the report on.
# mode "emit" compiles one entry file; "test" is `yeet test` in a project, stopped once the C++
# exists. The worker's own success or refusal does not matter: the report is what it leaves.
_WORKER = r'''
import os, sys, io, contextlib
platform_dir, mode, target = sys.argv[1:4]
sys.path.insert(0, platform_dir)
sys.argv = ["yeetc.py"]
import transpiler.yeetc as yeetc
class _Stop(BaseException):
    pass
try:
    with contextlib.redirect_stderr(io.StringIO()), contextlib.redirect_stdout(io.StringIO()):
        if mode == "emit":
            yeetc._parse_and_codegen(target)
        else:
            orig = yeetc.CppCodeGen.generate
            def gen(self, program):
                orig(self, program)
                raise _Stop()
            yeetc.CppCodeGen.generate = gen
            os.chdir(target)
            sys.argv = ["yeetc.py", "test"]
            yeetc.main()
except BaseException:
    pass
sys.stdout.flush(); sys.stderr.flush()
os._exit(0)
'''


def _collect(builds, timeout=600):
    """Run each (mode, target) build with the report on; -> the report's path (a temp file)."""
    fd, report = tempfile.mkstemp(prefix="yeet_dotq_", suffix=".jsonl")
    os.close(fd)
    env = dict(os.environ, YEET_DOT_QUERY_REPORT=report)
    # the Python front end: only its parser records where a `.` is (DotAccess.dot_line/dot_col),
    # and a site without it cannot be rewritten. A *_BIN that names no file forces it, as
    # yeetp.py and tools/cpp_oracle.py do; the C++ the front ends lead to is the same.
    _none = os.path.join(_PLATFORM, "transpiler", ".force-python-frontend")
    for k in ("YEET_LEXER_BIN", "YEET_PARSER_BIN", "YEET_OWNERSHIP_BIN"):
        env[k] = _none
    for mode, target in builds:
        try:
            subprocess.run([sys.executable, "-c", _WORKER, _PLATFORM, mode, target], env=env,
                           stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL, timeout=timeout)
        except subprocess.TimeoutExpired:
            pass
    return report


def migrate_unit(root, groups, files, check=False, out=sys.stdout, rounds=6):
    """Pass 4 over one unit: rewrite the dot form of every method as its send. `root` is the
    project (None for loose scripts), `groups` the builds migrate makes for it, `files` the
    files migrate may change (vendor/ and build/ are not among them). The compiler finds the
    sites; a round can only see what codegen reached, and a rewrite can expose a site it could
    not type before, so this repeats until a round finds nothing new. With check, one round,
    nothing written. -> {realpath: sites rewritten (or that would be)}"""
    allowed = {os.path.realpath(f) for f in files}
    builds = []
    for g in groups:
        if root and len(g) and all(x.endswith("Tests.yeet") for x in g):
            builds.append(("test", root))
        else:
            builds += [("emit", x) for x in g]
    done = {}
    for _ in range(1 if check else rounds):
        report = _collect(builds)
        try:
            sites = {p: v for p, v in load(report).items() if p in allowed}
        finally:
            os.unlink(report)
        progressed = False
        for path, ss in sorted(sites.items()):
            with open(path, encoding="utf-8") as f:
                text = f.read()
            new, skipped = rewrite(text, ss)
            n = len(ss) - len(skipped)
            for sk in skipped:
                print(f"  {os.path.relpath(path)}:{sk[0]}: `.{sk[2]}` is a method, but its text is not "
                      f"where the compiler says — rewrite it as a send by hand", file=out)
            if new != text and n:
                done[path] = done.get(path, 0) + n
                progressed = True
                if not check:
                    with open(path, "w", encoding="utf-8") as f:
                        f.write(new)
        if check or not progressed:
            break
    return done


if __name__ == "__main__":
    if len(sys.argv) < 3 or sys.argv[1] != "apply":
        print(__doc__)
        sys.exit(2)
    root = sys.argv[sys.argv.index("--root") + 1] if "--root" in sys.argv else None
    c, d, s = apply(sys.argv[2], root)
    print(f"  {d} site(s) in {c} file(s); {len(s)} skipped")
    for p, x in s[:40]:
        print(f"    skipped {p}: {x}")
