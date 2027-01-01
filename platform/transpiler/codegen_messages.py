"""
Yeet Message Dispatch Module
Handles translation of Yeet message sends to C++ method calls.
Full extraction of gen_message_send and all dispatch helpers.
"""

import sys
import os

transpiler_path = os.path.dirname(__file__)
sys.path.insert(0, transpiler_path)

try:
    from .ast_nodes import *
except ImportError:
    from ast_nodes import *


# The manifest registry of the build in progress, for the hints below (set by
# CppCodeGen.generate). None outside a build: the hints then fall back to plain text.
_HINT_REGISTRY = None
# The codegen of the build in progress, for _is_query_send (set by CppCodeGen.generate).
_QUERY_CODEGEN = None


def _is_query_send(node) -> bool:
    """L2: a no-argument send the manifest marks a query (`[xs count]`,
    `[r exitCode]`) reads without side effects, as the `xs.count` it replaced did — so it
    makes an expression no more impure than its receiver. Unknown → False (a send)."""
    cg = _QUERY_CODEGEN
    if cg is None or len(node.parts) != 1 or node.parts[0].argument is not None:
        return False
    reg = getattr(cg, "_bandolier", None)
    if reg is None:
        return False
    try:
        t = (cg._infer_type(node.receiver) or "").rstrip("?").split("#")[0].split("::")[-1]
    except Exception:
        return False
    return bool(t) and reg.is_query(t, node.parts[0].selector)


def _unrouted(type_name, selector, node=None):
    """Error for a send to a platform type that names no method of it. (
    D6: the text used to explain the compiler — "that selector isn't routed by the Bytes
    manifest, so there's nothing to dispatch the call to" — which is not something the
    author of the send can act on. It now says what is wrong in the program's terms and
    offers the nearest names the type does have.)"""
    try:
        from .codegen import CodeGenError
    except ImportError:
        from codegen import CodeGenError
    shown = selector.replace("_", ":") + (":" if "_" in selector else "")
    reg = _HINT_REGISTRY
    props = (getattr(reg, "properties", None) or {}).get(type_name) or {}
    if selector in props:
        return CodeGenError(
            f"'{selector}' is a property of '{type_name}', not a method",
            getattr(node, "line", None), getattr(node, "col", None),
            hint=f"read it with a dot: x.{selector}")
    routed = sorted(k.replace("_", ":") for k in ((getattr(reg, "routing", None) or {}).get(type_name) or {}))
    return CodeGenError(
        f"'{type_name}' has no method '{shown}'",
        getattr(node, "line", None), getattr(node, "col", None),
        hint=_n3_near(shown, list(routed) + sorted(props), selector.split("_")[0]) if (routed or props)
        else "check the selector's spelling, and the type of the receiver")


# Standard-library names that have been removed, mapped to the migration hint
# shown when a program still sends to them (see the check in the message-send
# dispatcher). Deliberately a plain dict — not a *TYPE*/*WIDGET* set — so
# gen_yeeti.py does not harvest these as live stdlib types.
_REMOVED_STDLIB_NAMES = {
    "Assert": ("'Assert' was removed from the standard library. In tests, use "
               "YeetTest's [self assert:...]; for runtime preconditions, use guard."),
    "MessageBus": ("'MessageBus' was renamed to ControlBus (module ControlBus). "
                   "Run `yeet migrate` in the project to update its sources."),
}


# ─────────────────────────────────────────────────────────────────────────────
# (C.5 native tail) RETIRED: the four-selector UI-thread-only guard
# (_UI_ONLY_WINDOW_SELECTORS + _check_thread_safety).
#
# It existed because Window::{addChild,addChildFlex,setMenuBar,showContextMenu}
# mutated UI state (the _elements vector / _menubar pointer / _ctx_menu) and
# called _redraw() synchronously, bypassing the _ui_post funnel — so a call from
# a background closure raced the renderer, and the only protection was rejecting
# it at compile time.
#
# Those four Window methods now route through the lane funnel themselves (off the
# UI thread they marshal to the main lane via UIQueue::push + the wake hook,
# applying on the UI thread serialized with render; on the UI thread they run
# synchronously as before). Window is a serialized object (S9), so the lane rule
# subsumes the guard: cross-lane reads / non-void sends are rejected, and a
# cross-lane void structural send now queues safely instead of being a compile
# error. See SERIALIZED-OBJECTS-design.md §5 ("the guard is retired; the lane
# rule subsumes it") and §7 ("Window joins the mechanism").
# ─────────────────────────────────────────────────────────────────────────────

# ─────────────────────────────────────────────────────────────────────────────
# UIElement category — the built-in widget receivers that accept the universal
# setVisible:/setEnabled:/setStyle:/setTooltip: selectors. Mirrors the built-in
# half of the former `_all_ui_types` set exactly (user classes are added at the
# call site via self.classes). Used to canonicalize instance dispatch to the
# synthetic "UIElement" manifest key. NOTE: deliberately NOT every widget — e.g.
# Image/Badge/Menu are excluded, matching the pre-migration predicate.
# ─────────────────────────────────────────────────────────────────────────────
_UI_ELEMENT_WIDGET_NAMES = {
    "Label", "Button", "ProgressBar", "Slider", "Checkbox", "Toggle",
    "TextInput", "SelectList", "Spacer", "Divider",
    "HorizontalList", "VerticalList", "GridContainer", "Expander", "ScrollView", "ZStack",
}

# Widget receiver types whose INSTANCE methods are routed via ui.manifest.json
# (migrated from the per-widget dispatch blocks). Used to scope the self-
# maintaining instance-dispatch tripwire.
_WIDGET_INSTANCE_ROUTED_TYPES = {
    "TabView", "ContextMenu", "Menu", "MenuBar", "MenuItem", "Splitter",
    "MultiLineTextInput", "NumberInput", "RadioGroup", "Badge", "ZStack",
    "ScrollView", "RenderContext",
    # table-driven widgets (M8)
    "Label", "Divider", "Image", "Dropdown", "Button", "ProgressBar", "Slider",
    "Checkbox", "Toggle", "SelectList", "TextInput", "StatusBar",
}

# Receiver types that accept the direct color setters (setBackgroundColor/etc.).
# Mirrors the former `_UI_WIDGET_TYPES` set exactly — built-in widgets/containers
# plus the UIElement/UIControl bases, but NOT user classes. Used to canonicalize
# instance dispatch to the synthetic "UIStyleable" key.
_UI_WIDGET_TYPES = {
    "UIElement", "UIControl", "Label", "Button", "VerticalList", "HorizontalList",
    "TextInput", "MultiLineTextInput", "NumberInput", "Checkbox", "Toggle",
    "Slider", "ProgressBar", "SelectList", "Dropdown", "RadioGroup", "Badge",
    "Spacer", "Divider", "ScrollView", "TabView", "GridContainer", "Expander", "ZStack",
    "Splitter", "StatusBar", "Image", "MenuBar",
}

def _seal_handler_payload(closure, expected_name, ctx_desc, line=None):
    """Type wall (§2.6): enforce a handler closure's payload type from its selector.

    On these selectors (UI ``on*`` handlers, ``onMenuSelect``, the file dialogs,
    and — on the bus side — ``subscribe``) *every* handler receives the event or
    message, so the closure must be ``@(<expected_name>)<name> [with:<...>] do:{...}``.
    The parser accepts the generic block grammar (a bare ``{...}`` body or a
    ``@with:<...>`` capture list with no bound parameter), which lowers to a
    param-less lambda that cannot bind to the handler's ``std::function`` and never
    compiled. This turns those into clean Yeet diagnostics:

    - No typed parameter (bare body or ``@with:`` only) -> the payload is required.
    - A parameter typed as something other than ``expected_name`` -> mismatch.

    A no-op for non-closures. Only payload-bearing selectors call this; genuinely
    no-argument callbacks (``onRightClick``, ``after:do:``, ``onClose:``,
    ``forEach``) never reach here.
    """
    if type(closure).__name__ != "ClosureExpr":
        return
    try:
        from .codegen import CodeGenError
    except ImportError:
        from codegen import CodeGenError
    pt = getattr(closure, "param_type", None)
    if getattr(closure, "param_name", None) is None or pt is None:
        raise CodeGenError(
            f"{ctx_desc} handler must take a @({expected_name}) parameter — every "
            f"handler receives the {expected_name}. Write it as "
            f"@({expected_name})<name> do: ... (optionally with:<...> before do:).",
            line=line,
        )
    if pt.name != expected_name:
        raise CodeGenError(
            f"{ctx_desc} delivers a {expected_name} to its handler, but the "
            f"closure parameter is annotated @({pt.name}). "
            f"Use @({expected_name}) or drop the annotation.",
            line=line,
        )


def _bare_on_event_error(selector, line=None):
    """Reject the bare unary form of a UI on<Event>: selector ([widget onEvent],
    no argument).

    An on<Event>: selector registers or clears a handler — there is no invoke
    path in codegen, so it can never *fire* the event. The bare form used to
    compile to setOnX(nullptr) (widget selectors) or crash on a missing capture
    list (onKey); either way a dropped `do:{}` clause silently changed behavior
    instead of failing. This turns the bare form into a clean CodeGenError:
    register with a `do:{}` closure (or an EventHandler value), or clear with an
    explicit `:null`.

    A single predicate (argument is absent) applied at both the shared widget
    block and the onKey block; the :null and closure/EventHandler branches are
    left untouched.
    """
    try:
        from .codegen import CodeGenError
    except ImportError:
        from codegen import CodeGenError
    return CodeGenError(
        f"`{selector}` registers or clears a handler; pass a `do:{{}}` closure, or "
        f"`null` to clear (`[widget {selector}:null]`). It cannot be called to fire "
        f"the event.",
        line=line,
    )


_HANDLER_LITERAL_NODES = {
    'IntLiteral': 'an Int literal', 'FloatLiteral': 'a Float literal',
    'StringLiteral': 'a String literal', 'BoolLiteral': 'a Bool literal',
    'ArrayLiteral': 'an array literal', 'InterpolatedString': 'a String',
}


def _check_handler_argument(self, arg, selector, line=None):
    """Reject a malformed argument to a handler-registering selector
    (`on<Event>:` on a widget, `onKey:` on a window) before it reaches g++.

    The registration rule is uniform: pass a `do:{}` closure to register, an
    `EventHandler` value to share one, or `null` to clear. The closure and
    `null` forms are handled by the callers before this check; what is left is
    a value expression, which is passed straight through to the C++ setter.
    A literal (`[input onBlur:5]`) or an expression whose type is known and is
    not EventHandler (`[input onBlur:[s uppercased]]`) can never be a handler,
    and used to die at g++ with `setOnBlur((int64_t)5)` — a C++ error for a
    Yeet mistake. A value whose type can't be inferred stays a pass-through
    (a handler held in a variable the inference doesn't see still works).
    """
    try:
        from .codegen import CodeGenError
    except ImportError:
        from codegen import CodeGenError
    cls = type(arg).__name__
    what = _HANDLER_LITERAL_NODES.get(cls)
    if what is None:
        t = None
        try:
            t = self._infer_type(arg)
        except CodeGenError:
            raise
        except Exception:
            t = None
        if t is None or t == "EventHandler":
            return
        what = f"a value of type {t}"
    raise CodeGenError(
        f"`{selector}:` takes a handler, not {what}. Pass a `do:{{}}` closure "
        f"(`[widget {selector}:@(UIEvent)ev do:{{ … }}]`), an EventHandler value, "
        f"or `null` to clear (`[widget {selector}:null]`).",
        line=line,
    )


def _owner_bound_slot(self, closure, slot):
    """Closures as objects: does this closure lower to an owner object whose
    `self` is the RECEIVER of the send? True for a slot whose manifest owner is a type
    other than the general owner (`"owner": "Array"` on a HOF, the cell on `update:do:`,
    the tree on `traverse:`) when the body names a bare `self` (a body that never does is
    still a plain lambda, the permitted optimisation)."""
    owner = (slot or {}).get("owner")
    return bool(owner and owner != "Invocation" and type(closure).__name__ == "ClosureExpr"
                and self._closure_body_uses_self(closure.body))


def _owner_bind_begin(self, owner, array_elem=None, slot=None):
    """Start a receiver-owned send: the name the receiver will be bound to (evaluated
    once, where the send is) and the `bound` record gen_closure needs. A slot that
    STORES its closure (a lane-marked handler, or one declared `"stored": true` — the
    widget / Window / Socket handlers) gets a WEAK owner: the object outlives
    the frame and must not keep its owner alive."""
    seq = getattr(self, '_owner_bind_seq', 0) + 1
    self._owner_bind_seq = seq
    name = f"__yeet_owner_{seq}"
    slot = slot or {}
    weak = bool(slot.get("lane")) or bool(slot.get("stored"))
    return {"owner": owner, "name": name, "array_elem": array_elem, "weak": weak}


def _owner_recv_through_temporary(self, recv_node, wrap=None):
    """For a receiver-owned send whose receiver is a FIELD CHAIN OF A FRESH OBJECT —
    `[[self worker].items forEach:… self …]` — return (prelude line, receiver C++), else
    None.

    Dangling-receiver handoff. The owner-bound send binds its receiver in a
    statement of its own (`auto&& __yeet_owner_N = <recv>;`). That is right for a local
    and for a temporary that IS the receiver (the `auto&&` keeps it alive). But a field
    of an object a send just returned — `yeet_nn(this->_worker_impl(), …)->items` — is a
    reference INTO a temporary that dies at the end of that statement: the closure then
    walked freed memory (AddressSanitizer: heap-use-after-free). So the object at the
    root of the chain is bound first, by value (a shared_ptr: the object stays alive for
    the block), and the chain is read from that binding.
    """
    chain = []
    node = recv_node
    while isinstance(node, DotAccess) and not getattr(node, "optional", False):
        chain.append(node)
        node = node.receiver
    if not chain or not _expr_is_impure(node):
        return None
    try:
        root_t = self._infer_type(node)
        if not root_t or not self.is_ref_type(root_t):
            return None
        root_nullable = self._expr_is_nullable(node)
    except Exception:
        return None
    seq = getattr(self, '_owner_root_seq', 0) + 1
    self._owner_root_seq = seq
    root_name = f"__yeet_owner_root_{seq}"
    root_cpp = self.gen_expr(node)
    expr = IdentifierExpr(name=root_name, line=getattr(node, 'line', None), col=getattr(node, 'col', None))
    for d in reversed(chain):
        expr = DotAccess(receiver=expr, property_name=d.property_name,
                         line=getattr(d, 'line', None), col=getattr(d, 'col', None))
    _st, _sn = dict(self._var_types), dict(self._var_nullable)
    self._var_types[root_name] = root_t
    self._var_nullable[root_name] = root_nullable
    try:
        recv_cpp = self.gen_expr(expr)
    finally:
        self._var_types, self._var_nullable = _st, _sn
    return (f"auto {root_name} = {root_cpp};", wrap(recv_cpp) if wrap else recv_cpp)


def _owner_bound_send(self, bound, recv, routed, recv_node=None, wrap=None):
    """Wrap a routed call whose closure argument is a receiver-owned object: the receiver
    is bound ONCE (`auto&&` — an lvalue stays a reference, a temporary is kept alive for
    the call), the owner class is defined in that binding's scope, and the routed call
    (rendered with the bound name as its receiver) is returned — all inside an
    immediately-invoked lambda, so the whole send stays one expression and is evaluated
    exactly where it is written: inside a loop condition, every iteration."""
    try:
        from .codegen import CodeGenError
    except ImportError:
        from codegen import CodeGenError
    pend = getattr(self, '_pending_owner_bind', None)
    if not pend or pend.get("name") != bound["name"]:
        raise CodeGenError("internal: the receiver-owned closure left no owner class for its send site",
                           None, None)
    self._pending_owner_bind = None
    pad = "    " * (self.indent_level + 1)
    lines = [f"([&]() -> decltype(auto) {{"]
    through = _owner_recv_through_temporary(self, recv_node, wrap) if recv_node is not None else None
    if through is not None:
        lines.append(pad + through[0])
        recv = through[1]
    lines.append(f"{pad}auto&& {bound['name']} = {recv};")
    lines += [pad + ln for ln in pend["lines"]]
    lines += [f"{pad}return {routed};",
              f"{'    ' * self.indent_level}}}())"]
    return "\n".join(lines)


def _declared_setter_name(call_template):
    """`{recv}->setOnFocus(…)` → "setOnFocus": the setter a declared handler slot calls,
    for the non-closure forms (`:null`, an EventHandler value) that share it."""
    if not call_template or not call_template.startswith("{recv}->"):
        return None
    rest = call_template[len("{recv}->"):]
    name = rest.split("(", 1)[0]
    return name or None


def _render_declared_handler(self, recv_type, sel_key, recv, closure, args, msg, closure_index=0, adapt=None):
    """Closures as objects: render a STORED-handler send (a widget's on*:, a
    Window's onKey:/onMenuSelect:/onRightClick:, a dialog completion, the canvas click)
    through its declared manifest slot. The ladders in this file still assemble the
    closure (the two-part `on*: … do:` form, the `:null` clear, an EventHandler value
    passed in, the bare-unary refusal) — the closure's OWNER and the call shape are the
    manifest's: a body naming `self` is the owner object with a weak back-reference to the
    bound receiver, a body that does not is a plain lambda with by-value captures. A
    selector the manifest does not declare is a tripwire, not a silent fallback.
    `args` are the other, already-generated arguments in positional order (the closure's
    own position is `closure_index`); `adapt` wraps the lowered closure (onKey's String
    form)."""
    reg = getattr(self, "_bandolier", None)
    entry = reg.routing_entry(recv_type, sel_key) if reg is not None else None
    slot = ((entry or {}).get("closure_args") or {}).get(str(closure_index))
    if slot is None:
        raise _unrouted(recv_type, sel_key, msg)
    _n3_no_payload(self, slot, closure, msg)
    if _owner_bound_slot(self, closure, slot):
        bound = _owner_bind_begin(self, slot["owner"], None, slot=slot)
        cb = self.gen_closure(closure, slot=slot, bound=bound)
        cb = adapt(cb) if adapt else cb
        rendered = reg.render_call(recv_type, sel_key, bound["name"], args[:closure_index] + [cb] + args[closure_index:])
        if rendered is None:
            raise _unrouted(recv_type, sel_key, msg)
        return _owner_bound_send(self, bound, recv, rendered, recv_node=msg.receiver)
    cb = self.gen_closure(closure, escaping=True, slot=slot)
    cb = adapt(cb) if adapt else cb
    rendered = reg.render_call(recv_type, sel_key, recv, args[:closure_index] + [cb] + args[closure_index:])
    if rendered is None:
        raise _unrouted(recv_type, sel_key, msg)
    return rendered


def _compute_array_route_subs(self, msg) -> dict:
    """Call-site substitutions for element-type-aware Array routing.

    Returns the named placeholders the Array manifest templates reference:
      - `loc`       : the Yeet source location (`"file", line`) for bounds-check
                      helpers (at/get).
      - `elem_targ` : an explicit element-type template arg (`<CoAnimal>`) when the
                      receiver is a property array (::std::vector<::std::any> of a
                      known user element type, i.e. needs_cast). Empty string for
                      typed-array locals and unknown-element receivers — which
                      keeps those emits byte-identical to the pre-routing forms.

    needs_cast / cpp_elem are computed the same way the element-type bookkeeping
    does: look the receiver variable (an IdentifierExpr name or a
    `self.<prop>` DotAccess) up in `_array_elem_types` / `_typed_arrays`.
    """
    src_file = os.path.basename(
        getattr(self, 'current_source_file', None) or getattr(self, 'yeet_source_file', '?'))
    src_line = getattr(msg, 'line', 0)
    loc = f'"{src_file}", {src_line}'

    elem_targ = ""
    elem_yeet, is_typed = self._receiver_array_elem(msg.receiver)
    if elem_yeet and not is_typed:
        elem_targ = f"<{self._stdlib_type_to_cpp(elem_yeet)}>"
    return {"loc": loc, "elem_targ": elem_targ}


# S8 — structural mutation of the collection being iterated
# ---------------------------------------------------------------------------

# Array selectors that resize or reorder the backing vector and so invalidate an
# in-progress iteration (append/prepend/insert reallocate; remove*/removeAll shift
# or clear). set:at:/set:to: replace in place (size stable) and sorted/reversed/
# slice* return new arrays, so they are safe during iteration and are NOT listed.
_ARRAY_STRUCTURAL_MUTATORS = frozenset({
    "append:", "prepend:", "insert:at:", "appendAll:",
    "remove:", "removeAt:", "removeLast", "removeAll",
})


