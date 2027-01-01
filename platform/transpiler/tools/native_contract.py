#!/usr/bin/env python3
"""
native_contract.py — what the native wad contract tools share (contract v1.0
§3, T1–T5; imports step 3-3).

A native module is a manifest in an extern directory (a platform module's
extern/ — platform/modules/<Path>/extern — or <wad>/extern): manifests/<mod>.manifest.json,
with the files it names at the directory's top level. NativeModule gives the facts the rules
are written in: the module's path and, from it, its C++ namespace, C and macro
prefixes and file base (R1); the files its manifest names (R4); its exports,
types, routing blocks and properties.

`cpp_names` lists the C++ names a manifest's type or template text refers to,
and `classify_name` says where each one lives (R4: the module's namespace,
Core, the standard library, or somewhere else).

Report collects findings (rule, module, detail) and prints them grouped by
rule. Every tool returns one; the tools exit 1 when it has findings, and
contract_report.py runs them all: as a report, or with --strict as the gate
that `yeet build-platform` and `yeet wad check` run (imports step 3-8c).
"""

import glob
import json
import os
import re
import string
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
TRANSPILER = os.path.dirname(HERE)
PLATFORM = os.path.dirname(TRANSPILER)
MODULES = os.path.join(PLATFORM, "modules")        # platform/modules/<Path>/extern (design v0.1)
TEST_WAD = os.path.join(TRANSPILER, "tests", "native_wad")
if TRANSPILER not in sys.path:
    sys.path.insert(0, TRANSPILER)
import platform_dirs  # noqa: E402  — the one list of the platform's extern directories
SCHEMA = os.path.join(PLATFORM, "schemas", "manifest.schema.json")
STB = os.path.join(PLATFORM, "vendor", "stb")

CORE_PATH = "Yeet.Core"
SEGMENT = re.compile(r"[A-Z][A-Za-z0-9]*")
SOURCE_EXTS = (".h", ".hpp", ".c", ".cc", ".cpp")

# Exports with no C++ class of their own (R0): Core's built-in types are
# standard C++ types. (Payload and Serializable, which codegen emitted into each
# program, are Core's and Data's own since imports step 3-6.)
BUILTIN_TYPES = {"Array", "Bool", "Float", "Int", "Map", "Set", "String"}


# ── extern directories ────────────────────────────────────────────────────────

def builtin_dirs():
    """(dir, origin) for every native module the platform hosts: each platform
    module's extern/ (origin "modules"), from platform_dirs."""
    return list(platform_dirs.platform_extern_dirs(PLATFORM))


def default_dirs():
    """The extern directories the gate checks: every hosted module's (builtin_dirs)
    and the native test wad's extern/."""
    return builtin_dirs() + [(os.path.join(TEST_WAD, "extern"), "wad")]


def module_extern(path):
    """The extern/ of the platform module `path` (platform/modules/<path>/extern), or None."""
    root = platform_dirs.module_root(path, PLATFORM)
    return os.path.join(root, "extern") if root else None


def resolve_dirs(args):
    """(dir, origin) for each command-line path: an extern directory (it has
    manifests/) or a wad (it has extern/manifests/). No paths: default_dirs()."""
    if not args:
        return default_dirs()
    out = []
    for a in args:
        d = os.path.abspath(a)
        if os.path.isdir(os.path.join(d, "extern", "manifests")):
            d = os.path.join(d, "extern")
        if not os.path.isdir(os.path.join(d, "manifests")):
            raise SystemExit(f"{a}: not an extern directory (no manifests/) or a wad (no extern/manifests/)")
        real = os.path.realpath(d)
        origin = next((o for bd, o in builtin_dirs() if os.path.realpath(bd) == real), "wad")
        out.append((d, origin))
    return out


def wad_root(extern_dir):
    """The wad an extern directory belongs to (its parent, with a yeet.json), or None."""
    root = os.path.dirname(os.path.abspath(extern_dir))
    return root if os.path.exists(os.path.join(root, "yeet.json")) else None


