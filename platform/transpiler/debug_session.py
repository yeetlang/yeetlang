"""debug_session.py — a Yeet-level debug session over DAP (debugger D4).

Design: docs/yeet_debugger_design.md §4, §5.

The engine is `lldb-dap` on a debug build whose `#line` directives (D1) make its
debug info speak `.yeet` files and lines. lldb still sees the lowered C++: one
Yeet send goes through a trampoline and runtime helpers, a closure is a lambda, a
class method lives on a metaclass. This layer is where that is put back in Yeet
terms, so every front end (the REPL in debug_repl.py first; an editor's DAP proxy
later) gets the same behaviour:

  * a frame is a *Yeet frame* when its source is a `.yeet` file; a backtrace is
    the Yeet frames, named as Yeet names them (`Counter::increment`, not
    `Probe::Counter::_increment_impl()`);
  * `step_in` / `step_over` / `step_out` never leave the program stopped in
    generated glue or in the runtime: a trampoline is stepped through, a runtime
    helper is stepped out of, until a Yeet line is current again;
  * breakpoints are kept by source file and line and survive a restart.

Nothing here prints or reads a terminal. The session is synchronous: a call that
resumes the program returns the Stop it ran to.

Where the program's own input and output go is the caller's choice:
  * terminal=False — the program runs on the engine's pseudo-terminal; what it
    writes comes back through on_output, and nothing is connected to its stdin.
    For a front end that is not a terminal (a test, a pipe, an editor).
  * terminal=True  — the program is started on THIS process's terminal (DAP's
    runInTerminal), as its foreground job while it runs: it reads the keyboard,
    sees the window size, can go raw or full-screen, and Ctrl-C reaches it — where
    the engine turns it into a stop instead of delivering it. While the program is
    stopped the terminal is the front end's again, in the mode the front end had.
"""

import os
import re
import signal
import subprocess

from transpiler import debug_conditions
from transpiler.debug_conditions import ConditionError
from transpiler.debug_dap import DapClient, DapError, find_adapter
from transpiler.debug_values import ValueReader, Variable
from transpiler import srcpaths

# The platform directory (the toolchain): its sources (Testing.yeet) are named
# `/yeet-platform/…` in a build's debug info.
_PLATFORM_DIR = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))


def project_root_of(start: str) -> str:
    """The project a directory or file belongs to: the nearest ancestor holding a
    yeet.json, else the directory itself (a script's own folder)."""
    d = os.path.abspath(start)
    if os.path.isfile(d):
        d = os.path.dirname(d)
    first = d
    while True:
        if os.path.exists(os.path.join(d, "yeet.json")):
            return d
        parent = os.path.dirname(d)
        if parent == d:
            return first
        d = parent

# How many adapter steps one Yeet-level step may take before giving up and
# reporting wherever the program is (a guard, never reached in practice).
_MAX_HOPS = 400
_STACK_LIMIT = 400


class DebugError(Exception):
    """A request that cannot be carried out; the message is for the user."""


def _article(type_name: str) -> str:
    return ("an " if type_name[:1] in "AEIOU" else "a ") + type_name


def quote_key(text: str) -> str:
    """How a String key is spelled in a Map's entry names (debug_values.quote)."""
    from transpiler.debug_values import quote
    return quote(text)


class Breakpoint:
    def __init__(self, number, path, line):
        self.number = number          # the session's own number, stable across restarts
        self.path = path              # absolute path of the .yeet file
        self.line = line              # the line asked for
        self.actual_line = None       # where the engine put it (None until verified)
        self.verified = False
        self.method = None            # "Class::selector" when it was set by method name
        self.by_line = True           # it was asked for by its line (False: only by method name)
        # Decided by the session at each hit, not by the engine (debug_conditions):
        self.condition = None         # the text of a condition; stops only when it holds
        self.hit_condition = None     # the text of a hit count ("3", ">= 3", "% 2")
        self.log = None               # a log message: printed at each hit instead of stopping
        self.hits = 0                 # times the program has reached it in this run
        self._condition_tree = None
        self._hit_spec = None

    def configure(self, condition=None, hit_condition=None, log=None):
        """Set (or, with None / "", clear) the condition, hit count and log message.
        Raises DebugError when one of them is not well-formed — nothing is changed."""
        condition, hit_condition, log = (condition or "").strip(), (hit_condition or "").strip(), log or ""
        try:
            tree = debug_conditions.parse(condition) if condition else None
            spec = debug_conditions.parse_hit(hit_condition) if hit_condition else None
            if log:
                debug_conditions.check_log(log)
        except ConditionError as e:
            raise DebugError(str(e))
        self.condition, self._condition_tree = condition or None, tree
        self.hit_condition, self._hit_spec = hit_condition or None, spec
        self.log = log or None


class Frame:
    def __init__(self, raw):
        source = raw.get("source") or {}
        self.id = raw.get("id")
        self.pc = raw.get("instructionPointerReference")
        self.raw_name = raw.get("name") or "?"
        self.path = source.get("path") or ""
        self.line = raw.get("line") or 0
        self.is_yeet = self.path.endswith(".yeet")
        self.name = yeet_frame_name(self.raw_name) if self.is_yeet else self.raw_name

    @property
    def is_glue(self):
        """Generated C++ that is not a Yeet statement (a trampoline, the generated
        main): the generated file is `<bin>_src.cpp` (monolithic) or `main.cpp` (SDK)."""
        base = os.path.basename(self.path)
        return base.endswith("_src.cpp") or base == "main.cpp"


class Stop:
    """Why and where the program is not running."""

    def __init__(self, kind, description="", thread_id=None, frames=None, exit_code=None, breakpoints=(),
                 depth=None):
        self.kind = kind                    # breakpoint | step | pause | signal | throw | entry | exited
        self.note = ""                      # something the user should know about this stop
        self.description = description
        self.thread_id = thread_id
        self.all_frames = frames or []      # every frame, innermost first
        # The whole stack's depth (all_frames is capped; a deep recursion is deeper).
        self.depth = depth if depth is not None else len(self.all_frames)
        self.exit_code = exit_code
        self.breakpoints = list(breakpoints)    # the session's numbers of the breakpoints hit

    @property
    def frames(self):
        """The Yeet frames, innermost first. A lambda frame at the very line of the
        Yeet frame beneath it is left out unless it is the innermost: it is a
        lambda codegen wrapped around part of that statement (a cross-lane call, a
        pinned receiver), not a frame of the program's own."""
        yeet = [f for f in self.all_frames if f.is_yeet]
        return [f for i, f in enumerate(yeet)
                if i == 0 or i + 1 >= len(yeet) or not f.name.startswith("closure")
                or (f.path, f.line) != (yeet[i + 1].path, yeet[i + 1].line)]

    @property
    def frame(self):
        """The innermost Yeet frame, or None when no Yeet code is on the stack."""
        return self.frames[0] if self.frames else None

    @property
    def in_runtime(self):
        """The innermost frame of all, when it is not a Yeet frame (the program is
        stopped below Yeet code: in the runtime, a library, the kernel)."""
        top = self.all_frames[0] if self.all_frames else None
        return top if top is not None and not top.is_yeet else None


# The engine reports problems it has reading the binary's debug info on the same
# channel as the program's stderr. They are about the C++ runtime's types, not about
# the program, and mean nothing at Yeet level.
_ENGINE_NOISE = re.compile(r"^(?:error|warning): .*\bDW_(?:TAG|AT|FORM)_", re.M)

