#!/usr/bin/env python3
"""
gen_native_smoke.py — T5 of the native wad contract (v1.0 §3): a smoke
program per module that imports every export and sends every routed selector
once, then compiles it (and, against an installed SDK, links it). It is the
"routed but doesn't compile" check — the manifest/codegen dispatch split the
contract gate (T1–T5, B1) now owns end to end.

    python3 transpiler/tools/gen_native_smoke.py                 # compile only (g++ -fsyntax-only)
    python3 transpiler/tools/gen_native_smoke.py --sdk ~/.yeet/sdk   # compile and link against the SDK
    python3 transpiler/tools/gen_native_smoke.py --module Yeet.Foundation.OS --keep /tmp/smoke

The program for a module is one class whose class methods each exercise one
thing, with everything they need as parameters:
  + (void) e3:(Bitmap)x { }                               an export, as a parameter type
  + (void) s7:(Bitmap)r a1:(Int)a1 { [r scaleBy:a1]; }    a routed selector (instance)
  + (void) s8:(Int)a1 a2:(Int)a2 { Bitmap v = [Bitmap blankWidth:a1 height:a2]; }   (class; the
                                                           result bound into its declared `returns`)
  + (void) p2:(Bitmap)r { const v = r.width; }            a routed property
Class methods are virtual members of the generated C++, so all of them are
compiled and linked although none is called. A selector is exercised when
the manifest types every parameter (`param_types`); closures, type, `self`
and spread arguments, and parameters without a type are counted as not
exercised. A module of a project's extern/ (a wad's, or an app's) is built in a
project that holds a copy of that extern/ as its own, which the build loads as
any project's (imports step 3-10): the project's Yeet sources play no part.

When codegen, the compiler or the linker rejects a method, the failure is
reported against its selector and the program is rebuilt without it, until
what is left builds. A module's variants (UI's headless) get a program each,
built as a headless program is: compiled only without --sdk, compiled and
linked against the SDK's variant library with it (COMPILE_REUSE W3).

Codegen passes the parameters of its own value types (String, Array, Map,
Set) as const references, so a mutating selector sent to one doesn't compile.
That is a codegen limit, not the manifest's: T5 retries such a send on a local
copy, as a program would write it (imports step 3-8b), and counts it as
exercised if the copy compiles:
  + (void) s9:(Set#Int)r { Set#Int c = r; [c removeAll]; }
A Set is given an element type there: an untyped Set's C++ type, a set of
std::any, can't be copied (std::any has no hash), and a program's sets always
have one.

A selector that declares `returns` has its result bound into that type (`Int v =
[r count];`, Onevalue phase 6), so a declared return the C++ result cannot become is
T5.compile. One limit: the four primitives are one Value in Yeet, so an Int result
declared as a String binds and compiles — the generator reads a YEET_API method's
return off its C++, and only a hand-written sugar route can misstate a primitive.
Rules reported:
  T5.codegen  a routed selector or property that codegen can't generate
  T5.compile  a routed selector or property whose C++ doesn't compile
  T5.link     a routed selector or property whose C++ doesn't link
  T5.const    a mutating selector sent to a value-type parameter that doesn't
              compile on a local copy either (above)
  T5.types    an export, or a parameter type the manifest names, that can't be a parameter
  T5.module   the module's smoke program can't be built at all, or no build can
              load the module (a wad's export another module exports too,
              T2's R0.unique; imports step 3-11: the tool failed to run)
  R5.behaviour  a handle type that misbehaves once closed (below)

R5's behaviour, with --sdk (the check runs a program): for each `handle` type
that a class method opens without arguments (`[Counter open]`), T5 opens one,
closes it twice — which must be harmless — and then sends it each of its other
selectors whose parameters are Int, Float, Bool or String (zero values). Each
must either throw HandleClosedException or return (a query such as `isOpen`);
a crash, or any other exception, is a finding, and so is a handle type none of
whose selectors refuses a closed handle. A handle type without such an opener
(Serial's needs a device) is listed as not checked. Exit status 1 if there are
findings.
"""

import contextlib
import io
import json
import os
import re
import shlex
import shutil
import subprocess
import sys
import tempfile
import threading
from collections import Counter
from concurrent.futures import ThreadPoolExecutor

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import native_contract as nc
import check_header_isolation as t3

TOOL = "T5 gen_native_smoke"
TITLE = "a smoke program per module: every export, every routed selector and property"
RULES = {
    "T5.codegen": "codegen can't generate the send",
    "T5.compile": "the send's C++ doesn't compile",
    "T5.link": "the send's C++ doesn't link",
    "T5.const": "a mutating send to a value-type parameter that fails on a local copy too",
    "T5.types": "an export or parameter type that can't be a parameter",
    "T5.module": "the module's smoke program can't be built at all",
    "T5.param_types": "a declared param type the C++ accepts only by implicit conversion (manifest disagrees with the C++)",
    "R5.behaviour": "a handle type that misbehaves once closed (contract R5)",
}
ZERO = {"Int": "0", "Float": "0.0", "Bool": "false", "String": '""'}
SPECIAL = (("closure_args", "closure arguments"), ("type_args", "type arguments"),
           ("self_args", "self arguments"), ("spread_arg", "a spread argument"))
MAX_ROUNDS = 6


def _driver():
    if nc.PLATFORM not in sys.path:
        sys.path.insert(0, nc.PLATFORM)
    from transpiler import yeetc
    return yeetc


# ── the program ───────────────────────────────────────────────────────────────

