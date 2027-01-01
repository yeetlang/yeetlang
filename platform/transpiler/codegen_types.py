"""
Yeet Type Mapping Module
Handles conversion from Yeet type annotations to C++ type declarations.
"""

# Resolve ast_nodes whether this module is imported as part of the `transpiler`
# package (relative) or as a top-level module with the transpiler dir on the path.
try:
    from .ast_nodes import *
except ImportError:
    from ast_nodes import *

# Registry types whose C++ spelling codegen gives itself (no manifest
# types.cpp): held by ::std::shared_ptr, or values. map_type writes them with
# their module's namespace (CppCodeGen._cpp_name; imports D13, step 3-6b).
_SHARED_TYPES = frozenset({
    "FileStream", "ConsoleStream", "BufferStream", "NullStream", "NetworkStream",
    "StreamHandler", "TimerHandler", "WindowTimerHandler", "Window", "EventHandler",
    "RenderContext", "HorizontalList", "VerticalList", "GridContainer", "Expander",
    "TabView", "ScrollView", "ZStack", "Label", "Image", "RadioGroup", "NumberInput",
    "MenuItem", "MultiLineTextInput", "Badge", "Dropdown", "Spacer", "Divider",
    "Button", "ProgressBar", "Slider", "Checkbox", "Toggle", "SelectList",
    "TextInput", "Splitter",
})
_VALUE_TYPES = frozenset({
    "TypeRef", "UIEvent", "Style", "ComponentStyle", "ThemeRegistry",
    "ContextMenu", "MenuBar", "Menu",
    # A module's enums (UIEventType, BrokerOverflow, LogLevel, …) are NOT listed
    # here: the stub's `enums` key puts them in manifest.enums, the bandolier
    # registers each as a `form: "enum"` type, and _is_enum_type / receiver_form
    # read that.
})

# Core's Entry<K, V> is a class template, so it has no complete C++ spelling
# here (an Entry parameter becomes a template parameter: codegen_classes'
# `__YeetEntryT__` placeholder). It is always an object, never a pointer.
_TEMPLATE_VALUE_TYPES = frozenset({"Entry"})


