#!/usr/bin/env python3
"""
yeetp — the Yeet platform driver: the Python side of `yeet-platform`.

    python3 yeetp.py build [scope] [--sanitize=address|thread]   compile the scope into the scratch area
    python3 yeetp.py test  [scope] [--from P | --only SUITE]       build it, then run its test phases
    python3 yeetp.py test --list                                   the phases, suites, modules and demos
    python3 yeetp.py bump  [major|minor|patch]                     bump platform/version.txt
    python3 yeetp.py bench run [<selector>…]          Scorecard: score this build on this machine
    python3 yeetp.py version

Everything here was `yeetc.py build-platform` and `yeetc.py bump` until platform
modules design v0.1 step P1 moved it: the developer driver (yeetc.py) keeps the
commands an app's or a wad's author uses, and this driver keeps the platform's —
the SDK build, its gate phases and scratch SDK, the install, the version. The
functions are the same ones, verbatim; what they share with yeetc.py (the
terminal helpers, the SDK path, the contract report's path) is imported from it.

Bootstrap: this file runs with no SDK and no `yeet` binary, exactly as
`yeetc.py build-platform` did — a fresh checkout builds its platform with
`python3 platform/transpiler/yeetp.py build`. The `yeet-platform` binary
(cli/platform.yeet) is a thin front over it, built afterwards.
"""

import sys
import os
import time
import argparse
import types
import subprocess
_HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, _HERE)                      # yeetc, the shared helpers
sys.path.insert(0, os.path.dirname(_HERE))     # transpiler.*
from transpiler.codegen import CppCodeGen
from yeetc import (red, green, yellow, dim, _run_with_spinner, _yeet_config_dir, _sdk_has_libs,
                   _CONTRACT_REPORT)

_YEETC = os.path.join(_HERE, 'yeetc.py')       # the developer driver, which the gate's test phases run

def _get_default_sdk_dir() -> str:
    return os.path.join(_yeet_config_dir(), "sdk")


def _save_sdk_path(sdk_dir: str):
    """Persist the SDK path to ~/.config/yeet/config so future builds can find it."""
    config_dir = _yeet_config_dir()
    os.makedirs(config_dir, exist_ok=True)
    config_path = os.path.join(config_dir, "config")
    # Read existing config lines (if any), replace or append sdk_dir entry
    lines = []
    if os.path.exists(config_path):
        with open(config_path, 'r') as f:
            lines = [l for l in f.readlines() if not l.startswith("sdk_dir=")]
    lines.append(f"sdk_dir={sdk_dir}\n")
    with open(config_path, 'w') as f:
        f.writelines(lines)


# ─────────────────────────────────────────────────────────────────────────────
# Platform fingerprint — what the scratch SDK is keyed on
# ─────────────────────────────────────────────────────────────────────────────
#
# The *source* content of platform/transpiler and every platform module under
# platform/modules/ (the native modules the SDK builds into libraries). The
# scratch SDK is keyed on it (_gate_sdk_key), and the result record carries it
# so install can refuse a build the tree has moved on from. It no longer bumps
# the version: since the yeet-platform commands spec the platform
# version changes only on `release` (or `bump`). Build artifacts and VCS noise
# are excluded — otherwise the fingerprint would change on every build even when
# no source did.

_HASH_EXCLUDE_DIRS  = {'__pycache__', '.git', '.mypy_cache', '.pytest_cache',
                       'node_modules', '.idea', '.vscode', 'build', 'cmake-build-debug',
                       'tests', 'interfaces'}


_HASH_EXCLUDE_EXTS  = {'.pyc', '.pyo', '.a', '.o', '.so', '.dylib', '.obj',
                       '.swp', '.tmp', '.log'}


_HASH_EXCLUDE_NAMES = {'.DS_Store'}


def _platform_source_dirs() -> list[str]:
    """The directories whose content defines the platform fingerprint:
    platform/transpiler and each platform module's directory under
    platform/modules/ (its yeet.json and extern/; tests/ and interfaces/ are
    excluded by the hash) — the same module directories _build_sdk_libraries
    copies into the SDK. An edit to a hosted native module changes the SDK's
    libraries, so it must change the fingerprint that bumps the version and keys
    the gate's scratch SDK (platform modules design v0.1 §4.1)."""
    try:
        from transpiler import platform_dirs
    except ImportError:
        import platform_dirs
    transpiler_dir = os.path.dirname(os.path.abspath(__file__))
    return platform_dirs.fingerprint_dirs() + [transpiler_dir]


def _platform_sources_hash() -> str:
    """Deterministic md5 over the source content of transpiler/ and every
    platform module (a directory that doesn't exist contributes nothing).

    Each eligible file contributes its root-relative path and its bytes, in
    sorted order, so the digest is stable across machines and runs. Build
    artifacts and any directory named in _HASH_EXCLUDE_DIRS are skipped —
    this includes __pycache__ at every depth, plus the tests/ and interfaces/
    directories (generated stubs / test suites don't count as platform changes).
    """
    import hashlib
    h = hashlib.md5()
    for root_dir in sorted(_platform_source_dirs()):
        if not os.path.isdir(root_dir):
            continue
        tag = os.path.basename(root_dir.rstrip(os.sep))
        collected = []
        for dirpath, dirnames, filenames in os.walk(root_dir):
            dirnames[:] = [d for d in dirnames if d not in _HASH_EXCLUDE_DIRS]
            for fname in filenames:
                if fname in _HASH_EXCLUDE_NAMES:
                    continue
                if os.path.splitext(fname)[1].lower() in _HASH_EXCLUDE_EXTS:
                    continue
                full = os.path.join(dirpath, fname)
                rel  = os.path.relpath(full, root_dir)
                collected.append((rel, full))
        for rel, full in sorted(collected, key=lambda x: x[0]):
            h.update(tag.encode('utf-8'))
            h.update(b'/')
            h.update(rel.replace(os.sep, '/').encode('utf-8'))
            h.update(b'\0')
            try:
                with open(full, 'rb') as f:
                    for chunk in iter(lambda: f.read(65536), b''):
                        h.update(chunk)
            except OSError:
                continue
    return h.hexdigest()


def _sdk_version_file() -> str:
    """Path to platform/version.txt — the single source of truth for the SDK
    (platform) version. It sits directly under platform/, the parent of both
    modules/ and transpiler/."""
    try:
        from transpiler.codegen_runtime import PLATFORM_DIR
    except ImportError:
        from codegen_runtime import PLATFORM_DIR
    return os.path.join(PLATFORM_DIR, 'version.txt')


def _read_sdk_version() -> str | None:
    """Return the SDK version string from platform/version.txt, or None."""
    path = _sdk_version_file()
    if not os.path.exists(path):
        return None
    try:
        with open(path) as f:
            v = f.read().strip()
            return v or None
    except OSError:
        return None


def _apply_bump(component: str = 'patch') -> tuple[str, str]:
    """Increment the SDK version in platform/version.txt by `component`
    ('major' | 'minor' | 'patch') and write it back (bare number, no newline).

    platform/version.txt is the source of truth for the SDK version. The CLI's
    embedded version is downstream: this also refreshes cli/assets/version.txt
    (a regular file — the payload populator skips symlinks, so it must not be a
    link) when that asset tree is present, so the next CLI build bakes the new
    value. Returns (old_version, new_version). Raises ValueError if the file is
    missing or its contents are not semver (X.Y.Z).
    """
    path = _sdk_version_file()
    current = _read_sdk_version()
    if current is None:
        raise ValueError(f"SDK version file not found: {path}")

    parts = current.split('.')
    if len(parts) != 3 or not all(p.isdigit() for p in parts):
        raise ValueError(f"version '{current}' is not semver (X.Y.Z)")

    major, minor, patch = int(parts[0]), int(parts[1]), int(parts[2])
    if component == 'major':
        major += 1; minor = 0; patch = 0
    elif component == 'minor':
        minor += 1; patch = 0
    else:  # patch
        patch += 1
    new_version = f'{major}.{minor}.{patch}'

    with open(path, 'w') as f:
        f.write(new_version)        # bare number, no trailing newline

    # Refresh the CLI's embedded version asset (a real file in cli/assets — the
    # payload populator skips symlinks, so this is intentionally not a link).
    try:
        repo_root = os.path.dirname(os.path.dirname(path))  # …/platform/version.txt → repo root
        cli_asset = os.path.join(repo_root, 'cli', 'assets', 'version.txt')
        if os.path.isdir(os.path.dirname(cli_asset)):
            with open(cli_asset, 'w') as cf:
                cf.write(new_version)
    except OSError:
        pass

    return current, new_version


def cmd_bump(args):
    """Bump the SDK version in platform/version.txt and print the new version."""
    try:
        old, new = _apply_bump(getattr(args, 'component', 'patch'))
    except ValueError as e:
        print(red(f"  Error: {e}"), file=sys.stderr)
        sys.exit(1)
    print(f"  {dim(old)} → {green(new)}  ({_sdk_version_file()})")


def _run_cmake(build_dir: str, label: str = "SDK", extra_defs: list = None,
               strict: bool = True) -> bool:
    """Run cmake configure + build + install in build_dir, with spinner.
    Returns True on success. On failure prints the diagnostic and exits — or,
    with strict=False (the gate's scratch SDK, which must fall back rather than
    abort the build), returns False."""
    import shutil

    def _fail(msg):
        print(red(f"\n  {msg}\n"), file=sys.stderr)
        if strict:
            sys.exit(1)
        return False

    # Wipe the cmake cache so stale -NOTFOUND values don't block new dependencies
    cmake_build = os.path.join(build_dir, "build")
    cmake_cache = os.path.join(cmake_build, "CMakeCache.txt")
    if os.path.exists(cmake_cache) and extra_defs:
        os.unlink(cmake_cache)
    if not shutil.which("cmake"):
        return _fail("Error: cmake not found — install cmake to use --build-platform")

    # Configure
    result, elapsed = _run_with_spinner(
        ["cmake", "-S", build_dir, "-B", os.path.join(build_dir, "build"),
         f"-DCMAKE_INSTALL_PREFIX={build_dir}"] + (extra_defs or []),
        f"  Configuring {label}..."
    )
    if result.returncode != 0:
        return _fail(f"cmake configure failed:\n\n{result.stderr}")
    print(green(f"  ✓ Configured {label}") + dim(f"  {elapsed:.1f}s"), file=sys.stderr)

    # Build
    cpu_count = os.cpu_count() or 4
    result, elapsed = _run_with_spinner(
        ["cmake", "--build", os.path.join(build_dir, "build"),
         "--", f"-j{cpu_count}"],
        f"  Building {label}..."
    )
    if result.returncode != 0:
        return _fail(f"cmake build failed:\n\n{result.stderr}")
    print(green(f"  ✓ Built {label}") + dim(f"  {elapsed:.1f}s"), file=sys.stderr)

    # Install (copies .a files and headers to sdk_dir/lib and sdk_dir/include)
    result, elapsed = _run_with_spinner(
        ["cmake", "--install", os.path.join(build_dir, "build")],
        f"  Installing {label}..."
    )
    if result.returncode != 0:
        return _fail(f"cmake install failed:\n\n{result.stderr}")
    print(green(f"  ✓ Installed {label}") + dim(f"  {elapsed:.1f}s"), file=sys.stderr)
    return True


def _build_core_pch(sdk_dir: str) -> None:
    """P2-15 build floor: precompile the installed yeet_core.h once, so every app
    built against the SDK skips re-parsing its ~119k preprocessed lines.

    An app's main.cpp includes yeet_core.h first, so GCC auto-uses a sibling
    `yeet_core.h.gch` when the flags match; a mismatch is silently ignored (GCC
    falls back to parsing the header), so this only ever speeds a build up, never
    changes its result. The .gch is rebuilt here on every SDK install — in lockstep
    with the header it mirrors — and removed if it can't be built, so a stale image
    can never outlive a header change. Best-effort: a failure is a warning.

    The flags must match what the app CMakeLists compiles main.cpp with
    (codegen_core): -std=gnu++17 (CMAKE_CXX_STANDARD 17, extensions on), no -O
    (apps set no build type), -fwrapv, and the hardening set — kept in sync by
    reusing HARDEN_COMPILE_FLAGS rather than repeating it.
    """
    import subprocess
    inc = os.path.join(sdk_dir, 'include', 'yeet')
    header = os.path.join(inc, 'yeet_core.h')
    gch = header + '.gch'
    # Never let a stale image survive: drop any existing .gch up front.
    try:
        if os.path.exists(gch):
            os.remove(gch)
    except OSError:
        pass
    if not os.path.exists(header):
        return
    try:
        from transpiler.codegen_core import HARDEN_COMPILE_FLAGS
    except ImportError:
        from codegen_core import HARDEN_COMPILE_FLAGS
    cxx = os.environ.get('CXX', 'g++')
    cmd = [cxx, '-std=gnu++17', '-fwrapv', *HARDEN_COMPILE_FLAGS,
           '-I', inc, '-I', os.path.join(sdk_dir, 'include'),
           '-x', 'c++-header', header, '-o', gch]
    try:
        r = subprocess.run(cmd, capture_output=True, text=True, timeout=600)
    except Exception as _e:   # noqa: BLE001 - best effort
        print(yellow(f"  ⚠ Could not precompile yeet_core.h ({_e}); apps will parse it each build"),
              file=sys.stderr)
        return
    if r.returncode != 0 or not os.path.exists(gch):
        print(yellow("  ⚠ Precompiling yeet_core.h failed; apps will parse it each build"),
              file=sys.stderr)
        if r.stderr:
            print(dim(r.stderr.strip()[-600:]), file=sys.stderr)
        try:
            if os.path.exists(gch):
                os.remove(gch)
        except OSError:
            pass
        return
    try:
        _kib = os.path.getsize(gch) // 1024
    except OSError:
        _kib = 0
    print(green("  ✓ Precompiled yeet_core.h → yeet_core.h.gch")
          + dim(f"  ({_kib} KiB; apps reuse it instead of re-parsing Core)"), file=sys.stderr)


def _sync_file(src: str, dst: str) -> bool:
    """Copy src to dst only if the content differs; return True if copied.

    Deliberately NOT shutil.copy2: copy2 keeps the source's modification time,
    and files unpacked from a package can be older than the objects already in
    the SDK's build tree, so make would skip recompiling them. A plain copy
    stamps dst with the current time; skipping unchanged files keeps untouched
    modules from rebuilding needlessly. dst may be a file path or a directory.
    """
    import shutil, filecmp
    if os.path.isdir(dst):
        dst = os.path.join(dst, os.path.basename(src))
    if os.path.exists(dst) and filecmp.cmp(src, dst, shallow=False):
        return False
    shutil.copyfile(src, dst)
    return True


def _copy_vendored_stb(sdk_dir: str) -> None:
    """Copy the vendored single-header libraries some modules use into the SDK
    (both src/ and include/). No manifest names them, so the per-module source
    copy misses them; Bitmap's sources include stb_image* (the headless UI
    encodes its PNGs through Bitmap since imports step 3-8b)."""
    src_dir = os.path.join(sdk_dir, 'src')
    inc_dir = os.path.join(sdk_dir, 'include', 'yeet')

    # Bitmap's sources use vendored third-party single-header libraries under
    # platform/vendor/stb (no manifest names them): stb_image.h,
    # stb_image_resize2.h and stb_image_write.h (the headless UI encodes its
    # PNGs through Bitmap since imports step 3-8b; it included stb_image_write.h
    # itself before). Copy each into the SDK (both src/ and include/) so
    # Bitmap's library compiles.
    _here = os.path.dirname(os.path.abspath(__file__))
    _vendor_stb = os.path.normpath(os.path.join(_here, '..', 'vendor', 'stb'))

    def _copy_vendored_header(name, required_for):
        for _cand in (
            os.path.join(_vendor_stb, name),
            '/usr/local/include/' + name,
            '/usr/include/' + name,
            '/usr/local/include/stb/' + name,
            '/usr/include/stb/' + name,
        ):
            if os.path.exists(_cand):
                _sync_file(_cand, os.path.join(src_dir, name))
                _sync_file(_cand, os.path.join(inc_dir, name))
                return True
        print("  \u26a0 %s not found; %s will not build. Place it at "
              "platform/vendor/stb/%s." % (name, required_for, name), file=sys.stderr)
        return False

    _copy_vendored_header('stb_image_write.h', "Bitmap's library")
    _copy_vendored_header('stb_image.h', "Bitmap's library")
    _copy_vendored_header('stb_image_resize2.h', "Bitmap's library")


def _manifest_files(source_dir: str):
    """(files, libraries) the manifests in source_dir/manifests name: every
    header and source (the module's and each variant's) and every library.
    The manifest names every file its module ships (native wad contract R4)."""
    import glob as _glob, json as _json
    files, libs = set(), set()
    for mp in sorted(_glob.glob(os.path.join(source_dir, 'manifests', '*.manifest.json'))):
        try:
            with open(mp, encoding='utf-8') as f:
                cpp = (_json.load(f).get('cpp') or {})
        except (OSError, ValueError):
            continue
        for part in [cpp] + list((cpp.get('variants') or {}).values()):
            if part.get('header'):
                files.add(part['header'])
            files.update(part.get('headers') or [])
            files.update(part.get('sources') or [])
            if part.get('lib'):
                libs.add(part['lib'])
    return files, libs


def _prune_sdk_sources(sdk_dir: str, source_dirs) -> list:
    """Remove the SDK's copies of first-party files (yeet_*.h / .cpp) that no
    manifest in source_dirs names any more (a module was renamed or removed —
    the stdlib's old yeet_stdlib_* names and its umbrella header since imports
    step 3-5b), and the libyeet_*.a libraries no manifest names. Vendored
    headers stay. Returns the removed file names."""
    import glob as _glob
    live, live_libs = set(), set()
    for d in source_dirs:
        files, libs = _manifest_files(d)
        live |= files
        live_libs |= libs
    removed = []
    for sub in ('src', os.path.join('include', 'yeet')):
        for p in sorted(_glob.glob(os.path.join(sdk_dir, sub, 'yeet_*'))):
            name = os.path.basename(p)
            if name in live or not name.endswith(('.h', '.cpp')):
                continue
            os.remove(p)
            removed.append(name)
    for p in sorted(_glob.glob(os.path.join(sdk_dir, 'lib', 'libyeet_*.a'))):
        name = os.path.basename(p)
        if name[len('lib'):-len('.a')] not in live_libs:
            os.remove(p)
            removed.append(name)
    return removed


def _copy_extern_sources(extern_dir: str, sdk_dir: str) -> int:
    """Copy the headers and sources that the manifests of `extern_dir`
    (platform/extern, or the stdlib) name into the SDK (headers to
    include/yeet, sources to src), found through the manifests rather than by
    a file-name prefix (native wad contract N8). Returns the number of sources
    copied."""
    if not extern_dir or not os.path.isdir(extern_dir):
        return 0
    src_dir = os.path.join(sdk_dir, 'src')
    inc_dir = os.path.join(sdk_dir, 'include', 'yeet')
    os.makedirs(src_dir, exist_ok=True)
    os.makedirs(inc_dir, exist_ok=True)
    files, _ = _manifest_files(extern_dir)
    n = 0
    for name in sorted(files):
        path = os.path.join(extern_dir, name)
        if not os.path.exists(path):
            continue
        if name.endswith(('.h', '.hpp')):
            _sync_file(path, inc_dir)
        else:
            _sync_file(path, src_dir)
            n += 1
    return n


def _sdk_cmake_defs() -> list:
    """The extra -D definitions an SDK build gets: Blend2D's header and library
    locations when Blend2D is installed somewhere cmake wouldn't look by
    itself, and the sanitizer flags under YEET_ASAN=1 (the apps built against
    such an SDK add the same flags, see _compile_sdk)."""
    import glob as _cg
    defs = []
    _b2d_h = (
        _cg.glob('/usr/local/include/blend2d/blend2d.h') +
        _cg.glob('/usr/include/blend2d/blend2d.h')
    )
    if _b2d_h:
        _b2d_lib = (
            _cg.glob('/usr/local/lib/libblend2d*') +
            _cg.glob('/usr/lib/libblend2d*') +
            _cg.glob('/usr/local/lib64/libblend2d*') +
            _cg.glob('/usr/lib/x86_64-linux-gnu/libblend2d*')
        )
        defs.append(f'-DBLEND2D_INCLUDE_DIR={os.path.dirname(_b2d_h[0])}')
        if _b2d_lib:
            defs.append(f'-DBLEND2D_LIB={_b2d_lib[0]}')
    if os.environ.get("YEET_ASAN") == "1":
        defs.append("-DCMAKE_CXX_FLAGS=-fsanitize=address,undefined -fno-omit-frame-pointer -g")
    elif os.environ.get("YEET_TSAN") == "1":
        defs.append("-DCMAKE_CXX_FLAGS=-fsanitize=thread -fno-omit-frame-pointer -g")
    return defs


