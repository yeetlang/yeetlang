"""
macro_guard.py — a program's names against the C macros of the headers it includes
.

The generated C++ begins with `#include`s: the runtime, the imported modules, and through
them a few hundred system headers. Those define several thousand object- and function-like
macros — `SIGINT`, `EINTR`, `NAN`, `INFINITY`, `INT64_MAX`, `M_PI`, `RAND_MAX`, `BUFSIZ`,
`AF_INET`, `st_atime`, … — and the preprocessor replaces such a word wherever it stands,
whatever it means there. A Yeet class, enum case, selector, property or local of that name
then reached g++ as a number or an expression:

    enum Signal { SIGINT SIGTERM }      ->   "expected identifier before numeric constant"

cpp_names.py renames a fixed handful (`errno`, `EOF`, `NULL`) where the name is a value. A
fixed list cannot keep up with the headers, and a type or an enum case cannot be renamed
without changing what the program prints (`[sig toString]`, a crash report's frame names).

So the set is COMPUTED, from the real headers, and the name is left alone:

  1. the macros this program's include block defines are read from the compiler itself
     (`g++ -dM -E` over the block; cached on disk per compiler, include block and headers);
  2. every identifier of the generated code BELOW the include block that is one of them is
     a name the program brought (the generator's own templates use a known few — PROTECTED);
  3. for each, one `#undef NAME` goes after the last `#include`. The headers have been read
     by then — their inline code and templates were expanded with the macro in place — and
     from there on the word means what the program says. Nothing is renamed, so the
     debugger, crash reports and `toString` show the program's own names.

A program with no such name is emitted exactly as before. A name in PROTECTED that the
program declares as a type, an enum case or a method is refused with a Yeet diagnostic
(the generated code needs that macro); as a local, parameter or property it is renamed by
cpp_names.py as before.

Never raises for an environmental reason: no compiler, an unreadable header, a cache
directory that cannot be written — each simply means no guard, which is the old behaviour.
`YEET_MACRO_GUARD=0` turns it off.
"""

import hashlib
import os
import re
import shutil
import subprocess
import tempfile

# Macros the generated code is known to write BELOW the include block. They are never
# undefined. This list is a floor, not the mechanism: before anything is undefined, every
# word of the generator's own string literals (generator_words) and of the manifests'
# templates (manifest_identifiers) is protected as well, so a macro some template writes is
# kept whether or not anyone remembered to list it here.
PROTECTED = frozenset({"STDERR_FILENO"})

# Manifest fields that are prose, not C++ text.
_DOC_KEYS = frozenset({"description", "comment", "note", "license", "doc", "summary"})

_IDENT = re.compile(r"[A-Za-z_]\w*")
# One alternation, leftmost-first: a comment, a raw string, a string, a character literal —
# each consumed whole — or an identifier, which is the only group that is kept.
_SCAN = re.compile(
    r'//[^\n]*'
    r'|/\*.*?\*/'
    r'|R"([^()\\\s]{0,16})\(.*?\)\1"'
    r'|"(?:\\.|[^"\\\n])*"'
    r"|'(?:\\.|[^'\\\n])*'"
    r'|([A-Za-z_]\w*)',
    re.S)
_DEFINE = re.compile(r"#define\s+([A-Za-z_]\w*)(\([^)]*\))?[ \t]*(.*)")

_memo = {}            # cache key -> {name: body}, or None when the compiler could not say
_protected_memo = {}  # id(registry) -> frozenset


def enabled() -> bool:
    return os.environ.get("YEET_MACRO_GUARD", "").strip().lower() not in ("0", "false", "no", "off")


def _implementation_name(name: str) -> bool:
    """A name the C++ implementation or the Yeet runtime reserves: never the program's."""
    if name.startswith("__") or (len(name) > 1 and name[0] == "_" and name[1].isupper()):
        return True
    return name.startswith(("YEET_", "_yeet", "_YEET"))


