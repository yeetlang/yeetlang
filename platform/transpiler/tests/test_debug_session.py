#!/usr/bin/env python3
"""
test_debug_session.py — `yeet debug`: the Yeet-level debug session over DAP and its
terminal front end (debugger D4; docs/yeet_debugger_design.md §4, §5.3, §8).

Builds a program and debugs it through lldb-dap, so it runs in build-platform's
Codegen-compile phase. Skipped as a whole when no lldb-dap is installed, and when
the host does not let a debugger launch a process (a locked-down container).

Pins, at Yeet level — none of this is true of raw lldb on the same binary:
  * a breakpoint is `file.yeet:line`; one on a line without code reports the line
    it moved to; the stop names the Yeet method (`Box::at`, `+Main::main`,
    `closure in +Main::main`);
  * the backtrace is the Yeet frames only — no trampolines, no runtime;
  * `step` enters a Yeet method at its declaration line, through the trampoline
    and the runtime helpers on the way; `next` stays in the method; `finish`
    returns to the calling Yeet line; none of them ever stops in generated glue
    or in the runtime;
  * a step across a `throw` arrives in the method that catches;
  * breakpoints that decide (design §0.1f): conditions (the grammar, and against
    a live frame), hit counts, log points, breakpoints by method name,
    break-on-throw, and one stop per pass over a line with several code stretches;
  * `yeet test --debug`: the suite's binary under the debugger, a breakpoint by
    test name, the failing assertion found with `catch throw`;
  * an unhandled exception stops the program on the Yeet line that threw;
  * the program's output and exit status come through; breakpoints survive a
    restart;
  * `locals` and `lookup` give a frame's variables as Yeet values — Int, String,
    objects with their properties, Arrays, Maps — under the names and types the
    program's author wrote;
  * at a terminal the program runs ON it: what is typed while it runs is its
    input, Ctrl-C brings the prompt back without killing it, and the prompt has
    the terminal while the program is stopped.
"""
import io
import os
import re
import subprocess
import sys
import tempfile

_HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, _HERE)
sys.path.insert(0, os.path.dirname(os.path.dirname(_HERE)))
from _report import Reporter

from transpiler import debug_dap, debug_repl, debug_session
from transpiler.debug_session import DebugError, DebugSession, yeet_frame_name

R = Reporter("Debug session         (debugger D4: `yeet debug` — breakpoints, stepping, the Yeet call stack)")
YEETC = os.path.join(os.path.dirname(_HERE), "yeetc.py")
_ANSI = re.compile(r"\x1b\[[0-9;]*m")

# ── names (no engine) ───────────────────────────────────────────────────────
R.section("C++ function names read as Yeet names")
for raw, want in [
    ("Probe::Counter::_increment_impl()", "Counter::increment"),
    ("Probe::Counter::increment()", "Counter::increment"),
    ("Probe::Main_meta::main()", "+Main::main"),
    ("Probe::Main_meta::main()::'lambda'(long)::operator()(long) const", "closure in +Main::main"),
    ("decltype(auto) Forge::Pipeline::_lex_impl()::'lambda'(auto&&)::operator()<int const&>(auto&&) const",
     "closure in Pipeline::lex"),
    ("Probe::Main_meta::main()::__YeetCb_3::handlePacket(Yeet::Foundation::ControlBus::ControlBusPacket)",
     "closure in +Main::main"),
    ("Forge::Pipeline::Pipeline(std::shared_ptr<Yeet::X> const&, Yeet::Core::Value)", "Pipeline init"),
    ("Shop::__ext_String_shout(std::__cxx11::basic_string<char> const&)", "String::shout"),
    ("Probe::Counter::get_total()", "Counter::get total"),
    ("Forge::Unit::_yeet_delete()", "Unit::delete"),
]:
    R.record(f"{raw[:58]} → {want}", yeet_frame_name(raw) == want, yeet_frame_name(raw))

# ── the program ─────────────────────────────────────────────────────────────
PROGRAM = '''// yeet:allow-multiclass
class Box {
    Array#Int items;

    - init {
        self.items = @[1, 2, 3];
    }

    - (Int) at:(Int)i {
        return [self.items at:i];
    }

    - (Int) safeAt:(Int)i {
        try {
            return [self at:i];
        } catch:(IndexOutOfBoundsException)e {
            return -1;
        }
    }
}

class Main {
    + (Int) main {
        ConsoleStream out = [Console stdout];
        Box b = [Box init];
        Int total = 0;
        [b.items forEach:@(Int)x with:<total> do:{
            total = total + x;
        }];
        [out writeLine:$"{[b safeAt:1]} {total}"];

        [out writeLine:[[b safeAt:9] toString]];
        Args argv = [OS args];
        if ([argv count] > 0) {
            Int boom = [b at:42];
            [out writeLine:[boom toString]];
        }
        return 3;
    }
}
'''
L_AT_DECL, L_AT_BODY = 9, 10
L_SAFE_DECL, L_TRY, L_SAFE_BODY, L_CATCH_BODY = 13, 14, 15, 17
L_CLOSURE_BODY, L_FIRST_WRITE, L_BLANK, L_SECOND_WRITE, L_BOOM, L_RETURN = 28, 30, 31, 32, 35, 38

root = tempfile.mkdtemp(prefix="dbgsess_")
SRC = os.path.join(root, "probe.yeet")
with open(SRC, "w") as f:
    f.write("import Yeet.Foundation.OS: Args, OS;\n" + PROGRAM)
OFF = 1                                   # the import line: PROGRAM line n is file line n + 1
BIN = os.path.join(root, "probe")

ADAPTER = debug_dap.find_adapter()
if not ADAPTER:
    R.fail("the engine checks", "no lldb-dap on this machine: install lldb (it ships lldb-dap)")  # a missing dependency fails (module selection design §6)
    raise SystemExit(R.finish())

build = subprocess.run([sys.executable, YEETC, "build", SRC, "-o", BIN], cwd=root, capture_output=True, text=True)
if build.returncode != 0:
    R.fail("the program builds", _ANSI.sub("", build.stderr)[-800:])
    raise SystemExit(R.finish())

output = []
S = DebugSession(BIN, cwd=root, on_output=lambda category, text: output.append((category, text)))
try:
    first = S.start()
except DebugError as e:
    R.skip("the engine checks", f"the debugger cannot launch a process here: {e}")
    raise SystemExit(R.finish())


def at(stop):
    f = stop.frame
    return (stop.kind, f.line - OFF if f else None, f.name if f else None)


def stdout():
    return "".join(t for c, t in output if c == "stdout")


