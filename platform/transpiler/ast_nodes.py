"""
Yeet Language AST Nodes
Represents every construct in the Yeet language specification v0.37.
"""

from dataclasses import dataclass, field
from typing import List, Optional, Union


# --------------------------------------------------------------------------
# Base
# --------------------------------------------------------------------------

@dataclass
class ASTNode:
    line: int = 0
    col: int = 0


# --------------------------------------------------------------------------
# Types
# --------------------------------------------------------------------------

@dataclass
class TypeAnnotation(ASTNode):
    name: str = ""
    nullable: bool = False  # ? modifier
    is_do: bool = False          # True if this is a Do (block) type
    element_type: str = ""       # Do types: bound element, e.g. "Animal" in (Animal Do).
                                 # Collections: element class, e.g. "Animal" in Array#Animal.
                                 # Empty for untyped collections (Array) and plain types.
                                 # On a collection (Array/Set/Map) a non-empty value means
                                 # a typed collection — it lowers to a concrete vector<T> /
                                 # YeetSet<T> / YeetMap<string,V> and feeds ARC analysis.


# --------------------------------------------------------------------------
# Expressions
# --------------------------------------------------------------------------

@dataclass
class Expression(ASTNode):
    pass


@dataclass
class IntLiteral(Expression):
    value: int = 0


@dataclass
class FloatLiteral(Expression):
    value: float = 0.0


@dataclass
class StringLiteral(Expression):
    value: str = ""


# An interpolated string ($"...{expr}...").  `parts` is an ordered list of
# (tag, node) pairs: ("lit", StringLiteral) for a literal chunk, ("expr",
# Expression) for a {slot}.  Codegen emits ::std::string(lit) + yeet_to_string(expr)
# joined with '+', so each slot is stringified and compile-checked at its static
# type.  Produced only from a $"..." literal in source — never from a runtime value.
@dataclass
class InterpolatedString(Expression):
    parts: list = field(default_factory=list)


@dataclass
class BoolLiteral(Expression):
    value: bool = False


@dataclass
class NullLiteral(Expression):
    pass


@dataclass
class NameExpr(Expression):
    """A bare name in an expression, as the parser hands it over: `dog`, `Animal`,
    `WIDTH`. The parser decides the shape of a program and never the kind of a
    name; resolve_names.py replaces every NameExpr with an IdentifierExpr (the
    name is a value in scope) or a TypeRefExpr (it is not, so it names a type)
    before anything else sees the tree. No pass after the parser meets one."""
    name: str = ""


@dataclass
class IdentifierExpr(Expression):
    name: str = ""


@dataclass
class SelfExpr(Expression):
    pass


@dataclass
class SuperExpr(Expression):
    pass


@dataclass
class TypeRefExpr(Expression):
    """A reference to a type used as a value (e.g., Animal as an argument)."""
    name: str = ""


@dataclass
class DotAccess(Expression):
    """Property access: obj.property or obj?.property (null propagation)"""
    receiver: Expression = None
    property_name: str = ""
    optional: bool = False  # True for ?. access
    # Where the `.` is (the node's own line/col is its receiver's start). For `yeet migrate`'s
    # dot-query rewrite (L2): `xs.count` → `[xs count]` needs both ends. 0 when unknown.
    dot_line: int = 0
    dot_col: int = 0


@dataclass
class MessageSend(Expression):
    """
    Message-passing syntax: [receiver messagePart1: arg1 messagePart2: arg2]
    For unary messages: [receiver message]
    For type construction: [TypeName init] or [TypeName initWith: arg]
    For explicit literals: [Int: 42]
    """
    receiver: Expression = None
    parts: List['MessagePart'] = field(default_factory=list)
    # True for a nil-guarded send `[?recv sel:arg]`: if the receiver is null the
    # whole send short-circuits to null and the result type becomes optional.
    optional: bool = False
    # If this is a simple literal construction like [Int: 42],
    # receiver is TypeRefExpr("Int") and parts has one entry with selector="" and arg=IntLiteral(42)


@dataclass
class MessagePart:
    """One segment of a keyword message: selectorPart: argument"""
    selector: str = ""
    argument: Optional[Expression] = None


@dataclass
class BinaryOp(Expression):
    """Arithmetic/comparison shorthand: x + y, x == y, etc."""
    left: Expression = None
    op: str = ""
    right: Expression = None


@dataclass
class UnaryOp(Expression):
    """Unary operator: !x"""
    op: str = ""
    operand: Expression = None


@dataclass
class ArrayLiteral(Expression):
    """[1, 2, 3] — distinguished from message send by commas."""
    elements: List[Expression] = field(default_factory=list)


@dataclass
class DataTreePair(ASTNode):
    """One "key": value entry in a @{ ... } DataTree literal."""
    key: Expression = None    # a StringLiteral
    value: Expression = None