class Item:
    """One thing the smoke program exercises, as one class method."""

    def __init__(self, kind, method, desc, header, body, types, rule=None, value_receiver=False, copy=None):
        self.kind = kind          # "export" | "selector" | "property"
        self.method = method      # "s12"
        self.desc = desc          # "-[Bitmap scaleBy:]"
        self.header = header      # "s12:(Bitmap)r a1:(Int)a1"
        self.body = body          # "[r scaleBy:a1];" or ""
        self.types = types        # Yeet type names it names
        self.rule = rule          # the rule any failure is reported under (exports: T5.types)
        self.value_receiver = value_receiver   # sent to a value-form receiver (a const parameter)
        self.copy = copy          # (header, body) sending it to a local copy of the receiver
        self.on_copy = False      # retried on that copy (T5.const; imports step 3-8b)

    def retry_on_copy(self):
        """Send it to a local copy of the receiver instead; False if it was."""
        if self.copy is None or self.on_copy:
            return False
        self.header, self.body = self.copy
        self.on_copy = True
        return True


def _send(receiver, selector, args):
    parts = [p for p in selector.split(":") if p]
    if not args:
        return f"[{receiver} {parts[0]}]"
    return "[" + receiver + " " + " ".join(f"{p}:{a}" for p, a in zip(parts, args)) + "]"


def _header(method, params):
    """`s12:(Bitmap)r a1:(Int)a1` for params [(name, type)]."""
    if not params:
        return method
    first, rest = params[0], params[1:]
    return " ".join([f"{method}:({first[1]}){first[0]}"] + [f"{n}:({t}){n}" for n, t in rest])


# Exports a program cannot write as a declared type, so no `e<i>:(T)x` method can test them.
# TypeRef: a class name is a TypeRef only in a typed collection's type slot
# (`[Array initWithType:Dog]`); a TypeRef parameter, local or property is refused.
_NOT_DECLARABLE = {"TypeRef": "a type slot, not a declarable type (L3): a class name is a TypeRef only "
                              "in a typed collection's constructor"}


def plan(mod, visible):
    """(items, not exercised: [(desc, reason)], findings: [(rule, detail)]).
    `visible(name)` says whether a type name can be named by the program
    (the prelude, or an export of some module)."""
    items, skipped, findings = [], [], []
    for i, name in enumerate(mod.exports):
        if name in _NOT_DECLARABLE:
            skipped.append((f"{name} as a parameter type", _NOT_DECLARABLE[name]))
            continue
        items.append(Item("export", f"e{i}", f"{name} as a parameter type", _header(f"e{i}", [("x", name)]),
                          "", {name}, "T5.types"))
    n = 0
    for b, s in mod.selectors():
        # A doc_only block documents a receiver whose sends codegen implements
        # itself (a hardcoded prelude builtin: Payload, Math, UIEventType, …). It
        # is not real routing, so T5 must not smoke-test it — codegen's own path
        # compiles those (covered by the C++/codegen tests and real usage), and a
        # generic routed send would wrongly treat a constant/enum-case/closure
        # selector as a function. (T2 still validates these blocks' names.)
        if b.get("doc_only"):
            continue
        rt, sel, form = b.get("receiver_type"), s.get("selector") or "", b.get("receiver_form")
        static = form == "static"
        desc = f"{'+' if static else '-'}[{rt} {sel}]"
        special = [why for key, why in SPECIAL if s.get(key) not in (None, [], {})]
        if special:
            skipped.append((desc, special[0]))
            continue
        arity = sel.count(":")
        pts = s.get("param_types") or []
        if arity and (len(pts) != arity or any(p is None for p in pts)):
            skipped.append((desc, "parameters without param_types"))
            continue
        unknown = [p for p in pts if not visible(p)]
        if unknown:
            findings.append(("T5.types", f"{desc}: param_types names {', '.join(unknown)}, which no module exports"))
            continue
        method = f"s{n}"
        n += 1
        args = [f"a{k + 1}" for k in range(arity)]
        params = ([] if static else [("r", rt)]) + list(zip(args, pts))
        # Onevalue phase 6 (the inbound seam): a route that declares `returns` has its
        # result BOUND into that type — `Int v = [r count];` — so a declared return the
        # native's C++ result cannot become is a T5.compile finding, not a surprise in a
        # program. A `void`, an undeclared return, or a type no module exports stays a
        # bare send (the generic element returns — `first`, `at:` — have no one name).
        ret = s.get("returns")
        bind = None
        if ret and ret != "void":
            base = ret[:-1] if ret.endswith("?") else ret
            if visible(base) or base in ("Int", "Float", "Bool", "String", "Array", "Map", "Set"):
                bind = ret
        def _stmt(recv):
            send = _send(recv, sel, args)
            return f"{bind} v = {send};" if bind else f"{send};"
        body = _stmt(rt if static else "r")
        copy = None
        if form == "value":
            # The retry on a local copy (module docstring). A Set has an element type there.
            ct = rt + ("#Int" if rt == "Set" else "")
            copy = (_header(method, [("r", ct)] + list(zip(args, pts))), f"{ct} c = r; {_stmt('c')}")
        types = {rt, *pts} | ({bind[:-1] if bind and bind.endswith("?") else bind} if bind else set())
        items.append(Item("selector", method, desc, _header(method, params), body, types,
                          value_receiver=form == "value", copy=copy))
    k = 0
    for rt, props in sorted(mod.properties.items()):
        for prop in sorted(props):
            items.append(Item("property", f"p{k}", f"{rt}.{prop}", _header(f"p{k}", [("r", rt)]),
                              f"const v = r.{prop};", {rt}))
            k += 1
    return items, skipped, findings


