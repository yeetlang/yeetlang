#!/usr/bin/env python3
"""
test_contract_sdk.py — the native wad contract tools against the installed
SDK (contract v1.0 §3; imports step 3-3): T5 gen_native_smoke links each
smoke program against it, and T4 check_symbols reads the libraries it holds.

build-platform runs this after installing the SDK, with test_sdk_app.py:
  * T5's link mode: a module that follows the contract (_contract_fixtures:
    Bob.Gizmo.Counter) builds and links; a selector whose C++ function is
    declared but defined nowhere compiles, and is reported as a link failure
    of that selector while the rest still link;
  * T5's R5 behaviour checks (they run a program): a handle type opened
    without arguments is closed twice, then sent its other selectors; one that
    refuses use passes, one that answers anyway or throws another exception is
    a finding; the test wad's Counter passes;
  * T4 finds, in the SDK's lib/, the library every stdlib and platform/extern
    manifest names (contract R4: the manifest names what the module ships);
  * T6, `yeet wad check` (imports step 3-8c), checks a wad against the SDK:
    the test wad passes, its R5 behaviour checked; a handle that answers once
    closed fails it;
  * a project's own native modules (imports step 3-10): an app whose extern/
    holds the test wad's module, with no src/, builds against the SDK and
    runs, and `yeet wad check` links and checks it as the project's own;
  * a wad of native modules only (imports step 3-12a): an app that vendors the
    test wad without its src/ builds against the SDK and runs.

    python3 test_contract_sdk.py      # needs a configured SDK (yeet build-platform)
"""
import os
import re
import shutil
import subprocess
import sys
import tempfile

_HERE = os.path.dirname(os.path.abspath(__file__))
_PLATFORM = os.path.dirname(os.path.dirname(_HERE))
sys.path.insert(0, _HERE)
sys.path.insert(0, _PLATFORM)
os.environ.pop("YEET_NO_SDK", None)          # this test is about the SDK
from _report import Reporter
import _contract_fixtures as fx
import native_contract as nc
import check_header_isolation as t3
import check_symbols as t4
import gen_native_smoke as t5
from transpiler import yeetc

R = Reporter("Contract tools    (3-3 … 3-12a: T5 links and checks R5 against the SDK, T4 reads its "
             "libraries, T6, native modules)")


def eq(name, got, want):
    R.record(name, got == want, f"got {got!r}, want {want!r}")


sdk = yeetc._load_sdk_path()
R.record("an SDK is configured (yeet build-platform)", bool(sdk), "no SDK: run yeet build-platform")
if not sdk:
    sys.exit(R.finish())

R.section("T5 links each smoke program against the SDK")
rep = t5.run([(fx.wad()[1], "wad")], fx.Args(sdk=sdk))
eq("a module that follows the contract", fx.rules(rep), {})
cov = rep.data["coverage"]["Bob.Gizmo.Counter"]
eq("... its program links, with every send", (cov["linked"], cov["sent"], cov["built"]), (True, 4, 4))

m = fx.manifest()
m["routing"][0]["selectors"].append({"selector": "missing", "call": "::Bob::Gizmo::Counter::missing()",
                                     "returns": "Int"})
undefined = fx.HEADER.replace("int64_t scaled(int64_t n);", "int64_t scaled(int64_t n);\nint64_t missing();")
rep = t5.run([(fx.wad(m, interface=None, files={"bob_gizmo_counter.h": undefined})[1], "wad")], fx.Args(sdk=sdk))
got = fx.rules(rep)
R.record("a selector whose function is defined nowhere is a link failure of that selector",
         list(got) == ["T5.link"] and len(got["T5.link"]) == 1 and got["T5.link"][0].startswith("+[Counter missing]: ")
         and "missing" in got["T5.link"][0], got)
cov = rep.data["coverage"]["Bob.Gizmo.Counter"]
eq("... and the rest link", (cov["linked"], cov["sent"], cov["built"]), (True, 5, 4))

R.section("T5 checks R5's behaviour: a handle closed twice, then used")
PORT_DECLS = """
extern "C" void* bob_gizmo_counter_port_open(void);
extern "C" int64_t bob_gizmo_counter_port_read(void* port);
extern "C" void bob_gizmo_counter_port_close(void* port);
"""
PORT_CLASS = """
class Port : public ::Yeet::Core::NativeHandle {
public:
    using ::Yeet::Core::NativeHandle::NativeHandle;
    static Port open() { return Port(bob_gizmo_counter_port_open(), &bob_gizmo_counter_port_close); }
    int64_t read() { return bob_gizmo_counter_port_read(raw("Port")); }
    int64_t peek() { return 7; }
    int64_t fail() { throw ::Yeet::Core::Exception("boom"); }
};
"""
PORT_SOURCE = """
extern "C" void* bob_gizmo_counter_port_open(void) { return new int64_t(42); }
extern "C" int64_t bob_gizmo_counter_port_read(void* port) { return port ? *static_cast<int64_t*>(port) : -1; }
extern "C" void bob_gizmo_counter_port_close(void* port) { delete static_cast<int64_t*>(port); }
"""


