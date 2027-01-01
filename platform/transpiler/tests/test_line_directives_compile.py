#!/usr/bin/env python3
"""
test_line_directives_compile.py — what the C++ compiler and a native debugger make
of the `#line` directives of a debug build (debugger D1/D2/D3;
docs/yeet_debugger_design.md §8).

Reaches g++, so it runs in build-platform's Codegen-compile phase, not in
run_all_tests.py. The pass itself is pinned without a compiler in
test_line_directives.py.

Pins:
  D3  a g++ diagnostic inside a statement names the `.yeet` file and line, and the
      error panel shows it; one in generated glue names the generated file at the
      line it really is on;
  D1  a debug build's binary runs as before, and its debug info maps code to
      `.yeet` lines: lldb resolves a breakpoint given as `file.yeet:line`
      (statement, closure body, method entry), and none for a `.yeet` line in a
      build made with YEET_NO_LINE_DIRECTIVES=1;
  D2  ... and stops there with the Yeet source line current (skipped where the
      host does not let a debugger launch a process).

The lldb checks are skipped when no lldb is installed.
"""
import contextlib
import io
import os
import re
import shutil
import subprocess
import sys
import tempfile

_HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, _HERE)
sys.path.insert(0, os.path.dirname(os.path.dirname(_HERE)))
from _report import Reporter

from transpiler import line_directives as LD
from transpiler import yeetc

R = Reporter("Line directives, compiled (debugger D1–D3: g++ and lldb see .yeet files and lines)")
YEETC = os.path.join(os.path.dirname(_HERE), "yeetc.py")
_ANSI = re.compile(r"\x1b\[[0-9;]*m")

root = tempfile.mkdtemp(prefix="linedir_cc_")

# ── D3: real g++ diagnostics through real directives ────────────────────────
R.section("g++ diagnostics")
A = os.path.join(root, "A.yeet")
with open(A, "w") as f:
    f.write("class A {\n    + (void) main {\n        Int x = 1;\n        Int y = 2;\n    }\n}\n")
GEN = os.path.join(root, "a_src.cpp")
marked = "\n".join([
    "int glue_ok() { return 1; }",
    f"// yeetfile:{A}",
    "int f() {",
    "    // yeet:3",
    "    int x = 1;",
    "    // yeet:end",
    "    // yeet:4",
    "    int y =",
    "        undeclared_in_statement;",
    "    // yeet:end",
    "    return x + y;",
    "}",
    "int glue_bad() { return undeclared_in_glue; }",
    "",
])
lined = LD.apply(marked, GEN)
with open(GEN, "w") as f:
    f.write(lined)
_glue_line = lined.split("\n").index("int glue_bad() { return undeclared_in_glue; }") + 1
gxx = subprocess.run(["g++", "-std=c++17", "-fsyntax-only", GEN], capture_output=True, text=True)
R.record("g++ reports the statement's error at the .yeet file and its Yeet line (the second C++ line of line 4 is still line 4)",
         re.search(re.escape(A) + r":4:\d+: error: .*undeclared_in_statement", gxx.stderr) is not None, gxx.stderr[:400])
R.record("g++ reports the glue's error in the generated file, at the line it is really on",
         re.search(re.escape(GEN) + rf":{_glue_line}:\d+: error: .*undeclared_in_glue", gxx.stderr) is not None,
         gxx.stderr[:400])
sink = io.StringIO()
with contextlib.redirect_stderr(sink), contextlib.redirect_stdout(sink):
    shown = yeetc.translate_compile_errors(gxx.stderr, lined, open(A).read(), A)
out = _ANSI.sub("", sink.getvalue())
panels = re.findall(r"compile error\s+(\S+)\s+line (\d+)", out)
R.record("the error panel puts the statement's error on A.yeet line 4, with its source line",
         shown and any(p[0].endswith("A.yeet") and p[1] == "4" for p in panels) and "Int y = 2;" in out, out[-500:])

# ── D1/D2: a real build ─────────────────────────────────────────────────────
R.section("a debug build")
PROGRAM = '''// yeet:allow-multiclass
class Counter {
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
        }
        Array#Int xs = @[1, 2, 3];
        Int total = 0;
        [xs forEach:@(Int)x with:<total> do:{
            total = total + x;
        }];
        [out writeLine:$"{[c value]} {total}"];
        return 0;
    }
}
'''
STMT_LINE, ENTRY_LINE, CLOSURE_LINE = 10, 13, 28
SRC = os.path.join(root, "probe.yeet")
with open(SRC, "w") as f:
    f.write(PROGRAM)


