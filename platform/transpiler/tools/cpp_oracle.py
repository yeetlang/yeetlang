#!/usr/bin/env python3
"""cpp_oracle.py — the C++ every Yeet program in a tree compiles to, as hashes.

A front-end change (lexer, parser, name resolution) must not change the C++ of
a program that was already correct. This tool records, for every `.yeet` file
and every test project of a tree, a hash of the C++ the transpiler emits for it
(or, where it is refused, of the diagnostic), and compares two such records.

    cpp_oracle.py record  <repo-root> <out.json> [--frontend python|native]
                          [--jobs N] [--keep DIR] [--only SUBSTR]
    cpp_oracle.py compare <before.json> <after.json> [--show N]

record:  every `.yeet` file is emitted twice (as `yeetc emit` does, and headless,
         as the demo gate builds GUI programs); every directory with a yeet.json
         and a tests/ folder is run through `yeetc test` up to the point where
         the C++ exists. Nothing is compiled. `--frontend python` forces the
         Python lexer / parser / ownership (as the platform build does for its
         own products); `native` uses the built binaries where they exist.
         `--keep DIR` also stores each output, for diffing a mismatch.
compare: lists every target whose result differs and exits 1 if any does.

The record names targets relative to the repo root and replaces the root's
absolute path in outputs, so two checkouts of the tree compare equal.
"""
import argparse
import hashlib
import json
import os
import re
import subprocess
import sys
from concurrent.futures import ThreadPoolExecutor

_SKIP_DIRS = {"build", "__pycache__", ".git", "node_modules"}
_ANSI = re.compile(r"\x1b\[[0-9;]*m")
_BANNER = re.compile(r"^\[(?:lexer|parser|ownership)\] [^\n]*\n", re.M)

# ── worker: one target, in its own process ──────────────────────────────────

_WORKER = r'''
import os, sys, io, contextlib
root, mode, target, outfile = sys.argv[1:5]
sys.path.insert(0, os.path.join(root, "platform"))
sys.argv = ["yeetc.py"]
import transpiler.yeetc as yeetc

def finish(status, text):
    with open(outfile, "w", encoding="utf-8", errors="surrogateescape") as f:
        f.write(status + "\n" + text)
    sys.stdout.flush(); sys.stderr.flush()
    os._exit(0)

err = io.StringIO()
if mode in ("emit", "headless"):
    try:
        with contextlib.redirect_stderr(err), contextlib.redirect_stdout(io.StringIO()):
            res = yeetc._parse_and_codegen(target, headless=(mode == "headless"))
        finish("ok", res[3])
    except SystemExit:
        finish("refused", err.getvalue())
    except BaseException as e:                     # a crash is a result too
        finish("crash", type(e).__name__ + ": " + str(e))
else:                                              # test: stop once the C++ exists
    class _Stop(BaseException):
        pass
    box = []
    orig = yeetc.CppCodeGen.generate
    def gen(self, program):
        out = orig(self, program)
        box.append(out)
        raise _Stop()
    yeetc.CppCodeGen.generate = gen
    os.chdir(target)
    sys.argv = ["yeetc.py", "test"]
    try:
        with contextlib.redirect_stderr(err), contextlib.redirect_stdout(io.StringIO()):
            yeetc.main()
        finish("refused", err.getvalue())
    except _Stop:
        finish("ok", box[0])
    except SystemExit:
        finish("refused", err.getvalue())
    except BaseException as e:
        finish("crash", type(e).__name__ + ": " + str(e))
'''


def _targets(root):
    files, projects = [], []
    for dirpath, dirnames, filenames in os.walk(root):
        dirnames[:] = sorted(d for d in dirnames if d not in _SKIP_DIRS)
        if "yeet.json" in filenames and os.path.isdir(os.path.join(dirpath, "tests")):
            projects.append(dirpath)
        for fn in sorted(filenames):
            if fn.endswith(".yeet"):
                files.append(os.path.join(dirpath, fn))
    out = []
    for f in files:
        out.append(("emit", f))
        out.append(("headless", f))
    for p in projects:
        out.append(("test", p))
    return out


