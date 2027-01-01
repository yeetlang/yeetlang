#!/usr/bin/env python3
"""
test_scalar_output_diff.py — a program prints the same thing whichever carrier its scalars ride in.

Why this suite exists
---------------------
Representation selection carries a declared
Int / Float / Bool as a raw C++ scalar where an analysis proves that is safe, and as a Value
everywhere else. The rule it rests on is "one semantics, two carriers": the choice may change
speed and nothing else. test_raw_scalars.py pins the EMITTED C++ for that; it cannot see a
program whose C++ is valid and whose arithmetic is wrong.

was exactly that: `Float y` in one block and `Int y` in a later
sibling block were both emitted `double y` (the slot table in scalar_escape.py is keyed by name
per method, first declaration wins), so the Int was computed in floating point —
9007199254740993 + 2 printed …994, `%` gave the wrong digit, and overflow no longer threw. Every
suite was green, because no suite compared what the two carriers PRINT.

This suite does. It needs no expected values: the kill switch is the oracle.

  1. corpus     every tests/scalar_diff/*.yeet is built twice — YEET_RAW_SCALARS=1 (the default
                carrier choice) and YEET_RAW_SCALARS=0 (every scalar a Value) — run, and the two
                runs must agree on stdout and exit code.
  2. generated  a seeded generator writes small scalar methods (declarations, reassignment,
                sibling and nested blocks that reuse names, repeat loops, unchecked blocks,
                parameters, Int/Float mixing, checked overflow caught and printed). All the cases
                of a seed go into ONE program, built once per carrier; outputs are compared case
                by case. A case nobody thought to write is the point: the generator reuses a
                small pool of names on purpose.

A generated case that Yeet itself rejects (`yeetc check` fails) is a generator limitation and is
reported as skipped. A case that passes `check` and then fails to BUILD is a failure: the
transpiler accepted a program whose C++ does not compile.

Known failures (the ratchet)
----------------------------
tests/scalar_diff/known_failures.txt lists what is known to disagree today, one per line:

    <corpus file stem | tag:<generator tag>>  <reason, e.g. the finding id>

A listed disagreement is reported as skipped, so the gate stays usable while a fix is pending.
The list is strict in the other direction: an entry whose cases ALL agree is a failure ("stale
known failure — remove it"), so a fix cannot land without the entry coming out, and the entry
cannot outlive the bug.

Knobs
-----
  YEET_SCALAR_DIFF_SEEDS   comma-separated seeds          (default: 1,2,3)
  YEET_SCALAR_DIFF_CASES   generated cases per seed       (default: 40)
  YEET_SCALAR_DIFF_KEEP    directory to keep failing programs in (default: a temp dir, printed)

    python3 test_scalar_output_diff.py            # the gate's run
    python3 test_scalar_output_diff.py corpus     # only the corpus
    python3 test_scalar_output_diff.py generated  # only the generator
    YEET_SCALAR_DIFF_SEEDS=$RANDOM YEET_SCALAR_DIFF_CASES=200 python3 test_scalar_output_diff.py generated
"""

import glob
import os
import random
import re
import subprocess
import sys
import tempfile

_HERE = os.path.dirname(os.path.abspath(__file__))
_YEETC = os.path.join(os.path.dirname(_HERE), "yeetc.py")
_CORPUS = os.path.join(_HERE, "scalar_diff")
_KNOWN = os.path.join(_CORPUS, "known_failures.txt")
sys.path.insert(0, _HERE)
from _report import Reporter  # noqa: E402

R = Reporter("Scalar output differential   (YEET_RAW_SCALARS=1 vs =0, compiled and run)")
FILTERS = [a for a in sys.argv[1:] if not a.startswith("-")]
MODES = (("raw", "1"), ("value", "0"))          # (label, YEET_RAW_SCALARS)
RUN_TIMEOUT = 60


def _want(section):
    return not FILTERS or section in FILTERS


# ── building and running ───────────────────────────────────────────────────────

def _clean(text):
    text = re.sub(r"\x1b\[[0-9;]*m", "", text).replace("\r", "\n")
    out = [l for l in text.splitlines()
           if l.strip() and not re.search(r"[⠋⠙⠹⠸⠼⠴⠦⠧⠇⠏]", l)
           and "native binary not found" not in l and "warning:" not in l and not l.startswith("note:")]
    return "\n".join(out)


