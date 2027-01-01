"""debug_values.py — a stopped program's variables, as Yeet values (debugger, locals + print).

Design: docs/yeet_debugger_design.md §0.1 (Capabilities, Inspection), §3.1.

The engine (lldb) sees the lowered C++: an `Int` is an `int64_t`, a `String` local
is a `Yeet::Core::Value` (a 16-byte tagged union), an object is a
`std::shared_ptr<Ns::Class>` whose pointee carries runtime fields next to the
class's own, an `Array#Int` is a `std::vector<long>`, a `Map` is a
`Yeet::Core::YeetMap<K, V>` with an insertion-order vector and tombstones. This
module reads those shapes through DAP's `variables` tree and gives back what the
program's author wrote:

    count   Int      3
    name    String   "Ada"
    p       Point    Point {x: 2, y: 5, label: "pt"}
    xs      Array#Int  [1, 2, 3]
    ages    Map      {"ada": 36, "bob": 41}

It reads; it never calls into the program. So what it can show is what is in
memory: a local, `self`, a property path (`p.label`), an element (`[xs get:0]`,
`[ages get:"ada"]`), `.count` of a collection. A message send that computes
something is not evaluated.

Which of a frame's C++ locals are Yeet locals is decided by where each was
declared — the `#line` directives (D1) put a Yeet line on every local a statement
declares:
  * declared on a Yeet line before the one the frame is on: a local, in scope and
    initialised (C++ lists a block's locals from the block's start, constructed or
    not — one declared on a later line is garbage);
  * declared in generated glue: a parameter (the signature line is glue), unless a
    same-named Yeet-line declaration exists — then it is the boxed form of a
    parameter that the prologue unboxed, and the unboxed one is the parameter;
  * named like a codegen temporary (`__yeet_p_n`, `_yeet_frame`, `_ysend3`): never.
"""

import re

from transpiler import cpp_names
from transpiler.debug_dap import DapError

_INT_TYPES = {
    "int64_t", "long", "long long", "int", "short", "int32_t", "int16_t", "int8_t",
    "uint64_t", "unsigned long", "unsigned long long", "unsigned int", "uint32_t",
    "uint16_t", "uint8_t", "size_t", "std::size_t", "ssize_t", "unsigned short",
}
_FLOAT_TYPES = {"double", "float", "long double"}
_HIDDEN = re.compile(r"^(?:__.*|_yeet_.*|_y(?:send|opt|r|a|eet)\d*)$")
_SUFFIX = re.compile(r" @ [^@]+:\d+$")             # lldb-dap's "name @ file:line" for a shadowed name
_SIZE = re.compile(r"size=(\d+)")
_ADDRESS = re.compile(r"0x[0-9a-fA-F]+")



def user_name(cpp: str) -> str:
    """The name the program's author wrote for a C++ identifier: codegen appends `_`
    to a name that is a C++ keyword or in its own `_yeet…` namespace (cpp_names)."""
    if cpp.endswith("_") and cpp_names.safe_name(cpp[:-1]) == cpp:
        return cpp[:-1]
    return cpp


def _hidden(cpp: str) -> bool:
    """A codegen temporary, not a variable of the program's."""
    return user_name(cpp) == cpp and bool(_HIDDEN.match(cpp))


ARRAY_PREVIEW = 8          # elements shown inline
ARRAY_PAGE = 200           # elements fetched for an expanded array
STRING_PREVIEW = 60


# ── C++ type names ──────────────────────────────────────────────────────────
def _clean(cpp: str) -> str:
    """A type without its cv-qualifiers and reference: `const T &` → `T`."""
    t = (cpp or "").strip()
    while True:
        before = t
        for prefix in ("const ", "volatile "):
            if t.startswith(prefix):
                t = t[len(prefix):]
        for suffix in (" const", "&&", "&"):
            if t.endswith(suffix):
                t = t[:-len(suffix)].rstrip()
        if t == before:
            return t


