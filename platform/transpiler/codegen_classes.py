"""
Yeet Class Generation Module
Handles generation of C++ class definitions from Yeet class declarations.
"""

# Note: Import must match the main codegen.py import pattern
import re
import sys
import os

# Add the transpiler directory to path so we can import ast_nodes
transpiler_path = os.path.dirname(__file__)
sys.path.insert(0, transpiler_path)

try:
    from .ast_nodes import *
except ImportError:
    from ast_nodes import *

try:
    from .codegen_core import CodeGenError
    from .codegen_readonly import implicit_init_forbidden as _implicit_init_forbidden, _inits
    from .qualify import yeet_name
    from .codegen_types import VALUE_CPP, value_zero_init
except ImportError:
    from codegen_core import CodeGenError
    from codegen_readonly import implicit_init_forbidden as _implicit_init_forbidden, _inits
    from qualify import yeet_name
    from codegen_types import VALUE_CPP, value_zero_init


# ---------------------------------------------------------------------------
# Extracted from CppCodeGen — class/protocol/enum/method generation
# self = CppCodeGen instance
# ---------------------------------------------------------------------------
def _flat_class_methods(decl: ClassDecl):
    """Every MethodDecl of a class body, inside visibility/weak/strong blocks too."""
    def flat(members):
        for m in members or []:
            if isinstance(m, (VisibilityBlock, WeakBlock, StrongBlock)):
                yield from flat(getattr(m, "members", []))
            elif isinstance(m, MethodDecl):
                yield m
    return list(flat(decl.members))


def _ancestor_defining(self, start: str, pm: MethodDecl):
    """The nearest superclass (from `start` upward) that defines the protocol
    method `pm` (same selector, instance side), or None."""
    sel = "_".join(pm.selector_parts)
    t = start
    seen = set()
    while t and t in self.classes and t not in seen:
        seen.add(t)
        for m in _flat_class_methods(self.classes[t]):
            if "_".join(m.selector_parts) == sel and not m.is_class_method:
                return t
        t = self.classes[t].superclass
    return None


def gen_protocol(self, decl: ProtocolDecl):
    # Equatable is a known protocol — codegen handles it structurally (element-wise
    # equals injection), no C++ abstract base class is emitted for it.
    if decl.name == "Equatable":
        return
    # A protocol declared in Yeet source is always the program's (or a wad's)
    # own: the stdlib's protocols come from its headers, never from source. So
    # no protocol is skipped because its name matches a stdlib type. (Until
    # imports step 3-2 the PacketHandler, StreamHandler and UI/Theme names were,
    # left over from the inline-UI codegen, which dropped a program's own
    # protocol of that name.)
    self.emit(f"class {yeet_name(decl.name)} {{")
    self.emit("public:")
    self.indent()
    self.emit(f"virtual ~{yeet_name(decl.name)}() = default;")
    for method in decl.methods:
        ret = self.map_type(method.return_type, is_return=True)
        params = self.gen_param_list(method.params)
        name = self.method_cpp_name(method.selector_parts)
        # A virtual function can't be a template, so a protocol method can't
        # take what template_params makes one (imports step 3-8b: the
        # placeholder reached g++ before).
        for kind, pname in template_param_names(params):
            what = "an untyped Array" if kind == "Array" else "an Entry"
            fix = ("give the Array an element type, e.g. Array#Int" if kind == "Array" else
                   "pass the entry's key and value instead")
            selector = "".join(f"{s}:" for s in method.selector_parts) if method.params else method.selector_parts[0]
            raise CodeGenError(
                f"Protocol {yeet_name(decl.name)}'s method '{selector}' takes {what} ('{pname}'). A protocol "
                f"method can't take one (its C++ is a virtual function, which can't be a template): {fix}.",
                getattr(method, 'line', None), getattr(method, 'col', None))
        self.emit(f"virtual {ret} {name}({params}) = 0;")
    self.dedent()
    self.emit("};")

# ------------------------------------------------------------------
# Enum
# ------------------------------------------------------------------

def gen_enum(self, decl: EnumDecl):
    has_assoc = any(c.associated_values for c in decl.cases)

    if not self._enum_class_form(decl):
        self.emit(f"enum class {yeet_name(decl.name)} {{")
        self.indent()
        for i, case in enumerate(decl.cases):
            comma = "," if i < len(decl.cases) - 1 else ""
            self.emit(f"{case.name}{comma}")
        self.dedent()
        self.emit("};")
        self.blank()
        self.emit(f"::std::ostream& operator<<(::std::ostream& os, {decl.name} val) {{")
        self.indent()
        self.emit("switch (val) {")
        self.indent()
        for case in decl.cases:
            self.emit(f'case {decl.name}::{case.name}: os << "{case.name}"; break;')
        self.dedent()
        self.emit("}")
        self.emit("return os;")
        self.dedent()
        self.emit("}")
    else:
        self.emit(f"class {yeet_name(decl.name)} {{")
        self.emit("public:")
        self.indent()

        self.emit("enum class Tag {")
        self.indent()
        for i, case in enumerate(decl.cases):
            comma = "," if i < len(decl.cases) - 1 else ""
            self.emit(f"{case.name}{comma}")
        self.dedent()
        self.emit("};")
        self.blank()
        self.emit("Tag tag;")
        self.blank()

        for case in decl.cases:
            if case.associated_values:
                self.emit(f"struct {case.name}_data {{")
                self.indent()
                for av in case.associated_values:
                    self.emit(f"{self.map_type(av.type_annotation)} {av.name};")
                self.dedent()
                self.emit("};")

        assoc_cases = [c for c in decl.cases if c.associated_values]
        if assoc_cases:
            self.blank()
            for case in assoc_cases:
                self.emit(f"::std::optional<{case.name}_data> {case.name}_val;")

        self.blank()

        for case in decl.cases:
            if case.associated_values:
                params = ", ".join(f"{self.map_type(av.type_annotation)} {av.name}"
                                   for av in case.associated_values)
                self.emit(f"static {decl.name} {case.name}({params}) {{")
                self.indent()
                self.emit(f"{decl.name} result;")
                self.emit(f"result.tag = Tag::{case.name};")
                fields = ", ".join(av.name for av in case.associated_values)
                self.emit(f"result.{case.name}_val = {case.name}_data{{{fields}}};")
                self.emit("return result;")
                self.dedent()
                self.emit("}")
            else:
                self.emit(f"static {decl.name} {case.name}_case() {{")
                self.indent()
                self.emit(f"{decl.name} result;")
                self.emit(f"result.tag = Tag::{case.name};")
                self.emit("return result;")
                self.dedent()
                self.emit("}")
        self.blank()

        for case in assoc_cases:
            self.emit(f"const {case.name}_data& get_{case.name}() const {{")
            self.indent()
            self.emit(f"return {case.name}_val.value();")
            self.dedent()
            self.emit("}")

        if not has_assoc:
            # A bare-case enum that has methods is still just its case: `==`, `!=` and `<`
            # compare cases, exactly as they do for the `enum class` shape it would have
            # without the methods. An enum whose cases
            # carry values has no `==`: its cases are told apart by `match`.
            self.blank()
            self.emit(f"bool operator==(const {decl.name}& o) const {{ return tag == o.tag; }}")
            self.emit(f"bool operator!=(const {decl.name}& o) const {{ return tag != o.tag; }}")
            self.emit(f"bool operator<(const {decl.name}& o) const {{ return tag < o.tag; }}")
            self.emit(f"bool operator>(const {decl.name}& o) const {{ return tag > o.tag; }}")
            self.emit(f"bool operator<=(const {decl.name}& o) const {{ return tag <= o.tag; }}")
            self.emit(f"bool operator>=(const {decl.name}& o) const {{ return tag >= o.tag; }}")

        # An enum method's `self` is the enum VALUE. current_class names the enum while its
        # methods are emitted, so `self` infers as the enum (a `match self` is checked for
        # exhaustiveness) and is emitted `(*this)`, not the `this` pointer a class uses.
        _prev_class = self.current_class
        self.current_class = decl.name
        try:
            for method in decl.methods:
                self.gen_method(method, decl.name)
        finally:
            self.current_class = _prev_class

        self.dedent()
        self.emit("};")
        self.blank()
        # prints as its case name, like the `enum class` shape
        self.emit(f"inline ::std::ostream& operator<<(::std::ostream& os, const {decl.name}& val) {{")
        self.indent()
        self.emit("switch (val.tag) {")
        self.indent()
        for case in decl.cases:
            self.emit(f'case {decl.name}::Tag::{case.name}: os << "{case.name}"; break;')
        self.dedent()
        self.emit("}")
        self.emit("return os;")
        self.dedent()
        self.emit("}")