# D — a mutating send to a value-typed parameter (value_param_mutation handoff,
# ). A codegen value type passed as a parameter is a `const T&`
# (gen_param_list): an immutable view — native wad contract R4, app_kit
# known_issues, and the T5 smoke pattern all say so. A mutating selector sent to
# such a parameter is therefore a bug today: the append/remove family fails late
# in g++ (non-const member/free call on a const ref, with an impossible "declare
# without const" hint), while set:to:/set:at: compile silently and write through
# a const_cast — reference semantics the language does not promise, leaking the
# mutation all the way back to the caller's local. Both are caught here, at the
# send, before either outcome.
#
# Keyed by the parameter's DECLARED value type; each selector set is the mutators
# the Core manifest routes for that type in its `form: value` block (Array as a
# const vector&, Map as a const YeetMap&, Set as a const YeetSet&). NOT listed:
# String (immutable — no value mutators), and Bytes / StringBuilder, whose
# parameters gen_param_list passes BY VALUE (a copy), so mutating them is local
# and safe. Element reads/queries (count, at:, get:, contains:, …) are absent, so
# a read through a value parameter stays legal.
_VALUE_PARAM_MUTATORS = {
    "Array": _ARRAY_STRUCTURAL_MUTATORS | {"set:to:", "set:at:"},
    "Map":   frozenset({"set:to:", "remove:", "removeAll", "merge:"}),
    "Set":   frozenset({"add:", "remove:", "removeAll"}),
}


def _check_value_param_mutation(self, msg):
    """Reject a mutating selector sent to a value-typed method parameter.

    Precise, not heuristic: fires only when the receiver is a bare parameter name
    (`_method_param_names`) whose declared type is a value collection
    (`_method_param_types`) and the selector is one of that type's mutators. A
    local copy bound under a different name, or a class instance, is untouched —
    the blessed copy-then-mutate / pass-a-class patterns stay legal. The companion
    const-view paths the handoff notes (HOF `self`, `[arr get:i]` elements) are a
    different receiver shape and out of this check's scope."""
    recv = msg.receiver
    if not isinstance(recv, IdentifierExpr):
        return
    if recv.name not in getattr(self, "_method_param_names", set()):
        return
    ptype = getattr(self, "_method_param_types", {}).get(recv.name)
    muts = _VALUE_PARAM_MUTATORS.get(ptype)
    if not muts:
        return
    sel = _closure_selector_string(msg.parts)
    if sel not in muts:
        return
    try:
        from .codegen import CodeGenError
    except ImportError:
        from codegen import CodeGenError
    raise CodeGenError(
        f"'{sel}' mutates '{recv.name}', but a value-typed parameter is a read-only "
        f"view ({ptype} parameters are passed by const reference).",
        getattr(msg, "line", None), getattr(msg, "col", None),
        hint=(f"bind it to a local first ({ptype} mine = {recv.name};) — the copy is "
              f"yours to change — or pass a class instance when the caller must see "
              f"the change."))


_UNTYPED_STORES = {"Array": frozenset({"append:", "prepend:", "insert:at:"})}


def _check_collection_into_untyped(self, msg):
    """, : `Array outer = @[]; [outer append:inner];` with
    `inner` an Array reached g++ as "no matching function for call to
    'Value::Value(Array<Value>&)'". An untyped collection holds single values (numbers,
    Bools, Strings, objects); another collection cannot be stored in one."""
    try:
        rt = self._infer_type(msg.receiver)
    except Exception:
        return
    stores = _UNTYPED_STORES.get(rt or "")
    if not stores or _closure_selector_string(msg.parts) not in stores:
        return
    if not self._is_declared_untyped_array(msg.receiver):
        return
    arg = msg.parts[0].argument
    try:
        at = self._infer_type(arg) if arg is not None else None
    except Exception:
        return
    abase = (at or "").split("#")[0].rstrip("?")
    if abase not in ("Array", "Map", "Set"):
        return
    try:
        from .codegen import CodeGenError
    except ImportError:
        from codegen import CodeGenError
    an = "an" if abase == "Array" else "a"
    raise CodeGenError(
        f"an untyped {rt} holds single values (numbers, Bools, Strings, objects), and this "
        f"stores {an} {abase} in one.",
        getattr(msg, "line", None), getattr(msg, "col", None),
        hint=f"wrap the {abase} in a class of your own and store that, or keep the "
             f"collections in a typed {rt} of such objects.")


def _check_const_local_mutation(self, msg):
    """, : `const a = @[1, 2]; [a append:3];` reached g++ as
    "no matching function for call to 'yeet_array_append(const vector&…)'". A `const`
    local of a value collection is read-only; a mutating selector sent to it is refused
    here. Same precision as the value-parameter check above: a bare const local name,
    whose type is a value collection, and one of that type's mutators."""
    recv = msg.receiver
    if not isinstance(recv, IdentifierExpr):
        return
    if recv.name not in getattr(self, "_const_local_names", ()) \
            or recv.name in getattr(self, "_method_param_names", set()):
        return
    ctype = (self._var_types.get(recv.name) or "").split("#")[0].rstrip("?")
    muts = _VALUE_PARAM_MUTATORS.get(ctype)
    if not muts:
        return
    sel = _closure_selector_string(msg.parts)
    if sel not in muts:
        return
    try:
        from .codegen import CodeGenError
    except ImportError:
        from codegen import CodeGenError
    raise CodeGenError(
        f"'{sel}' mutates '{recv.name}', but '{recv.name}' is a const: a const {ctype} "
        f"cannot be changed after its declaration.",
        getattr(msg, "line", None), getattr(msg, "col", None),
        hint=(f"declare it without const ({ctype} {recv.name} = …;) if it is meant to change, "
              f"or copy it into a local you own ({ctype} mine = {recv.name};)."))


def _closure_selector_string(parts):
    """`insert:at:` for a keyword send, `removeLast` for a unary one."""
    if any(p.argument is not None for p in parts):
        return "".join(p.selector + ":" for p in parts if p.selector)
    return ":".join(p.selector for p in parts if p.selector)


def _emit_iter_warning(self, text, line):
    """Record and surface a non-fatal S8 warning (the one case codegen can see but
    not prove: the iterated array handed to a callee that might mutate it)."""
    rec = getattr(self, "_iter_warnings", None)
    if rec is None:
        rec = self._iter_warnings = []
    rec.append((line, text))
    loc = f" (line {line})" if line else ""
    sys.stderr.write(f"warning: {text}{loc}\n")


def _check_iterating_mutation(self, msg, closure, hof_sel):
    """S8: inside an Array higher-order-function body (`forEach:`/`map:`/`filter:`/
    `find:`/`any:`/`all:`/`sortedBy:`) the receiver array is being iterated, so
    structurally mutating that same array from the body invalidates the walk —
    undefined behaviour in the generated C++. Reject the cases we can see for certain;
    warn where the array is handed to another call that might mutate it (the callee is
    opaque here — the limitation the design acknowledges).

    The iterated array is reachable in the body only as `self` (the const receiver-view,
    ) or under a captured name — `with:<arr>` / `with:<arr as a>` for a local
    receiver, `with:<self as app>` + `app.<prop>` for a `self.<prop>` receiver. A send to
    any other name is a different object, so this is precise, not heuristic. Nested
    closures rebind `self`, so `self`-detection stops at a nested-closure boundary; a
    captured name stays valid through nesting (it had to be re-captured to be used)."""
    try:
        from .codegen import CodeGenError
    except ImportError:
        from codegen import CodeGenError

    recv = msg.receiver
    caps = getattr(closure, "captures", None) or []

    # The strongest, earliest signal: capturing the very array being iterated. Inside
    # the body `self` IS this array (a const, read-only view), so reads need no capture;
    # the only thing `with:<arr>` adds is a SECOND, MUTABLE handle to the collection
    # under iteration — an oblivious footgun or a deliberate bypass of the const view.
    # Reject it at the capture, before any use: it closes the whole class (mutation,
    # aliasing, passing it to a callee) in one place. Local receiver only; the enclosing
    # object captured for a `self.<prop>` receiver (`self as app`) has other legitimate
    # uses, so that case is left to the mutation error / warning below.
    if isinstance(recv, IdentifierExpr):
        for c in caps:
            if c.name == recv.name:
                reached = f"`{c.alias}`" if c.alias else f"`{c.name}`"
                raise CodeGenError(
                    f"`{hof_sel}:` captures {reached}, the Array it is iterating over. Inside the body "
                    f"`self` already IS that Array (a read-only view), so capturing it again only hands "
                    f"back a mutable handle to the collection under iteration.",
                    getattr(closure, 'line', None), None,
                    hint="drop the capture and read the Array through `self` "
                         "(`self.count`, `[self at:i]`); to build a changed Array, return one from `map:` "
                         "or collect into a different Array and apply after the loop.")

    array_names = set()        # body identifiers that denote the iterated array
    dotted = None              # (owner-alias, property) for a `self.<prop>` receiver
    if isinstance(recv, IdentifierExpr):
        for c in caps:
            if c.name == recv.name:
                array_names.add(c.alias or c.name)
    elif isinstance(recv, DotAccess) and isinstance(recv.receiver, SelfExpr):
        for c in caps:
            if c.name == "self" and c.alias:
                dotted = (c.alias, recv.property_name)

    def denotes_array(node, self_is_array):
        if isinstance(node, SelfExpr):
            return self_is_array
        if isinstance(node, IdentifierExpr):
            return node.name in array_names
        if (dotted is not None and isinstance(node, DotAccess)
                and isinstance(node.receiver, IdentifierExpr)
                and node.receiver.name == dotted[0]
                and node.property_name == dotted[1]):
            return True
        return False

    warned_lines = set()

    def walk(node, self_is_array):
        if node is None:
            return
        if isinstance(node, (list, tuple)):
            for x in node:
                walk(x, self_is_array)
            return
        if isinstance(node, MessageSend):
            sel = _closure_selector_string(node.parts)
            if denotes_array(node.receiver, self_is_array) and sel in _ARRAY_STRUCTURAL_MUTATORS:
                raise CodeGenError(
                    f"`{sel}` mutates the Array that `{hof_sel}:` is iterating over — adding to or "
                    f"removing from a collection mid-iteration invalidates the walk.",
                    getattr(node, 'line', None) or closure.line, getattr(node, 'col', None),
                    hint="collect the changes and apply them after the loop, iterate a copy "
                         "(e.g. [arr sorted]), or use a plain `repeat` loop.")
            # In-place element writes don't resize the Array, so they don't invalidate the
            # walk — but inside a HOF body `self` is a read-only const view of the iterated
            # Array, so writing an element back through it is still forbidden.
            # Before the value_param_mutation work this slipped through a const_cast in the
            # set:to:/set:at: templates (the open question in that handoff); it is now a
            # clean error here, matching how `append:` on `self` is rejected one line up.
            if denotes_array(node.receiver, self_is_array) and sel in ("set:to:", "set:at:"):
                raise CodeGenError(
                    f"`{sel}` writes back into the Array that `{hof_sel}:` is iterating over, but "
                    f"inside the body `self` is a read-only view of it.",
                    getattr(node, 'line', None) or closure.line, getattr(node, 'col', None),
                    hint="build the changed Array by returning the new element from `map:`, or "
                         "collect the writes and apply them to a separate Array after the loop.")
            for p in node.parts:
                if p.argument is not None and denotes_array(p.argument, self_is_array):
                    ln = getattr(node, 'line', None) or closure.line
                    if ln not in warned_lines:
                        warned_lines.add(ln)
                        _emit_iter_warning(
                            self,
                            f"the Array being iterated by `{hof_sel}:` is passed to `{sel}`; if that call "
                            f"mutates it the iteration is undefined (the callee can't be checked here)",
                            ln)
        # A nested closure rebinds `self`; descend with self_is_array cleared. Captured
        # names remain name-valid, so array_names detection continues across the boundary.
        if type(node).__name__ == "ClosureExpr":
            walk(node.body, False)
            return
        if hasattr(node, '__dataclass_fields__'):
            for f in node.__dataclass_fields__:
                v = getattr(node, f, None)
                if isinstance(v, (list, tuple)) or hasattr(v, '__dataclass_fields__'):
                    walk(v, self_is_array)

    walk(closure.body, True)


# ---------------------------------------------------------------------------
# (collection-parameter UAF) + #5 (evaluation order).
#
# A Yeet message send lowers to a C++ call `recv->m(a, b, …)`. C++ leaves the order
# of the operands of a call UNSPECIFIED, and g++ evaluates them right-to-left — so
# `[p a:[x next] b:[x next]]` ran b before a (#5). And a value-type collection arg is
# passed by const reference, so `[h walk:h.bag.xs]` passes a reference into `h.bag`;
# if the callee reassigns `h.bag`, that reference dangles (#1, a heap-use-after-free).
#
# Both are fixed by wrapping the call in an immediately-invoked lambda that (a) pins
# the owning shared_ptr of any by-reference collection argument by VALUE, keeping it
# alive for the whole call, and (b) binds each side-effecting argument to a temporary
# in SOURCE ORDER before the call. Pure arguments (literals, identifiers, plain field
# reads) stay inline, so an ordinary call is emitted unchanged — the wrapper appears
# only when a pin or an ordering actually matters. Interpolation and array literals
# were already left-to-right (they emit brace-init-lists, which C++ sequences).
# ---------------------------------------------------------------------------

def _expr_is_impure(node) -> bool:
    """True when evaluating `node` may have a side effect whose order is observable —
    i.e. it contains a message send. Closure bodies are NOT descended: their sends run
    when the closure is invoked, not while this argument is evaluated."""
    import dataclasses as _dc
    found = [False]
    def w(n):
        if found[0] or n is None:
            return
        if isinstance(n, MessageSend):
            if _is_query_send(n):           # a query is as pure as its receiver (L2)
                w(n.receiver)
                return
            found[0] = True
            return
        if isinstance(n, ClosureExpr):
            return
        if isinstance(n, (list, tuple)):
            for x in n:
                w(x)
        elif _dc.is_dataclass(n) and not isinstance(n, type):
            for f in _dc.fields(n):
                w(getattr(n, f.name, None))
    w(node)
    return found[0]


def _pin_owner_expr(self, arg):
    """If `arg` is a value-type collection reached through a reference-typed owner
    (`obj.items`, where obj is a shared_ptr), return the C++ expression for that owner
    so the call site can pin it alive. Else None. A plain local collection owns its own
    storage (safe); only a member path through a reassignable object is at risk (#1)."""
    if not isinstance(arg, DotAccess) or getattr(arg, "optional", False):
        return None
    if self._infer_type(arg) not in ("Array", "Map", "Set"):
        return None
    owner = arg.receiver
    # Found with the dangling-receiver handoff: the pin is a SECOND copy of
    # the owner expression, so an owner that is itself a send — `[s take:[self
    # makeBox].items]` — was evaluated twice (makeBox ran twice, and the pin held a
    # different Box from the one passed). Such an owner needs no pin: it is a temporary
    # of the send's own expression and lives until the send returns.
    if _expr_is_impure(owner):
        return None
    try:
        if self.is_ref_type(self._infer_type(owner)):
            return self.gen_expr(owner)
    except Exception:
        return None
    return None


# Collection element accessors: a send of one of these returns a REFERENCE into the
# collection's storage (not a fresh owning value), so the result is borrowed and must be
# pinned when it is a shared_ptr object. Any other send — a factory, an ordinary method —
# returns a value that owns its referent and needs no pin.
_ELEMENT_ACCESSORS = frozenset({"at", "get", "first", "last", "find"})


def _needs_value_pin(self, node) -> bool:
    """M1: true when `node` denotes a BORROWED object handle of a user class
    or protocol (a shared_ptr) — a property read (`obj.field`), or a collection element
    read (`[arr at:i]`, `[arr first]`, `[m get:k]`). Such a value is a reference into
    storage the call can release: a method that nulls the property, empties the collection
    or reassigns the slot frees the object mid-call, leaving the receiver's `this` — or an
    object argument — dangling. Copying the shared_ptr (+1) for the length of the call (a
    materialized temporary that lives to the end of the full expression) keeps it alive.

    NOT pinned: a local / parameter / self / super / type receiver (already owns or
    guarantees its referent — no refcount on the common call); a factory or ordinary send
    (returns a fresh owning value, `[Label make]`, `[Foo init]`); value types; and
    value-typed collections (Array/Map/Set), handled through their owner by _pin_owner_expr."""
    if isinstance(node, DotAccess):
        if getattr(node, "optional", False):
            return False
    elif isinstance(node, MessageSend):
        sel = next((p.selector for p in node.parts if p.selector), None)
        if sel not in _ELEMENT_ACCESSORS:
            return False
    else:
        return False
    try:
        t = self._infer_type(node)
    except Exception:
        return False
    if not t:
        return False
    base = t.rstrip("?").split("#")[0]
    if base in ("Array", "Map", "Set"):
        return False
    try:
        return bool(self.is_ref_type(base))
    except Exception:
        return False


# Array's filter:/any:/all: use the closure result as a keep/match
# predicate, and sortedBy: uses it as a LESS-THAN comparator. The C++ templates call the
# closure in a boolean context, so a non-Bool result was coerced to bool and silently
# mis-filtered or mis-sorted — a three-way Int comparator (`return p - q;`) sorted [3,1,2]
# to [2,1,3], and `(p<q) ? 1.5 : -1.5` the same. Require a Bool result so the mistake is a
# clear compile error instead of a wrong answer.
_BOOL_PREDICATE_HOFS = frozenset({"filter", "any", "all", "sortedBy"})


def _check_closure_element_binding(self, msg, closure, selector):
    """L4: `[xs forEach:@(String)x do:{…}]` over an Array#Int passed `check` and
    failed in g++ (the lambda takes `auto&`, so the binding's type was never compared with the
    element's). The binding must accept the element: the same type, a protocol the element
    class conforms to, a base class of it, or Float for Int. Refused only when both types are
    known: an untyped collection (its elements are Values) and an unknown element stay as they
    were. sortedBy:'s second binding is checked the same way. (A TypeRef binding is refused
    before this, with the other TypeRef declarations: L3.)"""
    full = self._full_coll_type_of(msg.receiver) or ""
    if "#" not in full or full.split("#")[0] not in ("Array", "Set"):
        return
    kind, elem = full.split("#", 1)
    elem = elem.rstrip("?")
    for pt, pn, spell in ((getattr(closure, "param_type", None), getattr(closure, "param_name", None), "@({t}){n}"),
                          (getattr(closure, "param2_type", None), getattr(closure, "param2_name", None), "({t}){n}")):
        name = getattr(pt, "name", None)
        if not name or name == elem:
            continue
        if self._type_kind(name) is None or self._type_kind(elem) is None:
            continue
        if not self._assignable(name, elem):
            try:
                from .codegen import CodeGenError
            except ImportError:
                from codegen import CodeGenError
            art = "an" if elem[:1].upper() in "AEIOU" else "a"
            raise CodeGenError(
                f"'{selector}:' passes each element of this {kind}#{elem} to the closure, but its "
                f"binding {spell.format(t=name, n=pn)} can't hold {art} {elem}",
                getattr(closure, "line", None) or getattr(msg, "line", None),
                getattr(closure, "col", None) or getattr(msg, "col", None),
                hint=f"bind the element as {spell.format(t=elem, n=pn)}")


def _check_bool_predicate_closure(self, closure, recv_type, msg):
    if recv_type != "Array" or not isinstance(closure, ClosureExpr):
        return
    first_sel = next((p.selector for p in msg.parts if p.selector), None)
    if first_sel not in _BOOL_PREDICATE_HOFS:
        return
    try:
        from .codegen_expressions import _closure_return_exprs
        from .codegen_core import CodeGenError
    except ImportError:
        from codegen_expressions import _closure_return_exprs
        from codegen_core import CodeGenError
    # Bind the closure's own parameters so its return expressions infer (e.g. `p - q`
    # with p, q typed Int infers Int). Loop-local: restored below.
    _saved = {}
    for _nm, _ta in ((getattr(closure, "param_name", None), getattr(closure, "param_type", None)),
                     (getattr(closure, "param2_name", None), getattr(closure, "param2_type", None))):
        if _nm and _ta is not None and getattr(_ta, "name", None):
            _saved[_nm] = (_nm in self._var_types, self._var_types.get(_nm))
            self._var_types[_nm] = _ta.name
    try:
        for _r in _closure_return_exprs(closure.body):
            try:
                _t = self._infer_type(_r)
            except Exception:
                _t = None
            # Flag only a KNOWN non-Bool type, so an unknown/None inference never
            # produces a false error.
            if _t and _t.rstrip("?") != "Bool":
                _hint = ("`sortedBy:` takes a LESS-THAN comparator: return `a < b` (a Bool), "
                         "not a three-way number like `a - b`"
                         if first_sel == "sortedBy"
                         else f"the `{first_sel}:` closure decides true/false per element; return a Bool condition")
                raise CodeGenError(
                    f"the `{first_sel}:` closure must return a Bool, but this one returns {_t.rstrip('?')}.",
                    getattr(_r, "line", 0) or getattr(closure, "line", 0) or 0,
                    getattr(_r, "col", 0) or 0,
                    hint=_hint)
    finally:
        for _nm, (_had, _old) in _saved.items():
            if _had:
                self._var_types[_nm] = _old
            else:
                self._var_types.pop(_nm, None)


