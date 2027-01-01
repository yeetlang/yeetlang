#!/usr/bin/env python3
"""
check_header_isolation.py — T3 of the native wad contract (v1.0 §3): every
header a manifest names compiles on its own after Core's (R3), leaves no
macro behind without the module's prefix (R3), and no `value`-form type is a
pointer (R5).

    python3 transpiler/tools/check_header_isolation.py            # stdlib, extern, the test wad
    python3 transpiler/tools/check_header_isolation.py path/to/wad --verbose
    python3 transpiler/tools/check_header_isolation.py --json

For each header: `g++ -std=c++17 -fsyntax-only` of a file that includes Core's
header and then this one (after its variant's preamble), and `g++ -E -dD` of
the same file, which shows where each macro is defined. A macro defined in
one of the module's own files and still defined at the end must start with
the module's macro prefix (YEET_NET_HTTP_ for Yeet.Net.HTTP). The module's
main header is also compiled with `static_assert(!std::is_pointer_v<T>)` for
each `value`-form type T.

Rules reported:
  R3.isolation  the header doesn't compile on its own after Core's
  R3.macros     a macro without the module's prefix
  R5.value      a `value`-form type that is a pointer
  R8.value_abi  after the module's main header, Core's Value is no longer the 16-byte
                tagged value with the declared argument seam (Onevalue phase 6)
Modules that need the UI libraries (XCB, Blend2D) are skipped when their
headers aren't installed. Exit status 1 if there are findings.
"""

import os
import re
import subprocess
import sys
import tempfile
from concurrent.futures import ThreadPoolExecutor

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import native_contract as nc

TOOL = "T3 check_header_isolation"
TITLE = "R3 each header compiles alone, R3 macro prefixes, R5 value types aren't pointers, R8 Value's boundary ABI holds"
RULES = {
    "R3.isolation": "the header doesn't compile on its own after Core's",
    "R3.macros": "a macro without the module's prefix",
    "R5.value": "a `value`-form type that is a pointer",
    "R8.value_abi": "after the module's main header Core's Value is not the 16-byte tagged value with the declared argument seam",
}


def has_ui_deps():
    return (any(os.path.exists(p) for p in ("/usr/local/include/blend2d/blend2d.h", "/usr/include/blend2d/blend2d.h"))
            and os.path.exists("/usr/include/xcb/xcb.h"))


def include_flags(mod):
    """-I flags for compiling a module's headers: its own directory, the
    stdlib (Core and the modules it may include), stb, and the UI libraries'
    headers when it needs them."""
    flags = ["-I" + mod.dir]
    # Every hosted module's directory: a header includes another module's by its
    # R1 name (Core's above all), and since design v0.1 the modules live in
    # directories of their own (platform/modules/<Path>/extern).
    for d, _origin in nc.builtin_dirs():
        if os.path.realpath(d) != os.path.realpath(mod.dir):
            flags.append("-I" + d)
    flags.append("-I" + nc.STB)
    nd = mod.build.get("native_dependency") or {}
    ev = nd.get("environment_variable")
    if ev and os.environ.get(ev):
        flags.append("-I" + os.path.join(os.environ[ev], "include"))
    if mod.needs_ui_libs():
        flags.append("-I/usr/local/include/blend2d")
        if os.path.exists("/usr/include/xcb/xinput.h"):
            flags.append("-DHAVE_XCB_XINPUT")
    return flags


# R8 (Onevalue phase 6; native wad contract R8, the value boundary): the one runtime representation every module's natives now
# cross. After a module's own header, Core's Value must still be the 16-byte tagged
# value with the declared seam on it — a module header that shadowed, redefined or
# broke it (a macro, an overload that hijacks yeet_arg_int) would silently change the
# boundary for every program importing the module. Compiled with the main header.
R8_PROBES = [
    ("Value.size", 'static_assert(sizeof(::Yeet::Core::Value) == 16, "R8:Value.size");'),
    ("Value.arg_int", 'static_assert(::std::is_same_v<decltype(::Yeet::Core::yeet_arg_int(::std::declval<const ::Yeet::Core::Value&>())), int64_t>, "R8:Value.arg_int");'),
    ("Value.arg_float", 'static_assert(::std::is_same_v<decltype(::Yeet::Core::yeet_arg_float(::std::declval<const ::Yeet::Core::Value&>())), double>, "R8:Value.arg_float");'),
    ("Value.arg_bool", 'static_assert(::std::is_same_v<decltype(::Yeet::Core::yeet_arg_bool(::std::declval<const ::Yeet::Core::Value&>())), bool>, "R8:Value.arg_bool");'),
    ("Value.arg_string", 'static_assert(::std::is_convertible_v<decltype(::Yeet::Core::yeet_arg_string(::std::declval<const ::Yeet::Core::Value&>())), const ::std::string&>, "R8:Value.arg_string");'),
    ("Value.boxes", 'static_assert(::std::is_convertible_v<int64_t, ::Yeet::Core::Value> && ::std::is_convertible_v<double, ::Yeet::Core::Value> && ::std::is_convertible_v<bool, ::Yeet::Core::Value> && ::std::is_convertible_v<::std::string, ::Yeet::Core::Value>, "R8:Value.boxes");'),
]