# ------------------------------------------------------------------
# Class
# ------------------------------------------------------------------

        
def _gen_class_original(self, decl: ClassDecl):
    self.current_class = decl.name
    # (Step C) A serialized class's trampolines call weak_from_this(), so it always
    # needs enable_shared_from_this — force it on rather than relying on the
    # body-scan below (which looks for shared_from_this()).
    if self._is_homed_class(decl.name):
        self._esft_required = getattr(self, '_esft_required', set()) | {decl.name}
    # esft optimisation: for a plain class we defer the enable_shared_from_this
    # decision until after the body is generated (see end of function).
    _defer_esft = False
    is_exception = decl.name in self._exception_classes
    is_ytobject_subclass = self._is_ytobject_subclass(decl)

    # Skip generating classes that are provided by the runtime
    if decl.name in self.RUNTIME_EXCEPTION_CLASSES or decl.name in ("YTObject", "Equatable", "Console"):
        self.current_class = None
        return

    bases = []

    # Runtime bases that already derive enable_shared_from_this: a program class on
    # top of one must NOT add its own (two esft bases make shared_from_this() ambiguous).
    _ui_bases_with_esft = {
        "UIElement", "UIControl", "UIClickable", "UIContainerBase",
        "HorizontalList", "VerticalList", "GridContainer", "Expander", "TabView",
        "ScrollView", "ZStack", "Label", "Image", "RadioGroup",
        "NumberInput", "Badge", "Dropdown", "Spacer", "Divider",
        "Button", "ProgressBar", "Slider", "Checkbox", "Toggle",
        "SelectList", "TextInput", "MultiLineTextInput", "Splitter",
    }

    # Superclass
    if decl.superclass:
        # P2-12: YeetTest is the test-runtime base, defined only in Testing.yeet (injected
        # by `yeet test`). A class extending it in an ordinary build has no such base, which
        # used to leak a g++ "expected class-name" at the generated `: public YeetTest`.
        # Catch it here with a Yeet diagnostic that points at the test harness.
        if decl.superclass == "YeetTest" and "YeetTest" not in self.classes:
            raise CodeGenError(
                f"class '{yeet_name(decl.name)}' extends YeetTest, which exists only in a test "
                f"built with `yeet test`. Put test classes in a *Tests.yeet file under the "
                f"module's tests/ directory — they cannot be compiled into an ordinary program.",
                getattr(decl, 'line', None), getattr(decl, 'col', None))
        cpp_super = self._base_cpp(decl.superclass)
        if is_exception:
            # Exception subclasses: inherit from the Yeet exception parent (value type)
            bases.append(f"public {cpp_super}")
        elif decl.superclass == "YTObject" or is_ytobject_subclass:
            # YTObject subclasses: use the runtime YTObject as base
            # enable_shared_from_this comes from YTObject already
            bases.append(f"public {cpp_super}")
        else:
            bases.append(f"public {cpp_super}")
            # A MODULE base that is a plain interface (a bare export such as Timer's
            # TimerHandler, Sockets' handlers) brings no enable_shared_from_this, so this
            # class is the root of its own hierarchy: decide esft from its body exactly as
            # for a plain class below. Found by the Lighthouse demo: a
            # `TimerHandler` subclass writing `with:<self as me>` failed in g++ with
            # "'shared_from_this' was not declared". A program superclass is handled by
            # its own root (_compute_esft_required); Core's Invocation and the widget
            # bases derive esft themselves.
            if (decl.superclass not in self.classes
                    and decl.superclass not in _ui_bases_with_esft
                    and not self._reaches_invocation(decl.name)):
                _defer_esft = True
    elif is_exception:
        # Exception class detected by throw/catch usage but no explicit superclass
        bases.append("public ::Yeet::Core::Exception")
    else:
        # Only add enable_shared_from_this if no protocol base already provides it
        _has_ui_base = any(p in _ui_bases_with_esft for p in decl.protocols)
        if not _has_ui_base:
            # Don't add enable_shared_from_this yet — only plain classes whose
            # generated body actually calls shared_from_this() need it. Decide
            # after the body is emitted (saves 16 bytes/instance otherwise).
            _defer_esft = True

    # Protocol conformance — the C++ base class of each protocol (_base_cpp)
    #
    # a protocol an ancestor already conforms to is not added as a
    # base a second time. `class Cat : Animal <Reflectable>` with `Animal <Reflectable>`
    # made Cat inherit the protocol's C++ base twice, and every use of a Cat as that
    # protocol failed in the C++ compiler ("cannot convert 'Cat' to 'ReflectablePtr&'")
    # instead of being accepted — repeating a conformance is harmless and reads naturally.
    def _ancestor_conforms(proto):
        t, seen = decl.superclass, set()
        while t and t in self.classes and t not in seen:
            seen.add(t)
            if proto in getattr(self.classes[t], "protocols", []):
                return True
            t = self.classes[t].superclass
        return False
    for proto in decl.protocols:
        if _ancestor_conforms(proto):
            continue
        bases.append(f"public {self._base_cpp(proto)}")

    base_str = (" : " + ", ".join(bases)) if bases else ""

    # Snapshot every output stream's length so we can detect whether this
    # class's generated body emits shared_from_this() (in any stream).
    _esft_marks = {k: len(v) for k, v in self.outputs.items()}
    _esft_stream = self._active_stream
    _esft_hdr_idx = _esft_marks[_esft_stream]
    _esft_hdr_bases = list(bases)

    self.emit(f"class {yeet_name(decl.name)}{base_str} {{")

    use_meta = self._class_uses_metaclass(decl)

    # Method and constructor bodies are emitted out of line, after every class
    # and metaclass is complete (flush_deferred_definitions). Inside a class
    # body only the declarations remain, so a body may call its own class's
    # + methods (Thing_meta is complete by then, issue 2.3), and a method with a
    # deduced (`auto`) return type is defined before any body that calls it,
    # whatever the source order or visibility block (issue 2.29).
    _prev_defer_owner = getattr(self, '_defer_owner', None)
    _prev_class_defs = getattr(self, '_class_defs', None)
    self._defer_owner = yeet_name(decl.name)
    self._class_defs = []

    public_members = []
    private_members = []
    protected_members = []
    metaclass_methods = []  # user-defined + methods, hoisted to the metaclass

    def _route(m, bucket):
        # When the class uses a metaclass, + methods are emitted on the
        # metaclass instead of inline on the instance class.
        if use_meta and isinstance(m, MethodDecl) and m.is_class_method:
            metaclass_methods.append(m)
        else:
            bucket.append(m)

    for member in decl.members:
        if isinstance(member, VisibilityBlock):
            if member.visibility == "private":
                for sub in member.members:
                    _route(sub, private_members)
            elif member.visibility == "protected":
                for sub in member.members:
                    _route(sub, protected_members)
            else:
                for sub in member.members:
                    _route(sub, public_members)
        else:
            _route(member, public_members)
    self.emit("public:")
    self.indent()
    if use_meta:
        # + methods live on the metaclass; let them reach private members
        # (a factory + method calling a private set-up method, issue 2.28).
        self.emit(f"friend class {yeet_name(decl.name)}_meta;")

    # A serialized object captures its home
    # lane at construction: CREATED-ON — the lane bound to the constructing thread (main, or a
    # reactor lane under YEET_LANES>1), or UNHOMED (nullptr) when that thread is the pool, where
    # nobody else can hold it: its calls run inline wherever it is until a cross-lane call hands
    # it to a lane, which adopts it (D19). Until this was pinned to main: an object a
    # reactor's handler created was "homed on main", so every call to it from its own handler was
    # a hop and a reactor-homed object never existed — found by the A→B→A probe,.
    if self._is_homed_class(decl.name) and self._homed_root(decl.name) == decl.name:
        self.emit("// (Homelane D17 / H1) home lane, captured at construction (created-on; nullptr = unhomed, created on the pool). Subclasses inherit it.")
        self.emit("::Yeet::Core::rt::Lane* _yeet_home_lane = ::Yeet::Core::rt::Lane::current();")
    if self._is_homed_class(decl.name):
        _emit_adopt_children(self, decl)
    _emit_release_children(self, decl)

    # Emit a default no-arg constructor so subclasses can chain to us,
    # and for subclasses so C++ can construct them before init is called.
    # Skip if the class already defines its own no-arg init (- init { ... })
    # to avoid duplicate constructor errors.
    is_exception = decl.name in self._exception_classes
    if is_exception:
        # [AppError init] (or a subclass's implicit chaining) needs a no-arg
        # constructor; the runtime Exception base takes a message.
        has_noarg_init = any(
            isinstance(m, InitDecl) and m.selector_parts == ["init"] and len(m.params) == 0
            for m in decl.members
        )
        if not has_noarg_init:
            if decl.superclass and decl.superclass in self.classes:
                self.emit(f"{yeet_name(decl.name)}() : {self._base_cpp(decl.superclass)}() {{}}")
            else:
                parent = self._base_cpp(decl.superclass) if decl.superclass else "::Yeet::Core::Exception"
                self.emit(f'{yeet_name(decl.name)}() : {parent}("") {{}}')
            self.blank()
        # row7 (: auto-inherit for
        # Exceptions): an exception subclass that declares NO initialiser of its own
        # inherits `initWithMessage:` — so `[Boom initWithMessage:"x"]` (lowered to
        # the constructor `Boom("x")`) compiles. The base is message-constructed via
        # the chain and the inherited public `message` field is set. Skipped when the
        # class declares any init (its own constructor(s) take over, and a 1-param
        # init would collide with this signature — Swift's "custom init suppresses
        # inherited" rule).
        has_any_init = any(isinstance(m, InitDecl) for m in decl.members)
        if not has_any_init:
            _parent = self._base_cpp(decl.superclass) if decl.superclass else "::Yeet::Core::Exception"
            self.emit(f'{yeet_name(decl.name)}(::Yeet::Core::Value message) : {_parent}("") '
                      f'{{ this->message = ::Yeet::Core::yeet_arg_string(message); }}')
            self.blank()
    if not is_exception:
        has_noarg_init = any(
            isinstance(m, InitDecl) and m.selector_parts == ["init"] and len(m.params) == 0
            for m in decl.members
        )
        if not has_noarg_init:
            if decl.superclass and decl.superclass in self.classes:
                parent = self._base_cpp(decl.superclass)
                self.emit(f"{yeet_name(decl.name)}() : {parent}() {{}}")
            else:
                self.emit(f"{yeet_name(decl.name)}() {{}}")
            self.blank()
        # Auto-generate static init() factory so [ClassName init] works
        # without requiring the programmer to write an explicit - init {}.
        # not when the class (or an ancestor) has readonly properties
        # that only an explicit initialiser sets — the semantic pass has already
        # rejected any [X init] send, and the factory must not exist either.
        if not has_noarg_init and not _implicit_init_forbidden(self, decl):
            self.emit(f"static ::std::shared_ptr<{decl.name}> init() {{")
            self.indent()
            self.emit(f"return ::std::make_shared<{decl.name}>();")
            self.dedent()
            self.emit("}")
            self.blank()

    for member in public_members:
        self.gen_class_member(member, decl.name)

    # follow-up: a protocol method the class INHERITS rather than defines.
    # Yeet says an inherited method satisfies the protocol; in C++ the protocol is a
    # separate pure-virtual base, so `Derived : Base, Sized` with `size` only on Base
    # left Sized::size abstract and made `d->size()` ambiguous ("request for member
    # 'size' is ambiguous" at g++). Emit a forwarder that overrides the protocol's
    # slot and calls the nearest ancestor's implementation.
    _own_sels = {("_".join(m.selector_parts), bool(m.is_class_method))
                 for m in _flat_class_methods(decl)}
    for proto in decl.protocols:
        pdecl = self.protocols.get(proto)
        if pdecl is None:
            continue
        for pm in pdecl.methods:
            key = ("_".join(pm.selector_parts), bool(pm.is_class_method))
            if key in _own_sels or pm.is_class_method:
                continue
            anc = _ancestor_defining(self, decl.superclass, pm)
            if anc is None:
                continue   # not provided by the chain: the semantic pass reported it, or an extension does
            ret = self.map_type(pm.return_type, is_return=True)
            params = self.gen_param_list(pm.params)
            name = self.method_cpp_name(pm.selector_parts)
            args = ", ".join(p.name for p in pm.params)
            self.emit(f"{ret} {name}({params}) override {{ return {self._cpp_name(anc)}::{name}({args}); }}")

    # Auto-generate describe() for YTObject subclasses that don't define their own
    if is_ytobject_subclass and not self._has_describe_method(decl):
        self._gen_default_describe(decl, public_members)

    # ── Serializable: codegen-emitted JSON serialization over fields ──
    # A class declared `<Serializable>` gets a `toJSON` (encode) and a static
    # `fromJSON:` (decode), built from the fields the codegen already knows —
    # compile-time reflection, no runtime type info. Handles primitive fields
    # (String/Int/Float/Bool), their nullable forms (optional -> JSON null), and
    # nested <Serializable> objects (recursively). Arrays/collections and enums
    # are not yet handled and are skipped. Nested types must be declared before
    # the classes that embed them (their methods are referenced inline).
    if "Serializable" in getattr(decl, "protocols", []):
        def _q(s):  # Python string -> C++ string literal
            return '"' + s.replace('\\', '\\\\').replace('"', '\\"') + '"'
        _PRIMS = {"String", "Int", "Float", "Bool"}
        _ACC = {"String": "stringValue", "Int": "intValue",
                "Float": "floatValue", "Bool": "boolValue"}
        _DFLT = {"String": "::std::string()", "Int": "0",
                 "Float": "0.0", "Bool": "false"}
        _known = getattr(self, "classes", {})

        def _classify(p):
            ta = p.type_annotation
            tn = getattr(ta, "name", "")
            if getattr(p, "is_class_const", False):
                return None
            # Collections (Array#X / Set / Map) are a future extension.
            if getattr(ta, "element_type", "") or tn in ("Array", "Set", "Map", "List"):
                return None
            nul = bool(getattr(ta, "nullable", False))
            if tn in _PRIMS:
                return ("prim", tn, nul)
            cd = _known.get(tn)
            if cd is not None and "Serializable" in getattr(cd, "protocols", []):
                return ("nested", tn, nul)
            return None

        _fields = []
        for m in decl.members:
            if m.__class__.__name__ == 'PropertyDecl':
                k = _classify(m)
                if k:
                    _fields.append((m, k))

        # encode -------------------------------------------------------------
        self.emit()
        self.emit("::std::string toJSON() const {")
        self.indent()
        self.emit("::std::ostringstream _j;")
        self.emit("_j.precision(15);")
        self.emit(r'''auto _esc = [](const ::std::string& _s){ ::std::string _o; for (char _c : _s){ if (_c=='"'||_c=='\\') _o+='\\'; _o+=_c; } return _o; };''')
        self.emit(f'_j << {_q("{")};')
        for i, (p, (cat, tn, nul)) in enumerate(_fields):
            nm = p.name
            key = ("," if i else "") + '"' + nm + '":'
            self.emit(f'_j << {_q(key)};')
            if cat == "prim" and not nul:
                if tn == "String":
                    self.emit(f'_j << {_q(chr(34))} << _esc(::Yeet::Core::yeet_arg_string({nm})) << {_q(chr(34))};')   # a String property is a Value: the view binds the escaper's const std::string&
                elif tn == "Bool":
                    self.emit(f'_j << ({nm} ? {_q("true")} : {_q("false")});')
                else:
                    # An Int / Float property is a Value (phase 5): stream the raw number, so
                    # the JSON spelling is the ostream's as before (a Float 2 is `2`, not `2.0`).
                    self.emit(f'_j << static_cast<{"int64_t" if tn == "Int" else "double"}>({nm});')
            elif cat == "prim" and nul:
                # A nullable primitive property is a Value (Onevalue phase 2): read it
                # as its type, as a narrowed binding is read.
                _rd = self.value_narrowed_read(nm, tn)
                if tn == "String":
                    self.emit(f'if ({nm}) {{ _j << {_q(chr(34))} << _esc(::Yeet::Core::yeet_arg_string({_rd})) << {_q(chr(34))}; }} else {{ _j << {_q("null")}; }}')
                elif tn == "Bool":
                    self.emit(f'if ({nm}) {{ _j << ({_rd} ? {_q("true")} : {_q("false")}); }} else {{ _j << {_q("null")}; }}')
                else:
                    self.emit(f'if ({nm}) {{ _j << static_cast<{"int64_t" if tn == "Int" else "double"}>({_rd}); }} else {{ _j << {_q("null")}; }}')
            else:  # nested
                self.emit(f'if ({nm}) {{ _j << {nm}->toJSON(); }} else {{ _j << {_q("null")}; }}')
        self.emit(f'_j << {_q("}")};')
        self.emit("return _j.str();")
        self.dedent()
        self.emit("}")

        # decode -------------------------------------------------------------
        # _fromTree reads straight from a parsed node so nested objects rebuild
        # without re-stringifying (which would lose number/bool typing).
        self.emit()
        self.emit(f"static ::std::shared_ptr<{decl.name}> _fromTree(const ::Yeet::Foundation::Data::DataTreePtr& _t) {{")
        self.indent()
        self.emit(f"auto _o = ::std::make_shared<{decl.name}>();")
        self.emit("if (!_t) return _o;")
        for (p, (cat, tn, nul)) in _fields:
            nm = p.name
            if cat == "prim" and not nul:
                self.emit(f'{{ auto _c = _t->_get_child({_q(nm)}); _o->{nm} = (_c ? _c->{_ACC[tn]}().value_or({_DFLT[tn]}) : {_DFLT[tn]}); }}')
            elif cat == "prim" and nul:
                self.emit(f'{{ auto _c = _t->_get_child({_q(nm)}); if (_c) _o->{nm} = _c->{_ACC[tn]}(); }}')
            else:  # nested
                self.emit(f'{{ auto _c = _t->_get_child({_q(nm)}); if (_c && !_c->get_isNull()) _o->{nm} = {tn}::_fromTree(_c); }}')
        self.emit("return _o;")
        self.dedent()
        self.emit("}")

        self.emit()
        self.emit(f"static ::std::shared_ptr<{decl.name}> fromJSON(const ::std::string& _s) {{")
        self.indent()
        self.emit(f"return {decl.name}::_fromTree(::Yeet::Foundation::Data::JSON::parse(_s));")
        self.dedent()
        self.emit("}")

    # ── Reflectable: codegen-emitted field table for runtime reflection ──
    # A class declared `<Reflectable>` inherits the stdlib Reflectable base and
    # overrides _typeName()/_reflectFields() so a Mirror can read its fields by
    # name/index at runtime. Primitive fields (incl. nullable) and nested
    # <Reflectable> objects are exposed; collections and other types are skipped.
    #
    # the table is emitted for every class that is Reflectable —
    # declared on the class or on an ancestor — and lists the inherited fields first. It
    # used to be emitted only where `<Reflectable>` was written, from that class's own
    # members: a subclass that did not repeat the protocol reflected AS ITS PARENT (a Dog's
    # Mirror said typeName "Animal" and had no `tricks`), and one that did repeat it would
    # have listed only its own fields.
    _r_chain = []                       # this class's Reflectable lineage, root first
    _r_t, _r_seen, _r_is = decl.name, set(), False
    while _r_t and _r_t in getattr(self, "classes", {}) and _r_t not in _r_seen:
        _r_seen.add(_r_t)
        _r_chain.insert(0, self.classes[_r_t])
        if "Reflectable" in getattr(self.classes[_r_t], "protocols", []):
            _r_is = True
        _r_t = self.classes[_r_t].superclass
    if "Reflectable" in getattr(decl, "protocols", []):
        _r_is = True
        if not _r_chain:
            _r_chain = [decl]
    if _r_is:
        _RPRIMS = {"String", "Int", "Float", "Bool"}
        _RKIND = {"String": "String", "Int": "Int", "Float": "Float", "Bool": "Bool"}
        _RSLOT = {"String": "s", "Int": "i", "Float": "f", "Bool": "b"}
        _rknown = getattr(self, "classes", {})

        def _rclassify(p):
            ta = p.type_annotation
            tn = getattr(ta, "name", "")
            if getattr(p, "is_class_const", False):
                return None
            if getattr(ta, "element_type", "") or tn in ("Array", "Set", "Map", "List"):
                return None
            nul = bool(getattr(ta, "nullable", False))
            if tn in _RPRIMS:
                return ("prim", tn, nul)
            cd = _rknown.get(tn)
            if cd is not None and "Reflectable" in getattr(cd, "protocols", []):
                return ("nested", tn, nul)
            return None

        _rfields = []
        _r_names = set()
        for _r_cls in _r_chain:
            for m in _r_cls.members:
                if m.__class__.__name__ == 'PropertyDecl' and m.name not in _r_names:
                    k = _rclassify(m)
                    if k:
                        _r_names.add(m.name)
                        _rfields.append((m, k))

        self.emit()
        self.emit(f'::std::string _typeName() const override {{ return "{yeet_name(decl.name)}"; }}')
        self.emit()
        self.emit("::std::vector<::Yeet::Foundation::Reflect::ReflectField> _reflectFields() const override {")
        self.indent()
        self.emit("::std::vector<::Yeet::Foundation::Reflect::ReflectField> _f;")
        for (p, (cat, tn, nul)) in _rfields:
            nm = p.name
            tdisp = yeet_name(tn) + ("?" if nul else "")      # a Mirror reads the Yeet name
            if cat == "prim" and not nul:
                # the slot is a native std::string / int64_t / double / bool: a Value-carried
                # property converts explicitly (an already-raw property passes through the
                # identity overload)
                _rv = {"String": "yeet_arg_string", "Int": "yeet_arg_int", "Float": "yeet_arg_float", "Bool": "yeet_arg_bool"}[tn]
                self.emit(f'{{ ::Yeet::Foundation::Reflect::ReflectField _r; _r.name="{nm}"; _r.type="{tdisp}"; _r.kind=::Yeet::Foundation::Reflect::ReflectField::Kind::{_RKIND[tn]}; _r.{_RSLOT[tn]}=::Yeet::Core::{_rv}({nm}); _f.push_back(::std::move(_r)); }}')
            elif cat == "prim" and nul:
                # A nullable primitive property is a Value (Onevalue phase 2): read as its type.
                _rd = self.value_narrowed_read(nm, tn)
                if tn == "String":
                    _rd = f"::Yeet::Core::yeet_arg_string({nm})"   # the Value → const std::string& conversion is explicit
                self.emit(f'{{ ::Yeet::Foundation::Reflect::ReflectField _r; _r.name="{nm}"; _r.type="{tdisp}"; if ({nm}) {{ _r.kind=::Yeet::Foundation::Reflect::ReflectField::Kind::{_RKIND[tn]}; _r.{_RSLOT[tn]}={_rd}; }} else {{ _r.kind=::Yeet::Foundation::Reflect::ReflectField::Kind::Null; }} _f.push_back(::std::move(_r)); }}')
            else:  # nested Reflectable object
                self.emit(f'{{ ::Yeet::Foundation::Reflect::ReflectField _r; _r.name="{nm}"; _r.type="{tdisp}"; if ({nm}) {{ _r.kind=::Yeet::Foundation::Reflect::ReflectField::Kind::Object; _r.obj={nm}; }} else {{ _r.kind=::Yeet::Foundation::Reflect::ReflectField::Kind::Null; }} _f.push_back(::std::move(_r)); }}')
        self.emit("return _f;")
        self.dedent()
        self.emit("}")

    self.dedent()

    if protected_members:
        self.emit("protected:")
        self.indent()
        for member in protected_members:
            self.gen_class_member(member, decl.name)
        self.dedent()

    if private_members:
        self.emit("private:")
        self.indent()
        for member in private_members:
            self.gen_class_member(member, decl.name)
        self.dedent()

    self.emit("};")

    # ── Metaclass emission ────────────────────────────────────────────────
    # A pure-Yeet class additionally emits a metaclass holding its + methods
    # as virtual methods, plus a singleton instance. This makes + methods
    # participate in inheritance polymorphically: [Class method] dispatches
    # through Class_class, and [self method] inside a + body dispatches
    # virtually through `this`.
    if use_meta:
        meta_name = f"{yeet_name(decl.name)}_meta"
        # Forward decl of the metaclass and `extern` decl of the singleton
        # are emitted up front (see codegen.py forward-declaration block),
        # so + method bodies can reference any ClassName_class. Both are
        # declared in the class's namespace (imports D13, step 3-6c).
        if decl.superclass and decl.superclass in self.classes \
                and self._class_uses_metaclass(self.classes[decl.superclass]):
            self.emit(f"class {meta_name} : public {self._cpp_name(decl.superclass)}_meta {{")
        else:
            self.emit(f"class {meta_name} {{")
        self.emit("public:")
        self.indent()
        self.emit(f"virtual ~{meta_name}() = default;")
        self.blank()
        prev_emitting_metaclass = getattr(self, '_emitting_metaclass', False)
        self._emitting_metaclass = True
        self._defer_owner = meta_name
        for m in metaclass_methods:
            self.gen_method(m, decl.name)
        self._defer_owner = yeet_name(decl.name)
        self._emitting_metaclass = prev_emitting_metaclass
        self.dedent()
        self.emit("};")
        # Definition of the singleton — matches the extern declaration.
        # Static storage (not `new`) — no heap allocation, no leak, and
        # destroyed in reverse order at program exit.
        self.emit(f"static {meta_name} {yeet_name(decl.name)}_class_storage;")
        self.emit(f"{meta_name}* const {yeet_name(decl.name)}_class = &{yeet_name(decl.name)}_class_storage;")
        self.blank()

    _class_defs = self._class_defs
    self._defer_owner = _prev_defer_owner
    self._class_defs = _prev_class_defs
    if _class_defs:
        if not hasattr(self, '_pending_definitions'):
            self._pending_definitions = []
        self._pending_definitions.append({
            "ns": self._decl_namespace(decl),
            "file": getattr(self, 'current_source_file', None),
            "defs": _class_defs,
        })

    if _defer_esft:
        _used = decl.name in getattr(self, '_esft_required', set())
        if not _used:
            for _d in _class_defs:
                if any("shared_from_this()" in _ln for _ln in _d["lines"]):
                    _used = True
                    break
        for _k, _v in self.outputs.items():
            if _used:
                break
            for _ln in _v[_esft_marks.get(_k, 0):]:
                if "shared_from_this()" in _ln:
                    _used = True
                    break
        if _used:
            _new_bases = [f"public ::std::enable_shared_from_this<{decl.name}>"] + _esft_hdr_bases
            _bs = " : " + ", ".join(_new_bases)
            _orig = self.outputs[_esft_stream][_esft_hdr_idx]
            _prefix = _orig[:len(_orig) - len(_orig.lstrip())]
            self.outputs[_esft_stream][_esft_hdr_idx] = f"{_prefix}class {yeet_name(decl.name)}{_bs} {{"

    self.current_class = None

