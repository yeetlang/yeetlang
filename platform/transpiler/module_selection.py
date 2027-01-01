"""`yeet-platform modules` and `yeet-platform deps` (module selection design v0.1, §3.2, §3.5, §3.6).

`modules` is the one command that shows or changes which modules a platform build is made
from; everything else reads platform/modules.local.json through platform_dirs. `deps` turns the
selection into the system packages a machine needs: the toolchain's own, every selected module's
`build.system_libraries`, and the few packages a module needs that no library name says
(SYSTEM_EXTRAS). One table, LIBRARY_PACKAGES, maps a library name as manifests write it to its
Debian / Ubuntu packages; install_deps.sh and check_deps.sh ask this module instead of keeping
lists of their own.
"""
import glob
import json
import os
import subprocess
import sys

try:
    from . import platform_dirs, modpaths
except ImportError:
    import platform_dirs, modpaths

# The packages the toolchain needs whatever modules are selected: the transpiler and its gate.
TOOLCHAIN_PACKAGES = [
    ("python3", "runs the transpiler, the gate and check_deps"),
    ("build-essential", "g++ (C++17) and make"),
    ("cmake", "the SDK build and the modules' C++ tests"),
    ("git", "fetching wads, and Blend2D's source"),
    ("catch2", "the modules' C++ unit tests"),
    ("python3-clang", "libclang for the gate's blocking-call check (H6)"),
    ("clang", "clang++ for regenerating manifests from headers (O6)"),
    ("lldb", "yeet debug and its DAP adapter"),
    ("valgrind", "the memory checks in the transpiler suites"),
    ("python3-jsonschema", "validating manifests against their schema"),
    ("vim", "the Vim plugin's test (editors/vim: check --json in the location list)"),
]

# A library name as a manifest's build.system_libraries writes it -> the packages that provide
# its headers and library. [] = part of the C library. SOURCE = built from source by
# install_deps.sh (no package carries a usable build).
SOURCE = "source"
LIBRARY_PACKAGES = {
    "argon2": ["libargon2-dev"],
    "asound": ["libasound2-dev"],
    "blend2d": SOURCE,
    "crypto": ["libssl-dev"],
    "curl": ["libcurl4-openssl-dev"],
    "dl": [],
    "pthread": [],
    "sqlite3": ["libsqlite3-dev"],
    "ssl": ["libssl-dev"],
    "xcb": ["libxcb1-dev"],
}

# What a module needs that no library name says: headers of a library it does not link, a
# library it loads at run time, a driver, a tool its `requires` names.
SYSTEM_EXTRAS = {
    "Yeet.Hardware.Serial": [("socat", "a virtual null-modem cable: Serial's tests and demos/serial-link "
                                       "open real ttys through it")],
    "Yeet.Graphics.UI": [("libxcb-xinput-dev", "<xcb/xinput.h>"),
                         ("libxkbcommon0", "the keyboard layout, loaded at run time"),
                         ("libxkbcommon-x11-0", "the keyboard layout, loaded at run time")],
}


# ── Facts about modules ──────────────────────────────────────────────────────

def system_libraries(root):
    """The system libraries a module's manifests name (build.system_libraries), sorted."""
    libs = set()
    for mp in glob.glob(os.path.join(root, "extern", "manifests", "*.manifest.json")):
        try:
            with open(mp, encoding="utf-8") as f:
                build = json.load(f).get("build") or {}
        except (OSError, ValueError):
            continue
        libs |= set(build.get("system_libraries") or [])
    return sorted(libs)


def unknown_libraries(roots):
    """[(module path, library)] for every library a module names that LIBRARY_PACKAGES lacks."""
    return [(platform_dirs.module_path(r), lib) for r in roots for lib in system_libraries(r)
            if lib not in LIBRARY_PACKAGES]


_LDCONFIG = None


