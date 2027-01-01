#!/usr/bin/env python3
"""
test_dot_queries_l2.py — a method is sent, never read with a dot (1.0 readiness handoff L2,
"if it's a function make it bracket notation, no voodoo").

A dot reads a property: a stored field or a `computed` one. Every method — of a class of the
program, an extension, a built-in type or a platform type, with or without an argument — is
sent, and its dot form (`xs.count`, `x.?name`) is refused with the send as the hint. Bytes and
MemoryMap report their size as `count`, like the collections. The manifests carry no
method-backed property any more; a no-argument const read is a selector flagged `query`.
`yeet migrate` rewrites the dot forms of earlier code.
"""
import glob
import json
import os
import shutil
import subprocess
import sys
import tempfile

_HERE = os.path.dirname(os.path.abspath(__file__))
_TRANSPILER = os.path.dirname(_HERE)
_PLATFORM = os.path.dirname(_TRANSPILER)
sys.path.insert(0, _PLATFORM)
sys.path.insert(0, _TRANSPILER)
sys.path.insert(0, _HERE)
from _report import Reporter  # noqa: E402
from transpiler.lexer import Lexer  # noqa: E402
from transpiler.parser import Parser  # noqa: E402
from transpiler.codegen import CppCodeGen, CodeGenError  # noqa: E402
from transpiler import dot_queries  # noqa: E402

R = Reporter("L2 dot queries        (a method is sent; a dot reads a property; yeet migrate)")

METHOD = "is a method of"

CLASSES = ("// yeet:allow-multiclass\n"
           "class Bag {\n"
           "    Int size = 0;\n"
           "    computed Int twice { get { return self.size * 2; } }\n"
           "    - (Int) total { return self.size * 3; }\n"
           "    - (Array#Int?) maybe { return null; }\n"
           "}\n"
           "extend Bag+Probe { - (Int) half { return self.size / 2; } }\n")


def gen(src):
    """-> (cpp, None) or (None, 'message  → hint')."""
    try:
        return CppCodeGen().generate(Parser(Lexer(src).tokenize()).parse()), None
    except CodeGenError as e:
        return None, f"{e}  → {getattr(e, 'hint', '') or ''}"


def main_of(body):
    return CLASSES + "class App {\n    + (void) main {\n" + body + "\n    }\n}\n"


SETUP = ("        Bag b = [Bag init];\n        Bag? m = [Bag init];\n"
         "        Array#Int xs = @[1, 2];\n        Map#Int ages = [Map initWithKeys:String withValues:Int];\n"
         "        Set#String tags = [Set initWithType:String];\n        String s = \"abc\";\n"
         "        Bytes d = [Bytes fromString:\"ab\"];\n")

R.section("the dot form of a method is refused, with the send as the hint")
for label, line, words, hint in [
    ("a method of a class of the program", "Int n = b.total;", "'total' is a method of 'Bag'", "[b total]"),
    ("... through .?", "Int? n = m.?total;", "'total' is a method of 'Bag'", "[?m total]"),
    ("an extension method", "Int n = b.half;", "'half' is a method of 'Bag'", "[b half]"),
    ("... through .?", "Int? n = m.?half;", "'half' is a method of 'Bag'", "[?m half]"),
    ("Array count", "Int n = xs.count;", "'count' is a method of 'Array'", "[xs count]"),
    ("Array isEmpty", "Bool e = xs.isEmpty;", "'isEmpty' is a method of 'Array'", "[xs isEmpty]"),
    ("Map keys", "Array k = ages.keys;", "'keys' is a method of 'Map'", "[ages keys]"),
    ("Set count", "Int n = tags.count;", "'count' is a method of 'Set'", "[tags count]"),
    ("String length", "Int n = s.length;", "'length' is a method of 'String'", "[s length]"),
    ("Bytes count", "Int n = d.count;", "'count' is a method of 'Bytes'", "[d count]"),
    ("Bytes length names count", "Int n = d.length;", "'Bytes' has no property 'length': its size is `count`",
     "[d count]"),
    ("self, inside a method", None, "'total' is a method of 'Bag'", "[self total]"),
    ("a receiver that is not a plain name", "Int n = [xs at:0].abs;", METHOD, "[x abs]"),
]:
    if line is None:
        src = ("// yeet:allow-multiclass\nclass Bag {\n    Int size = 0;\n    - (Int) total { return 1; }\n"
               "    - (Int) more { return self.total + 1; }\n}\nclass App { + (void) main { } }\n")
    else:
        src = main_of(SETUP + "        " + line)
    cpp, err = gen(src)
    R.record(f"{label}: refused", err is not None and words in err and hint in err and "yeet migrate" in err
             or (err is not None and words in err and hint in err and "its size is" in words),
             err or "(accepted)")

R.section("a dot still reads a property")
for label, line, want in [
    ("a stored field", "Int n = b.size;", "->size"),
    ("a computed property", "Int n = b.twice;", "get_twice()"),
    ("a stored field through .?", "Int? n = m.?size;", "->size"),
]:
    cpp, err = gen(main_of(SETUP + "        " + line))
    R.record(f"{label}: compiles", err is None and want in (cpp or ""), err or "")