def _is_yeettest_subclass(self, decl: ClassDecl) -> bool:
    """Check if a class is a YeetTest subclass (directly or transitively)."""
    if decl.superclass == "YeetTest":
        return True
    if decl.superclass and decl.superclass in self.classes:
        return self._is_yeettest_subclass(self.classes[decl.superclass])
    return False

def _class_uses_metaclass(self, decl: ClassDecl) -> bool:
    """Return True if this class participates in the metaclass model.

    A class uses a metaclass when it is a pure-Yeet class — not an exception
    class, and its entire superclass chain consists of user-defined Yeet
    classes (no runtime/UI ancestor). Classes that extend a runtime widget
    keep the legacy static-method emission for their + methods, since the
    runtime side has no corresponding _meta type to inherit from.
    """
    if decl.name in self._exception_classes:
        return False
    if decl.name in self.RUNTIME_EXCEPTION_CLASSES or decl.name in ("YTObject", "Equatable", "Console"):
        return False
    sup = decl.superclass
    while sup:
        if sup not in self.classes:
            return False  # superclass chain reaches a runtime/UI class
        sup = self.classes[sup].superclass
    return True

def _iter_class_methods(self, decl: ClassDecl):
    """Yield all user-defined + (class) MethodDecls of a class, including
    those nested inside visibility blocks."""
    for member in decl.members:
        if isinstance(member, VisibilityBlock):
            for sub in member.members:
                if isinstance(sub, MethodDecl) and sub.is_class_method:
                    yield sub
        elif isinstance(member, MethodDecl) and member.is_class_method:
            yield member

def _ancestor_has_class_method(self, class_name: str, cpp_name: str) -> bool:
    """True if any *ancestor* (strictly above class_name) defines a + method
    whose C++ name matches cpp_name. Used to decide `override` on metaclass
    methods."""
    if class_name not in self.classes:
        return False
    sup = self.classes[class_name].superclass
    while sup and sup in self.classes:
        for m in self._iter_class_methods(self.classes[sup]):
            if self.method_cpp_name(m.selector_parts) == cpp_name:
                return True
        sup = self.classes[sup].superclass
    return False

def _resolve_class_method(self, class_name: str, cpp_name: str) -> bool:
    """True if class_name or any ancestor defines a + method with this C++
    name. Used by message dispatch to route [Class method] through the
    metaclass singleton."""
    cur = class_name
    while cur and cur in self.classes:
        for m in self._iter_class_methods(self.classes[cur]):
            if self.method_cpp_name(m.selector_parts) == cpp_name:
                return True
        cur = self.classes[cur].superclass
    return False

def _is_ytobject_subclass(self, decl: ClassDecl) -> bool:
    """Check if a class is a YTObject subclass (directly or transitively)."""
    if decl.superclass == "YTObject":
        return True
    if decl.superclass and decl.superclass in self.classes:
        return self._is_ytobject_subclass(self.classes[decl.superclass])
    return False

def _overrides_native_string_method(self, class_name, decl) -> bool:
    """Does `decl` (a method of `class_name`) override a method of the first NATIVE
    type on the class's superclass chain whose declared return is String? YTObject's
    describe/toString count whatever the manifest says (they are C++ virtuals)."""
    return _overrides_native_method(self, class_name, decl) == "String"


def _overrides_native_method(self, class_name, decl):
    """The declared Yeet return type of the method `decl` overrides on the first NATIVE
    type up `class_name`'s superclass chain — "String", "Int", "Bool", "void", … — or
    None when no native base routes that selector. YTObject's describe / toString /
    equals: are C++ virtuals whatever a manifest says. (Phase 3 asked this for String;
    phase 5 for every primitive: an override must keep the base's C++ signature.)"""
    sel = ":".join(decl.selector_parts) + (":" if decl.params else "")
    cur = self.classes.get(class_name)
    seen = set()
    while cur is not None and cur.superclass and cur.superclass not in seen:
        seen.add(cur.superclass)
        sup = cur.superclass
        if sup not in self.classes:
            if sup == "YTObject":
                if sel in ("describe", "toString"):
                    return "String"
                if sel == "equals:":
                    return "Bool"
            reg = getattr(self, "_bandolier", None)
            if reg is not None:
                try:
                    r = reg.return_type(sup, sel)
                except Exception:
                    r = None
                if r is not None:
                    return r
            return None
        cur = self.classes[sup]
    return None


# A primitive spelled as the raw C++ a NATIVE virtual declares it (phase 5: everywhere else
# an Int / Float / Bool / String slot is a Value, but an override's signature is the base's ABI).
_NATIVE_PRIMITIVE_CPP = {"Int": "int64_t", "Float": "double", "Bool": "bool", "String": "::std::string"}


def native_signature_param_list(self, params) -> str:
    """gen_param_list, with a non-nullable primitive parameter in its raw C++ spelling —
    for a method that overrides a native base's virtual."""
    parts = []
    for p in params:
        ann = p.type_annotation
        raw = _NATIVE_PRIMITIVE_CPP.get(getattr(ann, 'name', None)) if (ann is not None and not getattr(ann, 'nullable', False) and not getattr(ann, 'is_do', False)) else None
        if raw is None:
            parts.append(self.gen_param_list([p]))
        elif raw == "::std::string":
            parts.append(f"const {raw}& {p.name}")
        else:
            parts.append(f"{raw} {p.name}")
    return ", ".join(parts)


