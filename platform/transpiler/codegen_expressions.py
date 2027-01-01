"""
Yeet Expression Generation Module
Handles translation of Yeet expressions to C++ expressions.
"""

# Add the transpiler directory to path for imports
import sys
import os
import dataclasses as _dc


def _binop_operand_impure(node) -> bool:
    """: True when an operand's evaluation may have an observable side
    effect (contains a message send). Closure bodies are not descended."""
    found = [False]
    def w(n):
        if found[0] or n is None:
            return
        tn = type(n).__name__
        if tn == "MessageSend":
            try:
                from .codegen_messages import _is_query_send as _q
            except ImportError:
                from codegen_messages import _is_query_send as _q
            if _q(n):                       # a query is as pure as its receiver (L2)
                w(n.receiver)
                return
            found[0] = True
            return
        if tn == "ClosureExpr":
            return
        if isinstance(n, (list, tuple)):
            for x in n:
                w(x)
        elif _dc.is_dataclass(n) and not isinstance(n, type):
            for f in _dc.fields(n):
                w(getattr(n, f.name, None))
    w(node)
    return found[0]
transpiler_path = os.path.dirname(__file__)
sys.path.insert(0, transpiler_path)

try:
    from .ast_nodes import *
except ImportError:
    from ast_nodes import *
from typing import Optional

try:
    from .codegen_readonly import (find_class_const as _find_class_const,
                                   check_bare_class_const as _check_bare_class_const,
                                   check_property_visibility as _check_property_visibility,
                                   check_instance_prop_via_class as _check_instance_prop_via_class)
except ImportError:
    from codegen_readonly import (find_class_const as _find_class_const,
                                  check_bare_class_const as _check_bare_class_const,
                                  check_property_visibility as _check_property_visibility,
                                  check_instance_prop_via_class as _check_instance_prop_via_class)

try:
    from .codegen_core import (CodeGenError, _block_always_terminates,
                               _stmt_always_terminates, yeet_text,
                               STRING_BUILTIN_PROPERTY_EXPRS)
except ImportError:
    from codegen_core import (CodeGenError, _block_always_terminates,
                              _stmt_always_terminates, yeet_text,
                              STRING_BUILTIN_PROPERTY_EXPRS)


# The primitive value types — the one canonical set for the several non-operator
# questions this module asks of them (a `x == null` diagnostic; `copy`/`weak`
# gating). NOT the `.`/`->` operator decision — that is receiver_form
# (codegen_types.py). check_value_type_consistency allowlists this name so the
# gate stays single-sourced instead of re-spelled at each site.
_VALUE_TYPES = {"Bytes", "Int", "Float", "Bool", "String", "Duration", "Date"}


# ---------------------------------------------------------------------------
# Extracted from CppCodeGen — type inference + expression generation
# self = CppCodeGen instance
# ---------------------------------------------------------------------------
def _infer_type(self, expr: Expression) -> Optional[str]:
    """Best-effort inference of the Yeet type of an expression."""
    if isinstance(expr, IntLiteral):
        return "Int"
    elif isinstance(expr, FloatLiteral):
        return "Float"
    elif isinstance(expr, StringLiteral):
        return "String"
    elif isinstance(expr, InterpolatedString):
        # Audit: $"…" produces a String, and the checker did
        # not know it — so `const s = $"n={n}"; s.length` emitted a raw member access,
        # `[$"{n}" contains:"x"]` took the pointer-dispatch default, and passing one to
        # an (Int) parameter was a g++ error instead of the A3 message.
        return "String"
    elif isinstance(expr, BoolLiteral):
        return "Bool"
    elif isinstance(expr, ArrayLiteral):
        return "Array"
    elif isinstance(expr, EnumLiteral):
        # `Shape { circle: { radius: 5.0 } }` is a Shape. (Until an enum literal
        # had no type here, so `const s = Shape { … };` or `match (Shape { point }) { … }`
        # with `.case` arms did not know its enum and the match reached the C++ compiler
        # as an if/else chain with no conditions.)
        return expr.type_name or None
    elif isinstance(expr, SelfExpr):
        if getattr(self, '_ext_self_type', None):
            return self._ext_self_type
        return self.current_class
    elif isinstance(expr, SuperExpr):
        if self.current_class and self.current_class in self.classes:
            return self.classes[self.current_class].superclass
        return None
    elif isinstance(expr, IdentifierExpr):
        t = self._var_types.get(expr.name)
        if t:
            return t
        # A bare class-constant name is the constant missing its class.
        _check_bare_class_const(self, expr.name, expr)
        # Bare identifier — if it matches a property of the current class,
        # require self. qualification instead of silently resolving it.
        if self.current_class and not self.current_method_is_class_method:
            prop_type = self._get_property_type(self.current_class, expr.name)
            if prop_type:
                raise CodeGenError(
                    f"Instance property '{expr.name}' must be accessed as 'self.{expr.name}'.",
                    getattr(expr, 'line', None), getattr(expr, 'col', None)
                )
        return None
    elif isinstance(expr, DotAccess):
        # A case of a module enum: `LogLevel.Info` is a LogLevel (enum registry).
        if isinstance(expr.receiver, TypeRefExpr) and self._is_registry_enum(expr.receiver.name):
            return expr.receiver.name
        # A case of the program's own enum: `Coin.Dime` is a Coin, so a send to it
        # (`[Coin.Dime cents]`) takes the enum's `.`, not the unknown type's `->`
        #
        _enums = getattr(self, 'enums', None) or {}      # an inference view may not carry the table
        if (isinstance(expr.receiver, TypeRefExpr) and expr.receiver.name in _enums
                and any(getattr(_c, 'name', None) == expr.property_name
                        for _c in getattr(_enums[expr.receiver.name], 'cases', []))):
            return expr.receiver.name
        # Class-level constant access: ClassName.NAME -> the const's declared type.
        # (a const in a private/protected block, or inherited, resolves too)
        if isinstance(expr.receiver, TypeRefExpr) and expr.receiver.name in self.classes:
            _cc_owner, _m = _find_class_const(self, expr.receiver.name, expr.property_name)
            if _m is not None:
                return _m.type_annotation.name if _m.type_annotation else None
        # Check compound key for enum binding fields e.g. "v.value" -> "Int"
        if isinstance(expr.receiver, IdentifierExpr):
            compound = f"{expr.receiver.name}.{expr.property_name}"
            if compound in self._var_types:
                return self._var_types[compound]
        # The dot form of a user class's no-argument method is that send (handoff #2).
        if self._dot_form_user_method(expr) is not None:
            return self._infer_type(self._dot_form_as_send(expr))
        # obj.entries -> Array, obj.keys -> Array, etc.
        recv_type = self._infer_type(expr.receiver)
        # Computed property on a user class (or a subclass, walking the chain):
        # the access yields the computed property's declared type.
        _cp_decl = self._find_computed_property(recv_type, expr.property_name)
        if _cp_decl is not None:
            _cpt = getattr(_cp_decl, 'type_annotation', None)
            return _cpt.name if _cpt else None
        # Exception fields: every exception, Core's and a module's
        # (SQLiteException, …) or the program's, carries Exception's `message`;
        # FilesystemException adds `path`, HandleClosedException `type` — all
        # Strings. Without this the type was unknown, so a send on e.message
        # (`[e.message contains:"x"]`) took the `->` default and died at g++, and
        # `e.message.length` emitted a nonexistent member.
        if recv_type and recv_type in getattr(self, '_exception_classes', set()):
            if expr.property_name == "message":
                return "String"
            if recv_type == "FilesystemException" and expr.property_name == "path":
                return "String"
            if recv_type == "HandleClosedException" and expr.property_name == "type":
                return "String"
        # ControlBusPacket fields — key and payload are both String
        if recv_type == "ControlBusPacket":
            if expr.property_name in ("key", "payload"):
                return "String"

        # UIEvent fields (`type` is UI's UIEventType enum, from manifest.enums)
        if recv_type == "UIEvent":
            if expr.property_name == "type":         return "UIEventType"
            if expr.property_name == "stringValue":  return "String"
            if expr.property_name == "floatValue":   return "Float"
            if expr.property_name == "boolValue":    return "Bool"
            if expr.property_name in ("intValue", "x", "y", "wx", "wy"): return "Int"

        # UIControl built-in interaction state
        if expr.property_name == "controlPressed": return "Bool"
        if expr.property_name == "controlHovered": return "Bool"

        if recv_type == "Map" and expr.property_name == "entries":
            return "Array"
        if recv_type == "Map" and expr.property_name in ("keys", "values"):
            return "Array"
        if recv_type == "Set":
            if expr.property_name == "count":
                return "Int"
            if expr.property_name == "isEmpty":
                return "Bool"
        if recv_type == "Map":
            if expr.property_name in ("count",):
                return "Int"
            if expr.property_name == "isEmpty":
                return "Bool"
        if recv_type == "String":
            if expr.property_name in ("length",):
                return "Int"
            if expr.property_name in ("isEmpty",):
                return "Bool"
            if expr.property_name in ("uppercased", "lowercased", "trimmed", "reversed", "urlEncoded", "urlDecoded", "jsonEscaped"):
                return "String"
            if expr.property_name in ("lines", "words"):
                return "Array"
        if recv_type == "Array":
            if expr.property_name == "count":
                return "Int"
            if expr.property_name == "isEmpty":
                return "Bool"
        # Args / DataTree / Date / Duration property return types are served by
        # the declarative slice consult below (their manifests' `properties`).
        # ── Bandolier: declarative property return types ───────────────────
        # In place of the former hardcoded MatchResult/Match ladders. Serves any
        # property the manifest's `properties` slice declares a `returns` for;
        # mirrors the instance-method return hook in the MessageSend branch.
        # Returns only on a slice hit, so the per-type ladder above still wins.
        _preg = getattr(self, "_bandolier", None)
        if _preg is not None and recv_type:
            _pret = _preg.property_return_type(recv_type, expr.property_name)
            if _pret:
                return _pret
        # StringBuilder / MutableString / Bytes / Socket property return types are
        # served by the slice consult above (their manifests' `properties`).
        # HTTPResponse property return types are served by the slice consult
        # above (http.manifest.json).
        if recv_type == "Datagram":
            if expr.property_name == "bytes":
                return "Bytes"
            if expr.property_name == "host":
                return "String"
            if expr.property_name == "port":
                return "Int"
        # self.prop — look up class property type
        if isinstance(expr.receiver, SelfExpr) and self.current_class:
            return self._get_property_type(self.current_class, expr.property_name)
        # obj.prop where obj is a known user-defined class — look up property type
        if recv_type and recv_type in self.classes:
            return self._get_property_type(recv_type, expr.property_name)
        return None
    elif isinstance(expr, MessageSend):
        if isinstance(expr.receiver, TypeRefExpr):
            name = expr.receiver.name
            # ── Bandolier: a module manifest is the single source of truth for
            # its selectors' return types. Consult it first so any routed static
            # class (Crypto's Hash/Base64/Crypto/AES/Random, and every future
            # manifest module) is inferred declaratively rather than via the
            # hardcoded ladder below.
            _rreg = getattr(self, "_bandolier", None)
            if _rreg is not None and _rreg.has_routing(name):
                _rsel = '_'.join(p.selector for p in expr.parts if p.selector)
                _rret = _rreg.return_type(name, _rsel, static=True)
                if _rret:
                    return _rret
            if name == "Map":
                return "Map"
            if name == "Set":
                return "Set"
            if name == "Array":
                return "Array"
            if name == "Math":
                selectors = [p.selector for p in expr.parts if p.selector]
                sel = '_'.join(selectors) if selectors else ''
                if sel in ('abs', 'min_b', 'max_b', 'floor', 'ceil', 'round',
                           'randomInt', 'randomIntFrom_to'):
                    return "Int"
                return "Float"
            if name in self.classes:
                # Walk class methods (+ methods) to find return type
                selectors = [p.selector for p in expr.parts if p.selector]
                sel = '_'.join(selectors) if selectors else ''
                if sel in ('init',) or not sel:
                    return name  # constructor always returns the class
                cls_decl = self.classes[name]
                def _iter_methods_s(members):
                    for m in members:
                        if isinstance(m, MethodDecl):
                            yield m
                        elif isinstance(m, VisibilityBlock):
                            yield from _iter_methods_s(m.members)
                for method in _iter_methods_s(cls_decl.members):
                    method_sel = '_'.join(method.selector_parts) if method.selector_parts else ''
                    if method_sel == sel and method.return_type:
                        return method.return_type.name
                return name  # fallback: assume constructor
            if name in (getattr(self, 'enums', None) or {}):
                # an enum's own class method — `[Coin smallest]`
                sel = '_'.join(p.selector for p in expr.parts if p.selector)
                for method in (self.enums[name].methods or ()):
                    method_sel = '_'.join(method.selector_parts) if method.selector_parts else ''
                    if method_sel == sel and method.return_type:
                        return method.return_type.name
                return None
            # Console return types are served declaratively by the manifest
            # static-returns hook above (core.manifest.json Console selectors).
            # File class methods
            if name == "File":
                selectors = [p.selector for p in expr.parts if p.selector]
                sel = '_'.join(selectors) if selectors else ''
                if sel in ('readAll',):
                    return "String"
                if sel in ('exists', 'isDirectory'):
                    return "Bool"
                if sel in ('list',):
                    return "Array"
                if sel in ('modifiedTime', 'fileSize'):
                    return "Int"
                if sel in ('open', 'openForWriting', 'openForAppending'):
                    return "File"
                return None
            # OS class methods
            if name == "OS":
                selectors = [p.selector for p in expr.parts if p.selector]
                sel = '_'.join(selectors) if selectors else ''
                if sel in ('environment',):
                    return "String"  # actually optional<String>
                if sel in ('currentDirectory', 'execCapture'):
                    return "String"
                if sel in ('argsString',):
                    return "Array"
                if sel in ('args',):
                    return "Args"
                if sel in ('executablePath',):
                    return "String"
                if sel in ('exec',):
                    return "Int"
                if sel in ('sleepMs', 'after_do'):
                    return None  # void
                if sel in ('listDir',):
                    return "Array"
                if sel in ('isDirectory',):
                    return "Bool"
                if sel in ('fileSize',):
                    return "Int"
                return None
            # Path class methods
            if name == "Path":
                selectors = [p.selector for p in expr.parts if p.selector]
                sel = '_'.join(selectors) if selectors else ''
                if sel in ('join_with', 'basename', 'dirname', 'extension',
                           'stem', 'normalize', 'absolute'):
                    return "String"
                if sel in ('exists', 'isFile', 'isDirectory'):
                    return "Bool"
                return "String"
            # JSON class methods
            if name == "JSON":
                selectors = [p.selector for p in expr.parts if p.selector]
                sel = '_'.join(selectors) if selectors else ''
                if sel in ('parse',):
                    return "DataTree"
                if sel in ('stringify', 'stringify_indent'):
                    return "String"
                return None
            if name == "XML":
                selectors = [p.selector for p in expr.parts if p.selector]
                sel = '_'.join(selectors) if selectors else ''
                if sel in ('parse',):
                    return "DataTree"
                if sel in ('stringify',):
                    return "String"
            # Payload class methods
            if name == "Payload":
                selectors = [p.selector for p in expr.parts if p.selector]
                sel = '_'.join(selectors) if selectors else ''
                if sel in ('get', 'file'):
                    return "String"
                if sel == 'has':
                    return "Bool"
                return None
            if name == "ThemeRegistry":
                selectors = [p.selector for p in expr.parts if p.selector]
                sel = '_'.join(selectors) if selectors else ''
                if sel in ('styleFor', 'editingStyleFor'):
                    return "ComponentStyle"
                if sel in ('hasRole', 'hasEditingRole'):
                    return "Bool"
                return None
            # DataTree class methods
            if name == "DataTree":
                selectors = [p.selector for p in expr.parts if p.selector]
                sel = '_'.join(selectors) if selectors else ''
                if sel in ('init',):
                    return "DataTree"
                return None
            # Date class methods
            if name == "Date":
                selectors = [p.selector for p in expr.parts if p.selector]
                sel = '_'.join(selectors) if selectors else ''
                if sel in ('now', 'year_month_day', 'year_month_day_hour_minute_second'):
                    return "Date"
                if sel in ('parse_format',):
                    return "Date"  # actually optional<Date>
                return None
            # Duration class methods
            if name == "Duration":
                return "Duration"
            # StringBuilder class methods
            if name == "StringBuilder":
                return "StringBuilder"
            # HTTP class methods
            if name == "HTTP":
                return "HTTPResponse"
            # ControlBus static class methods
            # ControlBus static return types (subscriberCount / logCount -> Int,
            # recentLog -> Array) route via controlbus.manifest.json and are served
            # by the TypeRefExpr hook above; publish/subscribe/unsubscribe are void.
            # DB class methods
            # [DB open:] return type (DB) routes via sqlite.manifest.json,
            # served by the TypeRefExpr manifest hook earlier in this method.
        # Instance method return types for stdlib types
        recv_type = self._infer_type(expr.receiver)
        selectors = [p.selector for p in expr.parts if p.selector]
        sel = '_'.join(selectors) if selectors else ''
        # Menu handles: itemWithKey:/addItem: yield a live MenuItem; MenuItem
        # queries yield Bool/String. (mutators are void -> fall through to None.)
        if recv_type in ("MenuBar", "Menu") and sel == "itemWithKey":
            return "MenuItem"
        if recv_type == "Menu" and sel in ("addItem_itemKey", "addItem_itemKey_shortcut"):
            return "MenuItem"
        if recv_type == "MenuItem":
            if sel in ("isEnabled", "isChecked"):
                return "Bool"
            if sel in ("label", "itemKey"):
                return "String"
        if recv_type == "Array":
            # Migrated selectors (sorted/reversed/slice:length:/sliceFrom:to:/
            # contains:/equals:/join:/indexOf:) infer via the manifest hook below.
            # The HOFs and element-typed accessors stay — not manifest-routed.
            if sel == 'forEach':
                return None  # void
            if sel in ('any', 'all'):
                return "Bool"
            if sel in ('at', 'get', 'find', 'first', 'last'):
                # Element type, from the receiver variable's tracked element type.
                # find now returns the cast element (Elem), so it infers exactly
                # like at/get. first/last are the same element read in message form
                # (M1 : without them `[arr first]` had no inferred type, so
                # a borrowed object element passed as an argument was not pinned).
                elem_yeet, _typed = self._receiver_array_elem(expr.receiver)
                if elem_yeet:
                    return elem_yeet
        # Map.containsKey return type routes via core.manifest.json (Bool).
        # File instance-method return types (readLine / readLines / isOpen /
        # readAllBytes / readBytes / tell) route via os.manifest.json and are
        # served by the hook below. The static File factory keeps its own
        # return types above; instance readAll has no wired dispatch.
        # DB and DBRow instance-method return types route via
        # sqlite.manifest.json (served by the hook below).
        # get: on a DotAccess whose property declares an `element_type` in the
        # manifest slice -> that element type. Generalizes the former
        # MatchResult.matches special-case (now `matches` is morally `Array#Match`
        # via the slice) and also covers `Match.groups` (`Array#String`). The
        # MatchResult `matches` *message-form* return type is served by the
        # property consult after the routing hook below.
        if recv_type == "Array" and sel in ("get", "at"):
            # the same for a no-argument query that was a property (L2): [[r headers] at:0]
            if isinstance(expr.receiver, MessageSend) and len(expr.receiver.parts) == 1 \
                    and expr.receiver.parts[0].argument is None:
                _preg = getattr(self, "_bandolier", None)
                _parent = self._infer_type(expr.receiver.receiver) if _preg is not None else None
                if _parent:
                    _et = _preg.route_element_type(_parent.rstrip("?").split("::")[-1],
                                                   expr.receiver.parts[0].selector)
                    if _et:
                        return _et
        if recv_type == "Array" and sel == "get":
            if isinstance(expr.receiver, DotAccess):
                _preg = getattr(self, "_bandolier", None)
                if _preg is not None:
                    _parent = self._infer_type(expr.receiver.receiver)
                    if _parent:
                        _et = _preg.property_element_type(
                            _parent, expr.receiver.property_name)
                        if _et:
                            return _et
        # Map value type (B.5 / L3.7): `[m get:k]` on a typed Map (Map#V, or a local
        # bound to [Map initWithKeys:String withValues:V]) yields V. Without this the
        # type was unknown, so a local bound to it — capturable into a closure — had
        # no form for a lane rule to classify. Runs before the manifest hook, whose
        # Map.get: `returns` is the generic value placeholder.
        if recv_type == "Map" and sel == "get":
            _mv = self._receiver_map_value(expr.receiver)
            if _mv:
                return _mv
        # Bytes instance-method return types route via bytes.manifest.json and
        # are served by the hook below. The `length` property is handled in the
        # property-access path; the vestigial little-endian and bare-slice
        # selectors (no runtime method) were dropped.
        # ── Bandolier: declarative instance-method return types ────────────
        # Consulted AFTER the hardcoded recv_type ladder above (so nothing here
        # overrides an existing inference) and BEFORE the user-class lookup
        # below. As a stdlib type migrates, its hardcoded block above is removed
        # and inference for those selectors is served from here — the manifest's
        # `returns`. Mirrors the static-class hook earlier in this method. The
        # manifest also records void-returning mutators; those never produced an
        # inference before, so skip them to preserve the prior fall-through.
        _rreg = getattr(self, "_bandolier", None)
        if recv_type and _rreg is not None and _rreg.has_routing(recv_type):
            _rret = _rreg.return_type(recv_type, sel)
            if _rret and _rret != "void":
                return _rret
        # A property accessed in message form ([mr matches]) — consult the same
        # property slice the dot-access path uses so the bare-selector form
        # infers identically. (Replaces the former MatchResult `matches`->Array
        # special-case.) No-arg selectors only; a routed selector of the same
        # name would already have returned above.
        if recv_type and _rreg is not None:
            _pret = _rreg.property_return_type(recv_type, sel)
            if _pret:
                return _pret
        # User-class instance method return type lookup.
        # If the receiver's inferred type is a user-defined class, walk its
        # member list (including inherited ones) to find the declared return type.
        # Methods may be top-level members or nested inside VisibilityBlock wrappers.
        if recv_type and recv_type in self.classes:
            lookup_class = recv_type
            visited = set()
            while lookup_class and lookup_class not in visited:
                visited.add(lookup_class)
                cls_decl = self.classes.get(lookup_class)
                if cls_decl:
                    # Collect all MethodDecl nodes from members (direct + inside VisibilityBlocks)
                    def _iter_methods(members):
                        for m in members:
                            if isinstance(m, MethodDecl):
                                yield m
                            elif isinstance(m, VisibilityBlock):
                                yield from _iter_methods(m.members)
                    for method in _iter_methods(cls_decl.members):
                        method_sel = '_'.join(method.selector_parts) if method.selector_parts else ''
                        if method_sel == sel and method.return_type:
                            return method.return_type.name
                    lookup_class = cls_decl.superclass
                else:
                    break
        # An enum's own method: `[[coin next] cents]`
        # needs the type `[coin next]` returns, to send to it as a value.
        if recv_type and recv_type in (getattr(self, 'enums', None) or {}):
            for method in (self.enums[recv_type].methods or ()):
                method_sel = '_'.join(method.selector_parts) if method.selector_parts else ''
                if method_sel == sel and method.return_type:
                    return method.return_type.name
        # A send through a protocol-typed receiver has the protocol method's
        # declared return type (so `[[sender send:xs] toString]` resolves).
        _protos = getattr(self, 'protocols', None) or {}
        if recv_type and recv_type in _protos:
            for method in _protos[recv_type].methods:
                method_sel = '_'.join(method.selector_parts) if method.selector_parts else ''
                if method_sel == sel and method.return_type:
                    return method.return_type.name
        return None
    elif isinstance(expr, BinaryOp):
        if expr.op in ('==', '!=', '>', '<', '>=', '<='):
            return "Bool"
        if expr.op in ('&', '|', '^', '<<', '>>'):
            return "Int"
        if expr.op in ('&&', '||'):
            return "Bool"
        left_type = self._infer_type(expr.left)
        right_type = self._infer_type(expr.right)
        # Mixed Int / Float arithmetic is a Float (the Value operators and C++ promotion
        # both say so). Reporting the LEFT type made `(n + f) / 2` an Int division:
        # harmless on Values (div_slow_ sees the Float), a truncation once the operands
        # were raw (tranche 1, zip 17 — found by an `extend Int` probe, `(self + f) / 2`).
        if expr.op in ('+', '-', '*', '/', '%') and {left_type, right_type} == {"Int", "Float"}:
            return "Float"
        if left_type:
            return left_type
        return right_type
    elif isinstance(expr, UnaryOp):
        if expr.op == '!':
            return "Bool"
        return self._infer_type(expr.operand)
    elif isinstance(expr, OrExpr):
        # "x or default" — the result type is the type of the default (unwrapped)
        t = self._infer_type(expr.default)
        if t:
            return t
        return self._infer_type(expr.value)
    elif isinstance(expr, TernaryExpr):
        # ternary result type is the true branch type (both branches should match)
        t = self._infer_type(expr.true_val)
        if t:
            return t
        return self._infer_type(expr.false_val)
    return None

