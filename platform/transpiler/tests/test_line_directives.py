#!/usr/bin/env python3
"""
test_line_directives.py — real `#line` directives for a debug build (debugger D1;
docs/yeet_debugger_design.md §5.1, §8).

Transpiler layer: no C++ compiler. What a compiler and a debugger make of the
directives is test_line_directives_compile.py.

Pins:
  * with the flag off (emit, check, release, every direct generate() caller) the
    generated C++ carries no statement-end sentinel — nothing changed for them;
  * with it on, every `// yeet:N` has its `// yeet:end`, and taking the sentinels
    out gives back the plain output: the flag adds comments and nothing else;
  * line_directives.apply() attributes each statement's lines to its Yeet line,
    returns to the enclosing statement when an inner one ends, attributes the
    frame guard to the method's entry line, and leaves generated glue on the
    generated file at its REAL line number;
  * apply() never changes a line of code, and is a no-op without sentinels;
  * the compile-error translator uses a `.yeet` location g++ reports directly.
"""
import contextlib
import io
import os
import re
import sys
import tempfile

_HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, _HERE)
sys.path.insert(0, os.path.dirname(os.path.dirname(_HERE)))
from _report import Reporter

from transpiler import line_directives as LD
from transpiler import yeetc

R = Reporter("Line directives       (debugger D1: `// yeet:N` markers become real #line in a debug build)")

_ANSI = re.compile(r"\x1b\[[0-9;]*m")
_LINE = re.compile(r'^#line (\d+) "(.*)"$')
# Names codegen numbers from a process-wide counter: equal programs differ in them.
_COUNTERS = re.compile(r'(_y[A-Za-z]+|__YeetCb_)\d+')

PROGRAM = '''class Counter {
    Int _value;

    - initWithValue:(Int)n {
        self._value = n;
    }

    - (void) increment {
        self._value = self._value + 1;
    }

    - (Int) value {
        return self._value;
    }
}

class Main {
    + (Int) main {
        ConsoleStream out = [Console stdout];
        Counter c = [Counter initWithValue:3];
        repeat 3 as i {
            [c increment];
            if (i == 1) {
                [out writeLine:$"mid {i}"];
            }
        }
        Array#Int xs = @[1, 2, 3];
        Int total = 0;
        [xs forEach:@(Int)x with:<total> do:{
            total = total + x;
        }];
        [out writeLine:[total toString]];
        return 0;
    }
}
'''

root = tempfile.mkdtemp(prefix="linedir_")
SRC = os.path.join(root, "probe.yeet")
with open(SRC, "w") as f:
    f.write("// yeet:allow-multiclass\n" + PROGRAM)
OFFSET = 1          # the allow-multiclass line: PROGRAM line n is file line n + 1
GEN = os.path.join(root, "probe_src.cpp")


def codegen(**kw):
    sink = io.StringIO()
    with contextlib.redirect_stderr(sink), contextlib.redirect_stdout(sink):
        return _COUNTERS.sub(r'\1N', yeetc._parse_and_codegen(SRC, **kw)[3])


def attribution(text):
    """[(physical_line_no, presumed_file, presumed_line, text)] for each code line,
    as a compiler reading the `#line` directives would have it."""
    cur = (None, 1)
    rows = []
    for i, ln in enumerate(text.split('\n'), 1):
        m = _LINE.match(ln)
        if m:
            cur = (m.group(2), int(m.group(1)))
            continue
        s = ln.strip()
        if s and not s.startswith('//'):
            rows.append((i, cur[0], cur[1], ln))
        cur = (cur[0], cur[1] + 1)
    return rows


# ── the codegen flag ────────────────────────────────────────────────────────
R.section("codegen: the statement-end sentinel is opt-in")
plain = codegen()
marked = codegen(line_marks=True)
release = codegen(line_marks=True, release=True)
R.record("flag off: no `// yeet:end` in the output (emit / check / tests see what they always did)",
         LD.END_SENTINEL not in plain)
