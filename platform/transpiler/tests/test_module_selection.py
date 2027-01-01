#!/usr/bin/env python3
"""
test_module_selection.py — which modules a platform build is made from (module selection design
v0.1, §3.1–§3.4; testing layer T1).

Why this suite exists
---------------------
platform/modules.local.json excludes modules from a platform build without deleting them.
Everything that builds, links or tests reads the selection through platform_dirs.module_roots(),
so a mistake here changes what every stage sees. This suite pins the rules: no file selects
everything; Core and Foundation cannot be excluded; a module cannot be excluded while a
selected one depends on it or its tests import it; an unknown name fails; a file that cannot
be parsed is an error, never read as "no file"; and the fingerprint follows what is present,
not what is selected.

It runs on a temporary copy of platform/modules holding only what the selection reads (each
module's manifests and its tests' .yeet files), so nothing in the real tree changes.

    python3 test_module_selection.py
"""

import glob
import os
import shutil
import sys
import tempfile

_HERE = os.path.dirname(os.path.abspath(__file__))
_TRANSPILER = os.path.dirname(_HERE)
sys.path.insert(0, _HERE)
sys.path.insert(0, _TRANSPILER)
from _report import Reporter  # noqa: E402
import platform_dirs  # noqa: E402

R = Reporter("Module selection   (platform/modules.local.json: present, selected, validation)")
_REAL_MODULES = platform_dirs.MODULES


def make_tree():
    """A platform dir whose modules/ copies each real module's manifests and tests' sources."""
    plat = tempfile.mkdtemp(prefix="yeet_sel_")
    for root in platform_dirs.present_roots():
        name = os.path.basename(root)
        for src in glob.glob(os.path.join(root, "extern", "manifests", "*.json")) + \
                glob.glob(os.path.join(root, "tests", "**", "*.yeet"), recursive=True):
            dst = os.path.join(plat, "modules", name, os.path.relpath(src, root))
            os.makedirs(os.path.dirname(dst), exist_ok=True)
            shutil.copyfile(src, dst)
    return plat


def write(plat, text):
    with open(platform_dirs.selection_file(plat), "w") as f:
        f.write(text)


def error_of(fn):
    try:
        fn()
    except platform_dirs.SelectionError as e:
        return str(e)
    return None


PLAT = make_tree()
PRESENT = [platform_dirs.module_path(r) for r in platform_dirs.present_roots(PLAT)]


def selected(plat=PLAT):
    return [platform_dirs.module_path(r) for r in platform_dirs.module_roots(plat)]


# ── No file, empty file ──────────────────────────────────────────────────────
R.section("No file selects every present module")
if len(PRESENT) == len(platform_dirs.present_roots()) and len(PRESENT) > 30:
    R.ok(f"the copy holds every module ({len(PRESENT)})")
else:
    R.fail("the temporary copy holds every module", f"{len(PRESENT)} copied")
sel = platform_dirs.selection(PLAT)
if selected() == PRESENT and sel["source"] is None and sel["excluded"] == []:
    R.ok("no selection file: selected == present, no source")
else:
    R.fail("no selection file: selected == present", f"{sel['source']} {sel['excluded']}")
write(PLAT, '{"exclude": []}')
sel = platform_dirs.selection(PLAT)
if selected() == PRESENT and sel["source"] == platform_dirs.selection_file(PLAT):
    R.ok('{"exclude": []}: every module selected, the file is the source')
else:
    R.fail('{"exclude": []} selects every module', str(sel["excluded"]))

# ── Excluding ────────────────────────────────────────────────────────────────
R.section("An exclusion takes effect in every list that builds")
write(PLAT, '{"exclude": ["Yeet.Database.MySQL"]}')
s = selected()
if "Yeet.Database.MySQL" not in s and len(s) == len(PRESENT) - 1:
    R.ok("MySQL excluded: one fewer module selected")
else:
    R.fail("MySQL excluded", f"{len(s)} selected")
ext = [os.path.basename(os.path.dirname(d)) for d, _ in platform_dirs.platform_extern_dirs(PLAT)]
flags = platform_dirs.include_flags(PLAT)
if "Yeet.Database.MySQL" not in ext and not any("Yeet.Database.MySQL" in f for f in flags):
    R.ok("platform_extern_dirs and include_flags leave it out")
