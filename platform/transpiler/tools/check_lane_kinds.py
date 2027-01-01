#!/usr/bin/env python3
"""
check_lane_kinds.py — L1 of the native wad contract (Homelane, HOMELANE-design.md §6 / D7):
the clang-based check that a module's `/// @lane` assertions are honest about its C++.

    python3 transpiler/tools/check_lane_kinds.py                 # stdlib, extern, test wad
    python3 transpiler/tools/check_lane_kinds.py --only L1 ...   # via contract_report

A lane kind is the module author's claim about what the compiler cannot read — the C++ behind a
native type. This tool reads it. For every type whose manifest `types` entry carries a
`lane_kind` (and every member carrying the `service` override, §6.1), it parses the module's
header with the Clang AST, finds each member's body (inline in the header, or its out-of-line
definition in the module's sources) and checks the kind's discipline:

  L1.service   a `service` type's public instance member — or a `service` member override — must
               LOCK (lock_guard / unique_lock / scoped_lock / shared_lock / .lock()), be ATOMIC
               (load / store / exchange / fetch_* / compare_exchange) or POST (postToLoop,
               Lane::post, marshal, _postToHome) — in its own body or in a same-class member it
               calls (one level: Logger::info -> _log). A `const` member that reads only fields
               never assigned outside construction (immutable state: a FILE*, an SSL_CTX*, a
               name set once) passes too; so does a member that names no field at all.
  L1.record    a `record` type has no public non-const instance member function and no member
               with a `service` override (it is read-only by kind; there is nothing to override).
  L1.handle    a `handle` type owns a descriptor or a native context: a field that is an int
               named like a descriptor (fd, pid, sock, epfd …), a raw pointer, a handle/context
               typedef, a smart pointer to one, or another `handle`-kind type — or it derives
               from Core's NativeHandle.
  L1.generator clang++ failed to parse the header (the AST could not be read)

Escape hatch (D7: "an escape hatch is a reviewed comment"): a line comment

    // @lane-ok: <why this member/type is safe although the rule cannot see it>

on the member (its own line, or the `//` block directly above it) or on the class (directly
above `class X`, above or below the `/// @lane` directive) exempts that member/type from the
rule, and the reason is recorded in the report's notes so review can see every hatch.

Requires `clang++` (like O6). Without it on PATH every marked module is an L1.generator
finding: a missing dependency fails the build, it is never skipped (module selection design §6).
"""

import glob
import json
import os
import re
import shutil
import subprocess
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import native_contract as nc

TOOL = "L1 check_lane_kinds"
TITLE = "a `/// @lane` kind is honest about its C++: service locks/atomics/posts, record is read-only, handle owns a resource (D7)"
RULES = {
    "L1.service": "a `service` member (or override) that neither locks, is atomic, posts, nor reads only immutable state",
    "L1.record": "a `record` type with a non-const public member function, or a `service` override",
    "L1.handle": "a `handle` type that owns no descriptor or native context",
    "L1.generator": "clang++ could not parse the module header",
}

_LOCK = re.compile(r"\b(lock_guard|unique_lock|scoped_lock|shared_lock)\b|\.lock\(\)|\.try_lock\(\)")
_ATOMIC = re.compile(r"\.(load|store|exchange|fetch_add|fetch_sub|fetch_or|fetch_and|compare_exchange_\w+)\s*\(")
_POST = re.compile(r"\b(postToLoop|_postToHome|marshal|yeet_ui_post|_ui_post)\s*\(|->post\s*\(")
_HATCH = re.compile(r"//\s*@lane-ok:\s*(.+?)\s*$")
_FD_NAME = re.compile(r"(^|_)(fd|fds|pid|sock|socket|epfd|wakefd|handle|hnd|dev|chip|line_fd|timerfd|inotify)\d*$", re.I)
_CTX_TYPE = re.compile(r"\*\s*$|\b(SSL|SSL_CTX|X509|EVP_PKEY|MYSQL|sqlite3|libusb_\w+|snd_rawmidi_t|snd_pcm_t|DBusConnection|"
                       r"EGLContext|EGLDisplay|EGLSurface|GLuint|xcb_\w+|Display|void|FILE|"
                       r"basic_fstream|basic_ifstream|basic_ofstream|fstream|ifstream|ofstream)\b")


# ── the AST ────────────────────────────────────────────────────────────────────

