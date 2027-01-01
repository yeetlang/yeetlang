"""modpaths.py — module paths and namespaces (imports design v0.14, M2/M4/M16).

A dotted path names one of two kinds of thing, and is the key of that thing
throughout the toolchain (the registry, bindings, the receiver pass, codegen):

  * a **native module**, declared by its manifest (`"path": "Yeet.Graphics.UI"`);
    the stdlib, a project's `extern/`, a wad's `extern/` (M16);
  * a **Yeet namespace**: a package's declared root (`yeet.json` `namespace`,
    M4) plus the folder path of a file under `src/` (or `tests/` under
    `yeet test`), as dotted segments (M2). `namespace_of` computes it.

Every segment of either is a capitalised identifier (SEGMENT): the path is also
the C++ namespace the code is emitted in (M9, native wad contract R1), so it can
never reach `std`, a C++ keyword or the generated glue's `::app`.

This file holds only the fixed paths:

    Yeet.Core           the prelude: always present, never needs an import
    Yeet.Testing        platform-injected module (D1): Testing.yeet's classes,
                        in the prelude under `yeet test` (D9)
    Yeet.Coverage       `yeet test --coverage`'s driver program, not a module

First-party packages (the Foundation boundary, §5): Yeet.Foundation, Yeet.Net,
Yeet.Database, Yeet.Graphics, Yeet.Hardware, Yeet.Media, Yeet.System. Which
packages exist is not hardcoded: it follows from the manifests' paths.

The bare author `Yeet` is reserved for the platform (M4): a wad's root is
`Author.Package` with another author, and an app never roots at bare `Yeet` (a
first-party app roots at `Yeet.CLI`, `Yeet.Lexer`, …).
"""

import os
import re

RESERVED_AUTHOR = "Yeet"
SEGMENT = re.compile(r"[A-Z][A-Za-z0-9]*\Z")
CORE = "Yeet.Core"
TESTING = "Yeet.Testing"
COVERAGE = "Yeet.Coverage"
FOUNDATION = "Yeet.Foundation"

# The root a single-file script falls back to when its file name isn't a
# capitalised identifier (M14), or would shadow a registry type.
SCRIPT_ROOT = "Main"

# Where the generated glue lives: `main()` and the test harness (M9). Never a
# namespace user code can declare or import.
GLUE = "app"


def package_of(path: str) -> str:
    """"Yeet.Graphics.UI" -> "Yeet.Graphics"."""
    return path.rsplit(".", 1)[0] if "." in path else ""


def is_compulsory(path: str) -> bool:
    """Whether a platform module is compulsory: Core and every Foundation
    module, the fixed set every SDK has (platform modules design v0.1, §3.3).
    Every other platform module is optional, and may depend only on the
    compulsory set and on modules of its own package (`package_of`); a
    compulsory module depends on compulsory modules only."""
    return path == CORE or package_of(path) == FOUNDATION


def manifest_key(manifest: dict) -> str:
    """The key of the module a manifest describes: its import path. The
    contract requires `module` to be that same path (R1, R4); a manifest
    without `path` falls back to `module`."""
    return manifest.get("path") or manifest.get("module")


def bad_segments(path: str) -> list:
    """The segments of a dotted path that aren't capitalised identifiers
    ("alice.Charts" -> ["alice"]); empty when every one is."""
    return [seg for seg in path.split(".") if not SEGMENT.match(seg)]


def is_valid(path: str) -> bool:
    return bool(path) and not bad_segments(path)


# ── namespaces (M2) ─────────────────────────────────────────────────────────

def namespace_of(file_path, src_root, root):
    """The namespace of a Yeet file: `root` plus the file's directory path
    under `src_root`, as dotted segments (M2). A file directly in `src_root`,
    or anywhere outside it (an entry file at the project root, §8), is the
    root's. The file name is never part of the namespace.

    Raises ValueError when a folder segment isn't a capitalised identifier
    (`src/backend/` is a build error, M2)."""
    if src_root:
        rel = os.path.relpath(os.path.realpath(os.path.dirname(file_path)), os.path.realpath(src_root))
        if rel != "." and not rel.startswith(".." + os.sep) and rel != "..":
            segs = rel.split(os.sep)
            bad = [s for s in segs if not SEGMENT.match(s)]
            if bad:
                raise ValueError(f"'{bad[0]}' is not a capitalised identifier, and every folder under "
                                 f"{os.path.basename(src_root)}/ is a namespace segment ([A-Z][A-Za-z0-9]*)")
            return root + "." + ".".join(segs)
    return root


