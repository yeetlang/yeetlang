# Second-pass loopback server. Usage: server2.py PORT PEER_PORT
import sys, json
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
PORT, PEER = int(sys.argv[1]), int(sys.argv[2])
state = {"last": {}, "hits": {}}
class H(BaseHTTPRequestHandler):
    protocol_version = "HTTP/1.1"
    def log_message(self, *a): pass
    def _send(self, code, body=b"", headers=()):
        self.send_response(code)
        for k, v in headers: self.send_header(k, v)
        self.send_header("Content-Length", str(len(body))); self.end_headers(); self.wfile.write(body)
    def _record(self, body=b""):
        state["last"] = {"method": self.command, "path": self.path, "body": body.decode("latin1"),
                         "headers": {k.lower(): v for k, v in self.headers.items()}}
    def _any(self):
        n = int(self.headers.get("Content-Length", "0") or 0); body = self.rfile.read(n) if n else b""
        p = self.path.split("?")[0]
        state["hits"][p] = state["hits"].get(p, 0) + 1
        if p == "/last":      return self._send(200, json.dumps(state["last"]).encode())
        if p == "/hits":      return self._send(200, json.dumps(state["hits"]).encode())
        self._record(body)
        if p == "/redir":     return self._send(302, b"", [("Location", f"http://127.0.0.1:{PEER}/landing")])
        if p == "/redir-host": return self._send(302, b"", [("Location", f"http://localhost:{PEER}/landing")])
        if p == "/see303":    return self._send(303, b"", [("Location", f"http://127.0.0.1:{PORT}/landing")])
        if p == "/flaky":     return self._send(503 if state["hits"][p] == 1 else 200, b"x")
        if p == "/big":
            total = 135 * 1024 * 1024
            self.send_response(200); self.send_header("Content-Length", str(total)); self.end_headers()
            chunk = b"x" * (1024 * 1024)
            try:
                for _ in range(135): self.wfile.write(chunk)
            except Exception: pass
            return
        return self._send(200, b"ok")
    do_GET = do_POST = do_DELETE = do_PUT = do_PATCH = _any
    def do_HEAD(self):
        self._record(); self.send_response(200); self.send_header("Content-Length", "999"); self.end_headers()
    def __getattr__(self, name):
        if name.startswith("do_"): return self._any       # any other verb, including lower-case ones
        raise AttributeError(name)
ThreadingHTTPServer(("127.0.0.1", PORT), H).serve_forever()