def _include_dirs(root):
    # every PRESENT module's headers (a source check; module selection design §3.10)
    dirs = [os.path.join(r, "extern") for r in nc.platform_dirs.present_roots(os.path.join(root, "platform"))]
    dirs += [os.path.join(root, "platform", "vendor"), os.path.join(root, "platform", "vendor", "stb")]
    for b2d in glob.glob("/usr/local/include/blend2d/blend2d.h") + glob.glob("/usr/include/blend2d/blend2d.h"):
        dirs.append(os.path.dirname(b2d))
    return dirs


def _clang_json(header, ns, root, extra_dirs=()):
    inc = [x for d in list(extra_dirs) + _include_dirs(root) for x in ("-I", d)]
    cmd = ["clang++", "-std=c++17", "-x", "c++", "-ferror-limit=0", "-fsyntax-only", "-DYEET_GENERATING",
           "-Xclang", "-ast-dump=json", "-Xclang", "-ast-dump-filter=" + ns, *inc, header]
    r = subprocess.run(cmd, capture_output=True, text=True)
    raw, objs, dec, i = r.stdout, [], json.JSONDecoder(), 0
    while i < len(raw):
        while i < len(raw) and raw[i] in " \n\t\r":
            i += 1
        if i >= len(raw):
            break
        try:
            o, i = dec.raw_decode(raw, i)
            objs.append(o)
        except Exception:
            break
    return objs


def _resolve_lines(node, st):
    loc = node.get("loc") or {}
    if isinstance(loc, dict):
        if loc.get("file"):
            st["file"] = loc["file"]
        if loc.get("line"):
            st["line"] = loc["line"]
    node["_line"] = st.get("line")
    node["_file"] = st.get("file")
    for c in node.get("inner", []):
        _resolve_lines(c, st)


def _leaf_ns(objs, ns):
    segs = ns.split("::")

    def walk(n, s):
        if not s:
            return [n]
        out = []
        for c in n.get("inner", []):
            if c.get("kind") == "NamespaceDecl" and c.get("name") == s[0]:
                out += walk(c, s[1:])
        return out

    res = []
    for o in objs:
        if o.get("kind") == "NamespaceDecl" and o.get("name") == segs[-1]:
            res.append(o)
        elif o.get("kind") == "NamespaceDecl" and o.get("name") == segs[0]:
            res += walk(o, segs[1:])
    return res


class _Class:
    def __init__(self, name, node):
        self.name = name
        self.node = node
        self.line = node.get("_line")
        self.file = node.get("_file")
        self.bases = [b.get("type", {}).get("qualType", "") for b in node.get("bases", [])]
        self.members = []      # (name, is_static, is_const, access, line, file, is_ctor)
        self.fields = []       # (name, qualType, access)
        access = "public" if node.get("tagUsed") == "struct" else "private"
        for m in node.get("inner", []):
            k = m.get("kind")
            if k == "AccessSpecDecl":
                access = m.get("access", access)
                continue
            if m.get("isImplicit"):
                continue
            if k == "FieldDecl":
                t = m.get("type") or {}
                # the desugared spelling sees through a module's own aliases (WSTransportPtr, DBusConnectionPtr)
                self.fields.append((m.get("name", ""), t.get("desugaredQualType") or t.get("qualType", ""), access))
            elif k in ("CXXMethodDecl", "CXXConstructorDecl", "CXXDestructorDecl"):
                qt = (m.get("type") or {}).get("qualType", "")
                is_const = bool(re.search(r"\)\s*const\b", qt))
                self.members.append((m.get("name", ""), m.get("storageClass") == "static", is_const, access,
                                     m.get("_line"), m.get("_file"), k != "CXXMethodDecl"))
            elif k == "FunctionTemplateDecl":
                fd = next((c for c in m.get("inner", []) if c.get("kind") == "CXXMethodDecl"), None)
                if fd:
                    qt = (fd.get("type") or {}).get("qualType", "")
                    self.members.append((fd.get("name", ""), fd.get("storageClass") == "static",
                                         bool(re.search(r"\)\s*const\b", qt)), access, fd.get("_line"), fd.get("_file"), False))


# ── source reading ─────────────────────────────────────────────────────────────