def split_include_block(cpp: str):
    """(lines, index one past the last `#include` line) — the include block is everything
    up to and including it; None when the text has no `#include`."""
    lines = cpp.split("\n")
    last = None
    for i, line in enumerate(lines):
        if line.lstrip().startswith("#include"):
            last = i
    return lines, (None if last is None else last + 1)


def body_identifiers(lines) -> set:
    """Every identifier of `lines` that the preprocessor would look at: not one inside a
    comment, a string or character literal, or on a directive line of its own."""
    text = "\n".join("" if line.lstrip().startswith("#") else line for line in lines)
    return {m.group(2) for m in _SCAN.finditer(text) if m.group(2)}


def _cache_dir():
    base = os.environ.get("XDG_CACHE_HOME") or os.path.join(os.path.expanduser("~"), ".cache")
    return os.path.join(base, "yeet", "macros")


def _newest_header_mtime(include_dirs) -> int:
    newest = 0
    for d in include_dirs:
        try:
            with os.scandir(d) as it:
                for e in it:
                    if e.name.endswith((".h", ".hpp")):
                        try:
                            newest = max(newest, e.stat().st_mtime_ns)
                        except OSError:
                            pass
        except OSError:
            pass
    return newest


def _preprocess(compiler, block, include_dirs):
    """{macro name: replacement text} after `block`, or None when it does not preprocess."""
    cmd = [compiler, "-std=c++17", "-dM", "-E", "-x", "c++"] + [f"-I{d}" for d in include_dirs] + ["-"]
    try:
        proc = subprocess.run(cmd, input=block.encode("utf-8"), stdout=subprocess.PIPE,
                              stderr=subprocess.DEVNULL, timeout=120)
    except (OSError, subprocess.SubprocessError):
        return None
    if proc.returncode != 0:
        return None
    table = {}
    for line in proc.stdout.decode("utf-8", "replace").splitlines():
        m = _DEFINE.match(line)
        if m:
            table[m.group(1)] = m.group(3).strip()
    return table or None


def macro_table(include_block: str, include_dirs):
    """The macros defined once `include_block` (the `#` lines of a generated program, up to
    its last `#include`) has been read, as {name: replacement text}; None when the compiler
    is missing or cannot read the headers. A program that includes a header this machine
    lacks (a module whose system library is not installed) falls back to its system and
    runtime includes alone, which is where nearly every such macro comes from."""
    compiler = shutil.which(os.environ.get("YEET_CXX") or "g++")
    if not compiler:
        return None
    include_dirs = [d for d in dict.fromkeys(include_dirs) if d and os.path.isdir(d)]
    try:
        st = os.stat(compiler)
        ident = f"{os.path.realpath(compiler)}:{st.st_mtime_ns}:{st.st_size}"
    except OSError:
        ident = compiler
    key = hashlib.sha256("\0".join(
        [ident, include_block, str(_newest_header_mtime(include_dirs))] + include_dirs
    ).encode("utf-8")).hexdigest()
    if key in _memo:
        return _memo[key]

    path = os.path.join(_cache_dir(), key + ".txt")
    table = None
    try:
        with open(path, encoding="utf-8") as f:
            table = dict(line.rstrip("\n").split("\t", 1) for line in f if "\t" in line)
    except (OSError, ValueError):
        table = None
    if not table:
        table = _preprocess(compiler, include_block, include_dirs)
        if table is None:
            reduced = "\n".join(line for line in include_block.split("\n")
                                if "<" in line or '"yeet_core.h"' in line or not line.lstrip().startswith("#include"))
            if reduced != include_block:
                table = _preprocess(compiler, reduced, include_dirs)
        if table:
            try:
                os.makedirs(os.path.dirname(path), exist_ok=True)
                fd, tmp = tempfile.mkstemp(dir=os.path.dirname(path), suffix=".tmp")
                with os.fdopen(fd, "w", encoding="utf-8") as f:
                    for name in sorted(table):
                        f.write(f"{name}\t{table[name]}\n")
                os.replace(tmp, path)
            except OSError:
                pass
    _memo[key] = table
    return table