def _has_describe_method(self, decl: ClassDecl) -> bool:
    """Check if a class explicitly defines a describe method."""
    for member in decl.members:
        if isinstance(member, MethodDecl) and member.selector_parts == ["describe"]:
            return True
        if isinstance(member, VisibilityBlock):
            for m in member.members:
                if isinstance(m, MethodDecl) and m.selector_parts == ["describe"]:
                    return True
    return False

def _gen_default_describe(self, decl: ClassDecl, public_members: list):
    """Generate a default describe() method for YTObject subclasses.
    Reflects class name and all non-private properties."""
    props = []
    for member in public_members:
        if isinstance(member, PropertyDecl):
            props.append(member)
        elif isinstance(member, (WeakBlock, StrongBlock)):
            for m in member.members:
                if isinstance(m, PropertyDecl):
                    props.append(m)

    self.blank()
    self.emit("::std::string describe() const override {")
    self.indent()
    if not props:
        self.emit(f'return "{yeet_name(decl.name)}()";')
    else:
        self.emit("::std::ostringstream _yt_ss;")
        self.emit(f'_yt_ss << "{yeet_name(decl.name)}(";')
        for i, prop in enumerate(props):
            sep = ", " if i > 0 else ""
            self.emit(f'_yt_ss << "{sep}{prop.name}: " << {prop.name};')
        self.emit('_yt_ss << ")";')
        self.emit("return _yt_ss.str();")
    self.dedent()
    self.emit("}")

def gen_class_member(self, member: ASTNode, class_name: str):
    if isinstance(member, PropertyDecl):
        # Do (block) types cannot be stored as properties — they are ephemeral
        if getattr(member.type_annotation, 'is_do', False):
            line = getattr(member, 'line', 0) or 0
            raise CodeGenError(
                f"'{member.name}' is declared as a Do type, but Do blocks cannot be "
                f"stored as properties (line {line}).\n"
                f"  Do blocks are ephemeral — they only exist as method parameters."
            )
        cpp_type = self.map_type(member.type_annotation, prop_name=member.name)
        try:
            from .codegen_readonly import check_brace_literal_into_collection as _cbl
        except ImportError:
            from codegen_readonly import check_brace_literal_into_collection as _cbl
        _cbl(member.type_annotation, member.default_value, member.name, member)
        # a property default `T p = v;` crossed into the slot with no
        # type check, so an enum/Bool/object stored into an Int/Float/String slot only
        # failed later ("Value: expected Int, found Enum"). Refuse a confident mismatch
        # here (Int->Float widening still allowed; _assignable is True whenever unsure).
        # A typed-collection default (`Array#T p = @[...]`) is checked element-wise too.
        if member.default_value is not None and getattr(member.type_annotation, 'name', None):
            self._check_assign_types(member.name, member.type_annotation.name,
                                     member.default_value, member)
            _pe = getattr(member.type_annotation, 'element_type', '') or ''
            if _pe and isinstance(member.default_value, ArrayLiteral):
                for _el in member.default_value.elements:
                    self._check_element_assignable(_pe, _el,
                                                   f"{member.type_annotation.name}#{_pe}", _el)
        if getattr(member, 'is_object_class_const', False):
            # A const of an immutable class: one shared object, built on first
            # use (so its init runs after the runtime is up and in a defined
            # order, whatever the class order) and never torn down (so no
            # destructor runs during process exit). Read as `Owner::NAME()`.
            _prev_cm = self.current_method_is_class_method
            self.current_method_is_class_method = True       # no `this` in the initialiser
            try:
                default = self.gen_expr(member.default_value)
            finally:
                self.current_method_is_class_method = _prev_cm
            _acc = self._begin_member(None, "static ", f"const {cpp_type}&", member.name, "", "", "")
            self.indent()
            self.emit(f"static const {cpp_type}* const _yeet_const = new {cpp_type}({default});")
            self.emit("return *_yeet_const;")
            self.dedent()
            self.emit("}")
            self._end_member(_acc)
        elif getattr(member, 'is_class_const', False):
            # Class-level constant: a value-typed `const` with an initialiser.
            # Emitted as an inline static const so it has a single shared
            # definition across all instances, lives for the program duration,
            # and is read via `ClassName.NAME` (-> ClassName::NAME) or self.NAME.
            if isinstance(member.default_value, ArrayLiteral):
                # Store the constant as a concrete-element vector inferred from
                # the homogeneous literal, so element access (at:, forEach, map,
                # filter) yields typed values with no any-cast erasure.
                _PRIM_CPP = {"String": "::std::string", "Int": "int64_t",
                             "Float": "double", "Bool": "bool"}
                els = member.default_value.elements
                elem_types = {self._infer_type(e) for e in els} if els else set()
                line = getattr(member, 'line', 0) or 0
                if len(elem_types) != 1 or next(iter(elem_types)) not in _PRIM_CPP:
                    raise CodeGenError(
                        f"Class constant array '{member.name}' must be a non-empty "
                        f"literal of a single primitive element type "
                        f"(String, Int, Float or Bool) (line {line}).")
                yeet_elem = next(iter(elem_types))
                cpp_elem = _PRIM_CPP[yeet_elem]
                parts = ", ".join(
                    self.gen_expr_as_string(e) if cpp_elem == "::std::string"
                    else self.gen_expr(e)
                    for e in els
                )
                self.emit(f"static inline const ::std::vector<{cpp_elem}> "
                          f"{member.name} = {{{parts}}};")
            else:
                default = self.gen_expr(member.default_value)
                _ta = member.type_annotation
                if (getattr(_ta, 'name', None) in ("Set", "Map")
                        and not getattr(_ta, 'element_type', None)
                        and not getattr(_ta, 'type_params', None)):
                    # An untyped `const Set S = [Set initWithArray:@[…]];` — the
                    # initialiser builds a concretely-typed collection, which does
                    # not convert to the untyped carrier map_type names. The
                    # constant takes the initialiser's own type, as an untyped
                    # Array constant takes its literal's element type above.
                    self.emit(f"static inline const auto {member.name} = {default};")
                else:
                    self.emit(f"static inline const {cpp_type} {member.name} = {default};")
        elif (class_name, member.name) in getattr(self, '_raw_props', set()) and cpp_type == VALUE_CPP:
            # Tranche 2b: a raw scalar property. The default goes through the slot's
            # yeet_arg_* (unbox a Value, widen an Int into a Float); no default is the zero.
            _ct, _fn, _z = self._prop_raw_carrier(class_name, member.name)
            if member.default_value:
                self.emit(f"{_ct} {member.name} = ::Yeet::Core::{_fn}({self.gen_expr(member.default_value)});")
            else:
                self.emit(f"{_ct} {member.name} = {_z};")
            self._mark_value_site(member.type_annotation, "RAW")
        elif member.default_value:
            default = self.gen_expr(member.default_value)
            if cpp_type == VALUE_CPP and getattr(member.type_annotation, 'name', None) == "Float" \
                    and not getattr(member.type_annotation, 'nullable', False):
                default = f"::Yeet::Core::yeet_float_box({default})"     # a Float slot holds a Float (Value carrier)
            self.emit(f"{cpp_type} {member.name} = {default};")
        elif cpp_type == VALUE_CPP and value_zero_init(member.type_annotation) is not None:
            # A String / Int / Float / Bool is a Value (phases 3 and 5); a value-initialised
            # Value is null, and such a property not set by an init starts at its ZERO —
            # "" / 0 / 0.0 / false — as the std::string / int64_t did.
            self.emit(f'{cpp_type} {member.name}{{{value_zero_init(member.type_annotation)}}};')
        else:
            # Value-initialised: an Int/Float/Bool property not set by an init
            # starts at 0/false (it was indeterminate), a String empty, an
            # object reference null.
            self.emit(f"{cpp_type} {member.name}{{}};")
    elif isinstance(member, InitDecl):
        self.gen_init(member, class_name)
    elif isinstance(member, MethodDecl):
        self.gen_method(member, class_name)
    elif isinstance(member, ComputedPropertyDecl):
        self.gen_computed_property(member)
    elif isinstance(member, (WeakBlock, StrongBlock)):
        # The ownership for these properties is already resolved in _analyse_ownership.
        # We just emit their contents as regular members — the correct ptr type
        # (weak_ptr vs shared_ptr) is applied by map_type via the ownership table.
        for m in member.members:
            self.gen_class_member(m, class_name)

def _find_super_init_call(self, body):
    """
    Scan the top level of an init body for an explicit [super initXxx:arg ...]
    statement.  Returns (index, MessageSend) if found, else (None, None).

    We only look at the first ExprStatement that is a MessageSend whose receiver
    is SuperExpr and whose first selector part starts with "init".  A super method
    call anywhere else in the body is left alone (it will be emitted normally).
    """
    from .ast_nodes import ExprStatement, MessageSend, SuperExpr
    for i, stmt in enumerate(body):
        if not isinstance(stmt, ExprStatement):
            continue
        expr = stmt.expression
        if not isinstance(expr, MessageSend):
            continue
        if not isinstance(expr.receiver, SuperExpr):
            continue
        parts = [p.selector for p in expr.parts if p.selector]
        if parts and parts[0].startswith("init"):
            return i, expr
    return None, None

        
# ── moving a by-value String parameter instead of copying it ───────────────
#
# A String (or untyped) parameter is a `::Yeet::Core::Value` passed BY VALUE, and copying a
# Value that holds a heap String or a boxed object is an atomic count up, and later an atomic
# count down. A method that stores its parameter — `- (void) keep:(String)s { self.held = s; }`
# — made three such copies: caller -> trampoline, trampoline -> `_keep_impl`, parameter ->
# property. Only the first is needed. The other two are the parameter's LAST use, so they are
# emitted as moves (a Value's move is a 16-byte copy and a tag write; no count is touched):
#   * every forwarding call this file writes — trampoline -> impl, trampoline -> hop, an
#     init's factory -> constructor — passes `::std::move(p)`: nothing follows the call;
#   * in the body, `target = p;` becomes `target = ::std::move(p);` when that is the ONLY
#     mention of `p` anywhere in the method and it is not inside a loop or a closure
#     (_move_once_nodes). "Only mention" is checked over every string in the method's AST,
#     so an interpolation, a capture list or a shadowing declaration all disqualify.
# Scorecard strings.copy_256: 102 -> 55 instructions for the call that stores a String.
# Reference parameters (arrays, typed objects: `const T&`) are not touched.
# YEET_PARAM_MOVE=0 switches both off.
def _param_move_on() -> bool:
    return os.environ.get("YEET_PARAM_MOVE", "1") != "0"


def _by_value_value_params(params: str) -> set:
    """The names in a C++ parameter list that are declared exactly `::Yeet::Core::Value name`."""
    out = set()
    for part in (params or "").split(","):
        m = re.fullmatch(r"\s*::Yeet::Core::Value (\w+)\s*", part)
        if m:
            out.add(m.group(1))
    return out


def _forward_args(pnames, params: str) -> str:
    """The argument list of a forwarding call that is the caller's last use of its parameters."""
    if not _param_move_on():
        return ", ".join(pnames)
    by_value = _by_value_value_params(params)
    return ", ".join(f"::std::move({n})" if n in by_value else n for n in pnames)


def _move_once_nodes(decl, params: str) -> set:
    """ids of the IdentifierExpr nodes that are a by-value Value parameter's only mention in
    `decl` and stand alone as the right-hand side of an assignment outside any loop or closure."""
    import dataclasses as _dc
    if not _param_move_on():
        return set()
    names = _by_value_value_params(params) & {p.name for p in (decl.params or ()) if p.name}
    if not names:
        return set()
    mentions = {n: 0 for n in names}
    candidates = {}
    pats = {n: re.compile(r"(?<!\w)" + re.escape(n) + r"(?!\w)") for n in names}

    def note(text):
        for n, pat in pats.items():
            mentions[n] += len(pat.findall(text))

    def walk(node, repeated):
        if _dc.is_dataclass(node) and not isinstance(node, type):
            if isinstance(node, MethodParam):
                return
            inner = repeated or isinstance(node, (RepeatStatement, UntilStatement, ClosureExpr))
            if (isinstance(node, Assignment) and isinstance(node.value, IdentifierExpr)
                    and node.value.name in names and not repeated):
                candidates.setdefault(node.value.name, []).append(node.value)
            for f in _dc.fields(node):
                walk(getattr(node, f.name), inner)
        elif isinstance(node, (list, tuple)):
            for x in node:
                walk(x, repeated)
        elif isinstance(node, str):
            note(node)

    walk(decl, False)
    return {id(c[0]) for n, c in candidates.items() if mentions[n] == 1 and len(c) == 1}


