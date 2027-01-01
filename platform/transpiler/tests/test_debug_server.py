#!/usr/bin/env python3
"""
test_debug_server.py — `yeet debug --dap`: the Yeet debugger as a DAP server, the
API an editor drives (debugger D5; docs/yeet_debugger_design.md §4, §0.1e).

Starts the server the way an editor does — as a child process, DAP on its
stdin/stdout — and speaks to it with the DAP client. Builds and debugs a program
through lldb-dap, so it runs in build-platform's Codegen-compile phase. Skipped
as a whole when no lldb-dap is installed.

Pins, as a DAP client sees them:
  * initialize / launch (the server builds the .yeet file itself and relays the
    build's output) / initialized / setBreakpoints / configurationDone;
  * `stopOnEntry` stops on the program's first Yeet line;
  * stopped events carry the reason and the breakpoint hit; stackTrace is the Yeet
    frames with Yeet names and .yeet sources; scopes/variables are the frame's
    locals as Yeet values, objects and collections expandable, a long Array paged;
  * evaluate reads a variable or a property path (hover), and refuses a send;
  * next / stepIn / stepOut / continue; a breakpoint set and one cleared while
    the program is stopped; a pause and a new breakpoint while it RUNS;
  * a breakpoint's condition, hit count and log message; one whose condition is
    malformed is refused with the reason; function breakpoints by method name;
    the `thrown` exception filter stops where an exception is thrown, and
    exceptionInfo names its class and message;
  * the program's output arrives as output events; exited carries the status;
  * a build that fails is reported, with the compiler's message, not hung on;
  * disconnect while the program runs ends the server and leaves nothing behind;
  * the Sublime Text integration (editors/sublime/Yeet/yeet_debugger.py): it
    registers a `yeet` adapter with the Debugger package when that package is
    there and does nothing when it is not, and the server answers the request
    sequence that package's client sends. (Sublime Text itself is not run here:
    the Debugger package is stood in for by the part of its interface the plugin
    touches.)
"""
import os
import re
import subprocess
import sys
import tempfile
import time

_HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, _HERE)
sys.path.insert(0, os.path.dirname(os.path.dirname(_HERE)))
from _report import Reporter

from transpiler import debug_dap
from transpiler.debug_dap import DapClient, DapError

R = Reporter("Debug server          (debugger D5: `yeet debug --dap` — the debugger as a DAP server for editors)")
YEETC = os.path.join(os.path.dirname(_HERE), "yeetc.py")

# ── the Sublime Text plugin (no engine, no Sublime) ─────────────────────────
R.section("Sublime Text: the plugin registers a `yeet` adapter with the Debugger package")
import asyncio
import importlib.util
import json
import types

_SUBLIME_PKG = os.path.join(os.path.dirname(os.path.dirname(os.path.dirname(_HERE))), "editors", "sublime", "Yeet")


class _Anything:
    """Stands in for whatever the Sublime API returns."""

    def __init__(self, *a, **k):
        pass

    def __call__(self, *a, **k):
        return _Anything()

    def __getattr__(self, name):
        return _Anything()

    def get(self, key, default=None):
        return default


def _stub_sublime():
    sublime = types.ModuleType("sublime")
    sublime.__getattr__ = lambda name: _Anything()
    plugin = types.ModuleType("sublime_plugin")
    plugin.__getattr__ = lambda name: type(name, (object,), {})
    sys.modules["sublime"], sys.modules["sublime_plugin"] = sublime, plugin


def _stub_debugger_package():
    """The slice of Debugger.modules.dap the plugin uses, with the registry's real
    behaviour: a subclass of Adapter is instantiated and filed under its type the
    moment the class is created (modules/dap/adapter_registry.py)."""
    dap = types.ModuleType("Debugger.modules.dap")

    class AdapterRegistery(type):
        registered = []
        registered_types = {}

        def __new__(cls, name, bases, dct):
            kclass = type.__new__(cls, name, bases, dct)
            if bases:
                adapter = kclass()
                AdapterRegistery.registered.append(adapter)
                AdapterRegistery.registered_types[adapter.type] = adapter
            return kclass

    class Adapter(metaclass=AdapterRegistery):
        type = ""

    class StdioTransport:
        def __init__(self, command, cwd=None, stderr=None):
            self.command, self.cwd, self.stderr = command, cwd, stderr

    class Error(Exception):
        pass

    dap.Adapter, dap.StdioTransport, dap.Error = Adapter, StdioTransport, Error
    top, modules = types.ModuleType("Debugger"), types.ModuleType("Debugger.modules")
    top.modules, modules.dap = modules, dap
    sys.modules.update({"Debugger": top, "Debugger.modules": modules, "Debugger.modules.dap": dap})
    return dap