@dataclass
class DataTreeLiteral(Expression):
    """@{"k": v, ...} — nested heterogeneous DataTree literal (':' separator)."""
    pairs: List = field(default_factory=list)  # list of DataTreePair


@dataclass
class OrExpr(Expression):
    """Nil coalescing: expr or default"""
    value: Expression = None
    default: Expression = None


@dataclass
class TernaryExpr(Expression):
    """Ternary conditional: condition ? true_val : false_val"""
    condition: Expression = None
    true_val:  Expression = None
    false_val: Expression = None


@dataclass
class EnumLiteralField:
    """A single named field in an enum literal: fieldName: expr"""
    name: str = ""
    value: Expression = None


@dataclass
class EnumLiteral(Expression):
    """
    Enum construction literal:
      Shape { rectangle: { width: 4.0, height: 3.0 } }
      Shape { point }
    type_name: the enum type (e.g. "Shape")
    case_name: the case being constructed (e.g. "rectangle")
    fields: list of EnumLiteralField for associated values (empty for simple cases)
    """
    type_name: str = ""
    case_name: str = ""
    fields: List['EnumLiteralField'] = field(default_factory=list)


@dataclass
class ClosureExpr(Expression):
    """
    Inline closure passed to a message:
    [animals forEach:@(Animal)animal with:<count> do:{ ... }]
    [animals sortedBy:@(Animal)a compare:@(Animal)b do:{ return a.age < b.age; }]

    The @ marker signals a closure element binding.
    param_type: the type annotation for the element (e.g., "Animal")
    param_name: the name for the element (e.g., "animal")
    param2_type: optional second param type for comparator closures
    param2_name: optional second param name for comparator closures
    captures: explicit capture list from with:<...>
    body: the closure body statements from do:{...}
    """
    param_name: Optional[str] = None
    param_type: Optional['TypeAnnotation'] = None
    param2_name: Optional[str] = None
    param2_type: Optional['TypeAnnotation'] = None
    captures: List['CaptureItem'] = field(default_factory=list)
    body: List['Statement'] = field(default_factory=list)
    # The body-introducer keyword: `do:{...}` is synchronous (runs before the enclosing
    # call returns); `async:{...}` runs on another lane (a background subscriber, a detached
    # run, a Coordinator unit). is_async records which keyword introduced the body so codegen
    # can enforce it against the selector's declared lane and, for a dual-shape selector like
    # `subscribe:`, route to the sync or background entry.
    is_async: bool = False


@dataclass
class CaptureItem:
    """One entry of a closure's `with:<...>` list.

    Grammar: `[weak|copy] name [as alias]` — the ownership qualifier describes how the *captured
    thing* is held, so it precedes the name; the alias is only the body-local name and is orthogonal.

    `name`           — a local, or `self` (the enclosing object; `alias` is then required)
    `alias`          — `name as alias`: the name the body uses
    `weak`           — `weak name`: a non-owning capture (a `std::weak_ptr`, locked at the top of the
                       body), for breaking reference cycles. Applies to any capture, `self` or a local.
    `copy`           — `copy name`: a detached snapshot of the captured value (a clone), so reads in a
                       cross-lane body stay local instead of hopping (D21). Copyable shapes only.
    `weak` and `copy` are mutually exclusive; neither set means a strong (owning) capture, the default.
    """
    name: str = ""
    alias: Optional[str] = None  # for 'self as kennel'
    weak: bool = False
    copy: bool = False


# --------------------------------------------------------------------------
# Statements
# --------------------------------------------------------------------------

@dataclass
class Statement(ASTNode):
    pass


@dataclass
class ExprStatement(Statement):
    """An expression used as a statement (e.g., a message send)."""
    expression: Expression = None


@dataclass
class VarDecl(Statement):
    """Variable declaration: const x = expr  OR  x: Type = expr"""
    name: str = ""
    type_annotation: Optional[TypeAnnotation] = None
    is_const: bool = False
    value: Optional[Expression] = None


@dataclass
class Assignment(Statement):
    """Assignment: target = expr (where target can be identifier or dot access)."""
    target: Expression = None
    value: Expression = None


@dataclass
class ReturnStatement(Statement):
    value: Optional[Expression] = None


@dataclass
class ThrowStatement(Statement):
    value: Expression = None


@dataclass
class BreakStatement(Statement):
    label: Optional[str] = None


@dataclass
class ContinueStatement(Statement):
    pass


# --------------------------------------------------------------------------
# Control Flow
# --------------------------------------------------------------------------

@dataclass
class IfStatement(Statement):
    condition: Expression = None
    body: List[Statement] = field(default_factory=list)
    else_ifs: List['ElseIf'] = field(default_factory=list)
    else_body: Optional[List[Statement]] = None