def _gen_init_original(self, decl: InitDecl, class_name: str):
    # --value-report scope + labels for an init's parameters (as _gen_method_original).
    _vr_prev = getattr(self, '_vr_method', None)
    self._vr_method = f"{class_name} -{':'.join(decl.selector_parts) + (':' if decl.params else '')}"
    for _p in (decl.params or ()):
        if getattr(_p, 'type_annotation', None) is not None:
            setattr(_p.type_annotation, '_vr_label', f"param {_p.name}")
    params = self.gen_param_list(decl.params)
    factory_name = self.method_cpp_name(decl.selector_parts)
    is_exception = class_name in self._exception_classes
    # Untyped Array and Entry parameters make the constructor and its factory
    # templates, as they make a method one (imports step 3-8b; the placeholder
    # reached g++ before).
    params, tpl = self.template_params(params)
    tpl_line = f"template<{', '.join(tpl)}>" if tpl else None

    # Determine superclass for constructor chaining
    superclass = None
    if class_name in self.classes:
        superclass = self.classes[class_name].superclass

    # Look for an explicit [super initXxx:arg ...] call in the body.
    # If found we lift it into the C++ initializer list and drop it from the body
    # so it is not also emitted as a runtime statement (which would double-call).
    body = list(decl.body)
    super_init_idx, super_init_msg = self._find_super_init_call(body)

    _cname = yeet_name(class_name)
    if is_exception:
        parent = self._base_cpp(superclass) if superclass else "::Yeet::Core::Exception"
        _member = self._begin_member(tpl_line, "", "", _cname, params, "", f' : {parent}("")')
    elif super_init_msg is not None and superclass:
        # Explicit super init call found — build the C++ initializer list from it.
        # Map the Yeet superclass name to its C++ class name (handles UI ethereal classes).
        cpp_parent = self._base_cpp(superclass)
        selector_parts = [p.selector for p in super_init_msg.parts if p.selector]
        cpp_init_name = self.method_cpp_name(selector_parts)
        # Register params before gen_expr so param names aren't flagged as bare property accesses
        _tmp_param_types = {}
        _tmp_param_nullable = {}  # null_safety B-1: in lockstep with _var_types
        for _p in decl.params:
            if _p.name and _p.type_annotation:
                _tmp_param_types[_p.name] = self._var_types.get(_p.name)
                _tmp_param_nullable[_p.name] = (_p.name in self._var_nullable, self._var_nullable.get(_p.name),
                                                _p.name in self._value_opt_storage)
                self._var_types[_p.name] = _p.type_annotation.name
                self._bind_param_nullability(_p.name, _p.type_annotation)
        args = ", ".join(
            self.gen_expr(p.argument)
            for p in super_init_msg.parts
            if p.argument is not None
        )
        for _pn, _ot in _tmp_param_types.items():
            if _ot is None: self._var_types.pop(_pn, None)
            else: self._var_types[_pn] = _ot
        for _pn, (_had, _ov, _vo) in _tmp_param_nullable.items():
            if _had: self._var_nullable[_pn] = _ov
            else: self._var_nullable.pop(_pn, None)
            (self._value_opt_storage.add if _vo else self._value_opt_storage.discard)(_pn)
        _member = self._begin_member(tpl_line, "", "", _cname, params, "", f" : {cpp_parent}({args})")
        # Remove the super init call from the body — it must not also run at runtime.
        body.pop(super_init_idx)
    elif superclass and superclass in self.classes and not self._is_ytobject_subclass(self.classes[class_name]):
        # No explicit super init call — chain to parent's no-arg constructor (legacy behaviour).
        _member = self._begin_member(tpl_line, "", "", _cname, params, "", f" : {self._base_cpp(superclass)}()")
    else:
        _member = self._begin_member(tpl_line, "", "", _cname, params, "", "")

    self.indent()
    self.scope_stack.append(f"{class_name}::init")
    self.declared_vars[self.scope_stack[-1]] = set()
    self._current_method_body = decl.body            # the Subscription-handle check
    self._sub_locals = {}
    # Register param types so enforcement doesn't flag them as bare property
    # accesses. Snapshot/restore the whole _var_types so body locals are scoped
    # to this method and don't leak across a merged build.
    _saved_var_types = dict(self._var_types)
    _saved_var_nullable = dict(self._var_nullable)  # null_safety B-1: in lockstep
    _saved_narrowed = self._narrowed_nonnull         # null_safety B-2: reset per method
    self._narrowed_nonnull = set()
    # The method's parameters, for closure capture checks (they aren't in
    # declared_vars, which holds the body's locals).
    _saved_params = getattr(self, '_method_param_names', set())
    self._method_param_names = {p.name for p in decl.params if p.name}
    _saved_member_names = getattr(self, '_member_names', None)
    self._member_names = self._names_declared_in(decl)
    # Parameter name -> declared type name, for the value-param mutation diagnostic
    # (codegen_messages._check_value_param_mutation). Declared type, not _var_types,
    # so a body local can't drift it; scoped/restored with _method_param_names.
    _saved_param_types = getattr(self, '_method_param_types', {})
    self._method_param_types = {p.name: p.type_annotation.name
                                for p in decl.params if p.name and p.type_annotation}
    for param in decl.params:
        if param.name and param.type_annotation:
            self._var_types[param.name] = param.type_annotation.name
            self._bind_param_nullability(param.name, param.type_annotation)
    _prev_raw = self._begin_scalar_method(decl)          # tranche 1: raw scalar locals for this body (init params stay Values)
    self.emit_scalar_param_prologue()                    # ... but a Float parameter holds a Float (2c)
    _prev_move_once = getattr(self, '_move_once', set())
    self._move_once = _move_once_nodes(decl, params)     # a stored String parameter is moved
    for stmt in body:
        self.gen_statement(stmt)
    self._move_once = _prev_move_once
    if getattr(self, 'value_report', False):
        self._annotate_value_sites(decl)
    self._raw_locals = _prev_raw
    self._vr_method = _vr_prev
    self._var_types.clear()
    self._var_types.update(_saved_var_types)
    self._var_nullable.clear()
    self._var_nullable.update(_saved_var_nullable)
    self._narrowed_nonnull = _saved_narrowed
    self._method_param_names = _saved_params
    self._member_names = _saved_member_names
    self._method_param_types = _saved_param_types
    self._finish_subscription_check()                #
    self.scope_stack.pop()
    self.dedent()
    self.emit("}")
    self.blank()
    self._end_member(_member)
    if not is_exception:
        if tpl_line:
            self.emit(tpl_line)
        self.emit(f"static ::std::shared_ptr<{class_name}> {factory_name}({params}) {{")
        self.indent()
        args = _forward_args([p.name for p in decl.params], params)   # the factory's last use: moved
        self.emit(f"return ::std::make_shared<{class_name}>({args});")
        self.dedent()
        self.emit("}")
    self.blank()

        
