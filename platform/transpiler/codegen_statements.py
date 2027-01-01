"""
Yeet Statement Generation Module
Handles translation of Yeet statements to C++ statements.
"""

# Add the transpiler directory to path for imports
import sys
import os
transpiler_path = os.path.dirname(__file__)
sys.path.insert(0, transpiler_path)

try:
    from .ast_nodes import *
except ImportError:
    from ast_nodes import *

try:
    from .codegen_core import CodeGenError, _block_always_terminates, _block_always_leaves
    from .codegen_readonly import check_assignment_target as _check_assignment_target
    from .codegen_types import VALUE_CPP, value_zero_init
    from .qualify import yeet_text
except ImportError:
    from codegen_core import CodeGenError, _block_always_terminates, _block_always_leaves
    from codegen_readonly import check_assignment_target as _check_assignment_target
    from codegen_types import VALUE_CPP, value_zero_init
    from qualify import yeet_text


# ---------------------------------------------------------------------------
# Extracted from CppCodeGen — statement generation
# self = CppCodeGen instance
# ---------------------------------------------------------------------------

def _mark_nullopt_nulls(self, expr, cpp_type):
    """Record the `null` literals that stand where a value-optional (::std::optional)
    is wanted: `expr` itself, and the arms of a ternary at that position
    (`return c ? null : x;`). gen_expr spells exactly these as an empty optional and
    every other null as nullptr.

    A ternary with such an arm is recorded with the optional's C++ type, and
    gen_expr converts BOTH arms to it: the two arms of a C++ `?:` must agree on a
    type, and `c ? nullopt : 7` does not (g++: "operands to '?:' have different
    types") — a form that passed `yeet check` and never compiled."""
    ids = getattr(self, '_nullopt_null_ids', None)
    if ids is None:
        ids = self._nullopt_null_ids = {}
        self._nullopt_ternaries = {}
    todo = [expr]
    while todo:
        e = todo.pop()
        if isinstance(e, NullLiteral):
            ids[id(e)] = "::std::nullopt"
        elif type(e).__name__ == "TernaryExpr":
            if cpp_type and cpp_type != "auto" and (
                    isinstance(e.true_val, NullLiteral) or isinstance(e.false_val, NullLiteral)
                    or type(e.true_val).__name__ == "TernaryExpr" or type(e.false_val).__name__ == "TernaryExpr"):
                self._nullopt_ternaries[id(e)] = cpp_type
            todo.append(e.true_val)
            todo.append(e.false_val)


def _gen_statement_original(self, stmt: Statement):
    """Statement generation: the statement's line marker, its C++, and — for a
    debug build that will be compiled — the `// yeet:end` that closes its region
    (debugger D1; see CppCodeGen.emit_marker_end)."""
    marked = self.emit_marker(stmt)
    result = _gen_statement_body(self, stmt)
    if marked:
        self.emit_marker_end()
    return result


def _gen_statement_body(self, stmt: Statement):
    """The C++ of one statement (its marker is emitted by _gen_statement_original)."""
    if isinstance(stmt, ExprStatement):
        self.emit(f"{self.gen_expr(stmt.expression)};")
        if isinstance(stmt.expression, MessageSend):          # a discarded Subscription
            try:
                self._note_subscription_discarded(stmt.expression, self._infer_type(stmt.expression))
            except CodeGenError:
                pass
        # null_safety: `[self assert:(x != null) …]` in a YeetTest is a guard in
        # disguise (it throws when false), so it narrows x for the rest of the block.
        self._narrowed_nonnull |= self._test_assert_narrows(stmt.expression)
    elif isinstance(stmt, VarDecl):
        self.gen_var_decl(stmt)
    elif isinstance(stmt, Assignment):
        self.gen_assignment(stmt)
    elif isinstance(stmt, ReturnStatement):
        # A `void` method must not return a value. `return 5;` inside a void
        # method would emit `void f(){ return (int64_t)5; }`, which g++ rejects
        # in its own terms ("return-statement with a value, in function
        # returning 'void'"). Catch it here with a Yeet-level diagnostic so the
        # user sees their own source, not leaked C++. (Residual half of A9.)
        #
        # Guard conditions:
        #   * current_return_type is the enclosing *method's* declared type (set
        #     in _gen_method_original); it is None for constructors and at class
        #     scope, so this never fires outside a real method body.
        #   * _in_closure: a multi-statement closure/block body (e.g. a `do:{…}`
        #     visitor) is emitted through this same gen_statement path, but its
        #     `return <expr>` returns from the *block*, not the method — so the
        #     method's void type must NOT be applied inside one.
        _rt = getattr(self, 'current_return_type', None)
        # `return null;` (or a ternary arm that is null) in a method returning a
        # nullable VALUE type is a ::std::nullopt; see the NullLiteral branch of gen_expr.
        if (stmt.value is not None and _rt is not None and getattr(_rt, 'nullable', False)
                and self._has_value_storage(self.map_type(_rt))):
            _mark_nullopt_nulls(self, stmt.value, self.map_type(_rt))
        if (stmt.value is not None and _rt is not None
                and not getattr(self, '_in_closure', False)
                and not getattr(_rt, 'type_params', None)):
            self._check_object_from_untyped(stmt.value, getattr(_rt, 'name', None), stmt,
                                            "this method's return")
        if (stmt.value is not None
                and not getattr(self, '_in_closure', False)
                and _rt is not None
                and getattr(_rt, 'name', None) == 'void'):
            raise CodeGenError(
                "cannot return a value from a `void` method — use a bare "
                "`return;` to exit early, or declare a non-void return type "
                "on the method.",
                getattr(stmt, 'line', None), getattr(stmt, 'col', None))
        # A nullable value returned into a non-optional `T` return type leaks a
        # nullable with no diagnostic (g++ later: "cannot convert 'T?' to 'T' in
        # return"). The method's return type only applies to a method-level
        # return, not a block-local one inside a closure (same _in_closure guard
        # as the void check above). `return self` is never nullable.
        if (stmt.value is not None and not getattr(self, '_in_closure', False)
                and not isinstance(stmt.value, SelfExpr)):
            self._check_optional_return(stmt.value, stmt)
        if stmt.value and isinstance(stmt.value, SelfExpr) and self._self_shared_ok():
            # `return self` hands out a shared owner of this object (issue
            # 2.23): class values are shared_ptrs, `this` is a raw pointer. The
            # hierarchy's root derives enable_shared_from_this
            # (CppCodeGen._esft_required); the cast recovers this class's type.
            self.emit(f"return ::std::static_pointer_cast<{self._cpp_name(self.current_class)}>"
                      f"(this->shared_from_this());")
        elif stmt.value:
            # Owner decision : a Float returned from an Int method is the same
            # error as the store (no implicit truncation); checked for every scalar return.
            if (not getattr(self, '_in_closure', False) and _rt is not None
                    and getattr(_rt, 'name', None) in ("Int", "Float", "Bool", "String")):
                self._check_assign_types("the return value", _rt.name + ("?" if getattr(_rt, 'nullable', False) else ""),
                                         stmt.value, stmt)
            elif (not getattr(self, '_in_closure', False) and _rt is not None
                    and getattr(_rt, 'name', None) not in (None, "", "void")
                    and not getattr(_rt, 'is_do', False) and not os.environ.get("YEET_N3_OFF")):
                # and for every other declared return type — a class, an enum, a
                # collection: `return @[1];` from a method returning Counter? went to C++
                # ("could not convert 'Array<long int>…' to 'Main::Counter'").
                if os.environ.get("YEET_N3_REPORT"):
                    try:
                        self._check_assign_types("the return value", _rt.name, stmt.value, stmt)
                    except CodeGenError as _e:
                        with open(os.environ["YEET_N3_REPORT"], "a") as _lf:
                            _lf.write("%s\t%s\tRETURN %s\n" % (self.current_class, getattr(stmt, "line", ""), _e))
                else:
                    self._check_assign_types("the return value", _rt.name, stmt.value, stmt)
            _val = self.gen_expr(stmt.value)
            # Covariance: a returned Array#T upcasts element-wise to an
            # Array#<Protocol> return. Identity unless both elements are known and it is the
            # covariant case (see _coerce); never collides with the scalar wrappers below,
            # which fire only for Int/Float/Bool/String returns.
            # Set#T and Map#T the same way.
            if (not getattr(self, '_in_closure', False) and _rt is not None
                    and getattr(_rt, 'name', None) in ("Array", "Set", "Map") and getattr(_rt, 'element_type', '')):
                _kind = _rt.name
                _src_full = self._full_coll_type_of(stmt.value)
                self._covariance_check(_src_full, f"{_kind}#{_rt.element_type}", stmt, "the return value")
                if _kind == "Array":
                    self._check_coll_element_result(_src_full, _rt.element_type, stmt, "the return value")
                    _me = self._map_result_elem_if_certain(stmt.value)   # T1 position 5 (certain case)
                    if _me:
                        self._check_coll_element_result(f"Array#{_me}", _rt.element_type, stmt, "the return value")
                _val = self._coerce(_val, _src_full, f"{_kind}#{_rt.element_type}")
            _rr = getattr(self, '_raw_return', None)
            if getattr(self, '_std_string_return', False):
                # the C++ return type is ::std::string (a native String override, or a closure
                # standing in for one): the Value → const std::string& conversion is explicit,
                # so the return materialises a std::string (a literal / std::string passes through)
                _val = f"::Yeet::Core::yeet_std_string({_val})"
            elif not getattr(self, '_in_closure', False):
                if _rr:
                    _val = f"::Yeet::Core::{_rr}({_val})"     # tranche 2a: unbox a Value, widen an Int into a Float return
                elif (_rt is not None and getattr(_rt, 'name', None) == "Float"
                      and not getattr(_rt, 'nullable', False)
                      and (self.current_class in self.classes or self.current_class in self.enums
                           or getattr(self, '_ext_self', None))):
                    # a Float return holds a Float in the Value carrier too (
                    # as for slots): `- (Float) f { return n; }` gives 4.0, not an Int 4.
                    # An EXTENSION method is a free function returning a Value, and on a native
                    # target (`extend Int+Half`) current_class is None — so the rule skipped it
                    # and `[5 half]` was the Int 2, `[7 asF] / 2` the integer 3 (
                    #). `_ext_self` is set exactly while an extension body is emitted.
                    _val = f"::Yeet::Core::yeet_float_box({_val})"
            self.emit(f"return {_val};")
        else:
            self.emit("return;")
    elif isinstance(stmt, ThrowStatement):
        self._check_throw_operand(stmt)
        # `throw e;` where `e` is the binding of the enclosing catch
        # clause is a RE-throw. Emitting `throw <expr>;` copies `e` as its STATIC type
        # (Exception), slicing a subclass and its fields — so the standard cleanup idiom
        # `catch:(Exception)e { …; throw e; }` silently downcast every error passing
        # through it. C++ bare `throw;` rethrows the caught object unchanged, with its
        # dynamic type. Use it only when the thrown name is the innermost catch binding
        # and that binding is not reassigned anywhere in the clause (reassigned → the
        # name may hold a different object, so fall back to the copying form).
        _stk = getattr(self, "_catch_binding_stack", None)
        _v = stmt.value
        if (_stk and isinstance(_v, IdentifierExpr)
                and _v.name == _stk[-1][0] and not _stk[-1][1]):
            self.emit("throw;   // X1: rethrow the caught exception with its own type")
        else:
            self.emit(f"throw {self.gen_throw_expr(stmt.value)};")
    elif isinstance(stmt, BreakStatement):
        if stmt.label:
            # a labeled break (`break outer;`) emitted `goto outer_break;`
            # to a label that is never defined — Yeet has no loop labels — so g++ failed
            # with "label used but not defined". Reject it at the source.
            raise CodeGenError(
                f"`break {stmt.label}` uses a loop label, which Yeet does not have.",
                getattr(stmt, "line", 0) or 0, getattr(stmt, "col", 0) or 0,
                hint="a plain `break` leaves the innermost loop; restructure (a flag, or an "
                     "early return from an extracted method) to leave an outer one")
        self.emit("break;")
    elif isinstance(stmt, ContinueStatement):
        self.emit("continue;")
    elif isinstance(stmt, IfStatement):
        self.gen_if(stmt)
    elif isinstance(stmt, GuardStatement):
        self.gen_guard(stmt)
    elif isinstance(stmt, MatchStatement):
        self.gen_match(stmt)
    elif isinstance(stmt, TryCatchStatement):
        self.gen_try_catch(stmt)
    elif isinstance(stmt, (RepeatStatement, UntilStatement)):
        self._loop_depth = getattr(self, "_loop_depth", 0) + 1   # audit #15: track loop nesting
        _settle = _float_settle_names(self, stmt)                # Float-loop barrier
        _emit_float_settle(self, _settle)
        _stack = self.__dict__.setdefault("_loop_stack", [])
        _stack.append(stmt)
        try:
            if isinstance(stmt, RepeatStatement):
                self.gen_repeat(stmt)
            else:
                self.gen_until(stmt)
        finally:
            _stack.pop()
            self._loop_depth -= 1
        _emit_float_settle(self, _settle)
    elif isinstance(stmt, UncheckedBlock):
        gen_unchecked(self, stmt)
    else:
        self.emit(f"// TODO: unhandled statement type {type(stmt).__name__}")

