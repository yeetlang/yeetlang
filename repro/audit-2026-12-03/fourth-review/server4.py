#!/usr/bin/env python3
# Third review: one small server. /r?to=<percent-encoded Location> answers 302 with that
# Location sent RAW (so a space or UTF-8 in it reaches the client as the server wrote it);
# /last returns the last request that was not /last; anything else is 200 "ok".
import sys, json, urllib.parse
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
LAST = {}
class H(BaseHTTPRequestHandler):
    protocol_version = "HTTP/1.1"
    def log_message(self, *a): pass
    def _send(self, code, body=b"", headers=()):
        self.send_response(code)
        for k, v in headers: self.send_header(k, v)
        self.send_header("Content-Length", str(len(body))); self.end_headers(); self.wfile.write(body)
    def do_POST(self):
        n = int(self.headers.get('Content-Length') or 0); self.rfile.read(n); return self.do_GET()
    def do_GET(self):
        global LAST
        if self.path == "/last":
            return self._send(200, json.dumps(LAST).encode())
        LAST = {"path": self.path, "host": self.headers.get("Host"), "headers": {k.lower(): v for k, v in self.headers.items()}}
        if self.path == "/tabloc":
            self.send_response(302)
            self._headers_buffer.append(b"Location:\t/landing  \r\n")
            self.send_header("Content-Length", "0"); self.end_headers(); return
        if self.path == "/sse":
            return self._send(200, b'data: {"content":"hi"}\n\n', [("Content-Type", "text/event-stream")])
        if self.path == "/bigredirect":
            return self._send(302, b"x" * (2 * 1024 * 1024), [("Location", "/landing")])
        if self.path.startswith("/r?to="):
            loc = urllib.parse.unquote(self.path[6:])
            self.send_response(302)
            self._headers_buffer.append(b"Location: " + loc.encode("utf-8") + b"\r\n")
            self.send_header("Content-Length", "0"); self.end_headers(); return
        self._send(200, b"ok")
ThreadingHTTPServer(("127.0.0.1", int(sys.argv[1])), H).serve_forever()