def _first_error(text):
    lines = _clean(text).splitlines()
    for l in lines:
        if "✖" in l:
            return l.strip()[:300]
    for l in lines:
        if " error" in l.lower() and "╭" not in l:
            return l.strip()[:300]
    return "\n".join(lines)[-300:]


def _env(raw):
    env = dict(os.environ, YEET_RAW_SCALARS=raw, NO_COLOR="1")
    if not env.get("YEET_SDK_OVERRIDE"):
        env.setdefault("YEET_NO_SDK", "1")
    return env


def _check(src, work):
    """-> None when `yeetc check` accepts the program, else its first error."""
    p = subprocess.run([sys.executable, _YEETC, "check", src],
                       capture_output=True, text=True, cwd=work, env=_env("1"))
    return None if p.returncode == 0 else _first_error(p.stdout + p.stderr)


def _build(src, binp, work, raw):
    p = subprocess.run([sys.executable, _YEETC, "build", src, "-o", binp],
                       capture_output=True, text=True, cwd=work, env=_env(raw))
    return None if p.returncode == 0 else _first_error(p.stdout + p.stderr)


def _run(binp, work):
    """-> (exit code, stdout, stderr tail). A timeout is exit code 'timeout'."""
    try:
        r = subprocess.run([binp], capture_output=True, text=True, cwd=work, timeout=RUN_TIMEOUT)
    except subprocess.TimeoutExpired as e:
        return "timeout", (e.stdout or b"").decode("utf-8", "replace") if isinstance(e.stdout, bytes) else (e.stdout or ""), ""
    return r.returncode, r.stdout, _clean(r.stderr)[-300:]


# ── the ratchet ────────────────────────────────────────────────────────────────

def _load_known():
    known = {}
    if os.path.exists(_KNOWN):
        with open(_KNOWN, encoding="utf-8") as f:
            for line in f:
                line = line.split("#", 1)[0].strip()
                if line:
                    key, _, reason = line.partition(" ")
                    known[key] = reason.strip() or "known failure"
    return known


KNOWN = _load_known()
_known_seen = {k: {"ran": 0, "failed": 0} for k in KNOWN}


def _note(keys, failed):
    """Record that a case carrying these known-failure keys ran. -> the key that excuses a failure."""
    excuse = None
    for k in keys:
        if k in _known_seen:
            _known_seen[k]["ran"] += 1
            if failed:
                _known_seen[k]["failed"] += 1
                excuse = excuse or k
    return excuse


_keep_dir = None


def _keep(name, text):
    global _keep_dir
    if _keep_dir is None:
        _keep_dir = os.environ.get("YEET_SCALAR_DIFF_KEEP") or tempfile.mkdtemp(prefix="yeet_scalar_diff_fail_")
        os.makedirs(_keep_dir, exist_ok=True)
    path = os.path.join(_keep_dir, name)
    with open(path, "w", encoding="utf-8") as f:
        f.write(text)
    return path


# ── 1. corpus ──────────────────────────────────────────────────────────────────

def run_corpus():
    files = sorted(glob.glob(os.path.join(_CORPUS, "*.yeet")))
    R.section(f"corpus  ({len(files)} programs under tests/scalar_diff/)")
    if not files:
        R.fail("corpus", "no .yeet programs under tests/scalar_diff/")
        return
    for path in files:
        stem = os.path.splitext(os.path.basename(path))[0]
        with tempfile.TemporaryDirectory(prefix="yeet_scalar_diff_") as work:
            src = os.path.join(work, os.path.basename(path))
            with open(path, encoding="utf-8") as f:
                text = f.read()
            with open(src, "w", encoding="utf-8") as f:
                f.write(text)
            runs, problem = {}, None
            for label, raw in MODES:
                binp = os.path.join(work, f"{stem}_{label}")
                err = _build(src, binp, work, raw)
                if err:
                    problem = f"does not build with YEET_RAW_SCALARS={raw}: {err}"
                    break
                runs[label] = _run(binp, work)
            if problem is None:
                (rc1, out1, _), (rc0, out0, _) = runs["raw"], runs["value"]
                if rc1 != rc0:
                    problem = f"exit code differs: raw={rc1} value={rc0}"
                elif out1 != out0:
                    problem = _first_diff(out1, out0)
        excuse = _note([stem], problem is not None)
        if problem is None:
            R.ok(stem)
        elif excuse:
            R.skip(stem, f"known failure ({KNOWN[excuse]}): {problem}")
        else:
            R.fail(stem, problem)