def _load_yeet_package():
    package = types.ModuleType("Yeet")
    package.__path__ = [_SUBLIME_PKG]
    sys.modules["Yeet"] = package
    loaded = {}
    for name in ("yeet_plugin", "yeet_debugger"):
        spec = importlib.util.spec_from_file_location(f"Yeet.{name}", os.path.join(_SUBLIME_PKG, f"{name}.py"))
        module = importlib.util.module_from_spec(spec)
        sys.modules[f"Yeet.{name}"] = module
        spec.loader.exec_module(module)
        loaded[name] = module
    return loaded["yeet_debugger"]


_stub_sublime()
plugin = _load_yeet_package()
R.record("without the Debugger package the plugin loads and does nothing", plugin.register() is None, "")
plugin.plugin_loaded()
fake_dap = _stub_debugger_package()
adapter_class = plugin.register()
adapter = fake_dap.Adapter.registered_types.get("yeet")
R.record("with it, a `yeet` adapter type is registered", adapter_class is not None and adapter is not None
         and [a.type for a in fake_dap.Adapter.registered] == ["yeet"], str([a.type for a in fake_dap.Adapter.registered]))
plugin.register()
R.record("a reload of the plugin replaces the adapter, it does not add a second one",
         [a.type for a in fake_dap.Adapter.registered] == ["yeet"]
         and fake_dap.Adapter.registered_types["yeet"] is fake_dap.Adapter.registered[0], "")
adapter = fake_dap.Adapter.registered_types["yeet"]
_dir = tempfile.mkdtemp(prefix="dbgsubl_")
_console_lines = []
_console = types.SimpleNamespace(log=lambda kind, text: _console_lines.append((kind, text)))
_cli = os.path.join(_dir, "yeet")
with open(_cli, "w") as f:
    f.write("#!/bin/sh\n")
os.chmod(_cli, 0o755)
plugin._yeet_bin = lambda: _cli
transport = asyncio.run(adapter.start(_console, {"program": os.path.join(_dir, "app.yeet")}))
R.record("the adapter it starts is `<yeet_path> debug --dap`, beside the program when the configuration has no cwd",
         transport.command == [_cli, "debug", "--dap"] and transport.cwd == _dir, f"{transport.command} {transport.cwd}")
transport.stderr("a line the server wrote to stderr")
R.record("... and what the server writes to stderr reaches the Debugger console", _console_lines == [("stderr", "a line the server wrote to stderr")], str(_console_lines))
plugin._yeet_bin = lambda: os.path.join(_dir, "no-such-yeet")
try:
    asyncio.run(adapter.start(_console, {}))
    R.fail("a missing yeet binary is reported")
except fake_dap.Error as e:
    R.record("a missing yeet binary is reported with the setting to fix", "yeet_path" in str(e), str(e))
resolved = asyncio.run(adapter.configuration_resolve({"program": os.path.join(_dir, "app.yeet")}))
R.record("a configuration without cwd gets the program's directory", resolved.get("cwd") == _dir, str(resolved))
snippets = adapter.configuration_snippets
R.record("it offers two configuration snippets, each a launch of type yeet",
         [s["body"]["type"] + "/" + s["body"]["request"] for s in snippets] == ["yeet/launch", "yeet/launch"]
         and snippets[0]["body"]["program"] == "\\${file}" and "program" not in snippets[1]["body"], str(snippets))
# The Debugger package formats a snippet like this before inserting it (commands_configurations.py).
_inserted = json.dumps(snippets[0]["body"], indent="\t").replace("\\\\", "\\")
R.record("... which the Debugger package's own formatting turns into an escaped `\\${file}` for Sublime's snippet engine",
         '"program": "\\${file}"' in _inserted and '"cwd": "\\${folder}"' in _inserted, _inserted)
snippets[0]["body"]["program"] = "changed"
R.record("the snippets and schema are fresh copies (the Debugger package edits them in place)",
         adapter.configuration_snippets[0]["body"]["program"] == "\\${file}"
         and adapter.configuration_schema["launch"]["properties"] is not adapter.configuration_schema["launch"]["properties"], "")