def imports_for(names, owner_of, prelude):
    """`import P: A, B;` lines for the names a program uses, by owning module."""
    by_path = {}
    for name in sorted(names):
        if name in prelude:
            continue
        path = owner_of(name)
        if path:
            by_path.setdefault(path, set()).add(name)
    return [f"import {p}: {', '.join(sorted(ns))};" for p, ns in sorted(by_path.items())]


def program_text(mod, items, import_lines):
    """The smoke program, and {method: (first line, last line)}."""
    lines = [f"// T5 smoke program for {mod.name} (transpiler/tools/gen_native_smoke.py)", ""]
    lines += import_lines + ["", "class App {", "    + (void) main {", "    }"]
    spans = {}
    for it in items:
        start = len(lines) + 1
        lines.append(f"    + (void) {it.header} {{")
        if it.body:
            lines.append(f"        {it.body}")
        lines.append("    }")
        spans[it.method] = (start, len(lines))
    lines += ["}", ""]
    return "\n".join(lines), spans


# ── transpiling ───────────────────────────────────────────────────────────────

_CODEGEN = threading.Lock()     # the transpiler isn't thread-safe, and redirects stdout/stderr


def transpile(entry, headless=False):
    """(codegen, C++, error): error is (kind, line, message) or None."""
    with _CODEGEN:
        return _transpile(entry, headless)


def _transpile(entry, headless):
    yeetc = _driver()
    out = io.StringIO()
    cg = None
    with contextlib.redirect_stderr(out), contextlib.redirect_stdout(io.StringIO()):
        try:
            with open(entry) as f:
                src = f.read()
            program = yeetc.Parser(yeetc.Lexer(src).tokenize()).parse()
            base = os.path.dirname(os.path.abspath(entry))
            build = yeetc._resolve_build([entry], yeetc._load_project(base), preparsed={entry: program},
                                         release=False)
            program = build.merged_program(yeetc.topo_sort_declarations)
            cg = yeetc.CppCodeGen()
            cg.load_wad_externs(getattr(program, "_wad_extern_dirs", []))
            cg.imported_modules = yeetc._imported_modules(program.imports)
            cg.yeet_source_file = os.path.abspath(entry)
            cg.headless = headless
            cpp = cg.generate(program)
            return cg, cpp, None
        except yeetc.CodeGenError as e:
            in_entry = os.path.abspath(getattr(cg, "current_source_file", None) or entry) == os.path.abspath(entry)
            return None, None, ("codegen", e.line if in_entry else None, e.raw_message)
        except (yeetc.ParseError, yeetc.LexerError) as e:
            return None, None, ("parse", None, getattr(e, "raw_message", str(e)))
        except SystemExit:
            text = re.sub(r"\x1b\[[0-9;]*m", "", out.getvalue())
            return None, None, ("driver", None, " ".join(text.split())[:400])
        except Exception as e:                     # a codegen crash is a finding, not a tool crash
            return None, None, ("crash", None, f"{type(e).__name__}: {e}")


# ── C++ diagnostics → methods ─────────────────────────────────────────────────

_FRAME = re.compile(r'_YeetFrameGuard _yeet_frame\("App::(\w+)')
_IN_FUNCTION = re.compile(r"App_meta::([A-Za-z]\w*?)(?:_a\d+)*\(")
_LOC = re.compile(r"^(?:In file included from )?(.+?):(\d+)(?::\d+)?[:,]")


def method_regions(cpp):
    """[(first line, method)]: each method's C++ starts the line before its frame guard."""
    out = []
    for i, line in enumerate(cpp.splitlines(), 1):
        m = _FRAME.search(line)
        if m and m.group(1) != "main":
            out.append((i - 1, m.group(1)))
    return out


def _method_at(regions, line):
    cur = None
    for start, name in regions:
        if start <= line:
            cur = name
        else:
            break
    return cur


def attribute(stderr, cpp, main_name, known):
    """({method: first message}, [unattributed messages]) for g++ or ld output;
    `known` is the set of the program's smoke methods."""
    regions = method_regions(cpp)
    cpp_lines = cpp.splitlines()
    last_region_end = len(cpp_lines)
    # Method bodies are emitted out of line after every class (codegen's
    # flush_deferred_definitions), each `inline ... App_meta::m(...) {` ... `}`
    # at column 0; the regions end with the last body's closing brace. (When the
    # bodies were inline in App_meta, they ended at its storage line.)
    if regions:
        for i in range(regions[-1][0], len(cpp_lines)):
            if cpp_lines[i] == "}":
                last_region_end = i + 1
                break
    else:
        for i, line in enumerate(cpp_lines, 1):
            if line.startswith("static App_meta App_class_storage"):
                last_region_end = i
    failed, loose = {}, []
    current = None
    for raw in stderr.splitlines():
        line = raw.strip()
        m = _IN_FUNCTION.search(line)
        if m and ("In member function" in line or "in function" in line or "required from" in line):
            current = m.group(1)
        loc = _LOC.match(line)
        if loc and os.path.basename(loc.group(1)) == main_name:
            ln = int(loc.group(2))
            meth = _method_at(regions, ln) if ln < last_region_end else None
            if meth:
                current = meth
        is_error = " error: " in line or "undefined reference to" in line
        if not is_error:
            continue
        msg = line.split(" error: ", 1)[-1] if " error: " in line else line.split(": ", 1)[-1]
        target = current
        if loc and os.path.basename(loc.group(1)) == main_name:
            ln = int(loc.group(2))
            target = _method_at(regions, ln) if ln < last_region_end else None
        if target in known:
            failed.setdefault(target, msg[:240])
        else:
            loose.append(msg[:240])
    return failed, loose