def _maybe_wrap_send(self, recv_node, recv_str, arg_nodes, arg_strs, build):
    """Return the final call string, wrapped in an ordering/pinning IIFE when needed,
    or None to tell the caller to emit the call plainly.

    recv_node/recv_str: the receiver AST node and its generated C++ (recv_node None for
    a static `Type::` call). arg_nodes/arg_strs: parallel lists. build(recv_expr, args)
    assembles the final call from a (possibly rewritten) receiver expr and arg list."""
    pins = []
    for an in arg_nodes:
        po = _pin_owner_expr(self, an)
        if po is not None:
            pins.append(po)
    impure = [_expr_is_impure(an) for an in arg_nodes]
    recv_impure = recv_node is not None and _expr_is_impure(recv_node)
    n_impure = sum(1 for x in impure if x)
    need_order = n_impure >= 2 or (recv_impure and n_impure >= 1)
    # a borrowed object argument (a property read or a collection element
    # of a shared_ptr type) is copied by value, so the callee cannot free it mid-call by
    # releasing the slot it was read from — `[s handle:[s.all at:0]]`, where handle empties
    # s.all. (The receiver is pinned at the call site before _maybe_wrap_send is reached.)
    arg_pin = [_needs_value_pin(self, an) for an in arg_nodes]
    if not pins and not need_order:
        if any(arg_pin):
            # pinning only: a plain call with the borrowed args copied inline. The pinned
            # temporaries live to the end of the full expression, i.e. through the call,
            # so no ordering IIFE is needed.
            return build(recv_str, [f"::Yeet::Core::yeet_pin({a})" if arg_pin[i] else a
                                    for i, a in enumerate(arg_strs)])
        return None   # nothing observable — emit the plain call

    # Dangling-receiver handoff. The operands used to be bound one per
    # STATEMENT (`auto&& _yr = <recv>; auto&& _ya0 = <arg>; return _yr->m(_ya0);`).
    # A temporary dies at the end of the statement that made it, and yeet_nn returns a
    # reference to its argument — so for a receiver that is a fresh object (`[[self
    # worker] greet:[self name]]`) `_yr` referred to a destroyed shared_ptr by the time
    # the call ran. ::Yeet::Core::yeet_ordered{…} evaluates its operands in the same
    # left-to-right order inside ONE expression, so every temporary lives until the call
    # returns, as in a plain `recv->m(args)`. See its comment in yeet_core.h.
    operands = []   # (parameter name, expression), in evaluation order
    recv_expr = recv_str
    if need_order and recv_str is not None and recv_impure:
        operands.append(("_yr", recv_str))
        recv_expr = "_yr"
    for k, po in enumerate(pins):
        # pin the owner by value (shared_ptr +1) for the length of the expression
        operands.append((f"_yo{k}", f"::Yeet::Core::yeet_pin({po})"))
    final_args = list(arg_strs)
    if need_order:
        for i, an in enumerate(arg_nodes):
            if impure[i]:
                nm = f"_ya{i}"
                operands.append((nm, f"::Yeet::Core::yeet_pin({arg_strs[i]})" if arg_pin[i] else arg_strs[i]))
                final_args[i] = nm
            elif arg_pin[i]:
                final_args[i] = f"::Yeet::Core::yeet_pin({arg_strs[i]})"
    else:
        # reached only with owner-pins present (the no-order no-pin case returned above):
        # a borrowed object arg still needs its value copied.
        for i in range(len(arg_nodes)):
            if arg_pin[i]:
                final_args[i] = f"::Yeet::Core::yeet_pin({arg_strs[i]})"
    call = build(recv_expr, final_args)
    params = ", ".join(f"[[maybe_unused]] auto&& {name}" for name, _ in operands)
    exprs = ", ".join(expr for _, expr in operands)
    return ("::Yeet::Core::yeet_ordered{" + exprs + "}.call([&](" + params + ") -> decltype(auto) { return "
            + call + "; })")