R.record("the schema describes the launch fields the server reads",
         sorted(adapter.configuration_schema["launch"]["properties"]) == ["args", "build", "cwd", "program", "stopOnEntry", "target"], "")

if not debug_dap.find_adapter():
    R.fail("the server checks", "no lldb-dap on this machine: install lldb (it ships lldb-dap)")  # a missing dependency fails (module selection design §6)
    raise SystemExit(R.finish())

root = tempfile.mkdtemp(prefix="dbgsrv_")
PROGRAM = '''// yeet:allow-multiclass
import Yeet.Foundation.OS: Args, OS;

class Counter {
    Int value;
    String label;

    - initWithLabel:(String)l {
        self.value = 0;
        self.label = l;
    }

    - (Int) add:(Int)n {
        self.value = self.value + n;
        return self.value;
    }
}

class Main {
    + (Int) main {
        ConsoleStream out = [Console stdout];
        Args argv = [OS args];
        Counter c = [Counter initWithLabel:"hits"];
        Array#Int big = [Array initWithType:Int];
        repeat 250 as i {
            [big append:i * 3];
        }
        Int total = [c add:5];
        [out writeLine:$"total {total}"];
        if ([argv count] > 1) {
            Int beyond = [big get:9999];
            [out writeLine:[beyond toString]];
        }
        if ([argv count] > 0) {
            Int spins = 0;
            until (spins > 2000000000) {
                spins = spins + 1;
                [OS sleepMs:2];
            }
        }
        return 4;
    }
}
'''
SRC = os.path.join(root, "app.yeet")
with open(SRC, "w") as f:
    f.write(PROGRAM)
_lines = PROGRAM.split("\n")


def line(fragment):
    return next(i for i, text in enumerate(_lines, 1) if fragment in text)


L_MAIN, L_ADD_BODY, L_TOTAL, L_WRITE, L_SPIN = (line("+ (Int) main"), line("self.value = self.value + n"),
                                               line("Int total ="), line("writeLine"), line("spins = spins + 1"))


class Editor:
    """A DAP client on `yeetc.py debug --dap`, with the waits an editor does."""

    def __init__(self):
        self.dap = DapClient([sys.executable, YEETC, "debug", "--dap"], cwd=root)
        self.output = []

    def request(self, command, arguments=None, timeout=60):
        return self.dap.request(command, arguments, timeout=timeout)

    def wait(self, name, timeout=120):
        while True:
            event = self.dap.next_event(timeout=timeout)
            if event.get("event") == "output":
                self.output.append((event["body"].get("category"), event["body"].get("output") or ""))
            if event.get("event") == name:
                return event.get("body") or {}

    def text(self, category=None):
        return "".join(t for c, t in self.output if category is None or c == category)

    def start(self, launch):
        caps = self.request("initialize", {"clientID": "test", "adapterID": "yeet", "linesStartAt1": True,
                                           "columnsStartAt1": True, "pathFormat": "path"})
        self.request("launch", launch, timeout=300)
        return caps

    def top(self, thread_id, levels=0):
        return self.request("stackTrace", {"threadId": thread_id, "levels": levels})

    def locals(self, frame_id):
        scope = self.request("scopes", {"frameId": frame_id})["scopes"][0]
        return self.request("variables", {"variablesReference": scope["variablesReference"]})["variables"]

    def close(self):
        self.dap.close()

    def exited(self, timeout=10):
        try:
            return self.dap._proc.wait(timeout=timeout)
        except subprocess.TimeoutExpired:
            return None


