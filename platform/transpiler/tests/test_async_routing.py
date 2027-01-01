#!/usr/bin/env python3
"""
test_async_routing.py — Transpiler routing checks for ASYNC-1 readiness on Socket.

Verifies a Yeet program using the readiness selectors:
  - transpiles cleanly,
  - lowers do-block handlers to C++ lambdas via the manifest closure_args route,
  - VALUE-captures (`[c]`, not `[&c]`) inside async handlers (survives off-stack),
  - emits explicit by-value lambda params (Bytes / ::std::shared_ptr<Socket>, in
    full since imports step 3-6b) so
    they bind to the stored std::function signatures.

Mirrors test_udp_socket.py: shells out to `yeetc.py emit` and pattern-matches.
"""

import os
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


SRC = """
import Sockets;
import EventLoop;
import Bytes;

class EchoServer {
    + (void) main {
        Socket srv = [Socket listenOnPort:9090];
        [srv onConnection:@(Socket)c do:{
            [c onReadable:@(Bytes)data with:<c> do:{
                [c writeBytes:data];
            }];
        }];
    }
}
"""


def main():
    sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
    from _report import Reporter, without_nil_checks
    R = Reporter("Async routing   (ASYNC-1 readiness handler routing)")

    ok, cpp = emit(SRC)
    if not ok:
        R.fail("emit", cpp)
        return R.finish()
    # P2-7 wraps a native-ptr send in ::Yeet::Core::yeet_nn(recv, ...); these checks are
    # about the routing, so read the text with the null check stripped.
    cpp = without_nil_checks(cpp)

    checks = [
        ("onConnection routes to ->onConnection(",      "->onConnection(" in cpp),
        ("onConnection param is by-value shared_ptr",   "::std::shared_ptr<::Yeet::Net::Sockets::Socket> c" in cpp),
        ("onReadable routes to ->onReadable(",          "->onReadable(" in cpp),
        ("onReadable param is by-value Bytes",          "Bytes data" in cpp),
        ("async handler VALUE-captures c ([c])",        "[c](::Yeet::Core::Bytes data)" in cpp),
        ("does NOT reference-capture c ([&c])",         "[&c]" not in cpp),
        ("writeBytes routes through the connection",    "c->writeBytes(data)" in cpp),
    ]

    for label, ok_ in checks:
        R.record(label, ok_)

    return R.finish()


if __name__ == "__main__":
    sys.exit(main())