R.record("a release build never carries it, even when asked", LD.END_SENTINEL not in release)
R.record("flag on: the sentinels are there", LD.END_SENTINEL in marked)
R.record("... and removing them gives back the plain output, byte for byte",
         '\n'.join(l for l in marked.split('\n') if l.strip() != LD.END_SENTINEL) == plain)
_n_open = len(re.findall(r'//\s*yeet:\d+\s*$', marked, re.M))
_n_close = sum(1 for l in marked.split('\n') if l.strip() == LD.END_SENTINEL)
R.record("... one per statement marker", _n_open == _n_close and _n_open > 0, f"{_n_open} markers, {_n_close} ends")
os.environ["YEET_NO_LINE_DIRECTIVES"] = "1"
try:
    R.record("YEET_NO_LINE_DIRECTIVES=1 turns the feature off", LD.END_SENTINEL not in codegen(line_marks=True))
finally:
    del os.environ["YEET_NO_LINE_DIRECTIVES"]

# ── the pass, on real codegen output ────────────────────────────────────────
R.section("apply(): real codegen output")
stats = {}
# The build's SourcePaths (srcpaths.py; C06.1): the driver's compile step hands it to
# apply(), so no directive names where the project is on this machine. A Yeet file
# is written in its debug spelling (DSRC), the generated file as DGEN.
PATHS = yeetc._build_paths()
DSRC = PATHS.debug(SRC)
DGEN = "/yeet-build/" + os.path.basename(GEN)
lined = LD.apply(marked, GEN, default_file=SRC, stats=stats, paths=PATHS)
rows = attribution(lined)
R.record("every region is closed (none open at a declaration boundary or the end, no stray end)",
         stats.get("unclosed") == 0 and stats.get("stray_ends") == 0 and stats.get("regions") == _n_open, str(stats))
R.record("the sentinels are consumed", LD.END_SENTINEL not in lined)
R.record("no line of code changed: the output minus its #line lines is the plain output",
         '\n'.join(l for l in lined.split('\n') if not _LINE.match(l)) == plain)
R.record("generated glue keeps its real line number in the generated file",
         all(pl == i for i, pf, pl, _ in rows if pf in (None, DGEN)),
         str([(i, pl) for i, pf, pl, _ in rows if pf in (None, DGEN) and pl != i][:3]))
R.record("every Yeet attribution names the source file by its path-independent debug spelling",
         {pf for _, pf, _, _ in rows if pf not in (None, DGEN)} == {DSRC} and DSRC == "/yeet-project/probe.yeet",
         str({pf for _, pf, _, _ in rows}))
R.record("no directive, and no `// yeetfile:` marker, names where the project is on this machine (C06.1)",
         root not in lined and root not in marked and "// yeetfile:probe.yeet" in marked)
R.record("the debug spelling resolves back to the file, and maps for a debugger",
         PATHS.real(DSRC) == SRC and ["/yeet-project", root] in PATHS.source_map())
_legacy = LD.apply(marked, GEN, default_file=SRC)
R.record("without a build's paths apply() still writes absolute names (a caller with no build context)",
         f'"{GEN}"' in _legacy and "/yeet-build/" not in _legacy)


def lines_of(fragment):
    return sorted({pl for _, pf, pl, t in rows if pf == DSRC and fragment in t})


R.record("a statement's C++ is on its Yeet line (`self._value = self._value + 1` → 9)",
         lines_of("yeet_int_add(this->_value") == [9 + OFFSET], str(lines_of("yeet_int_add(this->_value")))
R.record("a closure body's statement is on its own line, not the send's (30, not 29)",
         lines_of("yeet_int_add(total, x)") == [30 + OFFSET], str(lines_of("yeet_int_add(total, x)")))
R.record("the send that carries the closure is on the send's line (29)",
         lines_of("yeet_array_forEach(xs") == [29 + OFFSET], str(lines_of("yeet_array_forEach(xs")))
