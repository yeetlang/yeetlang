#!/usr/bin/env python3
"""
test_check_json_t4.py — `yeet check --json` puts exactly one JSON object on stdout for every
outcome, with every error, warning and note.

Before: a lexer, parse, null-safety or import error printed its human panel to stderr and
called sys.exit(1). cmd_check caught only `Exception`, which SystemExit is not, so stdout
stayed empty, and warnings never reached the JSON at all. An editor plugin saw nothing.

The shape (CHECK_JSON_SCHEMA = 1):
    {"schema": 1, "file": <abs>, "ok": <no errors>, "errors": [...], "warnings": [...], "notes": [...]}
    each: {"severity", "kind", "file" (absolute), "line", "col", "message", "hint", "note"}

`check` never runs g++, so a translated C++ error cannot occur here; that path belongs to `build`.
"""
import contextlib
import io
import json
import os
import re
import subprocess
import sys
import tempfile

_HERE = os.path.dirname(os.path.abspath(__file__))
_TRANSPILER = os.path.dirname(_HERE)
YEETC = os.path.join(_TRANSPILER, "yeetc.py")
sys.path.insert(0, _HERE)
from _report import Reporter  # noqa: E402

R = Reporter("check --json          (T4: one JSON object for every outcome, warnings included)")

_ANSI = re.compile(r"\x1b\[[0-9;]*m")


def project(files):
    d = tempfile.mkdtemp(prefix="yeet_t4_")
    for rel, text in files.items():
        p = os.path.join(d, rel)
        os.makedirs(os.path.dirname(p), exist_ok=True)
        with open(p, "wb") as f:
            f.write(text if isinstance(text, bytes) else text.encode("utf-8"))
    return d


def run(files, entry="main.yeet", extra=()):
    """(exit, parsed JSON or None, stdout, stderr) for `check --json <entry>` in a fresh folder."""
    d = project(files)
    p = subprocess.run([sys.executable, YEETC, "check", "--json", *extra, entry], cwd=d,
                       capture_output=True, text=True, timeout=300)
    try:
        data = json.loads(p.stdout)
    except ValueError:
        data = None
    return p.returncode, data, p.stdout, _ANSI.sub("", p.stderr), d


def main_of(body, head=""):
    return f"{head}\nclass App {{\n    + (void) main {{\n{body}\n    }}\n}}\n"


def one_object(out):
    lines = [l for l in out.splitlines() if l.strip()]
    return len(lines) == 1


def err0(data):
    return (data or {}).get("errors", [{}])[0] if (data or {}).get("errors") else {}


R.section("an error of each kind is one JSON object, located, and exits 1")
CASES = [
    ("lexer", {"main.yeet": main_of("        /* never closed")}, 7, None, "Unterminated block comment"),
    ("parse", {"main.yeet": main_of("        Int x = 3")}, 5, None, "Expected SEMICOLON"),
    ("compile", {"main.yeet": main_of("        Int x = y;")}, 4, 17, "'y' is not declared"),
    ("compile", {"main.yeet": "// yeet:allow-multiclass\nclass Box { Int n = 0; - (Int) val { return self.n; } }\n"
                 + main_of("        Box? b = null;\n        Int x = [b val];")}, 7, 17, "may be null"),
    ("import", {"main.yeet": main_of("        Int x = 1;", "import Yeet.Nope: Thing;")}, 1, 1,
     "module 'Yeet.Nope' not found"),
]
for kind, files, line, col, words in CASES:
    label = "null safety" if "may be null" in words else kind
    rc, data, out, err, d = run(files)
    e = err0(data)
    R.record(f"{label}: stdout is one JSON object, ok false, exit 1",
             rc == 1 and data is not None and one_object(out) and data.get("ok") is False, out[-400:] + err[-400:])
    R.record(f"... kind '{kind}', line {line}{'' if col is None else f', col {col}'}, the message and the file",
             e.get("kind") == kind and e.get("line") == line and (col is None or e.get("col") == col)
             and words in e.get("message", "") and e.get("file") == os.path.join(d, "main.yeet"),
             json.dumps(e))
    R.record("... and no panel on stderr", "╭──" not in err and "✖" not in err, err[-400:])

R.section("errors with no source position: still JSON, at line 1 of the file")
rc, data, out, err, d = run({"main.yeet": b"\xff\xfe class"})
R.record("a non-UTF-8 file: kind 'io', the byte named", rc == 1 and err0(data).get("kind") == "io"
         and "not valid UTF-8" in err0(data).get("message", ""), out + err)
