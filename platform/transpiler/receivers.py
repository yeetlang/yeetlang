"""receivers.py — receiver-type resolution (imports design D10; step 2-2).

For every file of a build this types the receiver of each message send and dot
access, and records the member the send reaches:

    Send.kind     "instance" | "static" | "super"
    Send.recv     the receiver's type (for a static send, the type named)
    Send.member   Member: kind, declaring module, owner type, selector
    Send.reason   why it is unresolved, when member is None

Receivers are typed with codegen's own inference rules (codegen_expressions.
_infer_type), given a correctly scoped environment: locals and constants by
block, parameters, closure parameters, captures, `catch` bindings, `repeat`
indexes, `match` bindings and typed-collection element types. As in codegen,
declaring a name that an enclosing block already declares assigns to it (a
closure body starts over, seeded with its captures and parameters). Codegen
keeps one flat type table per method; here a name declared in a block goes out
of scope with it. Where codegen's rules have no answer, the declared result of
the member the send reaches is used (extensions, enum methods, protocol
methods, inherited class methods), and so is the element type of a typed
collection.

Member attribution follows codegen's dispatch order: an extension is found by
(type, selector) walking superclasses, and extensions can't shadow built-in or
class members (codegen validates that); a user class's members are looked up
through its superclass chain, and a chain that ends in a stdlib type reaches
that type's module; stdlib types belong to the module that exports them.

Two modules may add one selector to one type (D10, step 3-7b). A send reaches
the file's own module's extension, else the one the file imports with `Type+`;
two imported ones clash (Member.clash). With none imported it reaches a wad's
anyway, and the D10 check (bindings.extension_issues) reports the missing
import, naming every wad that declares one (Member.choices). The send's node
is marked with the extension it reaches (`_yeet_extension`), and codegen calls
that one.

Types are keyed by module and name: after the bindings, a type the app or a
wad declares in Yeet source carries its module (`::app::Dog`; imports D13,
step 3-7a), and a registry type is its bare name.

Nothing is reported: a send that can't be typed is recorded as unresolved. The
checks built on this (D10 extension visibility, step 2-3; D12 unused imports,
step 2-4) never treat an unresolved send as an error.
"""

import os

try:
    from . import codegen_expressions as _cx
    from . import modpaths
    from . import platform_dirs
    from . import qualify as _qualify
    from .bandolier import ManifestRegistry
    from .codegen import CppCodeGen as _CppCodeGen
except ImportError:
    import codegen_expressions as _cx
    import modpaths
    import platform_dirs
    import qualify as _qualify
    from bandolier import ManifestRegistry
    from codegen import CppCodeGen as _CppCodeGen

_PLATFORM_DIR = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))

# Codegen's routing fallbacks for UI sends (codegen_messages routes a user class
# or a widget through UIElement / UIStyleable when its own routing lacks the
# selector).
_ROUTE_FALLBACKS = ("UIElement", "UIStyleable")
_UI = "Yeet.Graphics.UI"

# Selectors that keep a typed array's element type (codegen_statements).
_PASSTHROUGH = {"filter", "sorted", "reversed", "slice_length", "sliceFrom_to", "appendAll", "map"}

# Selectors whose result is an element of the receiving collection.
_ELEMENT_SELECTORS = {"at", "get", "find"}   # Array.first/.last retired


class Member:
    """What a send reaches.

    kind      "method" | "property" | "class_method" | "constructor" |
              "extension" | "enum_method" | "enum_case" | "case_field" |
              "const" | "protocol_method" | "builtin"
    module    key of the declaring module: its path ("Yeet.Core",
              "Yeet.Graphics.UI", a wad's namespace, "Yeet.Testing") or the
              app's name
    owner     the type that declares it (an extension: the type its `extend`
              block names)
    selector  selector key ("at", "slice_length") or property name
    returns   declared result type name, when known
    elem      its element type, for a declared `Array#T` / `Set#T` result
    ext       an extension's Ext (its MethodDecl, module and target)
    clash     for an extension: the modules of the imported extensions that
              clash at this send (D10), or None
    choices   for an extension the file doesn't import: the wads that declare
              one with this selector on this type, when there are several, or
              None
    """
    __slots__ = ("kind", "module", "owner", "selector", "returns", "elem", "ext", "clash", "choices")

    def __init__(self, kind, module, owner, selector, returns=None, elem=None, ext=None, clash=None,
                 choices=None):
        self.kind, self.module, self.owner, self.selector = kind, module, owner, selector
        self.returns, self.elem, self.ext, self.clash, self.choices = returns, elem, ext, clash, choices

    def __repr__(self):
        return f"Member({self.kind} {self.module}:{self.owner}.{self.selector})"


class Send:
    """One message send or dot access, with what it resolved to."""
    __slots__ = ("node", "file", "kind", "recv", "selector", "member", "reason")

    def __init__(self, node, file, kind, recv, selector, member, reason=None):
        self.node, self.file, self.kind, self.recv = node, file, kind, recv
        self.selector, self.member, self.reason = selector, member, reason

    @property
    def line(self):
        return getattr(self.node, "line", 0)

    def __repr__(self):
        where = f"{os.path.basename(self.file or '?')}:{self.line}"
        if self.member is not None:
            return f"Send({where} {self.kind} {self.recv}.{self.selector} -> {self.member})"
        return f"Send({where} {self.kind} {self.recv}.{self.selector} unresolved: {self.reason})"