def _iter_property_decls(decl):
    """Every PropertyDecl of a class, including those inside visibility,
    `weak { }` and `strong { }` blocks (and a weak/strong block inside a
    visibility block). Missing the weak/strong ones made a property declared
    there untyped to codegen, so chained access on it (`self.inner.value`,
    `[[self.box label] endsWith:..]`) and locals assigned from it lost their
    type (issues 2.6, 2.20)."""
    for member in decl.members:
        if isinstance(member, PropertyDecl):
            yield member
        elif isinstance(member, (VisibilityBlock, WeakBlock, StrongBlock)):
            for m in member.members:
                if isinstance(m, PropertyDecl):
                    yield m
                elif isinstance(m, (WeakBlock, StrongBlock)):
                    for mm in m.members:
                        if isinstance(mm, PropertyDecl):
                            yield mm


def _find_property_decl(self, class_name: str, prop_name: str, inherit: bool = True):
    """The PropertyDecl named prop_name on class_name (or, with inherit, its
    nearest ancestor that declares it), else None."""
    visited = set()
    current = class_name
    while current and current not in visited:
        visited.add(current)
        if current not in self.classes:
            break
        decl = self.classes[current]
        for m in _iter_property_decls(decl):
            if m.name == prop_name:
                return m
        if not inherit:
            break
        current = decl.superclass
    return None


def _get_direct_property_type(self, class_name: str, prop_name: str) -> Optional[str]:
    """Look up a property declared directly on this class only — does not walk inheritance.
    Used for self. enforcement so inherited properties don't trigger false positives."""
    m = _find_property_decl(self, class_name, prop_name, inherit=False)
    return (m.type_annotation.name if m.type_annotation else None) if m else None

def _get_property_type(self, class_name: str, prop_name: str) -> Optional[str]:
    """Look up the Yeet type of a property on a class, walking the inheritance chain."""
    m = _find_property_decl(self, class_name, prop_name, inherit=True)
    return (m.type_annotation.name if m.type_annotation else None) if m else None

# ------------------------------------------------------------------
# Expressions
# ------------------------------------------------------------------


def _gen_expr_as_string_original(self, expr: Expression) -> str:
    """Generate an expression guaranteed to be a C++ std::string.

    Use this for function-argument positions where the callee has both
    a const std::string& overload and a bool overload — passing a bare
    string literal (const char*) would be ambiguous and resolve to bool.

    For StringLiteral: wraps in ::std::string("...").
    For everything else: delegates to gen_expr (already typed correctly).
    """
    if isinstance(expr, StringLiteral):
        # Re-use gen_expr to get the escaped literal, then wrap it
        return f'::std::string({self.gen_expr(expr)})'
    g = self.gen_expr(expr)
    if isinstance(expr, InterpolatedString):
        return g                                   # yeet_interpolate: already a std::string
    # A String slot is a Value, and its conversion to const std::string& is explicit
    #the `as_string` sink gets the boundary view, which converts — a heap
    # String by reference, an inline one by a copy that lives for the call. A std::string
    # expression (a `++` concat) passes through the view's std::string forms unchanged.
    if self._infer_type(expr) in ("String", None):
        return f"::Yeet::Core::yeet_arg_string({g})"
    return g


def _gen_expr_as_double_original(self, expr: Expression) -> str:
    """Generate an expression that must be of C++ type double.

    If the expression is an integer literal, emit it directly as a
    floating-point literal (14 → 14.0) rather than going through
    (double)(int64_t)14.  For all other expressions, let gen_expr()
    produce the value and cast it if needed — but only if the inferred
    type is Int; Float expressions are already double and need no cast.
    """
    if isinstance(expr, IntLiteral):
        # Emit as a float literal — no cast needed
        val = expr.value
        s = str(val)
        return s + '.0' if '.' not in s and 'e' not in s.lower() else s
    if isinstance(expr, FloatLiteral):
        return str(expr.value)
    # For other expressions, generate normally then cast only if Int-typed
    inner = self.gen_expr(expr)
    inferred = self._infer_type(expr)
    if inferred == 'Float':
        return inner          # already double
    if inferred == 'Int':
        return f"(double){inner}"
    # Unknown type — emit a cast to be safe
    return f"(double){inner}"

        
def _registry_declares_type(self, recv_type):
    """True when `recv_type` is a type a platform (or wad) manifest declares — an
    export with routing, properties or a type entry — and not one of the program's
    own classes, protocols or enums (those are checked against their declarations)."""
    if not recv_type or not isinstance(recv_type, str):
        return False
    t = recv_type.rstrip("?")
    base = t.split("::")[-1]
    # the program's own type of the same name wins (a class `Match` is the program's)
    if self._declares(t) or self._declares(base) or (t.startswith("::") and not t.startswith("::Yeet::")):
        return False
    if base in self.classes or base in self.protocols or base in self.enums:
        return False
    reg = getattr(self, "_bandolier", None)
    if reg is None or reg.is_enum(base):
        return False
    return base in reg.types or base in reg.routing or base in reg.properties


def _no_class_member(self, type_name, prop, expr):
    """`Type.name` on a platform type: refused, pointing at the class method when one has
    that name."""
    reg = getattr(self, "_bandolier", None)
    entry = (((getattr(reg, "routing", None) or {}).get(type_name) or {}).get(prop)
             or ((getattr(reg, "doc_only_routes", None) or {}).get(type_name) or {}).get(prop))
    consts = [k for k, c in ((getattr(reg, "doc_only_routes", None) or {}).get(type_name) or {}).items()
              if "{" not in c and ":" not in k]
    if entry:
        hint = f"'{prop}' is a class method: send it, [{type_name} {prop}…]"
    elif consts:
        hint = f"'{type_name}' publishes " + ", ".join(f"{type_name}.{k}" for k in consts)
    else:
        hint = (f"a platform type's surface is its manifest; '{type_name}' publishes no class-side "
                f"property — its class methods are sent ([{type_name} …])")
    return CodeGenError(f"'{type_name}' has no class property '{prop}'",
                        getattr(expr, "line", 0) or 0, getattr(expr, "col", 0) or 0, hint=hint)


def _no_property(self, recv_type, prop, expr):
    """Error for `x.prop` on a platform type that has no such property. (
    D6: it used to say "that property isn't routed by the Bytes manifest, so there's
    nothing to read". It now names what the type does have — and, when `prop` is one of
    the type's no-argument methods, the bracket form that reaches it.)"""
    reg = getattr(self, "_bandolier", None)
    props = reg.property_names(recv_type) if hasattr(reg, "property_names") else \
        sorted((getattr(reg, "properties", None) or {}).get(recv_type) or {})
    entry = ((getattr(reg, "routing", None) or {}).get(recv_type) or {}).get(prop)
    if entry is not None and "{0}" not in (entry.get("call") or ""):
        return CodeGenError(
            f"'{prop}' is a method of '{recv_type}', not a property",
            expr.line, expr.col, hint=f"send it: [x {prop}]")
    hint = None
    import difflib
    if props:
        near = difflib.get_close_matches(prop, props, n=3, cutoff=0.6)
        hint = ("did you mean " + " or ".join(f"'{n}'" for n in near) + "? — " if near else "") \
            + f"{recv_type} has: {', '.join(props)}"
    else:
        # no properties at all (L2: a type whose surface is queries): a near query, as a send
        queries = sorted(k for k, e in ((getattr(reg, "routing", None) or {}).get(recv_type) or {}).items()
                         if "_" not in k and "{0}" not in (e.get("call") or ""))
        near = difflib.get_close_matches(prop, queries, n=1, cutoff=0.6)
        if near:
            hint = f"did you mean '{near[0]}'? — a method, sent: [x {near[0]}]"
    return CodeGenError(f"'{recv_type}' has no property '{prop}'", expr.line, expr.col, hint=hint)