def port_wad(uses):
    """The contract fixture plus a handle type, Port, whose routed instance
    selectors are `uses` (read: refuses a closed port; peek: answers anyway;
    fail: throws another exception)."""
    m = fx.manifest()
    m["exports"].append("Port")
    m["types"]["Port"] = {"cpp": "::Bob::Gizmo::Counter::Port", "form": "handle",
                          "release": "bob_gizmo_counter_port_close"}
    m["abi"].update({"bob_gizmo_counter_port_open": {"ret": "ptr", "params": []},
                     "bob_gizmo_counter_port_read": {"ret": "i64", "params": ["ptr"]},
                     "bob_gizmo_counter_port_close": {"ret": "void", "params": ["ptr"]}})
    m["routing"].append({"receiver_type": "Port", "receiver_form": "static", "selectors": [
        {"selector": "open", "call": "::Bob::Gizmo::Counter::Port::open()", "returns": "Port"}]})
    m["routing"].append({"receiver_type": "Port", "receiver_form": "handle", "selectors": [
        {"selector": u, "call": f"{u}()", "returns": "Int"} for u in uses] + [
        {"selector": "close", "call": "close()", "returns": "void"},
        {"selector": "isOpen", "call": "isOpen()", "returns": "Bool"}]})
    header = fx.HEADER.replace("#include <string>\n", "#include <string>\n#include \"yeet_core.h\"\n" + PORT_DECLS)
    header = header.replace("int64_t scaled(int64_t n);", "int64_t scaled(int64_t n);\n" + PORT_CLASS)
    return fx.wad(m, interface=None, files={"bob_gizmo_counter.h": header,
                                            "bob_gizmo_counter.cpp": fx.SOURCE + PORT_SOURCE})[1]


rep = t5.run([(port_wad(["read"]), "wad")], fx.Args(sdk=sdk))
eq("a handle that refuses use once closed passes", fx.rules(rep), {})
R.record("... and the note says what was checked",
         any("Port: opened with [Port open], closed twice, then sent 2 selectors" in n for n in rep.notes), rep.notes)
got = fx.rules(t5.run([(port_wad(["peek"]), "wad")], fx.Args(sdk=sdk)))
eq("a handle none of whose selectors refuses a closed handle is a finding", got,
   {"R5.behaviour": ["Port: none of peek, isOpen refuses a closed handle (R5: use after close throws "
                     "HandleClosedException)"]})
got = fx.rules(t5.run([(port_wad(["read", "fail"]), "wad")], fx.Args(sdk=sdk)))
eq("a selector that throws another exception once closed is a finding", got,
   {"R5.behaviour": ["Port: after close, fail throws another exception (boom), not HandleClosedException"]})
rep = t5.run([(os.path.join(nc.TEST_WAD, "extern"), "wad"),
              (nc.module_extern("Yeet.Hardware.Serial"), "modules")], fx.Args(sdk=sdk))
eq("the test wad's Counter and Serial pass (T5 with the SDK)", fx.rules(rep), {})
R.record("... Counter's behaviour is checked; SerialPort's isn't (it opens only with arguments)",
         any("Counter: opened with [Counter open], closed twice, then sent 3 selectors" in n for n in rep.notes)
         and any("SerialPort: not checked (no class method opens it without arguments)" in n for n in rep.notes),
         rep.notes)

R.section("T4 reads the library each manifest names from the SDK")
rep = t4.run(nc.builtin_dirs(), fx.Args(sdk=sdk))
ui_ok = t3.has_ui_deps()
missing = [f"{what}: {why}" for what, why in rep.skipped if "isn't in the SDK" in why
           and (ui_ok or "UI" not in what)]
eq("every library a manifest names is in the SDK", missing, [])
R.record("... and its symbols are read", any(" strong symbols in " in n for n in rep.notes), rep.notes)

R.section("T6: `yeet wad check` runs T1–T5 on a wad against the installed SDK (3-8c)")


def wad_check(root):
    """(exit status, output) of `yeetc.py wad check <root>`; it finds the installed SDK itself."""
    r = subprocess.run([sys.executable, os.path.join(os.path.dirname(_HERE), "yeetc.py"), "wad", "check", root],
                       capture_output=True, text=True)
    return r.returncode, re.sub(r"\x1b\[[0-9;]*m", "", r.stdout + r.stderr)