def _template(t: str):
    """`a::b<X, c<Y>>` → ("a::b", ["X", "c<Y>"]); (t, None) when not a template."""
    lt = t.find("<")
    if lt < 0 or not t.endswith(">"):
        return t, None
    args, depth, start = [], 0, lt + 1
    for i in range(lt + 1, len(t) - 1):
        ch = t[i]
        if ch in "<(":
            depth += 1
        elif ch in ">)":
            depth -= 1
        elif ch == "," and depth == 0:
            args.append(t[start:i].strip())
            start = i + 1
    args.append(t[start:len(t) - 1].strip())
    return t[:lt], args


def _is_string(t: str) -> bool:
    return t in ("std::string", "std::__cxx11::string") or t.startswith(("std::basic_string<char", "std::__cxx11::basic_string<char"))


def _pointee(t: str):
    """The class a pointer-like type points at, or None: `std::shared_ptr<T>`, `T *`."""
    head, args = _template(t)
    if args and head in ("std::shared_ptr", "std::__shared_ptr", "std::weak_ptr", "std::__weak_ptr", "std::unique_ptr"):
        return _clean(args[0])
    stripped = t
    while stripped.endswith(("*", " const", "*const")):
        if stripped.endswith("const"):
            stripped = stripped[:-5].rstrip()
        else:
            return _clean(stripped[:-1].rstrip())
    return None


def _is_platform_native(cls: str) -> bool:
    """A class the platform implements in C++ (its fields are C++ internals)."""
    return cls.startswith(("Yeet::", "std::", "__gnu_cxx::"))


def yeet_type(cpp: str) -> str:
    """The Yeet spelling of a C++ type, as far as the type alone says."""
    t = _clean(cpp)
    if t in _INT_TYPES:
        return "Int"
    if t in _FLOAT_TYPES:
        return "Float"
    if t == "bool":
        return "Bool"
    if _is_string(t):
        return "String"
    if t == "Yeet::Core::Value":
        return "Value"
    head, args = _template(t)
    if args:
        if head in ("std::vector", "Yeet::Core::YeetMapped"):
            inner = yeet_type(args[0])
            return "Array" if inner == "Value" else "Array#" + inner      # an untyped Array holds Values
        if head == "Yeet::Core::YeetMap":
            return "Map"
        if head == "Yeet::Core::YeetSet":
            return "Set"
        if head == "std::optional":
            return yeet_type(args[0]) + "?"
        if head in ("std::function",):
            return "Do"
    target = _pointee(t)
    if target is not None:
        return yeet_type(target) if not _template(target)[1] else target.split("::")[-1]
    if "lambda" in t or t.startswith("(unnamed") or t.startswith("(anonymous"):
        return "Do"
    return _template(t)[0].split("::")[-1] or t


def _unquote(summary: str) -> str:
    """lldb's summary of a C string / std::string (`"a\\nb"`) → the text."""
    s = (summary or "").strip()
    if len(s) >= 2 and s[0] == '"' and s[-1] == '"':
        s = s[1:-1]
    out, i = [], 0
    simple = {"n": "\n", "t": "\t", "r": "\r", "0": "\0", "\\": "\\", '"': '"', "'": "'", "a": "\a", "b": "\b", "f": "\f", "v": "\v"}
    raw = bytearray()

    def flush():
        if raw:
            out.append(raw.decode("utf-8", "replace"))
            del raw[:]
    while i < len(s):
        ch = s[i]
        if ch == "\\" and i + 1 < len(s):
            nxt = s[i + 1]
            if nxt == "x" and i + 3 < len(s) + 1:
                digits = s[i + 2:i + 4]
                try:
                    raw.append(int(digits, 16))
                    i += 4
                    continue
                except ValueError:
                    pass
            if nxt in simple:
                flush()
                out.append(simple[nxt])
                i += 2
                continue
        flush()
        out.append(ch)
        i += 1
    flush()
    return "".join(out)