try:
    R.section("loading and breakpoints")
    R.record("the program is loaded and stopped before any Yeet code runs",
             first.kind == "entry" and first.frame is None and S.state == "stopped" and stdout() == "", str(at(first)))
    bp_body = S.add_breakpoint(SRC, L_AT_BODY + OFF)
    R.record("a breakpoint on a statement is verified where it was asked for",
             bp_body.verified and bp_body.actual_line == L_AT_BODY + OFF, f"{bp_body.verified} {bp_body.actual_line}")
    bp_blank = S.add_breakpoint(SRC, L_BLANK + OFF)
    R.record("a breakpoint on a line without code reports the line it moved to",
             bp_blank.verified and bp_blank.actual_line == L_SECOND_WRITE + OFF, f"{bp_blank.verified} {bp_blank.actual_line}")
    bp_closure = S.add_breakpoint(SRC, L_CLOSURE_BODY + OFF)
    try:
        S.step_over()
        R.fail("a step before the program has reached Yeet code is refused")
    except DebugError as e:
        R.record("a step before the program has reached Yeet code is refused, with what to do instead",
                 "breakpoint" in str(e), str(e))

    R.section("stopping, and the Yeet call stack")
    stop = S.run()
    R.record("run stops at the closure body's breakpoint, named as a closure of its method",
             at(stop) == ("breakpoint", L_CLOSURE_BODY, "closure in +Main::main") and stop.breakpoints == [bp_closure.number],
             f"{at(stop)} {stop.breakpoints}")
    R.record("its backtrace is the closure and the method that sent it — the runtime's frames between them are not in it",
             [(f.name, f.line - OFF) for f in stop.frames] == [("closure in +Main::main", L_CLOSURE_BODY), ("+Main::main", 27)]
             and len(stop.all_frames) > len(stop.frames), str([(f.name, f.line - OFF) for f in stop.frames]))
    S.remove_breakpoint(bp_closure.number)
    stop = S.cont()
    R.record("continue runs to the next breakpoint, in the method the send reached",
             at(stop) == ("breakpoint", L_AT_BODY, "Box::at") and stop.breakpoints == [bp_body.number], str(at(stop)))
    R.record("the backtrace is Yeet frames only: no trampoline, no runtime, no generated main",
             [(f.name, f.line - OFF) for f in stop.frames]
             == [("Box::at", L_AT_BODY), ("Box::safeAt", L_SAFE_BODY), ("+Main::main", L_FIRST_WRITE)],
             str([(f.name, f.line - OFF) for f in stop.frames]))
    R.record("... while the native stack beneath has them (a homed class's method is behind its trampoline)",
             any(f.is_glue for f in stop.all_frames) and stop.in_runtime is None,
             str([f.raw_name[:40] for f in stop.all_frames[:4]]))

    R.section("stepping")
    stop = S.step_out()
    R.record("finish returns to the calling Yeet line, not to the trampoline",
             at(stop) == ("step", L_SAFE_BODY, "Box::safeAt"), str(at(stop)))
    stop = S.step_out()
    R.record("... and again, to the caller's caller", at(stop) == ("step", L_FIRST_WRITE, "+Main::main"), str(at(stop)))
    S.remove_breakpoint(bp_body.number)
    stop = S.cont()
    R.record("the program's output arrives as it is written", stdout() == "2 6\n", repr(stdout()))
    R.record("the moved breakpoint stops on the line it moved to",
             at(stop) == ("breakpoint", L_SECOND_WRITE, "+Main::main") and stop.breakpoints == [bp_blank.number], str(at(stop)))
    stop = S.step_in()
    R.record("step enters the Yeet method the line sends to, at its declaration line "
             "(through the trampoline and the runtime's helpers)",
             at(stop) == ("step", L_SAFE_DECL, "Box::safeAt"), str(at(stop)))
    stop = S.step_in()
    R.record("step from the declaration line reaches the first statement (not the frame guard's constructor)",
             at(stop) == ("step", L_TRY, "Box::safeAt"), str(at(stop)))
    stop = S.step_over()
    R.record("next moves to the next line of the method", at(stop) == ("step", L_SAFE_BODY, "Box::safeAt"), str(at(stop)))
    stop = S.step_in()
    stop = S.step_in()
    R.record("two more steps: into the nested send, onto its statement",
             at(stop) == ("step", L_AT_BODY, "Box::at"), str(at(stop)))

    R.section("exceptions")
    stop = S.step_over()
    R.record("next across a `throw` arrives in the method that catches (it does not run free)",
             stop.kind == "step" and stop.frame is not None and stop.frame.name == "Box::safeAt"
             and stdout() == "2 6\n", f"{at(stop)} {stdout()!r}")
    stop = S.step_over()
    R.record("... and the next line is the catch body", at(stop) == ("step", L_CATCH_BODY, "Box::safeAt"), str(at(stop)))
    stop = S.step_out()
    R.record("finish from the catch body returns to the caller", at(stop)[1:] == (L_SECOND_WRITE, "+Main::main"), str(at(stop)))
    stop = S.step_over()
    R.record("next steps over a send (the line after), and its output has been written",
             at(stop)[1:] == (L_SECOND_WRITE + 1, "+Main::main") and stdout() == "2 6\n-1\n", f"{at(stop)} {stdout()!r}")

    R.section("the end, and starting again")
    stop = S.cont()
    R.record("continue with no breakpoint ahead runs to the end and reports the exit status",
             stop.kind == "exited" and stop.exit_code == 3 and S.state == "exited", f"{stop.kind} {stop.exit_code}")
    try:
        S.cont()
        R.fail("continue after the end is refused")
    except DebugError as e:
        R.record("continue after the end is refused, and says `run` starts it again", "run" in str(e), str(e))
    del output[:]
    again = S.start()
    R.record("a restart keeps the breakpoints, verified again",
             again.kind == "entry" and [b.number for b in S.breakpoints] == [bp_blank.number]
             and S.breakpoints[0].verified, str([(b.number, b.verified) for b in S.breakpoints]))
    stop = S.run()
    R.record("... and the program stops at it again", at(stop)[:2] == ("breakpoint", L_SECOND_WRITE), str(at(stop)))
finally:
    S.close()