def _gen_message_send_original(self, msg: MessageSend) -> str:
    """Translate a Yeet message send to C++.

    This is the largest method in the codegen (~500 lines). It handles every
    [receiver message:arg ...] form and maps it to the right C++ idiom.

    Dispatch order:
      1. super sends       → ParentClass::method(this, args)
      2. Known recv types  → type-specific if-block (Window, Menu, ControlBus…)
      3. User class calls  → recv->method(args) or recv.method(args)
      4. Stdlib types      → Array, String, Map, Set methods
      5. Widget factory    → make_shared<YeetWidget>() + config
      6. Fallthrough       → generic recv->selector(args) best-effort

    ADDING NEW CONSTRUCTS: find the block for the receiver type and add a
    new `if selector_parts == [...]` branch. Use gen_expr() for args.

    Capture safety — easy to get wrong:
      Sync closures (onClick, subscribe):   [&var] reference — safe, runs in-frame
      Async closures (subscribeAsync):      [var] value copy — required, runs off-stack
      Always pass async_capture=True to gen_closure() for async paths.

    Returns: a C++ expression string (no trailing semicolon).
    """
    # Bind CodeGenError once, up front. Several manifest tripwires below raise it
    # before the points where it used to be imported locally; because a local
    # import anywhere in a function makes the name function-local throughout,
    # those earlier raises previously hit UnboundLocalError. The import stays
    # deferred (not module-level) to avoid a codegen <-> codegen_messages cycle.
    try:
        from .codegen import CodeGenError
    except ImportError:
        from codegen import CodeGenError

    # ── super message send — static dispatch to parent class ─────────────
    # [super methodName] or [super methodName:arg ...]
    # Emits: ParentClass::methodName(this, args...) for instance methods
    if isinstance(msg.receiver, SuperExpr):
        return self._gen_super_message_send(msg)

    # B.4 (L3.6): [h invoke] / [h invoke:v] is the one legitimate use of a Do param.
    # Let the receiver through the value-guard in gen_expr for that case only; every
    # other appearance of a Do param as a value is rejected there.
    _do_now = getattr(self, '_do_params', set())
    _sel0 = next((p.selector for p in msg.parts if p.selector), None)
    if (_do_now and isinstance(msg.receiver, IdentifierExpr)
            and msg.receiver.name in _do_now and _sel0 == "invoke"):
        _prev_di = getattr(self, '_do_invoke_recv', False)
        self._do_invoke_recv = True
        try:
            recv = self.gen_expr(msg.receiver)
        finally:
            self._do_invoke_recv = _prev_di
    else:
        recv = self.gen_expr(msg.receiver)

    # A mutating send to a value-typed parameter is a read-only-view violation
    # (contract R4). Checked before any dispatch so it fires whatever the receiver
    # type's routing path — in particular before Array set:to:/set:at: would emit
    # their const_cast template. See _check_value_param_mutation.
    _check_value_param_mutation(self, msg)
    _check_const_local_mutation(self, msg)
    _check_collection_into_untyped(self, msg)
    try:
        from .codegen_readonly import check_class_const_mutation as _ccm
    except ImportError:
        from codegen_readonly import check_class_const_mutation as _ccm
    _ccm(self, msg)

    # ── Bandolier: manifest-driven static-class routing. Static-class sends
    # ([ControlBus publish:...] etc.) are handled by dedicated blocks further
    # down; consult the manifest first so a routed static class wins. Keyed on
    # the class name, since the receiver is a type rather than an instance.
    if isinstance(msg.receiver, TypeRefExpr):
        _sreg = getattr(self, "_bandolier", None)
        # A module enum has cases, not selectors: `[LogLevel info]` was the pre-registry
        # sugar (static Int selectors); the spelling is now `LogLevel.Info` (enum registry).
        if self._is_registry_enum(msg.receiver.name):
            try:
                from .codegen import CodeGenError
            except ImportError:
                from codegen import CodeGenError
            _esel = "_".join(p.selector for p in msg.parts if p.selector)
            _ecases = _sreg.enum_cases(msg.receiver.name) or []
            _match = next((c for c in _ecases if c.lower() == _esel.lower()), None)
            raise CodeGenError(
                f"'{msg.receiver.name}' is an enum; '{_esel}' is not a message it answers.",
                getattr(msg, "line", None), getattr(msg, "col", None),
                hint=(f"Write {msg.receiver.name}.{_match}" if _match else
                      f"Write a case: " + ", ".join(f"{msg.receiver.name}.{c}" for c in _ecases)))
        if _sreg is not None and _sreg.has_routing(msg.receiver.name):
            _ssel = "_".join([p.selector for p in msg.parts if p.selector])
            # `subscribe:` unification: the closure's body keyword chooses delivery —
            # `do:` (sync) routes to subscribeMain, `async:` routes to the background pool
            # (subscribeBackground), the same lowering the legacy `subscribeAsync:` selector
            # used. One surface selector, the keyword selects the lane.
            if msg.receiver.name == "ControlBus" and _ssel == "subscribe":
                _sclo = next((p.argument for p in msg.parts
                              if type(p.argument).__name__ == "ClosureExpr"), None)
                if _sclo is not None and getattr(_sclo, "is_async", False):
                    _ssel = "subscribeAsync"
            _sentry = _sreg.routing_entry(msg.receiver.name, _ssel, static=True)
            if _sentry is not None:
                # a static `/// @blocking` member ([HTTP get:], [OS sleep:]) called
                # from lane code is recorded; the error fires at the end of generate().
                if _sentry.get("blocking"):
                    self._note_blocking_site(msg.receiver.name,
                                             _ssel.replace('_', ':') + (':' if any(p.argument for p in msg.parts) else ''),
                                             getattr(msg, 'line', None))
                # Build C++ args. Slots named in `closure_args` are closures:
                # register the param type for the body's dot-access, then render
                # with gen_closure (not gen_expr). If such a slot is NOT actually
                # a closure (e.g. an object handler), the selector does not apply
                # as a closure-route — fall through to the hardcoded path.
                _cmeta = _sentry.get("closure_args") or {}
                _tmeta = _sentry.get("type_args") or []
                _spread = _sentry.get("spread_arg")
                _aparts = [p for p in msg.parts if p.argument]
                _sargs, _ok = [], True
                for _i, _p in enumerate(_aparts):
                    _m = _cmeta.get(str(_i))
                    if _m is not None:
                        if type(_p.argument).__name__ != "ClosureExpr":
                            if (isinstance(_p.argument, IdentifierExpr)
                                    and _p.argument.name in getattr(self, '_do_params', ())):
                                raise CodeGenError(
                                    f"'{_p.argument.name}' is a Do block handed to a handler "
                                    f"slot. A Do block is ephemeral — its captures are bound to "
                                    f"this frame — so it can't be stored to run later. Pass an "
                                    f"inline block ({{ ... }}) to the handler, or invoke it here "
                                    f"with [{_p.argument.name} invoke].",
                                    line=getattr(msg, 'line', None))
                            _ok = False
                            break
                        _n3_no_payload(self, _m, _p.argument, msg)
                        # Type wall (§2.6): when a static-class closure route
                        # declares its handler's payload type (e.g. ControlBus
                        # subscribe -> ControlBusPacket), the handler must take
                        # that typed parameter. Require it, and reject a mismatch,
                        # cleanly instead of via an opaque C++ template error.
                        # No-argument routes (e.g. OS after:do:) declare no
                        # param_type and are unaffected. The body-type is bound
                        # just below.
                        _declp = _m.get("param_type")
                        _actp = getattr(_p.argument, "param_type", None)
                        if _declp:
                            try:
                                from .codegen import CodeGenError
                            except ImportError:
                                from codegen import CodeGenError
                            if getattr(_p.argument, "param_name", None) is None or _actp is None:
                                raise CodeGenError(
                                    f"[{msg.receiver.name} {_ssel}] handler must take a "
                                    f"@({_declp}) parameter — every handler receives the "
                                    f"{_declp}. Write it as @({_declp})<name> do: ... "
                                    f"(optionally with:<...> before do:).",
                                    line=getattr(msg, 'line', None))
                            if _actp.name != _declp:
                                raise CodeGenError(
                                    f"[{msg.receiver.name} {_ssel}] delivers a {_declp} to its "
                                    f"handler, but the closure parameter is annotated "
                                    f"@({_actp.name}). Use @({_declp}) or drop the annotation.",
                                    line=getattr(msg, 'line', None))
                        if getattr(_p.argument, "param_name", None) and _declp:
                            self._var_types[_p.argument.param_name] = _declp
                        if _m.get("callback_class"):
                            # Closures as objects (Phase 1): the slot's class is
                            # declared, so the closure is an instance of a
                            # generated subclass, not a lambda.
                            self._note_empty_closure(_p.argument)      #
                            _sargs.append(self.gen_callback_object(_p.argument, _m,
                                                                   getattr(msg, 'line', None)))
                        else:
                            # the slot's owner declaration (owner / owner_pending) rides
                            # along: a body that names `self` is lowered to its owner
                            # object, or refused with the owner it will have
                            _sargs.append(self.gen_closure(_p.argument,
                                                           async_capture=bool(_m.get("lane")),  # lane-marked ⇒ deferred ⇒ copy
                                                           # a `stored` slot (no lane) also fires on a later turn, so it
                                                           # must capture by value — e.g. FileDialogOverlay's result
                                                           # continuation. Mirrors _render_declared_handler's escaping
                                                           # path for the ptr-form stored handlers (widgets / Window).
                                                           escaping=bool(_m.get("stored")),
                                                           lane=_m.get("lane"), slot=_m))
                    elif _i in _tmeta:
                        # type-argument slot: the argument is a TypeRef; substitute
                        # its mapped C++ type (e.g. Int -> int64_t) into the template.
                        # Hand the helper the YEET name, not gen_expr's already-qualified
                        # C++ spelling: the helper decides value-vs-shared_ptr from the
                        # type's form (receiver_form), which it can only look up by the
                        # Yeet name — `[Array initWithType:Subscription]` otherwise lowered
                        # to vector<shared_ptr<…>> for a value type (backlog §3a NEW,
                        # ). _cpp_name qualifies the result identically.
                        #
                        # P2-12: this slot takes a TYPE NAME (String, Int, …), not a value.
                        # Passing a value — e.g. `[Map initWithKeys:@["a"] withValues:@[1]]`
                        # instead of `[Map initWithKeys:String withValues:Int]` — used to
                        # splice the value expression into a C++ template parameter and leak
                        # g++ ("temporary of non-literal type 'Array<String>' in a constant
                        # expression"). Refuse it here with a Yeet diagnostic.
                        if not isinstance(_p.argument, TypeRefExpr):
                            _disp = _ssel.replace('_', ':') + ':'
                            raise CodeGenError(
                                f"[{msg.receiver.name} {_disp}] expects a type name in this slot "
                                f"(like String or Int), not a value — e.g. "
                                f"[Map initWithKeys:String withValues:Int], [Array initWithType:Int], "
                                f"[Set initWithType:String]. Build the collection typed and empty, "
                                f"then add data (set:to: / append:).",
                                getattr(msg, 'line', None), getattr(msg, 'col', None))
                        _targ = _p.argument.name
                        # a Map is keyed by String, and
                        # says so: `[Map initWithKeys:Int withValues:V]` built an untyped
                        # map and failed in C++ the moment it was declared `Map#V`.
                        if (msg.receiver.name == "Map" and _p.selector == "initWithKeys"
                                and _targ != "String" and not os.environ.get("YEET_N3_OFF")):
                            raise CodeGenError(
                                f"a Map's keys are Strings, and this asks for {_targ} keys",
                                getattr(_p.argument, 'line', None) or getattr(msg, 'line', None),
                                getattr(_p.argument, 'col', None) or getattr(msg, 'col', None),
                                hint="write [Map initWithKeys:String withValues:…], and make the key a "
                                     "String where it is used — [n toString] for a number")
                        _sargs.append(self._stdlib_type_to_cpp(_targ))
                    elif _i == _spread:
                        # spread slot (e.g. Console print:with:): an array literal's
                        # elements join into one positional substitution.
                        _sargs.append(_spread_slot_value(self, _p.argument))
                    else:
                        _sargs.append(_boundary_arg(self, _sentry, _i, _p.argument, selector=self._send_selector_label(msg)))
                if _ok:
                    _srouted = _sreg.render_call(msg.receiver.name, _ssel,
                                                 msg.receiver.name, _sargs, static=True)
                    if _srouted is not None:
                        return _srouted

    # ── YeetTest assertion dispatch ───────────────────────────────────────
    # ── Do block invoke dispatch ───────────────────────────────────────────
    # [handler invoke]    → handler()
    # [handler invoke:val] → handler(val)
    # Fires when recv is a known Do parameter name in the current method.
    do_params = getattr(self, '_do_params', set())
    if recv in do_params or (
            isinstance(msg.receiver, IdentifierExpr) and
            msg.receiver.name in do_params):
        selector_parts = [p.selector for p in msg.parts if p.selector]
        if selector_parts == ["invoke"] and len(msg.parts) == 1 and not msg.parts[0].argument:
            return f"{recv}()"
        if selector_parts == ["invoke"] and len(msg.parts) == 1 and msg.parts[0].argument:
            val = self.gen_expr(msg.parts[0].argument)
            return f"{recv}({val})"

    # A string literal receiver needs to be a ::std::string so methods
    # like contains:, split: etc. resolve to the yeet_string_* free functions
    # or std::string member functions rather than failing on const char*.
    if isinstance(msg.receiver, StringLiteral):
        recv = f'::std::string({recv})'
    selectors = [p.selector for p in msg.parts if p.selector]
    first_selector = selectors[0] if selectors else ''

    # Array higher-order functions (map/filter/find/forEach/any/all/sortedBy) route
    # declaratively via core.manifest.json. Keyed on the FIRST selector part, not
    # the joined full_selector, because an empty `do:{}` body leaves `do:` unfolded
    # — the send then parses as e.g. `forEach_do`, and a full_selector lookup would
    # miss and fall through to broken generic dispatch (`recv.forEach_do(...)`). The
    # closure is located by scanning all parts (it may live on the `do:` part), then
    # routed with {elem_targ}/{loc} filled by _compute_array_route_subs. Cast-free
    # receivers get an empty {elem_targ}, i.e. the plain yeet_array_X(recv, fn) form.
    _HOF_SELECTORS = {"map", "filter", "find", "forEach", "any", "all", "sortedBy"}
    if first_selector in _HOF_SELECTORS:
        _hreg = getattr(self, "_bandolier", None)
        if _hreg is not None and _hreg.routing_entry("Array", first_selector) is not None:
            _hclosure = None
            for _hp in msg.parts:
                if type(_hp.argument).__name__ == "ClosureExpr":
                    _hclosure = _hp.argument
                    break
            if _hclosure is not None:
                # the Array higher-order functions route on the
                # selector alone, so `[someMap forEach:…]` used to reach the Array
                # helper over a Map and fail as g++ "no matching function for
                # begin(Map&)". A Map has no order to walk — tell the developer in
                # Yeet terms before the C++ begin() error.
                _hrecv_t = (self._infer_type(msg.receiver) or "").rstrip("?")
                if _hrecv_t == "Map":
                    try:
                        from .codegen import CodeGenError
                    except ImportError:
                        from codegen import CodeGenError
                    raise CodeGenError(
                        f"'{first_selector}:' is an Array operation; a Map isn't an ordered "
                        f"sequence. Walk it through its entries — e.g. `[[m entries] {first_selector}:…]` "
                        f"— or iterate [m keys] / [m values].",
                        getattr(msg, "line", None), getattr(msg, "col", None))
                # S8: reject capturing / structurally
                # mutating the very Array this HOF is iterating; warn on opaque callees.
                _check_iterating_mutation(self, msg, _hclosure, first_selector)
                # filter:/any:/all: want a Bool predicate and sortedBy:
                # a less-than Bool comparator; a non-Bool result was coerced and silently
                # mis-sorted/mis-filtered. Require Bool.
                _check_bool_predicate_closure(self, _hclosure, "Array", msg)
                # the binding's type must accept the element type.
                _check_closure_element_binding(self, msg, _hclosure, first_selector)
                # the HOF slot's owner declaration (owner_pending: Array until the
                # value-owner phase) rides along, so a bare `self` is refused by name
                _hmeta = (_hreg.routing_entry("Array", first_selector) or {}).get("closure_args") or {}
                _hslot = next(iter(_hmeta.values()), None) if _hmeta else None
                _hsubs = _compute_array_route_subs(self, msg)
                if _owner_bound_slot(self, _hclosure, _hslot):
                    # `self` in the body is the receiver array — bound once
                    _hbound = _owner_bind_begin(self, "Array", self._receiver_array_elem(msg.receiver), slot=_hslot)
                    _hlam = self.gen_closure(_hclosure, slot=_hslot, bound=_hbound)
                    _hrouted = _hreg.render_call("Array", first_selector, _hbound["name"], [_hlam], extra=_hsubs)
                    if _hrouted is not None:
                        return _owner_bound_send(self, _hbound, recv, _hrouted, recv_node=msg.receiver)
                else:
                    _hlam = self.gen_closure(_hclosure, slot=_hslot)
                    # (1b): when the iterated array is a
                    # property of some object (`[h.bag.xs forEach:…]`), the body can
                    # replace that object (`h.bag = …`), dropping the last owner of
                    # the vector and freeing it mid-walk — a use-after-free the
                    # runtime helper can't see. Pin the owner for the duration of the
                    # call (a shared_ptr owner is co-owned; a value owner is copied),
                    # and iterate the pinned owner's property, so the vector outlives
                    # the walk whatever the body does to the original. `self.xs` and
                    # plain locals need no pin (the receiver object stays alive for
                    # the call), so only a non-self property-chain receiver is wrapped.
                    _pin_owner = None
                    # (An owner that is itself a send is not pinned: the pin would
                    # evaluate it a second time — `[[self makeBox].items forEach:…]` ran
                    # makeBox twice — and it is a temporary of this expression anyway.)
                    if (isinstance(msg.receiver, DotAccess)
                            and not isinstance(getattr(msg.receiver, "receiver", None), SelfExpr)
                            and not _expr_is_impure(msg.receiver.receiver)):
                        _pin_owner = self.gen_expr(msg.receiver.receiver)
                    _call_recv = recv
                    if _pin_owner is not None and recv.startswith(_pin_owner):
                        _call_recv = "_yeet_iter_pin" + recv[len(_pin_owner):]
                    _hrouted = _hreg.render_call("Array", first_selector, _call_recv, [_hlam], extra=_hsubs)
                    if _hrouted is not None:
                        if _pin_owner is not None:
                            _hrouted = (f"([&]() {{ auto _yeet_iter_pin = {_pin_owner}; "
                                        f"(void)_yeet_iter_pin; return {_hrouted}; }})()")
                        return _hrouted

    # formatWith: on a string instance — ["fmt" formatWith:[args]] — now routes
    # declaratively (core.manifest String value, spread_arg:0) through the
    # instance manifest hook below, like every other String value selector.

    # Names removed from the standard library get a source-located migration
    # diagnostic instead of an opaque C++ error — unless the program declares its
    # own class of that name (the name is free again). Looked up via a table
    # rather than `receiver.name == "..."` so gen_yeeti.py, which harvests those
    # comparisons as the recognized-type universe, doesn't resurrect them.
    if (isinstance(msg.receiver, TypeRefExpr)
            and msg.receiver.name in _REMOVED_STDLIB_NAMES
            and msg.receiver.name not in self.classes):
        try:
            from .codegen import CodeGenError
        except ImportError:
            from codegen import CodeGenError
        raise CodeGenError(_REMOVED_STDLIB_NAMES[msg.receiver.name],
                           getattr(msg, "line", None), getattr(msg, "col", None))

    # Console selectors (e.g. [Console stdout], [Console stderr],
    # [Console terminalWidth]) route via core.manifest.json (static hook above).
    # The static print*/read*/byte/interactive selectors were removed — callers use
    # the [Console stdout]/[Console stderr]/[Console stdin] stream handles instead —
    # so those (and any unknown selector) now reach here and raise.
    if isinstance(msg.receiver, TypeRefExpr) and msg.receiver.name == "Console":
        raise _unrouted(msg.receiver.name, "_".join(p.selector for p in msg.parts if p.selector), msg)

    # ---- Stdlib class-level methods ----

    # [File readAll:path] -> File::readAll(path)
    # [File open:path] -> File::open(path)
    # [File exists:path] -> File::exists(path)
    # File static methods — Bandolier: routed via os.manifest.json (the static
    # path fires before this block). Reaching here = manifest routing missed.
    if isinstance(msg.receiver, TypeRefExpr) and msg.receiver.name == "File":
        raise _unrouted(msg.receiver.name, "_".join(p.selector for p in msg.parts if p.selector), msg)

    # [OS environment:"HOME"] -> OS::environment("HOME")
    # [OS exit:0] -> OS::exit(0)
    # OS static methods — Bandolier: routed via os.manifest.json (the static
    # path fires before this block). Reaching here = manifest routing missed.
    if isinstance(msg.receiver, TypeRefExpr) and msg.receiver.name == "OS":
        raise _unrouted(msg.receiver.name, "_".join(p.selector for p in msg.parts if p.selector), msg)

    # ── Stream factory class methods ──────────────────────────────────────
    # ConsoleStream (core.manifest), FileStream and NetworkStream
    # (stream.manifest) — routed via the bandolier static path, which fires before
    # this block. Reaching here = manifest routing missed.
    if isinstance(msg.receiver, TypeRefExpr) and msg.receiver.name == "ConsoleStream":
        raise _unrouted(msg.receiver.name, "_".join(p.selector for p in msg.parts if p.selector), msg)

    if isinstance(msg.receiver, TypeRefExpr) and msg.receiver.name == "FileStream":
        raise _unrouted(msg.receiver.name, "_".join(p.selector for p in msg.parts if p.selector), msg)

    if isinstance(msg.receiver, TypeRefExpr) and msg.receiver.name == "NetworkStream":
        raise _unrouted(msg.receiver.name, "_".join(p.selector for p in msg.parts if p.selector), msg)

    # Path static methods — Bandolier: routed via os.manifest.json (the static
    # path fires before this block). Reaching here = manifest routing missed.
    if isinstance(msg.receiver, TypeRefExpr) and msg.receiver.name == "Path":
        raise _unrouted(msg.receiver.name, "_".join(p.selector for p in msg.parts if p.selector), msg)

    # [JSON parse:str] -> JSON::parse(str)
    # [JSON stringify:data] -> JSON::stringify(data)
    # [JSON stringify:data indent:n] -> JSON::stringify(data, n)
    if isinstance(msg.receiver, TypeRefExpr) and msg.receiver.name == "JSON":
        # ── Bandolier: JSON selectors routed via data.manifest.json.
        try:
            from .codegen import CodeGenError
        except ImportError:
            from codegen import CodeGenError
        raise _unrouted(msg.receiver.name, "_".join(p.selector for p in msg.parts if p.selector), msg)

    # [Args parse:array] is routed via os.manifest.json (static form).
    if isinstance(msg.receiver, TypeRefExpr) and msg.receiver.name == "Args":
        try:
            from .codegen import CodeGenError
        except ImportError:
            from codegen import CodeGenError
        raise _unrouted(msg.receiver.name, "_".join(p.selector for p in msg.parts if p.selector), msg)

    # [XML parse:str] -> XML::parse(str)
    # [XML stringify:data] -> XML::stringify(data)
    if isinstance(msg.receiver, TypeRefExpr) and msg.receiver.name == "XML":
        # ── Bandolier: XML selectors routed via data.manifest.json.
        try:
            from .codegen import CodeGenError
        except ImportError:
            from codegen import CodeGenError
        raise _unrouted(msg.receiver.name, "_".join(p.selector for p in msg.parts if p.selector), msg)

    # [Payload get:"key"]  -> ::Yeet::Core::Payload::get("key")
    # [Payload file:"path"] -> ::Yeet::Core::Payload::file("path")  (checked at compile time)
    # [Payload has:"key"]  -> ::Yeet::Core::Payload::has("key")
    if isinstance(msg.receiver, TypeRefExpr) and msg.receiver.name == "Payload":
        selector_parts = [p.selector for p in msg.parts if p.selector]
        if selector_parts == ["get"] and msg.parts[0].argument:
            key = _payload_key(self, msg.parts[0].argument)
            return f"::Yeet::Core::Payload::get({key})"
        if selector_parts == ["file"] and msg.parts[0].argument:
            arg = msg.parts[0].argument
            # Compile-time validation: a literal asset name must exist in the
            # embedded set (the project's assets/). A missing file would otherwise
            # embed nothing, return "" at runtime, and crash downstream — so stop
            # the build here with a clear, actionable message. Non-literal names
            # (computed at runtime) can't be checked and are passed through.
            if isinstance(arg, StringLiteral) and arg.value not in self.build_assets:
                try:
                    from .codegen import CodeGenError
                except ImportError:
                    from codegen import CodeGenError
                available = ', '.join(sorted(self.build_assets.keys())) or '(none)'
                raise CodeGenError(
                    f"Payload asset not found: '{arg.value}'. "
                    f"[Payload file:\"{arg.value}\"] references a file that isn't in the "
                    f"project's assets/ folder. Add assets/{arg.value}, or fix the name.\n"
                    f"  Embedded assets: {available}")
            key = _payload_key(self, arg)
            return f"::Yeet::Core::Payload::file({key})"
        if selector_parts == ["has"] and msg.parts[0].argument:
            key = _payload_key(self, msg.parts[0].argument)
            return f"::Yeet::Core::Payload::has({key})"
        if selector_parts == ["hasFile"] and msg.parts[0].argument:  # [payload:orig]
            key = _payload_key(self, msg.parts[0].argument)
            return f"::Yeet::Core::Payload::hasFile({key})"

    # [DB open:path] -> DB::open(path)
    if isinstance(msg.receiver, TypeRefExpr) and msg.receiver.name == "DB":
        # [DB open:] is routed via sqlite.manifest.json (static form). Reaching
        # here means manifest routing did not fire.
        try:
            from .codegen import CodeGenError
        except ImportError:
            from codegen import CodeGenError
        raise _unrouted(msg.receiver.name, "_".join(p.selector for p in msg.parts if p.selector), msg)

    # [HorizontalList init] / [VerticalList init]
    # ── Bandolier: routed via ui.manifest.json (HorizontalList/VerticalList).
    if isinstance(msg.receiver, TypeRefExpr) and msg.receiver.name in ("HorizontalList", "VerticalList"):
        raise CodeGenError(
            "Bandolier: routed HorizontalList/VerticalList selector reached the "
            "hardcoded path; manifest routing did not fire")

    # [Style init] / [Style dark] / [Style raised] / [Style flat] / [Style default] / [Style defaultStyle]
    # ── Bandolier: routed via theme.manifest.json (Style presets). Consolidates
    # the two former Style preset blocks; [Style init] lowers to aggregate-init
    # Style{} (the first block historically won), the rest to Style::<preset>().
    if isinstance(msg.receiver, TypeRefExpr) and msg.receiver.name == "Style":
        raise _unrouted(msg.receiver.name, "_".join(p.selector for p in msg.parts if p.selector), msg)

    # Style instance setters moved below recv_type assignment
    # [TabView init]
    # ── Bandolier: routed via ui.manifest.json (TabView).
    if isinstance(msg.receiver, TypeRefExpr) and msg.receiver.name == "TabView":
        raise _unrouted(msg.receiver.name, "_".join(p.selector for p in msg.parts if p.selector), msg)

    # [GridContainer init] / [GridContainer initWithColumns:] / [... gap:]
    # ── Bandolier: routed via ui.manifest.json (GridContainer static ctors).
    #    Instance sends ([g setColumns:] etc.) are handled by the container
    #    dispatch further down, not here.
    if isinstance(msg.receiver, TypeRefExpr) and msg.receiver.name == "GridContainer":
        raise _unrouted(msg.receiver.name, "_".join(p.selector for p in msg.parts if p.selector), msg)

    # [ScrollView init] / [ScrollView initWithContentHeight:]
    # ── Bandolier: routed via ui.manifest.json (ScrollView static ctors).
    if isinstance(msg.receiver, TypeRefExpr) and msg.receiver.name == "ScrollView":
        raise _unrouted(msg.receiver.name, "_".join(p.selector for p in msg.parts if p.selector), msg)

    # [ZStack init]
    # ── Bandolier: routed via ui.manifest.json (ZStack).
    if isinstance(msg.receiver, TypeRefExpr) and msg.receiver.name == "ZStack":
        raise _unrouted(msg.receiver.name, "_".join(p.selector for p in msg.parts if p.selector), msg)

    # (The second Style preset block was consolidated into the tripwire above
    #  during the Bandolier UI migration — Style presets now route via
    #  theme.manifest.json.)

    # [ThemeRegistry loadFromFile:"dark.json"]
    # [ThemeRegistry styleFor:"bigButton"]
    # [ThemeRegistry hasRole:"bigButton"]
    # [EventHandler initWithClosure:@(UIEvent)ev do:{...}] — explicit
    # construction of a first-class, shareable event handler.
    if isinstance(msg.receiver, TypeRefExpr) and msg.receiver.name == "EventHandler":
        selector_parts = [p.selector for p in msg.parts if p.selector]
        if selector_parts and selector_parts[0] == "initWithClosure":
            # Two-part form: ["initWithClosure", "do"] — the closure is split
            # across the @-bound argument and the do: block.
            if len(selector_parts) >= 2 and selector_parts[1] == "do":
                arg  = msg.parts[0].argument
                body = msg.parts[1].argument
                if type(body).__name__ == 'ClosureExpr' and type(arg).__name__ == 'ClosureExpr':
                    body.param_name = getattr(arg, 'param_name', None)
                    body.param_type = getattr(arg, 'param_type', None)
                    body.captures   = getattr(arg, 'captures', [])
                # the handler IS the closure's object (ui.manifest EventHandler
                # initWithClosure: — a callback_class slot); the folded form routes through
                # the static manifest consult above, this unfolded form renders the same way
                _m = ((self._bandolier.routing_entry("EventHandler", "initWithClosure") or {}).get("closure_args") or {}).get("0")
                if _m is None:
                    raise _unrouted("EventHandler", "initWithClosure", msg)
                _seal_handler_payload(body, "UIEvent", "[EventHandler initWithClosure:...]", getattr(msg, 'line', None))
                return self._bandolier.render_call("EventHandler", "initWithClosure", "EventHandler",
                                                   [self.gen_callback_object(body, _m, getattr(msg, 'line', None))])
            # Single fully-assembled ClosureExpr argument: routed by the static consult above.

    # ── Bandolier: routed via theme.manifest.json (ThemeRegistry).
    if isinstance(msg.receiver, TypeRefExpr) and msg.receiver.name == "ThemeRegistry":
        raise _unrouted(msg.receiver.name, "_".join(p.selector for p in msg.parts if p.selector), msg)

    # ComponentStyle instance methods
    # ── Bandolier: ComponentStyle getters/setters route via theme.manifest.json,
    #    consulted at the instance-dispatch point further down (see the
    #    self-maintaining tripwire after that consult). The early hardcoded
    #    table-driven block was removed during the UI migration.
    recv_type = self._infer_type(msg.receiver)

    # ── Built-in widget constructors ──────────────────────────────────────
    _widget_map = {
        "Label":       ("Label",       []),
        "Image":       ("Image",       []),
        "Spacer":      ("Spacer",      []),
        "Divider":     ("Divider",     []),
        "Button":      ("Button",      []),
        "ProgressBar": ("ProgressBar", []),
        "Slider":     ("Slider",      []),
        "Checkbox":    ("Checkbox",    []),
        "Toggle":      ("Toggle",     []),
        "SelectList":  ("SelectList", []),
        "TextInput":   ("TextInput",   []),
        "Dropdown":    ("Dropdown",    []),
        "RadioGroup":  ("RadioGroup",  []),
        "NumberInput": ("NumberInput", []),
        "MultiLineTextInput": ("MultiLineTextInput", []),
        "Badge":       ("Badge",       []),
        "Splitter":    ("Splitter",    []),
        "ContextMenu": ("ContextMenu", []),
        "MenuBar":     ("MenuBar",     []),
        "Menu":        ("Menu",        []),
        "ScrollView":  ("ScrollView",  []),
        "TabView":     ("TabView",     []),
        "StatusBar":   ("StatusBar",   []),
        "ZStack":      ("ZStack",      []),
    }
    # ── Bandolier: widget constructors route via ui.manifest.json (the static
    #    consult near the top of this function fires first). Covers the generic
    #    init / initWithRole forms and every per-widget special constructor.
    if isinstance(msg.receiver, TypeRefExpr) and msg.receiver.name in _widget_map:
        raise _unrouted(msg.receiver.name, "_".join(p.selector for p in msg.parts if p.selector), msg)

    # ── Built-in widget instance methods ──────────────────────────────────
    recv_type = self._infer_type(msg.receiver)
    selector_parts = [p.selector for p in msg.parts if p.selector]

    # ── Direct event handler bindings ─────────────────────────────────────
    # [widget onEvent:@(UIEvent)ev with:<...> do:{...}] or [widget onEvent:null]
    _EVENT_HANDLER_SELECTORS = {
        "Button":             {"onClick"},
        "TextInput":          {"onChange", "onFocus", "onBlur"},
        "MultiLineTextInput": {"onChange", "onFocus", "onBlur"},
        "NumberInput":        {"onChange", "onFocus", "onBlur"},
        "Slider":             {"onChange"},
        "Checkbox":           {"onToggle"},
        "Toggle":             {"onToggle"},
        "RadioGroup":         {"onSelect"},
        "Dropdown":           {"onSelect"},
        "SelectList":         {"onSelect", "onFocus", "onBlur"},
        "TabView":            {"onTabChange"},
        "Expander":           {"onToggle"},
        "ScrollView":         {"onScroll"},
    }
    if recv_type in _EVENT_HANDLER_SELECTORS:
        _sel0 = selector_parts[0] if selector_parts else None
        if _sel0 and _sel0 in _EVENT_HANDLER_SELECTORS[recv_type]:
            # the setter and the closure's owner are declared in ui.manifest
            # (`{recv}->setEventHandler(...)` / setOnFocus / setOnBlur / setOnScroll); the
            # non-closure forms below still need the setter's name for `:null` and for an
            # EventHandler value passed in — read it off the declared call template.
            _decl = (self._bandolier.routing_entry(recv_type, _sel0) or {}) if self._bandolier else {}
            _setter = _declared_setter_name(_decl.get("call")) or ("setOnFocus" if _sel0 == "onFocus" else ("setOnBlur" if _sel0 == "onBlur" else ("setOnScroll" if _sel0 == "onScroll" else "setEventHandler")))
            arg = msg.parts[0].argument
            arg_cls = type(arg).__name__
            # Explicit clear: [widget onEvent:null] -> setOnX(nullptr).
            if arg_cls == 'NullLiteral':
                return f"{recv}->{_setter}(nullptr)"
            # Bare unary form: [widget onEvent] with no argument. This used to be
            # treated identically to :null (setOnX(nullptr)), so a refactor that
            # dropped the trailing `do:{}` clause silently *unregistered* the
            # handler. Reject it — require :null to clear, `do:{}` to register.
            if arg is None and len(selector_parts) == 1:
                raise _bare_on_event_error(_sel0, getattr(msg, 'line', None))
            # Two-part form: ["onClick", "do"]
            if len(selector_parts) >= 2 and selector_parts[1] == "do":
                body = msg.parts[1].argument
                if type(body).__name__ == 'ClosureExpr' and arg_cls == 'ClosureExpr':
                    body.param_name = getattr(arg, 'param_name', None)
                    body.param_type = getattr(arg, 'param_type', None)
                    body.captures   = getattr(arg, 'captures', [])
                _seal_handler_payload(body, "UIEvent", f"[{recv_type} {_sel0}:...]", getattr(msg, 'line', None))
                # Event handlers are stored on the widget and fire long after the
                # wiring method returns: the closure is lowered as a stored handler
                # (by-value captures; with a bare `self`, an owner object holding a weak
                # back-reference to the widget) and rendered through the
                # widget's declared slot.
                return _render_declared_handler(self, recv_type, _sel0, recv, body, [], msg)
            # Single-part fully-assembled ClosureExpr
            if arg_cls == 'ClosureExpr':
                _seal_handler_payload(arg, "UIEvent", f"[{recv_type} {_sel0}:...]", getattr(msg, 'line', None))
                return _render_declared_handler(self, recv_type, _sel0, recv, arg, [], msg)
            # An existing EventHandler value — a handler variable, or the
            # result of [EventHandler initWithClosure:...]. Passed straight
            # through (already a shared_ptr<EventHandler>) once it is known not
            # to be a literal or a value of some other type (§2.5 hardening).
            _check_handler_argument(self, arg, _sel0, getattr(msg, 'line', None))
            handler_expr = self.gen_expr(arg)
            return f"{recv}->{_setter}({handler_expr})"
    # ──────────────────────────────────────────────────────────────────────

    # ── Imperative focus actions ──────────────────────────────────────────
    # [widget focus] / [widget blur] drive focus programmatically — the
    # sanctioned counterpart to the on<Event>: handlers (which only register or
    # clear a handler, never fire). The runtime method is setFocus() (not
    # focus()), so [widget focus] is mapped explicitly here; without this it fell
    # through to generic dispatch and emitted a call to a non-existent focus(), a
    # latent C++ error that the emit tier can't see. Scoped to the focusable
    # widgets that expose these no-arg actions in the runtime.
    _FOCUS_ACTION_WIDGETS = {"TextInput", "MultiLineTextInput", "NumberInput"}
    if recv_type in _FOCUS_ACTION_WIDGETS:
        if selector_parts == ["focus"]:
            return f"{recv}->setFocus()"
        if selector_parts == ["blur"]:
            return f"{recv}->blur()"

    # ── Bandolier: direct color setters (setBackgroundColor/etc.) route via
    #    the synthetic "UIStyleable" key, and the table-driven widget instance
    #    methods (Label/Button/Slider/Dropdown/StatusBar/…) route under their
    #    own receiver types — both consulted at the instance-dispatch point
    #    further down. The early hardcoded blocks were removed during the UI
    #    migration; see the self-maintaining tripwire after the consult.

    # [Window initWithTitle:"My App" width:800 height:600] -> Window::create(...)
    # ── Bandolier: routed via ui.manifest.json (Window).
    if isinstance(msg.receiver, TypeRefExpr) and msg.receiver.name == "Window":
        raise _unrouted(msg.receiver.name, "_".join(p.selector for p in msg.parts if p.selector), msg)

    # Container messages: addChild, setGap, setPadding, clearChildren, setColumns
    # ── Bandolier: routed via ui.manifest.json. The container *category* (incl.
    #    user subclasses, resolved by _is_container_type) canonicalizes to the
    #    synthetic "UIContainer" key at the instance consult below; GridContainer
    #    setColumns routes under GridContainer. The early hardcoded block was
    #    removed during the UI migration.
    recv_type = self._infer_type(msg.receiver)

    # [elem setVisible:/setEnabled:/setStyle:/setTooltip:] — any UIElement type
    # ── Bandolier: routed via ui.manifest.json under the synthetic "UIElement"
    #    category key (built-in widget set + every user class), canonicalized at
    #    the instance consult below. The early hardcoded block was removed during
    #    the UI migration.

    # Style instance setters — [style setBackgroundColor:"#..."] etc.
    # ── Bandolier: routed via theme.manifest.json (Style value-form setters),
    #    consulted at the instance-dispatch point further down. The early
    #    hardcoded _style_fields block was removed during the UI migration.

    # ── Bandolier: widget INSTANCE methods route via ui.manifest.json
    #    (consulted at the instance-dispatch point further down). Migrated
    #    blocks: TabView, ContextMenu, Menu, MenuBar, MenuItem, Splitter,
    #    MultiLineTextInput, NumberInput, RadioGroup, Badge, ZStack, ScrollView.
    #    (Dropdown's instance methods are served by the table-driven path below,
    #    so its former duplicate block was dropped here.) See the self-
    #    maintaining tripwire after the consult.

    # [ctx fillRect:x y:y width:w height:h color:c] -> ctx->fillRect(x, y, w, h, c)
    # [ctx drawRect:x y:y width:w height:h color:c] -> ctx->drawRect(x, y, w, h, c)
    # ── Bandolier: RenderContext drawing primitives route via ui.manifest.json
    #    (consulted at the instance-dispatch point further down). See the
    #    self-maintaining tripwire after the consult.

    # [win run]  ->  win->run()
    # Instance messages on Window variables
    if recv_type == "Window":
        selector_parts = [p.selector for p in msg.parts if p.selector]
        full_selector = selector_parts[0] if selector_parts else ""
        # (C.5 native tail) UI-thread-only guard retired — the lane rule governs
        # cross-lane Window access now; the four structural selectors marshal via
        # the Window funnel. See the retirement note above.
        if selector_parts == ["run"]:
            return f"{recv}->run()"
        if selector_parts == ["close"]:
            return f"{recv}->close()"
        # ── Headless test API ──────────────────────────────────────────
        if selector_parts == ["renderToPng"]:
            path = self.gen_expr_as_string(msg.parts[0].argument)
            return f"{recv}->renderToPng({path})"
        if selector_parts == ["renderToBitmap"]:
            return f"{recv}->renderToBitmap()"
        if selector_parts == ["pixelAt", "y"]:
            x = self.gen_expr(msg.parts[0].argument)
            y = self.gen_expr(msg.parts[1].argument)
            return f"{recv}->pixelAt({x}, {y})"
        if selector_parts == ["fireClick", "y"]:
            x = self.gen_expr(msg.parts[0].argument)
            y = self.gen_expr(msg.parts[1].argument)
            return f"{recv}->fireClick({x}, {y})"
        if selector_parts == ["fireKey"]:
            key = self.gen_expr_as_string(msg.parts[0].argument)
            return f"{recv}->fireKey({key})"
        if selector_parts == ["drainQueue"]:
            return f"{recv}->drainQueue()"
        # ── Overlays ────────────────────────────────────
        # [win attach:overlay] / [win detach:overlay] put a Yeet `class <Overlay>`
        # onto / off the window's overlay stack. The argument is a shared_ptr to a
        # subclass (ToastOverlay, ModalOverlay, …); it up-casts implicitly to the
        # shared_ptr<Overlay> the C++ members take. OverlayStack is the single
        # modality arbiter, so attach: is the one entry point (never a welded member).
        if selector_parts == ["attach"]:
            o = self.gen_expr(msg.parts[0].argument)
            return f"{recv}->attachOverlay({o})"
        if selector_parts == ["detach"]:
            o = self.gen_expr(msg.parts[0].argument)
            return f"{recv}->detachOverlay({o})"
        # The welded modal scrim (setModal:/clearModal/setScrim:) is gone
        #: present a modal panel with the generic native
        # ModalOverlay via [win attach:[ModalOverlay initWithPanel:panel]] and
        # dismiss it with [win detach:modal] — routed through the attach:/detach:
        # clauses above, the single overlay entry point.
        if selector_parts == ["reloadTheme"]:
            path = self.gen_expr(msg.parts[0].argument)
            return f"{recv}->reloadTheme({path})"
        if selector_parts == ["reloadThemeStr"]:
            s = self.gen_expr(msg.parts[0].argument)
            return f"{recv}->reloadThemeStr({s})"
        if selector_parts in (["onRightClick"], ["onRightClick", "do"]):
            arg = msg.parts[0].argument
            if selector_parts == ["onRightClick", "do"] and len(msg.parts) > 1:
                body = msg.parts[1].argument
                if type(arg).__name__ == "ClosureExpr" and type(body).__name__ == "ClosureExpr":
                    body.captures = getattr(arg, "captures", [])
                if type(body).__name__ == "ClosureExpr":
                    body.param_name = None
                    body.param_type = None
                return _render_declared_handler(self, "Window", "onRightClick", recv, body, [], msg)
            if type(arg).__name__ == "ClosureExpr":
                arg.param_name = None
                arg.param_type = None
            return _render_declared_handler(self, "Window", "onRightClick", recv, arg, [], msg)
        # [win onMenuSelect:{ e in ... }]  or  [win onMenuSelect:e do:{ ... }]
        # Window-level handler for menubar/context-menu item activation. The
        # closure receives a UIEvent whose stringValue is the chosen item's key
        # (same shape as Dropdown/SelectList selection). Wrapped in EventHandler
        # exactly like a widget on*:do: handler, so it lands on the same
        # payload-typed routing point the type wall will police.
        if selector_parts in (["onMenuSelect"], ["onMenuSelect", "do"]):
            arg = msg.parts[0].argument
            if selector_parts == ["onMenuSelect", "do"] and len(msg.parts) > 1:
                body = msg.parts[1].argument
                if type(arg).__name__ == "ClosureExpr" and type(body).__name__ == "ClosureExpr":
                    body.param_name = getattr(arg, "param_name", None)
                    body.param_type = getattr(arg, "param_type", None)
                    body.captures   = getattr(arg, "captures", [])
                _seal_handler_payload(body, "UIEvent", "[Window onMenuSelect:...]", getattr(msg, 'line', None))
                return _render_declared_handler(self, "Window", "onMenuSelect", recv, body, [], msg)
            _seal_handler_payload(arg, "UIEvent", "[Window onMenuSelect:...]", getattr(msg, 'line', None))
            return _render_declared_handler(self, "Window", "onMenuSelect", recv, arg, [], msg)
        if selector_parts == ["showContextMenu"]:
            # [win showContextMenu:menu] — uses last mouse position
            menu = self.gen_expr(msg.parts[0].argument)
            return f"{recv}->showContextMenu({menu})"
        # The file-dialog launch verbs are gone from Window: a
        # program builds a FileDialogOverlay — [FileDialogOverlay open:…/save:…/
        # directory:…], routed via the generic static-class closure path from
        # ui.module.json — and presents it with [win attach:dlg]. No Window ladder
        # clause any more.
        if selector_parts == ["setMenuBar"]:
            bar = self.gen_expr(msg.parts[0].argument)
            return f"{recv}->setMenuBar({bar})"
        # [win toast:…] retired: toast lives in ToastOverlay, an
        # attached Overlay. Use [ToastOverlay init] + [win attach:t] + [t show:…].



        if selector_parts == ["setBackground"]:
            color = self.gen_expr(msg.parts[0].argument)
            return f"{recv}->setBackground({color})"
        if selector_parts == ["setNaturalScroll"]:
            flag = self.gen_expr(msg.parts[0].argument)
            return f"{recv}->setNaturalScroll({flag})"
        if selector_parts == ["setCloseOnEscape"]:
            flag = self.gen_expr(msg.parts[0].argument)
            return f"{recv}->setCloseOnEscape({flag})"
        if selector_parts == ["setMinSize", "height"] or selector_parts == ["setMinSize"]:
            mw = self.gen_expr(msg.parts[0].argument)
            mh = self.gen_expr(msg.parts[1].argument)
            return f"{recv}->setMinSize({mw}, {mh})"
        if selector_parts == ["setFixedSize", "height"] or selector_parts == ["setFixedSize"]:
            fw = self.gen_expr(msg.parts[0].argument)
            fh = self.gen_expr(msg.parts[1].argument)
            return f"{recv}->setFixedSize({fw}, {fh})"
        # (B.6 / L3.8) scrollTo / setContentHeight / setPassthrough were stale
        # Window handlers — they emitted win->scrollTo(...) etc., methods Window
        # does not have (they belong to ScrollView), so a `[win scrollTo:…]` would
        # emit invalid C++ instead of a clean "Window has no method" diagnostic.
        # Removed: such a send now falls through to the unrouted-selector error.
        if selector_parts == ["setStyle"]:
            s = self.gen_expr(msg.parts[0].argument)
            return f"{recv}->setStyle({s})"
        if selector_parts == ["addChild", "atX", "y", "width", "height"]:
            elem  = self.gen_expr(msg.parts[0].argument)
            x     = self.gen_expr(msg.parts[1].argument)
            y     = self.gen_expr(msg.parts[2].argument)
            w     = self.gen_expr(msg.parts[3].argument)
            h     = self.gen_expr(msg.parts[4].argument)
            return f"{recv}->addChild(::std::static_pointer_cast<::Yeet::Graphics::UI::UIElement>({elem}), {x}, {y}, {w}, {h})"
        if selector_parts == ["addChild", "flexX", "flexY", "flexW", "flexH"]:
            elem  = self.gen_expr(msg.parts[0].argument)
            fx    = self.gen_expr(msg.parts[1].argument)
            fy    = self.gen_expr(msg.parts[2].argument)
            fw    = self.gen_expr(msg.parts[3].argument)
            fh    = self.gen_expr(msg.parts[4].argument)
            return f"{recv}->addChildFlex(::std::static_pointer_cast<::Yeet::Graphics::UI::UIElement>({elem}), {fx}, {fy}, {fw}, {fh})"
        # ── Window timer protocol methods ─────────────────────────────────
        if selector_parts == ["registerTimer", "withInterval"]:
            handler  = self.gen_expr(msg.parts[0].argument)
            interval = self.gen_expr(msg.parts[1].argument)
            return f"{recv}->registerTimer_withInterval({handler}, {interval})"
        if selector_parts == ["startTimer"]:
            handler = self.gen_expr(msg.parts[0].argument)
            return f"{recv}->startTimer({handler})"
        if selector_parts == ["stopTimer"]:
            handler = self.gen_expr(msg.parts[0].argument)
            return f"{recv}->stopTimer({handler})"
        if selector_parts == ["cancelTimer"]:
            handler = self.gen_expr(msg.parts[0].argument)
            return f"{recv}->cancelTimer({handler})"
        if selector_parts == ["onKey", "do"] or selector_parts == ["onKey"]:
            closure  = msg.parts[0].argument if selector_parts == ["onKey"] else msg.parts[1].argument
            # Bare unary form: [window onKey] with no argument. It carries no handler
            # to register (and used to crash in gen_closure on a missing capture
            # list); reject it the same way the widget on<Event>: selectors do.
            if closure is None:
                raise _bare_on_event_error("onKey", getattr(msg, 'line', None))
            if selector_parts == ["onKey"]:
                _cls = type(closure).__name__
                # Explicit clear: [win onKey:null] -> clearKeyHandlers(), the
                # uniform `:null` rule the widget selectors follow (§2.6; the
                # runtime had no clear before, and `:null` crashed gen_closure).
                if _cls == 'NullLiteral':
                    return f"{recv}->clearKeyHandlers()"
                if _cls != 'ClosureExpr':
                    # A literal or a non-handler value is a clean Yeet error;
                    # an EventHandler value (or one of unknown type) is adapted
                    # to the raw key-handler callable, so a shared handler can
                    # serve a window's keys as it serves a widget's events.
                    _check_handler_argument(self, closure, "onKey", getattr(msg, 'line', None))
                    _h = self.gen_expr(closure)
                    return (f"{recv}->addKeyHandlerRaw([__h = {_h}](::Yeet::Graphics::UI::UIEvent __ev) mutable "
                            f"{{ if (__h) __h->fire(__ev); }})")
            # addKeyHandlerRaw delivers a UIEvent. A String-typed handler wants the
            # key name, so adapt by forwarding UIEvent.stringValue; UIEvent handlers
            # pass through unchanged. The closure itself is lowered as a stored handler
            # whose `self` is the Window.
            _ptype = getattr(getattr(closure, "param_type", None), "name", None)
            _adapt = ((lambda cb: f"[__kh = {cb}](::Yeet::Graphics::UI::UIEvent __ev) mutable {{ __kh(__ev.stringValue); }}")
                      if _ptype == "String" else None)
            return _render_declared_handler(self, "Window", "onKey", recv, closure, [], msg, adapt=_adapt)
        if selector_parts == ["fillRect", "y", "width", "height", "color"]:
            x     = self.gen_expr(msg.parts[0].argument)
            y     = self.gen_expr(msg.parts[1].argument)
            w     = self.gen_expr(msg.parts[2].argument)
            h     = self.gen_expr(msg.parts[3].argument)
            color = self.gen_expr(msg.parts[4].argument)
            return f"{recv}->fillRect({x}, {y}, {w}, {h}, {color})"
        if selector_parts == ["fillRect", "y", "width", "height", "color", "onClick"]:
            x     = self.gen_expr(msg.parts[0].argument)
            y     = self.gen_expr(msg.parts[1].argument)
            w     = self.gen_expr(msg.parts[2].argument)
            h     = self.gen_expr(msg.parts[3].argument)
            color = self.gen_expr(msg.parts[4].argument)
            closure = msg.parts[5].argument
            _n3_no_payload(self, {"no_payload": True}, closure, msg)
            return _render_declared_handler(self, "Window", "fillRect_y_width_height_color_onClick", recv, closure,
                                            [x, y, w, h, color], msg, closure_index=5)

    # ── BackgroundTimer static class methods ──────────────────────────────
    # [BackgroundTimer register:h withInterval:1000]
    # [BackgroundTimer start:h]
    # [BackgroundTimer stop:h]
    # [BackgroundTimer cancel:h]
    if isinstance(msg.receiver, TypeRefExpr) and msg.receiver.name == "BackgroundTimer":
        # ── Bandolier: BackgroundTimer routed via timer.manifest.json (rest bypassed).
        try:
            from .codegen import CodeGenError
        except ImportError:
            from codegen import CodeGenError
        raise _unrouted(msg.receiver.name, "_".join(p.selector for p in msg.parts if p.selector), msg)

    # [Hash sha256:"input"] -> Hash::sha256(input)
    # [Hash md5:"input"] -> Hash::md5(input)
    # [Hash hmacSha256:"msg" key:"secret"] -> Hash::hmacSha256(msg, key)
    if isinstance(msg.receiver, TypeRefExpr) and msg.receiver.name == "Hash":
        # ── Bandolier: Hash selectors routed via crypto.manifest.json.
        try:
            from .codegen import CodeGenError
        except ImportError:
            from codegen import CodeGenError
        raise _unrouted(msg.receiver.name, "_".join(p.selector for p in msg.parts if p.selector), msg)

    # [Base64 encode:"input"] -> Base64::encode(input)
    # [Base64 decode:"input"] -> Base64::decode(input)
    if isinstance(msg.receiver, TypeRefExpr) and msg.receiver.name == "Base64":
        # ── Bandolier: Base64 selectors routed via crypto.manifest.json.
        try:
            from .codegen import CodeGenError
        except ImportError:
            from codegen import CodeGenError
        raise _unrouted(msg.receiver.name, "_".join(p.selector for p in msg.parts if p.selector), msg)

    # ---- ControlBus static class messages ----
    # [ControlBus publish:"topic" payload:"string"]
    # [ControlBus subscribe:@(ControlBusPacket)msg do:{ ... }]             -- async, no captures
    # [ControlBus subscribe:@(ControlBusPacket)msg with:<x,y> do:{ ... }]  -- async, with captures
    # [ControlBus subscribe:"topic" handler:self]                            -- legacy protocol
    # [ControlBus shutdown]
    # [ControlBus subscriberCount:"topic"]  -> Int
    # [ControlBus logCount]                 -> Int
    # [ControlBus recentLog:n]              -> Array of strings
    if isinstance(msg.receiver, TypeRefExpr) and msg.receiver.name == "ControlBus":
        selector_parts = [p.selector for p in msg.parts if p.selector]
        # publish:payload:, subscribe:handler: (object handler), subscribe:closureHandler:
        # (closure handler), shutdown, subscriberCount:, logCount, recentLog: are all
        # routed via controlbus.manifest.json — the static-class hook fires before here.
        # Closure-based subscribe — parser assembles @closure into parts[0].argument;
        # selector_parts == ["subscribe"] or ["subscribeAsync"] after with:/do: merge.
        # Both route via controlbus.manifest.json using closure_args (param_type
        # ControlBusPacket), but to DIFFERENT lanes:
        #   subscribe:  (bare/with:/do: closure form) -> ControlBus::subscribeMain("*", ...)   [SYNC]
        #   subscribeAsync:                           -> ControlBus::subscribeBackground("*", ...) [BACKGROUND]
        # Only subscribeAsync: reaches the background pool + serial queue; the plain
        # closure form is synchronous. The static-class hook fires first.
        # unsubscribe:handler: routes via controlbus.manifest.json; a `self` handler is a
        # shared owner by the general argument rule.
        # The static-class hook fires first.


    # ---- HTTP static class messages ----
    # All HTTP selectors are routed via http.manifest.json (static-class form):
    # get/post/put/delete/patch request methods, and stream:body:headers:handler:
    # (a `self` handler there is a shared owner by the general argument rule). Reaching this
    # hardcoded path means manifest routing did not fire.
    if isinstance(msg.receiver, TypeRefExpr) and msg.receiver.name == "HTTP":
        try:
            from .codegen import CodeGenError
        except ImportError:
            from codegen import CodeGenError
        raise _unrouted(msg.receiver.name, "_".join(p.selector for p in msg.parts if p.selector), msg)

    # ---- HTTPResponse instance messages ----
    # `[resp header:name]` is routed by http.manifest.json (param_types ["String"], so the
    # argument crosses as a YeetStrArg view). A hardcoded `resp.header(name)` used to sit here
    # and pre-empt the route; with Value's conversion to const std::string& explicit it handed
    # the native a bare Value. Removed.

    # [DataTree init] -> DataTree::init()
    if isinstance(msg.receiver, TypeRefExpr) and msg.receiver.name == "DataTree":
        # ── Bandolier: DataTree static routed via data.manifest.json.
        try:
            from .codegen import CodeGenError
        except ImportError:
            from codegen import CodeGenError
        raise _unrouted(msg.receiver.name, "_".join(p.selector for p in msg.parts if p.selector), msg)

    # [Date now] -> Date::now()
    # [Date year:y month:m day:d] -> Date::year_month_day(y, m, d)
    # [Date year:y month:m day:d hour:h minute:mi second:s] -> Date::year_month_day_hour_minute_second(...)
    # [Date parse:str format:fmt] -> Date::parse_format(str, fmt)
    if isinstance(msg.receiver, TypeRefExpr) and msg.receiver.name == "Date":
        # ── Bandolier: Date static constructors routed via time.manifest.json.
        try:
            from .codegen import CodeGenError
        except ImportError:
            from codegen import CodeGenError
        raise _unrouted(msg.receiver.name, "_".join(p.selector for p in msg.parts if p.selector), msg)

    # [Duration seconds:n] -> Duration::seconds(n)
    # [Duration minutes:n] -> Duration::minutes(n)
    # [Duration hours:n] -> Duration::hours(n)
    # [Duration days:n] -> Duration::days(n)
    # [Duration hours:h minutes:m] -> Duration::hours_minutes(h, m)
    if isinstance(msg.receiver, TypeRefExpr) and msg.receiver.name == "Duration":
        # ── Bandolier: Duration static constructors routed via time.manifest.json.
        try:
            from .codegen import CodeGenError
        except ImportError:
            from codegen import CodeGenError
        raise _unrouted(msg.receiver.name, "_".join(p.selector for p in msg.parts if p.selector), msg)

    # [StringBuilder init] -> StringBuilder()
    if isinstance(msg.receiver, TypeRefExpr) and msg.receiver.name == "StringBuilder":
        # ── Bandolier: StringBuilder constructor routed via core.manifest.json.
        try:
            from .codegen import CodeGenError
        except ImportError:
            from codegen import CodeGenError
        raise _unrouted(msg.receiver.name, "_".join(p.selector for p in msg.parts if p.selector), msg)

    # [MutableString init]              -> MutableString::init()
    # [MutableString initWithString:s]  -> MutableString::initWithString(s)
    if isinstance(msg.receiver, TypeRefExpr) and msg.receiver.name == "MutableString":
        # ── Bandolier: MutableString constructor routed via core.manifest.json.
        try:
            from .codegen import CodeGenError
        except ImportError:
            from codegen import CodeGenError
        raise _unrouted(msg.receiver.name, "_".join(p.selector for p in msg.parts if p.selector), msg)

    # [Bytes withLength:n]  -> Bytes(n)
    # [Bytes empty]         -> Bytes()
    # [Bytes fromString:s]  -> Bytes(s)
    if isinstance(msg.receiver, TypeRefExpr) and msg.receiver.name == "Bytes":
        # [Bytes withLength:], [Bytes empty], [Bytes fromString:] are routed via
        # bytes.manifest.json (static form). Reaching here means routing missed.
        try:
            from .codegen import CodeGenError
        except ImportError:
            from codegen import CodeGenError
        raise _unrouted(msg.receiver.name, "_".join(p.selector for p in msg.parts if p.selector), msg)

    # [Socket connect:host port:port]             -> Socket::connect(host, port)
    # [Socket connect:host port:port timeoutMs:n] -> Socket::connect(host, port, n)
    if isinstance(msg.receiver, TypeRefExpr) and msg.receiver.name == "Socket":
        # ── Bandolier: Socket static constructors routed via sockets.manifest.json.
        try:
            from .codegen import CodeGenError
        except ImportError:
            from codegen import CodeGenError
        raise _unrouted(msg.receiver.name, "_".join(p.selector for p in msg.parts if p.selector), msg)

    # [MySQL connect:host port:port database:db user:u password:pw]
    if isinstance(msg.receiver, TypeRefExpr) and msg.receiver.name == "MySQL":
        # ── Bandolier: MySQL connect routed via mysql.manifest.json (rest bypassed).
        try:
            from .codegen import CodeGenError
        except ImportError:
            from codegen import CodeGenError
        raise _unrouted(msg.receiver.name, "_".join(p.selector for p in msg.parts if p.selector), msg)

    # Map / Set / Array constructors (initWithKeys:withValues:, initWithType:,
    # initWithArray:, initWithType:count:value:) are routed via core.manifest.json
    # static-form entries, using the `type_args` mechanism to map TypeRef args
    # (Int -> int64_t, ...) into the template.
    #
    # row 2: `[Map init]` / `[Array init]` / `[Set init]` build an
    # empty collection (every language allows an empty collection; it used to leak
    # g++ "'Map' has not been declared"). Array uses YeetEmptyArray so it converts to
    # whatever element type the receiving slot names, exactly as `@[]` does — and a
    # bare `Array a = [Array init]` local is widened to vector<Value> in gen_var_decl,
    # the same as `Array a = @[]` (audit #3), so nothing narrows to int.
    if (isinstance(msg.receiver, TypeRefExpr)
            and msg.receiver.name in ("Map", "Array", "Set")
            and msg.receiver.name not in self.classes
            and "_".join(p.selector for p in msg.parts if p.selector) == "init"):
        _nm = msg.receiver.name
        if _nm == "Array":
            return "::Yeet::Core::YeetEmptyArray()"
        if _nm == "Map":
            return "::Yeet::Core::YeetMap<::std::string, ::Yeet::Core::Value>()"
        return "::Yeet::Core::YeetSet<::Yeet::Core::Value>()"



    # ---- Stdlib instance methods (type-inferred) ----
    recv_type = self._infer_type(msg.receiver)
    selector_parts = [p.selector for p in msg.parts if p.selector]
    full_selector = '_'.join(selector_parts) if selector_parts else ''

    # ── (Step C, S4) Cross-lane send to a serialized object. Inside a cross-lane
    # body (a background subscribeAsync closure; _thread_context == 'background')
    # a send to a serialized receiver must be VOID — it is queued to the object's
    # home lane by the generated trampoline (C.2). A non-void send would make the
    # caller wait on a queue (a deadlock shape), so it is rejected here; the answer
    # path is pub/sub. A void send falls through to normal dispatch (the trampoline).
    _tc_send = getattr(self, '_thread_context', 'ui')
    # the second kind of root: inside a cross-lane body, an object
    # handed as an ARGUMENT to a send on a captured object crosses too (the body gives it to the
    # other lane). Recorded for the crossing set; the machinery follows in.
    if _tc_send == 'background' and isinstance(msg.receiver, IdentifierExpr):
        _caps = set(getattr(self, '_closure_captures', None) or ()) | set(getattr(self, '_callback_fields', None) or ())
        if msg.receiver.name in _caps:
            for _p in msg.parts:
                if _p.argument is None:
                    continue
                _at = (self._infer_type(_p.argument) or '').rstrip('?')
                if _at in self.classes:
                    self._crossing.add_root(_at, f"an instance of it is passed to [{msg.receiver.name} "
                                                 f"{full_selector.replace('_', ':')}:] inside a cross-lane body "
                                                 f"at line {getattr(msg, 'line', '?')}")
    # inside a cross-lane body every send to a
    # home-laned receiver — a user `serialized` class, MutableString, a UI widget, a `data` native —
    # is a synchronous call on the receiver's lane, void or not: a user class through its generated
    # trampoline (a plain call here), a native through rt::yeet_run_on at the call site (emitted at
    # the manifest route below), which runs inline when same-lane or unhomed and otherwise posts
    # and waits. Nothing is rejected and nothing is asserted; the site is recorded for
    # `--explain-lanes` (the cross-lane call-site report), because the cost is a round trip.
    _data_hop = None                          # (display selector) → wrap the routed call in rt::yeet_run_on
    _sret_hop = None                          # the routed call's return type, for `return` in the body
    if _tc_send in ('background', 'loop') and (self._is_serialized_type(recv_type) or self._is_data_native(recv_type)) \
            and not isinstance(msg.receiver, (SelfExpr, TypeRefExpr)):
        _disp = full_selector.replace('_', ':') + (':' if any(p.argument for p in msg.parts) else '')
        _user_ser = self._is_homed_class(recv_type)   # (D17) a homed user class hops in its trampoline, not at the site
        self._note_hop_site(recv_type, _disp, getattr(msg, 'line', None),
                            self._hop_ctx(_tc_send, msg.receiver, recv_type),
                            "trampoline" if _user_ser else "call site")
        if not _user_ser:
            _data_hop = _disp
            _sm = self._lookup_method_decl(recv_type, full_selector)
            _sret_hop = _sm.return_type.name if (_sm and getattr(_sm, 'return_type', None)) else None
            if _sret_hop is None:
                _reg2 = getattr(self, '_bandolier', None)
                if _reg2 is not None:
                    _sret_hop = _reg2.return_type(recv_type, full_selector)

    # ── Bandolier: manifest-driven routing. Checked before every hardcoded
    # branch so the manifest wins for any routed (receiver_type, selector). Hit
    # returns immediately; miss falls through to the hardcoded ladder below.
    _reg = getattr(self, "_bandolier", None)
    # Category canonicalization: when the concrete receiver type doesn't route a
    # selector, fall back to a synthetic category key —
    #   • container receivers (incl. user subclasses)  -> "UIContainer"
    #   • UIElement-ish receivers (built-in widget set + user classes) -> "UIElement"
    # Concrete type always wins; the category key is consulted per-selector only,
    # so unrelated sends on these receivers are untouched (byte-identical).
    _route_key = recv_type
    if _reg is not None and recv_type \
            and _reg.routing_entry(recv_type, full_selector) is None:
        if self._is_container_type(recv_type) \
                and _reg.routing_entry("UIContainer", full_selector) is not None:
            _route_key = "UIContainer"
        elif (recv_type in self.classes or recv_type in _UI_ELEMENT_WIDGET_NAMES) \
                and _reg.routing_entry("UIElement", full_selector) is not None:
            _route_key = "UIElement"
        elif recv_type in _UI_WIDGET_TYPES \
                and _reg.routing_entry("UIStyleable", full_selector) is not None:
            _route_key = "UIStyleable"
        elif recv_type in self.classes and self._lookup_method_decl(recv_type, full_selector) is None:
            # A user class whose chain ends in a routed NATIVE base (`class Summer : Invocation`
            # sending `[self setLabel:l]`): the selector is the native's, so its route — and
            # its `as_string` / `param_types` boundary — applies. Before, the send fell
            # through to a plain `this->setLabel(l)` and relied on Value's implicit
            # conversion to const std::string&, which is explicit now.
            _cur, _seen_nb = self.classes[recv_type].superclass, set()
            while _cur and _cur in self.classes and _cur not in _seen_nb:
                _seen_nb.add(_cur)
                _cur = self.classes[_cur].superclass
            if _cur and _cur not in self.classes and _reg.routing_entry(_cur, full_selector) is not None:
                _route_key = _cur
    if _reg and _reg.has_routing(_route_key):
        _entry = _reg.routing_entry(_route_key, full_selector)
        # a `/// @blocking` member called from lane code is recorded; the
        # error fires at the end of generate() if the program also has cross-lane bodies.
        if _entry is not None and _entry.get("blocking"):
            self._note_blocking_site(recv_type, full_selector.replace('_', ':') + (':' if any(p.argument for p in msg.parts) else ''),
                                     getattr(msg, 'line', None))
        _coerce = set((_entry or {}).get("as_string", []))
        _dbl = set((_entry or {}).get("as_double", []))
        _cmeta = (_entry or {}).get("closure_args") or {}
        _spread = (_entry or {}).get("spread_arg")
        _args, _ai, _ok = [], 0, True
        _bound = None   # set when a closure slot's owner is this send's receiver
        for _p in msg.parts:
            if _p.argument:
                _m = _cmeta.get(str(_ai))
                if _m is not None:
                    # Closure slot (e.g. [sock onReadable:@(Bytes)d do:{...}]):
                    # lower the do-block to a C++ lambda. "async": true gives
                    # value-capture + the background thread-context guard. If the
                    # slot isn't actually a closure, this route doesn't apply.
                    if type(_p.argument).__name__ != "ClosureExpr":
                        if (isinstance(_p.argument, IdentifierExpr)
                                and _p.argument.name in getattr(self, '_do_params', ())):
                            raise CodeGenError(
                                f"'{_p.argument.name}' is a Do block handed to a handler "
                                f"slot. A Do block is ephemeral — its captures are bound to "
                                f"this frame — so it can't be stored to run later. Pass an "
                                f"inline block ({{ ... }}) to the handler, or invoke it here "
                                f"with [{_p.argument.name} invoke].",
                                line=getattr(msg, 'line', None))
                        _ok = False
                        break
                    _n3_no_payload(self, _m, _p.argument, msg)
                    if getattr(_p.argument, "param_name", None) and _m.get("param_type"):
                        self._var_types[_p.argument.param_name] = _m["param_type"]
                    # param2_default: for a folded two-param closure (e.g. DataTree
                    # traverse:@(DataTree)node ancestors:(Array)ancestors do:{...}),
                    # the parser sets param2 from the `ancestors:` part. If that part
                    # is omitted, bind a default second param so the templated C++
                    # callable — which invokes fn(node, ancestors) — still type-checks.
                    _p2d = _m.get("param2_default")
                    if _p2d and getattr(_p.argument, "param2_name", None) is None:
                        try:
                            from .ast_nodes import TypeAnnotation
                        except ImportError:
                            from ast_nodes import TypeAnnotation
                        _p.argument.param2_name = _p2d["name"]
                        _p.argument.param2_type = TypeAnnotation(name=_p2d["type"], nullable=False)
                    _check_bool_predicate_closure(self, _p.argument, recv_type, msg)
                    if _m.get("callback_class"):
                        _args.append(self.gen_callback_object(_p.argument, _m,
                                                              getattr(msg, 'line', None)))
                    elif _owner_bound_slot(self, _p.argument, _m):
                        # `self` in the body is the receiver (the cell, the
                        # tree) — bound once; the call is wrapped below
                        _bound = _owner_bind_begin(self, _m["owner"],
                                                   self._receiver_array_elem(msg.receiver) if recv_type == "Array" else None,
                                                   slot=_m)
                        _args.append(self.gen_closure(_p.argument, slot=_m, bound=_bound))
                    else:
                        _args.append(self.gen_closure(_p.argument,
                                                      async_capture=bool(_m.get("lane")),  # lane-marked ⇒ deferred ⇒ copy
                                                      lane=_m.get("lane"), slot=_m))
                elif _ai in _coerce:
                    _args.append(self.gen_expr_as_string(_p.argument))
                elif _ai in _dbl:
                    # double-coerced slot (e.g. RenderContext drawText size:):
                    # int literals become float literals (16 -> 16.0), Int-typed
                    # expressions get a (double) cast.
                    _args.append(self.gen_expr_as_double(_p.argument))
                elif _ai == _spread:
                    # spread slot (e.g. String formatWith:): an array literal's
                    # elements join into one positional substitution.
                    _args.append(_spread_slot_value(self, _p.argument))
                else:
                    _args.append(_boundary_arg(self, _entry, _ai, _p.argument, selector=self._send_selector_label(msg)))
                _ai += 1
        if _ok:
            _xtra = _compute_array_route_subs(self, msg) if recv_type == "Array" else None
            # a non-`service` member of a native `handle` is reached
            # through the home check: `yeet_home_check(sock, "readLine", "Socket")->readLine()`.
            # A no-op string for every other receiver (see _home_checked_recv).
            _hdisp = full_selector.replace('_', ':') + (':' if any(p.argument for p in msg.parts) else '')
            _hrecv = self._home_checked_recv(recv, recv_type, sel_key=full_selector,
                                             receiver_expr=msg.receiver, display=_hdisp)
            if _bound is not None:
                _routed = _reg.render_call(_route_key, full_selector, _bound["name"], _args, extra=_xtra)
                if _routed is not None:
                    return _owner_bound_send(
                        self, _bound, _hrecv, _routed, recv_node=msg.receiver,
                        wrap=lambda r: self._home_checked_recv(r, recv_type, sel_key=full_selector,
                                                               receiver_expr=msg.receiver, display=_hdisp))
            elif _data_hop is not None:
                # the synchronous cross-lane call at the call site:
                #   yeet_run_on(tree, "setInt:to:", "DataTree", [=](const auto& __yeet_r) { __yeet_r->setInt(k, v); })
                #   Int n = yeet_run_on(tree, "count", "DataTree", [=](const auto& __yeet_r) { return __yeet_r->count(); })
                # — inline when same-lane or unhomed, else posted to the home lane and waited for.
                # The arguments are evaluated on the caller (a non-trivial one is bound to a local
                # first — _lane_hop_args); an unhomed `data` argument is adopted by the receiving
                # lane inside the body (D19).
                _pre, _hop_args = self._lane_hop_args(msg, _args)
                _routed = _reg.render_call(_route_key, full_selector, "__yeet_r", _hop_args, extra=_xtra)
                if _routed is not None:
                    _adopt = self._adopt_data_args(msg, _hop_args)
                    _is_void = (_sret_hop is None or _sret_hop == 'void')
                    _body = f"{_adopt}{_routed};" if _is_void else f"{_adopt}return {_routed};"
                    _call = (f'::Yeet::Core::rt::yeet_run_on({recv}, "{_data_hop}", "{recv_type}", '
                             f'[=](const auto& __yeet_r) {{ {_body} }})')
                    return f'([&]() {{ {_pre}return {_call}; }})()' if _pre else _call
            else:
                _routed = _reg.render_call(_route_key, full_selector, _hrecv, _args, extra=_xtra)
                if _routed is not None:
                    # a routed value/native send lowers to a plain C++
                    # call (`yeet_int_clamp_max(recv, a, b)`, `yeet_string_substring_length(…)`,
                    # `yeet_array_set_at(recv, i, v)`), whose operands g++ evaluates
                    # right-to-left — the opposite of user sends, which already go through
                    # the ordering wrapper. Route this native call through the SAME wrapper
                    # so its receiver and arguments evaluate left-to-right in source order
                    # whenever the order is observable (≥2 side-effecting operands). When
                    # nothing is observable _maybe_wrap_send returns None and the plain call
                    # is emitted unchanged.
                    _arg_nodes = [p.argument for p in msg.parts if p.argument]
                    if len(_arg_nodes) == len(_args):
                        _w = _maybe_wrap_send(
                            self, msg.receiver, _hrecv, _arg_nodes, _args,
                            lambda r, a: _reg.render_call(_route_key, full_selector, r, a, extra=_xtra))
                        if _w is not None:
                            return _w
                    return _routed

    # ── Bandolier tripwire: ComponentStyle / Style instance selectors.
    # Fires ONLY if the manifest declares a route for this exact selector yet the
    # consult above did not return it — i.e. routing is provably broken. Selectors
    # the manifest does NOT claim still fall through to generic dispatch below,
    # exactly as before the migration (so unrelated sends are unaffected).
    if recv_type in ("ComponentStyle", "Style") and _reg is not None \
            and _reg.routing_entry(recv_type, full_selector) is not None:
        raise _unrouted(recv_type, full_selector, msg)

    # ── Bandolier tripwire: widget INSTANCE selectors (TabView/Splitter/Menu/…).
    # Same self-maintaining guard: fires only if the manifest claims this exact
    # (recv_type, selector) but the consult above didn't route it. Selectors the
    # manifest doesn't claim (e.g. table-driven Dropdown methods, or ZStack
    # setStyle which the UIElement category owns) fall through untouched.
    if recv_type in _WIDGET_INSTANCE_ROUTED_TYPES and _reg is not None \
            and _reg.routing_entry(recv_type, full_selector) is not None:
        raise CodeGenError(
            f"Bandolier: routed {recv_type} instance selector reached the "
            "hardcoded path; manifest routing did not fire")

    # UIEvent field access — [ev floatValue], [ev stringValue], etc. → ev.field (not ev.field())
    if recv_type == "UIEvent":
        _uievent_fields = {
            "type": "type", "stringValue": "stringValue", "floatValue": "floatValue",
            "boolValue": "boolValue", "intValue": "intValue",
            "x": "x", "y": "y", "wx": "wx", "wy": "wy",
        }
        if full_selector in _uievent_fields:
            return f"{recv}.{_uievent_fields[full_selector]}"

    # Int instance methods: all route via core.manifest.json (toString/toFloat/
    # mod/clamp/between, and toHex — whose arity overload `[x toHex]` vs
    # `[x toHex:pad]` is handled by the {args} substitution + a defaulted C++
    # param). No hardcoded Int dispatch remains.

    # Array instance methods: all Array selectors (value-form, HOFs, at/get) route
    # via core.manifest.json before reaching here, so there is no hardcoded Array
    # dispatch left. Anything not in the manifest falls through to the generic
    # paths below (e.g. user extensions on Array).

    # Args instance methods
    if recv_type == "Args":
        raise _unrouted(recv_type, full_selector, msg)

    # ConsoleStream instance methods: all route via core.manifest.json (writeText:,
    # writeLine:, writeBytes:, writeLines:, writeAll:, flush, …).
    #`[out write:"hi"]` is not one of them, but it fell through to
    # generic pointer dispatch, found the C++ `Stream::write(YeetBytes&)` and failed
    # in g++ ("cannot convert 'char [4]' to 'YeetBytes&'") after `yeet check` had
    # passed. ConsoleStream is not an extendable type, so an unrouted selector is an
    # error here, as for the types below.
    if recv_type == "ConsoleStream":
        raise _unrouted(recv_type, full_selector, msg)

    # DataTree instance methods: all route via data.manifest.json, including
    # traverse (its folded two-param closure is handled by closure_args'
    # param2_default). DataTree is not extendable, so reaching here is a routing
    # regression.
    if recv_type == "DataTree":
        raise _unrouted(recv_type, full_selector, msg)

    # Date instance methods
    if recv_type == "Date":
        raise _unrouted(recv_type, full_selector, msg)

    # Duration instance methods
    if recv_type == "Duration":
        raise _unrouted(recv_type, full_selector, msg)

    # StringBuilder instance methods
    if recv_type == "StringBuilder":
        raise _unrouted(recv_type, full_selector, msg)

    # MutableString instance methods
    if recv_type == "MutableString":
        raise _unrouted(recv_type, full_selector, msg)

    # Bytes instance methods: all route via bytes.manifest.json (appendBytes
    # included — empty-append is expressed as [b appendBytes:[Bytes empty]] or via
    # a variable). Bytes is not an extendable type, so a routed selector reaching
    # here means manifest routing failed.
    if recv_type == "Bytes":
        raise _unrouted(recv_type, full_selector, msg)

    # Socket instance methods
    if recv_type == "Socket":
        raise _unrouted(recv_type, full_selector, msg)

    # DB instance methods
    if recv_type == "DB":
        # DB instance methods route via sqlite.manifest.json (ptr form). Reaching
        # here means manifest routing did not fire.
        raise _unrouted(recv_type, full_selector, msg)

    # DBRow instance methods
    if recv_type == "DBRow":
        # DBRow instance methods route via sqlite.manifest.json (ptr form).
        raise _unrouted(recv_type, full_selector, msg)

    # MySQLDB instance methods
    if recv_type == "MySQLDB":
        raise _unrouted(recv_type, full_selector, msg)

    # MySQLRow instance methods
    if recv_type == "MySQLRow":
        raise _unrouted(recv_type, full_selector, msg)

    # Explicit literal construction [Int: 42], [String: "hello"]
    if isinstance(msg.receiver, TypeRefExpr) and len(msg.parts) == 1 and msg.parts[0].selector == "":
        type_name = msg.receiver.name
        arg = self.gen_expr(msg.parts[0].argument)
        if type_name == "Int":
            return f"static_cast<int64_t>({arg})"
        elif type_name == "Float":
            return f"static_cast<double>({arg})"
        elif type_name == "String":
            return arg
        elif type_name == "Bool":
            return arg
        else:
            return arg

    # String class-level methods: [String fromAscii:65]
    if isinstance(msg.receiver, TypeRefExpr) and msg.receiver.name == "String":
        # [String fromAscii:] and [String join:separator:] are routed via
        # core.manifest.json (static form). The no-separator [String join:arr]
        # was intentionally removed; reaching here means routing did not fire
        # (or that removed selector was used — use [String join:arr separator:""]).
        try:
            from .codegen import CodeGenError
        except ImportError:
            from codegen import CodeGenError
        raise _unrouted(msg.receiver.name, "_".join(p.selector for p in msg.parts if p.selector), msg)

    # Class instantiation: [ClassName init] or [ClassName initWith:...]
    if isinstance(msg.receiver, TypeRefExpr):
        type_name = msg.receiver.name

        # Class init. The class with its module's namespace (_cpp_name; the
        # app's and wads' carry it already, imports D13, step 3-6c).
        if type_name in self.classes:
            cpp_type = self._cpp_name(type_name)
            # An exception class is a value type: construct it directly, as a
            # throw does, so it can be stored, passed and returned (issue 2.19).
            if type_name in self._exception_classes:
                _sel = [p.selector for p in msg.parts if p.selector]
                if _sel and (_sel[0] == "init" or _sel[0].startswith("initWith")):
                    args = ", ".join(self._gen_arg(p.argument) for p in msg.parts if p.argument)
                    return f"{cpp_type}({args})"
            if msg.parts:
                selector_parts = [p.selector for p in msg.parts if p.selector]
                if selector_parts == ["init"] and not msg.parts[0].argument:
                    return f"{cpp_type}::init()"
                else:
                    _an = [p.argument for p in msg.parts if p.argument]
                    _as = [self._gen_arg(a) for a in _an]
                    # Covariance: parameter crossing on a class-method / init call.
                    _as = self._coerce_user_method_args(type_name, selector_parts, _an, _as)
                    args = ", ".join(_as)
                    name = self.method_cpp_name(selector_parts)
                    # [ClassName new] is not a valid constructor in Yeet. Constructors
                    # are Objective-C style: [ClassName init] or an initialiser such as
                    # [ClassName initWithName:...]. Without a user-defined `+ new`, the
                    # selector `new` (a C++ keyword) mangles to `_yeet_new`, and the
                    # generic path below would emit a call to X::_yeet_new() — a factory
                    # that is never generated, so it fails as a raw C++ error. Reject it
                    # here with a clear, source-located Yeet diagnostic instead.
                    if selector_parts == ["new"] and not self._resolve_class_method(type_name, name):
                        try:
                            from .codegen import CodeGenError
                        except ImportError:
                            from codegen import CodeGenError
                        raise CodeGenError(
                            f"[{type_name} new] is not a valid constructor. In Yeet, "
                            f"constructors are Objective-C style: use [{type_name} init] "
                            f"or an initialiser like [{type_name} initWithName:...]. "
                            f"('new' is not a constructor spelling.)",
                            getattr(msg, "line", None), getattr(msg, "col", None))
                    # Route + methods through the metaclass singleton so
                    # inheritance/overrides dispatch polymorphically.
                    if (self._class_uses_metaclass(self.classes[type_name])
                            and self._resolve_class_method(type_name, name)):
                        _w = _maybe_wrap_send(self, None, None, _an, _as,
                                              lambda r, a: f"{cpp_type}_class->{name}({', '.join(a)})")
                        return _w if _w is not None else f"{cpp_type}_class->{name}({args})"
                    _n3_refuse(self, _n3_missing_static(self, msg, type_name), msg)
                    _w = _maybe_wrap_send(self, None, None, _an, _as,
                                          lambda r, a: f"{cpp_type}::{name}({', '.join(a)})")
                    return _w if _w is not None else f"{cpp_type}::{name}({args})"
            return f"{cpp_type}::init()"

        # Static method on non-class types
        if msg.parts:
            sel_parts = [p.selector for p in msg.parts if p.selector]
            # RenderContext::wrappedLineCount keeps its real (unmangled) name
            # and a double size arg — the generic path below would mangle it.
            if type_name == "RenderContext" and sel_parts == ["wrappedLineCount", "maxWidth", "size"]:
                t  = self.gen_expr(msg.parts[0].argument)
                mw = self.gen_expr(msg.parts[1].argument)
                s  = self.gen_expr_as_double(msg.parts[2].argument)
                return f"{self._cpp_name('RenderContext')}::wrappedLineCount({t}, {mw}, {s})"
            _an = [p.argument for p in msg.parts if p.argument]
            _as = [self._gen_arg(a) for a in _an]
            args = ", ".join(_as)
            name = self.method_cpp_name(sel_parts)
            _pfx = f"{self._cpp_name(type_name)}"
            _n3_refuse(self, _n3_missing_static(self, msg, type_name), msg)
            # /#5: order side-effecting args / pin collection owners.
            _w = _maybe_wrap_send(self, None, None, _an, _as,
                                  lambda r, a: f"{_pfx}::{name}({', '.join(a)})")
            return _w if _w is not None else f"{_pfx}::{name}({args})"

    # Instance message: [obj method] or [obj method:arg ...]
    if msg.parts:
        # [self method] inside a + method — emit as a static :: call on the class
        if (isinstance(msg.receiver, SelfExpr)
                and self.current_method_is_class_method
                and self.current_class):
            # the selector
            # must be a class method — an instance method has no object to run on here.
            if self.current_class in self.classes and not getattr(self, '_ext_self', None):
                _n3_refuse(self, _n3_missing_static(self, msg, self.current_class, via_self=True), msg)
            _an = [p.argument for p in msg.parts if p.argument]
            _as = [self._gen_arg(a) for a in _an]
            # Covariance: parameter crossing on a self class-method send.
            _as = self._coerce_user_method_args(
                self.current_class, [p.selector for p in msg.parts if p.selector], _an, _as)
            args = ", ".join(_as)
            name = self.method_cpp_name([p.selector for p in msg.parts if p.selector])
            # Inside a + body of a metaclass-using class, `self` is the
            # metaclass instance — dispatch + calls virtually through `this`
            # so subclass overrides are honored. The init factory stays a
            # static on the instance class.
            if (self.current_class in self.classes
                    and self._class_uses_metaclass(self.classes[self.current_class])
                    and name != "init" and not name.startswith("initWith")):
                _pfx = "this->"
                _w = _maybe_wrap_send(self, None, None, _an, _as,
                                      lambda r, a: f"this->{name}({', '.join(a)})")
                return _w if _w is not None else f"this->{name}({args})"
            _w = _maybe_wrap_send(self, None, None, _an, _as,
                                  lambda r, a: f"{self.current_class}::{name}({', '.join(a)})")
            return _w if _w is not None else f"{self.current_class}::{name}({args})"

        # Determine access operator: . for value types, -> for reference types
        recv_type = self._infer_type(msg.receiver)

        # Extension methods (user `extend` blocks). Lowest precedence: reached
        # only after every built-in/type-specific dispatch above declined, so a
        # built-in always wins. Calls the extension the receiver pass attributes
        # the send to (imports D10, step 3-7b), else resolves natives and classes
        # (with superclass walk), to its `::<module>::__ext_<Target>_<sel>`.
        _ext_sel = "_".join([p.selector for p in msg.parts if p.selector])
        _ext_fn = self._extension_lookup(recv_type, _ext_sel, msg)
        if _ext_fn is not None:
            _ext_args = [self._gen_arg(p.argument) for p in msg.parts if p.argument]
            return f"{_ext_fn}({', '.join([recv] + _ext_args)})"

        # `.` for an object (a primitive, a collection, an enum, a manifest
        # `value`/`ref`/`handle` type, an exception, a value binding), `->` for a
        # shared_ptr (a program class or protocol, a manifest `ptr` type, a
        # widget). One decision, shared with the dot-access paths and taken from
        # the same tables map_type spells the type from: a
        # value type the manifests know, e.g. MatchResult, used to take the `->`
        # default here and fail in g++ ("base operand of '->' has non-pointer
        # type"). A type nobody knows keeps `->`.
        op = self._access_op(msg.receiver, recv_type)

        # a send to an object of one of the program's
        # classes or protocols checks its receiver — a nil send is a
        # NullReferenceException at the send, in every build, instead of a method
        # running on null or a signal. `self` and `super` are never null; a value
        # receiver (`.`) cannot be.
        _rt_bare = (recv_type or "").rstrip("?")
        _reg = getattr(self, '_bandolier', None)
        _is_native_ptr = bool(_reg is not None and _rt_bare not in self.classes
                              and (_reg.types.get(_rt_bare) or {}).get('form') == 'ptr')
        if (op == "->" and not isinstance(msg.receiver, (SelfExpr, SuperExpr, TypeRefExpr))
                and (_rt_bare in self.classes or _rt_bare in self.protocols or _is_native_ptr)):
            # a send on null throws NullReferenceException
            # at the site. Program classes/protocols and native `ptr` types (File, a
            # widget) whose instance method reaches this generic fallthrough rather than
            # manifest routing (_home_checked_recv covers the routed ones).
            _sel_text = "".join(p.selector + (":" if p.argument is not None else "")
                                for p in msg.parts if p.selector)
            recv = f'::Yeet::Core::yeet_nn({recv}, "{_rt_bare.split("::")[-1]}", "{_sel_text}")'
            # a borrowed object receiver (a property read or a collection
            # element, type a user class/protocol) is copied by value (shared_ptr +1) so the
            # method cannot free it mid-call by releasing the slot it was read from. The copy
            # is a materialized temporary: it lives to the end of the full expression, which
            # covers the whole send, so no IIFE is needed. A local / parameter / self / super
            # receiver already owns its referent and is not pinned (no refcount on the common
            # call); _needs_value_pin excludes those and all value / collection types.
            if _needs_value_pin(self, msg.receiver):
                recv = f'::Yeet::Core::yeet_pin({recv})'

        # the send has reached the generic emission — "call the C++ method
        # with the selector's name". Whether there is one was left for the C++ compiler to
        # say. Say it here, in the program's terms, when it can be known.
        _n3_refuse(self, _n3_missing_method(self, msg, recv_type), msg)

        # Unary message
        if len(msg.parts) == 1 and msg.parts[0].argument is None:
            selector = msg.parts[0].selector
            # A program type's method named like a C++ keyword is declared
            # `_yeet_<name>` (method_cpp_name); call it by that name (issue 2.10).
            if (isinstance(msg.receiver, SelfExpr) or recv_type in self.classes
                    or recv_type in self.protocols):
                selector = self.method_cpp_name([selector])
            # a self-send inside an `_impl`, outside any closure: the target's
            # `_impl` directly when the hop is provably elided (codegen_classes._self_send_impl_name)
            _direct = self._self_send_direct(msg.receiver, selector)
            if _direct:
                return f"{recv}{op}{_direct}()"
            return f"{recv}{op}{selector}()"

        # Keyword message
        _arg_nodes = [p.argument for p in msg.parts if p.argument]
        if _native_unrouted_receiver(self, recv_type):
            # An unrouted send to a NATIVE type (`[fs writeLine:p]` on a FileStream: Core routes
            # writeLine: for ConsoleStream, the manifests know no native inheritance): the C++
            # signature is unknown here, and a String argument used to reach its
            # `const std::string&` through Value's implicit conversion, which is explicit now
            #A String-typed Value argument is handed as a YeetStrArg view, which
            # binds const std::string& / std::string_view / std::string; a literal and every
            # other type pass through unchanged.
            _arg_strs = [_native_unrouted_arg(self, a) for a in _arg_nodes]
        else:
            _arg_strs = [self._gen_arg(a) for a in _arg_nodes]
        # Covariance: parameter crossing — upcast an Array#T argument to a
        # protocol-typed Array#<P> parameter of the callee user method (identity otherwise).
        _arg_strs = self._coerce_user_method_args(
            recv_type, [p.selector for p in msg.parts if p.selector], _arg_nodes, _arg_strs)
        args = ", ".join(_arg_strs)
        name = self.method_cpp_name([p.selector for p in msg.parts if p.selector])
        # Map#V get: / remove: return `std::optional<V>`; a Yeet `V?` for an OBJECT V is spelled as
        # a bare shared_ptr (map_type's nullable rule), so the optional is collapsed to its pointer
        # or null here, where the two spellings meet. Found by the Relay demo:
        # `Socket? s = [self.sockets get:key]` on a Map#Socket — "conversion from 'Socket ?' to
        # 'Socket'". A value V keeps its optional (`Int? n = [m get:k]` was already right).
        if (recv_type == "Map" and name in ("get", "remove")
                and self._stdlib_type_to_cpp(self._receiver_map_value(msg.receiver) or "")
                        .startswith("::std::shared_ptr")):
            return f"{recv}{op}{name}({args}).value_or(nullptr)"
        _direct = self._self_send_direct(msg.receiver, name)   #
        _mname = _direct if _direct else name
        # /#5: pin collection owners and order side-effecting args.
        _wrapped = _maybe_wrap_send(
            self, msg.receiver, recv, _arg_nodes, _arg_strs,
            lambda r, a: f"{r}{op}{_mname}({', '.join(a)})")
        if _wrapped is not None:
            return _wrapped
        if _direct:
            return f"{recv}{op}{_direct}({args})"
        return f"{recv}{op}{name}({args})"

    return f"/* TODO: message send {recv} */"