def translation_unit(core_header, header, preamble, probes=(), r8=False):
    """The file to compile, and the line each probe is on."""
    lines = list(preamble) + [f'#include "{core_header}"', f'#include "{header}"']
    probe_lines = {}
    if probes or r8:
        lines += ["#include <type_traits>", "#include <utility>"]   # types.*.cpp is written in full (R4)
        for name, cpp in probes:
            lines.append(f'static_assert(!::std::is_pointer_v<{cpp}>, "R5:{name}");')
            probe_lines[len(lines)] = name
        if r8:
            for name, text in R8_PROBES:
                lines.append(text)
                probe_lines[len(lines)] = name
    lines.append("")
    return "\n".join(lines), probe_lines


def _compile(src, flags, extra):
    with tempfile.NamedTemporaryFile("w", suffix=".cpp", delete=False, prefix="yeet_t3_") as f:
        f.write(src)
        path = f.name
    try:
        r = subprocess.run(["g++", "-std=c++17"] + extra + [path] + flags,
                           capture_output=True, text=True, timeout=600)
        return r.returncode, r.stdout, r.stderr.replace(path, "<probe>.cpp")
    finally:
        os.unlink(path)


def first_errors(stderr, n=3):
    errs = [l.strip() for l in stderr.splitlines() if " error: " in l or l.startswith("error:")]
    return "; ".join(errs[:n]) or stderr.strip()[-300:]


_LINEMARK = re.compile(r'^# (\d+) "([^"]*)"')
_DEFINE = re.compile(r"^#define ([A-Za-z_]\w*)")
_UNDEF = re.compile(r"^#undef ([A-Za-z_]\w*)")


def leaked_macros(preprocessed, own_paths):
    """{macro: file} for each macro defined in one of `own_paths` and still
    defined at the end of the preprocessed text (g++ -E -dD)."""
    current = None
    defined = {}
    for line in preprocessed.splitlines():
        m = _LINEMARK.match(line)
        if m:
            current = m.group(2)
            continue
        m = _DEFINE.match(line)
        if m:
            defined[m.group(1)] = current
            continue
        m = _UNDEF.match(line)
        if m:
            defined.pop(m.group(1), None)
    own = {os.path.realpath(p) for p in own_paths}
    return {name: f for name, f in defined.items()
            if f and not f.startswith("<") and os.path.realpath(f) in own}


def check_header(mod, core_header, header, preamble, probes, label, r8=False):
    """[(rule, detail)] for one header."""
    out = []
    flags = include_flags(mod)
    src, probe_lines = translation_unit(core_header, header, preamble, probes, r8)
    rc, _, err = _compile(src, flags, ["-fsyntax-only"])
    if rc != 0:
        probe_errs, other = {}, []
        for line in err.splitlines():
            m = re.match(r"<probe>\.cpp:(\d+):\d+: error: (.*)", line)
            if m and int(m.group(1)) in probe_lines:
                probe_errs.setdefault(probe_lines[int(m.group(1))], []).append(m.group(2))
            elif " error: " in line or line.startswith("error:"):
                other.append(line.strip())
        if other:
            out.append(("R3.isolation", f"{label}: {header}: " + "; ".join(other[:3])))
        else:
            for name, msgs in sorted(probe_errs.items()):
                if name.startswith("Value."):
                    out.append(("R8.value_abi", f"{label}: {header}: after this header Core's Value is not the boundary it declares ({name}): {msgs[0]}"))
                    continue
                cpp = dict(probes)[name]
                if any(f"R5:{name}" in m for m in msgs):
                    out.append(("R5.value", f"{name} ({cpp}) is a pointer"))
                else:
                    out.append(("R5.value", f"{name}: the probe of {cpp} doesn't compile: {msgs[0]}"))
    pre_src, _ = translation_unit(core_header, header, preamble)
    rc, text, err = _compile(pre_src, flags, ["-E", "-dD"])
    if rc == 0:
        own = [mod.file_path(h) for h in mod.own_headers()]
        for name, f in sorted(leaked_macros(text, own).items()):
            if not name.startswith(mod.macro_prefix):
                out.append(("R3.macros", f"{name} ({os.path.basename(f)}), want the prefix {mod.macro_prefix}"))
    elif not any(r == "R3.isolation" for r, _ in out):
        out.append(("R3.isolation", f"{label}: {header}: doesn't preprocess: {first_errors(err)}"))
    return out


