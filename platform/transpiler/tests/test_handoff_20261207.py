#!/usr/bin/env python3
"""
test_handoff_20261207.py — front-end behaviour that `yeet check` must get right.
Each case is something `yeet check` got wrong: a wrong
diagnostic, a false warning, or — a common thread of the second group — source that
passed the check and then failed in g++.

What is pinned:
  • null narrowing survives `continue` and `break`, as it does `return` —
    and still does not survive an arm that falls through, or a `break` in a nested loop;
  • a reserved word used as a name is called that, not a missing semicolon;
    `and` / `or` get a hint that names `&&` / `||`;
  • the SQL injection lint accepts text that is constant on every path and still flags
    text that is not; the shell lint follows the same rule;
  • `null` is spelled by its own position, not by the enclosing method's return type
    and a ternary with a null arm is a nullable value;
  • the dot form of a user class's no-argument method is a call;
  • `[ConsoleStream write:…]` is refused by the front end.

The run-time side of the same items is in
platform/modules/Yeet.Core/tests/HandoffLanguageTests.yeet.

Runs in-process through yeetc._parse_and_codegen. Standalone or via run_all_tests.py.
"""
import sys, os, io, re, contextlib, tempfile, shutil
_HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.dirname(os.path.dirname(_HERE)))   # platform/ for transpiler.*
from transpiler import yeetc

sys.path.insert(0, _HERE)
from _report import Reporter
R = Reporter("Handoff 2026-12-07    (narrowing, reserved words, null spelling, dot form, lints)")
_ANSI = re.compile(r"\x1b\[[0-9;]*m")


def run(src):
    """(ok, cpp, out): compile `src` in-process; `out` is everything printed."""
    d = tempfile.mkdtemp(prefix="yeet_handoff_")
    path = os.path.join(d, "main.yeet")
    with open(path, "w") as f:
        f.write("// yeet:allow-multiclass\n" + src)
    buf, cpp, ok = io.StringIO(), "", True
    try:
        with contextlib.redirect_stdout(buf), contextlib.redirect_stderr(buf):
            res = yeetc._parse_and_codegen(path)
            cpp = res[3] or ""
    except SystemExit:
        ok = False
    except Exception as e:  # noqa: BLE001
        ok = False
        buf.write(f"\n__OTHER__ {type(e).__name__}: {e}")
    finally:
        shutil.rmtree(d, ignore_errors=True)
    return ok, cpp, _ANSI.sub("", buf.getvalue())


def main_with(body, classes="", imports=""):
    return f"{imports}\n{classes}\nclass App {{\n    + (void) main {{\n{body}\n    }}\n}}\n"


def accepts(name, src):
    ok, _cpp, out = run(src)
    return R.record(name, ok, out[-400:])


def refuses(name, src, *needles):
    ok, _cpp, out = run(src)
    return R.record(name, (not ok) and all(n in out for n in needles), out[-500:] or "accepted")


# ── narrowing after continue / break ─────────────────────────────────────
LOOP = '''        Map#String m = [Map initWithKeys:String withValues:String];
        Array#String xs = @["a", "b"];
        Int i = 0;
        until (i >= [xs count]) {
            String? v = [m get:[xs at:i]];
            i = i + 1;
            %s
            String s = v;
        }'''
accepts("`if (v == null) { continue; }` narrows v", main_with(LOOP % "if (v == null) { continue; }"))
accepts("`if (v == null) { break; }` narrows v", main_with(LOOP % "if (v == null) { break; }"))
accepts("`if (v != null) { … } else { continue; }` narrows v", main_with(LOOP % "if (v != null) { i = i + 0; } else { continue; }"))
accepts("every path of a nested if leaves", main_with(LOOP % "if (v == null) { if (i > 5) { break; } else { continue; } }"))
refuses("an arm that falls through does not narrow",
        main_with(LOOP % "if (v == null) { i = i + 0; }"), "is not optional")
refuses("an arm that only sometimes leaves does not narrow",
        main_with(LOOP % "if (v == null) { if (i > 5) { continue; } }"), "is not optional")
refuses("a `break` that belongs to a nested loop does not narrow",
        main_with(LOOP % "if (v == null) { until (true) { break; } }"), "is not optional")
refuses("narrowing by `break` ends with the loop",
        main_with('''        Map#String m = [Map initWithKeys:String withValues:String];
        String? v = [m get:"a"];
        until (true) { if (v == null) { break; } v = null; }
        String s = v;'''), "is not optional")