class Ext:
    __slots__ = ("method", "module", "target", "file", "category")

    def __init__(self, method, module, target, file, category=None):
        self.method, self.module, self.target, self.file = method, module, target, file
        self.category = category          # the extend block's category name (always set)


# ── the build's declarations ────────────────────────────────────────────────

def _members(decl_members):
    """Class members with visibility / weak / strong blocks flattened."""
    for m in decl_members or []:
        if type(m).__name__ in ("VisibilityBlock", "WeakBlock", "StrongBlock"):
            yield from _members(getattr(m, "members", []))
        else:
            yield m


def _sel(parts):
    return "_".join(p for p in parts if p)


def _tname(ann):
    return getattr(ann, "name", None) or None


def _ann(ann):
    """(type name, element type) of a declared type: the element type only for
    a typed collection (`Array#T`, `Set#T`)."""
    name = _tname(ann)
    elem = (getattr(ann, "element_type", "") or None) if name in ("Array", "Set") else None
    return name, elem


class World:
    """Every declaration a build can dispatch to, with its module."""

    def __init__(self, build, reg, testing=False, platform_dir=None):
        self.reg = reg
        self.classes, self.enums, self.protocols = {}, {}, {}
        self.module_of = {}                  # declared type name -> module key (a path, or the app's name)
        self.extensions = {}                 # (target, selector) -> {module: Ext}
        self.ext_selectors = {}              # selector -> {(module, target)}
        self.kinds = {m.name: m.kind for m in build.modules}     # module -> "app" | "script" | "wad"
        for mod in build.modules:
            for fu in mod.files:
                for d in fu.program.declarations:
                    self._declare(d, mod.name, fu.path)
        if testing:
            self._declare_testing(platform_dir or _PLATFORM_DIR)
        self.bandolier = ManifestRegistry()
        pdir = platform_dir or _PLATFORM_DIR
        for d in [os.path.join(p, "manifests") for p, _ in platform_dirs.platform_extern_dirs(pdir)] + \
                [os.path.join(e, "manifests") for e in getattr(build, "wad_extern_dirs", [])]:
            if os.path.isdir(d):
                self.bandolier.load_dir(d)

    def _declare(self, d, module, path):
        k = type(d).__name__
        table = {"ClassDecl": self.classes, "EnumDecl": self.enums, "ProtocolDecl": self.protocols}.get(k)
        if table is not None and getattr(d, "name", None):
            table[d.name] = d                # by name, which carries the module (codegen keys the same)
            self.module_of[d.name] = module
        elif k == "ExtendDecl":
            for m in d.members or []:
                key = (d.target, _sel(m.selector_parts))
                # A module that adds a selector twice: codegen reports the second.
                # The dispatch key omits the category deliberately — a selector is
                # unique per (module, Type) across categories (rule 5), so category
                # gates only import visibility (World.extension), never which
                # module wins. It rides along on the Ext for the visibility test.
                self.extensions.setdefault(key, {}).setdefault(module, Ext(m, module, d.target, path, d.category))
                self.ext_selectors.setdefault(key[1], set()).add((module, d.target))

    def _declare_testing(self, platform_dir):
        path = os.path.join(platform_dir, "Testing.yeet")
        if not os.path.exists(path):
            return
        try:
            from .lexer import Lexer
            from .parser import Parser
        except ImportError:
            from transpiler.lexer import Lexer
            from transpiler.parser import Parser
        with open(path, encoding="utf-8") as f:
            prog = Parser(Lexer(f.read()).tokenize()).parse()
        for d in prog.declarations:
            if getattr(d, "name", None) not in self.module_of:
                self._declare(d, modpaths.TESTING, path)

    # ── lookups ─────────────────────────────────────────────────────────────
    def type_module(self, name):
        """The module a type belongs to: the build's declaration, else the
        registry's owner (prelude names are Yeet.Core's)."""
        if name in self.module_of:
            return self.module_of[name]
        owner = self.reg.owner.get(name) if self.reg is not None else None
        return owner.path if owner is not None else None

    def knows_type(self, name):
        """Is `name` a type at all: one the build declares, a registry type, or a
        native type a manifest declares, routes or exports?"""
        if self.type_module(name) is not None:
            return True
        b = self.bandolier
        return name in b.types or name in b.routing or name in b.exported_names

    def chain(self, name):
        """name, its superclass, … while they are classes of this build; then
        the first non-build ancestor (a stdlib base such as UIElement), if any."""
        seen = set()
        while name and name not in seen:
            seen.add(name)
            yield name
            cls = self.classes.get(name)
            if cls is None:
                return
            name = cls.superclass

    def extension(self, recv_type, selector, module=None, imports=frozenset(), file=None):
        """The extension a send from `file` (in namespace `module`) reaches, as
        (Ext, clash, choices): on the receiver's type, walking superclasses,
        the first type that has one. Among several namespaces' on that type
        (D10, M8): one declared in the sending file itself; else the one it
        imports (`imports`: its `(namespace, Type, category)` entries, Type the
        Yeet name), two imported ones clashing (`clash`: their namespaces);
        else, none imported, another package's (`choices`: every one that
        declares one, when there are several), or failing that the first by
        name. The M8 check reports the last two. A candidate is imported when
        the file has `Type+Category` matching that method's own category;
        every extension names a category, so there is no bare `Type+`."""
        for t in self.chain(recv_type):
            cands = self.extensions.get((t, selector))
            if not cands:
                continue
            if module in cands and file is not None and cands[module].file == file:
                return cands[module], None, None
            name = _qualify.yeet_name(t)
            visible = sorted(m for m in cands if (m, name, cands[m].category) in imports)
            if visible:
                return cands[visible[0]], (visible if len(visible) > 1 else None), None
            others = sorted(m for m in cands if self.kinds.get(m) == "wad" and m != module)
            if others:
                return cands[others[0]], None, (others if len(others) > 1 else None)
            return cands[sorted(cands)[0]], None, None
        return None, None, None