def _gen_method_original(self, decl: MethodDecl, class_name: str):
    # --value-report scope label: `Class -sel:ector:` / `Class +sel`.
    _vr_prev = getattr(self, '_vr_method', None)
    self._vr_method = (f"{class_name} {'+' if getattr(decl, 'is_class_method', False) else '-'}"
                       f"{':'.join(decl.selector_parts) + (':' if decl.params else '')}")
    for _p in (decl.params or ()):
        if getattr(_p, 'type_annotation', None) is not None:
            setattr(_p.type_annotation, '_vr_label', f"param {_p.name}")
    if decl.return_type is not None:
        setattr(decl.return_type, '_vr_label', "return")
    ret = self.map_type(decl.return_type, is_return=True)
    params = self.gen_param_list(decl.params)
    name = self.method_cpp_name(decl.selector_parts)

    # Untyped Array and Entry parameters are template parameters, so the
    # method accepts any vector element type, or any Entry (C++17).
    params, array_params = self.template_params(params)
    tpl_line = f"template<{', '.join(array_params)}>" if array_params else None
    _deduced_ret = ret == "auto" or ret.startswith("auto ") or ret.startswith("auto&")

    # ── the instance method's C++ shape: virtual / override / const (computed FIRST, so the
    # trampoline below can carry it — the public method IS the virtual one; the impl is plain) ──
    prefix, suffix = "", ""
    _native_ret = None
    if not decl.is_class_method:
        # Check for protocol method overrides
        for proto_name in self.get_class_protocols(class_name):
            if proto_name in self.protocols:
                for pm in self.protocols[proto_name].methods:
                    if self.method_cpp_name(pm.selector_parts) == name:
                        suffix = " override"
        # Ethereal UI protocol overrides.
        # Each entry lists the virtual methods introduced at that level.
        # UIControl inherits render from UIElement; UIClickable/UIEditable are mixins.
        # We accumulate all methods reachable from any UI base in this class's hierarchy.
        _ui_proto_methods = {
            "UIElement":           {"render", "minWidth", "minHeight"},
            "UIControl":           {"render", "minWidth", "minHeight", "onHover", "onFocus", "onBlur"},
            "UIClickable":         {"onClick"},
            "UIEditable":          {"onChange"},
            # Window overlays: a Yeet `class X <Overlay>` may override any
            # of the Overlay virtuals — render (passive draw) plus the input/modality
            # hooks a capturing overlay needs. This is what makes the override dispatch,
            # exactly as `render` does for UIElement.
            "Overlay":             {"render", "capturesInput", "stacksOverActiveModal",
                                    "onClick", "onKey", "wantsDismiss", "onAttach", "onDetach"},
            "UIContainer":         {"addKid", "layout", "minWidth", "minHeight"},
            "HorizontalList":      {"layout", "minWidth", "minHeight"},
            "VerticalList":        {"layout", "minWidth", "minHeight"},
            # Timer protocols
            "TimerHandler":        {"onTick"},
            "WindowTimerHandler":  {"onTick", "onWindowClose"},
            # HTTP streaming protocols: native abstract
            # classes a Yeet class subclasses, whose virtuals it overrides. Listed
            # here (like TimerHandler) so each override dispatches AND keeps the
            # base's native C++ signature — a String parameter becomes
            # `const std::string&`, an Int becomes int64_t — instead of a Value
            # overload that leaves the subclass abstract ("invalid new-expression
            # of abstract class type"). onChunk/onDone are shared by both; the
            # name-set is per base, gated on the actual superclass.
            "StreamHandler":       {"onChunk", "onDone"},
            "StreamSink":          {"onStatus", "onHeader", "onChunk", "onDone"},
        }
        # Ethereal superclass chain (Yeet name -> its effective UI parent)
        _ui_super = {
            "UIControl":      "UIElement",
            "HorizontalList": "UIElement",
            "VerticalList":   "UIElement",
            "UIContainer":    "UIElement",
        }
        def _collect_ui_methods(start_proto):
            """Walk the ethereal UI hierarchy upward, collecting all virtual method names."""
            methods = set()
            cur = start_proto
            while cur:
                methods |= _ui_proto_methods.get(cur, set())
                cur = _ui_super.get(cur)
            return methods

        if class_name in self.classes:
            # Protocols explicitly declared on this class
            all_ui_methods = set()
            for proto_name in self.get_class_protocols(class_name):
                all_ui_methods |= _collect_ui_methods(proto_name)
            # Walk the Yeet superclass chain (for classes that exist in self.classes)
            sup = self.classes[class_name].superclass
            while sup:
                if sup in self.classes:
                    for proto_name in self.classes[sup].protocols:
                        all_ui_methods |= _collect_ui_methods(proto_name)
                    sup = self.classes[sup].superclass
                else:
                    # sup is an ethereal UI class itself (e.g. UIControl)
                    all_ui_methods |= _collect_ui_methods(sup)
                    break
            if name in all_ui_methods:
                suffix = " override"
        # Check for YTObject describe/toString/equals overrides
        if class_name in self.classes and self._is_ytobject_subclass(self.classes[class_name]):
            if name in ("describe", "toString"):
                suffix = " const override"
            elif name == "equals":
                suffix = " override"
        # Onevalue phase 3: a String is a Value, but a method that OVERRIDES a native base's
        # virtual (YTObject's describe, Invocation's run, a widget's title…) must keep the
        # base's C++ return type, `std::string` — that is an ABI every native shares. The
        # body's `return <String Value>` converts. The native's own manifest says which of
        # its selectors return String; a user superclass chain ending in a native is walked.
        # Phase 5 widens the rule to every primitive, parameters included: a method that
        # overrides a native virtual (a UI / Overlay / Timer hook from the table above, or a
        # selector the native base's manifest routes) keeps the base's int64_t / double /
        # bool / std::string signature; the Value body converts both ways.
        _native_ret = None
        if class_name in self.classes:
            _native_ret = _overrides_native_method(self, class_name, decl)
            if _native_ret is None and name in all_ui_methods:
                _native_ret = getattr(decl.return_type, 'name', None) or "void"
        if _native_ret is not None:
            _rn = getattr(decl.return_type, 'name', None)
            if ret == VALUE_CPP and _rn in _NATIVE_PRIMITIVE_CPP and not getattr(decl.return_type, 'nullable', False):
                ret = _NATIVE_PRIMITIVE_CPP[_rn]
            _raw_params = native_signature_param_list(self, decl.params)
            if _raw_params != params:
                params = _raw_params
                params, array_params = self.template_params(params)
        # An instance method a subclass overrides is virtual, so the override
        # runs through a base-typed variable, parameter or array, and from
        # [self method] inside an inherited method (issue 2.31).
        if (not array_params and not _deduced_ret and getattr(self, '_defer_owner', None)
                and self._method_is_overridden(class_name, decl, ret, params)):
            prefix = "virtual "
    # An enum is an immutable value: its instance methods are const member functions, so
    # they can be sent to an enum held by const reference — an Array#Coin element, a
    # parameter, a `const`.
    if not decl.is_class_method and class_name in self.enums and class_name not in self.classes:
        suffix = " const"
    # Tranche 2a: an eligible scalar return is the raw carrier (decided after the override
    # checks, which compare the Value form, and only where no override relation exists).
    _raw_ret = _raw_return_carrier(self, class_name, decl, name, ret, suffix, _native_ret)
    if _raw_ret is not None:
        ret = _raw_ret[0]

    # the home-lane trampoline on EVERY public instance method of a
    # homed class (codegen._is_homed_class: a user class whose bases are user classes) — a
    # superclass, protocols and overrides included: the public method is the virtual one and
    # carries `virtual`/`override`; the body moves to a plain `_<name>_impl`. Excluded shapes keep
    # the direct call: template (array) parameters, a deduced or reference return (a waited value
    # must be movable out of the home lane's frame), a `const` method (describe/toString: a weak
    # self cannot be taken from a const this), exception classes.
    _ser = self.classes.get(class_name)
    _tramp_shape = (
        not decl.is_class_method
        and _ser is not None
        and self._is_homed_class(class_name)
        and not array_params
        and "const" not in suffix
        and not _params_by_mutable_ref(params)
    )
    # ONE trampoline shape for every public
    # method of a home-laned class, void or not: on the home lane (or before it is bound) the impl
    # runs inline; from any other thread the call is queued to the home lane and WAITED for —
    # rt::yeet_run_on_home, which returns the impl's value or rethrows its exception, and which
    # keeps draining the caller's own lane while it waits (no deadlock on a cycle). A deduced
    # (`auto`) or reference return keeps today's direct call: a waited value must be movable out of
    # the home lane's frame.
    _serialized_tramp = _tramp_shape and (ret == "void" or (not _deduced_ret and "&" not in ret))
    # (H1 amendment / D19) an unhomed `data` native handed to this object as an argument is
    # adopted by the receiving lane — emitted on both paths, so a call from the pool homes the
    # argument (and, for a tree, its children) where the receiver lives (rt::yeet_adopt_data).
    _adopt_lines = []
    if _serialized_tramp:
        for _p in decl.params:
            _pt = getattr(getattr(_p, 'type_annotation', None), 'name', None)
            if _p.name and _pt and self._adoptable_type(_pt):
                _adopt_lines.append(f"::Yeet::Core::rt::yeet_adopt_data({_p.name});")
    if _serialized_tramp:
        impl_name = "_" + name + "_impl"
        pnames = [p.name for p in decl.params if p.name]
        _tramp = self._begin_member(None, prefix, ret, name, params, suffix, "")
        self.indent()
        if self._program_single_threaded():
            # a program with no bus, no Coordinator and no reactor has ONE thread
            # (the same proof H11 uses, codegen._homelane_checks_on): no object is ever homed, so
            # the lane check would always take its inline branch. The trampoline is the direct
            # call — byte-identical in behaviour and, once inlined, in cost to the pre-D17 method.
            _fwd = _forward_args(pnames, params)          # the trampoline's last use: moved
            if ret == "void":
                self.emit(f"{impl_name}({_fwd});")
            else:
                self.emit(f"return {impl_name}({_fwd});")
            self.dedent()
            self.emit("}")
            self.blank()
            self._end_member(_tramp)
            name = impl_name
            prefix, suffix = "", ""
            _serialized_tramp_body_done = True
        else:
            _serialized_tramp_body_done = False
    if _serialized_tramp and not _serialized_tramp_body_done:
        impl_name = "_" + name + "_impl"
        pnames = [p.name for p in decl.params if p.name]
        # The same fast path as Core's Serialized::marshal: inline on the home lane, and ALSO
        # while the home lane has no thread yet — a program whose generated main does not bind
        # lane 0 (no bus, no UI) would otherwise post every send into a mailbox nobody drains.
        # Found by the Relay demo: a Sockets+Timer program's serialized Hub never
        # ran one line. (The main-lane bind is now also emitted for any program that declares
        # a serialized class — codegen_expressions._uses_lanes — so this is the belt to it.)
        self.emit("if (_yeet_home_lane == nullptr || !_yeet_home_lane->has_thread() || _yeet_home_lane->is_current()) {")
        self.indent()
        for _al in _adopt_lines:
            self.emit(_al)
        _fwd = _forward_args(pnames, params)              # last use on either branch: moved
        if ret == "void":
            self.emit(f"{impl_name}({_fwd});")
            self.emit("return;")
        else:
            self.emit(f"return {impl_name}({_fwd});")
        self.dedent()
        self.emit("}")
        # the hop lives in its own cold, never-inlined member: the trampoline is then
        # a null check and a call, small enough for the compiler to inline at every send site.
        # With the lambda in the trampoline body, a hot same-lane send loop (20M `[p bump]`)
        # measured ~20 % slower than the pre-D17 direct call; split, it is at parity.
        hop_name = "_" + name + "_hop"
        self.emit(f"{'return ' if ret != 'void' else ''}{hop_name}({_fwd});")
        self.dedent()
        self.emit("}")
        self.blank()
        self._end_member(_tramp)
        _tramp = self._begin_member(None, "[[gnu::noinline]] [[gnu::cold]] ", ret, hop_name, params, "", "", inline=False)
        self.indent()
        # The trampoline's own locals carry the reserved `_yeet_` prefix: a user parameter
        # named `w` or `s` (a serialized Log's `say:(String)s`, say) would otherwise be
        # shadowed by the weak self / the locked self, and the locked self would be passed
        # where the parameter belongs.
        # D5 (Onevalue): a Value argument is CLONED into the hop, never shared — its count is
        # non-atomic and the home lane must own the block it releases. yeet_lane_copy is the
        # identity for everything else (a primitive, a homed object's pointer), so a
        # non-Value parameter rides exactly as before.
        _cap = ", ".join(["_yeet_weak_self"] + [f"{p} = ::Yeet::Core::yeet_lane_copy({p})" for p in pnames])
        _sel = ":".join(decl.selector_parts) + (":" if decl.params else "")
        self.emit("auto _yeet_weak_self = weak_from_this();")
        # `this` (identity only) rides along for the re-entry detector
        self.emit(f"{'return ' if ret != 'void' else ''}::Yeet::Core::rt::yeet_run_on_home(_yeet_home_lane, \"{_sel}\", "
                  f"\"{yeet_name(class_name)}\", static_cast<const void*>(this), [{_cap}]() {{")
        self.indent()
        # A receiver released before its queued send ran is a message sent to null (
        # after YeetCoin §3i): NullReferenceException — carried back and rethrown on
        # the caller, which is waiting (D18); never a silent drop. The weak self is the ROOT's
        # (enable_shared_from_this lives there, D17), so a subclass casts it back to itself.
        self.emit(f"auto _yeet_self = ::std::static_pointer_cast<{class_name}>(_yeet_weak_self.lock());")
        self.emit(f"if (!_yeet_self) throw ::Yeet::Core::NullReferenceException("
                  f"\"a queued send of {yeet_name(class_name)} {_sel} found its receiver released\");")
        for _al in _adopt_lines:
            self.emit(_al)
        if ret == "void":
            self.emit(f"_yeet_self->{impl_name}({', '.join(pnames)});")
        else:
            # the result crosses back to the caller's lane: a Value result is cloned (D5)
            self.emit(f"return ::Yeet::Core::yeet_lane_copy(_yeet_self->{impl_name}({', '.join(pnames)}));")
        self.dedent()
        self.emit("});")
        self.dedent()
        self.emit("}")
        self.blank()
        self._end_member(_tramp)
        name = impl_name   # the body below is emitted as the impl
        prefix, suffix = "", ""   # the impl is a plain method: not virtual, no override
    # the scope label keeps the Yeet method's name whether or not the body became an `_impl`:
    # frames, closure frame labels ("Game::wire closure") and diagnostics read it
    scope_name = self.method_cpp_name(decl.selector_parts)

    if decl.is_class_method:
        self.current_method_is_class_method = True
        if getattr(self, '_emitting_metaclass', False):
            # `virtual` is illegal with a template (array params) or a
            # deduced (`auto`) return type. Such + methods are emitted
            # non-virtual on the metaclass — still reachable via the
            # singleton and via [self ...], but not polymorphically
            # overridable. Both cases are rare.
            if array_params or _deduced_ret:
                _member = self._begin_member(tpl_line, "", ret, name, params, "", "")
            else:
                # + method on the metaclass — virtual so [self method] from a
                # + body and [Class method] both dispatch polymorphically.
                ov = " override" if self._ancestor_has_class_method(class_name, name) else ""
                _member = self._begin_member(tpl_line, "virtual ", ret, name, params, ov, "")
        else:
            _member = self._begin_member(tpl_line, "static ", ret, name, params, "", "")
    else:
        _member = self._begin_member(tpl_line, prefix, ret, name, params, suffix, "")

    self.indent()
    self.scope_stack.append(f"{class_name}::{scope_name}")
    self.declared_vars[self.scope_stack[-1]] = set()
    self._current_method_body = decl.body            # the Subscription-handle check
    self._sub_locals = {}
    old_return_type = self.current_return_type
    self.current_return_type = decl.return_type

    # Push a Yeet call stack frame — RAII, pops automatically on return/throw
    src_file = getattr(self, 'current_source_file', None) or getattr(self, 'yeet_source_file', '') or ''
    method_label = f"{yeet_name(class_name)}::{':'.join(decl.selector_parts)}"
    entry_line = decl.line if hasattr(decl, 'line') and decl.line else 0
    if self._traces_on():
        # a home-laned class's instance method frame names its receiver (identity only), so the
        # re-entry detector can tell "a served call landed on an object mid-method"
        _frame_obj = ", static_cast<const void*>(this)" if (self._is_serialized_type(class_name) and not decl.is_class_method) else ""
        self.emit(f'::Yeet::Core::_YeetFrameGuard _yeet_frame("{method_label}", "{self._display_source_path(src_file)}", {entry_line}{_frame_obj});')

    # Register which params are Do (block) types — assignment to these is an error
    _do_params = set()
    _do_element_types = {}
    for param in decl.params:
        if param.type_annotation and getattr(param.type_annotation, 'is_do', False):
            _do_params.add(param.name)
            elem = getattr(param.type_annotation, 'element_type', '')
            if elem:
                _do_element_types[param.name] = elem
    if _do_params:
        prev_do = getattr(self, '_do_params', set())
        prev_do_elems = getattr(self, '_do_element_types', {})
        self._do_params = _do_params
        self._do_element_types = _do_element_types
    else:
        prev_do = getattr(self, '_do_params', set())
        prev_do_elems = getattr(self, '_do_element_types', {})
        self._do_params = set()
        self._do_element_types = {}
    # Register param types so _infer_type resolves them inside the body.
    # Snapshot/restore the whole _var_types so body locals are scoped to this
    # method and don't leak across a merged build.
    _saved_var_types = dict(self._var_types)
    _saved_var_nullable = dict(self._var_nullable)  # null_safety B-1: in lockstep
    _saved_narrowed = self._narrowed_nonnull         # null_safety B-2: reset per method
    self._narrowed_nonnull = set()
    # The method's parameters, for closure capture checks (they aren't in
    # declared_vars, which holds the body's locals).
    _saved_params = getattr(self, '_method_param_names', set())
    self._method_param_names = {p.name for p in decl.params if p.name}
    _saved_member_names = getattr(self, '_member_names', None)
    self._member_names = self._names_declared_in(decl)
    # Parameter name -> declared type name, for the value-param mutation diagnostic
    # (codegen_messages._check_value_param_mutation). Declared type, not _var_types,
    # so a body local can't drift it; scoped/restored with _method_param_names.
    _saved_param_types = getattr(self, '_method_param_types', {})
    self._method_param_types = {p.name: p.type_annotation.name
                                for p in decl.params if p.name and p.type_annotation}
    for param in decl.params:
        if param.name and param.type_annotation:
            # Do params register as "Do" so dispatch can find them
            self._var_types[param.name] = param.type_annotation.name
            self._bind_param_nullability(param.name, param.type_annotation)
    # while this body is an `_impl`, a `[self sel]` in it (outside any
    # closure) calls the target's `_impl` directly — see codegen_messages / _self_send_impl_name
    _prev_impl_ctx = getattr(self, '_impl_ctx', None)
    self._impl_ctx = class_name if _serialized_tramp else None
    _prev_raw = self._begin_scalar_method(decl, params_ok=True)   # tranche 1: raw scalar locals and params
    _raw_block = self.emit_scalar_param_prologue()                # session 2c: params rebound raw / Float widened
    _prev_raw_return = getattr(self, '_raw_return', None)
    self._raw_return = _raw_ret[1] if _raw_ret is not None else None   # tranche 2a: `return e` → yeet_arg_*(e)
    _prev_std_string_return = getattr(self, '_std_string_return', False)
    self._std_string_return = (ret == "::std::string")   # native String override: materialise the Value
    _prev_move_once = getattr(self, '_move_once', set())
    self._move_once = _move_once_nodes(decl, params)     # a stored String parameter is moved
    for stmt in decl.body:
        self.gen_statement(stmt)
    self._move_once = _prev_move_once
    self._std_string_return = _prev_std_string_return
    if _raw_block:
        self.dedent()
        self.emit("}")
    self._impl_ctx = _prev_impl_ctx
    if getattr(self, 'value_report', False):
        # Tranche-1 escape analysis (scalar_escape): runs here, while _var_types still
        # holds this method's locals, so _infer_type sees what codegen saw.
        self._annotate_value_sites(decl)
    self._raw_return = _prev_raw_return
    self._raw_locals = _prev_raw
    self._var_types.clear()
    self._var_types.update(_saved_var_types)
    self._var_nullable.clear()
    self._var_nullable.update(_saved_var_nullable)
    self._narrowed_nonnull = _saved_narrowed
    self._method_param_names = _saved_params
    self._member_names = _saved_member_names
    self._method_param_types = _saved_param_types
    self.current_return_type = old_return_type
    self._finish_subscription_check()                #
    self.scope_stack.pop()
    self._do_params = prev_do          # restore outer scope's Do params
    self._do_element_types = prev_do_elems
    self.current_method_is_class_method = False
    self._vr_method = _vr_prev
    self.dedent()
    self.emit("}")
    self.blank()
    self._end_member(_member, deduced=_deduced_ret)