# ── a whole session ─────────────────────────────────────────────────────────
R.section("launch: the server builds the program and stops on its first Yeet line")
E = Editor()
try:
    caps = E.start({"program": "app.yeet", "cwd": root, "stopOnEntry": True})
    R.record("initialize answers with what the debugger supports (and what it does not)",
             caps.get("supportsConfigurationDoneRequest") is True and caps.get("supportsEvaluateForHovers") is True
             and caps.get("supportsConditionalBreakpoints") is True and caps.get("supportsHitConditionalBreakpoints") is True
             and caps.get("supportsLogPoints") is True and caps.get("supportsFunctionBreakpoints") is True
             and [f.get("filter") for f in caps.get("exceptionBreakpointFilters") or []] == ["thrown"]
             and caps.get("supportsSetVariable") is False, str(caps))
    E.wait("initialized")
    R.record("launch builds the .yeet file itself and relays the build's output to the debug console",
             "Compiled app.yeet" in E.text("console"), E.text()[-300:])
    got = E.request("setBreakpoints", {"source": {"path": SRC}, "breakpoints": [{"line": L_ADD_BODY}, {"line": L_WRITE - 100}]})
    bps = got["breakpoints"]
    R.record("setBreakpoints answers one entry per breakpoint, in order, verified, with a stable id",
             len(bps) == 2 and bps[0]["verified"] and bps[0]["line"] == L_ADD_BODY and bps[0]["id"] != bps[1]["id"], str(bps))
    E.request("setBreakpoints", {"source": {"path": SRC}, "breakpoints": [{"line": L_ADD_BODY}]})
    E.request("setExceptionBreakpoints", {"filters": []})
    E.request("configurationDone")
    stop = E.wait("stopped")
    tid = stop.get("threadId")
    frames = E.top(tid)["stackFrames"]
    R.record("stopOnEntry stops on the entry method's declaration line — Yeet code, not the process's own entry",
             stop.get("reason") == "entry" and [(f["name"], f["line"]) for f in frames] == [("+Main::main", L_MAIN)]
             and E.text("stdout") == "", f"{stop} {frames}")
    R.record("threads lists the program's threads", any(t["id"] == tid for t in E.request("threads")["threads"]), "")

    R.section("stops, the stack, variables")
    E.request("continue", {"threadId": tid})
    stop = E.wait("stopped")
    frames = E.top(tid)
    R.record("continue runs to the breakpoint: reason, the id that was hit, every thread stopped",
             stop.get("reason") == "breakpoint" and stop.get("hitBreakpointIds") == [bps[0]["id"]]
             and stop.get("allThreadsStopped") is True, str(stop))
    R.record("stackTrace is the Yeet frames, with Yeet names and the .yeet source of each",
             [(f["name"], f["line"], f["source"]["path"]) for f in frames["stackFrames"]]
             == [("Counter::add", L_ADD_BODY, SRC), ("+Main::main", L_TOTAL, SRC)] and frames["totalFrames"] == 2,
             str(frames))
    inner = {v["name"]: v for v in E.locals(frames["stackFrames"][0]["id"])}
    R.record("scopes → variables: the frame's locals as Yeet values (self as the object, the parameter unboxed)",
             list(inner) == ["self", "n"] and inner["n"]["value"] == "5" and inner["n"]["type"] == "Int"
             and inner["self"]["value"] == 'Counter {value: 0, label: "hits"}' and inner["self"]["type"] == "Counter", str(inner))
    fields = E.request("variables", {"variablesReference": inner["self"]["variablesReference"]})["variables"]
    R.record("an object expands to its properties", [(v["name"], v["value"], v["type"]) for v in fields]
             == [("value", "0", "Int"), ("label", '"hits"', "String")], str(fields))
    outer = {v["name"]: v for v in E.locals(frames["stackFrames"][1]["id"])}
    R.record("the caller's frame has its own locals (declared before the line it is on)",
             list(outer) == ["out", "argv", "c", "big"] and outer["big"]["indexedVariables"] == 250, str(list(outer)))
    page = E.request("variables", {"variablesReference": outer["big"]["variablesReference"], "filter": "indexed",
                                   "start": 240, "count": 10})["variables"]
    R.record("a long Array is paged: any window of it can be asked for",
             [(v["name"], v["value"]) for v in page] == [(f"[{i}]", str(i * 3)) for i in range(240, 250)], str(page))
    hover = E.request("evaluate", {"expression": "self.label", "frameId": frames["stackFrames"][0]["id"], "context": "hover"})
    R.record("evaluate reads a property path", hover["result"] == '"hits"' and hover["type"] == "String", str(hover))
    obj = E.request("evaluate", {"expression": "c", "frameId": frames["stackFrames"][1]["id"], "context": "watch"})
    R.record("... in the frame it names, expandable when it is an object", obj["type"] == "Counter" and obj["variablesReference"] > 0, str(obj))
    try:
        E.request("evaluate", {"expression": "[self add:1]", "frameId": frames["stackFrames"][0]["id"], "context": "repl"})
        R.fail("evaluate refuses a message send")
    except DapError as e:
        R.record("evaluate refuses a message send, and says why", "does not send messages" in str(e), str(e))

    R.section("stepping, and breakpoints while stopped")
    E.request("next", {"threadId": tid})
    stop = E.wait("stopped")
    f0 = E.top(tid, 1)["stackFrames"][0]
    R.record("next: a `step` stop on the next line of the method", stop.get("reason") == "step"
             and (f0["name"], f0["line"]) == ("Counter::add", L_ADD_BODY + 1), f"{stop} {f0}")
    E.request("stepOut", {"threadId": tid})
    stop = E.wait("stopped")
    f0 = E.top(tid, 1)["stackFrames"][0]
    R.record("stepOut: back on the calling Yeet line", (f0["name"], f0["line"]) == ("+Main::main", L_TOTAL), str(f0))
    got = E.request("setBreakpoints", {"source": {"path": SRC}, "breakpoints": [{"line": L_WRITE, "condition": "total > 1"}]})
    R.record("replacing a file's breakpoints clears the old one and sets the new, with its condition",
             len(got["breakpoints"]) == 1 and got["breakpoints"][0]["verified"] and got["breakpoints"][0]["line"] == L_WRITE
             and not got["breakpoints"][0].get("message"), str(got))
    E.request("continue", {"threadId": tid})
    stop = E.wait("stopped")
    f0 = E.top(tid, 1)["stackFrames"][0]
    R.record("continue stops at the new breakpoint (its condition `total > 1` holds), not the cleared one",
             stop.get("hitBreakpointIds") == [got["breakpoints"][0]["id"]] and f0["line"] == L_WRITE, f"{stop} {f0}")
    E.request("stepIn", {"threadId": tid})
    E.wait("stopped")
    R.record("the program's output arrives as stdout output events", E.text("stdout") == "total 5\n", repr(E.text("stdout")))

    R.section("the end")
    E.request("continue", {"threadId": tid})
    body = E.wait("exited")
    E.wait("terminated")
    R.record("exited carries the program's status, then terminated", body.get("exitCode") == 4, str(body))
    E.request("disconnect", {})
    R.record("disconnect ends the server", E.exited() == 0, str(E.exited(1)))
