#!/usr/bin/env python3
"""
check_manifest_schema.py — T1 of the native wad contract (v1.1 §3): every
manifest follows the published schema (platform/schemas/manifest.schema.json,
contract R4) and declares the `contract` version it follows (R6).

    python3 transpiler/tools/check_manifest_schema.py            # stdlib, extern, the test wad
    python3 transpiler/tools/check_manifest_schema.py path/to/wad --verbose
    python3 transpiler/tools/check_manifest_schema.py --json

Rules reported:
  json      the manifest isn't valid JSON
  contract  no `contract` field, a major version this toolchain doesn't know,
            or contract 1.0 (its field names: `build.deps`, `sys_libs`,
            `sys_headers`, `native_dep`; 1.1 spells them out — `yeet migrate`
            rewrites a manifest)
  schema    anything else the schema rejects (unknown keys, wrong types, ...)

The validator is built in (no jsonschema package needed). It implements the
JSON Schema keywords the manifest schema uses: type, required, properties,
additionalProperties, patternProperties, items, enum, const, pattern,
uniqueItems, oneOf, $ref (to #/$defs) and if/then. Exit status 1 if there
are findings.
"""

import json
import os
import re
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import native_contract as nc
sys.path.insert(0, os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
import field_names

TOOL = "T1 check_manifest_schema"
TITLE = "R4 manifest schema, R6 contract version"
RULES = {
    "json": "the manifest isn't valid JSON",
    "contract": "no `contract` version, an unknown major, or 1.0's field names (R4, R6)",
    "schema": "the schema rejects it (R4)",
}
KNOWN_MAJORS = {"1"}
CONTRACT = field_names.CONTRACT            # "1.1": the field names this toolchain reads

_TYPES = {
    "object": lambda v: isinstance(v, dict),
    "array": lambda v: isinstance(v, list),
    "string": lambda v: isinstance(v, str),
    "integer": lambda v: isinstance(v, int) and not isinstance(v, bool),
    "number": lambda v: isinstance(v, (int, float)) and not isinstance(v, bool),
    "boolean": lambda v: isinstance(v, bool),
    "null": lambda v: v is None,
}


def load_schema(path=nc.SCHEMA):
    with open(path) as f:
        return json.load(f)


def _loc(path):
    out = ""
    for p in path:
        out += f"[{p}]" if isinstance(p, int) else (f".{p}" if out else p)
    return out or "(top level)"


def validate(value, schema, root=None, path=()):
    """[(path, message)]: where `value` breaks `schema`."""
    root = root if root is not None else schema
    errs = []
    if "$ref" in schema:
        ref = schema["$ref"]
        if not ref.startswith("#/"):
            raise ValueError(f"unsupported $ref {ref}")
        target = root
        for part in ref[2:].split("/"):
            target = target[part]
        errs += validate(value, target, root, path)
    if "type" in schema:
        types = schema["type"] if isinstance(schema["type"], list) else [schema["type"]]
        if not any(_TYPES[t](value) for t in types):
            return errs + [(path, f"expected {' or '.join(types)}, got {_kind(value)}")]
    if "const" in schema and value != schema["const"]:
        errs.append((path, f"must be {json.dumps(schema['const'])}"))
    if "enum" in schema and value not in schema["enum"]:
        errs.append((path, f"{json.dumps(value)} is not one of {', '.join(json.dumps(e) for e in schema['enum'])}"))
    if isinstance(value, str) and "pattern" in schema and not re.search(schema["pattern"], value):
        errs.append((path, f"{json.dumps(value)} doesn't match {schema['pattern']}"))
    if isinstance(value, dict):
        for k in schema.get("required", []):
            if k not in value:
                errs.append((path, f"missing required key '{k}'"))
        props = schema.get("properties", {})
        pats = schema.get("patternProperties", {})
        for k, v in value.items():
            matched = False
            if k in props:
                matched = True
                errs += validate(v, props[k], root, path + (k,))
            for pat, sub in pats.items():
                if re.search(pat, k):
                    matched = True
                    errs += validate(v, sub, root, path + (k,))
            if not matched:
                extra = schema.get("additionalProperties", True)
                if extra is False:
                    errs.append((path, f"unknown key '{k}'"))
                elif isinstance(extra, dict):
                    errs += validate(v, extra, root, path + (k,))
    if isinstance(value, list):
        if "items" in schema:
            for i, v in enumerate(value):
                errs += validate(v, schema["items"], root, path + (i,))
        if schema.get("uniqueItems"):
            seen = []
            for v in value:
                if v in seen:
                    errs.append((path, f"{json.dumps(v)} is listed twice"))
                seen.append(v)
    if "oneOf" in schema:
        results = [validate(value, s, root, path) for s in schema["oneOf"]]
        ok = [r for r in results if not r]
        if len(ok) != 1:
            if not ok:
                # Report the alternative the value is closest to: one whose type
                # it has (its errors are deeper down), with the fewest errors.
                deeper = [r for r in results
                          if not any(p == path and m.startswith("expected ") for p, m in r)]
                errs += min(deeper or results, key=len)
            else:
                errs.append((path, "matches more than one alternative"))
    if "if" in schema:
        if not validate(value, schema["if"], root, path):
            if "then" in schema:
                errs += validate(value, schema["then"], root, path)
        elif "else" in schema:
            errs += validate(value, schema["else"], root, path)
    return errs


def _kind(v):
    for t in ("null", "boolean", "integer", "number", "string", "array", "object"):
        if _TYPES[t](v):
            return t
    return type(v).__name__


def check_manifest(m, schema):
    """[(rule, detail)] for one manifest dict."""
    out = []
    contract = m.get("contract")
    if "contract" not in m:
        out.append(("contract", f"no `contract` field (R6: modules that adopt the contract declare \"{CONTRACT}\")"))
    elif isinstance(contract, str) and contract.split(".")[0] not in KNOWN_MAJORS:
        out.append(("contract", f"contract {json.dumps(contract)}: unknown major version (this toolchain knows "
                                f"{', '.join(sorted(KNOWN_MAJORS))}.x)"))
    elif contract == field_names.PREVIOUS_CONTRACT:
        out.append(("contract", f"contract {json.dumps(contract)}: this toolchain reads contract {CONTRACT}, which "
                                "spells the build section's field names out — run `yeet migrate` to rewrite the manifest"))
    legacy = field_names.legacy_manifest_keys(m)
    for old, new in legacy:
        out.append(("contract", f"`{old}` is now `{new}` (contract {CONTRACT}) — run `yeet migrate`"))
    old_keys = {o.rsplit(".", 1)[-1] for o, _ in legacy}
    for path, msg in validate(m, schema):
        if path == () and msg == "missing required key 'contract'":
            continue
        if path == ("contract",) and isinstance(contract, str) and contract.split(".")[0] not in KNOWN_MAJORS:
            continue
        if msg.startswith("unknown key '") and msg[len("unknown key '"):-1] in old_keys:
            continue  # reported above, with the new name
        out.append(("schema", f"{_loc(path)}: {msg}"))
    return out


def run(dirs, args=None):
    rep = nc.Report(TOOL, TITLE, RULES)
    schema = load_schema()
    mods, errors = nc.load_modules(dirs)
    for d, fname, msg in errors:
        rep.checked.append(fname)
        rep.add("json", f"{nc.directory_label(d)}/{fname}", msg)
    for mod in mods:
        rep.checked.append(mod.name)
        for rule, detail in check_manifest(mod.m, schema):
            rep.add(rule, mod.name, detail)
    return rep


if __name__ == "__main__":
    sys.exit(nc.main_for(run, __doc__.split("\n\n")[0]))
