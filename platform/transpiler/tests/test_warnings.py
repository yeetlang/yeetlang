"""
test_warnings.py — build warnings raised by codegen: printed once at the
end of generate(), one line each, never an error.

What is pinned:
  • an EMPTY closure body `do:{ }` compiles (both parsers used to drop the `do:` part and route the
    send as `<sel>_do`, which failed at g++ on a selector that exists nowhere) and warns;
  • a `Subscription` local that never leaves its method warns — the bus holds the handle weakly, so
    the subscription ends with the local; one that escapes (an argument, inside a literal argument,
    stored, returned, captured) or that the method itself deactivates does not; nor does a method
    that publishes or pumps the bus itself (the handle's lifetime is the method's, on purpose), nor
    a `main` that blocks in `[win run]` / `runUntilEmpty` (its locals live as long as the program);
  • a subscribe send whose result is discarded warns at the send.

Runs in-process through yeetc._parse_and_codegen, capturing stdout+stderr. Standalone or via
run_all_tests.py.
"""
import sys, os, io, contextlib, tempfile, shutil
_HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.dirname(os.path.dirname(_HERE)))   # platform/ for transpiler.*
from transpiler import yeetc

sys.path.insert(0, _HERE)
from _report import Reporter
R = Reporter("Build warnings        (bundle 4b: empty closure body, Subscription handles)")
def check(name, cond, detail=""):
    return R.record(name, bool(cond), detail)


def run(src, name="main.yeet"):
    """(ok, cpp, out): compile `src` in-process; `out` is everything printed (warnings included)."""
    d = tempfile.mkdtemp(prefix="yeet_warn_")
    path = os.path.join(d, name)
    with open(path, "w") as f:
        f.write("// yeet:allow-multiclass\n" + src)
    buf, cpp, ok = io.StringIO(), "", True
    try:
        with contextlib.redirect_stdout(buf), contextlib.redirect_stderr(buf):
            res = yeetc._parse_and_codegen(path)
            cpp = res[3] or ""
    except SystemExit:
        ok = False
    except Exception as e:
        ok = False
        buf.write(f"\n__OTHER__ {type(e).__name__}: {e}")
    finally:
        shutil.rmtree(d, ignore_errors=True)
    return ok, cpp, buf.getvalue()


BUS = "import Yeet.Foundation.ControlBus: ControlBus, ControlBusPacket, Subscription;\n"
SUB = '[ControlBus subscribeAsync:@(ControlBusPacket)m with:<> do:{ Int x = 1; }]'

def prog(body, imports="", classes=""):
    return (f"{BUS}{imports}\n{classes}\n"
            f"class App {{\n    + (void) main {{\n        {body}\n    }}\n}}\n")

def warnings(out):
    return [l for l in out.splitlines() if "warning:" in l and "imported but not used" not in l]

# ── 1. the empty closure body ───────────────────────────────────────────────────
print("\n[1] an empty `do:{ }`")
ok, cpp, out = run(prog('[ControlBus subscribe:@(ControlBusPacket)m with:<> async:{ }];'))
check("an empty cross-lane body compiles", ok, out[-400:])
check("... and warns once, naming the shape", sum("empty closure body" in w for w in warnings(out)) == 1, out[-400:])
ok, cpp, out = run(prog('Int a = 1; [ControlBus subscribe:@(ControlBusPacket)m with:<a> async:{ }];'))
check("the capturing form compiles too", ok, out[-400:])
ok, cpp, out = run(prog('Array#Int xs = @[]; [xs forEach:@(Int)i do:{ }];'))
check("a bound-element closure with an empty body: compiles, one warning",
      ok and sum("empty closure body" in w for w in warnings(out)) == 1, out[-400:])
ok, cpp, out = run(prog('[ControlBus subscribe:@(ControlBusPacket)m with:<> async:{ Int x = 1; }];'))
check("a body with a statement does not warn", ok and not any("empty closure body" in w for w in warnings(out)), out[-300:])

# ── 2. Subscription handles ─────────────────────────────────────────────────────
print("\n[2] a Subscription that never leaves its method")
KEEPER = ("class Keeper {\n"
          "    Subscription? held; Array#Subscription many = @[];\n"
          "    - (void) hold:(Subscription)s { self.held = s; }\n"
          "    - (void) tick { }\n"
          "}\n")