@dataclass
class ElseIf(ASTNode):
    condition: Expression = None
    body: List[Statement] = field(default_factory=list)


@dataclass
class GuardStatement(Statement):
    """
    guard (condition);
    guard (condition) else { body }
    guard (condition) { cleanup };
    guard (condition) : throw expr;
    guard (condition) { cleanup } : throw expr;
    """
    condition: Expression = None
    cleanup: Optional[List[Statement]] = None
    throw_expr: Optional[Expression] = None
    else_body: Optional[List[Statement]] = None


@dataclass
class MatchStatement(Statement):
    subject: Expression = None
    arms: List['MatchArm'] = field(default_factory=list)


@dataclass
class MatchArm(ASTNode):
    """
    pattern -> statement(s)
    For enum: TypeName.case binding -> ...
    For wildcard: _ -> ...
    For literal: value -> ...
    Multiple patterns joined by | share the same body.
    """
    patterns: List['Pattern'] = field(default_factory=list)
    body: List[Statement] = field(default_factory=list)


@dataclass
class Pattern(ASTNode):
    pass


@dataclass
class LiteralPattern(Pattern):
    value: Expression = None


@dataclass
class EnumPattern(Pattern):
    type_name: str = ""
    case_name: str = ""
    binding: Optional[str] = None


@dataclass
class WildcardPattern(Pattern):
    pass


@dataclass
class TryCatchStatement(Statement):
    try_body: List[Statement] = field(default_factory=list)
    catches: List['CatchClause'] = field(default_factory=list)


@dataclass
class CatchClause(ASTNode):
    exception_type: str = ""
    binding: str = ""
    body: List[Statement] = field(default_factory=list)


# --------------------------------------------------------------------------
# Iteration
# --------------------------------------------------------------------------


@dataclass
class RepeatStatement(Statement):
    """repeat N { ... } or repeat N as i { ... }"""
    count: Expression = None
    index_name: Optional[str] = None
    body: List[Statement] = field(default_factory=list)


@dataclass
class UntilStatement(Statement):
    """until (cond) { ... }"""
    condition: Expression = None
    body: List[Statement] = field(default_factory=list)


@dataclass
class UncheckedBlock(Statement):
    """unchecked { ... } — inside it, Int `+ - *` and unary `-` wrap on overflow and
    `<< >>` mask their count, instead of throwing (B5's checked forms). A semantic
    opt-out for hash / checksum / PRNG code designed around two's-complement wrap;
    `/` and `%` are unchanged (their guards are for traps, not overflow). Owner
    decision."""
    body: List[Statement] = field(default_factory=list)


# --------------------------------------------------------------------------
# Declarations (top-level and class members)
# --------------------------------------------------------------------------

@dataclass
class PropertyDecl(ASTNode):
    """Property on a class: `Type name;`, `const Type name = expr;` or `readonly Type name;`"""
    name: str = ""
    type_annotation: TypeAnnotation = None
    is_const: bool = False
    # `readonly Type name;` — fixed per INSTANCE. Assigned exactly
    # once, as `self.name = …`, on every path of every `init…` of the declaring
    # class, and never again (not from a method, a subclass's init, a closure or
    # another object). `const` is the other shape: bound to its value AT the
    # declaration (`const Type name = expr;`) and never an assignment target.
    is_readonly: bool = False
    default_value: Optional[Expression] = None
    # True when this is a class-level constant: a value-typed `const` declared
    # with an initialiser. Emitted as a static (shared, program-lifetime) member
    # rather than a per-instance field.
    is_class_const: bool = False


@dataclass
class ComputedPropertyDecl(ASTNode):
    """computed age: Int { get { ... } set(value) { ... } }"""
    name: str = ""
    type_annotation: TypeAnnotation = None
    getter: List[Statement] = field(default_factory=list)
    setter_param: Optional[str] = None
    setter: Optional[List[Statement]] = None


@dataclass
class MethodParam:
    """A single parameter: (Type) name or keyword: (Type) name"""
    keyword: Optional[str] = None  # the keyword label (can differ from param name)
    type_annotation: TypeAnnotation = None
    name: str = ""


@dataclass
class MethodDecl(ASTNode):
    """
    Instance or class method:
    - (ReturnType) name { ... }
    - (ReturnType) keyword: (ParamType) param { ... }
    + (ReturnType) name { ... }
    """
    is_class_method: bool = False  # + prefix
    return_type: TypeAnnotation = None
    selector_parts: List[str] = field(default_factory=list)  # e.g., ['initWithName', 'age']
    params: List[MethodParam] = field(default_factory=list)
    body: List[Statement] = field(default_factory=list)
    visibility: str = "public"  # "public", "private", "protected"
    # Every method declares its return type (`(void)` included): the parser
    # rejects a `- name` / `+ name` with no return-type parens unless it is an
    # `init…` constructor (an InitDecl), so return_type is never synthesized.


