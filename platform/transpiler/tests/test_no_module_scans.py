#!/usr/bin/env python3
"""
test_no_module_scans.py — no Python lists the platform's modules behind platform_dirs' back
(module selection design §3.10, T3).

platform_dirs is the one place that knows which modules are PRESENT (every
platform/modules/<Path>/ with a manifest) and which are SELECTED (present minus
platform/modules.local.json's exclusions). A tool or test that globs or lists
platform/modules itself sees every directory, so with a module excluded it builds,
links or checks what the selection left out: the bypass this suite stops at the
moment it is written. Use platform_dirs.present_roots() for what reads the tree's
source (documentation, source checks, generators) and module_roots() for anything
that builds, links or tests the platform.

The scan is textual: it looks for the shapes a directory listing of the modules
takes (a glob with "modules" then "*", "platform/modules/*", os.listdir/scandir
over a modules path). A test that plants such a file checks the scan itself.
"""
import os
import re
import sys
import tempfile

_HERE = os.path.dirname(os.path.abspath(__file__))
_TRANSPILER = os.path.dirname(_HERE)
_REPO = os.path.dirname(os.path.dirname(_TRANSPILER))
sys.path.insert(0, _HERE)
from _report import Reporter  # noqa: E402

R = Reporter("No module scans   (platform_dirs is the one list of platform modules, §3.10)")

# The shapes of a listing of platform/modules. Each is matched against one line.
_SCANS = [
    re.compile(r"""["']platform/modules/\*"""),                              # "platform/modules/*/extern"
    re.compile(r"""["']modules["']\s*,\s*["']\*["']"""),                      # join(..., "modules", "*", ...)
    re.compile(r"""\b(?:MODULES|MODULES_DIR|_MODULES|_mods|mods)\s*,\s*["']\*["']"""),   # join(MODULES, "*", ...)
    re.compile(r"""\b(?:listdir|scandir)\(\s*(?:MODULES|MODULES_DIR|_MODULES|_mods|mods)\s*\)"""),
    re.compile(r"""\b(?:listdir|scandir)\(\s*os\.path\.join\([^)]*["']modules["']\s*\)"""),
]

# The one module allowed to list the directory, and this suite (its patterns name the shapes).
_ALLOWED = {
    os.path.join("platform", "transpiler", "platform_dirs.py"),
    os.path.join("platform", "transpiler", "tests", "test_no_module_scans.py"),
}
_SKIP_DIRS = {".git", "__pycache__", "build", "node_modules", "vendor"}


def scans_in(path):
    """[(line number, line)] of every line of `path` that lists platform/modules."""
    hits = []
    try:
        with open(path, encoding="utf-8", errors="replace") as f:
            for n, line in enumerate(f, 1):
                code = line.split("#", 1)[0]          # a comment that names the shape is not a scan
                if any(p.search(code) for p in _SCANS):
                    hits.append((n, line.strip()))
    except OSError:
        pass
    return hits


def python_files(root):
    for d, dirs, files in os.walk(root):
        dirs[:] = [x for x in dirs if x not in _SKIP_DIRS]
        for f in files:
            if f.endswith(".py"):
                yield os.path.join(d, f)


# ── the scan finds what it should ─────────────────────────────────────────────
R.section("the scan recognises a listing of platform/modules")
_PLANTS = {
    'glob.glob(os.path.join(root, "platform", "modules", "*", "extern"))': True,
    'glob.glob(os.path.join(ROOT, "platform/modules/*/extern/manifests/*.json"))': True,
    'glob.glob(os.path.join(MODULES, "*", "extern", "registry.json"))': True,
    'for d in sorted(os.listdir(MODULES)):': True,
    'dirs = os.listdir(os.path.join(root, "platform", "modules"))': True,
    'roots = platform_dirs.present_roots(platform_dir)': False,
    'glob.glob(os.path.join(root, "extern", "manifests", "*.manifest.json"))': False,
    '# glob.glob(os.path.join(root, "platform", "modules", "*"))  (a comment)': False,
}
with tempfile.TemporaryDirectory(prefix="yeet_lint_") as tmp:
    for i, (text, want) in enumerate(_PLANTS.items()):
        p = os.path.join(tmp, f"planted_{i}.py")
        with open(p, "w") as f:
            f.write("import glob, os\n" + text + "\n")
        got = bool(scans_in(p))
        R.record(f"{'flagged' if want else 'not flagged'}: {text[:70]}", got == want,
                 f"scans_in -> {scans_in(p)}")

# ── the tree has none ─────────────────────────────────────────────────────────
R.section("no Python in the tree lists platform/modules outside platform_dirs")
offenders = []
for p in python_files(_REPO):
    rel = os.path.relpath(p, _REPO)
    if rel in _ALLOWED:
        continue
    offenders += [f"{rel}:{n}: {line}" for n, line in scans_in(p)]
R.record("every listing of the modules goes through platform_dirs (present_roots / module_roots)",
         not offenders,
         "use platform_dirs.present_roots() (the tree's source) or module_roots() (what builds):\n"
         + "\n".join(offenders))

sys.exit(R.finish())