def _build_sdk_libraries(platform_dir: str, out_dir: str, *, label: str = "Yeet SDK",
                         strict: bool = True) -> bool:
    """Build the platform into `out_dir` as an SDK: copy the headers and sources
    every platform module's manifests name (headers to include/yeet, sources to
    src), copy the vendored stb libraries no manifest names, drop the SDK's
    copies of files no manifest names any more, generate the CMakeLists from the
    manifests (one static library per module and per variant), then cmake
    configure + build (-j, ccache when present) + install (lib/, include/). This
    is the install step of build-platform and, with strict=False, the gate's
    scratch SDK (COMPILE_REUSE W2), which returns False on a failed build instead
    of exiting so the gate can fall back to monolithic test builds. Returns True
    when the SDK built."""
    try:
        from transpiler import platform_dirs
    except ImportError:
        import platform_dirs
    # Every native module the platform hosts: each platform module's extern/
    # under platform/modules/ (design v0.1 §4.1). Since P6 that is every module,
    # Core and Foundation included; each is copied into the SDK as its manifests
    # name its files.
    hosted = [d for d, _ in platform_dirs.platform_extern_dirs(platform_dir)]
    m = sum(_copy_extern_sources(d, out_dir) for d in hosted)
    _copy_vendored_stb(out_dir)
    print(green(f"  ✓ Copied {len(hosted)} platform module dir(s) ({m} sources, with their "
                f"headers) → {out_dir}"), file=sys.stderr)
    _pruned = _prune_sdk_sources(out_dir, hosted)
    if _pruned:
        print(green(f"  ✓ Removed {len(_pruned)} file(s) no manifest names any more (renamed or removed "
                    f"modules): {', '.join(_pruned)}"), file=sys.stderr)
    codegen = CppCodeGen()
    codegen.emit_platform_cmake(out_dir)
    print(green("  ✓ Generated CMakeLists.txt"), file=sys.stderr)
    return _run_cmake(out_dir, label=label, extra_defs=_sdk_cmake_defs(), strict=strict)


def _write_sdk_modules(sdk_dir: str, version: str, platform_dir: str) -> None:
    """Record which modules the installed SDK holds: <sdk_dir>/modules.json (module
    selection design §3.7) — the platform version, the selected and excluded module
    paths, and the selection file they came from (null: none, every module). What a
    build can link is still decided by each module's library being in lib/; this is
    the record a person, and `yeet-platform modules`, can read."""
    try:
        from transpiler import platform_dirs
    except ImportError:
        import platform_dirs
    import json as _json
    sel = platform_dirs.selection(platform_dir)
    data = {
        "version": version,
        "modules": [platform_dirs.module_path(r) for r in sel["selected"]],
        "excluded": sel["excluded"],
        "selection": sel["source"],
    }
    try:
        with open(os.path.join(sdk_dir, "modules.json"), "w") as f:
            _json.dump(data, f, indent=2)
            f.write("\n")
        print(dim(f"    Modules  : {len(data['modules'])} of {len(sel['present'])} "
                  f"(recorded → {os.path.join(sdk_dir, 'modules.json')})"), file=sys.stderr)
    except OSError as _e:
        print(yellow(f"  ⚠ Could not record the SDK's modules: {_e}"), file=sys.stderr)


# ── A platform module's C++ tests (design v0.1 §4.5) ─────────────────────────

def _hosted_manifest_index() -> dict:
    """{library: facts} for every native module the platform hosts, from the
    manifests platform_dirs lists: its directory, `cpp` (header, sources,
    variants), `build.dependencies` (libraries) and `build.system_libraries`. The link set of a
    module's tests is derived from it (its library, then its dependencies'
    in link order), as emit_app_cmake derives an app's."""
    try:
        from transpiler import platform_dirs, modpaths
    except ImportError:
        import platform_dirs, modpaths
    import glob as _glob, json as _json
    index = {}
    for d, _origin in platform_dirs.platform_extern_dirs():
        for p in sorted(_glob.glob(os.path.join(d, 'manifests', '*.manifest.json'))):
            try:
                with open(p) as f:
                    m = _json.load(f)
            except (OSError, ValueError):
                continue
            cpp = m.get('cpp') or {}
            if not cpp.get('lib'):
                continue
            build = m.get('build') or {}
            index[cpp['lib']] = {
                'module': m.get('module'), 'dir': d, 'header': cpp.get('header'),
                'sources': list(cpp.get('sources') or []), 'inline': bool(cpp.get('inline')),
                'variants': cpp.get('variants') or {},
                # sys_libs validated by modpaths.resolved_system_libraries.
                'deps': list(build.get('dependencies') or []), 'sys_libs': modpaths.resolved_system_libraries(build),
            }
    return index


def _link_set(seed, index: dict) -> tuple:
    """([libraries in static link order], [system libraries]) for a program that
    uses the hosted module(s) `seed` — one library name, or an iterable of them:
    each seed first, then every dependency after the libraries that depend on it
    (GNU ld resolves static archives left to right in one pass), with every
    system library of the closure. A dependency no manifest names is kept as a
    bare -l name."""
    seeds = [seed] if isinstance(seed, str) else list(seed)
    order, seen = [], set()

    def visit(l):
        if l in seen:
            return
        seen.add(l)
        order.append(l)
        for d in index.get(l, {}).get('deps', []):
            visit(d)
    for s in seeds:
        visit(s)
    # deps-first order of the closure, reversed: dependents before dependencies
    closure = set(order)
    done, topo = set(), []

    def deps_first(l):
        if l in done:
            return
        done.add(l)
        for d in sorted(index.get(l, {}).get('deps', [])):
            if d in closure:
                deps_first(d)
        topo.append(l)
    for l in sorted(closure):
        deps_first(l)
    libs = list(reversed(topo))
    sys_libs = []
    for l in libs:
        for s in index.get(l, {}).get('sys_libs', []):
            if s not in sys_libs:
                sys_libs.append(s)
    return libs, sys_libs


def _module_cpp_tests() -> list:
    """(label, module root, [test files]) for every installed platform module
    with tests/cpp/*.cpp (design v0.1 §4.5)."""
    try:
        from transpiler import platform_dirs
    except ImportError:
        import platform_dirs
    import glob as _glob
    out = []
    for root in platform_dirs.module_roots():
        files = sorted(_glob.glob(os.path.join(root, 'tests', 'cpp', '*.cpp')))
        if files:
            out.append((os.path.basename(root), root, files))
    return out


def _module_sanitizer_tests() -> list:
    """(label, module root, [test files]) for every installed module with
    tests/tsan/*.cpp — ThreadSanitizer tests (design v0.1 §4.5). They need a
    -fsanitize=thread build, so they are the 'needs-a-system' test class: kept
    out of the normal C++ phase and run only on the opt-in TSan lane."""
    try:
        from transpiler import platform_dirs
    except ImportError:
        import platform_dirs
    import glob as _glob
    out = []
    for root in platform_dirs.module_roots():
        files = sorted(_glob.glob(os.path.join(root, 'tests', 'tsan', '*.cpp')))
        if files:
            out.append((os.path.basename(root), root, files))
    return out


def _emit_module_tests_cmake(root: str, files: list, sdk_dir, index: dict, sanitize: str = None) -> str:
    """The CMakeLists for one module's tests/cpp: one executable per file, each
    linking the module's SDK library and its dependencies' (with their system
    libraries) from `sdk_dir` — the scratch SDK in the gate — or, with no SDK,
    compiling the module's and its dependencies' sources in, as the stdlib's
    hand-written CMakeLists does. The TSan lane (`sanitize='thread'`) always
    compiles the sources in, SDK or not, so the code under test is
    instrumented. A file that holds Catch2 TEST_CASEs links
    Catch2::Catch2WithMain; one with its own main() is a standalone harness
    (test_audio.cpp's shape). A file that includes a variant's header
    (`<base>_<variant>.h`) links the variant's library in place of the module's.
    UI's headers need Blend2D's include dir: found as
    emit_app_cmake finds it."""
    import glob as _glob, re as _re
    # Header → module maps, over every hosted module: a module's main header →
    # its library; a variant's header → (its module library, the variant library,
    # the variant's system libraries). A test links exactly the modules whose main
    # or variant header it reaches through its #includes, computed transitively:
    # a header-only test (UI's frame/backend) links nothing of its module, a test
    # that includes a variant's header links that variant, and a test that uses
    # another installed module — FFI's uses Sockets, UI's present test uses Render
    # (design v0.1 §3.4) — links it too. This reproduces exactly what the stdlib's
    # hand-written CMakeLists linked per target, from the manifests.
    main_h2lib, var_h2sub, hdr_path, dirs = {}, {}, {}, []
    for lib, f in index.items():
        if f.get('header'):
            main_h2lib[f['header']] = lib
        for var in (f.get('variants') or {}).values():
            if var.get('header') and var.get('lib'):
                var_h2sub[var['header']] = (lib, var['lib'], var.get('system_libraries'))
        if f.get('dir') and f['dir'] not in dirs:
            dirs.append(f['dir'])
    for d in dirs:
        for p in _glob.glob(os.path.join(d, '*.h')):
            hdr_path.setdefault(os.path.basename(p), p)
    _inc_re = _re.compile(r'#include\s+"(yeet_[^"]+\.h)"')

    def _reached(path, seen):
        """Every yeet_*.h basename reachable from a C++/header file, transitively,
        so a module reached only through another module's header still links."""
        try:
            src = open(path, encoding='utf-8', errors='replace').read()
        except OSError:
            return
        for h in _inc_re.findall(src):
            if h not in seen:
                seen.add(h)
                if h in hdr_path:
                    _reached(hdr_path[h], seen)

    lines = ['cmake_minimum_required(VERSION 3.16)',
             'project(yeet_module_tests CXX)',
             'set(CMAKE_CXX_STANDARD 17)', 'set(CMAKE_CXX_STANDARD_REQUIRED ON)',
             'find_program(CCACHE_PROGRAM ccache)',
             'if(CCACHE_PROGRAM)', '    set(CMAKE_CXX_COMPILER_LAUNCHER "${CCACHE_PROGRAM}")', 'endif()',
             'find_package(Threads REQUIRED)',
             'find_path(BLEND2D_INCLUDE_DIR blend2d.h PATHS /usr/local/include/blend2d /usr/include/blend2d)',
             'if(BLEND2D_INCLUDE_DIR)', '    include_directories(${BLEND2D_INCLUDE_DIR})', 'endif()']
    # The sanitizer lane (design v0.1 §4.5): compile and link every target with
    # the sanitizer, directory-wide. -O1 keeps stacks readable without crippling
    # speed. The module's sources (and its dependencies') are COMPILED INTO the
    # test TU on this lane rather than linked from the SDK's archives (see the
    # source/link choice below): TSan only sees synchronization in instrumented
    # code, so an uninstrumented archive makes it report a race on every handoff
    # that acquires on one side of the boundary and releases on the other (a
    # shared_ptr whose last strong release runs in the archive and last weak
    # release in the test TU, say). Only header-only (`inline`) modules were
    # ever safe to link prebuilt here.
    if sanitize == 'address':
        # The ASan/UBSan lane: the SAME tests/cpp files as the plain
        # C++ phase, rebuilt with AddressSanitizer (+ LeakSanitizer) and
        # UndefinedBehaviorSanitizer. It exists for the bugs a plain run cannot see —
        # a use-after-free that happens to read plausible bytes, a leak, an overflow
        # the optimiser quietly builds on. A UBSan report FAILS the test: by default UBSan
        # prints and carries on (the test would pass), so the run sets halt_on_error=1.
        # That is done at run time rather than with -fno-sanitize-recover because only
        # the run-time form honours the suppressions file (vendored code; see
        # tools/ubsan_suppressions.txt). As on the TSan lane, the module's sources are
        # compiled in, so the code under test is the code that is instrumented.
        lines += ['add_compile_options(-fsanitize=address,undefined -fno-omit-frame-pointer -g -O1)',
                  'add_link_options(-fsanitize=address,undefined)']
    if sanitize == 'thread':
        lines += ['add_compile_options(-fsanitize=thread -g -O1)',
                  'add_link_options(-fsanitize=thread)',
                  # On high-ASLR-entropy kernels TSan aborts at init ("unexpected
                  # memory mapping") because the PIE binary lands outside the range
                  # its shadow expects. Running each test with ASLR off (setarch -R)
                  # is the standard per-process fix and does not affect detection.
                  # Guarded so a box without setarch still runs the tests directly.
                  'find_program(SETARCH setarch)',
                  'if(SETARCH)', '    set(YEET_TSAN_RUN ${SETARCH} -R)',
                  'else()', '    set(YEET_TSAN_RUN)', 'endif()']
    if sdk_dir:
        lines.append(f'include_directories({os.path.join(sdk_dir, "include", "yeet")})')
        lines.append(f'link_directories({os.path.join(sdk_dir, "lib")})')
    else:
        # no SDK: every hosted module's dir on the include path, so a header can
        # include another's by its R1 name (the SDK keeps them flat in include/yeet).
        for d in dirs:
            lines.append(f'include_directories({d})')
    stb = os.path.join(os.path.dirname(os.path.dirname(os.path.abspath(__file__))), 'vendor', 'stb')
    lines.append(f'include_directories({stb})')
    # Shipped theme JSONs live in demos/themes; a C++ test that loads them
    # (UI's test_theme_cascade) finds them through the YEET_THEMES_DIR define the
    # stdlib's hand-written CMakeLists used to set — reproduced per test below.
    themes_dir = os.path.normpath(os.path.join(
        os.path.dirname(os.path.dirname(os.path.abspath(__file__))), '..', 'demos', 'themes'))
    need_catch = False
    targets = []
    for path in files:
        with open(path, encoding='utf-8', errors='replace') as f:
            src = f.read()
        name = os.path.splitext(os.path.basename(path))[0]
        catch = 'TEST_CASE(' in src
        need_catch = need_catch or catch
        # The modules this test reaches, and any variant substitutions.
        reached = set()
        _reached(path, reached)
        seed_libs, subs = set(), {}      # subs: module lib -> (variant lib, variant sys libs)
        for h in reached:
            if h in main_h2lib:
                seed_libs.add(main_h2lib[h])
            if h in var_h2sub:
                mlib, vlib, vsys = var_h2sub[h]
                seed_libs.add(mlib)
                subs[mlib] = (vlib, vsys)
        libs, sys_libs = _link_set(seed_libs, index) if seed_libs else ([], [])
        if subs:
            libs = [subs[l][0] if l in subs else l for l in libs]
            for _mlib, (_vlib, _vsys) in subs.items():
                if _vsys is not None:
                    sys_libs = list(_vsys) + [s for s in sys_libs if s not in _vsys]
        if sdk_dir and not sanitize:
            srcs = [path]
            # the SDK's archives, by file, so a missing one is a link error naming it
            link = [os.path.join(sdk_dir, 'lib', f'lib{l}.a') for l in libs]
        else:
            # no SDK, or the sanitizer lane: the closure's sources compiled in, so
            # every module in the link is instrumented (headers still come from the
            # SDK's include dir when there is one).
            srcs = [path]
            for l in libs:
                mlib = next((m for m, (v, _s) in subs.items() if v == l), None)
                if mlib is not None:
                    fl = index.get(mlib)
                    var = next((v for v in (fl.get('variants') or {}).values() if v.get('lib') == l), {})
                    srcs += [os.path.join(fl['dir'], s) for s in (var.get('sources') or [])]
                else:
                    fl = index.get(l)
                    if fl and not fl['inline']:
                        srcs += [os.path.join(fl['dir'], s) for s in fl['sources']]
            link = []
        extra = ['Catch2::Catch2WithMain'] if catch else []
        targets.append(name)
        lines.append(f'add_executable({name} {" ".join(srcs)})')
        lines.append(f'target_link_libraries({name} PRIVATE {" ".join(extra + link + sys_libs + ["Threads::Threads"])})')
        if 'YEET_THEMES_DIR' in src:
            lines.append(f'target_compile_definitions({name} PRIVATE YEET_THEMES_DIR="{themes_dir}")')
        if sanitize == 'thread':
            lines.append(f'add_test(NAME {name} COMMAND ${{YEET_TSAN_RUN}} $<TARGET_FILE:{name}>)')
        else:
            lines.append(f'add_test(NAME {name} COMMAND {name})')
    if need_catch:
        lines.insert(lines.index('find_package(Threads REQUIRED)'), 'find_package(Catch2 3 REQUIRED)')
    lines.append('enable_testing()')
    return '\n'.join(lines) + '\n'


def _run_module_cpp_tests(sdk_dir=None, only=None, sanitize=None) -> bool:
    """Build and run every installed platform module's tests/cpp as a gate phase
    (design v0.1 §4.5): a generated CMakeLists per module in a fresh build dir,
    linking the module's library from `sdk_dir` (the gate's scratch SDK, built
    from the sources under test) and its dependencies', or compiling their
    sources in when there is no SDK. A module whose yeet.json `requires` names
    something this machine lacks FAILS, naming it, and so do a missing cmake or
    Catch2: a selected module has its dependencies (module selection design §6).
    Returns True if every module's tests pass."""
    import shutil, tempfile
    kind = {'thread': 'TSan', 'address': 'ASan/UBSan'}.get(sanitize, 'C++')
    # The TSan lane has its own files (tests/tsan); the ASan/UBSan lane re-runs tests/cpp.
    discover = _module_sanitizer_tests if sanitize == 'thread' else _module_cpp_tests
    mods = [m for m in discover() if only is None or m[0] in only]
    if not mods:
        return True
    if not shutil.which('cmake'):
        print(red("  ✗ cmake not found — the modules' C++ tests cannot build (install cmake; §6)"), file=sys.stderr)
        return False
    index = _hosted_manifest_index()
    all_ok = True
    for label, root, files in mods:
        if sanitize == 'address':
            # A test file can opt out of this lane with a line `// yeet-gate: no-asan — <why>`
            # (a test that measures time, or one that puts the process under limits the
            # sanitizer's own runtime cannot live with). Never silently: each is listed.
            kept = []
            for f in files:
                why = _no_asan_reason(f)
                if why is None:
                    kept.append(f)
                else:
                    print(yellow(f"  ⚠ not run under ASan/UBSan: {label}/{os.path.basename(f)} — {why}"), file=sys.stderr)
            files = kept
            if not files:
                continue
        unmet, prefix, how = _module_requires(root)
        if unmet:
            print(red(f"  ✗ {label} ({kind}): needs {', '.join(unmet)} — a missing dependency fails (§6)"), file=sys.stderr)
            all_ok = False
            continue
        if how:
            print(dim(f"  {label} ({kind}): {'; '.join(how)}"), file=sys.stderr)
        _bprefix = {'thread': 'yeet_tsantests_', 'address': 'yeet_asantests_'}.get(sanitize, 'yeet_modtests_')
        build_dir = tempfile.mkdtemp(prefix=f'{_bprefix}{label.replace(".", "_")}_')
        try:
            src_dir = os.path.join(build_dir, 'src')
            os.makedirs(src_dir)
            with open(os.path.join(src_dir, 'CMakeLists.txt'), 'w') as f:
                f.write(_emit_module_tests_cmake(root, files, sdk_dir, index, sanitize=sanitize))
            t0 = time.time()
            cfg = subprocess.run(['cmake', '-S', src_dir, '-B', build_dir, '-DCMAKE_BUILD_TYPE=Release', '-Wno-dev'],
                                 capture_output=True, text=True, errors='replace')
            if cfg.returncode != 0:
                if 'Catch2' in cfg.stderr:
                    print(red(f"  ✗ {label}: Catch2 not installed — its C++ tests cannot build (install catch2; §6)"),
                          file=sys.stderr)
                    all_ok = False
                    continue
                print(red(f"  ✗ {label}: {kind} tests configure failed:"), file=sys.stderr)
                print(cfg.stderr, file=sys.stderr)
                all_ok = False
                continue
            bld = subprocess.run(['cmake', '--build', build_dir, '--', f'-j{_gate_jobs()}'],
                                 capture_output=True, text=True, errors='replace')
            if bld.returncode != 0:
                print(red(f"  ✗ {label}: {kind} tests build failed:"), file=sys.stderr)
                print(bld.stdout[-3000:] + bld.stderr[-3000:], file=sys.stderr)
                all_ok = False
                continue
            perturb = [f"{k}={v}" for k, v in _gate_env().items() if k in ("MALLOC_PERTURB_", "GLIBC_TUNABLES")]
            if sanitize == 'address':
                # The sanitizer's allocator replaces glibc's, so the malloc perturbation
                # does not apply; ask for leak detection and readable UBSan stacks.
                _tools = os.path.join(os.path.dirname(os.path.abspath(__file__)), 'tools')
                _supp = os.path.join(_tools, 'ubsan_suppressions.txt')
                # Leaks inside third-party libraries (first tenant: PipeWire, which a
                # machine WITH a sound card reaches through ALSA) — see the file.
                _lsupp = os.path.join(_tools, 'lsan_suppressions.txt')
                perturb = ["ASAN_OPTIONS=detect_leaks=1:abort_on_error=0",
                           "UBSAN_OPTIONS=print_stacktrace=1:halt_on_error=1"
                           + (f":suppressions={_supp}" if os.path.isfile(_supp) else "")]
                if os.path.isfile(_lsupp):
                    perturb.append(f"LSAN_OPTIONS=suppressions={_lsupp}:print_suppressions=0")
            # `prefix` (a module's `requires` met for one run: dbus-run-session)
            # wraps ctest, so every test of the module shares that environment.
            # errors='replace': a failing test that prints the bytes it choked on (a binary
            # decoder's input, say) is not UTF-8, and strict decoding of its output took the
            # whole gate down with a UnicodeDecodeError instead of reporting the failure.
            res = subprocess.run(prefix + (['env'] + perturb if perturb else []) +
                                 ['ctest', '--test-dir', build_dir, '--output-on-failure', '--parallel', str(_gate_jobs())],
                                 capture_output=True, text=True, errors='replace')
            ok = res.returncode == 0
            print(f"  {green('✓') if ok else red('✗')} {kind} tests ({label}: {len(files)} file(s))"
                  + dim(f"  {time.time() - t0:.1f}s"), file=sys.stderr)
            if not ok:
                # A sanitizer report runs to pages (one stack per leaked block); the last
                # 4000 characters of it name no source line. Show enough to act on.
                tail = 40000 if sanitize else 4000
                print(res.stdout[-tail:] + res.stderr[-2000:], file=sys.stderr)
                all_ok = False
        finally:
            shutil.rmtree(build_dir, ignore_errors=True)
    return all_ok