def _gen_expr_original(self, expr: Expression) -> str:
    """Original expression generation implementation."""
    if isinstance(expr, IntLiteral):
        # INT64_MIN can't be written as a bare C++ literal: -9223372036854775808 parses
        # as -(9223372036854775808), and that magnitude is not a valid signed literal
        #
        if expr.value == -9223372036854775808:
            return "(int64_t)(-9223372036854775807LL - 1)"
        if expr.value == 9223372036854775808:
            # Only as the operand of unary minus (-> INT64_MIN). A bare decimal of this
            # magnitude isn't a valid signed literal, so write it unsigned and let the
            # modular cast carry the bit pattern.
            return "(int64_t)9223372036854775808ULL"
        return f"(int64_t){expr.value}"
    elif isinstance(expr, FloatLiteral):
        return str(expr.value)
    elif isinstance(expr, StringLiteral):
        # Re-escape the string value for C++ output.
        # The lexer has already decoded escape sequences into real bytes,
        # so we need to turn them back into C++ escape sequences.
        s = expr.value
        out = []
        for ch in s:
            if ch == '\\':
                out.append('\\\\')
            elif ch == '"':
                out.append('\\\"')
            elif ch == '\n':
                out.append('\\n')
            elif ch == '\t':
                out.append('\\t')
            elif ch == '\r':
                out.append('\\r')
            elif ord(ch) < 32 or ord(ch) == 127:
                # ADV-§2 Med: emit non-printables as a 3-digit OCTAL escape, not \xNN.
                # A hex escape is greedy — "\x00" followed by a digit ('1') is reparsed
                # by g++ as \x001, a different byte. Octal escapes are capped at 3 digits.
                out.append(f'\\{ord(ch):03o}')
            elif 0xDC80 <= ord(ch) <= 0xDCFF:
                # a raw byte 0x80..0xFF from a \xNN / \NNN escape (the lexer
                # carries it as the surrogateescape char) — one octal escape, one byte.
                out.append(f'\\{ord(ch) - 0xDC00:03o}')
            else:
                out.append(ch)
        escaped = ''.join(out)
        # ADV-§2 Med: a literal containing a NUL would be truncated there by the
        # std::string(const char*) constructor, silently dropping everything after it.
        # Emit an explicit byte length in that case so the whole literal survives.
        if '\x00' in s:
            byte_len = len(s.encode('utf-8', 'surrogateescape'))
            return f'::std::string("{escaped}", {byte_len})'
        return f'"{escaped}"'
    elif isinstance(expr, InterpolatedString):
        # $"...{expr}..."  ->  ::std::string("lit") + yeet_to_string(expr) + ...
        # Literal chunks reuse the StringLiteral escaping above; each slot is
        # stringified at its static type via yeet_to_string (compile-checked —
        # an unstringifiable type is a compile error, never silent garbage).
        pieces = []
        for tag, node in expr.parts:
            if tag == 'lit':
                pieces.append(f'::std::string({self.gen_expr(node)})')
            else:  # 'expr'
                # A slot stringifies scalars (Int, Float, Bool, String), enums, and
                # optionals of those — never an object or a collection. Implicit
                # stringification of an object would mean a hidden call to whatever
                # that class's toString does, so a reader could not see code running
                # inside a literal; the conversion is written at the slot instead.
                # The rule was already enforced, by g++ (`no match for operator<<`);
                # this is the same rule, said in Yeet terms and before g++.
                _st = self._infer_type(node)
                _base = _st[:-1] if _st and _st.endswith('?') else _st
                if _base and (_base in self.classes and _base not in self.enums
                              or _base in ('Array', 'Map', 'Set')):
                    _how = ("[x toString] or [x describe] — the call is written, so the reader sees it run"
                            if _base in self.classes else
                            "join or count it first — e.g. [xs join:\", \"] or xs.count")
                    raise CodeGenError(
                        f"a '{_base}' cannot be put in an interpolated string: a slot stringifies "
                        f"Int, Float, Bool, String and enums (and their optionals), never an object "
                        f"or a collection, so no method runs implicitly inside a literal.",
                        getattr(node, 'line', None) or getattr(expr, 'line', None),
                        getattr(node, 'col', None) or getattr(expr, 'col', None),
                        hint=f"write the conversion you mean in the slot: {_how}")
                pieces.append(f'::Yeet::Core::yeet_to_string({self.gen_expr(node)})')
        if not pieces:
            return '::std::string()'
        if len(pieces) == 1:
            return pieces[0]
        # Audit (found while fixing B3): the pieces used to be joined with `+`, and
        # the operands of C++ `+` are UNSEQUENCED — g++ evaluated
        # $"{[s readLine]} {[s readLine]}" right-to-left, swapping the two lines.
        # A braced-init-list's elements are sequenced left to right ([dcl.init.list]/4),
        # so yeet_interpolate({...}) evaluates the slots in source order, which is
        # the only order a reader of the Yeet could expect.
        return '::Yeet::Core::yeet_interpolate({' + ', '.join(pieces) + '})'
    elif isinstance(expr, BoolLiteral):
        return "true" if expr.value else "false"
    elif isinstance(expr, NullLiteral):
        # For nullable value-type returns (String?, Int?, Float?, Bool?, an
        # optional enum / Bytes / Date — anything that maps to ::std::optional<T>),
        # emit ::std::nullopt instead of nullptr.
        #
        # which spelling a `null` needs depends on
        # where THAT null stands, not on the method around it. This branch used to
        # ask only "does the enclosing method return a nullable value type?" — so in
        # a `Bytes?` method EVERY null became nullopt, including `r != null` and
        # `self.reader = null` on an object (a shared_ptr): g++ then failed with
        # "no match for operator!= (… and std::nullopt_t)" on code `yeet check`
        # had passed. The statement that owns a null in a value-optional position
        # (a `return`, a declaration with a value-optional type) marks it with
        # _mark_nullopt_nulls; direct `x = null` / `x == null` / argument forms have
        # their own handling before they reach here. Everything else is a pointer.
        _spelt = getattr(self, '_nullopt_null_ids', None)
        if _spelt and id(expr) in _spelt:
            return _spelt[id(expr)]
        return "nullptr"
    elif isinstance(expr, IdentifierExpr):
        # B.4 (L3.6): a Do block is ephemeral — it may ONLY be invoked in the same
        # method ([h invoke] / [h invoke:v]). Any other appearance as a value — as a
        # message argument, a return value, an array element, an interpolation slot —
        # would let the block (a by-reference lambda bound to this frame) outlive it.
        # The invoke receiver is allowed through via `_do_invoke_recv` (set around the
        # receiver in gen_message_send); capture via with:<...> is rejected in
        # gen_closure; assignment is rejected in gen_statement.
        if (expr.name in getattr(self, '_do_params', ())
                and not getattr(self, '_do_invoke_recv', False)):
            raise CodeGenError(
                f"'{expr.name}' is a Do block — ephemeral, so it can only be invoked "
                f"in this method ([{expr.name} invoke] or [{expr.name} invoke:value]), "
                f"not captured, stored, returned, or passed as a value.",
                getattr(expr, 'line', None), getattr(expr, 'col', None))
        # A class constant is named through its class (Shape.SIDES), in instance
        # and class methods alike.
        _check_bare_class_const(self, expr.name, expr)
        # Enforce self. qualification for instance property access
        if (self.current_class
                and not self.current_method_is_class_method
                and self._get_property_type(self.current_class, expr.name) is not None
                and expr.name not in self._var_types):
            raise CodeGenError(
                f"Instance property '{expr.name}' must be accessed as 'self.{expr.name}'.",
                getattr(expr, 'line', None), getattr(expr, 'col', None)
            )
        # null_safety (follow-up 4): a value optional (`String? s`) proven non-null
        # reads as its value — `(*s)` has the value type's C++ type (::std::string),
        # so `[s length]`, `String t = s;`, `s + 1` all compile. The binding itself
        # (an assignment target) stays the optional.
        if (expr.name in self._narrowed_nonnull and expr.name in self._value_opt_storage
                and getattr(self, '_assign_target_node', None) is not expr):
            # Onevalue phase 2: a nullable primitive / enum is a Value, read as its
            # type (`n.unbox<int64_t>()`); a nullable native value struct is still an
            # optional<T>, read as `(*b)`.
            _vt = self._var_types.get(expr.name)
            if self.nullable_boxes_as_value(_vt):
                return self.value_narrowed_read(expr.name, _vt)
            return f"(*{expr.name})"
        self._check_declared_name(expr)          # P2-17: an undeclared name is a Yeet error
        return expr.name
    elif isinstance(expr, SelfExpr):
        if getattr(self, '_ext_self', None):
            return self._ext_self
        if self.current_method_is_class_method and self.current_class:
            return self.current_class
        if self.current_class in self.enums:
            return "(*this)"                    # an enum is a value: `self` is the value, not a pointer
        return "this"
    elif isinstance(expr, SuperExpr):
        # super as a standalone expression — rare but valid, emits parent class name
        if self.current_class and self.current_class in self.classes:
            parent = self.classes[self.current_class].superclass
            if parent:
                return parent
        return "/* super: no parent */"
    elif isinstance(expr, TypeRefExpr):
        # A bare class-constant name (`SIDES`) that a class of the same spelling
        # does not exist for: it is the constant missing its class, not a type.
        _check_bare_class_const(self, expr.name, expr)
        # A registry type in full (imports D13, step 3-6b); the program's own
        # type as written.
        return self._cpp_name(expr.name)
    elif isinstance(expr, DotAccess):
        return self.gen_dot_access(expr)
    elif isinstance(expr, BinaryOp):
        # Idiom warning (Y-STYLE): `x == true` / `x == false` is a redundant boolean
        # comparison — the expression (or its negation) says the same thing. Legal and
        # correct, so a warning, not an error. Guarded to an explicit Bool literal operand.
        if expr.op in ("==", "!=") and (isinstance(expr.left, BoolLiteral) or isinstance(expr.right, BoolLiteral)):
            _bl = expr.left if isinstance(expr.left, BoolLiteral) else expr.right
            _bv = bool(_bl.value)
            _lit = "true" if _bv else "false"
            # `== true` / `!= false` -> the expression; `== false` / `!= true` -> its negation
            _plain = (_bv == (expr.op == "=="))
            _suggest = "the expression alone" if _plain else "its negation (`!…`)"
            self._warn(getattr(expr, "line", None),
                       f"redundant comparison `{expr.op} {_lit}`",
                       hint=f"drop it and use {_suggest}.")
        # A bare name that is no value in scope names a type (resolve_names.py). A type is
        # not an operand: `Int x = Thing + 1;` used to reach the C++ compiler ("expected
        # primary-expression before '+'").
        for _side in (expr.left, expr.right):
            if isinstance(_side, TypeRefExpr):
                _tn = yeet_text(_side.name)
                raise CodeGenError(
                    f"'{_tn}' is a type, not a value: '{expr.op}' needs a value on each side.",
                    getattr(_side, 'line', None) or getattr(expr, 'line', None),
                    getattr(_side, 'col', None) or getattr(expr, 'col', None),
                    hint=f"use an instance ([{_tn} init…]), or one of its constants or cases ({_tn}.NAME)")
        # C++ leaves a binary operator's operands unsequenced (g++
        # evaluates right-to-left), and Yeet lowers most operators to helper CALLS
        # (yeet_int_sub, string +, …) which inherit that. So `[a m] - [b m]` and
        # `[a text] ++ [b text]` ran right operand first. When BOTH operands have an
        # observable side effect, bind them left-to-right into temporaries and re-emit the
        # operator over those temps. Short-circuit operators (&&, ||) and `??` are NOT in
        # the allow-list — their right operand must stay conditionally evaluated. The temps
        # carry the operands' inferred Yeet types (via _var_types) so operator routing is
        # unchanged. A null-literal operand is pure and excluded.
        _ORDER_OPS = ('+', '-', '*', '/', '%', '<<', '>>', '&', '|', '^', '++',
                      '<', '>', '<=', '>=', '==', '!=')
        if (expr.op in _ORDER_OPS
                and not isinstance(expr.left, NullLiteral) and not isinstance(expr.right, NullLiteral)
                and _binop_operand_impure(expr.left) and _binop_operand_impure(expr.right)):
            _l = self.gen_expr(expr.left)
            _r = self.gen_expr(expr.right)
            _lt = self._infer_type(expr.left); _rt = self._infer_type(expr.right)
            _ln = self._expr_is_nullable(expr.left); _rn = self._expr_is_nullable(expr.right)
            _st = dict(self._var_types); _sn = dict(self._var_nullable)
            self._var_types['__yeet_bl'] = _lt or ''; self._var_types['__yeet_br'] = _rt or ''
            self._var_nullable['__yeet_bl'] = _ln; self._var_nullable['__yeet_br'] = _rn
            try:
                _ph = BinaryOp(left=IdentifierExpr(name='__yeet_bl', line=expr.line, col=expr.col),
                               op=expr.op,
                               right=IdentifierExpr(name='__yeet_br', line=expr.line, col=expr.col),
                               line=expr.line, col=expr.col)
                _inner = self.gen_expr(_ph)
            finally:
                self._var_types = _st; self._var_nullable = _sn
            # One expression, operands in order (see ::Yeet::Core::yeet_ordered): bound
            # in separate statements, an operand that is a reference into a temporary —
            # `[self worker].prefix ++ [self name]` — dangled before the operator ran.
            return ("::Yeet::Core::yeet_ordered{" + _l + ", " + _r + "}.call([&](auto&& __yeet_bl, auto&& __yeet_br)"
                    " -> decltype(auto) { return " + _inner + "; })")
        # An enum whose cases carry values has no `==` (or ordering): its cases are told
        # apart by `match` (gen_enum emits the operators only for a bare-case enum). The
        # comparison used to reach the C++ compiler ("no match for 'operator!='").
        if expr.op in ("==", "!=", "<", ">", "<=", ">=") \
                and not isinstance(expr.left, NullLiteral) and not isinstance(expr.right, NullLiteral):
            for _side in (expr.left, expr.right):
                try:
                    _et = (self._infer_type(_side) or "").rstrip("?")
                except CodeGenError:
                    _et = ""
                _ed = self.enums.get(_et)
                if _ed is not None and any(c.associated_values for c in _ed.cases):
                    _en = yeet_text(_et)
                    raise CodeGenError(
                        f"'{_en}' has cases that carry values, so two of them cannot be compared "
                        f"with '{expr.op}'.",
                        getattr(expr, 'line', None), getattr(expr, 'col', None),
                        hint=f"tell its cases apart with match: match x {{ {_en}.{_ed.cases[0].name} : {{ … }} … }}")
        # == / != between two DIFFERENT enum types compiled to a C++
        # comparison g++ rejected ("no match for 'operator=='"). Values of two distinct
        # enum types are never equal; say so in Yeet terms instead.
        if expr.op in ("==", "!=") \
                and not isinstance(expr.left, NullLiteral) and not isinstance(expr.right, NullLiteral):
            try:
                _lte = (self._infer_type(expr.left) or "").rstrip("?")
                _rte = (self._infer_type(expr.right) or "").rstrip("?")
            except CodeGenError:
                _lte = _rte = ""
            if _lte in self.enums and _rte in self.enums and _lte != _rte:
                raise CodeGenError(
                    f"'{yeet_text(_lte)}' and '{yeet_text(_rte)}' are different enums, so they "
                    f"cannot be compared with '{expr.op}'.",
                    getattr(expr, 'line', None), getattr(expr, 'col', None),
                    hint="values of two different enum types are never equal")

        # Catch null comparisons against value types before they reach C++
        # (_VALUE_TYPES is the module-level primitive set, shared with the copy/weak gate)
        # Pointer/reference types — comparisons must use nullptr, never nullopt
        _PTR_TYPES = {"DBRow", "MySQLRow", "Socket"}
        # null_safety (follow-up 4): `x == null` / `x != null` on a VALUE optional —
        # a `String?` / `Int?` / optional-enum binding (::std::optional storage), or
        # a send / property that yields one — is `has_value()`. Narrowing (B-2) then
        # treats `x != null` like any null check, and a narrowed read is `(*x)`.
        # A plain value (`String s`) compared to null is still the error below.
        if expr.op in ("==", "!=") and (isinstance(expr.right, NullLiteral) or isinstance(expr.left, NullLiteral)) \
                and not (isinstance(expr.right, NullLiteral) and isinstance(expr.left, NullLiteral)):
            _val = expr.left if isinstance(expr.right, NullLiteral) else expr.right
            _vt = self._infer_type(_val)
            if _vt in _VALUE_TYPES or self._is_enum_type(_vt):
                if isinstance(_val, IdentifierExpr) and self._is_value_optional(_val.name):
                    _has = f"{_val.name}.has_value()"
                elif not isinstance(_val, IdentifierExpr) and self._expr_is_nullable(_val):
                    _has = f"({self.gen_expr(_val)}).has_value()"
                else:
                    _has = None
                if _has is not None:
                    return f"({_has})" if expr.op == "!=" else f"(!{_has})"
        if expr.op in ("==", "!=") and isinstance(expr.right, NullLiteral):
            ltype = self._infer_type(expr.left)
            if ltype in _VALUE_TYPES:
                raise CodeGenError(
                    f"Cannot compare '{ltype}' to null — it is a value type, not a reference. "
                    f"Use optional type '{ltype}?' if you need a nullable value.",
                    expr.line if hasattr(expr, 'line') else 0,
                    expr.col if hasattr(expr, 'col') else 0)
            if ltype in _PTR_TYPES:
                left = self.gen_expr(expr.left)
                return f"({left} {expr.op} nullptr)"
        if expr.op in ("==", "!=") and isinstance(expr.left, NullLiteral):
            rtype = self._infer_type(expr.right)
            if rtype in _VALUE_TYPES:
                raise CodeGenError(
                    f"Cannot compare '{rtype}' to null — it is a value type, not a reference. "
                    f"Use optional type '{rtype}?' if you need a nullable value.",
                    expr.line if hasattr(expr, 'line') else 0,
                    expr.col if hasattr(expr, 'col') else 0)
            if rtype in _PTR_TYPES:
                right = self.gen_expr(expr.right)
                return f"(nullptr {expr.op} {right})"
        if expr.op in ('&&', '||'):
            self._check_optional_bool(expr.left, expr, f"the left operand of `{expr.op}`")
            self._check_optional_bool(expr.right, expr, f"the right operand of `{expr.op}`")
        # Audit (found during C1): an optional in arithmetic reached g++ — `a + 1` with
        # `Int? a` was "cannot convert 'long int?' to 'Int'", `f - 1.5` with `Float? f`
        # "no match for 'operator-'" — and an optional in an ORDERING comparison compiled
        # silently (std::optional orders nullopt below everything, so `a > 2` was false
        # for a null a, with no word said). Only `==`/`!=` (`a == 3` is "present and 3",
        # `a == null` is the presence test) and `??` take an optional operand. Everything
        # that needs a value says so here, in Yeet terms, with the two ways to get one.
        if expr.op in ('+', '-', '*', '/', '%', '<<', '>>', '&', '|', '^', '++', '<', '>', '<=', '>='):
            for _side, _opnd in (("left", expr.left), ("right", expr.right)):
                if self._expr_is_nullable(_opnd) and not isinstance(_opnd, NullLiteral):
                    _what = "compare" if expr.op in ('<', '>', '<=', '>=') else ("join" if expr.op == '++' else "do arithmetic on")
                    _name = _opnd.name if isinstance(_opnd, IdentifierExpr) else "this operand"
                    _why = self._why_nullable(_opnd)
                    raise CodeGenError(
                        f"the {_side} operand of `{expr.op}` may be null" + (f" ({_why})" if _why else "") +
                        f": `{expr.op}` needs a value, and null is not one. Yeet does not {_what} an optional.",
                        getattr(expr, 'line', None), getattr(expr, 'col', None),
                        hint=f"give it a default — ({_name} ?? <value>) {expr.op} … — or guard first:  "
                             f"if ({_name} != null) {{ … }}  /  guard ({_name} != null) else {{ … }}")
        # `+` is arithmetic, and only arithmetic.
        # String concatenation has its own operator, `++`, precisely so that nobody
        # reads `"a" + "b"` and concludes that objects in general can be added. The
        # lowering happened to accept `+` on two Strings (C++'s operator+); it is now
        # an error with the spelling in the hint. Checked when either operand is known
        # to be a String (a literal, an interpolation, or an inferred String).
        # Owner decision (after tranche 1 session 2b): the operator shapes on
        # which a raw scalar and a Value disagreed are compile errors, not runtime ones.
        # Each was a runtime type error (or a quiet oddity) before, so no valid program
        # is lost; the raw carriers can then compute on them without a divergence.
        _lt_k = self._infer_type(expr.left) if not self._expr_is_nullable(expr.left) else None
        _rt_k = self._infer_type(expr.right) if not self._expr_is_nullable(expr.right) else None
        if expr.op in ('&&', '||'):
            self._check_truth_value(expr.left, expr, f"the left operand of `{expr.op}`")
            self._check_truth_value(expr.right, expr, f"the right operand of `{expr.op}`")
        elif expr.op in ('+', '-', '*', '/', '%', '<<', '>>', '&', '|', '^', '<', '>', '<=', '>=') \
                and 'Bool' in (_lt_k, _rt_k):
            _side = "left" if _lt_k == 'Bool' else "right"
            _what = "compare" if expr.op in ('<', '>', '<=', '>=') else "do arithmetic on"
            raise CodeGenError(
                f"the {_side} operand of `{expr.op}` is a Bool: Yeet does not {_what} a Bool",
                getattr(expr, 'line', None), getattr(expr, 'col', None),
                hint="a Bool is true or false, not 0 or 1 — test it (`if (b)`), or write the number you mean: (b ? 1 : 0)")
        elif expr.op in ('<<', '>>', '&', '|', '^') and 'Float' in (_lt_k, _rt_k):
            _side = "left" if _lt_k == 'Float' else "right"
            raise CodeGenError(
                f"the {_side} operand of `{expr.op}` is a Float: shifts and bitwise operators take Ints",
                getattr(expr, 'line', None), getattr(expr, 'col', None),
                hint="convert first — [x toInt] or [x rounded] — if an integer is what you mean")
        elif expr.op in ('==', '!=') and {_lt_k, _rt_k} in ({'Bool', 'Int'}, {'Bool', 'Float'}):
            raise CodeGenError(
                f"`{expr.op}` between a Bool and {'an Int' if 'Int' in (_lt_k, _rt_k) else 'a Float'}: they are never equal, so this test says nothing",
                getattr(expr, 'line', None), getattr(expr, 'col', None),
                hint="compare like with like: (n != 0) against the Bool, or (b ? 1 : 0) against the number")
        if expr.op == '+':
            _lt = 'String' if isinstance(expr.left, (StringLiteral, InterpolatedString)) else self._infer_type(expr.left)
            _rt = 'String' if isinstance(expr.right, (StringLiteral, InterpolatedString)) else self._infer_type(expr.right)
            if _lt == 'String' or _rt == 'String':
                raise CodeGenError(
                    f"'+' is arithmetic; it does not join Strings (left operand is "
                    f"'{_lt or '?'}', right is '{_rt or '?'}'). Strings are joined with '++'.",
                    getattr(expr, 'line', None), getattr(expr, 'col', None),
                    hint="write  a ++ b  — and [n toString] or $\"{n}\" to put a number in a String")
        left  = self.gen_expr(expr.left)
        # Short-circuit narrowing: in `a != null && a > 2` the right operand runs only
        # when the left held, so `a` is non-null there (and `a == null || a > 2`
        # likewise, when the left was false). The same proof the if-statement uses.
        if expr.op in ('&&', '||'):
            _nn_save = set(self._narrowed_nonnull)
            self._narrowed_nonnull |= (self._nonnull_when_true(expr.left) if expr.op == '&&'
                                       else self._nonnull_when_false(expr.left))
            try:
                right = self.gen_expr(expr.right)
            finally:
                self._narrowed_nonnull = _nn_save
        else:
            right = self.gen_expr(expr.right)
        # Integer division guard — emit yeet_int_divide to catch divide-by-zero
        # as a catchable Exception rather than SIGFPE. Only applies when we can
        # confirm the left operand is Int; Float / Float keeps IEEE 754 semantics.
        # Session 2b: a Float on the RIGHT keeps the Float form too. With a raw int64_t
        # left and a raw double right, yeet_int_divide(int64_t, int64_t) would be the
        # best overload and truncate the divisor; a Value pair never had that problem.
        # So the Int routes need the left Int and the right not Float; `Int / Float` is
        # the plain operator (double division raw, div_slow_ boxed — IEEE either way).
        if expr.op == '/':
            left_type = self._infer_type(expr.left)
            if left_type == 'Int' and self._infer_type(expr.right) != 'Float':
                return f"::Yeet::Core::yeet_int_divide({left}, {right})"
        # `%` by zero was a raw C++ `%` — SIGFPE, which no Yeet catch
        # can take — while `/` by zero threw. Route it through yeet_int_remainder,
        # which keeps C++'s truncated-division sign (the `%` operator's documented
        # semantics; `mod:` is the floored form) and throws on a zero divisor.
        # A Float operand on either side goes to yeet_float_remainder (fmod): a raw
        # double has no C++ `%` (session 2b), and the boxed form is the same fmod.
        if expr.op == '%':
            left_type = self._infer_type(expr.left)
            right_type = self._infer_type(expr.right)
            if left_type == 'Float' or right_type == 'Float':
                return f"::Yeet::Core::yeet_float_remainder({left}, {right})"
            if left_type == 'Int':
                return f"::Yeet::Core::yeet_int_remainder({left}, {right})"
        # Int `+ - *` throw a catchable
        # Exception on overflow instead of wrapping under -fwrapv; `<< >>` throw on
        # a count outside 0…63 instead of C++ undefined behaviour. Routed only when
        # the operand types are known to be Int — Float and mixed arithmetic keep
        # C++ promotion, and anything inference cannot type still wraps (defined
        # by -fwrapv) rather than trapping.
        # Inside `unchecked { }` the same five operators take their wrapping forms
        # (gen_unchecked); the operand-typing rule is identical.
        _wrap = "_wrapping" if getattr(self, '_unchecked_depth', 0) > 0 else ""
        if expr.op in ('+', '-', '*'):
            if self._infer_type(expr.left) == 'Int' and self._infer_type(expr.right) == 'Int':
                fn = {'+': 'yeet_int_add', '-': 'yeet_int_sub', '*': 'yeet_int_mul'}[expr.op]
                return f"::Yeet::Core::{fn}{_wrap}({left}, {right})"
        if expr.op in ('<<', '>>'):
            if self._infer_type(expr.left) == 'Int':
                fn = 'yeet_int_shl' if expr.op == '<<' else 'yeet_int_shr'
                return f"::Yeet::Core::{fn}{_wrap}({left}, {right})"
        # String concatenation: "a" ++ "b" emits const char* + const char*
        # which has no operator+. Ensure at least one side is ::std::string.
        if expr.op == '++':
            left_is_str  = isinstance(expr.left,  StringLiteral)
            right_is_str = isinstance(expr.right, StringLiteral)
            if left_is_str and right_is_str:
                # Both literals — wrap left
                left = f'::std::string({left})'
            elif left_is_str:
                # Left is literal, right is already a string expr
                left = f'::std::string({left})'
            elif right_is_str:
                # Right is literal, left is already a string expr — fine as-is
                pass
        # ++ is string concatenation — maps to + in C++
        op_map = {'++': '+'}
        cpp_op = op_map.get(expr.op, expr.op)
        return f"({left} {cpp_op} {right})"
    elif isinstance(expr, UnaryOp):
        if isinstance(expr.operand, TypeRefExpr):
            _tn = yeet_text(expr.operand.name)
            raise CodeGenError(
                f"'{_tn}' is a type, not a value: '{expr.op}' needs a value.",
                getattr(expr, 'line', None), getattr(expr, 'col', None),
                hint=f"use an instance ([{_tn} init…]), or one of its constants or cases ({_tn}.NAME)")
        if expr.op == '!':
            self._check_optional_bool(expr.operand, expr, "the operand of `!`")
            self._check_truth_value(expr.operand, expr, "the operand of `!`")
        elif expr.op in ('-', '~') and not self._expr_is_nullable(expr.operand) \
                and self._infer_type(expr.operand) == 'Bool':
            raise CodeGenError(                       # a Bool is not a number
                f"the operand of unary `{expr.op}` is a Bool: Yeet does not do arithmetic on a Bool",
                getattr(expr, 'line', None), getattr(expr, 'col', None),
                hint="`!b` negates a Bool; (b ? 1 : 0) is the number you may mean")
        elif expr.op == '~' and not self._expr_is_nullable(expr.operand) and self._infer_type(expr.operand) == 'Float':
            raise CodeGenError(
                "the operand of `~` is a Float: bitwise operators take Ints",
                getattr(expr, 'line', None), getattr(expr, 'col', None),
                hint="convert first — [x toInt] or [x rounded] — if an integer is what you mean")
        elif expr.op in ('-', '~') and self._expr_is_nullable(expr.operand) and not isinstance(expr.operand, NullLiteral):
            _name = expr.operand.name if isinstance(expr.operand, IdentifierExpr) else "this operand"
            _why = self._why_nullable(expr.operand)
            raise CodeGenError(
                f"the operand of unary `{expr.op}` may be null" + (f" ({_why})" if _why else "") +
                f": `{expr.op}` needs a value, and null is not one.",
                getattr(expr, 'line', None), getattr(expr, 'col', None),
                hint=f"give it a default — {expr.op}({_name} ?? <value>) — or guard first:  if ({_name} != null) {{ … }}")
        operand = self.gen_expr(expr.operand)
        # -INT64_MIN overflows; throw like the binary operators do. A
        # negative literal stays a literal.
        if expr.op == '-' and not isinstance(expr.operand, IntLiteral) and self._infer_type(expr.operand) == 'Int':
            _wrap = "_wrapping" if getattr(self, '_unchecked_depth', 0) > 0 else ""
            return f"::Yeet::Core::yeet_int_negate{_wrap}({operand})"
        return f"({expr.op}{operand})"
    elif isinstance(expr, ArrayLiteral):
        if not expr.elements:
            # Empty Array<Int> that converts to an empty Array of any element
            # type (yeet_core.h; issue 2.22).
            return "::Yeet::Core::YeetEmptyArray()"
        # row4: a HETEROGENEOUS literal (elements of two or
        # more distinct value kinds, e.g. @[1, "two", 3.5, true]) has no single
        # typed vector. It is an untyped Array, so lower it to vector<Value> and
        # let each element box through Value's implicit constructors. Previously
        # this fell into the string-literal branch below and reached g++ as a
        # `vector<std::string>` deduction error (one of this finding's rows).
        # "Distinct" ignores elements whose type can't be inferred (None), so a
        # partially-typed literal keeps its existing lowering.
        _concrete = {self._infer_type(e) for e in expr.elements}
        _concrete.discard(None)
        if len(_concrete) > 1:
            _parts = []
            for e in expr.elements:
                if isinstance(e, StringLiteral):
                    _parts.append(self.gen_expr_as_string(e))   # std::string -> Value
                else:
                    _parts.append(self.gen_expr(e))
            return f"::std::vector<::Yeet::Core::Value>({{{', '.join(_parts)}}})"
        # If any element is a string literal, wrap ALL elements as std::string
        # to avoid deduction conflicts between const char* and std::string.
        has_str_literal = any(isinstance(e, StringLiteral) for e in expr.elements)
        if has_str_literal:
            # Use gen_expr_as_string for literals; for non-literals infer type
            parts_cpp = []
            for e in expr.elements:
                if isinstance(e, StringLiteral):
                    parts_cpp.append(self.gen_expr_as_string(e))
                else:
                    inferred = self._infer_type(e)
                    if inferred == 'String' or inferred is None:
                        # A String element is a Value (phase 3); this literal is a
                        # vector<std::string> (D7), so copy the bytes out
                        # (yeet_std_string) rather than take the by-reference view,
                        # which would promote an inline Value to a block per element.
                        parts_cpp.append(f"::Yeet::Core::yeet_std_string({self.gen_expr(e)})")
                    else:
                        parts_cpp.append(self.gen_expr(e))
            elements = ", ".join(parts_cpp)
            return f"::std::vector<::std::string>({{{elements}}})"
        else:
            elements = ", ".join(self.gen_expr(e) for e in expr.elements)
        # A literal whose elements are all one primitive is that primitive's typed vector
        # (D7). Before phase 5 class-template deduction found that from the raw int64_t /
        # double / bool elements; now they are Values, so it is named (the elements
        # convert at the brace), and an untyped `Array` of such a literal is what it was.
        _elem_types = {self._infer_type(e) for e in expr.elements}
        if len(_elem_types) == 1:
            _et = next(iter(_elem_types))
            if _et in ("Int", "Float", "Bool"):
                return f"::std::vector<{self._stdlib_type_to_cpp(_et)}>({{{elements}}})"
            if _et == "String":
                # ADV follow-up: elements are all String-typed but none is a string
                # *literal* (e.g. @[a, b] of String variables/params), so the
                # has_str_literal branch above didn't fire. Each String is a Value;
                # copy its bytes out so the result is vector<std::string> (D7), not
                # vector<Value> — which would not convert to a declared Array#String
                # argument or return. Mirrors the has_str_literal coercion.
                _parts = ", ".join(f"::Yeet::Core::yeet_std_string({self.gen_expr(e)})"
                                   for e in expr.elements)
                return f"::std::vector<::std::string>({{{_parts}}})"
        return f"::std::vector({{{elements}}})"
    elif isinstance(expr, DataTreeLiteral):
        return _gen_datatree_literal(self, expr)
    elif isinstance(expr, EnumLiteral):
        return self.gen_enum_literal(expr)
    elif isinstance(expr, OrExpr):
        val = self.gen_expr(expr.value)
        default = self.gen_expr(expr.default)
        # Harden ?? : string-literal default → std::string (avoid std::any boxing).
        if isinstance(expr.default, StringLiteral):
            default = f"::std::string({default})"
        # Onevalue phase 2: when the left is a nullable primitive / enum whose type is
        # known, the result has THAT type (`Float? f; f ?? 0` is a Float), so name it:
        # yeet_or_as<R> works on a Value and on an optional<T> alike. Otherwise the
        # ladder decides from the operands as before.
        # A NARROWED left (`Float? f = 2.5; f ?? 0`) reads as its plain value, and
        # yeet_or_as<R> has an identity rung for that; the old ladder let such a pair
        # fall through to the std::any rung, which returned the DEFAULT for a present
        # value whose type differed from the default's (`f ?? 0` was 0 for f = 2.5).
        _lt = self._infer_type(expr.value)
        if self.nullable_boxes_as_value(_lt):
            return f"::Yeet::Core::yeet_or_as<{self.value_unbox_cpp(_lt)}>({val}, {default})"
        return f"::Yeet::Core::yeet_or({val}, {default})"
    elif isinstance(expr, TernaryExpr):
        self._check_optional_condition(expr.condition, expr)
        cond      = self.gen_expr(expr.condition)
        # `a != null ? a + 1 : 0` — each branch is narrowed by the condition, as an
        # if/else would be.
        _nn_save_t = set(self._narrowed_nonnull)
        self._narrowed_nonnull |= self._nonnull_when_true(expr.condition)
        try:
            true_val  = self.gen_expr(expr.true_val)
        finally:
            self._narrowed_nonnull = _nn_save_t
        self._narrowed_nonnull |= self._nonnull_when_false(expr.condition)
        try:
            false_val = self.gen_expr(expr.false_val)
        finally:
            self._narrowed_nonnull = _nn_save_t
        # a ternary whose branches have confidently incompatible types
        # (`c ? 1 : "two"` — Int vs String) compiled to a C++ conditional g++ rejected
        # ("operands to ?: have different types"). Reject it in Yeet. _assignable is True
        # whenever unsure, so this fires only on a certain mismatch — Int/Float,
        # subclass/base, protocol, nullable, and any unknown type all pass.
        _tbt = self._infer_type(expr.true_val)
        _fbt = self._infer_type(expr.false_val)
        if (_tbt and _fbt and not self._assignable(_tbt, _fbt)
                and not self._assignable(_fbt, _tbt)):
            raise CodeGenError(
                f"the two branches of this `? :` have incompatible types "
                f"({yeet_text(_tbt.rstrip('?'))} and {yeet_text(_fbt.rstrip('?'))}).",
                getattr(expr, "line", None), getattr(expr, "col", None),
                hint="both branches of a conditional must produce the same kind of value")
        # A string-literal branch is a ::std::string, not a bare `const char*`: `c ? "#" : "."` as a
        # message argument otherwise resolves to an overload a pointer converts to first — StringBuilder
        # `append(bool)` printed "true" per cell.
        # A String-typed branch is a Value now, so the two arms must agree on Value: a literal
        # arm is boxed and the other arm passes through `yeet_as_value` (a Value by reference, a
        # native's std::string boxed) — Value and std::string each convert to the other, so
        # `c ? ("@" ++ v) : ""` was ambiguous.
        # Phase 5 widens it to every primitive: `c ? n / 2 : 0` is a Value against an int
        # literal, ambiguous the same way (found by the Life demo). Two literal arms keep
        # their raw spelling; any arm that is or infers to a primitive beside another such
        # arm sends both through yeet_as_value.
        # A ternary that yields a value-optional and has a `null` arm: both arms are
        # converted to the optional's type (see _mark_nullopt_nulls).
        _opt_t = (getattr(self, '_nullopt_ternaries', None) or {}).get(id(expr))
        if _opt_t:
            return f"({cond} ? {_opt_t}({true_val}) : {_opt_t}({false_val}))"
        _PRIM = ("Int", "Float", "Bool", "String")
        _LITS = (StringLiteral, IntLiteral, FloatLiteral, BoolLiteral)
        t_lit = isinstance(expr.true_val, StringLiteral)
        f_lit = isinstance(expr.false_val, StringLiteral)
        t_any_lit = isinstance(expr.true_val, _LITS)
        f_any_lit = isinstance(expr.false_val, _LITS)
        t_prim = t_any_lit or self._infer_type(expr.true_val) in _PRIM
        f_prim = f_any_lit or self._infer_type(expr.false_val) in _PRIM
        if t_prim and f_prim and not (t_any_lit and f_any_lit) \
                and not self._expr_is_nullable(expr.true_val) and not self._expr_is_nullable(expr.false_val):
            true_val  = f"::Yeet::Core::yeet_as_value({true_val})"
            false_val = f"::Yeet::Core::yeet_as_value({false_val})"
        else:
            if t_lit:
                true_val = f"::std::string({true_val})"
            if f_lit:
                false_val = f"::std::string({false_val})"
        return f"({cond} ? {true_val} : {false_val})"
    elif isinstance(expr, MessageSend):
        if getattr(expr, 'optional', False):
            return self._gen_optional_message_send(expr)
        return self.gen_message_send(expr)
    elif isinstance(expr, ClosureExpr):
        # a bare Do block value: its owner is an Invocation
        return gen_closure(self, expr, slot={"owner": "Invocation"})
    else:
        return f"/* TODO: {type(expr).__name__} */"


def _gen_datatree_literal(self, expr) -> str:
    """@{ "k": v, ... } (':' separator) -> a DataTree built via an IIFE."""
    stmts = []
    for pair in expr.pairs:
        key_node = pair.key
        value = pair.value
        k = self.gen_expr(key_node)
        vt = value.__class__.__name__
        if vt == 'DataTreeLiteral':
            stmts.append(f"__dt->_set_child({k}, {self.gen_expr(value)});")
        elif vt == 'ArrayLiteral':
            stmts.append(f"__dt->_set_child({k}, {_gen_datatree_array_branch(self, value)});")
        elif vt == 'NullLiteral':
            stmts.append(f"__dt->setNull({k});")
        elif vt == 'IntLiteral':
            stmts.append(f"__dt->setInt({k}, {self.gen_expr(value)});")
        elif vt == 'FloatLiteral':
            stmts.append(f"__dt->setFloat({k}, {self.gen_expr(value)});")
        elif vt == 'BoolLiteral':
            stmts.append(f"__dt->setBool({k}, {self.gen_expr(value)});")
        elif vt == 'StringLiteral':
            stmts.append(f"__dt->setString({k}, {self.gen_expr_as_string(value)});")
        else:
            inferred = self._infer_type(value)
            if inferred == 'Int':
                stmts.append(f"__dt->setInt({k}, {self.gen_expr(value)});")
            elif inferred == 'Float':
                stmts.append(f"__dt->setFloat({k}, {self.gen_expr(value)});")
            elif inferred == 'Bool':
                stmts.append(f"__dt->setBool({k}, {self.gen_expr(value)});")
            else:
                stmts.append(f"__dt->setString({k}, {self.gen_expr_as_string(value)});")
    body = " ".join(stmts)
    return f"([&]() -> ::Yeet::Foundation::Data::DataTreePtr {{ auto __dt = ::Yeet::Foundation::Data::DataTree::init(); {body} return __dt; }})()"


def _gen_datatree_array_branch(self, arr) -> str:
    """A nested @[...] inside a @{ : } literal -> a DataTree array-branch (not a vector)."""
    stmts = []
    for e in arr.elements:
        et = e.__class__.__name__
        if et == 'DataTreeLiteral':
            stmts.append(f"__a->appendChild({self.gen_expr(e)});")
        elif et == 'ArrayLiteral':
            stmts.append(f"__a->appendChild({_gen_datatree_array_branch(self, e)});")
        elif et == 'NullLiteral':
            stmts.append("__a->appendNull();")
        elif et == 'IntLiteral':
            stmts.append(f"__a->appendInt({self.gen_expr(e)});")
        elif et == 'FloatLiteral':
            stmts.append(f"__a->appendFloat({self.gen_expr(e)});")
        elif et == 'BoolLiteral':
            stmts.append(f"__a->appendBool({self.gen_expr(e)});")
        elif et == 'StringLiteral':
            stmts.append(f"__a->appendString({self.gen_expr_as_string(e)});")
        else:
            inferred = self._infer_type(e)
            if inferred == 'Int':
                stmts.append(f"__a->appendInt({self.gen_expr(e)});")
            elif inferred == 'Float':
                stmts.append(f"__a->appendFloat({self.gen_expr(e)});")
            elif inferred == 'Bool':
                stmts.append(f"__a->appendBool({self.gen_expr(e)});")
            else:
                stmts.append(f"__a->appendString({self.gen_expr_as_string(e)});")
    body = " ".join(stmts)
    return f"([&]() -> ::Yeet::Foundation::Data::DataTreePtr {{ auto __a = ::Yeet::Foundation::Data::DataTree::init(); {body} return __a; }})()"