else:
    R.fail("platform_extern_dirs and include_flags leave MySQL out")
if [platform_dirs.module_path(r) for r in platform_dirs.present_roots(PLAT)] == PRESENT:
    R.ok("present_roots still lists it")
else:
    R.fail("present_roots still lists an excluded module")
if platform_dirs.fingerprint_dirs(PLAT) == platform_dirs.present_roots(PLAT):
    R.ok("the fingerprint follows present, so toggling an exclusion cannot bump version.txt")
else:
    R.fail("the fingerprint follows present modules")
if platform_dirs.module_root("Yeet.Database.MySQL", PLAT):
    R.ok("module_root still finds it by name")
else:
    R.fail("module_root finds an excluded module by name")

write(PLAT, '{"exclude": ["Yeet.Net.OTLP", "Yeet.Net.HTTP"]}')
if not ({"Yeet.Net.HTTP", "Yeet.Net.OTLP"} & set(selected())):
    R.ok("HTTP with OTLP (which depends on it) excluded together")
else:
    R.fail("HTTP and OTLP excluded together")

write(PLAT, '{"exclude": ["Yeet.Database.MySQL", "Yeet.Database.MySQL"]}')
if platform_dirs.selection(PLAT)["excluded"] == ["Yeet.Database.MySQL"]:
    R.ok("a name listed twice counts once")
else:
    R.fail("duplicate names collapse")

# ── Refused ──────────────────────────────────────────────────────────────────
R.section("Refused: compulsory, unknown, still needed")
for name in ("Yeet.Core", "Yeet.Foundation.OS", "Yeet.Foundation.TLS"):
    write(PLAT, '{"exclude": ["%s"]}' % name)
    e = error_of(lambda: platform_dirs.module_roots(PLAT))
    if e and "Core and Foundation modules cannot be excluded" in e:
        R.ok(f"{name} cannot be excluded")
    else:
        R.fail(f"{name} cannot be excluded", e or "accepted")

write(PLAT, '{"exclude": ["Yeet.Database.MySQl"]}')
e = error_of(lambda: platform_dirs.module_roots(PLAT))
if e and "no such module" in e and "did you mean Yeet.Database.MySQL" in e:
    R.ok("a typo fails, with the nearest name")
else:
    R.fail("a typo fails with a suggestion", e or "accepted")

write(PLAT, '{"exclude": ["Yeet.Net.Sockets"]}')
e = error_of(lambda: platform_dirs.module_roots(PLAT)) or ""
want = ["Yeet.Net.WebSocket is selected (Yeet.Net.WebSocket depends on it)",
        "Yeet.Net.HTTP is selected (Yeet.Net.HTTP has tests that import it)",
        "Yeet.System.FFI is selected (Yeet.System.FFI has tests that import it)"]
missing = [w for w in want if w not in e]
if not missing:
    R.ok("Sockets: refused while WebSocket (build), HTTP and FFI (tests) are selected")
else:
    R.fail("Sockets names every dependent", "missing: " + "; ".join(missing))

write(PLAT, '{"exclude": ["Yeet.Net.HTTP"]}')
e = error_of(lambda: platform_dirs.module_roots(PLAT)) or ""
if "Yeet.Net.OTLP is selected" in e:
    R.ok("HTTP alone: refused while OTLP depends on it")
else:
    R.fail("HTTP alone is refused", e or "accepted")

write(PLAT, '{"exclude": ["Yeet.Net.Sockets", "Yeet.Net.WebSocket", "Yeet.Net.HTTP", '
            '"Yeet.Net.OTLP", "Yeet.System.FFI"]}')
if not ({"Yeet.Net.Sockets", "Yeet.System.FFI"} & set(selected())):
    R.ok("Sockets with everything that needs it: accepted")
else:
    R.fail("Sockets with its dependents is accepted")

write(PLAT, '{"exclude": ["Yeet.Graphics.Bitmap"]}')
e = error_of(lambda: platform_dirs.module_roots(PLAT)) or ""
if "Yeet.Graphics.UI is selected" in e:
    R.ok("Bitmap: refused while UI needs it")
