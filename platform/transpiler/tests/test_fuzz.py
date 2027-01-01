#!/usr/bin/env python3
"""
test_fuzz.py — hostile input cannot crash a decoder or the compiler's front end.

Why this suite exists
---------------------
Every other suite feeds the platform inputs somebody chose. The decoders that read untrusted
bytes (JSON, XML, TOML, CSV, MessagePack, CBOR, the regex engine, the base-N codecs) and the
compiler's own lexer / parser / codegen are the code an adversary gets to choose inputs for, and
the adversarial reviews kept finding their bugs one hand-written input at a time (parser depth,
wire lengths, 'a={]' looping forever, a DataTree that contains itself). This suite generates the
inputs instead, on every gate run, with a fixed seed so a failure reproduces.

  1. decoders    tests/fuzz/decoder_harness.yeet is built once under AddressSanitizer +
                 UndefinedBehaviorSanitizer (monolithic, so the runtime is instrumented too) and
                 fed batches of mutated inputs. A decoder may throw; a batch FAILS on a crash, a
                 sanitizer report, a `runtime error:` line, or a hang.
  2. front end   mutated Yeet source goes through `yeetc check`. The compiler may reject it; it
                 FAILS on a Python traceback, an exit code other than 0 / 1, or a hang. (The
                 contract: hostile source degrades to a located parse error.)

Both sections first replay tests/fuzz/regressions/ — the exact inputs of past findings.

A failing input is kept (YEET_FUZZ_KEEP, else a temp dir) and its path printed. After the fix,
copy it into tests/fuzz/regressions/.

Knobs
-----
  YEET_FUZZ_SEED       the seed (default 1; `random` picks one and prints it)
  YEET_FUZZ_ROUNDS     decoder batches of 250 inputs          (default 4)
  YEET_FUZZ_SOURCES    mutated source files for the front end (default 120)
  YEET_FUZZ_KEEP       directory to keep failing inputs in

    python3 test_fuzz.py                                        # the gate's run
    python3 test_fuzz.py decoders                               # one section
    YEET_FUZZ_SEED=random YEET_FUZZ_ROUNDS=200 python3 test_fuzz.py decoders    # a soak
"""

import glob
import os
import random
import shutil
import struct
import subprocess
import sys
import tempfile
from concurrent.futures import ThreadPoolExecutor

_HERE = os.path.dirname(os.path.abspath(__file__))
_YEETC = os.path.join(os.path.dirname(_HERE), "yeetc.py")
_FUZZ = os.path.join(_HERE, "fuzz")
_REGRESSIONS = os.path.join(_FUZZ, "regressions")
sys.path.insert(0, _HERE)
from _report import Reporter  # noqa: E402

R = Reporter("Fuzz   (decoders under ASan+UBSan; compiler front end)")
FILTERS = [a for a in sys.argv[1:] if not a.startswith("-")]
BATCH = 250
BATCH_TIMEOUT = 300
CHECK_TIMEOUT = 60

_seed_env = os.environ.get("YEET_FUZZ_SEED", "1").strip() or "1"
SEED = random.SystemRandom().randrange(1, 2**31) if _seed_env == "random" else int(_seed_env)
ROUNDS = int(os.environ.get("YEET_FUZZ_ROUNDS", "4") or 4)
SOURCES = int(os.environ.get("YEET_FUZZ_SOURCES", "120") or 120)

_keep_dir = None


def _keep(name, data):
    global _keep_dir
    if _keep_dir is None:
        _keep_dir = os.environ.get("YEET_FUZZ_KEEP") or tempfile.mkdtemp(prefix="yeet_fuzz_fail_")
        os.makedirs(_keep_dir, exist_ok=True)
    path = os.path.join(_keep_dir, name)
    with open(path, "wb") as f:
        f.write(data)
    return path


def _want(section):
    return not FILTERS or section in FILTERS


def _regressions(yeet):
    out = []
    for p in sorted(glob.glob(os.path.join(_REGRESSIONS, "*"))):
        name = os.path.basename(p)
        if name == "README.md" or not os.path.isfile(p):
            continue
        if name.endswith(".yeet") == yeet:
            out.append(p)
    return out


