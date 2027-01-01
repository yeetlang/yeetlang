#!/usr/bin/env python3
"""Mutation survey: make small wrong edits to a Yeet program and see who notices.

For each mutant: `yeet check`; if it passes, `yeet build`.
  caught   — the Yeet front end refused it (what should happen to a wrong program)
  valid    — it still builds (the edit happened to produce another correct program)
  LEAK     — check passed and the C++ compiler refused it: a C++ error reached the build
  CRASH    — the transpiler died with a Python traceback
usage: mutate.py <base.yeet> <count> <seed> [--jobs N] [--out FILE] [--only "op name"]

the "case flipped" mutation changes the case of the first letter of one name
(`Counter` -> `counter`, `total` -> `Total`, `toString` -> `ToString`). Since that date a
name's case means nothing to the lexer or the parser, so such an edit is a renamed type, an
undeclared name or an unknown selector — each of which must be a Yeet error, never a C++ one.
`--only "case flipped"` surveys that mutation alone; the base may be a GUI program.
"""
import os, re, sys, random, subprocess, tempfile, shutil, json, concurrent.futures as cf
YEETC = os.environ.get("YEETC") or os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "..", "..", "platform", "transpiler", "yeetc.py")
ANSI = re.compile(r"\x1b\[[0-9;]*m")
IDENT = r"[A-Za-z_][A-Za-z0-9_]*"
KEYWORDS = set("""class enum protocol extend const readonly computed private protected weak strong
    unchecked init self super if else match guard try catch throw return break continue in repeat
    until as do with import void true false null""".split())

def in_code(line, pos):
    """Is `pos` outside a string literal and a // comment on this line?"""
    quoted, k = False, 0
    while k < pos:
        c = line[k]
        if c == "\\" and quoted:
            k += 2; continue
        if c == '"':
            quoted = not quoted
        elif c == "/" and not quoted and line[k:k + 2] == "//":
            return False
        k += 1
    return not quoted

def flip_case(word):
    if word in KEYWORDS or not word[0].isalpha():
        return None
    return (word[0].lower() if word[0].isupper() else word[0].upper()) + word[1:]

ONLY = None

