#!/usr/bin/env python3
"""Differential harness: run ownership analysis on every repo .yeet file with both
the native binary and the Python implementation (given identical collected inputs)
and compare decisions, reasons, notes, and unresolved cycles. Exits nonzero on any
divergence."""
import os, sys, io, contextlib, glob

HERE = os.path.dirname(os.path.abspath(__file__))
REPO = os.path.abspath(os.path.join(HERE, "..", "..", "..", ".."))
sys.path.insert(0, os.path.join(REPO, "platform"))

from transpiler.lexer import Lexer
from transpiler.parser import Parser
from transpiler.codegen import CppCodeGen, _ownership_binary_path, _NativeOwnershipError
from transpiler.ast_nodes import ClassDecl, EnumDecl, ProtocolDecl


def build_cg(prog):
    cg = CppCodeGen()
    for d in prog.declarations:
        if isinstance(d, ClassDecl):    cg.classes[d.name] = d
        elif isinstance(d, EnumDecl):   cg.enums[d.name] = d
        elif isinstance(d, ProtocolDecl): cg.protocols[d.name] = d
    return cg


def snap(cg):
    return {
        "own":     dict(cg._ownership),
        "reasons": dict(cg._ownership_reasons),
        "notes":   sorted(cg._ownership_notes),
        "unres":   sorted(c["label"] for c in cg._unresolved_cycles),
        "edges":   sorted((e["key"], e["src"], e["dst"], e["kind"], e["is_const"])
                          for e in cg._ref_edges),
    }


def main():
    binary = _ownership_binary_path()
    if not binary:
        print("native ownership binary not found; build yeet_ownership first")
        return 2
    files = sorted(glob.glob(os.path.join(REPO, "**", "*.yeet"), recursive=True))
    ok = mism = skip = nerr = 0
    for f in files:
        try:
            src = open(f, encoding="utf-8").read()
            prog = Parser(Lexer(src).tokenize()).parse()
        except Exception:
            skip += 1
            continue
        cg_n = build_cg(prog)
        try:
            with contextlib.redirect_stderr(io.StringIO()):
                cg_n._analyse_ownership_native(prog, binary)
        except _NativeOwnershipError as e:
            nerr += 1
            print(f"NATIVE-ERR {os.path.relpath(f, REPO)}: {e}")
            continue
        cg_p = build_cg(prog)
        with contextlib.redirect_stderr(io.StringIO()):
            cg_p._analyse_ownership_python(prog)
        sn, sp = snap(cg_n), snap(cg_p)
        if sn != sp:
            mism += 1
            print(f"MISMATCH {os.path.relpath(f, REPO)}")
            for k in sn:
                if sn[k] != sp[k]:
                    print(f"    [{k}] native={sn[k]}")
                    print(f"    [{k}] python={sp[k]}")
        else:
            ok += 1
    print(f"\nok={ok} mismatch={mism} native_err={nerr} skipped(parse)={skip} total={len(files)}")
    return 1 if (mism or nerr) else 0


if __name__ == "__main__":
    sys.exit(main())