_LAMBDA = re.compile(r"::'lambda\d*'|::\{lambda|::<lambda|::operator\(\)")
_CALLBACK = re.compile(r"::__YeetCb_\d+::")


def _strip_args(name: str) -> str:
    """`void A::B::f<T>(int, std::x<y>) const` → `A::B::f<T>`: the function's
    qualified name, without its return type (templates and lambdas carry one)
    and without its parameter list."""
    if name.startswith("decltype(auto) "):
        name = name[len("decltype(auto) "):]
    depth = 0
    start = 0
    for i, ch in enumerate(name):
        if ch == "<":
            depth += 1
        elif ch == ">":
            depth -= 1
        elif ch == " " and depth == 0:
            start = i + 1                 # what came before was the return type
        elif ch == "(" and depth == 0:
            return name[start:i]
    return name[start:]


def yeet_frame_name(raw: str) -> str:
    """The Yeet name of a C++ function that holds Yeet statements, as the runtime's
    own crash frames spell it: `Class::selector`, `+Class::selector` for a class
    method, `Class init…` for a constructor, `closure in …` for a `do:{ }` body."""
    closure = False
    cut = _LAMBDA.search(raw)
    if cut:
        raw, closure = raw[:cut.start()], True
    cut = _CALLBACK.search(raw)
    if cut:
        raw, closure = raw[:cut.start()], True
    parts = [p for p in _strip_args(raw).split("::") if p]
    if not parts:
        return "closure" if closure else raw
    method = parts[-1]
    cls = parts[-2] if len(parts) > 1 else ""
    class_side = cls.endswith("_meta")
    if class_side:
        cls = cls[:-len("_meta")]
    if method.startswith("__ext_"):                      # an extension: __ext_<Target>_<selector>
        target, _, sel = method[len("__ext_"):].partition("_")
        name = f"{target}::{sel}" if sel else method
    else:
        m = re.match(r"^_(.+)_(?:impl|hop)$", method)    # a homed class's method body
        if m:
            method = m.group(1)
        if method.startswith("_yeet_"):                  # a selector that is a C++ keyword
            method = method[len("_yeet_"):]
        if method.startswith("get_") or method.startswith("set_"):
            method = f"{method[:3]} {method[4:]}"
        if cls and method == cls:
            name = f"{cls} init"
        elif cls:
            name = f"{'+' if class_side else ''}{cls}::{method}"
        else:
            name = method
    return f"closure in {name}" if closure else name


class _Terminal:
    """The controlling terminal, shared in turn between the front end and the
    program — what a shell does for its jobs. The program runs in a process group
    of its own; give() makes that group the terminal's foreground job and restores
    the modes the program had set, take() does the reverse."""

    def __init__(self, fd):
        import termios
        self._termios = termios
        self.fd = fd
        self._ours = termios.tcgetattr(fd)      # the front end's modes (cooked, echo)
        self._theirs = None                     # the program's, saved at each stop
        self._our_group = os.getpgrp()
        self.group = None                       # the program's process group
        self._theirs_owns = False
        # A background process that calls tcsetpgrp gets SIGTTOU; taking the
        # terminal back is exactly that call. Ignore it for the session's life.
        self._old_ttou = signal.signal(signal.SIGTTOU, signal.SIG_IGN)

    def give(self):
        if self.group is None or self._theirs_owns:
            return
        try:
            self._ours = self._termios.tcgetattr(self.fd)
            if self._theirs is not None:
                self._termios.tcsetattr(self.fd, self._termios.TCSADRAIN, self._theirs)
            os.tcsetpgrp(self.fd, self.group)
            self._theirs_owns = True
        except (OSError, self._termios.error):
            pass                                # the program is gone: nothing to give

    def take(self):
        if not self._theirs_owns:
            return
        self._theirs_owns = False
        try:
            os.tcsetpgrp(self.fd, self._our_group)
            self._theirs = self._termios.tcgetattr(self.fd)
            self._termios.tcsetattr(self.fd, self._termios.TCSADRAIN, self._ours)
        except (OSError, self._termios.error):
            pass

    def forget_program(self):
        """The program ended: whatever modes it left are not worth keeping."""
        self.take()
        self.group = None
        self._theirs = None

    def close(self):
        self.forget_program()
        try:
            signal.signal(signal.SIGTTOU, self._old_ttou)
        except (ValueError, TypeError):
            pass


def _class_of_typeinfo(mangled: str) -> str:
    """A class's typeinfo name → the class: `N4Yeet4Core9ExceptionE` → `Yeet::Core::Exception`,
    `9Exception` → `Exception`, `St9bad_alloc` → `std::bad_alloc`. "" when it is not
    a plain (possibly nested) class name."""
    s, prefix = mangled, ""
    if s.startswith("N") and s.endswith("E"):
        s = s[1:-1]
    if s.startswith("St"):
        s, prefix = s[2:], "std::"
    parts, i = [], 0
    while i < len(s):
        j = i
        while j < len(s) and s[j].isdigit():
            j += 1
        if j == i:
            return ""
        n = int(s[i:j])
        parts.append(s[j:j + n])
        i = j + n
    return prefix + "::".join(parts) if parts else ""


def _after_arguments(function: str, open_paren: int) -> str:
    """What follows the argument list that opens at function[open_paren]."""
    depth = 0
    for i in range(open_paren, len(function)):
        if function[i] in "(<":
            depth += 1
        elif function[i] in ")>":
            depth -= 1
            if depth == 0:
                return function[i + 1:]
    return "?"


def method_pattern(name: str) -> str:
    """The engine regular expression for the C++ functions that hold a Yeet method's
    body, from the method's Yeet name (`Class::selector`, `+Class::selector`,
    `Class::each:action:`, `Class::init`). The reverse of yeet_frame_name."""
    text = name.strip()
    class_only = text.startswith("+")
    text = text.lstrip("+-").strip()
    cls, sep, selector = text.partition("::")
    if not sep or not re.fullmatch(r"[A-Za-z_][A-Za-z0-9_]*", cls) or not selector:
        raise DebugError(f"`{name.strip()}` is not a method name: write Class::selector, as the backtrace shows it")
    selector = selector.rstrip(":").replace(":", "_")
    if not re.fullmatch(r"[A-Za-z_][A-Za-z0-9_]*", selector):
        raise DebugError(f"`{name.strip()}` is not a method name: write Class::selector, as the backtrace shows it")
    if selector == "init" or (selector.startswith("init") and not class_only):
        # Every initialiser is a C++ constructor, whatever its selector.
        functions = [cls]
        if selector != "init":
            functions += [selector, f"_{selector}_impl"]
    else:
        spellings = [selector, selector + "_", "_yeet_" + selector]       # as written; C++-safe forms
        functions = spellings + [f"_{form}_impl" for form in spellings]   # a homed class's body
    owner = f"{cls}_meta" if class_only else f"{cls}(_meta)?"
    return f"(^|::){owner}::({'|'.join(functions)})(\\(|$)"


