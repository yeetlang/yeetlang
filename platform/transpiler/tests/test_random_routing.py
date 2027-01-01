#!/usr/bin/env python3
"""
test_random_routing.py — transpiler-level checks for Crypto.Random (CRYPTO-1).

Verifies that a program using the CSPRNG `Random` class transpiles and emits the
expected manifest-routed C++ calls, and that the manifest-declared return types
drive type inference (so e.g. `hexToken:` is known to be a String and its
`.length` lowers correctly).

    python3 test_random_routing.py
    python3 test_random_routing.py -v     # show generated C++ on failure
"""

import subprocess, sys, os, tempfile

HERE    = os.path.dirname(os.path.abspath(__file__))
YEETC   = os.path.join(HERE, "..", "yeetc.py")
VERBOSE = "-v" in sys.argv

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from _report import Reporter
from _fixtures import current
R = Reporter("Random routing   (Crypto.Random selectors + inference)")


def emit(src: str):
    """Transpile `src` to C++ via `yeetc emit`; return (ok, cpp_or_error)."""
    yf = tempfile.NamedTemporaryFile(suffix=".yeet", mode="w", delete=False)
    yf.write(current(src)); yf.close()
    cf = tempfile.NamedTemporaryFile(suffix=".cpp", delete=False); cf.close()
    try:
        r = subprocess.run(["python3", YEETC, "emit", yf.name, "-o", cf.name],
                           capture_output=True, text=True)
        if r.returncode != 0:
            return False, r.stdout + r.stderr
        with open(cf.name) as f:
            return True, f.read()
    finally:
        for p in (yf.name, cf.name):
            try: os.unlink(p)
            except OSError: pass


def check(name, src, assertions):
    ok, cpp = emit(src)
    fails = []
    if not ok:
        fails.append(f"transpile failed: {cpp.strip()[-400:]}")
    else:
        for desc, needle in assertions:
            if needle not in cpp:
                fails.append(f"{desc}: expected substring not found -> {needle!r}")
    if fails:
        detail = "\n".join(fails)
        if VERBOSE and ok:
            detail += "\n" + "\n".join("| " + l for l in cpp.splitlines()[-40:])
        R.fail(name, detail)
    else:
        R.ok(name)


PROGRAM = """
import Crypto;
import Bytes;

class App {
    + (void) main {
        Bytes  key   = [Random secureBytes:32];
        Int    nonce = [Random secureInt];
        Int    pick  = [Random secureIntBelow:6];
        String tok   = [Random hexToken:16];
        String id    = [Random uuid4];
        [[Console stdout] writeLine:[[tok length] toString]];
        [[Console stdout] writeLine:[[id length] toString]];
    }
}
"""


def main():
    # 1) Each selector routes to its manifest C++ call template.
    check("secureBytes: routes to Random::secureBytes", PROGRAM,
          [("routed call", "Random::secureBytes((int64_t)32)")])
    check("secureInt routes to Random::secureInt()", PROGRAM,
          [("routed call", "Random::secureInt()")])
    check("secureIntBelow: routes to Random::secureIntBelow", PROGRAM,
          [("routed call", "Random::secureIntBelow((int64_t)6)")])
    check("hexToken: routes to Random::hexToken", PROGRAM,
          [("routed call", "Random::hexToken((int64_t)16)")])
    check("uuid4 routes to Random::uuid4()", PROGRAM,
          [("routed call", "Random::uuid4()")])

    # 2) Manifest return types drive inference: String results expose String
    #    properties, so `.length` lowers to `.size()` rather than a raw member.
    check("String return inference lowers tok.length -> .size()", PROGRAM,
          [("inferred String", "tok.size()")])
    check("String return inference lowers id.length -> .size()", PROGRAM,
          [("inferred String", "id.size()")])

    return R.finish()


if __name__ == "__main__":
    sys.exit(main())