R.section("a class of the program shadows a platform type of the same name")
for label, src in [
    ("an app's own Date: its field `day` is a field (Time's Date has a `day` query)",
     "// yeet:allow-multiclass\nclass Date { Int day; - initWithDay:(Int)d { self.day = d; } }\n"
     "class App { + (void) main { Date d = [Date initWithDay:3]; Int x = d.day; } }\n"),
    ("an app's own Duration: `seconds` is its field",
     "// yeet:allow-multiclass\nclass Duration { Int seconds = 0; }\n"
     "class App { + (void) main { Duration d = [Duration init]; Int x = d.seconds; } }\n"),
]:
    cpp, err = gen(src)
    R.record(label, err is None, err or "")

R.section("the sends compile")
for label, line, want in [
    ("[b total]", "Int n = [b total];", "->total()"),
    ("[?m total]", "Int? n = [?m total];", "->total()"),
    ("[b half] (an extension)", "Int n = [b half];", "__ext_Bag_half(b)"),
    ("[xs count]", "Int n = [xs count];", "xs.size()"),
    ("[s length]", "Int n = [s length];", "s.size()"),
    ("[d count] (Bytes)", "Int n = [d count];", "d.count()"),
    ("[ages keys]", "Array#String k = [ages keys];", "ages"),
]:
    cpp, err = gen(main_of(SETUP + "        " + line))
    R.record(f"{label} compiles", err is None and want in (cpp or ""), err or (cpp or "")[-400:])

R.section("[?x m] on a nullable value-type receiver reads it through its narrowed read (as .? did)")
for label, line, want in [
    ("an Array#Int? — (*_yopt)", "Int n = [?[b maybe] count] ?? 0;", r"(*_yopt"),
    ("an Int? — the Value's unbox", "Int? k = 3;\n        Int n = [?k abs] ?? 0;", ".unbox<int64_t>()"),
    ("a String? — the Value itself", "String? t = s;\n        Int n = [?t length] ?? 0;", "_yopt"),
]:
    cpp, err = gen(main_of(SETUP + "        " + line))
    _ln = next((l for l in (cpp or "").split("\n") if " n = " in l), "")
    R.record(label, err is None and want in _ln, err or _ln[:400])

R.section("the manifests: no method-backed property; a no-argument read is a query selector")
import platform_dirs  # noqa: E402  — the one list of platform modules (§3.10)
_mans = sorted(m for d in platform_dirs.present_roots(_PLATFORM)
               for m in glob.glob(os.path.join(d, "extern", "manifests", "*.manifest.json")))
_props_with_calls, _queries, _bad_queries = [], 0, []
for f in _mans:
    m = json.load(open(f))
    for t, ps in (m.get("properties") or {}).items():
        for p, v in ps.items():
            if isinstance(v, dict) and (v.get("call") or "").rstrip().endswith(")"):
                _props_with_calls.append(f"{t}.{p}")
    for r in m.get("routing", []):
        for s_ in r.get("selectors", []):
            if s_.get("query"):
                _queries += 1
                if ":" in s_["selector"] or "{0}" in (s_.get("call") or ""):
                    _bad_queries.append(f"{r['receiver_type']} {s_['selector']}")
R.record("no committed property is a call (every property is a field)", not _props_with_calls,
         ", ".join(_props_with_calls[:10]))
R.record("query selectors exist, and every one takes no argument", _queries > 100 and not _bad_queries,
         f"{_queries} queries; bad: {_bad_queries[:10]}")
_core = json.load(open(glob.glob(os.path.join(_PLATFORM, "modules", "Yeet.Core", "extern", "core.module.json"))[0]))
_bytes = [s_ for g in _core.get("sugar", []) if g.get("receiver_type") == "Bytes" for s_ in g.get("selectors", [])]
R.record("Bytes reports its size as count, and has no length",
         any(s_["selector"] == "count" for s_ in _bytes) and not any(s_["selector"] == "length" for s_ in _bytes),
         str([s_["selector"] for s_ in _bytes]))

R.section("a no-argument selector cannot be a keyword (`[d protocol]` does not parse)")
_kw = json.load(open(os.path.join(_TRANSPILER, "yeet_lexer", "lexer_tokens.json")))["keywords"]
_sys_path_tools = os.path.join(_TRANSPILER, "tools")
_gm_src = open(os.path.join(_sys_path_tools, "gen_manifest.py")).read()
_exempt = {"init", "repeat"}
R.record("gen_manifest exempts exactly init and repeat", 'SELECTOR_KEYWORDS = frozenset({"init", "repeat"})' in _gm_src, "")
_wrong = []
for k in _kw:
    _parses = True
    try:
        Parser(Lexer(f"class App {{ + (void) main {{ Int x = 1; [x {k}]; }} }}").tokenize()).parse()
    except Exception:
        _parses = False
    if _parses != (k in _exempt):
        _wrong.append(k)
R.record("... and those are the keywords the parser takes as a selector", not _wrong, str(_wrong))

