"""
C++ keyword-safe identifiers (issue 2.10).

A Yeet local, parameter or property may be named like a C++ keyword (`short`,
`long`, `char`, `default`, `auto`, ...), or like a C macro the generated code
can see (`errno`, `EOF`). Emitted verbatim, such a name breaks the C++ build
with an error about the generated code ("expected unqualified-id before '='").

rename_cpp_keywords() runs over the AST before code generation and renames
every such identifier to `<name>_` consistently: declarations (locals,
parameters, closure parameters and captures, catch and match bindings, repeat
indices, properties) and their uses (identifiers, and `x.prop` for a property
the program declares). Method names are handled by method_cpp_name, which
prefixes a one-part selector that is a keyword with `_yeet_`.
"""

import dataclasses

try:
    from .ast_nodes import (IdentifierExpr, VarDecl, MethodParam, ClosureExpr, CaptureItem,
                            CatchClause, EnumPattern, RepeatStatement, PropertyDecl,
                            ComputedPropertyDecl, DotAccess, EnumAssocValue)
except ImportError:
    from ast_nodes import (IdentifierExpr, VarDecl, MethodParam, ClosureExpr, CaptureItem,
                           CatchClause, EnumPattern, RepeatStatement, PropertyDecl,
                           ComputedPropertyDecl, DotAccess, EnumAssocValue)

CPP_KEYWORDS = frozenset({
    "alignas", "alignof", "and", "and_eq", "asm", "auto", "bitand", "bitor", "bool",
    "break", "case", "catch", "char", "char8_t", "char16_t", "char32_t", "class",
    "compl", "concept", "const", "consteval", "constexpr", "constinit", "const_cast",
    "continue", "co_await", "co_return", "co_yield", "decltype", "default", "delete",
    "do", "double", "dynamic_cast", "else", "enum", "explicit", "export", "extern",
    "false", "float", "for", "friend", "goto", "if", "inline", "int", "long", "mutable",
    "namespace", "new", "noexcept", "not", "not_eq", "nullptr", "operator", "or",
    "or_eq", "private", "protected", "public", "register", "reinterpret_cast",
    "requires", "return", "short", "signed", "sizeof", "static", "static_assert",
    "static_cast", "struct", "switch", "template", "this", "thread_local", "throw",
    "true", "try", "typedef", "typeid", "typename", "union", "unsigned", "using",
    "virtual", "void", "volatile", "wchar_t", "while", "xor", "xor_eq",
})

# Object-like macros from the C/C++ headers every program includes.
# (: this short list is no longer the defence against header macros —
# macro_guard.py computes the real set per program and undefines the ones the program
# names. What stays here are the macros the generated code itself writes, which cannot be
# undefined; a value named like one is renamed as before.)
CPP_MACROS = frozenset({"errno", "EOF", "NULL", "STDERR_FILENO"})

# standard-library fixed-width typedefs the generated C++ uses as
# bare type names. A Yeet local named `int64_t` emitted `int64_t int64_t = …` — a leaked
# g++ error. These are not C++ *keywords*, so they were not renamed; add them here.
CPP_STD_TYPES = frozenset({
    "int8_t", "int16_t", "int32_t", "int64_t",
    "uint8_t", "uint16_t", "uint32_t", "uint64_t",
    "size_t", "ssize_t", "ptrdiff_t", "intptr_t", "uintptr_t", "wchar_t",
})

RESERVED = CPP_KEYWORDS | CPP_MACROS | CPP_STD_TYPES


def safe_name(name):
    """`name`, or `name_` when it is a C++ keyword, a std typedef, or in the generated
    code's reserved `_yeet…` namespace."""
    if not isinstance(name, str):
        return name
    # the transpiler emits helpers, locals and frame variables under
    # the `_yeet…` / `__yeet…` prefix (e.g. the `_yeet_i` loop counter). A user identifier in
    # that namespace silently shadowed or collided with generated code (`Int _yeet_i = 2`
    # then `repeat 2 { … }` printed the wrong value). Push any such name out of the reserved
    # space; uses are renamed by the same pass, so it stays consistent.
    if name.startswith("_yeet") or name.startswith("__yeet"):
        return name + "_"
    if name in RESERVED:
        return name + "_"
    return name


def _walk(node, seen):
    if isinstance(node, (list, tuple)):
        for item in node:
            yield from _walk(item, seen)
    elif dataclasses.is_dataclass(node) and not isinstance(node, type):
        if id(node) in seen:
            return
        seen.add(id(node))
        yield node
        for f in dataclasses.fields(node):
            yield from _walk(getattr(node, f.name, None), seen)


def rename_cpp_keywords(program) -> None:
    nodes = list(_walk(program, set()))
    # every property the pass renames — a C++ keyword / macro / typedef, or
    # a name in the reserved `_yeet…` space: the declaration
    # was renamed and `self._yeet_line` was not, a leaked "no member named" from g++
    keyword_props = {n.name for n in nodes
                     if isinstance(n, PropertyDecl) and safe_name(n.name) != n.name}
    for n in nodes:
        if isinstance(n, (IdentifierExpr, VarDecl, MethodParam, PropertyDecl, EnumAssocValue)):
            n.name = safe_name(n.name)
        elif isinstance(n, ClosureExpr):
            n.param_name = safe_name(n.param_name)
            if getattr(n, "param2_name", None):
                n.param2_name = safe_name(n.param2_name)
        elif isinstance(n, CaptureItem):
            n.name = safe_name(n.name)
            n.alias = safe_name(n.alias)
        elif isinstance(n, (CatchClause, EnumPattern)):
            n.binding = safe_name(n.binding)
        elif isinstance(n, RepeatStatement):
            n.index_name = safe_name(n.index_name)
        elif isinstance(n, ComputedPropertyDecl):
            n.setter_param = safe_name(n.setter_param)
        elif isinstance(n, DotAccess) and n.property_name in keyword_props:
            n.property_name = safe_name(n.property_name)