# ── the codegen inference view ──────────────────────────────────────────────

class _View:
    """The attributes codegen's _infer_type reads, filled from the resolver's
    scope. Its _infer_type is the resolver's, so codegen's rules recurse
    through the resolver (and pick up what it knows beyond codegen)."""

    def __init__(self, resolver, world):
        self._resolver = resolver
        self.classes = world.classes
        self.enums = world.enums             # codegen's rules for an enum's cases and methods read it
        self._bandolier = world.bandolier
        self.current_class = None
        self.current_method_is_class_method = False
        self._ext_self_type = None
        self._ext_self_array_elem = None   # the Array owner's element view
        self._var_types = {}
        self._array_elem_types = {}
        self._typed_arrays = set()
        self._prop_elem_types = self._collect_property_elem_types()
        # codegen's rule for an exception's fields (`e.message` is a String)
        # reads this set; codegen fills it from the runtime list, the classes
        # that subclass one, and the throw/catch sites. The same, here: the
        # runtime list plus the build's subclasses now, each `catch` type as the
        # resolver binds it.
        self._exception_classes = set(_CppCodeGen.RUNTIME_EXCEPTION_CLASSES)
        changed = True
        while changed:
            changed = False
            for name, cls in self.classes.items():
                sup = getattr(cls, 'superclass', None)
                if name not in self._exception_classes and sup in self._exception_classes:
                    self._exception_classes.add(name)
                    changed = True

    def _infer_type(self, expr):
        return self._resolver.type_of(expr)

    def _get_property_type(self, class_name, prop_name):
        return _cx._get_property_type(self, class_name, prop_name)

    def _get_direct_property_type(self, class_name, prop_name):
        return _cx._get_direct_property_type(self, class_name, prop_name)

    def _find_property_decl(self, class_name, prop_name, inherit=True):
        return _cx._find_property_decl(self, class_name, prop_name, inherit)

    _find_computed_property = _CppCodeGen._find_computed_property
    # the dot form of a user class's no-argument method:
    # codegen's DotAccess rule asks these first
    _dot_form_user_method = _CppCodeGen._dot_form_user_method
    _dot_form_as_send = _CppCodeGen._dot_form_as_send
    _lookup_method_decl = _CppCodeGen._lookup_method_decl
    _receiver_array_elem = _CppCodeGen._receiver_array_elem
    _collect_property_elem_types = _CppCodeGen._collect_property_elem_types
    _collect_property_collection_types = _CppCodeGen._collect_property_collection_types


_MISSING = object()


class _Scope:
    """Block scopes over the view's flat tables, with an undo log per block."""

    def __init__(self, view):
        self.view = view
        self.frames = [[]]
        self.locals = {}                     # every name bound in an enclosing block
        self.cases = {}                      # match binding -> (EnumDecl, EnumCase)
        self.declared = {}                   # names a VarDecl declared in an enclosing block

    def push(self):
        self.frames.append([])

    def pop(self):
        for table, key, old in reversed(self.frames.pop()):
            if old is _MISSING:
                table.pop(key, None)
            else:
                table[key] = old

    def _set(self, table, key, value):
        self.frames[-1].append((table, key, table.get(key, _MISSING)))
        if value is None:
            table.pop(key, None)
        else:
            table[key] = value

    def bind(self, name, type_name, elem=None, case=None):
        if not name:
            return
        self._set(self.view._var_types, name, type_name)
        self._set(self.view._array_elem_types, name, elem)
        self._set(self.locals, name, True)
        self._set(self.cases, name, case)

    def declare(self, name):
        self._set(self.declared, name, True)

    def bind_field(self, key, type_name):
        self._set(self.view._var_types, key, type_name)

    def is_local(self, name):
        return name in self.locals


# ── the resolver ────────────────────────────────────────────────────────────