_tsan_probe_cache = None


def _tsan_available() -> bool:
    """True if this box can build AND run a -fsanitize=thread program (under
    setarch -R). Probed once. The TSan gate phase skips cleanly when this is
    False — a box with no sanitizer runtime, or a kernel whose ASLR defeats
    TSan's shadow mapping even with setarch — so the gate still runs everywhere
    (the DBus `requires` probe-and-skip pattern, §3.4)."""
    global _tsan_probe_cache
    if _tsan_probe_cache is not None:
        return _tsan_probe_cache
    import shutil, tempfile
    ok = False
    cxx = shutil.which('g++') or shutil.which('c++')
    if cxx:
        d = tempfile.mkdtemp(prefix='yeet_tsanprobe_')
        try:
            src, binp = os.path.join(d, 'p.cpp'), os.path.join(d, 'p')
            with open(src, 'w') as f:
                f.write('#include <thread>\nint main(){ std::thread t([]{}); t.join(); return 0; }\n')
            b = subprocess.run([cxx, '-std=c++17', '-fsanitize=thread', '-g', src, '-o', binp, '-lpthread'],
                               capture_output=True, text=True)
            if b.returncode == 0:
                run = (['setarch', '-R', binp] if shutil.which('setarch') else [binp])
                r = subprocess.run(run, capture_output=True, text=True)
                ok = (r.returncode == 0
                      and 'unexpected memory mapping' not in (r.stderr + r.stdout))
        except Exception:
            ok = False
        finally:
            shutil.rmtree(d, ignore_errors=True)
    _tsan_probe_cache = ok
    return ok


def _run_tsan_phase(sdk_dir=None, only=None) -> bool:
    """Gate phase for the ThreadSanitizer lane (design v0.1 §4.5). Runs every
    module's tests/tsan/*.cpp when there are any AND the box can run a TSan build;
    otherwise a visible skip, so the gate still passes on a box without the
    sanitizer. A genuine TSan build or test failure fails the gate."""
    if not _module_sanitizer_tests():
        return True
    if not _tsan_available():
        print(yellow("  ⚠ skipped TSan lane: a -fsanitize=thread build does not run here "
                     "(no sanitizer runtime, or the kernel's ASLR defeats it)"), file=sys.stderr)
        return True
    return _run_module_cpp_tests(sdk_dir, only=only, sanitize='thread')


def _no_asan_reason(path: str):
    """The reason a tests/cpp file gives for staying out of the ASan/UBSan lane — the
    text after `// yeet-gate: no-asan` in its first 40 lines — or None if it has no
    such line. A marker with no reason is not honoured: the file runs."""
    try:
        with open(path, encoding='utf-8', errors='replace') as f:
            for _ in range(40):
                line = f.readline()
                if not line:
                    break
                if '// yeet-gate: no-asan' in line:
                    why = line.split('// yeet-gate: no-asan', 1)[1].strip(' \t\r\n—–-:')
                    return why or None
    except OSError:
        pass
    return None


_asan_probe_cache = None


def _asan_available() -> bool:
    """True if this box can build AND run an AddressSanitizer + UBSan program with
    leak detection. Probed once; the ASan/UBSan gate phase skips visibly when it is
    False (no sanitizer runtime; a sandbox where LeakSanitizer cannot run), as the
    TSan lane does."""
    global _asan_probe_cache
    if _asan_probe_cache is not None:
        return _asan_probe_cache
    import shutil, tempfile
    ok = False
    cxx = shutil.which('g++') or shutil.which('c++')
    if cxx:
        d = tempfile.mkdtemp(prefix='yeet_asanprobe_')
        try:
            src, binp = os.path.join(d, 'p.cpp'), os.path.join(d, 'p')
            with open(src, 'w') as f:
                f.write('#include <string>\nint main(){ std::string s(100, 0); return (int)s.size() - 100; }\n')
            b = subprocess.run([cxx, '-std=c++17', '-fsanitize=address,undefined', '-g', src, '-o', binp],
                               capture_output=True, text=True)
            if b.returncode == 0:
                env = dict(os.environ, ASAN_OPTIONS='detect_leaks=1')
                r = subprocess.run([binp], capture_output=True, text=True, env=env)
                ok = (r.returncode == 0 and 'LeakSanitizer has encountered a fatal error' not in r.stderr)
        except Exception:
            ok = False
        finally:
            shutil.rmtree(d, ignore_errors=True)
    _asan_probe_cache = ok
    return ok


def _run_asan_phase(sdk_dir=None, only=None) -> bool:
    """Gate phase for the ASan/UBSan lane: every module's
    tests/cpp/*.cpp again, built with -fsanitize=address,undefined and leak
    detection, when the box can run such a build; otherwise a visible skip. A
    sanitizer report fails the gate."""
    if not _module_cpp_tests():
        return True
    if not _asan_available():
        print(yellow("  ⚠ skipped ASan/UBSan lane: a -fsanitize=address,undefined build does not run here "
                     "(no sanitizer runtime, or leak detection is blocked)"), file=sys.stderr)
        return True
    return _run_module_cpp_tests(sdk_dir, only=only, sanitize='address')


def _run_python_tests(filters=None) -> bool:
    """Run the Python transpiler test suite (run_all_tests.py) as a build-platform
    gate. Returns True if the suite passed. `filters` (build --phases transpiler:NAME)
    are passed on as run_all_tests' own name filters: only the suites whose file name
    contains one of them run.

    Runs the suites in parallel by default (passes -p, so run_all_tests uses
    os.cpu_count()); YEET_JOBS overrides the degree and YEET_JOBS=1 forces the
    original one-at-a-time behaviour (both are read by run_all_tests, which wins
    over -p). Output is buffered and printed grouped per suite on completion (an
    older run_all_tests.py without -p support ignores the flag and runs serial)."""
    runner = os.path.join(os.path.dirname(os.path.abspath(__file__)), 'tests', 'run_all_tests.py')
    if not os.path.exists(runner):
        print(yellow("  ⚠ run_all_tests.py not found — skipping Python transpiler tests"),
              file=sys.stderr)
        return True
    print(dim("  Python transpiler tests (run_all_tests.py)…"), file=sys.stderr)
    r = subprocess.run([sys.executable, runner, "--fail-fast", "-p", *(filters or [])],
                       cwd=os.path.dirname(runner))
    return r.returncode == 0


def _gate_jobs() -> int:
    """The gate's degree of parallelism: YEET_JOBS when set to a positive
    integer, else the CPU count. Every parallel step of the gate reads it here
    — ctest's --parallel, the Codegen-compile pool, the functional runner's
    pool (tests/run_tests.py reads the variable itself) and the contract
    gate's --jobs — so YEET_JOBS=1 makes the whole gate run one thing at a time
    (COMPILE_REUSE W5)."""
    try:
        jobs = int(os.environ.get("YEET_JOBS", "") or 0)
    except ValueError:
        jobs = 0
    return jobs if jobs >= 1 else (os.cpu_count() or 4)


def _gate_env() -> dict:
    """The environment the build-platform test phases run in. glibc heap
    perturbation fills fresh allocations with a non-zero byte, so generated
    code that reads a field it never initialised fails deterministically
    instead of passing on a lucky zero (an uninitialised Int property did, for
    every test, until v0.100.318). YEET_NO_PERTURB=1 turns it off."""
    env = dict(os.environ)
    if env.get("YEET_NO_PERTURB") != "1":
        env.setdefault("MALLOC_PERTURB_", "165")
        if "glibc.malloc.perturb" not in env.get("GLIBC_TUNABLES", ""):
            env["GLIBC_TUNABLES"] = ":".join(
                t for t in (env.get("GLIBC_TUNABLES"), "glibc.malloc.perturb=165") if t)
    return env


def _gate_sdk_env(gate_sdk: str | None) -> dict:
    """The SDK-related environment the gate's test phases run under, as
    {var: value-or-None}: with a scratch SDK, YEET_SDK_OVERRIDE points at it and
    YEET_NO_SDK is unset (the override wins anyway, see _load_sdk_path), so
    every `yeet build`/`run` in the phases links the sources under test;
    without one, YEET_NO_SDK=1 as before, so they compile those sources in."""
    if gate_sdk:
        return {"YEET_SDK_OVERRIDE": gate_sdk, "YEET_NO_SDK": None}
    return {"YEET_SDK_OVERRIDE": None, "YEET_NO_SDK": "1"}


def _apply_env(values: dict) -> dict:
    """Set (value) or unset (None) each variable in os.environ; returns the
    previous values in the same shape, for a later _apply_env to restore."""
    previous = {k: os.environ.get(k) for k in values}
    for k, v in values.items():
        if v is None:
            os.environ.pop(k, None)
        else:
            os.environ[k] = v
    return previous


def _module_test_projects() -> list:
    """(label, directory) for every Yeet test project the gate runs: each
    installed platform module that has suites (platform/modules/<Path>/tests/
    *Tests.yeet; design v0.1 §3.4, §4.4). Since P6 every module, Core and
    Foundation included, is a platform module, so there is no central tests/
    project any more. A module without tests, or one that isn't installed, isn't
    in the list — and can't be."""
    try:
        from transpiler import platform_dirs
    except ImportError:
        import platform_dirs
    import glob as _glob
    out = []
    for root in platform_dirs.module_roots():
        if _glob.glob(os.path.join(root, 'tests', '**', '*Tests.yeet'), recursive=True):
            out.append((os.path.basename(root), root))
    return out


def _module_requires(root: str) -> tuple:
    """Probe a module's yeet.json `requires` (design v0.1 §3.4) on this machine.
    -> (unmet, prefix, how): the entries the machine can't satisfy; a command
    prefix that satisfies the rest for one run (`['dbus-run-session', '--']`);
    and one note per entry met by a prefix, for the gate's line.

      dbus-session   met by DBUS_SESSION_BUS_ADDRESS in the environment, or by
                     `dbus-run-session` on PATH, which runs the tests on a
                     private bus of their own; unmet otherwise.

    Unknown entries are unmet (the gate can't probe them), so a typo FAILS the
    module, as an unmet entry does (module selection design §6). `requires` is
    the environment, never a module (those are the manifest's
    build.dependencies) nor a wad."""
    import shutil
    try:
        import json as _json
        with open(os.path.join(root, 'yeet.json')) as f:
            req = _json.load(f).get('requires') or []
    except (OSError, ValueError):
        return [], [], []
    if not isinstance(req, list):
        return [f"{req!r} (`requires` is a list of names)"], [], []
    unmet, prefix, how = [], [], []
    for r in req:
        if r == 'dbus-session':
            if os.environ.get('DBUS_SESSION_BUS_ADDRESS'):
                continue
            runner = shutil.which('dbus-run-session')
            if runner:
                prefix += [runner, '--']
                how.append('dbus-session: under dbus-run-session')
            else:
                unmet.append(r)
        else:
            unmet.append(f"{r} (unknown requirement)")
    return unmet, prefix, how


def _module_requires_unmet(root: str) -> list:
    """The entries of a module's `requires` this machine can't satisfy (see
    _module_requires); empty when its tests can run, wrapped or not."""
    return _module_requires(root)[0]


def _tool_test_projects() -> list:
    """(label, directory) for the Yeet test project of every tool the platform
    build produces: the CLI project (one project, two products: `yeet` and
    `yeet-platform`) and each native front-end (lexer, parser, ownership). The
    list is the PRODUCT list, not "whichever happen to have tests": a tool
    without tests/*Tests.yeet is reported by _tools_without_tests and fails the
    phase, so a new build product cannot ship untested."""
    try:
        from transpiler.codegen_runtime import PLATFORM_DIR
    except ImportError:
        from codegen_runtime import PLATFORM_DIR
    out = [("cli", os.path.join(os.path.dirname(PLATFORM_DIR), 'cli'))]
    for name, subdir, _target, _outfile in _NATIVE_TOOL_PRODUCTS:
        out.append((name, os.path.join(_HERE, subdir)))
    return out


def _tools_without_tests(projects=None) -> list:
    """Labels of the tool projects that have no tests/**/*Tests.yeet."""
    import glob as _glob
    return [label for label, root in (projects if projects is not None else _tool_test_projects())
            if not _glob.glob(os.path.join(root, 'tests', '**', '*Tests.yeet'), recursive=True)]


def _run_tool_tests(only=None) -> bool:
    """The gate's `tools` phase: `yeet test` in the project of every tool the
    platform build produces (_tool_test_projects) — on EVERY gated build, whether
    or not the tool's binary is rebuilt this run (products are rebuilt only when
    their fingerprint changes; their tests are not conditional). They run before
    the SDK is installed and the products are built, so a tool whose tests fail is
    never installed. A tool with no tests fails the phase."""
    projects = _tool_test_projects()
    untested = [l for l in _tools_without_tests(projects) if only is None or l in only]
    if untested:
        for _l in untested:
            print(red(f"  ✗ Tool tests ({_l}): the tool has no tests/*Tests.yeet — "
                      f"every build product must have a Yeet test project"), file=sys.stderr)
        return False
    return _run_yeet_tests(only, projects=projects, title="Tool tests")