def _gen_throw_expr_original(self, expr: Expression) -> str:
    """Generate a throw expression — exception classes are constructed by value."""
    if isinstance(expr, MessageSend) and isinstance(expr.receiver, TypeRefExpr):
        type_name = expr.receiver.name
        if type_name in self._exception_classes:
            # Construct by value: ClassName(args) instead of ClassName::factory(args).
            # A NATIVE exception's constructor takes `const std::string&`; a String
            # argument (a Value) crosses as a YeetStrArg view, the manifest boundary's
            # spelling.
            # A user exception subclass takes Values and gets the argument as is.
            _native_exc = type_name not in self.classes
            def _arg(a):
                g = self.gen_expr(a)
                if _native_exc and not isinstance(a, StringLiteral) and self._infer_type(a) == "String":
                    return f"::Yeet::Core::yeet_arg_string({g})"
                return g
            args = ", ".join(_arg(p.argument) for p in expr.parts if p.argument)
            return f"{self._cpp_name(type_name)}({args})"
    return self.gen_expr(expr)

        
def _gen_enum_literal_original(self, expr: EnumLiteral) -> str:
    """Original enum literal generation implementation."""
    enum_decl = self.enums.get(expr.type_name)
    if not enum_decl:
        raise CodeGenError(f"Unknown enum type '{expr.type_name}'",
                           expr.line, expr.col)
    case_decl = next((c for c in enum_decl.cases if c.name == expr.case_name), None)
    if not case_decl:
        raise CodeGenError(
            f"Unknown case '{expr.case_name}' on enum '{expr.type_name}'",
            expr.line, expr.col)

    if not case_decl.associated_values:
        if expr.fields:
            raise CodeGenError(
                f"Case '{expr.case_name}' has no associated values",
                expr.line, expr.col)
        if not self._enum_class_form(enum_decl):
            # `Coin { nickel }` on a bare-case enum, which is a plain `enum class`: there is
            # no `nickel_case` factory to call
            return f"{expr.type_name}::{expr.case_name}"
        return f"{expr.type_name}::{expr.case_name}_case()"

    # Match supplied fields to declaration order
    field_nodes = {f.name: f.value for f in expr.fields}
    missing = [av.name for av in case_decl.associated_values if av.name not in field_nodes]
    if missing:
        raise CodeGenError(
            f"Missing fields for '{expr.type_name}.{expr.case_name}': "
            f"{', '.join(missing)}",
            expr.line, expr.col)
    # an enum payload field `{ f: v }` crossed into the field's bare
    # slot with no type check — an Int stored into an enum-typed field made `match` hit
    # an arbitrary arm. Refuse a confident field mismatch (Int->Float widening allowed;
    # _assignable is True whenever unsure).
    for av in case_decl.associated_values:
        _ta = getattr(av, 'type_annotation', None)
        _tn = getattr(_ta, 'name', None)
        if not _tn:
            continue
        _fe = field_nodes[av.name]
        _pe = getattr(_ta, 'element_type', '') or ''
        if _pe and isinstance(_fe, ArrayLiteral):
            for _el in _fe.elements:
                self._check_element_assignable(_pe, _el, f"field '{av.name}' (an {_tn}#{_pe})", _el)
        else:
            self._check_element_assignable(_tn, _fe, f"field '{av.name}'", _fe)
    field_map = {name: self.gen_expr(node) for name, node in field_nodes.items()}
    args = ", ".join(field_map[av.name] for av in case_decl.associated_values)
    return f"{expr.type_name}::{expr.case_name}({args})"

        
def _n3_property(self, type_name, prop, node):
    """ refuse `x.prop` when the program's class has no such property."""
    try:
        from . import codegen_messages as _cm
    except ImportError:
        import codegen_messages as _cm
    _cm._n3_refuse(self, _cm._n3_missing_property(self, type_name, prop), node)


# ── L2: a method is sent, never read with a dot ───────────────
# "If it's a function make it bracket notation, no voodoo." A dot reads a property: a stored
# field (a program class's, or a native type's YEET_PROP field) or a declared computed
# property. Everything with a body behind it — Array/Map/Set/String/Int/Float/Bool queries,
# a platform type's no-argument methods, a program class's or enum's zero-argument methods,
# an extension's — is a send: `[xs count]`, `[?x name]`. `xs.count` is refused, naming the
# send. With YEET_DOT_QUERY_REPORT=<file> (yeet migrate's dot-query rewrite) the site is
# recorded instead and compiled as the send, so one pass finds every site in a file.

# A query whose name changed with L2: Bytes and MemoryMap had `length` (a property) beside
# `count` (a method) for one number; the owner kept `count`, the collections' word.
_RENAMED_QUERIES = {("Bytes", "length"): "count", ("MemoryMap", "length"): "count"}


def _dot_query_owner(self, recv_type, prop, expr=None):
    """The type whose no-argument METHOD `prop` a dot read `recv.prop` names, or None."""
    t = (recv_type or "").rstrip("?")
    if not t:
        return None
    base = t.split("#")[0]
    short = base.split("::")[-1]
    if base in self.classes or base in self.enums:
        decl = self._lookup_method_decl(base, prop)
        if decl is not None and not (getattr(decl, "params", None) or ()):
            return short
    if expr is not None and self._extension_lookup(t, prop, expr) is not None:
        return short
    # A class of the program shadows a platform type of the same name (an app's own `Date`
    # beside Time's): its members are its own and its superclasses'. The registry speaks
    # only for the first ancestor that is not a class of the program (a native base).
    reg_name = short
    if base in self.classes or (base in self.enums and base not in self.classes):
        if base in self.enums and base not in self.classes:
            return None
        cls, seen = base, set()
        while cls in self.classes and cls not in seen:
            seen.add(cls)
            cls = getattr(self.classes[cls], "superclass", None)
        if not cls:
            return None
        reg_name = cls.split("::")[-1]
    if (reg_name, prop) in _RENAMED_QUERIES:
        return short if reg_name == short else reg_name
    reg = getattr(self, "_bandolier", None)
    if reg is not None and not (reg.has_property(reg_name) and reg.render_property(reg_name, prop, "x") is not None):
        entry = reg.routing_entry(reg_name, prop)
        if entry is not None and "{0}" not in (entry.get("call") or ""):
            return short if reg_name == short else reg_name
    return None


def _dot_query_refused(self, expr, owner):
    """Refuse `recv.prop` where prop is a method of `owner` — or, under
    YEET_DOT_QUERY_REPORT, record the site and compile it as the send."""
    prop, opt = expr.property_name, bool(getattr(expr, "optional", False))
    send_sel = _RENAMED_QUERIES.get((owner, prop), prop)
    report = os.environ.get("YEET_DOT_QUERY_REPORT")
    if report:
        import json as _json
        _file = getattr(self, "current_source_file", None) or getattr(self, "yeet_source_file", None) or ""
        _lines = None
        try:
            with open(_file, encoding="utf-8") as _sf:
                _lines = _sf.read().split("\n")
        except (OSError, TypeError):
            # the lexer may be loaded twice (as `transpiler.lexer` and as `lexer`): take either's
            _src = next((getattr(sys.modules.get(_n), "LAST_SOURCE", None) for _n in ("transpiler.lexer", "lexer")
                         if getattr(sys.modules.get(_n), "LAST_SOURCE", None)), None)
            _lines = (_src or "").split("\n") or None
        _dl = getattr(expr, "dot_line", 0) or expr.line
        _text = "\n".join(_lines[expr.line - 1:_dl]) if (_lines and expr.line and _dl <= len(_lines)) else ""
        with open(report, "a") as _f:
            _f.write(_json.dumps({"file": _file, "line": expr.line, "col": expr.col,
                                  "dot_line": getattr(expr, "dot_line", 0), "dot_col": getattr(expr, "dot_col", 0),
                                  "prop": prop, "send": send_sel, "optional": opt, "text": _text}) + "\n")
        # one send node per dot access, kept on it (node identity keys the receivers pass's
        # type cache; see CppCodeGen._dot_form_as_send)
        send = self._dot_form_as_send(expr)
        send.optional = opt
        if send_sel != prop:
            send.parts[0].selector = send_sel
        return self.gen_expr(send)
    # the hint names the receiver when it is a plain name (`xs`, `self`); otherwise `x`
    _r = expr.receiver
    _rt = (_r.name if isinstance(_r, IdentifierExpr) and _r.name
           else "self" if isinstance(_r, SelfExpr) else "x")
    if send_sel != prop:
        raise CodeGenError(
            f"'{owner}' has no property '{prop}': its size is `{send_sel}`, sent like an Array's",
            expr.line, expr.col, hint=(f"[?{_rt} {send_sel}]" if opt else f"[{_rt} {send_sel}]"))
    raise CodeGenError(
        f"'{prop}' is a method of '{owner}', not a property: a method is sent, not read with a dot",
        expr.line, expr.col,
        hint=(f"[?{_rt} {prop}]" if opt else f"[{_rt} {prop}]") + " — `yeet migrate` rewrites these")


def _gen_dot_access_original(self, expr: DotAccess) -> str:
    """Original dot access generation implementation."""
    prop = expr.property_name
    _check_property_visibility(self, expr)
    _check_instance_prop_via_class(self, expr)

    # A const of an immutable class lives behind `Owner::NAME()` (built on first
    # use), whichever way it is named: Palette.RED, self.RED, somePalette.RED.
    if not expr.optional:
        if isinstance(expr.receiver, SelfExpr) and not getattr(self, '_ext_self', None):
            _occ_cls = self.current_class
        elif isinstance(expr.receiver, TypeRefExpr):
            _occ_cls = expr.receiver.name if expr.receiver.name in self.classes else None
        elif isinstance(expr.receiver, IdentifierExpr):
            _occ_cls = (self._infer_type(expr.receiver) or "").rstrip("?")
        else:
            _occ_cls = None
        if _occ_cls and _occ_cls in self.classes:
            _occ_owner, _occ_pd = _find_class_const(self, _occ_cls, prop)
            if _occ_pd is not None and getattr(_occ_pd, 'is_object_class_const', False):
                return f"{self._cpp_name(_occ_owner.name)}::{prop}()"

    # ?. null propagation — wrap in null check
    if expr.optional:
        return self._gen_optional_dot_access(expr)

    # ── (Step C, S4 / C.3) Cross-lane read of a serialized object. A serialized
    # object's state is reached only on its home lane; reading `.prop` off it from
    # another lane was, before, a stale racy read: rejected in a 'background' body,
    # lane-asserted at runtime (yeet_read_on_home) in a 'loop' handler. Both are gone:
    # a property READ of a home-laned object
    # from a cross-lane body is a synchronous call on its lane, like any other: gen_dot_access
    # (codegen.py) wraps the access in rt::yeet_run_on, re-entering here with the receiver spelled
    # `__yeet_r` (_dot_recv_override), under which the checks are skipped. A WRITE (an assignment
    # target) is wrapped the same way by gen_assignment. Nothing is rejected; the site is recorded
    # for `--explain-lanes`.
    _tc = getattr(self, '_thread_context', 'ui')
    _recv_override = getattr(self, '_dot_recv_override', None)
    self._dot_recv_override = None
    if _recv_override is None and _tc in ('background', 'loop') and not isinstance(expr.receiver, SelfExpr):
        _rt = self._infer_type(expr.receiver)
        _is_write = expr is getattr(self, '_assign_target_node', None)
        if (self._is_serialized_type(_rt) or self._is_data_native(_rt)) and not _is_write:
            self._note_hop_site(_rt, "." + prop, getattr(expr, 'line', None),
                                self._hop_ctx(_tc, expr.receiver, _rt), "call site")
            self._dot_hop_read = (_rt, prop)

    recv = _recv_override if _recv_override is not None else self.gen_expr(expr.receiver)

    # A string literal receiver like "hello".isEmpty needs to be a ::std::string,
    # not a const char* — methods like .empty(), .size() don't exist on char arrays.
    if isinstance(expr.receiver, StringLiteral):
        recv = f'::std::string({recv})'

    # self.x always means the enclosing class instance
    if isinstance(expr.receiver, SelfExpr):
        # Inside an extension body, `self` is the free-function receiver
        # (`__self`), not `this`. Class targets reach members via the shared_ptr;
        # native targets fall through to the type-routed property ladder.
        if getattr(self, '_ext_self', None):
            if self._ext_self_type in self.classes:
                return f"{self._ext_self}->{prop}"
        else:
            # Map the readable UIElement frame properties to their C++ field names.
            # These live on UIElement (base class) and are set by the layout system.
            _ui_frame_props = {
                "frameWidth":   "_frame_w",
                "frameHeight":  "_frame_h",
                "frameX":       "_frame_x",
                "frameY":       "_frame_y",
                "controlPressed": "controlPressed",
                "controlHovered": "controlHovered",
            }
            if prop in _ui_frame_props:
                return f"this->{_ui_frame_props[prop]}"
            if self.current_class and self._find_computed_property(self.current_class, prop):
                return f"this->get_{prop}()"
            _owner = _dot_query_owner(self, self.current_class, prop, expr) if self.current_class else None
            if _owner is not None:
                return _dot_query_refused(self, expr, _owner)
            _n3_property(self, self.current_class, prop, expr)
            return f"this->{prop}"

    # Math constants: Math.pi, Math.e — the manifest's routed constants only (C1, :
    # any other name used to become a raw `::Yeet::Core::Math::<name>`).
    if isinstance(expr.receiver, TypeRefExpr) and expr.receiver.name == "Math":
        _call = ((getattr(getattr(self, "_bandolier", None), "doc_only_routes", None) or {})
                 .get("Math") or {}).get(prop, "")
        if _call and "{" not in _call:
            return _call
        raise _no_class_member(self, "Math", prop, expr)

    # Enum case access: Color.red -> Color::red
    if isinstance(expr.receiver, TypeRefExpr):
        type_name = expr.receiver.name
        if type_name in self.enums:
            enum_decl = self.enums[type_name]
            if self._enum_class_form(enum_decl):
                return f"{type_name}::{prop}_case()"
            else:
                return f"{type_name}::{prop}"
        # A module enum (manifest.enums): `LogLevel.Info` -> its C++ enumerator,
        # the case checked against the registry.
        if self._is_registry_enum(type_name):
            return self._registry_enum_case(type_name, prop, expr)
        # `Console._instance` / `OS._cache` named a C++ static member of a
        # platform type that no manifest publishes, and was emitted raw. A platform type has
        # no class-side properties: its class methods are sent ([Console stdout]).
        if _registry_declares_type(self, type_name):
            raise _no_class_member(self, type_name, prop, expr)
        _cdecl = self._lookup_method_decl(type_name, prop) if type_name in self.classes else None
        if _cdecl is not None and getattr(_cdecl, "is_class_method", False) and not (_cdecl.params or ()):
            if os.environ.get("YEET_DOT_QUERY_REPORT"):
                return _dot_query_refused(self, expr, type_name.split("::")[-1])
            raise CodeGenError(
                f"'{prop}' is a class method of '{type_name.split('::')[-1]}', not a property: a "
                f"method is sent, not read with a dot", expr.line, expr.col,
                hint=f"[{type_name.split('::')[-1]} {prop}]")
        return f"{recv}::{prop}"

    # Infer type for stdlib property dispatch
    recv_type = self._infer_type(expr.receiver)

    # Computed property on a user class (or a user subclass, walking the chain):
    # route dot access to the generated getter instead of a stored field.
    if self._find_computed_property(recv_type, prop) is not None:
        if not isinstance(expr.receiver, (SelfExpr, SuperExpr)):     # P2-7, as below
            return f'::Yeet::Core::yeet_nn({recv}, "{recv_type.rstrip("?").split("::")[-1]}", "{prop}")->get_{prop}()'
        return f"{recv}->get_{prop}()"

    # A method named with a dot — an extension's, a program class's or enum's, or a built-in or
    # platform type's no-argument query — is refused, naming the send (L2). The extension form
    # (`recv.sel` for a no-arg extension) used to be compiled here as `fn(recv)`.
    _owner = _dot_query_owner(self, recv_type, prop, expr)
    if _owner is not None:
        return _dot_query_refused(self, expr, _owner)

    # a value of one of the program's own classes: the property must exist
    _n3_property(self, recv_type, prop, expr)

    # ── Bandolier: manifest-driven property access, checked before the
    # hardcoded per-type ladder so the manifest wins for any routed property.
    _preg = getattr(self, "_bandolier", None)
    if _preg and _preg.has_property(recv_type):
        # a property read is a non-void send: on a native `handle` it
        # goes through the home check too, unless the property is a `service` override (§6.1:
        # Socket.outboundPending). `sock.rawFd` -> `yeet_home_check(sock, ".rawFd", "Socket")->rawFd()`.
        _hrecv = self._home_checked_recv(recv, recv_type, prop=prop, receiver_expr=expr.receiver)
        _pr = _preg.render_property(recv_type, prop, _hrecv)
        if _pr is not None:
            return _pr

    # The built-in value types have no properties: their queries are sends (L2, —
    # `[s length]`, `[xs count]`, `[m keys]`, `[n abs]`, `[b toggled]`), refused above when
    # named with a dot. What is left here is a name none of them has. (These were per-type
    # ladders of C++ templates for each query, read as `recv.prop`.)
    if recv_type in ("String", "Array", "Map", "Set", "Int", "Float", "Bool"):
        _reg = getattr(self, "_bandolier", None)
        _qs = sorted(k for k, e in ((_reg.routing.get(recv_type) if _reg else None) or {}).items()
                     if "{0}" not in (e.get("call") or "") and "_" not in k)
        try:
            from .codegen_messages import _n3_near as _near
        except ImportError:
            from codegen_messages import _n3_near as _near
        raise CodeGenError(
            f"'{recv_type}' has no property '{prop}'", expr.line, expr.col,
            hint=(_near(prop, _qs) if _qs else None) or f"its queries are sent, e.g. [x {(_qs or ['count'])[0]}]")

    # Args properties — Bandolier slice (os.manifest.json). Reaching here = miss.
    if recv_type == "Args":
        raise _no_property(self, recv_type, prop, expr)

    # DataTree properties — Bandolier slice (data.manifest.json). Reaching here = miss.
    if recv_type == "DataTree":
        raise _no_property(self, recv_type, prop, expr)

    # Date properties — Bandolier slice (time.manifest.json). Reaching here = miss.
    if recv_type == "Date":
        raise _no_property(self, recv_type, prop, expr)

    # Duration properties — Bandolier slice (time.manifest.json). Reaching here = miss.
    if recv_type == "Duration":
        raise _no_property(self, recv_type, prop, expr)

    # MatchResult / Match properties — Bandolier slice: routed via the Text
    # manifest's `properties` section. Reaching here = manifest routing missed.
    if recv_type == "MatchResult":
        raise _no_property(self, recv_type, prop, expr)
    if recv_type == "Match":
        raise _no_property(self, recv_type, prop, expr)

    # BufferStream properties
    if recv_type == "BufferStream":
        buf_props = {
            "contents":       f"{recv}->get_contents()",
            "contentsAsText": f"{recv}->get_contentsAsText()",
        }
        if prop in buf_props:
            return buf_props[prop]

    # StringBuilder properties — Bandolier slice (core.manifest.json). Reaching here = miss.
    if recv_type == "StringBuilder":
        raise _no_property(self, recv_type, prop, expr)

    # MutableString properties — Bandolier slice (core.manifest.json). Reaching here = miss.
    if recv_type == "MutableString":
        raise _no_property(self, recv_type, prop, expr)

    # Bytes properties — Bandolier slice (bytes.manifest.json). Reaching here = miss.
    if recv_type == "Bytes":
        raise _no_property(self, recv_type, prop, expr)

    # Socket properties — Bandolier slice (sockets.manifest.json). Reaching here = miss.
    if recv_type == "Socket":
        raise _no_property(self, recv_type, prop, expr)

    # HTTPResponse properties — Bandolier slice (http.manifest.json). Reaching
    # here = manifest property routing missed.
    if recv_type == "HTTPResponse":
        raise _no_property(self, recv_type, prop, expr)

    # any other type a platform manifest declares. Its properties are
    # the manifest's (the Bandolier block above renders them, with the H11 home check);
    # a name that isn't one used to fall through to a raw `recv.prop` / `recv->prop`,
    # so `o.widht` passed `check` and only g++ — or C++ `private:` — stopped a read of
    # a plain C++ field the manifest never published.
    if _registry_declares_type(self, recv_type):
        raise _no_property(self, recv_type, prop, expr)

    # Default property access - decide between . and ->
    # An object (primitive, collection, enum, manifest value/ref/handle type,
    # exception) is read with `.` — the same decision the message-send path
    # takes, from the tables map_type spells the type from.
    if self.receiver_form(recv_type) == "value":
        return f"{recv}.{prop}"
    if recv_type and recv_type in self.enums:
        return f"{recv}.{prop}"
    # If we don't know the type but it's not a known class, default to .
    if recv_type and recv_type not in self.classes and recv_type not in self.protocols:
        return f"{recv}.{prop}"
    # Value-type bindings (match-bound enum structs, catch exception vars) use . not ->
    recv_name = getattr(expr.receiver, 'name', None)
    if recv_name and self._value_type_bindings and recv_name in self._value_type_bindings:
        return f"{recv}.{prop}"
    # Exception classes are caught by const reference -> use . not ->
    if recv_type and recv_type in getattr(self, '_exception_classes', set()):
        return f"{recv}.{prop}"
    # Unknown type (None) — default to . since SDK value types like Style are not
    # in self.classes but must never use ->
    if recv_type is None:
        return f"{recv}.{prop}"
    # P2-7: a property read (or written) through a null object is a
    # NullReferenceException at the access, like a send (codegen_messages).
    if not isinstance(expr.receiver, (SelfExpr, SuperExpr)):
        return f'::Yeet::Core::yeet_nn({recv}, "{recv_type.rstrip("?").split("::")[-1]}", "{prop}")->{prop}'
    return f"{recv}->{prop}"

_optional_counter: int = 0

def _gen_optional_dot_access(self, expr: DotAccess) -> str:
    """Generate code for ?. null propagation.
    
    For reference-type properties (shared_ptr): returns the shared_ptr directly
    (null if chain short-circuits). This allows chained ?. to just check !ptr.
    
    For value-type properties (string, int, etc.): wraps in ::std::optional
    so null is representable.
    """
    # `x.?count` names a method: it is the nil-guarded send `[?x count]` (L2).
    _q_owner = _dot_query_owner(self, (self._infer_type(expr.receiver) or "").rstrip("?"),
                                expr.property_name, expr)
    if _q_owner is not None:
        return _dot_query_refused(self, expr, _q_owner)
    recv = self.gen_expr(expr.receiver)
    prop = expr.property_name

    self.__class__._optional_counter += 1
    tmp = f"_yopt{self.__class__._optional_counter}"

    # Check if this ?. is on a ::std::optional receiver (from a previous ?. on a value prop)
    # In that case, we need to use .value() and .has_value() instead of -> and !
    # Heuristic: if the receiver is itself a DotAccess with optional=True, the inner
    # might return optional. We handle both with a helper that works for shared_ptr and optional.
    
    # Generate a version that works whether recv is shared_ptr or ::std::optional:
    # For shared_ptr: !ptr is false when null, ptr->prop accesses the member
    # For ::std::optional<shared_ptr>: also works — optional converts to bool, ->value()->prop
    # 
    # Simplest robust approach: use auto and check with if(!tmp)
    # For shared_ptr receivers: auto = shared_ptr, !shared_ptr works, ->prop works
    # For optional<shared_ptr> receivers: need to unwrap
    #
    # Best approach: always return optional<decay<decltype>> and use a deref helper

    # The member expression inside the guard (§2.7).
    # A bare `tmp->prop` is right for a stored field on a pointer receiver only:
    # a computed property has no backing field (its read is `get_prop()`), a
    # no-argument extension method is a free function, and a value-type builtin
    # (Array.count → `.size()`, String.length, …) has neither `->` nor a raw
    # `count` member — all three failed at g++ ("`Pet` has no member named
    # `dogYears`", "template argument 1 is invalid" for `vector->count`). So the
    # access is generated through the ordinary dot-access path on a temporary
    # bound to the receiver's type, which routes computed properties, extensions,
    # manifest properties and value-builtin properties exactly as outside `.?`.
    #   - a program class or `ptr` builtin: `tmp` is the shared_ptr → route on `tmp`.
    #   - a `value` builtin: the nullable receiver is `optional<T>`, so the value
    #     is `*tmp` → route on `(*tmp)` (the `if (!tmp)` guard still tests the
    #     optional; the `decltype((*tmp)…)` in the null branch is unevaluated).
    # The null guard around the access is unchanged.
    access = f"{tmp}->{prop}"
    recv_type = self._infer_type(expr.receiver)
    _rform = self.receiver_form(recv_type) if recv_type else None
    _route = False
    _recv_name = tmp
    if recv_type and recv_type in self.classes:
        _route = True
    elif recv_type and _rform == 'value':
        _route = True
        # A nullable primitive is a Value (Onevalue phase 2): the value is its unboxed
        # read; a nullable native value struct is still an optional<T>: `*tmp`.
        _recv_name = (self.value_narrowed_read(tmp, recv_type)
                      if self.nullable_boxes_as_value(recv_type) else f"(*{tmp})")
    elif recv_type and _rform == 'ptr':
        # A native shared_ptr builtin (DataTree, …) whose property routes through
        # the manifest/computed-property ladder (`isLeaf` → `->get_isLeaf()`), not
        # a raw member — same bug as the value-builtin case, caught at g++ as
        # "no member named 'isLeaf'" / "template argument 1 is invalid". Route on
        # `tmp` (the shared_ptr), exactly as a program class does.
        _route = True
    if _route:
        _had = _recv_name in self._var_types
        _prev = self._var_types.get(_recv_name)
        self._var_types[_recv_name] = recv_type
        try:
            _plain = DotAccess(
                receiver=IdentifierExpr(name=_recv_name, line=getattr(expr, 'line', None), col=getattr(expr, 'col', None)),
                property_name=prop, optional=False,
                line=getattr(expr, 'line', None), col=getattr(expr, 'col', None))
            # The receiver pass attributed THIS node (an extension it reaches is
            # marked on it); the plain access must dispatch to the same one.
            _ext = getattr(expr, '_yeet_extension', None)
            if _ext is not None:
                _plain._yeet_extension = _ext
            # The module function, not the gen_dot_access delegator: the access
            # is part of this node's emission, not a second node's.
            access = _gen_dot_access_original(self, _plain)
        finally:
            if _had:
                self._var_types[_recv_name] = _prev
            else:
                self._var_types.pop(_recv_name, None)

    # The null branch names the member's TYPE (an unevaluated decltype operand)
    # rather than evaluating the access on a null receiver: for a stored field
    # that only formed an unread reference, but a routed `get_x()` would run on
    # nullptr and segfault.
    return (f"[&]() -> decltype(auto) {{ "
            f"auto {tmp} = {recv}; "
            f"if (!{tmp}) return ::Yeet::Core::yeet_null_like<decltype({access})>::make(); "
            f"return ::Yeet::Core::yeet_make_opt({access}); }}()")


