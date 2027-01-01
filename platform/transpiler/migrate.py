"""migrate.py — `yeet migrate`: rewrite Yeet sources for the imports work (step 1c).

Pass 1 (1c-1), renames:
  * Messaging → ControlBus (imports design §11, Q10):
        MessageBus → ControlBus          MessageBusMessage → ControlBusPacket
        MessageHandler → PacketHandler   Responder → Subscription
    `import Messaging;` → `import ControlBus;`
  * The Net module's key → Sockets: `import Net;` → `import Sockets;`
  * `- (void) handleMessage:(String)t payload:(String)p { … }` becomes
    `- (void) handlePacket:(ControlBusPacket)packet { … }`, with
    `String t = packet.key;` / `String p = packet.payload;` inserted at the top
    of the body for whichever of the two the body uses — the body is unchanged.

Renames apply to code and comments, never inside string literals. A name the
project declares itself (its own `class Responder`) is left alone.

Pass 2 (1c-2; imports v0.14 §11), named imports: every `include` statement is
deleted (M5), and each file gets one `import <namespace>: Names;` per namespace
or module for the types it uses that it neither declares itself nor gets from
the prelude (M1: a sibling in the same folder is imported too). Each name is
resolved to its owning namespace through the build index (M17): the file's own
namespace first, else the one namespace of the build that declares it, else
the native module that exports it; a name several namespaces declare keeps the
file's existing choice, or is left to the author with a note. The list also
carries a `Type+Category` entry for each extension the file's sends reach that
another file declares (M8), found by the receiver pass; an existing entry is
kept while an unresolved send may use it. Unused entries are pruned (D12). A
file an `include` reached that isn't under src/ (or tests/) is no longer part
of any build: migrate says so, and moving it under src/ is the author's call
(§11.2).

Pass 3 (platform modules design v0.1, step P3b), the explicit field names: a
project's yeet.json `dependencies` becomes `wad.dependencies`, and its own
native modules' manifests (extern/manifests/*.manifest.json) get contract
1.1's names — `build.dependencies`, `system_libraries`, `system_headers`,
`native_dependency` (`cmake_variable`, `library_name`, `environment_variable`),
a variant's `system_libraries` — and `"contract": "1.1"`; formatting is kept
(field_names.py). This pass runs first: a build refuses the old spellings, so
the imports pass needs the new ones. With --check, a project whose fields
would change has its imports pass skipped (run without --check first).

Pass 4, method dot forms: a method is sent, never read with a
dot, so `xs.count` becomes `[xs count]` and `x.?name` becomes `[?x name]`
(Bytes and MemoryMap `length` becomes `count`). Which dot names a method is a
fact about types, so the compiler finds the sites (dot_queries.py) — this
pass runs last, on the files the other passes left. With --check it reports
the sites only when no other pass would change the unit.

Usage: yeetc.py migrate [PATH ...] [--check]
  PATH defaults to the project root (nearest yeet.json) or the current
  directory. vendor/ (third-party wads), build/ and dot-directories are skipped.
  --check changes nothing and exits 1 when a file would change.
"""

import glob
import os
import re
import sys

try:
    from . import field_names
except ImportError:
    import field_names

TYPE_RENAMES = {
    "MessageBusMessage": "ControlBusPacket",
    "MessageBus": "ControlBus",
    "MessageHandler": "PacketHandler",
    "Responder": "Subscription",
}
MODULE_RENAMES = {
    "Messaging": "ControlBus",
    "Yeet.Foundation.Messaging": "Yeet.Foundation.ControlBus",
    "Net": "Sockets",
}

CODE, STRING, COMMENT = 0, 1, 2


# ── lexical classes ──────────────────────────────────────────────────────────

def classify(text):
    """Per-character class: CODE, STRING (literal contents, quotes included) or
    COMMENT. Mirrors the lexer: // and /* */ comments, "…" strings with \\
    escapes, $"…" interpolated strings whose {…} parts are code."""
    cls = bytearray(len(text))
    i, n = 0, len(text)
    stack = []          # for $"…{ code }…": brace depth per open interpolation

    def string(i, interp):
        # i is at the opening quote; returns index after the closing quote
        cls[i] = STRING
        i += 1
        while i < n:
            c = text[i]
            if c == "\\" and i + 1 < n:
                cls[i] = cls[i + 1] = STRING
                i += 2
                continue
            if c == '"':
                cls[i] = STRING
                return i + 1
            if interp and c == "{":
                cls[i] = STRING
                j = code(i + 1, until_brace=True)
                if j < n:
                    cls[j] = STRING
                i = j + 1
                continue
            if c == "\n" and not interp:
                cls[i] = STRING
                return i + 1          # unterminated: stop at end of line
            cls[i] = STRING
            i += 1
        return i

    def code(i, until_brace=False):
        depth = 0
        while i < n:
            c = text[i]
            if text.startswith("//", i):
                j = text.find("\n", i)
                j = n if j < 0 else j
                for k in range(i, j):
                    cls[k] = COMMENT
                i = j
                continue
            if text.startswith("/*", i):
                j = text.find("*/", i + 2)
                j = n if j < 0 else j + 2
                for k in range(i, j):
                    cls[k] = COMMENT
                i = j
                continue
            if c == '"':
                i = string(i, False)
                continue
            if c == "$" and i + 1 < n and text[i + 1] == '"':
                cls[i] = STRING
                i = string(i + 1, True)
                continue
            if until_brace:
                if c == "{":
                    depth += 1
                elif c == "}":
                    if depth == 0:
                        return i
                    depth -= 1
            cls[i] = CODE
            i += 1
        return i

    code(0)
    return cls