# ── an unhandled exception ──────────────────────────────────────────────────
R.section("an unhandled exception")
S2 = DebugSession(BIN, args=["crash"], cwd=root, on_output=lambda c, t: output.append((c, t)))
try:
    S2.start()
    del output[:]
    stop = S2.run()
    R.record("the program stops instead of dying, on the Yeet line that threw",
             stop.kind == "signal" and at(stop)[1:] == (L_AT_BODY, "Box::at"), f"{stop.kind} {stop.description} {at(stop)}")
    R.record("... below Yeet code (the stop is inside the runtime), with the Yeet stack above it",
             stop.in_runtime is not None and [f.name for f in stop.frames] == ["Box::at", "+Main::main"]
             and stop.frames[1].line - OFF == L_BOOM, str([(f.name, f.line - OFF) for f in stop.frames]))
    R.record("the runtime's own report of the exception reached the terminal",
             "Index 42 out of bounds" in "".join(t for c, t in output), "".join(t for c, t in output)[-300:])
finally:
    S2.close()

# ── the terminal front end ──────────────────────────────────────────────────
R.section("the REPL")


def repl_run_on(binary, source, commands, args=()):
    out = io.StringIO()
    session = DebugSession(binary, args=list(args), cwd=root, on_output=lambda c, t: out.write(t))
    repl = debug_repl.DebugRepl(session, source, project_root=root, out=out, colour=False)
    status = repl.run(commands, interactive=False)
    return status, out.getvalue()


def repl_run(commands, args=()):
    return repl_run_on(BIN, SRC, commands, args)


status, text = repl_run([f"break probe:{L_AT_BODY + OFF}", f"b {L_BLANK + OFF}", "breakpoints", "run", "bt", "finish",
                         "delete 1", "c", "s", "", "list", "nonsense", "break nowhere.yeet:3", "delete all", "c", "c"])
R.record("a scripted session runs to the end and exits 0", status == 0, text[-400:])
R.record("`break FILE:LINE` finds the file by its name alone; a bare LINE means the current file",
         f"breakpoint 1 at probe.yeet:{L_AT_BODY + OFF}" in text
         and f"breakpoint 2 at probe.yeet:{L_BLANK + OFF}  (the next line with code is {L_SECOND_WRITE + OFF})" in text, text[:500])
R.record("a stop prints the breakpoint, the location, the method and the source line",
         f"● breakpoint 1  probe.yeet:{L_AT_BODY + OFF}  in Box::at" in text
         and re.search(rf"->\s+{L_AT_BODY + OFF} │\s+return \[self\.items at:i\];", text) is not None, text[:900])
R.record("`bt` numbers the Yeet frames",
         re.search(r"#0\s+Box::at\s+probe\.yeet:\d+\n\s+#1\s+Box::safeAt\s+probe\.yeet:\d+\n\s+#2\s+\+Main::main", text) is not None,
         text[:1200])
R.record("an empty line repeats the last step", text.count(f"probe.yeet:{L_SAFE_DECL + OFF}  in Box::safeAt") == 1
         and f"probe.yeet:{L_TRY + OFF}  in Box::safeAt" in text, text[-1200:])
R.record("`list` shows the source around the current line, with the current line marked",
         re.search(rf"->\s+{L_TRY + OFF} │\s+try \{{", text) is not None
         and re.search(rf"\n\s+{L_TRY + OFF + 3} │", text) is not None, text[-1200:])
R.record("an unknown command and an unknown file are answered, not fatal",
         "unknown command `nonsense`" in text and "no file nowhere.yeet" in text, text[-800:])
R.record("the end is reported with the exit status, and a command after it says what to do",
         "program exited with status 3" in text and "`run` starts it again" in text, text[-400:])

cli = subprocess.run([sys.executable, YEETC, "debug", SRC, "-o", BIN, "--batch", "-b", str(L_BOOM + OFF),
                      "-x", "run", "-x", "bt", "--args", "one", "two"], cwd=root, capture_output=True, text=True, timeout=300)
cli_out = _ANSI.sub("", cli.stdout)
R.record("`yeetc.py debug FILE -b LINE -x CMD --batch --args …` builds, passes the program its arguments, and stops",
         cli.returncode == 0 and f"● breakpoint 1  probe.yeet:{L_BOOM + OFF}  in +Main::main" in cli_out
         and "#0  +Main::main" in cli_out, (cli_out + _ANSI.sub("", cli.stderr))[-700:])

# ── variables ───────────────────────────────────────────────────────────────
R.section("variables: C++ type names and spellings read as Yeet's (no engine)")
from transpiler import debug_values as DV

for cpp, want in [
    ("int64_t", "Int"), ("const long", "Int"), ("double", "Float"), ("bool", "Bool"),
    ("std::basic_string<char>", "String"), ("Yeet::Core::Value", "Value"),
    ("std::shared_ptr<Vars::Point>", "Point"), ("const std::shared_ptr<Vars::Point> &", "Point"),
    ("Vars::Point *const", "Point"), ("std::vector<long>", "Array#Int"),
    ("std::vector<std::shared_ptr<Zoo::Animal> >", "Array#Animal"),
    ("std::vector<std::basic_string<char> >", "Array#String"), ("std::vector<Yeet::Core::Value>", "Array"),
    ("Yeet::Core::YeetMap<std::basic_string<char>, long>", "Map"),
    ("std::shared_ptr<Yeet::Core::ConsoleStream>", "ConsoleStream"), ("Vars::Colour", "Colour"),
]:
    R.record(f"{cpp} → {want}", DV.yeet_type(cpp) == want, DV.yeet_type(cpp))
R.record("a name codegen made C++-safe reads as the author wrote it (long_ → long, friend_ → friend; value_ stays)",
         (DV.user_name("long_"), DV.user_name("friend_"), DV.user_name("value_"), DV.user_name("_yeet_x_"))
         == ("long", "friend", "value_", "_yeet_x"), "")
R.record("codegen's temporaries are not the program's variables; a user's `_dir` is",
         all(DV._hidden(n) for n in ("_yeet_frame", "__yeet_p_n", "_ysend3", "__a"))
         and not any(DV._hidden(n) for n in ("_dir", "_value", "x", "_yeet_x_")), "")
R.record("the engine's string summaries are unescaped (quotes, newlines, UTF-8 bytes)",
         DV._unquote(r'"a \"b\"\nc"') == 'a "b"\nc' and DV._unquote(r'"h\xc3\xa9"') == "hé", DV._unquote(r'"h\xc3\xa9"'))