class NativeModule:
    """One manifest and the facts the contract's rules are written in."""

    def __init__(self, directory, manifest_path, manifest, origin):
        self.dir = directory
        self.manifest_path = manifest_path
        self.file = os.path.basename(manifest_path)
        self.m = manifest
        self.origin = origin

    # identity -----------------------------------------------------------------
    @property
    def key(self):
        return self.m.get("module")

    @property
    def path(self):
        return self.m.get("path")

    @property
    def name(self):
        """How reports name the module: its path, else its key, else its file."""
        return self.path or self.key or self.file

    @property
    def is_core(self):
        return self.path == CORE_PATH

    @property
    def segments(self):
        return self.path.split(".") if isinstance(self.path, str) and self.path else []

    @property
    def namespace(self):
        """R1: the path with '::' (::Yeet::Graphics::UI)."""
        return "::" + "::".join(self.segments)

    @property
    def base(self):
        """R1: the segments lowercased, joined with '_' (yeet_graphics_ui)."""
        return "_".join(s.lower() for s in self.segments)

    @property
    def c_prefix(self):
        return self.base + "_"

    @property
    def macro_prefix(self):
        return "_".join(s.upper() for s in self.segments) + "_"

    # contents -----------------------------------------------------------------
    @property
    def cpp(self):
        return self.m.get("cpp") or {}

    @property
    def build(self):
        return self.m.get("build") or {}

    @property
    def exports(self):
        return list(self.m.get("exports") or [])

    @property
    def types(self):
        return self.m.get("types") or {}

    @property
    def properties(self):
        return self.m.get("properties") or {}

    @property
    def abi(self):
        return self.m.get("abi") or {}

    @property
    def variants(self):
        return self.cpp.get("variants") or {}

    def routing_blocks(self):
        r = self.m.get("routing") or []
        return [b for b in (r if isinstance(r, list) else [r]) if isinstance(b, dict)]

    def selectors(self):
        """(block, selector entry) for every routed selector."""
        for b in self.routing_blocks():
            for s in b.get("selectors") or []:
                yield b, s

    # files (R4) ---------------------------------------------------------------
    def named_files(self):
        """(role, file name) for every file the manifest names: header, headers,
        sources, and each variant's."""
        out = []
        cpp = self.cpp
        if cpp.get("header"):
            out.append(("header", cpp["header"]))
        out += [("headers", h) for h in cpp.get("headers") or []]
        out += [("sources", s) for s in cpp.get("sources") or []]
        for v, vd in sorted(self.variants.items()):
            if vd.get("header"):
                out.append((f"variant {v} header", vd["header"]))
            out += [(f"variant {v} headers", h) for h in vd.get("headers") or []]
            out += [(f"variant {v} sources", s) for s in vd.get("sources") or []]
        return out

    def own_headers(self):
        """Every header the manifest names."""
        return [f for _, f in self.named_files() if f.endswith((".h", ".hpp"))]

    def entry_headers(self):
        """(label, header, preamble) for each header a program includes: the
        module's, and each variant's (after the variant's preamble)."""
        out = []
        if self.cpp.get("header"):
            out.append((self.name, self.cpp["header"], []))
        for v, vd in sorted(self.variants.items()):
            if vd.get("header"):
                out.append((f"{self.name} ({v})", vd["header"], list(vd.get("preamble") or [])))
        return out

    def libs(self):
        """(variant or None, library name) for the module and each variant."""
        out = [(None, self.cpp["lib"])] if self.cpp.get("lib") else []
        out += [(v, vd["lib"]) for v, vd in sorted(self.variants.items()) if vd.get("lib")]
        return out

    def file_path(self, name):
        return os.path.join(self.dir, name)

    def needs_ui_libs(self):
        libs = self.build.get("system_libraries") or []
        return "xcb" in libs or "blend2d" in libs

    def r1_file_issues(self):
        """(role, file, want) for each file or library name the R1 map doesn't
        give: header <base>.h, further files <base>_<part>.h/.cpp, library
        <base>; a variant V: <base>_V, <base>_V.h, <base>_V(_<part>).cpp."""
        if not self.segments:
            return []
        out = []
        part = r"(?:_[a-z0-9]+)+"

        def chk(role, f, pattern, want):
            if f and not re.fullmatch(pattern, f):
                out.append((role, f, want))

        b = self.base
        eb = re.escape(b)
        chk("header", self.cpp.get("header"), eb + r"\.h", b + ".h")
        for h in self.cpp.get("headers") or []:
            chk("headers", h, eb + part + r"\.h", b + "_<part>.h")
        for s in self.cpp.get("sources") or []:
            chk("sources", s, eb + f"(?:{part})?" + r"\.cpp", b + ".cpp or " + b + "_<part>.cpp")
        chk("lib", self.cpp.get("lib"), eb, b)
        for v, vd in sorted(self.variants.items()):
            vb = f"{b}_{v}"
            evb = re.escape(vb)
            chk(f"variant {v} lib", vd.get("lib"), evb, vb)
            chk(f"variant {v} header", vd.get("header"), evb + r"\.h", vb + ".h")
            for h in vd.get("headers") or []:
                chk(f"variant {v} headers", h, evb + part + r"\.h", vb + "_<part>.h")
            for s in vd.get("sources") or []:
                chk(f"variant {v} sources", s, evb + f"(?:{part})?" + r"\.cpp", vb + ".cpp or " + vb + "_<part>.cpp")
        return out

    def own_source_text(self, primary_headers):
        """The module's own C++: the files its manifest names, plus local
        headers they include that no manifest names as a primary header."""
        own = [f for _, f in self.named_files()]
        todo, seen, text = list(own), set(), []
        while todo:
            f = todo.pop()
            p = self.file_path(f)
            if f in seen or not os.path.exists(p):
                continue
            seen.add(f)
            with open(p, errors="ignore") as fh:
                body = fh.read()
            text.append(body)
            code = re.sub(r"/\*.*?\*/|//[^\n]*", "", body, flags=re.S)     # an #include in a comment isn't one
            for inc in re.findall(r'#include\s+"([^"]+)"', code):
                if os.path.exists(self.file_path(inc)) and (inc not in primary_headers or inc in own):
                    todo.append(inc)
        return "\n".join(text)

    def __repr__(self):
        return f"NativeModule({self.name})"


