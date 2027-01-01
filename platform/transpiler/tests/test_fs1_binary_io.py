#!/usr/bin/env python3
"""
test_fs1_binary_io.py — FS-1: structural checks on generated C++ for the
binary File surface (readAllBytes, readBytes:, writeBytes:, appendBytes:) and
the matching text append methods (append:, appendLine:).

A small Yeet program is transpiled and the emitted C++ is checked for the
expected routed instance calls — same approach as test_cpp_analysis.py.

    python3 test_fs1_binary_io.py
    python3 test_fs1_binary_io.py -v       # show emitted C++ on failure
"""

import subprocess, sys, os, tempfile

VERBOSE = "-v" in sys.argv

YEETC = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "yeetc.py")

PROGRAM = """\
import OS;
import Bytes;

class App {
    + (void) main {
        File out = [File openForWriting:"/tmp/fs1_xpile.bin"];
        [out writeBytes:[Bytes fromString:"hi"]];
        [out close];

        File ap = [File openForAppending:"/tmp/fs1_xpile.bin"];
        [ap appendBytes:[Bytes fromString:"yo"]];
        [ap append:"txt"];
        [ap appendLine:"ln"];
        [ap close];

        File f = [File open:"/tmp/fs1_xpile.bin"];
        Bytes all   = [f readAllBytes];
        Bytes chunk = [f readBytes:4096];
        [f close];

        [[Console stdout] writeLine:[[all count] toString]];
        [[Console stdout] writeLine:[[chunk count] toString]];
    }
}
"""


sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from _fixtures import current  # noqa: E402

def emit_cpp(src: str):
    yf = tempfile.NamedTemporaryFile(suffix=".yeet", mode="w", delete=False)
    yf.write(current(src)); yf.close()
    cf = tempfile.NamedTemporaryFile(suffix=".cpp", delete=False); cf.close()
    try:
        r = subprocess.run(["python3", YEETC, "emit", yf.name, "-o", cf.name],
                           capture_output=True, text=True)
        if r.returncode != 0:
            return False, r.stderr
        with open(cf.name) as f:
            return True, f.read()
    finally:
        for p in (yf.name, cf.name):
            try: os.unlink(p)
            except OSError: pass


# Each check: (label, substring that must appear in the emitted C++).
# These assert the selectors route to the right instance calls — and that the
# read-open selector is `open:` (NOT a non-existent File::openForReading).
EXPECTED = [
    ("writeBytes routes to ->writeBytes(",   "->writeBytes("),
    ("appendBytes routes to ->appendBytes(", "->appendBytes("),
    ("append routes to ->append(",           "->append("),
    ("appendLine routes to ->appendLine(",   "->appendLine("),
    ("readAllBytes routes to ->readAllBytes(", "->readAllBytes("),
    ("readBytes routes to ->readBytes(",     "->readBytes("),
    ("read-open uses File::open (not openForReading)", "File::open("),
    ("readAllBytes result typed as Bytes",   "Bytes all = "),
]

FORBIDDEN = [
    ("no File::openForReading (selector is open:)", "File::openForReading("),
]


def main():
    sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
    from _report import Reporter
    R = Reporter("FS-1 binary file I/O   (binary File surface routing)")

    ok, cpp = emit_cpp(PROGRAM)
    if not ok:
        R.fail("emit C++", cpp[:400])
        sys.exit(R.finish())
    R.info(f"emitted {len(cpp.splitlines())} lines")

    for label, needle in EXPECTED:
        R.record(label, needle in cpp, f"missing: {needle!r}")
    for label, needle in FORBIDDEN:
        R.record(label, needle not in cpp, f"found forbidden: {needle!r}")

    if R.n_failed and VERBOSE:
        R.info("--- emitted C++ ---")
        for l in cpp.splitlines():
            R.info(l)

    sys.exit(R.finish())


if __name__ == "__main__":
    main()
