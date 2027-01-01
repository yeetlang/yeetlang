#!/usr/bin/env python3
"""
wad_interface.py — the generated interface of a project's native modules
(imports step 3-13): `extern/interfaces/<Namespace>.yeeti`, rendered from the
manifests in `extern/manifests/`, which are the source of truth.

`yeet wad interface [dir]` writes it (yeetc.py: _wad_interface), the contract
tools check it is current (T2: R4.yeeti), so `yeet wad check` and `yeet
publish` require it, and the bundle `yeet publish` writes carries it. Every
extern directory with native modules has one: a wad's or an app's is named after
its namespace (`Bob.Gizmo.yeeti`), and so is a platform module's
(`platform/modules/Yeet.Hardware.Serial/extern/interfaces/Yeet.Hardware.Serial.yeeti`,
from its yeet.json; design v0.1 §4.3) — since P6 every module, Core and
Foundation included, is a platform module with its own; a folder with no project
around it gets `extern.yeeti`.

The format: a class per exported type, listing its properties
(`Int width;`) and its routed selectors, `+` a class method and `-` one sent to
an instance, each with its result type and its keywords' argument types where
the manifest declares them (`- (Int) add:(Int);`). The file is documentation:
nothing compiles it.

    python3 transpiler/wad_interface.py EXTERN_DIR [...]          # write
    python3 transpiler/wad_interface.py --check EXTERN_DIR [...]  # exit 1 if not current
"""
import glob
import json
import os
import sys

RULE = "─" * 60

_FORMS = {
    "handle": "a handle: copies share it; released once, at close or with the last copy",
    "value": "a value: copied on assignment",
    "ref": "a reference to an object the module owns",
}


def _project_namespace(extern_dir):
    """The namespace in the yeet.json beside extern/, or None."""
    root = os.path.dirname(os.path.abspath(extern_dir))
    try:
        with open(os.path.join(root, "yeet.json")) as f:
            ns = json.load(f).get("namespace")
    except (OSError, ValueError, AttributeError):
        return None
    return ns if isinstance(ns, str) and ns else None


def file_name(extern_dir):
    """`<Namespace>.yeeti` for a project's extern/ (a wad's, an app's or a
    platform module's), `extern.yeeti` for a folder with no project around it
    (the legacy platform/extern)."""
    return (_project_namespace(extern_dir) or "extern") + ".yeeti"


def path_for(extern_dir):
    return os.path.join(extern_dir, "interfaces", file_name(extern_dir))


def _manifests(extern_dir):
    """The manifests that parse, sorted by module path (T1 reports the rest)."""
    out = []
    for p in sorted(glob.glob(os.path.join(extern_dir, "manifests", "*.manifest.json"))):
        try:
            with open(p) as f:
                m = json.load(f)
        except (OSError, ValueError):
            continue
        if isinstance(m, dict):
            out.append(m)
    return sorted(out, key=lambda m: str(m.get("path") or m.get("module") or ""))


def _blocks(m):
    r = m.get("routing")
    if isinstance(r, dict):
        return [r]
    return [b for b in r if isinstance(b, dict)] if isinstance(r, list) else []


def _doc_selectors(extern_dir):
    """: a few built-in surfaces are reached through codegen's
    generic send fallback, not manifest routing, so the manifests (the .yeeti's source)
    don't carry them and the interface under-describes them (Map's get:/set:to:/…, the
    StreamHandler/StreamSink virtuals a subclass overrides). A hand-authored
    `doc_selectors` block in the module STUB (*.module.json) documents them for the
    interface ONLY — gen_manifest ignores the field, so routing and codegen are
    unchanged. Returns {receiver_type: [(sym, selector_entry), …]}."""
    out = {}
    for p in sorted(glob.glob(os.path.join(extern_dir, "*.module.json"))):
        try:
            with open(p) as f:
                stub = json.load(f)
        except (OSError, ValueError):
            continue
        if not isinstance(stub, dict):
            continue
        for grp in stub.get("doc_selectors", []):
            if not isinstance(grp, dict):
                continue
            rt = grp.get("receiver_type")
            sym = "+" if grp.get("receiver_form") == "static" else "-"
            for s in grp.get("selectors") or []:
                if isinstance(s, dict) and isinstance(s.get("selector"), str):
                    out.setdefault(rt, []).append((sym, s))
    return out