class Resolver:
    def __init__(self, world):
        self.w = world
        self.view = _View(self, world)
        self.scope = _Scope(self.view)
        self.sends = []
        self.file = None
        self._types = {}                     # id(expr) -> type, for this walk
        self._pinned = []                    # every node the id-keyed caches know, kept alive:
                                             # a dropped node's id is reused by the next one
                                             # built, and the cache would answer for the wrong
                                             # expression
        self._members = {}                   # id(send node) -> Send
        self.in_extension = False
        self.module = None                   # the file's namespace
        self.ext_imports = frozenset()       # the file's `Type+Category` entries: (namespace, Type, category)

    # ── entry ───────────────────────────────────────────────────────────────
    def file_unit(self, fu):
        self.file, self.sends = fu.path, []
        mod = getattr(fu, "module", None)
        self.module = mod.name if mod is not None else None
        self.ext_imports = frozenset(getattr(fu, "ext_imports", None) or ())
        for d in fu.program.declarations:
            self.decl(d)
        return self.sends

    # ── declarations ────────────────────────────────────────────────────────
    def _context(self, cls=None, class_method=False, ext_target=None):
        v = self.view
        old = (v.current_class, v.current_method_is_class_method, v._ext_self_type, self.in_extension)
        v.current_class = cls
        v.current_method_is_class_method = class_method
        v._ext_self_type = ext_target
        self.in_extension = ext_target is not None
        return old

    def _restore(self, old):
        v = self.view
        v.current_class, v.current_method_is_class_method, v._ext_self_type, self.in_extension = old

    def decl(self, d):
        k = type(d).__name__
        if k == "ClassDecl":
            for m in _members(d.members):
                self.member(m, d.name)
        elif k == "EnumDecl":
            for m in d.methods or []:
                self.method(m, cls=d.name)
        elif k == "ExtendDecl":
            for m in d.members or []:
                old = self._context(cls=d.target if d.target in self.w.classes else None,
                                    ext_target=d.target)
                try:
                    self._body(m.params, m.body)
                finally:
                    self._restore(old)

    def member(self, m, cls):
        k = type(m).__name__
        if k == "MethodDecl":
            self.method(m, cls)
        elif k == "InitDecl":
            old = self._context(cls=cls)
            try:
                self._body(m.params, m.body)
            finally:
                self._restore(old)
        elif k == "PropertyDecl":
            if m.default_value is not None:
                old = self._context(cls=cls, class_method=bool(getattr(m, "is_class_const", False)))
                try:
                    self.expr(m.default_value)
                finally:
                    self._restore(old)
        elif k == "ComputedPropertyDecl":
            old = self._context(cls=cls)
            try:
                self._body([], m.getter)
                if m.setter is not None:
                    self.scope.push()
                    self.scope.bind(m.setter_param or "value", *_ann(m.type_annotation))
                    self.block(m.setter)
                    self.scope.pop()
            finally:
                self._restore(old)

    def method(self, m, cls):
        old = self._context(cls=cls, class_method=bool(m.is_class_method))
        try:
            self._body(m.params, m.body)
        finally:
            self._restore(old)

    def _body(self, params, body):
        self.scope.push()
        for p in params or []:
            self.scope.bind(p.name, *_ann(getattr(p, "type_annotation", None)))
        self.block(body)
        self.scope.pop()

    # ── statements ──────────────────────────────────────────────────────────
    def block(self, body):
        self.scope.push()
        for s in body or []:
            self.stmt(s)
        self.scope.pop()

    def stmt(self, s):
        k = type(s).__name__
        if k == "VarDecl":
            self.expr(s.value)
            if not s.is_const and s.value is not None and s.name in self.scope.declared:
                # codegen: declaring a name an enclosing block (or, in a closure, the
                # closure: a capture, a parameter, an earlier local) already
                # declares assigns to it; its type doesn't change
                return
            ann = s.type_annotation
            if ann is not None:
                t, elem = _ann(ann)
            else:
                t = self.type_of(s.value) if s.value is not None else None
                elem = None
            if elem is None and s.value is not None:
                elem = self._elem_of_value(s.value)
            self.scope.bind(s.name, t, elem)
            self.scope.declare(s.name)
        elif k == "Assignment":
            self.expr(s.target)
            self.expr(s.value)
        elif k == "ExprStatement":
            self.expr(s.expression)
        elif k in ("ReturnStatement", "ThrowStatement"):
            self.expr(s.value)
        elif k == "IfStatement":
            self.expr(s.condition)
            self.block(s.body)
            for ei in s.else_ifs or []:
                self.expr(ei.condition)
                self.block(ei.body)
            if s.else_body is not None:
                self.block(s.else_body)
        elif k == "GuardStatement":
            self.expr(s.condition)
            if s.cleanup is not None:
                self.block(s.cleanup)
            self.expr(s.throw_expr)
            if s.else_body is not None:
                self.block(s.else_body)
        elif k == "MatchStatement":
            self.expr(s.subject)
            enum = self.w.enums.get(self.type_of(s.subject) or "")
            for arm in s.arms or []:
                self.scope.push()
                for p in arm.patterns or []:
                    pk = type(p).__name__
                    if pk == "LiteralPattern":
                        self.expr(p.value)
                    elif pk == "EnumPattern" and p.binding:
                        e = self.w.enums.get(p.type_name) or enum
                        case = next((c for c in (e.cases if e else []) if c.name == p.case_name), None)
                        if case is not None and case.associated_values:
                            # codegen types the binding's fields ("c.radius"), not the binding
                            self.scope.bind(p.binding, None, case=(e, case))
                            for av in case.associated_values:
                                self.scope.bind_field(f"{p.binding}.{av.name}", _tname(av.type_annotation))
                self.block(arm.body)
                self.scope.pop()
        elif k == "TryCatchStatement":
            self.block(s.try_body)
            for c in s.catches or []:
                self.scope.push()
                self.scope.bind(c.binding, c.exception_type or None)
                if c.exception_type:
                    self.view._exception_classes.add(c.exception_type)
                self.block(c.body)
                self.scope.pop()
        elif k == "RepeatStatement":
            self.expr(s.count)
            self.scope.push()
            if s.index_name:
                self.scope.bind(s.index_name, "Int")
            self.block(s.body)
            self.scope.pop()
        elif k == "UntilStatement":
            self.expr(s.condition)
            self.block(s.body)
        elif k in ("BreakStatement", "ContinueStatement"):
            return
        else:
            self._children(s)

    def _elem_of_value(self, value):
        """Element type an initialiser gives an Array local declared without
        one (codegen_statements: initWithType:, split:/lines/words, the
        pass-through selectors), or the declared element type of the value."""
        if type(value).__name__ == "MessageSend":
            parts = [p.selector for p in value.parts if p.selector]
            recv = value.receiver
            if parts and type(recv).__name__ == "TypeRefExpr" and recv.name == "Array" \
                    and parts[0] == "initWithType":
                arg = value.parts[0].argument
                return getattr(arg, "name", None) if type(arg).__name__ == "TypeRefExpr" else None
            if parts and parts[0] in ("split", "lines", "words") and self.type_of(recv) == "String":
                return "String"
            if parts and (parts[0] in _PASSTHROUGH or _sel(parts) in _PASSTHROUGH):
                elem = self._elem_of_receiver(recv)
                if elem:
                    return elem
        return self.elem_of(value)

    def _elem_of_receiver(self, recv):
        k = type(recv).__name__
        if k == "IdentifierExpr":
            return self.view._array_elem_types.get(recv.name)
        if k == "SelfExpr" and self.view._ext_self_type == "Array":
            # `self` inside a HOF body is the receiver array
            return (getattr(self.view, '_ext_self_array_elem', None) or (None, False))[0]
        if k == "DotAccess" and type(recv.receiver).__name__ == "SelfExpr":
            return self._property_elem(self.view.current_class, recv.property_name)
        return None

    def _property_elem(self, cls, prop):
        for c in self.w.chain(cls):
            decl = self.w.classes.get(c)
            if decl is None:
                return None
            for m in _members(decl.members):
                if type(m).__name__ == "PropertyDecl" and m.name == prop:
                    ann = m.type_annotation
                    if _tname(ann) in ("Array", "Set"):
                        return getattr(ann, "element_type", "") or None
                    return None
        return None

    # ── expressions ─────────────────────────────────────────────────────────
    def expr(self, e):
        if e is None:
            return
        if isinstance(e, (list, tuple)):
            for x in e:
                self.expr(x)
            return
        k = type(e).__name__
        if k == "MessageSend":
            self.send(e)
            self.expr(e.receiver)
            self._arguments(e)
        elif k == "DotAccess":
            self.dot(e)
            self.expr(e.receiver)
        elif k == "ClosureExpr":
            self.closure(e)
        elif k == "InterpolatedString":
            for part in e.parts or []:
                if isinstance(part, (list, tuple)) and len(part) == 2 and part[0] == "expr":
                    self.expr(part[1])
        else:
            self._children(e)

    def _children(self, node):
        if not hasattr(node, "__dataclass_fields__"):
            return
        for f in node.__dataclass_fields__:
            v = getattr(node, f, None)
            if isinstance(v, (list, tuple)):
                for x in v:
                    self._child(x)
            else:
                self._child(v)

    def _child(self, v):
        if v is None or not hasattr(v, "__dataclass_fields__"):
            return
        k = type(v).__name__
        if k.endswith("Statement") or k in ("VarDecl", "Assignment"):
            self.stmt(v)
        elif k in ("TypeAnnotation",):
            return
        elif hasattr(v, "line") and k not in ("MessagePart", "EnumLiteralField", "DataTreePair", "CaptureItem"):
            self.expr(v)
        else:
            self._children(v)

    def _arguments(self, msg):
        metas = self._closure_slots(msg)
        i = 0
        for p in msg.parts:
            if p.argument is not None:
                m = metas.get(str(i))
                if m and m.get("callback_class") and type(p.argument).__name__ == "ClosureExpr":
                    self.closure(p.argument, callback=m["callback_class"])
                elif m and m.get("owner") and type(p.argument).__name__ == "ClosureExpr":
                    # closures as objects: an Invocation-owned slot, or a
                    # receiver-owned one (: `self` is the send's receiver — for
                    # an Array, with the receiver's element view, as codegen binds it)
                    cb = {"self_type": m["owner"]}
                    if m["owner"] == "Array":
                        cb["array_elem"] = self.view._receiver_array_elem(msg.receiver)
                    self.closure(p.argument, callback=cb)
                else:
                    self.expr(p.argument)
                i += 1

    def _closure_slots(self, msg):
        """The routing entry's closure_args for a send, so a slot that declares an
        owner is scoped as codegen scopes it — `self` in the body is the owner. A
        static send (`[ControlBus subscribe:…]`) keys on the receiver's type name;
        an instance send (: a HOF on an array, `update:` on a cell,
        `traverse` on a tree) on the receiver's inferred type — the Array HOFs on
        the FIRST selector part, as codegen_messages' fast path does (an empty
        `do:{}` leaves `do:` unfolded)."""
        recv = msg.receiver
        parts = [p.selector for p in msg.parts if p.selector]
        sel = _sel(parts)
        if not sel:
            return {}
        if self._names_type(recv):
            keys = [(recv.name, sel)]
        else:
            t = self.type_of(recv)
            if t is None:
                return {}
            keys = [(t, sel)]
            if t == "Array" and parts[0] in ("map", "filter", "find", "forEach", "any", "all", "sortedBy"):
                keys.append((t, parts[0]))
        for rt, key in keys:
            try:
                entry = self.w.bandolier.routing_entry(rt, key)
            except Exception:  # noqa: BLE001
                entry = None
            if entry is not None:
                return entry.get("closure_args") or {}
        return {}

    def closure(self, c, callback=None):
        # codegen_expressions.gen_callback_object: inside a callback-object body
        # `self` is the object the API makes the closure part of (its type is
        # the manifest's self_type), reached the way an extension body reaches
        # its receiver — the same override, so routing agrees with codegen.
        # Closures as objects: EVERY closure body has an owner and `self` in it
        # is that owner. A slot with a callback_class names it; an Invocation-owned slot and
        # a bare Do value are owned by an Invocation; a slot whose owner is still pending
        # refuses a bare `self` at compile time, so no compiled program types it otherwise.
        # (Codegen: gen_closure / gen_callback_object — this mirrors it so routing agrees.)
        if callback is None:
            callback = {"self_type": "Invocation"}
        cb_old = self._context(cls=None, class_method=False, ext_target=callback.get("self_type"))
        # an Array owner carries the receiver's element view (codegen binds
        # it the same way), so `[self at:i]` inside the body types as the element
        _old_self_elem = getattr(self.view, '_ext_self_array_elem', None)
        self.view._ext_self_array_elem = callback.get("array_elem")
        self.scope.push()
        # codegen gives a closure body its own declared-names scope, seeded with
        # the captures and the closure's parameters
        outer_declared = self.scope.declared
        self.scope.declared = {n: True for n in
                               [cap.alias or cap.name for cap in c.captures or []] +
                               [n for n in (c.param_name, c.param2_name) if n]}
        for cap in c.captures or []:
            if cap.alias:
                if cap.name == "self":
                    # the enclosing object's type: what `self` was *outside* the body
                    enclosing = (cb_old[2] or cb_old[0]) if cb_old is not None else \
                                (self.view._ext_self_type or self.view.current_class)
                    self.scope.bind(cap.alias, enclosing)
                else:
                    self.scope.bind(cap.alias, self.view._var_types.get(cap.name),
                                    self.view._array_elem_types.get(cap.name))
        if c.param_name:
            self.scope.bind(c.param_name, *_ann(c.param_type))
        if c.param2_name:
            self.scope.bind(c.param2_name, _tname(c.param2_type))
        self.block(c.body)
        self.scope.declared = outer_declared
        self.scope.pop()
        self.view._ext_self_array_elem = _old_self_elem
        if cb_old is not None:
            self._restore(cb_old)

    # ── typing ──────────────────────────────────────────────────────────────
    def _names_type(self, e):
        """`e` is a bare name that names a type the build knows. A bare name is a
        value in scope (an IdentifierExpr) or else a TypeRefExpr (resolve_names.py)
        — whatever its spelling; one that names no type at all is an undeclared
        value, which codegen reports, and is no class to dispatch on here."""
        return type(e).__name__ == "TypeRefExpr" and self.w.knows_type(e.name)

    def type_of(self, e):
        """The receiver type of an expression: codegen's inference rules over
        this resolver's scope, then the declared result of the member a send
        reaches when those rules have no answer."""
        if e is None:
            return None
        key = id(e)
        if key in self._types:
            return self._types[key]
        self._types[key] = None              # guards against cycles
        self._pinned.append(e)
        k = type(e).__name__
        t = None
        if k == "TypeRefExpr" and not self._names_type(e):
            t = None                         # neither a value in scope nor a type: codegen reports it
        elif k == "DataTreeLiteral":
            t = "DataTree"
        elif k == "InterpolatedString":
            t = "String"
        elif k == "EnumLiteral":
            t = e.type_name or None
        else:
            try:
                t = _cx._infer_type(self.view, e)
            except Exception:                # codegen's rules raise for invalid code (e.g. a bare property name)
                t = None
            if t is None and k == "MessageSend" and \
                    _sel([p.selector for p in e.parts if p.selector]) in _ELEMENT_SELECTORS:
                t = self.elem_of(e.receiver)
            if t is None and k in ("MessageSend", "DotAccess"):
                s = self._attribute(e)
                if s is not None and s.member is not None:
                    t = s.member.returns
        self._types[key] = t
        return t

    def elem_of(self, e):
        """The element type of a typed-collection expression, when known: a
        local or parameter (`Array#T`, initWithType:, split:), `self.prop`
        declared `Array#T`, or a member whose declared result is `Array#T`."""
        k = type(e).__name__
        if k == "IdentifierExpr" and self.scope.is_local(e.name):
            return self.view._array_elem_types.get(e.name)
        if k == "DotAccess" and type(e.receiver).__name__ == "SelfExpr" and not self.in_extension:
            return self._property_elem(self.view.current_class, e.property_name)
        if k in ("MessageSend", "DotAccess"):
            s = self._attribute(e)
            if s is not None and s.member is not None:
                return s.member.elem
        return None

    # ── attribution ─────────────────────────────────────────────────────────
    def send(self, msg):
        s = self._attribute(msg)
        if s is not None:
            self.sends.append(s)

    def dot(self, e):
        s = self._attribute(e)
        if s is not None:
            self.sends.append(s)

    def _attribute(self, node):
        key = id(node)
        if key in self._members:
            return self._members[key]
        self._members[key] = None            # guards against cycles
        self._pinned.append(node)
        if type(node).__name__ == "MessageSend":
            s = self._attribute_send(node)
        else:
            s = self._attribute_dot(node)
        self._members[key] = s
        if s is not None and s.member is not None and s.member.ext is not None:
            node._yeet_extension = s.member.ext.method      # the extension codegen calls
        return s

    def _attribute_send(self, msg):
        sel = _sel([p.selector for p in msg.parts if p.selector])
        if not sel:                          # [Int: 42] literal construction
            return None
        recv = msg.receiver
        rk = type(recv).__name__
        v = self.view
        if rk == "SuperExpr":
            sup = self._superclass()
            if sup is None:
                return Send(msg, self.file, "super", None, sel, None, "no superclass")
            return self._result(msg, "super", sup, sel,
                                self._class_member(sup, sel, static=v.current_method_is_class_method, inits=True))
        if self._names_type(recv):
            return self._result(msg, "static", recv.name, sel, self._static_member(recv.name, sel))
        if rk == "SelfExpr" and v.current_method_is_class_method and not self.in_extension:
            cls = v.current_class
            return self._result(msg, "static", cls, sel, self._static_member(cls, sel) if cls else None)
        t = self.type_of(recv)
        if t is None:
            return Send(msg, self.file, "instance", None, sel, None, "receiver type unknown")
        return self._result(msg, "instance", t, sel, self._instance_member(t, sel))

    def _attribute_dot(self, e):
        prop = e.property_name
        recv = e.receiver
        rk = type(recv).__name__
        v = self.view
        if self._names_type(recv):
            return self._result(e, "static", recv.name, prop, self._static_dot(recv.name, prop))
        if rk == "IdentifierExpr" and recv.name in self.scope.cases:
            enum, case = self.scope.cases[recv.name]
            av = next((a for a in case.associated_values if a.name == prop), None)
            if av is None:
                return Send(e, self.file, "instance", enum.name, prop, None, "no such field")
            return Send(e, self.file, "instance", enum.name, prop,
                        Member("case_field", self.w.type_module(enum.name), enum.name, prop,
                               *_ann(av.type_annotation)))
        if rk == "SelfExpr" and not self.in_extension and v.current_class in self.w.classes:
            # codegen: `self.x` outside an extension is always the class's own member
            cls = v.current_class
            m = self._class_member(cls, prop, static=v.current_method_is_class_method, extensions=False)
            return self._result(e, "instance", cls, prop, m)
        t = self.type_of(recv)
        if t is None:
            return Send(e, self.file, "instance", None, prop, None, "receiver type unknown")
        return self._result(e, "instance", t, prop, self._instance_member(t, prop))

    def _result(self, node, kind, recv, sel, member):
        if member is None:
            reason = "unknown type" if self.w.type_module(recv) is None else "no such member"
            return Send(node, self.file, kind, recv, sel, None, reason)
        return Send(node, self.file, kind, recv, sel, member)

    def _superclass(self):
        cls = self.w.classes.get(self.view.current_class or "")
        return cls.superclass if cls is not None else None

    # members of a type ───────────────────────────────────────────────────────
    def _extension(self, t, sel):
        ext, clash, choices = self.w.extension(t, sel, self.module, self.ext_imports, self.file)
        if ext is None:
            return None
        return Member("extension", ext.module, ext.target, sel, *_ann(ext.method.return_type),
                      ext=ext, clash=clash, choices=choices)

    def _instance_member(self, t, sel):
        ext = self._extension(t, sel)
        if ext is not None:
            return ext
        if t in self.w.classes:
            return self._class_member(t, sel, static=False, extensions=False)
        if t in self.w.enums:
            decl = self.w.enums[t]
            for m in decl.methods or []:
                if _sel(m.selector_parts) == sel:
                    return Member("enum_method", self.w.type_module(t), t, sel, *_ann(m.return_type))
            return None
        if t in self.w.protocols:
            for m in self.w.protocols[t].methods or []:
                if _sel(m.selector_parts) == sel:
                    return Member("protocol_method", self.w.type_module(t), t, sel, *_ann(m.return_type))
            return None
        return self._builtin(t, sel)

    def _class_member(self, cls, sel, static, extensions=True, inits=False):
        """A member of a build class, walking superclasses, then the protocols
        the chain conforms to; a chain that leaves the build reaches the stdlib
        type it ends in. `inits`: initialisers count (a `super` init call)."""
        if extensions and not static:
            ext = self._extension(cls, sel)
            if ext is not None:
                return ext
        protocols, other_kind = [], None
        for c in self.w.chain(cls):
            decl = self.w.classes.get(c)
            if decl is None:
                if self._has_builtin(c, sel):
                    return self._builtin(c, sel)
                protocols.append(c)          # a stdlib base: tried with the protocols below
                break
            mod = self.w.module_of.get(c)
            for m in _members(decl.members):
                mk = type(m).__name__
                if inits and mk == "InitDecl" and _sel(m.selector_parts) == sel:
                    return Member("constructor", mod, c, sel, c)
                if mk == "MethodDecl" and _sel(m.selector_parts) == sel:
                    if bool(m.is_class_method) == static:
                        return Member("class_method" if static else "method", mod, c, sel, *_ann(m.return_type))
                    if static and other_kind is None:
                        # codegen sends `[Cls sel]` to an instance method too
                        other_kind = Member("class_method", mod, c, sel, *_ann(m.return_type))
                if not static and mk in ("PropertyDecl", "ComputedPropertyDecl") and m.name == sel:
                    return Member("property", mod, c, sel, *_ann(m.type_annotation))
            protocols.extend(decl.protocols or [])
        if other_kind is not None:
            return other_kind
        return self._protocol_member(protocols, sel)

    def _protocol_member(self, protocols, sel):
        """`sel` from the protocols (or stdlib bases) a class conforms to: a
        build protocol that declares it, else the stdlib type that routes it,
        else the first stdlib type listed (codegen-generated members such as
        Serializable's toJSON aren't in the manifests)."""
        first_stdlib = None
        for p in protocols:
            decl = self.w.protocols.get(p)
            if decl is not None:
                for m in decl.methods or []:
                    if _sel(m.selector_parts) == sel:
                        return Member("protocol_method", self.w.module_of.get(p), p, sel, *_ann(m.return_type))
                continue
            if p in self.w.module_of or self.w.type_module(p) is None:
                continue                     # a build class or enum, or nothing known
            if self._has_builtin(p, sel):
                return self._builtin(p, sel)
            if first_stdlib is None:
                first_stdlib = p
        return self._builtin(first_stdlib, sel) if first_stdlib else None

    def _static_member(self, t, sel):
        if t in self.w.classes:
            decl = self.w.classes[t]
            for m in _members(decl.members):
                if type(m).__name__ == "InitDecl" and _sel(m.selector_parts) == sel:
                    return Member("constructor", self.w.module_of.get(t), t, sel, t)
            if sel == "init":
                return Member("constructor", self.w.module_of.get(t), t, sel, t)
            return self._class_member(t, sel, static=True)
        if t in self.w.enums:
            # an enum's own class method — `[Coin smallest]`
            for m in self.w.enums[t].methods or []:
                if m.is_class_method and _sel(m.selector_parts) == sel:
                    return Member("enum_method", self.w.type_module(t), t, sel, *_ann(m.return_type))
            return None
        if t in self.w.protocols:
            return None
        return self._builtin(t, sel)

    def _route_keys(self, t):
        """The routing tables a send to `t` consults: its own, then (for UI
        types) UIElement's and UIStyleable's, as codegen_messages does."""
        if self.w.type_module(t) == _UI or t in self.w.classes:
            return (t,) + _ROUTE_FALLBACKS
        return (t,)

    def _has_builtin(self, t, sel):
        reg = self.w.bandolier
        for key in self._route_keys(t):
            if reg.routing_entry(key, sel) is not None or reg._property_entry(key, sel) is not None:
                return True
        return False

    def _static_dot(self, t, prop):
        if t in self.w.enums:
            decl = self.w.enums[t]
            if any(c.name == prop for c in decl.cases or []):
                return Member("enum_case", self.w.type_module(t), t, prop, t)
            return None
        if t in self.w.classes:
            for c in self.w.chain(t):
                decl = self.w.classes.get(c)
                if decl is None:
                    return self._builtin(c, prop)
                for m in _members(decl.members):
                    if type(m).__name__ == "PropertyDecl" and m.name == prop:
                        return Member("const", self.w.module_of.get(c), c, prop, *_ann(m.type_annotation))
            return None
        return self._builtin(t, prop)

    def _builtin(self, t, sel):
        """A stdlib type's member: it belongs to the module that exports the
        type (D11: routing lives with the owner)."""
        mod = self.w.type_module(t)
        if mod is None:
            return None
        reg = self.w.bandolier
        ret = None
        for key in self._route_keys(t):
            ret = reg.return_type(key, sel) or reg.property_return_type(key, sel)
            if ret:
                break
        if ret == "void":
            ret = None
        return Member("builtin", mod, t, sel, ret)