def _match_brace(text, cls, open_idx):
    depth = 0
    for i in range(open_idx, len(text)):
        if cls[i] != CODE:
            continue
        if text[i] == "{":
            depth += 1
        elif text[i] == "}":
            depth -= 1
            if depth == 0:
                return i
    return -1


# ── declared names (a project's own types are never renamed) ────────────────

_DECL = re.compile(r"\b(?:class|protocol|enum)\s+([A-Z]\w*)")


def declared_names(texts):
    out = set()
    for text in texts:
        cls = classify(text)
        for m in _DECL.finditer(text):
            if cls[m.start()] == CODE:
                out.add(m.group(1))
    return out


# ── : renames ─────────────────────────────────────────────────────────

_HANDLER = re.compile(
    r"handleMessage\s*:\s*\(\s*String\s*\)\s*(\w+)\s+payload\s*:\s*\(\s*String\s*\)\s*(\w+)\s*\{")
_IMPORT = re.compile(r"^([ \t]*import[ \t]+)([A-Za-z_][\w.]*)(?=[ \t]*[:;])", re.M)


def _rewrite_handlers(text, notes):
    cls = classify(text)
    edits = []
    for m in _HANDLER.finditer(text):
        if cls[m.start()] != CODE:
            continue
        topic, payload = m.group(1), m.group(2)
        brace = m.end() - 1
        close = _match_brace(text, cls, brace)
        if close < 0:
            notes.append("unbalanced braces after handleMessage:payload: — left unchanged")
            continue
        body = "".join(ch if cls[brace + 1 + k] == CODE else " "
                       for k, ch in enumerate(text[brace + 1:close]))
        used = [v for v in (topic, payload) if re.search(r"\b%s\b" % re.escape(v), body)]
        pname = "packet"
        while re.search(r"\b%s\b" % pname, body) or pname in (topic, payload):
            pname += "_"
        lets = [f"String {v} = {pname}.{'key' if v == topic else 'payload'};" for v in used]
        header = f"handlePacket:(ControlBusPacket){pname} {{"
        if lets:
            line_start = text.rfind("\n", 0, m.start()) + 1
            indent = re.match(r"[ \t]*", text[line_start:]).group(0)
            nl = text.find("\n", brace)
            if 0 <= nl < close:
                nxt = re.match(r"[ \t]*", text[nl + 1:]).group(0)
                inner = nxt if len(nxt) > len(indent) else indent + "    "
                insert = "".join(f"\n{inner}{s}" for s in lets)
                edits.append((m.start(), m.end(), header + insert))
            else:                                   # one-line body: { stmt; }
                edits.append((m.start(), m.end(), header + " " + " ".join(lets)))
        else:
            edits.append((m.start(), m.end(), header))
    for s, e, r in reversed(edits):
        text = text[:s] + r + text[e:]
    return text, len(edits)


def _rename_words(text, mapping):
    if not mapping:
        return text, 0
    cls = classify(text)
    pat = re.compile(r"\b(" + "|".join(sorted(map(re.escape, mapping), key=len, reverse=True)) + r")\b")
    out, last, count = [], 0, 0
    for m in pat.finditer(text):
        if cls[m.start()] == STRING:
            continue
        out.append(text[last:m.start()])
        out.append(mapping[m.group(1)])
        last = m.end()
        count += 1
    out.append(text[last:])
    return "".join(out), count


def _rename_imports(text):
    cls = classify(text)
    count = 0

    def sub(m):
        nonlocal count
        if cls[m.start(2)] != CODE or m.group(2) not in MODULE_RENAMES:
            return m.group(0)
        count += 1
        return m.group(1) + MODULE_RENAMES[m.group(2)]
    return _IMPORT.sub(sub, text), count