rc, data, out, err, d = run({"other.yeet": main_of("")}, entry="missing.yeet")
R.record("a missing file: kind 'io', 'file not found'", rc == 1 and err0(data).get("kind") == "io"
         and "file not found" in err0(data).get("message", "") and err0(data).get("line") == 1, out + err)
rc, data, out, err, d = run({"main.txt": "x"}, entry="main.txt")
R.record("not a .yeet file: an error, not a silent exit", rc == 1 and data is not None
         and "not a Yeet source file" in err0(data).get("message", ""), out + err)

R.section("warnings and notes reach the JSON")
BUS = "import Yeet.Foundation.ControlBus: ControlBus, ControlBusPacket;"
rc, data, out, err, d = run({"main.yeet": main_of(
    "        [ControlBus subscribe:@(ControlBusPacket)m with:<> async:{ }];", BUS)})
w = [x for x in (data or {}).get("warnings", []) if "empty closure body" in x.get("message", "")]
R.record("a codegen warning (empty closure body): ok true, exit 0, in 'warnings' with its line",
         rc == 0 and data and data["ok"] is True and len(w) == 1 and w[0]["line"] == 4
         and w[0]["severity"] == "warning" and w[0]["hint"], out + err)
rc, data, out, err, d = run({"main.yeet": main_of(
    "        [ControlBus subscribe:@(ControlBusPacket)m with:<> async:{ }];\n        Int x = y;", BUS)})
R.record("a warning found before an error is reported with it",
         rc == 1 and data and len(data["errors"]) == 1
         and any("empty closure body" in x["message"] for x in data["warnings"]), out + err)
rc, data, out, err, d = run({"main.yeet": main_of("        Int x = 1;", "import Yeet.Foundation.OS: File;")})
R.record("an unused import (a build warning) is a warning at the import's line",
         rc == 0 and data and any("imported but not used" in x["message"] and x["line"] == 1
                                  for x in data["warnings"]), out + err)
rc, data, out, err, d = run({"main.yeet": "class Box { Int n = 0; }\n" + main_of("        Int x = 1;")})
R.record("two classes in one file (a style warning)", rc == 0 and data
         and any(x["kind"] == "style" and "defines 2 classes" in x["message"] for x in data["warnings"]), out + err)
CYCLE = ("// yeet:allow-multiclass\n"
         "class A { B? b; - initWithB:(B)x { self.b = x; } }\n"
         "class B { C? c; - initWithC:(C)x { self.c = x; } }\n"
         "class C { A? a; - initWithA:(A)x { self.a = x; } }\n"
         "class Main { + (void) main { [[Console stdout] writeText:\"hi\"]; } }\n")
rc, data, out, err, d = run({"main.yeet": CYCLE})
R.record("an unresolved retain cycle is an ownership warning", rc == 0 and data
         and any(x["kind"] == "ownership" and "cycle among [A, B, C]" in x["message"] for x in data["warnings"]),
         out + err)
rc, data, out, err, d = run({"main.yeet": CYCLE}, extra=("--strict-cycles",))
R.record("... and with --strict-cycles, an ownership error too (exit 1)", rc == 1 and data and data["errors"]
         and data["errors"][0]["kind"] == "ownership"
         and data["errors"][0]["message"] == "1 unresolved retain cycle (--strict-cycles)", out + err)

d = project({"yeet.json": '{ "name": "t", "namespace": "Test.T4P" }\n', "main.yeet": main_of("        Int x = 1;"),
             "assets/real.txt": "hi"})
os.symlink(os.path.join(d, "assets", "real.txt"), os.path.join(d, "assets", "link.txt"))
p = subprocess.run([sys.executable, YEETC, "check", "--json", "main.yeet"], cwd=d, capture_output=True, text=True,
                   timeout=300)
try:
    data = json.loads(p.stdout)
except ValueError:
    data = None
R.record("a Payload warning (a symlink in assets/) is a warning, and stdout is still one JSON object",
         data is not None and any(x["kind"] == "payload" and "symlink" in x["message"] for x in data["warnings"]),
         p.stdout + p.stderr)
p = subprocess.run([sys.executable, YEETC, "emit", "main.yeet"], cwd=d, capture_output=True, text=True, timeout=300)
R.record("... and `emit` sends it to stderr, not into the C++ on stdout",
         "Payload skipping symlink" in p.stderr and "Payload skipping symlink" not in p.stdout, p.stderr[-300:])

