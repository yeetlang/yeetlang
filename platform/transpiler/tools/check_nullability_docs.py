#!/usr/bin/env python3
"""
check_nullability_docs.py — N1 of the build-platform gate: a selector's or
property's documentation agrees with its return nullability.

Since the null-safety rollout (docs/yeet_null_safety_design_v0_1.md, Option A)
every manifest's `returns` is derived from the C++ type: `T?` is a bare
shared_ptr / std::optional return (may be nil), `T` is a NonNull<T> / value
return (never nil). The C++ doc comment, which becomes the manifest and app-kit
`description`, is written by hand — so it can silently disagree with the type
it sits on. This tool keeps the two in step:

  undeclared  a `T?` return whose description never says it can be nil. A caller
              reading the docs would not know to handle nil. Fix: say when —
              "…, or nil when the key is absent."
  contradicts a non-optional return whose description claims a nil result
              ("or nil", "nil on failure"). Either the C++ return is wrong (it
              really can be null — unwrap the NonNull / fix the type) or the doc
              is stale (the function throws now). Fix whichever is true.

What counts as a nil claim is a small fixed vocabulary — a nil word (`nil`,
`null`) used as a RESULT: "or nil", "returns nil", "nil if/when/on/for/unless/
otherwise/at/once/until/while", or a description that starts with the word.
Mentions of null as a VALUE ("a null leaf", "when the address is null", "the
null Pointer") are not claims. A negated claim ("never nil", "non-null") is
removed before matching ("never nil", "never returns null", "non-null"), so
"…; never nil" on a `T` return is fine (and is not a claim on a `T?`). Only `nil`/`null` are recognised — the Yeet docs say
"nil"; `None` is Python and is not a claim.

Pure Python, no clang: it reads the committed manifests, so it runs anywhere.
It plugs into contract_report.py like T1–T5, O6 and K1 (a `run(dirs, a)`
returning a native_contract.Report). It is a PLATFORM check: it runs when the
gate is over the platform's own modules (build-platform) and is a no-op for a
third-party `yeet wad check`, whose manifests are hand-authored and whose
prose is the author's business.

    python3 transpiler/tools/check_nullability_docs.py            # the platform's modules
    python3 transpiler/tools/contract_report.py --only N1 -v
"""

import os
import re
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import native_contract as nc

TOOL = "N1 check_nullability_docs"
TITLE = "a return's documentation agrees with its nullability (T? says when it is nil; T never claims nil)"
RULES = {
    "undeclared": "a `T?` return whose description never says it can be nil — add \"…, or nil when …\"",
    "contradicts": "a non-optional return whose description claims a nil result — fix the C++ type or the doc",
}

_NIL = r"(?:nil|null)"
# A nil word used as a result. Kept deliberately small; extend here, not with allowlists.
CLAIM = re.compile(
    r"\b(?:or|returns?|returning|yields?|gives?|otherwise)\s+" + _NIL + r"\b"
    r"|\b" + _NIL + r"\s+(?:if|when|on|for|unless|otherwise|at|once|until|while|after|before)\b"
    r"|^" + _NIL + r"\b",
    re.I)
# A negated claim is not a claim (and does not contradict a T).
NEGATED = re.compile(r"\b(?:never|not|non)[- ]?(?:(?:be|returns?|yields?|gives?|is)\s+)?" + _NIL + r"\b|\bnon-?null\b", re.I)


def claims_nil(description):
    """True when the description promises a nil result (see CLAIM)."""
    return bool(CLAIM.search(NEGATED.sub("", description or "")))


def returns_of(mod):
    """(where, returns, description) for every selector and property of the manifest."""
    m = mod.m
    for r in m.get("routing") or []:
        t = r.get("receiver_type")
        for s in r.get("selectors") or []:
            yield f"{t} {s.get('selector')}", s.get("returns"), s.get("description")
    for t, props in (m.get("properties") or {}).items():
        for name, pr in (props or {}).items():
            yield f"{t}.{name} (property)", pr.get("returns"), pr.get("description")


def check_module(mod, rep):
    for where, ret, desc in returns_of(mod):
        if not isinstance(ret, str) or ret == "void":
            continue
        if ret.endswith("?"):
            if not claims_nil(desc):
                rep.add("undeclared", mod.name, f"{where} -> {ret}: {desc!r}")
        elif claims_nil(desc):
            rep.add("contradicts", mod.name, f"{where} -> {ret}: {desc!r}")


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
        rep.skip("nullability docs", "not a platform run (no platform modules in scope)")
        return rep
    mods, errors = nc.load_modules(dirs)
    for d, f, msg in errors:
        rep.skip(f, f"not valid JSON ({msg}); T1 reports it")
    n_opt = n_ret = 0
    for mod in mods:
        rep.checked.append(mod.name)
        check_module(mod, rep)
        for _w, ret, _d in returns_of(mod):
            if isinstance(ret, str) and ret != "void":
                n_ret += 1
                n_opt += ret.endswith("?")
    rep.note(f"{n_ret} documented returns, {n_opt} of them `T?`")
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