def manifest_identifiers(registry) -> frozenset:
    """Every identifier a manifest writes into generated code: the words of its routing
    and property templates (everything but its prose fields)."""
    if registry is None:
        return frozenset()
    cached = _protected_memo.get(id(registry))
    if cached is not None:
        return cached
    words = set()

    def walk(o):
        if isinstance(o, dict):
            for k, v in o.items():
                if isinstance(k, str) and (k in _DOC_KEYS or k.startswith("//")):
                    continue
                walk(v)
        elif isinstance(o, (list, tuple)):
            for v in o:
                walk(v)
        elif isinstance(o, str):
            words.update(_IDENT.findall(o))

    for attr in ("routing", "properties", "enums"):
        walk(getattr(registry, attr, None))
    out = frozenset(words)
    _protected_memo[id(registry)] = out
    return out


_generator_words = None
_GENERATOR_MODULES = frozenset({
    "bandolier.py", "lanes.py", "cpp_names.py", "qualify.py", "line_directives.py",
    "scalar_escape.py", "native_divergence.py", "wad_interface.py", "receivers.py",
})


def generator_words() -> frozenset:
    """Every identifier in a string literal of the generator's own sources (docstrings
    aside): whatever C++ the generator writes that is not the program's name or a
    manifest's template is spelt in one of them. Parsed once and cached on disk against
    the sources' timestamps; only consulted when a program has a candidate collision."""
    global _generator_words
    if _generator_words is not None:
        return _generator_words
    import ast
    here = os.path.dirname(os.path.abspath(__file__))
    # The modules that write C++ text. (Not the debugger, the driver or the tools: their
    # strings never reach a generated program, and protecting their words — the debugger
    # says "SIGINT" to lldb — would refuse names for no reason.)
    files = sorted(f for f in os.listdir(here)
                   if f.endswith(".py") and (f.startswith("codegen") or f in _GENERATOR_MODULES))
    stamp = []
    for f in files:
        try:
            st = os.stat(os.path.join(here, f))
            stamp.append(f"{f}:{st.st_mtime_ns}:{st.st_size}")
        except OSError:
            pass
    key = hashlib.sha256("\0".join(stamp).encode("utf-8")).hexdigest()
    path = os.path.join(_cache_dir(), "generator-" + key + ".txt")
    try:
        with open(path, encoding="utf-8") as fh:
            _generator_words = frozenset(fh.read().split())
            if _generator_words:
                return _generator_words
    except OSError:
        pass
    words = set()
    for f in files:
        try:
            with open(os.path.join(here, f), encoding="utf-8") as fh:
                tree = ast.parse(fh.read())
        except (OSError, SyntaxError, ValueError):
            continue
        docs = set()
        for node in ast.walk(tree):
            body = getattr(node, "body", None)
            if isinstance(node, (ast.Module, ast.ClassDef, ast.FunctionDef, ast.AsyncFunctionDef)) \
                    and body and isinstance(body[0], ast.Expr) and isinstance(body[0].value, ast.Constant):
                docs.add(id(body[0].value))
        for node in ast.walk(tree):
            if isinstance(node, ast.Constant) and isinstance(node.value, str) and id(node) not in docs:
                words.update(_IDENT.findall(node.value))
    _generator_words = frozenset(words)
    try:
        os.makedirs(os.path.dirname(path), exist_ok=True)
        fd, tmp = tempfile.mkstemp(dir=os.path.dirname(path), suffix=".tmp")
        with os.fdopen(fd, "w", encoding="utf-8") as fh:
            fh.write("\n".join(sorted(_generator_words)))
        os.replace(tmp, path)
    except OSError:
        pass
    return _generator_words


