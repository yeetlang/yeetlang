#!/usr/bin/env python3
"""
contract_report.py — runs the native wad contract tools T1–T5 (contract v1.0
§3) and prints what they find. It exits 0 whatever it finds (a report), unless
--strict, which makes it the gate: it exits 1 if a tool finds anything or
fails to run. `yeet build-platform` runs the gate after installing the SDK,
over the stdlib, platform/extern and the native test wad, and `yeet wad check`
(T6) over a wad, which `yeet publish` requires (imports step 3-8c; report only
from step 3-3).

    python3 transpiler/tools/contract_report.py                       # T4 needs --sdk for the stdlib
    python3 transpiler/tools/contract_report.py --sdk ~/.yeet/sdk --json report.json
    python3 transpiler/tools/contract_report.py --only T1,T2 path/to/wad
    python3 transpiler/tools/contract_report.py --strict path/to/wad  # the gate (yeet wad check)

T1 check_manifest_schema   R4 schema, R6 contract version
T2 check_native_names      R0 types, R1 names, R4 qualified names and files, R5 release functions, R6 dependencies
T3 check_header_isolation  R3 each header alone and macro prefixes, R5 value types
T4 check_symbols           R1/R2 exported symbols
T5 gen_native_smoke        a smoke program per module
O6 check_manifest_regen    a `generated` manifest still matches its C++ marks (drift guarantee)
L1 check_lane_kinds        a `/// @lane` kind is honest about its C++ (Homelane D7: service locks/atomics/posts, record read-only, handle owns a resource)
K1 check_app_kit           the generated app kit (app_kit/) is a fresh, self-consistent build
N1 check_nullability_docs  a return's documentation agrees with its nullability (`T?` says when nil)
F1 check_feature_tests     every named feature still has its guard test (FAQ Q18.4)
H6 check_blocking          every blocking stdlib selector carries `/// @blocking` (Homelane H6, §6.4)
"""

import argparse
import json
import os
import sys
import time
import traceback

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import native_contract as nc
import check_manifest_schema as t1
import check_native_names as t2
import check_header_isolation as t3
import check_symbols as t4
import gen_native_smoke as t5
import check_manifest_regen as o6
import check_lane_kinds as l1
import check_app_kit_gate as k1
import check_nullability_docs as n1
import check_feature_tests as f1
import check_blocking_gate as h6
import check_boundary_decl as b1

TOOLS = [("T1", t1), ("T2", t2), ("T3", t3), ("T4", t4), ("T5", t5), ("O6", o6), ("L1", l1), ("K1", k1), ("N1", n1), ("F1", f1), ("H6", h6), ("B1", b1)]


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    ap.add_argument("dirs", nargs="*", help="extern directories or wads (default: stdlib, platform/extern, the test wad)")
    ap.add_argument("--sdk", help="an installed SDK (T4 reads its libraries, T5 links against it)")
    ap.add_argument("--only", help="a comma-separated subset of T1,T2,T3,T4,T5,O6,L1,K1,N1,F1,H6,B1")
    ap.add_argument("--json", metavar="FILE", help="also write every finding to FILE as JSON")
    ap.add_argument("--verbose", "-v", action="store_true", help="list every finding")
    ap.add_argument("--strict", action="store_true",
                    help="the gate: exit 1 if a tool finds anything or fails to run")
    ap.add_argument("--jobs", "-j", type=int, help="parallel compiles (default: the CPU count)")
    a = ap.parse_args(argv)
    a.compile = False
    a.module = None
    a.keep = None
    dirs = nc.resolve_dirs(a.dirs)
    only = {t.strip().upper() for t in a.only.split(",")} if a.only else None
    print("Native wad contract — " + ("the gate: any finding fails it (imports step 3-8c)" if a.strict else
                                      "report only (--strict makes it the gate)"))
    print("  over: " + ", ".join(nc.directory_label(d) for d, _ in dirs) + (f"; SDK {a.sdk}" if a.sdk else ""))
    print()
    reports, rows, broken = [], [], []
    for tag, tool in TOOLS:
        if only and tag not in only:
            continue
        t0 = time.time()
        try:
            rep = tool.run(dirs, a)
        except Exception as e:                       # a tool that breaks is itself reported (and fails the gate)
            print(f"{tool.TOOL}: the tool failed: {type(e).__name__}: {e}")
            traceback.print_exc(limit=3)
            rows.append((tool.TOOL, "tool failed", time.time() - t0))
            broken.append(tool.TOOL)
            continue
        rep.print(verbose=a.verbose)
        print()
        reports.append(rep)
        rows.append((tool.TOOL, rep.summary(), time.time() - t0))
    width = max(len(r[0]) for r in rows) if rows else 0
    print("Summary")
    for name, summ, secs in rows:
        print(f"  {name.ljust(width)}  {summ}  ({secs:.0f}s)")
    total = sum(len(r.findings) for r in reports)
    if a.json:
        with open(a.json, "w") as f:
            json.dump({"dirs": [d for d, _ in dirs], "sdk": a.sdk, "reports": [r.as_dict() for r in reports],
                       "failed_tools": broken}, f, indent=2)
        print(f"  written to {a.json}")
    if not a.strict:
        return 0
    if total or broken:
        why = ([f"{total} finding{'s' if total != 1 else ''}"] if total else []) + \
              ([f"{len(broken)} tool{'s' if len(broken) != 1 else ''} failed to run"] if broken else [])
        print(f"\n  ✗ the native wad contract gate fails: {' and '.join(why)}")
        return 1
    print("\n  ✓ the native wad contract gate passes")
    return 0


if __name__ == "__main__":
    sys.exit(main())