def _rewrite_optional_prefix(text):
    """`recv?.prop` → `recv.?prop`: the optional operator moves in front of the
    member it guards (prefix-`?`). A length-preserving swap of the `?.`
    (QUESTION_DOT) operator to `.?`, in code only. `??.` (null-coalesce then a
    plain dot) is left alone — the leading `??` is consumed whole so its second
    `?` never starts a false `?.` — and strings/comments are untouched."""
    cls = classify(text)
    out, i, n, count = [], 0, len(text), 0
    while i < n:
        if text[i] == '?' and i + 1 < n and text[i + 1] == '?':
            out.append(text[i:i + 2]); i += 2; continue      # `??` consumed whole
        if (text[i] == '?' and i + 1 < n and text[i + 1] == '.'
                and cls[i] == CODE and cls[i + 1] == CODE):
            out.append('.?'); i += 2; count += 1; continue    # `?.` → `.?`
        out.append(text[i]); i += 1
    return "".join(out), count


# TERM-2: the terminal facts and controls moved from the Console singleton to
# the streams they always operated on — every one is per file descriptor. `[Console sel]`
# → `[Console stdout].prop` / `[[Console stdin] sel]`, in code only.
_CONSOLE_STATIC_MOVES = {
    "terminalWidth":  "[Console stdout].width",
    "terminalHeight": "[Console stdout].height",
    "enableRawMode":  "[[Console stdin] enableRawMode]",
    "disableRawMode": "[[Console stdin] disableRawMode]",
}
_CONSOLE_STATIC = re.compile(r"\[\s*Console\s+(terminalWidth|terminalHeight|enableRawMode|disableRawMode)\s*\]")


def _move_console_statics(text):
    cls = classify(text)
    out, last, count = [], 0, 0
    for m in _CONSOLE_STATIC.finditer(text):
        if cls[m.start()] != CODE:
            continue
        out.append(text[last:m.start()]); out.append(_CONSOLE_STATIC_MOVES[m.group(1)])
        last = m.end(); count += 1
    out.append(text[last:])
    return "".join(out), count


def rename_pass(text, declared=frozenset()):
    """-> (new_text, [notes]). Pure function, used by the tests."""
    notes = []
    text, nh = _rewrite_handlers(text, notes)
    if nh:
        notes.append(f"{nh} handleMessage:payload: → handlePacket:")
    text, nc = _move_console_statics(text)
    if nc:
        notes.append(f"{nc} Console terminal static(s) → the stream's ([Console stdout].width, [[Console stdin] enableRawMode], …)")
    text, ni = _rename_imports(text)
    if ni:
        notes.append(f"{ni} import(s) renamed")
    mapping = {k: v for k, v in TYPE_RENAMES.items() if k not in declared}
    text, nw = _rename_words(text, mapping)
    if nw:
        notes.append(f"{nw} name(s) renamed")
    text, nopt = _rewrite_optional_prefix(text)
    if nopt:
        notes.append(f"{nopt} optional access(es) `?.` → `.?`")
    cls = classify(text)
    for m in re.finditer(r"\bhandleMessage\s*:", text):
        if cls[m.start()] == CODE:
            line = text.count("\n", 0, m.start()) + 1
            notes.append(f"line {line}: handleMessage: left as is (not the protocol method shape) — check it by hand")
    return text, notes


# ── : named imports (1c-2) ────────────────────────────────────────────

_PLATFORM_DIR = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
_WRAP = 120


def _parser():
    try:
        from .lexer import Lexer
        from .parser import Parser
    except ImportError:
        from transpiler.lexer import Lexer
        from transpiler.parser import Parser
    return lambda text: Parser(Lexer(text).tokenize()).parse()


def type_refs(program):
    """The names a file uses as types (symres.collect_used_types)."""
    try:
        from .symres import collect_used_types
    except ImportError:
        from transpiler.symres import collect_used_types
    return set(collect_used_types(program.declarations))


