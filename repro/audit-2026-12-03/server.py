# Loopback test server for the HTTP review harness.
import sys, json, threading
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
state = {"posts": 0, "retry_hits": 0, "last_body": b""}
class H(BaseHTTPRequestHandler):
    protocol_version = "HTTP/1.1"
    def log_message(self, *a): pass
    def _send(self, code, body=b"", headers=()):
        self.send_response(code)
        for k, v in headers: self.send_header(k, v)
        self.send_header("Content-Length", str(len(body)))
        self.end_headers(); self.wfile.write(body)
    def do_GET(self):
        p = self.path
        if p == "/redir":   self._send(302, b"moved", [("Location", "/final"), ("Content-Type", "text/hop"), ("X-Hop", "first")])
        elif p == "/final": self._send(200, b"final-body", [("Content-Type", "text/final")])
        elif p == "/missing": self._send(404, b"<html>404 not found</html>")
        elif p == "/big":   self._send(200, b"x" * 200000)
        elif p == "/last":  self._send(200, state["last_body"])
        elif p == "/count": self._send(200, str(state["posts"]).encode())
        elif p == "/retry":
            state["retry_hits"] += 1
            if state["retry_hits"] == 1: self._send(503, b"busy", [("Retry-After", "9223372036854775807")])
            else: self._send(200, b"ok")
        else: self._send(200, b"ok")
    def do_POST(self):
        n = int(self.headers.get("Content-Length", "0")); body = self.rfile.read(n)
        p = self.path
        if p == "/echo":
            state["last_body"] = body; self._send(200, body)
        elif p == "/flaky":
            state["posts"] += 1
            if state["posts"] == 1: self._send(503, b"try again")
            else: self._send(200, b"charged")
        elif p == "/sse401":
            self._send(401, b'{"error":{"message":"invalid api key"}}', [("Content-Type", "application/json")])
        else: self._send(200, b"ok")
    def do_DELETE(self):
        n = int(self.headers.get("Content-Length", "0")); body = self.rfile.read(n)
        state["last_body"] = b"DELETE:" + body; self._send(200, b"deleted")
    def do_HEAD(self):
        self.send_response(200); self.send_header("Content-Length", "12345"); self.send_header("X-Head", "yes"); self.end_headers()
srv = ThreadingHTTPServer(("127.0.0.1", int(sys.argv[1])), H)
srv.serve_forever()