R.section("variables: a stopped frame's locals, as Yeet values")
VARS = os.path.join(root, "vars.yeet")
VARS_SRC = '''// yeet:allow-multiclass
enum Colour {
    Red
    Green
    Blue
}

class Animal {
    String name;
    Int legs;

    - initWithName:(String)n legs:(Int)l {
        self.name = n;
        self.legs = l;
    }
}

class Dog : Animal {
    String trick;
    Colour coat;
    Animal? friend;

    - initWithName:(String)n trick:(String)t {
        self.name = n;
        self.legs = 4;
        self.trick = t;
        self.coat = Colour.Green;
    }

    - (Int?) age:(Bool)known {
        if (known) { return 7; }
        return null;
    }

    - (Int) tally:(Array#Int)marks scale:(Float)k {
        Int sum = 0;
        [marks forEach:@(Int)m with:<sum, self as dog> do:{
            sum = sum + m + dog.legs;
        }];
        Bool big = sum > 5;
        return sum;
    }
}

class Main {
    + (Int) main {
        ConsoleStream out = [Console stdout];
        Int count = 3;
        Float ratio = 1.5;
        String long = "a string that is longer than fourteen bytes";
        String uni = "héllo → wörld";
        String fourteen = "12345678901234";
        String multi = "line one\\nline \\"two\\"";
        Dog rex = [Dog initWithName:"Rex" trick:"roll over"];
        Dog fido = [Dog initWithName:"Fido" trick:"sit"];
        rex.friend = fido;
        Array#Animal pack = @[rex, fido];
        Array#String words = @["a", "bb"];
        Map ages = [Map initWithKeys:String withValues:Int];
        [ages set:"rex" to:7];
        [ages set:"fido" to:3];
        [ages set:"gone" to:1];
        [ages remove:"fido"];
        Map byName = [Map initWithKeys:String withValues:Animal];
        [byName set:"rex" to:rex];
        Set tags = [Set initWithType:String];
        [tags add:"friendly"];
        [tags add:"loud"];
        [tags add:"old"];
        [tags remove:"loud"];
        Colour c = Colour.Blue;
        const known = [rex age:true];
        const unknown = [rex age:false];
        Array#Int big = [Array initWithType:Int];
        repeat 300 as i {
            [big append:i * 2];
        }
        Int t = [rex tally:@[1, 2] scale:2.0];
        [out writeLine:$"{long} {uni} {t}"];
        Int later = 9;
        return 0;
    }
}
'''
with open(VARS, "w") as f:
    f.write(VARS_SRC)
_vlines = VARS_SRC.split("\n")


def vline(fragment):
    return next(i for i, text in enumerate(_vlines, 1) if fragment in text)


VBIN = os.path.join(root, "vars")
vbuild = subprocess.run([sys.executable, YEETC, "build", VARS, "-o", VBIN], cwd=root, capture_output=True, text=True)
if vbuild.returncode != 0:
    R.fail("the variables program builds", _ANSI.sub("", vbuild.stderr)[-800:])
else:
    V = DebugSession(VBIN, cwd=root)
    try:
        V.start()
        for fragment in ("sum = sum + m", "Bool big", "writeLine"):
            V.add_breakpoint(VARS, vline(fragment))

        def table():
            return [(v.name, v.brief(), v.type) for v in V.locals()]

        def read(expression):
            try:
                v = V.lookup(expression)
                text = v.brief()
                return f"{v.type} {text}"
            except DebugError as e:
                return f"! {e}"

        V.run()
        R.record("in a closure body: what it captured (a by-reference local, `self as dog`), then its parameter",
                 table() == [("sum", "0", "Int"), ("dog", 'Dog {name: "Rex", legs: 4, trick: "roll over", coat: Green, friend: Animal {…}}', "Dog"),
                             ("m", "1", "Int")], str(table()))
        V.select_frame(1)
        R.record("`select_frame(1)`: the method that sent it — self, its parameters unboxed, its locals",
                 [(n, t) for n, _, t in table()] == [("self", "Dog"), ("marks", "Array#Int"), ("k", "Float"), ("sum", "Int")]
                 and dict((n, b) for n, b, _ in table())["k"] == "2.0", str(table()))
        V.remove_breakpoint(1)
        V.cont()
        R.record("a local declared on a LATER line is not listed (`big` at its own declaration line), nor codegen's temporaries",
                 [n for n, _, _ in table()] == ["self", "marks", "k", "sum"], str([n for n, _, _ in table()]))
        R.record("self reads as the object, with the properties it inherits first",
                 read("self") == 'Dog Dog {name: "Rex", legs: 4, trick: "roll over", coat: Green, friend: Animal {…}}', read("self"))
        V.cont()
        got = dict((n, (b, t)) for n, b, t in table())
        R.record("the entry method's locals, in declaration order, without the one declared after the current line",
                 list(got) == ["out", "count", "ratio", "long", "uni", "fourteen", "multi", "rex", "fido", "pack", "words",
                               "ages", "byName", "tags", "c", "known", "unknown", "big", "t"], str(list(got)))
        R.record("Int, Float", got["count"] == ("3", "Int") and got["ratio"] == ("1.5", "Float"), f"{got['count']} {got['ratio']}")
        R.record("a String held inline (≤ 14 bytes, exactly 14 included) and one on the heap",
                 got["fourteen"] == ('"12345678901234"', "String")
                 and got["long"] == ('"a string that is longer than fourteen bytes"', "String"), f"{got['fourteen']} {got['long']}")
        R.record("UTF-8 text and escapes come back as the program wrote them",
                 got["uni"][0] == '"héllo → wörld"' and got["multi"][0] == '"line one\\nline \\"two\\""', f"{got['uni']} {got['multi']}")
        R.record("a name that is a C++ keyword reads under the name the author wrote (`long`, `friend`)",
                 "long" in got and "friend: " in got["rex"][0], str(got["rex"]))
        R.record("an object is its class and its properties; a platform object is opaque",
                 got["fido"] == ('Dog {name: "Fido", legs: 4, trick: "sit", coat: Green, friend: null}', "Dog")
                 and got["out"] == ("<ConsoleStream>", "ConsoleStream"), f"{got['fido']} {got['out']}")
        R.record("an enum is its case; a null and a present nullable Int",
                 got["c"] == ("Blue", "Colour") and got["known"][0] == "7" and got["unknown"][0] == "null",
                 f"{got['c']} {got['known']} {got['unknown']}")
        R.record("an Array shows its first elements and its size",
                 got["words"] == ('["a", "bb"]', "Array#String") and got["big"][0] == "[0, 2, 4, 6, 8, 10, 12, 14, … (300 in all)]",
                 f"{got['words']} {got['big']}")
        R.record("a Map shows its LIVE entries in insertion order — a removed key is not among them",
                 got["ages"] == ('{"rex": 7, "gone": 1}', "Map"), str(got["ages"]))

        R.record("a Set shows its live elements in insertion order",
                 got["tags"] == ('Set {"friendly", "old"}', "Set") and read("[tags count]") == "Int 2", f"{got['tags']} {read('[tags count]')}")

        R.section("variables: lookup")
        for expression, want in [
            ("count", "Int 3"),
            ("rex.name", 'String "Rex"'),
            ("rex.friend.name", 'String "Fido"'),
            ("rex.friend.friend", "Animal null"),
            ("[pack get:1]", 'Dog Dog {name: "Fido", legs: 4, trick: "sit", coat: Green, friend: null}'),
            ("[pack get:0].friend.trick", 'String "sit"'),
            ("[pack count]", "Int 2"),
            ("[big count]", "Int 300"),
            ("[big get:299]", "Int 598"),
            ('[ages get:"gone"]', "Int 1"),
            ('[byName get:"rex"].legs', "Int 4"),
            ("[ages count]", "Int 2"),
        ]:
            R.record(f"{expression} → {want}", read(expression) == want, read(expression))
        R.record("an element's class is its DYNAMIC class (an Animal-typed slot holding a Dog is a Dog)",
                 read("[pack get:0]").startswith("Dog Dog {"), read("[pack get:0]"))
        for expression, needle in [
            ("nope", "no variable `nope` in +Main::main"),
            ("rex.colour", "Dog has no property `colour` (it has: name, legs, trick, coat, friend)"),
            ("count.x", "`count` is an Int, it has no property `x`"),
            ("unknown.x", "`unknown` is null"),
            ("[big get:300]", "index 300 is out of bounds: `big` has 300 element(s)"),
            ('[ages get:"fido"]', '`ages` has no key "fido"'),
            ("[rex age:true]", "the debugger reads values, it does not send messages"),
            ("big.count", "not a property: a method is sent — [big count]"),
            ("[rex count]", "`rex` is a Dog, not an Array, a Map or a Set"),
            ("later", "no variable `later`"),
        ]:
            R.record(f"{expression} is refused: {needle[:60]}", needle in read(expression), read(expression))
        V.select_frame(0)
        try:
            V.select_frame(7)
            R.fail("a frame number off the stack is refused")
        except DebugError as e:
            R.record("a frame number off the stack is refused", "no frame #7" in str(e), str(e))
        V.cont()
        try:
            V.locals()
            R.fail("locals after the program ended is refused")
        except DebugError as e:
            R.record("locals after the program ended is refused", "exited" in str(e), str(e))
    finally:
        V.close()

    status, text = repl_run_on(VBIN, VARS, [f"break {vline('sum = sum + m')}", f"break {vline('writeLine')}", "run", "locals",
                                              "up", "locals", "p self.friend", "down", "frame 9", "delete 1", "c",
                                              "p big", "p ages", "p rex.friend.name", "p [rex age:true]", "print"])
    R.record("REPL `locals`: a row per variable — name, type, value",
             re.search(r"\n  sum\s+Int\s+0\n  dog\s+Dog\s+Dog \{name: \"Rex\"", text) is not None, text[:900])
    R.record("REPL `up` shows the calling frame, and `locals` / `print` then read THAT frame",
             "#1  vars.yeet:" in text and re.search(r"\n  self\s+Dog\s+Dog \{", text) is not None
             and re.search(r"self\.friend: Dog\n  name\s+String\s+\"Fido\"", text) is not None, text[:1800])
    R.record("REPL `print` of an Array: its size, its first elements, and how to read the rest",
             "big: Array#Int  300 elements" in text and re.search(r"\n  \[0\]\s+Int\s+0\n", text) is not None
             and "more (`print [big get:N]` reads one)" in text, text[-1500:])
    R.record("REPL `print` of a Map and of a scalar",
             re.search(r'ages: Map  2 entries\n  "rex"\s+Int\s+7\n  "gone"\s+Int\s+1', text) is not None
             and 'rex.friend.name: String = "Fido"' in text, text[-900:])
    R.record("REPL: a message send, a bad frame and an empty print are answered, not fatal",
             "it does not send messages" in text and "no frame #9" in text and "print what?" in text and status == 0, text[-600:])