def _self_send_direct(self, receiver, cpp_name):
    """ `_<name>_impl` when `receiver` is `self` inside an `_impl` body
    of the current class and outside any closure, and the target qualifies
    (codegen_classes._self_send_impl_name); else None."""
    if not isinstance(receiver, SelfExpr):
        return None
    ctx = getattr(self, '_impl_ctx', None)
    if not ctx or ctx != self.current_class or getattr(self, '_in_closure', False):
        return None
    return self._self_send_impl_name(ctx, cpp_name)

# Onevalue phase 6 — the declared seam. One helper per declared primitive type; the
# argument expression crosses through it, so the generated call shows the conversion
# and T2 (check_boundary_decl) can refuse a route that declares none. A literal stays
# bare (there is nothing to convert, and the emitted call stays readable); any other
# declared type — an object, a collection, a closure, an enum — passes as it is.
_BOUNDARY_ARG = {
    "Int": "yeet_arg_int", "Float": "yeet_arg_float", "Bool": "yeet_arg_bool", "String": "yeet_arg_string",
    "Int?": "yeet_arg_opt_int", "Float?": "yeet_arg_opt_float", "Bool?": "yeet_arg_opt_bool", "String?": "yeet_arg_opt_string",
}


def _payload_key(self, arg):
    """A Payload key argument: a literal stays a literal; a String Value crosses as a
    YeetStrArg view (Payload's natives take const std::string&, and Value's conversion
    to it is explicit )."""
    g = self.gen_expr(arg)
    if isinstance(arg, StringLiteral):
        return g
    return f"::Yeet::Core::yeet_arg_string({g})"