def _selector(sel, param_types):
    """'add:to:' + ['Int', None] -> 'add:(Int) to:'; 'total' -> 'total'."""
    if ":" not in sel:
        return sel
    keywords = sel.rstrip(":").split(":")
    parts = []
    for i, kw in enumerate(keywords):
        t = param_types[i] if isinstance(param_types, list) and i < len(param_types) else None
        parts.append(f"{kw}:({t})" if isinstance(t, str) and t else f"{kw}:")
    return " ".join(parts)


def _enum_lines(name, e):
    """The lines of one exported enum (manifest.enums): `enum Name { Case, … }`,
    one case per line with its description. Spelt `Name.Case` in Yeet."""
    cases = [c for c in (e.get("cases") or []) if isinstance(c, dict) and isinstance(c.get("name"), str)]
    if not cases:
        return [f"enum {name} {{ }}   // a module enum: a value, spelt {name}.Case"]
    lines = [f"enum {name} {{   // a module enum: a value, spelt {name}.Case"]
    for c in cases:
        d = c.get("description")
        lines.append(f"    {c['name']}," + (f"   // {d}" if isinstance(d, str) and d else ""))
    return lines + ["}"]


def _type_lines(name, m, docsel=None):
    """The lines of one exported type's class (or enum)."""
    e = (m.get("enums") or {}).get(name)
    if isinstance(e, dict):
        return _enum_lines(name, e)
    t = (m.get("types") or {}).get(name)
    form = t.get("form") if isinstance(t, dict) else None
    note = f"   // {_FORMS[form]}" if form in _FORMS else ""
    body = []
    props = (m.get("properties") or {}).get(name)
    if isinstance(props, dict):
        for prop, entry in props.items():
            ret = entry.get("returns") if isinstance(entry, dict) else None
            elem = entry.get("element_type") if isinstance(entry, dict) else None
            if isinstance(ret, str) and ret:
                rtype = f"{ret}#{elem}" if isinstance(elem, str) and elem else ret
                body.append(f"    {rtype} {prop};")
            else:
                body.append(f"    {prop};   // a property with no declared type")
    sels = {}
    for b in _blocks(m):
        if b.get("receiver_type") != name or b.get("internal"):
            continue
        sym = "+" if b.get("receiver_form") == "static" else "-"
        for s in b.get("selectors") or []:
            if not isinstance(s, dict) or not isinstance(s.get("selector"), str):
                continue
            ret = s.get("returns")
            pre = f"({ret}) " if isinstance(ret, str) and ret else ""
            # Closures as objects: who `self` is inside a closure argument's body, read
            # from the slot's owner declaration (every slot has one — the schema insists).
            tag = "@call"
            for _v in (s.get("closure_args") or {}).values():
                if not isinstance(_v, dict):
                    continue
                if _v.get("callback_class"):
                    tag += f"  self: {_v['callback_class'].get('self_type')}"
                elif _v.get("owner") == "Invocation":
                    tag += f"  self: {_v['owner']}"
                elif _v.get("owner"):
                    # a value owner — the receiver of the send, bound for the call
                    tag += f"  self: the receiver ({_v['owner']})"
                elif _v.get("owner_pending"):
                    tag += f"  self: (no owner yet; will be the {_v['owner_pending']})"
                break
            sels[(s["selector"], sym)] = f"    {sym} {pre}{_selector(s['selector'], s.get('param_types'))};   // {tag}"
    # #14.6: doc-only built-in selectors not carried by the manifest (see _doc_selectors).
    for sym, s in (docsel or {}).get(name, []):
        key = (s["selector"], sym)
        if key in sels:
            continue
        dret = s.get("returns")
        dpre = f"({dret}) " if isinstance(dret, str) and dret else ""
        dnote = s.get("note") or "built-in"
        ddesc = s.get("description")
        dtail = f"{dnote}: {ddesc}" if isinstance(ddesc, str) and ddesc else dnote
        sels[key] = f"    {sym} {dpre}{_selector(s['selector'], s.get('param_types'))};   // {dtail}"
    body += [sels[k] for k in sorted(sels)]
    if not body:
        return [f"class {name} {{ }}{note}"]
    return [f"class {name} {{{note}"] + body + ["}"]


