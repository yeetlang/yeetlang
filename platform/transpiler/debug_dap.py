"""debug_dap.py — the Debug Adapter Protocol wire, and a minimal client (debugger D4, D5).

Design: docs/yeet_debugger_design.md §4, §5.

DAP is the debugger's public contract; the engine behind it is `lldb-dap` (Level 1).
This module is only the wire: how a message is framed
(`Content-Length: N\\r\\n\\r\\n<json>`), and a client that starts the adapter, pairs
a request with its response, and hands events to the caller in the order they
arrived. It knows nothing about Yeet — that is debug_session.py. The framing is
shared with the server side (debug_server.py), which speaks the same protocol to
an editor.

The client is safe to use from two threads at once — one blocked waiting for the
program to stop (next_event), one making a request meanwhile (a `pause`, a new
breakpoint): a background thread reads the adapter's stdout and routes each
message — a response to whoever sent its request, an event to the event queue, a
request the adapter makes of the client to the on_reverse handler. A thread that
waits can also be interrupted (Ctrl-C) without tearing a half-read message.
"""

import json
import os
import queue
import shutil
import subprocess
import threading

# Newest first. `lldb-vscode` is the name the same tool had before LLVM 18.
_ADAPTER_NAMES = (
    ["lldb-dap"] + [f"lldb-dap-{v}" for v in range(22, 17, -1)]
    + ["lldb-vscode"] + [f"lldb-vscode-{v}" for v in range(17, 13, -1)]
)


class DapError(Exception):
    """The adapter refused a request, or went away."""


def find_adapter() -> str:
    """Path of the DAP adapter to use: $YEET_LLDB_DAP, else the first lldb-dap
    (or lldb-vscode) on PATH. None when there is none."""
    override = os.environ.get("YEET_LLDB_DAP", "").strip()
    if override:
        return shutil.which(override) or (override if os.path.exists(override) else None)
    for name in _ADAPTER_NAMES:
        found = shutil.which(name)
        if found:
            return found
    return None


# ── framing ─────────────────────────────────────────────────────────────────
_MAX_MESSAGE = 256 * 1024 * 1024       # no DAP message is near this; a variables page is kilobytes

def read_message(stream):
    """The next DAP message from a binary stream, or None at end of stream."""
    while True:
        length = None
        while True:
            line = stream.readline()
            if not line:
                return None
            line = line.strip()
            if not line:
                break
            key, _, value = line.partition(b":")
            if key.strip().lower() == b"content-length":
                try:
                    length = int(value.strip())
                except ValueError:
                    length = None
        if length is None:
            continue                               # a blank line between messages
        # a length that is negative (read(-1) would block until the peer
        # closed) or absurd (one message asking for gigabytes) is a broken stream, not a message.
        if length < 0 or length > _MAX_MESSAGE:
            return None
        body = stream.read(length)
        if len(body) < length:
            return None
        try:
            return json.loads(body.decode("utf-8", "replace"))
        except ValueError:
            continue                               # not JSON: skip it, keep the stream


def write_message(stream, message: dict):
    """Write one DAP message to a binary stream (the caller serialises writers)."""
    data = json.dumps(message).encode("utf-8")
    stream.write(b"Content-Length: %d\r\n\r\n" % len(data) + data)
    stream.flush()