def _first_diff(raw_out, value_out):
    a, b = raw_out.splitlines(), value_out.splitlines()
    for i in range(max(len(a), len(b))):
        la = a[i] if i < len(a) else "<no line>"
        lb = b[i] if i < len(b) else "<no line>"
        if la != lb:
            return f"output line {i + 1} differs:\n        raw   (=1): {la[:200]}\n        value (=0): {lb[:200]}"
    return "outputs differ"


# ── 2. generated ───────────────────────────────────────────────────────────────

NAMES = ["a", "b", "c", "n", "x", "y", "t", "k"]          # small on purpose: reuse is the test
PARAMS = {"p": "Int", "q": "Float", "r": "Bool"}
INT_SMALL = [0, 1, 2, 3, 5, 7, 10, 12, 100, 255, 1000, 1000003]
INT_EDGE = [9007199254740993, 9007199254740992, 4611686018427387904, 9223372036854775807,
            4294967296, 2147483648, 36028797018963968]
FLOAT_LITS = ["0.5", "1.5", "2.0", "0.1", "3.25", "10.0", "0.25", "1.0e10", "7.9", "100.0"]


class CaseGen:
    """One generated method body. Tracks scopes so every program it writes is one Yeet accepts:
    a name is never redeclared in its own scope, never redeclared with another type while an
    outer declaration is live, and never shadows a parameter; an Int is never assigned a Float."""

    def __init__(self, rng):
        self.rng = rng
        self.scopes = [{}]                      # name -> (type, assignable)
        self.types_by_name = {}                 # name -> the types it was declared with, in order
        self.lines = []
        self.budget = rng.randint(10, 22)

    # scope ---------------------------------------------------------------------
    def visible(self):
        seen = {n: (t, True) for n, t in PARAMS.items()}
        for sc in self.scopes:
            seen.update(sc)
        return seen

    def vars_of(self, typ, assignable=False):
        return [n for n, (t, w) in self.visible().items() if t == typ and (w or not assignable)]

    def can_declare(self, name, typ):
        if name in PARAMS or name in self.scopes[-1]:
            return False
        for sc in self.scopes[:-1]:
            if name in sc and sc[name][0] != typ:
                return False
        return True

    def declare(self, name, typ, assignable=True):
        self.scopes[-1][name] = (typ, assignable)
        self.types_by_name.setdefault(name, []).append(typ)

    # expressions ---------------------------------------------------------------
    def int_lit(self):
        r = self.rng.random()
        if r < 0.12:
            v = self.rng.choice(INT_EDGE)
        else:
            v = self.rng.choice(INT_SMALL)
        return f"(-{v})" if self.rng.random() < 0.15 and v != 0 else str(v)

    def expr(self, typ, depth=0):
        rng = self.rng
        leaf = depth >= 3 or rng.random() < 0.3
        if typ == "Int":
            vs = self.vars_of("Int")
            if leaf:
                return rng.choice(vs) if vs and rng.random() < 0.65 else self.int_lit()
            k = rng.random()
            if k < 0.62:
                op = rng.choice(["+", "+", "-", "-", "*", "*", "/", "%", "&", "|", "^"])
                return f"({self.expr('Int', depth + 1)} {op} {self.expr('Int', depth + 1)})"
            if k < 0.72:
                return f"({self.expr('Int', depth + 1)} {rng.choice(['<<', '>>'])} {rng.choice([0, 1, 2, 3, 7, 31, 62, 63])})"
            if k < 0.80:
                return f"(-{self.expr('Int', depth + 1)})"
            if k < 0.84:
                return f"(~{self.expr('Int', depth + 1)})"
            if k < 0.92:
                return f"[{self.expr('Float', depth + 1)} {rng.choice(['toInt', 'rounded'])}]"
            return f"({self.expr('Bool', depth + 1)} ? {self.expr('Int', depth + 1)} : {self.expr('Int', depth + 1)})"
        if typ == "Float":
            vs = self.vars_of("Float")
            if leaf:
                return rng.choice(vs) if vs and rng.random() < 0.65 else rng.choice(FLOAT_LITS)
            k = rng.random()
            op = rng.choice(["+", "-", "*", "/"])
            if k < 0.45:
                return f"({self.expr('Float', depth + 1)} {op} {self.expr('Float', depth + 1)})"
            if k < 0.65:
                return f"({self.expr('Int', depth + 1)} {op} {self.expr('Float', depth + 1)})"
            if k < 0.82:
                return f"({self.expr('Float', depth + 1)} {op} {self.expr('Int', depth + 1)})"
            if k < 0.92:
                return f"[{self.expr('Int', depth + 1)} toFloat]"
            return f"(-{self.expr('Float', depth + 1)})"
        # Bool
        vs = self.vars_of("Bool")
        if leaf:
            return rng.choice(vs) if vs and rng.random() < 0.6 else rng.choice(["true", "false"])
        k = rng.random()
        cmp_ = rng.choice(["<", ">", "<=", ">=", "==", "!="])
        if k < 0.35:
            return f"({self.expr('Int', depth + 1)} {cmp_} {self.expr('Int', depth + 1)})"
        if k < 0.5:
            return f"({self.expr('Float', depth + 1)} {cmp_} {self.expr('Float', depth + 1)})"
        if k < 0.65:
            return f"({self.expr('Int', depth + 1)} {cmp_} {self.expr('Float', depth + 1)})"
        if k < 0.85:
            return f"({self.expr('Bool', depth + 1)} {rng.choice(['&&', '||'])} {self.expr('Bool', depth + 1)})"
        return f"(!{self.expr('Bool', depth + 1)})"

    def value_for(self, typ):
        """An initialiser / right-hand side for a slot of `typ` (a Float slot also takes an Int)."""
        if typ == "Float" and self.rng.random() < 0.35:
            return self.expr("Int")
        return self.expr(typ)

    # statements ----------------------------------------------------------------
    def emit(self, ind, text):
        self.lines.append("    " * ind + text)

    def stmt_decl(self, ind):
        rng = self.rng
        typ = rng.choice(["Int", "Int", "Float", "Float", "Bool"])
        for name in rng.sample(NAMES, len(NAMES)):
            if self.can_declare(name, typ):
                # the right-hand side is built BEFORE the name is declared: it must not read itself
                self.emit(ind, f"{typ} {name} = {self.value_for(typ)};")
                self.declare(name, typ)
                return True
        return False

    def stmt_assign(self, ind):
        rng = self.rng
        cands = [(n, t) for n, (t, w) in self.visible().items() if w]
        n, t = rng.choice(cands)
        self.emit(ind, f"{n} = {self.value_for(t)};")
        return True

    def stmt_show(self, ind):
        rng = self.rng
        vis = list(self.visible().items())
        if vis and rng.random() < 0.7:
            n, _ = rng.choice(vis)
            self.emit(ind, f'[sb append:$"{n}={{{n}}} "];')
        else:
            typ = rng.choice(["Int", "Float", "Bool"])
            self.emit(ind, f'[sb append:$"{{{self.expr(typ)}}} "];')
        return True

    def block(self, ind, depth, index=None):
        self.scopes.append({})
        if index:
            self.declare(index, "Int", assignable=False)
        for _ in range(self.rng.randint(1, 4)):
            self.statement(ind, depth)
        self.scopes.pop()

    def statement(self, ind, depth):
        rng = self.rng
        self.budget -= 1
        k = rng.random()
        if self.budget <= 0 or depth >= 3:
            k = min(k, 0.74)
        if k < 0.30:
            if self.stmt_decl(ind):
                return
            self.stmt_assign(ind)
        elif k < 0.55:
            self.stmt_assign(ind)
        elif k < 0.75:
            self.stmt_show(ind)
        elif k < 0.88:
            self.emit(ind, f"if ({self.expr('Bool')}) {{")
            self.block(ind + 1, depth + 1)
            if rng.random() < 0.5:
                self.emit(ind, "} else {")
                self.block(ind + 1, depth + 1)
            self.emit(ind, "}")
        elif k < 0.96:
            index = None
            if rng.random() < 0.7:
                self.scopes.append({})                    # ask can_declare about the loop's own scope
                free = [n for n in NAMES if self.can_declare(n, "Int")]
                self.scopes.pop()
                index = rng.choice(free) if free else None
            head = f"repeat {rng.randint(0, 4)}" + (f" as {index}" if index else "")
            self.emit(ind, head + " {")
            self.block(ind + 1, depth + 1, index=index)
            self.emit(ind, "}")
        else:
            self.emit(ind, "unchecked {")
            self.block(ind + 1, depth + 1)
            self.emit(ind, "}")

    def build(self):
        while self.budget > 0:
            self.statement(3, 0)
        # every live top-level local is printed at the end, so a wrong carrier shows up
        for n, (t, _) in sorted(self.scopes[0].items()):
            self.emit(3, f'[sb append:$"{n}={{{n}}} "];')
        # P2-1's shape: one name declared with two scalar types in one method. (A nested
        # redeclaration with another type is never generated, so the two are siblings.)
        tags = []
        if any(len(set(ts)) > 1 for ts in self.types_by_name.values()):
            tags.append("tag:name-with-two-scalar-types")
        return "\n".join(self.lines), tags


