#!/usr/bin/env python3
"""
check_symbols.py — T4 of the native wad contract (v1.0 §3): every strong
symbol a module's compiled code defines is either `extern "C"` with the
module's C prefix (R1, R2) or C++ inside the module's namespace (R1).

    python3 transpiler/tools/check_symbols.py --sdk ~/.yeet/sdk     # the SDK's libraries, and the test wad
    python3 transpiler/tools/check_symbols.py path/to/wad           # a wad: compiles its sources
    python3 transpiler/tools/check_symbols.py --compile             # compile every module's sources (slow)

Where the objects come from: a module built into the SDK (the stdlib,
platform/extern) is read from `<sdk>/lib/lib<lib>.a`, for the module and each
variant; a wad's sources are compiled (`g++ -c`), as an app build compiles
them. Without --sdk, the stdlib and platform/extern are skipped unless
--compile is given.

`nm -g --defined-only` lists the defined external symbols; weak ones (inline
functions, template instances) are left out. C++ names are demangled.

Rules reported (one finding per module, library and kind, with the count):
  R1.symbols/yeet-flat     C++ in ::Yeet but not in the module's namespace (before R1)
  R1.symbols/other-module  C++ in another module's namespace
  R1.symbols/std           C++ in ::std (e.g. a specialisation defined out of line)
  R1.symbols/global        C++ outside any namespace
  R1.symbols/foreign       C++ in a namespace that is no module's
  R2.c-prefix              an unmangled symbol without the module's C prefix
Exit status 1 if there are findings.
"""

import os
import re
import shutil
import subprocess
import sys
import tempfile
from concurrent.futures import ThreadPoolExecutor

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import native_contract as nc
import check_header_isolation as t3

TOOL = "T4 check_symbols"
TITLE = "R1/R2 exported symbols: the module's namespace or its C prefix"
RULES = {
    "R1.symbols/yeet-flat": "C++ symbols in ::Yeet, not the module's namespace (before R1)",
    "R1.symbols/other-module": "C++ symbols in another module's namespace",
    "R1.symbols/std": "C++ symbols in ::std",
    "R1.symbols/global": "C++ symbols outside any namespace",
    "R1.symbols/foreign": "C++ symbols in a namespace that is no module's",
    "R2.c-prefix": "unmangled symbols without the module's C prefix",
}
STRONG = set("TDBRCGSAI")
_SPECIAL = re.compile(r"^(?:vtable for |typeinfo for |typeinfo name for |VTT for |construction vtable for |"
                      r"guard variable for |non-virtual thunk to |virtual thunk to |covariant return thunk to |"
                      r"TLS init function for |TLS wrapper function for |transaction clone for |"
                      r"reference temporary #\d+ for )+")
_OPERATORS = ["operator<<=", "operator>>=", "operator<=>", "operator<<", "operator>>", "operator<=",
              "operator>=", "operator->*", "operator->", "operator<", "operator>", "operator()"]


def defined_symbols(path):
    """[(symbol, type)] for the strong external symbols an object or archive defines."""
    r = subprocess.run(["nm", "-g", "--defined-only", "-P", path], capture_output=True, text=True)
    out = []
    for line in r.stdout.splitlines():
        parts = line.split()
        if len(parts) < 2 or line.endswith(":"):
            continue
        name, kind = parts[0], parts[1]
        if kind in STRONG:
            out.append((name, kind))
    return out


def demangle(names):
    if not names:
        return {}
    r = subprocess.run(["c++filt"], input="\n".join(names) + "\n", capture_output=True, text=True)
    return dict(zip(names, r.stdout.splitlines()))


def _strip_templates(s):
    out, depth = [], 0
    for ch in s:
        if ch == "<":
            depth += 1
        elif ch == ">":
            depth = max(0, depth - 1)
        elif depth == 0:
            out.append(ch)
    return "".join(out)


def entity(demangled):
    """The qualified name of what a demangled symbol defines, without template
    arguments, parameters or a return type ('Yeet::File::exists')."""
    s = _SPECIAL.sub("", demangled)
    for i, op in enumerate(_OPERATORS):
        s = s.replace(op, f"operator@{i}@")
    s = re.sub(r"\[abi:\w+\]", "", _strip_templates(s))
    depth, cut = 0, len(s)
    for i, ch in enumerate(s):                     # the parameter list starts at the first top-level '('
        if ch == "(":
            if depth == 0:
                cut = i
                break
            depth += 1
        elif ch == ")":
            depth -= 1
    s = s[:cut].strip()
    if " " in s:                                   # a return type in front (function templates)
        s = s.rsplit(" ", 1)[-1]
    return re.sub(r"operator@(\d+)@", lambda m: _OPERATORS[int(m.group(1))], s)