def _is_self_concat(name, value):
    """True when `value` is a `++` chain that contains the variable `name` as an
    operand (`s = s ++ x`, `s = x ++ s`, `s = s ++ a ++ b`) — the quadratic
    accumulate pattern (audit #15)."""
    expr = value
    while isinstance(expr, BinaryOp) and expr.op == '++':
        if isinstance(expr.right, IdentifierExpr) and expr.right.name == name:
            return True
        expr = expr.left
    return isinstance(expr, IdentifierExpr) and expr.name == name


def _l1_void_value_send(self, expr):
    """L1: positively identify `expr` as a send to a user method that
    returns nothing (void). A void method's result compiled to a `void` C++ expression,
    which g++ rejected when stored or interpolated ("void value not ignored"). Returns a
    display selector when it is such a send, else None. Conservative: only when BOTH the
    receiver's class and the method declaration resolve, so an unresolved send (inferred
    type None for any other reason) is never mistaken for void."""
    if not isinstance(expr, MessageSend) or isinstance(expr.receiver, SuperExpr):
        return None
    _cands = []
    if isinstance(expr.receiver, TypeRefExpr):
        _cands.append(expr.receiver.name)
    try:
        _t = self._infer_type(expr.receiver)
    except Exception:
        _t = None
    if _t:
        _cands.append(_t.rstrip("?").split("#")[0])
    _cls = next((c for c in _cands if c in self.classes), None)
    if not _cls:
        return None
    _sel = "_".join(p.selector for p in expr.parts if p.selector)
    _m = self._lookup_method_decl(_cls, _sel)
    _rt = getattr(_m, "return_type", None) if _m is not None else None
    _is_void = _m is not None and (_rt is None or getattr(_rt, "name", None) in ("void", "Void"))
    if _is_void:
        _parts = _m.selector_parts or []
        return ("".join(s + ":" for s in _parts)
                if (len(_parts) > 1 or (expr.parts and expr.parts[0].argument)) else _sel)
    return None


def _l1_check_void_value(self, expr, where):
    _vs = _l1_void_value_send(self, expr)
    if _vs:
        raise CodeGenError(
            f"`{where}` uses the result of `{_vs}`, but that method returns nothing.",
            getattr(expr, "line", 0) or 0, getattr(expr, "col", 0) or 0,
            hint="give the method a return type and `return` a value, or call it on its own "
                 "line instead of using its result")


