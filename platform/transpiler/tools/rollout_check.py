#!/usr/bin/env python3
"""rollout_check.py <repo_root> <Module.Path> — verify a freshly-marked module's generated
manifest is semantically equal to the committed one: equal after (a) stripping the generated
`description`s (intended additions) and (b) normalizing bare<->explicit call form (a committed
`run()` and a generated `{recv}.run()` emit the same C++ via bandolier). Prints any REAL diff."""
import copy, json, subprocess, sys, glob, os

sys.path.insert(0, os.path.dirname(os.path.dirname(os.path.abspath(__file__))))   # platform/transpiler
import platform_dirs  # noqa: E402  — the one list of platform modules (module selection design §3.10)

root, ns = sys.argv[1], sys.argv[2]
gen = json.loads(subprocess.run([sys.executable, "-I", os.path.join(os.path.dirname(__file__), "gen_manifest.py"), root, ns],
                                capture_output=True, text=True).stdout)
com = json.load(open(glob.glob(os.path.join(platform_dirs.module_root(ns, os.path.join(root, "platform")),
                                             "extern", "manifests", "*.manifest.json"))[0]))


def norm(m):
    m = copy.deepcopy(m)
    for r in m.get("routing", []):
        form = r.get("receiver_form")
        for s in r.get("selectors", []):
            s.pop("description", None)                  # intended addition
            c = s.get("call", "")
            if "{recv}" not in c and form not in ("static", "free"):
                op = "->" if form in ("ptr", "handle") else "."
                s["call"] = "{recv}" + op + c           # bare -> explicit (what bandolier does)
    for t, props in (m.get("properties") or {}).items():
        for p, e in props.items():
            if isinstance(e, dict):
                e.pop("description", None)              # property descriptions are intended too
    return m


def canon(m):
    """Order-insensitive view: routing as {(recv,form): {selector: entry}}, exports as a set.
    Selector order within a block is cosmetic (bandolier looks up by key; .yeeti sorts)."""
    m = norm(m)
    routing = {}
    for r in m.get("routing", []):                      # merge blocks sharing a (recv, form) key
        routing.setdefault((r["receiver_type"], r.get("receiver_form")), {}).update(
            {s["selector"]: s for s in r["selectors"]})
    return {"routing": routing, "exports": sorted(m.get("exports", [])), "types": m.get("types", {}),
            "properties": m.get("properties", {}), "cpp": m.get("cpp"), "build": m.get("build"),
            "module": m.get("module"), "path": m.get("path"), "version": m.get("version"),
            "contract": m.get("contract"), "license": m.get("license")}


ndesc = sum(1 for r in gen.get("routing", []) for s in r["selectors"] if "description" in s)
ca, cb = canon(gen), canon(com)
same = ca == cb
print(f"{ns}: semantically equal to committed (order-insensitive) = {same}   (+{ndesc} descriptions added)")
if not same:
    for key in ca:
        if key == "routing":
            for bk in sorted(set(ca["routing"]) | set(cb["routing"]), key=str):
                sa_, sb_ = ca["routing"].get(bk, {}), cb["routing"].get(bk, {})
                for sel in sorted(set(sa_) | set(sb_)):
                    if sa_.get(sel) != sb_.get(sel):
                        print(f"  DIFF {bk} {sel}:\n    generated={sa_.get(sel)}\n    committed={sb_.get(sel)}")
        elif ca[key] != cb[key]:
            print(f"  DIFF top-level {key}:\n    generated={ca[key]}\n    committed={cb[key]}")
sys.exit(0 if same else 1)