def protected_macros(table, registry=None, with_generator=False) -> set:
    """PROTECTED, the manifests' words and (with_generator) the generator's own words that
    are macros, closed over what those macros themselves expand to: undefining a macro a
    kept one is written in terms of would break the kept one where it is used."""
    seed = set(PROTECTED) | set(manifest_identifiers(registry))
    if with_generator:
        seed |= generator_words()
    todo = [n for n in seed if n in table]
    out = set()
    while todo:
        n = todo.pop()
        if n in out:
            continue
        out.add(n)
        todo.extend(w for w in _IDENT.findall(table.get(n, "")) if w in table and w not in out)
    return out


def collisions(cpp: str, include_dirs, registry=None):
    """(names to undefine — sorted; macro names the code below the include block uses and
    that must stay; the macro table) for the generated program `cpp`; ([], set(), None)
    when there is nothing to do or no way to know."""
    if not enabled():
        return [], set(), None
    lines, cut = split_include_block(cpp)
    if cut is None:
        return [], set(), None
    block = "\n".join(line for line in lines[:cut] if line.lstrip().startswith("#"))
    table = macro_table(block, include_dirs)
    if not table:
        return [], set(), None
    keep = protected_macros(table, registry)
    found = {t for t in body_identifiers(lines[cut:])
             if t in table and table[t] != t and not _implementation_name(t)}
    if found - keep:
        # The rare path: a candidate. Now the full protected set, the generator's own words too.
        keep = protected_macros(table, registry, with_generator=True)
    return sorted(found - keep), found & keep, table


def declared_names(program):
    """{name: (line, col)} of everything the program itself names: types, enum cases,
    methods (by their C++ name's parts), properties, parameters, locals, bindings."""
    import dataclasses
    out, seen = {}, set()
    fields = ("name", "param_name", "param2_name", "alias", "binding", "index_name", "setter_param")

    def walk(node, at):
        if isinstance(node, (list, tuple)):
            for item in node:
                walk(item, at)
            return
        if not dataclasses.is_dataclass(node) or isinstance(node, type) or id(node) in seen:
            return
        seen.add(id(node))
        if getattr(node, "line", None):
            at = (node.line, getattr(node, "col", None))     # else: the nearest enclosing position
        kind = type(node).__name__
        if kind not in ("TypeAnnotation", "TypeRefExpr", "IdentifierExpr", "ImportDecl", "ImportName"):
            for f in fields:
                v = getattr(node, f, None)
                if isinstance(v, str) and v:
                    out.setdefault(v.split("::")[-1], at)
            parts = getattr(node, "selector_parts", None)
            if parts and kind in ("MethodDecl", "InitDecl", "ProtocolMethod"):
                out.setdefault("_".join(parts), at)
        for f in dataclasses.fields(node):
            walk(getattr(node, f.name, None), at)

    walk(program, (None, None))
    return out


def guard(cpp: str, include_dirs, registry=None, program=None, error=None) -> str:
    """`cpp` with an `#undef` after its include block for each of the program's names that
    a header defines as a macro. Unchanged when there is none. With `program` and `error`
    (an exception class taking message, line, col, hint=): a name the program declares that
    is a macro the generated code itself needs is refused with a diagnostic instead of
    reaching the C++ compiler."""
    names, kept, _table = collisions(cpp, include_dirs, registry)
    if kept and program is not None and error is not None:
        declared = declared_names(program)
        for n in sorted(kept):
            if n in declared:
                line, col = declared[n]
                raise error(
                    f"'{n}' can't be used as a name here: it is a macro of the C headers that the "
                    f"generated code itself relies on, so it cannot be given to the program",
                    line, col,
                    hint=f"rename it (for example '{n.lower().title().replace('_', '')}' or '{n}_')")
    if not names:
        return cpp
    lines, cut = split_include_block(cpp)
    block = ["",
             "// A name this program uses is also a macro of the headers above. The headers have",
             "// been read; from here on the name is the program's (macro_guard.py)."]
    block += [f"#undef {n}" for n in names]
    return "\n".join(lines[:cut] + block + lines[cut:])
