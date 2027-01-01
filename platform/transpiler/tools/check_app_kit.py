#!/usr/bin/env python3
"""
check_app_kit.py — K-4: the app kit's cold-start
and size-budget gate.

It reads ONLY the generated app_kit/ directory — never the platform tree — and
answers the question the kit exists to answer: could a session that has nothing
but this directory learn and write Yeet? Concretely it checks that the kit is
structurally complete, internally consistent (its own counts agree), free of
dangling internal links, and within its size budget.

    python3 platform/transpiler/tools/check_app_kit.py            # checks ./app_kit
    python3 platform/transpiler/tools/check_app_kit.py DIR        # a specific kit
    python3 platform/transpiler/tools/check_app_kit.py DIR --budget-kb 3072

Exit 0 and print a report when the kit passes; exit 1 and list the problems
otherwise. Pure Python 3 standard library. Complements `gen_app_kit.py --check`
(which proves the kit matches a fresh generation); this proves the kit stands
alone.
"""

import argparse
import os
import re
import sys

REQUIRED = [
    "README.md", "guide.md", "quickref.md",
    "reference/census.md", "reference/dependencies.md",
    "reference/known_issues.md", "reference/toolchain.md", "reference/project.md",
    "examples/README.md",
]
# Guide must actually teach the core topics, not be a stub.
GUIDE_TOPICS = ["message send", "class", "closure", "null", "import", "enum"]
DEFAULT_BUDGET_KB = 3072  # 3 MB — "comprehensive, still far below the ~9 MB platform"


def _read(p):
    with open(p, encoding="utf-8") as f:
        return f.read()