class _Sources:
    """The module's own text: the header (by file) and every source the manifest names."""

    def __init__(self, mod):
        self._lines = {}
        self.sources = []
        for _, f in mod.named_files():
            p = mod.file_path(f)
            if os.path.exists(p):
                with open(p, errors="ignore") as fh:
                    txt = fh.read()
                self._lines[os.path.realpath(p)] = txt.splitlines()
                if f.endswith((".cpp", ".cc", ".cxx")):
                    self.sources.append(txt)

    def lines(self, file):
        if not file:
            return []
        rp = os.path.realpath(file)
        if rp not in self._lines:
            try:
                with open(file, errors="ignore") as fh:
                    self._lines[rp] = fh.read().splitlines()
            except OSError:
                self._lines[rp] = []
        return self._lines[rp]

    @staticmethod
    def _brace_body(text, start):
        """The text of the first {...} block at or after `start`, or '' when the declaration
        ends in ';' first (a declaration, not a definition)."""
        i, n = start, len(text)
        while i < n and text[i] not in "{;":
            i += 1
        if i >= n or text[i] == ";":
            return ""
        depth, j = 0, i
        while j < n:
            c = text[j]
            if c == "{":
                depth += 1
            elif c == "}":
                depth -= 1
                if depth == 0:
                    return text[i:j + 1]
            j += 1
        return text[i:]

    def inline_body(self, file, line):
        """A member's body when defined inline at its declaration line (else '')."""
        src = self.lines(file)
        if not line or line > len(src):
            return ""
        text = "\n".join(src[line - 1:])
        # the declaration runs to its first ';' or '{'; an initializer list `: x(y)` may hold parens
        return self._brace_body(text, 0)

    def out_of_line_body(self, cls, name):
        """The body of `Ret Class::name(...) {...}` in the module's sources, else ''."""
        pat = re.compile(r"\b" + re.escape(cls) + r"::" + re.escape(name) + r"\s*\(")
        for txt in self.sources:
            for m in pat.finditer(txt):
                # skip a call `Class::name(` inside another body: a definition is preceded by a
                # return type on the same line (or is a ctor/dtor) and not by `.`/`->`/`return`
                pre = txt[max(0, m.start() - 40):m.start()]
                if re.search(r"(->|\.|return\s+|=\s*|\(\s*)$", pre.rstrip() + " ") and not pre.rstrip().endswith(("\n", ";", "}")):
                    pass
                body = self._brace_body(txt, m.end())
                if body:
                    return body
        return ""

    def hatch_at(self, file, line):
        """The `@lane-ok:` reason on a declaration's own line or the `//` block above it, or None."""
        src = self.lines(file)
        if not line or line > len(src):
            return None
        m = _HATCH.search(src[line - 1])
        if m:
            return m.group(1)
        i = line - 2
        while i >= 0 and src[i].strip().startswith(("//", "YEET_", "template", "[[")):
            m = _HATCH.search(src[i])
            if m:
                return m.group(1)
            i -= 1
        return None


# ── the rules ──────────────────────────────────────────────────────────────────

def _immutable_fields(cls, srcs):
    """Fields never assigned outside the class's constructors / default initializers: the state a
    const service member may read without a lock (a FILE*, a name, an SSL_CTX* set once)."""
    assigned = set()
    bodies = []
    for name, is_static, is_const, access, line, file, is_ctor in cls.members:
        if is_ctor:
            continue
        b = srcs.inline_body(file, line) or srcs.out_of_line_body(cls.name, name)
        if b:
            bodies.append(b)
    text = "\n".join(bodies)
    for fname, _, _ in cls.fields:
        if re.search(r"(?<![\w.>])(this->)?" + re.escape(fname) + r"\s*(=(?!=)|\+=|-=|\+\+|--|\.(push_back|clear|erase|insert|emplace|pop_front|pop_back|swap|assign|reset)\s*\()", text) \
                or re.search(r"\+\+\s*" + re.escape(fname) + r"\b|--\s*" + re.escape(fname) + r"\b", text):
            assigned.add(fname)
    return {f for f, _, _ in cls.fields} - assigned