def _begin_member(self, tpl_line, prefix, ret, name, params, suffix, def_suffix, inline=True):
    """Open a method or constructor. Inline (enum methods, or outside a class
    body) it emits `prefix ret name(params) suffix {`. Inside a class body
    (self._defer_owner is set) it emits only the declaration there, then opens
    the out-of-line definition `inline ret Owner::name(params) {` whose lines
    _end_member moves to the class's deferred definitions. def_suffix is the
    constructor's initializer list, which only the definition carries."""
    owner = getattr(self, '_defer_owner', None)
    head = f"{ret} {name}" if ret else name
    if owner is None:
        if tpl_line:
            self.emit(tpl_line)
        self.emit(f"{prefix}{head}({params}){suffix}{def_suffix} {{")
        return None
    if tpl_line:
        self.emit(tpl_line)
    self.emit(f"{prefix}{head}({params}){suffix};")
    stream = self.outputs[self._active_stream]
    start = len(stream)
    if tpl_line:
        self.emit(tpl_line)
    const = " const" if re.search(r"\bconst\b", suffix or "") else ""
    if re.search(r"\bnoexcept\b", suffix or ""):
        const += " noexcept"                 # part of the type: the definition must repeat it
    qual = f"{ret} {owner}::{name}" if ret else f"{owner}::{name}"
    # a `[[gnu::noinline]]` member's definition must not say `inline` (g++ -Wattributes)
    self.emit(f"{'inline ' if inline else ''}{qual}({params}){const}{def_suffix} {{")
    return {"stream": self._active_stream, "start": start, "name": name}


def _end_member(self, member, deduced=False):
    """Move a deferred definition's lines (from _begin_member) out of the class
    body into self._class_defs."""
    if not member:
        return
    stream = self.outputs[member["stream"]]
    lines = stream[member["start"]:]
    del stream[member["start"]:]
    pad = None
    for ln in lines:
        if ln.strip():
            pad = len(ln) - len(ln.lstrip(" "))
            break
    pad = pad or 0
    lines = [ln[pad:] if ln[:pad].strip() == "" else ln for ln in lines]
    self._class_defs.append({"auto": deduced, "lines": lines, "name": member.get("name")})


def flush_deferred_definitions(self):
    """Emit every class's out-of-line method and constructor definitions,
    after all classes and metaclasses are complete. Definitions with a deduced
    (`auto`) return type go first, so their type is known wherever they are
    called; among themselves, one that calls another comes after it. Each run
    of one class's definitions is preceded by its source-file marker, for
    compile-error attribution."""
    pending = getattr(self, '_pending_definitions', None) or []
    self._pending_definitions = []
    if not pending:
        return
    autos = [(g, d) for g in pending for d in g["defs"] if d["auto"]]
    others = [(g, d) for g in pending for d in g["defs"] if not d["auto"]]

    # Order the deduced-return definitions callee-first (a body that calls
    # `name(` depends on that definition). A cycle keeps source order.
    text = {id(d): "\n".join(d["lines"]) for _g, d in autos}
    order, state = [], {}

    def visit(item):
        key = id(item[1])
        if state.get(key) == 2:
            return
        if state.get(key) == 1:
            return                      # a cycle: leave it in source order
        state[key] = 1
        body = text[key]
        first = body.find("{")
        for other in autos:
            if other[1] is item[1] or not other[1].get("name"):
                continue
            if re.search(r"\b" + re.escape(other[1]["name"]) + r"\(", body[first + 1:]):
                visit(other)
        state[key] = 2
        order.append(item)

    for item in autos:
        visit(item)

    last = None
    for g, d in order + others:
        if g is not last:
            self._enter_namespace(g["ns"])
            if g["file"]:
                self.emit_raw(f"// yeetfile:{self._display_source_path(g['file'])}")
            last = g
        for ln in d["lines"]:
            self.emit_raw(ln)
    self._leave_namespace()
    self.blank()


_RAW_RETURN_CARRIERS = {"Int": ("int64_t", "yeet_arg_int"), "Float": ("double", "yeet_arg_float"), "Bool": ("bool", "yeet_arg_bool")}


def _selector_shared_in_hierarchy(self, class_name, cpp_name, is_class_method) -> bool:
    """True when an ancestor or a descendant user class declares a method with this
    C++ name and kind, or any protocol in the program declares the selector. Those are
    the shapes where two C++ signatures for one selector would meet at a virtual call;
    a raw return (tranche 2a) is only taken where none of them can."""
    cache = getattr(self, '_shared_sel_cache', None)
    if cache is None:
        cache = self._shared_sel_cache = {}
    key = (class_name, cpp_name, bool(is_class_method))
    if key in cache:
        return cache[key]
    def declares(decl):
        it = self._iter_class_methods(decl) if is_class_method else _iter_instance_methods(decl)
        return any(self.method_cpp_name(m.selector_parts) == cpp_name for m in it)
    shared = False
    for pdecl in self.protocols.values():
        if any(self.method_cpp_name(pm.selector_parts) == cpp_name for pm in getattr(pdecl, 'methods', ()) or ()):
            shared = True
            break
    if not shared:
        cur = self.classes[class_name].superclass if class_name in self.classes else None
        while cur and cur in self.classes:
            if declares(self.classes[cur]):
                shared = True
                break
            cur = self.classes[cur].superclass
    if not shared:
        for sub_name, sub in self.classes.items():
            if sub_name == class_name:
                continue
            anc, seen = sub.superclass, set()
            while anc and anc in self.classes and anc not in seen:
                seen.add(anc)
                if anc == class_name:
                    if declares(sub):
                        shared = True
                    break
                anc = self.classes[anc].superclass
            if shared:
                break
    cache[key] = shared
    return shared


def _raw_return_carrier(self, class_name, decl, cpp_name, ret, suffix, native_ret):
    """: the raw C++ return type for an eligible method, or None.
    Eligible: a declared non-nullable Int / Float / Bool return on a user class's
    ordinary method — not an override of a native or UI virtual, not describe /
    toString / equals, not a selector any protocol or related class declares (see
    _selector_shared_in_hierarchy). The signature's parameters are untouched; only
    the return changes, and every caller already took the result by value."""
    if not getattr(self, 'raw_scalars', True) or class_name not in self.classes:
        return None
    rt = decl.return_type
    if rt is None or getattr(rt, 'nullable', False) or getattr(rt, 'name', None) not in _RAW_RETURN_CARRIERS:
        return None
    if ret != VALUE_CPP or native_ret is not None or "override" in (suffix or ""):
        return None
    if cpp_name in ("describe", "toString", "equals", "hashValue"):
        return None
    if _selector_shared_in_hierarchy(self, class_name, cpp_name, decl.is_class_method):
        return None
    return _RAW_RETURN_CARRIERS[rt.name]


def _self_sends_in(node):
    """Every MessageSend to `self` anywhere under `node` (a nested closure's `self`
    sends are included — they still run during the enclosing init's execution)."""
    stack = [node]
    while stack:
        n = stack.pop()
        if isinstance(n, MessageSend) and isinstance(n.receiver, SelfExpr):
            yield n
        if isinstance(n, (list, tuple)):
            stack.extend(n)
        elif hasattr(n, "__dataclass_fields__"):
            for f in n.__dataclass_fields__:
                v = getattr(n, f, None)
                if isinstance(v, (list, tuple)) or hasattr(v, "__dataclass_fields__"):
                    stack.append(v)


def _instance_methods_in_hierarchy(self, class_name):
    """{cpp_name: (owner_decl, MethodDecl)} for every instance method of class_name
    and its ancestors, nearest class winning — for resolving a `[self sel]` in an init."""
    chain = []
    cur = class_name
    while cur and cur in self.classes:
        chain.append(self.classes[cur])
        cur = self.classes[cur].superclass
    out = {}
    for cls in reversed(chain):          # base first, so a derived method overwrites it
        for m in _iter_instance_methods(cls):
            out[self.method_cpp_name(m.selector_parts)] = (cls, m)
    return out


def check_init_self_sends(self, program):
    """: a `[self m]` inside an
    initialiser runs THIS class's m, not a subclass override — C++ constructs the base
    first and dispatches to the current class during construction, so a subclass's
    override does not run yet. Obj-C/Swift/Java developers expect it to. Warn only when a
    subclass actually overrides the sent method (the case where the difference bites),
    so ordinary init helper calls stay quiet."""
    from .ast_nodes import ClassDecl
    for decl in program.declarations:
        if not isinstance(decl, ClassDecl):
            continue
        inits = _inits(decl)
        if not inits:
            continue
        methods = _instance_methods_in_hierarchy(self, decl.name)
        for init in inits:
            for send in _self_sends_in(init.body):
                sel = [p.selector for p in send.parts if p.selector]
                if not sel:
                    continue
                hit = methods.get(self.method_cpp_name(sel))
                if not hit:
                    continue
                owner, m = hit
                ret = self.map_type(m.return_type, is_return=True)
                params, _tp = self.template_params(self.gen_param_list(m.params))
                if _tp or not self._method_is_overridden(owner.name, m, ret, params):
                    continue
                has_args = any(p.argument is not None for p in send.parts)
                disp = (":".join(sel) + ":") if has_args else sel[0]
                _cn = decl.name.split("::")[-1]
                _on = owner.name.split("::")[-1]
                self._warn(
                    getattr(send, "line", None) or getattr(init, "line", None),
                    f"[self {disp}] in an initialiser of {_cn} runs {_on}'s "
                    f"'{disp}', not a subclass override — during construction C++ dispatches to "
                    f"the class being constructed, not the final subclass.",
                    hint="call the overridable method after construction instead of from the "
                         "initialiser, if you need the subclass's version to run.")


def _method_is_overridden(self, class_name, decl, ret, params):
    """True when a subclass (direct or further down) declares an instance
    method with the same C++ name, return type and parameter list, so making
    this one virtual turns the subclass's into an override. A subclass whose
    method differs in signature keeps the old (hiding) behaviour."""
    name = self.method_cpp_name(decl.selector_parts)
    cache = getattr(self, '_override_cache', None)
    if cache is None:
        cache = self._override_cache = {}
    key = (class_name, name, ret, params)
    if key in cache:
        return cache[key]
    found = False
    for sub_name, sub in self.classes.items():
        if sub_name == class_name:
            continue
        cur = sub.superclass
        is_desc = False
        while cur and cur in self.classes:
            if cur == class_name:
                is_desc = True
                break
            cur = self.classes[cur].superclass
        if not is_desc:
            continue
        for m in _iter_instance_methods(sub):
            if self.method_cpp_name(m.selector_parts) != name:
                continue
            m_ret = self.map_type(m.return_type, is_return=True)
            m_params, _tp = self.template_params(self.gen_param_list(m.params))
            if m_ret == ret and m_params == params and not _tp:
                found = True
                break
        if found:
            break
    cache[key] = found
    return found


_MUTABLE_REF_PARAM = re.compile(r'^(?!const\b)[^,]*&\s+\w+$')


def _params_by_mutable_ref(params: str) -> bool:
    """ True when a parameter is a non-const reference — a manifest type mapped by
    reference (`EventLoop& loop`, a non-copyable native). The hop captures its arguments by
    value into the queued lambda, which such a parameter cannot be; the method keeps the direct
    call, as a deduced/reference return does. (Found by EventLoop's own suite: a YeetTest helper
    `pump:(EventLoop)loop ms:` — every class is homed now, so the shape rules meet every method.)"""
    parts, depth, cur = [], 0, ""
    for ch in params:                      # split at top-level commas only (template arguments)
        if ch == "<":
            depth += 1
        elif ch == ">":
            depth -= 1
        if ch == "," and depth == 0:
            parts.append(cur)
            cur = ""
        else:
            cur += ch
    parts.append(cur)
    return any(_MUTABLE_REF_PARAM.match(part.strip()) for part in parts if part.strip())


def _self_send_impl_name(self, class_name, cpp_name):
    """ The `_<name>_impl` a `[self <sel>]` INSIDE an `_impl` body of
    `class_name` may call directly, or None when the send must stay on the public trampoline.

    Inside an `_impl` the receiver is already on its home lane (or unhomed), and `self` lives on
    the same lane, so the trampoline's lane check would always take the inline branch: the hop
    is provably elided. The direct call is taken only when the target
      * is an instance method of this class or an inherited one, with the trampoline shape
        (no template parameters, no deduced or reference return, not a const describe/toString),
      * is NOT overridden by any subclass of `class_name` in the program — an overridden method
        keeps the virtual trampoline so a subclass's body still wins (issue 2.31),
    and never from inside a closure (codegen._in_closure): a closure body may run on another
    lane later, where the trampoline's hop is the point. Measured: fib(30) by self-recursion
    went from ~12 ms to ~17 ms with the trampoline on the self-send; this brings it back."""
    cache = getattr(self, '_self_impl_cache', None)
    if cache is None:
        cache = self._self_impl_cache = {}
    key = (class_name, cpp_name)
    if key in cache:
        return cache[key]
    result = None
    if class_name in self.classes and self._is_homed_class(class_name):
        cur, m = class_name, None
        while cur and cur in self.classes and m is None:
            for mm in _iter_instance_methods(self.classes[cur]):
                if self.method_cpp_name(mm.selector_parts) == cpp_name:
                    m = mm
                    break
            if m is None:
                cur = self.classes[cur].superclass
        if m is not None:
            ret = self.map_type(m.return_type, is_return=True)
            params, array_params = self.template_params(self.gen_param_list(m.params))
            deduced = ret == "auto" or ret.startswith("auto ") or ret.startswith("auto&")
            const_m = (cpp_name in ("describe", "toString")
                       and self._is_ytobject_subclass(self.classes[cur]))
            if (not array_params and not deduced and "&" not in ret and not const_m
                    and not _params_by_mutable_ref(params)
                    and not self._method_is_overridden(class_name, m, ret, params)):
                result = "_" + cpp_name + "_impl"
    cache[key] = result
    return result