# ── 1. decoders ────────────────────────────────────────────────────────────────

DECODER_SEEDS = [
    b'{"a":[1,2.5,true,null,"x\\u00e9\\ud83d\\ude00"],"b":{"c":-1e308,"d":12345678901234567890,"e":""}}',
    b'[[[[[[[[[[1]]]]]]]]]]', b'{"a":1,"a":2,"":3,"a.b":4}', b'"\\ud800"', b'1e999', b'-0', b'[1,]', b'{"a":NaN}',
    b'<?xml version="1.0"?><!DOCTYPE r [<!ENTITY a "aaaa"><!ENTITY b "&a;&a;&a;">]>'
    b'<r x="1" y=\'2\'><c>t&amp;&lt;&#x41;&#65;&b;</c><d/><![CDATA[ x ]]><!-- c --></r>',
    b'<a><b><c><d>x</d></c></b></a>', b'<a b="1" b="2"/>',
    b'title = "x"\n[owner]\nname = "a"\ndob = 1979-05-27T07:32:00-08:00\n[[p]]\nx = [1, 2, [3]]\n'
    b'y = { a = 1, b = "c" }\nz = """\nmulti"""\nf = 1_000.5e3\nh = 0xFF\nb = true\n"q.k" = 1\na.b.c = 2\n',
    b'a={]', b'a,b,c\n1,"x,y",3\n"q""q",,\r\n4,5\n', b'"unterminated,1\n2,3',
    bytes([0x83, 0xa1, 0x61, 0x01, 0xa1, 0x62, 0x92, 0xc3, 0xc0, 0xa1, 0x63, 0xcb]) + struct.pack(">d", 1.5),
    bytes([0xdd, 0xff, 0xff, 0xff, 0xff]), bytes([0xdf, 0x7f, 0xff, 0xff, 0xff]),
    bytes([0xdb, 0xff, 0xff, 0xff, 0xff, 0x41]), bytes([0xc6, 0x7f, 0xff, 0xff, 0xff]),
    bytes([0xc7, 0x05, 0x01, 1, 2, 3, 4, 5]), bytes([0xd9, 0xff]) + b"a" * 10,
    bytes([0xa2, 0x61, 0x61, 0x01, 0x61, 0x62, 0x82, 0xf5, 0xf6]),
    bytes([0x9b] + [0xff] * 8), bytes([0xbb, 0x7f] + [0xff] * 7),
    bytes([0x7f, 0x61, 0x61, 0x61, 0x62, 0xff]), bytes([0x9f, 0x01, 0x9f, 0x02, 0xff, 0xff]),
    bytes([0xc2, 0x49, 1, 0, 0, 0, 0, 0, 0, 0, 0]), bytes([0xfb]) + struct.pack(">d", float("nan")),
    bytes([0xd8, 0x20, 0x61, 0x61]), bytes([0x5b] + [0xff] * 8), bytes([0xf9, 0x7e, 0x00]),
    bytes([0x3b] + [0xff] * 8), bytes([0x1b] + [0xff] * 8), bytes([0xcf] + [0xff] * 8),
    b"(a+)+$", b"^(\\w+)@([a-z.]+)$", b"[a-z]{2,5}\\d*|x?", b"(?:a|b)*c{1000}", b"[\\]^-]", b"\\",
    b"a{99999}", b"(((((a)))))", b"[[:alpha:]]", b"\\b\\d+\\b", b"(a)\\1",
    b"%41%zz%", b"QUJD", b"deadbeef", b"MFRGG===",
]
DECODER_TOKENS = [
    b"\x00", b"\xff", b"\x7f", b"\x80", b'"', b"\\", b"{", b"}", b"[", b"]", b"<", b">", b"&", b";", b",",
    b"\n", b"\r", b"=", b".", b"-", b"e", b"9" * 30, b"\\u", b"\\ud83d", b"&#x110000;", b"&#0;", b"<!--", b"]]>",
    b"<![CDATA[", b"<!DOCTYPE", b"<?", b'"""', b"'''", b"[[", b"\xef\xbb\xbf", b"\xc0\x80", b"\xed\xa0\x80",
    b"\xf4\x90\x80\x80",
]
_LEN_PREFIX = [0x9b, 0xbb, 0xdd, 0xdf, 0xdb, 0xc6, 0x5b, 0x7b, 0xdc, 0xde, 0xda, 0xc5]
_NESTERS = [b"[", b'{"a":', b"<a>", b"\x91", b"\x81\xa1a", b"\x81\x01", b"(", b"[["]