def library_present(lib):
    """Is the shared library lib<lib>.so on this machine: in ldconfig's cache, or in one of the
    usual directories (the probe CmdModule.libPresent: makes, without a shell)."""
    global _LDCONFIG
    if LIBRARY_PACKAGES.get(lib) == []:
        return True
    stem = f"lib{lib}.so"
    if _LDCONFIG is None:
        try:
            _LDCONFIG = subprocess.run(["ldconfig", "-p"], capture_output=True, text=True).stdout
        except OSError:
            _LDCONFIG = ""
    if stem in _LDCONFIG:
        return True
    dirs = ["/usr/lib", "/usr/local/lib", "/usr/local/lib64"] + \
        sorted(d for d in glob.glob("/usr/lib/*") if os.path.isdir(d))
    return any(name.startswith(stem) for d in dirs if os.path.isdir(d) for name in os.listdir(d))


def describe(platform_dir=None):
    """Every present module, with what the selection says about it."""
    sel = platform_dirs.selection(platform_dir)
    excluded = set(sel["excluded"])
    out = []
    for root in sel["present"]:
        p = platform_dirs.module_path(root)
        libs = system_libraries(root)
        out.append({
            "path": p,
            "selected": p not in excluded,
            "compulsory": modpaths.is_compulsory(p),
            "system_libraries": [{"name": lib, "present": library_present(lib)} for lib in libs],
        })
    return sel, out


# ── Packages for a selection ─────────────────────────────────────────────────

def packages(roots):
    """(apt packages in install order, source builds) for these modules plus the toolchain.
    Raises ValueError naming any library LIBRARY_PACKAGES does not know."""
    unknown = unknown_libraries(roots)
    if unknown:
        raise ValueError("no package is known for: " + ", ".join(f"{lib} ({p})" for p, lib in unknown)
                         + " — add it to module_selection.LIBRARY_PACKAGES")
    order, seen, source = [], set(), []

    def add(pkg):
        if pkg not in seen:
            seen.add(pkg)
            order.append(pkg)

    for pkg, _why in TOOLCHAIN_PACKAGES:
        add(pkg)
    for root in roots:
        for lib in system_libraries(root):
            pk = LIBRARY_PACKAGES[lib]
            if pk == SOURCE:
                if lib not in source:
                    source.append(lib)
            else:
                for x in pk:
                    add(x)
        for pkg, _why in SYSTEM_EXTRAS.get(platform_dirs.module_path(root), []):
            add(pkg)
    return order, source


def what_changes(before, after):
    """Lines saying what moving from selection `before` to `after` (lists of roots) changes."""
    b = {platform_dirs.module_path(r) for r in before}
    a = {platform_dirs.module_path(r) for r in after}
    (pb, sb), (pa, sa) = packages(before), packages(after)
    lines = []
    for p in sorted(b - a):
        lines.append(f"excluded {p}")
    for p in sorted(a - b):
        lines.append(f"selected {p}")
    gone = [x for x in pb if x not in pa] + [f"{x} (built from source)" for x in sb if x not in sa]
    new = [x for x in pa if x not in pb] + [f"{x} (built from source)" for x in sa if x not in sb]
    if gone:
        lines.append("no longer needed: " + ", ".join(gone) + " (installed packages stay installed)")
    if new:
        lines.append("needed again: " + ", ".join(new) + " (./install_deps.sh installs any that are missing)")
    return lines


# ── yeet-platform modules ────────────────────────────────────────────────────

def _csv(s):
    return [x.strip() for x in s.split(",") if x.strip()]


def add_parsers(sub):
    p = sub.add_parser("modules", help="Show or change which modules the platform build is made from "
                                       "(platform/modules.local.json)")
    show = p.add_argument_group("showing")
    show.add_argument("--all", action="store_true",
                      help="Show every present module; the excluded ones are tagged")
    show.add_argument("--json", action="store_true", help="The same, as JSON")
    change = p.add_mutually_exclusive_group()
    change.add_argument("--exclude", type=_csv, metavar="PATH[,PATH...]",
                        help="Exclude these modules, and write the selection file")
    change.add_argument("--include", type=_csv, metavar="PATH[,PATH...]",
                        help="Select these modules again, and write the selection file")
    change.add_argument("--include-all", action="store_true",
                        help="Clear every exclusion, and write the selection file")
    change.add_argument("--config", metavar="FILE",
                        help="Make FILE's selection the current one, and write the selection file")
    d = sub.add_parser("deps", help="The system packages this platform build needs "
                                    "(the toolchain, plus every selected module's)")
    d.add_argument("--apt", action="store_true", help="Only the apt package names, one per line")
    d.add_argument("--source", action="store_true",
                   help="Only the libraries install_deps.sh builds from source, one per line")
    d.add_argument("--libraries", action="store_true",
                   help="Only the system libraries the selected modules link, one per line")