else:
    R.fail("Bitmap names UI", e or "accepted")

# ── Files that cannot be used ────────────────────────────────────────────────
R.section("A file that cannot be used is an error, never \"no file\"")
bad = [("not JSON", '{"exclude": ["Yeet.Database.MySQL"'),
       ("not an object", '["Yeet.Database.MySQL"]'),
       ("an unknown key", '{"exclude": [], "include": ["Yeet.Net.HTTP"]}'),
       ("exclude not a list", '{"exclude": "Yeet.Database.MySQL"}'),
       ("a non-string entry", '{"exclude": [3]}'),
       ("empty", "")]
for what, text in bad:
    write(PLAT, text)
    e = error_of(lambda: platform_dirs.module_roots(PLAT))
    if e and platform_dirs.selection_file(PLAT) in e:
        R.ok(f"{what}: an error naming the file")
    else:
        R.fail(f"{what}: an error", e or "read as a selection")

# ── The cache follows the file ───────────────────────────────────────────────
R.section("Changes to the file are seen at once")
write(PLAT, '{"exclude": ["Yeet.Database.MySQL"]}')
a = selected()
write(PLAT, '{"exclude": ["Yeet.Database.SQLite"]}')
b = selected()
os.remove(platform_dirs.selection_file(PLAT))
c = selected()
if "Yeet.Database.MySQL" not in a and "Yeet.Database.SQLite" not in b and "Yeet.Database.MySQL" in b \
        and c == PRESENT:
    R.ok("edit, edit, delete: each read sees the current file")
else:
    R.fail("the cache follows the file")

# ── Writing ──────────────────────────────────────────────────────────────────
R.section("write_exclusions")
p = platform_dirs.selection_file(PLAT)
platform_dirs.write_exclusions(p, ["Yeet.Graphics.UI", "Yeet.Database.MySQL", "Yeet.Graphics.UI"])
if platform_dirs.read_exclusions(p) == ["Yeet.Database.MySQL", "Yeet.Graphics.UI"]:
    R.ok("written sorted, once each, and read back")
else:
    R.fail("write_exclusions round-trips", str(platform_dirs.read_exclusions(p)))
platform_dirs.write_exclusions(p, [])
if platform_dirs.read_exclusions(p) == []:
    R.ok("an empty list writes a valid file")
else:
    R.fail("an empty list round-trips")

# ── Programs that import an excluded module (the gate leaves them out) ───────
R.section("Programs that import an excluded module")
write(PLAT, '{"exclude": ["Yeet.Database.MySQL"]}')
_mysql_prog = "import Yeet.Foundation.Data;\nimport Yeet.Database.MySQL;\nclass App { }\n"
_named = "import Yeet.Database.MySQL: MySQLConnection;\n"
_data_prog = "import Yeet.Foundation.Data;\nclass App { }\n"
if platform_dirs.excluded_imports(_mysql_prog, PLAT) == ["Yeet.Database.MySQL"]:
    R.ok("a program importing MySQL names it")
else:
    R.fail("excluded_imports names MySQL", str(platform_dirs.excluded_imports(_mysql_prog, PLAT)))
if platform_dirs.excluded_imports(_named, PLAT) == ["Yeet.Database.MySQL"]:
    R.ok("a selective import (import M: Name;) counts")
else:
    R.fail("a selective import counts", str(platform_dirs.excluded_imports(_named, PLAT)))
if platform_dirs.excluded_imports(_data_prog, PLAT) == []:
    R.ok("a program importing only selected modules is kept")
else:
    R.fail("a program with no excluded import is kept")
if platform_dirs.excluded_imports("// import Yeet.Database.MySQL;\nclass App { }\n", PLAT) == []:
    R.ok("an import in a comment does not count")
else:
    R.fail("an import in a comment is ignored")
_ex = platform_dirs.excluded_exports(PLAT)
if _ex and set(_ex.values()) == {"Yeet.Database.MySQL"}:
    R.ok(f"excluded_exports maps {len(_ex)} exported names to MySQL, and only MySQL")
else:
    R.fail("excluded_exports maps the excluded module's names", str(sorted(set(_ex.values()))))