def mutate_bytes(rng, data, corpus):
    d = bytearray(data)
    for _ in range(rng.randint(1, 6)):
        if not d:
            d = bytearray(b"x")
        k = rng.randint(0, 8)
        p = rng.randrange(len(d) + 1)
        if k == 0:
            d[rng.randrange(len(d))] = rng.randrange(256)
        elif k == 1:
            d[p:p] = rng.choice(DECODER_TOKENS)
        elif k == 2:
            del d[p:p + rng.randint(1, 8)]
        elif k == 3:
            q = rng.randrange(len(d) + 1)
            d[p:p] = d[q:q + rng.randint(1, 40)]
        elif k == 4:
            d[rng.randrange(len(d))] ^= 1 << rng.randrange(8)
        elif k == 5:
            d = d[:p]
        elif k == 6:
            s = rng.choice(corpus)
            q = rng.randrange(len(s) + 1)
            d[p:p] = s[q:q + rng.randint(1, 30)]
        elif k == 7:                                        # a length prefix that lies
            d[p:p] = bytes([rng.choice(_LEN_PREFIX)]) + bytes(rng.choice([0, 0x7f, 0xff]) for _ in range(rng.randint(1, 8)))
        else:                                               # deep nesting
            d[p:p] = rng.choice(_NESTERS) * rng.choice([10, 200, 2000, 50000])
    return bytes(d)


def _sanitizer_env():
    env = dict(os.environ)
    env.pop("YEET_SDK_OVERRIDE", None)          # monolithic: instrument the runtime as well
    env.update(YEET_NO_SDK="1", YEET_ASAN="1", NO_COLOR="1")
    return env


def _run_env():
    env = dict(os.environ)
    # allocator_may_return_null: an absurd size must reach the runtime's own bad_alloc handling
    # (a catchable "native error"), not abort inside ASan. Leak checking needs ptrace, which a
    # container often denies; a leak is not what this suite is hunting.
    env["ASAN_OPTIONS"] = "detect_leaks=0:allocator_may_return_null=1:abort_on_error=0"
    env["UBSAN_OPTIONS"] = "print_stacktrace=0"
    return env


def _feed(harness, indir):
    """-> None when the batch is clean, else (kind, last file name, evidence)."""
    try:
        p = subprocess.run([harness, indir], capture_output=True, timeout=BATCH_TIMEOUT, env=_run_env())
        err, out, rc, hung = p.stderr, p.stdout, p.returncode, False
    except subprocess.TimeoutExpired as e:
        err, out, rc, hung = e.stderr or b"", e.stdout or b"", None, True
    marks = [l[2:].decode("utf-8", "replace") for l in err.split(b"\n") if l.startswith(b"F ")]
    last = marks[-1] if marks else None
    if hung:
        return "hang", last, f"no result within {BATCH_TIMEOUT}s"
    ub = [l.decode("utf-8", "replace") for l in err.split(b"\n") if b"runtime error:" in l]
    if rc != 0 or b"ok" not in out:
        evid = [l.decode("utf-8", "replace") for l in err.split(b"\n")
                if b"ERROR: AddressSanitizer" in l or b"SUMMARY:" in l or b"runtime error:" in l or b"yeet: crash" in l]
        return "crash", last, f"exit {rc}: " + (" | ".join(evid[:3]) or err[-300:].decode("utf-8", "replace"))
    if ub:
        return "undefined behaviour", last, ub[0][:300]
    return None