def _gen_optional_message_send(self, expr: MessageSend) -> str:
    """Generate `[?recv sel:args]` — a nil-guarded send.

    The dual of _gen_optional_dot_access for the bracket-send form: the receiver
    is evaluated once into a temp; if it is null the send is skipped and the chain
    short-circuits to null (yeet_null_like), otherwise the ordinary send runs and
    its result is wrapped (yeet_make_opt — a pass-through for reference types). The
    send itself is emitted through the normal dispatch on a plain MessageSend whose
    receiver is the temp (bound to the receiver's type), so manifest routing and
    argument handling are reused exactly as for an unguarded send.
    """
    recv = self.gen_expr(expr.receiver)

    # the receiver is bound to the IIFE's `auto&&` parameter — a
    # reference. When it is a borrowed object read (a property / element of a shared_ptr
    # type), a guarded send whose method releases that slot (`[?self.active close]`, and
    # close has the owner drop it) frees the receiver mid-call. Copy it by value (+1) so
    # it lives through the send, exactly as the unguarded path does in _maybe_wrap_send.
    try:
        from .codegen_messages import _needs_value_pin
    except ImportError:
        from codegen_messages import _needs_value_pin
    recv_arg = f"::Yeet::Core::yeet_pin({recv})" if _needs_value_pin(self, expr.receiver) else recv

    self.__class__._optional_counter += 1
    _optn = self.__class__._optional_counter
    tmp = f"_yopt{_optn}"

    recv_type = self._infer_type(expr.receiver)
    _had = tmp in self._var_types
    _prev = self._var_types.get(tmp)
    if recv_type:
        self._var_types[tmp] = recv_type
    # A nullable VALUE-type receiver (an `Array#String?`, a `String?`, an `Int?`, a native
    # value struct) is a Value or an optional<T> in C++: inside the guard the send reads it
    # through its narrowed read — `(*_yopt)`, `_yopt.unbox<int64_t>()` — exactly as `.?`
    # did. An object (a class of
    # the program, a ptr-form native) is a shared_ptr and is sent to as it is.
    _base = (recv_type or "").rstrip("?")
    _deref = bool(_base and _base not in self.classes and self._expr_is_nullable(expr.receiver)
                  and self.receiver_form(_base) == "value")
    _was_narrowed = tmp in self._narrowed_nonnull
    _was_vo = tmp in self._value_opt_storage
    if _deref:
        self._var_types[tmp] = _base
        self._narrowed_nonnull = set(self._narrowed_nonnull) | {tmp}
        self._value_opt_storage.add(tmp)
    try:
        _plain = MessageSend(
            receiver=IdentifierExpr(name=tmp, line=getattr(expr, 'line', None), col=getattr(expr, 'col', None)),
            parts=expr.parts, optional=False,
            line=getattr(expr, 'line', None), col=getattr(expr, 'col', None))
        # The receiver pass attributed THIS node (any extension it reaches is
        # marked on it); the plain send must dispatch to the same attribution.
        _ext = getattr(expr, '_yeet_extension', None)
        if _ext is not None:
            _plain._yeet_extension = _ext
        _plain._yeet_origin = expr      # the node this one stands in for (tools/receiver_report.py)
        send = self.gen_message_send(_plain)
    finally:
        if _had:
            self._var_types[tmp] = _prev
        else:
            self._var_types.pop(tmp, None)
        if _deref:
            if not _was_narrowed:
                self._narrowed_nonnull = set(self._narrowed_nonnull) - {tmp}
            if not _was_vo:
                self._value_opt_storage.discard(tmp)

    _nullable_recv = self._expr_is_nullable(expr.receiver)

    # Whether the send returns void is decided in C++, not here. The Python
    # registry does not know the return type of every routed send — Core prelude
    # sends like `[Console stdout] writeLine:…` are not in the bandolier — and
    # guessing non-void wraps a void call in `yeet_make_opt(...)`, which g++
    # rejects as "invalid use of void expression". `if constexpr` on
    # `is_void_v<decltype(…)>` lets the compiler choose: a void send runs
    # (guarded on presence when the receiver can be null) and yields nothing; a
    # value send is wrapped in an optional.
    #
    # The send is wrapped in a local generic lambda `_ysend` (captures the temp by
    # reference) and the void test / null-like type are taken on the CALL
    # `decltype(_ysend())`, never on the raw send. This matters when the send has a
    # CLOSURE argument: the send's lambda literal then lives inside `_ysend`'s body
    # (an evaluated context), not directly inside a `decltype` operand — a lambda in
    # an unevaluated operand is a C++20 feature, so the earlier `decltype(send)` form
    # failed to compile under C++17 for `?[…] onClick:…do:{…}`-style chains. The send
    # runs exactly once (in the taken branch); the `decltype` uses do not evaluate it.
    #
    # The outer lambda MUST be generic (the receiver is an `auto&&` parameter): a
    # discarded `if constexpr` branch is only truly discarded inside a *template* —
    # in a plain lambda both branches are still type-checked, so the `else`'s
    # `yeet_make_opt(void)` would be ill-formed even when the void branch is taken.
    _sl = f"auto _ysend{_optn} = [&]() -> decltype(auto) {{ return {send}; }}; "
    if not _nullable_recv:
        # Receiver cannot be null (a value-type Array, or a non-optional object):
        # no null test — a `!value` would not compile for a value type.
        return (f"[&](auto&& {tmp}) -> decltype(auto) {{ {_sl}"
                f"if constexpr (::std::is_void_v<decltype(_ysend{_optn}())>) {{ (void)_ysend{_optn}(); }} "
                f"else {{ return ::Yeet::Core::yeet_make_opt(_ysend{_optn}()); }} }}({recv_arg})")
    return (f"[&](auto&& {tmp}) -> decltype(auto) {{ {_sl}"
            f"if constexpr (::std::is_void_v<decltype(_ysend{_optn}())>) {{ if ({tmp}) {{ (void)_ysend{_optn}(); }} }} "
            f"else {{ if (!{tmp}) return ::Yeet::Core::yeet_null_like<decltype(_ysend{_optn}())>::make(); "
            f"return ::Yeet::Core::yeet_make_opt(_ysend{_optn}()); }} }}({recv_arg})")


# ---------------------------------------------------------------------------
# Extracted from CppCodeGen — closures, inline stmts, collection, main
# self = CppCodeGen instance
# ---------------------------------------------------------------------------
# NOTE: gen_collection_method (the old Array HOF dispatch — map/filter/find/
# forEach/any/all/sortedBy, with the inlined needs_cast any_cast IIFEs) was
# removed when those selectors migrated to core.manifest.json. Dispatch now flows
# through the manifest routing path in codegen_messages.py, which fills the
# {elem_targ} placeholder for property arrays via _compute_array_route_subs. The
# C++ helpers gained an explicit `Elem` template parameter to carry the cast type.

def _copy_capture_plan(self, cap, line, col):
    """D21 copyability for a `copy` capture — an ALLOW-LIST, never inferred through user types.

    Returns ('value', None) for a by-value snapshot (a primitive, an enum, or a collection
    whose elements are primitives — a ::std::vector copies by value, elements included), or
    ('native', method) for a native that opted in with `/// @copyable <method>` whose deep
    copy yields an unhomed clone (DataTree → yeet_deep_copy). Raises CodeGenError for anything
    else — a user class or a live resource (socket, timer, any handle/service).

    The allow-list is deliberate: copyability is granted explicitly
    (a primitive, or a native author's `@copyable`), never *inferred* through a user class and
    propagated upward. So there is no cascading 'not-copyable' tag to maintain — a user class
    that happens to hold a handle is simply refused as a whole, not something whose containers
    must each re-declare themselves uncopyable (the Java checked-exception trap the owner called
    out). Collections of non-primitives are refused for the same reason: a vector of user
    objects would smuggle shared, still-homed references into the "snapshot."
    """
    _values = _VALUE_TYPES
    _type = self.current_class if cap.name == "self" else (self._var_types.get(cap.name) or "").rstrip("?")
    # a primitive scalar or an enum: the by-value capture IS the snapshot
    if _type in _values or self._is_enum_type(_type):
        return ("value", None)
    # a collection: copyable only when its element type is a primitive/enum (vector copies by
    # value); refused otherwise so a shared user object or a handle can't ride inside the copy
    if cap.name in self._array_elem_types:
        _elem = (self._array_elem_types.get(cap.name) or "").rstrip("?")
        if _elem in _values or self._is_enum_type(_elem):
            return ("value", None)
        raise CodeGenError(
            f"`copy {cap.name}` — a collection is copyable only when its elements are primitives; "
            f"{_elem or 'its element type'} isn't. Copy a collection of values, or capture it strongly.",
            line, col)
    # a native that opted in with `/// @copyable <method>` (DataTree → yeet_deep_copy)
    _reg = getattr(self, '_bandolier', None)
    _method = _reg.copyable(_type) if _reg is not None else None
    if _method:
        return ("native", _method)
    raise CodeGenError(
        f"`copy {cap.name}` — {_type or 'this'} isn't copyable. `copy` supports primitives, "
        f"collections of primitives, and natives that declare a deep copy (e.g. DataTree). "
        f"A user class or a live resource (socket, timer) isn't copyable: pass the individual "
        f"values, or bundle them into a DataTree.",
        line, col)


def _closure_mutates_capture(body, name, mutators):
    """: True if the closure body sends a known in-place mutator
    (from _VALUE_PARAM_MUTATORS) to the bare variable `name`. Nested closures carry
    their own capture lists, so we don't descend into them."""
    stack = list(body or [])
    while stack:
        n = stack.pop()
        if n is None:
            continue
        if isinstance(n, ClosureExpr):
            continue
        if isinstance(n, MessageSend) and isinstance(n.receiver, IdentifierExpr) and n.receiver.name == name:
            sel = "".join(f"{p.selector}:" if p.argument is not None else p.selector
                          for p in n.parts)
            if sel in mutators:
                return True
        if isinstance(n, (list, tuple)):
            stack.extend(n)
        elif hasattr(n, "__dataclass_fields__"):
            for f in n.__dataclass_fields__:
                stack.append(getattr(n, f, None))
    return False


def _check_value_in_capture(self, cap, unbound_body, closure):
    """Value-in boundary for a detached `run:…async:` body (manifest slot `unbound`): an object
    CREATED INSIDE such a body has no home lane (it was born on a pool worker), so capturing it into
    a NESTED detached body lets several workers mutate it at once — the P2-2 race. That is the only
    shape forbidden here. Capturing a *homed* object (created on main or a lane) into a detached body
    stays fine: its sends hop to its home lane (H11). A `copy` snapshot, a `weak` ref and `self` are
    never the unhomed-nesting case. `_unhomed_locals` is the set of locals declared while generating
    an enclosing detached body (tracked in the statement codegen)."""
    if not unbound_body or cap.copy or cap.weak or cap.name == "self":
        return
    if cap.name in getattr(self, '_unhomed_locals', ()):
        raise CodeGenError(
            f"`{cap.name}` was created inside a detached `run:…async:` body, so it has no home lane, "
            f"and it is captured into another detached body — several workers would mutate the same "
            f"object at once (the P2-2 race). Create it outside the detached body, hold its state in a "
            f"Store, or pass the values it needs. For parallel work that returns results, use the "
            f"Coordinator.",
            closure.line, closure.col)


