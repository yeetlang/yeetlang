#!/usr/bin/env python3
"""observe_collector.py — a stand-in OpenTelemetry collector for demos/observe_demo.yeet.

Listens for OTLP/HTTP+JSON on a port (default 4318) and prints one line per export it
receives: what arrived, how much of it, and a sample. It stores nothing and forwards
nothing; it exists so the demo's exports can be seen without installing a collector.

    python3 demos/observe_collector.py            # terminal 1
    OTEL_EXPORTER_OTLP_ENDPOINT=http://localhost:4318 ./observe_demo     # terminal 2

    python3 demos/observe_collector.py 9000       # another port
"""
import json
import sys
from http.server import BaseHTTPRequestHandler, HTTPServer


def _attrs(pairs):
    out = {}
    for a in pairs or []:
        v = a.get("value", {})
        out[a.get("key")] = next(iter(v.values()), None)
    return out


def describe_metrics(doc):
    lines = []
    for rm in doc.get("resourceMetrics", []):
        service = _attrs(rm.get("resource", {}).get("attributes")).get("service.name", "?")
        for sm in rm.get("scopeMetrics", []):
            for m in sm.get("metrics", []):
                name = m.get("name")
                if "sum" in m:
                    pts = m["sum"].get("dataPoints", [])
                    total = sum(int(p.get("asInt", 0)) for p in pts)
                    lines.append(f"counter   {name}: {len(pts)} series, total {total}")
                elif "gauge" in m:
                    pts = m["gauge"].get("dataPoints", [])
                    vals = ", ".join(str(p.get("asDouble")) for p in pts[:3])
                    lines.append(f"gauge     {name}: {vals}")
                elif "histogram" in m:
                    pts = m["histogram"].get("dataPoints", [])
                    count = sum(int(p.get("count", 0)) for p in pts)
                    total = sum(float(p.get("sum", 0)) for p in pts)
                    mean = (total / count) if count else 0.0
                    lines.append(f"histogram {name}: {len(pts)} series, {count} recordings, mean {mean:.1f}")
        lines.insert(0, f"service '{service}'")
    return lines


def describe_traces(doc):
    lines = []
    for rs in doc.get("resourceSpans", []):
        service = _attrs(rs.get("resource", {}).get("attributes")).get("service.name", "?")
        spans = [s for ss in rs.get("scopeSpans", []) for s in ss.get("spans", [])]
        traces = {}
        for s in spans:
            traces.setdefault(s.get("traceId"), []).append(s)
        errors = sum(1 for s in spans if s.get("status", {}).get("code") == 2)
        lines.append(f"service '{service}': {len(spans)} spans in {len(traces)} trace(s), {errors} with an error status")
        for trace_id, members in list(traces.items())[:2]:
            ids = {s.get("spanId") for s in members}
            roots = [s for s in members if not s.get("parentSpanId") or s.get("parentSpanId") not in ids]
            children = {}
            for s in members:
                children.setdefault(s.get("parentSpanId"), []).append(s)

            def ms(s):
                return (int(s["endTimeUnixNano"]) - int(s["startTimeUnixNano"])) / 1e6

            def show(s, depth, budget):
                if budget[0] <= 0:
                    return
                budget[0] -= 1
                mark = "  ✗" if s.get("status", {}).get("code") == 2 else ""
                lines.append(f"  {'  ' * depth}{s.get('name')}  {ms(s):.1f} ms{mark}")
                for c in children.get(s.get("spanId"), []):
                    show(c, depth + 1, budget)

            lines.append(f"  trace {trace_id[:16]}…  ({len(members)} spans; the first few:)")
            budget = [7]
            for r in roots:
                show(r, 1, budget)
    return lines


class Handler(BaseHTTPRequestHandler):
    count = 0

    def do_POST(self):
        body = self.rfile.read(int(self.headers.get("Content-Length", 0)))
        Handler.count += 1
        try:
            doc = json.loads(body)
            if self.path.endswith("/v1/metrics"):
                lines = describe_metrics(doc)
            elif self.path.endswith("/v1/traces"):
                lines = describe_traces(doc)
            else:
                lines = [f"(a path this stand-in does not know)"]
            status = 200
        except (ValueError, KeyError, TypeError) as e:
            lines, status = [f"NOT VALID OTLP JSON: {e}"], 400
        print(f"[export {Handler.count}] POST {self.path}  {len(body)} bytes")
        for line in lines:
            print(f"    {line}")
        sys.stdout.flush()
        self.send_response(status)
        self.send_header("Content-Type", "application/json")
        self.send_header("Content-Length", "2")
        self.end_headers()
        self.wfile.write(b"{}")

    def log_message(self, *args):       # the lines above are the log
        pass


def main():
    port = int(sys.argv[1]) if len(sys.argv) > 1 else 4318
    server = HTTPServer(("127.0.0.1", port), Handler)
    print(f"stand-in collector listening on http://127.0.0.1:{port}  (Ctrl-C to stop)")
    sys.stdout.flush()
    try:
        server.serve_forever()
    except KeyboardInterrupt:
        print(f"\n{Handler.count} exports received")


if __name__ == "__main__":
    main()