# ── breakpoints that decide ─────────────────────────────────────────────────
R.section("breakpoint conditions: the grammar and its answers (no engine)")
from transpiler import debug_conditions
from transpiler.debug_conditions import ConditionError
from transpiler.debug_session import _class_of_typeinfo, method_pattern


class _Value:
    def __init__(self, kind, text, type_name):
        self.kind, self.text, self.type = kind, text, type_name

    def brief(self, depth=1):
        return self.text


_FAKE = {"count": _Value("int", "3", "Int"), "ratio": _Value("float", "1.5", "Float"),
         "name": _Value("string", "Ada", "String"), "done": _Value("bool", "false", "Bool"),
         "gone": _Value("null", "null", "Int?"), "rex": _Value("object", "Dog", "Dog"),
         "rex.name": _Value("string", "Rex", "String"), "[xs get:0]": _Value("int", "10", "Int"),
         "c": _Value("enum", "Blue", "Colour")}


def _fake_read(expression):
    if expression not in _FAKE:
        raise DebugError(f"no variable `{expression}`")
    return _FAKE[expression]


def decide(text):
    try:
        return debug_conditions.evaluate(debug_conditions.parse(text), _fake_read)
    except (ConditionError, DebugError) as e:
        return f"error: {e}"


for text, want in [
    ("count > 2", True), ("count >= 4", False), ("count == 3 and ratio < 2", True), ("ratio == 1.5", True),
    ('name == "Ada"', True), ('name != "Ada"', False), ('name < "Bob"', True), ("not done", True),
    ("done or count == 3", True), ("done or count == 4", False), ("not (count > 2 and not done)", False),
    ("gone == null", True), ("rex != null", True), ("rex == null", False), ("gone != null and gone > 1", False),
    ('rex.name == "Rex"', True), ("[xs get:0] == 10", True), ("[xs get:0] + 1", "error"),
    ("c == Colour.Blue", True), ("c == Blue", True), ("c != Colour.Red", True), ("Colour.Red == c", False),
    ("count == -3", False), ("3 < count", False), ("count", "error"), ("rex", "error"), ("rex > 3", "error"),
    ('name == 3', "error"), ("done == 0", "error"), ("nope > 1", "error"), ("count >", "error"),
    ("count = 3", "error"), ("count > 2 and", "error"), ("(count > 2", "error"), ("count > 2 count", "error"),
    ('name == "Ada', "error"), ("", "error"),
]:
    got = decide(text)
    R.record(f"condition `{text}` → {want}", got is want if want != "error" else str(got).startswith("error: "), str(got))