def gen_closure(self, closure: ClosureExpr, async_capture: bool = False, escaping: bool = False, lane: str = None,
                slot: dict = None, bound: dict = None) -> str:
    # Closures as objects: a closure body that names a bare `self`
    # belongs to an OWNER object and `self` is that object — never the enclosing object
    # through a raw `this`. `slot` is the manifest closure_args entry for this closure (or
    # {"owner": "Invocation"} for a bare Do value): when its owner is the general owner type
    # Invocation, the closure lowers to a local Invocation subclass (gen_callback_object);
    # when its owner is the RECEIVER of the send (: `"owner": "Array"`
    # on a HOF, the cell on `update:do:`, the tree on `traverse:`) the send site binds the
    # receiver once and passes it as `bound` — the closure lowers to an owner object whose
    # `self` is that bound receiver (gen_callback_object, bound mode); when its owner is
    # only declared (owner_pending — the widget for a handler, …) a bare `self` is refused
    # until that phase lands. A body that never names `self` is still a plain lambda (the
    # permitted optimisation).
    slot = slot or {}
    self._note_empty_closure(closure)                 # `do:{ }` compiles; it also warns
    if self._closure_body_uses_self(closure.body):
        owner = slot.get("owner")
        if owner == "Invocation":
            return gen_callback_object(self, closure, dict(slot), getattr(closure, 'line', None),
                                       is_async=bool(async_capture), escaping=bool(escaping))
        if owner:
            # a receiver owner: the send site must have bound the receiver (codegen_messages
            # _owner_bound_send); a slot routed from anywhere else is a codegen bug, not a
            # program error — say so rather than lower `self` to something else.
            if not bound or bound.get("owner") != owner:
                raise CodeGenError(
                    f"internal: this closure's owner is its receiver ({owner}) but the send site "
                    f"didn't bind the receiver",
                    closure.line, closure.col)
            return gen_callback_object(self, closure, dict(slot), getattr(closure, 'line', None),
                                       is_async=False, escaping=False, bound=bound)
        pending = slot.get("owner_pending")
        if pending:
            raise CodeGenError(
                f"in this closure `self` has no owner yet: it will be the {pending} (closures-as-objects, "
                f"a later phase); the enclosing object is never `self` inside a closure.",
                closure.line, closure.col,
                hint="capture the enclosing object under a name: with:<self as me> … [me …] / me.field")
    # Build C++ capture list — ONLY what's explicitly in with:<...>
    # Nothing is captured by default. The @-bound element is the lambda param.
    # async_capture=True: capture shared_ptrs by value, not reference,
    # since the lambda may outlive the current stack frame.
    cpp_captures = []
    # Inside a callback-object body (gen_callback_object) the names the body
    # captured are *fields* of that object; a lambda nested in the body can't
    # capture a member by name, so it init-captures through `this` instead —
    # by reference (sync) or by copy (async/escaping), as it would a local.
    _fields = getattr(self, '_callback_fields', None) or set()
    # B.4 (L3.6): a Do block is ephemeral and cannot be captured into a closure —
    # the captured std::function holds by-reference captures bound to the enclosing
    # frame, so copying it into a closure that runs later reads a destroyed frame.
    _do_now = getattr(self, '_do_params', set())
    for cap in closure.captures:
        if cap.name in _do_now:
            raise CodeGenError(
                f"'{cap.name}' is a Do block and can't be captured into a closure — "
                f"Do blocks are ephemeral. Invoke it in this method "
                f"([{cap.name} invoke]), or pass the values the closure needs instead.",
                closure.line, closure.col)
    _needs_mutable = False
    _weak_prologue = []       # `with:<weak self as x>`: lock the weak capture at the top of the body
    _unbound_body = bool(slot.get('unbound'))
    for cap in closure.captures:
        _check_value_in_capture(self, cap, _unbound_body, closure)
        if cap.copy:
            # D21: a detached snapshot — the body reads a local clone, no cross-lane hop. Copyability
            # (an allow-list, _copy_capture_plan): a primitive or a collection of primitives copies
            # by value (the by-value capture IS the snapshot); a native that declares `/// @copyable
            # <method>` (DataTree → yeet_deep_copy) clones via that method, unhomed → local; a user
            # class or a live resource is refused (a shallow shared_ptr copy would still hop).
            _cp_tgt = cap.alias or cap.name
            _cp_src = f"this->{cap.name}" if cap.name in _fields else cap.name
            _cp_kind, _cp_method = _copy_capture_plan(self, cap, closure.line, closure.col)
            if _cp_kind == "value":
                # value / collection of values: by-value capture is the copy — through
                # yeet_lane_copy, which clones a Value (a String, a String?, an untyped
                # element) so no non-atomic count is shared across the hop (D5); the
                # identity for every other value type
                cpp_captures.append(f"{_cp_tgt} = ::Yeet::Core::yeet_lane_copy({_cp_src})")
            else:
                # clone the object (guarding a null owner); the clone is unhomed → local in the body
                cpp_captures.append(f"{_cp_tgt} = ({_cp_src} ? {_cp_src}->{_cp_method}() : nullptr)")
            _needs_mutable = True
            continue
        if cap.weak and cap.name != "self":
            # `weak node as n` — a weak_ptr to a captured OBJECT local; the body sees it as a nullable
            # local, locked at the top, exactly like `weak self`. The pointee type is derived from the
            # local with decltype (the codebase's established `::std::decay_t<decltype(..)>` pattern),
            # so no Yeet→C++ type lookup is needed. A value local has nothing to hold weakly → error.
            _wtgt = cap.alias or cap.name
            _wtype = (self._var_types.get(cap.name) or "").rstrip("?")
            if _wtype in _VALUE_TYPES or self._is_enum_type(_wtype):
                raise CodeGenError(
                    f"`weak {cap.name}` — a weak capture needs an object to hold weakly; {_wtype} is a "
                    f"value. Capture it strongly (drop `weak`).", closure.line, closure.col)
            _wsrc = f"this->{cap.name}" if cap.name in _fields else cap.name
            cpp_captures.append(
                f"__weak_{_wtgt} = ::std::weak_ptr<typename ::std::decay_t<decltype({_wsrc})>::element_type>({_wsrc})")
            _weak_prologue.append(f"auto {_wtgt} = ::Yeet::Core::yeet_weak_lock(__weak_{_wtgt});")
            continue
        if cap.weak:
            # `weak self as x`: the lambda holds a
            # weak_ptr to the enclosing object and the body sees `x` as a NULLABLE local — the
            # object locked at the top of the body, null once it is gone — exactly what the
            # callback-object path does with a weak field (gen_callback_object) and what a weak
            # property reads as (yeet_weak_lock). The body handles the gone case itself
            # (`[?x sel]`, `if (x != null)`); nothing is skipped silently.
            if getattr(self, '_ext_self', None):
                raise CodeGenError(
                    f"with:<weak self as {cap.alias}> needs a class instance as self; inside an "
                    f"extension or callback body self is not one", closure.line, closure.col,
                    hint=f"capture it strongly: with:<self as {cap.alias}>")
            if self.current_method_is_class_method or not self.current_class:
                raise CodeGenError(
                    f"with:<weak self as {cap.alias}> captures the enclosing object, but a class method has none",
                    closure.line, closure.col)
            owner = _enclosing_self_owner(self, closure, cap.alias)
            cls_cpp = self._cpp_name(self.current_class)
            cpp_captures.append(f"__weak_{cap.alias} = ::std::weak_ptr<{cls_cpp}>({owner})")
            _weak_prologue.append(f"auto {cap.alias} = ::Yeet::Core::yeet_weak_lock(__weak_{cap.alias});")
            continue
        if cap.name == "self":
            # `self as app` (the parser admits no other form): the enclosing object
            # under the name the body uses, held as a shared owner — strong by
            # default (S3), never a raw `this`. A C++ init-capture names it.
            owner = _enclosing_self_owner(self, closure, cap.alias)
            cpp_captures.append(f"{cap.alias} = {owner}")
            if owner != "this" and not owner.startswith("::std::static_pointer_cast"):
                # a value (a callback object's Subscription, an extension's native
                # receiver): copied into the lambda, whose operator() must then be
                # non-const for the body to send non-const selectors to it
                _needs_mutable = True
        else:
            # B.2 — one (lifetime) rule for every ordinary / aliased / field capture.
            # Lifetime: `deferred` = the closure outlives the frame that created it
            # (a lane-marked handler via async_capture, or a stored widget/window
            # handler via escaping). An in-frame closure (forEach, a sync onScroll)
            # is not deferred.
            #   • in-frame             → by reference (runs during the call, so a
            #                            reassignment correctly reaches the outer local)
            #   • deferred, read-only  → by VALUE (copy) — lifetime-safe past the
            #                            creating frame. This is the L3.4 fix (aliases
            #                            used to be captured by reference even in a
            #                            deferred closure, which dangled) and the L3.5
            #                            fix (every stored handler now copies, not just
            #                            the two call sites that happened to pass it).
            #   • deferred, reassigns  → HARD ERROR (§1f). A deferred
            #                            closure can't propagate a reassignment to the
            #                            outer binding — its frame is gone when the
            #                            handler later runs — so capturing by reference
            #                            (&name) dangled, a latent use-after-free. Reject.
            # Cross-lane (background) adds a value/serialized requirement; that lands
            # with Step C (serialized objects), so it is not enforced here.
            deferred = async_capture or escaping
            # Detect the reassignment on the name the body actually uses — the alias when
            # one is given (`with:<x as y> do:{ y = … }`), else the capture name — matching
            # the callback-object path (gen_callback_object). Type-agnostic: a reassigned
            # reference-type capture dangles in a deferred closure just as a value one does.
            reassigns = self._closure_assigns_var(closure.body, cap.alias or cap.name)
            is_field = cap.name in _fields         # a callback-object field: init-capture via this->
            src = f"this->{cap.name}" if is_field else cap.name
            tgt = cap.alias or cap.name
            init_cap = bool(cap.alias) or is_field  # needs the "tgt = src" init-capture form
            if deferred and reassigns:
                # §1f / A11: for the reassignment to be visible the capture must be by
                # reference, but a deferred closure outlives the frame holding the local,
                # so that reference dangles once the frame unwinds. Mutating a captured
                # object in place — `[obj m]` / `obj.field = …` — is NOT a reassignment and
                # stays allowed. (Lifetime-, not inference-proof: a handler whose receiver's
                # widget type can't be inferred is treated as synchronous and never reaches
                # here.)
                raise CodeGenError(
                    f"'{tgt}' is reassigned inside a closure that outlives the frame that "
                    f"created it (a stored or lane-marked handler), so the new value can't "
                    f"reach the outer '{tgt}' — that frame is gone when the handler runs, and "
                    f"capturing it by reference would dangle (a use-after-free). Accumulate "
                    f"through a captured object instead: set a field or call a method on it.",
                    closure.line, closure.col,
                    hint=("capture a holder object and set its field — e.g.\n"
                          "    Holder h = [Holder init];\n"
                          "    [w onEvent:@(UIEvent)ev with:<h> do:{ h.value = ev.intValue; }]"))
            by_value = deferred and not reassigns
            # a value type (Array/Map/Set) captured by value into a
            # deferred closure is COPIED, so an in-place mutator sent to it there changes only
            # the copy — the outer binding is unaffected, silently. (A reference type shares its
            # pointee, so its in-place mutation IS visible and is not flagged; a reassignment is
            # already the hard error above.) Warn, consistent with that rejection.
            if by_value:
                try:
                    from .codegen_messages import _VALUE_PARAM_MUTATORS
                except ImportError:
                    from codegen_messages import _VALUE_PARAM_MUTATORS
                _cty = (self._var_types.get(cap.name) or "").rstrip("?").split("#")[0]
                _muts = _VALUE_PARAM_MUTATORS.get(_cty)
                if _muts and _closure_mutates_capture(closure.body, tgt, _muts) and not async_capture \
                        and not os.environ.get("YEET_N3_OFF"):
                    # a stored widget / window handler: its copy is read-only (the
                    # lambda is const), so the mutating send is an error — BEHAVIORAL_NOTES
                    # has said "a compile error" all along, and it was g++'s ("no matching
                    # function for call to 'yeet_array_set_at(const std::vector<long>&…'").
                    raise CodeGenError(
                        f"'{tgt}' is {'an' if _cty[0] in 'AEIOU' else 'a'} {_cty} captured into a handler that runs later, "
                        f"so the handler holds its own read-only copy — a mutating send to "
                        f"'{tgt}' there cannot change the outer '{cap.name}'",
                        closure.line, closure.col,
                        hint=("keep the state in an object and capture that — e.g.\n"
                              "    Holder h = [Holder init];\n"
                              "    [w onClick:@(UIEvent)ev with:<h> do:{ [h.items append:1]; }]"))
                if _muts and _closure_mutates_capture(closure.body, tgt, _muts):
                    self._warn(
                        closure.line,
                        f"'{tgt}' is a {_cty} (a value type) captured into a closure that outlives "
                        f"the frame that created it, so it is copied — a mutating send like "
                        f"[{tgt} …] changes only the closure's copy and the outer '{cap.name}' is "
                        f"unaffected.",
                        hint="mutate a captured holder object's field instead, or return the result "
                             "from where the closure runs.")
            if init_cap:
                cpp_captures.append(f"{tgt} = {src}" if by_value else f"&{tgt} = {src}")
            else:
                cpp_captures.append(f"{cap.name}" if by_value else f"&{cap.name}")
            # a native `handle` captured into a cross-lane `background`
            # body MOVES: the body's lane adopts it on entry — unhomed on the pool (the H1
            # amendment), the reactor's under C1.3 — so its non-service members are at home
            # there and the origin binding is off-home from then on. Bundle 4 replaces this
            # with the re-home at the capture site plus the use-after-move analysis.
            if lane == 'background' and self._homelane_checks_on():
                _ctype = (self._var_types.get(cap.name) or '').rstrip('?')
                _creg = getattr(self, '_bandolier', None)
                if (_creg is not None and _creg.lane_kind(_ctype) == 'handle'
                        and (_creg.types.get(_ctype) or {}).get('form') == 'ptr'):
                    _weak_prologue.append(f"::Yeet::Core::rt::yeet_adopt_handle({tgt});   // H9: moved into this lane")

    # `self` in the body (B.3 / L3.2). A bare `self` lowers through raw `this`.
    #   • in-frame closure  → auto-inject `this` (valid for the call's duration),
    #                         so the programmer needn't list self in with:<...>.
    #   • deferred closure (a stored or lane-marked handler that outlives the
    #     frame) → raw `this` would dangle when the handler later runs. Refuse it
    #     and point at the explicit, lifetime-aware capture. (An explicit
    #     `with:<self as app>` already holds a strong owner, which keeps the object
    #     alive, so bare `self` alongside it is allowed.)
    if self._closure_body_uses_self(closure.body):
        # Reached only for a closure slot with no owner declaration at all (a hardcoded
        # codegen site — a widget/window handler — ahead of its phase) or a nested lambda
        # inside a callback-object body. The rule is the same everywhere: a bare `self`
        # is never the enclosing object through a raw `this`.
        if getattr(self, '_callback_fields', None) is not None and getattr(self, '_ext_self', None):
            # nested in an owner body: `self` is the owner object, reached through the
            # generated class's `this` (the owner's own self_expr).
            if "this" not in cpp_captures:
                cpp_captures.insert(0, "this")
        else:
            raise CodeGenError(
                "a bare `self` inside a closure is the closure's OWNER object, never the enclosing "
                "object — and this closure slot has no owner yet (its owner lands in a later "
                "closures-as-objects phase). Capture the enclosing object under a name instead.",
                closure.line, closure.col,
                hint="with:<self as me>  then  [me ...] / me.field")

    capture_str = ", ".join(cpp_captures)

    # Parameter name(s) — use the @-binding name(s)
    # If there is no @-binding (bare block { ... }), emit a no-param lambda
    _no_param = closure.param_name is None and not getattr(closure, 'param2_name', None)
    param_name = closure.param_name or "_yeet_el"
    param2_name = getattr(closure, 'param2_name', None)

    # Use explicit C++ type for primitive Yeet types passed to std::function params.
    # For primitive types (Int→int64_t, Float→double, Bool→bool, String→std::string),
    # auto& lambdas cannot implicitly convert to std::function<void(ConcreteType)>.
    # For user classes, Entry<K,V>, and other complex types, keep auto& — C++ deduces
    # template types correctly through auto& and explicit shared_ptr types cause errors.
    _EXPLICIT_TYPE_MAP = {
        "ControlBusPacket": "::Yeet::Foundation::ControlBus::ControlBusPacket",
        # BrokerFault: a Broker's construction-time fault handler is stored as a
        # std::function<void(BrokerFault)>; by-value binds the rvalue the std::function
        # forwards, where an `auto&` lambda param cannot (same reason as UIEvent below).
        "BrokerFault": "::Yeet::Foundation::ControlBus::BrokerFault",
        "Int":    "int64_t",
        "Float":  "double",
        "Bool":   "bool",
        "String": "::std::string",
        # UIEvent must be explicit: event-handler closures are stored as
        # std::function<void(UIEvent)>, and an `auto&` lambda parameter
        # cannot bind to the rvalue std::function forwards. By-value matches
        # the std::function signature and converts cleanly.
        "UIEvent": "::Yeet::Graphics::UI::UIEvent",
        # Same reason for ASYNC-1 readiness handlers: onReadable: stores a
        # std::function<void(Bytes)> and onConnection: a
        # std::function<void(::std::shared_ptr<Socket>)>. By-value params bind
        # to the rvalue std::function passes; `auto&` does not.
        "Bytes":  "::Yeet::Core::Bytes",
        "Socket": "::std::shared_ptr<::Yeet::Net::Sockets::Socket>",
    }
    param_cpp_type = None
    if closure.param_type and closure.param_type.name in _EXPLICIT_TYPE_MAP \
            and not (closure.param_type.name in ("UIEvent", "Bytes", "Socket", "ControlBusPacket", "BrokerFault")
                     and self._declares(closure.param_type.name)):
        param_cpp_type = _EXPLICIT_TYPE_MAP[closure.param_type.name]

    # ADV-§7 Med: pass String by const& so a map:/filter:/find: predicate doesn't copy
    # every element (the old `::std::string x` copied each string). A const& lambda
    # param still binds to a std::function<void(::std::string)> target. Primitives
    # (Int/Float/Bool) stay by value — copying them is free — and the other explicit
    # types (Bytes, UIEvent, Socket, …) keep their tested by-value binding, which some
    # async/readiness handlers depend on for the std::function rvalue forward.
    _BY_CONST_REF = {"::std::string"}
    if _no_param:
        param_str = ""
    elif param2_name:
        param_str = f"auto& {param_name}, auto& {param2_name}"
    elif param_cpp_type:
        if param_cpp_type in _BY_CONST_REF:
            param_str = f"const {param_cpp_type}& {param_name}"
        else:
            param_str = f"{param_cpp_type} {param_name}"
    else:
        param_str = f"auto& {param_name}"

    # A closure sees only its parameters, what it captures and what it
    # declares: reject a use of an enclosing local it doesn't capture.
    _check_closure_captures(self, closure, param_name if not _no_param else None, param2_name)

    # Track closure state for expression generation
    old_in_closure = getattr(self, '_in_closure', False)
    old_captures_set = getattr(self, '_closure_captures', None)
    old_closure_param = getattr(self, '_closure_param_name', None)
    old_closure_locals = getattr(self, '_closure_locals', None)
    old_thread_context = getattr(self, '_thread_context', 'ui')
    old_std_string_return = getattr(self, '_std_string_return', False)
    self._std_string_return = False          # a nested closure's `return` is not the enclosing std::string body's
    self._in_closure = True
    self._closure_param_name = param_name
    old_closure_param_names = getattr(self, '_closure_param_names', set())
    self._closure_param_names = {n for n in (param_name, param2_name) if n}   # for `x = x + 1;` on a closure param
    self._closure_captures = set()
    self._closure_locals = set()  # tracks vars declared in this closure body
    old_closure_decls = getattr(self, '_closure_decls', None)
    self._closure_decls = set()   # every name DECLARED in this body, both statement paths
    old_callback_fields = getattr(self, '_callback_fields', None)
    self._callback_fields = set()   # inside the lambda its captures are plain names again
    # Only a handler that truly runs on a worker-pool thread (lane == 'background')
    # gets the UI-only guard. A 'main'/'loop' handler (after:do:, Socket callbacks)
    # runs on the main lane, so UI calls from it are safe — no guard. (B.1: this used
    # to key off async_capture, which conflated "runs later / copy captures" with
    # "runs on a pool thread" and produced false UI-thread errors in loop handlers.)
    old_offload = getattr(self, '_offload_body', False)
    _old_unhomed = set(getattr(self, '_unhomed_locals', ()))   # P2-2: scope unhomed-local tracking to this body
    if lane == 'background':
        self._thread_context = 'background'
        # (H6) an `offload:` body always runs on the pool (slot `lane: pool`, recorded `unbound`):
        # blocking there blocks nobody. A subscribeAsync: body may be a reactor's.
        self._offload_body = bool((slot or {}).get('unbound'))
        self._note_cross_lane_body(closure)
        # the capture check ran only on the callback-object path
        # (a body that names `self`); a plain-lambda body — the common `offload:` /
        # `subscribeAsync:` shape — crossed unchecked. 's hole was wider than the
        # grandfathered branch: it is closed here for every cross-lane body.
        self._check_cross_lane_captures(closure, getattr(self, 'current_class', None)
                                        or getattr(self, '_ext_self_type', None))
    elif lane == 'loop':
        # C.3: a loop-lane handler may run on the home lane (one lane) or a worker
        # reactor lane (sharding); a serialized READ inside it is checked at runtime.
        self._thread_context = 'loop'
        self._offload_body = False
        self._note_cross_lane_body(closure)
        self._record_loop_roots(closure)          # report-only roots
    # An alias is a local of the body with the type of what it names: `self as
    # app` has the enclosing object's type (the extension receiver's inside an
    # extension), `limit as max` the local's. Mirrors receivers.closure().
    _old_alias_bindings = {}
    for cap in closure.captures:
        if cap.alias:
            self._closure_captures.add(cap.alias)
            _old_alias_bindings[cap.alias] = (
                (cap.alias in self._var_types, self._var_types.get(cap.alias)),
                (cap.alias in self._array_elem_types, self._array_elem_types.get(cap.alias)),
                (cap.alias in self._var_nullable, self._var_nullable.get(cap.alias)))
            if cap.name == "self":
                self._var_types[cap.alias] = getattr(self, '_ext_self_type', None) or self.current_class
                self._array_elem_types.pop(cap.alias, None)
                self._var_nullable[cap.alias] = bool(cap.weak)   # `weak self as x`: x is nullable in the body
            else:
                for _table in (self._var_types, self._array_elem_types, self._var_nullable):
                    if cap.name in _table:
                        _table[cap.alias] = _table[cap.name]
                    else:
                        _table.pop(cap.alias, None)
                if cap.weak:
                    self._var_nullable[cap.alias] = True   # `weak node as n`: n is nullable in the body
        else:
            self._closure_captures.add(cap.name)
            if cap.weak:
                # `weak node` (no alias): the body name is `node` itself, nullable while locked at the
                # top. Save its outer binding so the restore below puts the strong local back.
                _old_alias_bindings[cap.name] = (
                    (cap.name in self._var_types, self._var_types.get(cap.name)),
                    (cap.name in self._array_elem_types, self._array_elem_types.get(cap.name)),
                    (cap.name in self._var_nullable, self._var_nullable.get(cap.name)))
                self._var_nullable[cap.name] = True

    # Snapshot declared_vars for the current scope so sibling closures
    # don't inherit each other's local declarations.
    # Each closure gets a fresh view of the outer declared_vars.
    _current_scope = self.scope_stack[-1] if self.scope_stack else None
    _saved_scope_vars = set(self.declared_vars.get(_current_scope, set()))

    # Track the closure parameter type(s) for stdlib routing
    old_param_type = self._var_types.get(param_name)
    old_param2_type = self._var_types.get(param2_name) if param2_name else None
    # null_safety B-1: record each param's prior nullability so it can be
    # restored, then set it from the closure param's own annotation. Setting it
    # unconditionally keeps a stale same-named binding from leaking in.
    _old_param_nul = (param_name in self._var_nullable, self._var_nullable.get(param_name))
    _old_param2_nul = (param2_name in self._var_nullable, self._var_nullable.get(param2_name)) if param2_name else (False, None)
    _old_param_vo = (param_name in self._value_opt_storage, bool(param2_name) and param2_name in self._value_opt_storage)
    if closure.param_type:
        self._var_types[param_name] = closure.param_type.name
    self._bind_param_nullability(param_name, closure.param_type)
    param2_type_node = getattr(closure, 'param2_type', None)
    if param2_name and param2_type_node:
        self._var_types[param2_name] = param2_type_node.name
    if param2_name:
        self._bind_param_nullability(param2_name, param2_type_node)

    # Value type closure params (Entry, enums, etc.) need . not ->
    VALUE_CLOSURE_TYPES = {"Entry", "Int", "Float", "String", "Bool", "Match", "MatchResult", "ControlBusPacket", "Bytes"}
    added_value_binding = False
    added_value_binding2 = False
    param_type_name = closure.param_type.name if closure.param_type else None
    param2_type_name = param2_type_node.name if param2_type_node else None
    # Enums are value types — treat them like primitives for dot-access purposes
    if param_type_name and (param_type_name in VALUE_CLOSURE_TYPES or self._is_enum_type(param_type_name)):
        self._value_type_bindings.add(param_name)
        added_value_binding = True
    if param2_name and param2_type_name and (param2_type_name in VALUE_CLOSURE_TYPES or self._is_enum_type(param2_type_name)):
        self._value_type_bindings.add(param2_name)
        added_value_binding2 = True

    def _restore():
        self._in_closure = old_in_closure
        self._std_string_return = old_std_string_return
        self._closure_captures = old_captures_set
        self._closure_param_name = old_closure_param
        self._closure_param_names = old_closure_param_names
        self._closure_locals = old_closure_locals
        self._closure_decls = old_closure_decls
        self._thread_context = old_thread_context
        self._offload_body = old_offload
        self._unhomed_locals = _old_unhomed
        self._callback_fields = old_callback_fields
        for _alias, _saved in _old_alias_bindings.items():
            for _table, (_had, _val) in zip((self._var_types, self._array_elem_types, self._var_nullable), _saved):
                if _had:
                    _table[_alias] = _val
                else:
                    _table.pop(_alias, None)
        # Restore declared_vars for the outer scope to pre-closure state
        # so sibling closures don't inherit this closure's locals
        if _current_scope is not None:
            self.declared_vars[_current_scope] = _saved_scope_vars
        if added_value_binding:
            self._value_type_bindings.discard(param_name)
        if added_value_binding2 and param2_name:
            self._value_type_bindings.discard(param2_name)
        if old_param_type is not None:
            self._var_types[param_name] = old_param_type
        elif param_name in self._var_types:
            del self._var_types[param_name]
        # null_safety B-1: restore nullability in lockstep.
        if _old_param_nul[0]:
            self._var_nullable[param_name] = _old_param_nul[1]
        else:
            self._var_nullable.pop(param_name, None)
        (self._value_opt_storage.add if _old_param_vo[0] else self._value_opt_storage.discard)(param_name)
        if param2_name:
            (self._value_opt_storage.add if _old_param_vo[1] else self._value_opt_storage.discard)(param2_name)
            if old_param2_type is not None:
                self._var_types[param2_name] = old_param2_type
            elif param2_name in self._var_types:
                del self._var_types[param2_name]
            if _old_param2_nul[0]:
                self._var_nullable[param2_name] = _old_param2_nul[1]
            else:
                self._var_nullable.pop(param2_name, None)

    # Primitives captured by value in an async lambda are const by default.
    # Async closures capture everything by value for thread safety, but a
    # non-mutable lambda's operator() is const — making all captured-by-value
    # objects const inside the body. That means vector[0] = x fails for any
    # captured Array, and primitives can't be re-assigned either.
    # Fix: always emit `mutable` for async (value-capture) lambdas that have
    # any capture list. Safe because:
    #   · shared_ptr captures — mutable just allows rebinding the pointer
    #     (harmless; callers use it to call methods, not rebind)
    #   · vector/primitive captures — mutable allows element writes & re-assignment
    _mutable_kw = " mutable" if ((async_capture and closure.captures) or _needs_mutable) else ""

    # Onevalue phase 5: a closure parameter is still the raw type its std::function
    # names (int64_t m), while a captured Int is a Value, so a body that returns `now`
    # on one path and `m` on another would deduce two return types. When every `return`
    # of the body (not a nested closure's) is a primitive, the lambda names its return:
    # a Value, which the std::function's int64_t / double / bool / std::string takes,
    # and which `map:` hands back as a YeetMapped the receiving slot converts.
    _trail = ""
    _rets = _closure_return_exprs(closure.body)
    if len(_rets) >= 2:
        _rtypes = {self._infer_type(r) for r in _rets}
        if _rtypes and all(t in ("Int", "Float", "Bool", "String") for t in _rtypes) \
                and not any(self._expr_is_nullable(r) for r in _rets):
            _trail = " -> ::Yeet::Core::Value"

    # Single return statement — compact form (not with a weak capture: its lock is a statement)
    if (len(closure.body) == 1 and isinstance(closure.body[0], ReturnStatement) and closure.body[0].value
            and not _weak_prologue):
        body = self.gen_expr(closure.body[0].value)
        _restore()
        return f"[{capture_str}]({param_str}){_mutable_kw} {{ return {body}; }}"

    # Multi-statement closure — emit into a temporary buffer (same pattern as
    # gen_match_inline) so that variable declarations get proper block scope.
    # This replaces the old gen_stmt_inline approach which flattened everything
    # into one line, breaking C++ block scoping for vars declared inside if-bodies.
    #
    # Markers are intentionally NOT suppressed here. _yeet_line is thread-local
    # so there is no interference between nested closures or async paths.
    # Keeping markers enabled means:
    #   - runtime crashes inside closures report the correct Yeet line
    #   - the // yeet:N comments are present in the lambda body so that
    #     cpp_line_to_yeet_line() can map compile errors to the right line
    #     rather than falling back to the call site outside the closure.
    old_output = self.output
    old_indent = self.indent_level
    old_suppress = getattr(self, '_suppress_markers', False)
    self.output = []
    self.indent_level = 1

    # Isolate the closure body scope from the outer scope_stack so that
    # variables declared in outer scopes (e.g. `Row r` in App::main) don't
    # suppress fresh declarations inside the closure body.
    # A closure body is a new C++ lambda scope — it should be able to shadow
    # outer names freely without the `already_declared` check blocking it.
    # IMPORTANT: seed the closure scope with captured variables so that
    # assignments to captures (e.g. `installed = installed + 1`) still emit
    # as reassignments rather than fresh `auto` declarations.
    old_scope_stack = self.scope_stack[:]
    old_declared_vars = {k: set(v) for k, v in self.declared_vars.items()}
    _closure_scope_id = f"__closure_{id(closure)}"
    _seed = set(self._closure_captures or set())
    if param_name:
        _seed.add(param_name)
    if param2_name:
        _seed.add(param2_name)
    self.scope_stack = [_closure_scope_id]
    self.declared_vars = {_closure_scope_id: _seed}

    # null_safety B-2: a closure body starts with no inherited flow narrowing (it
    # may run later / async, so an enclosing `if (x != null)` does not hold inside)
    # and none of its own narrowing leaks back out.
    _nn_outer = self._narrowed_nonnull
    self._narrowed_nonnull = set()
    for _pl in _weak_prologue:
        self.emit(_pl)
    for stmt in closure.body:
        self.gen_statement(stmt)
    self._narrowed_nonnull = _nn_outer

    # Restore scope isolation
    self.scope_stack = old_scope_stack
    self.declared_vars = old_declared_vars

    self._suppress_markers = old_suppress
    body_lines = self.output
    self.output = old_output
    self.indent_level = old_indent
    _restore()
    body = "\n".join(line for line in body_lines if line.strip())
    return f"[{capture_str}]({param_str}){_mutable_kw}{_trail} {{\n{body}\n}}"

def _enclosing_self_owner(self, closure, alias):
    """The C++ expression a `self as <alias>` capture is initialised from: a
    shared owner of the enclosing object (strong by
    default), so the closure can outlive the frame that made it and `alias` is
    a `shared_ptr` the body can send to or hand on like any other object.

    Inside an extension body the enclosing object is the receiver parameter
    (`__self`: a shared_ptr for a class, a value for a native type), copied.
    Inside an instance method it is `shared_from_this()`, cast to the class so
    members resolve whichever base provides enable_shared_from_this (codegen
    adds it to a plain class when it sees this call: codegen_classes).
    Inside a class method there is no enclosing instance — S6: an error."""
    ext_self = getattr(self, '_ext_self', None)
    if ext_self:
        return ext_self
    if self.current_method_is_class_method or not self.current_class:
        raise CodeGenError(
            f"with:<self as {alias}> captures the enclosing object, but a class method has none",
            closure.line, closure.col,
            hint="capture the values the closure needs as locals, or make this an instance method")
    return f"::std::static_pointer_cast<{self.current_class}>(shared_from_this())"


def _check_closure_captures(self, closure, param_name, param2_name):
    """A closure sees its parameters, the names in its with:<...> list and the
    locals it declares — nothing else of the enclosing method. So, for a local
    or parameter of the enclosing scope that isn't captured:

      * `name = expr;` is an error. (It used to declare a new closure-local
        silently, so the enclosing variable never changed.)
      * reading it is an error. (It reached g++ as "not captured".)

    and every name in with:<...> must be visible in the enclosing scope.
    Declaring a new local, typed (`String s = ...;`) or with `const`, is fine;
    so is the bare `name = expr;` form for a name the enclosing scope doesn't
    have, which declares a closure-local as it does in a method."""
    outer = set()
    for scope in self.scope_stack:
        outer |= set(self.declared_vars.get(scope, set()))
    outer |= set(getattr(self, '_method_param_names', set()) or set())
    if getattr(self, '_in_closure', False):
        # a nested closure: the enclosing closure's own scope is in scope_stack
        outer |= set(getattr(self, '_closure_locals', None) or set())
    if not outer:
        return

    def err(node, msg):
        raise CodeGenError(msg, getattr(node, 'line', None) or getattr(closure, 'line', None),
                           getattr(node, 'col', None))

    visible = set()
    for cap in closure.captures:
        if cap.name == "self":
            continue
        if cap.name not in outer:
            err(closure, f"with:<{cap.name}> captures '{cap.name}', which isn't a local or "
                         f"parameter of the enclosing scope")
        visible.add(cap.alias or cap.name)
    for n in (param_name, param2_name):
        if n:
            visible.add(n)

    def hint(name):
        return (f"'{name}' is a local of the enclosing scope that this closure doesn't capture. "
                f"A closure sees only its parameters and what it lists in with:<...> — "
                f"add with:<{name}>")

    def check_expr(node):
        if node is None:
            return
        if isinstance(node, ClosureExpr):
            return                      # checked when it is generated, against this scope
        if isinstance(node, IdentifierExpr):
            if node.name in outer and node.name not in visible:
                err(node, hint(node.name))
            return
        if isinstance(node, TypeRefExpr):
            # A type, by lookup: every local of the enclosing scope is a value in this
            # body (resolve_names.py), however it is spelt — `const WIDTH = 78;` is an
            # IdentifierExpr, judged by the rule above, and `with:<WIDTH>` captures it.
            return
        if isinstance(node, (list, tuple)):
            for x in node:
                check_expr(x)
            return
        if hasattr(node, '__dataclass_fields__'):
            for f in node.__dataclass_fields__:
                v = getattr(node, f, None)
                if isinstance(v, (list, tuple)) or hasattr(v, '__dataclass_fields__'):
                    check_expr(v)

    def check_stmts(stmts):
        for st in stmts or []:
            if isinstance(st, VarDecl):
                check_expr(st.value)
                bare = st.type_annotation is None and not st.is_const
                if bare and st.name in outer and st.name not in visible:
                    err(st, hint(st.name).replace("doesn't capture.",
                                                  "doesn't capture, so this assignment can't change it."))
                visible.add(st.name)
            elif isinstance(st, RepeatStatement):
                check_expr(st.count)
                if st.index_name:
                    visible.add(st.index_name)
                check_stmts(st.body)
            elif isinstance(st, IfStatement):
                check_expr(st.condition)
                check_stmts(st.body)
                for ei in st.else_ifs:
                    check_expr(ei.condition)
                    check_stmts(ei.body)
                check_stmts(st.else_body)
            elif isinstance(st, UntilStatement):
                check_expr(st.condition)
                check_stmts(st.body)
            elif isinstance(st, GuardStatement):
                check_expr(st.condition)
                check_stmts(st.cleanup)
                check_expr(st.throw_expr)
                check_stmts(st.else_body)
            elif isinstance(st, TryCatchStatement):
                check_stmts(st.try_body)
                for c in st.catches:
                    if c.binding:
                        visible.add(c.binding)
                    check_stmts(c.body)
            elif isinstance(st, MatchStatement):
                check_expr(st.subject)
                for arm in st.arms:
                    for pat in arm.patterns:
                        b = getattr(pat, 'binding', None)
                        if b:
                            visible.add(b)
                        check_expr(getattr(pat, 'value', None))
                    check_stmts(arm.body)
            else:
                check_expr(st)

    check_stmts(closure.body)