def needed_imports(program, reg, own, ns_names, own_ns=None, extensions=None, notes=None):
    """{import path: [(name, alias or None)]} for the names `program` uses.
    own: names the file itself declares (no import, M1). ns_names: name ->
    sorted [namespaces of the build that declare it]. own_ns: the file's
    namespace (preferred when it declares the name). Existing aliases and
    existing choices between several declaring namespaces are kept.
    extensions: the (namespace, Type, category) triples the file needs as
    `Type+Category` entries (M8); None keeps the file's own entries as they
    are. notes collects what the author has to decide."""
    alias_of = {}                                    # local alias -> (path, canonical)
    chosen = {}                                      # name -> namespace the file already imports it from
    for imp in program.imports:
        path = imp.path or imp.module
        for nm in imp.names:
            if nm.extensions:
                continue
            if nm.alias:
                alias_of[nm.alias] = (path, nm.name)
            elif path in ns_names.get(nm.name, ()):
                chosen[nm.name] = path
    out = {}
    for n in sorted(type_refs(program)):
        if n in alias_of:
            path, canon = alias_of[n]
            mod = reg.module_for(path)
            out.setdefault(mod.path if mod is not None and mod.path else path, []).append((canon, n))
            continue
        if n in own:
            continue
        owners = ns_names.get(n)
        if isinstance(owners, str):
            owners = [owners]
        if owners:
            if own_ns is not None and own_ns in owners:
                ns = own_ns
            elif n in chosen:
                ns = chosen[n]
            elif len(owners) == 1:
                ns = owners[0]
            else:
                if notes is not None:
                    notes.append(f"'{n}' is declared in {', '.join(owners)}: import it from one of them")
                continue
            out.setdefault(ns, []).append((n, None))
            continue
        mod = reg.owner.get(n)
        if mod is not None:
            if mod is reg.core or mod is reg.testing:   # prelude (Testing: under `yeet test`, D9)
                continue
            out.setdefault(mod.path, []).append((n, None))
    if extensions is None:
        extensions = {(imp.path or imp.module, nm.name, nm.category) for imp in program.imports
                      for nm in imp.names if nm.extensions}
    for path, t, cat in extensions:
        out.setdefault(path, []).append((f"{t}+{cat}", None))
    return {p: sorted(set(v)) for p, v in out.items()}


def extension_imports(build, fu):
    """A file's `Type+Category` entries, as the bindings record them
    (fu.ext_imports): (namespace, Type, category) -> the import. The receiver
    pass reads them to pick among several namespaces' extensions with one
    selector on one type, and to gate category visibility (M8)."""
    out = {}
    for imp in fu.program.imports:
        path = imp.path or imp.module
        if path in build.index:
            for nm in imp.names:
                if nm.extensions:
                    out[(path, nm.name, nm.category)] = imp
    return out


def extension_needs(build, fu):
    """The `Type+Category` entries a file of a resolved build needs (M8), as
    (namespace, Type, category): the category of each extension one of its
    sends reaches that another file declares, and each `Type+Category` it
    already has that an unresolved send may use (a selector that namespace
    declares on Type). Needs the receiver pass (fu.sends), run with the file's
    entries (extension_imports). Where several namespaces declare a send's
    extension the file keeps the ones it imports (two clash, and the check
    reports it); with none imported nothing is added — which one is the
    file's choice."""
    world = getattr(build, "world", None)
    needs = set()
    for s in getattr(fu, "sends", []):
        m = s.member
        if m is None or m.kind != "extension" or m.choices:
            continue
        if m.ext is not None and m.ext.file == fu.path:
            continue                                 # declared in this file
        if m.clash:
            for mod in m.clash:
                ext = world.extensions.get((m.owner, s.selector), {}).get(mod) if world else None
                cat = ext.category if ext is not None else (m.ext.category if m.ext is not None else None)
                needs.add((mod, _yeet(m.owner), cat))
        else:
            needs.add((m.module, _yeet(m.owner), m.ext.category if m.ext is not None else None))
    if world is None:
        return needs
    unresolved = {s.selector for s in getattr(fu, "sends", []) if s.member is None}
    for imp in fu.program.imports:
        ns = imp.path or imp.module
        if ns not in build.index:
            continue
        for nm in imp.names:
            if not nm.extensions:
                continue
            # keep an entry an unresolved send may use (a selector the namespace declares on Type)
            if any(ns in world.extensions.get((nm.name, sel), {}) for sel in unresolved):
                needs.add((ns, nm.name, nm.category))
    return needs


# Type names the language itself provides (no module declares them): the
# primitives and collections, and the closure types.
_LANGUAGE_TYPES = frozenset({"Array", "Bool", "Float", "Int", "Map", "Set", "String", "Do", "With", "Entry"})


def _yeet(name):
    try:
        from .qualify import yeet_name
    except ImportError:
        from transpiler.qualify import yeet_name
    return yeet_name(name)


def render_imports(needed):
    lines = []
    for path in sorted(needed):
        names = [n if a is None else f"{n} as {a}" for n, a in needed[path]]
        line = f"import {path}: {', '.join(names)};"
        if len(line) <= _WRAP:
            lines.append(line)
            continue
        cur = f"import {path}: "
        for i, nm in enumerate(names):
            piece = nm + (";" if i == len(names) - 1 else ",")
            if len(cur) + len(piece) > _WRAP and cur.strip() and not cur.endswith(": "):
                lines.append(cur.rstrip())
                cur = "    "
            cur += piece + " "
        lines.append(cur.rstrip())
    return lines