_CONV_TAG = re.compile(r"\[-W(float-)?conversion\]\s*$")
_CONV_MSG = re.compile(r"conversion from [‘'](.+?)[’'] to [‘'](.+?)[’']")
_PT_ALLOWLIST = os.path.join(os.path.dirname(os.path.abspath(__file__)), "param_types_allowlist.txt")


def _param_types_allowlist():
    """{"Module: ±[Type sel]"} from param_types_allowlist.txt (comments stripped)."""
    out = set()
    try:
        with open(_PT_ALLOWLIST) as f:
            for line in f:
                line = line.split("#", 1)[0].strip()
                if line:
                    out.add(" ".join(line.split()))
    except FileNotFoundError:
        pass
    return out


def conversion_findings(stderr, cpp, main_name, known):
    """{method: message} for every -Wconversion / -Wfloat-conversion warning whose
    location is inside one of the program's smoke methods.

    A route whose declared param_types names a type the C++ accepts only through an
    implicit arithmetic conversion — `Float` over an int64_t parameter, `Int` over a
    double — compiles, so T5.compile never sees it, and the first program that sends
    it truncates or widens silently. The declared type drives
    the emitted conversion (yeet_arg_float → double), so the mismatch surfaces as a
    g++ conversion warning at the call site in main.cpp. Only locations in main.cpp
    inside a smoke region count; a warning in a runtime header is not the route's."""
    regions = method_regions(cpp)
    out = {}
    for raw in stderr.splitlines():
        line = raw.strip()
        if " warning: " not in line or not _CONV_TAG.search(line):
            continue
        loc = _LOC.match(line)
        if not loc or os.path.basename(loc.group(1)) != main_name:
            continue
        meth = _method_at(regions, int(loc.group(2)))
        if meth not in known or meth in out:
            continue
        m = _CONV_MSG.search(line)
        out[meth] = (f"the C++ takes {m.group(2)} but the declared type converts to {m.group(1)}"
                     if m else line.split(" warning: ", 1)[-1][:200])
    return out


def conversion_pass(job):
    """Second -fsyntax-only run with the conversion warnings on; each hit inside a
    smoke method is a T5.param_types finding (the method stays in the program —
    it compiles; the manifest is what is wrong)."""
    if not job.cpp:
        return
    path = os.path.join(job.dir, "main.cpp")
    with open(path, "w") as f:
        f.write(job.cpp)
    r = subprocess.run(["g++", "-std=c++17", "-fsyntax-only", "-Wconversion", "-Wfloat-conversion",
                        "-Wno-sign-conversion", "main.cpp"] + syntax_flags(job),
                       cwd=job.dir, capture_output=True, text=True, timeout=1800)
    hits = conversion_findings(r.stderr, job.cpp, "main.cpp", job.methods())
    by_method = {it.method: it for it in job.items}
    allow = _param_types_allowlist()
    for meth, msg in sorted(hits.items()):
        it = by_method.get(meth)
        desc = it.desc if it else meth
        if f"{job.mod.name}: {desc}" in allow:
            job.allowlisted_narrowings.append(desc)      # noted, not a finding
            continue
        job.findings.append(("T5.param_types", f"{desc}: {msg}"))


# ── a module's job ────────────────────────────────────────────────────────────