def quote(text: str, limit: int = None) -> str:
    """A Yeet string literal for display."""
    cut = limit is not None and len(text) > limit
    body = text[:limit] if cut else text
    body = body.replace("\\", "\\\\").replace('"', '\\"').replace("\n", "\\n").replace("\t", "\\t").replace("\r", "\\r")
    return f'"{body}"' + (f"… ({len(text)} chars)" if cut else "")


# ── variables ───────────────────────────────────────────────────────────────
class Variable:
    """One Yeet value: its name, Yeet type, and a short rendering. children() are
    its properties (an object), elements (an Array), or entries (a Map)."""

    def __init__(self, reader, name, type_name, kind, text="", raw=None):
        self._reader = reader
        self.name = name
        self.type = type_name
        self.kind = kind            # int float bool string null object array map closure opaque enum other
        self.text = text            # scalars: the value; containers: filled by brief()
        self._raw = raw             # what children are read from (kind-specific)
        self._children = None
        self.count = None           # elements / entries, for a collection
        self.note = ""

    @property
    def expandable(self):
        return self.kind in ("object", "array", "map", "set")

    def children(self):
        if self._children is None:
            self._children = self._reader.children_of(self) if self.expandable else []
        return self._children

    def child(self, name):
        for c in self.children():
            if c.name == name:
                return c
        return None

    def element(self, index):
        """An Array's element by index — read on its own, however long the array."""
        if self.kind != "array":
            return None
        return self._reader.element_of(self, index)

    def brief(self, depth=0):
        """A one-line rendering. depth 0 shows a container's contents; deeper shows
        a container as its type and size only."""
        if self.kind == "object":
            if depth > 0:
                return f"{self.type} {{…}}"
            fields = ", ".join(f"{c.name}: {c.brief(1)}" for c in self.children())   # (reads the dynamic type)
            return f"{self.type} {{{fields}}}"
        if self.kind == "array":
            if depth > 0:
                return f"[… {self.count}]" if self.count else "[]"
            items = [c.brief(1) for c in self.children()[:ARRAY_PREVIEW]]
            if self.count is not None and self.count > len(items):
                items.append(f"… ({self.count} in all)")
            return "[" + ", ".join(items) + "]"
        if self.kind == "set":
            if depth > 0:
                return f"Set {{… {self.count}}}" if self.count else "Set {}"
            items = [c.brief(1) for c in self.children()[:ARRAY_PREVIEW]]
            if self.count is not None and self.count > len(items):
                items.append(f"… ({self.count} in all)")
            return "Set {" + ", ".join(items) + "}" + self.note
        if self.kind == "map":
            if depth > 0:
                return f"{{… {self.count}}}" if self.count else "{}"
            items = [f"{c.name}: {c.brief(1)}" for c in self.children()[:ARRAY_PREVIEW]]
            if self.count is not None and self.count > len(items):
                items.append(f"… ({self.count} in all)")
            return "{" + ", ".join(items) + "}" + self.note
        if self.kind == "string":
            return quote(self.text, STRING_PREVIEW if depth > 0 else None)
        return self.text