def _boundary_arg(self, entry, index, arg, selector=None) -> str:
    text = self._gen_arg(arg)
    ptypes = (entry or {}).get("param_types") if entry else None
    if not ptypes or index >= len(ptypes):
        return text
    #  (§8): a native route's param_types are known here, so a scalar
    # argument of the wrong type is a Yeet error at the send — the same check user
    # methods already get in _check_param_types — instead of a silent C++ truncation
    # (a Float literal rendered bare into an int64 slot) or a runtime throw from
    # yeet_arg_int. The declared type may be nullable (Int?); the base type is what a
    # scalar argument must match, and a null stays the other checks' business.
    declared = ptypes[index]
    # A param_types slot may be null — an untyped / object / closure slot carries no
    # declared scalar type (the existing _BOUNDARY_ARG.get below tolerates it). Only a
    # declared scalar type is A3-checked.
    want = (declared[:-1] if declared.endswith("?") else declared) if isinstance(declared, str) else None
    if want in self._A3_SCALARS:
        self._check_scalar_arg(want, self._infer_type(arg),
                               where=f"'{selector or (entry or {}).get('selector') or 'native call'}' parameter {index + 1}",
                               arg=arg, node=arg)
    helper = _BOUNDARY_ARG.get(ptypes[index])
    if helper is None:
        return text
    if isinstance(arg, (IntLiteral, FloatLiteral, BoolLiteral, StringLiteral)):
        return text
    return f"::Yeet::Core::{helper}({text})"


