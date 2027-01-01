#!/usr/bin/env python3
"""
test_field_names.py — the explicit dependency field names (platform modules
design v0.1, step P3b; native wad contract 1.1):

  * yeet.json: the wads a project depends on are `wad.dependencies`; a top-level
    `dependencies` is refused by the transpiler's project loader with a pointer;
  * a manifest: `build.dependencies`, `system_libraries`, `system_headers`,
    `native_dependency` (`cmake_variable`, `library_name`, `environment_variable`),
    a variant's `system_libraries`; the 1.0 spellings are refused by the
    registry (every build) with a pointer to each new name;
  * field_names.py finds the old spellings and rewrites both files, keeping a
    manifest's formatting;
  * every manifest in the tree declares contract 1.1 and uses the new names.

Pure Python, no g++: the transpiler layer of run_all_tests.py.
"""
import glob
import json
import os
import shutil
import subprocess
import sys
import tempfile

_HERE = os.path.dirname(os.path.abspath(__file__))
_TRANSPILER = os.path.dirname(_HERE)
_PLATFORM = os.path.dirname(_TRANSPILER)
sys.path.insert(0, _PLATFORM)
sys.path.insert(0, _TRANSPILER)
sys.path.insert(0, _HERE)

from _report import Reporter
from transpiler import field_names as fn, platform_dirs
from transpiler.registry import Registry

YEETC = os.path.join(_TRANSPILER, "yeetc.py")
R = Reporter("Field names           (P3b: wad.dependencies, build.dependencies, contract 1.1 spellings)")


def eq(name, got, want):
    R.record(name, got == want, f"got {got!r}, want {want!r}")


def yeetc(root, *args):
    r = subprocess.run([sys.executable, YEETC, *args], cwd=root, capture_output=True, text=True, timeout=120)
    return r.returncode, r.stdout + r.stderr


# ── the helper ────────────────────────────────────────────────────────────────
R.section("field_names: finding and rewriting the 1.0 spellings")
OLD = {"module": "Bob.Gizmo.Counter", "path": "Bob.Gizmo.Counter", "version": "0.1.0", "contract": "1.0",
       "exports": ["Counter"],
       "cpp": {"header": "bob_gizmo_counter.h", "sources": [], "lib": "bob_gizmo_counter",
               "variants": {"headless": {"lib": "bob_gizmo_counter_headless", "sys_libs": ["blend2d"]}}},
       "build": {"deps": ["yeet_core"], "sys_libs": ["ssl"], "sys_headers": ["openssl/ssl.h"],
                 "native_dep": {"name": "foo", "cmake_var": "FOO", "lib_name": "foo", "env": "FOO_DIR",
                                "probe_header": "foo.h"}}}
eq("every old key, with its new name", fn.legacy_manifest_keys(OLD),
   [("build.deps", "build.dependencies"), ("build.sys_libs", "build.system_libraries"),
    ("build.sys_headers", "build.system_headers"), ("build.native_dep", "build.native_dependency"),
    ("build.native_dep.cmake_var", "build.native_dep.cmake_variable"),
    ("build.native_dep.lib_name", "build.native_dep.library_name"),
    ("build.native_dep.env", "build.native_dep.environment_variable"),
    ("cpp.variants.headless.sys_libs", "cpp.variants.headless.system_libraries")])
new, notes = fn.migrate_manifest_dict(OLD)
eq("migrate_manifest_dict: the 1.1 shape", new["build"],
   {"dependencies": ["yeet_core"], "system_libraries": ["ssl"], "system_headers": ["openssl/ssl.h"],
    "native_dependency": {"name": "foo", "cmake_variable": "FOO", "library_name": "foo",
                          "environment_variable": "FOO_DIR", "probe_header": "foo.h"}})
eq("... the variant's too", new["cpp"]["variants"], {"headless": {"lib": "bob_gizmo_counter_headless",
                                                                   "system_libraries": ["blend2d"]}})
eq("... and the contract bumped", new["contract"], "1.1")
eq("... nothing old is left", fn.legacy_manifest_keys(new), [])
eq("... the notes name each move", notes[-1], "contract 1.0 → 1.1")
text = ('{\n  "module": "Bob.Gizmo.Counter",   "contract": "1.0",\n'
        '  "build": { "deps" : ["yeet_core"],\n             "sys_libs": [] }\n}\n')
new_text, notes = fn.migrate_manifest_text(text)
eq("migrate_manifest_text keeps the formatting (spacing, line breaks)", new_text,
   '{\n  "module": "Bob.Gizmo.Counter",   "contract": "1.1",\n'
   '  "build": { "dependencies" : ["yeet_core"],\n             "system_libraries": [] }\n}\n')