def method(body, ret="void"):
    call = "[k go];" if ret == "void" else "Subscription r = [k go]; [k hold:r];"
    return prog(f"Keeper k = [Keeper init]; {call}",
                classes=KEEPER.replace("    - (void) tick { }\n", f"    - (void) tick {{ }}\n    - ({ret}) go {{ {body} }}\n"))

ok, cpp, out = run(method(f'Subscription s = {SUB}; [self tick];'))
check("a local that is only declared warns, naming it and the weak hold",
      ok and any("`s` holds a Subscription that never leaves this method" in w and "weakly" in w for w in warnings(out)), out[-500:])
ok, cpp, out = run(method(f'Subscription s = {SUB}; Bool a = [s active];'))
check("reading it (`[s active]`) is not keeping it", ok and any("`s` holds a Subscription" in w for w in warnings(out)), out[-500:])
ok, cpp, out = run(method(f'Subscription s = {SUB}; self.held = s;'))
check("stored into a property: no warning", ok and not warnings(out), out[-300:])
ok, cpp, out = run(method(f'Subscription s = {SUB}; [self.many append:s];'))
check("passed as an argument: no warning", ok and not warnings(out), out[-300:])
ok, cpp, out = run(method(f'Subscription s = {SUB}; Subscription t = {SUB}; [self.many appendAll:@[s, t]];'))
check("inside a literal argument (`@[s, t]`): no warning", ok and not warnings(out), out[-300:])
ok, cpp, out = run(method(f'Subscription s = {SUB}; return s;', ret="Subscription"))
check("returned: no warning", ok and not warnings(out), out[-300:])
ok, cpp, out = run(method(f'Subscription s = {SUB}; [self tick]; [s deactivate];'))
check("deactivated by the method itself (the author is managing the lifetime): no warning", ok and not warnings(out), out[-300:])
ok, cpp, out = run(method(f'Subscription s = {SUB}; [ControlBus publish:"t" payload:"x"]; [ControlBus pumpMainLaneMs:10];'))
check("a method that publishes / pumps itself (a test, a synchronous round): no warning", ok and not warnings(out), out[-300:])
ok, cpp, out = run(method(f'Subscription s = {SUB}; Array#Int xs = @[1]; [xs forEach:@(Int)i with:<s> do:{{ Bool a = [s active]; }}];'))
check("captured by a closure: no warning", ok and not warnings(out), out[-300:])

ok, cpp, out = run(prog(f'Subscription s = {SUB}; Int n = 1;'))
check("in `main` without a blocking run the warning stands (main returns, the loop goes on)",
      ok and any("`s` holds a Subscription" in w for w in warnings(out)), out[-500:])
ok, cpp, out = run(prog(f'Subscription s = {SUB}; [[EventLoop shared] runUntilEmpty];',
                        imports="import Yeet.Foundation.EventLoop: EventLoop;"))
check("in `main` that blocks in the loop (`runUntilEmpty`): no warning", ok and not warnings(out), out[-400:])

print("\n[3] a discarded subscribe result")
ok, cpp, out = run(prog(f'{SUB};'))
check("a subscribe send used as a statement warns at the send",
      ok and any("returned by [subscribeAsync:] is discarded" in w for w in warnings(out)), out[-500:])
ok, cpp, out = run(prog('[ControlBus publish:"t" payload:"x"];'))
check("a void send as a statement does not", ok and not warnings(out), out[-300:])

print("\n[4] a shell sink fed from run time (audit 2026-11-22 §7)")
OSI = "import Yeet.Foundation.OS: OS;"
ok, cpp, out = run(prog('Int a = [OS shell:"ls /tmp"];', imports=OSI))
check("a literal command line: compiles, no warning", ok and not warnings(out), out[-300:])
ok, cpp, out = run(prog('String d = "/tmp"; Int a = [OS shell:$"ls {d}"];', imports=OSI))
check("an interpolated command line warns, names the shape and points at Process",
      ok and any("[OS shell:]" in w and "interpolated" in w and "Process" in w for w in warnings(out)), out[-500:])
ok, cpp, out = run(prog('String d = [OS currentDirectory]; String a = [OS shellCapture:d];', imports=OSI))
check("a run-time value through shellCapture: warns too, and still compiles",
      ok and any("[OS shellCapture:]" in w and "built at run time" in w for w in warnings(out)), out[-500:])
