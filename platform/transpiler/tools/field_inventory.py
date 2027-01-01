#!/usr/bin/env python3
"""field_inventory.py — the public C++ data members of every exported platform type
.

A Yeet program reads a platform object's properties: the manifest's, which the
generator takes from YEET_PROP fields and marked getters. A public C++ field that is
NOT a YEET_PROP is reachable by nothing in Yeet (codegen refuses a dot read of a name
the manifest does not declare), but it is surface the security review has to see: a
public mutable field on a native `handle` bypasses the Homelane H11 home check and
any lock the type's methods take. This lists, for every present module's exported
types, each public non-static data member and whether the manifest publishes it.

    python3 tools/field_inventory.py <repo>            # a table, published fields marked
    python3 tools/field_inventory.py <repo> --json     # the same as JSON
    python3 tools/field_inventory.py <repo> --unpublished   # only the fields no manifest publishes

Needs clang++ (as gen_manifest does).
"""
import glob
import json
import os
import subprocess
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.dirname(HERE))                  # platform/transpiler
import platform_dirs  # noqa: E402


def clang_json(header, include_dirs, ns):
    inc = [x for d in include_dirs for x in ("-I", d)]
    cmd = ["clang++", "-std=c++17", "-x", "c++", "-ferror-limit=0", "-fsyntax-only", "-DYEET_GENERATING",
           "-Xclang", "-ast-dump=json", "-Xclang", "-ast-dump-filter=" + ns, *inc, header]
    raw = subprocess.run(cmd, capture_output=True, text=True).stdout
    objs, dec, i = [], json.JSONDecoder(), 0
    while i < len(raw):
        while i < len(raw) and raw[i] in " \n\t\r":
            i += 1
        if i >= len(raw):
            break
        try:
            o, i = dec.raw_decode(raw, i)
            objs.append(o)
        except ValueError:
            break
    return objs


def records(node, ns_parts, out, prefix=()):
    """Every CXXRecordDecl definition, keyed by its qualified name."""
    kind = node.get("kind")
    if kind == "NamespaceDecl":
        prefix = prefix + (node.get("name", ""),)
    elif kind == "CXXRecordDecl" and node.get("completeDefinition") and node.get("name"):
        out[prefix + (node["name"],)] = node
        prefix = prefix + (node["name"],)
    for c in node.get("inner") or []:
        records(c, ns_parts, out, prefix)


def public_fields(rec):
    """(name, C++ type, YEET_PROP) for each public non-static data member."""
    access = "public" if rec.get("tagUsed") in ("struct", "union") else "private"
    out = []
    for c in rec.get("inner") or []:
        k = c.get("kind")
        if k == "AccessSpecDecl":
            access = c.get("access", access)
        elif k == "FieldDecl" and access == "public" and not c.get("isImplicit"):
            prop = any(a.get("kind") == "AnnotateAttr" and "yeet:prop" in json.dumps(a)
                       for a in c.get("inner") or [])
            out.append((c.get("name", ""), (c.get("type") or {}).get("qualType", ""), prop))
    return out


def inventory(repo):
    plat = os.path.join(repo, "platform")
    roots = platform_dirs.present_roots(plat)
    include_dirs = [os.path.join(r, "extern") for r in roots]
    rows = []
    for root in roots:
        path = platform_dirs.module_path(root)
        ns = path.replace(".", "::")
        for mp in sorted(glob.glob(os.path.join(root, "extern", "manifests", "*.manifest.json"))):
            m = json.load(open(mp))
            header = (m.get("cpp") or {}).get("header")
            if not header:
                continue
            types = m.get("types") or {}
            props = m.get("properties") or {}
            recs = {}
            for o in clang_json(os.path.join(root, "extern", header), include_dirs, ns):
                records(o, ns.split("::"), recs)
            by_name = {}
            for q, rec in recs.items():
                by_name.setdefault(q[-1], rec)
            for t in m.get("exports") or []:
                rec = by_name.get(t)
                if rec is None:
                    continue
                for name, ctype, marked in public_fields(rec):
                    rows.append({"module": path, "type": t, "field": name, "cpp_type": ctype,
                                 "form": (types.get(t) or {}).get("form", ""),
                                 "lane_kind": (types.get(t) or {}).get("lane_kind", ""),
                                 "published": marked or name in (props.get(t) or {})})
    return rows


def main(argv):
    if len(argv) < 2:
        print(__doc__)
        return 2
    rows = inventory(argv[1])
    n_all, n_un = len(rows), sum(1 for r in rows if not r["published"])
    if "--unpublished" in argv:
        rows = [r for r in rows if not r["published"]]
    if "--json" in argv:
        print(json.dumps(rows, indent=2))
        return 0
    for r in rows:
        mark = "property" if r["published"] else "NOT PUBLISHED"
        print(f"{r['module']:28} {r['type']:24} {r['field']:22} {r['cpp_type'][:34]:34} "
              f"{r['form']:6} {r['lane_kind']:8} {mark}")
    print(f"\n{n_all} public field(s); {n_un} not published by a manifest", file=sys.stderr)
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