def gen_var_decl(self, stmt: VarDecl):
    scope = self.scope_stack[-1] if self.scope_stack else "global"
    # P2-2 value-in tracking: a local declared while generating a detached `run:…async:` body
    # (manifest slot `unbound`) has no home lane — it was born on a pool worker. Capturing it into
    # a NESTED detached body is the race (_check_value_in_capture refuses it). Record it here so the
    # nested capture can be caught. The set is scoped to the body in gen_closure/gen_callback_object.
    if getattr(self, '_offload_body', False):
        if not hasattr(self, '_unhomed_locals'):
            self._unhomed_locals = set()
        # Only a reference-typed local can be shared-and-raced; a value copies across freely, so it
        # is never the hazard. Skip a declared value type (an annotated Int/Float/record/…); an
        # inferred or object local is tracked.
        _ta = getattr(stmt, 'type_annotation', None)
        if not (_ta is not None and self.receiver_form(_ta.name) == "value"):
            self._unhomed_locals.add(stmt.name)
    if stmt.type_annotation is not None and stmt.value is not None:
        try:
            from .codegen_readonly import check_brace_literal_into_collection as _cbl
        except ImportError:
            from codegen_readonly import check_brace_literal_into_collection as _cbl
        _cbl(stmt.type_annotation, stmt.value, stmt.name, stmt)
    if (stmt.type_annotation is not None and stmt.value is not None
            and not getattr(stmt.type_annotation, 'type_params', None)):
        self._check_object_from_untyped(stmt.value, stmt.type_annotation.name, stmt,
                                        f"'{stmt.name}'")
    if stmt.value is not None:
        _l1_check_void_value(self, stmt.value, stmt.name)

    # ── Init-body property assignment ─────────────────────────────────────
    # When inside a constructor body (scope ends with "::init" or "::initWith...")
    # and the name matches a class property, emit `this->name = val` rather than
    # `auto name = val`. Without this, bare `speed = 0` creates a local that
    # shadows and discards the member assignment silently.
    #
    # Only applies to bare assignments (no type annotation) — a new local variable
    # declaration like `Int width = 2560` is a legitimate shadow and allowed.
    if (self.current_class
            and scope.startswith(f"{self.current_class}::")
            and not stmt.is_const
            and stmt.value is not None
            and stmt.type_annotation is None):  # bare assignment, not a declaration
        prop_type = self._get_property_type(self.current_class, stmt.name)
        if prop_type is not None and stmt.name not in self._var_types:
            raise CodeGenError(
                f"Instance property '{stmt.name}' must be accessed as 'self.{stmt.name}'.",
                stmt.line, stmt.col
            )

    # Check if this variable was already declared in any enclosing scope
    already_declared = False
    for s in self.scope_stack:
        if s in self.declared_vars and stmt.name in self.declared_vars[s]:
            already_declared = True
            break
    # A method's parameter is a declared binding too: `a = a + 1;` on an `(Int)a` is an
    # assignment, not a new `auto a` that shadows the parameter (which g++ refused as
    # "declaration of 'auto a' shadows a parameter" — found by session 2c's probe; a
    # parameter had never been reassignable). Method and extension-method parameters,
    # and — inside a closure body — the closure's own parameters (zip 17).
    _is_param = (stmt.name in getattr(self, '_method_param_names', ())
                 or (getattr(self, '_in_closure', False) and stmt.name in getattr(self, '_closure_param_names', ())))
    if not already_declared and stmt.type_annotation is None and not stmt.is_const and _is_param:
        already_declared = True
    # a TYPED declaration that reuses a parameter's name.
    # It was emitted as a new C++ variable — "shadows a parameter" from g++ at the top of
    # the body, and inside a block a shadow whose type then replaced the parameter's in
    # the type table for the rest of the method (`(Float)id … { Int id = 5; } [id toInt]`
    # leaked "request for member 'toInt'"). A parameter is a declared binding like a
    # local: the rule below (same type: an assignment; another type: an error) covers it.
    if not already_declared and stmt.type_annotation is not None and not stmt.is_const and _is_param \
            and self._var_types.get(stmt.name) is not None:
        already_declared = True

    # which locals are `const`, so a mutating send to one is
    # a Yeet error (codegen_messages._check_const_local_mutation), not a g++ one. Names are
    # per method only through the redeclaration below, so a plain declaration clears it.
    _consts = getattr(self, '_const_local_names', None)
    if _consts is None:
        _consts = self._const_local_names = set()
    if stmt.is_const:
        _consts.add(stmt.name)
    elif not already_declared:
        _consts.discard(stmt.name)

    # ADV-§2 High (block scoping): Yeet variables are function-scoped — a block
    # does not open a new scope, so a declaration here reaches the rest of the
    # method and a *re-declaration* of an existing name is lowered to a plain
    # assignment. That is fine (and widely used) when the type is unchanged — e.g.
    # declaring `ConsoleStream out` in each branch of a match. It is a SILENT
    # MISCOMPILATION when the annotated type differs from the existing binding:
    # `String name = "x"; if (…) { Int name = 42; }` emitted `name = (int64_t)42;`
    # into a std::string, assigning the char 42 ('*') and clobbering the outer
    # value — with no diagnostic. Reject a conflicting-type redeclaration; to
    # reassign, drop the type (`name = …;`) or use a different name.
    if (already_declared and not stmt.is_const and stmt.value
            and stmt.type_annotation is not None):
        _existing = self._var_types.get(stmt.name)
        _new = stmt.type_annotation.name
        if _existing is not None and _new != _existing:
            _what = "a parameter of this method, declared" if _is_param else "already declared"
            raise CodeGenError(
                f"Redeclaration of '{stmt.name}' with a different type: it is {_what} "
                f"as '{_existing}' here, but re-declared as '{_new}'. Yeet "
                f"variables are function-scoped; drop the type to assign "
                f"(`{stmt.name} = …;`) or use a different name.",
                stmt.line, stmt.col)

    if already_declared and not stmt.is_const and stmt.value:
        # `s = s ++ …` inside a loop is quadratic — every step
        # copies the whole string. Warn (and point at StringBuilder); the developer
        # decides whether to optimise. Only inside a loop, and only when the target
        # is the left-hand accumulator of the ++ chain, so a one-off concat is quiet.
        if (getattr(self, "_loop_depth", 0) > 0
                and self._var_types.get(stmt.name) == "String"
                and _is_self_concat(stmt.name, stmt.value)):
            self._warn(getattr(stmt, "line", None),
                       f"`{stmt.name} = {stmt.name} ++ …` in a loop is quadratic — each "
                       f"iteration copies the whole string (O(n²) overall)",
                       hint="accumulate with a StringBuilder — [StringBuilder init], "
                            "[sb append:…] per step, [sb toString] once at the end")
        # Reassignment to an existing variable — just emit assignment
        if (isinstance(stmt.value, NullLiteral)
                and (self._var_types.get(stmt.name) in ("Int", "Float", "Bool", "String")
                     or self._var_types.get(stmt.name) in self.enums)):
            # a nullable value-type local is a ::std::optional (issue 2.5)
            self._var_nullable[stmt.name] = True  # null_safety B-1: now holds null
            self._narrowed_nonnull.discard(stmt.name)  # B-2: no longer proven non-null
            self.emit(f"{stmt.name} = ::std::nullopt;")
            return
        val = self._gen_arg(stmt.value)      # `me = self;` hands out a shared owner (YeetCoin finding)
        # type compatibility (diagnostics §2a): a provably unrelated value is a Yeet error, not raw
        # g++. A typed redeclaration in an inner block (`Int s = 3;` under an outer `String s`) lands
        # here too; the writer's intent is the annotation, so that is the target compared.
        self._check_assign_types(stmt.name,
                                 stmt.type_annotation.name if stmt.type_annotation else self._var_types.get(stmt.name),
                                 stmt.value, stmt)
        # null_safety B-1: a binding declared `T?` stays nullable; assigning a
        # nullable value (a guard-send result) makes a non-null one nullable too.
        _rhs_nullable = self._expr_is_nullable(stmt.value)
        # B-2 (strict): assigning an optional to a binding declared non-optional
        # leaks a nullable with no diagnostic — reject it.
        self._check_optional_assign(stmt.name, self._var_nullable.get(stmt.name, False),
                                    _rhs_nullable, stmt)
        self._var_nullable[stmt.name] = (
            self._var_nullable.get(stmt.name, False) or _rhs_nullable)
        # B-2 flow: after the assignment the binding is non-null iff the RHS is PROVEN so.
        if _rhs_nullable or not self._rhs_proven_nonnull(stmt.value):
            self._narrowed_nonnull.discard(stmt.name)
        else:
            self._narrowed_nonnull.add(stmt.name)
        if stmt.name in self._raw_locals:
            val = self._raw_wrap(stmt.name, val)                # raw slot: unbox a Value RHS, identity on the scalar
        elif self._coerces_float_slot(stmt.name):
            val = f"::Yeet::Core::yeet_float_box({val})"         # a Float slot holds a Float (2b)
        self.emit(f"{stmt.name} = {val};")
        return

    if stmt.type_annotation:
        if getattr(self, 'value_report', False):
            setattr(stmt.type_annotation, '_vr_label', f"local {stmt.name}")
        cpp_type = self.map_type(stmt.type_annotation)
    else:
        cpp_type = "auto"

    # If type is auto and value is a string literal, use ::std::string
    # explicitly — `auto x = "hello"` would deduce const char*, not string.
    if cpp_type == "auto" and isinstance(stmt.value, StringLiteral):
        cpp_type = "::std::string"
    # If type is auto and value is an array of string literals, use
    # vector<string> explicitly — auto deduces vector<const char*> otherwise.
    if (cpp_type == "auto"
            and isinstance(stmt.value, ArrayLiteral)
            and stmt.value.elements
            and all(isinstance(e, StringLiteral) for e in stmt.value.elements)):
        cpp_type = "::std::vector<::std::string>"

    # a bare `Array a = @[];` local must be the generic
    # vector<Value> a property is — NOT `auto`, which deduces the empty literal's
    # YeetEmptyArray (a vector<int>) and then silently narrows every appended
    # element to 32-bit (1.5 -> 1, 3000000000 -> -1294967296). Only the empty
    # literal needs this: `Array a = [expr]` keeps auto so a concrete RHS type
    # flows through, and `Array#T a = @[]` already lowers to vector<T>.
    # Also covers `Array a = [Array init]` (audit #9 row 2 builds the same empty
    # YeetEmptyArray), so it widens identically instead of narrowing to int.
    def _is_bare_empty_array(v):
        if isinstance(v, ArrayLiteral):
            return not v.elements
        if (isinstance(v, MessageSend) and isinstance(v.receiver, TypeRefExpr)
                and v.receiver.name == "Array" and v.receiver.name not in self.classes):
            return "_".join(p.selector for p in v.parts if p.selector) == "init"
        return False
    if (cpp_type == "auto"
            and stmt.type_annotation is not None
            and stmt.type_annotation.name == "Array"
            and not getattr(stmt.type_annotation, "element_type", "")
            and _is_bare_empty_array(stmt.value)):
        cpp_type = "::std::vector<::Yeet::Core::Value>"

    # Onevalue phase 2: an untyped `const x = <nullable primitive>` (`[?o count]`, a
    # `T?` send under strict null) is a Value, declared as one — `auto` would deduce
    # the callee's optional<T> and the binding's narrowed reads (`x.unbox<T>()`) and
    # null tests would then disagree with its storage.
    if (cpp_type == "auto" and stmt.value is not None and not isinstance(stmt.value, NullLiteral)
            and self._expr_is_nullable(stmt.value)
            and self.nullable_boxes_as_value(self._infer_type(stmt.value))):
        cpp_type = VALUE_CPP

    prefix = "const " if stmt.is_const else ""

    # Typed-collection declaration (Array#T etc.): an array-literal initialiser
    # must be emitted as the declared vector<T>, not the literal's own default
    # deduction (which would be vector<int> for [] or vector<any> for objects)
    # — otherwise `vector<shared_ptr<Animal>> xs = vector<int>()` won't compile.
    _tc_elem = ""
    if stmt.type_annotation and stmt.type_annotation.name in ("Array", "Set", "Map"):
        _tc_elem = getattr(stmt.type_annotation, "element_type", "") or ""

    if stmt.value and stmt.type_annotation:
        # type compatibility (diagnostics §2a): `Dog d = [Cat init];` is a Yeet error, not raw g++
        self._check_assign_types(stmt.name, stmt.type_annotation.name, stmt.value, stmt)
        # the element crossing. `Array#String xs = @[7]` reached a bare
        # vector<std::string>{(int64_t)7}, which binds the count constructor → seven empty
        # strings (Part B's codegen trap); more generally a wrong-typed literal element
        # flowed straight to C++. Refuse a confident element mismatch here (Int->Float
        # widening still allowed), so the trap is unreachable with a clean Yeet error.
        if _tc_elem and isinstance(stmt.value, ArrayLiteral):
            for e in stmt.value.elements:
                self._check_element_assignable(_tc_elem, e, f"{stmt.type_annotation.name}#{_tc_elem}", e)
    # row 2: `Array#T x = [Array init]` (and Map#V / Set#T) builds
    # an empty TYPED container. The generic Value form the message emits
    # (YeetMap<…,Value> / YeetSet<Value>) does not convert to the typed one, so emit
    # the concrete empty container directly. (A bare Array local is widened to
    # vector<Value> above; bare Map/Set locals keep cpp_type "auto" and fall through
    # to the generic Value form, which needs no conversion.)
    _empty_typed_coll_init = (
        isinstance(stmt.value, MessageSend)
        and isinstance(stmt.value.receiver, TypeRefExpr)
        and stmt.value.receiver.name in ("Array", "Map", "Set")
        and stmt.value.receiver.name not in self.classes
        and "_".join(p.selector for p in stmt.value.parts if p.selector) == "init"
        and stmt.type_annotation is not None
        and stmt.type_annotation.name in ("Array", "Map", "Set")
        and cpp_type != "auto")
    if stmt.value:
        if _empty_typed_coll_init:
            val = f"{cpp_type}{{}}"
        elif _tc_elem and isinstance(stmt.value, ArrayLiteral):
            # Coerce each element to the declared element type, exactly as the
            # general ArrayLiteral path does (codegen_expressions.py). Previously
            # this joined raw gen_expr(e), so a typed declaration like
            # `Array#String a = @["x", path]` emitted the elements un-coerced and a
            # String element (a Value) would not convert to std::string — a g++
            # error that the assignment form `a = @[...]` did not hit. (ADV follow-up)
            _parts = []
            for e in stmt.value.elements:
                if _tc_elem == "String":
                    if isinstance(e, StringLiteral):
                        _parts.append(self.gen_expr_as_string(e))
                    else:
                        _inf = self._infer_type(e)
                        if _inf == "String" or _inf is None:
                            _parts.append(f"::Yeet::Core::yeet_std_string({self.gen_expr(e)})")
                        else:
                            _parts.append(self.gen_expr(e))
                else:
                    _parts.append(self.gen_expr(e))
            _elems = ", ".join(_parts)
            val = f"{cpp_type}{{{_elems}}}"
        elif isinstance(stmt.value, NullLiteral) and self._has_value_storage(cpp_type):
            # `Int? n = null;` — a nullable value type is a ::std::optional
            val = "::std::nullopt"
        else:
            # `Int? n = c ? null : 5;` — the null arm of a ternary initialising a
            # value-optional is a nullopt too.
            if self._has_value_storage(cpp_type):
                _mark_nullopt_nulls(self, stmt.value, cpp_type)
            # `Mint me = self;` hands out a shared owner, like the other four hand-outs
            # (return / property / argument / capture) — found by the YeetCoin demo,.
            val = self._gen_arg(stmt.value)
            # Onevalue phase 3: `Array#String xs = [ys map:…]` — the closure returns a
            # String, which is a Value, so the helper's result is vector<Value>; the
            # declared typed String array is still vector<std::string> (D7: typed
            # primitive collections stay specialised). Convert at the declaration.
            if (_tc_elem == "String" and isinstance(stmt.value, MessageSend)
                    and stmt.value.parts and stmt.value.parts[0].selector == "map"):
                val = f"::Yeet::Core::yeet_array_as<::std::string>({val})"
            # Covariance: `Array#<Protocol> xs = someDogs;` upcasts the source
            # Array#T element-wise. Identity unless both elements are known and covariant.
            # `Set#<Protocol> s = someDogs;` and Map the same way.
            if stmt.type_annotation and stmt.type_annotation.name in ("Array", "Set", "Map") and _tc_elem:
                _kind = stmt.type_annotation.name
                _src_full = self._full_coll_type_of(stmt.value)
                self._covariance_check(_src_full, f"{_kind}#{_tc_elem}", stmt, f"'{stmt.name}'")
                if _kind == "Array":
                    self._check_coll_element_result(_src_full, _tc_elem, stmt, f"'{stmt.name}'")
                    _me = self._map_result_elem_if_certain(stmt.value)   # T1 position 5 (certain case)
                    if _me:
                        self._check_coll_element_result(f"Array#{_me}", _tc_elem, stmt, f"'{stmt.name}'")
                val = self._coerce(val, _src_full, f"{_kind}#{_tc_elem}")
        if stmt.name in self._raw_locals and cpp_type == VALUE_CPP:
            # Tranche 1 (sessions 2a/2b): an eligible Int / Float / Bool local is the raw
            # C++ scalar. The RHS is typed for the slot (A3 / §2a checks; Int -> Float is
            # the one widening); the slot's yeet_arg_* helper unboxes a Value and is the
            # identity on the scalar, so arithmetic of raw operands stays raw end to end.
            self.emit(f"{prefix}{self._raw_carrier(stmt.name)[0]} {stmt.name} = {self._raw_wrap(stmt.name, val)};")
        elif cpp_type == VALUE_CPP and self._coerces_float_slot(stmt.name, stmt.type_annotation):
            # Session 2b: a Float slot holds a Float whatever
            # carrier it has. Before, `Float f = 3;` stored an Int-tagged 3 and `f / 2`
            # was integer division; now the store widens, as the raw carrier does.
            self.emit(f"{prefix}{cpp_type} {stmt.name} = ::Yeet::Core::yeet_float_box({val});")
        else:
            self.emit(f"{prefix}{cpp_type} {stmt.name} = {val};")
    else:
        # a bare collection local with no initialiser (`Map m;`,
        # `Array a;`) lowers to `auto m;`, which g++ rejects with "declaration of
        # 'auto m' has no initializer" — a C++ concept the developer never wrote.
        # Give the Yeet-level diagnostic instead. (A property `Map m;` is fine — it
        # is a concrete vector<Value>/YeetMap, handled elsewhere.)
        if cpp_type == "auto":
            _tn = stmt.type_annotation.name if stmt.type_annotation else "collection"
            _empty = "@{}" if _tn == "Map" else "@[]"
            raise CodeGenError(
                f"'{stmt.name}' is declared as {_tn} with no initialiser, so its element "
                f"type can't be inferred. Give it one — e.g. `{_tn} {stmt.name} = {_empty};` "
                f"— or declare the element type (`{_tn}#T {stmt.name} = {_empty};`).",
                getattr(stmt, "line", None), getattr(stmt, "col", None))
        # (option a): a non-optional reference-typed LOCAL with no
        # initialiser (`P p;`) is null, and using it is an uncatchable SIGSEGV. Require
        # an initialiser (or an optional type), so it is never silently null.
        _ta = stmt.type_annotation
        if (_ta is not None and not getattr(_ta, "nullable", False)
                and self.is_ref_type(_ta.name)):
            raise CodeGenError(
                f"'{stmt.name}' is declared {_ta.name} with no initialiser, so it is null, and "
                f"using it is a null send (a NullReferenceException at run time). Give it a value "
                f"(`{_ta.name} {stmt.name} = …;`) or declare it optional (`{_ta.name}? {stmt.name};`).",
                getattr(stmt, "line", None), getattr(stmt, "col", None))
        _zero = value_zero_init(stmt.type_annotation) if cpp_type == VALUE_CPP else None
        if stmt.name in self._raw_locals and cpp_type == VALUE_CPP:
            _ct, _, _z = self._raw_carrier(stmt.name)
            self.emit(f"{prefix}{_ct} {stmt.name} = {_z};")
        elif _zero is not None:
            # A primitive local without an initialiser starts at its zero — "" / 0 / 0.0 /
            # false — as the std::string / int64_t did; a value-initialised Value would be null.
            self.emit(f'{prefix}{cpp_type} {stmt.name}{{{_zero}}};')
        else:
            self.emit(f"{prefix}{cpp_type} {stmt.name};")

    # Track the declaration
    if scope not in self.declared_vars:
        self.declared_vars[scope] = set()
    self.declared_vars[scope].add(stmt.name)
    if getattr(self, '_closure_decls', None) is not None:
        self._closure_decls.add(stmt.name)       # a body-local of the enclosing closure

    # Track type for stdlib routing
    if stmt.type_annotation:
        self._var_types[stmt.name] = stmt.type_annotation.name
    elif stmt.value:
        inferred = self._infer_type(stmt.value)
        if inferred:
            self._var_types[stmt.name] = inferred
    self._note_subscription_decl(stmt, self._var_types.get(stmt.name))   #

    # Track nullability (null_safety design B-1), always set so a stale entry
    # from an earlier same-named binding can never leak in: nullable when the
    # declared type is `T?`, or when the initialiser is itself a nullable value
    # (e.g. `Array ks = [?props keys];` — the guard-send result flows in, and a
    # later unguarded `[ks …]` / `ks.…` is then rejected as send-to-optional).
    _rhs_nullable = stmt.value is not None and self._expr_is_nullable(stmt.value)
    # B-2 (strict): an explicit non-optional declared type with an optional
    # initialiser leaks a nullable with no diagnostic (`DataTree rb = [?n …];`).
    # An untyped `const x = <optional>` is allowed (x is inferred optional).
    _target_nullable = (stmt.type_annotation is None
                        or getattr(stmt.type_annotation, 'nullable', False))
    self._check_optional_assign(stmt.name, _target_nullable, _rhs_nullable, stmt)
    self._var_nullable[stmt.name] = bool(
        (stmt.type_annotation and getattr(stmt.type_annotation, 'nullable', False))
        or _rhs_nullable)
    # null_safety (follow-up 4): is the storage a VALUE optional? Declared `T?` on a
    # value type maps to ::std::optional<T>; an untyped `const x = <nullable value
    # expr>` deduces the same from a value-typed optional initialiser.
    # A plain `String s` is a Value too (phase 3) but is NOT nullable storage: only a
    # declared `T?` (or a nullable untyped const) tests null with has_value().
    _vo = ((self._has_value_storage(cpp_type) and self._var_nullable[stmt.name])
           or (cpp_type == "auto" and _rhs_nullable
               and not isinstance(stmt.value, NullLiteral)
               and (self._var_types.get(stmt.name) in ("Int", "Float", "Bool", "String", "Bytes", "Duration", "Date")
                    or self._var_types.get(stmt.name) in self.enums)))
    (self._value_opt_storage.add if _vo else self._value_opt_storage.discard)(stmt.name)
    # B-2 flow: a binding initialised from a non-null value is non-null here, even
    # when its declared type is `T?` (e.g. `Array? x = [Array init];`) — but only when the
    # RHS is PROVEN non-null (see _rhs_proven_nonnull): a `T?` binding initialised from a
    # send whose result may be null (`Int? c = [counts get:k]`) was narrowed, so every read
    # of `c` — even inside `c ?? 0` — dereferenced an empty optional (Life demo, §3l).
    if stmt.value is not None and not _rhs_nullable and self._rhs_proven_nonnull(stmt.value):
        self._narrowed_nonnull.add(stmt.name)
    else:
        self._narrowed_nonnull.discard(stmt.name)

    # A new local of this name starts with no element type: an entry a previous binding of
    # the same name left behind (another method's `animals`) is not this one's. Each rule
    # below records the new one's when it knows it (L4, : the closure-binding
    # check read a stale Array#Animal for a `const animals = @[…CoAnimal…]`).
    self._array_elem_types.pop(stmt.name, None)
    self._typed_arrays.discard(stmt.name)
    self._map_value_types.pop(stmt.name, None)
    # Typed-collection declaration (Array#Animal / Set#Int): the element type is
    # declared, so record it like an initWithType array — the routing layer reads
    # it for element-typed inference (`[xs get:0]` -> Animal) and, because the
    # storage is already a concrete vector<T>, marks it cast-free (no any_cast).
    if (stmt.type_annotation
            and stmt.type_annotation.name in ("Array", "Set")
            and getattr(stmt.type_annotation, "element_type", "")):
        self._array_elem_types[stmt.name] = stmt.type_annotation.element_type
        self._typed_arrays.add(stmt.name)
    # Typed Map declaration (Map#V): record the value type (B.5 / L3.7) so
    # `[m get:k]` infers V and a local bound to it is never type-unknown.
    if (stmt.type_annotation
            and stmt.type_annotation.name == "Map"
            and getattr(stmt.type_annotation, "element_type", "")):
        self._map_value_types[stmt.name] = stmt.type_annotation.element_type

    # an untyped `Array xs = @[…]` gets its element type from the literal
    # when every element infers to one type, so the cross-lane capture check (which
    # refuses a collection whose element type it can't see) can tell `@[1, 2]` from
    # `@[someBox]` instead of refusing both. Recorded in a table of its OWN
    # (_lane_literal_elem_types), never in _array_elem_types: that one also drives
    # the routing layer's any_cast element template for property arrays, and a
    # literal lowers to a concrete vector, which must keep the plain (deduced) path.
    # The entry is overwritten on every declaration, so a name reused in a later
    # method sees that method's literal, not an earlier one's.
    if (stmt.value and isinstance(stmt.value, ArrayLiteral) and stmt.value.elements
            and ((stmt.type_annotation and stmt.type_annotation.name == "Array"
                  and not getattr(stmt.type_annotation, "element_type", ""))
                 or stmt.type_annotation is None)):
        _lit_types = []
        for _el in stmt.value.elements:
            try:
                _lit_types.append(self._infer_type(_el))
            except Exception:
                _lit_types.append(None)
        if not hasattr(self, "_lane_literal_elem_types"):
            self._lane_literal_elem_types = {}
        if _lit_types and all(_lt == _lit_types[0] and _lt for _lt in _lit_types):
            self._lane_literal_elem_types[stmt.name] = _lit_types[0]
            # Audit: the literal lowers to a concrete
            # vector<T> — exactly the storage an `Array#T` or `initWithType:` array has —
            # so record it the same way: element type known, cast-free. Before, an
            # `Array xs = @["7", "8"]` (or `const xs = @[…]`) had no element type at the
            # Yeet level, so `[[xs at:0] toInt]` took the pointer-dispatch default and
            # died at g++ ("base operand of '->' has non-pointer type"), while the
            # same send on an `Array#String` worked. Scalar and String literals only:
            # an object literal's element could be a subclass mix the first element
            # does not represent, and those keep the deduced path they had.
            if _lit_types[0] in ("Int", "Float", "Bool", "String"):
                self._array_elem_types[stmt.name] = _lit_types[0]
                self._typed_arrays.add(stmt.name)
        else:
            self._lane_literal_elem_types.pop(stmt.name, None)

    # Track array element type for typed-array get: dispatch (Bug B fix).
    # If the value is [Array initWithType:Foo] or [Array initWithType:Foo count:N value:V],
    # record the element type so the manifest routing layer can fill {elem_targ}
    # (the any_cast element type) for at:/get:/HOF sends on this array.
    if stmt.value and isinstance(stmt.value, MessageSend):
        msg = stmt.value
        if (isinstance(msg.receiver, TypeRefExpr) and msg.receiver.name == "Array"):
            sel_parts = [p.selector for p in msg.parts if p.selector]
            if sel_parts and sel_parts[0] == "initWithType" and msg.parts[0].argument:
                elem_yeet_type = self.gen_expr(msg.parts[0].argument)
                self._array_elem_types[stmt.name] = elem_yeet_type
                # Mark as a typed (concrete-vector) array — at: will NOT use any_cast
                self._typed_arrays.add(stmt.name)
        # [Map initWithKeys:String withValues:V] -> record the value type (B.5).
        if (isinstance(msg.receiver, TypeRefExpr) and msg.receiver.name == "Map"):
            _msel = [p.selector for p in msg.parts if p.selector]
            _margs = [p.argument for p in msg.parts if p.argument is not None]
            if (_msel == ["initWithKeys", "withValues"] and len(_margs) == 2
                    and isinstance(_margs[0], TypeRefExpr) and _margs[0].name == "String"
                    and isinstance(_margs[1], TypeRefExpr)):
                self._map_value_types[stmt.name] = _margs[1].name
        # split:/lines/words always return []String — register so at: works
        recv_type = self._infer_type(msg.receiver)
        sel_parts = [p.selector for p in msg.parts if p.selector]
        if recv_type == "String" and sel_parts and sel_parts[0] in ("split", "lines", "words"):
            self._array_elem_types[stmt.name] = "String"
            self._typed_arrays.add(stmt.name)
        # filter/sorted/reversed/slice preserve the receiver's element type.
        # map result elem type comes from the closure return — we can't always infer it,
        # but if the receiver is a typed array and the selector is a pass-through,
        # propagate the receiver's elem type.
        PASSTHROUGH_SELECTORS = {"filter", "sorted", "reversed",
                                 "slice_length", "sliceFrom_to", "appendAll",
                                 "map"}
        recv_node = msg.receiver
        recv_var = None
        if isinstance(recv_node, IdentifierExpr):
            recv_var = recv_node.name
        elif isinstance(recv_node, DotAccess) and isinstance(recv_node.receiver, SelfExpr):
            recv_var = recv_node.property_name
        if recv_var and sel_parts and sel_parts[0] in PASSTHROUGH_SELECTORS:
            src_elem = self._array_elem_types.get(recv_var)
            if src_elem:
                self._array_elem_types[stmt.name] = src_elem
                if recv_var in self._typed_arrays:
                    self._typed_arrays.add(stmt.name)

