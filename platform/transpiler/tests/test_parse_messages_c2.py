#!/usr/bin/env python3
"""
test_parse_messages_c2.py — five parse paths that gave a misleading message or accepted
wrong code.

    - (Float) area;        in a protocol   "Expected LPAREN (got rbrace)"      -> no ';' in a signature
    foo (Int) make         in a protocol   accepted                           -> a signature starts with '-'
    + (Int) make           in a protocol   accepted, never enforced           -> refused in a program
    counts[w] = 1;                         "Did you forget a semicolon?"      -> Yeet has no subscript
    enum E { circle(Float radius) }        "has case '(' more than once"      -> 'circle: { Type name; }'

Each shape is checked through `yeetc check` with the Python parser, and with the native
parser too when its binary is built (the gate's tools phase builds it), so both report
alike. A message quotes token text at most 40 characters long (the C2 security gate).
A module's interfaces/*.yeet keep `+` in a protocol: they are a native surface for the
contract tools, never compiled (test_contract_tools checks the tree's).
"""
import os
import re
import subprocess
import sys
import tempfile

_HERE = os.path.dirname(os.path.abspath(__file__))
_TRANSPILER = os.path.dirname(_HERE)
YEETC = os.path.join(_TRANSPILER, "yeetc.py")
sys.path.insert(0, _HERE)
sys.path.insert(0, os.path.dirname(_TRANSPILER))
from transpiler import frontend_bins  # noqa: E402
# the native parser the transpiler would use (YEET_PARSER_BIN, else the active SDK's when current)
NATIVE = str(frontend_bins.native_bin("parser") or "")
from _report import Reporter  # noqa: E402

R = Reporter("C2 parse messages   (five misleading parse paths, both parsers)")

SHAPES = [
    ("a ';' after a protocol signature",
     "protocol Shape {\n    - (Float) area;\n}\n",
     "a protocol's method signature has no ';' — remove it", None),
    ("a protocol member without a sigil",
     "protocol Shape {\n    foo (Int) make\n}\n",
     "a protocol lists method signatures, each starting with '-'", None),
    ("a class method in a program's protocol",
     "protocol Maker {\n    - (Int) value\n    + (Maker) make\n}\n",
     "protocol 'Maker' declares a class method '+make'; a protocol lists instance methods only.",
     "declare it '- (…)'"),
    ("a subscript",
     "class App {\n    + (void) main {\n        Map counts = [Map init];\n        counts[w] = 1;\n    }\n}\n",
     None, "Yeet has no subscript: use [m get:k] / [m set:k to:v]"),
    ("an enum case written like a call",
     "enum Shape {\n    circle(Float radius)\n}\n",
     "an enum case's associated values are written 'circle: { Type name; }', not 'circle(...)'", None),
    ("an enum case that is not a name",
     "enum Shape {\n    ( circle\n}\n",
     "Expected an enum case name", None),
]


def check(source, parser_bin):
    d = tempfile.mkdtemp(prefix="yeet_c2_")
    path = os.path.join(d, "main.yeet")
    with open(path, "w") as f:
        f.write(source)
    env = dict(os.environ, YEET_PARSER_BIN=parser_bin, NO_COLOR="1")
    p = subprocess.run([sys.executable, YEETC, "check", path], cwd=d, env=env,
                       capture_output=True, text=True, timeout=300)
    return p.returncode, re.sub(r"\x1b\[[0-9;]*m", "", p.stdout + p.stderr)


backends = [("Python parser", "/nonexistent")]
if NATIVE and os.path.exists(NATIVE):
    backends.append(("native parser", NATIVE))
else:
    R.info("no current native parser (the tools phase reruns this suite with the one it builds): "
           "its golden fixtures in tests/parser cover the same shapes")

for label, binpath in backends:
    R.section(f"the five shapes, {label}")
    for name, src, msg, hint in SHAPES:
        rc, out = check(src, binpath)
        ok = rc != 0 and (msg is None or msg in out) and (hint is None or hint in out)
        R.record(name, ok, out[-700:])
    R.record("the old semicolon hint is gone from the subscript case",
             "forget a semicolon" not in check(SHAPES[3][1], binpath)[1], "")

R.section("a message quotes at most 40 characters of a token (the C2 security gate)")
_long = "c" * 5000
for label, binpath in backends:
    rc, out = check("enum Shape {\n    " + _long + "(Float radius)\n}\n", binpath)
    # the message line (✖ …), not the excerpt of the source, which shows the line itself
    msgs = [ln for ln in out.splitlines() if "✖" in ln]
    longest = max((len(m) for ln in msgs for m in re.findall(r"c+", ln)), default=0)
    R.record(f"{label}: a 5000-character case name is echoed capped", rc != 0 and 0 < longest <= 40,
             f"longest run of the name in the output: {longest}")

R.section("what still parses")
for label, binpath in backends:
    rc, out = check("protocol Shape {\n    - (Float) area\n    - (Bool) fits:(Float)w in:(Float)h\n}\n"
                    "enum Kind {\n    circle: { Float radius; }\n    square\n}\n", binpath)
    R.record(f"{label}: a protocol of instance signatures and an enum with associated values",
             rc == 0, out[-500:])

sys.exit(R.finish())