# Owner's decision : the shell lint follows the SQL lint's rule — text that is
# constant on every path carries no outside data, so it does not warn (it used to: any
# argument but a literal written at the call did).
def _shell_w(out): return [w for w in warnings(out) if "/bin/sh" in w]
ok, cpp, out = run(prog('String d = "ls /tmp"; Int a = [OS shell:d];', imports=OSI))
check("a local that only ever holds constant text does not warn", ok and not _shell_w(out), out[-500:])
ok, cpp, out = run(prog('Bool v = true; String c = "ls"; if (v) { c = c ++ " -l"; } Int a = [OS shell:c];', imports=OSI))
check("… nor one extended with constant text on some path", ok and not _shell_w(out), out[-500:])
ok, cpp, out = run(prog('String c = "ls "; c = c ++ [OS currentDirectory]; Int a = [OS shell:c];', imports=OSI))
check("… but one assignment of run-time text anywhere makes it warn", ok and len(_shell_w(out)) == 1, out[-500:])
ok, cpp, out = run(prog('Int a = [OS shell:("ls " ++ [OS currentDirectory])];', imports=OSI))
check("a concatenation with a run-time part warns", ok and len(_shell_w(out)) == 1, out[-500:])

print("\n[5] #14.4 — a self-send in an init that a subclass overrides")
_IV = ("class Base {\n  Int x;\n  - init { self.x = 0; [self setup]; }\n"
       "  - (void) setup { self.x = 1; }\n}\n"
       "class Derived : Base {\n  - (void) setup { self.x = 99; }\n}\n")
ok, cpp, out = run(_IV + "class App { + (void) main { Derived d = [Derived init]; } }\n")
check("warns: [self setup] in Base's init runs Base's, not Derived's override",
      ok and any("[self setup]" in w and "not a subclass override" in w for w in warnings(out)), out[-500:])
# no subclass override -> no warning
_NV = ("class Base {\n  Int x;\n  - init { self.x = 0; [self setup]; }\n"
       "  - (void) setup { self.x = 1; }\n}\n")
ok, cpp, out = run(_NV + "class App { + (void) main { Base b = [Base init]; } }\n")
check("quiet: an init self-send with no subclass override does not warn",
      ok and not any("subclass override" in w for w in warnings(out)), out[-300:])

print("\n[6] #14.1 — mutating a value type captured into a deferred closure")
_OSI = "import Yeet.Foundation.OS: OS;"
ok, cpp, out = run(prog('Array#Int acc = @[];\n    [OS after:1 do:@with:<acc> do:{ [acc append:1]; }];',
                         imports=_OSI))
check("warns: an Array appended inside a deferred (after:do:) closure mutates only the copy",
      ok and any("value type" in w and "only the closure's copy" in w for w in warnings(out)), out[-500:])
# a reference-type holder shares its pointee -> mutation is visible -> no warning
ok, cpp, out = run(prog('Holder h = [Holder init];\n    [OS after:1 do:@with:<h> do:{ [h.items append:1]; }];',
                         imports=_OSI, classes="class Holder { Array#Int items = @[]; }\n"))
check("quiet: mutating a captured holder object's collection field is fine (pointee shared)",
      ok and not any("value type" in w and "closure's copy" in w for w in warnings(out)), out[-400:])

print("\n[7] #12b — SQL built from a non-literal string warns (SQL injection)")
_SQLI = "import Yeet.Database.SQLite: DB;"
ok, cpp, out = run(prog('DB db = [DB open:":memory:"];\n    String n = "bob";\n'
                        '    Array r = [db query:$"SELECT * FROM u WHERE name = \'{n}\'"];',
                        imports=_SQLI))
check("an interpolated query warns, names SQL injection and points at params:",
      ok and any("[db query:]" in w and "injection" in w and "params:" in w for w in warnings(out)), out[-500:])
ok, cpp, out = run(prog('DB db = [DB open:":memory:"];\n'
                        '    Array r = [db query:"SELECT * FROM u WHERE name = ?" params:@["bob"]];',
                        imports=_SQLI))
check("a literal query with params: does not warn",
      ok and not any("injection" in w for w in warnings(out)), out[-400:])

raise SystemExit(R.finish())