def _self_prop_is_typed_collection(self, target) -> bool:
    """`self.prop` whose property is a typed collection (Array#T, Set#T,
    Map#V — declared, or inferred by _type_inferred_collection_props)."""
    if not (isinstance(target, DotAccess) and isinstance(target.receiver, SelfExpr)
            and self.current_class):
        return False
    pd = self._find_property_decl(self.current_class, target.property_name)
    ta = pd.type_annotation if pd is not None else None
    return bool(ta is not None and ta.name in ("Array", "Set", "Map") and ta.element_type)


def gen_assignment(self, stmt: Assignment):
    # a class (`+`) method has no instance, so `self` there is the class
    # itself; `self.v = …` against an instance property compiled to a write on the
    # metaclass that g++ rejected. Reject it at the source.
    if (isinstance(stmt.target, DotAccess)
            and isinstance(stmt.target.receiver, SelfExpr)
            and self.current_method_is_class_method and self.current_class):
        raise CodeGenError(
            f"`self.{stmt.target.property_name}` is not available in a class method — "
            f"a `+` method runs on the class, not an instance.",
            getattr(stmt.target, "line", 0) or getattr(stmt, "line", 0) or 0,
            getattr(stmt.target, "col", 0) or 0,
            hint="make it an instance method (`-`), or pass the instance in as a parameter")
    if stmt.value is not None:
        _l1_check_void_value(self, stmt.value,
                             getattr(stmt.target, "property_name", None) or getattr(stmt.target, "name", None) or "target")
    # The target itself is written, not read: a weak property stays a weak
    # reference there (gen_dot_access locks only reads).
    _prev_lvalue = getattr(self, '_assign_target_node', None)
    self._assign_target_node = stmt.target
    try:
        target = self.gen_expr(stmt.target)
    finally:
        self._assign_target_node = _prev_lvalue

    # ── Do param assignment guard ────────────────────────────────────────
    # Assigning a Do (block) parameter to anything is a compile error.
    do_params = getattr(self, '_do_params', set())
    if do_params:
        # Assigning FROM a Do param: anything = handler
        if isinstance(stmt.value, IdentifierExpr) and stmt.value.name in do_params:
            line = getattr(stmt, 'line', 0) or 0
            raise CodeGenError(
                f"Do parameter '{stmt.value.name}' cannot be assigned — "
                f"Do blocks are ephemeral and cannot be stored (line {line}).\n"
                f"  Invoke it with [{stmt.value.name} invoke] instead."
            )
        # Also catch: self.prop = handler  (DotAccess target, IdentifierExpr value)
        if (isinstance(stmt.target, DotAccess)
                and isinstance(stmt.value, IdentifierExpr)
                and stmt.value.name in do_params):
            line = getattr(stmt, 'line', 0) or 0
            raise CodeGenError(
                f"Do parameter '{stmt.value.name}' cannot be stored as a property — "
                f"Do blocks are ephemeral (line {line}).\n"
                f"  Invoke it with [{stmt.value.name} invoke] inside the method instead."
            )
        # Assigning TO a Do param name
        if isinstance(stmt.target, IdentifierExpr) and stmt.target.name in do_params:
            line = getattr(stmt, 'line', 0) or 0
            raise CodeGenError(
                f"'{stmt.target.name}' is a Do parameter and cannot be reassigned "
                f"(line {line})."
            )

    # `other.p = …` where p is a readonly or const property of the
    # receiver's class (typed with codegen's own inference). `self.p` targets were
    # settled by the semantic pass (codegen_readonly.check_readonly).
    if isinstance(stmt.target, DotAccess):
        _check_assignment_target(self, stmt)

    # ── Computed property assignment ─────────────────────────────────────
    # `obj.x = v` / `self.x = v` where x is a computed property routes to the
    # generated setter. A getter-only computed is read-only — assigning is an
    # error. Placed before the generic `target = value` emit, which would
    # otherwise assign to a getter call.
    if isinstance(stmt.target, DotAccess):
        _cp_recv = stmt.target.receiver
        _cp_name = stmt.target.property_name
        _cp_owner = (self.current_class if isinstance(_cp_recv, SelfExpr)
                     else self._infer_type(_cp_recv))
        _cp = self._find_computed_property(_cp_owner, _cp_name) if _cp_owner else None
        if _cp is not None:
            if not getattr(_cp, 'setter', None):
                raise CodeGenError(
                    f"'{_cp_name}' is a read-only computed property (getter only, "
                    f"no setter), so it cannot be assigned.",
                    getattr(stmt, 'line', 0) or 0, getattr(stmt, 'col', 0) or 0)
            _cp_recv_cpp = ("this" if isinstance(_cp_recv, SelfExpr)
                            else self.gen_expr(_cp_recv))
            _cp_val = self._gen_arg(stmt.value)
            self.emit(f"{_cp_recv_cpp}->set_{_cp_name}({_cp_val});")
            return

    # `obj.prop = self` hands out a shared owner of this object: class values
    # are shared_ptrs (or weak_ptrs, for a weak property) and `this` is a raw
    # pointer (issue 2.1). Not in a constructor, where no owner exists yet.
    if (isinstance(stmt.value, SelfExpr) and isinstance(stmt.target, DotAccess)
            and self._self_assign_shared_ok()):
        self.emit(f"{target} = ::std::static_pointer_cast<{self._cpp_name(self.current_class)}>"
                  f"(this->shared_from_this());")
        return

    # null_safety: a PROPERTY is a binding too. `request.characterSlug = null;` on a
    # `String` property used to emit `r->characterSlug = nullptr;` — std::string's
    # operator=(const char*) then strlen()s address 0.
    # Same rule as a local: a nullable value (the literal null, a `T?` result) may
    # not be stored in a non-optional property. Weak properties are optional by
    # nature (they drop to null when the target dies), so they are exempt.
    if isinstance(stmt.target, DotAccess) and not self._is_weak_property_access(stmt.target):
        _owner = (self.current_class if isinstance(stmt.target.receiver, SelfExpr)
                  else self._infer_type(stmt.target.receiver))
        _pd = self._find_property_decl(_owner, stmt.target.property_name) if _owner else None
        _ann = getattr(_pd, 'type_annotation', None) if _pd is not None else None
        if _ann is not None:
            _recv = "self" if isinstance(stmt.target.receiver, SelfExpr) else self.gen_expr(stmt.target.receiver)
            self._check_optional_assign(f"{_recv}.{stmt.target.property_name}",
                                        bool(getattr(_ann, 'nullable', False)),
                                        self._expr_is_nullable(stmt.value), stmt)
            # `obj.opt = null` on a nullable VALUE property (`String? slug`) is a
            # ::std::optional — nullptr does not convert to it; nullopt does.
            if (isinstance(stmt.value, NullLiteral) and getattr(_ann, 'nullable', False)
                    and self._has_value_storage(self.map_type(_ann))):
                self.emit(f"{target} = ::std::nullopt;")
                return

    # Special case: assigning null to a weak-owned property (self.prop or
    # obj.prop). ::std::optional<::std::weak_ptr<T>> can't be assigned nullptr,
    # nor can ::std::weak_ptr<T>; `{}` empties either.
    if (isinstance(stmt.value, NullLiteral) and isinstance(stmt.target, DotAccess)
            and self._is_weak_property_access(stmt.target)):
        self.emit(f"{target} = {{}};")
        return
    if isinstance(stmt.value, NullLiteral):
        is_weak_prop = False
        # self.propName = null
        if (isinstance(stmt.target, DotAccess)
                and isinstance(stmt.target.receiver, SelfExpr)
                and self.current_class):
            if self._prop_ownership(self.current_class, stmt.target.property_name) == "weak":
                is_weak_prop = True
        if is_weak_prop:
            self.emit(f"{target} = ::std::nullopt;")
            return
        # `n = null;` for a nullable value-type local (`Int? n`, a
        # ::std::optional): nullptr doesn't convert to it.
        if (isinstance(stmt.target, IdentifierExpr)
                and (self._var_types.get(stmt.target.name) in ("Int", "Float", "Bool", "String")
                     or self._var_types.get(stmt.target.name) in self.enums)):
            self.emit(f"{target} = ::std::nullopt;")
            return
    # Special case: self.prop = [ ... ]  where prop is a typed collection (Array#T).
    # The property is a concrete vector<T>, so the array literal must be emitted as
    # that type — not the default vector<any>/vector<int> — or assignment fails.
    if (isinstance(stmt.value, ArrayLiteral)
            and isinstance(stmt.target, DotAccess)
            and isinstance(stmt.target.receiver, SelfExpr)
            and self.current_class):
        _pd = self._find_property_decl(self.current_class, stmt.target.property_name)
        _ann = _pd.type_annotation if _pd is not None else None
        if (_ann is not None
                and _ann.name in ("Array", "Set", "Map") and _ann.element_type):
            _cpp = self.map_type(_ann)
            _elems = ", ".join(self.gen_expr(_e) for _e in stmt.value.elements)
            if _ann.name in ("Array", "Set"):
                self._array_elem_types[stmt.target.property_name] = _ann.element_type
                self._typed_arrays.add(stmt.target.property_name)
            self.emit(f"{target} = {_cpp}{{{_elems}}};")
            return
    # Special case: self.prop = [Array initWithType:X]
    # An untyped class Array property is ::std::vector<Value> (Onevalue phase 2),
    # so we must emit that type — not ::std::vector<::std::string> etc. — or
    # assignment fails. We still register the elem type so that at:/get: on
    # self.prop unboxes to it. (A typed Array#T property takes the typed vector as is.)
    if (isinstance(stmt.value, MessageSend)
            and not _self_prop_is_typed_collection(self, stmt.target)
            and isinstance(stmt.value.receiver, TypeRefExpr)
            and stmt.value.receiver.name == "Array"
            and isinstance(stmt.target, DotAccess)
            and isinstance(stmt.target.receiver, SelfExpr)
            and self.current_class):
        sel_parts = [p.selector for p in stmt.value.parts if p.selector]
        if sel_parts and sel_parts[0] == "initWithType" and stmt.value.parts[0].argument:
            elem_yeet = self.gen_expr(stmt.value.parts[0].argument)
            self._array_elem_types[stmt.target.property_name] = elem_yeet
            # Do NOT add to _typed_arrays — property is ::std::vector<Value>
            self.emit(f"{target} = ::std::vector<::Yeet::Core::Value>();")
            return

    # Special case: self.prop = [Map initWithKeys:K withValues:V]
    # Untyped class Map properties are YeetMap<::std::string, Value> (Onevalue).
    # [Map initWithKeys:String withValues:String] emits YeetMap<string,string>
    # which won't assign to YeetMap<string,Value>. Emit the Value variant. (A typed
    # Map#V property takes the typed map as is.)
    if (isinstance(stmt.value, MessageSend)
            and not _self_prop_is_typed_collection(self, stmt.target)
            and isinstance(stmt.value.receiver, TypeRefExpr)
            and stmt.value.receiver.name == "Map"
            and isinstance(stmt.target, DotAccess)
            and isinstance(stmt.target.receiver, SelfExpr)
            and self.current_class):
        sel_parts = [p.selector for p in stmt.value.parts if p.selector]
        if sel_parts == ["initWithKeys", "withValues"]:
            self.emit(f"{target} = ::Yeet::Core::YeetMap<::std::string, ::Yeet::Core::Value>();")
            return
        if sel_parts == ["init"]:
            self.emit(f"{target} = ::Yeet::Core::YeetMap<::std::string, ::Yeet::Core::Value>();")
            return
    if (isinstance(stmt.value, ArrayLiteral)
            and not stmt.value.elements
            and not _self_prop_is_typed_collection(self, stmt.target)
            and isinstance(stmt.target, DotAccess)
            and isinstance(stmt.target.receiver, SelfExpr)
            and self.current_class):
        prop_type = self._get_property_type(
            self.current_class, stmt.target.property_name)
        if prop_type == "Array":
            self.emit(f"{target} = ::std::vector<::Yeet::Core::Value>();")
            return
    # type compatibility (diagnostics §2a) on `self.prop = …` — the Tui.yeet:44 shape
    # (`self.stdout = [Console stdin]`: ConsoleStream <- ConsoleInputStream).
    if (isinstance(stmt.target, DotAccess) and isinstance(stmt.target.receiver, SelfExpr)
            and self.current_class and not isinstance(stmt.value, NullLiteral)):
        _pt = self._get_property_type(self.current_class, stmt.target.property_name)
        self._check_assign_types(f"self.{stmt.target.property_name}", _pt, stmt.value, stmt)

    # C++17 sequences the whole right-hand side of a built-in
    # assignment BEFORE the left-hand side, so `[q getP].v = [q s:"val"]…` ran the
    # value before the target's own receiver — the reverse of source order. When BOTH
    # the target's receiver and the value have observable side effects, hoist the
    # receiver into a temporary evaluated first, then store, so evaluation is
    # left-to-right (matching the ordering wrapper user sends use). The receiver is a
    # plain lvalue read here, so this does not change which object is written.
    try:
        from .codegen_messages import _expr_is_impure as _e1_impure
    except ImportError:
        from codegen_messages import _expr_is_impure as _e1_impure
    if (isinstance(stmt.target, DotAccess)
            and not getattr(stmt.target, "optional", False)
            and _e1_impure(stmt.target.receiver)
            and _e1_impure(stmt.value)):
        _rt = self._infer_type(stmt.target.receiver)
        if _rt:
            self._e1_lhs_seq = getattr(self, "_e1_lhs_seq", 0) + 1
            _tmp = f"__yeet_lhs{self._e1_lhs_seq}"
            _recv_cpp = self.gen_expr(stmt.target.receiver)
            self.emit(f"auto&& {_tmp} = {_recv_cpp};")
            self._var_types[_tmp] = _rt
            _saved_recv = stmt.target.receiver
            stmt.target.receiver = IdentifierExpr(
                name=_tmp, line=getattr(_saved_recv, "line", 0), col=getattr(_saved_recv, "col", 0))
            try:
                _prev_lv = getattr(self, "_assign_target_node", None)
                self._assign_target_node = stmt.target
                try:
                    target = self.gen_expr(stmt.target)
                finally:
                    self._assign_target_node = _prev_lv
            finally:
                stmt.target.receiver = _saved_recv
                self._var_types.pop(_tmp, None)

    value = self.gen_expr(stmt.value)
    if isinstance(stmt.target, IdentifierExpr) and stmt.target.name in self._raw_locals:
        value = self._raw_wrap(stmt.target.name, value)         # raw slot (tranche 1, sessions 2a/2b)
    elif isinstance(stmt.target, IdentifierExpr) and self._coerces_float_slot(stmt.target.name):
        value = f"::Yeet::Core::yeet_float_box({value})"        # a Float slot holds a Float (2b)
    elif isinstance(stmt.target, DotAccess) and not isinstance(stmt.value, NullLiteral):
        # Tranche 2b: a write into a raw scalar property goes through its yeet_arg_*
        # (unbox a Value, widen an Int into a Float); a Value-carried Float property is
        # widened too, so a Float slot holds a Float in either carrier.
        _rcls = self.current_class if isinstance(stmt.target.receiver, SelfExpr) else self._infer_type(stmt.target.receiver)
        _rcls = (_rcls or "").rstrip("?")
        if _rcls in self.classes:
            _car = self._prop_raw_carrier(_rcls, stmt.target.property_name)
            if _car is not None:
                value = f"::Yeet::Core::{_car[1]}({value})"
            else:
                _pt = self._get_property_type(_rcls, stmt.target.property_name)
                if _pt == "Float":
                    value = f"::Yeet::Core::yeet_float_box({value})"
                elif (_pt in ("String", None) and not isinstance(stmt.value, StringLiteral)
                      and self._find_property_decl(_rcls, stmt.target.property_name) is None
                      and (_pt == "String" or self._infer_type(stmt.value) == "String")):
                    # a String property a NATIVE base declares (Exception's `message`) is a
                    # std::string member: a String Value crosses as a view (its conversion
                    # to const std::string& is explicit )
                    value = f"::Yeet::Core::yeet_arg_string({value})"
    if (isinstance(stmt.value, IdentifierExpr) and id(stmt.value) in getattr(self, '_move_once', ())
            and value == stmt.value.name and not getattr(self, '_in_closure', False)):
        # the parameter's only mention in the method: its last use, so the Value is moved,
        # not copied and released
        value = f"::std::move({value})"
    self.emit(f"{target} = {value};")