def load_modules(dirs):
    """(modules, errors): a NativeModule per manifest in each extern directory,
    and (dir, file, message) for each manifest that isn't valid JSON."""
    mods, errors = [], []
    for d, origin in dirs:
        for p in sorted(glob.glob(os.path.join(d, "manifests", "*.manifest.json"))):
            try:
                with open(p) as f:
                    m = json.load(f)
            except (OSError, ValueError) as e:
                errors.append((d, os.path.basename(p), str(e)))
                continue
            if not isinstance(m, dict):
                errors.append((d, os.path.basename(p), "the manifest is not a JSON object"))
                continue
            mods.append(NativeModule(d, p, m, origin))
    return mods, errors


def core_module(mods):
    return next((m for m in mods if m.is_core), None)


def platform_modules():
    """Every module the platform hosts (what every program can see): each
    platform module's."""
    return load_modules(builtin_dirs())[0]


def directory_label(d):
    real = os.path.realpath(d)
    for path, label in builtin_dirs():
        if real == os.path.realpath(path):
            if label == "modules":
                return f"platform {os.path.basename(os.path.dirname(path))}"
            return label
    root = wad_root(d)
    if root:
        try:
            with open(os.path.join(root, "yeet.json")) as f:
                ns = json.load(f).get("namespace")
            if ns:
                return f"wad {ns}"
        except (OSError, ValueError):
            pass
    return os.path.relpath(d, PLATFORM) if real.startswith(os.path.realpath(PLATFORM)) else d


# ── C++ names in manifest text (R4) ───────────────────────────────────────────

CPP_KEYWORDS = {
    "alignas", "alignof", "and", "asm", "auto", "bool", "break", "case", "catch", "char", "char8_t",
    "char16_t", "char32_t", "class", "const", "consteval", "constexpr", "const_cast", "continue",
    "decltype", "default", "delete", "do", "double", "dynamic_cast", "else", "enum", "explicit",
    "export", "extern", "false", "float", "for", "friend", "goto", "if", "inline", "int", "long",
    "mutable", "namespace", "new", "noexcept", "not", "nullptr", "operator", "or", "private",
    "protected", "public", "register", "reinterpret_cast", "return", "short", "signed", "sizeof",
    "static", "static_assert", "static_cast", "struct", "switch", "template", "this", "throw", "true",
    "try", "typedef", "typeid", "typename", "union", "unsigned", "using", "virtual", "void",
    "volatile", "wchar_t", "while", "xor",
}
# <cstdint>/<cstddef> names, global in practice and fixed by the C ABI (R2).
FUNDAMENTAL = {
    "int8_t", "int16_t", "int32_t", "int64_t", "uint8_t", "uint16_t", "uint32_t", "uint64_t",
    "intptr_t", "uintptr_t", "size_t", "ssize_t", "ptrdiff_t", "nullptr_t", "intmax_t", "uintmax_t",
}

