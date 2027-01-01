#!/usr/bin/env python3
"""
check_value_type_consistency.py
Deterministic drift check for the `.`-vs-`->` decision in generated C++
. Requires NO judgement — pure AST mechanism plus one
instantiation of the codegen.

Why this exists
---------------
Codegen used to decide `.` (an object) vs `->` (a shared_ptr) from a hand-kept
`VALUE_TYPES` set at each site — three dot-access sets and one message-send
set, all different — and the message-send set defaulted to `->`, so a value
type missing from it (MatchResult, Datagram, Style, …) miscompiled as
`r->describe()` the moment it was used as a bare message receiver.

Now one predicate answers for every site: TypeMappingModule.receiver_form
(codegen_types.py), built from the tables map_type spells a type from (the
primitives, codegen's own _SHARED_TYPES / _VALUE_TYPES, the manifests' `form`,
the program's classes, enums and protocols). This tool keeps it that way.

What it checks
--------------
  1. No operator decision keeps a list of its own: every string-set literal
     named like a value/pointer classification (`VALUE_TYPES`, `_VALUE_TYPES`,
     `_PTR_TYPES`, `POINTER_TYPES`, …) in codegen_messages.py and
     codegen_expressions.py is on the allowlist below, with its reason. A new
     one fails: extend receiver_form (or the manifests) instead.
  2. The decision sites consult the predicate: `_access_op(` appears in
     codegen_messages.py and `receiver_form(` in codegen_expressions.py.
  3. receiver_form agrees with every manifest type's declared `form` (`ptr` →
     'ptr'; `value`, `ref`, `handle` → 'value'), with codegen's own type sets,
     and with the primitives, the collections and Entry.

Exit code 1 on any violation, 0 if consistent.

Usage
-----
  python3 check_value_type_consistency.py [transpiler_dir]
Defaults to the directory this script lives in's parent (…/platform/transpiler).
"""
import ast
import os
import sys

# Set literals that may legitimately remain, by (file, variable): each is a
# different question from the member-access operator, or is the predicate's own
# source table. Anything else named like a classification set fails.
ALLOWED_SETS = {
    # map_type's spelling tables — the predicate reads these; they are the source.
    ("codegen_types.py", "_SHARED_TYPES"): "map_type: registry types codegen spells as shared_ptr",
    ("codegen_types.py", "_VALUE_TYPES"): "map_type: registry types codegen spells as values",
    ("codegen_types.py", "_TEMPLATE_VALUE_TYPES"): "receiver_form: Core's Entry<K, V> template",
    # `x == null` diagnostics: which types may be compared to null at all, and
    # which stdlib pointer types compare against nullptr. Not the operator.
    ("codegen_expressions.py", "_VALUE_TYPES"): "null-comparison diagnostic (BinaryOp), not the operator",
    ("codegen_expressions.py", "_PTR_TYPES"): "null-comparison lowering (BinaryOp), not the operator",
    # Which closure parameters become value *bindings* (so a payload bound by a
    # match arm or a catch keeps `.` even where its type is erased). Every
    # member is 'value' under receiver_form; the binding is an extra override.
    ("codegen_expressions.py", "VALUE_CLOSURE_TYPES"): "closure-parameter value bindings, not a decision site",
}
CLASSIFICATION_NAMES = ("VALUE_TYPES", "PTR_TYPES", "POINTER_TYPES", "REF_TYPES", "SHARED_TYPES", "CLOSURE_TYPES")
DECISION_FILES = ("codegen_messages.py", "codegen_expressions.py", "codegen_types.py",
                  "codegen_statements.py", "codegen_classes.py", "codegen.py")


def _string_set_literal(node):
    """If `node` is a set / frozenset(set) literal of only string constants,
    return the frozenset of those strings; else None."""
    if isinstance(node, ast.Call) and getattr(node.func, "id", None) == "frozenset" and node.args:
        node = node.args[0]
    if not isinstance(node, ast.Set):
        return None
    out = []
    for elt in node.elts:
        if isinstance(elt, ast.Constant) and isinstance(elt.value, str):
            out.append(elt.value)
        else:
            return None
    return frozenset(out)