class ValueReader:
    """Reads Yeet values out of one stopped program through a DAP client. Valid
    only while the program stays stopped (the engine's variable references die
    when it resumes)."""

    def __init__(self, dap, real_path=None):
        self._dap = dap
        # (C06.1) a declaration's path comes from the debug info as the build wrote
        # it (`/yeet-project/…`); the session's frames hold real paths.
        self._real_path = real_path or (lambda path: path)
        self._frame_id = None             # the frame whose locals were last read (for expressions)

    # ── DAP ─────────────────────────────────────────────────────────────────
    def _vars(self, ref, start=None, count=None):
        if not ref:
            return []
        args = {"variablesReference": ref}
        if count is not None:
            args.update(filter="indexed", start=start or 0, count=count)
        try:
            return self._dap.request("variables", args).get("variables") or []
        except DapError:
            return []

    def _evaluate(self, expression, frame_id):
        try:
            return self._dap.request("evaluate", {"expression": expression, "frameId": frame_id, "context": "watch"})
        except DapError:
            return None

    # ── a frame's locals ────────────────────────────────────────────────────
    def locals(self, frame, only=None):
        """The Yeet variables of a Yeet frame, in the order a reader expects:
        self, then parameters and captures, then locals by declaration line.
        `only`: a set of names — just those are read (reading a value costs engine
        round trips; a breakpoint condition wants one or two, many times)."""
        self._frame_id = frame.id
        try:
            scopes = self._dap.request("scopes", {"frameId": frame.id}).get("scopes") or []
        except DapError:
            return []
        scope = next((s for s in scopes if s.get("name") == "Locals"), None)
        raws = self._vars(scope["variablesReference"]) if scope else []

        out = []
        params, declared = {}, {}
        for raw in raws:
            name = _SUFFIX.sub("", raw.get("name") or "")
            cpp = raw.get("type") or ""
            if name == "this":
                target = _pointee(_clean(cpp)) or ""
                if target and not target.endswith("_meta") and not _is_platform_native(target) \
                        and (only is None or "self" in only):
                    out.append(self._object(raw, "self", target, pointer_children=False))
                continue
            if _hidden(name):
                continue
            name = user_name(name)
            decl = (raw.get("$__lldb_extensions") or {}).get("declaration") or {}
            path, line = self._real_path(decl.get("path") or ""), decl.get("line") or 0
            if path.endswith(".yeet"):
                if path == frame.path and line >= frame.line:
                    continue                      # declared on this line or a later one: not there yet
                declared[name] = (line, raw)      # the innermost (last listed) declaration wins
            else:
                params.setdefault(name, raw)

        wanted = (lambda name: True) if only is None else (lambda name: name in only)
        if frame.name.startswith("closure") and (only is None or not set(only) <= set(declared) | set(params) | {"self"}):
            out += [v for v in self._captures(frame, set(declared) | set(params)) if wanted(v.name)]
        for name, raw in params.items():
            if name not in declared and wanted(name):
                out.append(self.describe(raw, name))
        for name, (line, raw) in sorted(declared.items(), key=lambda kv: kv[1][0]):
            if wanted(name):
                out.append(self.describe(raw, name))
        return out

    def _captures(self, frame, taken):
        """What a `do:{ }` body captured: the members of the C++ closure object
        (g++ calls it __closure and its members __name; a captured self is __this)."""
        got = self._evaluate("*__closure", frame.id)
        out = []
        for raw in self._vars((got or {}).get("variablesReference")):
            name = raw.get("name") or ""
            if not name.startswith("__"):
                continue
            name = name[2:]
            if name == "this":
                target = _pointee(_clean(raw.get("type") or "")) or ""
                if target and not target.endswith("_meta") and not _is_platform_native(target):
                    out.insert(0, self._object(raw, "self", target, pointer_children=False))
                continue
            if name.startswith("yeet_"):                       # codegen's own capture (__yeet_…)
                continue
            name = user_name(name)
            if name in taken:                                  # a local of the same name shadows it
                continue
            out.append(self.describe(raw, name))
        return out

    # ── one value ───────────────────────────────────────────────────────────
    def describe(self, raw, name=None):
        """A DAP variable → a Variable."""
        name = _SUFFIX.sub("", raw.get("name") or "") if name is None else name
        cpp_full = (raw.get("type") or "").strip()
        cpp = _clean(cpp_full)
        value = raw.get("value") or ""
        ref = raw.get("variablesReference") or 0

        if cpp_full.endswith("&") and ref:
            # A reference (a by-reference capture, a reference parameter): the engine
            # shows the address; the referent is what its children describe.
            inner = self._vars(ref)
            if len(inner) == 1 and _clean(inner[0].get("type") or "") == cpp:
                return self.describe(inner[0], name)
            raw = dict(raw, type=cpp)             # a struct referent: the children are its fields
            cpp_full = cpp

        if cpp in _INT_TYPES:
            return Variable(self, name, "Int", "int", value)
        if cpp in _FLOAT_TYPES:
            return Variable(self, name, "Float", "float", _float_text(value))
        if cpp == "bool":
            return Variable(self, name, "Bool", "bool", value)
        if _is_string(cpp):
            return Variable(self, name, "String", "string", _unquote(value))
        if cpp == "Yeet::Core::Value":
            return self._value(raw, name)

        head, args = _template(cpp)
        if args and head in ("std::vector", "Yeet::Core::YeetMapped"):
            v = Variable(self, name, yeet_type(cpp), "array", raw=("vector", ref))
            m = _SIZE.search(value)
            v.count = int(m.group(1)) if m else None
            return v
        if args and head == "Yeet::Core::YeetMap":
            return Variable(self, name, "Map", "map", raw=("map", ref, raw.get("evaluateName") or "", args[0]))
        if args and head == "Yeet::Core::YeetSet":
            return Variable(self, name, "Set", "set", raw=("set", ref, raw.get("evaluateName") or "", args[0]))
        if args and head == "std::optional":
            inner = [c for c in self._vars(ref) if c.get("name") in ("Value", "_M_payload", "value")]
            if "false" in value.lower() or not inner:
                return Variable(self, name, yeet_type(cpp), "null", "null")
            got = self.describe(inner[0], name)
            got.type = yeet_type(cpp)
            return got
        if args and head == "std::function" or "lambda" in cpp:
            return Variable(self, name, "Do", "closure", "<closure>")

        target = _pointee(cpp)
        if target is not None:
            if value == "nullptr" or re.fullmatch(r"0x0+", value or ""):
                return Variable(self, name, yeet_type(cpp), "null", "null")
            if _is_platform_native(target):
                tname = yeet_type(cpp)
                return Variable(self, name, tname, "opaque", f"<{tname}>")
            # A smart pointer's fields are under its `pointer` child; a raw pointer's are its own.
            return self._object(raw, name, target, pointer_children=args is not None and head.startswith("std::"))
        if ref and not _is_platform_native(cpp):
            return self._object(raw, name, cpp, pointer_children=False)       # a class held by value
        if ref:
            tname = yeet_type(cpp)
            return Variable(self, name, tname, "opaque", f"<{tname}>")
        return Variable(self, name, yeet_type(cpp), "other", value)

    def _object(self, raw, name, cls, pointer_children):
        return Variable(self, name, cls.split("::")[-1], "object",
                        raw=("object", raw.get("variablesReference") or 0, pointer_children))

    def _value(self, raw, name):
        """A Yeet::Core::Value: read its tag, then the member the tag selects."""
        fields = {c.get("name"): c for c in self._vars(raw.get("variablesReference"))}
        tag = (fields.get("tag") or {}).get("value") or ""
        union = next((c for n, c in fields.items() if n not in ("ext", "slen", "tag")), None)
        members = {c.get("name"): c for c in self._vars((union or {}).get("variablesReference"))}

        def member(n):
            return (members.get(n) or {}).get("value") or ""
        if tag == "Null":
            return Variable(self, name, "Value", "null", "null")
        if tag == "Int":
            return Variable(self, name, "Int", "int", member("i"))
        if tag == "Float":
            return Variable(self, name, "Float", "float", _float_text(member("f")))
        if tag == "Bool":
            return Variable(self, name, "Bool", "bool", member("b"))
        if tag == "Enum":
            return Variable(self, name, "Enum", "enum", f"enum case {member('i')}")
        if tag == "SmallString":
            # The text is the first `slen` bytes of raw8 + ext, which are contiguous.
            length = _small_int((fields.get("slen") or {}).get("value") or "")
            data = (_unquote(member("raw8")) + _unquote((fields.get("ext") or {}).get("value") or "")).encode("utf-8")
            return Variable(self, name, "String", "string", data[:length].decode("utf-8", "replace") if length is not None else data.decode("utf-8", "replace"))
        if tag == "String":
            heap = {c.get("name"): c for c in self._vars((members.get("s") or {}).get("variablesReference"))}
            return Variable(self, name, "String", "string", _unquote((heap.get("str") or {}).get("value") or ""))
        if tag == "Object":
            # A boxed object: the cell holds it as shared_ptr<void>, and the engine
            # resolves the pointee's real class — read it as any other object.
            cell = {c.get("name"): c for c in self._vars((members.get("o") or {}).get("variablesReference"))}
            held = cell.get("obj") or {}
            pointer = next((c for c in self._vars(held.get("variablesReference")) if c.get("name") == "pointer"), None)
            cls = _pointee(_clean((pointer or {}).get("type") or "")) or ""
            if not cls or cls == "void" or _template(cls)[1] or _is_platform_native(cls):
                short = cls.split("::")[-1] if cls and cls != "void" else "Object"
                return Variable(self, name, short, "opaque", f"<{short}>")
            return self._object(held, name, cls, pointer_children=True)
        return Variable(self, name, "Value", "other", (raw.get("value") or ""))

    # ── children ────────────────────────────────────────────────────────────
    def children_of(self, var):
        raw = var._raw
        if not raw:
            return []
        if raw[0] == "object":
            _, ref, through_pointer = raw
            members = self._vars(ref)
            if through_pointer:
                pointer = next((c for c in members if c.get("name") == "pointer"), None)
                if pointer is not None:
                    # The engine resolves the pointee's DYNAMIC class: an Animal-typed
                    # variable holding a Dog is a Dog, with a Dog's properties.
                    actual = _pointee(_clean(pointer.get("type") or ""))
                    if actual and not _template(actual)[1] and not _is_platform_native(actual):
                        var.type = actual.split("::")[-1]
                    members = self._vars(pointer.get("variablesReference"))
            return self._fields(members)
        if raw[0] == "vector":
            items = self._vars(raw[1], start=0, count=ARRAY_PAGE) or self._vars(raw[1])
            out = []
            for c in items:
                label = c.get("name") or ""
                if label.startswith("["):
                    out.append(self.describe(c, label))
            if var.count is None:
                var.count = len(out)
            return out
        if raw[0] == "map":
            return self._entries(var, raw[1], raw[2], raw[3])
        if raw[0] == "set":
            return self._members(var, raw[1], raw[2], raw[3])
        return []

    def element_of(self, var, index):
        if var._children is not None and index < len(var._children):
            return var._children[index]
        got = [c for c in self._vars(var._raw[1], start=index, count=1) if (c.get("name") or "").startswith("[")]
        if not got or got[0].get("name") != f"[{index}]":
            return None
        return self.describe(got[0], f"[{index}]")

    def _fields(self, members):
        """An object's own properties: its C++ fields, with base-class subobjects
        folded in (a Yeet superclass's properties are this object's too) and the
        runtime's bookkeeping left out."""
        out = []
        for c in members:
            n = c.get("name") or ""
            cpp = _clean(c.get("type") or "")
            if n == cpp or "<" in n or "::" in n:                    # a base-class subobject
                if not _is_platform_native(cpp):
                    out = self._fields(self._vars(c.get("variablesReference"))) + out
                continue
            if _hidden(n):
                continue
            out.append(self.describe(c, user_name(n)))
        return out

    def _entries(self, var, ref, expression, key_type):
        """A YeetMap's live entries, in insertion order. `_order` holds every slot; a
        removed key leaves a dead one behind until the map compacts, and slot i is
        live iff `_index[key] == i`."""
        parts = {c.get("name"): c for c in self._vars(ref)}
        order_ref = (parts.get("_order") or {}).get("variablesReference")
        slots = self._vars(order_ref, start=0, count=ARRAY_PAGE) or self._vars(order_ref)
        dead = _small_int((parts.get("_dead") or {}).get("value") or "") or 0
        live = None
        if dead:
            live = self._live_slots(expression, key_type, "_index")
            if live is None or len(live) + dead != len(slots):
                live = None
                var.note = f"  ({dead} of these {'was' if dead == 1 else 'were'} removed; the debugger could not tell which)"
        out = []
        for i, slot in enumerate(slots):
            if live is not None and i not in live:
                continue
            halves = {c.get("name"): c for c in self._vars(slot.get("variablesReference"))}
            if "first" not in halves or "second" not in halves:
                continue
            key = self.describe(halves["first"], "key")
            out.append(self.describe(halves["second"], key.brief(1)))
        var.count = len(out)
        return out

    def _members(self, var, ref, expression, element_type):
        """A YeetSet's live elements, in insertion order: `_order` with the dead slots
        (a removed element's, until the set compacts) left out — `_pos` says which."""
        parts = {c.get("name"): c for c in self._vars(ref)}
        order_ref = (parts.get("_order") or {}).get("variablesReference")
        slots = [c for c in (self._vars(order_ref, start=0, count=ARRAY_PAGE) or self._vars(order_ref))
                 if (c.get("name") or "").startswith("[")]
        dead = _small_int((parts.get("_dead") or {}).get("value") or "") or 0
        live = None
        if dead:
            live = self._live_slots(expression, element_type, "_pos")
            if live is None or len(live) + dead != len(slots):
                live = None
                var.note = f"  ({dead} of these {'was' if dead == 1 else 'were'} removed; the debugger could not tell which)"
        out = []
        for i, slot in enumerate(slots):
            if live is None or i in live:
                out.append(self.describe(slot, f"[{len(out)}]"))
        var.count = len(out)
        return out

    def _live_slots(self, expression, key_type, table):
        """The slot numbers the index table holds — read by walking the hash table's node
        list (the engine's own view of this unordered_map, with its seeded hasher,
        comes back empty). Each node is {next, pair<const K, slot>}. None when the
        table cannot be walked; the caller then says so instead of guessing."""
        if not expression or self._frame_id is None:
            return None
        key = "std::string" if _is_string(key_type) else key_type

        def number(text):
            got = self._evaluate(text, self._frame_id)
            m = _ADDRESS.search((got or {}).get("result") or "")
            if m:
                return int(m.group(0), 16)
            return _small_int((got or {}).get("result") or "")
        count = number(f"({expression}).{table}._M_h._M_element_count")
        node = number(f"({expression}).{table}._M_h._M_before_begin._M_nxt")
        if count is None or node is None or count > ARRAY_PAGE:
            return None
        live = set()
        for _ in range(count):
            if not node:
                return None
            # pair<const K, unsigned long>::second sits after the key, 8-aligned.
            slot = number(f"*(unsigned long *)({node} + sizeof(void *) + (sizeof({key}) + 7) / 8 * 8)")
            if slot is None:
                return None
            live.add(slot)
            node = number(f"((std::__detail::_Hash_node_base *){node})->_M_nxt")
            if node is None:
                return None
        return live


def _float_text(value: str) -> str:
    try:
        f = float(value)
    except ValueError:
        return value
    text = repr(f)
    return text if ("." in text or "e" in text or "n" in text) else text + ".0"


def _small_int(text: str):
    """An integer the engine printed as a number or as a char (`'\\x03'`, `'a'`)."""
    t = text.strip()
    try:
        return int(t, 0)
    except ValueError:
        pass
    m = re.fullmatch(r"'\\x([0-9a-fA-F]{1,2})'", t)
    if m:
        return int(m.group(1), 16)
    m = re.fullmatch(r"'\\(\d{1,3})'", t)
    if m:
        return int(m.group(1), 8)
    simple = {"'\\0'": 0, "'\\n'": 10, "'\\t'": 9, "'\\r'": 13, "'\\a'": 7, "'\\b'": 8, "'\\f'": 12, "'\\v'": 11, "'\\e'": 27}
    if t in simple:
        return simple[t]
    m = re.fullmatch(r"'(.)'", t)
    if m:
        return ord(m.group(1))
    return None