def _n3_no_payload(self, slot, closure, msg):
    """ a closure slot the manifest declares `no_payload` — the handler is called
    with nothing — cannot take a closure that binds a parameter. (`[OS after:10 do:@(Int)x
    do:{…}]` and `[win fillRect:… onClick:@(UIEvent)ev do:{…}]` reached g++: "cannot convert
    '<lambda(UIEvent)>' to 'std::function<void()>'".)"""
    if not (slot or {}).get("no_payload") or os.environ.get("YEET_N3_OFF"):
        return
    if type(closure).__name__ != "ClosureExpr" or not getattr(closure, "param_name", None):
        return
    disp = ":".join(p.selector for p in msg.parts if p.selector) + ":"
    _n3_refuse(self, (f"the handler of '{disp}' receives nothing, and this one binds '{closure.param_name}'",
                      "write it without a parameter: @with:<…> do:{ … } (or just do:{ … })"), closure)


def _n3_refuse(self, n3, node):
    """Raise the error `n3` — (message, hint) — at `node`; nothing if `n3` is None.
    With YEET_N3_REPORT=<file> the finding is appended to the file instead (a survey of
    what a new check would refuse, run over the corpus before the check is switched on)."""
    if n3 is None:
        return
    if os.environ.get("YEET_N3_REPORT"):
        with open(os.environ["YEET_N3_REPORT"], "a") as _lf:
            _lf.write("%s\t%s\t%s | %s\n" % (self.current_class, getattr(node, "line", ""), n3[0], n3[1]))
        return
    try:
        from .codegen import CodeGenError
    except ImportError:
        from codegen import CodeGenError
    raise CodeGenError(n3[0], getattr(node, "line", None), getattr(node, "col", None), hint=n3[1])


def _size_synonym(shown, cands):
    """The hint when a size was asked for under the other spelling, else None."""
    sizes = ("count", "length", "size")
    if shown in sizes:
        for alt in sizes:
            if alt != shown and alt in cands:
                return (f"did you mean '{alt}'? (a String or Bytes has a length; "
                        f"an Array, Map or Set has a count)")
    return None


def _n3_near(shown, candidates, same_start=None):
    """The hint line: the candidates closest to what was written."""
    import difflib
    cands = sorted({c for c in candidates if c and not c.startswith("_")})
    # the size of a thing is `length` on a String or Bytes and `count`
    # on a collection. Whichever was written, offer the one this type has ('length' on an
    # Array used to suggest 'slice:length:').
    _alt = _size_synonym(shown, cands)
    if _alt:
        return _alt
    near = difflib.get_close_matches(shown, cands, n=3, cutoff=0.6)
    if not near and same_start:
        near = [c for c in cands if c.split(":")[0] == same_start][:3]
    return ("did you mean " + " or ".join(f"'{n}'" for n in near) + "?") if near else \
           "check the spelling, and the type of the receiver"


def _n3_flat(decl):
    """Every member of a class, through `public:` / `weak { }` / `strong { }` blocks."""
    stack = list(getattr(decl, "members", ()) or ())
    while stack:
        m = stack.pop()
        if isinstance(m, (VisibilityBlock, WeakBlock, StrongBlock)):
            stack += list(m.members)
        else:
            yield m