def render(extern_dir):
    """The interface of the native modules in `extern_dir`, as text."""
    fname = file_name(extern_dir)
    owner = _project_namespace(extern_dir)
    whose = f"{owner}'s" if owner else "these"
    by = "`yeet wad interface`" if owner else "transpiler/wad_interface.py"
    gate = "`yeet wad check`" if owner else "build-platform's contract gate"
    lines = []
    # Yeet's own platform modules (the reserved `Yeet` namespace) ship as runtime
    # surface and carry the runtime-exception SPDX line, like every other shipped
    # runtime source (LICENSING.md; test_spdx.py enforces it). A third-party wad's
    # generated interface describes the wad author's own code, not Yeet's runtime,
    # so it is NOT stamped with Yeet's license.
    if owner == "Yeet" or owner.startswith("Yeet."):
        lines.append("// SPDX-License-Identifier: GPL-3.0-or-later WITH Yeet-Runtime-Library-Exception-1.0")
    lines += [
        "// " + RULE,
        f"// {fname} — GENERATED by {by}. Do not edit by hand.",
        f"// The Yeet surface of {whose} native modules, from their manifests",
        f"// (manifests/), which are the source of truth: {gate}",
        "// fails when this file doesn't match them.",
        "//",
        "// + a class method; - a method sent to an instance.",
        "// enum Name { Case, … } is a module enum: a value, written Name.Case.",
        "// (T) before a selector is its result type, (void) that it returns",
        "// nothing; a selector without one has no declared result type.",
        "// A keyword's argument type comes from the manifest (param_types);",
        "// a keyword without one has no declared type.",
        "// " + RULE,
    ]
    docsel = _doc_selectors(extern_dir)
    if docsel:
        lines[-1:-1] = [
            "// A selector tagged `built-in` is a compiler built-in reached through the",
            "// generic send path, not manifest routing; `override` marks a virtual a",
            "// subclass implements. Both are documentation only.",
        ]
    for m in _manifests(extern_dir):
        path = m.get("path") or m.get("module") or "?"
        exports = [e for e in (m.get("exports") or []) if isinstance(e, str)]
        lines += ["", f"// ── {path} " + "─" * max(4, 56 - len(str(path)))]
        if exports:
            lines.append(f"// import {path}: {', '.join(exports)};")
        for name in exports:
            lines.append("")
            lines += _type_lines(name, m, docsel)
    return "\n".join(lines) + "\n"


def status(extern_dir):
    """'current', 'missing' or 'stale', for the interface file of `extern_dir`."""
    path = path_for(extern_dir)
    if not os.path.exists(path):
        return "missing"
    with open(path) as f:
        return "current" if f.read() == render(extern_dir) else "stale"


def write(extern_dir):
    """Write the interface file; returns (path, changed)."""
    path = path_for(extern_dir)
    text = render(extern_dir)
    try:
        with open(path) as f:
            if f.read() == text:
                return path, False
    except OSError:
        pass
    os.makedirs(os.path.dirname(path), exist_ok=True)
    with open(path, "w") as f:
        f.write(text)
    return path, True


def main(argv):
    check = "--check" in argv
    dirs = [a for a in argv if a != "--check"]
    if not dirs:
        print(__doc__.strip().split("\n\n")[-1])
        return 2
    bad = 0
    for d in dirs:
        if check:
            st = status(d)
            print(f"{path_for(d)}: {st}")
            bad += st != "current"
        else:
            path, changed = write(d)
            print(f"{path}: {'written' if changed else 'current'}")
    return 1 if bad else 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