def run_decoders():
    R.section(f"decoders  (seed {SEED}, {ROUNDS} batches of {BATCH})")
    with tempfile.TemporaryDirectory(prefix="yeet_fuzz_") as work:
        src = os.path.join(work, "decoder_harness.yeet")
        shutil.copy(os.path.join(_FUZZ, "decoder_harness.yeet"), src)
        harness = os.path.join(work, "decoder_harness")
        b = subprocess.run([sys.executable, _YEETC, "build", src, "-o", harness],
                           capture_output=True, text=True, cwd=work, env=_sanitizer_env())
        if b.returncode != 0:
            tail = (b.stdout + b.stderr)[-600:]
            if "asan" in tail.lower() or "sanitize" in tail.lower():
                R.skip("decoder harness", "this host cannot build with -fsanitize=address,undefined")
            else:
                R.fail("decoder harness builds under ASan+UBSan", tail)
            return
        R.ok("decoder harness builds under ASan+UBSan")

        def batch(name, inputs):
            indir = os.path.join(work, "in")
            shutil.rmtree(indir, ignore_errors=True)
            os.makedirs(indir)
            for i, data in enumerate(inputs):
                with open(os.path.join(indir, f"{i:04d}"), "wb") as f:
                    f.write(data)
            bad = _feed(harness, indir)
            if bad is None:
                R.ok(f"{name}: {len(inputs)} inputs, no crash, hang or sanitizer report")
                return True
            kind, last, evidence = bad
            data = b""
            if last and os.path.exists(os.path.join(indir, last)):
                with open(os.path.join(indir, last), "rb") as f:
                    data = f.read()
            path = _keep(f"decoder_{name.replace(' ', '_')}_{last}", data)
            R.fail(name, f"{kind} in input {last} ({len(data)} bytes)\n        {evidence}\n        input kept: {path}\n"
                         f"        replay: put it in a directory and run the ASan harness on that directory;\n"
                         f"        after the fix, copy it to tests/fuzz/regressions/")
            return False

        reg = _regressions(yeet=False)
        if reg:
            data = []
            for p in reg:
                with open(p, "rb") as f:
                    data.append(f.read())
            batch("regressions", data)
        rng = random.Random(SEED)
        corpus = list(DECODER_SEEDS)
        batch("seeds", list(DECODER_SEEDS))
        for r in range(ROUNDS):
            inputs = [mutate_bytes(rng, rng.choice(corpus), corpus) for _ in range(BATCH)]
            if batch(f"batch {r + 1}", inputs):
                corpus.extend(rng.sample(inputs, 5))        # let clean mutants breed


# ── 2. front end ───────────────────────────────────────────────────────────────

SOURCE_TOKENS = [
    "{", "}", "[", "]", "(", ")", "@[", "@(", "@with:<", "<", ">", "$\"", "\"", "\\", ";", ":", ",", "?", ".?", "??",
    "++", "<<", ">>", "==", "!", "~", "-", "+", "/*", "*/", "//", "\n", "\x00", "\t", "…", "‮", "é",
    "class ", "enum ", "protocol ", "extend ", "import ", "const ", "readonly ", "computed ", "private ", "weak ",
    "init", "self", "super", "if ", "else ", "match ", "guard ", "try ", "catch:", "throw ", "return ", "repeat ",
    "until ", "unchecked ", " as ", " do:", " with:", "null", "true", "void", "Int", "Float?", "Array#", "Map#",
    "9223372036854775808", "0xFFFFFFFFFFFFFFFFF", "1e999", "0x", "1.", "._", "_", "{{", "}}",
]


def _source_corpus():
    files = sorted(glob.glob(os.path.join(_HERE, "parser", "inputs", "*.yeet")))
    files += sorted(glob.glob(os.path.join(_HERE, "scalar_diff", "*.yeet")))
    out = []
    for p in files:
        with open(p, encoding="utf-8", errors="replace") as f:
            out.append(f.read())
    return out