# ── the pass ────────────────────────────────────────────────────────────────

class Stats:
    def __init__(self):
        self.total = 0
        self.by_kind = {}                    # send kind -> [resolved, unresolved]
        self.members = {}                    # member kind -> count
        self.reasons = {}                    # unresolved reason -> count

    def add(self, s):
        self.total += 1
        row = self.by_kind.setdefault(s.kind, [0, 0])
        if s.member is not None:
            row[0] += 1
            self.members[s.member.kind] = self.members.get(s.member.kind, 0) + 1
        else:
            row[1] += 1
            self.reasons[s.reason] = self.reasons.get(s.reason, 0) + 1

    @property
    def resolved(self):
        return sum(r for r, _ in self.by_kind.values())

    def merge(self, other):
        self.total += other.total
        for k, (r, u) in other.by_kind.items():
            row = self.by_kind.setdefault(k, [0, 0])
            row[0] += r
            row[1] += u
        for k, n in other.members.items():
            self.members[k] = self.members.get(k, 0) + n
        for k, n in other.reasons.items():
            self.reasons[k] = self.reasons.get(k, 0) + n


def resolve_build(build, reg, testing=False, platform_dir=None):
    """Type every send of every file in `build` (after bindings: aliases are
    canonical, and each type the app or a wad declares carries its module).
    Sets fu.sends on each FileUnit, build.receivers (a Stats) and build.world
    (the declarations and extensions it resolved against); returns the Stats.
    Reports nothing."""
    world = World(build, reg, testing=testing, platform_dir=platform_dir)
    stats = Stats()
    for mod in build.modules:
        for fu in mod.files:
            r = Resolver(world)
            fu.sends = r.file_unit(fu)
            for s in fu.sends:
                stats.add(s)
    build.receivers = stats
    build.world = world
    return stats