def script_root(entry_path, reserved=()):
    """The root namespace of a single-file script (M14): the capitalised stem
    of its file name (`main.yeet` -> Main, `tuidemo.yeet` -> Tuidemo), or
    SCRIPT_ROOT when that isn't a capitalised identifier (`hello_world.yeet`)
    or names a registry type (`label.yeet` would wrap code that uses UI's
    Label in a namespace called Label)."""
    stem = os.path.splitext(os.path.basename(entry_path))[0]
    cand = stem[:1].upper() + stem[1:]
    if SEGMENT.match(cand) and cand not in reserved and cand != RESERVED_AUTHOR:
        return cand
    return SCRIPT_ROOT


def root_error(root, kind="app"):
    """Why a declared root is invalid (M4), or None when it is fine: every
    segment capitalised; not bare `Yeet` (reserved for the platform); a wad's
    is `Author.Package` (at least two segments)."""
    if not root:
        return "yeet.json declares no namespace (the package's root namespace, e.g. \"Shop\")"
    if root == GLUE or root.split(".")[0] == GLUE:
        return f"namespace '{root}' is reserved for the generated glue"
    bad = bad_segments(root)
    if bad:
        return (f"namespace '{root}': '{bad[0]}' is not a capitalised identifier, and every "
                f"segment of a namespace is one ([A-Z][A-Za-z0-9]*)")
    if root == RESERVED_AUTHOR:
        return (f"namespace '{RESERVED_AUTHOR}' is reserved for the platform; a first-party app "
                f"roots at a sub-namespace ({RESERVED_AUTHOR}.CLI, {RESERVED_AUTHOR}.Lexer, …)")
    if kind == "wad" and "." not in root:
        return f"a wad's namespace is Author.Package (at least two segments): '{root}' has one"
    return None


def is_under(ns, prefix):
    """Whether namespace `ns` is `prefix` or nested in it."""
    return ns == prefix or ns.startswith(prefix + ".")


# ── system libraries ─────────────────────────────────────────────────────────
#
# A module's build.system_libraries are always linked: a selected module has its
# dependencies, or it does not build (module selection design §1, §5). The
# optional_system_libraries of contract 1.1 (CRYPTO-7: link a library only where
# its probe header was present) are gone; a manifest that still carries the key is
# refused with the fix, never read as "nothing optional".


# ADV-§6 Med: a native wad's manifest `build.system_libraries` becomes a raw
# `-l<lib>` on the compiler command (and a raw token in generated CMake). An
# entry like `foo -Wl,--bad` or `:/abs/path.so` would inject linker options or
# link an arbitrary object at the consumer's build. A real library name is just
# letters, digits and ._+- — reject anything else before it reaches the command.
_SYSTEM_LIB_RE = re.compile(r"^[A-Za-z0-9_.+-]+$")


class ManifestSecurityError(Exception):
    """A native manifest declares something unsafe to feed to the build."""


def _check_system_lib(lib):
    if not isinstance(lib, str) or not _SYSTEM_LIB_RE.match(lib):
        raise ManifestSecurityError(
            "refusing unsafe system_libraries entry %r: a library name may contain "
            "only letters, digits and . _ + - (no paths, spaces or linker options)"
            % (lib,))
    return lib


# ADV-§6 Med: a consumed wad's native manifest drives the consumer's compiler,
# linker and CMake, but the schema gate (yeet wad check) runs only on the author's
# box — the consumer never re-validates it. These patterns bound every field that
# reaches a build command so a hostile manifest cannot inject sources, libraries,
# linker options or CMake syntax at `yeet build` time on someone else's machine.
_IDENT_TOKEN_RE  = re.compile(r"^[A-Za-z0-9_.+-]+$")          # lib / dep / cmake var / name
_SOURCE_NAME_RE  = re.compile(r"^[A-Za-z0-9_./+-]+$")          # a relative C++ source path
_HEADER_NAME_RE  = re.compile(r"^[A-Za-z0-9_./+-]+$")          # a probe header path
_ENVVAR_RE       = re.compile(r"^[A-Za-z_][A-Za-z0-9_]*$")     # an environment variable name
_LINK_EXTRA_RE   = re.compile(r"^[A-Za-z0-9_,=./:+-]+$")       # one linker flag/arg, no spaces
_CMAKE_TEXT_RE   = re.compile(r'^[^"\r\n\\$()]*$')             # free text safe inside message("…")