rc, out = wad_check(nc.TEST_WAD)
R.record("the native test wad passes, its smoke programs linked against the SDK",
         rc == 0 and f"linking against the SDK {sdk}" in out and "compiled and linked against the SDK" in out
         and "the native wad contract gate passes" in out, out[-1500:])
R.record("... and its Counter's R5 behaviour checked (a program run against the SDK)",
         "Counter: opened with [Counter open], closed twice, then sent 3 selectors" in out, out[-1500:])
rc, out = wad_check(os.path.dirname(port_wad(["peek"])))
R.record("a wad whose handle answers once closed fails it (R5.behaviour)",
         rc == 1 and "R5.behaviour" in out and "the native wad contract gate fails: 1 finding" in out, out[-1500:])

R.section("A project's own native modules against the SDK (3-10)")
APP_MAIN = """import Alice.Native.Tally: Counter, Tally;

class App {
    + (void) main {
        ConsoleStream out = [Console stdout];
        Counter c = [Counter open];
        [c add:4];
        [out writeLine:([Tally label] ++ "=" ++ [[Tally add:[c total] to:5] toString])];
        [c close];
        try {
            [c total];
        } catch:(HandleClosedException)e {
            [out writeLine:e.message];
        }
    }
}
"""
app = tempfile.mkdtemp(prefix="own_native_sdk_")
try:
    shutil.copytree(os.path.join(nc.TEST_WAD, "extern"), os.path.join(app, "extern"))
    with open(os.path.join(app, "yeet.json"), "w") as f:
        f.write('{ "name": "tally-app", "namespace": "Alice.Native", "entry": "main.yeet" }\n')
    with open(os.path.join(app, "main.yeet"), "w") as f:
        f.write(APP_MAIN)
    exe = os.path.join(app, "tally-app.bin")
    r = subprocess.run([sys.executable, os.path.join(os.path.dirname(_HERE), "yeetc.py"), "build", "main.yeet",
                        "-o", exe], cwd=app, capture_output=True, text=True, timeout=600)
    out = re.sub(r"\x1b\[[0-9;]*m", "", r.stdout + r.stderr)
    R.record("an app whose extern/ holds a native module of its own builds against the SDK",
             r.returncode == 0 and "[SDK]" in out and os.path.exists(exe), out[-1500:])
    if os.path.exists(exe):
        run = subprocess.run([exe], capture_output=True, text=True, timeout=60)
        R.record("... and runs", run.returncode == 0 and run.stdout == "tally=9\nCounter: the handle is closed\n",
                 f"rc={run.returncode}\n{run.stdout}{run.stderr[-300:]}")
    rc, out = wad_check(app)
    R.record("`yeet wad check` links the app's module as the project's own, with no src/, and checks R5",
             rc == 0 and "compiled and linked against the SDK, 0 failed" in out
             and "Counter: opened with [Counter open], closed twice, then sent 3 selectors" in out
             and "the native wad contract gate passes" in out, out[-1500:])
finally:
    shutil.rmtree(app, ignore_errors=True)

R.section("A wad of native modules only, against the SDK (3-12a)")
app = tempfile.mkdtemp(prefix="native_only_sdk_")
try:
    wad = os.path.join(app, "vendor", "local", "Alice", "Native")
    shutil.copytree(os.path.join(nc.TEST_WAD, "extern"), os.path.join(wad, "extern"))
    shutil.copy(os.path.join(nc.TEST_WAD, "yeet.json"), wad)
    with open(os.path.join(app, "yeet.json"), "w") as f:
        f.write('{ "name": "tally-user", "namespace": "Carol.TallyUser", "entry": "main.yeet" }\n')
    with open(os.path.join(app, "main.yeet"), "w") as f:
        f.write(APP_MAIN)
    exe = os.path.join(app, "tally-user.bin")
    r = subprocess.run([sys.executable, os.path.join(os.path.dirname(_HERE), "yeetc.py"), "build", "main.yeet",
                        "-o", exe], cwd=app, capture_output=True, text=True, timeout=600)
    out = re.sub(r"\x1b\[[0-9;]*m", "", r.stdout + r.stderr)
    R.record("an app that vendors a wad with no src/ builds against the SDK",
             r.returncode == 0 and "[SDK]" in out and os.path.exists(exe), out[-1500:])
    if os.path.exists(exe):
        run = subprocess.run([exe], capture_output=True, text=True, timeout=60)
        R.record("... and runs", run.returncode == 0 and run.stdout == "tally=9\nCounter: the handle is closed\n",
                 f"rc={run.returncode}\n{run.stdout}{run.stderr[-300:]}")
finally:
    shutil.rmtree(app, ignore_errors=True)

sys.exit(R.finish())