_TOKEN = re.compile(r"""
    (?P<ws>\s+|/\*.*?\*/|//[^\n]*)
  | (?P<str>"(?:\\.|[^"\\])*"|'(?:\\.|[^'\\])*')
  | (?P<num>\.?\d[\w.']*)
  | (?P<name>(?:::)?~?[A-Za-z_]\w*(?:::~?[A-Za-z_]\w*)*)
  | (?P<arrow>->)
  | (?P<op>[^\s\w])
""", re.X | re.S)


def literal_text(template):
    """A template's C++ text with each placeholder replaced: {recv} and the
    positional arguments by an expression (0), named extras ({args},
    {elem_targ}, {loc}) by nothing. Braces doubled for str.format are undone."""
    out = []
    try:
        parts = list(string.Formatter().parse(template))
    except ValueError:
        return template
    for lit, field, _spec, _conv in parts:
        out.append(lit)
        if field is None:
            continue
        out.append("0" if field == "" or field == "recv" or field.isdigit() else "")
    return "".join(out)


def cpp_names(text):
    """[(name, kind)]: the C++ names the text refers to. kind is 'qualified'
    (a name with '::'), 'call' (a bare name followed by '(') or 'type' (a bare
    capitalised name). Members (after '.' or '->'), keywords, the fixed-width
    integer names, string literals, comments and lowercase bare names that
    aren't called (locals) are left out."""
    out = []
    toks = [(m.lastgroup, m.group()) for m in _TOKEN.finditer(text)]
    sig = [(k, v) for k, v in toks if k != "ws"]
    for i, (k, v) in enumerate(sig):
        if k != "name":
            continue
        name = v
        prev = sig[i - 1][1] if i else ""
        if prev in (".", "->"):
            continue
        if name.startswith("::") and prev == ">":
            continue                     # T<…>::member: part of the name before it
        nxt = sig[i + 1][1] if i + 1 < len(sig) else ""
        if "::" in name:
            out.append((name, "qualified"))
            continue
        bare = name.lstrip("~")
        if bare in CPP_KEYWORDS or bare in FUNDAMENTAL or bare.startswith("__"):
            continue
        if bare[0].isupper():
            out.append((bare, "type"))
        elif nxt == "(":
            out.append((bare, "call"))
    return out


class NameIndex:
    """Who declares what: module namespaces by C++ spelling, and the module
    that exports each Yeet name."""

    def __init__(self, mods):
        self.mods = [m for m in mods if m.segments]
        self.by_namespace = {m.namespace: m for m in self.mods}
        self.owner = {}
        for m in self.mods:
            for n in m.exports:
                self.owner.setdefault(n, m)

    def namespace_module(self, qualified):
        """The module whose namespace a '::'-qualified name is in (the longest
        match), or None."""
        best = None
        for ns, m in self.by_namespace.items():
            if qualified.startswith(ns + "::") and (best is None or len(ns) > len(best.namespace)):
                best = m
        return best


def classify_name(name, kind, mod, index):
    """Where a C++ name a manifest of `mod` writes lives, as (category, note):
    'own' (the module's namespace, or a C function with its prefix), 'core'
    and 'std' are what R4 allows; the rest are findings:
      'bare'           a bare name that needs a `using namespace` to resolve (N10)
      'yeet-flat'      in ::Yeet, but not in a module namespace (before R1)
      'other-module'   another module's namespace or type
      'foreign'        a namespace that is no module's
      'unprefixed'     a C function (or global) without the module's C prefix
      'std-relative'   std:: without the leading '::'
      'relative'       the module's or Core's namespace without the leading '::'"""
    if kind == "qualified":
        absolute = name.startswith("::")
        q = name if absolute else "::" + name
        first = q[2:].split("::", 1)[0]
        if first == "std":
            return ("std", "") if absolute else ("std-relative", "")
        owner = index.namespace_module(q)
        if owner is not None:
            cat = "own" if owner is mod else ("core" if owner.is_core else "other-module")
            if not absolute and cat in ("own", "core"):
                return ("relative", owner.name)
            return (cat, owner.name if cat == "other-module" else "")
        if first == "Yeet":
            return ("yeet-flat", "")
        if absolute and "::" not in q[2:]:
            return ("own", "") if q[2:].startswith(mod.c_prefix) else ("unprefixed", "")
        if not absolute:
            owner = index.owner.get(first)
            return ("bare", owner.name if owner is not None else "")
        return ("foreign", "")
    if kind == "call":
        return ("own", "") if name.startswith(mod.c_prefix) else ("unprefixed", "")
    # a bare capitalised type name
    owner = index.owner.get(name)
    return ("bare", owner.name if owner else "")


ALLOWED = {"own", "core", "std", "fundamental"}


