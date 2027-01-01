"""field_names.py — the explicit names of yeet.json's and a manifest's dependency
fields, and the spellings they replaced (platform modules design v0.1, step
P3b; native wad contract 1.1).

Two kinds of dependency, two sections, no abbreviations:

  yeet.json   "wad": { "dependencies": { "Alice.Charts": { "source": "git+…", "ref": "v1.2.0" } } }
              the wads a project (an app or a wad) depends on: what `yeet wad
              load` fetches into vendor/remote and locks in yeet.lock
  manifest    "build": { "dependencies": ["yeet_core", "yeet_graphics_bitmap"],
                         "system_libraries": [...], "system_headers": [...],
                         "system_includes": [...], "native_dependency": {...} }
              what a native module links, by library: per module, in the
              manifest, because a wad can ship several modules and link order
              among them is per module (contract R4, R6)

and a third field that is not a dependency: a platform module's `requires`
(an environment the machine must provide, such as "dbus-session"; design §3.4).

A platform module never has a `wad` section (installed = present, nothing to
fetch) and `requires` never names a module.

The old spellings — yeet.json's top-level `dependencies`; the manifest's
`build.deps`, `build.sys_libs`, `build.sys_headers`, `build.native_dep` (with
`cmake_var`, `lib_name`, `env`) and a variant's `sys_libs` (contract 1.0) — are
rejected wherever a file is loaded, each with a pointer to the new name (the
registry for a build, `_load_project` for yeet.json, T1 for the contract
gate), and `yeet migrate` rewrites them in place.
"""

import json
import re

CONTRACT = "1.1"           # the contract whose manifest field names these are
PREVIOUS_CONTRACT = "1.0"  # the one `yeet migrate` rewrites from

# (parent key path, old name, new name). "*" matches any key (each variant).
MANIFEST_RENAMES = [
    (("build",), "deps", "dependencies"),
    (("build",), "sys_libs", "system_libraries"),
    (("build",), "sys_headers", "system_headers"),
    (("build",), "native_dep", "native_dependency"),
    (("build", "native_dependency"), "cmake_var", "cmake_variable"),
    (("build", "native_dependency"), "lib_name", "library_name"),
    (("build", "native_dependency"), "env", "environment_variable"),
    (("cpp", "variants", "*"), "sys_libs", "system_libraries"),
]

PROJECT_RENAME = ("dependencies", ("wad", "dependencies"))


def _dotted(parent, key):
    return ".".join(parent + (key,))


def _walk(obj, parent):
    """Yield (parent path, dict) for `parent` in `obj`; "*" fans out."""
    if not parent:
        if isinstance(obj, dict):
            yield (), obj
        return
    head, rest = parent[0], parent[1:]
    if not isinstance(obj, dict):
        return
    if head == "*":
        for k, v in obj.items():
            for p, d in _walk(v, rest):
                yield (k,) + p, d
    elif head in obj:
        for p, d in _walk(obj[head], rest):
            yield (head,) + p, d


def legacy_manifest_keys(m):
    """[(old dotted name, new dotted name)] for every 1.0 spelling `m` uses
    (a manifest dict). The native dependency's sub-keys are found under the
    old and the new parent name alike."""
    out = []
    for parent, old, new in MANIFEST_RENAMES:
        parents = [parent]
        if parent[-1:] == ("native_dependency",):
            parents.append(parent[:-1] + ("native_dep",))
        for par in parents:
            for found, d in _walk(m, par):
                if old in d:
                    out.append((_dotted(found, old), _dotted(found, new)))
    return out


def manifest_pointer(m, where=""):
    """One message for a manifest that uses 1.0 names, or None."""
    legacy = legacy_manifest_keys(m)
    if not legacy:
        return None
    moves = "; ".join(f"`{o}` is now `{n}`" for o, n in legacy)
    return (f"{where + ': ' if where else ''}contract {PREVIOUS_CONTRACT} field names ({moves}) — "
            f"contract {CONTRACT} spells them out; run `yeet migrate` to rewrite the manifest")


def _rename_key(d, old, new):
    """Rename key `old` to `new` in dict `d`, keeping its position."""
    items = list(d.items())
    d.clear()
    for k, v in items:
        d[new if k == old else k] = v