R.section("a project: the error names the file it is in")
rc, data, out, err, d = run({"yeet.json": '{ "name": "t", "namespace": "Test.T4", "src": "src" }\n',
                             "main.yeet": main_of("        Gizmo g = [Gizmo init];", "import Test.T4: Gizmo;"),
                             "src/Gizmo.yeet": "class Gizmo {\n    - (Int) n {\n        return z;\n    }\n}\n"})
e = err0(data)
R.record("an error in src/Gizmo.yeet has that file's absolute path and line",
         rc == 1 and e.get("file") == os.path.join(d, "src", "Gizmo.yeet") and e.get("line") == 3, out + err)

R.section("a clean file, flag combinations, and the human form")
rc, data, out, err, d = run({"main.yeet": main_of("        Int x = 1;")})
R.record("a clean file: schema 1, ok true, three empty lists, exit 0",
         rc == 0 and data == {"schema": 1, "file": os.path.join(d, "main.yeet"), "ok": True,
                              "errors": [], "warnings": [], "notes": []}, out + err)
rc, data, out, err, d = run({"main.yeet": main_of("        Int x = 1;")}, extra=("--tokens",))
R.record("--json with --tokens is refused (exit 2)", rc == 2 and "cannot be combined" in err, out + err)
d = project({"main.yeet": main_of("        Int x = 3")})
p = subprocess.run([sys.executable, YEETC, "check", "main.yeet"], cwd=d, capture_output=True, text=True, timeout=300)
R.record("without --json: the panel on stderr, nothing on stdout, exit 1",
         p.returncode == 1 and not p.stdout.strip() and "Expected SEMICOLON" in p.stderr, p.stderr[-400:])

R.section("a compiler bug is still JSON, never a traceback")
sys.path.insert(0, os.path.dirname(_TRANSPILER))
import transpiler.yeetc as yeetc  # noqa: E402
from transpiler.codegen import CppCodeGen  # noqa: E402

d = project({"main.yeet": main_of("        Int x = 1;")})
_orig = CppCodeGen.generate
CppCodeGen.generate = lambda self, program: {}["boom"]
out_buf, err_buf, code = io.StringIO(), io.StringIO(), None
cwd = os.getcwd()
try:
    os.chdir(d)
    with contextlib.redirect_stdout(out_buf), contextlib.redirect_stderr(err_buf):
        try:
            yeetc.cmd_check(type("A", (), {"input": "main.yeet", "json": True})())
        except SystemExit as e:
            code = e.code
finally:
    os.chdir(cwd)
    CppCodeGen.generate = _orig
try:
    data = json.loads(out_buf.getvalue())
except ValueError:
    data = None
R.record("an exception inside codegen: kind 'internal', exit 1", code == 1 and data
         and err0(data).get("kind") == "internal" and "KeyError" in err0(data).get("message", ""),
         out_buf.getvalue() + err_buf.getvalue())
R.record("... and the sink is cleared afterwards", yeetc._DIAG_SINK is None and CppCodeGen.diagnostic_sink is None)

R.section("a failure with only text: the error line, not a backend's notice")
_orig_pc = yeetc._parse_and_codegen


def _noisy(*a, **k):
    print("[lexer] using native binary: /somewhere/lexer_app", file=sys.stderr)
    print("[parser] using native binary: /somewhere/parser_app", file=sys.stderr)
    print("\n  error: something went wrong\n", file=sys.stderr)
    sys.exit(1)


yeetc._parse_and_codegen = _noisy
out_buf, err_buf, code = io.StringIO(), io.StringIO(), None
try:
    os.chdir(d)
    with contextlib.redirect_stdout(out_buf), contextlib.redirect_stderr(err_buf):
        try:
            yeetc.cmd_check(type("A", (), {"input": "main.yeet", "json": True})())
        except SystemExit as e:
            code = e.code
finally:
    os.chdir(cwd)
    yeetc._parse_and_codegen = _orig_pc
try:
    data = json.loads(out_buf.getvalue())
except ValueError:
    data = None
e = err0(data)
R.record("the message is the 'error:' line, and the notices are not in the note",
         code == 1 and e.get("message") == "something went wrong" and e.get("note", "") == "",
         out_buf.getvalue())

sys.exit(R.finish())