def _statement_spans(text, keyword):
    """(start_line, end_line, trailing) for each `keyword … ;` statement that
    starts a line, 0-based inclusive lines; trailing = text after ';' on its line."""
    cls = classify(text)
    starts = [0]
    for i, ch in enumerate(text):
        if ch == "\n":
            starts.append(i + 1)
    spans = []
    for m in re.finditer(r"(?m)^[ \t]*" + keyword + r"\b", text):
        k = m.end() - len(keyword)
        if cls[k] != CODE:
            continue
        j = k
        while j < len(text) and not (text[j] == ";" and cls[j] == CODE):
            j += 1
        if j >= len(text):
            continue
        a = text.count("\n", 0, k)
        b = text.count("\n", 0, j)
        eol = text.find("\n", j)
        trailing = text[j + 1:(eol if eol >= 0 else len(text))].strip()
        spans.append((a, b, trailing))
    return spans


def include_spans(text):
    """The `include …;` statements of a source text: (start_line, end_line,
    trailing), 0-based, as _statement_spans gives them."""
    return _statement_spans(text, "include")


def strip_includes(text):
    """`text` with every `include …;` statement blanked (the lines stay, so
    line numbers do), and the paths they named. The parser refuses `include`
    since v0.14, so migrate reads a file this way before parsing it."""
    paths = []
    lines = text.split("\n")
    for a, b, _trailing in include_spans(text):
        stmt = "\n".join(lines[a:b + 1])
        m = re.search(r"include\s+([A-Za-z0-9_/]+)\s*;", stmt)
        if m:
            paths.append(m.group(1))
        for i in range(a, b + 1):
            lines[i] = ""
    return "\n".join(lines), paths


def rewrite_imports(text, block):
    """Replace every import statement with `block` (a list of lines) and drop
    every include statement (M5). Blank lines left doubled by a removal are
    collapsed; the rest of the file is untouched."""
    lines = text.split("\n")
    imports = _statement_spans(text, "import")
    includes = include_spans(text)
    dead, comments = set(), []
    for a, b, trailing in sorted(imports + includes):
        dead.update(range(a, b + 1))
        if trailing:
            comments.append(trailing)
    if imports:
        at = imports[0][0]
    else:
        cls = classify(text)
        first = next((i for i, ch in enumerate(text) if cls[i] == CODE and not ch.isspace()), len(text))
        at = text.count("\n", 0, first)
    new_block = comments + list(block)

    out, removed_since_kept = [], False
    for i in range(len(lines) + 1):
        if i == at and new_block:
            out.extend(new_block)
            removed_since_kept = False
            if not imports and i < len(lines) and lines[i].strip():
                out.append("")
        if i == len(lines):
            break
        if i in dead:
            removed_since_kept = True
            continue
        line = lines[i]
        if removed_since_kept and line.strip() == "" and (not out or out[-1].strip() == ""):
            continue          # a removal left two blank lines (or a leading blank) in a row
        removed_since_kept = False
        out.append(line)
    return "\n".join(out)


_REG_CACHE = []


def migrate_source(text, own=()):
    """Migrate one standalone source text (no includes followed): renames, then
    named imports for exactly the types it uses. `own`: extra names the
    surrounding module declares. Used by tests to keep fixtures current."""
    try:
        from .registry import Registry
    except ImportError:
        from transpiler.registry import Registry
    try:
        from .import_check import check
    except ImportError:
        from transpiler.import_check import check
    if not _REG_CACHE:
        _REG_CACHE.append(Registry.for_platform(_PLATFORM_DIR, present=True))   # the source: every present module (§3.10)
    reg = _REG_CACHE[0]
    text, _ = rename_pass(text, frozenset(own))
    stripped, _paths = strip_includes(text)
    program = _parser()(stripped)
    program.imports, _ = check(program.imports, reg, legacy=True)
    declared = {d.name for d in program.declarations
                if type(d).__name__ in ("ClassDecl", "EnumDecl", "ProtocolDecl") and getattr(d, "name", None)}
    return rewrite_imports(text, render_imports(needed_imports(program, reg, declared | set(own), {})))


# ── driver ──────────────────────────────────────────────────────────────────

_SKIP_DIRS = {"vendor", "build", "node_modules", "__pycache__"}


def find_project_root(start):
    d = os.path.abspath(start)
    while True:
        if os.path.isfile(os.path.join(d, "yeet.json")):
            return d
        parent = os.path.dirname(d)
        if parent == d:
            return None
        d = parent