_note = platform_dirs.excluded_note(["Yeet.Database.MySQL"])
if "Yeet.Database.MySQL" in _note and "excluded" in _note:
    R.ok("the note a runner prints names the module")
else:
    R.fail("the note names the module", _note)
os.unlink(platform_dirs.selection_file(PLAT))
if platform_dirs.excluded_imports(_mysql_prog, PLAT) == [] and platform_dirs.excluded_exports(PLAT) == {}:
    R.ok("no selection file: nothing is ever left out")
else:
    R.fail("with no selection file nothing is left out")

# ── An SDK built with a different selection ──────────────────────────────────
R.section("A program importing a module the SDK lacks is built from source")
_argv, sys.argv = sys.argv, [sys.argv[0]]
import yeetc  # noqa: E402
sys.argv = _argv
SDK = tempfile.mkdtemp(prefix="yeet_sdk_")
os.makedirs(os.path.join(SDK, "lib"))
for _p in ("Yeet.Core", "Yeet.Foundation.Data", "Yeet.Foundation.OS", "Yeet.Foundation.EventLoop"):
    open(os.path.join(SDK, "lib", yeetc._module_lib(_p)), "w").close()
import contextlib as _cl, io as _io
with _cl.redirect_stderr(_io.StringIO()) as _err:
    got_data = yeetc._sdk_for_program(SDK, {"Yeet.Foundation.Data"})
    got_mysql = yeetc._sdk_for_program(SDK, {"Yeet.Foundation.Data", "Yeet.Database.MySQL"})
_mysql_left_out = R.left_out("MySQL's library missing: built from source (MySQL itself excluded here)",
                             "import Yeet.Database.MySQL;\n")
if got_data == SDK:
    R.ok("every imported module's library in the SDK: the SDK is used")
else:
    R.fail("the SDK is used when it holds every imported module", str(got_data))
if _mysql_left_out:
    pass
elif got_mysql is None and "built without Yeet.Database.MySQL" in _err.getvalue():
    R.ok("MySQL's library missing: built from source, with a warning naming it")
else:
    R.fail("a module the SDK lacks is built from source", str(got_mysql))
shutil.rmtree(SDK, ignore_errors=True)

# ── argon2 is required (module selection design §5) ──────────────────────────
R.section("argon2 is a required system library of Crypto (§5)")
import json as _json  # noqa: E402
import modpaths  # noqa: E402
_crypto = platform_dirs.module_root("Yeet.Foundation.Crypto")
_cb = _json.load(open(glob.glob(os.path.join(_crypto, "extern", "manifests", "*.manifest.json"))[0]))["build"]
R.record("Crypto's build.system_libraries name argon2", "argon2" in (_cb.get("system_libraries") or []), str(_cb))
_still = [os.path.relpath(p, _TRANSPILER) for r in platform_dirs.present_roots()
          for p in glob.glob(os.path.join(r, "extern", "manifests", "*.manifest.json"))
          if "optional_system_libraries" in (_json.load(open(p)).get("build") or {})]
R.record("no manifest carries optional_system_libraries", not _still, ", ".join(_still))
try:
    modpaths.resolved_system_libraries({"system_libraries": ["ssl"],
                                        "optional_system_libraries": [{"lib": "argon2", "header": "argon2.h"}]})
    R.fail("a manifest with optional_system_libraries is refused", "no error")
except ValueError as e:
    R.record("a manifest with optional_system_libraries is refused, naming the fix",
             "build.system_libraries" in str(e), str(e))
_schema = _json.load(open(os.path.join(os.path.dirname(_TRANSPILER), "schemas", "manifest.schema.json")))
R.record("the manifest schema has no optional_system_libraries",
         "optional_system_libraries" not in _json.dumps(_schema), "")
import module_selection  # noqa: E402
R.record("`deps --apt` installs libargon2-dev for the compulsory set",
         "libargon2-dev" in module_selection.packages(platform_dirs.module_roots())[0], "")

# ── The real tree ────────────────────────────────────────────────────────────
R.section("The real tree")
if not os.path.exists(platform_dirs.selection_file()) or platform_dirs.module_roots():
    R.ok("the real tree's selection reads without error")
shutil.rmtree(PLAT, ignore_errors=True)

sys.exit(R.finish())
