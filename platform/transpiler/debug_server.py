"""debug_server.py — `yeet debug --dap`: the Yeet debugger as a DAP server (debugger D5).

Design: docs/yeet_debugger_design.md §4 (the public API), §4.2.

An editor starts this process as its debug adapter and speaks the Debug Adapter
Protocol to it over stdin/stdout. Behind it is the same Yeet-level session the
terminal front end uses (debug_session.py), so an editor gets the same debugger:
breakpoints by `.yeet` file and line, a call stack of Yeet frames with Yeet names,
steps that never stop in generated glue or the runtime and that follow an
exception into its handler, and variables as Yeet values.

    editor  ⇄ DAP ⇄  this server  →  DebugSession  ⇄ DAP ⇄  lldb-dap  →  the program

What an editor's launch configuration gives (`launch` request arguments):
    program      a .yeet file to build and debug, or an already-built binary
    target       (instead of program) a target name from yeet.json; omitted with
                 no program = the project's default target
    cwd          the directory to build and run in (the project directory)
    args         the program's arguments
    stopOnEntry  stop before the program's first Yeet line
    build        false = debug `program` as the binary it is, without building

Two threads: the main one reads the editor's requests and answers them; a worker
runs whatever resumes the program (the session's calls block until the program
stops) and reports the stop as an event. While the program runs the editor can
still pause it, change breakpoints, and disconnect.

Nothing but DAP may be written to stdout: the program runs on the engine's
pseudo-terminal and its output is relayed as `output` events, as is the build's.
"""

import os
import queue
import re
import shutil
import subprocess
import sys
import tempfile
import threading

from transpiler.debug_dap import read_message, write_message
from transpiler.debug_session import DebugError, DebugSession, project_root_of

_ANSI = re.compile(r"\x1b\[[0-9;?]*[A-Za-z]")
_CHILD_PAGE = 200