eq("... and is idempotent", fn.migrate_manifest_text(new_text), (new_text, []))
R.record("a half-migrated manifest (new parent, old sub-key) is still found",
         fn.legacy_manifest_keys({"build": {"native_dependency": {"env": "X"}}})
         == [("build.native_dependency.env", "build.native_dependency.environment_variable")], None)
P = {"name": "app", "namespace": "Alice.App", "dependencies": {"Alice.Charts": {"source": "git+x", "ref": "v1"}},
     "version": "0.1.0"}
eq("a project file's old key", fn.legacy_project_keys(P), [("dependencies", "wad.dependencies")])
newp, notes = fn.migrate_project(P)
eq("migrate_project moves it under `wad`, in place", list(newp), ["name", "namespace", "wad", "version"])
eq("... as wad.dependencies", fn.project_wads(newp), {"Alice.Charts": {"source": "git+x", "ref": "v1"}})
eq("... and a project without the key is left alone", fn.migrate_project(newp), (newp, []))
eq("project_wads of a project with no wads", fn.project_wads({"name": "x"}), {})
R.record("the pointers name the new spelling and `yeet migrate`",
         "`wad.dependencies`" in fn.project_pointer(P) and "yeet migrate" in fn.project_pointer(P)
         and "`build.deps` is now `build.dependencies`" in fn.manifest_pointer(OLD)
         and fn.manifest_pointer(new) is None and fn.project_pointer(newp) is None, None)

# ── the refusals ──────────────────────────────────────────────────────────────
R.section("a build refuses the old spellings, with the pointer")
root = tempfile.mkdtemp(prefix="fields_")
try:
    os.makedirs(os.path.join(root, "extern", "manifests"))
    with open(os.path.join(root, "extern", "manifests", "counter.manifest.json"), "w") as f:
        json.dump(OLD, f)
    reg = Registry.for_platform(_PLATFORM, present=True)   # the tree's source (§3.10)
    try:
        reg.with_extern_dirs([os.path.join(root, "extern")])
        msg = ""
    except ValueError as e:
        msg = str(e)
    R.record("the registry refuses a wad's 1.0 manifest, naming the file and each move",
             "counter.manifest.json" in msg and "`build.deps` is now `build.dependencies`" in msg
             and "yeet migrate" in msg, msg)
    with open(os.path.join(root, "yeet.json"), "w") as f:
        json.dump({"name": "gizmo", "namespace": "Bob.Gizmo", "version": "0.1.0"}, f)
    with open(os.path.join(root, "main.yeet"), "w") as f:
        f.write("class App {\n    + (void) main {\n    }\n}\n")
    rc, out = yeetc(root, "check", "main.yeet")
    R.record("... so `yeet check` on the project fails with it", rc == 1 and "`build.deps` is now `build.dependencies`" in out,
             out[-500:])
    with open(os.path.join(root, "yeet.json"), "w") as f:
        json.dump(P, f)
    shutil.rmtree(os.path.join(root, "extern"))
    rc, out = yeetc(root, "check", "main.yeet")
    R.record("a yeet.json with a top-level `dependencies` is refused by the project loader",
             rc == 1 and "`dependencies` is now `wad.dependencies`" in out and "yeet migrate" in out, out[-500:])
    with open(os.path.join(root, "yeet.json"), "w") as f:
        json.dump(fn.migrate_project(P)[0], f)
    rc, out = yeetc(root, "check", "main.yeet")
    R.record("... and the migrated one is accepted", rc == 0, out[-500:])
finally:
    shutil.rmtree(root, ignore_errors=True)

# ── the tree ──────────────────────────────────────────────────────────────────
R.section("every hosted manifest: contract 1.1, the new names")
old, contracts = [], set()
for d, _origin in platform_dirs.platform_extern_dirs():
    for p in sorted(glob.glob(os.path.join(d, "manifests", "*.manifest.json"))):
        with open(p) as f:
            m = json.load(f)
        contracts.add(m.get("contract"))
        old += [f"{os.path.basename(p)}: {o}" for o, _ in fn.legacy_manifest_keys(m)]
eq("no 1.0 spelling anywhere", old, [])
eq("every manifest declares contract 1.1", contracts, {fn.CONTRACT})
R.record("the platform's project files have no top-level `dependencies` (cli, demos, tools)",
         all(fn.legacy_project_keys(json.load(open(os.path.join(os.path.dirname(_PLATFORM), p)))) == []
             for p in ("cli/yeet.json", "demos/yeet.json", "tools/theme2defaults/yeet.json")
             if os.path.exists(os.path.join(os.path.dirname(_PLATFORM), p))), None)

sys.exit(R.finish())