R.record("a bare value that is not a Bool is refused with what to do about it",
         "is Int, not a Bool: compare it" in str(decide("count")), str(decide("count")))
R.record("`=` is refused by name", "compares with `==`" in str(decide("count = 3")), str(decide("count = 3")))

hits = lambda text, n: debug_conditions.hit_passes(debug_conditions.parse_hit(text), n)
R.record("hit counts: `3` is from the 3rd on, `== 3` only the 3rd, `% 3` every 3rd, `< 3` the first two",
         [hits("3", n) for n in (2, 3, 4)] == [False, True, True] and [hits("== 3", n) for n in (2, 3, 4)] == [False, True, False]
         and [hits("% 3", n) for n in (2, 3, 6)] == [False, True, True] and [hits("< 3", n) for n in (2, 3)] == [True, False])
try:
    debug_conditions.parse_hit("often")
    R.fail("a hit count that is not one is refused")
except ConditionError as e:
    R.record("a hit count that is not one is refused", "not a hit count" in str(e), str(e))
R.record("a log message fills its {holes}, keeps {{braces}}, and shows why a value could not be read",
         debug_conditions.render_log("n={count} {{x}} {rex.name} {nope}", _fake_read) == "n=3 {x} Rex <no variable `nope`>",
         debug_conditions.render_log("n={count} {{x}} {rex.name} {nope}", _fake_read))
try:
    debug_conditions.check_log("count is {count")
    R.fail("an unclosed { in a log message is refused")
except ConditionError as e:
    R.record("an unclosed { in a log message is refused", "needs its `}`" in str(e), str(e))

R.record("a method name becomes the pattern of the C++ functions that hold its body",
         re.search(method_pattern("Pipeline::each:action:"), "Forge::Pipeline::_each_action_impl(") is not None
         and re.search(method_pattern("Pipeline::each:action:"), "Forge::Pipeline::each_action(") is not None
         and re.search(method_pattern("+Main::main"), "App::Main_meta::main()") is not None
         and re.search(method_pattern("+Main::main"), "App::Main::main()") is None
         and re.search(method_pattern("Box::init"), "App::Box::Box(") is not None
         and re.search(method_pattern("Box::at:"), "App::Sandbox::at(") is None)
for bad in ("increment", "::x", "Box::", "Box::a-b"):
    try:
        method_pattern(bad)
        R.fail(f"`{bad}` is refused as a method name")
    except DebugError as e:
        R.record(f"`{bad}` is refused as a method name", "is not a method name" in str(e), str(e))
R.record("an exception's class is read from its type name",
         _class_of_typeinfo("N4Yeet4Core25IndexOutOfBoundsExceptionE") == "Yeet::Core::IndexOutOfBoundsException"
         and _class_of_typeinfo("9Exception") == "Exception" and _class_of_typeinfo("St9bad_alloc") == "std::bad_alloc"
         and _class_of_typeinfo("i") == "")

R.section("breakpoints that decide: conditions, hit counts, log points, method names")
if vbuild.returncode != 0:
    R.fail("the variables program builds")
else:
    console = []
    V = DebugSession(VBIN, cwd=root, on_output=lambda category, text: console.append((category, text)))
    try:
        try:
            V.add_method_breakpoints("Dog::tally:scale:")
            R.fail("a method breakpoint before the program is loaded is refused")
        except DebugError as e:
            R.record("a method breakpoint before the program is loaded is refused", "not loaded" in str(e), str(e))
        V.start()
        L_APPEND, L_TALLY, L_SUM, L_WRITE_V = vline("big append"), vline("- (Int) tally"), vline("sum = sum + m"), vline("writeLine")
        made = V.add_method_breakpoints("Dog::tally:scale:")
        R.record("`Dog::tally:scale:` is one breakpoint, at the method's start — not in its closure, not in the runtime",
                 len(made) == 1 and made[0].verified and L_TALLY <= made[0].line <= L_TALLY + 1
                 and made[0].method == "Dog::tally:scale:" and not made[0].by_line, str([(b.line, b.method) for b in made]))
        main_bp = V.add_method_breakpoints("+Main::main")
        init_bp = V.add_method_breakpoints("Dog::init")
        R.record("`+Main::main` finds the class method; `Dog::init` finds the class's initialiser",
                 len(main_bp) == 1 and vline("+ (Int) main") <= main_bp[0].line <= vline("+ (Int) main") + 1
                 and len(init_bp) == 1 and vline("trick:(String)t {") <= init_bp[0].line <= vline("self.legs = 4"),
                 str([(b.line, b.method) for b in main_bp + init_bp]))
        try:
            V.add_method_breakpoints("Dog::nope")
            R.fail("a method that is not in the program is refused")
        except DebugError as e:
            R.record("a method that is not in the program is refused, saying how names are written",
                     "no method `Dog::nope`" in str(e) and "Class::selector" in str(e), str(e))
        V.remove_breakpoint(main_bp[0].number)
        V.remove_breakpoint(init_bp[0].number)
        V.remove_breakpoint(made[0].number)

        loop = V.add_breakpoint(VARS, L_APPEND)
        loop.configure(condition='i == 250 and rex.name == "Rex"')
        stop = V.run()
        R.record("a conditional breakpoint stops only on the pass where its condition holds",
                 stop.kind == "breakpoint" and stop.frame.line == L_APPEND and V.lookup("i").text == "250" and loop.hits == 251,
                 f"{stop.kind} i={V.lookup('i').text} hits={loop.hits}")
        try:
            loop.configure(condition="i ==")
            R.fail("a malformed condition is refused")
        except DebugError as e:
            R.record("a malformed condition is refused and the breakpoint keeps the one it had",
                     loop.condition == 'i == 250 and rex.name == "Rex"', str(e))
        loop.configure(hit_condition="% 20")
        stop = V.cont()
        R.record("a hit count counts passes (every 20th: the 260th is next)",
                 stop.kind == "breakpoint" and V.lookup("i").text == "259" and loop.hits == 260, f"i={V.lookup('i').text} hits={loop.hits}")
        loop.configure(condition="nope > 3")
        stop = V.cont()
        R.record("a condition that cannot be decided stops, and says so",
                 stop.kind == "breakpoint" and V.lookup("i").text == "260" and "could not be decided" in stop.note
                 and "no variable `nope`" in stop.note, stop.note)
        V.remove_breakpoint(loop.number)

        # A step over a send whose method holds a breakpoint that does not stop:
        # the step is not cut short.
        call = V.add_breakpoint(VARS, vline("Int t = [rex tally"))
        stop = V.cont()
        inner = V.add_breakpoint(VARS, L_SUM)
        inner.configure(log="m is {m}, legs {dog.legs}, sum {sum}, {{literal}}")
        never = V.add_method_breakpoints("Dog::tally:scale:")[0]
        never.configure(condition="k > 100.0")
        stop = V.step_over()
        logged = [t for c, t in console if c == "console"]
        R.record("`next` over a send is not cut short by a log point or a false condition inside the method",
                 stop.kind == "step" and stop.frame.line == L_WRITE_V and inner.hits == 2 and never.hits == 1,
                 f"{stop.kind} {stop.frame.line} hits {inner.hits} {never.hits}")
        R.record("a log point prints its message with the values it names, once per pass, and does not stop",
                 logged == ["m is 1, legs 4, sum 0, {literal}\n", "m is 2, legs 4, sum 5, {literal}\n"], str(logged))
        truths = {
            'c == Colour.Blue and known == 7 and unknown == null': True,
            'rex.friend != null and rex.friend.name == "Fido"': True,
            '[big get:299] == 598 and [big count] == 300': True,
            '[ages get:"rex"] > 7 or ratio >= 1.5': True,
            'long == "short" or not (count == 3)': False,
            't == 13 and [words count] < 2': False,
        }
        got = {text: debug_conditions.evaluate(debug_conditions.parse(text), V.lookup) for text in truths}
        R.record("conditions read what `print` reads: enums, optionals, property paths, elements, counts", got == truths, str(got))
    except DebugError as e:
        R.fail("breakpoints that decide", str(e))
    finally:
        V.close()