def _check(pattern, value, what):
    if not isinstance(value, str) or not pattern.match(value):
        raise ManifestSecurityError(
            "refusing unsafe native-manifest %s %r (fails validation)" % (what, value))


def _check_source_name(name):
    _check(_SOURCE_NAME_RE, name, "cpp.sources entry")
    if name.startswith("/") or ".." in name.split("/"):
        raise ManifestSecurityError(
            "refusing cpp.sources entry %r: must be a relative path inside the module" % (name,))


def validate_native_manifest(man: dict) -> None:
    """Validate the build-affecting fields of a CONSUMED (non-built-in) native
    manifest before any of them reach the compiler/linker/CMake. Raises
    ManifestSecurityError on anything unsafe. Built-in platform modules are
    trusted and skip this; wad/project manifests do not."""
    man = man or {}
    cpp = man.get("cpp", {}) or {}
    for s in (cpp.get("sources") or []):
        _check_source_name(s)
    if cpp.get("lib") is not None:
        _check(_IDENT_TOKEN_RE, cpp.get("lib"), "cpp.lib")
    for v in (cpp.get("variants") or {}).values():
        if isinstance(v, dict):
            for s in (v.get("sources") or []):
                _check_source_name(s)
            if v.get("lib") is not None:
                _check(_IDENT_TOKEN_RE, v.get("lib"), "cpp.variants.lib")
    build = man.get("build", {}) or {}
    for d in (build.get("dependencies") or []):
        _check(_IDENT_TOKEN_RE, d, "build.dependencies entry")
    resolved_system_libraries(build)   # validates system_libraries + optional ones
    nd = build.get("native_dependency")
    if isinstance(nd, dict):
        for key, pat, what in (
            ("cmake_variable", _IDENT_TOKEN_RE, "native_dependency.cmake_variable"),
            ("library_name",   _HEADER_NAME_RE, "native_dependency.library_name"),
            ("probe_header",   _HEADER_NAME_RE, "native_dependency.probe_header"),
            ("name",           _IDENT_TOKEN_RE, "native_dependency.name"),
            ("environment_variable", _ENVVAR_RE, "native_dependency.environment_variable"),
        ):
            if nd.get(key) is not None:
                _check(pat, nd.get(key), what)
        if nd.get("provision") is not None:
            _check(_CMAKE_TEXT_RE, nd.get("provision"), "native_dependency.provision")
        for x in (nd.get("link_extra") or []):
            _check(_LINK_EXTRA_RE, x, "native_dependency.link_extra entry")


def confine_source(base_dir: str, src: str) -> str:
    """Join a manifest-declared source path to its module's extern dir and refuse
    anything that escapes it. ADV-§6 Med: `cpp.sources` entries were joined with
    os.path.join, so an absolute entry (`/etc/x.cpp`) replaced the base entirely
    and a `../../` entry climbed out — either compiles an arbitrary file on the
    consumer's disk into their binary. Confine the real path under the real base."""
    if not isinstance(src, str) or src == "":
        raise ManifestSecurityError("refusing empty/invalid cpp.sources entry %r" % (src,))
    if os.path.isabs(src):
        raise ManifestSecurityError(
            "refusing absolute cpp.sources entry %r: sources must live inside the module's extern/ dir" % (src,))
    joined = os.path.join(base_dir, src)
    real_base = os.path.realpath(base_dir)
    real_src = os.path.realpath(joined)
    if real_src != real_base and not real_src.startswith(real_base + os.sep):
        raise ManifestSecurityError(
            "refusing cpp.sources entry %r: it resolves outside the module's extern/ dir (%s)"
            % (src, base_dir))
    return joined


def resolved_system_libraries(build: dict) -> list:
    """A manifest build section's link set: its system_libraries, each validated
    and listed once. Every consumer of build.system_libraries (the monolithic
    build, the SDK and app CMakeLists, a module's test CMakeLists) resolves
    through here, so no consumer can be fed an injected token. A section that
    still carries optional_system_libraries (contract 1.1, removed with module
    selection design §5) raises ValueError naming the fix."""
    build = build or {}
    if "optional_system_libraries" in build:
        raise ValueError("build.optional_system_libraries is no longer supported (module selection design §5): "
                         "list each library in build.system_libraries; a selected module has all its dependencies")
    libs = []
    for lib in (build.get("system_libraries") or []):
        _check_system_lib(lib)
        if lib not in libs:
            libs.append(lib)
    return libs