def jobs_for(mod, core_header):
    """(label, header, preamble, probes, r8) for every header the module names:
    each entry header (module, variants) and each further header. The main
    header carries the R5 probes."""
    probes = sorted((n, t["cpp"]) for n, t in mod.types.items()
                    if isinstance(t, dict) and t.get("form") == "value" and isinstance(t.get("cpp"), str))
    out = []
    entries = mod.entry_headers()
    entry_files = {h for _, h, _ in entries}
    for i, (label, header, preamble) in enumerate(entries):
        out.append((label, header, preamble, probes if i == 0 else [], i == 0))
    for h in mod.own_headers():
        if h not in entry_files and h != core_header:
            out.append((mod.name, h, [], [], False))
    return out


def run(dirs, args=None):
    rep = nc.Report(TOOL, TITLE, RULES)
    mods, errors = nc.load_modules(dirs)
    for d, fname, msg in errors:
        rep.skip(f"{nc.directory_label(d)}/{fname}", f"not valid JSON ({msg})")
    core = nc.core_module(mods) or nc.core_module(nc.platform_modules())
    core_header = core.cpp.get("header") if core else None
    if not core_header:
        rep.skip("every header", "no Core manifest with a header")
        return rep
    ui_ok = has_ui_deps()
    work = []
    for mod in mods:
        rep.checked.append(mod.name)
        if mod.needs_ui_libs() and not ui_ok:
            rep.skip(mod.name, "the XCB/Blend2D headers aren't installed")
            continue
        for job in jobs_for(mod, core_header):
            work.append((mod, job))
    n_value = sum(len(job[3]) for _, job in work)

    def one(item):
        mod, (label, header, preamble, probes, r8) = item
        if mod.is_core and header == core_header:
            # Core's own header: on its own, with nothing before it.
            return mod, check_core(mod, header, probes)
        return mod, check_header(mod, core_header, header, preamble, probes, label, r8)

    workers = getattr(args, "jobs", None) or max(2, os.cpu_count() or 2)
    with ThreadPoolExecutor(max_workers=workers) as pool:
        for mod, findings in pool.map(one, work):
            for rule, detail in findings:
                rep.add(rule, mod.name, detail)
    rep.note(f"{len(work)} headers compiled alone, {n_value} value-form types probed")
    return rep


def check_core(mod, header, probes):
    """Core's header compiles with nothing before it."""
    out = []
    flags = include_flags(mod)
    lines = [f'#include "{header}"']
    probe_lines = {}
    if probes:
        lines += ["#include <type_traits>"]
        for name, cpp in probes:
            lines.append(f'static_assert(!::std::is_pointer_v<{cpp}>, "R5:{name}");')
            probe_lines[len(lines)] = name
    rc, _, err = _compile("\n".join(lines) + "\n", flags, ["-fsyntax-only"])
    if rc != 0:
        other = [l.strip() for l in err.splitlines()
                 if (" error: " in l) and not any(f"<probe>.cpp:{n}:" in l for n in probe_lines)]
        if other:
            out.append(("R3.isolation", f"{mod.name}: {header}: " + "; ".join(other[:3])))
        for n, name in probe_lines.items():
            if f"R5:{name}" in err:
                out.append(("R5.value", f"{name} ({dict(probes)[name]}) is a pointer"))
    rc, text, err = _compile(f'#include "{header}"\n', flags, ["-E", "-dD"])
    if rc == 0:
        own = [mod.file_path(h) for h in mod.own_headers()]
        for name, f in sorted(leaked_macros(text, own).items()):
            if not name.startswith(mod.macro_prefix):
                out.append(("R3.macros", f"{name} ({os.path.basename(f)}), want the prefix {mod.macro_prefix}"))
    return out


if __name__ == "__main__":
    sys.exit(nc.main_for(run, __doc__.split("\n\n")[0],
                         [(("--jobs", "-j"), {"type": int, "help": "parallel compiles (default: the CPU count)"})]))
