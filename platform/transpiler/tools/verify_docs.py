#!/usr/bin/env python3
"""
verify_docs.py — inspect the O-DESC documentation in the generated manifests.

Three things it answers, per module whose stub is `"generated": true`:
  coverage  — how many routed selectors + properties carry a `description`
  fidelity  — each description appears VERBATIM as a `///` block in the module's
              header (so the harvest didn't mangle or invent text)
  the text  — it prints every selector/property with its description, so you can
              read whether the prose actually describes that selector's behaviour
              (misattribution — right text on the wrong selector — is a semantic
              judgement a machine can't make; reading the table catches it at a glance)

Usage:  python3 platform/transpiler/tools/verify_docs.py [repo_root] [Module.Path ...]
        (no modules named -> every `generated` module)
"""
import glob
import json
import os
import re
import sys

sys.path.insert(0, os.path.dirname(os.path.dirname(os.path.abspath(__file__))))   # platform/transpiler
import platform_dirs  # noqa: E402  — the one list of platform modules (module selection design §3.10)

ROOT = sys.argv[1] if len(sys.argv) > 1 else "."
ONLY = set(sys.argv[2:])
MODULES = os.path.join(ROOT, "platform", "modules")


def header_doc_blocks(src_lines):
    """Every contiguous `///` block in a header, each joined into one string."""
    blocks, cur = set(), []
    for line in src_lines:
        s = line.strip()
        if s.startswith("///"):
            cur.append(s[3:].strip())
        else:
            if cur:
                blocks.add(" ".join(cur).strip())
                cur = []
    if cur:
        blocks.add(" ".join(cur).strip())
    return blocks


def entries(m):
    """(kind, receiver, name, description) for every routed selector and property."""
    for r in m.get("routing", []):
        rt = r.get("receiver_type")
        for s in r.get("selectors", []):
            yield ("sel", rt, s.get("selector"), s.get("description"))
    for t, props in (m.get("properties") or {}).items():
        for p, e in props.items():
            d = e.get("description") if isinstance(e, dict) else None
            yield ("prop", t, p, d)


def main():
    # every PRESENT module: the docs describe the tree's source (module selection design §3.10)
    stubs = [p for r in platform_dirs.present_roots(os.path.join(ROOT, "platform"))
             for p in glob.glob(os.path.join(r, "extern", "*.module.json"))]
    mods = []
    for sp in stubs:
        try:
            stub = json.load(open(sp))
        except (OSError, ValueError):
            continue
        if stub.get("generated") is not True:
            continue
        ext = os.path.dirname(sp)
        man = glob.glob(os.path.join(ext, "manifests", "*.manifest.json"))
        if not man:
            continue
        m = json.load(open(man[0]))
        if ONLY and m.get("path") not in ONLY:
            continue
        # A module's surface can span several headers (UI: ui.h includes widgets.h),
        # and the generator harvests /// from whichever file a decl lives in. Collect
        # doc blocks from the main header AND every cpp.headers entry so fidelity is
        # checked against the same sources the generator read (not just cpp.header).
        cpp = m.get("cpp") or {}
        hdrs = [cpp.get("header")] + list(cpp.get("headers") or [])
        mods.append((m, [os.path.join(ext, h) for h in hdrs if h]))

    if not mods:
        print("No `generated: true` modules found (nothing to verify yet).")
        return 0

    grand_doc = grand_tot = grand_faithful = 0
    for m, hdrs in sorted(mods, key=lambda x: x[0].get("path", "")):
        blocks = set()
        for hdr in hdrs:
            if os.path.exists(hdr):
                blocks |= header_doc_blocks(open(hdr).read().splitlines())
        rows = list(entries(m))
        documented = [r for r in rows if r[3]]
        faithful = [r for r in documented if r[3] in blocks]
        print(f"\n== {m.get('path')} ==  ({len(documented)}/{len(rows)} documented, "
              f"{len(faithful)}/{len(documented)} verbatim-faithful to the header ///)")
        for kind, rt, name, desc in rows:
            tag = "prop " if kind == "prop" else ""
            if desc:
                mark = "✓" if desc in blocks else "✗ NOT IN HEADER"
                print(f"   [{rt}] {tag}{name:26} {mark}  {desc!r}")
            else:
                print(f"   [{rt}] {tag}{name:26} —  (no description)")
        grand_doc += len(documented); grand_tot += len(rows); grand_faithful += len(faithful)

    print(f"\nTOTAL: {grand_doc}/{grand_tot} documented across {len(mods)} generated module(s); "
          f"{grand_faithful}/{grand_doc} verbatim-faithful.")
    bad = grand_doc - grand_faithful
    if bad:
        print(f"  ⚠ {bad} description(s) not found verbatim in their header — investigate (harvest bug?).")
        return 1
    print("  ✓ every description is a verbatim /// block from its header.")
    return 0


if __name__ == "__main__":
    sys.exit(main())