# ── Closures as objects ──────────────────
#
# A closure handed to a selector whose manifest `closure_args` slot declares a
# `callback_class` is not a lambda: it is an instance of a generated subclass of
# that class — the captures are its fields, the body is its callback method, and
# `self` in the body is the object the API makes it part of (for ControlBus: the
# Subscription, reached through the base class's accessor). The class is emitted
# as a *local* class right before the statement that makes the send, and the
# send's slot receives `::std::make_shared<__YeetCb_N>(captures...)`.
#
#   closure_args: {"0": {"param_type": "ControlBusPacket", "async": true,
#                        "callback_class": {"base": "::Yeet::…::ClosurePacketHandler",
#                                           "method": "handlePacket",
#                                           "self_type": "Subscription",
#                                           "self_expr": "this->subscription()"}}}
#
# S3′ on this path: every capture is a field, so a value type is a copy — and
# assigning to a captured value type inside the body is an error (it would write
# the field and leave the outer local untouched). S1/S2 on this path: `self` is
# the callback object; a member reference that would need the enclosing object
# is an error pointing to `with:<self as app>`. `weak self as app` lowers to a
# weak_ptr field (the reserved spelling comes alive here).

def gen_callback_object(self, closure: ClosureExpr, meta: dict, send_line=None,
                        is_async=None, escaping: bool = False, bound: dict = None) -> str:
    cb = meta.get("callback_class") or {}
    # Closures as objects: the general owner. A slot with `"owner": "Invocation"`
    # (and no callback_class) lowers to a local subclass of ::Yeet::Core::Invocation whose
    # operator() is the body; `self` in the body is the object itself; the slot receives a
    # forwarding callable (yeet_owned_call) that keeps the object alive. An IN-FRAME slot
    # (a bare Do value: not async, not escaping) holds its captures BY REFERENCE, exactly as
    # the lambda it replaces did, so a reassignment reaches the outer local; a deferred slot
    # copies (S3′), as the Subscription path does.
    #
    #  (bound mode, `bound` = {"owner": T, "name": <the bound receiver's C++ name>,
    # "array_elem": (elem, is_typed)}): the owner is the RECEIVER of the send — a value
    # type (the Array a HOF walks, the Broker cell `update:do:` runs on) or the tree
    # `traverse:` was sent to. The send site evaluates the receiver ONCE into a named
    # binding (codegen_messages._owner_bound_send) and the owner object holds a const
    # reference to it for the duration of the call (these slots are synchronous and
    # non-escaping, so nothing is copied and nothing outlives the frame); `self` in the
    # body reads that reference — a read-only view of the receiver (S8: writing through it
    # is forbidden; the C++ const makes it a compile error). Captures are by reference, as
    # for every in-frame owner. The class is NOT hoisted in front of the statement: it is
    # emitted into the send site's binding scope (an immediately-invoked lambda), so a
    # receiver that is a temporary is evaluated once, where the send is — inside a loop
    # condition included.
    #
    #  (bound mode with "weak": True): the owner is the receiver of a send that
    # STORES the closure — a widget's `onClick:`, a Window's `onKey:` / dialog completion,
    # a Socket's `onReadable:` — so the owner object outlives the frame and is kept by the
    # owner itself. It holds a WEAK back-reference to the receiver (a strong one would be
    # the cycle owner → handler → owner: a leak), captures BY VALUE (S3′, deferred), and
    # `self` in the body is the owner locked for the duration of the call: the owner fires
    # its own handler, so it is alive then; should it ever not be (a handler shared out of
    # its owner), a void body is a no-op and a returning body reads a null owner.
    invocation = (not cb) and meta.get("owner") == "Invocation"
    weak_owner = bool(bound and bound.get("weak"))
    if bound:
        base = None
        method = "operator()"
        self_type = bound["owner"]
        self_expr = "__yeet_self" if weak_owner else "(this->__yeet_owner)"
    elif invocation:
        base = "::Yeet::Core::Invocation"
        method = "operator()"
        self_type = "Invocation"
        self_expr = "::std::static_pointer_cast<::Yeet::Core::Invocation>(this->shared_from_this())"
    else:
        base = cb.get("base")
        method = cb.get("method")
        self_type = cb.get("self_type")
        self_expr = cb.get("self_expr")
        if not (base and method and self_type and self_expr):
            raise CodeGenError("manifest callback_class needs base, method, self_type and self_expr",
                               closure.line, closure.col)
    if is_async is None:
        is_async = bool(meta.get("async"))
    # `is_async` here means DEFERRED (the object outlives the frame: copy captures). Whether
    # the body runs on a worker-pool thread is a separate fact — the slot's lane — and only
    # that gates the UI-only guard and the cross-lane capture rule (B.1: a 'main'/'loop'
    # handler runs on the main lane). A weak-owner (stored) slot is deferred by definition.
    if weak_owner:
        is_async = True
    cross_lane = bool(meta.get("async")) or meta.get("lane") == "background"
    by_ref = (bool(bound) and not weak_owner) or (invocation and not is_async and not escaping)   # in-frame owner object
    line = closure.line or send_line or 0

    param_name = closure.param_name
    param2_name = getattr(closure, 'param2_name', None)
    param2_type = getattr(closure, 'param2_type', None)
    if param2_name and not bound:
        raise CodeGenError("a callback-object closure takes one parameter", closure.line, closure.col)
    param_yeet = (closure.param_type.name if closure.param_type else None) or meta.get("param_type")
    # (COORDINATOR-design §4.10): a callback_class slot may take NO parameter —
    # the slot declares no param_type and the closure is the `@with:<…> do:{}` form (the
    # Coordinator's `register:usingInvocation:`, whose body is an Invocation's `run()`). A
    # closure that binds a parameter still needs its type known.
    cb_no_param = bool(cb) and not meta.get("param_type") and not closure.param_name
    if not param_yeet and not invocation and not bound and not cb_no_param:
        raise CodeGenError("a callback-object closure's parameter type is unknown", closure.line, closure.col)
    if bool(cb) and closure.param_name and not meta.get("param_type"):
        raise CodeGenError(
            f"this closure slot takes no parameter — write it as @with:<captures> do:{{ … }} "
            f"(the body's `self` is its owner)", closure.line, closure.col)
    # the overriding method may RETURN a value (`::std::string run override` for an
    # inline Invocation). Declared on the callback_class as `returns` (a Yeet type); absent = void.
    _cb_ret_yeet = cb.get("returns") if cb else None
    _cb_ret_cpp = "void"
    if _cb_ret_yeet:
        _prim_ret = {"Int": "int64_t", "Float": "double", "Bool": "bool", "String": "::std::string"}
        if _cb_ret_yeet in _prim_ret:
            _cb_ret_cpp = _prim_ret[_cb_ret_yeet]
        elif self.receiver_form(_cb_ret_yeet) == "value":
            _cb_ret_cpp = self._cpp_name(_cb_ret_yeet)
        else:
            _cb_ret_cpp = f"::std::shared_ptr<{self._cpp_name(_cb_ret_yeet)}>"
    if bound and param_name and not param_yeet:
        raise CodeGenError("a receiver-owned closure's parameter type is unknown", closure.line, closure.col)
    _prim = {"Int": "int64_t", "Float": "double", "Bool": "bool", "String": "::std::string"}

    def _param_cpp_of(yt, ann, top=True):
        # The C++ spelling of a closure parameter. Bound mode takes every parameter by
        # const reference: the HOF helpers and the tree walk hand the body lvalues (an
        # element, the ancestors vector) that the generic lambda bound by reference, so the
        # owner object binds the same way and copies nothing.
        if yt in _prim:
            cpp = _prim[yt]                  # an `Int Do` / `String Do` body's parameter
        elif yt == "Array":
            # a container parameter (traverse's `ancestors`): the element type comes from
            # the annotation (`Array#T`) or the slot's declared default (param2_default.elem)
            elem = (getattr(ann, "element_type", "") or None) if ann is not None else None
            if not elem and param2_name and yt == (param2_type.name if param2_type else None):
                elem = ((meta.get("param2_default") or {}).get("elem"))
            if not elem:
                raise CodeGenError(
                    "the closure's Array parameter needs an element type here (Array#T): the "
                    "owner object spells its parameters", closure.line, closure.col)
            cpp = f"::std::vector<{_param_cpp_of(elem, None, top=False)}>"
        elif self.receiver_form(yt) == "value":
            cpp = self._cpp_name(yt)
        else:
            cpp = f"::std::shared_ptr<{self._cpp_name(yt)}>"
        return f"const {cpp}&" if (bound and top) else cpp

    if param_yeet:
        param_cpp = _param_cpp_of(param_yeet, closure.param_type)
    else:
        param_cpp = None   # a no-parameter body: `void operator()()`
    param2_cpp = _param_cpp_of(param2_type.name, param2_type) if (param2_name and param2_type) else None

    # The enclosing scope's rules first: captures must be locals, and the body
    # must not reach past its captures.
    _check_closure_captures(self, closure, param_name, param2_name)

    # S3′: a captured value type is a copy; writing it inside the body changes
    # the field, never the outer local — an error, not a surprise. (Not for an
    # in-frame owner object, whose fields are references.)
    for cap in closure.captures:
        if cap.name == "self" or by_ref:
            continue
        nm = cap.alias or cap.name
        if self._closure_assigns_var(closure.body, nm):
            t = self._var_types.get(cap.name)
            if t is None or self.receiver_form(t) == "value":
                raise CodeGenError(
                    f"'{nm}' is captured by copy (a field of the closure object): assigning to it "
                    f"inside the closure body leaves the outer '{cap.name}' unchanged",
                    closure.line, closure.col,
                    hint="accumulate into a reference type (a MutableString, a counter object) — "
                         "or, for a loop that must update outer locals, use `repeat`")

    # S1/S2: `self` is the callback object. A member that isn't on its type can
    # only mean the enclosing object — which must be captured under a name.
    _check_callback_self_use(self, closure, self_type)

    # (Step C, deliverable 4) The capture third row, for a cross-lane (worker-pool) slot:
    # each capture must be a value or a serialized object. Classifier runs always;
    # enforced as a hard error by DEFAULT (Step D, landed); YEET_STRICT_LANES=0 opts out.
    if cross_lane:
        self._check_cross_lane_captures(closure, getattr(self, 'current_class', None)
                                        or getattr(self, '_ext_self_type', None))
    elif meta.get("lane") == "loop":
        self._record_loop_roots(closure)

    # Fields: one per capture, typed from what they're initialised with (decltype
    # of a local is an unevaluated use, which a local class may make), so no
    # Yeet→C++ type mapping is needed here. `self as app` is a shared owner of
    # the enclosing object, `weak self as app` a weak_ptr to it.
    seq = getattr(self, '_callback_class_seq', 0) + 1
    self._callback_class_seq = seq
    cls = f"__YeetCb_{seq}"

    # The field types are spelt as aliases *before* the class (a `decltype(x) x;`
    # member would "change the meaning" of x inside the class, [basic.scope.class]).
    aliases, fields, ctor_params, ctor_inits, ctor_args, weak_binds = [], [], [], [], [], []
    if weak_owner:
        # the owner: a weak back-reference to the receiver the send site bound (a
        # shared_ptr; its element type is the owner's); locked at the top of the body
        aliases.append(f"using {cls}_t_owner = typename ::std::decay_t<decltype({bound['name']})>::element_type;")
        fields.append(f"::std::weak_ptr<{cls}_t_owner> __yeet_owner;")
        ctor_params.append(f"const ::std::shared_ptr<{cls}_t_owner>& __yeet_owner_")
        ctor_inits.append("__yeet_owner(__yeet_owner_)")
        ctor_args.append(bound["name"])
    elif bound:
        # the owner: a const reference to the receiver the send site bound (first field,
        # first constructor argument); `self` in the body is this reference
        aliases.append(f"using {cls}_t_owner = ::std::decay_t<decltype({bound['name']})>;")
        fields.append(f"const {cls}_t_owner& __yeet_owner;")
        ctor_params.append(f"const {cls}_t_owner& __yeet_owner_")
        ctor_inits.append("__yeet_owner(__yeet_owner_)")
        ctor_args.append(bound["name"])
    for cap in closure.captures:
        nm = cap.alias or cap.name
        alias_t = f"{cls}_t_{nm}"
        field = nm
        # D21 `copy` snapshot on the stored path (an object whose captures are members): the
        # copyability allow-list is the same as the lambda path (_copy_capture_plan) — a value or
        # a collection of values becomes an ordinary by-value member (already a detached copy on
        # this path); a @copyable native (DataTree) deep-copies in the constructor, unhomed → local;
        # a user class or a live resource is refused. `copy self` is a user class → refused here.
        _copy_native = None
        if cap.copy:
            _ckind, _cmethod = _copy_capture_plan(self, cap, closure.line, closure.col)
            _copy_native = _cmethod if _ckind == "native" else None
        if cap.name == "self":
            owner = _enclosing_self_owner(self, closure, nm)
            if cap.weak:
                # A weak field, read through a lock at the top of the method —
                # as a weak property is (yeet_weak_lock) — so the body sees `nm`
                # as a nullable local: null once the enclosing object is gone.
                aliases.append(f"using {alias_t} = ::std::weak_ptr<::std::decay_t<decltype({owner})>::element_type>;")
                field = f"__weak_{nm}"
                weak_binds.append(f"auto {nm} = ::Yeet::Core::yeet_weak_lock({field});")
            else:
                aliases.append(f"using {alias_t} = ::std::decay_t<decltype({owner})>;")
            init = owner
        elif cap.weak:
            # weak <local> on the stored path: a weak_ptr member, locked at the top of the body
            # (mirrors weak self). The pointee is derived with decltype — no Yeet→C++ type lookup.
            _wt = (self._var_types.get(cap.name) or "").rstrip("?")
            if _wt in _VALUE_TYPES or self._is_enum_type(_wt):
                raise CodeGenError(
                    f"`weak {cap.name}` — a weak capture needs an object to hold weakly; {_wt} is a "
                    f"value. Capture it strongly (drop `weak`).", closure.line, closure.col)
            aliases.append(f"using {alias_t} = ::std::weak_ptr<typename ::std::decay_t<decltype({cap.name})>::element_type>;")
            field = f"__weak_{nm}"
            init = cap.name   # a shared_ptr src, stored weakly (implicit weak_ptr(shared_ptr))
            weak_binds.append(f"auto {nm} = ::Yeet::Core::yeet_weak_lock({field});")
        else:
            aliases.append(f"using {alias_t} = ::std::decay_t<decltype({cap.name})>;")
            if _copy_native:
                # `copy` of a @copyable native: a deep copy (guarding null), unhomed → local in the body
                init = f"({cap.name} ? {cap.name}->{_copy_native}() : nullptr)"
            else:
                init = cap.name
                # a native `handle` captured into a cross-lane body MOVES: the
                # body's lane adopts the field on entry (see gen_closure for the lambda form). Not for a
                # `copy` snapshot (a value/collection is no handle).
                if cross_lane and self._homelane_checks_on():
                    _ctype = (self._var_types.get(cap.name) or '').rstrip('?')
                    _creg = getattr(self, '_bandolier', None)
                    if (_creg is not None and _creg.lane_kind(_ctype) == 'handle'
                            and (_creg.types.get(_ctype) or {}).get('form') == 'ptr'):
                        weak_binds.append(f"::Yeet::Core::rt::yeet_adopt_handle(this->{field});   // H9: moved into this lane")
        if by_ref and cap.name != "self" and not cap.copy and not cap.weak:
            # in-frame: the field IS the outer local (a reference), as the lambda's
            # by-reference capture was; the object lives only for the call. A `copy` snapshot
            # and a `weak` capture are always by value (their own detached member).
            fields.append(f"{alias_t}& {field};")
            ctor_params.append(f"{alias_t}& {field}_")
            ctor_inits.append(f"{field}({field}_)")
        else:
            fields.append(f"{alias_t} {field};")
            ctor_params.append(f"{alias_t} {field}_")
            ctor_inits.append(f"{field}(::std::move({field}_))")
        ctor_args.append(init)

    # ── body emission, with the closure-scope discipline gen_closure uses ──
    old = (getattr(self, '_in_closure', False), getattr(self, '_closure_captures', None),
           getattr(self, '_closure_param_name', None), getattr(self, '_closure_locals', None),
           getattr(self, '_thread_context', 'ui'), getattr(self, '_ext_self', None),
           getattr(self, '_ext_self_type', None), self.current_class,
           self.current_method_is_class_method, getattr(self, 'current_return_type', None))
    self._in_closure = True
    self._closure_param_name = param_name
    old_closure_param_names = getattr(self, '_closure_param_names', set())
    self._closure_param_names = {n for n in (param_name, getattr(closure, 'param2_name', None)) if n}
    old_std_string_return = getattr(self, '_std_string_return', False)
    # the closure body IS this override's body: a native `::std::string` return takes a
    # materialised string, not a Value (the Value → const std::string& conversion is explicit)
    self._std_string_return = (_cb_ret_cpp == "::std::string")
    self._closure_captures = {cap.alias or cap.name for cap in closure.captures}
    self._closure_locals = set()
    old_closure_decls = getattr(self, '_closure_decls', None)
    self._closure_decls = set()   # every name DECLARED in this body
    old_callback_fields = getattr(self, '_callback_fields', None)
    # the body's captures are members of the generated class: a lambda nested in
    # the body reaches them through `this` (gen_closure)
    self._callback_fields = {(cap.alias or cap.name) for cap in closure.captures if not cap.weak}
    old_offload = getattr(self, '_offload_body', False)
    _old_unhomed = set(getattr(self, '_unhomed_locals', ()))   # P2-2: scope unhomed-local tracking to this body
    if cross_lane:
        self._thread_context = 'background'
        # (H6) an `offload:` body (slot `lane: pool`, recorded `unbound`) always runs on the pool:
        # blocking there blocks nobody. A subscribeAsync: body may be a reactor's.
        self._offload_body = bool(meta.get('unbound'))
        self._note_cross_lane_body(closure)
    elif meta.get("lane") == "loop":
        # C.3: a loop-lane handler (Socket/EventLoop callback) may run on the home
        # lane or a worker reactor lane; the compiler cannot tell, and since
        # it need not: every call to a home-laned object is the same synchronous hop,
        # inline when the handler is on the object's lane (rt::yeet_run_on decides).
        self._thread_context = 'loop'
        self._offload_body = False
        self._note_cross_lane_body(closure)
    # `self` is the callback object: the same seam an extension body uses to make
    # `self` something other than `this` (design §6).
    self._ext_self = self_expr
    self._ext_self_type = self_type
    self.current_class = None
    self.current_method_is_class_method = False
    self.current_return_type = None

    _old_alias = {}
    for cap in closure.captures:
        nm = cap.alias or cap.name
        _check_value_in_capture(self, cap, bool(meta.get('unbound')), closure)
        _old_alias[nm] = ((nm in self._var_types, self._var_types.get(nm)),
                          (nm in self._array_elem_types, self._array_elem_types.get(nm)),
                          (nm in self._var_nullable, self._var_nullable.get(nm)))
        if cap.name == "self":
            # typed as the enclosing object was, before the override above
            self._var_types[nm] = old[6] or old[7]
            self._array_elem_types.pop(nm, None)
            self._var_nullable[nm] = bool(cap.weak)
        elif cap.alias:
            for _table in (self._var_types, self._array_elem_types, self._var_nullable):
                if cap.name in _table:
                    _table[cap.alias] = _table[cap.name]
                else:
                    _table.pop(cap.alias, None)
        if cap.weak and cap.name != "self":
            # weak <local>: the body sees the bound name as nullable (null once the referent is
            # gone), so a plain send is the ordinary null-safety error. Saved above, restored below.
            self._var_nullable[nm] = True
    old_param_type = (param_name in self._var_types, self._var_types.get(param_name)) if param_name else None
    _old_param_nul = (param_name in self._var_nullable, self._var_nullable.get(param_name)) if param_name else None
    added_value_binding = False
    if param_name and param_yeet:
        self._var_types[param_name] = param_yeet
        self._bind_param_nullability(param_name, closure.param_type)
        if self.receiver_form(param_yeet) == "value":
            self._value_type_bindings.add(param_name)
            added_value_binding = True
    _old_param2 = None
    if param2_name and param2_type:
        _old_param2 = ((param2_name in self._var_types, self._var_types.get(param2_name)),
                       (param2_name in self._array_elem_types, self._array_elem_types.get(param2_name)))
        self._var_types[param2_name] = param2_type.name
        _p2elem = (getattr(param2_type, "element_type", "") or None) or (meta.get("param2_default") or {}).get("elem")
        if param2_type.name == "Array" and _p2elem:
            self._array_elem_types[param2_name] = _p2elem
        else:
            self._array_elem_types.pop(param2_name, None)
    # an Array owner: `self` is the receiver array, so `[self at:i]` / `self.count` need
    # its element type (codegen._receiver_array_elem reads this for a SelfExpr receiver)
    _old_self_elem = getattr(self, '_ext_self_array_elem', None)
    self._ext_self_array_elem = bound.get("array_elem") if bound else None

    old_scope_stack = self.scope_stack[:]
    old_declared_vars = {k: set(v) for k, v in self.declared_vars.items()}
    scope_id = f"__callback_{id(closure)}"
    seed = set(self._closure_captures)
    if param_name:
        seed.add(param_name)
    if param2_name:
        seed.add(param2_name)
    self.scope_stack = [scope_id]
    self.declared_vars = {scope_id: seed}
    nn_outer = self._narrowed_nonnull
    self._narrowed_nonnull = set()

    old_output, old_indent = self.output, self.indent_level
    self.output = []
    self.indent_level = 2
    src_file = getattr(self, 'current_source_file', None) or getattr(self, 'yeet_source_file', '') or ''
    # The frame is the enclosing method's label plus " closure" (design, Phase 1:
    # a frame of its own, readable in a crash trace): "App::main closure".
    enclosing = next((lbl for lbl in reversed(old_scope_stack) if "::" in str(lbl)), None)
    # nested in another owner body (a socket's onReadable: inside its onConnection:): the
    # outer body's method label carries through, so the frame still names the method
    _outer_label = getattr(self, '_owner_frame_label', None)
    owner_label = (yeet_text(str(enclosing)) if enclosing
                   else _outer_label if _outer_label
                   else (yeet_text(old[7]) if old[7] else "closure"))
    _old_frame_label = _outer_label
    self._owner_frame_label = owner_label
    if self._traces_on():
        self.emit(f'::Yeet::Core::_YeetFrameGuard _yeet_frame("{owner_label} closure", "{self._display_source_path(src_file)}", {line});')
    if weak_owner:
        # `self` is the owner, locked for this call; a void body whose owner is gone is a no-op
        self.emit("auto __yeet_self = ::Yeet::Core::yeet_weak_lock(this->__yeet_owner);")
        if not _closure_returns_value(closure.body):
            self.emit("if (!__yeet_self) return;")
    for wb in weak_binds:
        self.emit(wb)
    try:
        for stmt in closure.body:
            self.gen_statement(stmt)
    finally:
        body_lines = self.output
        self.output, self.indent_level = old_output, old_indent
        self._narrowed_nonnull = nn_outer
        self.scope_stack = old_scope_stack
        self.declared_vars = old_declared_vars
        self._closure_param_names = old_closure_param_names
        self._std_string_return = old_std_string_return
        (self._in_closure, self._closure_captures, self._closure_param_name, self._closure_locals,
         self._thread_context, self._ext_self, self._ext_self_type, self.current_class,
         self.current_method_is_class_method, self.current_return_type) = old
        self._closure_decls = old_closure_decls
        self._offload_body = old_offload
        self._unhomed_locals = _old_unhomed
        self._callback_fields = old_callback_fields
        self._owner_frame_label = _old_frame_label
        for nm, saved in _old_alias.items():
            for _table, (_had, _val) in zip((self._var_types, self._array_elem_types, self._var_nullable), saved):
                if _had:
                    _table[nm] = _val
                else:
                    _table.pop(nm, None)
        if param_name:
            if old_param_type[0]:
                self._var_types[param_name] = old_param_type[1]
            else:
                self._var_types.pop(param_name, None)
            if _old_param_nul[0]:
                self._var_nullable[param_name] = _old_param_nul[1]
            else:
                self._var_nullable.pop(param_name, None)
            if added_value_binding:
                self._value_type_bindings.discard(param_name)
        if _old_param2 is not None:
            for _table, (_had, _val) in zip((self._var_types, self._array_elem_types), _old_param2):
                if _had:
                    _table[param2_name] = _val
                else:
                    _table.pop(param2_name, None)
        self._ext_self_array_elem = _old_self_elem

    # ── the class, hoisted in front of the statement that sends it (an Invocation or a
    # callback_class owner), or handed back to the send site (a bound receiver owner) ──
    if param_cpp is None:
        param_decl = ""
    else:
        param_decl = f"{param_cpp} {param_name}" if param_name else param_cpp
    if param2_cpp:
        param_decl = f"{param_decl}, {param2_cpp} {param2_name}"
    if bound:
        _sink_output, _sink_indent = self.output, self.indent_level
        self.output, self.indent_level = [], 0
    for a in aliases:
        self.emit(a)
    if bound:
        self.emit(f"struct {cls} final {{   // closure object: `self` is the bound {self_type} (yeet:{line})")
    else:
        self.emit(f"struct {cls} final : public {base} {{   // closure object (yeet:{line})")
    for f in fields:
        self.emit(f"    {f}")
    if bound:
        self.emit(f"    explicit {cls}({', '.join(ctor_params)}) : {', '.join(ctor_inits)} {{}}")
        self.emit(f"    auto {method}({param_decl}) {{")
    elif invocation:
        # the owner's default label: "<Class>::<method> closure" (settable from the body)
        _ctor_body = f'{{ this->setLabel("{owner_label} closure"); }}'
        if ctor_params:
            self.emit(f"    explicit {cls}({', '.join(ctor_params)}) : {', '.join(ctor_inits)} {_ctor_body}")
        else:
            self.emit(f"    {cls}() {_ctor_body}")
        self.emit(f"    void {method}({param_decl}) {{")
    else:
        if ctor_params:
            self.emit(f"    explicit {cls}({', '.join(ctor_params)}) : {', '.join(ctor_inits)} {{}}")
        self.emit(f"    {_cb_ret_cpp} {method}({param_decl}) override {{")
    # Re-base the body under the method: two levels deeper than the class.
    nonblank = [ln for ln in body_lines if ln.strip()]
    base = min((len(ln) - len(ln.lstrip(" ")) for ln in nonblank), default=0)
    pad = "    " * (old_indent + 2)
    for ln in nonblank:
        self.emit_raw(pad + ln[base:])
    self.emit("    }")
    self.emit("};")
    if bound:
        # the class lines go to the send site, which emits them inside the receiver's
        # binding scope; a value owner's object lives only for the call (a stack value,
        # no shared_ptr); a weak owner's is heap-held by the forwarding callable the
        # owner stores
        class_lines = self.output
        self.output, self.indent_level = _sink_output, _sink_indent
        self._pending_owner_bind = {"name": bound["name"], "lines": class_lines}
        if weak_owner:
            return f"::Yeet::Core::yeet_owned_call(::std::make_shared<{cls}>({', '.join(ctor_args)}))"
        return f"{cls}({', '.join(ctor_args)})"
    if invocation:
        return f"::Yeet::Core::yeet_owned_call(::std::make_shared<{cls}>({', '.join(ctor_args)}))"
    return f"::std::make_shared<{cls}>({', '.join(ctor_args)})"