class Case:
    def __init__(self, cid, body, tags):
        self.cid, self.body, self.tags = cid, body, tags

    def source(self):
        return (f"class {self.cid}Case {{\n"
                f"    + (String) go:(Int)p f:(Float)q b:(Bool)r {{\n"
                f"        StringBuilder sb = [StringBuilder init];\n"
                f"        try {{\n{self.body}\n"
                f'        }} catch:(Exception)e {{ [sb append:"EXC:" ++ e.message]; }}\n'
                f"        return [sb toString];\n"
                f"    }}\n"
                f"    + (String) run {{ return [{self.cid}Case go:7 f:2.5 b:true]; }}\n"
                f"}}\n")


def _program(cases):
    lines = ["// yeet:allow-multiclass"]
    lines += [c.source() for c in cases]
    lines.append("class Main {\n    + (void) main {")
    for c in cases:
        lines.append(f'        [[Console stdout] writeLine:"{c.cid}=" ++ [{c.cid}Case run]];')
    lines.append("    }\n}\n")
    return "\n".join(lines)


def _generate(seed, count):
    rng = random.Random(seed)
    cases = []
    for i in range(count):
        body, tags = CaseGen(rng).build()
        cases.append(Case(f"S{seed}n{i}", body, tags))
    return cases


def _accepted(cases, work, rejected):
    """The cases `yeetc check` accepts; the others go to `rejected` with the reason (bisected)."""
    src = os.path.join(work, "gen.yeet")
    with open(src, "w", encoding="utf-8") as f:
        f.write(_program(cases))
    err = _check(src, work)
    if err is None:
        return cases
    if len(cases) == 1:
        rejected[cases[0].cid] = err
        return []
    mid = len(cases) // 2
    return _accepted(cases[:mid], work, rejected) + _accepted(cases[mid:], work, rejected)