R.record("the frame guard is on the method's entry line (`- (void) increment` → 8)",
         lines_of('_yeet_frame("Counter::increment"') == [8 + OFFSET], str(lines_of('_yeet_frame("Counter::increment"')))
_for_open = next(i for i, pf, pl, t in rows if pf == DSRC and pl == 21 + OFFSET and t.strip().startswith("for ("))
_closers = [(pl, t.strip()) for i, pf, pl, t in rows if i > _for_open and pf == DSRC and t.strip() == "}"][:2]
R.record("when an inner statement ends, its closing brace belongs to the enclosing one (`if` 23, then `repeat` 21)",
         _closers == [(23 + OFFSET, "}"), (21 + OFFSET, "}")], str(_closers))
R.record("no generated glue is charged to a Yeet line (class scaffolding, trampolines, main)",
         not any(pf == DSRC for _, pf, _, t in rows
                 if t.startswith(("class ", "inline ", "static ", "int main(", "namespace ")) or "_impl();" in t))

# ── the pass, on shapes written by hand ─────────────────────────────────────
R.section("apply(): edge shapes")
R.record("text without a sentinel comes back untouched", LD.apply(plain, GEN, default_file=SRC) is plain)

hand = "\n".join([
    "int glue;",                               # 1
    "// yeetfile:/p/a.yeet",                   # 2
    "void f() {",                              # 3
    "    // yeet:7",                           # 4
    "    call(",                               # 5
    "        1,",                              # 6
    "        2);",                             # 7
    "    // yeet:end",
    "}",
    "// yeetfile:/p/b.yeet",
    "void g() {",
    "    // yeet:3",
    "    x();",
    "    // yeet:end",
    "    // yeet:end",                         # stray
    "    // yeet:4",
    "    y();",                                # never closed
    "// yeetfile:/p/c.yeet",
    "void h() {}",
])
st = {}
hrows = attribution(LD.apply(hand, "/g/gen.cpp", stats=st))
R.record("a statement that lowers to several C++ lines stays on ONE Yeet line (no drift onto 8, 9)",
         [(pf, pl) for _, pf, pl, t in hrows if t.strip() in ("call(", "1,", "2);")] == [("/p/a.yeet", 7)] * 3,
         str([(pf, pl, t) for _, pf, pl, t in hrows][:6]))
R.record("`// yeetfile:` switches the file", ("/p/b.yeet", 3) in [(pf, pl) for _, pf, pl, t in hrows if t.strip() == "x();"])
R.record("a stray end is ignored and counted; an unclosed region ends at the next declaration boundary",
         st == {"regions": 3, "directives": st["directives"], "unclosed": 1, "stray_ends": 1}
         and [(pf, pl) for i, pf, pl, t in hrows if t.strip() == "void h() {}"][0][0] == "/g/gen.cpp", str(st))

pro = "\n".join([
    "// yeetfile:/p/a.yeet",
    "inline int A::_f_impl(Value i) {",
    '    ::Yeet::Core::_YeetFrameGuard _yeet_frame("A::f", "a.yeet", 4, static_cast<const void*>(this));',
    "    auto& __yeet_p_i = i;",
    "    {",
    "        int64_t i = unbox(__yeet_p_i);",
    "        // yeet:5",
    "        return i;",
    "        // yeet:end",
    "    }",
    "}",
    "inline void A::_empty_impl() {",
    '    ::Yeet::Core::_YeetFrameGuard _yeet_frame("A::empty", "a.yeet", 9, static_cast<const void*>(this));',
    "}",
    "inline void A::glue() { helper(); }",
])
prows = attribution(LD.apply(pro, "/g/gen.cpp"))
R.record("a method's prologue — the lines between its frame guard and its first statement — is on the entry line",
         [(pf, pl) for _, pf, pl, t in prows if "__yeet_p_i" in t] == [("/p/a.yeet", 4)] * 2,
         str([(pf, pl, t.strip()) for _, pf, pl, t in prows][:6]))