R.section("dot_queries.rewrite: one record, one edit")
def _site(line, col, dline, dcol, prop, opt=False, send=None):
    return (line, col, dline, dcol, prop, opt, send or prop)
for label, text, sites, want in [
    ("a plain receiver", "Int n = xs.count;", {_site(1, 9, 1, 11, "count")}, "Int n = [xs count];"),
    ("an optional", "Int? n = m.?total;", {_site(1, 10, 1, 11, "total", True)}, "Int? n = [?m total];"),
    ("a renamed query (Bytes length)", "Int n = d.length;", {_site(1, 9, 1, 10, "length", False, "count")},
     "Int n = [d count];"),
    ("a chain (two records)", "Int n = xs.first.abs;", {_site(1, 9, 1, 11, "first"), _site(1, 9, 1, 17, "abs")},
     "Int n = [[xs first] abs];"),
    ("a parenthesised receiver", "Int n = (s ++ t).length;", {_site(1, 10, 1, 17, "length")},
     "Int n = [(s ++ t) length];"),
    ("a send as the receiver", "Int n = [xs at:0].abs;", {_site(1, 9, 1, 18, "abs")}, "Int n = [[xs at:0] abs];"),
    ("over two lines", "Int n = xs\n    .count;", {_site(1, 9, 2, 5, "count")}, "Int n = [xs\n     count];"),
]:
    got, skipped = dot_queries.rewrite(text, sites)
    R.record(f"{label}", got == want and not skipped, f"{got!r} (skipped {skipped})")
got, skipped = dot_queries.rewrite("Int n = xs.counter;", {_site(1, 9, 1, 11, "count")})
R.record("a record whose name is only a prefix of the text's is skipped, the text kept",
         got == "Int n = xs.counter;" and skipped, repr(got))
got, skipped = dot_queries.rewrite("Int n = xs.size;", {_site(1, 9, 1, 11, "count")})
R.record("a stale record (the text says something else) is skipped, the text kept",
         got == "Int n = xs.size;" and skipped, repr(got))

R.section("yeet migrate rewrites a project (pass 4)")
_tmp = tempfile.mkdtemp(prefix="yeet_l2_migrate_")
try:
    proj = os.path.join(_tmp, "p")
    os.makedirs(os.path.join(proj, "src"))
    os.makedirs(os.path.join(proj, "tests"))
    with open(os.path.join(proj, "yeet.json"), "w") as f:
        json.dump({"name": "p", "namespace": "Mig", "version": "0.1.0", "entry": "src/main.yeet"}, f)
    main_src = (CLASSES + "class App { + (void) main {\n" + SETUP +
                "        Int n = xs.count + b.total + d.length + [xs at:0].abs + b.size + b.twice;\n"
                "        Int? k = m.?total;\n"
                "        [[Console stdout] writeLine:$\"{n} {xs.isEmpty} {k ?? 0} {(s ++ s).length}\"];\n"
                "} }\n")
    with open(os.path.join(proj, "src", "main.yeet"), "w") as f:
        f.write(main_src)
    with open(os.path.join(proj, "tests", "CountTests.yeet"), "w") as f:
        f.write("class CountTests : YeetTest { - (void) testCount { Array#Int xs = @[1]; "
                "[self assert:xs.count == 1]; } }\n")
    yeetc = os.path.join(_TRANSPILER, "yeetc.py")

    def migrate(*extra):
        r = subprocess.run([sys.executable, yeetc, "migrate", proj, *extra], capture_output=True, text=True,
                           timeout=900)
        return r.returncode, r.stdout + r.stderr
    rc, out = migrate("--check")
    R.record("--check reports the sites and changes nothing (exit 1)",
             rc == 1 and "7 method dot forms would become sent" in out and "1 method dot form would become sent" in out
             and open(os.path.join(proj, "src", "main.yeet")).read() == main_src, out[-800:])
    rc, out = migrate()
    got = open(os.path.join(proj, "src", "main.yeet")).read()
    want_line = "        Int n = [xs count] + [b total] + [d count] + [[xs at:0] abs] + b.size + b.twice;\n"
    R.record("a run rewrites them: methods sent, fields and computed properties kept",
             rc == 0 and want_line in got and "Int? k = [?m total];" in got
             and "{[xs isEmpty]}" in got and "{[(s ++ s) length]}" in got, got[-700:] + out[-400:])
    R.record("... the tests too",
             "[self assert:[xs count] == 1]" in open(os.path.join(proj, "tests", "CountTests.yeet")).read(), "")
    r = subprocess.run([sys.executable, yeetc, "check", os.path.join(proj, "src", "main.yeet")],
                       capture_output=True, text=True, timeout=600)
    R.record("the migrated program compiles", r.returncode == 0, (r.stdout + r.stderr)[-600:])
    rc, out = migrate("--check")
    R.record("... and a second --check finds nothing", rc == 0 and "0 would change" in out, out[-500:])
finally:
    shutil.rmtree(_tmp, ignore_errors=True)

sys.exit(R.finish())