def _unbuildable(cases, work, raw, found):
    """Bisect, in ONE carrier, for the cases that keep the program from building.
    found[cid] = the build error. -> True when `cases` builds."""
    src = os.path.join(work, "gen_bisect.yeet")
    with open(src, "w", encoding="utf-8") as f:
        f.write(_program(cases))
    err = _build(src, os.path.join(work, "gen_bisect_bin"), work, raw)
    if err is None:
        return True
    if len(cases) == 1:
        found[cases[0].cid] = err
        return False
    mid = len(cases) // 2
    left = _unbuildable(cases[:mid], work, raw, found)
    right = _unbuildable(cases[mid:], work, raw, found)
    if left and right:                       # each half builds, the whole does not: blame all
        for c in cases:
            found.setdefault(c.cid, err)
    return False


def _compare(cases, work, results):
    """results[cid] = None (agree) | detail."""
    src = os.path.join(work, "gen.yeet")
    with open(src, "w", encoding="utf-8") as f:
        f.write(_program(cases))
    outs = {}
    for label, raw in MODES:
        binp = os.path.join(work, f"gen_{label}")
        if _build(src, binp, work, raw) is not None:
            # Find the culprits in the carrier that failed, then compare the rest.
            found = {}
            _unbuildable(cases, work, raw, found)
            for cid, err in found.items():
                results[cid] = (f"accepted by `yeetc check` but does not build with "
                                f"YEET_RAW_SCALARS={raw}: {err}")
            rest = [c for c in cases if c.cid not in found]
            if rest and len(rest) < len(cases):
                _compare(rest, work, results)
            return
        rc, out, errtail = _run(binp, work)
        got = {}
        for l in out.splitlines():
            if "=" in l:
                k, v = l.split("=", 1)
                got[k] = v
        outs[label] = (rc, got, errtail)
    if all(outs[l][0] == 0 for l, _ in MODES):
        for c in cases:
            a, b = outs["raw"][1].get(c.cid), outs["value"][1].get(c.cid)
            results[c.cid] = None if a == b else f"raw   (=1): {a!r}\n        value (=0): {b!r}"
        return
    if len(cases) == 1:
        parts = [f"{l} exit {outs[l][0]} {outs[l][2]}".strip() for l, _ in MODES]
        results[cases[0].cid] = "run did not exit cleanly: " + "; ".join(parts)
        return
    mid = len(cases) // 2
    _compare(cases[:mid], work, results)
    _compare(cases[mid:], work, results)