def _collect_chain(self, expr, op: str) -> list:
    """Flatten a left-associative binary chain into a list of leaf expressions.

    Given  (((a || b) || c) || d)  and op='||',
    returns [a, b, c, d] as AST nodes.
    Only descends into the left arm; right arms that are themselves chains
    with the same op are also flattened.
    """
    from transpiler.ast_nodes import BinaryOp
    if isinstance(expr, BinaryOp) and expr.op == op:
        return self._collect_chain(expr.left, op) + self._collect_chain(expr.right, op)
    return [expr]

def _wrap_condition(self, cond_expr, keyword: str = "if") -> list:
    """Format a boolean condition for a C++ if/while/else-if header.

    Accepts either a pre-generated string or an AST expression node.

    If the full condition fits on one line (<=100 chars total), returns a
    single-element list.  Otherwise tries to split at top-level || or &&
    so each clause is on its own continuation line:

        if (a == b
            || c == d
            || e == f) {

    When given an AST node for a chain of || or && at the same level,
    flattens the tree first so each leaf becomes one clause regardless of
    how deeply nested the generated parens are.
    """
    from transpiler.ast_nodes import BinaryOp

    indent_str = "    " * self.indent_level
    cont_indent = indent_str + "    "

    # If given an AST node, check for a top-level || or && chain
    if isinstance(cond_expr, BinaryOp) and cond_expr.op in ("||", "&&"):
        op = cond_expr.op
        leaves = self._collect_chain(cond_expr, op)
        # Generate each leaf as a string. Each leaf after the first runs only when
        # the earlier ones held (&&) or failed (||), so it is narrowed by them —
        # `x != null && x > 2` — the same short-circuit proof gen_expr applies to a
        # nested `&&`/`||`; a flattened chain must apply it too.
        clauses = []
        _nn_save = set(self._narrowed_nonnull)
        try:
            for leaf in leaves:
                clauses.append(self.gen_expr(leaf))
                self._narrowed_nonnull |= (self._nonnull_when_true(leaf) if op == "&&"
                                           else self._nonnull_when_false(leaf))
        finally:
            self._narrowed_nonnull = _nn_save
        # Try single-line first
        single_cond = f" {op} ".join(clauses)
        single = f"{indent_str}{keyword} ({single_cond}) {{"
        if len(single) <= 100:
            return [single]
        # Multi-line
        lines = [f"{indent_str}{keyword} ({clauses[0]}"]
        for clause in clauses[1:]:
            lines.append(f"{cont_indent}{op} {clause}")
        lines[-1] += ") {"
        return lines

    # Fallback: cond_expr is already a string
    cond = cond_expr if isinstance(cond_expr, str) else self.gen_expr(cond_expr)
    single = f"{indent_str}{keyword} ({cond}) {{"
    if len(single) <= 100:
        return [single]

    # Try splitting the string at depth-0 || / && operators
    clauses = []
    ops = []
    depth = 0
    buf = []
    i = 0
    while i < len(cond):
        c = cond[i]
        if c in "([{":
            depth += 1
            buf.append(c)
        elif c in ")]}":
            depth -= 1
            buf.append(c)
        elif depth == 0 and cond[i:i+2] in ("||", "&&"):
            clauses.append("".join(buf).strip())
            ops.append(cond[i:i+2])
            buf = []
            i += 2
            continue
        else:
            buf.append(c)
        i += 1
    if buf:
        clauses.append("".join(buf).strip())

    if len(clauses) <= 1:
        return [single]   # unsplittable — return long line as-is

    lines = [f"{indent_str}{keyword} ({clauses[0]}"]
    for op, clause in zip(ops, clauses[1:]):
        lines.append(f"{cont_indent}{op} {clause}")
    lines[-1] += ") {"
    return lines