R.section("thrown exceptions; one stop per pass over a line")
T = DebugSession(BIN, cwd=root)
try:
    T.set_break_on_throw(True)
    T.start()
    header = T.add_breakpoint(SRC, L_SAFE_DECL + OFF)
    stops = [T.run(), T.cont()]
    R.record("a breakpoint on a method's header line stops once per call (the line is two stretches of code)",
             [at(st) for st in stops] == [("breakpoint", L_SAFE_DECL, "Box::safeAt")] * 2
             and [T.lookup_in(st.frame, "i").text for st in stops[1:]] == ["9"] and header.hits == 2,
             f"{[at(st) for st in stops]} hits={header.hits}")
    T.remove_breakpoint(header.number)
    stop = T.cont()
    R.record("with break-on-throw, the program stops where the exception is thrown, named by class and message",
             at(stop) == ("throw", L_AT_BODY, "Box::at") and stop.description.startswith("IndexOutOfBoundsException: ")
             and "9" in stop.description and [f.name for f in stop.frames] == ["Box::at", "Box::safeAt", "+Main::main"],
             f"{at(stop)} {stop.description}")
    stop = T.step_over()
    R.record("a step from the throw follows the exception to the method that catches it",
             stop.kind == "step" and stop.frame.name == "Box::safeAt" and L_TRY <= stop.frame.line - OFF <= L_CATCH_BODY, str(at(stop)))
    T.set_break_on_throw(False)
    stop = T.cont()
    R.record("with break-on-throw off again, the program runs to its end", stop.kind == "exited" and stop.exit_code == 3,
             f"{stop.kind} {stop.exit_code}")
    T.start()
    stop = T.run()
    R.record("…and a restart keeps it off", stop.kind == "exited" and stop.exit_code == 3, f"{stop.kind} {stop.exit_code}")
    T.set_break_on_throw(True)
    T.start()
    stop = T.run()
    R.record("set before a run, it holds for that run", at(stop) == ("throw", L_AT_BODY, "Box::at"), str(at(stop)))
except DebugError as e:
    R.fail("thrown exceptions", str(e))
finally:
    T.close()

status, text = repl_run(["catch throw", "break Box::safeAt: if i > 5", f"break {L_AT_BODY + OFF} log at is asked for {{i}}",
                         "break 3 if", "break Box::nope", "hits 2 2", "condition 1 i >", "breakpoints", "run", "print i",
                         "c", "log 2", "hits 2", "condition 1", "breakpoints", "catch off", "catch", "delete all", "c"])
R.record("REPL: `break Class::selector if …`, `break LINE log …`, `hits`, shown by `breakpoints`",
         f"breakpoint 1 at probe.yeet:{L_SAFE_DECL + OFF} (Box::safeAt:)  if i > 5" in text
         and f"breakpoint 2 at probe.yeet:{L_AT_BODY + OFF}  hits 2  log at is asked for {{i}}" in text
         and "stopping where an exception is thrown" in text, text[:900])
R.record("REPL: a malformed condition, an `if` with nothing after it and an unknown method are answered, not fatal",
         "`if` needs a condition" in text and "no method `Box::nope`" in text and "value was expected" in text and status == 0, text[:900])
R.record("REPL: the log point prints from its 2nd pass on, and the conditional breakpoint stops when i > 5",
         "at is asked for 1" not in text and "at is asked for 9" in text
         and f"● breakpoint 1  probe.yeet:{L_SAFE_DECL + OFF}  in Box::safeAt" in text and "i: Int = 9" in text, text[-1400:])
R.record("REPL: `log N` / `hits N` / `condition N` alone clear; a thrown exception is reported; `catch off` stops that",
         f"breakpoint 2 at probe.yeet:{L_AT_BODY + OFF}\n" in text and f"breakpoint 1 at probe.yeet:{L_SAFE_DECL + OFF} (Box::safeAt:)\n" in text
         and f"↯ thrown: IndexOutOfBoundsException: " in text and f"probe.yeet:{L_AT_BODY + OFF}  in Box::at" in text
         and "not stopping where exceptions are thrown" in text and "program exited with status 3" in text, text[-1400:])

# ── yeet test --debug ───────────────────────────────────────────────────────
R.section("`yeet test --debug`: a test suite under the debugger")
proj = os.path.join(root, "tproj")
os.makedirs(os.path.join(proj, "src"))
os.makedirs(os.path.join(proj, "tests"))
with open(os.path.join(proj, "yeet.json"), "w") as f:
    f.write('{ "name": "tproj", "namespace": "Tproj", "version": "0.1.0", "src": "src", "tests": "tests" }\n')