# ── client ──────────────────────────────────────────────────────────────────
class DapClient:
    """One adapter process and the conversation with it."""

    def __init__(self, adapter_path, trace=None, on_reverse=None, cwd=None):
        """adapter_path: the adapter's executable, or its whole command line as a
        list (`[python, yeetc.py, "debug", "--dap"]` — the Yeet debugger's own
        server is driven by this same client in its tests)."""
        self._trace = trace                    # callable(direction, message) or None
        # callable(command, arguments) -> response body, for a request the ADAPTER
        # makes of the client (runInTerminal). It raises to refuse. Called on the
        # reader thread.
        self._on_reverse = on_reverse
        self._seq = 0
        self._lock = threading.Lock()          # the seq counter, the write side, the waiters table
        self._waiters = {}                     # request seq → a one-slot queue for its response
        self._events = queue.Queue()           # events in arrival order; None = end of stream
        self._ended = False
        # Its own session: a Ctrl-C at the terminal reaches the debugger's front end
        # only, which turns it into a `pause` — not the adapter, not the program.
        command = list(adapter_path) if isinstance(adapter_path, (list, tuple)) else [os.path.abspath(adapter_path)]
        self.adapter_path = command[0]
        self._proc = subprocess.Popen(
            command, cwd=cwd, stdin=subprocess.PIPE, stdout=subprocess.PIPE,
            stderr=subprocess.DEVNULL, start_new_session=True)
        self._reader = threading.Thread(target=self._read_loop, daemon=True)
        self._reader.start()

    # ── wire ────────────────────────────────────────────────────────────────
    def _read_loop(self):
        try:
            while True:
                message = read_message(self._proc.stdout)
                if message is None:
                    return
                if self._trace:
                    self._trace("<-", message)
                kind = message.get("type")
                if kind == "response":
                    with self._lock:
                        slot = self._waiters.pop(message.get("request_seq"), None)
                    if slot is not None:
                        slot.put(message)
                    # else: the response to a post() nobody waits for
                elif kind == "event":
                    self._events.put(message)
                elif kind == "request":
                    self._answer(message)
        except (OSError, ValueError):
            pass
        finally:
            with self._lock:
                self._ended = True
                waiting = list(self._waiters.values())
                self._waiters.clear()
            for slot in waiting:
                slot.put(None)
            self._events.put(None)

    def _send(self, message: dict, slot=None) -> int:
        """Number and write one message; with `slot`, register it for the response
        first (so a fast answer cannot arrive before anyone is waiting)."""
        with self._lock:
            if self._ended:
                raise DapError("the debug adapter is not running")
            self._seq += 1
            message["seq"] = self._seq
            if slot is not None:
                self._waiters[self._seq] = slot
            if self._trace:
                self._trace("->", message)
            try:
                write_message(self._proc.stdin, message)
            except (OSError, ValueError):
                self._waiters.pop(self._seq, None)
                raise DapError("the debug adapter is not running")
            return self._seq

    # ── conversation ────────────────────────────────────────────────────────
    def post(self, command: str, arguments: dict = None) -> int:
        """Send a request and do not wait: its response is dropped. Returns its seq."""
        message = {"type": "request", "command": command}
        if arguments is not None:
            message["arguments"] = arguments
        return self._send(message)

    def request(self, command: str, arguments: dict = None, timeout: float = 30.0) -> dict:
        """Send a request and return its response body ({} when it has none). Events
        that arrive meanwhile stay queued for next_event(). Raises DapError when the
        adapter refuses, does not answer in time, or is gone."""
        message = {"type": "request", "command": command}
        if arguments is not None:
            message["arguments"] = arguments
        slot = queue.Queue(maxsize=1)
        seq = self._send(message, slot)
        try:
            response = slot.get(timeout=timeout)
        except queue.Empty:
            with self._lock:
                self._waiters.pop(seq, None)
            raise DapError("the debug adapter did not answer")
        if response is None:
            raise DapError("the debug adapter exited")
        if not response.get("success", False):
            raise DapError(response.get("message") or f"{command} failed")
        return response.get("body") or {}

    def next_event(self, timeout=None) -> dict:
        """The next event, oldest first. Blocks; KeyboardInterrupt passes through."""
        try:
            event = self._events.get(timeout=timeout)
        except queue.Empty:
            raise DapError("the debug adapter did not answer")
        if event is None:
            self._events.put(None)             # stay ended for the next caller
            raise DapError("the debug adapter exited")
        return event

    def _answer(self, message: dict):
        """A reverse request — one the adapter makes of the client (runInTerminal).
        Handed to on_reverse; refused when there is no handler or it raises."""
        reply = {"type": "response", "request_seq": message.get("seq"), "command": message.get("command")}
        try:
            if self._on_reverse is None:
                raise DapError("not supported by the yeet debugger client")
            reply.update(success=True, body=self._on_reverse(message.get("command"), message.get("arguments") or {}) or {})
        except Exception as e:                # whatever went wrong, the adapter must get an answer
            reply.update(success=False, message=str(e))
        try:
            self._send(reply)
        except DapError:
            pass

    def close(self):
        """Stop the adapter (and the program it holds)."""
        try:
            if self._proc.poll() is None:
                try:
                    self.post("disconnect", {"terminateDebuggee": True})
                    self._proc.wait(timeout=3)
                except (DapError, subprocess.TimeoutExpired):
                    self._proc.kill()
        finally:
            for stream in (self._proc.stdin, self._proc.stdout):
                try:
                    stream.close()
                except (OSError, ValueError):
                    pass