def migrate_manifest_dict(m):
    """The 1.1 shape of manifest dict `m`: every old key renamed in place (its
    position kept) and `contract` 1.0 bumped. -> (new dict, [notes])."""
    m = json.loads(json.dumps(m))  # a deep copy that keeps key order
    notes = []
    for parent, old, new in MANIFEST_RENAMES:
        parents = [parent]
        if parent[-1:] == ("native_dependency",):
            parents.append(parent[:-1] + ("native_dep",))
        for par in parents:
            for found, d in _walk(m, par):
                if old in d:
                    _rename_key(d, old, new)
                    notes.append(f"{_dotted(found, old)} → {_dotted(found, new)}")
    if m.get("contract") == PREVIOUS_CONTRACT:
        m["contract"] = CONTRACT
        notes.append(f"contract {PREVIOUS_CONTRACT} → {CONTRACT}")
    return m, notes


def migrate_manifest_text(text):
    """Rewrite a manifest's text to the 1.1 names, keeping its formatting:
    each old key is renamed where it is an object key (`"deps":`) and
    `"contract": "1.0"` becomes "1.1". If the textual rename would not give
    exactly the structural one (an unrelated key spelled like an old one),
    the structure is re-dumped instead. -> (new text, [notes])."""
    try:
        m = json.loads(text)
    except ValueError:
        return text, []
    want, notes = migrate_manifest_dict(m)
    if not notes:
        return text, []
    new = text
    for old_dotted, new_dotted in legacy_manifest_keys(m):
        old, newk = old_dotted.rsplit(".", 1)[-1], new_dotted.rsplit(".", 1)[-1]
        new = re.sub(r'"' + re.escape(old) + r'"(\s*:)', '"' + newk + r'"\1', new)
    if m.get("contract") == PREVIOUS_CONTRACT:
        new = re.sub(r'("contract"\s*:\s*)"' + re.escape(PREVIOUS_CONTRACT) + '"',
                     r'\1"' + CONTRACT + '"', new, count=1)
    try:
        if json.loads(new) != want:
            new = json.dumps(want, indent=2) + "\n"
    except ValueError:
        new = json.dumps(want, indent=2) + "\n"
    return new, notes


def legacy_project_keys(p):
    """[(old, new)] for a yeet.json dict that still has the top-level
    `dependencies` (now `wad.dependencies`)."""
    old, new = PROJECT_RENAME
    return [(old, ".".join(new))] if isinstance(p, dict) and old in p else []


def project_pointer(p, where="yeet.json"):
    """One message for a project file that uses the old key, or None."""
    legacy = legacy_project_keys(p)
    if not legacy:
        return None
    old, new = legacy[0]
    return (f"{where}: `{old}` is now `{new}` (the wads the project depends on; a native module's "
            f"link dependencies are its manifest's `build.dependencies`) — run `yeet migrate` to rewrite it")


def project_wads(p):
    """The wads a project depends on: yeet.json's `wad.dependencies`, {} if none."""
    wad = p.get("wad") if isinstance(p, dict) else None
    deps = wad.get("dependencies") if isinstance(wad, dict) else None
    return deps if isinstance(deps, dict) else {}


def migrate_project(p):
    """Move a yeet.json dict's top-level `dependencies` under `wad`, keeping the
    key order (the new section goes where the old key was). -> (dict, [notes])."""
    old, (section, key) = PROJECT_RENAME
    if not isinstance(p, dict) or old not in p:
        return p, []
    out = {}
    for k, v in p.items():
        if k == old:
            merged = dict(p.get(section) or {}) if isinstance(p.get(section), dict) else {}
            merged[key] = v
            if section not in out:
                out[section] = merged
        elif k == section and old in p:
            continue  # placed at the old key's position above (or below, if `wad` came first)
        else:
            out[k] = v
    if section not in out:
        out[section] = {key: p[old]}
    return out, [f"{old} → {section}.{key}"]


def migrate_project_text(text):
    """-> (new text, [notes]) for a yeet.json's text: parsed, moved, re-dumped
    with two-space indent (the CLI's own format)."""
    try:
        p = json.loads(text)
    except ValueError:
        return text, []
    new, notes = migrate_project(p)
    if not notes:
        return text, []
    return json.dumps(new, indent=2) + "\n", notes
