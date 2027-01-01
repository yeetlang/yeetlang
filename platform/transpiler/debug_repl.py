"""debug_repl.py — `yeet debug`: a terminal front end for the debugger (debugger D4).

Design: docs/yeet_debugger_design.md §4.2.

The first client of the debug session (debug_session.py). Everything it knows
about the program it asks the session; it adds only what a terminal needs: the
command language, source listing, and how a path typed by hand finds its file.

Commands (gdb's letters, because they are in everyone's fingers):

    break FILE:LINE | LINE     b     set a breakpoint
    break Class::selector            … at a method's first line (+Class::selector for a
                                     class method, Class::init for the initialisers)
    break WHERE if CONDITION         … that stops only when the condition holds
    break WHERE log MESSAGE          … that prints instead of stopping: {count} is a value
    condition N [CONDITION]          set / clear breakpoint N's condition
    hits N [COUNT]                   stop from the COUNTth time on (== 3: only the 3rd, % 3: every 3rd)
    log N [MESSAGE]                  set / clear breakpoint N's log message
    catch throw | off                stop where an exception is thrown (caught later or not)
    delete N | all             d     remove one / all
    breakpoints                bl    list them
    run                        r     start (or start again, once it has exited)
    continue                   c     run to the next breakpoint
    next                       n     next Yeet line, stepping over sends
    step                       s     next Yeet line, entering a Yeet method
    finish                     fin   run until this method returns
    backtrace [all]            bt    the Yeet call stack (all: native frames too)
    frame N | up | down        f     choose the frame that locals / print / list look at
    locals                           the frame's variables: self, parameters, captures, locals
    print EXPR                 p     one value: a variable, a property path (p.label),
                                     an element ([xs get:0], [ages get:"ada"]), [xs count]
    list [LINE | FILE:LINE]    l     source around the current line
    threads                          every thread and where its Yeet code is
    restart                          start the program again from the top
    quit                       q

An empty line repeats the last next / step / continue / finish / list.
Ctrl-C while the program runs pauses it.

`locals` and `print` read the program's memory; they never run its code, so a
message send that computes something cannot be printed.

A condition compares what `print` can read with ==, !=, <, <=, >, >= and joins
comparisons with `and`, `or`, `not`, ( ):   count > 5 and name != "Ada"
"""

import os
import sys

from transpiler.debug_session import DebugError

_ALIASES = {
    "b": "break", "br": "break", "d": "delete", "bl": "breakpoints", "r": "run",
    "c": "continue", "cont": "continue", "n": "next", "s": "step", "fin": "finish",
    "out": "finish", "bt": "backtrace", "where": "backtrace", "l": "list", "q": "quit",
    "p": "print", "f": "frame",
    "exit": "quit", "h": "help", "?": "help",
}
_REPEATABLE = {"next", "step", "continue", "finish", "list"}
_SKIP_DIRS = {".git", "build", "release", "node_modules", "__pycache__"}
_CONTEXT = 5
_BRIEF_WIDTH = 150          # a value longer than this is cut in a `locals` row
_PRINT_ROWS = 24            # elements / entries shown by `print` of a collection

HELP = __doc__.split("Commands", 1)[1].split("\n", 2)[2].rstrip()