def _change(args, platform_dir):
    path = platform_dirs.selection_file(platform_dir)
    sel = platform_dirs.selection(platform_dir)
    present = [platform_dirs.module_path(r) for r in sel["present"]]
    current = set(sel["excluded"])
    if args.exclude:
        new = current | set(args.exclude)
    elif args.include:
        unknown = [x for x in args.include if x not in present]
        if unknown:
            raise platform_dirs.SelectionError(f"no such module: {', '.join(unknown)}")
        new = current - set(args.include)
    elif args.include_all:
        new = set()
    else:
        got = platform_dirs.read_exclusions(args.config)
        if got is None:
            raise platform_dirs.SelectionError(f"{args.config}: no such file")
        new = set(got)
    problems = platform_dirs.selection_problems(new, platform_dir)
    if problems:
        raise platform_dirs.SelectionError("the selection was not changed (module selection design §3.4):\n"
                                           + "\n".join(f"  ✗ {m}" for m in problems))
    before = sel["selected"]
    platform_dirs.write_exclusions(path, new)
    after = platform_dirs.module_roots(platform_dir)
    lines = what_changes(before, after)
    print(f"  Wrote {path}", file=sys.stderr)
    for ln in lines or ["nothing changed"]:
        print(f"    {ln}", file=sys.stderr)
    if lines:
        print("  Run `yeet-platform test all`, then `install`, to rebuild the SDK with this selection.", file=sys.stderr)


def cmd_modules(args, platform_dir=None):
    if args.exclude or args.include or args.include_all or args.config:
        _change(args, platform_dir)
        return
    sel, rows = describe(platform_dir)
    if not args.all:
        rows = [r for r in rows if r["selected"]]
    if args.json:
        print(json.dumps({"source": sel["source"], "excluded": sel["excluded"], "modules": rows}, indent=2))
        return
    n_sel = len(sel["selected"])
    src = os.path.relpath(sel["source"], os.getcwd()) if sel["source"] else "no selection file: every module"
    print(f"  {n_sel} of {len(sel['present'])} modules selected ({src})")
    width = max(len(r["path"]) for r in rows) if rows else 0
    for r in rows:
        tag = "excluded  " if not r["selected"] else ("compulsory" if r["compulsory"] else "optional  ")
        libs = "  ".join(f"{x['name']} {'✓' if x['present'] else '✗'}" for x in r["system_libraries"])
        print(f"  {r['path']:<{width}}  {tag}  {libs}")


def cmd_deps(args, platform_dir=None):
    roots = platform_dirs.module_roots(platform_dir)
    try:
        apt, source = packages(roots)
    except ValueError as e:
        print(f"\n  Error: {e}\n", file=sys.stderr)
        sys.exit(1)
    if args.apt:
        print("\n".join(apt))
        return
    if args.source:
        if source:
            print("\n".join(source))
        return
    if args.libraries:
        libs = sorted({lib for r in roots for lib in system_libraries(r)})
        print("\n".join(libs))
        return
    print("  Toolchain:")
    for pkg, why in TOOLCHAIN_PACKAGES:
        print(f"    {pkg:<22} {why}")
    print(f"  Modules ({len(roots)} selected):")
    for root in roots:
        p = platform_dirs.module_path(root)
        libs = system_libraries(root)
        extras = SYSTEM_EXTRAS.get(p, [])
        if not libs and not extras:
            continue
        parts = []
        for lib in libs:
            pk = LIBRARY_PACKAGES.get(lib)
            parts.append(f"{lib} ({'built from source' if pk == SOURCE else ', '.join(pk) or 'libc'})")
        parts += [f"{pkg} ({why})" for pkg, why in extras]
        print(f"    {p}: " + "; ".join(parts))