def classify(sym, demangled, mod, index):
    """(rule or None, shown name)."""
    if not sym.startswith("_Z"):
        return (None if sym.startswith(mod.c_prefix) else "R2.c-prefix"), sym
    name = entity(demangled)
    q = "::" + name
    owner = index.namespace_module(q)
    if owner is mod:
        return None, demangled
    if owner is not None:
        return "R1.symbols/other-module", demangled
    first = name.split("::", 1)[0]
    if "::" not in name:
        return "R1.symbols/global", demangled
    if first == "std":
        return "R1.symbols/std", demangled
    if first == "Yeet":
        return "R1.symbols/yeet-flat", demangled
    return "R1.symbols/foreign", demangled


def compile_sources(mod, variant, work):
    """Objects for a module's sources (or a variant's), compiled as an app
    build compiles a wad's. Returns ([object paths], error or None)."""
    srcs = (mod.variants.get(variant) or {}).get("sources") if variant else mod.cpp.get("sources")
    objs = []
    for s in srcs or []:
        obj = os.path.join(work, f"{mod.base or mod.key}_{variant or 'main'}_{os.path.splitext(s)[0]}.o")
        r = subprocess.run(["g++", "-std=c++17", "-c", mod.file_path(s), "-o", obj] + t3.include_flags(mod),
                           capture_output=True, text=True, timeout=900)
        if r.returncode != 0:
            return objs, f"{s} doesn't compile: {t3.first_errors(r.stderr)}"
        objs.append(obj)
    return objs, None


def run(dirs, args=None):
    rep = nc.Report(TOOL, TITLE, RULES)
    sdk = getattr(args, "sdk", None)
    compile_all = getattr(args, "compile", False)
    mods, errors = nc.load_modules(dirs)
    for d, fname, msg in errors:
        rep.skip(f"{nc.directory_label(d)}/{fname}", f"not valid JSON ({msg})")
    seen = {os.path.realpath(m.manifest_path) for m in mods}
    index = nc.NameIndex(mods + [m for m in nc.platform_modules() if os.path.realpath(m.manifest_path) not in seen])
    ui_ok = t3.has_ui_deps()
    work = tempfile.mkdtemp(prefix="yeet_t4_")
    totals = {"symbols": 0, "own": 0, "libs": 0}
    try:
        jobs = []
        for mod in mods:
            rep.checked.append(mod.name)
            for variant, lib in mod.libs():
                label = f"{mod.name}" + (f" ({variant})" if variant else "")
                if mod.origin == "wad" or (compile_all and not sdk):
                    if mod.needs_ui_libs() and not ui_ok:
                        rep.skip(label, "the XCB/Blend2D headers aren't installed")
                        continue
                    jobs.append((mod, variant, f"{variant} sources" if variant else "sources", None))
                elif sdk:
                    a = os.path.join(sdk, "lib", f"lib{lib}.a")
                    if os.path.exists(a):
                        jobs.append((mod, variant, os.path.basename(a), [a]))
                    else:
                        rep.skip(label, f"lib{lib}.a isn't in the SDK")
                else:
                    rep.skip(label, "no --sdk (or --compile) to read its objects from")

        def one(job):
            mod, variant, label, objs = job
            err = None
            if objs is None:
                objs, err = compile_sources(mod, variant, work)
            syms = []
            for o in objs:
                syms += defined_symbols(o)
            return mod, label, objs, syms, err

        workers = getattr(args, "jobs", None) or max(2, os.cpu_count() or 2)
        with ThreadPoolExecutor(max_workers=workers) as pool:
            results = list(pool.map(one, jobs))
        dem = demangle(sorted({s for _, _, _, syms, _ in results for s, _ in syms if s.startswith("_Z")}))
        for mod, label, objs, syms, err in results:
            if err:
                rep.skip(label, err)
                continue
            totals["libs"] += 1
            groups = {}
            for s, _k in syms:
                rule, shown = classify(s, dem.get(s, s), mod, index)
                totals["symbols"] += 1
                if rule is None:
                    totals["own"] += 1
                    continue
                groups.setdefault(rule, []).append(shown if not s.startswith("_Z") else entity(shown))
            for rule, names in sorted(groups.items()):
                eg = ", ".join(sorted(set(names))[:3])
                rep.add(rule, mod.name, f"{label}: {len(names)} symbol{'s' if len(names) != 1 else ''} (e.g. {eg})")
    finally:
        shutil.rmtree(work, ignore_errors=True)
    rep.note(f"{totals['symbols']} strong symbols in {totals['libs']} libraries or source sets; "
             f"{totals['own']} in their module's namespace or with its C prefix")
    return rep


if __name__ == "__main__":
    sys.exit(nc.main_for(run, __doc__.split("\n\n")[0], [
        (("--sdk",), {"help": "an installed SDK: read the stdlib's and platform/extern's libraries from <sdk>/lib"}),
        (("--compile",), {"action": "store_true", "help": "without --sdk: compile every module's sources (slow)"}),
        (("--jobs", "-j"), {"type": int, "help": "parallel jobs (default: the CPU count)"}),
    ]))