class Job:
    def __init__(self, mod, variant, work, owner_of, prelude):
        self.mod = mod
        self.variant = variant
        self.label = mod.name + (f" ({variant})" if variant else "")
        tag = re.sub(r"\W", "_", (mod.base or mod.key or "m") + (f"_{variant}" if variant else ""))
        self.dir = os.path.join(work, "smoke_" + tag)
        self.target = "smoke_" + tag
        visible = lambda t: t in prelude or owner_of(t) is not None
        self.items, self.skipped, self.findings = plan(mod, visible)
        self.n_selectors = sum(1 for b, _ in mod.selectors() if not b.get("doc_only"))
        self.n_properties = sum(len(p) for p in mod.properties.values())
        names = set()
        for it in self.items:
            names |= it.types
        self.import_lines = imports_for(names, owner_of, prelude)
        self.failed = []                 # (item, rule, message)
        self.allowlisted_narrowings = []  # T5.param_types hits excused by param_types_allowlist.txt
        self.module_error = None
        self.cg = self.cpp = None
        self.linked = False
        self.entry = self._layout()

    def _layout(self):
        """The project to build: main.yeet, and, when the module is a project's
        (a wad's or an app's), a copy of its extern/ as this project's own,
        under the project's namespace (imports step 3-10)."""
        os.makedirs(self.dir, exist_ok=True)
        ns = "Smoke.Native"
        if self.mod.origin == "wad":
            root = nc.wad_root(self.mod.dir)
            if root:
                try:
                    with open(os.path.join(root, "yeet.json")) as f:
                        ns = json.load(f).get("namespace") or ns
                except (OSError, ValueError, AttributeError):
                    pass
            dest = os.path.join(self.dir, "extern")
            if not os.path.isdir(dest):
                shutil.copytree(self.mod.dir, dest)
        with open(os.path.join(self.dir, "yeet.json"), "w") as f:
            json.dump({"name": "smoke", "namespace": ns}, f)
        return os.path.join(self.dir, "main.yeet")

    def methods(self):
        return {it.method for it in self.remaining()}

    def remaining(self):
        dead = {it.method for it, _, _ in self.failed}
        return [it for it in self.items if it.method not in dead]

    def fail(self, method, rule, msg):
        """Record a method's failure; a mutating send to a value-type parameter is
        retried on a local copy first (it stays in the program).

        Such a send is now rejected at the yeetc stage by the value-param
        read-only-view diagnostic (T5.codegen), before any C++ is produced. It
        previously surfaced only as a g++ const-qualifier failure (T5.compile) —
        and for an untyped Array parameter not even that, since the smoke method
        was an uninstantiated template whose body g++ never checked. Both messages
        mean the same thing, 'a mutating selector sent to a const value receiver',
        so both drive the copy retry; the diagnostic just catches it earlier and
        more completely."""
        it = next(i for i in self.items if i.method == method)
        _mutates_const_value = it.value_receiver and (
            (rule == "T5.compile" and "discards qualifiers" in msg)
            or (rule == "T5.codegen" and "value-typed parameter is a read-only view" in msg))
        if _mutates_const_value:
            if it.retry_on_copy():
                return
            rule = "T5.const"
        if it.on_copy:
            msg += " (sent to a local copy)"
        self.failed.append((it, it.rule or rule, msg))

    def on_copy(self):
        """The sends that compiled once retried on a local copy."""
        dead = {it.method for it, _, _ in self.failed}
        return [it.desc for it in self.items if it.on_copy and it.method not in dead]

    def write(self, items=None):
        text, spans = program_text(self.mod, self.remaining() if items is None else items, self.import_lines)
        with open(self.entry, "w") as f:
            f.write(text)
        return spans

    def generate(self):
        """Transpile, dropping each method codegen rejects. Sets cg and cpp."""
        for _ in range(len(self.items) + 2):
            spans = self.write()
            cg, cpp, err = transpile(self.entry, headless=bool(self.variant))
            if err is None:
                self.cg, self.cpp = cg, cpp
                return True
            kind, line, msg = err
            meth = None
            if line:
                meth = next((m for m, (a, b) in spans.items() if a <= line <= b), None)
            if meth is None and kind in ("codegen", "crash"):
                meth = self._bisect(kind)
            if meth is None:
                self.module_error = f"{kind}: {msg}"
                return False
            self.fail(meth, "T5.codegen", msg)
        self.module_error = "codegen keeps failing"
        return False

    def _bisect(self, kind):
        """The one method a line-less codegen failure comes from, by halving."""
        cand = self.remaining()
        while len(cand) > 1:
            half = cand[:len(cand) // 2]
            self.write(half)
            _, _, err = transpile(self.entry, headless=bool(self.variant))
            if err is not None:
                cand = half
                continue
            other = cand[len(cand) // 2:]
            self.write(other)
            _, _, err = transpile(self.entry, headless=bool(self.variant))
            if err is None:
                return None              # fails only in combination
            cand = other
        return cand[0].method if cand else None


def syntax_flags(job):
    flags = ["-I" + d for d, _ in nc.builtin_dirs()] + ["-I" + nc.STB]
    if job.mod.origin == "wad" and job.cg is not None:
        for ext in getattr(job.cg, "_external_modules", []):
            if ext.get("extern_dir"):
                flags.append("-I" + ext["extern_dir"])
    if any(m.needs_ui_libs() for m in _closure(job)):
        flags.append("-I/usr/local/include/blend2d")
        if os.path.exists("/usr/include/xcb/xinput.h"):
            flags.append("-DHAVE_XCB_XINPUT")
    return flags


_PLATFORM_MODS = None


def _closure(job):
    """The modules a job's program can reach through imports and build.dependencies."""
    global _PLATFORM_MODS
    if _PLATFORM_MODS is None:
        _PLATFORM_MODS = nc.platform_modules()
    by_lib = {m.cpp.get("lib"): m for m in _PLATFORM_MODS + [job.mod]}
    todo, seen = [job.mod], []
    paths = {l.split(":")[0].split()[1] for l in job.import_lines}
    todo += [m for m in _PLATFORM_MODS if m.path in paths]
    while todo:
        m = todo.pop()
        if m in seen:
            continue
        seen.append(m)
        todo += [by_lib[d] for d in m.build.get("dependencies") or [] if d in by_lib]
    return seen


def compile_only(job):
    """g++ -fsyntax-only the monolithic C++, dropping each method it rejects."""
    for _ in range(MAX_ROUNDS):
        path = os.path.join(job.dir, "main.cpp")
        with open(path, "w") as f:
            f.write(job.cpp)
        r = subprocess.run(["g++", "-std=c++17", "-fsyntax-only", "main.cpp"] + syntax_flags(job),
                           cwd=job.dir, capture_output=True, text=True, timeout=1800)
        if r.returncode == 0:
            return True
        failed, loose = attribute(r.stderr, job.cpp, "main.cpp", job.methods())
        if not failed:
            job.module_error = "doesn't compile: " + "; ".join(loose[:3] or [t3.first_errors(r.stderr)])
            return False
        for meth, msg in failed.items():
            job.fail(meth, "T5.compile", msg)
        if not job.generate():
            return False
    job.module_error = "still doesn't compile after dropping the failing sends"
    return False


# ── R5: how a handle behaves once closed ──────────────────────────────────────

def handle_plans(mod):
    """For each `handle` type of the module: (type, opener selector or None,
    [(selector, param types)] to send once it is closed, [selectors left out])."""
    out = []
    for tname, t in sorted(mod.types.items()):
        if not isinstance(t, dict) or t.get("form") != "handle":
            continue
        opener, uses, left_out = None, [], []
        for b, s in mod.selectors():
            if b.get("receiver_type") != tname or b.get("doc_only"):
                continue
            sel = s.get("selector") or ""
            if b.get("receiver_form") == "static":
                if opener is None and ":" not in sel and s.get("returns") == tname:
                    opener = sel
                continue
            if sel == "close":
                continue
            pts = s.get("param_types") or []
            special = [k for k, _ in SPECIAL if s.get(k) not in (None, [], {})]
            if special or len(pts) != sel.count(":") or any(p not in ZERO for p in pts):
                left_out.append(sel)
                continue
            uses.append((sel, pts))
        out.append((tname, opener, uses, left_out))
    return out


def behaviour_program(mod, tname, opener, uses):
    """A program that opens a handle, closes it twice, then sends it each of
    `uses`, printing what happened: `R5 <i> closed|returned|other <message>`."""
    lines = [f"// T5's R5 behaviour check for {mod.name}'s {tname} (transpiler/tools/gen_native_smoke.py)", "",
             f"import {mod.path}: {tname};", "", "class App {", "    + (void) main {",
             "        ConsoleStream out = [Console stdout];",
             f"        {tname} h = [{tname} {opener}];",
             "        if (h) {", '            [out writeLine:"R5 opened"];', "        }",
             "        [h close];", "        [h close];", '        [out writeLine:"R5 closed twice"];']
    for i, (sel, pts) in enumerate(uses):
        call = f"[App u{i}:h" + "".join(f" a{k + 1}:{ZERO[p]}" for k, p in enumerate(pts)) + "]"
        lines += ["        try {", f"            {call};", f'            [out writeLine:"R5 {i} returned"];',
                  "        } catch:(HandleClosedException)e {", f'            [out writeLine:"R5 {i} closed"];',
                  "        } catch:(Exception)e {", f'            [out writeLine:("R5 {i} other " ++ e.message)];',
                  "        }"]
    lines += ['        [out writeLine:"R5 done"];', "    }"]
    for i, (sel, pts) in enumerate(uses):
        params = [("h", tname)] + [(f"a{k + 1}", p) for k, p in enumerate(pts)]
        lines += [f"    + (void) {_header(f'u{i}', params)} {{",
                  f"        {_send('h', sel, [f'a{k + 1}' for k in range(len(pts))])};", "    }"]
    return "\n".join(lines + ["}", ""])


class BehaviourJob:
    """One handle type's R5 behaviour check: a program built against the SDK and run."""

    def __init__(self, mod, tname, opener, uses, work):
        self.mod, self.tname, self.opener, self.uses = mod, tname, opener, uses
        tag = re.sub(r"\W", "_", f"{mod.base or mod.key}_{tname}_r5")
        self.dir = os.path.join(work, "smoke_" + tag)
        self.target = "smoke_" + tag
        self.cg = None
        self.error = None
        self.result = None           # (returncode, stdout, stderr)
        shim = Job.__new__(Job)      # the project layout is a Job's (the module's extern/ its own)
        shim.mod, shim.dir = mod, self.dir
        self.entry = Job._layout(shim)
        with open(self.entry, "w") as f:
            f.write(behaviour_program(mod, tname, opener, uses))

    def generate(self):
        cg, _cpp, err = transpile(self.entry)
        if err is not None:
            self.error = f"the check program doesn't transpile: {err[0]}: {err[2]}"
            return False
        self.cg = cg
        return True

    def findings(self):
        """[detail] of what went wrong, and a note on what was checked."""
        if self.error:
            return [self.error], None
        rc, out, err = self.result
        lines = out.splitlines()
        found = []
        if "R5 closed twice" not in lines:
            found.append(f"{self.tname}: closing it twice isn't harmless "
                         f"(exit {rc}{': ' + ' '.join(err.split())[-200:] if err.strip() else ''})")
        else:
            outcome = {}
            for line in lines:
                m = re.match(r"R5 (\d+) (closed|returned|other)(?: (.*))?$", line)
                if m:
                    outcome[int(m.group(1))] = (m.group(2), m.group(3) or "")
            for i, (sel, _pts) in enumerate(self.uses):
                what, msg = outcome.get(i, ("crashed", ""))
                if what == "other":
                    found.append(f"{self.tname}: after close, {sel} throws another exception ({msg}), "
                                 "not HandleClosedException")
                elif what == "crashed":
                    found.append(f"{self.tname}: after close, {sel} ends the program "
                                 f"(exit {rc}{': ' + ' '.join(err.split())[-200:] if err.strip() else ''})")
                    break
            if self.uses and not any(o[0] == "closed" for o in outcome.values()) and not found:
                found.append(f"{self.tname}: none of {', '.join(s for s, _ in self.uses)} refuses a closed "
                             "handle (R5: use after close throws HandleClosedException)")
        opened = "R5 opened" in lines
        note = (f"{self.mod.name}'s {self.tname}: opened with [{self.tname} {self.opener}]"
                + ("" if opened else " (it didn't open: checked closed from the start)")
                + f", closed twice, then sent {len(self.uses)} selector{'s' if len(self.uses) != 1 else ''}")
        return found, note


# ── against the SDK: one CMake configure for every module, then compile and link ──

def sdk_build(jobs, sdk, work, workers):
    top = os.path.join(work, "cmake")
    os.makedirs(top, exist_ok=True)
    for j in jobs:
        d = os.path.join(top, j.target)
        os.makedirs(d, exist_ok=True)
        with open(os.path.join(d, "main.cpp"), "w") as f:
            f.write(j.cg.generate_app_main())
        j.cg.emit_app_cmake(d, sdk)
    with open(os.path.join(top, "CMakeLists.txt"), "w") as f:
        f.write("cmake_minimum_required(VERSION 3.16)\nproject(yeet_native_smoke CXX)\n")
        for j in jobs:
            f.write(f"add_subdirectory({j.target})\n")
    bdir = os.path.join(top, "build")
    r = subprocess.run(["cmake", "-S", top, "-B", bdir, "-DCMAKE_BUILD_TYPE=Debug",
                        "-DCMAKE_EXPORT_COMPILE_COMMANDS=ON"], capture_output=True, text=True, timeout=900)
    if r.returncode != 0:
        tail = " ".join((r.stderr or r.stdout).split())[-400:]
        for j in jobs:
            if isinstance(j, BehaviourJob):
                j.error = f"cmake configure failed: {tail}"
            else:
                j.module_error = f"cmake configure failed: {tail}"
        return
    with open(os.path.join(bdir, "compile_commands.json")) as f:
        commands = json.load(f)

    def behaviour(j, d, mine, link_txt):
        for c in mine:
            cmd = shlex.split(c["command"]) if "command" in c else c["arguments"]
            rc = subprocess.run(cmd, cwd=c["directory"], capture_output=True, text=True, timeout=1800)
            if rc.returncode != 0:
                j.error = "the check program doesn't compile: " + t3.first_errors(rc.stderr)
                return
        with open(link_txt) as f:
            link = f.read().strip()
        rc = subprocess.run(link, shell=True, cwd=d, capture_output=True, text=True, timeout=900)
        if rc.returncode != 0:
            j.error = "the check program doesn't link: " + " ".join(rc.stderr.split())[-300:]
            return
        try:
            run = subprocess.run([os.path.join(d, j.target)], cwd=d, capture_output=True, text=True, timeout=120)
            j.result = (run.returncode, run.stdout, run.stderr)
        except subprocess.TimeoutExpired:
            j.error = "the check program didn't finish in 120 s"

    def one(j):
        d = os.path.join(bdir, j.target)
        mine = [c for c in commands if os.path.realpath(c["directory"]) == os.path.realpath(d)]
        link_txt = os.path.join(d, "CMakeFiles", f"{j.target}.dir", "link.txt")
        if isinstance(j, BehaviourJob):
            return behaviour(j, d, mine, link_txt)
        for _ in range(MAX_ROUNDS):
            main_cpp = j.cg.generate_app_main()
            with open(os.path.join(top, j.target, "main.cpp"), "w") as f:
                f.write(main_cpp)
            ok, failed, loose, stage = True, {}, [], "T5.compile"
            for c in mine:
                cmd = shlex.split(c["command"]) if "command" in c else c["arguments"]
                rc = subprocess.run(cmd, cwd=c["directory"], capture_output=True, text=True, timeout=1800)
                if rc.returncode != 0:
                    ok = False
                    f2, l2 = attribute(rc.stderr, main_cpp, "main.cpp", j.methods())
                    failed.update(f2)
                    loose += l2 or ([] if f2 else [t3.first_errors(rc.stderr)])
            if ok:
                with open(link_txt) as f:
                    link = f.read().strip()
                rc = subprocess.run(link, shell=True, cwd=d, capture_output=True, text=True, timeout=900)
                if rc.returncode == 0:
                    j.linked = True
                    return
                stage = "T5.link"
                failed, loose = attribute(rc.stderr, main_cpp, "main.cpp", j.methods())
                if not failed and not loose:
                    loose = [" ".join(rc.stderr.split())[-300:]]
            if not failed:
                j.module_error = ("doesn't link: " if stage == "T5.link" else "doesn't compile: ") + "; ".join(loose[:3])
                return
            for meth, msg in failed.items():
                j.fail(meth, stage, msg)
            if not j.generate():
                return
        j.module_error = "still doesn't build after dropping the failing sends"

    with ThreadPoolExecutor(max_workers=workers) as pool:
        list(pool.map(one, jobs))


# ── the run ───────────────────────────────────────────────────────────────────

def run(dirs, args=None):
    rep = nc.Report(TOOL, TITLE, RULES)
    sdk = getattr(args, "sdk", None)
    only = set(getattr(args, "module", None) or [])
    keep = getattr(args, "keep", None)
    workers = getattr(args, "jobs", None) or max(2, os.cpu_count() or 2)
    mods, errors = nc.load_modules(dirs)
    for d, fname, msg in errors:
        rep.skip(f"{nc.directory_label(d)}/{fname}", f"not valid JSON ({msg})")
    if only:
        mods = [m for m in mods if m.path in only or m.key in only]
    yeetc = _driver()
    with contextlib.redirect_stderr(io.StringIO()):          # the lexer announces itself
        reg = yeetc._platform_registry()
    wad_dirs = sorted({m.dir for m in mods if m.origin == "wad"})
    unloadable = None            # why no build can load the wads' modules (imports step 3-11)
    if wad_dirs:
        try:
            reg = reg.with_extern_dirs(wad_dirs)
        except ValueError as e:  # a module or an export provided twice (T2: R0.unique)
            unloadable = str(e)
    prelude = set(reg.prelude)

    def owner_of(name):
        m = reg.owner.get(name)
        return m.path if m is not None and m.path and m is not reg.core else None

    ui_ok = t3.has_ui_deps()
    work = keep or tempfile.mkdtemp(prefix="yeet_t5_")
    os.makedirs(work, exist_ok=True)
    try:
        jobs = []
        for mod in mods:
            rep.checked.append(mod.name)
            if unloadable and mod.origin == "wad":
                rep.add("T5.module", mod.name, f"no build can load the module: {unloadable}")
                continue
            if mod.needs_ui_libs() and not ui_ok:
                rep.skip(mod.name, "the XCB/Blend2D headers aren't installed")
                continue
            jobs.append(Job(mod, None, work, owner_of, prelude))
            for v in sorted(mod.variants):
                jobs.append(Job(mod, v, work, owner_of, prelude))

        r5_jobs, r5_notes = [], []
        for mod in mods:
            if mod.needs_ui_libs() and not ui_ok or unloadable and mod.origin == "wad":
                continue
            for tname, opener, uses, left_out in handle_plans(mod):
                if not opener:
                    r5_notes.append(f"{mod.name}'s {tname}: not checked (no class method opens it "
                                    "without arguments)")
                elif not sdk:
                    r5_notes.append(f"{mod.name}'s {tname}: not checked (the check runs a program: --sdk)")
                else:
                    r5_jobs.append(BehaviourJob(mod, tname, opener, uses, work))
                if left_out and opener and sdk:
                    r5_notes.append(f"{mod.name}'s {tname}: not sent after close: {', '.join(left_out)} "
                                    "(arguments T5 can't make)")
        for j in jobs + r5_jobs:
            j.generate()
        ready = [j for j in jobs if j.cg is not None]
        # With an SDK every program links, a variant's (UI's headless) against
        # the SDK's variant library, which the app CMakeLists selects for a
        # headless program (COMPILE_REUSE W3).
        link_jobs = [j for j in ready if sdk]
        syntax_jobs = [j for j in ready if j not in link_jobs]
        sdk_jobs = link_jobs + [j for j in r5_jobs if j.cg is not None]
        if sdk_jobs:
            sdk_build(sdk_jobs, sdk, work, workers)
        with ThreadPoolExecutor(max_workers=workers) as pool:
            list(pool.map(compile_only, syntax_jobs))
        # §9: the declared-type-vs-C++ conversion pass, on every job that produced C++
        with ThreadPoolExecutor(max_workers=workers) as pool:
            list(pool.map(conversion_pass, [j for j in jobs if not j.module_error]))
        totals = Counter()
        coverage = {}
        copies = []
        for j in jobs:
            for rule, detail in j.findings:
                rep.add(rule, j.mod.name, (f"({j.variant}) " if j.variant else "") + detail)
            for it, rule, msg in j.failed:
                rep.add(rule, j.mod.name, (f"({j.variant}) " if j.variant else "") + f"{it.desc}: {msg}")
            if j.module_error:
                rep.add("T5.module", j.mod.name, (f"({j.variant}) " if j.variant else "") + j.module_error)
            sends = [i for i in j.items if i.kind != "export"]
            dead = {it.method for it, _, _ in j.failed}
            ok = 0 if j.module_error else sum(1 for i in sends if i.method not in dead)
            reasons = Counter(r for _, r in j.skipped)
            on_copy = [] if j.module_error else j.on_copy()
            coverage[j.label] = {"selectors": j.n_selectors, "properties": j.n_properties, "sent": len(sends),
                                 "built": ok, "linked": bool(j.linked), "not_exercised": dict(reasons),
                                 "on_copy": on_copy}
            if j.allowlisted_narrowings and not j.variant:
                copies_note = ", ".join(f"{j.mod.name}: {d}" for d in j.allowlisted_narrowings)
                rep.note(f"T5.param_types allowlisted (param_types_allowlist.txt): {copies_note}")
            if not j.variant:
                totals["routed"] += j.n_selectors + j.n_properties
                totals["built"] += ok
                totals["failed"] += len([1 for it, _, _ in j.failed if it.kind != "export"])
                for r, c in reasons.items():
                    totals["skip: " + r] += c
                copies += [f"{j.mod.name}: {d}" for d in on_copy]
        rep.data["coverage"] = coverage
        how = "compiled and linked against the SDK" if sdk else "compiled (g++ -fsyntax-only)"
        rep.note(f"{totals['routed']} routed selectors and properties: {totals['built']} {how}, "
                 f"{totals['failed']} failed"
                 + "".join(f", {c} not exercised ({r[6:]})" for r, c in sorted(totals.items()) if r.startswith("skip: ")))
        if copies:
            rep.note(f"{len(copies)} mutating send{'s' if len(copies) != 1 else ''} to a value-type parameter "
                     f"(a const reference) {'were' if len(copies) != 1 else 'was'} sent to a local copy: "
                     + ", ".join(copies))
        if any(j.variant for j in jobs):
            rep.note("variants (UI headless) are " + ("linked against the SDK's variant library" if sdk
                                                      else "compiled only (no --sdk)"))
        for j in r5_jobs:
            found, note = j.findings()
            for detail in found:
                rep.add("R5.behaviour", j.mod.name, detail)
            if note:
                rep.note("R5 behaviour: " + note)
        for n in r5_notes:
            rep.note("R5 behaviour: " + n)
        if not r5_jobs and not r5_notes:
            rep.note("R5 behaviour: no handle types")
    finally:
        if not keep:
            shutil.rmtree(work, ignore_errors=True)
    return rep


if __name__ == "__main__":
    sys.exit(nc.main_for(run, __doc__.split("\n\n")[0], [
        (("--sdk",), {"help": "an installed SDK: compile and link each program against it"}),
        (("--module", "-m"), {"action": "append", "help": "only this module (its path or key); repeatable"}),
        (("--keep",), {"help": "build in this directory and keep it"}),
        (("--jobs", "-j"), {"type": int, "help": "parallel compiles (default: the CPU count)"}),
    ]))