def mutants(src, rng):
    lines = src.split("\n")
    body = [i for i, l in enumerate(lines) if l.startswith("        ") or l.startswith("    -") or l.startswith("    +") or re.match(r"\s+(Int|Float|String|Bool|Array)", l)]
    locals_ = sorted(set(re.findall(r"^\s+(?:Int|Float|String|Bool|Counter|Tally|Square|Date|File|Mode)\??\s+(%s)\s*=" % IDENT, src, re.M)))
    types = ["Int", "Float", "String", "Bool", "Counter", "Square", "Date", "Array", "Map"]
    lits = ['1', '2.5', '"x"', 'true', 'null', '@[1]', '[Counter init]']
    def sub_once(i, pat, repl, what):
        l = lines[i]
        ms = list(re.finditer(pat, l))
        if not ms: return None
        m = rng.choice(ms)
        r = repl(m) if callable(repl) else repl
        if r is None or r == m.group(0): return None
        nl = l[:m.start()] + r + l[m.end():]
        out = lines[:]; out[i] = nl
        return ("%s  (line %d: %s  ->  %s)" % (what, i + 1, l.strip()[:70], nl.strip()[:70]), "\n".join(out))
    def sub_code(i, pat, repl, what):
        """sub_once over the matches that are in code — not in a string or a comment."""
        l = lines[i]
        ms = [m for m in re.finditer(pat, l) if in_code(l, m.start())]
        if not ms: return None
        m = rng.choice(ms)
        r = repl(m)
        if r is None or r == m.group(0): return None
        nl = l[:m.start()] + r + l[m.end():]
        out = lines[:]; out[i] = nl
        return ("%s  (line %d: %s  ->  %s)" % (what, i + 1, l.strip()[:70], nl.strip()[:70]), "\n".join(out))
    ops = [
        ("case flipped",         lambda i: sub_code(i, r"(?<![\w$])(%s)(?!\w)" % IDENT, lambda m: flip_case(m.group(1)), "case flipped")),
        ("selector typo",        lambda i: sub_once(i, r"(?<=[\w\]\"] )(%s)(?=[:\]])" % IDENT, lambda m: m.group(1) + "X", "selector typo")),
        ("drop an argument",     lambda i: sub_once(i, r" (%s):[^\]\[ ]+(?=\])" % IDENT, "", "drop an argument")),
        ("extra argument",       lambda i: sub_once(i, r"(?<=[\w\"])\](?=;)", lambda m: " extra:" + rng.choice(lits) + "]", "extra argument")),
        ("literal of another type", lambda i: sub_once(i, r'(?<=[:= (])("[^"$]*"|\d+\.\d+|\d+|true|false)(?=[;\]) ])', lambda m: rng.choice([x for x in lits if x != m.group(1)]), "literal of another type")),
        ("declared type changed", lambda i: sub_once(i, r"^(\s+)(Int|Float|String|Bool|Counter|Tally|Square|Date|File|Mode)(\??\s+%s\s*=)" % IDENT, lambda m: m.group(1) + rng.choice([t for t in types if t != m.group(2)]) + m.group(3), "declared type changed")),
        ("parameter type changed", lambda i: sub_once(i, r":\((Int|Float|String|Bool|Array#Int)\)", lambda m: ":(" + rng.choice([t for t in types if t != m.group(1)]) + ")", "parameter type changed")),
        ("return type changed",  lambda i: sub_once(i, r"^(\s+[-+] \()(Int|Float|String|Bool|void)(\))", lambda m: m.group(1) + rng.choice([t for t in types + ["void"] if t != m.group(2)]) + m.group(3), "return type changed")),
        ("another variable",     lambda i: sub_once(i, r"(?<=[\[: (])(%s)(?=[ \];.)])" % "|".join(locals_ or ["zz"]), lambda m: rng.choice([x for x in locals_ if x != m.group(1)] or [None]), "another variable")),
        ("undefined name",       lambda i: sub_once(i, r"(?<=[\[: (])(%s)(?=[ \];.)])" % "|".join(locals_ or ["zz"]), lambda m: m.group(1) + "Q", "undefined name")),
        ("return removed",       lambda i: sub_once(i, r"return [^;]+;", "", "return removed")),
        ("return of another type", lambda i: sub_once(i, r"(?<=return )[^;]+(?=;)", lambda m: rng.choice(lits), "return of another type")),
        ("capture removed",      lambda i: sub_once(i, r" with:<[^>]+>", "", "capture removed")),
        ("closure parameter type changed", lambda i: sub_once(i, r"@\((Int|Shape|String)\)", lambda m: "@(" + rng.choice([t for t in types if t != m.group(1)]) + ")", "closure parameter type changed")),
        ("another class",        lambda i: sub_once(i, r"\[(Counter|Tally|Square|Circle|Main|Date|File|Map|Array) ", lambda m: "[" + rng.choice([t for t in ["Counter", "Tally", "Square", "Circle", "Main", "Date", "File", "Mode"] if t != m.group(1)]) + " ", "another class")),
        ("property typo",        lambda i: sub_once(i, r"(?<=\.)(%s)(?=[ ;)\]+*])" % IDENT, lambda m: m.group(1) + "X", "property typo")),
        ("operator changed",     lambda i: sub_once(i, r" (\+|\*|>|&&|==|!=|\?\?) ", lambda m: " " + rng.choice([o for o in ["+", "++", "-", "&&", ">", "=="] if o != m.group(1)]) + " ", "operator changed")),
        ("null where a value is", lambda i: sub_once(i, r"(?<== )([^;=]+)(?=;)", "null", "null where a value is")),
        ("statement duplicated", lambda i: (("statement duplicated  (line %d: %s)" % (i + 1, lines[i].strip()[:70]), "\n".join(lines[:i + 1] + [lines[i]] + lines[i + 1:])) if lines[i].strip().endswith(";") and "=" in lines[i] and re.match(r"\s+[A-Z]", lines[i]) else None)),
        ("method declared twice", lambda i: (("method declared twice  (line %d: %s)" % (i + 1, lines[i].strip()[:70]), "\n".join(lines[:i + 1] + [lines[i]] + lines[i + 1:])) if re.match(r"\s+[-+] \(.*\}\s*$", lines[i]) else None)),
        ("superclass changed",   lambda i: sub_once(i, r"^class (\w+) : (\w+)", lambda m: "class %s : %s" % (m.group(1), rng.choice(["Square", "Date", "Nope", "Mode"])), "superclass changed")),
        ("protocol method removed", lambda i: (("protocol method removed  (line %d: %s)" % (i + 1, lines[i].strip()[:70]), "\n".join(lines[:i] + lines[i + 1:])) if re.match(r"    - \((Float|String)\) (area|name) \{", lines[i]) else None)),
    ]
    if ONLY:
        ops = [o for o in ops if o[0] == ONLY]
    seen, out, tries = set(), [], 0
    while tries < 40000:
        tries += 1
        name, op = rng.choice(ops)
        i = rng.choice(range(len(lines)))
        if not lines[i].strip() or lines[i].strip().startswith("//") or lines[i].startswith("import"):
            continue
        try:
            r = op(i)
        except Exception:
            r = None
        if r is None or r[1] in seen or r[1] == src:
            continue
        seen.add(r[1]); out.append((name, r[0], r[1]))
        yield (name, r[0], r[1])