def _iter_instance_methods(decl):
    for member in decl.members:
        if isinstance(member, VisibilityBlock):
            for sub in member.members:
                if isinstance(sub, MethodDecl) and not sub.is_class_method:
                    yield sub
        elif isinstance(member, MethodDecl) and not member.is_class_method:
            yield member

        
def _gen_computed_property_original(self, decl: ComputedPropertyDecl):
    cpp_type = self.map_type(decl.type_annotation)
    # a computed getter that reaches itself (`get { return self.c; }`,
    # or any mutual cycle) recursed in C++ with NO frame guard — an uncatchable SIGSEGV even
    # in a debug/crash-trace build, where every method IS guarded. Emit the same guard here
    # (gated on _traces_on(), so release carries no getter overhead) so runaway getter
    # recursion throws a catchable StackOverflowException like everything else.
    src_file = getattr(self, 'current_source_file', None) or getattr(self, 'yeet_source_file', '') or ''
    entry_line = decl.line if hasattr(decl, 'line') and decl.line else 0
    self.emit(f"{cpp_type} get_{decl.name}() const {{")
    self.indent()
    if self._traces_on():
        self.emit(f'::Yeet::Core::_YeetFrameGuard _yeet_frame("get {decl.name}", "{self._display_source_path(src_file)}", {entry_line});')
    for stmt in decl.getter:
        self.gen_statement(stmt)
    self.dedent()
    self.emit("}")
    if decl.setter:
        self.emit(f"void set_{decl.name}({cpp_type} {decl.setter_param}) {{")
        self.indent()
        if self._traces_on():
            self.emit(f'::Yeet::Core::_YeetFrameGuard _yeet_frame("set {decl.name}", "{self._display_source_path(src_file)}", {entry_line});')
        for stmt in decl.setter:
            self.gen_statement(stmt)
        self.dedent()
        self.emit("}")

def get_class_protocols(self, class_name: str) -> List[str]:
    if class_name in self.classes:
        return self.classes[class_name].protocols
    return []

# Container types: the built-in list types and anything that inherits from
# them (directly or transitively) or declares <UIContainer>.
#
# THE SET ITSELF LIVES ON THE CLASS, in codegen.py as
# CppCodeGen._BUILTIN_CONTAINER_TYPES. It is deliberately NOT duplicated here.
# A module-level copy used to sit at this line and was never read by anything:
# the function below resolves `self._BUILTIN_CONTAINER_TYPES`, which is the
# class attribute, so editing the copy here registered a new container type
# that then silently failed to route. Add new container types in codegen.py.

def _is_container_type(self, type_name: str) -> bool:
    """
    Return True if type_name is, or inherits from, a UI container type.

    Walks the full Yeet superclass chain so that user-defined subclasses
    of HorizontalList / VerticalList (or classes that declare <UIContainer>)
    are also recognised as containers.
    """
    if not type_name:
        return False
    visited = set()
    cur = type_name
    while cur and cur not in visited:
        visited.add(cur)
        # Direct hit on a known container name
        if cur in self._BUILTIN_CONTAINER_TYPES:
            return True
        # Check protocols declared on this class
        if cur in self.classes:
            decl = self.classes[cur]
            for proto in decl.protocols:
                if proto in self._BUILTIN_CONTAINER_TYPES:
                    return True
            cur = decl.superclass  # walk up
        else:
            break
    return False

# ------------------------------------------------------------------
# Helpers
# ------------------------------------------------------------------

def gen_param_list(self, params: List[MethodParam]) -> str:
    parts = []
    for p in params:
        ann = p.type_annotation
        # Core's Entry is a class template, Entry<K, V> (a Map's key and value
        # types), so an Entry parameter is a template parameter, as an untyped
        # Array's is (imports step 3-8b): a placeholder that template_params
        # turns into `const ::Yeet::Core::Entry<_YK_e, _YV_e>&`.
        if (ann is not None and ann.name == "Entry" and not ann.nullable
                and not getattr(ann, 'is_do', False) and not self._declares("Entry")):
            parts.append(f"__YeetEntryT__{p.name}& {p.name}")
            continue
        cpp_type = self.map_type(p.type_annotation)
        # 'auto' is not valid as a C++17 function parameter type.
        # Array/Map/Set params use a template parameter so callers can pass
        # either ::std::vector<::std::any> (class properties) or
        # ::std::vector<ConcreteType> (local typed arrays) without a cast.
        if cpp_type == "auto":
            name = p.type_annotation.name if p.type_annotation else "Array"
            # Use a placeholder that gen_method will wrap in a template
            if name == "Map":
                parts.append(f"const ::Yeet::Core::YeetMap<::std::string, ::Yeet::Core::Value>& {p.name}")
            elif name == "Set":
                parts.append(f"const ::Yeet::Core::YeetSet<::Yeet::Core::Value>& {p.name}")
            else:  # Array — template so it accepts any vector element type
                parts.append(f"__YeetArrayT__{p.name}& {p.name}")
        elif cpp_type == "::std::string":
            parts.append(f"const {cpp_type}& {p.name}")
        elif cpp_type.startswith("::std::shared_ptr") or cpp_type.startswith("::std::vector") or cpp_type.startswith("::Yeet::Core::YeetMap") or cpp_type.startswith("::Yeet::Core::YeetSet"):
            parts.append(f"const {cpp_type}& {p.name}")
        else:
            parts.append(f"{cpp_type} {p.name}")
    return ", ".join(parts)

_TEMPLATE_PARAM = re.compile(r'__Yeet(Array|Entry)T__(\w+)&')


def template_params(self, params: str):
    """(params, template parameters) for a parameter list from gen_param_list:
    an untyped Array parameter takes any element type (`const
    ::std::vector<_YT_xs>&`) and an Entry parameter any key and value types
    (`const ::Yeet::Core::Entry<_YK_e, _YV_e>&`; imports step 3-8b), so the
    function is a template. Its emitter writes `template<…>` when the list isn't
    empty; a protocol method can't be a template (template_param_names)."""
    names = []

    def one(m):
        kind, p = m.group(1), m.group(2)
        if kind == "Array":
            names.append(f"typename _YT_{p}")
            return f"const ::std::vector<_YT_{p}>&"
        names.extend((f"typename _YK_{p}", f"typename _YV_{p}"))
        return f"const ::Yeet::Core::Entry<_YK_{p}, _YV_{p}>&"
    return _TEMPLATE_PARAM.sub(one, params), names


def template_param_names(params: str):
    """[(kind, name)] of the parameters template_params makes templates."""
    return _TEMPLATE_PARAM.findall(params)

def method_cpp_name(self, selector_parts: List[str]) -> str:
    # A one-part selector that is a C++ keyword or macro (`delete`, `new`,
    # `default`, `short`, ...) can't be a method name: prefix it with _yeet_.
    try:
        from .cpp_names import RESERVED as _CPP_RESERVED
    except ImportError:
        from cpp_names import RESERVED as _CPP_RESERVED
    if len(selector_parts) == 1:
        name = selector_parts[0]
        return f"_yeet_{name}" if name in _CPP_RESERVED else name
    return '_'.join(selector_parts)

# ------------------------------------------------------------------
# Statements
# ------------------------------------------------------------------


def _owned_object_props(self, decl):
    """[(property name, 'one' | 'array' | 'map')] — the properties through which `decl`
    OWNS objects of the program's classes or protocols: a strong object-typed property, a
    typed Array of them, a Map with them as values. Weak back-references (a `weak { }`
    block, or an edge the ownership pass weakened), class constants, exception-typed
    properties (held by value) and enums are not owners."""
    out = []

    def is_object(t):
        return bool(t) and (t in self.classes or t in self.protocols) and t not in self._exception_classes

    def walk(members, weak):
        for m in members:
            kind = m.__class__.__name__
            if kind == 'WeakBlock':
                walk(m.members, True)
            elif kind in ('StrongBlock', 'VisibilityBlock'):
                walk(m.members, weak)
            elif kind == 'PropertyDecl' and not weak and not getattr(m, 'is_class_const', False):
                ta = getattr(m, 'type_annotation', None)
                if ta is None or getattr(ta, 'is_do', False):
                    continue
                if getattr(self, '_ownership', None) and self._prop_ownership(decl.name, m.name) == "weak":
                    continue
                tname = (ta.name or '').rstrip('?')
                elem = (getattr(ta, 'element_type', '') or '').rstrip('?')
                if tname == "Array" and is_object(elem):
                    out.append((m.name, 'array'))
                elif tname == "Map" and is_object(elem):
                    out.append((m.name, 'map'))
                elif is_object(tname):
                    out.append((m.name, 'one'))
    walk(decl.members, False)
    return out


def _emit_release_children(self, decl):
    """,  — the destructor of a class that owns objects hands
    each owned pointer to ::Yeet::Core::yeet_release (yeet_core.h), which bounds the depth
    of a teardown: the implicit destructor released `next` in place, and its destructor
    released ITS `next`, so freeing a long chain overflowed the stack. A class that owns no
    object keeps its implicit destructor."""
    owned = _owned_object_props(self, decl)
    if not owned:
        return
    self.emit("// bounded-depth teardown: owned objects are released through yeet_release")
    self.emit(f"~{yeet_name(decl.name)}() noexcept {{")
    self.indent()
    for name, shape in owned:
        if shape == 'one':
            self.emit(f"::Yeet::Core::yeet_release(this->{name});")
        elif shape == 'array':
            self.emit(f"for (auto& _e : this->{name}) {{ ::Yeet::Core::yeet_release(_e); }}")
        else:
            # Map#Object: the P2-9 one-table layout stores values in `_order` (a vector of
            # (key,value) pairs); a tombstoned slot's value is moved-out (null), so releasing
            # every slot is safe.
            self.emit(f"for (auto& _kv : this->{name}._order) {{ ::Yeet::Core::yeet_release(_kv.second); }}")
    self.dedent()
    self.emit("}")


def _emit_adopt_children(self, decl):
    """ the per-class graph walk: when an UNHOMED object is handed across
    a lane, the receiving lane adopts it (rt::yeet_adopt_data) and then everything reachable from
    it that is still unhomed — its object-typed properties, the elements of its typed collections,
    recursively — so the graph changes home together. Virtual, so a call through a base-typed
    reference walks the dynamic type's fields; a subclass walks its base's first. Bounded by
    "already homed": an object with a home is left alone, and so is what hangs off it."""
    root = self._homed_root(decl.name)
    is_root = root == decl.name
    lines = []
    for m in decl.members:
        if m.__class__.__name__ != 'PropertyDecl' or getattr(m, 'is_class_const', False):
            continue
        ta = getattr(m, 'type_annotation', None)
        if ta is None:
            continue
        # a weak back-reference (the ownership pass's auto-weakened parent pointer, or a `weak`
        # block) is not walked: it points UP the graph, at an owner that is being adopted itself
        if getattr(self, '_ownership', None) and self._prop_ownership(decl.name, m.name) == "weak":
            continue
        tname = (ta.name or '').rstrip('?')
        elem = (getattr(ta, 'element_type', '') or '').rstrip('?')
        def adopt_expr(var, t):
            if self._is_homed_class(t):
                # the descent goes through rt::yeet_adopt_descend, which bounds its depth
                #
                return (f"if ({var} && {var}->_yeet_home_lane == nullptr) {{ {var}->_yeet_home_lane = home; "
                        f"::Yeet::Core::rt::yeet_adopt_descend({var}.get(), home); }}")
            if self._is_data_native(t):
                return f"::Yeet::Core::rt::yeet_adopt_to({var}, home);"
            return None
        if tname in ("Array", "Set") and elem:
            e = adopt_expr("_e", elem)
            if e:
                # Array iterates its vector directly; a Set's elements live in `_order` now
                # (perf #1: one-table YeetSet, as YeetMap — the old `_data`
                # second table is gone). adopt_expr guards null, so a tombstoned slot is skipped.
                it = f"this->{m.name}" if tname == "Array" else f"this->{m.name}._order"
                lines.append(f"for (auto& _e : {it}) {{ {e} }}")
        elif tname == "Map" and elem:
            e = adopt_expr("_kv.second", elem)
            if e:
                # Map values live in `_order` now (P2-9 one-table); adopt_expr guards null,
                # so tombstoned slots are skipped.
                lines.append(f"for (auto& _kv : this->{m.name}._order) {{ {e} }}")
        else:
            e = adopt_expr(f"this->{m.name}", tname)
            if e:
                lines.append(e)
    if not lines and is_root:
        # nothing to walk here; still declare it so subclasses can override and rt::yeet_adopt_data finds it
        self.emit("virtual void yeet_adopt_children(::Yeet::Core::rt::Lane* home) noexcept { (void)home; }")
        return
    if not lines:
        return                                   # the base's walk covers this subclass
    # declared in the class, DEFINED out of line after every class (the walk reaches into
    # property types that may be declared later in the file: "incomplete type" otherwise)
    self.emit("// (Homelane D19) adopt the unhomed graph hanging off this object onto `home` (rt::yeet_adopt_data calls it)")
    _m = self._begin_member(None, "virtual " if is_root else "", "void", "yeet_adopt_children",
                            "::Yeet::Core::rt::Lane* home", " noexcept" if is_root else " noexcept override", "")
    self.indent()
    if not is_root:
        base_cpp = self._base_cpp(decl.superclass) if hasattr(self, '_base_cpp') else decl.superclass
        self.emit(f"{base_cpp}::yeet_adopt_children(home);")
    for l in lines:
        self.emit(l)
    self.dedent()
    self.emit("}")
    self.blank()
    self._end_member(_m)

