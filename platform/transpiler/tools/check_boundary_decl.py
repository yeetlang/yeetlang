#!/usr/bin/env python3
"""check_boundary_decl.py — B1: every native route declares the types it takes
(Onevalue phase 6: the module boundary is generated from the manifest).

Since phase 6 a route whose manifest entry carries `param_types` gets each argument
through the declared seam — `yeet_arg_int(x)`, `yeet_arg_string(s)` (a view, no
promotion), `yeet_arg_opt_int(x)` … — chosen by the DECLARED Yeet type, never by C++
overload resolution. A route without `param_types` still works, through the implicit
conversions on Value, but nothing can check it and a native overloaded on number
types is ambiguous until a program hits it (`[Math abs:]` was found by a demo).

Phase 6 landed incrementally against a committed baseline (boundary_baseline.json)
that could only shrink; it reached zero and the baseline is retired.
This tool now refuses any argument-taking route without `param_types`:

  undeclared  a route takes arguments and declares no param_types. Declare them —
              in the module.json for a sugar route, or let gen_manifest.py read them
              off the C++ signature for a YEET_API member, a YEET_SET setter or a
              constructor-with-args — then regenerate the manifest.

A route with no `:` in its selector takes nothing and is not counted. Closure slots
(`closure_args`), type-argument slots (`type_args`) and the slots an `as_string` /
`as_double` entry already converts are declared by those keys and are not counted
either; a `null` in param_types declares a slot as opaque (passes as it is).

Run standalone (`python3 check_boundary_decl.py`) or through contract_report.py (B1).
"""
import json
import os
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import native_contract as nc  # noqa: E402

TOOL = "B1 check_boundary_decl"
TITLE = "every argument-taking native route declares its param_types (the boundary is generated from them)"
RULES = {
    "undeclared": "an argument-taking route declares no param_types — declare them (module.json, or the generator reads a YEET_API signature) and regenerate the manifest",
}


def undeclared_routes(mod):
    """[(receiver, selector)] of the manifest's argument-taking routes with no param_types
    and no other declaration of their slots."""
    out = []
    for r in mod.m.get("routing") or []:
        if r.get("doc_only"):
            continue
        t = r.get("receiver_type")
        for s in r.get("selectors") or []:
            sel = s.get("selector") or ""
            n = sel.count(":")
            if n == 0:
                continue
            if s.get("param_types"):
                continue
            declared = set((s.get("closure_args") or {}).keys())
            declared |= {str(i) for i in (s.get("type_args") or [])}
            declared |= {str(i) for i in (s.get("as_string") or [])}
            declared |= {str(i) for i in (s.get("as_double") or [])}
            if s.get("spread_arg") is not None:
                declared.add(str(s.get("spread_arg")))
            if len(declared) >= n:
                continue
            out.append((t, sel))
    return out


def _is_platform_run(dirs):
    roots = [os.path.abspath(nc.MODULES)]
    for d, _origin in dirs:
        ad = os.path.abspath(d)
        if any(ad == r or ad.startswith(r + os.sep) for r in roots):
            return True
    return False


def run(dirs, a):
    rep = nc.Report(TOOL, TITLE, RULES)
    if not _is_platform_run(dirs):
        rep.skip("boundary declarations", "not a platform run (no platform modules in scope)")
        return rep
    mods, errors = nc.load_modules(dirs)
    for d, f, msg in errors:
        rep.skip(f, f"not valid JSON ({msg}); T1 reports it")
    total_routes = total_undeclared = 0
    for mod in mods:
        rep.checked.append(mod.name)
        und = undeclared_routes(mod)
        total_undeclared += len(und)
        for r in mod.m.get("routing") or []:
            for s in r.get("selectors") or []:
                total_routes += (s.get("selector") or "").count(":") > 0
        for t, sel in und:
            rep.add("undeclared", mod.name, f"{t} {sel}: no param_types")
    rep.note(f"{total_routes} argument-taking routes, {total_undeclared} without param_types")
    return rep


if __name__ == "__main__":
    import argparse
    ap = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    ap.add_argument("dirs", nargs="*")
    a = ap.parse_args()
    a.sdk = None
    report = run(nc.resolve_dirs(a.dirs), a)
    report.print(verbose=True)
    sys.exit(1 if report.findings else 0)