class TypeMappingModule:
    def map_type(self, codegen, type_ann: TypeAnnotation, is_return=False, prop_name: str = None) -> str:
        """Convert a Yeet TypeAnnotation to the corresponding C++ type string."""
        if type_ann is None:
            return "void"
            
        # ── Do (block) types ────────────────────────────────────────────────
        # (Do)           → ::std::function<void()>
        # (Animal Do)    → ::std::function<void(::std::shared_ptr<Animal>)>
        if getattr(type_ann, 'is_do', False):
            elem = getattr(type_ann, 'element_type', '')
            if not elem:
                return "::std::function<void()>"
            # Map the element type to its C++ equivalent
            elem_cpp = self.map_type(
                codegen, type(type_ann)(name=elem, nullable=False), is_return=False)
            return f"::std::function<void({elem_cpp})>"
            
        name = type_ann.name
        
        # Core type mapping table
        type_map = {
            "void": "void",
            "Int": "int64_t",
            "Float": "double",
            "String": "::std::string",
            "Bool": "bool",
            # StringBuilder, MutableString, Bytes, MatchResult, Match, DataTree,
            # Args, File, Date, Duration, HTTPResponse, DB, Socket, … resolve via
            # their manifests' types.cpp — no row needed here.
        }

        # Registry types whose C++ spelling codegen gives (their manifests have
        # no types.cpp): written in full with their module (imports D13, step
        # 3-6b). A type the program declares itself with the same name is its own.
        _reg = getattr(codegen, '_bandolier', None)
        declared = codegen._declares(name)
        _reg_cpp = _reg.cpp_type(name) if (_reg is not None and not declared) else None
        if name in type_map:
            cpp_type = type_map[name]
        elif name in _SHARED_TYPES and not declared:
            cpp_type = f"::std::shared_ptr<{codegen._cpp_name(name)}>"
        elif name in _VALUE_TYPES and not declared:
            cpp_type = codegen._cpp_name(name)
        # External / manifest-declared types (types.cpp, written in full since
        # imports step 3-5c) resolve next, so an out-of-tree module's type (e.g.
        # SerialPort -> ::Yeet::Hardware::Serial::SerialPort, a handle) wins
        # instead of falling to the default ::std::shared_ptr<name>.
        elif _reg_cpp is not None:
            cpp_type = _reg_cpp
        # Typed collections — Array#T / Set#T / Map#V carry a concrete element
        # type, so lower to a real container (no Value boxing, no cast on access).
        # The element uses the bare C++ spelling (_stdlib_type_to_cpp): a class
        # becomes ::std::shared_ptr<T>, primitives map directly. Map is always
        # string-keyed; the element names the *value* type. Checked before the
        # untyped collection branch so bare Array/Set/Map keep the any/auto path.
        elif name in ("Map", "Set", "Array") and getattr(type_ann, 'element_type', ''):
            elem_cpp = codegen._stdlib_type_to_cpp(type_ann.element_type)
            if name == "Array":
                cpp_type = f"::std::vector<{elem_cpp}>"
            elif name == "Set":
                cpp_type = f"::Yeet::Core::YeetSet<{elem_cpp}>"
            else:
                cpp_type = f"::Yeet::Core::YeetMap<::std::string, {elem_cpp}>"
        # Stdlib collection types — use auto for local variables (RHS determines type)
        # but use a concrete type for class properties (no RHS to infer from)
        elif name in ("Map", "Set", "Array"):
            if prop_name:
                # Class property context — auto is illegal for class members. The
                # element of an untyped collection is a Yeet::Core::Value (Onevalue
                # phase 2; it was a ::std::any): any Yeet value, one representation,
                # no any_cast on the way out.
                if name == "Array":
                    cpp_type = "::std::vector<::Yeet::Core::Value>"
                elif name == "Map":
                    cpp_type = "::Yeet::Core::YeetMap<::std::string, ::Yeet::Core::Value>"
                else:
                    cpp_type = "::Yeet::Core::YeetSet<::Yeet::Core::Value>"
            else:
                cpp_type = "auto"
        # The program's own types, with their module's namespace (the app's
        # and wads' carry it already; Yeet.Testing's are in ::Yeet::Testing;
        # imports D13, step 3-6c).
        # The program's exception classes are values in C++ (thrown and caught
        # by value), so a variable, parameter or property of one holds the
        # object itself (issue 2.19).
        elif name in codegen.classes and name in getattr(codegen, '_exception_classes', ()):
            cpp_type = codegen._cpp_name(name)
        elif name in codegen.classes:
            # Check ownership: use weak_ptr if this property is a non-owning back-reference
            if prop_name and codegen.current_class:
                ownership = codegen._prop_ownership(codegen.current_class, prop_name)
                if ownership == "weak":
                    cpp_type = f"::std::weak_ptr<{codegen._cpp_name(name)}>"
                else:
                    cpp_type = f"::std::shared_ptr<{codegen._cpp_name(name)}>"
            else:
                cpp_type = f"::std::shared_ptr<{codegen._cpp_name(name)}>"
        elif name in codegen.enums:
            cpp_type = codegen._cpp_name(name)
        elif name in getattr(codegen, 'structs', {}):
            cpp_type = codegen._cpp_name(name)
        elif name in codegen.protocols:
            cpp_type = f"::std::shared_ptr<{codegen._cpp_name(name)}>"
        else:
            cpp_type = f"::std::shared_ptr<{codegen._cpp_name(name)}>"

        # Handle auto and nullable types
        if cpp_type == "auto":
            return cpp_type
        # Onevalue phase 3 (D3): a String slot — local, parameter, return, property —
        # is a Yeet::Core::Value, nullable or not: inline up to 14 bytes, a refcounted
        # block beyond, a count bump to pass. A native that still takes
        # `const std::string&` gets the block's own std::string by reference
        # (Value::operator const std::string&). Array#String / Map keys stay
        # std::string containers (D7): the element is boxed at the boundary.
        if name == "String":
            return VALUE_CPP
        # Onevalue phase 5 (D2: the raw path is dropped): an Int / Float / Bool slot is a
        # Value too. Arithmetic goes through Value's operators (B5's checks for Int,
        # IEEE for Float); a native that takes int64_t / double / bool / size_t gets it
        # through Value's arithmetic conversion. Typed collections of these stay
        # specialised (D7): the element converts at the boundary.
        if name in ("Int", "Float", "Bool"):
            if getattr(codegen, 'value_report', False):
                # Only a DECLARATION is a site: a parameter or local (labelled by the
                # method / init / statement generator), a return, or a property. The
                # same annotation is also mapped when a send resolves its callee's
                # signature; that is a lookup, not a slot, and is not recorded.
                _lbl = prop_name or getattr(type_ann, '_vr_label', None) or ""
                if _lbl or is_return:
                    kind = ("return" if is_return else "property" if prop_name
                            else _lbl.split(" ", 1)[0])
                    codegen.record_value_site(type_ann, kind=kind, label=_lbl)
            return VALUE_CPP
        if type_ann.nullable and cpp_type.startswith("::std::shared_ptr"):
            return cpp_type
        # Onevalue phase 2: a nullable primitive or enum (`Int?`, `String?`, `Suit?`)
        # is a Yeet::Core::Value — one null, one `??`, one toString — not an
        # optional<T> per type. A nullable native value struct (`Bytes?`, `Date?`)
        # keeps optional<T>: a narrowed read of it is a reference into the
        # optional that code mutates through, which a boxed copy would lose.
        elif type_ann.nullable and self.boxes_as_value(codegen, name):
            return VALUE_CPP
        elif type_ann.nullable:
            return f"::std::optional<{cpp_type}>"
        return cpp_type

    def boxes_as_value(self, codegen, type_name) -> bool:
        """Does a nullable `type_name?` live in C++ as a Yeet::Core::Value
        (Onevalue phase 2)? The immutable primitives — the same four
        receiver_form's primitive branch names — and the program's enums. Every
        site that spells, reads, compares or coalesces a nullable primitive asks
        this (through CppCodeGen.nullable_boxes_as_value); none keeps a list."""
        if not type_name:
            return False
        if type_name in ("Int", "Float", "String", "Bool"):
            return True
        if type_name in codegen.classes or not codegen._is_enum_type(type_name):
            return False
        # A program enum boxes as Value only in its plain `enum class` shape. A
        # class-form enum (associated values, or a method — _enum_class_form) is a
        # struct with a Tag that does NOT convert to Value; a nullable one is
        # `std::optional<Enum>`, like any other value struct (
        # N-2: `Shape? s = null; s = Shape { dot };` was `Value s` then
        # `s = Shape::dot_case()` — "no match for 'operator='").
        _decl = getattr(codegen, 'enums', {}).get(type_name)
        if _decl is not None and codegen._enum_class_form(_decl):
            return False
        return True

    def is_ref_type(self, codegen, type_name: str) -> bool:
        """Check if a type name refers to a reference type (class or protocol)."""
        return type_name in codegen.classes or type_name in codegen.protocols

    def receiver_form(self, codegen, type_name):
        """How C++ holds a value of Yeet type `type_name` — the one answer to the
        `.`-vs-`->` question.

        Returns 'ptr' (a shared_ptr: members are reached with `->`), 'value' (an
        object, a reference or a NativeHandle view: `.`), or None when nobody
        knows the type (not the program, not codegen's own tables, not a
        manifest). It consults exactly the sources map_type spells a type from,
        in map_type's order, so the operator a send or property access uses
        always agrees with the C++ type the declaration was given. Every
        decision site goes through this (via CppCodeGen.receiver_form /
        _access_op); none keeps a list of its own.
        """
        if not type_name:
            return None
        # Primitives: int64_t / double / ::std::string / bool.
        if type_name in ("Int", "Float", "String", "Bool"):
            return "value"
        # Core's Entry<K, V>: a template, always an object.
        if type_name in _TEMPLATE_VALUE_TYPES and not codegen._declares(type_name):
            return "value"
        # Registry types codegen spells itself (map_type's _SHARED_TYPES /
        # _VALUE_TYPES), unless the program declares a type of the same name.
        declared = codegen._declares(type_name)
        if type_name in _SHARED_TYPES and not declared:
            return "ptr"
        if type_name in _VALUE_TYPES and not declared:
            return "value"
        # Manifest-declared types: the manifest's `form` (contract R4, Forms).
        # `ptr` is a shared_ptr; `value`, `ref` and `handle` are objects.
        _reg = getattr(codegen, '_bandolier', None)
        if _reg is not None and not declared:
            _t = _reg.types.get(type_name)
            if _t is not None:
                return "ptr" if _t.get("form") == "ptr" else "value"
        # Collections: ::std::vector / YeetMap / YeetSet (or `auto` for a local).
        if type_name in ("Map", "Set", "Array"):
            return "value"
        # The program's own types. Its exception classes are C++ values (thrown
        # and caught by value, issue 2.19); every other class is a shared_ptr.
        if type_name in codegen.classes:
            if type_name in getattr(codegen, '_exception_classes', ()):
                return "value"
            return "ptr"
        if type_name in codegen.enums:
            return "value"
        if type_name in getattr(codegen, 'structs', {}):
            return "value"
        if type_name in codegen.protocols:
            return "ptr"
        return None


