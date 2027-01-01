#!/usr/bin/env python3
"""
test_udp_socket.py — Transpiler routing checks for NET-2 (UDPSocket / Datagram).

Verifies that a Yeet program using UDPSocket and Datagram:
  - transpiles cleanly,
  - emits the manifest-routed C++ calls for each selector,
  - resolves Datagram property accessors (d.bytes / d.host / d.port) as VALUES
    (e.g. an Int port used as a message receiver -> yeet_int_toString, not ->).

Mirrors the compile-and-assert harness used by test_codegen.py: shells out to
`yeetc.py emit` and pattern-matches the generated C++.
"""

import os
import re
import subprocess
import sys
import tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
YEETC = os.path.join(HERE, "..", "yeetc.py")


sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from _fixtures import current  # noqa: E402

def emit(src: str):
    yf = tempfile.NamedTemporaryFile(suffix=".yeet", mode="w", delete=False)
    yf.write(current(src)); yf.close()
    cf = tempfile.NamedTemporaryFile(suffix=".cpp", delete=False); cf.close()
    try:
        r = subprocess.run(
            ["python3", YEETC, "emit", yf.name, "-o", cf.name],
            capture_output=True, text=True,
        )
        if r.returncode != 0:
            return False, r.stdout + r.stderr
        with open(cf.name) as f:
            return True, f.read()
    finally:
        for p in (yf.name, cf.name):
            try: os.unlink(p)
            except OSError: pass


PROGRAM = """\
import Sockets;
import Bytes;

class App {
    + (void) main {
        UDPSocket rx = [UDPSocket boundToHost:"0.0.0.0" port:9000];
        UDPSocket tx = [UDPSocket new];

        Bytes payload = [Bytes fromString:"hello"];
        Int sent = [tx sendBytes:payload toHost:"127.0.0.1" port:9000];

        Datagram d = [rx receive];
        Bytes got = d.bytes;
        String h  = d.host;
        Int p     = d.port;
        [[Console stdout] writeLine:[d.port toString]];

        Datagram d2 = [rx receiveMax:2048];

        [rx close];
        [tx close];
    }
}
"""

# (description, regex that must appear in the emitted C++)
CHECKS = [
    ("UDPSocket boundToHost: static routes",     r"UDPSocket::boundToHost\("),
    ("UDPSocket new -> makeNew static routes",   r"UDPSocket::makeNew\(\)"),
    ("sendBytes:toHost:port: routes (ptr ->)",   r"->sendBytes\("),
    ("receive routes (ptr ->)",                  r"->receive\(\)"),
    ("receiveMax: routes (ptr ->)",              r"->receiveMax\("),
    ("close routes (ptr ->)",                    r"->close\(\)"),
    ("Datagram declared as a value object",      r"\bDatagram\s+d\s*="),
    ("d.bytes property access (value, dot)",     r"\bd\.bytes\b"),
    ("d.host property access (value, dot)",      r"\bd\.host\b"),
    ("d.port property access (value, dot)",      r"\bd\.port\b"),
    # The key value-object inference check: Int port as a message receiver must
    # use the Int value path, NOT pointer-style d.port->toString().
    ("d.port typed as Int (value toString)",     r"yeet_int_toString\(d\.port\)"),
    ("no pointer-deref on the Int property",     None),  # special-cased below
]


def main():
    sys.path.insert(0, HERE)
    from _report import Reporter
    R = Reporter("UDP sockets (NET-2)   (UDPSocket/Datagram routing + value props)")

    ok, cpp = emit(PROGRAM)
    if not ok:
        R.fail("transpile UDP program", cpp[:1200])
        sys.exit(R.finish())

    for desc, pat in CHECKS:
        if desc == "no pointer-deref on the Int property":
            R.record(desc, re.search(r"d\.port->", cpp) is None,
                     "found 'd.port->' (Int treated as pointer)")
            continue
        R.record(desc, bool(re.search(pat, cpp, re.MULTILINE)),
                 f"pattern {pat!r} not found")

    sys.exit(R.finish())


if __name__ == "__main__":
    main()