def _walk(d, skip_projects):
    """Every .yeet file under d, but vendor/, build output and hidden folders, and
    extern/interfaces/: those declare a native module's surface for readers and
    the contract tools (T2) and no build compiles them, so they have no imports
    to rewrite, and the names they declare are not the project's (imports step
    3-10, which made a project's own native modules resolve)."""
    out = []
    for root, dirs, names in os.walk(d):
        dirs[:] = sorted(x for x in dirs if x not in _SKIP_DIRS and not x.startswith(".")
                         and not (skip_projects and os.path.isfile(os.path.join(root, x, "yeet.json")))
                         and not (x == "interfaces" and os.path.basename(root) == "extern"))
        out.extend(os.path.join(root, f) for f in sorted(names) if f.endswith(".yeet"))
    return out


def plan(paths):
    """-> [(project_root or None, [files to rewrite])]. A directory with a
    yeet.json is a project; any other directory contributes its projects (each
    sub-directory with a yeet.json) and its loose files, each a script."""
    units, scripts = [], []
    for p in paths:
        p = os.path.abspath(p)
        if os.path.isfile(p):
            if p.endswith(".yeet"):
                root = find_project_root(os.path.dirname(p))
                if root:
                    units.append((root, [p]))
                else:
                    scripts.append(p)
            continue
        if os.path.isfile(os.path.join(p, "yeet.json")):
            units.append((p, _walk(p, skip_projects=True)))
            continue
        scripts.extend(_walk(p, skip_projects=True))
        for root, dirs, _ in os.walk(p):
            dirs[:] = sorted(x for x in dirs if x not in _SKIP_DIRS and not x.startswith("."))
            for x in list(dirs):
                if os.path.isfile(os.path.join(root, x, "yeet.json")):
                    units.append((os.path.join(root, x), _walk(os.path.join(root, x), skip_projects=True)))
    if scripts:
        units.append((None, scripts))
    seen, out = set(), []
    for root, files in units:
        uniq = []
        for f in files:
            r = os.path.realpath(f)
            if r not in seen:
                seen.add(r)
                uniq.append(f)
        if uniq:
            out.append((root, uniq))
    return out


def collect_files(paths):
    return [f for _, files in plan(paths) for f in files]


def build_groups(root, project, src):
    """The builds the toolchain makes for a project: `yeet test` (every
    *Tests.yeet under the tests folder, together), each target / the entry,
    and every other file outside src/ on its own. `src` is the realpath of the
    project's src folder. -> [[entry files]]"""
    import glob
    tests_dir = os.path.join(root, project.get("tests") or "tests")
    tests = sorted(glob.glob(os.path.join(tests_dir, "**", "*Tests.yeet"), recursive=True))
    tests = [t for t in tests if os.path.realpath(t) in {os.path.realpath(f) for f in _walk(root, True)}]
    groups = [tests] if tests else []
    targets = []
    for t in (project.get("targets") or {}).values():
        if isinstance(t, dict) and t.get("input"):
            targets.append(os.path.join(root, t["input"]))
    if project.get("entry"):
        targets.append(os.path.join(root, project["entry"]))
    taken = {os.path.realpath(t) for t in tests}
    for t in targets:
        if os.path.exists(t) and os.path.realpath(t) not in taken:
            taken.add(os.path.realpath(t))
            groups.append([t])
    for f in _walk(root, skip_projects=True):
        r = os.path.realpath(f)
        if r not in taken and not r.startswith(src + os.sep):
            taken.add(r)
            groups.append([f])
    return groups


def _load_project(root):
    import json
    with open(os.path.join(root, "yeet.json"), encoding="utf-8") as f:
        data = json.load(f)
    proj = {"name": os.path.basename(root), "namespace": "", "src": "src"}
    proj.update({k: v for k, v in data.items() if isinstance(v, (str, int, float, bool, list, dict))})
    proj["_project_root"] = root
    proj["_project_file"] = os.path.join(root, "yeet.json")
    return proj