finally:
    E.close()

# ── while the program runs ──────────────────────────────────────────────────
R.section("while the program runs: pause, a new breakpoint, disconnect")
BIN = os.path.join(root, "app_prebuilt")
prebuilt = subprocess.run([sys.executable, YEETC, "build", SRC, "-o", BIN], cwd=root, capture_output=True, text=True)
E = Editor()
try:
    E.start({"program": BIN, "cwd": root, "args": ["spin"]})
    E.wait("initialized")
    R.record("a prebuilt binary is debugged as it is (no build)", prebuilt.returncode == 0 and "Compiled" not in E.text(), E.text()[-200:])
    E.request("configurationDone")
    # The program prints "total 5" on the line immediately before it enters the spin
    # loop. Wait for that output rather than a fixed sleep: on a heavily loaded box the
    # process can still be in dynamic-linker startup well past a second, and a pause then
    # lands in ld.so with no Yeet frame. Waiting for the marker makes the pause land in
    # Yeet code regardless of how slowly the box gets the process to main.
    _deadline = time.time() + 30
    while "total" not in E.text() and time.time() < _deadline:
        try:
            E.wait("output", timeout=max(0.1, min(5, _deadline - time.time())))
        except DapError:
            pass
    time.sleep(0.3)                                   # a beat to be inside the loop, not mid-writeLine
    try:
        E.request("stackTrace", {"threadId": 1})
        R.fail("stackTrace while running is refused")
    except DapError as e:
        R.record("stackTrace while the program runs is refused, not hung on", "running" in str(e), str(e))
    E.request("pause", {"threadId": 1})
    stop = E.wait("stopped", 30)
    tid = stop.get("threadId")
    names = [f["name"] for f in E.top(tid)["stackFrames"]]
    R.record("pause stops it, in Yeet code (the stack is the Yeet frames above the runtime's sleep)",
             stop.get("reason") == "pause" and names == ["+Main::main"], f"{stop} {names}")
    E.request("continue", {"threadId": tid})
    time.sleep(0.5)
    got = E.request("setBreakpoints", {"source": {"path": SRC}, "breakpoints": [{"line": L_SPIN}]})
    stop = E.wait("stopped", 30)
    f0 = E.top(stop.get("threadId"), 1)["stackFrames"][0]
    # A breakpoint freshly set on a *running* program and hit at once can reach the
    # session, under load, with no breakpoint id attached — as a bare `signal SIGTRAP`
    # (reason "exception") or as reason "breakpoint" with no hitBreakpointIds — before
    # lldb-dap resolves the trap. debug_session recovers the breakpoint from the frame
    # the stop sits on (a verified breakpoint line), so the stop is reported with reason
    # "breakpoint" regardless of which way the race fell.
    R.record("a breakpoint set while the program runs takes effect",
             got["breakpoints"][0]["verified"] and f0["line"] == L_SPIN
             and stop.get("reason") == "breakpoint",
             f"{got} {stop} {f0}")
    spins = {v["name"]: v["value"] for v in E.locals(f0["id"])}.get("spins")
    R.record("... and the loop's local is live there", spins is not None and int(spins) > 0, str(spins))
    E.request("setBreakpoints", {"source": {"path": SRC}, "breakpoints": []})
    E.request("continue", {"threadId": stop.get("threadId")})
    time.sleep(0.5)
    E.request("disconnect", {"terminateDebuggee": True})
    R.record("disconnect while the program runs ends the server", E.exited(15) == 0, str(E.exited(1)))
    time.sleep(0.5)
    left = subprocess.run(["pgrep", "-f", BIN], capture_output=True, text=True).stdout.split()
    R.record("... and the program with it", not left, str(left))