class DebugSession:
    """One program under the debugger."""

    def __init__(self, program, args=(), cwd=None, adapter=None, on_output=None, trace=None, terminal=False,
                 source_root=None, source_map=None):
        self.terminal = bool(terminal)    # the program runs on this process's terminal
        self._tty = None
        self._child = None                # the program's process, when this client started it
        self.program = os.path.abspath(program)
        self.args = list(args)
        self.cwd = cwd or os.getcwd()
        # (C06.1) A build's debug info names its sources by a path-independent
        # spelling — `/yeet-project/src/A.yeet`, `/yeet-platform/Testing.yeet` — so
        # the same project builds to the same bytes anywhere. The engine is told
        # where those prefixes are on THIS machine: it then opens the right files,
        # reports frames by their real paths, and binds a breakpoint given by real
        # path. source_root is the project root (default: the nearest yeet.json at
        # or above cwd, else cwd); source_map overrides the whole mapping.
        self.source_root = os.path.abspath(source_root) if source_root else project_root_of(self.cwd)
        self.source_map = [list(pair) for pair in source_map] if source_map is not None else \
            srcpaths.SourcePaths(project_root=self.source_root, platform_dir=_PLATFORM_DIR).source_map()
        self._adapter = adapter or find_adapter()
        self._on_output = on_output or (lambda category, text: None)
        self._trace = trace
        self._dap = None
        self._bps = []                    # every Breakpoint, in creation order
        self._next_bp = 1
        self._dap_ids = {}                # adapter breakpoint id → Breakpoint
        self.state = "idle"               # idle | stopped | running | exited
        self.last_stop = None
        self._pause_requested = False     # a pause was asked for; claim the next stop as it
        self._thread = None               # the thread the last stop was on
        self._main_thread = None
        self.started = False              # the program has run past its entry stop
        self._detoured = False            # the step in flight passed through an exception handler
        self._can_disassemble = True      # until the engine says otherwise
        self._selected = 0                # index, among the Yeet frames, of the frame being inspected
        self._inspect = None              # a frame lookup_in() is reading, instead of the selected one
        self._break_on_throw = False      # stop where a Yeet exception is thrown
        self._glue_places = {}            # address of a glue frame → the Yeet (path, line) it belongs to, or None
        self._in_step = False             # a step is in flight (exceptions stop where they are caught)
        self._filters_stale = False       # break_on_throw changed while the engine could not be told
        self._passing = None              # where the engine last stopped: (thread, depth, function, path, line, pc)
        self._exception_filters_set = False

    # ── lifecycle ───────────────────────────────────────────────────────────
    def start(self):
        """Load the program and stop it at its entry, before any Yeet code runs.
        Breakpoints can then be set and verified; run() lets it go."""
        if not self._adapter:
            raise DebugError("no lldb-dap found — the debugger's engine is LLDB "
                             "(install it: `sudo apt install lldb`, or set YEET_LLDB_DAP to the adapter's path)")
        if not os.path.exists(self.program):
            raise DebugError(f"no such program: {self.program}")
        self.close()
        try:
            stop = self._launch()
        except DapError as e:
            self.close()
            if not self.terminal:
                raise DebugError(f"could not start the program under the debugger: {e}")
            # This engine cannot start the program on our terminal: run it on its own.
            self.terminal = False
            self._on_output("stderr", f"(the program could not be started on this terminal: {e} — "
                                      "its output is relayed instead, and its stdin is not connected)\n")
            try:
                stop = self._launch()
            except DapError as e2:
                self.close()
                raise DebugError(f"could not start the program under the debugger: {e2}")
        if stop.kind == "exited":
            return stop
        stop.kind = "entry"
        self.started = False
        return stop

    def real_path(self, path: str) -> str:
        """`path` as a file on this machine. The engine maps the debug info's
        path-independent prefixes itself wherever it reports a source location
        through its source map (frames, breakpoints) — but not in the text of its
        own commands (`breakpoint list`), and not for every structured field
        (a variable's declaration). Everything the session reads from the engine
        comes through here, so every path it holds is a real one."""
        for prefix, directory in self.source_map or ():
            if path == prefix or path.startswith(prefix.rstrip("/") + "/"):
                rest = path[len(prefix.rstrip("/")):].lstrip("/")
                return os.path.join(directory, *rest.split("/")) if rest else directory
        return path

    def _launch(self) -> Stop:
        """Start the adapter and the program; return the entry stop. Raises DapError."""
        self._dap = DapClient(self._adapter, trace=self._trace, on_reverse=self._reverse_request)
        if self.terminal:
            self._tty = _Terminal(0)
        self._dap.request("initialize", {
            "clientID": "yeet", "clientName": "yeet debug", "adapterID": "lldb-dap",
            "linesStartAt1": True, "columnsStartAt1": True, "pathFormat": "path",
            "supportsRunInTerminalRequest": self.terminal})
        launch = {"program": self.program, "args": self.args, "cwd": self.cwd, "stopOnEntry": True}
        if self.source_map:
            launch["sourceMap"] = self.source_map
        if self.terminal:
            launch["runInTerminal"] = True
        self._dap.request("launch", launch, timeout=60)
        self._wait_event("initialized")
        for path in sorted({bp.path for bp in self._bps}):
            self._sync_breakpoints(path)
        for bp in self._bps:
            bp.hits = 0
        self._glue_places = {}
        self._apply_exception_filters(stepping=False)
        self._dap.request("configurationDone")
        stop = self._wait_stop(interruptible=False)
        if self.terminal and stop.kind != "exited":
            # Ctrl-C goes to the program (it is the terminal's foreground job). It is
            # how the user asks for the prompt back: stop on it, never deliver it.
            self._engine_command("process handle SIGINT --pass false --stop true --notify true")
        return stop

    def _reverse_request(self, command, arguments):
        """DAP runInTerminal: the adapter asks its client to start the program in a
        terminal. The client's terminal is the one this process is on — so start it
        right here, with this process's stdin/stdout/stderr, in a process group of
        its own (the terminal's foreground job while it runs)."""
        if command != "runInTerminal" or not self.terminal:
            raise DapError(f"{command} is not supported by the yeet debugger client")
        argv = list(arguments.get("args") or [])
        if not argv:
            raise DapError("runInTerminal without a command")
        if not os.path.exists(argv[0]):
            argv[0] = self._dap.adapter_path      # the launcher is the adapter itself
        env = dict(os.environ)
        for key, value in (arguments.get("env") or {}).items():
            if value is None:
                env.pop(key, None)
            else:
                env[key] = str(value)
        where = arguments.get("cwd") or self.cwd
        try:
            self._child = subprocess.Popen(argv, cwd=where, env=env, process_group=0)
        except TypeError:                         # Python < 3.11 has no process_group
            self._child = subprocess.Popen(argv, cwd=where, env=env, preexec_fn=os.setpgrp)
        if self._tty is not None:
            self._tty.group = self._child.pid
            try:
                os.setpgid(self._child.pid, self._child.pid)   # both sides set it: no race with give()
            except OSError:
                pass
        return {"processId": self._child.pid}

    def _engine_command(self, text):
        """Run one command of the engine's own (lldb's) command language."""
        return self._engine_output(text) is not None

    def _engine_output(self, text):
        """Run one engine command and return what it printed; None when refused."""
        for expression in (text, "`" + text):
            try:
                return self._dap.request("evaluate", {"expression": expression, "context": "repl"}).get("result") or ""
            except DapError:
                continue
        return None

    def close(self):
        if self._dap is not None:
            self._dap.close()
            self._dap = None
        if self._child is not None:
            try:
                self._child.wait(timeout=3)
            except subprocess.TimeoutExpired:
                self._child.kill()
                self._child.wait()
            self._child = None
        if self._tty is not None:
            self._tty.close()
            self._tty = None
        self._dap_ids = {}
        self.state = "idle"

    # ── breakpoints ─────────────────────────────────────────────────────────
    @property
    def breakpoints(self):
        return list(self._bps)

    def add_breakpoint(self, path, line, method=None) -> Breakpoint:
        """A breakpoint on a line. One line has one breakpoint, however it was asked
        for: by its line (`by_line`), by a method's name (`method`), or both."""
        path = os.path.abspath(path)
        for bp in self._bps:
            if bp.path == path and bp.line == line:
                if method is None:
                    bp.by_line = True
                else:
                    bp.method = bp.method or method
                return bp
        bp = Breakpoint(self._next_bp, path, line)
        bp.method, bp.by_line = method, method is None
        self._next_bp += 1
        self._bps.append(bp)
        if self._live():
            self._sync_breakpoints(path)
        return bp

    def breakpoint(self, number) -> Breakpoint:
        for bp in self._bps:
            if bp.number == number:
                return bp
        raise DebugError(f"no breakpoint {number}")

    def add_method_breakpoints(self, name):
        """Breakpoints at the entry of the method(s) a name means: `Class::selector`
        as the backtrace spells it (`Counter::increment`, `Pipeline::each:action:`),
        `+Class::selector` for a class method only, `Class::init` for every
        initialiser. Returns the breakpoints (several when the name fits several
        methods). The program must be loaded: the methods are found in the binary."""
        self._need_loaded()
        pattern = method_pattern(name)
        out = self._engine_output(f"breakpoint set --func-regex '{pattern}'")
        number = re.search(r"Breakpoint (\d+):", out or "")
        if number is None:
            raise DebugError(f"could not look up `{name}` in the program")
        listing = self._engine_output(f"breakpoint list --verbose {number.group(1)}") or ""
        self._engine_command(f"breakpoint delete {number.group(1)}")
        # The pattern also finds what is *inside* the method (its closures) and the
        # runtime templates instantiated for it; only the method's own function counts.
        own = re.compile(pattern.replace("(^|::)", r"^(?:\w+::)*", 1).replace(r"(\(|$)", r"(?=\()"))
        spots = []
        for m in re.finditer(r"function = (.*)\n\s*location = (.*\.yeet):(\d+)\s*\n", listing):
            function, path, line = m.group(1).strip(), m.group(2), int(m.group(3))
            head = own.match(function)
            if head is None or _after_arguments(function, head.end()) not in ("", " const"):
                continue
            spot = (os.path.abspath(self.real_path(path)), line)
            if spot not in spots:
                spots.append(spot)
        if not spots:
            raise DebugError(f"no method `{name}` in the program — write it as the backtrace does: "
                             "Class::selector (+Class::selector for a class method)")
        return [self.add_breakpoint(path, line, method=name.strip()) for path, line in spots]

    @property
    def break_on_throw(self):
        return self._break_on_throw

    def set_break_on_throw(self, on):
        """Stop whenever a Yeet exception is thrown (caught later or not). An
        exception nothing catches stops the program either way."""
        self._break_on_throw = bool(on)
        if self._live() and self.state == "stopped":
            self._apply_exception_filters(self._in_step)
        else:
            self._filters_stale = True                    # told to the engine before it next resumes

    def remove_breakpoint(self, number) -> Breakpoint:
        for bp in self._bps:
            if bp.number == number:
                self._bps.remove(bp)
                if self._live():
                    self._sync_breakpoints(bp.path)
                return bp
        raise DebugError(f"no breakpoint {number}")

    def clear_breakpoints(self):
        paths = sorted({bp.path for bp in self._bps})
        self._bps = []
        if self._live():
            for path in paths:
                self._sync_breakpoints(path)

    def _sync_breakpoints(self, path):
        """Tell the engine the full set of breakpoints of one file (DAP replaces a
        file's set whole) and record where each one landed."""
        mine = [bp for bp in self._bps if bp.path == path]
        try:
            body = self._dap.request("setBreakpoints", {
                "source": {"name": os.path.basename(path), "path": path},
                "breakpoints": [{"line": bp.line} for bp in mine]})
        except DapError as e:
            raise DebugError(f"could not set breakpoints in {os.path.basename(path)}: {e}")
        self._dap_ids = {k: v for k, v in self._dap_ids.items() if v.path != path}
        for bp, got in zip(mine, body.get("breakpoints") or []):
            bp.verified = bool(got.get("verified"))
            bp.actual_line = got.get("line") if bp.verified else None
            if got.get("id") is not None:
                self._dap_ids[got["id"]] = bp

    # ── running ─────────────────────────────────────────────────────────────
    def run(self) -> Stop:
        """Run from the entry stop (or continue, once started)."""
        return self.cont()

    def run_to_entry(self) -> Stop:
        """Run from the entry stop to the program's first Yeet line: the entry
        method's declaration line ("stop on entry", at Yeet level — the process's
        own entry is before any Yeet code, where there is nothing to show). A
        breakpoint reached first is reported as that breakpoint."""
        self._need_stopped()
        if self.started:
            raise DebugError("the program is already past its entry")
        # The entry method is a class method named `main`: `<Class>_meta::main()`.
        if not self._engine_command('breakpoint set --one-shot true --func-regex "_meta::main\\(\\)$"'):
            return self.cont()
        stop = self.cont()
        if stop.kind == "breakpoint" and not stop.breakpoints:
            stop.kind = "entry"
        return stop

    def cont(self) -> Stop:
        self._need_stopped()
        self.started = True
        stop = self._resume("continue")
        # A step that a breakpoint cut short stays queued in the engine and can
        # complete much later ("step out" finishing as main returns). That is not
        # what `continue` was asked for: keep going.
        for _ in range(_MAX_HOPS):
            if stop.kind != "step":
                break
            stop = self._resume("continue")
        return self._conclude(stop)

    def step_over(self) -> Stop:
        """Run to the next Yeet line in this method (sends are stepped over)."""
        origin = self._need_yeet_position("next")
        if origin is None:
            return self._leave_runtime()
        with self._stepping():
            stop = None
            for _ in range(_MAX_HOPS):
                stop = self._hop("next")
                if stop.kind != "step" or not stop.all_frames:
                    return self._conclude(stop)
                top = stop.all_frames[0]
                if not top.is_yeet:
                    if top.is_glue and stop.depth == origin[0]:
                        continue                      # this method's own scaffolding: the next line is further on
                    stop = self._climb_to_yeet(stop)  # the method returned (its trampoline, the runtime)
                    if stop.kind != "step" or not stop.all_frames or not stop.all_frames[0].is_yeet:
                        return self._conclude(stop)
                    top = stop.all_frames[0]
                if self._at_closure_tail(stop, origin):
                    continue                          # off the closing brace, back to whoever ran the closure
                if self._detoured and (stop.depth, top.path, top.line) == origin:
                    self._detoured = False
                    continue                          # an exception caught below this line: the line is not done
                return self._conclude(stop)
            return self._conclude(stop)

    def _leave_runtime(self) -> Stop:
        """A step asked for where the program is not on a Yeet line: get back to one.
        Where an exception is being thrown that means following it to the handler
        that catches it (there is nothing to return to)."""
        if self.last_stop.kind != "throw":
            return self._conclude(self._climb_to_yeet(self.last_stop))
        with self._stepping():
            stop = self._hop("stepOut")
            if stop.kind == "step":
                stop = self._climb_to_yeet(stop)
            return self._conclude(stop)

    def step_out(self) -> Stop:
        """Run until the current Yeet method returns to its Yeet caller."""
        origin = self._need_yeet_position("finish")
        if origin is None:
            return self._leave_runtime()
        if len(self.last_stop.frames) < 2:
            # No Yeet caller to return to (the entry method, a handler the runtime
            # called): the method simply runs to its end, and the program goes on.
            return self.cont()
        with self._stepping():
            stop = self._hop("stepOut")
            for _ in range(_MAX_HOPS):
                if stop.kind != "step":
                    break
                stop = self._climb_to_yeet(stop)
                if stop.kind != "step" or not self._at_closure_tail(stop):
                    break
                stop = self._hop("stepOut")               # out of a lambda codegen made: to the method itself
            return self._conclude(stop)

    def step_in(self) -> Stop:
        """Run to the next Yeet line, entering a Yeet method the line sends to."""
        origin = self._need_yeet_position("step")
        if origin is None:
            return self._leave_runtime()
        with self._stepping():
            command = "stepIn"
            stop = None
            for _ in range(_MAX_HOPS):
                stop = self._hop(command)
                if stop.kind != "step":
                    return self._conclude(stop)           # a breakpoint, a signal, the end
                top = stop.all_frames[0] if stop.all_frames else None
                if top is None:
                    break
                if top.is_yeet:
                    if self._at_closure_tail(stop, origin):
                        command = "next"                  # the closure's closing brace: leave it
                    elif (stop.depth, top.path, top.line) != origin:
                        return self._conclude(stop)       # a new Yeet line: arrived
                    else:
                        command = "stepIn"                # back on the line we left: go on
                elif top.is_glue:
                    # Generated glue: a trampoline on the way in (the method is one more
                    # step in), a method's own scaffolding, or a trampoline on the way
                    # back out. Forward is the way to the next Yeet line in all three.
                    command = "stepIn"
                else:
                    command = "stepOut"                   # the runtime, a library: not ours to walk
            return self._conclude(self._climb_to_yeet(stop))

    def pause(self):
        """Ask the running program to stop (the Stop arrives from the call that resumed it)."""
        if self._dap is not None and self.state == "running":
            self._pause_requested = True
            self._dap.post("pause", {"threadId": self._thread or self._main_thread or 0})

    # ── inspection ──────────────────────────────────────────────────────────
    @property
    def selected_frame(self):
        """The Yeet frame `locals` and `lookup` read (the innermost, until select_frame)."""
        stop = self.last_stop
        if self.state != "stopped" or stop is None or not stop.frames:
            return None
        return stop.frames[min(self._selected, len(stop.frames) - 1)]

    def select_frame(self, index):
        """Make the Yeet frame number `index` (0 = innermost, as in the backtrace) current."""
        self._need_stopped()
        frames = self.last_stop.frames if self.last_stop else []
        if not frames:
            raise DebugError("no Yeet code on the stack")
        if not 0 <= index < len(frames):
            raise DebugError(f"no frame #{index} — the Yeet stack has #0 to #{len(frames) - 1}")
        self._selected = index
        return frames[index]

    def _need_frame(self):
        self._need_stopped()
        frame = self._inspect or self.selected_frame
        if frame is None:
            raise DebugError("the program is not stopped in Yeet code — set a breakpoint and `run` (or `continue`)")
        return frame

    def locals(self, frame=None, only=None):
        """A Yeet frame's variables (the selected frame's, by default): self,
        parameters and captures, and the locals declared before the line it is on —
        each a debug_values.Variable. `only`: just the variables of these names."""
        self._need_stopped()
        frame = frame or self._need_frame()
        return ValueReader(self._dap, real_path=self.real_path).locals(frame, only)

    def lookup_in(self, frame, expression):
        """lookup(), in a given Yeet frame instead of the selected one."""
        self._inspect = frame
        try:
            return self.lookup(expression)
        finally:
            self._inspect = None

    def thread_list(self):
        """[(thread_id, name)] — every thread of the stopped program."""
        self._need_stopped()
        try:
            return [(t["id"], t.get("name") or "") for t in self._dap.request("threads").get("threads") or []]
        except DapError as e:
            raise DebugError(str(e))

    def stack_of(self, thread_id):
        """The Yeet frames of any thread, innermost first (the thread the program
        stopped on: the very frames of last_stop)."""
        self._need_stopped()
        if self.last_stop is not None and thread_id == self.last_stop.thread_id:
            return self.last_stop.frames
        try:
            frames, depth = self._stack(thread_id)
        except DapError as e:
            raise DebugError(str(e))
        view = Stop("pause", thread_id=thread_id, frames=frames, depth=depth)
        self._place_glue_frames(view)
        return view.frames

    def focus_thread(self, thread_id):
        """Make another thread the one that steps act on and frames are numbered in
        (a front end that shows every lane's stack lets the user step any of them)."""
        self._need_stopped()
        if thread_id is None or thread_id == self._thread:
            return
        try:
            frames, depth = self._stack(thread_id)
        except DapError as e:
            raise DebugError(str(e))
        view = Stop("pause", thread_id=thread_id, frames=frames, depth=depth)
        self._place_glue_frames(view)
        self._thread = thread_id
        self._selected = 0
        self.last_stop = view

    _SEND = re.compile(r"^\[\s*(.+?)\s+(get|at):\s*(.+?)\s*\]$")
    # `[xs count]` — a collection's size, read from memory like an element (L2, :
    # `count` is a method, so it is sent; `xs.count` is refused as the compiler refuses it)
    _COUNT = re.compile(r"^\[\s*(.+?)\s+count\s*\]$")
    _NAME = re.compile(r"[A-Za-z_][A-Za-z0-9_]*")

    def lookup(self, expression):
        """The value an expression names, read from memory — never by running the
        program. What can be named: a variable (`count`, `self`), one element of a
        collection (`[xs get:0]` / `[xs at:0]`, `[ages get:"ada"]`), the size of an
        Array, a Map or a Set (`[xs count]`), and from any of them a property path
        (`p.label`, `[pack get:0].name`). A method has no dot form here either:
        `xs.count` is refused with the send as the hint, as the compiler refuses it."""
        self._need_frame()
        text = expression.strip()
        if not text:
            raise DebugError("print what? a variable, a property path (p.label), or an element ([xs get:0])")
        current, rest = self._primary(text)
        walked = text[:len(text) - len(rest)]
        while rest:
            m = self._NAME.match(rest, 1) if rest[0] == "." else None
            if m is None:
                raise DebugError(f"`{text}` is not something the debugger can read: a variable, "
                                 "a property path (p.label), or an element ([xs get:0])")
            part, rest = m.group(0), rest[m.end():]
            if part == "count" and current.kind in ("array", "map", "set"):
                raise DebugError(f"`count` is a method of {_article(current.type)}, not a property: "
                                 f"a method is sent — [{walked} count]")
            elif current.kind == "null":
                raise DebugError(f"`{walked}` is null")
            elif current.kind != "object":
                raise DebugError(f"`{walked}` is {_article(current.type)}, it has no property `{part}`")
            else:
                nxt = current.child(part)
                if nxt is None:
                    have = ", ".join(c.name for c in current.children()) or "none"
                    raise DebugError(f"{current.type} has no property `{part}` (it has: {have})")
                current = nxt
            walked += "." + part
        current.name = text
        return current

    def _primary(self, text):
        """The first term of a lookup: a variable, or one bracketed element read.
        Returns (Variable, the text after it)."""
        if text.startswith("["):
            depth, end, in_string = 0, -1, False
            for i, ch in enumerate(text):
                if ch == '"' and (i == 0 or text[i - 1] != "\\"):
                    in_string = not in_string
                elif not in_string and ch == "[":
                    depth += 1
                elif not in_string and ch == "]":
                    depth -= 1
                    if depth == 0:
                        end = i
                        break
            count = self._COUNT.match(text[:end + 1]) if end > 0 else None
            if count is not None:
                holder = self.lookup(count.group(1))
                if holder.kind == "null":
                    raise DebugError(f"`{count.group(1)}` is null")
                if holder.kind not in ("array", "map", "set"):
                    raise DebugError(f"`{count.group(1)}` is {_article(holder.type)}, not an Array, a Map or a Set")
                holder.children()
                return (Variable(None, text[:end + 1], "Int", "int",
                                 str(holder.count if holder.count is not None else 0)), text[end + 1:])
            send = self._SEND.match(text[:end + 1]) if end > 0 else None
            if send is None:
                raise DebugError("the debugger reads values, it does not send messages: only "
                                 "`[array get:N]`, `[array at:N]`, `[map get:KEY]` and `[xs count]` are understood")
            holder = self.lookup(send.group(1))
            holder.name = send.group(1)
            return self._element(holder, send.group(3), text[:end + 1]), text[end + 1:]
        m = self._NAME.match(text)
        if m is None:
            raise DebugError(f"`{text}` is not something the debugger can read: a variable, "
                             "a property path (p.label), or an element ([xs get:0])")
        name = m.group(0)
        found = next((v for v in self.locals(only={name}) if v.name == name), None)
        if found is None:
            scope = self.locals()                         # everything, to say what there is
            me = next((v for v in scope if v.name == "self"), None)
            hint = f" — did you mean self.{name}?" if me is not None and me.child(name) is not None else ""
            known = ", ".join(v.name for v in scope) or "none"
            where = (self._inspect or self.selected_frame).name
            raise DebugError(f"no variable `{name}` in {where}{hint} (it has: {known})")
        return found, text[m.end():]

    def _element(self, holder, key_text, whole):
        if holder.kind == "array":
            try:
                index = int(key_text)
            except ValueError:
                raise DebugError(f"an Array is indexed by an Int: `{key_text}` is not one")
            found = holder.element(index) if index >= 0 else None
            if found is None:
                holder.children()
                total = holder.count if holder.count is not None else 0
                raise DebugError(f"index {index} is out of bounds: `{holder.name}` has {total} element(s)")
        elif holder.kind == "map":
            want = key_text
            if len(want) >= 2 and want[0] == '"' and want[-1] == '"':
                want = quote_key(want[1:-1])
            found = next((c for c in holder.children() if c.name == want), None)
            if found is None:
                keys = ", ".join(c.name for c in holder.children()[:12]) or "none"
                raise DebugError(f"`{holder.name}` has no key {key_text} (keys: {keys})")
        elif holder.kind == "null":
            raise DebugError(f"`{holder.name}` is null")
        else:
            raise DebugError(f"`{holder.name}` is {_article(holder.type)}, not an Array or a Map")
        found.name = whole
        return found

    def threads(self):
        """[(thread_id, name, innermost Yeet Frame or None, is_current)] while stopped."""
        self._need_stopped()
        out = []
        try:
            for t in self._dap.request("threads").get("threads") or []:
                frames = self._frames(t["id"])
                yeet = next((f for f in frames if f.is_yeet), None)
                out.append((t["id"], t.get("name") or "", yeet, t["id"] == self._thread))
        except DapError as e:
            raise DebugError(str(e))
        return out

    # ── internals ───────────────────────────────────────────────────────────
    def _live(self):
        return self._dap is not None and self.state in ("stopped", "running")

    def _need_loaded(self):
        if self._dap is None or self.state in ("idle", "exited"):
            raise DebugError("the program is not loaded — `run` starts it")

    def _need_stopped(self):
        if self._dap is None or self.state == "idle":
            raise DebugError("the program is not loaded")
        if self.state == "exited":
            raise DebugError("the program has exited — `run` starts it again")
        if self.state != "stopped":
            raise DebugError("the program is running")

    def _need_yeet_position(self, verb):
        """(depth, path, line) of the innermost frame when it is a Yeet frame; None
        when the program is stopped below Yeet code (the step then just surfaces to
        the nearest Yeet frame). Refuses when no Yeet code is on the stack at all."""
        self._need_stopped()
        stop = self.last_stop
        if stop is None or not stop.frames:
            raise DebugError(f"`{verb}` needs the program to be stopped in Yeet code — "
                             "set a breakpoint and `run` (or `continue`)")
        self.started = True
        top = stop.all_frames[0]
        if not top.is_yeet:
            return None
        return (stop.depth, top.path, top.line)

    @staticmethod
    def _at_closure_tail(stop: Stop, origin=None) -> bool:
        """A stop in a lambda, at the very line of the Yeet frame beneath it. That
        is not a Yeet line of a closure body. It is either a closure's closing
        brace — which shares its C++ line with the end of the send that carries the
        closure (`});`) and so is attributed to the send's line — or a lambda
        codegen wrapped around part of the statement (a cross-lane call, a `.?`).
        A step goes on past it. The cost: a step does not stop inside a closure
        written on the same line as its send (`do:{ [me done:r]; }`); a breakpoint
        on that line still does."""
        if len(stop.frames) < 2:
            return False
        top, outer = stop.frames[0], stop.frames[1]
        return (top is stop.all_frames[0] and top.name.startswith("closure")
                and (top.path, top.line) == (outer.path, outer.line))

    def _climb_to_yeet(self, stop: Stop) -> Stop:
        """Surface from a stop outside Yeet code (a method returned into its
        trampoline or into the generated main; the program was paused inside the
        runtime): step out until a Yeet frame is innermost. With no Yeet frame left
        on the stack the program just runs on. Anything other than a completed step
        on the way — a breakpoint, a signal, the end — is reported as it is."""
        for _ in range(_MAX_HOPS):
            if stop.kind == "exited" or not stop.all_frames or stop.all_frames[0].is_yeet:
                return stop
            if not stop.frames:
                # Running on is not a step any more: an exception caught somewhere
                # later is not this step's business.
                self._catch_stops(False)
                return self._resume("continue")
            stop = self._hop("stepOut")
            if stop.kind != "step":
                return stop
        return stop

    def _stepping(self):
        """The span of one Yeet-level step. A step that crosses a `throw` would run
        free: the engine waits at the stepped-over call's return address, and the
        unwind never passes it. So while a step is in flight the engine also stops
        where an exception is caught (_hop turns that into "arrived in the catching
        frame"); outside a step it does not, so `continue` runs at full speed."""
        session = self

        class _Span:
            def __enter__(self_inner):
                session._detoured = False
                session._catch_stops(True)

            def __exit__(self_inner, *exc):
                session._catch_stops(False)
                return False
        return _Span()

    def _catch_stops(self, on):
        if self._dap is None or self.state == "exited":
            return
        self._apply_exception_filters(stepping=on)

    def _apply_exception_filters(self, stepping):
        """Tell the engine where exceptions stop the program: where one is thrown,
        when the user asked for that; where one is caught, while a step is in flight."""
        self._in_step, self._filters_stale = bool(stepping), False
        filters = (["cpp_throw"] if self._break_on_throw else []) + (["cpp_catch"] if stepping else [])
        if not filters and not self._exception_filters_set:
            return                                        # nothing was ever set: nothing to clear
        try:
            self._dap.request("setExceptionBreakpoints", {"filters": filters})
            self._exception_filters_set = bool(filters)
        except DapError:
            pass                                          # an engine without the filters: the rest still works

    def _hop(self, command) -> Stop:
        """One engine step. A stop where an exception is being caught is not the
        step's end: finish entering the handler, so the result is a stop in the
        frame that catches — from which the step goes on like from any other."""
        stop = self._resume(command)
        for _ in range(_MAX_HOPS):
            top = stop.all_frames[0] if stop.all_frames else None
            if not (stop.kind == "signal" and top is not None
                    and (stop.description == "C++ Catch" or top.raw_name.startswith("__cxa_begin_catch"))):
                break
            self._detoured = True
            stop = self._resume("stepOut")
        return stop

    def _conclude(self, stop: Stop) -> Stop:
        """A stop that is reported (not a hop on the way to one)."""
        self._selected = 0
        self._place_glue_frames(stop)
        self.last_stop = stop
        return stop

    def _place_glue_frames(self, stop: Stop):
        """Give a Yeet method's frame its Yeet line when the compiler filed the code
        it is in under the method's closing brace.

        g++ attributes the code that builds a braced initializer list — the pieces
        of a `$"…{[obj send]}…"` interpolation, an array literal's elements — to the
        END of the enclosing function, not to the statement. A send made from there
        leaves a frame whose line is the function's `}`: generated glue, so the
        method would be missing from the backtrace. The statement's own line is on
        the code that consumes the list, which follows: read forward from the
        frame's address to the first Yeet line before the function returns. A
        trampoline has no Yeet line before its `ret`, and stays glue."""
        if self._dap is None or not self._can_disassemble:
            return
        for frame in stop.all_frames[:64]:
            if frame.is_yeet or not frame.is_glue or not frame.pc:
                continue
            if frame.pc not in self._glue_places:         # the code does not move: ask once per address
                try:
                    body = self._dap.request("disassemble", {
                        "memoryReference": frame.pc, "instructionCount": 160, "resolveSymbols": False})
                except DapError:
                    self._can_disassemble = False
                    return
                place = None
                for ins in body.get("instructions") or []:
                    location = ins.get("location") or {}
                    path = self.real_path(location.get("path") or "")
                    if path.endswith(".yeet") and ins.get("line"):
                        place = (path, ins["line"])
                        break
                    if (ins.get("instruction") or "").lstrip().startswith("ret"):
                        break
                self._glue_places[frame.pc] = place
            place = self._glue_places[frame.pc]
            if place is not None:
                frame.path, frame.line, frame.is_yeet = place[0], place[1], True
                frame.name = yeet_frame_name(frame.raw_name)

    def _resume(self, command) -> Stop:
        if self._thread is None:
            raise DebugError("the program is not stopped")
        if self._tty is not None:
            self._tty.give()                              # the terminal is the program's while it runs
        before = self._passing
        if self._filters_stale:
            self._apply_exception_filters(self._in_step)
        try:
            self._dap.request(command, {"threadId": self._thread})
        except DapError as e:
            if self._tty is not None:
                self._tty.take()
            raise DebugError(f"the engine refused `{command}`: {e}")
        self.state = "running"
        stop = self._wait_stop()
        # Decided here, for every way of resuming: a breakpoint whose condition does
        # not hold (or that only logs), and a throw outside Yeet code, are not stops.
        # `continue` is right even in the middle of a step: the engine keeps the
        # interrupted step and completes it.
        for _ in range(100000):
            if stop.kind == "breakpoint" and self._same_pass(before, self._passing):
                pass
            elif stop.kind == "breakpoint" and not self._breakpoint_stops(stop):
                pass
            elif stop.kind == "throw" and not stop.frames:
                pass
            else:
                break
            if self._tty is not None:
                self._tty.give()
            try:
                self._dap.request("continue", {"threadId": self._thread})
            except DapError as e:
                raise DebugError(f"the engine refused `continue`: {e}")
            before = self._passing
            self.state = "running"
            stop = self._wait_stop()
        return stop

    @staticmethod
    def _same_pass(before, now) -> bool:
        """Whether a breakpoint stop is the line the program was already stopped on,
        further along. One line can be several stretches of code (a method's header
        line is its frame set-up and its parameters; a `for` line is start, test and
        advance), and the engine stops at each: one pass over the line is one stop."""
        return (before is not None and now is not None and before[:5] == now[:5]
                and int(now[5], 16) > int(before[5], 16))

    def _breakpoint_stops(self, stop: Stop) -> bool:
        """Whether a breakpoint hit is a stop: count the hit, then ask each
        breakpoint's hit count and condition; a log point prints and never stops.
        A condition that cannot be decided stops, saying why — a breakpoint that
        silently never fires is worse than one that fires too often."""
        hit = [bp for bp in self._bps if bp.number in stop.breakpoints]
        if not hit:
            return True                                   # not one of ours (an engine breakpoint)
        frame = stop.frame

        def read(expression):
            if frame is None:
                raise DebugError("the program is not in Yeet code here")
            return self.lookup_in(frame, expression)

        stops = False
        for bp in hit:
            bp.hits += 1
            if bp._hit_spec is not None and not debug_conditions.hit_passes(bp._hit_spec, bp.hits):
                continue
            if bp._condition_tree is not None:
                try:
                    if not debug_conditions.evaluate(bp._condition_tree, read):
                        continue
                except (ConditionError, DebugError) as e:
                    stop.note = f"breakpoint {bp.number}'s condition `{bp.condition}` could not be decided: {e}"
                    stops = True
                    continue
            if bp.log is not None:
                self._on_output("console", debug_conditions.render_log(bp.log, read) + "\n")
                continue
            stops = True
        return stops

    def _describe_throw(self, frame_id):
        """`ExceptionClass: message` for a stop inside __cxa_throw(object, typeinfo, …).
        The class is the typeinfo's name; the message is Yeet::Core::Exception's
        (every Yeet exception is one; a foreign C++ exception has no message here)."""
        def text(expression):
            try:
                return self._dap.request("evaluate", {"expression": expression, "frameId": frame_id,
                                                      "context": "watch"}).get("result") or ""
            except DapError:
                return ""
        mangled = re.search(r'"([^"]*)"', text("*(const char **)($arg2 + sizeof(void *))"))
        name = _class_of_typeinfo(mangled.group(1)) if mangled else ""
        if not name or name.startswith("std::") or name.startswith("__"):
            return name or "a C++ exception"
        message = re.search(r'"((?:[^"\\]|\\.)*)"', text("((Yeet::Core::Exception *)$arg1)->message"))
        short = name.split("::")[-1]
        return f"{short}: {message.group(1)}" if message and message.group(1) else short

    def _wait_event(self, name):
        while True:
            event = self._dap.next_event(timeout=60)
            if event.get("event") == name:
                return event
            self._absorb(event)

    def _absorb(self, event):
        """Events that are not a stop: program output, the process's identity."""
        kind = event.get("event")
        body = event.get("body") or {}
        if kind == "output":
            if body.get("category") in ("stdout", "stderr"):
                # The program writes to the engine's pseudo-terminal, which turns
                # every "\n" into "\r\n": give back what the program wrote.
                text = (body.get("output") or "").replace("\r\n", "\n")
                if body["category"] == "stderr" and _ENGINE_NOISE.search(text):
                    text = "".join(ln for ln in text.splitlines(True) if not _ENGINE_NOISE.match(ln))
                    if not text.strip():
                        return
                self._on_output(body["category"], text)
        elif kind == "process":
            self._main_thread = body.get("systemProcessId")

    def _wait_stop(self, interruptible=True) -> Stop:
        """Block until the program stops or ends. A KeyboardInterrupt while waiting
        becomes a pause request, and the wait goes on for the stop it produces."""
        try:
            stop = self._wait_stop_event(interruptible)
        except BaseException:
            if self._tty is not None:
                self._tty.take()
            raise
        if self._tty is not None:
            if stop.kind == "exited":
                self._tty.forget_program()
            else:
                self._tty.take()                          # stopped: the terminal is the front end's
        return stop

    def _wait_stop_event(self, interruptible) -> Stop:
        exit_code = None
        while True:
            try:
                event = self._dap.next_event()
            except KeyboardInterrupt:
                if not interruptible:
                    raise
                self.pause()
                continue
            except DapError:
                self.state = "exited"
                return self._conclude(Stop("exited", "the debug adapter went away", exit_code=exit_code))
            kind = event.get("event")
            body = event.get("body") or {}
            if kind == "stopped":
                self.state = "stopped"
                self._thread = body.get("threadId") or self._thread or self._main_thread
                reason = body.get("reason") or ""
                description = body.get("description") or ""
                hit = [self._dap_ids[i].number for i in body.get("hitBreakpointIds") or [] if i in self._dap_ids]
                # Read the stack before classifying: recovering a breakpoint hit with no
                # attached id (below) needs the frame it stopped on, and the throw
                # description is read from the top frame too.
                try:
                    frames, depth = self._stack(self._thread)
                except DapError:
                    frames, depth = [], 0
                if description == "C++ Throw":
                    stop_kind = "throw"
                elif description == "signal SIGSTOP" or (self.terminal and description == "signal SIGINT"):
                    stop_kind = "pause"                   # the engine's own interruption; Ctrl-C at the terminal
                elif reason == "exception" or description.startswith("signal"):
                    stop_kind = "signal"
                elif reason in ("breakpoint", "step", "pause", "entry"):
                    stop_kind = reason
                else:
                    stop_kind = "pause"
                # A breakpoint set on an already-running process can reach us, under load,
                # with no breakpoint id attached: either as a bare SIGTRAP (lldb-dap's first
                # `stopped` event, before it resolves the trap — misread as a signal) or as
                # reason "breakpoint" with an empty hit. In both the program is stopped
                # exactly on the breakpoint line; recover the id from that frame so the editor
                # sees the breakpoint hit with its id, as the resolved path reports it.
                if not hit and stop_kind in ("signal", "breakpoint"):
                    recovered = self._breakpoint_hit_from_frame(stop_kind, description, body, frames)
                    if recovered:
                        stop_kind, hit = "breakpoint", recovered
                # A pause we asked for comes back under different guises by host: "signal
                # SIGSTOP" (classified "pause" above), reason "pause", or — where the inferior
                # has no controlling terminal — a bare SIGTRAP that lldb-dap labels reason
                # "step" or a generic signal. Claim the first stop after a pause request as the
                # pause, so cont()'s leftover-step loop cannot mistake it for a step and resume
                # past it. A breakpoint, a throw, or a genuine fatal signal is left as it is —
                # the pause must not hide a crash, and a coincident breakpoint still reports its
                # hit.
                if self._pause_requested:
                    self._pause_requested = False
                    _FATAL = ("SIGSEGV", "SIGABRT", "SIGILL", "SIGBUS", "SIGFPE")
                    fatal = stop_kind == "signal" and any(
                        s in description or s in (body.get("text") or "") for s in _FATAL)
                    if stop_kind not in ("breakpoint", "throw") and not fatal:
                        stop_kind = "pause"
                if stop_kind == "throw" and frames and any(f.is_yeet for f in frames):
                    description = self._describe_throw(frames[0].id)
                top = frames[0] if frames else None
                self._passing = ((self._thread, depth, top.raw_name, top.path, top.line, top.pc)
                                 if top is not None and top.pc else None)
                return self._conclude(Stop(stop_kind, description, self._thread, frames, breakpoints=hit,
                                           depth=depth))
            if kind == "exited":
                exit_code = body.get("exitCode")
                self.state = "exited"
                self._pause_requested = False
                return self._conclude(Stop("exited", exit_code=exit_code))
            if kind == "terminated":
                self.state = "exited"
                self._pause_requested = False
                return self._conclude(Stop("exited", exit_code=exit_code))
            self._absorb(event)

    def _breakpoint_hit_from_frame(self, stop_kind, description, body, frames):
        """Recover the breakpoint a stop is sitting on when the engine attached no
        breakpoint id. A breakpoint set on an already-running process can surface,
        under load, before lldb-dap resolves the trap: either as a bare `SIGTRAP`
        (reason "exception", misread as a signal) or as reason "breakpoint" with an
        empty hit — in both the program is stopped exactly on the breakpoint line, the
        id merely missing. When the stop's top Yeet frame sits on a verified
        breakpoint, return `[bp.number]` — the same number the resolved path reports —
        so the hit flows through `_report` identically.

        For a `"breakpoint"` stop the engine has already named it a breakpoint, so the
        id is simply recovered. For a `"signal"` stop this is done ONLY for a bare
        SIGTRAP: every other signal (SIGSEGV, SIGABRT, SIGILL, …) and any SIGTRAP away
        from a breakpoint line is left a signal, so a genuine fault is never hidden.
        Returns [] (no change) when it must not or cannot reclassify — including when
        the stack can't be read, so a breakpoint is never guessed with no frame."""
        if stop_kind == "signal":
            if description != "signal SIGTRAP" and "SIGTRAP" not in (body.get("text") or ""):
                return []
        elif stop_kind != "breakpoint":
            return []
        top = next((f for f in frames if f.is_yeet), None)
        if top is None:                                   # no Yeet frame to match — don't guess a hit
            return []
        for bp in self.breakpoints:
            if (bp.verified and os.path.normpath(bp.path) == os.path.normpath(top.path)
                    and top.line in (bp.actual_line, bp.line)):
                return [bp.number]
        return []

    def _stack(self, thread_id):
        """(frames innermost first, capped at _STACK_LIMIT; the stack's full depth)."""
        body = self._dap.request("stackTrace", {"threadId": thread_id, "startFrame": 0, "levels": _STACK_LIMIT})
        frames = [Frame(raw) for raw in body.get("stackFrames") or []]
        for frame in frames:
            frame.path = self.real_path(frame.path)
        return frames, max(body.get("totalFrames") or 0, len(frames))

    def _frames(self, thread_id):
        return self._stack(thread_id)[0]