class DebugRepl:
    def __init__(self, session, entry_file, project_root=None, out=None, colour=None):
        self.session = session
        self.entry_file = os.path.abspath(entry_file)
        self.root = os.path.abspath(project_root or os.path.dirname(self.entry_file))
        self.out = out or sys.stdout
        self.colour = self.out.isatty() if colour is None else colour
        self._sources = {}            # path → list of lines
        self._yeet_files = None       # every .yeet under the root, found once
        self._last = None             # the last repeatable command line
        self._list_at = None          # (path, line) the next bare `list` continues from
        self._done = False

    # ── output ──────────────────────────────────────────────────────────────
    def _paint(self, code, text):
        return f"\033[{code}m{text}\033[0m" if self.colour else text

    def _dim(self, text):
        return self._paint("2", text)

    def _bold(self, text):
        return self._paint("1", text)

    def say(self, text=""):
        print(text, file=self.out)
        self.out.flush()

    def _rel(self, path):
        try:
            rel = os.path.relpath(path, self.root)
        except ValueError:
            return path
        return path if rel.startswith("..") else rel

    def _lines(self, path):
        if path not in self._sources:
            try:
                with open(path, "r", encoding="utf-8", errors="replace") as f:
                    self._sources[path] = f.read().split("\n")
            except OSError:
                self._sources[path] = []
        return self._sources[path]

    def _show_line(self, path, line, current=True):
        lines = self._lines(path)
        if 1 <= line <= len(lines):
            mark = self._paint("1;32", "->") if current else "  "
            self.say(f"{mark} {line:>4} │ {lines[line - 1]}")

    def _show_source(self, path, centre, current=None):
        lines = self._lines(path)
        if not lines:
            self.say(self._dim(f"  (cannot read {self._rel(path)})"))
            return
        first = max(1, centre - _CONTEXT)
        last = min(len(lines), centre + _CONTEXT)
        for n in range(first, last + 1):
            self._show_line(path, n, current=(n == current))
        self._list_at = (path, last + 1 + _CONTEXT)

    def report(self, stop):
        """Say why the program stopped and where its Yeet code is."""
        if stop.kind == "exited":
            code = stop.exit_code
            note = f" ({stop.description})" if stop.description else ""
            self.say(self._dim(f"program exited with status {code}{note}" if code is not None
                               else f"program ended{note}"))
            return
        if stop.kind == "entry":
            self.say(self._dim("program loaded — `break FILE:LINE` to set a breakpoint, `run` to start it"))
            return
        frame = stop.frame
        where = f"{self._rel(frame.path)}:{frame.line}  in {frame.name}" if frame else "outside Yeet code"
        if stop.kind == "breakpoint":
            numbers = ", ".join(str(n) for n in stop.breakpoints) or "?"
            self.say(f"{self._paint('1;31', '●')} breakpoint {numbers}  {self._bold(where)}")
        elif stop.kind == "throw":
            self.say(f"{self._paint('1;31', '↯')} thrown: {stop.description}  {self._bold(where)}")
        elif stop.kind == "signal":
            self.say(f"{self._paint('1;31', '✖')} stopped: {stop.description or 'signal'}  {self._bold(where)}")
        elif stop.kind == "pause":
            self.say(f"paused  {self._bold(where)}")
        else:
            self.say(self._bold(where))
        if stop.note:
            self.say(self._paint("33", "   " + stop.note))
        runtime = stop.in_runtime
        if runtime is not None and frame is not None and stop.kind != "throw":
            self.say(self._dim(f"   (inside {runtime.raw_name.split('(')[0]}, called from this line)"))
        if frame:
            self._show_line(frame.path, frame.line)
            self._list_at = (frame.path, frame.line)

    # ── paths ───────────────────────────────────────────────────────────────
    def _all_yeet_files(self):
        if self._yeet_files is None:
            found = []
            for base, dirs, files in os.walk(self.root):
                dirs[:] = sorted(d for d in dirs if d not in _SKIP_DIRS and not d.startswith("."))
                found += [os.path.join(base, f) for f in sorted(files) if f.endswith(".yeet")]
            if self.entry_file not in found:
                found.append(self.entry_file)
            self._yeet_files = found
        return self._yeet_files

    def resolve_file(self, text):
        """The .yeet file a typed name means: a path that exists, else the one file
        under the project root whose path ends with it (`Pipeline.yeet`,
        `src/Pipeline.yeet`, or just `Pipeline`)."""
        if not text.endswith(".yeet"):
            text += ".yeet"
        if os.path.isfile(text):
            return os.path.abspath(text)
        want = text.replace("\\", "/").lstrip("./")
        hits = [p for p in self._all_yeet_files()
                if p.replace("\\", "/") == want or p.replace("\\", "/").endswith("/" + want)]
        if len(hits) == 1:
            return hits[0]
        if not hits:
            raise DebugError(f"no file {text} under {self.root}")
        raise DebugError(f"{text} is ambiguous: " + ", ".join(self._rel(h) for h in hits))

    def _current_file(self):
        frame = self.session.selected_frame
        return frame.path if frame is not None else self.entry_file

    def parse_location(self, text):
        """`FILE:LINE` or `LINE` → (absolute path, line)."""
        file_part, sep, line_part = text.rpartition(":")
        if not sep:
            file_part, line_part = "", text
        try:
            line = int(line_part)
        except ValueError:
            raise DebugError(f"expected FILE:LINE or LINE, got `{text}`")
        if line < 1:
            raise DebugError("line numbers start at 1")
        return (self.resolve_file(file_part) if file_part else self._current_file()), line

    # ── commands ────────────────────────────────────────────────────────────
    def _describe_breakpoint(self, bp):
        at = f"{self._rel(bp.path)}:{bp.line}"
        if bp.method:
            at += f" ({bp.method})"
        extras = ""
        if bp.condition:
            extras += f"  if {bp.condition}"
        if bp.hit_condition:
            extras += f"  hits {bp.hit_condition}"
        if bp.log:
            extras += f"  log {bp.log}"
        if self.session.state in ("idle", "exited"):
            return f"breakpoint {bp.number} at {at}{extras}"
        if not bp.verified:
            return f"breakpoint {bp.number} at {at}{extras}  " + self._paint(
                "33", "(no code there — it will not stop the program)")
        if bp.actual_line and bp.actual_line != bp.line:
            return f"breakpoint {bp.number} at {at}{extras}  " + self._dim(
                f"(the next line with code is {bp.actual_line})")
        return f"breakpoint {bp.number} at {at}{extras}"

    @staticmethod
    def _split_break(arg):
        """`WHERE [if CONDITION] [log MESSAGE]` → (where, condition, log)."""
        where, _, rest = arg.partition(" ")
        rest = rest.strip()
        condition = log = None
        if rest.startswith("log ") or rest == "log":
            log = rest[3:].strip()
        elif rest.startswith("if ") or rest == "if":
            condition, sep, tail = rest[2:].partition(" log ")
            condition = condition.strip()
            log = tail.strip() if sep else None
            if not condition:
                raise DebugError("`if` needs a condition: break 12 if count > 5")
        elif rest:
            raise DebugError(f"after the place comes `if CONDITION` or `log MESSAGE`, not `{rest}`")
        if log is not None:
            if len(log) >= 2 and log[0] == log[-1] == '"':
                log = log[1:-1]
            if not log:
                raise DebugError("`log` needs a message: break 12 log count is {count}")
        return where, condition, log

    def do_break(self, arg):
        if not arg:
            return self.do_breakpoints("")
        where, condition, log = self._split_break(arg)
        session = self.session
        if "::" in where:
            made = session.add_method_breakpoints(where)
        else:
            path, line = self.parse_location(where)
            made = [session.add_breakpoint(path, line)]
        try:
            for bp in made:
                bp.configure(condition=condition if condition is not None else bp.condition,
                             hit_condition=bp.hit_condition,
                             log=log if log is not None else bp.log)
        except DebugError:
            for bp in made:
                session.remove_breakpoint(bp.number)
            raise
        for bp in made:
            self.say(self._describe_breakpoint(bp))

    def _numbered(self, arg, verb, example):
        number, _, rest = arg.partition(" ")
        try:
            return self.session.breakpoint(int(number)), rest.strip()
        except ValueError:
            raise DebugError(f"`{verb}` takes a breakpoint number (see `breakpoints`): {example}")

    def do_condition(self, arg):
        bp, text = self._numbered(arg, "condition", "condition 2 count > 5")
        bp.configure(condition=text, hit_condition=bp.hit_condition, log=bp.log)
        self.say(self._describe_breakpoint(bp))

    def do_hits(self, arg):
        bp, text = self._numbered(arg, "hits", "hits 2 10")
        bp.configure(condition=bp.condition, hit_condition=text, log=bp.log)
        self.say(self._describe_breakpoint(bp))

    def do_log(self, arg):
        bp, text = self._numbered(arg, "log", "log 2 count is {count}")
        if len(text) >= 2 and text[0] == text[-1] == '"':
            text = text[1:-1]
        bp.configure(condition=bp.condition, hit_condition=bp.hit_condition, log=text)
        self.say(self._describe_breakpoint(bp))

    def do_catch(self, arg):
        session = self.session
        if arg in ("throw", "on"):
            session.set_break_on_throw(True)
        elif arg in ("off", "none"):
            session.set_break_on_throw(False)
        elif arg:
            raise DebugError("`catch throw` stops where an exception is thrown; `catch off` stops that")
        self.say("stopping where an exception is thrown" if session.break_on_throw
                 else self._dim("not stopping where exceptions are thrown (`catch throw` turns it on)"))

    def do_delete(self, arg):
        if arg in ("all", "*", ""):
            if not arg:
                raise DebugError("delete which? `delete N`, or `delete all`")
            self.session.clear_breakpoints()
            self.say("all breakpoints deleted")
            return
        try:
            number = int(arg)
        except ValueError:
            raise DebugError("delete takes a breakpoint number (see `breakpoints`) or `all`")
        bp = self.session.remove_breakpoint(number)
        self.say(f"deleted breakpoint {bp.number} ({self._rel(bp.path)}:{bp.line})")

    def do_breakpoints(self, arg):
        if not self.session.breakpoints:
            self.say(self._dim("no breakpoints"))
        for bp in self.session.breakpoints:
            self.say(self._describe_breakpoint(bp))
        if self.session.break_on_throw:
            self.say("stopping where an exception is thrown")

    def _restart(self):
        stop = self.session.start()
        if stop.kind == "exited":
            self.report(stop)
            return False
        return True

    def do_run(self, arg):
        session = self.session
        if session.state == "stopped" and session.started:
            raise DebugError("the program is already running — `continue` goes on, `restart` starts it over")
        if session.state != "stopped":
            if not self._restart():
                return
        self.report(session.run())

    def do_restart(self, arg):
        if self._restart():
            self.report(self.session.run())

    def do_continue(self, arg):
        if self.session.state == "stopped" and not self.session.started:
            return self.do_run(arg)
        self.report(self.session.cont())

    def do_next(self, arg):
        self.report(self.session.step_over())

    def do_step(self, arg):
        self.report(self.session.step_in())

    def do_finish(self, arg):
        self.report(self.session.step_out())

    def do_backtrace(self, arg):
        stop = self.session.last_stop
        if self.session.state != "stopped" or stop is None:
            raise DebugError("the program is not stopped")
        everything = arg.strip() in ("all", "-a", "--all")
        frames = stop.all_frames if everything else stop.frames
        if not frames:
            self.say(self._dim("no Yeet code on the stack yet (`bt all` shows the native frames)"))
            return
        width = max(len(f.name) for f in frames if f.is_yeet) if any(f.is_yeet for f in frames) else 0
        numbers = {id(f): i for i, f in enumerate(stop.frames)}
        selected = self.session.selected_frame
        for f in frames:
            if id(f) in numbers:
                mark = "*" if f is selected and len(stop.frames) > 1 and numbers[id(f)] != 0 else " "
                self.say(f" {mark}#{numbers[id(f)]:<2} {f.name:<{width}}  {self._rel(f.path)}:{f.line}")
            else:
                src = f"{os.path.basename(f.path)}:{f.line}" if f.path else ""
                self.say(self._dim(f"      {f.raw_name.split('(')[0]}  {src}"))

    def do_list(self, arg):
        if arg:
            path, line = self.parse_location(arg)
        elif self._list_at:
            path, line = self._list_at
        else:
            path, line = self.entry_file, 1 + _CONTEXT
        frame = self.session.selected_frame
        current = frame.line if frame is not None and frame.path == path else None
        self.say(self._dim(self._rel(path)))
        self._show_source(path, line, current=current)

    def _show_frame(self, frame, number):
        self.say(f"#{number}  {self._bold(self._rel(frame.path) + ':' + str(frame.line) + '  in ' + frame.name)}")
        self._show_line(frame.path, frame.line)
        self._list_at = (frame.path, frame.line)

    def _selected_number(self):
        stop = self.session.last_stop
        frame = self.session.selected_frame
        if stop is None or frame is None:
            raise DebugError("the program is not stopped in Yeet code")
        return next(i for i, f in enumerate(stop.frames) if f is frame)

    def do_frame(self, arg):
        if not arg:
            number = self._selected_number()
        else:
            try:
                number = int(arg.lstrip("#"))
            except ValueError:
                raise DebugError("frame takes a number from the backtrace: `frame 1`")
        self._show_frame(self.session.select_frame(number), number)

    def do_up(self, arg):
        number = self._selected_number() + 1
        if number >= len(self.session.last_stop.frames):
            raise DebugError("already at the outermost Yeet frame")
        self._show_frame(self.session.select_frame(number), number)

    def do_down(self, arg):
        number = self._selected_number() - 1
        if number < 0:
            raise DebugError("already at the innermost frame")
        self._show_frame(self.session.select_frame(number), number)

    def _clip(self, text):
        return text if len(text) <= _BRIEF_WIDTH else text[:_BRIEF_WIDTH - 1] + "…"

    def _rows(self, variables, indent="  "):
        """name / type / value, in columns. (The value is rendered first: reading an
        object's properties is what tells its dynamic class.)"""
        rows = [(v, self._clip(v.brief())) for v in variables]
        if not rows:
            return
        w_name = min(max(len(v.name) for v, _ in rows), 28)
        w_type = min(max(len(v.type) for v, _ in rows), 22)
        for v, text in rows:
            self.say(f"{indent}{v.name:<{w_name}}  {self._dim(f'{v.type:<{w_type}}')}  {text}")

    def do_locals(self, arg):
        variables = self.session.locals()
        if not variables:
            self.say(self._dim("no variables yet in this frame"))
        self._rows(variables)

    def do_print(self, arg):
        v = self.session.lookup(arg)
        if not v.expandable:
            text = v.brief()
            self.say(f"{v.name}: {self._dim(v.type)} = {text}")
            return
        children = v.children()
        if v.kind == "object":
            self.say(f"{v.name}: {self._dim(v.type)}")
            if not children:
                self.say(self._dim("  (no properties)"))
            self._rows(children)
            return
        total = v.count if v.count is not None else len(children)
        one, many = ("entry", "entries") if v.kind == "map" else ("element", "elements")
        self.say(f"{v.name}: {self._dim(v.type)}  {total} {one if total == 1 else many}{v.note}")
        self._rows(children[:_PRINT_ROWS])
        if total > _PRINT_ROWS:
            how = {"array": f" (`print [{arg} get:N]` reads one)", "map": f" (`print [{arg} get:KEY]` reads one)"}.get(v.kind, "")
            self.say(self._dim(f"  … {total - _PRINT_ROWS} more{how}"))

    def do_threads(self, arg):
        for thread_id, name, frame, is_current in self.session.threads():
            where = f"{self._rel(frame.path)}:{frame.line}  in {frame.name}" if frame else self._dim("(no Yeet code)")
            self.say(f"  {'*' if is_current else ' '} {thread_id:<8} {name:<16} {where}")

    def do_help(self, arg):
        self.say(HELP)

    def do_quit(self, arg):
        self._done = True

    # ── the loop ────────────────────────────────────────────────────────────
    def execute(self, line):
        """Run one command line. Returns False when it was not understood."""
        line = line.strip()
        if not line:
            if not self._last:
                return True
            line = self._last
        name, _, arg = line.partition(" ")
        name = _ALIASES.get(name, name)
        handler = getattr(self, "do_" + name, None)
        if handler is None:
            self.say(f"unknown command `{name}` — `help` lists them")
            return False
        # A bare `list` after a `list` continues down the file; repeating anything
        # else repeats it exactly.
        self._last = (name if name == "list" else line) if name in _REPEATABLE else None
        try:
            handler(arg.strip())
        except DebugError as e:
            self.say(self._paint("31", str(e)))
        return True

    def run(self, commands=(), interactive=True, read=None):
        """Load the program, run `commands`, then (when interactive) read commands
        until quit / end of input. Returns the process exit status for `yeet debug`."""
        try:
            try:
                self.report(self.session.start())
            except DebugError as e:
                self.say(self._paint("31", str(e)))
                return 1
            for line in commands:
                if self._done:
                    break
                self.say(self._dim(f"(yeet-debug) {line}"))
                self.execute(line)
            if interactive and not self._done:
                if read is None:
                    try:
                        import readline  # noqa: F401  (line editing and history, when present)
                    except ImportError:
                        pass
                    read = input
                while not self._done:
                    try:
                        line = read("(yeet-debug) ")
                    except EOFError:
                        self.say()
                        break
                    except KeyboardInterrupt:
                        self.say()
                        continue
                    self.execute(line)
            return 0
        finally:
            self.session.close()