# ── a reserved word as a name ────────────────────────────────────────────
for word in ("until", "repeat", "match", "guard"):
    refuses(f"`String {word} = …` says '{word}' is a reserved word",
            main_with(f'        String {word} = "x";'), f"'{word}' is a reserved word", "Choose another name")
ok, _cpp, out = run(main_with('        String until = "x";'))
R.record("… and no longer suggests a missing semicolon", "forget a semicolon" not in out and "Expected SEMICOLON" not in out, out[-300:])
ok, _cpp, out = run(main_with("        Int x = 1\n        Int y = 2;"))
R.record("a real missing semicolon is still reported as one", (not ok) and "Expected SEMICOLON" in out and "forget a semicolon" in out, out[-300:])
ok, _cpp, out = run(main_with("        Bool a = true;\n        if (a and a) { }"))
R.record("`and` gets a hint naming `&&`", (not ok) and "'&&' for and" in out, out[-300:])
ok, _cpp, out = run(main_with("        Bool a = true;\n        if (a or a) { }"))
R.record("`or` gets a hint naming `||`", (not ok) and "'||' for or" in out, out[-300:])

# ── the injection lints and constant text ────────────────────────────────
SQL = "import Yeet.Database.SQLite: DB;\nimport Yeet.Foundation.OS: OS;"


def sql_warns(body):
    ok, _cpp, out = run(f"{SQL}\nclass App {{\n    + (void) run:(DB)db with:(String)user flag:(Bool)b {{\n{body}\n    }}\n    + (void) main {{ }}\n}}\n")
    if not ok:
        return None, out
    return any("warning:" in l and ("SQL" in l or "/bin/sh" in l) for l in out.splitlines()), out


def quiet(name, body):
    w, out = sql_warns(body)
    R.record(name, w is False, out[-400:])


def warns(name, body):
    w, out = sql_warns(body)
    R.record(name, w is True, out[-400:] or "no warning")


quiet("a ternary of two literals is constant SQL",
      '        String sql = b ? "SELECT 1" : "SELECT 2";\n        Array r = [db query:sql];')
quiet("an if-chain assigning literals is constant SQL",
      '        String sql = "SELECT 1";\n        if (b) { sql = "SELECT 2"; } else { sql = "SELECT " ++ "3"; }\n        Array r = [db query:sql];')
quiet("a ternary at the call, over a literal and a constant local",
      '        String a = "SELECT 1";\n        Array r = [db query:(b ? "SELECT 4" : a)];')
quiet("the shell lint follows the same rule (owner, 2026-12-07): constant text is quiet",
      '        String cmd = b ? "ls" : "pwd";\n        Int e = [OS shell:cmd];')
warns("… and a command with a parameter in it still warns",
      '        String cmd = "ls " ++ user;\n        Int e = [OS shell:cmd];')
quiet("a query extended in steps with constant text is constant SQL",
      '        String sql = "SELECT 1";\n        if (b) { sql = sql ++ " WHERE 1"; }\n        Array r = [db query:sql];')
quiet("… and so are two locals built from each other and literals",
      '        String x = "SELECT 1";\n        String sql = x ++ " ";\n        x = sql ++ "x";\n        sql = x;\n        Array r = [db query:sql];')
warns("… but one step that adds a parameter is not",
      '        String sql = "SELECT 1";\n        if (b) { sql = sql ++ " WHERE 1"; }\n        sql = sql ++ user;\n        Array r = [db query:sql];')
warns("… nor a step that adds a local built from a parameter",
      '        String w = " WHERE " ++ user;\n        String sql = "SELECT 1";\n        sql = sql ++ w;\n        Array r = [db query:sql];')
warns("a concatenation with a parameter is not constant",
      '        String sql = "SELECT " ++ user;\n        Array r = [db query:sql];')
warns("a parameter is not constant", '        Array r = [db query:user];')
warns("a ternary with one non-constant arm is not constant",
      '        String sql = b ? "SELECT 1" : user;\n        Array r = [db query:sql];')
warns("a local assigned a non-constant LATER in a loop is not constant",
      '        String sql = "SELECT 1";\n        until (true) { Array r = [db query:sql]; sql = user; }')
warns("an interpolation is not constant", '        Array r = [db query:$"SELECT {user}"];')
warns("two locals assigned from each other prove nothing",
      '        String a = user;\n        String c = a;\n        a = c;\n        Array r = [db query:c];')