def gen_if(self, stmt: IfStatement):
    self._check_optional_condition(stmt.condition, stmt)
    for ei in stmt.else_ifs:
        self._check_optional_condition(ei.condition, ei)
    for line in self._wrap_condition(stmt.condition, "if"):
        self.emit_raw(line)
    self.indent()
    branch_scope = f"__if_{id(stmt)}_then"
    self.scope_stack.append(branch_scope)
    self.declared_vars[branch_scope] = set()
    # null_safety B-2: inside the then-block, a `x != null` condition proves x
    # non-null. Narrowing is block-local — snapshot and restore around the body.
    _nn_save = set(self._narrowed_nonnull)
    self._narrowed_nonnull |= self._nonnull_when_true(stmt.condition)
    for s in stmt.body:
        self.gen_statement(s)
    self._narrowed_nonnull = _nn_save
    self.scope_stack.pop()
    self.dedent()
    for ei_idx, ei in enumerate(stmt.else_ifs):
        indent_str = "    " * self.indent_level
        # Try single-line first, then wrap
        cond_str = self.gen_expr(ei.condition)
        single = f"{indent_str}}} else if ({cond_str}) {{"
        if len(single) <= 100:
            self.emit_raw(single)
        else:
            wrapped = self._wrap_condition(ei.condition, "} else if")
            for line in wrapped:
                self.emit_raw(line)
        self.indent()
        ei_scope = f"__if_{id(stmt)}_elif{ei_idx}"
        self.scope_stack.append(ei_scope)
        self.declared_vars[ei_scope] = set()
        _nn_save_ei = set(self._narrowed_nonnull)
        self._narrowed_nonnull |= self._nonnull_when_true(ei.condition)
        for s in ei.body:
            self.gen_statement(s)
        self._narrowed_nonnull = _nn_save_ei
        self.scope_stack.pop()
        self.dedent()
    if stmt.else_body:
        self.emit("} else {")
        self.indent()
        else_scope = f"__if_{id(stmt)}_else"
        self.scope_stack.append(else_scope)
        self.declared_vars[else_scope] = set()
        # In the else-block the condition is false: `if (x == null) …` proves x
        # non-null here (only when there are no else-ifs between).
        _nn_save_e = set(self._narrowed_nonnull)
        if not stmt.else_ifs:
            self._narrowed_nonnull |= self._nonnull_when_false(stmt.condition)
        for s in stmt.else_body:
            self.gen_statement(s)
        self._narrowed_nonnull = _nn_save_e
        self.scope_stack.pop()
        self.dedent()
    self.emit("}")
    # Early-exit narrowing, persisting into the rest of the ENCLOSING block:
    #   if (x == null) { return/throw/continue/break }      -> x non-null afterwards
    #   if (x != null) { … } else { return/continue/… }     -> x non-null afterwards
    # Only for a plain if (no else-ifs), where exactly one arm falls through.
    # "Does not fall through" includes leaving the loop iteration (continue / break):
    # the statements after the `if` are then reached only through the other arm.
    # Narrowing is loop-local (gen_until / gen_repeat / gen_for restore it), so
    # nothing proven this way outlives the loop the `break` left.
    if not stmt.else_ifs:
        then_term = _block_always_leaves(stmt.body)
        else_term = bool(stmt.else_body) and _block_always_leaves(stmt.else_body)
        if then_term and not else_term:
            self._narrowed_nonnull |= self._nonnull_when_false(stmt.condition)
        elif else_term and not then_term:
            self._narrowed_nonnull |= self._nonnull_when_true(stmt.condition)

def gen_guard(self, stmt: GuardStatement):
    self._check_optional_condition(stmt.condition, stmt)
    cond = self.gen_expr(stmt.condition)
    for line in self._wrap_condition(f"!({cond})", "if"):
        self.emit_raw(line)
    self.indent()
    if stmt.else_body:
        # guard (cond) else { return/continue/break }
        for s in stmt.else_body:
            self.gen_statement(s)
    else:
        if stmt.cleanup:
            for s in stmt.cleanup:
                self.gen_statement(s)
        if stmt.throw_expr:
            self.emit(f"throw {self.gen_throw_expr(stmt.throw_expr)};")
        else:
            self.emit('throw ::Yeet::Core::GuardException("guard condition failed");')
    self.dedent()
    self.emit("}")
    # null_safety B-2: a guard's else-arm always leaves the block, so after the
    # guard the condition holds — `guard (x != null) else {…}` proves x non-null
    # for the rest of the enclosing block.
    self._narrowed_nonnull |= self._nonnull_when_true(stmt.condition)