finally:
    E.close()

# ── the request sequence Sublime's Debugger package sends ───────────────────
R.section("Sublime Text: the server answers the Debugger package's client")
# From SublimeDebugger modules/dap/session.py: initialize
# with these arguments; launch with the whole configuration (name/type/request
# included); `threads` straight after the launch response, before any
# configuration; on `initialized`, exception filters + function breakpoints + one
# setBreakpoints per file together; then configurationDone; at a stop: threads,
# stackTrace, scopes, variables; exceptionInfo when the reason is `exception`;
# `terminate` to stop.
E = Editor()
try:
    caps = E.request("initialize", {
        "clientID": "sublime", "clientName": "Sublime Text", "adapterID": "yeet", "pathFormat": "path",
        "linesStartAt1": True, "columnsStartAt1": True, "supportsVariableType": True,
        "supportsVariablePaging": False, "supportsRunInTerminalRequest": True, "supportsMemoryReferences": True,
        "supportsInvalidatedEvent": True, "locale": "en-us", "supportsANSIStyling": True})
    R.record("the capabilities it branches on are all answered (none left to a default it would misread)",
             all(key in caps for key in ("supportsConfigurationDoneRequest", "supportsFunctionBreakpoints",
                                         "supportsConditionalBreakpoints", "supportsHitConditionalBreakpoints",
                                         "supportsTerminateRequest", "supportsStepBack", "supportsExceptionInfoRequest",
                                         "exceptionBreakpointFilters"))
             and caps["supportsTerminateRequest"] is True and caps["supportsStepBack"] is False, str(caps))
    E.request("launch", {"name": "Yeet: debug this file", "type": "yeet", "request": "launch", "program": BIN,
                         "cwd": root, "args": ["crash"]}, timeout=300)
    early = E.request("threads")["threads"]
    R.record("`threads` straight after launch, before configuration, is answered", len(early) >= 1 and "id" in early[0], str(early))
    E.wait("initialized")
    E.request("setExceptionBreakpoints", {"filters": [], "filterOptions": []})
    E.request("setFunctionBreakpoints", {"breakpoints": []})
    got = E.request("setBreakpoints", {"source": {"path": SRC}, "breakpoints": [{"line": L_WRITE}], "sourceModified": False})
    E.request("configurationDone")
    stop = E.wait("stopped")
    tid = stop["threadId"]
    frames = E.top(tid)["stackFrames"]
    R.record("it stops at the gutter breakpoint, on a thread the thread list has",
             stop["reason"] == "breakpoint" and frames[0]["line"] == L_WRITE
             and any(t["id"] == tid for t in E.request("threads")["threads"]), f"{stop} {frames[:1]}")
    R.record("every frame has a source path and a line (what the client jumps the view to)",
             all(f.get("source", {}).get("path") and f.get("line") for f in frames), str(frames))
    shown = E.locals(frames[0]["id"])
    R.record("variables come whole when the client does not page (it says supportsVariablePaging: false)",
             len(E.request("variables", {"variablesReference": next(v for v in shown if v["name"] == "big")["variablesReference"]})["variables"]) == 200,
             "")
    hover = E.request("evaluate", {"expression": "c.label", "frameId": frames[0]["id"], "context": "hover"})
    R.record("a hover over `c.label` (the expression its hover provider extracts) reads the value", hover["result"] == '"hits"', str(hover))
    E.request("setBreakpoints", {"source": {"path": SRC}, "breakpoints": []})
    E.request("continue", {"threadId": tid})
    time.sleep(1.0)
    E.request("terminate", {"restart": False})
    R.record("`terminate` while the program runs ends the server", E.exited(15) == 0, str(E.exited(1)))