class _ImportsPass:
    """Pass 2 over one unit (a project, or a set of scripts)."""

    def __init__(self, root, texts):
        try:
            from .registry import Registry
            from .resolver import Resolver, ResolveError
            from .import_check import check
            from .ast_nodes import Program
            from .bindings import declared_names as _decl
        except ImportError:
            from transpiler.registry import Registry
            from transpiler.resolver import Resolver, ResolveError
            from transpiler.import_check import check
            from transpiler.ast_nodes import Program
            from transpiler.bindings import declared_names as _decl
        try:
            from .receivers import resolve_build as resolve_receivers
        except ImportError:
            from transpiler.receivers import resolve_build as resolve_receivers
        self.Resolver, self.ResolveError, self.check = Resolver, ResolveError, check
        self.Program, self._decl = Program, _decl
        self.resolve_receivers = resolve_receivers
        self.root, self.texts = root, {os.path.realpath(k): v for k, v in texts.items()}
        self.reg = Registry.for_platform(_PLATFORM_DIR, present=True)   # the source: every present module (§3.10)
        self.parse_text = _parser()
        self.cache, self.bad = {}, {}
        self.included = {}                               # realpath -> include paths the file had

    def parse(self, path):
        real = os.path.realpath(path)
        if real not in self.cache:
            text = self.texts.get(real)
            if text is None:
                with open(real, encoding="utf-8") as f:
                    text = f.read()
            stripped, paths = strip_includes(text)
            self.included.setdefault(real, []).extend(paths)
            try:
                self.cache[real] = self.parse_text(stripped)
            except Exception as e:                       # lexer/parser errors
                self.bad[real] = str(e).splitlines()[0]
                self.cache[real] = self.Program(declarations=[], imports=[])
        return self.cache[real]

    def _entry_groups(self, project, src):
        return build_groups(self.root, project, src)

    def build(self, entries, project, testing=False):
        state = {"reg": self.reg, "build": None}
        issues = {}

        def discovered(build):
            state["build"] = build
            try:
                state["reg"] = self.reg.with_extern_dirs(build.wad_extern_dirs)
            except ValueError:
                pass

        def check(fu):
            new, found = self.check(fu.program.imports, state["reg"], legacy=True,
                                    index=state["build"].index if state["build"] else None)
            fu.program.imports = new
            if found:
                issues.setdefault(fu.real, []).extend(found)
        b = self.Resolver(self.parse, check, on_discovered=discovered,
                          reserved=set(self.reg.owner)).resolve(list(entries), project, testing=testing)
        return b, state["reg"], issues

    def run(self, files):
        """-> {realpath: (new_text or None, [notes])}"""
        results = {}
        project = _load_project(self.root) if self.root else {}
        src = os.path.realpath(os.path.join(self.root, project.get("src") or "src")) if self.root else None
        groups = self._entry_groups(project, src) if self.root else [[f] for f in files]
        per_file = {}
        for group in groups:
            testing = all(g.endswith("Tests.yeet") for g in group)
            try:
                b, reg, issues = self.build(group, project if self.root else {}, testing=testing)
            except self.ResolveError as err:
                for e in group:
                    results.setdefault(os.path.realpath(e), (None, [f"skipped: {err.message} "
                                                                    f"({os.path.relpath(err.path)}:{err.line})"]))
                continue
            try:                                         # attribute extension calls (M8)
                for mod in b.modules:
                    for fu in mod.files:
                        fu.ext_imports = extension_imports(b, fu)
                self.resolve_receivers(b, reg, testing=testing)
                typed = True
            except Exception:
                typed = False
            # name -> the namespaces of this build that declare it (M17)
            ns_names = {}
            for ns, mod in b.index.items():
                for n in self._decl(mod.files):
                    ns_names.setdefault(n, set()).add(ns)
            ns_names = {n: sorted(v) for n, v in ns_names.items()}
            for mod in b.modules:
                if mod.kind == "wad":
                    continue
                for fu in mod.files:
                    exts = extension_needs(b, fu) if typed else None
                    own = self._decl([fu])
                    if fu.real in per_file:
                        # in several builds (a src/ file): it may rely on what any of them declares
                        prev = per_file[fu.real]
                        both = None if prev[4] is None or exts is None else prev[4] | exts
                        merged = dict(prev[2])
                        for n, v in ns_names.items():
                            merged[n] = sorted(set(merged.get(n, ())) | set(v))
                        per_file[fu.real] = (prev[0], prev[1], merged, prev[3], both, prev[5])
                    else:
                        per_file[fu.real] = (fu, reg, ns_names, issues.get(fu.real, []), exts, mod.name)
        for f in files:
            real = os.path.realpath(f)
            if real in results:
                continue
            if real in self.bad:
                results[real] = (None, [f"imports left as is: does not parse ({self.bad[real]})"])
                continue
            if real not in per_file:
                results[real] = (None, ["imports left as is: not reached from any entry file"])
                continue
            fu, reg, ns_names, issues, exts, own_ns = per_file[real]
            if issues:
                results[real] = (None, [f"imports left as is: {i.message} (line {i.line})" for i in issues])
                continue
            notes = []
            own = self._decl([fu])
            needed = needed_imports(fu.program, reg, own, ns_names, own_ns=own_ns, extensions=exts, notes=notes)
            # a name the file uses that nothing in the build declares: an
            # included file that isn't under src/ any more (§11.2)
            for n in sorted(type_refs(fu.program)):
                if n not in own and n not in ns_names and reg.owner.get(n) is None and n not in _LANGUAGE_TYPES \
                        and not any(n == nm.alias for imp in fu.program.imports for nm in imp.names):
                    notes.append(f"'{n}' is used but no namespace of the build declares it"
                                 + (": move the file that declares it under src/ (or tests/)"
                                    if self.included.get(real) else ""))
            text = self.texts[real]
            new = rewrite_imports(text, render_imports(needed))
            if self.included.get(real):
                notes.append(f"{len(self.included[real])} include(s) removed")
            if new != text:
                notes.append("imports rewritten")
            results[real] = (new, notes)
        return results