with open(os.path.join(proj, "src", "Tally.yeet"), "w") as f:
    f.write("""class Tally {
    Int value;

    - init {
        self.value = 0;
    }

    - (Int) add:(Int)n {
        self.value = self.value + n;
        return self.value;
    }
}
""")
with open(os.path.join(proj, "tests", "TallyTests.yeet"), "w") as f:
    f.write("""import Tproj: Tally;
class TallyTests : YeetTest {
    - (void) testAdd {
        Tally c = [Tally init];
        Int got = [c add:5];
        [self assert:(got == 5) message:"add returns the new value"];
    }

    - (void) testAddTwice {
        Tally c = [Tally init];
        [c add:2];
        Int got = [c add:3];
        [self assert:(got == 6) message:"this one fails"];
    }
}
""")
plain = subprocess.run([sys.executable, YEETC, "test", "--seed", "7"], cwd=proj, capture_output=True, text=True, timeout=600)
plain_out = _ANSI.sub("", plain.stdout + plain.stderr)
R.record("`yeet test` itself is unchanged by the debug information: one passes, one fails, status 1",
         plain.returncode == 1 and "1 passed" in plain_out and "1 failed" in plain_out and "this one fails" in plain_out,
         plain_out[-600:])
dbg = subprocess.run([sys.executable, YEETC, "test", "--debug", "--batch", "--seed", "7",
                      "-b", "TallyTests::testAddTwice", "-b", "Tally.yeet:9 if n == 3", "-x", "catch throw",
                      "-x", "run", "-x", "bt", "-x", "c", "-x", "print self.value", "-x", "finish", "-x", "c", "-x", "bt",
                      "-x", "c"], cwd=proj, capture_output=True, text=True, timeout=600)
dbg_out = _ANSI.sub("", dbg.stdout)
R.record("`yeet test --debug -b Suite::test` stops in that test — a frame of the test file, not of the generated runner",
         dbg.returncode == 0 and "breakpoint 1 at tests/TallyTests.yeet:9 (TallyTests::testAddTwice)" in dbg_out
         and "● breakpoint 1  tests/TallyTests.yeet:9  in TallyTests::testAddTwice" in dbg_out
         and "#0  TallyTests::testAddTwice  tests/TallyTests.yeet:9\n(yeet-debug) c" in dbg_out, (dbg_out + dbg.stderr)[-1500:])
R.record("a conditional breakpoint in the project's source stops on the call the test makes with that value",
         "● breakpoint 2  src/Tally.yeet:9  in Tally::add" in dbg_out and "self.value: Int = 2" in dbg_out
         and "tests/TallyTests.yeet:12  in TallyTests::testAddTwice" in dbg_out, dbg_out[-1500:])
R.record("`catch throw` stops at the failing assertion, in the test runtime's own source, under the test's line",
         "↯ thrown: TestFailure: this one fails" in dbg_out and re.search(r"Testing\.yeet:\d+  in YeetTest::assert", dbg_out) is not None
         and re.search(r"#1  TallyTests::testAddTwice\s+tests/TallyTests\.yeet:13", dbg_out) is not None, dbg_out[-1500:])
R.record("continuing, the suite finishes and reports as it does without the debugger",
         "1 passed" in dbg_out and "1 failed" in dbg_out and "program exited with status 1" in dbg_out, dbg_out[-600:])

# ── at a terminal ───────────────────────────────────────────────────────────
R.section("at a terminal: the program has the keyboard")
try:
    import pty
    import select
    import time
except ImportError:
    pty = None

ECHO = os.path.join(root, "echo.yeet")
with open(ECHO, "w") as f:
    f.write('''class Echo {
    + (Int) main {
        ConsoleStream out = [Console stdout];
        ConsoleInputStream input = [Console stdin];
        [out writeLine:"name?"];
        String name = [input readLine];
        String greeting = $"hello, {name}!";
        [out writeLine:greeting];
        String again = [input readLine];
        [out writeLine:$"and {again}"];
        return 0;
    }
}
''')

if pty is None:
    R.fail("the terminal checks", "no pty module in this Python")  # a missing dependency fails (module selection design §6)
else:
    pid, fd = pty.fork()
    if pid == 0:
        os.chdir(root)
        os.execv(sys.executable, [sys.executable, YEETC, "debug", ECHO, "-o", os.path.join(root, "echo"), "-b", "8"])
    seen = b""
    checked = 0

    def wait_for(text, timeout=60):
        """Read the terminal until `text` shows up after the last thing waited for."""
        global seen, checked
        end = time.time() + timeout
        while True:
            plain = _ANSI.sub("", seen.decode("utf-8", "replace"))      # the prompt colours its output
            at = plain.find(text, checked)
            if at >= 0:
                checked = at + len(text)
                return True
            if time.time() > end:
                return False
            ready, _, _ = select.select([fd], [], [], 0.2)
            if ready:
                try:
                    seen += os.read(fd, 65536)
                except OSError:
                    end = 0                                             # the terminal closed: one last look

    def typed(text):
        os.write(fd, text)

    def shown():
        return _ANSI.sub("", seen.decode("utf-8", "replace")).replace("\r", "")[-900:]

    ok = wait_for("(yeet-debug) ", 240)
    R.record("on a terminal `yeetc.py debug` builds and prompts", ok, shown())
    if ok:
        typed(b"run\n")
        R.record("the program's own prompt appears on the terminal", wait_for("name?"), shown())
        time.sleep(0.5)
        typed(b"Ada\n")
        R.record("a line typed while the program runs is the PROGRAM's input: it reads it and reaches the breakpoint",
                 wait_for("breakpoint 1  echo.yeet:8") and wait_for("(yeet-debug) "), shown())
        typed(b"n\n")
        R.record("... with the value it read", wait_for("hello, Ada!") and wait_for("(yeet-debug) "), shown())
        typed(b"c\n")
        time.sleep(1.0)
        typed(b"\x03")
        R.record("Ctrl-C while the program waits for input brings the prompt back, on the Yeet line it is on",
                 wait_for("paused  echo.yeet:9") and wait_for("(yeet-debug) "), shown())
        typed(b"c\n")
        time.sleep(0.7)
        typed(b"Grace\n")
        R.record("the Ctrl-C was not delivered to the program: it goes on, reads the next line, and ends normally",
                 wait_for("and Grace") and wait_for("program exited with status 0") and wait_for("(yeet-debug) "), shown())
        typed(b"quit\n")
    status = None
    end = time.time() + 15
    while time.time() < end:
        done, raw = os.waitpid(pid, os.WNOHANG)
        if done:
            status = os.WEXITSTATUS(raw) if os.WIFEXITED(raw) else -1
            break
        ready, _, _ = select.select([fd], [], [], 0.2)
        if ready:
            try:
                seen += os.read(fd, 65536)
            except OSError:
                pass
    if status is None:
        os.kill(pid, 9)
        os.waitpid(pid, 0)
    R.record("quit ends the debugger with status 0", status == 0, f"status {status}\n{shown()}")
    os.close(fd)

raise SystemExit(R.finish())