# ── findings ──────────────────────────────────────────────────────────────────

def _use_colour(stream):
    if os.environ.get("NO_COLOR"):
        return False
    if os.environ.get("FORCE_COLOR"):
        return True
    return hasattr(stream, "isatty") and stream.isatty()


class Report:
    """Findings of one tool: (rule, module, detail), grouped by rule when printed."""

    def __init__(self, tool, title, rules):
        self.tool = tool              # "T2 check_native_names"
        self.title = title            # what it checks
        self.rules = dict(rules)      # rule id -> description, in print order
        self.findings = []            # (rule, module, detail)
        self.notes = []
        self.skipped = []             # (what, reason)
        self.checked = []             # module names checked
        self.data = {}                # anything else a tool records (T5: coverage)

    def add(self, rule, module, detail):
        if rule not in self.rules:
            self.rules[rule] = rule
        self.findings.append((rule, module, detail))

    def note(self, text):
        self.notes.append(text)

    def skip(self, what, reason):
        self.skipped.append((what, reason))

    def by_rule(self):
        out = {}
        for r, mod, d in self.findings:
            out.setdefault(r, []).append((mod, d))
        return out

    def modules_with_findings(self):
        return sorted({mod for _, mod, _ in self.findings})

    @staticmethod
    def subjects(names):
        """'36 modules, 1 directory': what findings are about (a directory
        label ends with '/')."""
        names = set(names)
        dirs = {n for n in names if n.endswith("/")}
        k, d = len(names - dirs), len(dirs)
        parts = [f"{k} module{'s' if k != 1 else ''}"] if k else []
        parts += [f"{d} director{'ies' if d != 1 else 'y'}"] if d else []
        return " and ".join(parts)

    def summary(self):
        n = len(self.findings)
        if not n:
            return "clean"
        return f"{n} finding{'s' if n != 1 else ''} in {self.subjects(self.modules_with_findings())}"

    def as_dict(self):
        return {
            "tool": self.tool, "title": self.title, "checked": self.checked,
            "findings": [{"rule": r, "module": m, "detail": d} for r, m, d in self.findings],
            "counts": {r: len(v) for r, v in self.by_rule().items()},
            "notes": self.notes,
            "skipped": [{"what": w, "reason": r} for w, r in self.skipped],
            **self.data,
        }

    def print(self, verbose=False, examples=3, stream=None):
        stream = stream or sys.stdout
        c = _use_colour(stream)

        def col(code, t):
            return f"\033[{code}m{t}\033[0m" if c else t

        p = lambda *a: print(*a, file=stream)
        p(col("1", f"{self.tool}") + col("2", f" — {self.title}"))
        p(f"  {len(self.checked)} module{'s' if len(self.checked) != 1 else ''} checked · "
          + (col("1;33", self.summary()) if self.findings else col("1;32", "clean")))
        groups = self.by_rule()
        width = max([len(r) for r in groups] + [8])
        for rule, desc in self.rules.items():
            items = groups.get(rule)
            if not items:
                continue
            p(f"  {rule.ljust(width)}  {len(items):5}  {desc}" + col("2", f"  ({self.subjects(m for m, _ in items)})"))
            shown = items if verbose else items[:examples]
            for mod, d in shown:
                p(col("2", f"      {mod}: {d}"))
            if len(items) > len(shown):
                p(col("2", f"      … {len(items) - len(shown)} more (--verbose)"))
        for what, reason in self.skipped:
            p(col("2", f"  skipped {what}: {reason}"))
        for n in self.notes:
            p(col("2", f"  note: {n}"))

    def exit_code(self):
        return 1 if self.findings else 0


def main_for(run, description, extra_args=None):
    """The command line every tool shares: [DIR ...] [--json] [--verbose],
    plus the tool's own options. `run(dirs, args)` returns a Report."""
    import argparse
    ap = argparse.ArgumentParser(description=description)
    ap.add_argument("dirs", nargs="*", help="extern directories or wads (default: stdlib, platform/extern, the test wad)")
    ap.add_argument("--json", action="store_true", help="print the findings as JSON")
    ap.add_argument("--verbose", "-v", action="store_true", help="list every finding")
    for args, kw in (extra_args or []):
        ap.add_argument(*args, **kw)
    a = ap.parse_args()
    rep = run(resolve_dirs(a.dirs), a)
    if a.json:
        print(json.dumps(rep.as_dict(), indent=2))
    else:
        rep.print(verbose=a.verbose)
    return rep.exit_code()