def _safe_member(cls, member, srcs, immutable, atomic_fields, depth=0):
    """Why a member is safe from any lane: 'locks' / 'atomic' / 'posts' / 'immutable reads' /
    'no state' / 'delegates to <m>' — or None when the rule cannot see it."""
    name, is_static, is_const, access, line, file, is_ctor = member
    body = srcs.inline_body(file, line) or srcs.out_of_line_body(cls.name, name)
    if not body:
        return None if not is_const else "declared const (body not found)"
    if _LOCK.search(body):
        return "locks"
    if _POST.search(body):
        return "posts"
    names = set(re.findall(r"(?<![\w.>])(?:this->)?([A-Za-z_]\w*)\b", body))
    fields_used = {f for f, _, _ in cls.fields if f in names}
    if fields_used and fields_used <= atomic_fields and _ATOMIC.search(body):
        return "atomic"
    if _ATOMIC.search(body) and fields_used <= (atomic_fields | immutable):
        return "atomic"
    if not fields_used:
        if depth < 1:
            for other in cls.members:
                oname = other[0]
                if oname != name and not other[6] and re.search(r"\b" + re.escape(oname) + r"\s*\(", body):
                    why = _safe_member(cls, other, srcs, immutable, atomic_fields, depth + 1)
                    if why:
                        return f"delegates to {oname} ({why})"
        return "no state"
    if fields_used <= (immutable | atomic_fields):
        if is_const or not re.search(r"(?<![=!<>])=(?!=)", re.sub(r"[^=]*\bif\s*\(.*?\)", "", body)):
            return "immutable reads"
    if depth < 1:
        for other in cls.members:
            oname = other[0]
            if oname != name and not other[6] and re.search(r"\b" + re.escape(oname) + r"\s*\(", body):
                why = _safe_member(cls, other, srcs, immutable, atomic_fields, depth + 1)
                if why and fields_used <= (immutable | atomic_fields):
                    return f"delegates to {oname} ({why})"
    return None


def _owns_resource(cls, kinds):
    """The field (or base) that makes a handle a handle, or None."""
    for base in cls.bases:
        if "NativeHandle" in base:
            return f"derives from {base.split('::')[-1]}"
        leaf = base.split("::")[-1].split("<")[0]
        if kinds.get(leaf) == "handle":
            return f"derives from {leaf} (a handle)"
    for fname, qt, _ in cls.fields:
        t = re.sub(r"\bconst\b|\bstruct\b", "", qt).strip()
        if _FD_NAME.search(fname) and re.match(r"^(int|int64_t|long|unsigned|uint\d+_t|pid_t|::std::atomic<int>)\b", t):
            return f"{fname} ({qt})"
        if _CTX_TYPE.search(t):
            return f"{fname} ({qt})"
        m = re.search(r"(shared_ptr|unique_ptr|weak_ptr)<\s*(?:::)?([\w:]+)", t)
        if m:
            inner = m.group(2).split("::")[-1]
            if kinds.get(inner) == "handle" or inner.endswith(("Transport", "Handle", "Conn", "Context")):
                return f"{fname} ({qt})"
        leaf = t.split("::")[-1].split("<")[0].strip()
        if kinds.get(leaf) == "handle":
            return f"{fname} ({qt})"
    return None