def run(cmd, cwd, timeout=300):
    try:
        p = subprocess.run(cmd, cwd=cwd, capture_output=True, text=True, timeout=timeout, env=dict(os.environ, YEET_NO_SDK="1"))
        return p.returncode, ANSI.sub("", p.stdout + p.stderr)
    except subprocess.TimeoutExpired:
        return 124, "TIMEOUT"

def judge(item):
    idx, name, desc, text = item
    d = tempfile.mkdtemp(prefix="yeet_mut_")
    try:
        open(os.path.join(d, "main.yeet"), "w").write(text)
        rc, out = run([sys.executable, YEETC, "check", "main.yeet"], d)
        if "Traceback (most recent call last)" in out:
            return dict(i=idx, op=name, desc=desc, verdict="CRASH", msg=[l for l in out.split("\n") if l.strip()][-1][:200])
        if "✖" in out or rc != 0:
            msg = next((l.strip() for l in out.split("\n") if "✖" in l), out.strip()[-200:])
            cpp = bool(re.search(r"std::|shared_ptr|__gnu|element_type|operator\b|\bconst\b.*&|YeetArray<|::Yeet::", msg))
            return dict(i=idx, op=name, desc=desc, verdict="caught-with-C++-in-the-message" if cpp else "caught", msg=msg[:220])
        rc, out = run([sys.executable, YEETC, "build", "main.yeet", "-o", os.path.join(d, "out")], d)
        if "Traceback (most recent call last)" in out:
            return dict(i=idx, op=name, desc=desc, verdict="CRASH", msg=[l for l in out.split("\n") if l.strip()][-1][:200])
        if os.path.exists(os.path.join(d, "out")):
            return dict(i=idx, op=name, desc=desc, verdict="valid", msg="")
        msg = next((l.strip() for l in out.split("\n") if "✖" in l), out.strip()[-300:])
        return dict(i=idx, op=name, desc=desc, verdict="LEAK", msg=msg[:260])
    finally:
        shutil.rmtree(d, ignore_errors=True)

if __name__ == "__main__":
    base, count, seed = sys.argv[1], int(sys.argv[2]), int(sys.argv[3])
    jobs = int(sys.argv[sys.argv.index("--jobs") + 1]) if "--jobs" in sys.argv else 2
    out_path = sys.argv[sys.argv.index("--out") + 1] if "--out" in sys.argv else None
    ONLY = sys.argv[sys.argv.index("--only") + 1] if "--only" in sys.argv else None
    src = open(base).read(); rng = random.Random(seed)
    items = []
    for name, desc, text in mutants(src, rng):
        items.append((len(items), name, desc, text))
        if len(items) >= count: break
    results = []
    with cf.ThreadPoolExecutor(jobs) as ex:
        for r in ex.map(judge, items):
            results.append(r)
            if out_path: open(out_path, "a").write(json.dumps(r) + "\n")
            if r["verdict"] not in ("caught", "valid"):
                print("%-8s %s\n         %s" % (r["verdict"], r["desc"], r["msg"]), flush=True)
    from collections import Counter
    c = Counter(r["verdict"] for r in results)
    print("\n%d mutants: " % len(results) + ", ".join("%s %d" % kv for kv in sorted(c.items())))