def _run_one(root, mode, target, env, keep, tmpdir, timeout):
    rel = os.path.relpath(target, root)
    key = f"{mode}:{rel}"
    outfile = os.path.join(tmpdir, hashlib.md5(key.encode()).hexdigest() + ".out")
    try:
        subprocess.run([sys.executable, "-c", _WORKER, root, mode, target, outfile],
                       env=env, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL,
                       timeout=timeout, cwd=root)
    except subprocess.TimeoutExpired:
        return key, {"status": "timeout", "sha": ""}
    if not os.path.exists(outfile):
        return key, {"status": "died", "sha": ""}
    with open(outfile, encoding="utf-8", errors="surrogateescape") as f:
        status = f.readline().rstrip("\n")
        text = f.read()
    os.unlink(outfile)
    text = _ANSI.sub("", text).replace(os.path.realpath(root), "<ROOT>").replace(root, "<ROOT>")
    # which front end served the call is announced on stderr; it is not part of the result
    text = _BANNER.sub("", text)
    rec = {"status": status,
           "sha": hashlib.sha256(text.encode("utf-8", "surrogateescape")).hexdigest()}
    if status != "ok":
        rec["text"] = text.strip()[:600]
    if keep:
        p = os.path.join(keep, key.replace(os.sep, "__").replace(":", "@"))
        with open(p, "w", encoding="utf-8", errors="surrogateescape") as f:
            f.write(text)
    return key, rec


def cmd_record(a):
    import tempfile
    root = os.path.abspath(a.root)
    env = dict(os.environ)
    env.pop("YEET_N3_REPORT", None)
    env["YEET_NO_SDK"] = "1"
    if a.frontend == "python":
        force = os.path.join(root, "platform", "transpiler", ".force-python-frontend")
        for k in ("YEET_LEXER_BIN", "YEET_PARSER_BIN", "YEET_OWNERSHIP_BIN"):
            env[k] = force
    else:
        for k in ("YEET_LEXER_BIN", "YEET_PARSER_BIN", "YEET_OWNERSHIP_BIN"):
            env.pop(k, None)
    targets = _targets(root)
    if a.only:
        targets = [t for t in targets if a.only in t[1]]
    if a.keep:
        os.makedirs(a.keep, exist_ok=True)
    results = {}
    with tempfile.TemporaryDirectory(prefix="cpp_oracle_") as tmp:
        with ThreadPoolExecutor(max_workers=a.jobs) as pool:
            futs = [pool.submit(_run_one, root, m, t, env, a.keep, tmp, a.timeout) for m, t in targets]
            for i, fu in enumerate(futs, 1):
                key, rec = fu.result()
                results[key] = rec
                if i % 100 == 0:
                    print(f"  {i}/{len(futs)}", file=sys.stderr, flush=True)
    with open(a.out, "w") as f:
        json.dump({"frontend": a.frontend, "results": results}, f, indent=1, sort_keys=True)
    by = {}
    for r in results.values():
        by[r["status"]] = by.get(r["status"], 0) + 1
    print(f"{len(results)} targets: " + ", ".join(f"{v} {k}" for k, v in sorted(by.items())))
    return 0


def cmd_compare(a):
    b = json.load(open(a.before))["results"]
    c = json.load(open(a.after))["results"]
    diffs = []
    for key in sorted(set(b) | set(c)):
        x, y = b.get(key), c.get(key)
        if x is None or y is None:
            diffs.append((key, "only in " + ("after" if x is None else "before"), x or y))
        elif (x["status"], x["sha"]) != (y["status"], y["sha"]):
            diffs.append((key, f"{x['status']} -> {y['status']}", (x, y)))
    same = len(set(b) & set(c)) - sum(1 for d in diffs if not d[1].startswith("only"))
    print(f"{same} identical, {len(diffs)} differ")
    for key, what, pair in diffs[: a.show]:
        print(f"  {key}: {what}")
        if isinstance(pair, tuple):
            for tag, r in (("before", pair[0]), ("after", pair[1])):
                if r.get("text"):
                    print(f"      {tag}: " + r["text"].replace("\n", " | ")[:300])
    return 1 if diffs else 0


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    sub = ap.add_subparsers(dest="cmd", required=True)
    r = sub.add_parser("record")
    r.add_argument("root"); r.add_argument("out")
    r.add_argument("--frontend", choices=("python", "native"), default="python")
    r.add_argument("--jobs", type=int, default=os.cpu_count() or 2)
    r.add_argument("--keep", default=None)
    r.add_argument("--only", default=None)
    r.add_argument("--timeout", type=int, default=600)
    r.set_defaults(fn=cmd_record)
    c = sub.add_parser("compare")
    c.add_argument("before"); c.add_argument("after")
    c.add_argument("--show", type=int, default=60)
    c.set_defaults(fn=cmd_compare)
    a = ap.parse_args()
    sys.exit(a.fn(a))


if __name__ == "__main__":
    main()