def _n3_missing_property(self, type_name, prop):
    """(message, hint) if `x.prop` names a property that a value of the program's own
    class `type_name` provably does not have; None if it has it or it cannot be known.
    (: `self.nX` passed the check and the C++ compiler said "'Counter' has no
    member named 'nX'".) A property is a declared or computed property anywhere in the
    superclass chain, or a method that takes no argument (its dot form). A class that
    derives from a native type is left alone: that type's fields are not known here."""
    if os.environ.get("YEET_N3_OFF") or not type_name or not prop:
        return None
    bare = type_name.rstrip("?")
    short = bare.split("::")[-1]
    cls = bare if bare in self.classes else (short if short in self.classes else None)
    if cls is None or cls in getattr(self, "_exception_classes", ()):
        return None
    known, cur, seen, natives = [], cls, set(), []
    while cur and cur in self.classes and cur not in seen:
        seen.add(cur)
        decl = self.classes[cur]
        for m in _n3_flat(decl):
            if isinstance(m, (PropertyDecl, ComputedPropertyDecl)):
                known.append(m.name)
            elif isinstance(m, MethodDecl) and not (m.params or ()) and len(m.selector_parts or ()) == 1:
                known.append(m.selector_parts[0])
        # `<UIElement>`, `<Reflectable>`: a native base named as a protocol
        natives += [p for p in (getattr(decl, "protocols", None) or ()) if p not in self.protocols]
        cur = decl.superclass
    if prop in known:
        return None
    if cur and cur not in self.classes:
        natives.append(cur)                               # the chain ends in a native type
    if natives:
        # A native base's surface is what its manifest publishes, its own bases included
        #
        reg = getattr(self, "_bandolier", None)
        if reg is None:
            return None
        surface = set()
        for n in natives:
            n = n.split("::")[-1]
            got = reg.native_surface(n)
            surface |= got if got is not None else set(reg.property_names(n))
        if prop in surface:
            return None
        for (ns, tt, es) in (getattr(self, "_extensions", {}) or {}):
            if (tt in seen or tt.split("::")[-1] in seen) and es == prop:
                return None
        return (f"'{short}' has no property '{prop}'",
                _n3_near(prop, known + sorted(surface))
                or f"its native bases ({', '.join(natives)}) publish "
                   f"{', '.join(sorted(surface)) or 'no properties'}; a native base's surface is its manifest")
    for (ns, tt, es) in (getattr(self, "_extensions", {}) or {}):
        if (tt in seen or tt.split("::")[-1] in seen) and es == prop:
            return None
    return f"'{short}' has no property '{prop}'", _n3_near(prop, known)


def _n3_missing_static(self, msg, type_name, via_self=False):
    """(message, hint) if `[TypeName sel…]` names a class method or initialiser that
    `TypeName` provably does not have; None if it has it or it cannot be known.
    (: `[Tally initX]` and `[Map initWithKeys:String]` passed the check and the C++
    compiler said "'initX' is not a member of 'Tally'" / "'Map' has not been declared".)"""
    if os.environ.get("YEET_N3_OFF") or not type_name:
        return None
    parts = [p for p in msg.parts if p.selector]
    if not parts:
        return None
    unary = len(msg.parts) == 1 and msg.parts[0].argument is None
    nargs = 0 if unary else len([p for p in msg.parts if p.argument is not None])
    sel_key = "_".join(p.selector for p in parts)
    shown = "".join(p.selector + ("" if unary else ":") for p in parts)
    short = type_name.split("::")[-1]

    def _fail(cands):
        return f"'{short}' has no class method '{shown}'", _n3_near(shown, cands, parts[0].selector)

    cls = type_name if type_name in self.classes else (short if short in self.classes else None)
    if cls is not None:
        if sel_key == "init" and unary:
            return None                                   # every class has `init`
        _instance = None
        known, cur, seen = ["init"], cls, set()
        while cur and cur in self.classes and cur not in seen:
            seen.add(cur)
            decl = self.classes[cur]
            if any(p not in self.protocols for p in (getattr(decl, "protocols", None) or ())):
                return None
            for m in _n3_flat(decl):
                ps = getattr(m, "selector_parts", None)
                if not ps:
                    continue
                takes = len(getattr(m, "params", None) or ())
                # a class method (`+`), or an initialiser — which is sent to the class.
                # An instance method (`-`) is not: the receiver here is the class, and
                # `self` is the instance only inside an instance method (design: "self in instance and class methods").
                if not (getattr(m, "is_class_method", False) or ps[0] == "init" or ps[0].startswith("initWith")
                        or type(m).__name__ == "InitDecl"):
                    if "_".join(ps) == sel_key and takes == nargs:
                        _instance = m
                    continue
                if True:
                    known.append("".join(x + (":" if takes else "") for x in ps))
                    if "_".join(ps) == sel_key and takes == nargs:
                        return None
            cur = decl.superclass
        if cur and cur not in self.classes:
            return None                                   # a native base: its statics are not known here
        for (ns, tt, es) in (getattr(self, "_extensions", {}) or {}):
            if (tt in seen or tt.split("::")[-1] in seen) and es == sel_key:
                return None
        if _instance is not None:
            if via_self:
                return (f"'{shown}' is an instance method of '{short}', and inside a class method "
                        f"'self' is the class",
                        f"send it to an object of the class, or declare '{shown}' with '+' if it needs none")
            return (f"'{shown}' is an instance method of '{short}', and this sends it to the class",
                    f"send it to an object ('self', inside an instance method), or declare "
                    f"'{shown}' with '+' if it needs none")
        return _fail(known)

    if short in ("Array", "Map", "Set", "String", "Int", "Float", "Bool"):
        # every class-level selector of the built-in types is routed; this one was not
        reg = getattr(self, "_bandolier", None)
        routed = [k.replace("_", ":") + (":" if "{0}" in (e.get("call") or "") else "")
                  for k, e in ((reg.routing.get(short) if reg else None) or {}).items()]
        return _fail(routed)
    return None


def _n3_missing_method(self, msg, recv_type):
    """N-3. (message, hint) for an error if the send `msg`, on a receiver of static type
    `recv_type`, names a method that provably does not exist; None if it exists or cannot
    be known.

    Known for: the program's own classes, protocols and enums (their declarations, the
    superclass chain, extensions), and native types whose manifest carries the C++ member
    table (bandolier.cpp_method_names). Not known — and left alone — for an untyped
    receiver, the built-in value and collection types (routed elsewhere), and a native type
    with no table or with a base the table cannot see.

    YEET_N3_OFF=1 turns the check off. It exists for the transpiler's own tests of what the
    generic emission looks like, which send a made-up selector on purpose."""
    import difflib
    if os.environ.get("YEET_N3_OFF"):
        return None
    parts = [p for p in msg.parts if p.selector]
    if not parts or not recv_type:
        return None
    unary = len(msg.parts) == 1 and msg.parts[0].argument is None
    sel_key = "_".join(p.selector for p in parts)
    shown = "".join(p.selector + ("" if unary else ":") for p in parts)
    cpp_name = parts[0].selector if unary else self.method_cpp_name([p.selector for p in parts])
    bare = recv_type.rstrip("?")
    short = bare.split("::")[-1]
    exts = getattr(self, "_extensions", {}) or {}
    reg = getattr(self, "_bandolier", None)

    def _own(tbl):
        return bare if bare in tbl else (short if short in tbl else None)

    def _members(decl):
        for m in getattr(decl, "members", ()) or ():
            if isinstance(m, VisibilityBlock):
                yield from m.members
            else:
                yield m

    def _sel_of(m):
        ps = getattr(m, "selector_parts", None) or []
        takes = bool(getattr(m, "params", None))
        return "".join(x + (":" if takes else "") for x in ps) if ps else ""

    def _extended(type_names):
        """Is the selector added by an `extend` block on one of these types? (and the
        selectors such blocks add, for suggestions)"""
        hit, sels = False, []
        for (ns, tt, es) in exts:
            if tt in type_names or tt.split("::")[-1] in type_names:
                sels.append(es.replace("_", ":"))
                if es == sel_key:
                    hit = True
        return hit, sels

    def _native(type_name):
        """(names, routed selectors) of a native type if its C++ members are completely
        known; None if they are not (no table, or a base the table cannot see)."""
        if reg is None:
            return None
        got = reg.cpp_method_names(type_name) or reg.cpp_method_names(type_name.split("::")[-1])
        if got is None or not got[1]:
            return None
        routed = []
        for k, e in (reg.routing.get(type_name.split("::")[-1]) or reg.routing.get(type_name) or {}).items():
            call = e.get("call", "")
            routed.append(k.replace("_", ":") + (":" if ("{0}" in call or "{args}" in call) else ""))
        return got[0], routed

    def _takes(methods):
        """Does the C++ type have a method of this name that takes this many arguments?"""
        return any(lo <= nargs and (hi < 0 or nargs <= hi) for lo, hi in methods.get(cpp_name, ()))

    def _cpp_shown(methods):
        """The C++ methods as selectors, for suggestions: `name` or `name:`."""
        out = []
        for n, ranges in methods.items():
            out += [n + (":" if hi != 0 else "") for lo, hi in ranges]
        return out

    def _fail(type_name, candidates):
        cands = sorted({c for c in candidates if c and not c.startswith("_")})
        _alt = _size_synonym(shown, cands)
        if _alt:
            return f"'{type_name}' has no method '{shown}'", _alt
        near = difflib.get_close_matches(shown, cands, n=3, cutoff=0.6)
        if not near:                                           # the same name with other arguments
            near = [c for c in cands if c.split(":")[0] == parts[0].selector][:3]
        hint = ("did you mean " + " or ".join(f"'{n}'" for n in near) + "?") if near else \
               "check the spelling, and the type of the receiver"
        return f"'{type_name}' has no method '{shown}'", hint

    nargs = 0 if unary else len([p for p in msg.parts if p.argument is not None])

    cls = _own(self.classes)
    if cls is not None:
        known, natives, chain = [], [], set()
        _class_only = None
        cur = cls
        while cur and cur in self.classes and cur not in chain:
            chain.add(cur)
            decl = self.classes[cur]
            for m in _members(decl):
                if isinstance(m, MethodDecl):
                    _hit = "_".join(m.selector_parts or ()) == sel_key and len(m.params or ()) == nargs
                    if m.is_class_method:
                        # a class method is sent to the class; the receiver here
                        # is an object (design, in an instance method `self` is the instance)
                        if _hit and _class_only is None:
                            _class_only = (cur, m)
                        continue
                    known.append(_sel_of(m))
                    # the same selector AND the same number of arguments: `bump` and
                    # `bump:` share a name, and C++ would be the one to notice
                    if _hit:
                        return None
                elif isinstance(m, (PropertyDecl, ComputedPropertyDecl)):
                    known.append(m.name)
                    if unary and m.name == parts[0].selector:
                        return None
            # `class Blinker <UIElement>`: a name in the conformance list that is not one of
            # the program's protocols is a native type the class derives from
            natives += [p for p in (getattr(decl, "protocols", None) or ()) if p not in self.protocols]
            cur = decl.superclass
        if cur and cur not in self.classes:
            natives.append(cur)                                 # the chain ends in a native type
        hit, ext_sels = _extended(chain | set(natives))
        if hit or shown in self._N3_UNIVERSAL:
            return None
        if "Serializable" in natives and shown == "toJSON":
            return None                # written by codegen for a `<Serializable>` class (codegen_classes)
        for nb in natives:
            got = _native(nb)
            if got is None or _takes(got[0]):
                return None                                     # it has it, or it cannot be known
            known += got[1] + _cpp_shown(got[0])
        if _class_only is not None:
            return (f"'{shown}' is a class method of '{_class_only[0]}', and this sends it to an object",
                    f"send it to the class: [{_class_only[0]} {shown}{' …' if not unary else ''}]")
        return _fail(short, known + ext_sels)

    pname = _own(self.protocols)
    if pname is not None:
        sels = {"_".join(m.selector_parts): _sel_of(m) for m in (self.protocols[pname].methods or ())}
        hit, ext_sels = _extended({pname})
        if hit or shown in self._N3_UNIVERSAL or any(
                "_".join(m.selector_parts) == sel_key and len(m.params or ()) == nargs
                for m in (self.protocols[pname].methods or ())):
            return None
        # the static type is the protocol; but protocols can be composed in ways this table
        # does not follow, so report only when no class conforming to it could answer either
        for cn, cd in self.classes.items():
            if pname in (getattr(cd, "protocols", None) or ()) and self._lookup_method_decl(cn, sel_key) is not None:
                return None
        return _fail(short, list(sels.values()) + ext_sels)

    en = _own(self.enums)
    if en is not None:
        hit, ext_sels = _extended({en})
        if hit or shown in self._N3_UNIVERSAL or any(
                "_".join(m.selector_parts or ()) == sel_key and len(m.params or ()) == nargs
                for m in (self.enums[en].methods or ())):
            return None
        return _fail(short, [_sel_of(m) for m in (self.enums[en].methods or ())] + ext_sels)

    if short in ("Int", "Float", "Bool", "String", "Array", "Map", "Set"):
        # A built-in type (: `[words joinX:"-"]` and `[big close]` reached the C++
        # compiler). Its selectors are routed before this point; what is left is what the
        # C++ class behind it has — YeetMap / YeetSet in the table — and `[s length]`.
        hit, ext_sels = _extended({short})
        if hit:
            return None
        backing = {"Map": "YeetMap", "Set": "YeetSet"}.get(short)
        methods = {}
        if backing and reg is not None:
            found = reg._n3_find_class(backing)
            methods = (found[1].get("methods") or {}) if found else {}
            if _takes(methods):
                return None
        if short == "String" and shown == "length":
            return None
        if unary:
            # `[m keys]`: a property, sent as a message — say how it is read
            is_prop = ("get_" + shown) in methods
            try:
                is_prop = is_prop or (reg is not None and reg.has_property(short)
                                      and reg.render_property(short, shown, "x") is not None)
            except Exception:
                pass
            if is_prop:
                return (f"'{shown}' is a property of '{short}', not a method",
                        f"read it with a dot: x.{shown}")
        routed = []
        for k, e in ((reg.routing.get(short) if reg else None) or {}).items():
            call = e.get("call", "")
            routed.append(k.replace("_", ":") + (":" if ("{0}" in call or "{args}" in call) else ""))
        return _fail(short, routed + _cpp_shown({k: v for k, v in methods.items() if not k.startswith("get_")}) + ext_sels)
    if not _native_unrouted_receiver(self, bare):
        return None
    got = _native(bare)
    if got is None or _takes(got[0]):
        return None
    hit, ext_sels = _extended({bare, short})
    if hit:
        return None
    return _fail(short, got[1] + _cpp_shown(got[0]) + ext_sels)


def _native_unrouted_receiver(self, recv_type) -> bool:
    """Is `recv_type` a native (manifest / codegen-table) type, not one of the program's and not
    a primitive or collection — i.e. a receiver whose unrouted sends call a C++ signature the
    transpiler cannot see?"""
    if not recv_type or recv_type in ("Int", "Float", "String", "Bool", "Map", "Set", "Array"):
        return False
    if (recv_type in self.classes or recv_type in self.protocols or recv_type in self.enums
            or recv_type in getattr(self, 'structs', {})):
        return False
    return self.receiver_form(recv_type) is not None


def _native_unrouted_arg(self, arg) -> str:
    """One argument of an unrouted native send: a String-typed Value becomes a YeetStrArg view
    (`yeet_arg_string`); a String literal / interpolation is already a C++ string; anything
    else is the ordinary argument (_gen_arg)."""
    _g = self._gen_arg(arg)
    _kind = type(arg).__name__
    if _kind in ("StringLiteral", "InterpolatedString", "SelfExpr"):
        return _g
    try:
        _t = self._infer_type(arg)
    except Exception:
        _t = None
    if _t == "String":
        return f"::Yeet::Core::yeet_arg_string({_g})"
    return _g


def _gen_arg(self, arg) -> str:
    """Render one message argument. `self` handed to another object is a shared
    owner of this object, like `return self` and `obj.prop = self` (issue 2.23 /
    2.1) and `with:<self as me>`: class values are shared_ptrs and `this` is a raw
    pointer, so a bare `this` fails in g++ ("cannot convert 'Thing*'"). Found by the
    Lighthouse demo: `[BackgroundTimer cancel:self]` inside the handler.
    The hierarchy's root derives enable_shared_from_this (_compute_esft_required
    counts an argument `self`). Not in a constructor, where no owner exists yet
    (_self_assign_shared_ok) — there `self` stays `this`, as before."""
    if isinstance(arg, SelfExpr) and self._self_assign_shared_ok():
        return (f"::std::static_pointer_cast<{self._cpp_name(self.current_class)}>"
                f"(this->shared_from_this())")
    return self.gen_expr(arg)

def _gen_super_message_send(self, msg: MessageSend) -> str:
    """
    Emit a static super-class method call — bypasses C++ vtable.
    [super describe] -> ParentClass::describe()
    [super fetch:"ball"] -> ParentClass::fetch(::std::string("ball"))
    Works by looking up self.current_class -> superclass in self.classes.
    """
    # Find the parent class name
    parent = None
    if self.current_class and self.current_class in self.classes:
        parent = self.classes[self.current_class].superclass
    if not parent:
        # Fallback: can't resolve super without a known superclass
        return f"/* super: no superclass found for {self.current_class} */"

    # The parent's C++ class: a registry class in full, UIContainer's
    # UIContainerBase (_base_cpp).
    cpp_parent = self._base_cpp(parent)

    selector_parts = [p.selector for p in msg.parts if p.selector]

    # `[super f]` where no ancestor declares `f` compiled to
    # `Parent::f()` that g++ rejected ("'f' is not a member of 'A'"). Reject it in Yeet
    # terms — but only when we can be sure: the ancestor chain is all known program
    # classes (no native base whose members we can't see), none of them declares the
    # selector, no `extend` block adds it, and none conforms to a protocol it might come
    # from. Any uncertainty → stay silent and let it through as before.
    _sup_sel = "_".join(selector_parts)
    _ancestors, _t, _seen_anc, _chain_known, _chain_proto = [], parent, set(), True, False
    while _t:
        if _t not in self.classes:
            _chain_known = False
            break
        if _t in _seen_anc:
            break
        _seen_anc.add(_t)
        _ancestors.append(_t)
        if getattr(self.classes[_t], "protocols", None):
            _chain_proto = True
        _t = self.classes[_t].superclass
    if (_chain_known and not _chain_proto and selector_parts
            and not self._class_has_method(parent, selector_parts)
            and not any(_tt in _ancestors and _s == _sup_sel
                        for (_ns, _tt, _s) in getattr(self, "_extensions", {}))):
        _disp = "".join(s + ":" for s in selector_parts) if len(selector_parts) > 1 or (msg.parts and msg.parts[0].argument) else selector_parts[0]
        from .codegen_core import CodeGenError as _CGE
        raise _CGE(
            f"no ancestor of '{self.current_class}' has `{_disp}`, so `[super {_disp}]` "
            f"calls nothing (nearest ancestor is '{parent}').",
            getattr(msg, "line", 0) or 0, getattr(msg, "col", 0) or 0,
            hint="call a method the parent actually defines, or define it on the parent")
    cpp_name = self.method_cpp_name(selector_parts)

    # row8: `[super initWithMessage:x]` inside an exception.
    # `initWithMessage:` is the Exception base CONSTRUCTOR (YEET_API_AS), not a
    # method, so `Parent::initWithMessage(x)` was emitted and failed at g++
    # ("'initWithMessage' is not a member of ..."). The base is already
    # constructed by the init's `: Parent("")` chain, so chaining the message is
    # just setting the inherited (public) `message` field — what(), which reads it,
    # follows. Works at any depth without the parent needing a method.
    if (selector_parts == ["initWithMessage"]
            and self.current_class in getattr(self, "_exception_classes", set())):
        _arg = next((p.argument for p in msg.parts if p.argument is not None), None)
        _val = self._gen_arg(_arg) if _arg is not None else '::std::string("")'
        return f"this->message = ::Yeet::Core::yeet_arg_string({_val})"

    # Inside a + method body, super dispatches to the parent metaclass —
    # the + method lives on ParentClass_meta, not on the instance class.
    if (self.current_method_is_class_method
            and parent in self.classes
            and self._class_uses_metaclass(self.classes[parent])
            and self._resolve_class_method(parent, cpp_name)):
        if len(msg.parts) == 1 and msg.parts[0].argument is None:
            return f"{cpp_parent}_meta::{cpp_name}()"
        args = ", ".join(self._gen_arg(p.argument) for p in msg.parts if p.argument)
        return f"{cpp_parent}_meta::{cpp_name}({args})"

    # Unary message: [super describe]
    if len(msg.parts) == 1 and msg.parts[0].argument is None:
        return f"{cpp_parent}::{cpp_name}()"

    # Keyword message: [super fetch:"ball"] or [super greet:x with:y]
    args = ", ".join(self._gen_arg(p.argument) for p in msg.parts if p.argument)
    return f"{cpp_parent}::{cpp_name}({args})"

def _spread_slot_value(self, arg) -> str:
    """A `spread_arg` slot: an array-literal argument's elements become a single
    comma-joined substitution string, so one positional `{N}` lowers them as
    `e0, e1, ...` into the call (positional indexing of the other slots is left
    intact). A non-array argument passes through as its single value — the same
    fallback the former hardcoded format-fusion paths used."""
    if isinstance(arg, ArrayLiteral):
        return ", ".join(self.gen_expr(e) for e in arg.elements)
    return self.gen_expr(arg)

def gen_format_with(self, msg: MessageSend, recv: str) -> str:
    """RETIRED. `formatWith:` now routes declaratively via core.manifest.json
    (String value form, `spread_arg: 0`). Reaching here means that routing did
    not fire — the instance manifest hook should have rendered it."""
    raise CodeGenError(
        "Bandolier: formatWith: reached the retired hardcoded path "
        "(gen_format_with); manifest routing did not fire")

# ------------------------------------------------------------------
# Stdlib method helpers
# ------------------------------------------------------------------