R.record("... its closing braces are glue again, and an empty method's entry line does not leak into the next function",
         all(pf == "/g/gen.cpp" for _, pf, _, t in prows if t.strip() == "}" or "glue()" in t)
         and [(pf, pl) for _, pf, pl, t in prows if '"A::empty"' in t] == [("/p/a.yeet", 9)],
         str([(pf, pl, t.strip()) for _, pf, pl, t in prows][-5:]))

raw = "\n".join([
    "// yeetfile:/p/a.yeet",
    "void f() {",
    "    // yeet:2",
    '    s = R"x(one',
    "two",
    'three)x";',
    "    #define M(a) \\",
    "        a",
    "    // yeet:end",
    "}",
])
rout = LD.apply(raw, "/g/gen.cpp").split('\n')
R.record("no directive is written inside a raw string literal or after a line continuation",
         rout[rout.index('    s = R"x(one') + 1] == "two" and rout[rout.index("two") + 1] == 'three)x";'
         and rout[rout.index("    #define M(a) \\") + 1] == "        a", "\n".join(rout))

# ── the compile-error translator ────────────────────────────────────────────
R.section("compile errors: a `.yeet` location from g++ is used as given")


def panel(stderr_text, cpp_text, source_map=None):
    sink = io.StringIO()
    with contextlib.redirect_stderr(sink), contextlib.redirect_stdout(sink):
        shown = yeetc.translate_compile_errors(stderr_text, cpp_text, "class Other {}\n", "other.yeet",
                                               source_map=source_map)
    return shown, _ANSI.sub("", sink.getvalue())


shown, out = panel(f"{DSRC}:{9 + OFFSET}:17: error: 'nope' was not declared in this scope\n", lined)
m = re.search(r"compile error\s+(\S+)\s+line (\d+)", out)
R.record("an error g++ places in a .yeet file lands on that file and line",
         shown and m and m.group(1).endswith("probe.yeet") and int(m.group(2)) == 9 + OFFSET, out[-300:])
R.record("... and the panel shows that file's source line", "self._value = self._value + 1;" in out, out[-300:])
R.record("... named relative to the project root, not by the debug prefix or an absolute path",
         m and m.group(1) == "probe.yeet", out[-300:])
shown, out = panel(f"{SRC}:{9 + OFFSET}:17: error: 'nope' was not declared in this scope\n", lined)
m = re.search(r"compile error\s+(\S+)\s+line (\d+)", out)
R.record("a real path g++ names is still understood",
         shown and m and m.group(1).endswith("probe.yeet") and int(m.group(2)) == 9 + OFFSET, out[-300:])

shown, out = panel(f"{DSRC}:{9 + OFFSET}:17: error: 'nope' was not declared in this scope\n", lined,
                   source_map={SRC: "// yeet:allow-multiclass\n" + PROGRAM, "other.yeet": "class Other {}\n"})
m = re.search(r"compile error\s+(\S+)\s+line (\d+)", out)
R.record("with a source map (`yeet test`), the named file is looked up in it",
         shown and m and int(m.group(2)) == 9 + OFFSET and "self._value = self._value + 1;" in out, out[-300:])

_glue_line = next(i for i, pf, pl, t in rows if pf in (None, DGEN) and "_increment_impl();" in t)
shown, out = panel(f"{DGEN}:{_glue_line}:5: error: something in the glue\n", lined)
R.record("an error in generated glue still names the generated file and maps through the markers, as before",
         shown and "compile error" in out, out[-300:])

shown, out = panel(f"{DSRC}:{22 + OFFSET}:9:   required from here\n"
                   "/sdk/include/yeet/yeet_core.h:100:5: error: static assertion failed\n", lined)
m = re.search(r"compile error\s+(\S+)\s+line (\d+)", out)
R.record("a header error is attributed to the `.yeet` line that instantiated it (\"required from here\")",
         shown and m and int(m.group(2)) == 22 + OFFSET and "in the runtime: yeet_core.h:100" in out, out[-300:])

raise SystemExit(R.finish())