def fields_pass(root, check=False, out=sys.stdout):
    """Pass 3 over one project: its yeet.json and its extern/manifests/.
    -> (files scanned, files changed or that would change)."""
    todo = []
    pj = os.path.join(root, "yeet.json")
    if os.path.isfile(pj):
        todo.append((pj, field_names.migrate_project_text))
    for mp in sorted(glob.glob(os.path.join(root, "extern", "manifests", "*.manifest.json"))):
        todo.append((mp, field_names.migrate_manifest_text))
    scanned = changed = 0
    for path, rewrite in todo:
        scanned += 1
        with open(path, encoding="utf-8") as fh:
            text = fh.read()
        new, notes = rewrite(text)
        if not notes:
            continue
        changed += 1
        if not check:
            with open(path, "w", encoding="utf-8") as fh:
                fh.write(new)
        print(f"  {'would update' if check else 'updated'} {os.path.relpath(path)}: {'; '.join(notes)}", file=out)
    return scanned, changed


def _dots():
    try:
        from . import dot_queries
    except ImportError:
        import dot_queries
    return dot_queries


def run(paths, check=False, out=sys.stdout, imports=True, dots=True):
    if not paths:
        paths = [find_project_root(os.getcwd()) or os.getcwd()]
    total = changed = 0
    for root, files in plan(paths):
        imports_here = imports
        if root:
            scanned, pending = fields_pass(root, check, out)
            total += scanned
            changed += pending
            if check and pending and imports_here:
                print(f"  note: {os.path.relpath(root)}: the imports pass is skipped until its fields are "
                      f"migrated (run `yeet migrate` without --check)", file=out)
                imports_here = False
        texts = {}
        for f in files:
            with open(f, encoding="utf-8") as fh:
                texts[f] = fh.read()
        total += len(files)
        declared = declared_names(texts.values())
        kept = sorted(n for n in TYPE_RENAMES if n in declared)
        if kept:
            print(f"  note: {os.path.relpath(root) if root else 'these scripts'}: declares "
                  f"{', '.join(kept)} itself; those names are left alone", file=out)
        new_texts, notes = {}, {}
        for f in files:
            new_texts[f], notes[f] = rename_pass(texts[f], declared)
        if imports_here:
            res = _ImportsPass(root, new_texts).run(files)
            for f in files:
                new, more = res.get(os.path.realpath(f), (None, []))
                if new is not None:
                    new_texts[f] = new
                notes[f] = notes[f] + more
        unit_changed = set()
        for f in files:
            rel = os.path.relpath(f)
            warn = [n for n in notes[f] if n.startswith(("line ", "imports left", "skipped", "'"))]
            info = [n for n in notes[f] if n not in warn]
            if new_texts[f] != texts[f]:
                changed += 1
                unit_changed.add(os.path.realpath(f))
                if not check:
                    with open(f, "w", encoding="utf-8") as fh:
                        fh.write(new_texts[f])
                print(f"  {'would update' if check else 'updated'} {rel}: {'; '.join(info)}", file=out)
            for n in warn:
                print(f"  {rel}: {n}", file=out)
        if dots and files:
            if check and unit_changed:
                print(f"  note: {os.path.relpath(root) if root else 'these scripts'}: the method dot-form pass "
                      f"is skipped until the passes above are applied (run `yeet migrate` without --check)", file=out)
            else:
                groups = (build_groups(root, _load_project(root),
                                       os.path.realpath(os.path.join(root, _load_project(root).get("src") or "src")))
                          if root else [[f] for f in files])
                for path, n in sorted(_dots().migrate_unit(root, groups, files, check=check, out=out).items()):
                    if path not in unit_changed:
                        changed += 1
                    print(f"  {'would update' if check else 'updated'} {os.path.relpath(path)}: "
                          f"{n} method dot form{'s' if n != 1 else ''} {'would become' if check else 'now'} "
                          f"sent", file=out)
    verb = "would change" if check else "changed"
    print(f"  migrate: {total} file(s) scanned, {changed} {verb}", file=out)
    return 1 if (check and changed) else 0