def _run_yeet_tests(only=None, projects=None, title="Yeet-level") -> bool:
    """Run every Yeet test project as a build-platform gate: each installed
    platform module's (_module_test_projects), each
    its own `yeet test` in its own process, on a bounded pool (_gate_jobs; W5's
    pattern, as _run_codegen_compile_tests). Returns True if every project
    passed. Under the gate's scratch SDK (YEET_SDK_OVERRIDE) each merged suite
    is one translation unit linked against the libraries built from the
    sources under test — UI's headless variant among them (COMPILE_REUSE W3),
    a platform module's own library among them too — without one (YEET_NO_SDK=1)
    it compiles those sources in. Either way it exercises the current sources.
    A module whose yeet.json `requires` names something this machine lacks
    fails, naming it (module selection design §6)."""
    projects = [p for p in (_module_test_projects() if projects is None else projects)
                if only is None or p[0] in only]
    if not projects:
        print(yellow(f"  ⚠ no Yeet test project found — skipping {title} tests"), file=sys.stderr)
        return True
    to_run = []
    _unmet_any = False
    for _label, _root in projects:
        _unmet, _prefix, _how = _module_requires(_root)
        if _unmet:
            print(red(f"  ✗ {_label}: needs {', '.join(_unmet)} — a missing dependency fails (§6)"), file=sys.stderr)
            _unmet_any = True
            continue
        if _how:
            print(dim(f"  {_label}: {'; '.join(_how)}"), file=sys.stderr)
        to_run.append((_label, _root, _prefix))
    _jobs = max(1, min(_gate_jobs(), len(to_run) or 1))
    print(dim(f"  {title} (yeet test): {len(to_run)} project(s), {_jobs} at a time…"), file=sys.stderr)

    def _run_one(_label, _root, _prefix=()):
        _t0 = time.time()
        _p = subprocess.run(list(_prefix) + [sys.executable, _YEETC, 'test'], cwd=_root, env=_gate_env(),
                            stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
        return _label, _p.returncode == 0, _p.stdout or "", time.time() - _t0

    if _jobs == 1:
        _all_ok = not _unmet_any
        for _label, _root, _prefix in to_run:
            _label, _ok, _out, _elapsed = _run_one(_label, _root, _prefix)
            print(f"  {green('✓') if _ok else red('✗')} {title} ({_label})" + dim(f"  {_elapsed:.1f}s"),
                  file=sys.stderr)
            print(_out, file=sys.stderr, end="" if _out.endswith("\n") else "\n")
            if not _ok:
                return False
        return _all_ok

    from concurrent.futures import ThreadPoolExecutor, as_completed
    _all_ok = not _unmet_any          # an unmet `requires` already failed the phase (§6)
    with ThreadPoolExecutor(max_workers=_jobs) as _ex:
        _futs = {_ex.submit(_run_one, _l, _r, _p): _l for _l, _r, _p in to_run}
        _stopped = False
        for _fut in as_completed(_futs):
            if _fut.cancelled():
                continue
            _label, _ok, _out, _elapsed = _fut.result()
            print(f"  {green('✓') if _ok else red('✗')} {title} ({_label})" + dim(f"  {_elapsed:.1f}s"),
                  file=sys.stderr)
            # A project's own report (its suites and totals) is worth reading
            # whether it passed or not: print it as one group on completion.
            if _out.strip():
                print(_out, file=sys.stderr, end="" if _out.endswith("\n") else "\n")
            if not _ok:
                _all_ok = False
                if not _stopped:
                    _stopped = True
                    for _f in _futs:
                        _f.cancel()
    return _all_ok


def _run_functional_tests(only=None) -> bool:
    """Run the functional Yeet tests (run_tests.py) as the final build-platform
    gate. These are app-style programs that are compiled *and run* — piped stdin,
    a compile-only UI/codegen guard, multi-file include — cases the YeetTest
    harness can't express. Because they execute against the platform, they run
    last, only after the transpiler, C++ stdlib, and yeet-level layers have
    validated it. The runner builds and runs the files on a bounded pool
    (YEET_JOBS, else the CPU count; W5). Returns True if all functional tests
    passed."""
    runner = os.path.join(os.path.dirname(os.path.abspath(__file__)), 'tests', 'run_tests.py')
    if not os.path.exists(runner):
        print(yellow("  ⚠ run_tests.py not found — skipping functional Yeet tests"),
              file=sys.stderr)
        return True
    _env = _gate_env()
    if only:
        _env = dict(_env); _env["YEET_GATE_ONLY"] = ",".join(sorted(only))
        print(dim(f"  Functional Yeet tests (run_tests.py) — only: {', '.join(sorted(only))}…"), file=sys.stderr)
    else:
        print(dim("  Functional Yeet tests (run_tests.py)…"), file=sys.stderr)
    r = subprocess.run([sys.executable, runner], cwd=os.path.dirname(runner), env=_env)
    return r.returncode == 0


def _run_demo_tests(only=None) -> bool:
    """The Demos phase: the programs under demos/ are the
    platform's whole-program tests — four demos found fourteen platform defects none of the module
    suites reach (§3e, §3e′, §3h, §3i, §3j). run_demo_tests.py runs each demo's own `yeet test`,
    builds it against the gate's SDK, and runs it with its demo.gate.json argument sets at each
    configured YEET_LANES value, requiring a clean exit (and an expected line). TSan builds of the
    demos are opt-in (YEET_GATE_DEMO_TSAN=1) — minutes each. Last, after Functional: these are the
    largest programs the gate runs. Returns True if every demo passed."""
    runner = os.path.join(os.path.dirname(os.path.abspath(__file__)), 'tests', 'run_demo_tests.py')
    if not os.path.exists(runner):
        print(yellow("  ⚠ run_demo_tests.py not found — skipping the demos"), file=sys.stderr)
        return True
    _env = _gate_env()
    if only:
        _env = dict(_env); _env["YEET_GATE_ONLY"] = ",".join(sorted(only))
        print(dim(f"  Demos (run_demo_tests.py) — only: {', '.join(sorted(only))}…"), file=sys.stderr)
    else:
        print(dim("  Demos (run_demo_tests.py)…"), file=sys.stderr)
    r = subprocess.run([sys.executable, runner], cwd=os.path.dirname(runner), env=_env)
    ok = r.returncode == 0
    # and every single-file demo: built, and — the GUI ones — opened headless.
    # Until this ran, no step of the build compiled a GUI program, and two C++ leaks and a
    # compiler false positive sat in the UI path behind a green gate (run_demo_builds.py).
    builds = os.path.join(os.path.dirname(os.path.abspath(__file__)), 'tests', 'run_demo_builds.py')
    if os.path.exists(builds):
        print(dim("  Demo builds (run_demo_builds.py): every single-file demo; GUI demos opened headless…"),
              file=sys.stderr)
        r2 = subprocess.run([sys.executable, builds], cwd=os.path.dirname(builds), env=_env)
        ok = ok and r2.returncode == 0
    else:
        print(yellow("  ⚠ run_demo_builds.py not found — the single-file demos were not built"), file=sys.stderr)
    return ok


# The Codegen-compile phase's suites, as (file under tests/, extra environment). Module-level so
# `build --phases compile:NAME` and `--list-phases` can name them.
_COMPILE_SUITES = (("test_modules.py", None),
               ("test_codegen.py", {"YEET_CODEGEN_CATEGORY": "compile"}),
               ("test_payload_validation.py", None),
               ("test_wad_native.py", None),
               ("test_module_names.py", None),
               ("test_contract_compile.py", None),
               ("test_wad_check.py", None),
               ("test_feature_matrix.py", None),
               ("test_project_layouts.py", None),
               ("test_scalar_output_diff.py", None),
               ("test_docs_compile.py", None),
               ("test_fuzz.py", None),
               ("test_hostile_shapes.py", None),
               ("test_dangling_receiver.py", None),
               ("test_line_directives_compile.py", None),
               ("test_output_determinism_compile.py", None),
               ("test_debug_session.py", None),
               ("test_debug_server.py", None))


def _run_codegen_compile_tests(only=None) -> bool:
    """Run the codegen-compile gate: the tests that transpile a snippet and then
    invoke g++ to prove the emitted C++ actually compiles against the stdlib —
    test_modules.py (per-module compile), test_codegen.py's compile-only cases,
    test_payload_validation.py (a missing [Payload file:] asset must fail a
    real `yeetc build`; a failing build can't be expressed as a YeetTest),
    test_wad_native.py (native modules in wads and platform/extern build and run),
    test_module_names.py (the same name in several modules builds and runs),
    test_contract_compile.py (the native wad contract tools that compile:
    T3, T4, T5), test_wad_check.py (T6, `yeet wad check`, and `yeet publish`,
    which requires it), test_feature_matrix.py (language features in
    combination, compiled and run), test_project_layouts.py (multi-file
    apps, wads and `yeet test`, built and run), and the three suites whose
    cases nobody chose by hand: test_scalar_output_diff.py
    (a program prints the same under YEET_RAW_SCALARS=1 and =0 — a corpus plus
    seeded generated cases), test_docs_compile.py (every ```yeet block in docs/
    builds), test_fuzz.py (mutated input against the decoders under ASan+UBSan
    and against `yeetc check`) and test_hostile_shapes.py (structural stress
    programs — long chains, nested offloads, wide fan-out — in debug, release and
    under TSan), test_line_directives_compile.py (debugger D1: g++ and lldb
    see `.yeet` files and lines in a debug build), test_output_determinism_compile.py
    (C06.1: a binary is byte-identical wherever it is built) and test_debug_session.py
    (debugger D4: `yeet debug` over lldb-dap; skipped without lldb) and
    test_debug_server.py (debugger D5: `yeet debug --dap`, the DAP server). Runs after the C++ stdlib tests so a broken stdlib is
    diagnosed there first, and before the yeet-level/functional layers. Returns
    True if all pass.

    The suites run in parallel by default (degree = os.cpu_count(), overridable
    with YEET_JOBS; YEET_JOBS=1 forces the original one-at-a-time behaviour).
    Each suite is its own process. Under the gate's scratch SDK (YEET_SDK_OVERRIDE,
    COMPILE_REUSE W2) every `yeet build` a suite performs compiles one translation
    unit and links the prebuilt libraries; without one (YEET_NO_SDK=1) it is a
    single monolithic g++ — either way one compiler at a time per suite, which
    makes "workers == cores" a single global job budget with no oversubscription.
    The suites write only into their own unique tempfile dirs (the shared native
    test wad is read-only), so they don't collide. Fail-fast is preserved: the
    first failing suite stops new suites from being scheduled, in-flight suites
    finish, and each suite's output is buffered and printed as one group on
    completion (a passing suite prints one line; a failing one prints its full
    output, like ctest --output-on-failure)."""
    tdir = os.path.join(os.path.dirname(os.path.abspath(__file__)), 'tests')
    # `only` (build --phases compile:NAME): the suite files to run, already resolved.
    _suites = tuple(x for x in _COMPILE_SUITES if only is None or x[0] in only)
    to_run = []
    for _name, _extra_env in _suites:
        if os.path.exists(os.path.join(tdir, _name)):
            to_run.append((_name, _extra_env))
        else:
            print(yellow(f"  ⚠ {_name} not found — skipping"), file=sys.stderr)

    # Degree of parallelism: YEET_JOBS if set, else os.cpu_count() (_gate_jobs);
    # clamped to [1, #suites]. YEET_JOBS=1 selects the original sequential path below.
    _jobs = max(1, min(_gate_jobs(), len(to_run) or 1))

    def _suite_env(_extra_env):
        _env = _gate_env()
        if _extra_env:
            _env.update(_extra_env)
        return _env

    # Sequential (original behaviour; also what YEET_JOBS=1 picks). Streams each
    # suite's output live and stops at the first failure, exactly as before.
    if _jobs == 1:
        for _name, _extra_env in to_run:
            print(dim(f"  Codegen-compile ({_name})…"), file=sys.stderr)
            if subprocess.run([sys.executable, os.path.join(tdir, _name)],
                              env=_suite_env(_extra_env)).returncode != 0:
                return False
        return True

    # Parallel: bounded pool of worker subprocesses. Output is captured and
    # printed grouped on completion (live interleaving of g++ output across
    # suites is unreadable); fail-fast stops scheduling new suites.
    from concurrent.futures import ThreadPoolExecutor, as_completed
    print(dim(f"  Codegen-compile: {len(to_run)} suites, {_jobs} at a time…"), file=sys.stderr)

    def _run_one(_name, _extra_env):
        _t0 = time.time()
        _p = subprocess.run([sys.executable, os.path.join(tdir, _name)],
                            env=_suite_env(_extra_env),
                            stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
        return _name, _p.returncode == 0, _p.stdout or "", time.time() - _t0

    _all_ok = True
    with ThreadPoolExecutor(max_workers=_jobs) as _ex:
        _futs = {_ex.submit(_run_one, _n, _e): _n for _n, _e in to_run}
        _stopped = False
        for _fut in as_completed(_futs):
            if _fut.cancelled():
                continue
            _name, _ok, _out, _elapsed = _fut.result()
            _mark = green("✓") if _ok else red("✗")
            print(f"  {_mark} Codegen-compile ({_name})" + dim(f"  {_elapsed:.1f}s"),
                  file=sys.stderr)
            if not _ok and _out.strip():
                print(_out, file=sys.stderr)
            if not _ok:
                _all_ok = False
                if not _stopped:
                    _stopped = True
                    for _f2 in _futs:
                        if not _f2.done():
                            _f2.cancel()
    return _all_ok


def _run_sdk_app_tests() -> bool:
    """Build an app against the SDK under test — the run's scratch SDK laid out as an
    installed one, named by YEET_SDK_OVERRIDE (yeet-platform commands spec: no test run
    writes the active SDK) — and run it (tests/test_sdk_app.py): the generated main.cpp's
    #includes and the app CMakeLists' libraries. Then the native wad contract tools that use the
    SDK (tests/test_contract_sdk.py: T5 links against it, T4 reads its
    libraries). Returns True if both passed."""
    tdir = os.path.join(os.path.dirname(os.path.abspath(__file__)), 'tests')
    env = dict(os.environ)
    env.pop("YEET_NO_SDK", None)           # YEET_SDK_OVERRIDE names the SDK under test: the run's scratch SDK
    for _name, _label in (("test_sdk_app.py", "SDK app"), ("test_contract_sdk.py", "SDK contract tools")):
        path = os.path.join(tdir, _name)
        if not os.path.exists(path):
            print(yellow(f"  ⚠ {_name} not found — skipping"), file=sys.stderr)
            continue
        print(dim(f"  {_label} ({_name})…"), file=sys.stderr)
        if subprocess.run([sys.executable, path], env=env).returncode != 0:
            return False
    return True


# Lines the gate repeats in its closing summary: the skips it allows (module selection
# design §6) and what it left out, so a passing run never hides one.
_GATE_NOTES = []


def _run_mysql_live_tests() -> bool:
    """The MySQL adapter against a real local server
    (platform/modules/Yeet.Database.MySQL/live/run_live.py), when MySQL is
    selected. With no mysql.local.json there it is skipped with a warning, which the
    gate's closing summary repeats; with the file, every failure fails, a config the
    app's safety rails refuse included (module selection design §6). An excluded
    MySQL is not part of this build: nothing to run. Returns False on a failure."""
    try:
        from transpiler import platform_dirs
    except ImportError:
        import platform_dirs
    root = platform_dirs.module_root("Yeet.Database.MySQL")
    if root is None or "Yeet.Database.MySQL" in platform_dirs.selection()["excluded"]:
        _GATE_NOTES.append("MySQL live test: left out — Yeet.Database.MySQL is excluded from this platform build")
        return True
    path = os.path.join(root, "live", "run_live.py")
    if not os.path.exists(path):
        print(red(f"  ✗ MySQL live test: {path} not found"), file=sys.stderr)
        return False
    env = dict(os.environ)
    env.pop("YEET_NO_SDK", None)           # YEET_SDK_OVERRIDE names the SDK under test: the run's scratch SDK
    r = subprocess.run([sys.executable, path], env=env, stderr=subprocess.PIPE, text=True)
    sys.stderr.write(r.stderr)
    if r.returncode == 0 and "no mysql.local.json" in r.stderr:
        _GATE_NOTES.append("MySQL live test skipped: no "
                           + os.path.relpath(os.path.join(root, "live", "mysql.local.json"),
                                             os.path.dirname(os.path.dirname(os.path.abspath(__file__)))))
    return r.returncode == 0


def _print_gate_notes():
    """The allowed skips and the left-out parts, once more at the end of the run."""
    if _GATE_NOTES:
        print(file=sys.stderr)
        for _n in _GATE_NOTES:
            print(yellow(f"  ⚠ {_n}"), file=sys.stderr)


def _run_contract_gate(sdk_dir: str) -> bool:
    """The native wad contract gate: the tools T1–T5 over the stdlib,
    platform/extern and the native test wad, against the SDK just installed
    (transpiler/tools/contract_report.py --strict). True if they find nothing
    and all of them ran (imports step 3-8c; a report that never failed the
    build from step 3-3)."""
    if not os.path.exists(_CONTRACT_REPORT):
        print(red("  ✗ contract_report.py not found: the native wad contract gate can't run"), file=sys.stderr)
        return False
    print(dim("  Native wad contract gate (contract_report.py --strict)…"), file=sys.stderr)
    env = dict(os.environ)
    env.pop("YEET_NO_SDK", None)
    env.pop("YEET_SDK_OVERRIDE", None)     # T4/T5 read and link the SDK named by --sdk
    # The tools' compile pools default to the CPU count; the gate's YEET_JOBS
    # reaches them through --jobs (YEET_JOBS=1: one compile at a time; W5).
    try:
        r = subprocess.run([sys.executable, _CONTRACT_REPORT, "--strict", "--sdk", sdk_dir,
                            "--jobs", str(_gate_jobs())], env=env)
    except OSError as e:
        print(red(f"  ✗ the native wad contract gate didn't run: {e}"), file=sys.stderr)
        return False
    return r.returncode == 0


_GATE_TIMES = []  # (epoch, event, stage) accumulated during a build-platform run


def _gate_prof(stage: str, event: str):
    """Record a build-platform stage timing event. Always accumulates into
    _GATE_TIMES so the gate can print a per-phase + total summary when it ends;
    additionally appends to the file named by YEET_GATE_PROFILE when that env var
    is set (one tab-separated line per event: <epoch>\\t<event>\\t<stage>)."""
    _now = time.time()
    _GATE_TIMES.append((_now, event, stage))
    path = os.environ.get("YEET_GATE_PROFILE")
    if path:
        try:
            with open(path, "a") as _f:
                _f.write(f"{_now:.3f}\t{event}\t{stage}\n")
        except OSError:
            pass


def _gate_profiling() -> bool:
    """True when a profiling run is requested (YEET_GATE_PROFILE set). In that
    mode the gate records every phase's timing and does NOT abort at the first
    failing phase, so one run yields a full per-phase breakdown."""
    return bool(os.environ.get("YEET_GATE_PROFILE"))


def _print_gate_timing():
    """Print a per-phase timing summary and the total wall-clock from _GATE_TIMES.
    Called at the end of build-platform so every run reports how long it took and
    where the time went — the last lines of a build now carry a cumulative total."""
    starts, order, dur = {}, [], {}
    t0 = t1 = None
    for _ts, _ev, _stage in _GATE_TIMES:
        if _stage == "TOTAL":
            if _ev == "start": t0 = _ts
            else: t1 = _ts
            continue
        if _ev == "start":
            starts[_stage] = _ts
            if _stage not in order: order.append(_stage)
        elif _stage in starts:
            dur[_stage] = _ts - starts[_stage]
    total = (t1 - t0) if (t0 is not None and t1 is not None) else None
    if not order and total is None:
        return
    print(file=sys.stderr)
    print(dim("  ── Gate timing ──────────────────────────────"), file=sys.stderr)
    for _stage in order:
        if _stage in dur:
            print(dim(f"    {_stage:28} {dur[_stage]:7.1f}s"), file=sys.stderr)
    if total is not None:
        _m, _s = divmod(int(total + 0.5), 60)
        print(dim(f"    {'─' * 37}"), file=sys.stderr)
        print(green(f"    {'TOTAL':28} {total:7.1f}s  ({_m}m {_s:02d}s)"), file=sys.stderr)


def _check_platform_modules(platform_dir: str) -> list:
    """Pre-flight the platform tree before building (platform modules design
    v0.1 §3.2 and §3.3 items 4–5), returning the problems found (empty = valid):

      §3.2 host    every manifest under platform/modules/ describes a module
                   whose path is under `Yeet.` — the mirror of _validate_namespace,
                   which refuses `Yeet.` for a user project.
      §3.3 item 4  Yeet.Core is installed, and the Foundation package is present
                   (the compulsory set's floor). The exact Foundation membership
                   is pinned by test_registry_invariants, not hardcoded here:
                   which packages exist follows from the manifests' paths (§5).
      §3.3 item 5  every installed module's build.dependencies name an installed
                   module (by library), so a missing dependency is a message
                   here rather than an undefined symbol at the first link.
      platform     a module whose yeet.json says which platforms it works on
                   ("platform": "^0.100") works on this tree's version
.
                   A module without one targets the tree it is in.

    T2 already checks the dependency *shape* (R6.platform / R6.dependencies) in
    the contract gate; this is the earlier, whole-tree floor that `build` owns."""
    try:
        from transpiler import platform_dirs, modpaths
    except ImportError:
        import platform_dirs, modpaths
    import glob as _glob, json as _json
    problems, paths, lib2path, deps = [], set(), {}, {}
    for extern, _origin in platform_dirs.platform_extern_dirs(platform_dir):
        for mp in sorted(_glob.glob(os.path.join(extern, "manifests", "*.manifest.json"))):
            rel = os.path.relpath(mp, platform_dir)
            try:
                with open(mp, encoding="utf-8") as f:
                    man = _json.load(f)
            except (OSError, ValueError) as e:
                problems.append(f"{rel}: not valid JSON ({e})")
                continue
            path = modpaths.manifest_key(man)
            if not path:
                problems.append(f"{rel}: the manifest names no module (`module`/`path`)")
                continue
            if not (path == modpaths.RESERVED_AUTHOR or path.startswith(modpaths.RESERVED_AUTHOR + ".")):
                problems.append(f"{path}: a platform module's path is under `Yeet.` — "
                                f"platform/modules/ hosts Yeet.* only (design §3.2)")
            paths.add(path)
            lib = (man.get("cpp") or {}).get("lib")
            if lib:
                lib2path[lib] = path
            deps[path] = (man.get("build") or {}).get("dependencies") or []
    if modpaths.CORE not in paths:
        problems.append(f"{modpaths.CORE} is not installed: it is the compulsory prelude "
                        f"every SDK ships (design §3.3)")
    if not any(modpaths.package_of(p) == modpaths.FOUNDATION for p in paths):
        problems.append(f"no {modpaths.FOUNDATION}.* module is installed: the compulsory set is "
                        f"Core and every Foundation module (design §3.3)")
    for path in sorted(deps):
        for lib in deps[path]:
            if lib not in lib2path:
                problems.append(f"{path}: build.dependencies names `{lib}`, which no installed "
                                f"module provides (design §3.3)")
    try:
        from transpiler import version_range
    except ImportError:
        import version_range
    tree_version = _read_sdk_version() or ""
    for root in platform_dirs.selection(platform_dir)["selected"]:
        try:
            with open(os.path.join(root, "yeet.json"), encoding="utf-8") as f:
                declared = (_json.load(f) or {}).get("platform")
        except (OSError, ValueError, AttributeError):
            continue
        why = version_range.problem(platform_dirs.module_path(root), declared, tree_version)
        if why:
            problems.append(why)
    return problems


# ── Build products (platform modules design v0.1 §5 / P8) ─────────────────────
# On top of the SDK libraries, `build` compiles five products: the three native
# front-ends (lexer, parser, ownership) in place where the transpiler already
# finds them (codegen/lexer/parser each default to transpiler/yeet_*/<bin>), and
# the two CLIs (yeet, yeet-platform) into <sdk>/bin/. Each product builds only
# when its own fingerprint changed; --only / --skip / --skip-products scope the
# set. The three native front-ends build in parallel — safe because every
# front-end build forces the Python lexer/parser/ownership (the YEET_*_BIN
# overrides below point at a non-file), so no build self-hosts on a binary
# another build is rewriting. That is the §8.1 bootstrap caveat, handled by the
# tool instead of by hand.
#
#   name          dir (under transpiler/)   target   output      kind
_NATIVE_TOOL_PRODUCTS = [
    ("lexer",     "yeet_lexer",     None, "lexer_app"),
    ("parser",    "yeet_parser",    None, "parser_app"),
    ("ownership", "yeet_ownership", None, "ownership_app"),
]
_CLI_PRODUCTS = [
    # name            target        output          (project is <repo>/cli)
    ("yeet",          None,        "yeet"),
    ("yeet-platform", "platform",  "yeet-platform"),
]
_PRODUCT_NAMES = [p[0] for p in _NATIVE_TOOL_PRODUCTS] + [p[0] for p in _CLI_PRODUCTS]

# Point each native front-end override at a path that is not a file, so
# codegen.py / lexer.py / parser.py each resolve None and use Python.
_FORCE_PYTHON_FRONTENDS = {
    "YEET_LEXER_BIN":     os.path.join(_HERE, ".force-python-frontend"),
    "YEET_PARSER_BIN":    os.path.join(_HERE, ".force-python-frontend"),
    "YEET_OWNERSHIP_BIN": os.path.join(_HERE, ".force-python-frontend"),
}

_PRODUCT_HASH_EXCLUDE_DIRS = {"__pycache__", "build", "tests", "interfaces", ".git"}


_PRODUCT_SOURCE_EXTS = {".yeet", ".json"}


def _fold_dir_into(h, path, exts=_PRODUCT_SOURCE_EXTS):
    """Fold every source file under `path` into md5 `h` (relpath + bytes). Only
    files whose extension is in `exts` count, so a product's own built binary and
    any build artifact left in its dir never perturb its own fingerprint."""
    if not os.path.isdir(path):
        return
    collected = []
    for dirpath, dirnames, filenames in os.walk(path):
        dirnames[:] = [d for d in dirnames if d not in _PRODUCT_HASH_EXCLUDE_DIRS]
        for fname in filenames:
            if exts is not None and os.path.splitext(fname)[1].lower() not in exts:
                continue
            full = os.path.join(dirpath, fname)
            collected.append((os.path.relpath(full, path), full))
    for rel, full in sorted(collected, key=lambda x: x[0]):
        h.update(rel.replace(os.sep, '/').encode('utf-8'))
        h.update(b'\0')
        try:
            with open(full, 'rb') as f:
                for chunk in iter(lambda: f.read(65536), b''):
                    h.update(chunk)
        except OSError:
            continue


def _fold_transpiler_core_into(h):
    """The transpiler's own Python sources (top-level *.py), minus the three
    native-tool dirs — each product hashes its own — so editing the parser's
    sources is not seen as a lexer change."""
    for fname in sorted(os.listdir(_HERE)):
        if not fname.endswith('.py'):
            continue
        full = os.path.join(_HERE, fname)
        if not os.path.isfile(full):
            continue
        h.update(fname.encode('utf-8'))
        h.update(b'\0')
        try:
            with open(full, 'rb') as f:
                for chunk in iter(lambda: f.read(65536), b''):
                    h.update(chunk)
        except OSError:
            continue


def _run_product_build(project_dir, target, output, env, mode="debug"):
    """Run `yeetc.py build [target] [-o output]` in project_dir. (ok, combined output).
    YEET_VERSION_EXACT=1: a product built by the platform build carries the platform's
    X.Y.Z, not a `yeet build` fourth segment."""
    env = dict(env or os.environ, YEET_VERSION_EXACT="1")
    cmd = [sys.executable, _YEETC, 'build'] + (['--release'] if mode == "release" else [])
    if target:
        cmd.append(target)
    if output:
        cmd += ['-o', output]
    r = subprocess.run(cmd, cwd=project_dir, env=env, capture_output=True, text=True)
    return (r.returncode == 0), (r.stdout + r.stderr)


def _frontend_bins():
    try:
        from transpiler import frontend_bins
    except ImportError:
        import frontend_bins
    return frontend_bins


def _tools_fingerprint(name: str, src_dir: str, sdk_key: str, sanitize, mode: str = "debug") -> str:
    """When a tool must be rebuilt: its own sources, the transpiler's Python, the SDK it
    links (sdk_key: the scratch SDK's sources stamp — every module's manifest and source — or
    the active SDK's version and module record), debug or release, and the sanitizer — never
    a version number (yeet-platform commands spec, Tools)."""
    import hashlib
    h = hashlib.md5()
    for part in (name, sdk_key or "", sanitize or "", mode):
        h.update(part.encode("utf-8"))
        h.update(b"\0")
    _fold_dir_into(h, src_dir)
    _fold_transpiler_core_into(h)
    return h.hexdigest()


def _sdk_identity(sdk_dir: str) -> str:
    """What an SDK's content is, for a tool that links it and for a module-scope build made
    against it: the scratch SDK's sources stamp when it has one, else its version and its
    module record (an installed SDK)."""
    parts = []
    for name in ("sources.hash", "version.txt", "modules.json"):
        try:
            with open(os.path.join(sdk_dir, name)) as f:
                parts.append(f.read().strip())
        except OSError:
            parts.append("")
    return "\n".join(parts)


def _hash_text(text: str) -> str:
    import hashlib
    return hashlib.md5(text.encode("utf-8")).hexdigest()


def _sdk_version_of(sdk_dir: str):
    """An SDK's version stamp (<sdk>/version.txt), or None."""
    try:
        with open(os.path.join(sdk_dir, "version.txt")) as f:
            return f.read().strip() or None
    except OSError:
        return None


def _cli_version(name: str, out_dir: str, active: str) -> str:
    """X.Y.Z.M for a CLI being rebuilt: the tree's platform version and an M one more than the
    last this CLI had — in the active SDK's tools or in the scratch area — at that X.Y.Z
    (yeet-platform commands spec, Versions). The counters live with the tools (bin/versions.json,
    <scratch>/versions.json), so a build writes nothing to the tree; release resets M."""
    import json as _json
    base = _read_sdk_version() or "0.0.0"
    m = 0
    for path in (os.path.join(active, "bin", "versions.json"), os.path.join(out_dir, "versions.json")):
        try:
            with open(path) as f:
                v = (_json.load(f) or {}).get(name) or ""
        except (OSError, ValueError, AttributeError):
            continue
        p = _parse_version(v)
        if p and len(p) == 4 and ".".join(str(x) for x in p[:3]) == base:
            m = max(m, p[3])
    return f"{base}.{m + 1}"


def _build_tools(names, sdk_dir: str, out_dir: str, sanitize=None, active: str = None,
                 mode: str = "debug", stamp: str = None) -> bool:
    """Build the tools `names` (lexer / parser / ownership / yeet / yeet-platform) into
    out_dir — the scratch, never the tree or the active SDK (yeet-platform commands spec,
    ) — linking sdk_dir, each only when its fingerprint changed. The three
    front-ends build at once (they force the Python front-ends, so none self-hosts on a
    binary another build is writing); the two CLIs one after the other (they share cli/).
    Returns True when every tool built."""
    from concurrent.futures import ThreadPoolExecutor, as_completed
    import json as _json
    try:
        from transpiler.codegen_runtime import PLATFORM_DIR
    except ImportError:
        from codegen_runtime import PLATFORM_DIR
    os.makedirs(out_dir, exist_ok=True)
    record_path = os.path.join(out_dir, "tools.json")
    try:
        with open(record_path) as f:
            stored = _json.load(f)
        if not isinstance(stored, dict):
            stored = {}
    except (OSError, ValueError):
        stored = {}
    sdk_key = _sdk_identity(sdk_dir)
    cli_dir = os.path.join(os.path.dirname(PLATFORM_DIR), 'cli')
    plan = []
    for name, subdir, target, outfile in _NATIVE_TOOL_PRODUCTS:
        if name in names:
            src = os.path.join(_HERE, subdir)
            plan.append(dict(name=name, dir=src, target=target, out=os.path.join(out_dir, outfile),
                             fp=_tools_fingerprint(name, src, sdk_key, sanitize, mode), kind="native"))
    for name, target, outfile in _CLI_PRODUCTS:
        if name in names:
            plan.append(dict(name=name, dir=cli_dir, target=target, out=os.path.join(out_dir, outfile),
                             fp=_tools_fingerprint(name, cli_dir, sdk_key, sanitize, mode), kind="cli"))
    todo = [p for p in plan if stored.get(p["name"]) != p["fp"] or not os.access(p["out"], os.X_OK)
            or (p["kind"] == "native" and not _frontend_bins().is_current(p["out"], p["name"]))]
    current = [p["name"] for p in plan if p not in todo]
    if current:
        print(dim(f"  Tools up to date: {', '.join(current)}"), file=sys.stderr)
    if not todo:
        return True
    env = _gate_env()
    env["YEET_SDK_OVERRIDE"] = sdk_dir
    env.pop("YEET_NO_SDK", None)
    env.update(_FORCE_PYTHON_FRONTENDS)
    results = {}
    native = [p for p in todo if p["kind"] == "native"]
    if native:
        print(dim(f"  Building the front-ends at once: {', '.join(p['name'] for p in native)}"), file=sys.stderr)
        with ThreadPoolExecutor(max_workers=max(1, min(_gate_jobs(), len(native)))) as ex:
            futs = {ex.submit(_run_product_build, p["dir"], p["target"], p["out"], env, mode): p for p in native}
            for fut in as_completed(futs):
                results[futs[fut]["name"]] = fut.result()
    try:
        with open(os.path.join(out_dir, "versions.json")) as f:
            versions = _json.load(f)
        if not isinstance(versions, dict):
            versions = {}
    except (OSError, ValueError):
        versions = {}
    for p in [p for p in todo if p["kind"] == "cli"]:
        v = stamp or _cli_version(p["name"], out_dir, active or sdk_dir)   # a release ships X.Y.Z
        print(dim(f"  Building {p['name']} {v} → {p['out']}"), file=sys.stderr)
        results[p["name"]] = _run_product_build(p["dir"], p["target"], p["out"], dict(env, YEET_VERSION_STAMP=v), mode)
        if results[p["name"]][0]:
            versions[p["name"]] = v
    with open(os.path.join(out_dir, "versions.json"), "w") as f:
        _json.dump(versions, f, indent=2, sort_keys=True)
    ok_all = True
    for p in todo:
        ok, out = results.get(p["name"], (False, "not run"))
        if ok and os.access(p["out"], os.X_OK):
            stored[p["name"]] = p["fp"]
            if p["kind"] == "native":       # what frontend_bins checks before using it
                _frontend_bins().write_record(p["out"], p["name"])
            print(green(f"  ✓ {p['name']}") + dim(f"  → {p['out']}"), file=sys.stderr)
        else:
            ok_all = False
            stored.pop(p["name"], None)
            print(red(f"  ✗ {p['name']} failed"), file=sys.stderr)
            tail = "\n".join(out.strip().splitlines()[-12:])
            if tail:
                print(dim("    " + tail.replace("\n", "\n    ")), file=sys.stderr)
    with open(record_path, "w") as f:
        _json.dump(stored, f, indent=2, sort_keys=True)
    return ok_all


# ── Gate phases ───────────
# The test phases, in the order a run takes them. The build steps sit between them:
# the scratch SDK after `transpiler` (step 3 of the spec's order) and the tools before
# `tools` (step 7). A run is one phase at a time; only the work inside a phase is
# parallel. (key, label, what its filter matches or None, description)
_GATE_PHASES = (
    ("transpiler", "Transpiler",      "suite",   "the Python transpiler suites (run_all_tests.py; no g++)"),
    ("cpp",        "C++ modules",     "module",  "each module's C++ unit tests"),
    ("tsan",       "C++ TSan",        "module",  "each module's tests/tsan under ThreadSanitizer"),
    ("asan",       "C++ ASan/UBSan",  "module",  "each module's C++ unit tests again, under AddressSanitizer + UBSan "
                                                 "with leak detection (--sanitize=address, and release)"),
    ("compile",    "Codegen-compile", "suite",   "transpile-then-g++ suites (see the list below)"),
    ("functional", "Functional",      "program", "run_tests.py: app-style programs compiled and run"),
    ("yeet",       "Yeet-level",      "module",  "`yeet test`: each module's YeetTest project"),
    ("tools",      "Tool tests",      "tool",    "`yeet test`: each tool's own tests (cli, lexer, parser, ownership)"),
    ("demos",      "Demos",           "demo",    "run_demo_tests.py: the demos/ programs and stress apps; "
                                                 "run_demo_builds.py: every single-file demo built, GUI demos opened headless"),
    ("sdk-app",    "SDK app test",    None,      "an app built against the scratch SDK laid out as installed; the SDK "
                                                 "contract tools; the MySQL live test when mysql.local.json exists"),
    ("contract",   "Contract gate",   None,      "contract_report.py --strict over the modules and the test wad"),
)
_GATE_PHASE_KEYS = tuple(p[0] for p in _GATE_PHASES)
_GATE_PHASE_ALIASES = {
    "python": "transpiler", "py": "transpiler",
    "c++": "cpp", "cxx": "cpp", "c++-modules": "cpp",
    "c++-tsan": "tsan", "thread": "tsan",
    "c++-asan": "asan", "address": "asan", "ubsan": "asan",
    "codegen": "compile", "codegen-compile": "compile",
    "yeet-level": "yeet", "yeet-tests": "yeet",
    "tool": "tools", "tool-tests": "tools",
    "func": "functional", "demo": "demos",
    "sdk": "sdk-app", "sdkapp": "sdk-app", "sdk-app-test": "sdk-app",
    "contract-gate": "contract", "contracts": "contract",
}
# What each kind of scope tests. asan joins any scope with modules under --sanitize=address.
_SCOPE_PHASES = {
    "modules":  ("cpp", "tsan", "asan", "yeet"),
    "module":   ("cpp", "tsan", "asan", "yeet"),
    "compiler": ("transpiler", "compile", "functional"),
    "tools":    ("tools",),
    "all":      _GATE_PHASE_KEYS,
}
_SCOPE_WORDS = ("compiler", "tools", "all")
_TOOL_NAMES = [p[0] for p in _NATIVE_TOOL_PRODUCTS] + [p[0] for p in _CLI_PRODUCTS]


def _gate_phase_key(name: str):
    n = name.strip().lower().replace("_", "-").replace(" ", "-")
    n = _GATE_PHASE_ALIASES.get(n, n)
    return n if n in _GATE_PHASE_KEYS else None


def _gate_usage_error(msg: str, hint: str = None):
    print(red(f"  {msg}"), file=sys.stderr)
    print(dim(hint or "  `yeet-platform test --list` shows the phases, suites, modules and demos."), file=sys.stderr)
    sys.exit(2)


def _functional_programs() -> list:
    """Names the Functional phase can be filtered by: each .yeet program and each
    package directory under tests/functional (what run_tests.py runs)."""
    d = os.path.join(_HERE, 'tests', 'functional')
    if not os.path.isdir(d):
        return []
    names = [f[:-5] for f in os.listdir(d) if f.endswith('.yeet')]
    names += [e for e in os.listdir(d) if os.path.isfile(os.path.join(d, e, 'yeet.json'))]
    return sorted(names)


def _demo_names() -> list:
    """Names the Demos phase can be filtered by: each demos/<name> with a demo.gate.json."""
    import glob as _glob
    root = os.path.join(os.path.dirname(os.path.dirname(_HERE)), 'demos')   # repo/demos
    return sorted(os.path.basename(os.path.dirname(p))
                  for p in _glob.glob(os.path.join(root, '*', 'demo.gate.json')))


def _gate_filter_choices(key: str) -> list:
    """The names a phase's filter is matched against (None: free-form, checked by the phase)."""
    if key == "compile":
        return [n for n, _ in _COMPILE_SUITES]
    if key == "cpp":
        return [m[0] for m in _module_cpp_tests()]
    if key == "tsan":
        return [m[0] for m in _module_sanitizer_tests()]
    if key == "asan":
        return [m[0] for m in _module_cpp_tests()]
    if key == "yeet":
        return [p[0] for p in _module_test_projects()]
    if key == "tools":
        return [p[0] for p in _tool_test_projects()]
    if key == "functional":
        return _functional_programs()
    if key == "demos":
        return _demo_names()
    return None


class _Scope:
    """What a build or test run covers (yeet-platform commands spec, Scopes).
    kind: modules (every selected module), module (the named ones), compiler, tools, all.
    modules: the module paths of a module scope; tools: the tool names of a tools scope."""

    def __init__(self, kind, modules=None, tools=None, words=None):
        self.kind, self.modules, self.tools, self.words = kind, modules, tools, list(words or [])

    @property
    def has_modules(self):
        return self.kind in ("modules", "module", "all")

    @property
    def builds_sdk(self):
        """The full scratch SDK from source (modules, compiler, all); a module scope builds
        its own against the active SDK."""
        return self.kind in ("modules", "compiler", "all")

    @property
    def builds_tools(self):
        return self.kind in ("tools", "all")

    def label(self):
        return " ".join(self.words) if self.words else "(every selected module)"

    def as_dict(self):
        return {"kind": self.kind, "modules": self.modules, "tools": self.tools, "words": self.words}


def _resolve_scope(words, platform_dir) -> _Scope:
    """The scope the words name: none (every selected module), module paths or unique tails
    (several may be given), `compiler`, `tools`, `tools:<name>` (several may be given) or
    `all`. A word that names nothing, or more than one module, is refused with the choices;
    so is a mix of kinds."""
    try:
        from transpiler import platform_dirs
    except ImportError:
        import platform_dirs
    words = list(words or [])
    if not words:
        return _Scope("modules")
    sel = platform_dirs.selection(platform_dir)
    present = [platform_dirs.module_path(r) for r in sel["present"]]
    excluded = set(sel["excluded"])
    kinds, modules, tools = set(), [], []
    for w in words:
        if w in ("compiler", "all"):
            kinds.add(w)
        elif w == "tools":
            kinds.add("tools")
            tools = list(_TOOL_NAMES)
        elif w.startswith("tools:"):
            kinds.add("tools")
            name = w[len("tools:"):]
            if name not in _TOOL_NAMES:
                _gate_usage_error(f"no tool named '{name}'", f"  tools: {', '.join(_TOOL_NAMES)}")
            if name not in tools:
                tools.append(name)
        else:
            want = w.split(".")
            hits = [p for p in present if p == w or p.split(".")[-len(want):] == want]
            if not hits:
                hits = [p for p in present if p.lower() == w.lower()
                        or [s.lower() for s in p.split(".")[-len(want):]] == [s.lower() for s in want]]
            if not hits:
                _gate_usage_error(f"no platform module named '{w}'",
                                  f"  modules: {', '.join(present)}\n  or: compiler, tools, tools:<name>, all")
            if len(hits) > 1:
                _gate_usage_error(f"'{w}' names more than one module: {', '.join(hits)}",
                                  "  give more of the path")
            if hits[0] in excluded:
                _gate_usage_error(f"{hits[0]} is excluded from this platform build (yeet-platform modules)",
                                  "  `yeet-platform modules --include " + hits[0] + "` puts it back")
            kinds.add("module")
            if hits[0] not in modules:
                modules.append(hits[0])
    if len(kinds) > 1:
        _gate_usage_error(f"one kind of scope at a time: {', '.join(words)}",
                          "  modules (several may be given), compiler, tools / tools:<name> (several), or all")
    kind = kinds.pop()
    if kind == "module":
        return _Scope("module", modules=modules, words=words)
    if kind == "tools":
        return _Scope("tools", tools=tools, words=words)
    return _Scope(kind, words=words)


def _scope_test_phases(scope: _Scope, sanitize, release=False) -> list:
    # Under an explicit --sanitize run, _run sets YEET_ASAN / YEET_TSAN, so the scratch SDK's
    # module archives are built instrumented (the module build's CMAKE_CXX_FLAGS). The plain
    # cpp and yeet phases link those archives with no -fsanitize flag, so the sanitizer runtime
    # is never pulled in and the link dies on __asan_*/__tsan_* symbols. Only the matching
    # sanitizer phase is well-defined here — it compiles the instrumented sources into each test
    # TU and links with the flag — so a --sanitize run is restricted to it. (A normal run and a
    # release are unchanged: every phase but asan, which joins only in release.)
    if sanitize == "thread":
        return [k for k in _SCOPE_PHASES[scope.kind] if k == "tsan"]
    if sanitize == "address":
        return [k for k in _SCOPE_PHASES[scope.kind] if k == "asan"]
    return [k for k in _SCOPE_PHASES[scope.kind] if k != "asan" or release]


def _scope_filters(scope: _Scope) -> dict:
    """The filter a scope itself puts on a phase: a module scope's modules on cpp / tsan /
    asan / yeet, a tools scope's tools on `tools` (yeet and yeet-platform are one project,
    cli). {} when the scope narrows nothing."""
    if scope.kind == "module":
        labels = set(scope.modules)
        return {k: labels for k in ("cpp", "tsan", "asan", "yeet")}
    if scope.kind == "tools" and set(scope.tools) != set(_TOOL_NAMES):
        return {"tools": {("cli" if t in ("yeet", "yeet-platform") else t) for t in scope.tools}}
    return {}


def _resolve_only(items, phases) -> dict:
    """--only: {phase: None (all of it) | filter} for the items given — a phase (cpp), a
    phase and a part of it (compile:fuzz), or a bare part, found in whichever of the run's
    phases has it (fuzz → compile:test_fuzz.py). A bare part two phases have is refused
    with both spellings."""
    wanted = {}

    def add(key, filt):
        if filt is None:
            wanted[key] = None
        elif key not in wanted:
            wanted[key] = [filt]
        elif wanted[key] is not None:
            wanted[key].append(filt)
    for item in items:
        name, colon, filt = item.partition(":")
        key = _gate_phase_key(name)
        if key is not None:
            if key not in phases:
                _gate_usage_error(f"--only {item}: this scope doesn't run the {key} phase",
                                  f"  its phases: {', '.join(phases)}")
            if colon and next(p[2] for p in _GATE_PHASES if p[0] == key) is None:
                _gate_usage_error(f"--only {item}: the {key} phase has no parts")
            add(key, filt if colon else None)
            continue
        if colon:
            _gate_usage_error(f"--only {item}: no phase named '{name}'",
                              f"  phases: {', '.join(phases)}")
        found = []
        for key in phases:
            choices = _gate_filter_choices(key)
            if choices and any(item.lower() in c.lower() for c in choices):
                found.append(key)
        if not found:
            _gate_usage_error(f"--only {item}: no phase or part of this run is named '{item}'")
        if len(found) > 1:
            _gate_usage_error(f"--only {item}: more than one phase has it — "
                              + ", ".join(f"--only {k}:{item}" for k in found))
        add(found[0], item)
    out = {}
    for key in phases:
        if key not in wanted:
            continue
        filters = wanted[key]
        choices = _gate_filter_choices(key)
        if filters is None or choices is None:
            out[key] = filters
            continue
        hit = []
        for f in filters:
            got = [c for c in choices if f.lower() in c.lower()]
            if not got:
                _gate_usage_error(f"--only {key}:{f} matches nothing",
                                  f"  {key} has: {', '.join(choices) or '(nothing on this machine)'}")
            hit += [c for c in got if c not in hit]
        out[key] = hit if key == "compile" else set(hit)
    return out


def _plan_run(scope: _Scope, *, testing: bool, sanitize=None, from_phase=None, only=None, release=False) -> list:
    """The steps of a run, in order: ("build", "sdk" | "module-sdk" | "tools") and
    ("test", phase, filter). A build step always runs (its result is cached); a test phase
    runs when the scope has it, --from has reached it and --only names it. A filter of None
    runs the whole phase; a set or list runs those parts."""
    phases = _scope_test_phases(scope, sanitize, release) if testing else []
    if from_phase and only:
        _gate_usage_error("--from and --only are two ways to pick phases; give one")
    chosen = {k: None for k in phases}
    if from_phase:
        key = _gate_phase_key(from_phase)
        if key is None:
            _gate_usage_error(f"--from: no phase named '{from_phase}'")
        if key not in phases:
            _gate_usage_error(f"--from {key}: this scope doesn't run the {key} phase",
                              f"  its phases: {', '.join(phases)}")
        chosen = {k: None for k in phases[phases.index(key):]}
    if only:
        chosen = _resolve_only(only, phases)
    narrowed = _scope_filters(scope)
    for key, labels in narrowed.items():
        if key in chosen:
            f = chosen[key]
            labels = set(labels) & set(_gate_filter_choices(key) or labels)   # only those that have such tests
            chosen[key] = labels if f is None else (set(f) & labels)
    steps = []

    def test(key):
        if key in chosen and (chosen[key] is None or chosen[key]):   # a filter left empty: nothing to run
            steps.append(("test", key, chosen[key]))
    test("transpiler")
    if scope.builds_sdk:
        steps.append(("build", "sdk"))
    elif scope.kind == "module":
        steps.append(("build", "module-sdk"))
    for key in ("cpp", "tsan", "asan", "compile", "functional", "yeet"):
        test(key)
    # Under an explicit --sanitize run the only test phase is the sanitizer's own (asan/tsan),
    # so nothing here consumes the tools — and a tools build would link the instrumented scratch
    # SDK without the sanitizer flag and die on __asan_*/__tsan_* symbols. Skip it.
    if scope.builds_tools and not sanitize:
        steps.append(("build", "tools"))
    for key in ("tools", "demos", "sdk-app", "contract"):
        test(key)
    return steps


# ── The scratch area (yeet-platform commands spec, Where things are written) ────
# build and test write only here; install, rollback and release change what you use.

def _gate_sdk_key() -> str:
    """What the scratch SDK's content depends on: the platform sources'
    fingerprint and the SDK build's extra cmake definitions (Blend2D's
    location, the sanitizer flags), one per line."""
    return "\n".join([_platform_sources_hash()] + _sdk_cmake_defs())


def _gate_sdk_dir(sanitize=None, release=False) -> str:
    """The scratch SDK: ~/.config/yeet/gate-sdk, beside the active SDK, kept between runs so
    an unchanged platform reuses it and a changed one rebuilds incrementally. A sanitized
    build has its own (gate-sdk-asan / gate-sdk-tsan), so a plain one stays cached, and so
    does a release (gate-sdk-release, emptied first: a release builds from nothing)."""
    if release:
        return os.path.join(_yeet_config_dir(), "gate-sdk-release")
    return os.path.join(_yeet_config_dir(), "gate-sdk" + (f"-{_SAN_SUFFIX[sanitize]}" if sanitize else ""))


def _module_sdk_dir(sanitize=None) -> str:
    """A module-scope build's scratch SDK: the active SDK with the named modules rebuilt from
    the tree (~/.config/yeet/gate-sdk-module)."""
    return os.path.join(_yeet_config_dir(), "gate-sdk-module" + (f"-{_SAN_SUFFIX[sanitize]}" if sanitize else ""))


def _gate_tools_dir(sanitize=None, release=False) -> str:
    """The scratch copies of the five tools (~/.config/yeet/gate-tools; gate-tools-release)."""
    if release:
        return os.path.join(_yeet_config_dir(), "gate-tools-release")
    return os.path.join(_yeet_config_dir(), "gate-tools" + (f"-{_SAN_SUFFIX[sanitize]}" if sanitize else ""))


_SAN_SUFFIX = {"address": "asan", "thread": "tsan"}
_SAN_ENV = {"address": "YEET_ASAN", "thread": "YEET_TSAN"}


def _result_record_path() -> str:
    """The scratch area's result record: what the last successful build built, from what,
    and how it was tested (yeet-platform commands spec, Builds). install reads it."""
    return os.path.join(_yeet_config_dir(), "gate-result.json")


def _tree_fingerprint() -> str:
    """Everything an install would take from the tree: the platform sources (every module
    and the transpiler, its front-ends included) and the CLIs' sources (cli/)."""
    import hashlib
    try:
        from transpiler.codegen_runtime import PLATFORM_DIR
    except ImportError:
        from codegen_runtime import PLATFORM_DIR
    h = hashlib.md5(_platform_sources_hash().encode("utf-8"))
    _fold_dir_into(h, os.path.join(os.path.dirname(PLATFORM_DIR), "cli"))
    return h.hexdigest()


def _read_result_record():
    import json as _json
    try:
        with open(_result_record_path()) as f:
            d = _json.load(f)
        return d if isinstance(d, dict) else None
    except (OSError, ValueError):
        return None


def _write_result_record(record: dict) -> None:
    """Write the record atomically (a temporary file, then a rename), so a reader never
    sees half of one."""
    import json as _json
    os.makedirs(_yeet_config_dir(), exist_ok=True)
    path = _result_record_path()
    tmp = path + ".tmp"
    with open(tmp, "w") as f:
        _json.dump(record, f, indent=2, sort_keys=True)
        f.write("\n")
    os.replace(tmp, path)


def _drop_result_record() -> None:
    try:
        os.remove(_result_record_path())
    except OSError:
        pass


def _configured_sdk_dir() -> str:
    """The active SDK: the configured sdk_dir (~/.config/yeet/config), else the default."""
    path = os.path.join(_yeet_config_dir(), "config")
    try:
        with open(path) as f:
            for line in f:
                if line.startswith("sdk_dir="):
                    value = line[len("sdk_dir="):].strip()
                    if value:
                        return value
    except OSError:
        pass
    return _get_default_sdk_dir()


def _lay_out_as_installed(sdk_dir: str, platform_dir: str, *, version: str, rebuilt: bool) -> None:
    """Make a scratch SDK look like an installed one, so sdk-app and contract can test it
    (and install can copy it): Core's precompiled header, the version stamp, the module
    record and the license texts. The header is precompiled again only when the libraries
    were rebuilt or it is missing."""
    if rebuilt or not os.path.exists(os.path.join(sdk_dir, "include", "yeet", "yeet_core.h.gch")):
        _build_core_pch(sdk_dir)
    with open(os.path.join(sdk_dir, "version.txt"), "w") as f:
        f.write(version)
    _write_sdk_modules(sdk_dir, version, platform_dir)
    repo = os.path.dirname(platform_dir)
    for lic in ("LICENSE", "LICENSE.RUNTIME-EXCEPTION"):
        src = os.path.join(repo, lic)
        if os.path.exists(src):
            try:
                _sync_file(src, os.path.join(sdk_dir, lic))
            except OSError as e:
                print(yellow(f"  ⚠ Could not copy {lic} into the scratch SDK: {e}"), file=sys.stderr)


def _prepare_gate_sdk(platform_dir: str, *, build=None, scratch_dir: str = None) -> str | None:
    """Build (or reuse) the scratch SDK from the sources in the tree and return its
    directory, or None when it did not build (the run then fails: the scratch SDK is the
    build, yeet-platform commands spec).

    It is keyed on _platform_sources_hash() plus the build's extra cmake definitions
    (_sdk_cmake_defs: where Blend2D is, the sanitizer flags). The `sources.hash` stamp is
    written only after a successful build, so a run whose platform is unchanged reuses the
    libraries (well under a second) instead of rebuilding them, and a failed build leaves
    no stamp behind. `build(platform_dir, dir)` is _build_sdk_libraries(…, strict=False)
    unless a test injects its own."""
    import shutil
    scratch = scratch_dir or _gate_sdk_dir()
    stamp = os.path.join(scratch, "sources.hash")
    if build is None:
        if not shutil.which("cmake"):
            print(red("  ✗ cmake not found — the scratch SDK can't be built"), file=sys.stderr)
            return None
        build = lambda sd, od: _build_sdk_libraries(sd, od, label="scratch SDK", strict=False)
    try:
        digest = _gate_sdk_key()
    except Exception as _e:  # noqa: BLE001
        print(red(f"  ✗ The platform fingerprint failed ({_e}) — the scratch SDK can't be keyed"),
              file=sys.stderr)
        return None
    try:
        with open(stamp) as _f:
            previous = _f.read().strip()
    except OSError:
        previous = None
    if previous == digest and _sdk_has_libs(scratch):
        print(green(f"  ✓ Scratch SDK is current (platform unchanged) → {scratch}"), file=sys.stderr)
        return scratch
    try:
        os.remove(stamp)
    except OSError:
        pass
    print(dim(f"  Building the scratch SDK from the sources in the tree → {scratch}"), file=sys.stderr)
    try:
        ok = bool(build(platform_dir, scratch))
    except SystemExit:
        ok = False
    except Exception as _e:  # noqa: BLE001
        print(red(f"  ✗ The scratch SDK build raised {type(_e).__name__}: {_e}"), file=sys.stderr)
        ok = False
    if not ok or not _sdk_has_libs(scratch):
        print(red("  ✗ The scratch SDK did not build."), file=sys.stderr)
        return None
    try:
        with open(stamp, "w") as _f:
            _f.write(digest + "\n")
    except OSError:
        pass
    return scratch


def _module_libs(paths) -> set:
    """Every library the modules `paths` build: each one's and its variants'."""
    libs = set()
    for lib, facts in _hosted_manifest_index().items():
        if facts.get("module") in paths:
            libs.add(lib)
            for var in (facts.get("variants") or {}).values():
                if var.get("lib"):
                    libs.add(var["lib"])
    return libs


def _link_or_copy(src: str, dst: str) -> None:
    """Hard-link src at dst (a new name for the same file, which nothing here writes in
    place), or copy it where a link can't be made (another file system)."""
    import shutil
    try:
        os.link(src, dst)
    except OSError:
        shutil.copy2(src, dst)


def _prepare_module_sdk(platform_dir: str, paths, active: str, scratch: str) -> bool:
    """A module-scope build (yeet-platform build <Module>…): the active SDK with the named
    modules rebuilt from the tree, in `scratch`. The active SDK is never written: its
    libraries are hard-linked in (each a new name for the same file), except the named
    modules', which are built fresh; its headers and sources are copied, then the named
    modules' are copied over them from the tree; the CMakeLists names only the named
    modules, so nothing else is compiled. True when every named module's library built."""
    import shutil
    print(dim(f"  Building {', '.join(paths)} against the active SDK ({active}) → {scratch}"), file=sys.stderr)
    for sub in ("lib", "include", "src", "bin"):
        shutil.rmtree(os.path.join(scratch, sub), ignore_errors=True)
    for name in ("CMakeLists.txt", "sources.hash"):
        try:
            os.remove(os.path.join(scratch, name))
        except OSError:
            pass
    os.makedirs(os.path.join(scratch, "lib"), exist_ok=True)
    mine = {f"lib{l}.a" for l in _module_libs(paths)}
    for name in sorted(os.listdir(os.path.join(active, "lib"))):
        if name not in mine:
            _link_or_copy(os.path.join(active, "lib", name), os.path.join(scratch, "lib", name))
    for sub in ("include", "src"):
        if os.path.isdir(os.path.join(active, sub)):
            shutil.copytree(os.path.join(active, sub), os.path.join(scratch, sub))
    for name in ("version.txt", "modules.json", "LICENSE", "LICENSE.RUNTIME-EXCEPTION"):
        if os.path.exists(os.path.join(active, name)):
            shutil.copy2(os.path.join(active, name), os.path.join(scratch, name))
    gch = os.path.join(scratch, "include", "yeet", "yeet_core.h.gch")
    if os.path.exists(gch):
        os.remove(gch)                     # copied above; linked below unless Core is rebuilt
    try:
        from transpiler import platform_dirs
    except ImportError:
        import platform_dirs
    for path in paths:
        root = platform_dirs.module_root(path, platform_dir)
        _copy_extern_sources(os.path.join(root, "extern"), scratch)
    _copy_vendored_stb(scratch)
    CppCodeGen().emit_platform_cmake(scratch, only=set(paths))
    ok = _run_cmake(scratch, label=", ".join(p.rsplit(".", 1)[-1] for p in paths), extra_defs=_sdk_cmake_defs(),
                    strict=False)
    missing = [l for l in sorted(mine) if not os.path.exists(os.path.join(scratch, "lib", l))]
    gated = _gated_libs()
    missing = [l for l in missing if l[len("lib"):-len(".a")] not in gated]
    if not ok or missing:
        if missing:
            print(red(f"  ✗ not built: {', '.join(missing)}"), file=sys.stderr)
        return False
    active_gch = os.path.join(active, "include", "yeet", "yeet_core.h.gch")
    if "Yeet.Core" in paths:
        _build_core_pch(scratch)
    elif os.path.exists(active_gch):
        _link_or_copy(active_gch, gch)
    with open(os.path.join(scratch, "sources.hash"), "w") as f:
        f.write(_gate_sdk_key() + "\n" + _sdk_identity(active) + "\n" + ",".join(sorted(paths)) + "\n")
    return True


def _gated_libs() -> set:
    """Libraries the SDK builds only when an optional system library is found (UI's need
    Blend2D): not built is not a failure for them, as in the full SDK build."""
    libs = set()
    cg = CppCodeGen()
    for key in cg.MODULE_KEYS:
        meta = cg._MODULE_META[key]
        builds = [(meta.get("lib"), meta.get("sys_libs") or [])]
        for var in (meta.get("variants") or {}).values():
            builds.append((var.get("lib"), var.get("sys_libs", meta.get("sys_libs") or [])))
        for lib, slibs in builds:
            if lib and any(cg.CMAKE_TOKENS.get(sl, {}).get("sdk_requires") for sl in slibs):
                libs.add(lib)
    return libs


def _print_gate_phases():
    print("  The test phases, in the order a run takes them:\n")
    print(f"    {'phase':<11} {'parts':<8} what it runs")
    print(f"    {'─' * 11} {'─' * 8} {'─' * 58}")
    for key, _label, kind, what in _GATE_PHASES:
        print(f"    {key:<11} {kind or '—':<8} {what}")
    print("""
  The build steps run between them: the scratch SDK after transpiler, the tools before tools.

  Which phases a scope runs:
    (none)                 cpp, tsan, yeet              every selected module, from source
    <Module> …             cpp, tsan, yeet              those modules, against the active SDK
    compiler               transpiler, compile, functional
    tools, tools:<name>    tools                        against the active SDK
    all                    every phase
  --sanitize=address adds asan to any scope with modules in it.""")
    print("\n  compile suites (--only NAME matches any part of the file name):")
    for name, _env in _COMPILE_SUITES:
        print(f"    {name}")
    for key in ("yeet", "tools", "cpp", "tsan", "functional", "demos"):
        try:
            names = _gate_filter_choices(key)
        except Exception:  # noqa: BLE001
            names = []
        print(f"\n  {key} ({'--only ' + key + ':NAME' if key != 'tools' else '--only tools:NAME'}, or NAME alone):")
        print("    " + (", ".join(names) if names else "(none on this machine)"))
    print("""
  transpiler:NAME is passed to run_all_tests.py as a name filter (--only transpiler:codegen).

  Examples:
    test Serial                     Serial's C++, TSan and Yeet tests, against the active SDK
    test Serial --only cpp          only its C++ tests
    test compiler --only fuzz       one compile suite
    test all --from yeet            everything, starting at the Yeet-level phase
    build all                       compile every module and the tools; no tests

  build and test write only to the scratch area (~/.config/yeet/gate-*); install takes the
  last successful build to the active SDK.""")


def _run_build_step(step: str, scope: _Scope, ctx: dict) -> bool:
    """One build step of a run. Sets ctx["sdk"] (the SDK the test phases link) and
    ctx["tools_dir"] when it builds them. True on success."""
    platform_dir = ctx["platform_dir"]
    sanitize = ctx["sanitize"]
    if step == "sdk":
        scratch = _gate_sdk_dir(sanitize, ctx.get("release"))
        before = _sdk_identity(scratch)
        sdk = _prepare_gate_sdk(platform_dir, scratch_dir=scratch)
        if sdk is None:
            return False
        _lay_out_as_installed(sdk, platform_dir, version=ctx.get("release") or _read_sdk_version() or "dev",
                              rebuilt=_sdk_identity(sdk) != before)
        ctx["sdk"] = sdk
        return True
    if step == "module-sdk":
        scratch = _module_sdk_dir(sanitize)
        os.makedirs(scratch, exist_ok=True)
        if not _prepare_module_sdk(platform_dir, scope.modules, ctx["active"], scratch):
            return False
        ctx["sdk"] = scratch
        return True
    if step == "tools":
        sdk = ctx.get("sdk") or ctx["active"]
        out = _gate_tools_dir(sanitize, ctx.get("release"))
        ok = _build_tools(scope.tools or _TOOL_NAMES, sdk, out, sanitize=sanitize, active=ctx["active"],
                          mode="release" if ctx.get("release") else "debug", stamp=ctx.get("release"))
        ctx["tools_dir"] = out
        ctx["tools_sdk"] = sdk
        ctx["tool_names"] = scope.tools or _TOOL_NAMES
        return ok
    raise ValueError(step)


# The suites that hold a native front-end to its Python twin. The transpiler phase runs them with
# whatever front-end is current (often none: Python only); the tools phase runs them again with
# the front-ends it just built, so a front-end is never installed without them.
_FRONTEND_SUITES = ("test_ownership_diff", "test_lexer_ascii", "test_parse_messages_c2", "test_arc_cycles")


def _run_frontend_checks(tools_dir: str, names) -> bool:
    """The tools phase's second half: the front-end suites, and the native parser over the
    parser's golden fixtures, with the front-ends this run built (YEET_*_BIN)."""
    fb = _frontend_bins()
    env = {}
    for name in names:
        if name in fb.FRONTENDS:
            _sub, binary, var = fb.FRONTENDS[name]
            env[var] = os.path.join(tools_dir, binary)
    if not env:
        return True
    print(dim(f"\n  Front-end checks with the fresh build ({', '.join(sorted(env))}): "
              f"{', '.join(_FRONTEND_SUITES)}"), file=sys.stderr)
    prev = _apply_env(env)
    try:
        ok = _run_python_tests(list(_FRONTEND_SUITES))
        if ok and "YEET_PARSER_BIN" in env:
            runner = os.path.join(_HERE, "tests", "parser", "run_native_parser_tests.py")
            print(dim("  The native parser over the golden fixtures (run_native_parser_tests.py)…"), file=sys.stderr)
            r = subprocess.run([sys.executable, runner], cwd=os.path.dirname(runner), capture_output=True, text=True)
            last = [l for l in r.stdout.splitlines() if l.startswith("RESULT")]
            print(("  " + green("✓ ") if r.returncode == 0 else "  " + red("✗ ")) + (last[-1] if last else "no result"),
                  file=sys.stderr)
            if r.returncode != 0:
                print(dim("\n".join(l for l in r.stdout.splitlines() if l.startswith(("FAIL", "FAILING")))[:3000]),
                      file=sys.stderr)
            ok = r.returncode == 0
    finally:
        _apply_env(prev)
    return ok


def _phase_runners(ctx: dict) -> dict:
    def tools(_f):
        ok = _run_tool_tests(_f)
        if ok and ctx.get("tools_dir"):
            names = [n for n in (ctx.get("tool_names") or _TOOL_NAMES)
                     if _f is None or n in _f]
            ok = _run_frontend_checks(ctx["tools_dir"], names)
        return ok

    def sdk_app(_f):
        ok = _run_sdk_app_tests()
        print(file=sys.stderr)
        return _run_mysql_live_tests() and ok
    return {
        "transpiler": lambda _f: _run_python_tests(_f),
        "cpp":        lambda _f: _run_module_cpp_tests(ctx.get("sdk"), only=_f),
        "tsan":       lambda _f: _run_tsan_phase(ctx.get("sdk"), only=_f),
        "asan":       lambda _f: _run_asan_phase(ctx.get("sdk"), only=_f),
        "compile":    lambda _f: _run_codegen_compile_tests(_f),
        "functional": lambda _f: _run_functional_tests(_f),
        "yeet":       lambda _f: _run_yeet_tests(_f),
        "tools":      tools,
        "demos":      lambda _f: _run_demo_tests(_f),
        "sdk-app":    sdk_app,
        "contract":   lambda _f: _run_contract_gate(ctx.get("sdk")),
    }


def _rerun_hint(scope: _Scope, key: str, filt) -> str:
    words = " ".join(scope.words)
    base = "yeet-platform test" + (f" {words}" if words else "")
    if filt:
        parts = sorted(os.path.splitext(x)[0] if x.endswith(".py") else x for x in filt)
        only = ",".join(f"{key}:{p}" for p in parts)
    else:
        only = key
    return f"  Rerun it: {base} --only {only}    Resume from it: {base} --from {key}"


# A release refuses these rather than ignore them: each changes what a run tests or how
# (yeet-platform commands spec, Release).
_RELEASE_REFUSED_ENV = ("YEET_NO_SDK", "YEET_SDK_OVERRIDE", "YEET_GATE_NO_PREBUILT", "YEET_GATE_PROFILE",
                        "YEET_DOT_QUERY_REPORT", "YEET_LEXER_BIN", "YEET_PARSER_BIN", "YEET_OWNERSHIP_BIN",
                        "YEET_NO_PERTURB")


def _bumped_version(component: str) -> str:
    """The tree's platform version with `component` bumped and the lower ones cleared
    (what _apply_bump will write), without writing it."""
    v = _parse_version(_read_sdk_version() or "")
    if v is None or len(v) != 3:
        raise ValueError(f"platform version '{_read_sdk_version()}' is not X.Y.Z")
    major, minor, patch = v
    if component == "major":
        return f"{major + 1}.0.0"
    if component == "minor":
        return f"{major}.{minor + 1}.0"
    return f"{major}.{minor}.{patch + 1}"


def _regenerate_docs_module_table(platform_dir) -> None:
    """Rewrite the generated module table in docs/README.md from the modules'
    manifests — the same data `yeet-platform list --markdown` writes — so a full
    `test all` (and `release`) keeps the table current by itself when a module is
    added, changed or removed. The module list and each module's exports come from
    the manifests via platform_dirs.present_roots (the one module list, §3.10);
    Yeet.Core (the prelude) is left out, as the hand-kept table was. Writes only
    when the table actually changed, so a current tree is left untouched; a missing
    README or missing markers is a note, not a failure (the rest of the gate runs)."""
    import glob as _glob
    import json as _json
    try:
        from transpiler import platform_dirs as _pd
    except ImportError:
        import platform_dirs as _pd

    repo = os.path.dirname(platform_dir)
    readme = os.path.join(repo, "docs", "README.md")
    rel = os.path.relpath(readme, repo)
    begin = ("<!-- BEGIN GENERATED MODULE TABLE — `yeet-platform list --markdown` "
             "writes this from the installed manifests; do not edit by hand -->")
    end = "<!-- END GENERATED MODULE TABLE -->"

    rows = ["| Module | Types |", "|--------|-------|"]
    for root in _pd.present_roots(platform_dir):
        ns = os.path.basename(root)
        if ns == "Yeet.Core":
            continue
        mans = sorted(_glob.glob(os.path.join(root, "extern", "manifests", "*.manifest.json")))
        exports = []
        if mans:
            try:
                exports = _json.load(open(mans[0], encoding="utf-8")).get("exports", []) or []
            except (OSError, ValueError):
                exports = []
        rows.append(f"| `{ns}` | {', '.join(sorted(exports))} |")
    table = "\n".join(rows)

    try:
        text = open(readme, encoding="utf-8").read()
    except OSError:
        print(yellow(f"  ⚠ module table not regenerated: {rel} not found"), file=sys.stderr)
        _GATE_NOTES.append(f"module table not regenerated: {rel} not found")
        return
    bi, ei = text.find(begin), text.find(end)
    if bi < 0 or ei < 0 or ei < bi:
        print(yellow(f"  ⚠ module table not regenerated: no GENERATED MODULE TABLE markers in {rel}"),
              file=sys.stderr)
        _GATE_NOTES.append(f"module table not regenerated: markers missing in {rel}")
        return
    new = text[:bi] + begin + "\n" + table + "\n" + end + text[ei + len(end):]
    if new != text:
        with open(readme, "w", encoding="utf-8") as f:
            f.write(new)
        print(green(f"  ✓ Regenerated the module table in {rel}"), file=sys.stderr)
    else:
        print(dim(f"  ✓ Module table in {rel} is current"), file=sys.stderr)


def _run(args, *, testing: bool, release: str = None):
    """`build [scope]` and `test [scope]`: build
    the scope into the scratch area and, for test, run its phases one at a time, each
    stopping the run if it fails. Neither writes the active SDK; neither writes the tree,
    with one deliberate exception — a full run (`test all`, and `release`) regenerates the
    generated module table in docs/README.md from the manifests, so the docs track the
    module set automatically (written only when it changed).
    release=major|minor|patch is `release`: everything, from empty folders, in release mode,
    every phase (asan included); then, only if all of it passed, install and the bump."""
    if testing and getattr(args, "list", False):
        _print_gate_phases()
        return
    new_version = None
    if release:
        bad = [k for k in _RELEASE_REFUSED_ENV if os.environ.get(k)] + \
              [k for k in os.environ if k.startswith("YEET_") and k.endswith("_BIN") and k not in _RELEASE_REFUSED_ENV]
        if bad:
            _gate_usage_error(f"release refuses a diagnostic or test switch in the environment: {', '.join(sorted(bad))}",
                              "  unset it and run release again")
        for k in ("YEET_ASAN", "YEET_TSAN"):
            os.environ.pop(k, None)
        new_version = _bumped_version(release)
        args = types.SimpleNamespace(scope=["all"], sanitize=None, from_phase=None, only=None,
                                     sdk_dir=getattr(args, "sdk_dir", None))
    try:
        from transpiler.codegen_runtime import PLATFORM_DIR
        from transpiler import platform_dirs
    except ImportError:
        from codegen_runtime import PLATFORM_DIR
        import platform_dirs
    sanitize = getattr(args, "sanitize", None)
    scope = _resolve_scope(getattr(args, "scope", None), PLATFORM_DIR)
    if sanitize and not scope.has_modules:
        _gate_usage_error(f"--sanitize={sanitize} needs a scope with modules in it (none, <Module>, all)")
    steps = _plan_run(scope, testing=testing, sanitize=sanitize, release=bool(release),
                      from_phase=getattr(args, "from_phase", None), only=getattr(args, "only", None))
    partial = bool(getattr(args, "from_phase", None) or getattr(args, "only", None))
    active = os.path.abspath(args.sdk_dir) if getattr(args, "sdk_dir", None) else _configured_sdk_dir()
    ctx = {"platform_dir": PLATFORM_DIR, "sanitize": sanitize, "active": active, "release": new_version}
    if release:
        import shutil
        for d in (_gate_sdk_dir(release=True), _gate_tools_dir(release=True)):
            shutil.rmtree(d, ignore_errors=True)       # a release builds from empty folders

    _GATE_TIMES.clear()
    _GATE_NOTES.clear()
    _gate_prof("TOTAL", "start")
    verb = f"Releasing {new_version}:" if release else ("Testing" if testing else "Building")
    print(green(f"\n  {verb} {scope.label()}" + (f"  (--sanitize={sanitize})" if sanitize else "")
                + f"  → the scratch area ({_yeet_config_dir()}/gate-*)"), file=sys.stderr)

    # ── 1. Pre-flight: the tree is valid before anything is built ───────────────
    _drop_result_record()                 # nothing is installable until this build succeeds
    problems = _check_platform_modules(PLATFORM_DIR)
    if problems:
        print(red("\n  The platform tree is not valid (platform modules design v0.1 §3.2, §3.3):"), file=sys.stderr)
        for p in problems:
            print(red(f"    ✗ {p}"), file=sys.stderr)
        print(dim("  Fix the modules above and rerun.\n"), file=sys.stderr)
        sys.exit(1)
    msel = platform_dirs.selection(PLATFORM_DIR)
    n_sel, n_all = len(msel["selected"]), len(msel["present"])
    if msel["excluded"] and scope.kind != "module":
        src = os.path.relpath(msel["source"], os.path.dirname(PLATFORM_DIR))
        print(yellow(f"  {n_sel} of {n_all} modules selected. Excluded: {', '.join(msel['excluded'])} ({src})"),
              file=sys.stderr)
        _GATE_NOTES.append(f"Built {n_sel} of {n_all} modules. Excluded: {', '.join(msel['excluded'])} "
                           f"({src}); programs that import them were left out")
    if scope.kind in ("module", "tools") and not _sdk_has_libs(active):
        print(red(f"\n  A {scope.kind} scope builds against the active SDK, and there is none at {active}."),
              file=sys.stderr)
        print(dim("  Build and test every module first (`yeet-platform test`), then `yeet-platform install`.\n"),
              file=sys.stderr)
        sys.exit(1)
    print(green("  ✓ Pre-flight: the platform tree is valid"), file=sys.stderr)

    # A full run keeps the generated docs in step with the tree, the way a build keeps
    # the manifests honest: regenerate docs/README.md's module table from the manifests
    # (scope "all" covers release, which runs as scope "all"). Written only on a change.
    if scope.kind == "all":
        _regenerate_docs_module_table(PLATFORM_DIR)

    prev_env = _apply_env({_SAN_ENV["address"]: None, _SAN_ENV["thread"]: None,
                           **({_SAN_ENV[sanitize]: "1"} if sanitize else {})})
    phases_run, failed = [], None
    record = None
    phase_env_prev = None
    last_build = max((i for i, s in enumerate(steps) if s[0] == "build"), default=-1)
    try:
        for i, step in enumerate(steps):
            if step[0] == "build":
                label = {"sdk": "Scratch SDK", "module-sdk": "Module build", "tools": "Tools"}[step[1]]
                print(file=sys.stderr)
                _gate_prof(label, "start")
                ok = _run_build_step(step[1], scope, ctx)
                _gate_prof(label, "end")
                if not ok:
                    print(red(f"\n  Build failed — {label}. Nothing is installable until a build succeeds.\n"),
                          file=sys.stderr)
                    sys.exit(1)
                if i == last_build:
                    record = {
                        "scope": scope.as_dict(), "tree": _tree_fingerprint(),
                        "mode": "release" if release else "debug",
                        "sanitize": sanitize, "sdk": ctx.get("sdk"),
                        "active": ({"dir": active, "version": _sdk_version_of(active),
                                    "identity": _hash_text(_sdk_identity(active))}
                                   if scope.kind in ("module", "tools") else None),
                        "tools": ({"dir": ctx["tools_dir"], "names": scope.tools or _TOOL_NAMES}
                                  if ctx.get("tools_dir") else None),
                        "platform_version": new_version or _read_sdk_version(),
                        "built": time.strftime("%Y-%m-%dT%H:%M:%S"),
                        "tested": "running" if testing else "untested", "phases": [],
                    }
                    _write_result_record(record)
                continue
            _, key, filt = step
            label = next(p[1] for p in _GATE_PHASES if p[0] == key)
            if filt is not None and not filt:
                print(dim(f"\n  {label}: nothing in this scope has these tests — skipped"), file=sys.stderr)
                continue
            # What the phase links: the SDK this run built (the scratch SDK, or a module
            # scope's), the active SDK for a tools scope, or — before the scratch SDK is
            # built (transpiler), or under YEET_GATE_NO_PREBUILT=1 — the sources compiled
            # in. sdk-app and contract always test the scratch SDK laid out as installed.
            sdk = ctx.get("sdk") or (active if scope.kind == "tools" else None)
            if os.environ.get("YEET_GATE_NO_PREBUILT") == "1":
                sdk = None
            want = dict(_gate_sdk_env(sdk))
            if key in ("sdk-app", "contract"):
                want.update({"YEET_SDK_OVERRIDE": ctx.get("sdk") or active, "YEET_NO_SDK": None})
            saved = _apply_env(want)
            if phase_env_prev is None:
                phase_env_prev = saved
            print(file=sys.stderr)
            if filt is not None:
                print(dim(f"  {label}: only {', '.join(sorted(filt))}"), file=sys.stderr)
            _gate_prof(label, "start")
            ok = _phase_runners(ctx)[key](filt)
            _gate_prof(label, "end")
            phases_run.append(key)
            if record is not None:
                record["phases"] = list(phases_run)
                if not ok:
                    record["tested"] = "tests failed"
                    record["failed"] = key
                _write_result_record(record)
            if not ok:
                failed = key
                if _gate_profiling():
                    print(yellow(f"  [profile] {label} failed — continuing for timing only"), file=sys.stderr)
                    continue
                if record is not None:
                    print(red(f"\n  {label} failed. The build is in the scratch area; `install` would mark it "
                              f"'tests failed'."), file=sys.stderr)
                else:
                    print(red(f"\n  {label} failed, before the build finished (the tools come later), so "
                              f"nothing is installable."), file=sys.stderr)
                print(dim(_rerun_hint(scope, key, filt) + "\n"), file=sys.stderr)
                sys.exit(1)
    finally:
        if record is not None and record.get("tested") == "running" and sys.exc_info()[0] is not None:
            record["tested"] = "interrupted"
            _write_result_record(record)
        if phase_env_prev is not None:
            _apply_env(phase_env_prev)
        _apply_env(prev_env)

    if record is not None and testing:
        record["tested"] = "tests failed" if failed else ("partial" if partial else "passed")
        _write_result_record(record)
    _gate_prof("TOTAL", "end")
    _print_gate_timing()
    _print_gate_notes()
    if failed:
        sys.exit(1)
    if release:
        _finish_release(record, active, release, new_version)
        return
    state = (record or {}).get("tested", "untested")
    print(green(f"\n  ✓ {scope.label()}: built" + (f", tests {state}" if testing else ", untested")),
          file=sys.stderr)
    where = [ctx[k] for k in ("sdk", "tools_dir") if ctx.get(k)]
    if where:
        print(dim(f"    In the scratch area: {', '.join(where)}"), file=sys.stderr)
    print(dim("    Nothing you use changed. `yeet-platform install` takes this build to the active SDK."),
          file=sys.stderr)
    print()


def _finish_release(record, active: str, component: str, version: str) -> None:
    """Everything passed: install the release as X.Y.Z, then bump the tree's version files."""
    installed = _install_record(record, active, version=version)
    record["installed_as"] = installed
    _write_result_record(record)
    _save_sdk_path(active)
    _prune_snapshots(active)
    old, new = _apply_bump(component)
    if new != version:
        print(yellow(f"  ⚠ The tree's version became {new}, not {version}: platform/version.txt changed "
                     f"during the release"), file=sys.stderr)
    print(green(f"\n  ✓ Released {version}: every phase passed, installed → {active}"), file=sys.stderr)
    print(dim(f"    platform/version.txt and cli/assets/version.txt: {old} → {new}"), file=sys.stderr)
    print()


def cmd_release(args):
    """`yeet-platform release major|minor|patch`."""
    _run(args, testing=True, release=args.component)


def cmd_build(args):
    """`yeet-platform build [scope] [--sanitize=address|thread]`: compile the scope into the
    scratch area; no tests."""
    _run(args, testing=False)


def cmd_test(args):
    """`yeet-platform test [scope] [--sanitize=…] [--from P] [--only SUITE] [--list]`: build the
    scope into the scratch area, then run its test phases in order."""
    _run(args, testing=True)


def cmd_version(args):
    """The tree's platform version, and the active SDK's, read live (yeet-platform commands
    spec, Versions). The yeet-platform binary prints its own version first."""
    active = _configured_sdk_dir()
    sdk = _sdk_version_of(active)
    print(f"platform v{_read_sdk_version() or 'unknown'} (the tree)   ·   "
          + (f"sdk v{sdk}" if sdk else "sdk: not installed"))


# ── install, history, rollback ─────
# The active SDK path (~/.config/yeet/sdk, or the configured sdk_dir) is a symbolic link to
# one of the versions kept beside it, in <sdk>.versions/<version>/. install builds the new
# version there, in a staging folder, then points the link at it in one step (a rename of a
# new link over the old one), so a failed or interrupted install leaves the active SDK as it
# was. The versions the link no longer points at are the snapshots: up to 10, oldest dropped.
# A file a version shares with the one before it is a hard link to the same file, and nothing
# writes an installed file in place — every change is a new file — so a snapshot costs about
# what changed.

_SNAPSHOT_LIMIT = 10
_INSTALL_INFO = "install.json"


def _versions_dir(active: str) -> str:
    return active.rstrip(os.sep) + ".versions"


def _version_dirs(active: str) -> list:
    """[(version, path, info)] for every kept version, oldest install first."""
    import json as _json
    root = _versions_dir(active)
    out = []
    if not os.path.isdir(root):
        return out
    for name in os.listdir(root):
        path = os.path.join(root, name)
        if not os.path.isdir(path) or name.startswith("."):
            continue
        try:
            with open(os.path.join(path, _INSTALL_INFO)) as f:
                info = _json.load(f)
        except (OSError, ValueError):
            info = {}
        out.append((name, path, info))
    out.sort(key=lambda v: (v[2].get("installed_at") or 0, v[2].get("installed") or "",
                            _parse_version(v[0].split("~")[0]) or ()))
    return out


def _active_version_dir(active: str):
    """The version directory the active SDK link points at, or None (no active SDK, or one
    installed before versions were kept: a plain directory)."""
    if os.path.islink(active):
        target = os.path.realpath(active)
        return target if os.path.isdir(target) else None
    return None


def _parse_version(v: str):
    parts = (v or "").split(".")
    if len(parts) in (3, 4) and all(p.isdigit() for p in parts):
        return tuple(int(p) for p in parts)
    return None


def _next_install_version(active: str, platform_version: str) -> str:
    """X.Y.Z.N for a new install: the tree's platform version, and an N one more than any
    version of it the active SDK or a snapshot carries, so no two different SDKs share a
    version (a version is also a snapshot's name)."""
    base = _parse_version(platform_version)
    if base is None or len(base) != 3:
        raise ValueError(f"platform version '{platform_version}' is not X.Y.Z")
    seen = [name for name, _p, _i in _version_dirs(active)]
    current = _sdk_version_of(active)
    if current:
        seen.append(current)
    n = 0
    for v in seen:
        p = _parse_version(v)
        if p and p[:3] == base:
            n = max(n, p[3] if len(p) == 4 else 0)
    return f"{platform_version}.{n + 1}"


def _same_file_content(a: str, b: str) -> bool:
    import filecmp
    try:
        return os.path.getsize(a) == os.path.getsize(b) and filecmp.cmp(a, b, shallow=False)
    except OSError:
        return False


def _stage_tree(src_root: str, dst_root: str, prev_root, *, skip=lambda rel: False) -> int:
    """Put every file under src_root into dst_root: a hard link to prev_root's file at the
    same place when it has the same content (the previous version's — never src_root's, which
    a later build rewrites in place), else a fresh copy. Returns the files copied."""
    import shutil
    copied = 0
    for dirpath, dirnames, filenames in os.walk(src_root):
        rel_dir = os.path.relpath(dirpath, src_root)
        dirnames[:] = [d for d in dirnames if not skip(os.path.normpath(os.path.join(rel_dir, d)))]
        os.makedirs(os.path.join(dst_root, rel_dir), exist_ok=True)
        for name in filenames:
            rel = os.path.normpath(os.path.join(rel_dir, name))
            if skip(rel):
                continue
            src, dst = os.path.join(src_root, rel), os.path.join(dst_root, rel)
            if os.path.lexists(dst):
                os.remove(dst)
            prev = os.path.join(prev_root, rel) if prev_root else None
            if prev and os.path.isfile(prev) and _same_file_content(src, prev):
                try:
                    os.link(prev, dst)
                    continue
                except OSError:
                    pass
            shutil.copy2(src, dst)
            copied += 1
    return copied


def _point_active_at(active: str, version_dir: str) -> None:
    """Make the active SDK link point at version_dir, in one step: a new link beside it,
    renamed over the old one."""
    rel = os.path.relpath(version_dir, os.path.dirname(active.rstrip(os.sep)))
    tmp = active.rstrip(os.sep) + ".swap"
    if os.path.lexists(tmp):
        os.remove(tmp)
    os.symlink(rel, tmp)
    os.replace(tmp, active.rstrip(os.sep))


def _adopt_plain_sdk(active: str) -> None:
    """An active SDK installed before versions were kept is a plain directory: move it into
    <sdk>.versions under its own version (so it becomes the first snapshot) and link to it.
    The one step here that is not atomic, done once."""
    import json as _json
    if not os.path.isdir(active) or os.path.islink(active):
        return
    version = _sdk_version_of(active) or "unversioned"
    root = _versions_dir(active)
    os.makedirs(root, exist_ok=True)
    name, k = version, 1
    while os.path.exists(os.path.join(root, name)):
        k += 1
        name = f"{version}~{k}"
    target = os.path.join(root, name)
    os.rename(active, target)
    with open(os.path.join(target, _INSTALL_INFO), "w") as f:
        _json.dump({"version": version, "installed": time.strftime("%Y-%m-%dT%H:%M:%S", time.localtime(
            os.path.getmtime(target))), "installed_at": os.path.getmtime(target),
            "scope": "(installed before versions were kept)", "tested": "unknown"}, f)
    _point_active_at(active, target)
    print(dim(f"  The active SDK is kept as a version now: {target}"), file=sys.stderr)


def _prune_snapshots(active: str, keep: int = _SNAPSHOT_LIMIT) -> list:
    """Drop the oldest snapshots beyond `keep` (never the active version). Returns their names."""
    import shutil
    current = _active_version_dir(active)
    snaps = [v for v in _version_dirs(active) if os.path.realpath(v[1]) != current]
    dropped = []
    for name, path, _info in snaps[:max(0, len(snaps) - keep)]:
        shutil.rmtree(path, ignore_errors=True)
        dropped.append(name)
    return dropped


def _install_refusal(record, active: str):
    """Why the last build can't be installed, or None."""
    if record is None:
        return ("there is no successful build in the scratch area",
                "`yeet-platform build [scope]` or `test [scope]` makes one")
    if record.get("installed_as"):
        return (f"the last build is already installed, as {record['installed_as']}",
                "build again to install something new; `yeet-platform rollback` goes back")
    if record.get("sanitize"):
        return (f"the last build is sanitized (--sanitize={record['sanitize']}): it stays in the scratch area",
                "build without --sanitize to install")
    if record.get("tree") != _tree_fingerprint():
        return ("the tree changed since that build", "build it again")
    kind = record["scope"]["kind"]
    if kind == "compiler":
        return ("a compiler build has nothing to install: the compiler runs from the tree", None)
    if kind in ("module", "tools"):
        want = record.get("active") or {}
        if os.path.realpath(want.get("dir") or "") != os.path.realpath(active) or \
                want.get("identity") != _hash_text(_sdk_identity(active)):
            return (f"that {kind} build was made against another SDK "
                    f"({want.get('version') or '?'} at {want.get('dir')}), not the active one "
                    f"({_sdk_version_of(active) or 'none'} at {active})",
                    "build it again against the active SDK")
    for key in ("sdk",):
        if kind != "tools" and not _sdk_has_libs(record.get(key) or ""):
            return ("the scratch build is gone (its folder was removed or rebuilt since)", "build again")
    tools = record.get("tools")
    if tools:
        for name in tools.get("names") or []:
            path = os.path.join(tools["dir"], _tool_output_name(name))
            if not os.access(path, os.X_OK):
                return (f"the scratch build's {name} is gone", "build again")
    return None


def _tool_output_name(name: str) -> str:
    for n, _subdir, _target, outfile in _NATIVE_TOOL_PRODUCTS:
        if n == name:
            return outfile
    for n, _target, outfile in _CLI_PRODUCTS:
        if n == name:
            return outfile
    raise KeyError(name)


def _install_label(record) -> str:
    return {"passed": "tests passed", "untested": "untested", "tests failed": "tests failed",
            "partial": "partly tested", "interrupted": "tests interrupted",
            "running": "tests interrupted"}.get(record.get("tested"), record.get("tested") or "untested")


def _stamp_version(version_dir: str, version: str) -> None:
    """The version stamp and module record of a new version: new files, never written in
    place (they may be links shared with the version before)."""
    import json as _json
    path = os.path.join(version_dir, "version.txt")
    if os.path.lexists(path):
        os.remove(path)
    with open(path, "w") as f:
        f.write(version)
    mpath = os.path.join(version_dir, "modules.json")
    try:
        with open(mpath) as f:
            data = _json.load(f)
    except (OSError, ValueError):
        data = None
    if isinstance(data, dict):
        data["version"] = version
        os.remove(mpath)
        with open(mpath, "w") as f:
            _json.dump(data, f, indent=2)
            f.write("\n")


def _install_record(record, active: str, *, version: str = None) -> str:
    """Promote the build `record` describes to the active SDK. Returns the new version."""
    import json as _json
    import shutil
    _adopt_plain_sdk(active)
    prev = _active_version_dir(active)
    platform_version = record.get("platform_version") or _read_sdk_version() or "0.0.0"
    version = version or _next_install_version(active, platform_version)
    root = _versions_dir(active)
    os.makedirs(root, exist_ok=True)
    staging = os.path.join(root, f".staging-{version}")
    shutil.rmtree(staging, ignore_errors=True)
    os.makedirs(staging)
    kind = record["scope"]["kind"]
    no_build_bits = lambda rel: rel.split(os.sep)[0] in ("build", "bin") or rel in ("sources.hash",) \
        or rel.endswith(".gch")
    try:
        if kind in ("modules", "all"):
            _stage_tree(record["sdk"], staging, prev, skip=no_build_bits)
        elif kind == "module":
            # the active SDK with the module's files from the module build (its CMakeLists names
            # only the module: the active one's stays)
            _stage_tree(prev, staging, prev, skip=lambda rel: rel.split(os.sep)[0] == "build"
                        or rel == _INSTALL_INFO or rel.endswith(".gch"))
            _stage_tree(record["sdk"], staging, prev,
                        skip=lambda rel: no_build_bits(rel) or rel in ("CMakeLists.txt", "version.txt",
                                                                       "modules.json"))
        elif kind == "tools":
            _stage_tree(prev, staging, prev, skip=lambda rel: rel.split(os.sep)[0] == "build"
                        or rel == _INSTALL_INFO or rel.endswith(".gch"))
        # the tools: the build's when it built them, else the active SDK's
        tools = record.get("tools")
        if tools:
            os.makedirs(os.path.join(staging, "bin"), exist_ok=True)
            files = []
            for name in tools.get("names") or []:
                out = _tool_output_name(name)
                files.append(out)
                if os.path.exists(os.path.join(tools["dir"], out + ".source")):
                    files.append(out + ".source")     # what frontend_bins checks before using it
            for out in files:
                src = os.path.join(tools["dir"], out)
                dst = os.path.join(staging, "bin", out)
                pb = os.path.join(prev, "bin", out) if prev else None
                if os.path.lexists(dst):
                    os.remove(dst)
                if pb and os.path.isfile(pb) and _same_file_content(src, pb):
                    os.link(pb, dst)
                else:
                    shutil.copy2(src, dst)
            # the CLIs' version counters: the active SDK's, with this build's on top
            merged = {}
            for vp in ([os.path.join(prev, "bin", "versions.json")] if prev else []) + \
                    [os.path.join(tools["dir"], "versions.json")]:
                try:
                    with open(vp) as f:
                        merged.update({k: v for k, v in (_json.load(f) or {}).items()
                                       if vp.startswith(prev or "\0") or k in (tools.get("names") or [])})
                except (OSError, ValueError, AttributeError):
                    pass
            vdst = os.path.join(staging, "bin", "versions.json")
            if os.path.lexists(vdst):
                os.remove(vdst)
            if merged:
                with open(vdst, "w") as f:
                    _json.dump(merged, f, indent=2, sort_keys=True)
        if prev and os.path.isdir(os.path.join(prev, "bin")) and kind != "tools":
            for name in os.listdir(os.path.join(prev, "bin")):
                dst = os.path.join(staging, "bin", name)
                if not os.path.lexists(dst):
                    os.makedirs(os.path.dirname(dst), exist_ok=True)
                    os.link(os.path.join(prev, "bin", name), dst)
        # Core's precompiled header: the previous version's when Core's header is unchanged
        hdr = os.path.join("include", "yeet", "yeet_core.h")
        if prev and _same_file_content(os.path.join(staging, hdr), os.path.join(prev, hdr)) \
                and os.path.isfile(os.path.join(prev, hdr + ".gch")):
            os.link(os.path.join(prev, hdr + ".gch"), os.path.join(staging, hdr + ".gch"))
        _stamp_version(staging, version)
        with open(os.path.join(staging, _INSTALL_INFO), "w") as f:
            _json.dump({"version": version, "installed": time.strftime("%Y-%m-%dT%H:%M:%S"),
                        "installed_at": time.time(),
                        "scope": " ".join(record["scope"].get("words") or []) or "(every selected module)",
                        "tested": record.get("tested"), "built": record.get("built"),
                        "previous": os.path.basename(prev) if prev else None}, f, indent=2)
        final = os.path.join(root, version)
        os.rename(staging, final)
    except BaseException:
        shutil.rmtree(staging, ignore_errors=True)
        raise
    _point_active_at(active, final)
    if not os.path.exists(os.path.join(final, hdr + ".gch")):
        _build_core_pch(active)            # built through the active path, as apps include it
    return version


def cmd_install(args):
    """`yeet-platform install`: promote the last successful build in the scratch area to the
    active SDK, keeping the one it replaces as a snapshot."""
    active = os.path.abspath(args.sdk_dir) if getattr(args, "sdk_dir", None) else _configured_sdk_dir()
    record = _read_result_record()
    why = _install_refusal(record, active)
    if why:
        print(red(f"\n  Nothing installed: {why[0]}."), file=sys.stderr)
        if why[1]:
            print(dim(f"  {why[1][0].upper() + why[1][1:]}.\n"), file=sys.stderr)
        sys.exit(1 if record is None or record["scope"]["kind"] != "compiler" else 0)
    before = _sdk_version_of(active)
    version = _install_record(record, active)
    record["installed_as"] = version
    _write_result_record(record)
    _save_sdk_path(active)
    dropped = _prune_snapshots(active)
    label = _install_label(record)
    colour = green if record.get("tested") == "passed" else yellow
    print(colour(f"\n  ✓ Installed {version} ({label}) → {active}"), file=sys.stderr)
    print(dim(f"    from: {' '.join(record['scope'].get('words') or []) or '(every selected module)'}, "
              f"built {record.get('built')}"), file=sys.stderr)
    if before:
        print(dim(f"    The SDK it replaced is kept as {before}: `yeet-platform rollback` goes back to it."),
              file=sys.stderr)
    if dropped:
        print(dim(f"    Dropped the oldest snapshot(s): {', '.join(dropped)} (at most {_SNAPSHOT_LIMIT} kept)."),
              file=sys.stderr)
    print()


def cmd_history(args):
    """`yeet-platform history`: the active SDK's version, then the snapshots, newest first."""
    active = os.path.abspath(args.sdk_dir) if getattr(args, "sdk_dir", None) else _configured_sdk_dir()
    current = _active_version_dir(active)
    versions = list(reversed(_version_dirs(active)))
    if not versions:
        v = _sdk_version_of(active)
        print(f"  active   {v or '(no SDK installed)'}  {active}")
        print(dim("  no snapshots (an install keeps the SDK it replaces)"))
        return
    for name, path, info in versions:
        mark = "active  " if os.path.realpath(path) == current else "        "
        when = (info.get("installed") or "").replace("T", " ")[:16]
        print(f"  {mark} {name:<18} {when:<16}  {info.get('scope') or '':<24} "
              f"{_install_label(info) if info.get('tested') else ''}")
    if current is None:
        print(dim(f"  (the active SDK at {active} is not one of these)"))


def cmd_rollback(args):
    """`yeet-platform rollback [VERSION]`: make the newest snapshot (or the named one) the
    active SDK. The SDK it replaces stays, as a snapshot."""
    active = os.path.abspath(args.sdk_dir) if getattr(args, "sdk_dir", None) else _configured_sdk_dir()
    _adopt_plain_sdk(active)
    current = _active_version_dir(active)
    snaps = [v for v in _version_dirs(active) if os.path.realpath(v[1]) != current]
    if getattr(args, "version", None):
        pick = [v for v in snaps if v[0] == args.version]
        if not pick:
            print(red(f"\n  No snapshot named {args.version}."), file=sys.stderr)
            print(dim(f"  snapshots: {', '.join(v[0] for v in reversed(snaps)) or '(none)'}\n"), file=sys.stderr)
            sys.exit(1)
        target = pick[0]
    else:
        if not snaps:
            print(red("\n  No snapshot to roll back to.\n"), file=sys.stderr)
            sys.exit(1)
        target = snaps[-1]
    before = _sdk_version_of(active)
    _point_active_at(active, target[1])
    print(green(f"\n  ✓ The active SDK is {target[0]} again → {active}"), file=sys.stderr)
    if before:
        print(dim(f"    {before} is kept as a snapshot."), file=sys.stderr)
    print()


def cmd_bench(args):
    """`yeet-platform bench …`: Scorecard, the platform profiling suite — scores this build
    on this machine against stored baselines (numbers and trends, never pass/fail; it is not
    a gate phase). Everything real lives in the bench/ package beside this file
; this is only the door."""
    try:
        from transpiler.bench import cli as _bench_cli
    except ImportError:
        from bench import cli as _bench_cli
    sys.exit(_bench_cli.main(args))


def main():
    ap = argparse.ArgumentParser(
        prog="yeet-platform",
        description="The Yeet platform driver: build the SDK, run its gate, keep its version",
        formatter_class=argparse.RawDescriptionHelpFormatter,
        epilog="""
commands:
  build [scope]   Compile the scope into the scratch area (~/.config/yeet/gate-*); no tests.
                  --sanitize=address|thread instruments it
  test [scope]    Build the scope into the scratch area, then run its test phases in order,
                  stopping at the first failure. --from P starts at P; --only SUITE runs only
                  that; --list shows what you can name; --sanitize=address adds the asan phase
                  scope: nothing (every selected module), <Module>…, compiler, tools,
                  tools:<name>, all. Neither command changes the active SDK or the tree.
  release C       major|minor|patch: a clean release-mode build of everything, every phase
                  (asan included), then install as X.Y.Z and bump the tree's version
  install         Promote the last successful build to the active SDK: atomic, keeps the SDK
                  it replaces as a snapshot (at most 10), stamps X.Y.Z.N, says how it was tested
  history         The active SDK's version, then the snapshots, newest first
  rollback [V]    Make the newest snapshot (or V) the active SDK again
  modules         Show or change which modules the platform build is made from
                  (--all, --exclude, --include, --include-all, --config FILE; writes
                  platform/modules.local.json)
  deps            The system packages this build needs: the toolchain's and the selected
                  modules' (--apt, --source, --libraries for scripts)
  bump            Bump the platform version in platform/version.txt (major|minor|patch)
  test            Run the installed modules' Yeet test projects (or the named ones) under the scratch SDK
  bench           Scorecard: score this build on this machine against stored baselines
                  (list | run | report | baseline | trend). Report-only; never a gate phase
  version         Print the platform version
""")
    sub = ap.add_subparsers(dest="command")
    _csv = lambda s: [x.strip() for x in s.split(',') if x.strip()]  # noqa: E731
    _scope_help = ("what to cover: nothing (every selected module), module paths or unique tails "
                   "(Serial, Net.HTTP; several may be given), compiler, tools, tools:<name> "
                   "(lexer, parser, ownership, yeet, yeet-platform), or all")
    for _name, _help in (("build", "Compile the scope into the scratch area; no tests"),
                         ("test", "Build the scope into the scratch area, then run its test phases")):
        _p = sub.add_parser(_name, help=_help)
        _p.add_argument("scope", nargs="*", help=_scope_help)
        _p.add_argument("--sanitize", choices=["address", "thread"], default=None,
                        help="address: ASan + UBSan, thread: TSan — the libraries and the programs the "
                             "phases build are instrumented (a scratch area of their own; install refuses "
                             "it)" + ("; address also adds the asan phase" if _name == "test" else ""))
        _p.add_argument("--sdk-dir", default=None,
                        help="the active SDK a module or tools scope builds against "
                             "(default: the configured one, else ~/.config/yeet/sdk)")
        if _name == "test":
            _p.add_argument("--from", dest="from_phase", default=None, metavar="P",
                            help="start at phase P (the build steps still run; the record says partial)")
            _p.add_argument("--only", type=_csv, default=None, metavar="SUITE[,SUITE…]",
                            help="run only these: a phase (cpp), a phase and a part (compile:fuzz), or a "
                                 "part alone (fuzz); the record says partial")
            _p.add_argument("--list", action="store_true",
                            help="list the phases, suites, modules and demos you can name, and exit")
    _p = sub.add_parser("release", help="Clean build of everything, every phase (asan included), then install "
                                        "and bump the platform version")
    _p.add_argument("component", choices=["major", "minor", "patch"], help="the version segment to bump")
    _p.add_argument("--sdk-dir", default=None, help="the active SDK (default: the configured one, else ~/.config/yeet/sdk)")
    _p = sub.add_parser("install", help="Promote the last successful build in the scratch area to the active SDK")
    _p.add_argument("--sdk-dir", default=None, help="the active SDK (default: the configured one, else ~/.config/yeet/sdk)")
    _p = sub.add_parser("history", help="The active SDK's version and the snapshots, newest first")
    _p.add_argument("--sdk-dir", default=None, help="the active SDK (default: the configured one, else ~/.config/yeet/sdk)")
    _p = sub.add_parser("rollback", help="Make the newest snapshot, or the named one, the active SDK again")
    _p.add_argument("version", nargs="?", default=None, help="the snapshot to restore (default: the newest)")
    _p.add_argument("--sdk-dir", default=None, help="the active SDK (default: the configured one, else ~/.config/yeet/sdk)")
    p_bump = sub.add_parser("bump", help="Bump the platform version in platform/version.txt (major|minor|patch)")
    p_bump.add_argument("component", nargs="?", default="patch",
                        choices=["major", "minor", "patch"],
                        help="Version component to increment (default: patch)")
    sub.add_parser("version", help="Print the platform version")
    try:
        from transpiler import module_selection as _msel
    except ImportError:
        import module_selection as _msel
    _msel.add_parsers(sub)
    try:
        from transpiler.bench import cli as _bench_cli
    except ImportError:
        from bench import cli as _bench_cli
    _bench_cli.add_parser(sub)
    args = ap.parse_args()
    if not args.command:
        ap.print_help()
        sys.exit(1)
    {"build": cmd_build, "bump": cmd_bump, "version": cmd_version, "test": cmd_test,
     "install": cmd_install, "history": cmd_history, "rollback": cmd_rollback, "release": cmd_release,
     "bench": cmd_bench, "modules": _msel.cmd_modules, "deps": _msel.cmd_deps}[args.command](args)


if __name__ == "__main__":
    try:
        main()
    except BrokenPipeError:
        # Output piped into `head` and the like: stop quietly, as other tools do.
        try:
            sys.stdout = open(os.devnull, "w")
        except OSError:
            pass
        sys.exit(0)
    except Exception as _e:
        # A module selection that cannot be used (platform_dirs.SelectionError, module
        # selection design §3.4) is the user's to fix: its message, not a traceback.
        # Matched by name: platform_dirs is imported both as a package member and
        # top-level, which makes two classes of the same name.
        if type(_e).__name__ != "SelectionError":
            raise
        print(f"\n  Error: {_e}\n", file=sys.stderr)
        sys.exit(1)