# ── how `null` is spelled ───────────────────────────────────────────────
NULLS = '''class Reader { Int n = 0; }
class Holder {
    Reader? reader;
    - (%s) frame:(Bool)c {
        Reader? r = self.reader;
        if (r != null) { self.reader = null; }
        Reader? q = c ? null : r;
        %s
    }
}
'''
for rt, ret in (("Bytes?", "return null;"), ("Int?", "return c ? null : 5;"), ("String?", 'return c ? null : "s";')):
    ok, cpp, out = run(NULLS % (rt, ret) + main_with(""))
    body = cpp[cpp.find("Holder::frame"):] if "Holder::frame" in cpp else cpp
    R.record(f"in a ({rt}) method, `r != null` on an object is a pointer test",
             ok and "r != ::std::nullopt" not in cpp and "reader = ::std::nullopt" not in cpp, out[-300:])
    R.record(f"in a ({rt}) method, the returned null is an empty optional",
             ok and "::std::nullopt" in body, out[-300:])
refuses("a ternary with a null arm cannot initialise a non-optional",
        main_with('        Bool c = true;\n        String s = c ? null : "a";'), "is not optional")
accepts("… but `a != null ? a : \"x\"` is not nullable",
        main_with('        Map#String m = [Map initWithKeys:String withValues:String];\n        String? a = [m get:"k"];\n        String s = a != null ? a : "x";'))

# ── the dot form of a user class's method ───────────────────────────────
# It used to be compiled as the send. L2: a method is sent, never
# read with a dot — `b.count` is refused, naming `[b count]`; a field stays a dot read.
BAG = "class Bag {\n    Int size = 2;\n    - (Int) count { return 3; }\n    - (Int) plus:(Int)n { return n; }\n}\n"
ok, cpp, out = run(BAG + main_with("        Bag b = [Bag init];\n        Int n = b.count;"))
R.record("`b.count` on a user class is refused, naming the send",
         not ok and "'count' is a method of 'Bag', not a property" in out and "[b count]" in out, out[-300:])
ok, cpp, out = run(BAG + main_with("        Bag b = [Bag init];\n        Int n = [b count];\n        Int k = b.size;"))
R.record("`[b count]` is the call", ok and re.search(r"->count\(\)", cpp) is not None, out[-300:])
R.record("… and a property read is still a member read", ok and re.search(r"->size\(\)", cpp) is None, "")

# ──  on the owner's machine: the synthesized send has a stable identity ─────────
# The receivers pass caches types by id(node). A send rebuilt per call was freed and its
# id reused, so one dot access could be typed as another; which ones collided depended
# on the allocator. One node per dot access, and the pass pins what it caches.
from transpiler.codegen import CppCodeGen as _CG
from transpiler import receivers as _rcv
class _DA:                                              # the two fields the helper reads
    def __init__(self, r, p): self.receiver, self.property_name, self.line, self.col = r, p, 1, 1
_d1, _d2 = _DA(object(), "name"), _DA(object(), "me")
_s1 = _CG._dot_form_as_send(None, _d1)
R.record("the send a dot access stands for is the same node every time",
         _CG._dot_form_as_send(None, _d1) is _s1 and _CG._dot_form_as_send(None, _d1) is _s1, "")
R.record("… and two dot accesses never share one", _CG._dot_form_as_send(None, _d2) is not _s1
         and _CG._dot_form_as_send(None, _d2).parts[0].selector == "me", "")
_src = open(_rcv.__file__).read()
R.record("the receivers pass keeps alive every node its id-keyed caches know",
         _src.count("self._pinned.append(") == 2 and "self._pinned = []" in _src, "")
_env = dict(os.environ, PYTHONMALLOC="malloc")
import subprocess as _sp
_p = _sp.run([sys.executable, os.path.join(_HERE, "test_receivers.py")], env=_env,
             capture_output=True, text=True, timeout=1200) if os.environ.get("PYTHONMALLOC") != "malloc" else None
R.record("the receivers suite agrees with codegen under a different allocator (PYTHONMALLOC=malloc)",
         _p is None or _p.returncode == 0, "" if _p is None else _ANSI.sub("", _p.stdout)[-600:])

# ── ConsoleStream has no write: ─────────────────────────────────────────
refuses("`[out write:\"hi\"]` on a ConsoleStream is a Yeet error",
        main_with('        ConsoleStream out = [Console stdout];\n        [out write:"hi"];'), "'ConsoleStream' has no method 'write'")
accepts("the routed writers are unaffected",
        main_with('        ConsoleStream out = [Console stdout];\n        [out writeLine:"a"];\n        [out writeText:"b"];\n        [out flush];'))

sys.exit(R.finish())