finally:
    E.close()

# ── an unhandled exception ──────────────────────────────────────────────────
R.section("an unhandled exception")
E = Editor()
try:
    E.start({"program": BIN, "cwd": root, "args": ["two", "arguments"]})
    E.wait("initialized")
    E.request("configurationDone")
    stop = E.wait("stopped", 60)
    frames = E.top(stop["threadId"])["stackFrames"]
    R.record("the program stops with reason `exception`, on the Yeet line that threw",
             stop["reason"] == "exception" and "SIGABRT" in (stop.get("text") or "")
             and (frames[0]["name"], frames[0]["line"]) == ("+Main::main", line("Int beyond")), f"{stop} {frames[:1]}")
    info = E.request("exceptionInfo", {"threadId": stop["threadId"]})
    R.record("exceptionInfo names the signal and the Yeet location",
             "SIGABRT" in info["exceptionId"] and f"app.yeet:{line('Int beyond')} in +Main::main" in info["description"]
             and info["breakMode"] == "unhandled", str(info))
    # (The program's stdout and stderr share the engine's pseudo-terminal, so the
    # report arrives as program output without a stderr label.)
    R.record("the runtime's own report of the exception is in the debug console",
             "out of bounds" in E.text(), E.text()[-300:])
    E.request("disconnect", {"terminateDebuggee": True})
    E.exited(15)
finally:
    E.close()