def build(name, **env):
    binp = os.path.join(root, name)
    r = subprocess.run([sys.executable, YEETC, "build", SRC, "-o", binp], cwd=root,
                       env=dict(os.environ, **env), capture_output=True, text=True)
    return binp, r


BIN, r = build("probe_lined")
R.record("the program builds with directives on", r.returncode == 0 and os.path.exists(BIN), _ANSI.sub("", r.stderr)[-600:])
if r.returncode == 0:
    run = subprocess.run([BIN], capture_output=True, text=True, timeout=60)
    R.record("... and runs as it always did", run.returncode == 0 and run.stdout.strip() == "6 6", run.stdout + run.stderr)

LLDB = next((p for p in (shutil.which(n) for n in ("lldb", "lldb-20", "lldb-19", "lldb-18", "lldb-17", "lldb-16",
                                                   "lldb-15", "lldb-14")) if p), None)


def lldb(binp, *commands):
    args = [LLDB, "--batch", "--no-lldbinit"]
    for c in commands:
        args += ["-o", c]
    p = subprocess.run(args + [binp], capture_output=True, text=True, timeout=180)
    return p.stdout + p.stderr


R.section("lldb: breakpoints by .yeet file and line")
if r.returncode != 0:
    R.fail("lldb checks", "the program did not build")             # hides a real error otherwise (§6)
elif not LLDB:
    R.fail("lldb checks", "no lldb on this machine: install lldb")  # a missing dependency fails (module selection design §6)
else:
    def resolves(binp, line):
        out = lldb(binp, f"breakpoint set --file probe.yeet --line {line}")
        m = re.search(r"Breakpoint 1: where = \S+`(.+?) (?:\+ \d+ )?at probe\.yeet:(\d+)", out)
        return (m.group(1), int(m.group(2))) if m else None

    got = resolves(BIN, STMT_LINE)
    R.record("a statement line resolves, in the method that holds it", bool(got) and got[1] == STMT_LINE and "increment" in got[0], str(got))
    got = resolves(BIN, CLOSURE_LINE)
    R.record("a closure body's line resolves inside the closure, not at the send", bool(got) and got[1] == CLOSURE_LINE and "lambda" in got[0], str(got))
    got = resolves(BIN, ENTRY_LINE)
    R.record("a method's declaration line resolves to the method's entry", bool(got) and got[1] == ENTRY_LINE and "value" in got[0], str(got))

    PLAIN, rp = build("probe_plain", YEET_NO_LINE_DIRECTIVES="1")
    if rp.returncode == 0:
        R.record("built with YEET_NO_LINE_DIRECTIVES=1, the same breakpoint has nowhere to go (the directives are what map it)",
                 resolves(PLAIN, STMT_LINE) is None, str(resolves(PLAIN, STMT_LINE)))
    else:
        R.fail("the program builds with YEET_NO_LINE_DIRECTIVES=1", _ANSI.sub("", rp.stderr)[-600:])

    # (C06.1) the debug info names the file `/yeet-project/probe.yeet` — the same
    # wherever the project is built — so a NATIVE debugger is told where the project
    # is on this machine to show source text (`yeet debug` does this itself).
    out = lldb(BIN, f"settings set target.source-map /yeet-project {root}",
               f"breakpoint set --file probe.yeet --line {STMT_LINE}", "run", "frame info", "bt", "kill")
    if "stop reason = breakpoint" not in out:
        R.skip("the process stops at the breakpoint", "lldb could not launch or stop the process here: " + out.strip()[-160:].replace("\n", " "))
    else:
        R.record("the process stops at the breakpoint, on the Yeet source line",
                 re.search(rf"at probe\.yeet:{STMT_LINE}\b", out) is not None
                 and "self._value = self._value + 1;" in out, out[-600:])
        R.record("the debug info does not name where the project was built (C06.1)",
                 root.encode() not in open(BIN, "rb").read())
        R.record("the backtrace's caller frame is a Yeet line too (`[c increment]`, line 23)",
                 re.search(r"Main_meta::main\(.*\) at probe\.yeet:23\b", out) is not None, out[-800:])

raise SystemExit(R.finish())
