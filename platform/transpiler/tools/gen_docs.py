#!/usr/bin/env python3
"""
gen_docs.py — derive reference docs from the source of truth, so they cannot
drift silently. Each generated artifact is written from the code it describes;
the gate (test_docs_sync.py) regenerates and diffs, the app-kit K1 pattern.

Artifacts:
  * docs/yeet_value_abi.md — the Value representation and the native boundary
    helpers, from yeet_core_value.h + codegen_messages._BOUNDARY_ARG.

    python3 gen_docs.py --check     # regenerate in memory, diff against disk (exit 1 on drift)
    python3 gen_docs.py --write     # (re)write the files
"""

import argparse
import difflib
import os
import re
import sys

_HERE = os.path.dirname(os.path.abspath(__file__))
_TRANSPILER = os.path.dirname(_HERE)
_PLATFORM = os.path.dirname(_TRANSPILER)
_REPO = os.path.dirname(_PLATFORM)
if _PLATFORM not in sys.path:
    sys.path.insert(0, _PLATFORM)

VALUE_H = os.path.join(_PLATFORM, "modules", "Yeet.Core", "extern", "yeet_core_value.h")
ABI_MD = os.path.join(_REPO, "docs", "yeet_value_abi.md")


def _read(p):
    with open(p, encoding="utf-8") as f:
        return f.read()


def value_abi_facts():
    """Everything the ABI doc states, read from the header and codegen."""
    h = _read(VALUE_H)
    m = re.search(r"enum class Tag\s*:\s*\w+\s*\{([^}]*)\}", h)
    if not m:
        raise SystemExit("gen_docs: Value::Tag enum not found in yeet_core_value.h")
    tags, code = [], 0
    for part in m.group(1).split(","):
        part = part.strip()
        if not part:
            continue
        name, _, explicit = part.partition("=")
        name = name.strip()
        if explicit.strip():
            code = int(explicit.strip())
        tags.append((name, code))
        code += 1
    ksmall = re.search(r"kSmallMax\s*=\s*(\d+)", h)
    size = re.search(r"static_assert\(sizeof\(Value\)\s*==\s*(\d+)", h)
    declared = set(re.findall(r"\b(yeet_arg_\w+)\s*\(", h))
    from transpiler.codegen_messages import _BOUNDARY_ARG
    for helper in _BOUNDARY_ARG.values():
        if helper not in declared:
            raise SystemExit(f"gen_docs: boundary helper {helper} (codegen) is not declared in yeet_core_value.h")
    return {
        "tags": tags,
        "kSmallMax": int(ksmall.group(1)) if ksmall else None,
        "size": int(size.group(1)) if size else None,
        "boundary": dict(_BOUNDARY_ARG),
    }


def render_value_abi():
    f = value_abi_facts()
    L = []
    L.append("<!-- GENERATED FILE — do not edit by hand.")
    L.append("     Written by platform/transpiler/tools/gen_docs.py from")
    L.append("     platform/modules/Yeet.Core/extern/yeet_core_value.h and")
    L.append("     platform/transpiler/codegen_messages.py (_BOUNDARY_ARG).")
    L.append("     Regenerate: python3 platform/transpiler/tools/gen_docs.py --write -->")
    L.append("")
    L.append("# Yeet Value ABI")
    L.append("")
    L.append("Every Yeet primitive, and every nullable or untyped value, is carried at runtime as a")
    L.append("single tagged `::Yeet::Core::Value` (`yeet_core_value.h`). A declared object stays a")
    L.append("`shared_ptr<T>` and a typed primitive collection stays its raw `vector<T>`; everything")
    L.append("else is a `Value`. This file is generated from the header and codegen, so it cannot")
    L.append("drift from the implementation — it is informative, not a versioned part of any contract.")
    L.append("")
    L.append("## Representation")
    L.append("")
    L.append(f"- `sizeof(Value)` is **{f['size']} bytes**.")
    L.append(f"- The inline-string limit `kSmallMax` is **{f['kSmallMax']} bytes**: a `String` of")
    L.append(f"  ≤ {f['kSmallMax']} bytes is stored inline (tag `SmallString`); a longer one is heap-backed (tag `String`).")
    L.append("")
    L.append("## Tags (`Value::Tag`)")
    L.append("")
    L.append("| Tag | Code |")
    L.append("|-----|------|")
    for name, code in f["tags"]:
        L.append(f"| `{name}` | {code} |")
    L.append("")
    L.append("## Native boundary helpers")
    L.append("")
    L.append("A Yeet value crossing into a native route is converted by the route's declared")
    L.append("`param_types` (contract **R8**, checked by **B1** `check_boundary_decl`). Each primitive")
    L.append("form maps to exactly one helper, declared in `yeet_core_value.h`:")
    L.append("")
    L.append("| Yeet type | Boundary helper |")
    L.append("|-----------|-----------------|")
    for ytype, helper in f["boundary"].items():
        L.append(f"| `{ytype}` | `{helper}` |")
    L.append("")
    return "\n".join(L) + "\n"


ARTIFACTS = {ABI_MD: render_value_abi}


def main(argv):
    ap = argparse.ArgumentParser()
    g = ap.add_mutually_exclusive_group(required=True)
    g.add_argument("--check", action="store_true", help="regenerate and diff; exit 1 on drift")
    g.add_argument("--write", action="store_true", help="write the generated files")
    args = ap.parse_args(argv)
    drift = False
    for path, render in ARTIFACTS.items():
        want = render()
        rel = os.path.relpath(path, _REPO)
        if args.write:
            with open(path, "w", encoding="utf-8") as fh:
                fh.write(want)
            print(f"  wrote {rel}")
        else:
            have = _read(path) if os.path.exists(path) else ""
            if have != want:
                drift = True
                print(f"  DRIFT {rel} — regenerate with gen_docs.py --write")
                sys.stdout.writelines(difflib.unified_diff(
                    have.splitlines(True), want.splitlines(True),
                    fromfile=rel + " (on disk)", tofile=rel + " (from source)"))
            else:
                print(f"  ok {rel}")
    return 1 if drift else 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