class DebugServer:
    def __init__(self, reader=None, writer=None, yeetc_path=None, trace=None):
        self._in = reader or sys.stdin.buffer
        self._out = writer or sys.stdout.buffer
        self._yeetc = yeetc_path or os.path.join(os.path.dirname(os.path.abspath(__file__)), "yeetc.py")
        self._trace = trace
        self._write_lock = threading.Lock()
        self._seq = 0
        self.session = None
        self._work = queue.Queue()             # resuming calls for the worker; None ends it
        self._worker = threading.Thread(target=self._work_loop, daemon=True)
        self._handles = {}                     # variablesReference → ("frame", Frame) | ("var", Variable)
        self._next_handle = 1
        self._frames = {}                      # DAP frame id → (Frame, thread id), for the current stop
        self._threads = [(1, "main")]          # the last thread list seen while stopped
        self._tmp = None                       # where a build made for this session goes
        self._stop_on_entry = False
        self._configured = False
        self._done = False

    # ── the wire ────────────────────────────────────────────────────────────
    def _send(self, message):
        with self._write_lock:
            self._seq += 1
            message["seq"] = self._seq
            if self._trace:
                self._trace("->", message)
            try:
                write_message(self._out, message)
            except (OSError, ValueError):
                self._done = True

    def _event(self, name, body=None):
        message = {"type": "event", "event": name}
        if body is not None:
            message["body"] = body
        self._send(message)

    def _respond(self, request, body=None, error=None):
        message = {"type": "response", "request_seq": request.get("seq"), "command": request.get("command"),
                   "success": error is None}
        if error is not None:
            message["message"] = error
            message["body"] = {"error": {"id": 1, "format": error, "showUser": True}}
        elif body is not None:
            message["body"] = body
        self._send(message)

    def _console(self, text, category="console"):
        if text:
            self._event("output", {"category": category, "output": text})

    # ── the loop ────────────────────────────────────────────────────────────
    def serve(self) -> int:
        self._worker.start()
        try:
            while not self._done:
                request = read_message(self._in)
                if request is None:
                    break
                if self._trace:
                    self._trace("<-", request)
                if request.get("type") != "request":
                    continue
                handler = getattr(self, "_on_" + str(request.get("command")), None)
                if handler is None:
                    self._respond(request, error=f"the yeet debugger does not support `{request.get('command')}`")
                    continue
                try:
                    handler(request, request.get("arguments") or {})
                except DebugError as e:
                    self._respond(request, error=str(e))
                except Exception as e:                      # a bug here must not kill the session
                    self._respond(request, error=f"internal error in the yeet debugger: {type(e).__name__}: {e}")
        finally:
            self._shutdown()
        return 0

    def _shutdown(self):
        self._done = True
        self._work.put(None)
        if self.session is not None:
            try:
                self.session.pause()            # unblock a worker waiting on a running program
            except Exception:
                pass
            self.session.close()
        if self._tmp:
            shutil.rmtree(self._tmp, ignore_errors=True)
            self._tmp = None

    # ── the worker: everything that resumes the program ─────────────────────
    def _work_loop(self):
        while True:
            job = self._work.get()
            if job is None:
                return
            try:
                stop = job()
            except DebugError as e:
                self._console(f"{e}\n", "stderr")
                stop = self.session.last_stop if self.session is not None else None
                if stop is None:
                    continue
            except Exception as e:
                self._console(f"internal error in the yeet debugger: {type(e).__name__}: {e}\n", "stderr")
                continue
            if self._done:
                return
            self._report(stop)

    def _report(self, stop):
        """Tell the editor where the program is now."""
        self._handles.clear()
        self._frames.clear()
        if stop.kind == "exited":
            self._event("exited", {"exitCode": stop.exit_code if stop.exit_code is not None else 0})
            self._event("terminated")
            return
        try:
            self._threads = self.session.thread_list() or self._threads
        except DebugError:
            pass
        reason = {"breakpoint": "breakpoint", "step": "step", "pause": "pause", "entry": "entry",
                  "signal": "exception", "throw": "exception"}.get(stop.kind, "pause")
        body = {"reason": reason, "threadId": stop.thread_id or self._threads[0][0], "allThreadsStopped": True}
        if stop.kind == "signal":
            body["description"] = "Paused on " + (stop.description or "a signal")
            body["text"] = stop.description or "signal"
        if stop.kind == "throw":
            body["description"] = "Paused on a thrown exception"
            body["text"] = stop.description or "exception"
        if stop.note:
            self._event("output", {"category": "console", "output": stop.note + "\n"})
        if stop.breakpoints:
            body["hitBreakpointIds"] = list(stop.breakpoints)
        self._event("stopped", body)

    def _resume(self, request, job, thread_id=None):
        """Answer a resuming request now; the worker reports the stop it runs to."""
        session = self._need_session()
        if session.state != "stopped":
            raise DebugError("the program is not stopped")
        if thread_id is not None:
            session.focus_thread(thread_id)
        self._handles.clear()
        self._frames.clear()
        self._respond(request, {"allThreadsContinued": True} if request.get("command") == "continue" else None)
        self._work.put(job)

    def _need_session(self):
        if self.session is None:
            raise DebugError("no program is loaded (the editor has not sent `launch`)")
        return self.session

    def _need_stopped(self):
        session = self._need_session()
        if session.state != "stopped":
            raise DebugError("the program is running" if session.state == "running" else "the program has ended")
        return session

    # ── requests: session set-up ────────────────────────────────────────────
    def _on_initialize(self, request, args):
        self._respond(request, {
            "supportsConfigurationDoneRequest": True,
            "supportsEvaluateForHovers": True,
            "supportTerminateDebuggee": True,
            "supportsTerminateRequest": True,
            "supportsConditionalBreakpoints": True,
            "supportsHitConditionalBreakpoints": True,
            "supportsLogPoints": True,
            "supportsFunctionBreakpoints": True,
            "supportsSetVariable": False,
            "supportsStepBack": False,
            "supportsRestartRequest": False,
            "supportsExceptionInfoRequest": True,
            "exceptionBreakpointFilters": [{
                "filter": "thrown", "label": "Thrown exceptions", "default": False,
                "description": "Stop where a Yeet exception is thrown, whether or not it is caught later"}],
        })

    def _on_launch(self, request, args):
        cwd = os.path.abspath(args.get("cwd") or os.getcwd())
        program = args.get("program")
        if program and not os.path.isabs(program):
            program = os.path.join(cwd, program)
        build = args.get("build", True)
        if program and not program.endswith(".yeet") and "build" not in args:
            build = False                      # a binary was named: debug it as it is
        if build:
            binary = self._build(program, args.get("target"), cwd)
            if binary is None:
                self._respond(request, error="the build failed — see the debug console")
                self._event("terminated")
                return
        else:
            binary = program
            if not binary or not os.path.isfile(binary):
                raise DebugError(f"no such program: {binary or '(none given)'}")
        self._stop_on_entry = bool(args.get("stopOnEntry"))
        # (C06.1) the binary names its sources relative to the project root: tell the
        # session where that is here — `sourceRoot` if the client says, else the
        # project of the .yeet file that was built, else the one cwd is in.
        source_root = args.get("sourceRoot")
        if source_root and not os.path.isabs(source_root):
            source_root = os.path.join(cwd, source_root)
        if not source_root:
            source_root = project_root_of(program if (program and program.endswith(".yeet")
                                                      and os.path.exists(program)) else cwd)
        self.session = DebugSession(binary, args=[str(a) for a in args.get("args") or []], cwd=cwd,
                                    on_output=lambda category, text: self._console(text, category),
                                    source_root=source_root)
        stop = self.session.start()
        if stop.kind == "exited":
            self._respond(request)
            self._report(stop)
            return
        self._respond(request)
        self._event("initialized")             # ready for breakpoints, then configurationDone

    def _on_attach(self, request, args):
        raise DebugError("the yeet debugger launches the program it debugs; attaching to a running one is not supported yet")

    def _build(self, program, target, cwd):
        """Build what is to be debugged, relaying the build's output to the debug
        console. Returns the binary's path, or None when the build failed."""
        self._tmp = tempfile.mkdtemp(prefix="yeet_debug_")
        name = os.path.splitext(os.path.basename(program))[0] if program else (target or "program")
        binary = os.path.join(self._tmp, name)
        command = [sys.executable, "-u", self._yeetc, "build"]
        if program:
            command.append(program)
        elif target:
            command.append(target)
        command += ["-o", binary]
        self._console(f"yeet build {' '.join(command[4:-2])}\n".replace("  ", " "))
        try:
            proc = subprocess.run(command, cwd=cwd, stdin=subprocess.DEVNULL, stdout=subprocess.PIPE,
                                  stderr=subprocess.STDOUT)
        except OSError as e:
            self._console(f"could not run the build: {e}\n", "stderr")
            return None
        text = _ANSI.sub("", proc.stdout.decode("utf-8", "replace"))
        # The build draws a spinner by rewriting one line; keep what each line ended as.
        lines = [line.split("\r")[-1].rstrip() for line in text.split("\n")]
        self._console("\n".join(line for line in lines if line.strip()) + "\n",
                      "console" if proc.returncode == 0 else "stderr")
        if proc.returncode != 0 or not os.path.isfile(binary):
            return None
        return binary

    def _on_configurationDone(self, request, args):
        session = self._need_session()
        self._respond(request)
        if self._configured or session.state != "stopped":
            return
        self._configured = True
        # stopOnEntry, at Yeet level: the program's first Yeet line, not the process's
        # own entry (which is before any Yeet code, where there is nothing to show).
        self._work.put(session.run_to_entry if self._stop_on_entry else session.run)

    def _on_disconnect(self, request, args):
        self._respond(request)
        self._done = True

    _on_terminate = _on_disconnect

    # ── requests: breakpoints ───────────────────────────────────────────────
    def _on_setBreakpoints(self, request, args):
        session = self._need_session()
        path = (args.get("source") or {}).get("path")
        if not path:
            raise DebugError("a breakpoint needs a source file path")
        path = os.path.abspath(path)
        wanted = args.get("breakpoints")
        if wanted is None:
            wanted = [{"line": line} for line in args.get("lines") or []]
        lines = [int(b.get("line") or 0) for b in wanted]
        for bp in [b for b in session.breakpoints if b.path == path and b.by_line and b.line not in lines]:
            if bp.method:
                bp.by_line = False             # still a function breakpoint
            else:
                session.remove_breakpoint(bp.number)
        out = []
        for spec, line in zip(wanted, lines):
            bp = session.add_breakpoint(path, line)
            out.append(self._apply_spec(session, bp, spec, {"name": os.path.basename(path), "path": path}))
        self._respond(request, {"breakpoints": out})

    def _apply_spec(self, session, bp, spec, source):
        """Apply an editor's condition / hit count / log message to a breakpoint and
        describe the result. One that is not well-formed is not set at all: the
        editor shows it unverified, with the reason."""
        entry = {"id": bp.number, "verified": bool(bp.verified), "line": bp.actual_line or bp.line, "source": source}
        try:
            bp.configure(condition=spec.get("condition"), hit_condition=spec.get("hitCondition"),
                         log=spec.get("logMessage"))
        except DebugError as e:
            session.remove_breakpoint(bp.number)
            entry.update(verified=False, message=str(e))
            return entry
        if not bp.verified:
            entry["message"] = "no code on this line"
        return entry

    def _on_setExceptionBreakpoints(self, request, args):
        # An unhandled exception always stops the program; the one choice is whether
        # to stop where any exception is thrown.
        filters = list(args.get("filters") or []) + [o.get("filterId") for o in args.get("filterOptions") or []]
        self._need_session().set_break_on_throw("thrown" in filters)
        self._respond(request, {"breakpoints": [{"verified": True} for _ in filters]})

    def _on_setFunctionBreakpoints(self, request, args):
        """Breakpoints by method name: `Class::selector`, as the call stack shows it."""
        session = self._need_session()
        wanted = args.get("breakpoints") or []
        out, kept = [], set()
        for spec in wanted:
            name = (spec.get("name") or "").strip()
            try:
                made = session.add_method_breakpoints(name)
            except DebugError as e:
                out.append({"verified": False, "message": str(e)})
                continue
            first = None
            for bp in made:
                bp.method = name
                entry = self._apply_spec(session, bp, spec, {"name": os.path.basename(bp.path), "path": bp.path})
                if entry["verified"]:
                    kept.add(bp.number)
                first = first or entry
            out.append(first)
        for bp in [b for b in session.breakpoints if b.method and b.number not in kept]:
            if bp.by_line:
                bp.method = None               # still a line breakpoint
            else:
                session.remove_breakpoint(bp.number)
        self._respond(request, {"breakpoints": out})

    # ── requests: running ───────────────────────────────────────────────────
    def _on_continue(self, request, args):
        self._resume(request, self._need_session().cont)

    def _on_next(self, request, args):
        self._resume(request, self._need_session().step_over, args.get("threadId"))

    def _on_stepIn(self, request, args):
        self._resume(request, self._need_session().step_in, args.get("threadId"))

    def _on_stepOut(self, request, args):
        self._resume(request, self._need_session().step_out, args.get("threadId"))

    def _on_pause(self, request, args):
        session = self._need_session()
        self._respond(request)
        if session.state == "running":
            session.pause()

    # ── requests: looking ───────────────────────────────────────────────────
    def _on_threads(self, request, args):
        session = self.session
        if session is not None and session.state == "stopped":
            try:
                self._threads = session.thread_list() or self._threads
            except DebugError:
                pass
        self._respond(request, {"threads": [{"id": tid, "name": name or f"thread {tid}"} for tid, name in self._threads]})

    def _on_exceptionInfo(self, request, args):
        """What stopped the program, when it was not a breakpoint or a step: the
        signal (an unhandled Yeet exception ends in SIGABRT, after the runtime has
        printed its own report to the program's stderr — the debug console)."""
        session = self._need_stopped()
        stop = session.last_stop
        if stop is None or stop.kind not in ("signal", "throw"):
            raise DebugError("the program is not stopped on an exception")
        frame = stop.frame
        where = f"{os.path.basename(frame.path)}:{frame.line} in {frame.name}" if frame else "outside Yeet code"
        if stop.kind == "throw":
            name, _, message = (stop.description or "exception").partition(": ")
            self._respond(request, {
                "exceptionId": name, "breakMode": "always",
                "description": (message + "\n" if message else "") + f"Thrown at {where}.",
                "details": {"message": message, "typeName": name}})
            return
        self._respond(request, {
            "exceptionId": stop.description or "signal",
            "description": f"The program was stopped at {where}. The runtime's report, if any, is in the debug console.",
            "breakMode": "unhandled"})

    def _on_stackTrace(self, request, args):
        session = self._need_stopped()
        thread_id = args.get("threadId")
        frames = session.stack_of(thread_id)
        start = int(args.get("startFrame") or 0)
        levels = int(args.get("levels") or 0)
        page = frames[start:start + levels] if levels > 0 else frames[start:]
        out = []
        for frame in page:
            self._frames[frame.id] = (frame, thread_id)
            out.append({"id": frame.id, "name": frame.name, "line": frame.line, "column": 1,
                        "source": {"name": os.path.basename(frame.path), "path": frame.path}})
        self._respond(request, {"stackFrames": out, "totalFrames": len(frames)})

    def _frame(self, frame_id):
        found = self._frames.get(frame_id)
        if found is None:
            raise DebugError("that frame is no longer current (the program has moved on)")
        return found[0]

    def _handle(self, kind, item):
        handle = self._next_handle
        self._next_handle += 1
        self._handles[handle] = (kind, item)
        return handle

    def _on_scopes(self, request, args):
        self._need_stopped()
        frame = self._frame(args.get("frameId"))
        self._respond(request, {"scopes": [{
            "name": "Locals", "presentationHint": "locals", "expensive": False,
            "variablesReference": self._handle("frame", frame)}]})

    def _variable(self, v, name=None):
        text = v.brief()                       # first: reading an object tells its dynamic class
        out = {"name": name or v.name, "value": text, "type": v.type,
               "variablesReference": self._handle("var", v) if v.expandable else 0}
        if v.kind in ("array", "set") and v.count is not None:
            out["indexedVariables"] = v.count
        elif v.kind == "map" and v.count is not None:
            out["namedVariables"] = v.count
        return out

    def _on_variables(self, request, args):
        session = self._need_stopped()
        kind, item = self._handles.get(args.get("variablesReference")) or (None, None)
        if kind == "frame":
            self._respond(request, {"variables": [self._variable(v) for v in session.locals(item)]})
            return
        if kind != "var":
            self._respond(request, {"variables": []})
            return
        start, count = args.get("start"), args.get("count")
        if item.kind == "array" and count:
            # One page of a long array: each element is read on its own.
            first = int(start or 0)
            got = [item.element(i) for i in range(first, first + int(count))]
            self._respond(request, {"variables": [self._variable(v) for v in got if v is not None]})
            return
        children = item.children()
        if count:
            children = children[int(start or 0):int(start or 0) + int(count)]
        self._respond(request, {"variables": [self._variable(v) for v in children[:_CHILD_PAGE]]})

    def _on_evaluate(self, request, args):
        session = self._need_stopped()
        expression = (args.get("expression") or "").strip()
        frame_id = args.get("frameId")
        frame = self._frame(frame_id) if frame_id is not None else session.selected_frame
        if frame is None:
            raise DebugError("the program is not stopped in Yeet code")
        v = session.lookup_in(frame, expression)
        shown = self._variable(v)
        self._respond(request, {"result": shown["value"], "type": shown["type"],
                                "variablesReference": shown["variablesReference"],
                                **{k: shown[k] for k in ("indexedVariables", "namedVariables") if k in shown}})


def serve(trace=None) -> int:
    """Run the server on this process's stdin/stdout until the editor disconnects."""
    return DebugServer(trace=trace).serve()