# ---------------------------------------------------------------------------
# Bare type-spelling helpers (self = CppCodeGen instance).
#
# These are the context-FREE counterpart to TypeMappingModule.map_type above:
# map_type is ownership- and container-aware (it can yield weak_ptr, auto, or
# ::std::vector<::std::any> depending on declaration context), whereas these
# always produce the bare C++ spelling needed to fill a template argument
# (e.g. the Array element-type `<T>`) or a cast target. Callers reach them as
# self._is_enum_type(...) / self._stdlib_type_to_cpp(...) via thin CppCodeGen
# wrappers; they are kept as module functions to match that wiring.
# ---------------------------------------------------------------------------
def _is_enum_type(self, yeet_type: str) -> bool:
    """Return True if yeet_type is an enum (plain C++ value type, not a shared_ptr):
    one the program declares, or a module's from manifest.enums (unless the program
    declares a type of that name — L1, the program's own wins)."""
    if yeet_type in self.enums:
        return True
    _reg = getattr(self, '_bandolier', None)
    return bool(_reg is not None and _reg.is_enum(yeet_type) and not self._declares(yeet_type))


def _registry_enum_case(self, type_name: str, case: str, node=None) -> str:
    """The C++ spelling of `Type.Case` for a module enum (`::Yeet::Foundation::Logging::LogLevel::Info`).
    An unknown case is a CodeGenError that lists the cases; the Yeet spelling is the
    C++ enumerator's, verbatim."""
    try:
        from .codegen import CodeGenError
    except ImportError:
        from codegen import CodeGenError
    _reg = self._bandolier
    cpp = _reg.enum_case_cpp(type_name, case)
    if cpp is None:
        cases = _reg.enum_cases(type_name) or []
        raise CodeGenError(
            f"'{type_name}' has no case '{case}'.",
            getattr(node, 'line', None), getattr(node, 'col', None),
            hint=f"{type_name}'s cases are: " + ", ".join(f"{type_name}.{c}" for c in cases))
    return cpp