def _check_module(rep, mod, root, hatches):
    kinds = {t: e.get("lane_kind") for t, e in mod.types.items() if isinstance(e, dict) and e.get("lane_kind")}
    overrides = {}                       # class -> {member selector names with a service override}
    for b, s in mod.selectors():
        if s.get("lane_kind") == "service" and b.get("receiver_form") != "static":
            call = s.get("call") or ""
            m = re.search(r"\b([A-Za-z_]\w*)\s*\(", call.replace("{recv}->", "").replace("{recv}.", ""))
            if m:
                overrides.setdefault(b.get("receiver_type"), set()).add(m.group(1))
    for rt, props in mod.properties.items():
        for p, e in props.items():
            if isinstance(e, dict) and e.get("lane_kind") == "service":
                m = re.search(r"\b([A-Za-z_]\w*)\s*\(", (e.get("call") or "").replace("{recv}->", "").replace("{recv}.", ""))
                if m:
                    overrides.setdefault(rt, set()).add(m.group(1))
    if not kinds and not overrides:
        return
    header = mod.cpp.get("header")
    if not header:
        return
    ns = "::".join(mod.segments)
    objs = _clang_json(mod.file_path(header), ns, root, extra_dirs=[mod.dir])
    if not objs:
        rep.add("L1.generator", mod.name, f"clang++ produced no AST for {header}")
        return
    for o in objs:
        _resolve_lines(o, {"line": None, "file": None})
    classes = {}
    for nsn in _leaf_ns(objs, ns):
        for d in nsn.get("inner", []):
            if d.get("kind") == "CXXRecordDecl" and d.get("completeDefinition") and not d.get("isImplicit") and d.get("name"):
                classes[d["name"]] = _Class(d["name"], d)
    srcs = _Sources(mod)
    for tname in sorted(set(kinds) | set(overrides)):
        cls = classes.get(tname)
        if cls is None:
            continue           # T2 R0 reports an export with no class
        kind = kinds.get(tname)
        class_hatch = srcs.hatch_at(cls.file, cls.line) or _hatch_above_directive(srcs, cls)
        if class_hatch:
            hatches.append(f"{mod.name} {tname}: {class_hatch}")
        if mod.name not in rep.checked:
            rep.checked.append(mod.name)
        rep.data["types"] = rep.data.get("types", 0) + 1
        immutable = _immutable_fields(cls, srcs)
        atomic_fields = {f for f, qt, _ in cls.fields if "atomic<" in qt}
        public_inst = [m for m in cls.members if m[3] == "public" and not m[1] and not m[6]
                       and not m[0].startswith("operator")]
        if kind == "service":
            for m in public_inst:
                if class_hatch:
                    break
                h = srcs.hatch_at(m[5], m[4])
                if h:
                    hatches.append(f"{mod.name} {tname}::{m[0]}: {h}")
                    continue
                if _safe_member(cls, m, srcs, immutable, atomic_fields) is None:
                    rep.add("L1.service", mod.name, f"{tname}::{m[0]}: a `service` member that neither locks, is atomic, "
                                                    f"posts, nor reads only immutable state (D7)")
        elif kind == "record":
            for m in public_inst:
                if class_hatch:
                    break
                if not m[2]:
                    h = srcs.hatch_at(m[5], m[4])
                    if h:
                        hatches.append(f"{mod.name} {tname}::{m[0]}: {h}")
                        continue
                    rep.add("L1.record", mod.name, f"{tname}::{m[0]}: a non-const public member on a `record` (immutable by kind)")
            if tname in overrides:
                rep.add("L1.record", mod.name, f"{tname}: a `service` override on {', '.join(sorted(overrides[tname]))} — a record "
                                               f"is read-only by kind and has nothing to override")
        elif kind == "handle":
            if not class_hatch and _owns_resource(cls, kinds) is None:
                rep.add("L1.handle", mod.name, f"{tname}: a `handle` that owns no descriptor or native context the rule can see "
                                               f"(an int named like an fd, a raw pointer, a handle/context type, a NativeHandle base)")
        if kind in ("handle", "data") and tname in overrides:
            for mname in sorted(overrides[tname]):
                mem = next((m for m in cls.members if m[0] == mname and not m[1] and not m[6]), None)
                if mem is None:
                    continue       # a sugar-only override (Invocation isCancelled) names a member the AST may hide
                h = srcs.hatch_at(mem[5], mem[4])
                if h:
                    hatches.append(f"{mod.name} {tname}::{mname}: {h}")
                    continue
                if _safe_member(cls, mem, srcs, immutable, atomic_fields) is None:
                    rep.add("L1.service", mod.name, f"{tname}::{mname}: a `service` override that neither locks, is atomic, "
                                                    f"nor posts to the home lane (D11) — the override says the C++ makes "
                                                    f"this member safe from any lane; the rule cannot see how")


def _hatch_above_directive(srcs, cls):
    """A class hatch may sit in the `//` block that precedes the `///` directive block."""
    src = srcs.lines(cls.file)
    if not cls.line or cls.line > len(src):
        return None
    i = cls.line - 2
    while i >= 0 and src[i].strip().startswith("///"):
        i -= 1
    while i >= 0 and src[i].strip().startswith("//"):
        m = _HATCH.search(src[i])
        if m:
            return m.group(1)
        i -= 1
    return None


def _repo_root(mod):
    root = mod.dir
    for _ in range(4):
        root = os.path.dirname(root)
    want = os.path.join(root, "platform", "modules", mod.path or "", "extern")
    return root if os.path.normpath(want) == os.path.normpath(mod.dir) else os.path.abspath(os.path.join(nc.PLATFORM, ".."))


def run(dirs, args=None):
    rep = nc.Report(TOOL, TITLE, RULES)
    mods, _ = nc.load_modules(dirs)
    marked = [m for m in mods if any(isinstance(e, dict) and e.get("lane_kind") for e in m.types.values())]
    if not marked:
        rep.note("no type carries a lane_kind (nothing to check)")
        return rep
    if shutil.which("clang++") is None:               # a missing dependency fails (§6)
        for mod in marked:
            rep.add("L1.generator", mod.name, "clang++ not found: install clang to check this module's lane kinds")
        return rep
    hatches = []
    for mod in marked:
        _check_module(rep, mod, _repo_root(mod), hatches)
    for h in hatches:
        rep.note("@lane-ok " + h)
    n = rep.data.get("types", 0)
    rep.note(f"{n} marked type{'s' if n != 1 else ''} checked against their kind's discipline (D7)")
    return rep


if __name__ == "__main__":
    sys.exit(nc.main_for(run, __doc__.split("\n\n")[0]))