def collect_classification_sets(transpiler_dir):
    """Every string-set literal assigned to a name that looks like a value /
    pointer classification, in the codegen files: [{file, lineno, name, members}]."""
    found = []
    for name in sorted(os.listdir(transpiler_dir)):
        if name not in DECISION_FILES:
            continue
        path = os.path.join(transpiler_dir, name)
        try:
            tree = ast.parse(open(path, encoding="utf-8").read(), filename=path)
        except (SyntaxError, OSError):
            continue
        for node in ast.walk(tree):
            if not isinstance(node, ast.Assign):
                continue
            for t in node.targets:
                if not isinstance(t, ast.Name):
                    continue
                if not any(t.id.endswith(suffix) for suffix in CLASSIFICATION_NAMES):
                    continue
                members = _string_set_literal(node.value)
                if members is None:
                    continue
                found.append({"file": name, "lineno": node.lineno, "name": t.id, "members": members})
    return found


def check_predicate(transpiler_dir):
    """Instantiate the codegen (which loads the stdlib manifests) and compare
    receiver_form with every table it is built from. Returns a list of problems."""
    sys.path.insert(0, os.path.dirname(transpiler_dir))
    from transpiler.codegen import CppCodeGen
    from transpiler import codegen_types
    cg = CppCodeGen()
    problems = []
    types = cg._bandolier.types
    if len(types) < 50:
        problems.append(f"only {len(types)} manifest types loaded — the stdlib manifests were not found")
    for t, d in sorted(types.items()):
        want = "ptr" if d.get("form") == "ptr" else "value"
        got = cg.receiver_form(t)
        if got != want:
            problems.append(f"manifest type {t}: form={d.get('form')!r} -> expected {want!r}, got {got!r}")
    for t in sorted(codegen_types._SHARED_TYPES):
        if cg.receiver_form(t) != "ptr":
            problems.append(f"_SHARED_TYPES member {t}: expected 'ptr', got {cg.receiver_form(t)!r}")
    for t in sorted(codegen_types._VALUE_TYPES):
        if cg.receiver_form(t) != "value":
            problems.append(f"_VALUE_TYPES member {t}: expected 'value', got {cg.receiver_form(t)!r}")
    for t in ("Int", "Float", "String", "Bool", "Array", "Map", "Set", "Entry"):
        if cg.receiver_form(t) != "value":
            problems.append(f"{t}: expected 'value', got {cg.receiver_form(t)!r}")
    if cg.receiver_form("NoSuchTypeAnywhere") is not None:
        problems.append("an unknown type must be None")
    return problems, len(types)


def main(argv):
    here = os.path.dirname(os.path.abspath(__file__))
    default_dir = os.path.dirname(here)  # …/platform/transpiler
    transpiler_dir = os.path.abspath(argv[1] if len(argv) > 1 else default_dir)
    failed = False

    print(f"value-type classification sets  ({transpiler_dir})")
    print("=" * 64)
    sets = collect_classification_sets(transpiler_dir)
    for s in sets:
        key = (s["file"], s["name"])
        reason = ALLOWED_SETS.get(key)
        mark = "  " if reason else "✗ "
        print(f"{mark}{s['file']}:{s['lineno']}  {s['name']}  ({len(s['members'])} members)")
        print(f"      {', '.join(sorted(s['members']))}")
        if reason:
            print(f"      allowed: {reason}")
        else:
            failed = True
            print("      NOT ALLOWED: a new hand-kept classification. The `.`/`->` decision is")
            print("      TypeMappingModule.receiver_form (codegen_types.py) — extend it, or the")
            print("      type's manifest `form`, instead of adding a list at a decision site.")
    print()

    print("decision sites consult the predicate")
    for fname, needle in (("codegen_messages.py", "_access_op("), ("codegen_expressions.py", "receiver_form(")):
        path = os.path.join(transpiler_dir, fname)
        try:
            ok = needle in open(path, encoding="utf-8").read()
        except OSError:
            ok = False
        print(f"  {'✓' if ok else '✗'} {fname} uses {needle}")
        failed = failed or not ok
    print()

    print("receiver_form agrees with the tables it is built from")
    try:
        problems, n_types = check_predicate(transpiler_dir)
    except Exception as e:  # import failure etc. — report, don't hide
        problems, n_types = [f"could not instantiate the codegen: {e!r}"], 0
    if problems:
        failed = True
        for p in problems:
            print(f"  ✗ {p}")
    else:
        print(f"  ✓ every one of the {n_types} manifest types, codegen's own type sets, the primitives,")
        print("    the collections and Entry classify as their C++ spelling says")
    print()

    if failed:
        print("✗ FAIL")
        return 1
    print("✓ OK — one `.`/`->` decision, and every site takes it")
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