def _access_op(self, receiver, recv_type) -> str:
    """The member-access operator for a send or property read on `receiver`
    (an expression node) of inferred Yeet type `recv_type`: '.' or '->'.

    A name in _value_type_bindings is an object whatever its type says — a
    closure parameter bound to a value element, a match-arm payload, a caught
    exception — so it wins. Otherwise TypeMappingModule.receiver_form decides.
    A type nobody knows (or none inferred) keeps the historical default, `->`:
    map_type spells an unknown name ::std::shared_ptr<name>, so `->` is the
    operator that agrees with it.
    """
    name = getattr(receiver, 'name', None) if receiver.__class__.__name__ == 'IdentifierExpr' else None
    if name and name in getattr(self, '_value_type_bindings', ()):
        return "."
    form = self.receiver_form(recv_type)
    if form == "value":
        return "."
    return "->"

# How a nullable primitive is spelled in C++ since Onevalue phase 2 (yeet_core_value.h).
VALUE_CPP = "::Yeet::Core::Value"

# The zero a non-nullable primitive slot starts at when nothing initialises it — what the
# raw C++ type gave (a value-initialised int64_t / bool, an empty std::string). None for
# anything else: a nullable slot, an object, an enum (which has no zero to name).
_VALUE_ZERO = {"String": '""', "Int": "0", "Float": "0.0", "Bool": "false"}
def value_zero_init(type_ann) -> str:
    if type_ann is None or getattr(type_ann, 'nullable', False):
        return None
    return _VALUE_ZERO.get(getattr(type_ann, 'name', None))


def _stdlib_type_to_cpp(self, yeet_type: str) -> str:
    """Convert a Yeet type name to a bare C++ type spelling for templating."""
    primitives = {"Int": "int64_t", "Float": "double", "String": "::std::string", "Bool": "bool"}
    if yeet_type in primitives:
        return primitives[yeet_type]
    # Enums are plain value types — NOT shared_ptr
    if self._is_enum_type(yeet_type):
        return self._cpp_name(yeet_type)
    # A type C++ holds as an OBJECT is spelled by value, qualified — exactly as
    # map_type spells a variable of it, so an element and the variable it is
    # appended from / read into agree (receiver_form is the one
    # `.`-vs-`->` answer, and this is its template-argument side). That is every
    # manifest `form: value` type (Subscription, BrokerFault, the Broker cells,
    # InvocationResult, …), the Core value types (Bytes, Duration, Date) and the
    # program's own structs and exception classes. Before  every
    # non-enum name here became a shared_ptr, so `Array#Subscription` lowered to
    # `vector<shared_ptr<Subscription>>` while `Subscription s` was a value — an
    # uncompilable append / get (backlog §3a NEW, found by the Broker demo;
    # COORDINATOR-design ). Pinned by test_typed_collections
    # (test_emit_array_of_module_value_type) and TypedCollectionsTests.yeet.
    if self.receiver_form(yeet_type) == "value":
        return self._cpp_name(yeet_type)
    # A registry ptr type in full (imports D13, step 3-6b); the program's own
    # class with its module (step 3-6c).
    return f"::std::shared_ptr<{self._cpp_name(yeet_type)}>"