def _closure_return_exprs(nodes) -> list:
    """The value expressions of every `return <expr>` in a closure body that is the
    closure's own (not a nested closure's), in source order."""
    out = []

    def _walk(n):
        if n is None:
            return
        if isinstance(n, ClosureExpr):
            return
        if isinstance(n, ReturnStatement):
            if n.value is not None:
                out.append(n.value)
            return
        if isinstance(n, (list, tuple)):
            for x in n:
                _walk(x)
            return
        if hasattr(n, "__dataclass_fields__"):
            for f in n.__dataclass_fields__:
                _walk(getattr(n, f, None))
    _walk(nodes)
    return out

def _closure_returns_value(nodes) -> bool:
    """True if the closure body has a `return <expr>` of its own (not inside a nested
    closure): the owner object's operator() then deduces a value type, so no bare
    `return;` guard can be emitted ahead of it."""
    found = [False]

    def _walk(n):
        if found[0] or n is None:
            return
        if isinstance(n, ClosureExpr):
            return
        if isinstance(n, ReturnStatement):
            if n.value is not None:
                found[0] = True
            return
        if isinstance(n, (list, tuple)):
            for x in n:
                _walk(x)
            return
        if hasattr(n, "__dataclass_fields__"):
            for f in n.__dataclass_fields__:
                _walk(getattr(n, f, None))
    _walk(nodes)
    return found[0]


def _check_callback_self_use(self, closure, self_type):
    """Inside a callback-object body `self` is the callback object (S2). A
    property or selector on `self` that the callback object's type doesn't have
    can only be meant for the enclosing object, which S1 says is reached through
    a named capture — so say that, instead of the type-routing error g++ or the
    ladder would give."""
    reg = getattr(self, '_bandolier', None)

    def has_member(sel):
        if reg is None:
            return True
        # The Window's INSTANCE surface (addChild:, fireKey:, clearKeyHandlers, …) is
        # hardcoded in codegen_messages, not declared in ui.manifest, so a member can't be judged here: let the ladder route it.
        if self_type == "Window":
            return True
        # the registry is keyed by selector_key ("setLabel:" -> "setLabel"); a keyword
        # send looked up with its colons never matched (latent until the first owner
        # type with a keyword selector — Invocation's setLabel:)
        key = "_".join(p for p in sel.split(":") if p)
        if (reg.routing_entry(self_type, key) is not None
                or reg.routing_entry(self_type, sel) is not None
                or reg._property_entry(self_type, sel) is not None):
            return True
        # a widget owner reaches the selectors the dispatcher routes through
        # its categories — UIElement (setVisible:, …), UIStyleable (setBackgroundColor:, …),
        # UIContainer — exactly as a send to the widget outside the closure would
        try:
            from .codegen_messages import _UI_WIDGET_TYPES, _UI_ELEMENT_WIDGET_NAMES
        except ImportError:
            from codegen_messages import _UI_WIDGET_TYPES, _UI_ELEMENT_WIDGET_NAMES
        if self_type in _UI_WIDGET_TYPES or self_type in _UI_ELEMENT_WIDGET_NAMES or self_type in self.classes:
            cats = ["UIElement", "UIStyleable"]
            if self._is_container_type(self_type):
                cats.append("UIContainer")
            for cat in cats:
                if (reg.routing_entry(cat, key) is not None or reg.routing_entry(cat, sel) is not None
                        or reg._property_entry(cat, sel) is not None):
                    return True
        return False

    def err(node, what):
        raise CodeGenError(
            f"in this closure `self` is its {self_type}, which has no {what}; the enclosing "
            f"object is not `self` here",
            getattr(node, 'line', None) or closure.line, getattr(node, 'col', None),
            hint="capture it under a name: with:<self as app> … [app …]")

    def walk(node):
        if node is None:
            return
        if isinstance(node, (list, tuple)):
            for x in node:
                walk(x)
            return
        if isinstance(node, MessageSend) and isinstance(node.receiver, SelfExpr):
            sel = ":".join(p.selector for p in node.parts if p.selector)
            if node.parts and any(p.argument is not None for p in node.parts):
                sel = "".join(p.selector + ":" for p in node.parts if p.selector)
            if not has_member(sel):
                err(node, f"`{sel}`")
        elif isinstance(node, DotAccess) and isinstance(node.receiver, SelfExpr):
            if not has_member(node.property_name):
                err(node, f"property `{node.property_name}`")
        if hasattr(node, '__dataclass_fields__'):
            for f in node.__dataclass_fields__:
                v = getattr(node, f, None)
                if isinstance(v, (list, tuple)) or hasattr(v, '__dataclass_fields__'):
                    walk(v)

    walk(closure.body)


def gen_closure_expr(self, expr: Expression) -> str:
    old_in_closure = getattr(self, '_in_closure', False)
    self._in_closure = True
    result = self.gen_expr(expr)
    self._in_closure = old_in_closure
    return result

def gen_stmt_inline(self, stmt: Statement) -> str:
    if isinstance(stmt, ReturnStatement):
        if stmt.value:
            return f"return {self.gen_expr(stmt.value)};"
        return "return;"
    elif isinstance(stmt, ExprStatement):
        return f"{self.gen_expr(stmt.expression)};"
    elif isinstance(stmt, VarDecl):
        val = self.gen_expr(stmt.value) if stmt.value else ""
        # If this name is a captured variable, assign without redeclaring
        if getattr(self, '_in_closure', False) and getattr(self, '_closure_captures', None):
            if stmt.name in self._closure_captures:
                return f"{stmt.name} = {val};"
        # If already declared in this closure body, assign without redeclaring
        closure_locals = getattr(self, '_closure_locals', None)
        if closure_locals is not None and stmt.name in closure_locals:
            return f"{stmt.name} = {val};"
        # Track type for subsequent statements in closure body
        if stmt.type_annotation:
            self._var_types[stmt.name] = stmt.type_annotation.name
        elif stmt.value:
            inferred = self._infer_type(stmt.value)
            if inferred:
                self._var_types[stmt.name] = inferred
        # Track nullability for subsequent statements (null_safety design B-1/B-2).
        _rhs_nul = stmt.value is not None and self._expr_is_nullable(stmt.value)
        self._var_nullable[stmt.name] = bool(
            (stmt.type_annotation and getattr(stmt.type_annotation, 'nullable', False))
            or _rhs_nul)
        if stmt.value is not None and not _rhs_nul:
            self._narrowed_nonnull.add(stmt.name)
        else:
            self._narrowed_nonnull.discard(stmt.name)
        # Track array element type — split:/lines/words always return []String
        if stmt.value and isinstance(stmt.value, MessageSend):
            _recv_type = self._infer_type(stmt.value.receiver)
            _sel = [p.selector for p in stmt.value.parts if p.selector]
            if _recv_type == "String" and _sel and _sel[0] in ("split", "lines", "words"):
                self._array_elem_types[stmt.name] = "String"
        # Record this as a declared local
        if closure_locals is not None:
            closure_locals.add(stmt.name)
        if getattr(self, '_closure_decls', None) is not None:
            self._closure_decls.add(stmt.name)
        if stmt.value:
            prefix = "const " if stmt.is_const else ""
            return f"{prefix}auto {stmt.name} = {val};"
        return f"auto {stmt.name};"
    elif isinstance(stmt, Assignment):
        target = self.gen_expr(stmt.target)
        value = self.gen_expr(stmt.value)
        return f"{target} = {value};"
    elif isinstance(stmt, IfStatement):
        return self.gen_if_inline(stmt)
    elif isinstance(stmt, RepeatStatement):
        return self.gen_repeat_inline(stmt)
    elif isinstance(stmt, UntilStatement):
        cond_expr = self.gen_expr(stmt.condition)
        inner = " ".join(self.gen_stmt_inline(s) for s in stmt.body)
        return f"while (!({cond_expr})) {{ {inner} }}"
    elif isinstance(stmt, MatchStatement):
        return self.gen_match_inline(stmt)
    else:
        return f"/* TODO: {type(stmt).__name__} */"

def gen_match_inline(self, stmt) -> str:
    """Generate a match statement as an inline string for use inside closures."""
    # Capture emit output into a temporary buffer, suppressing source-map comments
    # (// yeet:N comments break inline code since everything is on one line)
    old_output = self.output
    old_indent = self.indent_level
    old_suppress = getattr(self, '_suppress_markers', False)
    self.output = []
    self.indent_level = 0
    self._suppress_markers = True
    self.gen_match(stmt)
    self._suppress_markers = old_suppress
    lines = self.output
    self.output = old_output
    self.indent_level = old_indent
    return " ".join(line.strip() for line in lines if line.strip())

def gen_if_inline(self, stmt: IfStatement) -> str:
    parts = [f"if ({self.gen_expr(stmt.condition)}) {{"]
    for s in stmt.body:
        parts.append(f" {self.gen_stmt_inline(s)}")
    parts.append(" }")
    for ei in stmt.else_ifs:
        parts.append(f" else if ({self.gen_expr(ei.condition)}) {{")
        for s in ei.body:
            parts.append(f" {self.gen_stmt_inline(s)}")
        parts.append(" }")
    if stmt.else_body:
        parts.append(" else {")
        for s in stmt.else_body:
            parts.append(f" {self.gen_stmt_inline(s)}")
        parts.append(" }")
    return "".join(parts)

def gen_repeat_inline(self, stmt: RepeatStatement) -> str:
    count = self.gen_expr(stmt.count)
    if stmt.index_name:
        header = f"for (int64_t {stmt.index_name} = 0; {stmt.index_name} < {count}; ++{stmt.index_name})"
    else:
        # Use a unique var name to avoid shadowing in nested repeats
        header = f"for (int64_t _yeet_ri = 0; _yeet_ri < {count}; ++_yeet_ri)"
    # The counter is an Int (loop-local) — so [i toString] etc. route through the
    # Int sugar, not the pointer `->` default. Mirrors gen_repeat.
    _had = stmt.index_name in self._var_types if stmt.index_name else False
    _old = self._var_types.get(stmt.index_name) if stmt.index_name else None
    if stmt.index_name:
        self._var_types[stmt.index_name] = "Int"
    inner = " ".join(self.gen_stmt_inline(s) for s in stmt.body)
    if stmt.index_name:
        if _had:
            self._var_types[stmt.index_name] = _old
        else:
            self._var_types.pop(stmt.index_name, None)
    return f"{header} {{ {inner} }}"

# ------------------------------------------------------------------
# Main entry point
# ------------------------------------------------------------------

def gen_main_if_needed(self, program: Program):
    # ── YeetTest runner main — takes priority if any test classes exist ──
    test_classes = []
    for decl in program.declarations:
        if isinstance(decl, ClassDecl) and self._is_yeettest_subclass(decl):
            test_classes.append(decl.name)

    # The built-in C++ test main was removed along with the C++ test runtime.
    # Under the pure-Yeet runtime the generated TestMain (from Testing.yeet
    # injection) is the entry point; see the App::main loop below.

    # ── Normal App::main ─────────────────────────────────────────────────
    # A program has one entry point. Two classes with `+ main` used to build, and
    # run whichever the declaration order put first — silently (
    # N-4). Under `yeet test` the generated TestMain is the entry and a
    # merged app's own main is not emitted, so the rule does not apply there.
    if not getattr(self, 'pure_test_runtime', False):
        _mains = [d for d in program.declarations if isinstance(d, ClassDecl)
                  and any(isinstance(m, MethodDecl) and m.is_class_method
                          and m.selector_parts == ['main'] for m in self.flatten_members(d))]
        if len(_mains) > 1:
            try:
                from .codegen import CodeGenError
            except ImportError:
                from codegen import CodeGenError
            _names = " and ".join(f"'{d.name}'" for d in _mains[:2]) + \
                     (f" (and {len(_mains) - 2} more)" if len(_mains) > 2 else "")
            raise CodeGenError(
                f"a program has one entry point, and {_names} both declare `+ main`.",
                getattr(_mains[1], "line", None), getattr(_mains[1], "col", None),
                hint="keep `+ main` in one class; rename the other method, or move that "
                     "class's entry into its own target in yeet.json.")
        # `- (void) main`: the entry point is a class method — there is no object
        # to send it to when the program starts. It used to end at the linker
        # ("undefined reference to `main'").
        if not _mains and not os.environ.get("YEET_N3_OFF"):
            for d in program.declarations:
                if not isinstance(d, ClassDecl):
                    continue
                for m in self.flatten_members(d):
                    if isinstance(m, MethodDecl) and not m.is_class_method \
                            and m.selector_parts == ['main'] and not m.params:
                        try:
                            from .codegen import CodeGenError
                        except ImportError:
                            from codegen import CodeGenError
                        raise CodeGenError(
                            f"'main' in class '{d.name}' is declared as an instance method (`-`), "
                            f"and the entry point is a class method",
                            getattr(m, "line", None), getattr(m, "col", None),
                            hint="write `+ (void) main { … }`")
    for decl in program.declarations:
        if isinstance(decl, ClassDecl):
            # Under --pure-test-runtime the generated TestMain is the entry; a
            # merged app's own main (e.g. App::main) must not be emitted too,
            # or we'd get two int main() definitions. The driver marks the
            # TestMain it generates (`::app::TestMain`, imports D13).
            if getattr(self, 'pure_test_runtime', False) and not getattr(decl, '_test_main', False):
                continue
            for member in self.flatten_members(decl):
                if isinstance(member, MethodDecl) and member.is_class_method:
                    if member.selector_parts == ['main']:
                        src = getattr(self, 'current_source_file', None) or getattr(self, 'yeet_source_file', '') or ''
                        self.blank()
                        self.emit("int main(int argc, char* argv[]) {")
                        self.indent()
                        self.emit(f'::Yeet::Core::_yeet_install_signals("{self._display_source_path(src)}");')
                        if self.links("Yeet.Foundation.OS"):
                            self.emit("for (int i = 0; i < argc; ++i) ::Yeet::Foundation::OS::OS::_yeet_os_args.push_back(::std::string(argv[i]));")
                        # Establish the main lane at startup (A.1/L0.1): bind THIS
                        # thread as the main lane before App::main() runs, so the one
                        # authoritative identity is set early and deterministically —
                        # before any after:do: thread or background publish could claim
                        # it. Emitted only for programs that consult the lane (ControlBus
                        # delivery identity, UI on-thread checks), so compute-only output
                        # stays byte-identical.
                        if self._uses_lanes() or self.links("Yeet.Graphics.UI"):
                            self.emit("::Yeet::Core::rt::LaneRegistry::instance().main().bind_current_thread();")
                        # A.2 (headless loop-driven, L0.2): a loop-driven program with no
                        # window has nothing to own the main thread's wake, so an off-main
                        # sync publish posted to the main lane's mailbox would sit there
                        # until the single exit drain. Give the lane a wake that schedules a
                        # mailbox drain on the loop: post() (from a worker) rouses the loop,
                        # which drains on the main thread each turn — continuous delivery.
                        # A windowed program's Window::create installs its own wake (the
                        # window pumps the thread), so UI is excluded here to avoid clobbering
                        # it; only emitted when the loop is actually driven (ref'd fds exist).
                        if (self._uses_lanes()
                                and self._drains_event_loop()
                                and not self.links("Yeet.Graphics.UI")):
                            self.emit("::Yeet::Core::rt::LaneRegistry::instance().main().set_wake([]{ "
                                      "::Yeet::Foundation::EventLoop::EventLoop::shared().postToLoop([]{ "
                                      "::Yeet::Core::rt::LaneRegistry::instance().main().drain(); }); });")
                        # C1.2: start the worker reactor lanes (reactor-per-core). start()
                        # reads YEET_LANES — unset/0 spawns nothing, so a program at the dark
                        # default is RUNTIME-identical to pre-C1 (R4). Gated on EventLoop being
                        # in the build — directly OR transitively (Sockets/Timer/HTTP/UI all
                        # reach it), the same predicate that gates the loop drain; compute-only /
                        # pure-ControlBus programs reach no reactor and stay byte-identical.
                        # Paired with ReactorPool::stop() in the teardown below.
                        if self._drains_event_loop():
                            self.emit("::Yeet::Foundation::EventLoop::ReactorPool::instance().start();")
                        # Install terminate handler for uncaught exceptions
                        self.emit("::std::set_terminate([]() {")
                        self.indent()
                        self.emit("::Yeet::Core::_yeet_restore_terminal();   // TERM-2: the report lands on a sane normal screen")
                        self.emit("// Print Yeet crash info before aborting")
                        self.emit("char buf[256];")
                        self.emit("::std::snprintf(buf, sizeof(buf), \"YEET_CRASH signal=EXCEPTION line=%lld file=%s\\n\",")
                        self.emit("    (long long)::Yeet::Core::_yeet_line, ::Yeet::Core::_yeet_file ? ::Yeet::Core::_yeet_file : \"<unknown>\");")
                        self.emit("::write(STDERR_FILENO, buf, ::strlen(buf));")
                        self.emit("const char* hdr = \"YEET_STACK_BEGIN\\n\";")
                        self.emit("::write(STDERR_FILENO, hdr, ::strlen(hdr));")
                        self.emit("for (int64_t i=(int64_t)::Yeet::Core::_yeet_call_stack.size()-1; i>=0; --i) {")
                        self.indent()
                        self.emit("auto& f = ::Yeet::Core::_yeet_call_stack[i];")
                        self.emit("char fb[512];")
                        self.emit("::std::snprintf(fb,sizeof(fb),\"YEET_FRAME method=%s file=%s line=%lld\\n\",")
                        self.emit("    f.method, f.file?f.file:\"<unknown>\", (long long)f.line);")
                        self.emit("::write(STDERR_FILENO, fb, ::strlen(fb));")
                        self.dedent()
                        self.emit("}")
                        self.emit("::write(STDERR_FILENO, \"YEET_STACK_END\\n\", 15);")
                        self.emit("::Yeet::Core::_yeet_print_native_trace();")
                        self.emit("try { ::std::rethrow_exception(::std::current_exception()); }")
                        self.emit("catch (const ::Yeet::Core::Exception& e) {")
                        self.indent()
                        self.emit("::std::cerr << \"\\nUnhandled exception: \" << e.message << ::std::endl;")
                        self.dedent()
                        self.emit("} catch (const ::std::exception& e) {")
                        self.indent()
                        self.emit("::std::cerr << \"\\nUnhandled exception: \" << e.what() << ::std::endl;")
                        self.dedent()
                        self.emit("} catch (...) {")
                        self.indent()
                        self.emit("::std::cerr << \"\\nUnhandled unknown exception\" << ::std::endl;")
                        self.dedent()
                        self.emit("}")
                        self.emit("::std::abort();")
                        self.dedent()
                        self.emit("});")
                        # If App::main returns Int, use it as exit code.
                        # When App uses a metaclass, main is a metaclass
                        # method — dispatch through the singleton.
                        ret_type = member.return_type
                        returns_int = (ret_type is not None and
                                      getattr(ret_type, 'name', None) in ('Int', 'int'))
                        # The entry point declares its return type like every other
                        # method: `+ (void) main` (exits 0) or `+ (Int) main` (returns
                        # an exit status). A bare `+ main` never reaches codegen — the
                        # parser rejects any method with no return type (only `init…`
                        # constructors omit it), so there is nothing to check here.
                        # A `+ (Int) main` must return a value on every path. If control
                        # can reach the end without a `return`, g++ compiles the fall-off
                        # to a trap and the program dies with SIGILL at runtime — block
                        # the build with a clear diagnostic instead.
                        if returns_int and not _block_always_terminates(member.body):
                            try:
                                from .codegen import CodeGenError
                            except ImportError:
                                from codegen import CodeGenError
                            raise CodeGenError(
                                f"the program entry point '{decl.name}.main' is declared "
                                f"`+ (Int) main` but can reach the end without returning a "
                                f"value — that compiles to undefined behaviour (a crash at "
                                f"runtime). Add an explicit `return <exit code>;` (e.g. "
                                f"`return 0;`), or declare `+ (void) main` if you don't "
                                f"need an exit status.",
                                getattr(member, 'line', None), getattr(member, 'col', None))
                        if self._class_uses_metaclass(decl):
                            main_call = f"{decl.name}_class->main()"
                        else:
                            main_call = f"{decl.name}::main()"
                        # ASYNC-1: when the EventLoop is in the build — imported
                        # directly, or pulled in by a module like Sockets that depends
                        # on it — drain the loop after main() returns. Registered
                        # readiness handlers/timers then run and keep the process
                        # alive until they finish. runUntilEmpty() returns at once
                        # when nothing is registered, so compute-only programs are
                        # byte-identical (the call simply isn't emitted for them).
                        _drain = self._drains_event_loop()
                        # A.5 / L1.3a: a ControlBus program shuts the bus down at the end
                        # of main (after the loop has drained), so the worker pool joins
                        # here on the main thread instead of running queued handler drains
                        # during static destruction — when the singletons they touch
                        # (UIQueue, timers) may already be gone. shutdown() is a no-op if
                        # the background lane was never used, so this is safe to always emit
                        # for a ControlBus-linking program. Compute-only programs (no drain,
                        # no bus) keep their byte-identical direct return.
                        _shutdown_bus = self._links_bus()
                        _drain_main = self._uses_lanes()      # the exit drain of the main lane's mailbox
                        # C1.2: join the worker reactor lanes at exit (paired with the start()
                        # above). Same gate as start() and the drain — EventLoop in the build,
                        # transitively (== _drain here); a no-op at the dark default.
                        _stop_pool = _drain
                        def _emit_teardown():
                            if _drain:
                                self.emit("::Yeet::Foundation::EventLoop::EventLoop::shared().runUntilEmpty();")
                            if _stop_pool:
                                # Stop/join the worker reactor threads (each final-drains its
                                # mailbox) BEFORE the bus shuts down, so no reactor thread is
                                # live during bus/static teardown. No-op if no workers started.
                                self.emit("::Yeet::Foundation::EventLoop::ReactorPool::instance().stop();")
                            if _drain_main:
                                # A.2: drain any off-main sends marshalled to the main lane's
                                # mailbox but not yet delivered (a serialized program too).
                                self.emit("::Yeet::Core::rt::LaneRegistry::instance().main().drain();")
                            if _shutdown_bus:
                                # ...then stop the bus.
                                self.emit("::Yeet::Foundation::ControlBus::ControlBus::shutdown();")
                        if returns_int:
                            if _drain or _shutdown_bus or _stop_pool or _drain_main:
                                self.emit(f"int _yeet_rc = static_cast<int>({main_call});")
                                _emit_teardown()
                                self.emit("return _yeet_rc;")
                            else:
                                self.emit(f"return static_cast<int>({main_call});")
                        else:
                            self.emit(f"{main_call};")
                            _emit_teardown()
                            self.emit("return 0;")
                        self.dedent()
                        self.emit("}")
                        return

def flatten_members(self, decl: ClassDecl) -> List[ASTNode]:
    result = []
    for m in decl.members:
        if isinstance(m, VisibilityBlock):
            result.extend(m.members)
        else:
            result.append(m)
    return result