def mutate_source(rng, text, corpus):
    for _ in range(rng.randint(1, 5)):
        if not text:
            text = "class Main { }"
        k = rng.randint(0, 7)
        p = rng.randrange(len(text) + 1)
        if k == 0:
            text = text[:p] + rng.choice(SOURCE_TOKENS) + text[p:]
        elif k == 1:
            text = text[:p] + text[p + rng.randint(1, 20):]
        elif k == 2:
            q = rng.randrange(len(text) + 1)
            text = text[:p] + text[q:q + rng.randint(1, 80)] + text[p:]
        elif k == 3:
            text = text[:p]
        elif k == 4:
            other = rng.choice(corpus)
            q = rng.randrange(len(other) + 1)
            text = text[:p] + other[q:q + rng.randint(1, 120)] + text[p:]
        elif k == 5:                                        # deep nesting
            opener, closer = rng.choice([("[", "]"), ("(", ")"), ("{", "}"), ("@[", "]"), ("-", ""), ("!", "")])
            n = rng.choice([50, 500, 5000])
            text = text[:p] + opener * n + "x" + closer * n + text[p:]
        elif k == 6:                                        # swap two spans
            q = rng.randrange(len(text) + 1)
            a, b = sorted((p, q))
            w = rng.randint(1, 30)
            text = text[:a] + text[b:b + w] + text[a + w:b] + text[a:a + w] + text[b + w:]
        else:
            text = text[:p] + rng.choice(["\"", "$\"{", "/*", "@(Int)x do:{"]) + text[p:]
    return text


def _check_one(args):
    name, text, work = args
    src = os.path.join(work, name)
    with open(src, "w", encoding="utf-8", errors="surrogateescape") as f:
        f.write(text)
    env = dict(os.environ, NO_COLOR="1")
    if not env.get("YEET_SDK_OVERRIDE"):
        env.setdefault("YEET_NO_SDK", "1")
    try:
        p = subprocess.run([sys.executable, _YEETC, "check", src], capture_output=True, text=True,
                           errors="replace", cwd=work, env=env, timeout=CHECK_TIMEOUT)
    except subprocess.TimeoutExpired:
        return name, text, f"`yeetc check` did not finish within {CHECK_TIMEOUT}s"
    out = p.stdout + p.stderr
    if "Traceback (most recent call last)" in out:
        tail = [l for l in out.splitlines() if l.strip()][-1][:200]
        return name, text, f"Python traceback instead of a Yeet diagnostic: {tail}"
    if p.returncode not in (0, 1):
        return name, text, f"exit code {p.returncode}"
    return name, text, None


def run_front_end():
    corpus = _source_corpus()
    R.section(f"front end  (seed {SEED}, {SOURCES} mutated sources through `yeetc check`)")
    if not corpus:
        R.fail("front-end corpus", "no .yeet files under tests/parser/inputs or tests/scalar_diff")
        return
    rng = random.Random(SEED)
    jobs = []
    for p in _regressions(yeet=True):
        with open(p, encoding="utf-8", errors="replace") as f:
            jobs.append((f"reg_{os.path.basename(p)}", f.read()))
    n_reg = len(jobs)
    for i in range(SOURCES):
        jobs.append((f"m{i:04d}.yeet", mutate_source(rng, rng.choice(corpus), corpus)))
    bad = []
    with tempfile.TemporaryDirectory(prefix="yeet_fuzz_src_") as work:
        workers = 1 if os.environ.get("YEET_JOBS", "").strip() == "1" else 2
        with ThreadPoolExecutor(max_workers=workers) as pool:
            for name, text, problem in pool.map(_check_one, [(n, t, work) for n, t in jobs]):
                if problem:
                    bad.append((name, text, problem))
    for name, text, problem in bad[:10]:
        path = _keep(f"frontend_{name}", text.encode("utf-8", "surrogateescape"))
        R.fail(name, f"{problem}\n        source kept: {path}\n        after the fix, copy it to tests/fuzz/regressions/")
    if len(bad) > 10:
        R.fail("front end", f"{len(bad) - 10} more failing sources not listed")
    if not bad:
        note = f" (+{n_reg} regressions)" if n_reg else ""
        R.ok(f"{SOURCES} mutated sources{note}: each accepted or rejected with a Yeet diagnostic")


def main():
    if _want("decoders"):
        run_decoders()
    if _want("front"):
        run_front_end()
    return R.finish()


if __name__ == "__main__":
    raise SystemExit(main())