def _emit_arm_scoped(self, body):
    """Emit a match-arm body in its own declared-vars scope.

    Each match arm is a distinct C++ block (the `{ }` of an if/else-if chain or a
    switch `case`), so a local declared in one arm is not visible in a sibling
    arm. The declare-vs-assign check (gen_var_declaration) walks scope_stack, so
    without a per-arm scope a local declared in an earlier arm makes an
    identically-named local in a later arm emit as a bare assignment — which then
    references a variable that isn't in that arm's C++ scope ("'x' was not
    declared in this scope"). A unique scope, popped afterwards, keeps each arm
    independent. This changes only the tracking, not the emitted C++ structure.
    """
    self._arm_scope_seq = getattr(self, "_arm_scope_seq", 0) + 1
    label = f"__match_arm_{self._arm_scope_seq}"
    self.scope_stack.append(label)
    self.declared_vars[label] = set()
    _nn = set(self._narrowed_nonnull)  # null_safety B-2: narrowing is arm-local
    try:
        for s in body:
            self.gen_statement(s)
    finally:
        self._narrowed_nonnull = _nn
        self.scope_stack.pop()
        self.declared_vars.pop(label, None)


def gen_match(self, stmt: MatchStatement):
    subject = self.gen_expr(stmt.subject)
    # a repeated enum-case arm (`match e {.a : …,.a : … }`) used to
    # be swallowed by the exhaustiveness set — the second arm was dead code — and then
    # g++ rejected the duplicated `case` label. Name it in Yeet terms instead.
    _arm_seen = set()
    for _arm in stmt.arms:
        _p0 = _arm.patterns[0] if getattr(_arm, "patterns", None) else None
        if isinstance(_p0, EnumPattern):
            if _p0.case_name in _arm_seen:
                raise CodeGenError(
                    f"this match has the arm '.{_p0.case_name}' more than once.",
                    getattr(_p0, "line", None) or stmt.line, getattr(_p0, "col", None) or stmt.col,
                    hint="each case appears once in a match; remove the duplicate arm")
            _arm_seen.add(_p0.case_name)
    subject_is_enum_class = False
    enum_name = None

    for arm in stmt.arms:
        if isinstance(arm.patterns[0], EnumPattern):
            subject_is_enum_class = True
            enum_name = arm.patterns[0].type_name  # None for dot-shorthand patterns
            break

    # Dot-shorthand arms leave type_name=None — resolve from subject expression
    if subject_is_enum_class and enum_name is None:
        inferred = self._infer_type(stmt.subject)
        if inferred and self._is_enum_type(inferred):
            enum_name = inferred

    if subject_is_enum_class and enum_name not in self.enums:
        # An arm names an enum case (`.case`, `Type.case`), so this is an enum match —
        # but no enum is known for it: the subject's type could not be worked out (for
        # `.case` arms) or the arm names something that is not an enum. This used to
        # fall through to the literal-match lowering, which emits nothing for an enum
        # pattern: an if/else chain without conditions, refused by the C++ compiler.
        _pat = next(a.patterns[0] for a in stmt.arms if isinstance(a.patterns[0], EnumPattern))
        _native = enum_name if (enum_name and self._is_enum_type(enum_name)) else None
        if _native:
            raise CodeGenError(
                f"'{yeet_text(_native)}' is a module's enum, and match does not take one yet.",
                stmt.line, stmt.col,
                hint=f"compare its cases with ==: if (x == {yeet_text(_native)}.{_pat.case_name}) {{ … }}")
        if _pat.type_name:
            raise CodeGenError(
                f"'{yeet_text(_pat.type_name)}' is not an enum, so '{yeet_text(_pat.type_name)}."
                f"{_pat.case_name}' cannot be a match arm.",
                getattr(_pat, 'line', None) or stmt.line, getattr(_pat, 'col', None) or stmt.col,
                hint="an arm of the form Type.case names a case of an enum; to compare with a "
                     "value, put the value in a local and write the local as the arm")
        raise CodeGenError(
            f"this match has an enum-case arm ('.{_pat.case_name}'), but the type of what it "
            f"matches is not known to be an enum.",
            stmt.line, stmt.col,
            hint="give the subject a declared enum type (Shape s = …; match s { … }), or name "
                 f"the enum in the arms (Shape.{_pat.case_name} : …)")

    if subject_is_enum_class and enum_name in self.enums:
        enum_decl = self.enums[enum_name]
        has_assoc = self._enum_class_form(enum_decl)     # the class shape: switch on `.tag`

        # ── Exhaustiveness check ──────────────────────────────────────
        has_wildcard = any(isinstance(a.patterns[0], WildcardPattern) for a in stmt.arms)
        if not has_wildcard:
            covered = {a.patterns[0].case_name for a in stmt.arms
                       if isinstance(a.patterns[0], EnumPattern)}
            all_cases = {c.name for c in enum_decl.cases}
            missing = all_cases - covered
            if missing:
                missing_str = ", ".join(sorted(missing))
                raise CodeGenError(
                    f"Non-exhaustive match on '{enum_name}': "
                    f"missing case(s): {missing_str}. "
                    f"Add the missing arms or a wildcard '_' arm.",
                    stmt.line, stmt.col
                )

        if has_assoc:
            self.emit(f"switch ({subject}.tag) {{")
            self.indent()
            for arm in stmt.arms:
                if isinstance(arm.patterns[0], WildcardPattern):
                    self.emit("default: {")
                elif isinstance(arm.patterns[0], EnumPattern):
                    case_enum = arm.patterns[0].type_name or enum_name
                    self.emit(f"case {case_enum}::Tag::{arm.patterns[0].case_name}: {{")
                self.indent()
                _arm_binding = None
                _arm_binding_was_present = False
                _arm_field_keys = []
                if isinstance(arm.patterns[0], EnumPattern) and arm.patterns[0].binding:
                    case_decl = next((c for c in enum_decl.cases if c.name == arm.patterns[0].case_name), None)
                    if case_decl and case_decl.associated_values:
                        self.emit(f"const auto& {arm.patterns[0].binding} = {subject}.get_{arm.patterns[0].case_name}();")
                        # Register as value type binding so dot access uses .
                        if not hasattr(self, '_value_type_bindings'):
                            self._value_type_bindings = set()
                        _arm_binding = arm.patterns[0].binding
                        _arm_binding_was_present = _arm_binding in self._value_type_bindings
                        self._value_type_bindings.add(_arm_binding)
                        # Register field types so [binding.field toString] etc dispatch correctly
                        for av in case_decl.associated_values:
                            if av.type_annotation:
                                field_key = f"{arm.patterns[0].binding}.{av.name}"
                                _arm_field_keys.append(field_key)
                                self._var_types[field_key] = av.type_annotation.name
                _emit_arm_scoped(self, arm.body)
                # Scope the arm binding to this arm only. Otherwise the name leaks
                # into _value_type_bindings for the rest of the (merged) build, and
                # a later `[name method]` on an unrelated class receiver of the same
                # name wrongly uses `.` instead of `->`. (catch/closure bindings are
                # already scoped this way.)
                if _arm_binding is not None and not _arm_binding_was_present:
                    self._value_type_bindings.discard(_arm_binding)
                for _fk in _arm_field_keys:
                    self._var_types.pop(_fk, None)
                self.emit("break;")
                self.dedent()
                self.emit("}")
            # If no wildcard arm, the match is exhaustive — silence the
            # "control reaches end of non-void function" warning.
            if not has_wildcard:
                self.emit("default: __builtin_unreachable();")
            self.dedent()
            self.emit("}")
        else:
            self.emit(f"switch ({subject}) {{")
            self.indent()
            for arm in stmt.arms:
                if isinstance(arm.patterns[0], WildcardPattern):
                    self.emit("default: {")
                elif isinstance(arm.patterns[0], EnumPattern):
                    case_enum = arm.patterns[0].type_name or enum_name
                    self.emit(f"case {case_enum}::{arm.patterns[0].case_name}: {{")
                self.indent()
                _emit_arm_scoped(self, arm.body)
                self.emit("break;")
                self.dedent()
                self.emit("}")
            # If no wildcard arm, the match is exhaustive — silence the warning.
            if not has_wildcard:
                self.emit("default: __builtin_unreachable();")
            self.dedent()
            self.emit("}")
    else:
        # ── Exhaustiveness check ───────────────────────────────
        # An enum match is checked above; a match on anything else (Int, String,
        # Float, Bool, a computed value) was lowered to an if/else-if chain with no
        # final else, so a subject no arm named did nothing, silently. Int and String
        # have no finite case list to check against, so the rule is: a non-enum
        # match needs a wildcard '_' arm. The one provable exception is a Bool
        # subject whose arms name both `true` and `false`.
        _has_wild = any(isinstance(p, WildcardPattern) for a in stmt.arms for p in a.patterns)
        if not _has_wild:
            _lits = [p.value for a in stmt.arms for p in a.patterns if isinstance(p, LiteralPattern)]
            _bools = {v.value for v in _lits if isinstance(v, BoolLiteral)}
            if _bools != {True, False}:
                _ty = self._infer_type(stmt.subject)
                _what = f"a value of type '{_ty}'" if _ty else "a non-enum value"
                raise CodeGenError(
                    f"Non-exhaustive match on {_what}: no arm handles a value the "
                    f"listed literals do not name, so such a value would fall through "
                    f"and do nothing. Only an enum match can be proven exhaustive by its "
                    f"arms (or a Bool match with both 'true' and 'false'). "
                    "Add a wildcard arm:  _ : { ... }",
                    stmt.line, stmt.col
                )
        first = True
        for arm in stmt.arms:
            if isinstance(arm.patterns[0], WildcardPattern):
                if first:
                    self.emit("{")
                else:
                    self.emit("} else {")
                self.indent()
                _emit_arm_scoped(self, arm.body)
                self.dedent()
            elif all(isinstance(p, LiteralPattern) for p in arm.patterns):
                # One or more literal patterns joined by ||
                conditions = " || ".join(
                    f"{subject} == {self.gen_expr(p.value)}"
                    for p in arm.patterns
                )
                keyword = "if" if first else "} else if"
                for line in self._wrap_condition(conditions, keyword):
                    self.emit_raw(line)
                self.indent()
                _emit_arm_scoped(self, arm.body)
                self.dedent()
            first = False
        self.emit("}")

def _name_reassigned_in(body, name):
    """True when `name` is the target of an assignment anywhere in `body`
    (X1: a catch binding reassigned in its clause can hold a different object,
    so it must not be re-thrown with a bare C++ `throw;`)."""
    try:
        from .codegen_semantics import walk
    except ImportError:
        from codegen_semantics import walk
    for node in walk(body):
        if (isinstance(node, Assignment)
                and isinstance(node.target, IdentifierExpr)
                and node.target.name == name):
            return True
    return False