# ── conditions, log points, function breakpoints, thrown exceptions ─────────
R.section("breakpoints that decide: conditions, hit counts, log points, method names, thrown exceptions")
L_APPEND, L_ADD, L_BEYOND = line("big append"), line("- (Int) add:"), line("Int beyond")
E = Editor()
try:
    E.start({"program": BIN, "cwd": root, "args": ["two", "arguments"]})
    E.wait("initialized")
    got = E.request("setBreakpoints", {"source": {"path": SRC}, "breakpoints": [
        {"line": L_APPEND, "condition": "i == 200 and c.label == \"hits\""},
        {"line": L_WRITE, "logMessage": "total is {total} for {c.label}"},
        {"line": L_TOTAL, "condition": "total =="}]})["breakpoints"]
    R.record("a breakpoint with a condition and a log point are set; a malformed condition is refused with the reason",
             got[0]["verified"] and got[1]["verified"] and not got[2]["verified"]
             and "value was expected" in (got[2].get("message") or ""), str(got))
    fn = E.request("setFunctionBreakpoints", {"breakpoints": [{"name": "Counter::add:"}, {"name": "Counter::nope"}]})["breakpoints"]
    R.record("a function breakpoint by method name lands in the method; an unknown method is refused with the reason",
             fn[0]["verified"] and L_ADD <= fn[0]["line"] <= L_ADD + 1 and fn[0]["source"]["path"] == SRC
             and not fn[1]["verified"] and "no method `Counter::nope`" in (fn[1].get("message") or ""), str(fn))
    ex = E.request("setExceptionBreakpoints", {"filters": ["thrown"]})
    R.record("the `thrown` exception filter is accepted", ex.get("breakpoints") == [{"verified": True}], str(ex))
    E.request("configurationDone")
    stop = E.wait("stopped", 60)
    tid = stop["threadId"]
    f0 = E.top(tid, 1)["stackFrames"][0]
    i = E.request("evaluate", {"expression": "i", "frameId": f0["id"], "context": "watch"})
    R.record("the conditional breakpoint stops only when its condition holds (i == 200, not the 200 passes before)",
             stop["reason"] == "breakpoint" and stop.get("hitBreakpointIds") == [got[0]["id"]] and f0["line"] == L_APPEND
             and i["result"] == "200", f"{stop} {f0} {i}")
    again = E.request("setBreakpoints", {"source": {"path": SRC}, "breakpoints": [
        {"line": L_APPEND, "hitCondition": "== 250"},
        {"line": L_WRITE, "logMessage": "total is {total} for {c.label}"}]})["breakpoints"]
    E.request("continue", {"threadId": tid})
    stop = E.wait("stopped", 60)
    f0 = E.top(tid, 1)["stackFrames"][0]
    i = E.request("evaluate", {"expression": "i", "frameId": f0["id"], "context": "watch"}) if f0["line"] == L_APPEND else {}
    R.record("a hit count stops on that pass only (the 250th: i == 249)",
             stop.get("hitBreakpointIds") == [again[0]["id"]] and i.get("result") == "249", f"{stop} {f0} {i}")
    E.request("continue", {"threadId": tid})
    stop = E.wait("stopped", 60)
    f0 = E.top(tid, 1)["stackFrames"][0]
    R.record("the function breakpoint stops in the method it names",
             stop["reason"] == "breakpoint" and stop.get("hitBreakpointIds") == [fn[0]["id"]]
             and f0["name"] == "Counter::add", f"{stop} {f0}")
    E.request("continue", {"threadId": tid})
    stop = E.wait("stopped", 60)
    frames = E.top(tid)["stackFrames"]
    R.record("the log point printed its message, with the values it names, and did not stop",
             "total is 5 for hits\n" in E.text("console"), E.text()[-300:])
    R.record("a thrown exception stops the program where it is thrown, named by class and message",
             stop["reason"] == "exception" and (stop.get("text") or "").startswith("IndexOutOfBoundsException: ")
             and "9999" in stop["text"] and (frames[0]["name"], frames[0]["line"]) == ("+Main::main", L_BEYOND),
             f"{stop} {frames[:1]}")
    info = E.request("exceptionInfo", {"threadId": tid})
    R.record("exceptionInfo gives the exception's class, its message and the Yeet location",
             info["exceptionId"] == "IndexOutOfBoundsException" and info["breakMode"] == "always"
             and "9999" in info["description"] and f"app.yeet:{L_BEYOND} in +Main::main" in info["description"], str(info))
    E.request("setExceptionBreakpoints", {"filters": []})
    gone = E.request("setFunctionBreakpoints", {"breakpoints": []})
    R.record("clearing the function breakpoints answers with none", gone.get("breakpoints") == [], str(gone))
    E.request("continue", {"threadId": tid})
    stop = E.wait("stopped", 60)
    R.record("continuing from the throw, nothing catches it: the unhandled-exception stop follows",
             stop["reason"] == "exception" and "SIGABRT" in (stop.get("text") or ""), str(stop))
    E.request("disconnect", {"terminateDebuggee": True})
    E.exited(15)
finally:
    E.close()

# ── things that go wrong ────────────────────────────────────────────────────
R.section("a build that fails; a program that is not there")
BAD = os.path.join(root, "bad.yeet")
with open(BAD, "w") as f:
    f.write("class Bad {\n    + (Int) main {\n        Int x = ;\n        return 0;\n    }\n}\n")
E = Editor()
try:
    try:
        E.start({"program": BAD, "cwd": root})
        R.fail("launch of a program that does not build is refused")
    except DapError as e:
        E.wait("terminated", 30)
        R.record("launch of a program that does not build is refused, and the session ends",
                 "build failed" in str(e), str(e))
        R.record("... with the compiler's own message in the debug console (file and line)",
                 "bad.yeet" in E.text() and "line 3" in E.text(), E.text()[-400:])
finally:
    E.close()
E = Editor()
try:
    try:
        E.start({"program": os.path.join(root, "nowhere"), "cwd": root})
        R.fail("launch of a missing binary is refused")
    except DapError as e:
        R.record("launch of a missing binary is refused", "no such program" in str(e), str(e))
    try:
        E.request("variables", {"variablesReference": 1})
        R.fail("a request before any program is loaded is refused")
    except DapError as e:
        R.record("a request before any program is loaded is refused", "no program is loaded" in str(e), str(e))
    try:
        E.request("gotoTargets", {})
        R.fail("an unsupported request is answered")
    except DapError as e:
        R.record("a request the debugger does not implement is answered as unsupported", "does not support `gotoTargets`" in str(e), str(e))
finally:
    E.close()

raise SystemExit(R.finish())