@dataclass
class InitDecl(ASTNode):
    """Initializer: - initWithName: (String) name age: (Int) age { ... }"""
    selector_parts: List[str] = field(default_factory=lambda: ["init"])
    params: List[MethodParam] = field(default_factory=list)
    body: List[Statement] = field(default_factory=list)
    visibility: str = "public"


@dataclass
class VisibilityBlock(ASTNode):
    """private { ... } or protected { ... }"""
    visibility: str = "private"
    members: List[ASTNode] = field(default_factory=list)


@dataclass
class WeakBlock(ASTNode):
    """weak { ... } — explicitly marks properties as non-owning references.
    Used when the compiler cannot infer the back-reference direction automatically."""
    members: List[ASTNode] = field(default_factory=list)


@dataclass
class StrongBlock(ASTNode):
    """strong { ... } — explicitly marks properties as owning references.
    Used to override auto-weakening when the compiler infers incorrectly."""
    members: List[ASTNode] = field(default_factory=list)


# --------------------------------------------------------------------------
# Top-level Declarations
# --------------------------------------------------------------------------

@dataclass
class ClassDecl(ASTNode):
    name: str = ""
    protocols: List[str] = field(default_factory=list)  # protocol conformance
    superclass: Optional[str] = None
    members: List[ASTNode] = field(default_factory=list)
    # members can be PropertyDecl, MethodDecl, InitDecl, ComputedPropertyDecl, VisibilityBlock
                              # Home lane is created-on (S1), so no lane is stored here.



@dataclass
class EnumDecl(ASTNode):
    name: str = ""
    cases: List['EnumCase'] = field(default_factory=list)
    methods: List[MethodDecl] = field(default_factory=list)


@dataclass
class EnumCase(ASTNode):
    name: str = ""
    associated_values: List['EnumAssocValue'] = field(default_factory=list)


@dataclass
class EnumAssocValue:
    name: str = ""
    type_annotation: TypeAnnotation = None


@dataclass
class ProtocolDecl(ASTNode):
    name: str = ""
    methods: List[MethodDecl] = field(default_factory=list)


@dataclass
class ExtendDecl(ASTNode):
    """
    Extension / retroactive trait conformance on an existing type:
        extend String { - (Bool) isOctal { ... } }
        extend String <Parseable> { ... }

    `target` is the type being extended (native or user class). `category` is
    the required category name (`extend String+Truncation { ... }`) — it names
    the group a file imports (`import M: String+Truncation;`); the parser rejects
    a bare `extend String`. `protocols` lists any protocols this block claims to
    satisfy (conformance is checked in codegen, module-wide regardless of
    category). `members` holds instance MethodDecls only — extensions add
    methods, never stored properties, initialisers, or class (+) methods.
    """
    target: str = ""
    category: Optional[str] = None           # required by the parser; None only on a half-built node
    protocols: List[str] = field(default_factory=list)
    members: List[MethodDecl] = field(default_factory=list)


@dataclass
class ImportName(ASTNode):
    """One entry of a named import list: `Window`, `Button as B`, or
    `String+Truncation` (extensions=True with category='Truncation': that
    category of String's extensions, not the type itself; imports design D10).
    An extensions entry always names a category — the parser rejects a bare
    `String+`."""
    name: str = ""
    alias: Optional[str] = None
    extensions: bool = False
    category: Optional[str] = None           # required when extensions is True

    @property
    def text(self):
        """The entry as written: `Window`, `Button as B`, `String+Truncation`."""
        if self.extensions:
            return f"{self.name}+{self.category}" if self.category else f"{self.name}+"
        return f"{self.name} as {self.alias}" if self.alias else self.name


@dataclass
class ImportDecl(ASTNode):
    """`import Yeet.Graphics.UI: Window, Button as B;` (named form, imports
    design D4), or the removed module form `import UI;` (still parsed, for
    its error message and `yeet migrate`).

    path   — the module path exactly as written ("Yeet.Graphics.UI",
             "Alice.Charts"; "UI" in the removed module form).
    names  — the named-import list; empty for the module form.
    module — the key of the module the rest of the toolchain uses, which is its
             path (imports step 3-5): as written when parsed; import_check sets
             it to the path of the module the import names (an old bare name,
             accepted only by `yeet migrate`, maps to the full path), and a
             package-level import expands to one ImportDecl per module.
    """
    module: str = ""
    path: str = ""
    names: List[ImportName] = field(default_factory=list)


# --------------------------------------------------------------------------
# Program (root)
# --------------------------------------------------------------------------

@dataclass
class Program(ASTNode):
    imports: List[ImportDecl] = field(default_factory=list)
    declarations: List[ASTNode] = field(default_factory=list)
    # declarations can be ClassDecl, EnumDecl, ProtocolDecl