def run_generated():
    seeds = [s.strip() for s in os.environ.get("YEET_SCALAR_DIFF_SEEDS", "1,2,3").split(",") if s.strip()]
    count = int(os.environ.get("YEET_SCALAR_DIFF_CASES", "40") or 40)
    for seed in seeds:
        R.section(f"generated  seed {seed}  ({count} cases)")
        cases = _generate(int(seed), count)
        rejected, results = {}, {}
        with tempfile.TemporaryDirectory(prefix="yeet_scalar_diff_") as work:
            good = _accepted(cases, work, rejected)
            if good:
                _compare(good, work, results)
        agree, known = 0, 0
        for c in cases:
            if c.cid in rejected:
                R.skip(c.cid, f"generator wrote a program Yeet rejects: {rejected[c.cid]}")
                continue
            detail = results.get(c.cid, "no result")
            excuse = _note(c.tags, detail is not None)
            if detail is None:
                agree += 1
            elif excuse:
                known += 1
                R.skip(c.cid, f"known failure ({KNOWN[excuse]})")
            else:
                path = _keep(f"{c.cid}.yeet", _program([c]))
                R.fail(c.cid, f"the two carriers disagree\n        {detail}\n        program kept: {path}\n"
                              f"        reproduce: YEET_SCALAR_DIFF_SEEDS={seed} YEET_SCALAR_DIFF_CASES={count} "
                              f"python3 {os.path.basename(__file__)} generated")
        if agree:
            R.ok(f"seed {seed}: {agree} generated cases print the same under both carriers")


def check_ratchet():
    if not KNOWN:
        return
    R.section("known failures  (tests/scalar_diff/known_failures.txt)")
    for key, seen in _known_seen.items():
        if seen["ran"] == 0:
            if FILTERS:
                continue                       # a filtered run may simply not have reached it
            R.fail(key, "listed as a known failure but nothing in this run carries it — remove the entry, or fix its key")
        elif seen["failed"] == 0:
            R.fail(key, f"stale known failure: all {seen['ran']} case(s) carrying it now agree — remove the entry ({KNOWN[key]})")
        else:
            R.ok(f"{key}: still failing in {seen['failed']} of {seen['ran']} case(s) — {KNOWN[key]}")


def main():
    if _want("corpus"):
        run_corpus()
    if _want("generated"):
        run_generated()
    check_ratchet()
    return R.finish()


if __name__ == "__main__":
    raise SystemExit(main())