def gen_try_catch(self, stmt: TryCatchStatement):
    # ADV-§1 Med: when a `catch:(Exception)` on the ROOT type is present, a native
    # std::exception (bad_alloc, length_error, system_error, a stdlib out_of_range)
    # should be recoverable too, not abort the process. Rather than duplicate the
    # handler body (which would re-use codegen temp names and desync their
    # declarations), normalize exceptions in an INNER try: a Yeet exception rethrows
    # unchanged; a non-Yeet std::exception is re-wrapped as a Yeet Exception. The
    # OUTER catches — emitted exactly once — then handle both.
    # a `catch:(T)e` whose T is not an exception type (`catch:(String)e`)
    # compiled to a C++ `catch (String&)` that can never match a thrown Yeet Exception —
    # g++ warned, the clause was dead, and the error escaped. Reject a catch type that is
    # definitely not an exception: a built-in value type, or a program class that is not an
    # exception subclass. Unknown/native names are left alone (they may be native
    # exceptions).
    _non_exc_values = {"String", "Int", "Float", "Bool", "Array", "Map", "Set", "Bytes"}
    for _c in stmt.catches:
        _ct = (getattr(_c, "exception_type", "") or "").rstrip("?")
        _bad = (_ct in _non_exc_values
                or (_ct in self.classes and _ct not in getattr(self, "_exception_classes", set())))
        if _ct and _ct != "Exception" and _bad:
            raise CodeGenError(
                f"'{_ct}' is not an exception type, so `catch:({_ct})` can never catch anything.",
                getattr(_c, "line", 0) or getattr(stmt, "line", 0) or 0,
                getattr(_c, "col", 0) or 0,
                hint="catch `Exception`, or a class that extends it")
    _has_root = any(c.exception_type == "Exception" for c in stmt.catches)
    self.emit("try {")
    self.indent()
    if _has_root:
        self.emit("try {")
        self.indent()
    # Audit (found while testing B3): the try body and each catch body are C++
    # blocks, but their declarations were tracked in the ENCLOSING scope, so a
    # second `try { Bytes b = …; }` in the same method emitted `b = …;` with no
    # declaration ("'b' was not declared in this scope" at g++). Same fix as the
    # loop bodies got: a declared-vars scope per block.
    _gen_loop_body(self, stmt.try_body, "try")
    if _has_root:
        self.dedent()
        self.emit("} catch (const ::Yeet::Core::Exception&) {")
        self.emit("    throw;   // a Yeet exception: propagate unchanged")
        self.emit("} catch (const ::std::exception& _yeet_stdexc) {")
        self.emit('        throw ::Yeet::Core::Exception(::std::string("native error: ") + _yeet_stdexc.what());')
        self.emit("}")
    self.dedent()
    for catch in stmt.catches:
        self.emit(f"}} catch ({self._cpp_name(catch.exception_type)}& {catch.binding}) {{")
        self.indent()
        # Catch bindings are value types (references), not pointers
        self._value_type_bindings.add(catch.binding)
        # Register the binding's type for _infer_type so method dispatch works
        self._var_types[catch.binding] = catch.exception_type
        # X1: make this clause's binding the current rethrow target while its body is
        # generated, recording whether the body reassigns it (a reassigned binding may
        # hold a different object, so `throw e;` there must not become a bare `throw;`).
        if not hasattr(self, "_catch_binding_stack"):
            self._catch_binding_stack = []
        self._catch_binding_stack.append(
            (catch.binding, _name_reassigned_in(catch.body, catch.binding)))
        _gen_loop_body(self, catch.body, "catch")
        self._catch_binding_stack.pop()
        self._value_type_bindings.discard(catch.binding)
        self.dedent()
    self.emit("}")

def gen_repeat(self, stmt: RepeatStatement):
    count = self.gen_expr(stmt.count)
    # the count expression sits in the loop CONDITION, so it is
    # re-evaluated on every iteration (and once more for the final false test). For a
    # pure count (a literal, a variable, arithmetic) that is harmless — same value, no
    # side effect — so it stays inline, unchanged. But a count with a SIDE EFFECT
    # (`repeat [c three] { }`) ran its send four times for three iterations, and a count
    # whose value the body changes changed the trip count. "Runs the body <expr> times"
    # reads as evaluating <expr> once, so an impure count is hoisted into a temporary
    # bound before the loop; the condition then reads the temp. `auto` preserves its
    # exact type (and the Int/Value comparison overloads).
    try:
        from .codegen_messages import _expr_is_impure as _d5_impure
    except ImportError:
        from codegen_messages import _expr_is_impure as _d5_impure
    if _d5_impure(stmt.count):
        self._repeat_count_seq = getattr(self, "_repeat_count_seq", 0) + 1
        _rc = f"__yeet_rc{self._repeat_count_seq}"
        self.emit(f"auto {_rc} = {count};")
        count = _rc
    # The counter is an Int the body can see, so it is a Value like every Int (phase 5,
    # D2); the anonymous one stays a raw int64_t — nothing reads it.
    if stmt.index_name and stmt.index_name in self._raw_locals:
        # Tranche 1 (session 2a): an eligible index is the raw loop counter it always
        # wanted to be; `<` against a Value count goes through the int64/Value overload.
        self.emit(f"for (int64_t {stmt.index_name} = 0; {stmt.index_name} < {count}; ++{stmt.index_name}) {{")
    elif stmt.index_name:
        self.emit(f"for ({VALUE_CPP} {stmt.index_name} = 0; {stmt.index_name} < {count}; ++{stmt.index_name}) {{")
    else:
        self.emit(f"for (int64_t _yeet_i = 0; _yeet_i < static_cast<int64_t>({count}); ++_yeet_i) {{")
    self.indent()
    _nn = set(self._narrowed_nonnull)  # null_safety B-2: narrowing is loop-local
    # The counter is an Int — record its type (loop-local) so a message send on it,
    # e.g. [i toString], routes through the Int sugar instead of falling back to the
    # pointer `->` default and failing at g++ ("base operand of '->' is not a pointer").
    _had = stmt.index_name in self._var_types if stmt.index_name else False
    _old = self._var_types.get(stmt.index_name) if stmt.index_name else None
    if stmt.index_name:
        self._var_types[stmt.index_name] = "Int"
    _gen_loop_body(self, stmt.body, "repeat", extra_vars={stmt.index_name} if stmt.index_name else None)
    if stmt.index_name:
        if _had:
            self._var_types[stmt.index_name] = _old
        else:
            self._var_types.pop(stmt.index_name, None)
    self._narrowed_nonnull = _nn
    self.dedent()
    self.emit("}")

# ── Float-loop barrier ─────────────
#
# g++ keeps a `double` that is live across a call which can unwind into a cleanup (any call
# made while an object local or a temporary with a destructor is alive — in practice, nearly
# every Yeet method) in a STACK SLOT for its whole life, loops included: x86-64 has no
# callee-saved floating-point register, and g++'s register allocator does not split the
# value's life at the loop. A loop that accumulates into such a Float then carries the sum
# through memory — a store and a reload per iteration. On processors that do not rename
# stack slots (Intel before Golden Cove, e.g. the reference laptop) that runs at less than
# half speed: 2.26x the C++ loop. clang does not do this, and Ints have callee-saved
# registers and are unaffected.
#
# The fix is to end the value's life at the loop's edges: `yeet_float_settle(x)` sends a
# raw Float local through a volatile copy just before and just after the loop, so the loop
# works on a value that lives nowhere else and g++ gives it a register. Each settle costs a
# store and a load (about five cycles on the value's dependency chain), so it is emitted
# only where that cannot matter:
#   * for a raw Float local (or parameter) the loop ASSIGNS, declared outside the loop;
#   * around an OUTERMOST loop only. Settling an inner loop pays on older processors when
#     the outer loop makes calls, but on one that renames stack slots it is pure cost — a
#     4-iteration inner loop measured 2.3x SLOWER there — so inner loops are left alone;
#   * only in a method that does something call-like OUTSIDE the loop (a send, an
#     interpolation, a literal that allocates, a closure). With no call outside the loop
#     the value is never live across one, g++ already uses a register, and the settle would
#     be pure cost — a three-iteration helper called in a hot loop measured 33% slower;
#   * never inside a closure body (a captured Float is a reference or a field there).
# If the loop itself makes a call the value is live across, the settle changes nothing.
# YEET_FLOAT_SETTLE=0 switches it off; so does YEET_RAW_SCALARS=0 (no raw Floats exist).
_CALL_LIKE = ("MessageSend", "InterpolatedString", "ClosureExpr", "ArrayLiteral",
              "DataTreeLiteral", "EnumLiteral", "StringLiteral")


def _walk_no_closures(node, skip=None):
    """Every AST node under `node`, depth-first; a closure is yielded but not entered, and
    the subtree `skip` (by identity) is left out."""
    import dataclasses as _dc
    if node is skip:
        return
    if _dc.is_dataclass(node) and not isinstance(node, type):
        yield node
        if isinstance(node, ClosureExpr):
            return
        for f in _dc.fields(node):
            yield from _walk_no_closures(getattr(node, f.name), skip)
    elif isinstance(node, (list, tuple)):
        for x in node:
            yield from _walk_no_closures(x, skip)


def _float_settle_names(self, loop):
    """The raw Float locals to settle around `loop` (see the block comment above), in the
    order the body first assigns them."""
    if (not getattr(self, "raw_scalars", False) or getattr(self, "_in_closure", False)
            or os.environ.get("YEET_FLOAT_SETTLE", "1") == "0"):
        return []
    if getattr(self, "_loop_stack", None):
        return []                                   # an inner loop: see above
    body = getattr(self, "_current_method_body", None)
    if body is None or not any(type(n).__name__ in _CALL_LIKE for n in _walk_no_closures(body, skip=loop)):
        return []                                   # no call outside the loop: nothing to fix
    declared = set(getattr(self, "_method_param_names", ()) or ())
    for sc in self.scope_stack:
        declared |= self.declared_vars.get(sc, set())
    names = []
    for n in _walk_no_closures(loop.body):
        if isinstance(n, Assignment) and isinstance(n.target, IdentifierExpr):
            name = n.target.name
        elif isinstance(n, VarDecl):
            name = n.name
        else:
            continue
        if (name not in names and name in declared
                and self._raw_locals.get(name) == "Float"):
            names.append(name)
    return names


def _emit_float_settle(self, names):
    if names:
        self.emit(" ".join(f"::Yeet::Core::yeet_float_settle({n});" for n in names))


def _gen_loop_body(self, body, kind: str, extra_vars=None):
    """Emit a loop body under its OWN declared-vars scope (as if-branches and match arms
    already are). Without it, a local declared in one loop body (`Int x = …;`) made an
    identically-named declaration in a later sibling loop in the same method emit as a
    bare assignment — `x = bx;` with no declaration in that C++ block — failing at g++ with
    "'x' was not declared in this scope". The body IS a C++ block, so the tracking now
    matches the emitted structure."""
    self._loop_scope_seq = getattr(self, "_loop_scope_seq", 0) + 1
    label = f"__{kind}_body_{self._loop_scope_seq}"
    self.scope_stack.append(label)
    # a `repeat … as i` index is a real local of the body, so
    # it belongs in this scope's declared vars — otherwise with:<i> in a closure reports
    # "isn't a local or parameter of the enclosing scope" though i is one everywhere else.
    self.declared_vars[label] = set(extra_vars) if extra_vars else set()
    try:
        for s in body:
            self.gen_statement(s)
    finally:
        self.scope_stack.pop()
        self.declared_vars.pop(label, None)

def gen_unchecked(self, stmt: UncheckedBlock):
    """`unchecked { … }`: a plain C++ block scope; while inside it the Int operators
    `+ - *`, unary `-` and `<< >>` are emitted as their *_wrapping forms (two's-
    complement wrap; shift count masked) instead of B5's throwing ones. `/` and `%`
    are untouched — their guards are for traps, not overflow. Nests (a counter, not a
    flag) and is purely lexical: a method called from inside the block keeps its own
    checked arithmetic. Semantic opt-out, not a performance mode."""
    self.emit("{   // unchecked")
    self.indent()
    scope = f"__unchecked_{id(stmt)}"
    self.scope_stack.append(scope)
    self.declared_vars[scope] = set()
    self._unchecked_depth += 1
    try:
        for s in stmt.body:
            self.gen_statement(s)
    finally:
        self._unchecked_depth -= 1
        self.scope_stack.pop()
    self.dedent()
    self.emit("}")


def gen_until(self, stmt: UntilStatement):
    self._check_optional_condition(stmt.condition, stmt)
    cond = self.gen_expr(stmt.condition)
    self.emit(f"while (!({cond})) {{")
    self.indent()
    _nn = set(self._narrowed_nonnull)  # null_safety B-2: narrowing is loop-local
    # The body runs while the condition is FALSE: `until (x == null || x > 9)` proves
    # x non-null inside, as the else-branch of an if would.
    self._narrowed_nonnull |= self._nonnull_when_false(stmt.condition)
    _gen_loop_body(self, stmt.body, "until")
    self._narrowed_nonnull = _nn
    self.dedent()
    self.emit("}")

# ------------------------------------------------------------------
# Type inference (best-effort for codegen routing)
# ------------------------------------------------------------------
