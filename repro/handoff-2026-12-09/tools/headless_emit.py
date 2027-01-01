#!/usr/bin/env python3
"""Emit the headless-variant C++ for a Yeet entry file.
Usage: headless_emit.py <platform/transpiler dir> <entry.yeet> <out.cpp>"""
import contextlib, io, os, sys

tdir, entry, out = sys.argv[1], os.path.abspath(sys.argv[2]), sys.argv[3]
sys.path.insert(0, tdir)
import yeetc  # noqa: E402

os.chdir(os.path.dirname(entry))
buf = io.StringIO()
with contextlib.redirect_stderr(buf), contextlib.redirect_stdout(buf):
    _source, _, _cg, cpp, _imported = yeetc._parse_and_codegen(entry, headless=True)
with open(out, "w") as f:
    f.write(cpp)
print("wrote", out)