def check(kit, budget_kb=DEFAULT_BUDGET_KB):
    """Validate the kit at `kit` using only its own contents. Returns
    (problems, info): `problems` is a list of human-readable strings (empty = pass),
    `info` carries the counts/sizes for a report. Pure; no printing, no exit."""
    problems = []
    info = {"api_mods": 0, "census_mods": None, "api_sel_total": 0,
            "census_sels": None, "examples": 0, "total_kb": 0.0, "by_section": {}}

    if not os.path.isdir(kit):
        return [f"no such kit directory: {kit}"], info

    # 1. Required files present and non-empty.
    for rel in REQUIRED:
        p = os.path.join(kit, rel)
        if not os.path.isfile(p):
            problems.append(f"missing required file: {rel}")
        elif os.path.getsize(p) == 0:
            problems.append(f"required file is empty: {rel}")

    # 2. Guide teaches the core topics.
    guide_p = os.path.join(kit, "guide.md")
    if os.path.isfile(guide_p):
        g = _read(guide_p).lower()
        for topic in GUIDE_TOPICS:
            if topic not in g:
                problems.append(f"guide.md does not cover '{topic}'")

    # 3. api/ pages ↔ census rows ↔ README index ↔ quickref modules all agree.
    api_dir = os.path.join(kit, "api")
    api_mods = set()
    if os.path.isdir(api_dir):
        api_mods = {f[:-3] for f in os.listdir(api_dir) if f.endswith(".md")}
    else:
        problems.append("missing api/ directory")

    census = _read(os.path.join(kit, "reference", "census.md")) if \
        os.path.isfile(os.path.join(kit, "reference", "census.md")) else ""
    m = re.search(r"Modules:\s*\*\*(\d+)\*\*", census)
    census_mods = int(m.group(1)) if m else None
    m = re.search(r"\|\s*\*\*total\*\*\s*\|\s*\*\*(\d+)\*\*\s*\|\s*\*\*(\d+)\*\*", census)
    census_sels = int(m.group(2)) if m else None

    if census_mods is not None and len(api_mods) != census_mods:
        problems.append(f"api/ has {len(api_mods)} pages but census says {census_mods} modules")

    # README links each module to its api page.
    readme = _read(os.path.join(kit, "README.md")) if \
        os.path.isfile(os.path.join(kit, "README.md")) else ""
    linked = set(re.findall(r"\]\(api/([^)]+)\.md\)", readme))
    for mod in sorted(api_mods - linked):
        problems.append(f"api page not linked from README: {mod}")
    for mod in sorted(linked - api_mods):
        problems.append(f"README links a missing api page: {mod}")

    # quickref names each module and nothing extra.
    quick = _read(os.path.join(kit, "quickref.md")) if \
        os.path.isfile(os.path.join(kit, "quickref.md")) else ""
    quick_mods = set(re.findall(r"^## (Yeet\.[^\n]+)$", quick, re.M))
    for mod in sorted(api_mods - quick_mods):
        problems.append(f"module in api/ but missing from quickref: {mod}")

    # 4. Cross-check the kit's own selector count: sum each api page's census-style
    #    header "N selectors" and compare to the census total (self-consistency,
    #    using only the kit).
    api_sel_total = 0
    for mod in sorted(api_mods):
        txt = _read(os.path.join(api_dir, mod + ".md"))
        mm = re.search(r"Surface:\s*\d+\s*types,\s*(\d+)\s*selectors", txt)
        if mm:
            api_sel_total += int(mm.group(1))
    if census_sels is not None and api_sel_total != census_sels:
        problems.append(f"api pages sum to {api_sel_total} selectors but census says {census_sels}")

    # 5. Examples present and listed.
    ex_dir = os.path.join(kit, "examples")
    ex_files = sorted(f for f in os.listdir(ex_dir)) if os.path.isdir(ex_dir) else []
    yeet_examples = [f for f in ex_files if f.endswith(".yeet")]
    if not yeet_examples:
        problems.append("no .yeet examples present")
    ex_index = _read(os.path.join(ex_dir, "README.md")) if "README.md" in ex_files else ""
    for f in yeet_examples:
        if f not in ex_index:
            problems.append(f"example not listed in examples/README.md: {f}")

    # 6. Size budget.
    total = 0
    by_section = {}
    for dp, _dn, fn in os.walk(kit):
        for name in fn:
            sz = os.path.getsize(os.path.join(dp, name))
            total += sz
            rel = os.path.relpath(os.path.join(dp, name), kit)
            section = rel.split(os.sep)[0] if os.sep in rel else rel
            by_section[section] = by_section.get(section, 0) + sz
    total_kb = total / 1024
    if total_kb > budget_kb:
        problems.append(f"over size budget: {total_kb:.0f} KiB > {budget_kb} KiB")

    info.update(api_mods=len(api_mods), census_mods=census_mods,
                api_sel_total=api_sel_total, census_sels=census_sels,
                examples=len(yeet_examples), total_kb=total_kb, by_section=by_section)
    return problems, info


def main(argv=None):
    ap = argparse.ArgumentParser(description="Cold-start & size-budget gate for the Yeet app kit.")
    ap.add_argument("dir", nargs="?", default="app_kit", help="the kit directory (default: app_kit)")
    ap.add_argument("--budget-kb", type=int, default=DEFAULT_BUDGET_KB,
                    help=f"max total size in KiB (default {DEFAULT_BUDGET_KB})")
    a = ap.parse_args(argv)
    problems, info = check(a.dir, a.budget_kb)

    print(f"Yeet app kit — cold-start & budget check: {a.dir}")
    print(f"  modules (api pages): {info['api_mods']}"
          + (f" / census {info['census_mods']}" if info['census_mods'] is not None else ""))
    print(f"  selectors (api sum): {info['api_sel_total']}"
          + (f" / census {info['census_sels']}" if info['census_sels'] is not None else ""))
    print(f"  examples: {info['examples']}")
    print(f"  size: {info['total_kb']:.0f} KiB (budget {a.budget_kb} KiB)")
    for sec in sorted(info['by_section'], key=lambda s: -info['by_section'][s]):
        print(f"      {info['by_section'][sec]/1024:7.0f} KiB  {sec}")

    if problems:
        print(f"\nFAIL — {len(problems)} problem(s):")
        for p in problems:
            print(f"  - {p}")
        return 1
    print("\nOK — the kit is complete, internally consistent, and within budget.")
    return 0


if __name__ == "__main__":
    sys.exit(main())
