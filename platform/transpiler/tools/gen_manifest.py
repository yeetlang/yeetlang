#!/usr/bin/env python3
"""
gen_manifest.py — pilot manifest generator (Track B / B-2..B-4).

Reads a module's MARKED C++ header via Clang AST (structure + which decls are
marked), recovers each mark's argument from the decl's own source line, merges
the hand-written <mod>.module.json stub, and emits the manifest. Unmarked ->
not exported (default-hidden).

Handles: YEET_CLASS classes (ptr/value/handle), instance + static methods,
default-ctor init, ctor-with-args (a parameterised constructor, B-5 Geometry),
static template methods with closure args, YEET_API_AS,
enum exports (-> `enums`: a Yeet enum, written Name.Case), properties
(YEET_PROP fields; a marked get_X getter is the no-argument selector X — L2),
(B-4a) receiver-first free functions marked YEET_SELF
(the Core helper shape, e.g. [f sqrt] -> yeet_float_sqrt(f)), (B-4b) value-struct
field readers/setters, (B-4c) per-arg hint marks + a stub `sugar` escape hatch, and
(O-DESC) the /// block above a mark harvested into a `description` (see doc_above).

Lane kinds
--------------------------------------------------------
The one thread-safety assertion a module author makes, as a `///` directive (never a macro —
the class line stays unmarked, O2/R3):

    /// @lane handle          on the class: one owner at a time (moved at a cross-lane capture)
    /// @lane service                       call from anywhere; the C++ locks
    /// @lane data                          an actor, home-laned like a user class
    /// @lane record                        immutable after construction
    /// @lane service         on an instance member of a handle/data class (§6.1): THIS member
                                            is safe from any lane; the class's kind governs the rest

Harvested to `types.<T>.lane_kind` (the class is materialized into `types` if it had no entry —
Invocation) and to `lane_kind` on the member's selector / property entry. The directive line is left
out of every `description`. Refused: a kind that is not one of the four, two directives on one
declaration, a directive on a value/ref-form type, on a field, or on a static member, and a member
override other than `service`. ABSENCE is the contract gate's business (T2 R7.lane): every ptr-form
type must carry a kind (D5, hard error), so no type ships unclassified.

Two more Homelane facts:

    /// @query                on a no-argument const member: a read with no side effect, which
                              codegen evaluates like a field (no ordering wrapper, no hoist). A
                              marked get_X getter is a query without the line (L2).
    /// @blocking             on a member: it parks the calling thread in a syscall (accept, a
                                            handler-less read, waitFor, sleep:, a blocking HTTP
                                            request) → `blocking: true` on the selector entry
    YEET_LANE_CLOSURE(n, pool)              the slot's body always runs on the offload pool (not a
                                            lane) → `lane: background` + `unbound: true`

Return nullability (null-safety, Option A — see docs/yeet_null_safety_design_v0_1.md)
--------------------------------------------------------------------------------------
A nullable return is emitted as `"returns": "T?"` (bandolier splits the `?`; the .yeeti
prints it). The `?` is DERIVED FROM THE C++ TYPE, for every module:
  - `::Yeet::Core::NonNull<T>` return  -> `T`  (non-optional; the compiler-checked claim).
    The call template gets `.shared()` so generated C++ stays shared_ptr-typed.
  - bare `shared_ptr<T>` / `TPtr` return -> `T?` (bare IS the nullable signal).
  - an `optional<T>` return -> `T?` by its type.
  - `vector<shared_ptr<T>>` is `Array`; a value/handle class returned by value is never nullable.
  - `YEET_NULLABLE` is RETIRED and refused wherever it appears.
Every stub must set `"derive_ptr_nullability": true` (passed through to the manifest so a
consumer can see the surface is derived); a stub without it is a generator error — the
unflagged "legacy" mode (bare -> non-optional) was removed once the rollout covered all 34
modules. Rules live in return_type(); fixtures: tests/gen_manifest Yeet.Fixture.Null (the
rules) and Yeet.Fixture.Legacy (the two refusals: no flag; a YEET_NULLABLE mark).

ctor-with-args + YEET_PROP (B-5 Geometry)
-----------------------------------------
A parameterised constructor marked YEET_API_AS("sel:parts:") becomes a static
selector whose call constructs the value directly:

    struct Vec3 {
      YEET_PROP double x = 0.0, y = 0.0, z = 0.0;        // -> properties x/y/z: {recv}.x (Float)
      /// A vector with the given components.
      YEET_API_AS("x:y:z:") Vec3(double x_, double y_, double z_);  // -> [Vec3 x:y:z:]
    };

  * ctor-with-args: YEET_API_AS is REQUIRED (a ctor has no name to derive from).
    value/ref -> `::NS::T({0}, ...)`, ptr/handle -> `make_shared<::NS::T>({0}, ...)`,
    `returns` the type, and `param_types` from the C++ signature (Onevalue phase 6:
    the generated boundary converts each argument by the declared type; before
    phase 6 a ctor-with-args carried none and the C++ overload set coerced).
  * YEET_PROP: a public field surfaced as a dot-access property (`{recv}.<field>`,
    `returns` the field type) in the `properties` table — distinct from YEET_GET,
    which emits a message-send reader *selector* in `routing`. Read own-line like
    YEET_GET/YEET_SET (so a multi-declarator `x, y, z` line marks all three).
    YEET_PROP marks FIELDS only. A method is sent, never read with a dot:
    YEET_PROP on a method is refused, and a marked get_X getter is the
    no-argument selector X ([b count]), with YEET_API_AS naming it otherwise.

Stub `bare_exports` + `emit_types` (B-5 Stream/Timer)
-----------------------------------------------------
Two stub keys for modules whose shape marks can't express on their own:
  * `"bare_exports": ["TimerHandler", ...]` — classes exported with NO Yeet surface
    (no routing/properties/types), appearing in `exports` and the .yeeti as an empty
    class. For abstract handler protocols or polymorphic/marker types that Yeet code
    names or implements but sends no selector to. Class-line marks are forbidden (R0),
    so this is stub-driven; T2 (R0) still requires each to be a real C++ type.
  * `"emit_types": false` — suppress the module's `types` table even when a type has an
    instance/property surface. For a module still half-served by hardcoded codegen
    (Stream today; UI/Theme later) that ships no types table. Default true.

Per-arg hints + sugar (B-4c)
----------------------------
Index marks on a member's line, like YEET_THREAD_CLOSURE(n) — valid on methods and
on YEET_SELF free functions, added to the selector entry:
    YEET_AS_STRING(n)      coerce arg n to String        -> "as_string": [n, ...]
    (as_double is DERIVED from a `double` parameter type; YEET_AS_DOUBLE(n) and
     YEET_HANDLER_SELF(n) / "self_args" are RETIRED and refused — marks audit, :
     a mark may only say what the type cannot.)
    YEET_SPREAD(n)         arg n is an array spread into the call -> "spread_arg": n

Some shapes cannot be derived from C++ marks at all — generic container factories
(`::std::vector<{0}>()`, `YeetSet<{0}>`, `YeetMap<{0},{1}>` with `type_args`), the
`const_cast` subscript setters, and every `Array` selector (Array is raw std::vector,
there is no class to mark). For these the stub supplies a `sugar` array of routing
groups that are merged verbatim (receiver types added to `exports`); the author owns
their correctness. With marks + sugar, every shape in a module is now expressible.

YEET_GET / YEET_SET (B-4b)
--------------------------
Public fields of a value struct, surfaced as message-send selectors (the UI
`Style` / Theme `ComponentStyle` shape):

    struct Style {
      YEET_SET ::std::string backgroundColor = ...;   // -> [s setBackgroundColor:c]  ({recv}.backgroundColor = {0}, {recv})
    };
    class ComponentStyle { public:
      YEET_GET ::std::string textColor = ...;          // -> [c textColor]              {recv}.textColor
    };

  * `YEET_GET` → a reader selector named after the field: `{recv}.<field>`, `returns` the field type.
  * `YEET_SET` → a chainable setter `set<Field>:` → `({recv}.<field> = {0}, {recv})` (no
    `returns`/`param_types`, matching the committed shape); the C++ field name is capitalized.
  * both may be marked on one field. A class is exported if it has *any* marked member or field.
  * a value-form type's `init` (a marked default ctor) lowers to `::NS::Type{}` (aggregate), not
    `make_shared`. Ptr/handle `init` is unchanged.
  NOTE: UI and Theme ship **empty `types` tables** today (those modules are mid-migration from
  hardcoded codegen), so a byte-identical Style/ComponentStyle regen also needs that reconciled at
  UI/Theme rollout — it is not a value-struct rule (the 18 other value types all carry a `types`
  entry, which this generator emits normally).

YEET_SELF (B-4a)
----------------
A namespace-scope free function whose FIRST parameter is the Yeet receiver:

    /// Square root.
    YEET_API_AS("sqrt") YEET_SELF
    double yeet_float_sqrt(double x);              // -> [Float sqrt]

    YEET_API_AS("pow:") YEET_SELF
    double yeet_float_pow(double base, double e);  // -> [Float pow:]

  * receiver_type is deduced from the first parameter's type (double -> Float);
  * YEET_API_AS is REQUIRED (the C++ name never equals the selector) — no guess;
  * the remaining parameters are the selector's args ({0}, {1}, ...);
  * call template is ::NS::<fn>({recv}[, {0}...]) — a full-expression template
    bandolier renders verbatim (it sees {recv});
  * a primitive receiver (Float/Int/String/...) is added to `exports` but gets
    NO `types` entry (primitives have no C++ class); the receiver_form comes from
    the stub `forms` (default "value").
  Template free functions (Array/Set/Map element helpers) are NOT handled here.

Usage: python3 gen_manifest.py <repo_root> <Module.Namespace>
"""
import json, os, re, sys, subprocess, glob

sys.path.insert(0, os.path.dirname(os.path.dirname(os.path.abspath(__file__))))   # platform/transpiler
import platform_dirs  # noqa: E402  — the one list of platform modules (module selection design §3.10)

ROOT, NS_DOT = sys.argv[1], sys.argv[2]

# every refusal is recorded; main exits 2 when any occurred, so a
# refused declaration FAILS the generator (and O6 / the gate) instead of silently vanishing from
# the manifest — before, every `refuse:` but the nullability flag left exit 0.
# Keywords the parser accepts as a no-argument selector (see the keyword check at the end of main).
SELECTOR_KEYWORDS = frozenset({"init", "repeat"})

REFUSALS = []
def refuse_line(msg):
    REFUSALS.append(msg)
    sys.stderr.write("refuse: " + msg + "\n")
MODULES = os.path.join(ROOT, "platform/modules")
EXT = os.path.join(MODULES, NS_DOT, "extern")
NS = NS_DOT.replace(".", "::")
NSQ = "::" + NS

# every PRESENT module's headers (a generator over the tree's source; module selection design §3.10)
INCLUDE_DIRS = [os.path.join(r, "extern") for r in platform_dirs.present_roots(os.path.join(ROOT, "platform"))]
INCLUDE_DIRS += [os.path.join(ROOT, "platform/vendor"), os.path.join(ROOT, "platform/vendor/stb")]
# Externally-installed libs (Blend2D) aren't under platform/: the AST parse must see the SAME
# includes as the real build (yeetp.py `_blend2d_build_flags`), or blend2d.h's angled
# `<blend2d/core/...>` includes fail and clang's error-recovery SILENTLY degrades types — e.g. a
# `const std::vector<int64_t>&` param collapses to `const int&`, so param_types mis-emit "Int"
# instead of "Array" (seen on RenderContext fillPoly:/drawPoly: when Blend2D installs its headers
# under `/usr/local/include/blend2d/blend2d/`). Add the directory that CONTAINS blend2d.h so
# `<blend2d/...>` resolves, wherever it is installed. Mirrors the build's own blend2d glob.
for _b2d in (glob.glob("/usr/local/include/blend2d/blend2d.h")
             + glob.glob("/usr/include/blend2d/blend2d.h")):
    _b2d_dir = os.path.dirname(_b2d)
    if _b2d_dir not in INCLUDE_DIRS:
        INCLUDE_DIRS.append(_b2d_dir)

_PRIMITIVES = {"Int", "Float", "Bool", "String", "Bytes", "Array", "Map", "Set", "Object"}

# (Homelane, HOMELANE-design §6 / D4) the one assertion a module author makes about a native type's
# thread-safety, as a `///` directive on the class (and, for `service`, on a member of a `handle` or
# `data` class — §6.1). A doc line, not a macro: the class line itself stays unmarked (O2: name
# scanners read `class <Name>` literally, and R3 forbids leaked macros). Harvested to
# `types.<T>.lane_kind` and `routing[].selectors[].lane_kind` / `properties.<T>.<p>.lane_kind`.
_LANE_KINDS = ("handle", "service", "data", "record")
_LANE_LINE = re.compile(r'^@lane\s+(\S+)\s*$')
# `/// @blocking` on a member: the call parks the thread in a syscall.
_BLOCKING_LINE = re.compile(r'^@blocking\s*$')
# `/// @query` on a member: a no-argument const read with no side effect. A
# marked get_X getter is one without saying so; a plain-named method says so with this line.
_QUERY_LINE = re.compile(r'^@query\s*$')
# (Homelane D21) `/// @copyable <method>` on a native class: it has a deep value copy (the named
# C++ method, e.g. yeet_deep_copy) so a `copy` capture may clone it into the body. Harvested to
# `copyable: "<method>"` on the type entry.
_COPYABLE_LINE = re.compile(r'^@copyable\s+(\S+)\s*$')
_LANE_MEMBER_KINDS = ("service",)      # §6.1: the only member-level override

_BASE = {'void':'void','bool':'Bool','int':'Int','int64_t':'Int','long':'Int','long long':'Int',
         'size_t':'Int','uint64_t':'Int','int32_t':'Int','double':'Float','float':'Float'}
# A std::vector of a narrow scalar has NO Yeet type: Yeet's Int is
# int64_t and Float is double, so an Array#Int is std::vector<int64_t> and nothing Yeet code builds
# is a std::vector<uint8_t> / <int16_t> / <float>. Mapping one to "Array" (as every vector<> was)
# typed the selector, compiled every C++ test, and left it unusable from Yeet. Contract v1.1 §1.3
# ("Values"): Bytes is ::Yeet::Core::Bytes. So these are refused, with the fix in the message.
_NARROW_VECTOR = re.compile(r'vector<\s*(?:std::)?(u?int(?:8|16|32)_t|(?:un)?signed\s+char|char|'
                            r'(?:unsigned\s+)?short|unsigned(?:\s+int)?|int|float|wchar_t|'
                            r'char(?:8|16|32)_t|byte)\s*(?:,|>)')
def map_type(q):
    if q is None: return None
    t = re.sub(r'\bconst\b','',q).replace('&','').strip(); t = re.sub(r'\s+',' ',t).lstrip(':')
    if 'basic_string<char' in t or t in ('std::string','string'): return 'String'
    if t in _BASE: return _BASE[t]
    m_narrow = _NARROW_VECTOR.search(t)
    if m_narrow:
        el = m_narrow.group(1)
        refuse_line(f"`{q.strip()}` at the Yeet boundary has no Yeet type: Yeet code cannot build a "
                    f"std::vector<{el}> (an Array#Int is std::vector<int64_t>), so the selector would be "
                    f"unusable from Yeet. Byte data (file or network contents, packets, S16LE PCM) is "
                    f"::Yeet::Core::Bytes; numbers are std::vector<int64_t> (Array#Int) or "
                    f"std::vector<double> (Array#Float). Contract v1.1 §1.3, \"Values\".")
        return 'Array'
    if 'vector<' in t: return 'Array'   # before shared_ptr: a vector<shared_ptr<T>> is an Array, not a T
    m = re.search(r'shared_ptr<\s*(.+?)\s*>', t)
    if m: return re.sub(r'Ptr$','', m.group(1).strip().lstrip(':').split('::')[-1]) or None
    if any(x in t for x in ('std::any','function<','std::map','unordered','std::set','*')): return None
    if '<' not in t and '(' not in t:
        n = re.sub(r'Ptr$','', t.split('::')[-1])
        if re.match(r'^[A-Z][A-Za-z0-9_]+$', n): return n   # 2+ chars; single-letter = template param
    return None
def ret_of(qt):
    i = qt.find('(')    # first paren opens the parameter list; the return type is everything before
    return (qt[:i] if i>=0 else qt).strip()   # (handles "T &()" with no space, e.g. a reference return)
def unwrap_nonnull(qt):
    """(null-safety A) The inner T of a Core NonNull<T> return, or None when qt is not one.
    Clang prints the return type qualified (`Yeet::Core::NonNull<Yeet::Database::SQLite::DB>`),
    so the match is on the trailing `NonNull<...>` form; the inner type is mapped like any
    other (a class name, or — tolerated — a shared_ptr<T>, which maps to the same T)."""
    if not qt: return None
    t = re.sub(r'\bconst\b','',qt).replace('&','').strip()
    m = re.search(r'(?:^|::|\s)NonNull<\s*(.+)\s*>\s*$', t)
    return m.group(1).strip() if m else None
def is_ptr_return(qt):
    """(null-safety A) True when a C++ return type is a bare reference-object pointer — a
    `shared_ptr<T>` or a `TPtr` alias of one — i.e. a return that is legally null. A
    `vector<shared_ptr<T>>` is an Array (never null), an `optional<T>` is a value optional
    (its own path), a value/handle class returned by value cannot be null: none of those."""
    if not qt: return False
    t = re.sub(r'\bconst\b','',qt).replace('&','').strip(); t = re.sub(r'\s+',' ',t).lstrip(':')
    if 'vector<' in t or 'optional<' in t or 'function<' in t or '*' in t: return False
    if 'shared_ptr<' in t: return True
    n = t.split('::')[-1]
    return '<' not in t and n.endswith('Ptr') and len(n) > 3 and n[0].isupper()
def return_type(ret_qt, win, refuse):
    """(null-safety A) The Yeet `returns` type of a native return, and whether it was a
    NonNull<T> (so the call template appends `.shared()`). One place for the nullability
    rules, shared by methods, property accessors and YEET_SELF free functions:
      * NonNull<T>          -> non-optional `T` (the compiler-checked claim);
      * bare shared_ptr<T>  -> `T?` (bare IS the nullable signal — the only one);
      * YEET_OPTIONAL       -> the optional<T>'s value type, as `T?` (value path);
      * vector<>, value/handle-by-value, scalars -> never nullable.
    `YEET_NULLABLE` is retired: every module derives its nullability from the C++ type, so
    the label is refused wherever it appears (`refuse(msg)` -> (None, ...)).
    Returns (rt, is_nonnull); rt is None when refused."""
    if re.search(r'\bYEET_NULLABLE\b', win):
        refuse("YEET_NULLABLE is retired — nullability comes from the C++ type: a bare shared_ptr "
               "return is T?, a ::Yeet::Core::NonNull<T> return is T; remove the mark")
        return (None, unwrap_nonnull(ret_qt) is not None)
    nn = unwrap_nonnull(ret_qt)
    if nn is not None:
        return (map_type(nn), True)
    if re.search(r'\bYEET_OPTIONAL\b', win):
        # retired: a std::optional<T> return already says T and nullable,
        # so the mark repeated the type — "a mark may only say what the type cannot".
        refuse("YEET_OPTIONAL is retired — an optional<T> return is T? by its type; remove the mark")
        return (None, False)
    _ret_nullable = False
    if is_optional_return(ret_qt):
        ret_qt = unwrap_optional(ret_qt)   # value optional<T> -> T...
        _ret_nullable = True               # ...but the Yeet return is T?
    elif is_ptr_return(ret_qt):
        _ret_nullable = True               # a bare pointer return IS nullable
    rt = map_type(ret_qt)
    if _ret_nullable and rt and rt != "void":
        rt = rt + "?"
    return (rt, False)
def is_optional_return(qt):
    """A std::optional<T> return."""
    return bool(re.search(r'\boptional<\s*.+\s*>\s*$', (qt or '').strip()))
def unwrap_optional(qt):
    """The inner T of a std::optional<T> (else qt unchanged): the Yeet return is `T?`."""
    m = re.search(r'optional<\s*(.+)\s*>\s*$', qt.strip()) if qt else None
    return m.group(1).strip() if m else qt
def type_cpp(cls, form):
    """The C++ type a `types` entry records for a Yeet type of the given form: a `ptr` is a
    shared_ptr, a `ref` adds `&`, and a `value` or `handle` is the bare class. A handle IS a value
    — a Core::NativeHandle subclass that refcounts its native resource internally and is passed by
    value (no operator->), so it is the bare type, not a shared_ptr, and its instance sends are bare
    (receiver supplied by codegen), exactly like a value."""
    if form == "ptr":  return f"::std::shared_ptr<{NSQ}::{cls}>"
    if form == "ref":  return f"{NSQ}::{cls}&"
    return f"{NSQ}::{cls}"
def closure_of(qt):
    """A std::function<Ret(Arg)> parameter -> (True, Yeet type of its single Arg, or None for a
    void()/unmappable Arg). Anything else -> (False, None). Tested BEFORE map_type in the param
    loop: a shared_ptr nested in a handler signature (onConnection: function<void(shared_ptr<
    Socket>)>) must be read as a closure carrying a Socket, not mis-resolved by map_type's
    shared_ptr rule to a plain Socket param. The inner Arg is mapped like any other type."""
    if not qt or 'function<' not in qt: return (False, None)
    m = re.search(r'function<\s*[^(]*\((.*)\)\s*>\s*$', qt.strip())   # the handler's argument list
    inner = m.group(1).strip() if m else ""
    return (True, map_type(inner) if inner else None)
def closure_takes_nothing(qt):
    """True when `qt` is a std::function<Ret()> — a handler that is called with no argument.
    (: such a slot says so — `no_payload` — and the compiler refuses a closure that binds
    a parameter there; it used to reach g++ as "cannot convert '<lambda(UIEvent)>' to
    'std::function<void()>'".)"""
    if not qt or 'function<' not in qt: return False
    m = re.search(r'function<\s*[^(]*\((.*)\)\s*>\s*$', qt.strip())
    return bool(m) and m.group(1).strip() in ("", "void")
def with_elem(pe, qt):
    """Add `element_type` to a property entry whose C++ type is a std::vector<T> with a mappable
    T, so an Array property keeps its element type (HTTPResponse.headers -> Array#String in the
    .yeeti). Applied to PROPERTIES only: selectors are left as-is, matching the committed
    hand-authored manifests (OS's many Array selectors have no element_type and must stay so)."""
    if pe.get("returns") == "Array":
        t = re.sub(r'\bconst\b','', qt or '').replace('&','').strip()
        m = re.search(r'vector<\s*(.+?)\s*>\s*$', t)
        if m:
            el = map_type(m.group(1).strip())
            if el: pe["element_type"] = el
    return pe
def snake_to_camel(s):
    if not s: return s or "_"
    p = s.split('_'); return p[0] + ''.join(x[:1].upper()+x[1:] for x in p[1:] if x)
def lower_first(s): return (s[:1].lower()+s[1:]) if s else s
def find_int(n):
    if isinstance(n, dict):
        v = n.get("value")
        if v is not None and str(v).lstrip('-').isdigit(): return int(v)
        for c in n.get("inner", []):
            r = find_int(c)
            if r is not None: return r
    return None
def hint_fields(win, nargs, params=None, refuse=None):
    """(B-4c) per-arg marshalling hints: YEET_AS_STRING(n) collects a sorted index list (a
    semantic coercion the type cannot say); YEET_SPREAD(n) is a single index. Indices out of
    range for the selector's args are dropped. `as_double` is DERIVED:
    every parameter whose C++ type is `double` gets it — the type already says so — and
    YEET_AS_DOUBLE(n) is refused; YEET_HANDLER_SELF(n) / `self_args` are retired outright: a
    `self` argument to any object slot is a shared owner in codegen since the Lighthouse fix."""
    out = {}
    def idxs(macro): return sorted({int(x) for x in re.findall(macro+r'\((\d+)\)', win) if 0 <= int(x) < nargs})
    v = idxs("YEET_AS_STRING")
    if v: out["as_string"] = v
    for retired, why in (("YEET_AS_DOUBLE", "as_double is derived from a `double` parameter type"),
                         ("YEET_HANDLER_SELF", "a `self` argument to an object slot is a shared owner by codegen rule")):
        if re.search(r'\b' + retired + r'\(', win) and refuse:
            refuse(f"{retired} is retired — {why}; remove the mark")
    if params:
        dbl = sorted(i for i, (_, pt) in enumerate(params)
                     if pt and re.sub(r'\bconst\b|&', '', pt).strip() == 'double')
        if dbl: out["as_double"] = dbl
    sp = re.search(r'YEET_SPREAD\((\d+)\)', win)
    if sp and 0 <= int(sp.group(1)) < nargs: out["spread_arg"] = int(sp.group(1))
    return out
def apply_hints(entry, win, nargs, params=None, refuse=None):
    """Add B-4c hint fields to `entry`, and blank the param_type of a spread_arg slot (that
    arg isn't a plain typed value — the enricher skips it). as_string/as_double keep their
    param_type (they coerce an already-typed arg)."""
    h = hint_fields(win, nargs, params, refuse)
    entry.update(h)
    blanks = ([h["spread_arg"]] if "spread_arg" in h else [])
    if blanks and "param_types" in entry:
        pt = list(entry["param_types"])
        for i in blanks:
            if 0 <= i < len(pt): pt[i] = None
        if any(x is not None for x in pt): entry["param_types"] = pt
        else: del entry["param_types"]

_YEET_BUILTIN_OWNERS = {"Array", "Map", "Set", "Bytes", "String", "Int", "Float", "Bool", "Entry"}
def check_stub_keys(stub, routing, flines, exports=()):
    """ The stub's hand-written routing (`sugar`) is a second source of
    truth the AST never sees; these checks make it answer to what the generator CAN see:
      * every per-slot key (closure_args, as_string, as_double, type_args, spread_arg) names a slot
        the selector's `call` template actually has (a `{N}` placeholder);
      * `self_args` is retired (refused);
      * a closure slot's `owner` / `owner_pending` names a Yeet type (this module's export, a Core
        collection, or a class any included header declares) and a `callback_class.base` names a real
        C++ class or struct declared in this module's header or one it includes (searched textually
        across the include dirs — the AST dump is filtered to this module's namespace).
    Each failure is a refusal (the generator exits 2)."""
    known_classes = None
    def class_exists(name):
        nonlocal known_classes
        if known_classes is None:
            known_classes = set()
            for d in INCLUDE_DIRS:
                for h in glob.glob(os.path.join(d, "*.h")) + glob.glob(os.path.join(d, "*.hpp")):
                    try:
                        for m_ in re.finditer(r'\b(?:class|struct)\s+([A-Za-z_]\w*)\s*(?:final\s*)?[:{]', open(h).read()):
                            known_classes.add(m_.group(1))
                    except OSError:
                        pass
        return name.split("::")[-1] in known_classes
    for grp in stub.get("sugar", []):
        rt = grp.get("receiver_type", "?")
        for sel in grp.get("selectors", []):
            name = f"sugar {rt} {sel.get('selector', '?')}"
            call = sel.get("call") or ""
            slots = {int(x) for x in re.findall(r'\{(\d+)\}', call)}
            if "self_args" in sel:
                refuse_line(f"{name}: `self_args` is retired — a `self` argument to an object slot is a "
                            f"shared owner by codegen rule; remove the key")
            for key in ("as_string", "as_double", "type_args"):
                for i in sel.get(key) or []:
                    if int(i) not in slots:
                        refuse_line(f"{name}: {key} names slot {i}, but the call template has no {{{i}}}")
            if "spread_arg" in sel and int(sel["spread_arg"]) not in slots:
                refuse_line(f"{name}: spread_arg names slot {sel['spread_arg']}, but the call template has no {{{sel['spread_arg']}}}")
            for i, ca in (sel.get("closure_args") or {}).items():
                if int(i) not in slots:
                    refuse_line(f"{name}: closure_args slot {i} has no {{{i}}} in the call template")
                for key in ("owner", "owner_pending"):
                    o = ca.get(key)
                    if o and not (o in exports or o in _YEET_BUILTIN_OWNERS or class_exists(o)):
                        refuse_line(f"{name}: closure slot {i} {key} '{o}' is neither an export of this module, "
                                    f"a Core collection, nor a class any included header declares")
                cb = ca.get("callback_class")
                if cb and cb.get("base") and not class_exists(cb["base"]):
                    refuse_line(f"{name}: closure slot {i} callback_class.base '{cb['base']}' is not a class any included header declares")

def clang_json(header):
    inc = [x for d in INCLUDE_DIRS for x in ("-I", d)]
    cmd = ["clang++","-std=c++17","-x","c++","-ferror-limit=0","-fsyntax-only","-DYEET_GENERATING",
           "-Xclang","-ast-dump=json","-Xclang","-ast-dump-filter="+NS, *inc, header]
    raw = subprocess.run(cmd, capture_output=True, text=True).stdout
    objs, dec, i = [], json.JSONDecoder(), 0
    while i < len(raw):
        while i < len(raw) and raw[i] in ' \n\t\r': i += 1
        if i >= len(raw): break
        try: o, i = dec.raw_decode(raw, i); objs.append(o)
        except Exception: break
    return objs

def resolve_lines(node, st):
    # Track BOTH line and file: clang emits `file` on a loc only when it changes (e.g. crossing into an
    # #included header), so like `line` it cascades. A multi-file module (UI: ui.h includes widgets.h)
    # has decls whose `_line` indexes a DIFFERENT file than cpp.header — doc_above/marks_at use `_file`
    # to read the right source. Single-file modules see every decl's `_file` == cpp.header (no change).
    loc = node.get("loc") or {}
    if isinstance(loc, dict):
        if loc.get("file"): st["file"] = loc["file"]
        if loc.get("line"): st["line"] = loc["line"]
    node["_line"] = st.get("line")
    node["_file"] = st.get("file")
    for c in node.get("inner", []): resolve_lines(c, st)

def has_mark(node):
    return any(c.get("kind") == "AnnotateAttr" for c in node.get("inner", []))

def leaf_ns(objs):
    segs = NS.split("::"); leaf = segs[-1]
    def walk(n, s):
        if not s: return [n]
        out=[]
        for c in n.get("inner",[]):
            if c.get("kind")=="NamespaceDecl" and c.get("name")==s[0]: out+=walk(c,s[1:])
        return out
    res=[]
    for o in objs:
        if o.get("kind")=="NamespaceDecl" and o.get("name")==leaf: res.append(o)
        elif o.get("kind")=="NamespaceDecl" and o.get("name")==segs[0]: res+=walk(o,segs[1:])
    return res

# resolution refusal. map_type checks that a C++ type HAS a Yeet mapping;
# it does not check that the mapped NAME resolves to a real type on the other side of the
# fence. Both class-returning branches do `.split('::')[-1]`, so a private, renamed, or
# undeclared-dependency type yields a confident name that resolves to nothing — caught, if
# ever, only when some Yeet program happens to use that surface (the T1 pattern, one level
# up). This pass verifies every Yeet type a module's public surface names resolves to an
# authorized type: a primitive, a type this module exports, or a type exported by a declared
# dependency (transitively). Mismatches are refused here, at the boundary.
_B2_PRIMS = _PRIMITIVES | {"void"}
# the manifest fields that carry a Yeet (not C++) type name; a C++-internal value is
# ::-qualified and fails the bare-identifier regex below, so it is skipped automatically.
_B2_TYPE_KEYS = {"param_types", "returns", "return", "element_type", "type", "type_args",
                 "key_type", "value_type", "receiver", "payload_types", "param_type",
                 "owner", "self_type"}
_B2_NAME = re.compile(r"^[A-Z][A-Za-z0-9_]+$")

def _b2_exported_names(mm):
    s = set(mm.get("exports") or []) | set((mm.get("types") or {}).keys())
    en = mm.get("enums")
    if isinstance(en, dict):
        s |= set(en.keys())
    elif isinstance(en, list):
        s |= {(e if isinstance(e, str) else e.get("name", "")) for e in en}
    return {n for n in s if n}

def _b2_committed_index():
    """(module_name -> manifest, lib_name -> module_name) over the committed platform
    manifests — the source of truth for a dependency's exports (its own regen checks it
    matches its headers)."""
    by_mod, lib2mod = {}, {}
    for d in [os.path.basename(r) for r in platform_dirs.present_roots(os.path.join(ROOT, "platform"))]:
        mdir = os.path.join(MODULES, d, "extern", "manifests")
        if not os.path.isdir(mdir):
            continue
        for p in glob.glob(os.path.join(mdir, "*.manifest.json")):
            try:
                mm = json.load(open(p))
            except Exception:
                continue
            name = mm.get("module") or mm.get("path")
            if not name:
                continue
            by_mod[name] = mm
            lib = (mm.get("cpp") or {}).get("lib")
            if lib:
                lib2mod[lib] = name
    return by_mod, lib2mod

def _check_type_resolution(manifest):
    by_mod, lib2mod = _b2_committed_index()
    this = manifest.get("module") or NS_DOT
    # own names from the freshly generated manifest (not the committed copy being replaced)
    authorized = set(_B2_PRIMS) | _b2_exported_names(manifest)
    # transitive declared-dependency closure (dependencies are LIBRARY names, e.g.
    # yeet_graphics_bitmap, mapped back to their module via each manifest's cpp.lib)
    seen, frontier, incomplete = {this}, [manifest], False
    while frontier:
        mm = frontier.pop()
        for dep_lib in ((mm.get("build") or {}).get("dependencies") or []):
            dep_mod = lib2mod.get(dep_lib)
            dmm = by_mod.get(dep_mod) if dep_mod else None
            if dmm is None:
                incomplete = True   # a dependency we can't read (e.g. a third-party wad dep)
                continue
            if dep_mod not in seen:
                seen.add(dep_mod)
                authorized |= _b2_exported_names(dmm)
                frontier.append(dmm)
    # collect the distinct unresolved names (dedup: a type used N times refuses once)
    unresolved = {}
    def walk(node):
        if isinstance(node, dict):
            for k, v in node.items():
                if k in _B2_TYPE_KEYS:
                    for x in (v if isinstance(v, list) else [v]):
                        if not isinstance(x, str):
                            continue
                        base = x.strip().rstrip("?").split("#")[0].strip()
                        if base and _B2_NAME.match(base) and base not in authorized:
                            unresolved.setdefault(base, x)
                walk(v)
        elif isinstance(node, list):
            for x in node:
                walk(x)
    walk(manifest)
    if unresolved and incomplete:
        # the authorized set is incomplete (a dependency's manifest wasn't readable), so a
        # "miss" may be a false negative — don't refuse on partial information; note it.
        sys.stderr.write(f"note: {this}: type resolution skipped — a declared dependency's "
                         f"manifest was not readable, so the authorized-type set is incomplete.\n")
        return
    for base, example in sorted(unresolved.items()):
        refuse_line(
            f"the surface names type `{base}` (in `{example}`), which no authorized Yeet type "
            f"provides: it is not a primitive, not exported by {this}, and not exported by any "
            f"declared dependency. Export the type, add its module to this module's "
            f"build.dependencies, or correct the name.")

def main():
    stub = json.load(open(glob.glob(os.path.join(EXT, "*.module.json"))[0]))
    forms = stub.get("forms", {})                 # per-type value/ptr/handle (C++ can't always show it)
    releases = stub.get("release", {})             # (B-Serial, R5) per-handle-type C release function
    serialized_types = set(stub.get("serialized", []))  # (Step C, S9) registry types that are serialized
                                                   # objects (home lane + mailbox). Stub-driven, never a
                                                   # class-line mark (R0); emitted as `types.<T>.serialized`.
    enum_exports = set(stub.get("enums", []))      # enums to surface as Yeet enums (manifest.enums; Name.Case)
    # (null-safety A) every module derives its return nullability from the C++ type: a bare
    # shared_ptr return projects as `T?`, only a Core NonNull<T> return as `T`. The stub flag
    # records that (and is passed through to the manifest for consumers); since the rollout
    # finished there is no legacy mode left, so a stub WITHOUT the flag is an error, not a mode.
    if stub.get("derive_ptr_nullability") is not True:
        sys.stderr.write(f"error: {NS_DOT}: the stub does not set \"derive_ptr_nullability\": true. Every module's "
                         "return nullability is derived from its C++ types (null-safety A); the legacy "
                         "unflagged mode was retired after the rollout. Add the flag to the stub.\n")
        sys.exit(2)
    header = os.path.join(EXT, stub["cpp"]["header"])
    _main_header = header
    _src_cache = {}
    def _flines(f):
        f = f or _main_header
        if f not in _src_cache:
            try: _src_cache[f] = open(f).read().splitlines()
            except OSError: _src_cache[f] = []
        return _src_cache[f]
    def marks_at(line, file=None):
        # The mark window for a decl: its own line plus the contiguous attribute/template lines
        # directly above it, stopping at a comment, a blank line, or the end of the PREVIOUS decl
        # (a line whose CODE ends in ; { or }). A fixed N-line window bleeds a neighbour's
        # YEET_API_AS/hint onto an adjacent marked decl — e.g. readRange picking up setByteAt's
        # `setByte:at:`. The terminator test ignores a trailing `// line comment`, so a previous
        # decl written `void f();   // note` still stops the walk (OS has many such lines, and
        # without this the window bled upward across several methods into their marks).
        src = _flines(file)
        if not line or line > len(src): return ""
        out = [src[line-1]]                               # the decl's own line (1-indexed `line`)
        i = line - 2
        while i >= 0:
            s = src[i].strip()
            code = s.split("//", 1)[0].rstrip()           # the code, without a trailing line comment
            if (not s) or s.startswith("//") or code.endswith((";", "{", "}")):
                break
            out.append(src[i]); i -= 1                    # an attribute/template line for THIS decl
        return " ".join(out)
    def _doc_block(line, file=None):
        """The contiguous `///` lines above a declaration (top to bottom), after walking up past the
        decl's own attribute/template/blank lines. [] when there is none."""
        src = _flines(file)
        if not line or line > len(src): return []
        i = line - 2                                   # 0-indexed line directly above the decl
        while i >= 0:
            s = src[i].strip()
            if s == "" or s.startswith("YEET_") or s.startswith("template") or s.startswith("[["):
                i -= 1; continue
            break
        doc = []
        while i >= 0 and src[i].strip().startswith("///"):
            doc.append(src[i].strip()[3:].strip()); i -= 1
        return list(reversed(doc))
    def doc_above(line, file=None):
        """(O-DESC) the contiguous `///` block above a member's declaration, joined into one string.
        Walks up past the decl's own attribute/template/blank lines first (so a `///` above a
        multi-line-marked member is still found), then collects the `///` run. Only `///` is harvested
        — a plain `//` note is ignored. Returns None when there is no `///` doc. By convention the prose
        describes behaviour, never the signature/params/types (those are derived and self-update).
        (Homelane) a `/// @lane …` line in the block is a directive, not prose: it is left out of the
        description and read by lane_above()."""
        doc = [d for d in _doc_block(line, file)
               if not _LANE_LINE.match(d) and not _BLOCKING_LINE.match(d) and not _COPYABLE_LINE.match(d)
               and not _QUERY_LINE.match(d)]
        return " ".join(doc).strip() or None
    def copyable_above(line, file=None, what=""):
        """(Homelane D21) the C++ deep-copy method named by `/// @copyable <method>` in the block above
        a class, or None. The author's assertion that the type has an independent value copy, so a
        `copy` capture may clone it. More than one directive is a refusal."""
        found = [m_.group(1) for d in _doc_block(line, file) if (m_ := _COPYABLE_LINE.match(d))]
        if len(found) > 1:
            refuse_line(f"{what}: more than one `@copyable` directive; a class names one copy method")
            return None
        return found[0] if found else None
    def blocking_above(line, file=None):
        """ whether the `///` block above a member carries `/// @blocking`: the
        module author's assertion that the member parks the calling thread in a syscall (accept, a
        read with no handler, waitFor, sleep:, a blocking HTTP request). Harvested to `blocking: true`
        on the selector entry; the compiler refuses the call from lane code in a program with
        cross-lane bodies (HOMELANE-design §3.4 H6)."""
        return any(_BLOCKING_LINE.match(d) for d in _doc_block(line, file))
    def query_above(line, file=None):
        """(L2) whether the `///` block above a member carries `/// @query`."""
        return any(_QUERY_LINE.match(d) for d in _doc_block(line, file))
    def lane_above(line, file=None, what=""):
        """(Homelane, HOMELANE-design §6) the `/// @lane handle|service|data|record` directive in the
        `///` block above a declaration — the module author's assertion about the C++ that the compiler
        cannot read: how an instance behaves when it crosses a lane. Returns the kind, or None when the
        block carries no directive. Two directives, or a word that is not one of the four, is a refusal
        (the manifest is not written). `what` names the declaration in the refusal."""
        found = []
        for d in _doc_block(line, file):
            m_ = _LANE_LINE.match(d)
            if not m_: continue
            kind = m_.group(1)
            if kind not in _LANE_KINDS:
                refuse_line(f"{what}: `@lane {kind}` is not a lane kind — write one of "
                            f"{', '.join(_LANE_KINDS)} (HOMELANE-design §6)")
                continue
            found.append(kind)
        if len(found) > 1:
            refuse_line(f"{what}: more than one `@lane` directive ({', '.join(found)}); a declaration has one lane kind")
            return None
        return found[0] if found else None
    objs = clang_json(header)
    for o in objs: resolve_lines(o, {"line": None, "file": None})

    # (O-DESC, sugar) A sugar selector routes directly to a backing C++ free function, static
    # method, or instance method named in its `call` template — it has no `///` site of its own.
    # Harvest every namespace free function's and class method's `///` here so the sugar loop can
    # attach the backing declaration's doc as the selector description, keeping the description
    # single-sourced from C++ (verify_docs still finds it verbatim in the header). fn_docs is keyed
    # by function name; meth_docs by (class, method) — a Yeet-prefixed container (YeetSet/YeetMap)
    # is also keyed under its de-prefixed Yeet name (Set/Map) so a sugar group's receiver_type
    # resolves. Author-supplied descriptions on a sugar selector always win (never overwritten).
    fn_docs, meth_docs = {}, {}
    # class_docs: the `///` above a `class/struct T` — used to document a factory sugar selector
    # (`make_shared<T>()` / an IIFE building one) that has no per-selector C++ site of its own.
    # member_docs: the `///` on a static constant or an enum constant, keyed (owner, name) — used to
    # document a no-paren `Class::member` sugar call (Math::pi, UIEventType::Click). Both keep the
    # description single-sourced from the header (verify_docs still finds it verbatim).
    class_docs, member_docs = {}, {}
    def _collect_methods(rec):
        cname = rec.get("name")
        if not cname: return
        names = {cname}
        if cname.startswith("Yeet") and len(cname) > 4: names.add(cname[4:])
        cdoc = doc_above(rec.get("_line"), rec.get("_file"))      # the class's own /// (factory doc)
        if cdoc:
            for nm in names: class_docs.setdefault(nm, cdoc)
        for mem in rec.get("inner", []):
            k = mem.get("kind"); fd = mem
            if k in ("FieldDecl", "VarDecl"):                     # static constant (Math::pi): member doc
                fn = mem.get("name")
                md = doc_above(mem.get("_line"), mem.get("_file"))
                if fn and md:
                    for nm in names: member_docs.setdefault((nm, fn), md)
                continue
            if k == "FunctionTemplateDecl":                   # a templated member (DataTree::traverse)
                fd = next((c for c in mem.get("inner", []) if c.get("kind") in ("CXXMethodDecl", "CXXConstructorDecl")), None)
                if fd is None: continue
            elif k not in ("CXXMethodDecl", "CXXConstructorDecl"): continue
            if fd.get("isImplicit"): continue
            mn = fd.get("name")
            if not mn: continue
            dd = doc_above(fd.get("_line"), fd.get("_file"))
            if not dd: continue
            for nm in names: meth_docs.setdefault((nm, mn), dd)
    for ns in leaf_ns(objs):
        for d in ns.get("inner", []):
            k = d.get("kind")
            if k == "FunctionDecl" and not d.get("isImplicit"):
                nm = d.get("name")
                if nm and nm not in fn_docs:
                    dd = doc_above(d.get("_line"), d.get("_file"))
                    if dd: fn_docs[nm] = dd
            elif k == "FunctionTemplateDecl":                  # a templated free fn (yeet_array_map, yeet_format)
                fd = next((c for c in d.get("inner", []) if c.get("kind") == "FunctionDecl"), None)
                if fd and not fd.get("isImplicit"):
                    nm = fd.get("name")
                    if nm and nm not in fn_docs:
                        dd = doc_above(fd.get("_line"), fd.get("_file"))
                        if dd: fn_docs[nm] = dd
            elif k == "CXXRecordDecl" and d.get("completeDefinition"):
                _collect_methods(d)
            elif k == "ClassTemplateDecl":
                for c in d.get("inner", []):
                    if c.get("kind") == "CXXRecordDecl" and c.get("completeDefinition"): _collect_methods(c)
            elif k == "EnumDecl" and d.get("name"):               # enum-constant /// (UIEventType::Click)
                for ec in d.get("inner", []):
                    if ec.get("kind") != "EnumConstantDecl": continue
                    ed = doc_above(ec.get("_line"), ec.get("_file"))
                    if ed: member_docs.setdefault((d["name"], ec["name"]), ed)
    # A method whose name resolves to exactly one doc across every class is safe to attach even when
    # the sugar receiver_type does not name its declaring class — this is how an INHERITED method
    # (e.g. ConsoleStream's writeText, defined on the Stream base) resolves. Ambiguous names (toString,
    # append, ...) appear under several classes, so they are left out and only an exact (class, method)
    # match documents them — never a guess.
    _by_name = {}
    for (cls, mn), dd in meth_docs.items(): _by_name.setdefault(mn, set()).add(dd)
    uniq_meth = {mn: next(iter(s)) for mn, s in _by_name.items() if len(s) == 1}
    def sugar_desc(call, rt):
        if not call: return None
        stmt = call.split(";")[-1].strip()                 # last statement (Theme's loadEditing... chains two with ';')
        # (null-safety A) a sugar call on a NonNull<T> return carries the `.shared()` decay; the
        # documented site is the call underneath it, so strip the decay before matching.
        stmt = re.sub(r'\.shared\(\)\s*$', '', stmt)
        # (1) A clean method-call tail: the whole statement is `<recv>.m(args)` / `<recv>->m(args)`,
        # where <recv> is {recv} or a no-arg call like X::instance() — so the value the selector
        # yields IS that final method call (ThemeRegistry::instance().styleFor:, {recv}->writeLine:).
        # The `\(.*\)$` anchor requires the method call to run to the end, so an embedded call inside a
        # larger expression ((... != nullptr), a ternary) does NOT match and is left for the author.
        m = re.match(r'^(?:\{recv\}|(?:::)?[A-Za-z_][\w:]*\(\))\s*(?:\.|->)\s*([A-Za-z_]\w*)\(.*\)$', stmt)
        if m:
            mn = m.group(1)
            if rt is not None and (rt, mn) in meth_docs: return meth_docs[(rt, mn)]
            return uniq_meth.get(mn)
        # (O-DESC, class-level) construction — make_shared<T>, or a value/handle ctor
        # `::NS::T(...)` / `::NS::T{...}` / `::NS::YeetT<...>(...)` where T names a known class: the
        # factory yields an instance of T, so document it from T's own class-level ///. Checked before
        # the qualified-call branch, which would otherwise read T as a (method) name and return None.
        ms = re.search(r'make_shared<\s*(?:::)?[\w:]*?([A-Za-z_]\w*)\s*>', call)
        if ms and ms.group(1) in class_docs: return class_docs[ms.group(1)]
        mc = re.match(r'^(?:::)?(?:[A-Za-z_]\w*::)*([A-Za-z_]\w*)\s*(?:<[^<>]*>)?\s*[({]', stmt)
        if mc and mc.group(1) in class_docs: return class_docs[mc.group(1)]
        # (O-DESC, class-level) a selector whose value IS a field of the receiver, possibly wrapped
        # (`::std::to_string({recv}.fontSize)`): document from that field's own ///. Bare field only
        # (the lookahead rejects `{recv}.method(...)`). Before the qualified-call branch, which would
        # otherwise read the wrapper (std::to_string) and return None.
        fm = re.search(r'\{recv\}(?:\.|->)([A-Za-z_]\w*)\b(?!\s*[\(<])', stmt)
        if fm and rt is not None and (rt, fm.group(1)) in member_docs:
            return member_docs[(rt, fm.group(1))]
        m = re.match(r'^(?:::)?((?:[A-Za-z_]\w*::)+)([A-Za-z_]\w*)(?:\{[^}]*\})?\s*\(', stmt)
        if m:                                              # qualified free fn or Class::method
            quals = [q for q in m.group(1).split("::") if q]; name = m.group(2)
            if name in fn_docs: return fn_docs[name]
            if quals and (quals[-1], name) in meth_docs: return meth_docs[(quals[-1], name)]
            return uniq_meth.get(name)
        m = re.match(r'^([A-Za-z_]\w*)(?:\{[^}]*\})?\s*\(', stmt)         # bare implicit-receiver m(
        if m and rt is not None:
            return meth_docs.get((rt, m.group(1))) or uniq_meth.get(m.group(1))
        # (O-DESC, class-level) a no-paren qualified member — a static constant or an enum case read
        # as a value (Math::pi, UIEventType::Click): document from the member's own ///.
        m = re.match(r'^(?:::)?(?:[A-Za-z_]\w*::)*([A-Za-z_]\w*)::([A-Za-z_]\w*)$', stmt)
        if m and (m.group(1), m.group(2)) in member_docs:
            return member_docs[(m.group(1), m.group(2))]
        return None

    exports, types, routing, properties = [], {}, [], {}
    free_groups = {}                               # (B-4a) receiver_type -> [selector entries]
    enum_table, seen_enums = {}, set()             # (enum registry) manifest.enums
    # (Homelane) the class-level `/// @lane` directive of every class in the namespace, read before
    # the export filter below: a class whose whole surface is stub sugar (Core's Invocation) has no
    # marked member, so the member loop never reaches it, yet it crosses lanes and carries a kind.
    lane_marks = {}
    copyable_marks = {}
    for ns in leaf_ns(objs):
        for d in ns.get("inner", []):
            if d.get("kind") != "CXXRecordDecl" or not d.get("completeDefinition") or d.get("isImplicit"):
                continue
            lk = lane_above(d.get("_line"), d.get("_file"), what=f"class {d.get('name', '?')}")
            if lk: lane_marks[d["name"]] = lk
            cp = copyable_above(d.get("_line"), d.get("_file"), what=f"class {d.get('name', '?')}")
            if cp: copyable_marks[d["name"]] = cp
    def _member_lane(line, file, what):
        """(Homelane §6.1) a member's own `/// @lane service` override, or None. Any other kind on a
        member is a refusal: a member is either the class's kind or `service` (the C++ locks it)."""
        lk = lane_above(line, file, what=what)
        if lk and lk not in _LANE_MEMBER_KINDS:
            refuse_line(f"{what}: `@lane {lk}` on a member — a member override can only be `@lane service` "
                        f"(the class's kind governs every other member; HOMELANE-design §6.1)")
            return None
        return lk
    def _lane_entry(te, cls, form):
        """(Homelane) write the class's `@lane` kind into its `types` entry. A `value`/`ref` type is
        copied across lanes and has no kind, so a directive on one is a refusal; a `ptr` type (and a
        NativeHandle `handle` form) carries exactly what the header says. Absence is left to the
        contract gate (T2 R7.lane: an unmarked ptr-form type fails — D5, a hard error)."""
        lk = lane_marks.get(cls)
        if lk is not None:
            if form not in ("ptr", "handle"):
                refuse_line(f"class {cls}: `@lane {lk}` on a {form}-form type — a value is copied across lanes and "
                            f"has no lane kind; only a ptr (or handle) form carries one")
            else:
                te["lane_kind"] = lk
        cp = copyable_marks.get(cls)
        if cp is not None:
            te["copyable"] = cp
    for ns in leaf_ns(objs):
        for d in ns.get("inner", []):
            k = d.get("kind")
            if k == "EnumDecl" and d.get("name") in enum_exports:
                # an `enum class` the stub lists in `enums` is surfaced as
                # a Yeet ENUM — `manifest.enums.<Name>`: its C++ spelling and its cases (name, value,
                # /// doc) — not as a routing group. Yeet writes a case as `Name.Case` (the program
                # enums' spelling); codegen lowers it to `<cpp>::<Case>` and checks the case exists.
                # Before, two spellings coexisted: static Int selectors (Logging) and typed static
                # case selectors in hand-written sugar (UI, ControlBus).
                en = d["name"]; exports.append(en); cases, counter = [], 0
                for ec in d.get("inner", []):
                    if ec.get("kind") != "EnumConstantDecl": continue
                    v = find_int(ec); v = counter if v is None else v; counter = v + 1
                    e = {"name": ec["name"], "value": v}
                    edoc = doc_above(ec.get("_line"), ec.get("_file"))   # (O-DESC) the enumerator's /// doc
                    if edoc: e["description"] = edoc
                    cases.append(e)
                if not cases:
                    refuse_line(f"enum {en}: no enumerators"); continue
                enum_table[en] = {"cpp": f"{NSQ}::{en}", "cases": cases}
                seen_enums.add(en)
                continue
            if k == "FunctionDecl":                  # (B-4a) receiver-first free function (YEET_SELF)
                if d.get("isImplicit") or not has_mark(d): continue
                win = marks_at(d.get("_line"), d.get("_file"))
                if "YEET_SELF" not in win: continue
                fn = d.get("name", "")
                sel_as = re.search(r'YEET_API_AS\("([^"]+)"\)', win)
                if not sel_as:
                    refuse_line(f"free fn {fn} has YEET_SELF but no YEET_API_AS "
                                     f"(selector required — the C++ name is not the selector)"); continue
                params = [(c.get("name"), (c.get("type") or {}).get("qualType"))
                          for c in d.get("inner", []) if c.get("kind")=="ParmVarDecl" and not c.get("isImplicit")]
                if not params:
                    refuse_line(f"free fn {fn} marked YEET_SELF needs >=1 param (the receiver)"); continue
                recv_yeet = map_type(params[0][1])
                if recv_yeet is None:
                    refuse_line(f"free fn {fn} receiver type {params[0][1]!r} not expressible in Yeet"); continue
                rest = params[1:]
                ph = ", ".join("{%d}"%i for i in range(len(rest)))
                call = f"{NSQ}::{fn}(" + "{recv}" + ((", " + ph) if ph else "") + ")"
                _refused = []
                rt, is_nn = return_type(ret_of((d.get("type") or {}).get("qualType","")), win,
                                        lambda msg: (_refused.append(msg),
                                                     refuse_line(f"free fn {fn}: {msg}")))
                if _refused: continue
                if is_nn: call += ".shared()"            # (null-safety A) decay the NonNull to its shared_ptr
                entry = {"selector": sel_as.group(1), "call": call}
                if rt == "void": entry["returns"] = "void"
                elif rt: entry["returns"] = rt
                dsc = doc_above(d.get("_line"), d.get("_file"))   # (O-DESC)
                if dsc: entry["description"] = dsc
                pts = [map_type(pt) for _, pt in rest]
                if any(p is not None for p in pts): entry["param_types"] = pts
                apply_hints(entry, win, len(rest), rest,       # (B-4c) as_string/spread on free fns; as_double derived
                            lambda msg: _refused.append(msg) or refuse_line(f"free fn {fn}: {msg}"))
                if _refused: continue
                free_groups.setdefault(recv_yeet, []).append(entry)
                continue
            if k != "CXXRecordDecl" or not d.get("completeDefinition") or d.get("isImplicit"): continue
            def _marked_member(rec):                 # export a class iff it has a marked member/field (default-hidden)
                for c in rec.get("inner", []):
                    if c.get("kind") == "FunctionTemplateDecl":
                        mm = next((x for x in c.get("inner", []) if x.get("kind")=="CXXMethodDecl"), None)
                        if mm and has_mark(mm): return True
                    elif c.get("kind") in ("CXXMethodDecl","CXXConstructorDecl","FieldDecl") and has_mark(c):
                        return True
                return False
            if not _marked_member(d): continue
            cls = d["name"]; exports.append(cls)
            form = forms.get(cls, "ptr")
            # a handle's instance sends are bare (like a value's committed form): a NativeHandle has
            # no operator->, so codegen supplies `recv.` — matching the hand-authored handle manifests.
            recv = "{recv}->" if form == "ptr" else "" if form == "handle" else "{recv}."
            static_sels, inst_sels = [], []
            access = "public" if d.get("tagUsed") == "struct" else "private"
            for m in d.get("inner", []):
                kk = m.get("kind")
                if kk == "AccessSpecDecl": access = m.get("access", access); continue
                if access != "public" or m.get("isImplicit"): continue
                if kk == "FieldDecl":                     # (B-4b) value-struct field reader/setter
                    # Read ONLY the field's own line: fields pack onto adjacent lines, so a
                    # multi-line window would bleed a neighbour's mark onto an unmarked field.
                    ln = m.get("_line")
                    _mf = _flines(m.get("_file"))
                    own = _mf[ln-1] if (ln and 0 < ln <= len(_mf)) else ""
                    fname = m.get("name", "")
                    want_get = bool(re.search(r'\bYEET_GET\b', own))
                    want_set = bool(re.search(r'\bYEET_SET\b', own))
                    want_prop = bool(re.search(r'\bYEET_PROP\b', own))   # (B-5 Geometry) field -> property
                    if not fname or not (want_get or want_set or want_prop): continue
                    ftype = map_type((m.get("type") or {}).get("qualType", ""))
                    if lane_above(ln, m.get("_file"), what=f"{cls}::{fname}"):
                        refuse_line(f"{cls}::{fname}: `@lane` on a field — a lane kind is a property of a class "
                                    f"(or a `service` override on a member function); a field has none")
                        continue
                    fdoc = doc_above(ln, m.get("_file"))   # (O-DESC) the field's /// — applies to all marks
                    if want_get:                          # reader: [r field] -> {recv}.field
                        e = {"selector": fname, "call": recv + fname}
                        if ftype and ftype != "void": e["returns"] = ftype
                        if fdoc: e["description"] = fdoc
                        inst_sels.append(e)
                    if want_set:                          # chainable setter: [r setField:v]
                        cap = fname[:1].upper() + fname[1:]
                        se = {"selector": "set" + cap + ":", "call": "(" + recv + fname + " = {0}, {recv})"}
                        if ftype and ftype != "void": se["param_types"] = [ftype]   # phase 6: the field's type is the slot's
                        if fdoc: se["description"] = fdoc
                        inst_sels.append(se)
                    if want_prop:                         # dot-access property: Vec3.x -> {recv}.x
                        # a std::optional<T> field is a `T?` property, as an
                        # optional<T> return is a `T?` method (MySQLException.code)
                        _fqt = (m.get("type") or {}).get("qualType", "")
                        if is_optional_return(_fqt):
                            _inner = map_type(unwrap_optional(_fqt))
                            ftype = (_inner + "?") if _inner and _inner != "void" else ftype
                        pe = with_elem({"call": recv + fname, "returns": ftype or "void"}, _fqt)
                        if fdoc: pe["description"] = fdoc
                        # the property is named after the field unless the field's own line
                        # forces an exact name with YEET_API_AS (e.g. _frame_w -> "frameWidth");
                        # the CALL still targets the field. No field in the 33 committed modules
                        # carries YEET_API_AS, so this is a no-op for them (gated regen-identical).
                        fld_as = re.search(r'YEET_API_AS\("([^"]+)"\)', own)
                        properties.setdefault(cls, {})[fld_as.group(1) if fld_as else fname] = pe
                    continue
                node = m
                if kk == "FunctionTemplateDecl":
                    node = next((c for c in m.get("inner", []) if c.get("kind")=="CXXMethodDecl"), None)
                    if node is None: continue
                    kk = "CXXMethodDecl"
                if kk not in ("CXXMethodDecl","CXXConstructorDecl") or not has_mark(node): continue
                win = marks_at(node.get("_line") or m.get("_line"), node.get("_file") or m.get("_file"))
                sel_as = re.search(r'YEET_API_AS\("([^"]+)"\)', win)
                if re.search(r'\bYEET_THREAD_CLOSURE\s*\(', win):
                    # retired long ago and never read since — it would have been silently ignored
                    refuse_line(f"{cls}::{node.get('name','')}: YEET_THREAD_CLOSURE is retired — use YEET_LANE_CLOSURE(n, background)")
                    continue
                # YEET_LANE_CLOSURE(n, lane): slot n runs on `lane` (main|background|loop).
                # Replaces YEET_THREAD_CLOSURE(n) (which only said "background"). `async`
                # is kept as a derived back-compat alias (async == lane == "background").
                closure_lane = re.search(r'YEET_LANE_CLOSURE\((\d+),\s*(\w+)\)', win)
                # Closures as objects: who `self` is inside slot n. YEET_CLOSURE_OWNER(n,
                # Invocation) -> "owner"; YEET_CLOSURE_OWNER_PENDING(n, T) -> "owner_pending" (the
                # owner a later phase gives it; the compiler refuses a bare `self` there meanwhile).
                # The schema (T1) requires one of callback_class / owner / owner_pending per slot.
                closure_owners = {int(m_.group(1)): ("owner", m_.group(2))
                                  for m_ in re.finditer(r'YEET_CLOSURE_OWNER\((\d+),\s*(\w+)\)', win)}
                closure_owners.update({int(m_.group(1)): ("owner_pending", m_.group(2))
                                       for m_ in re.finditer(r'YEET_CLOSURE_OWNER_PENDING\((\d+),\s*(\w+)\)', win)})
                def _lane_ca(idx):
                    """The lane/async/owner fields for closure slot `idx`, or {} when unmarked.
 `YEET_LANE_CLOSURE(n, pool)` is the `background`
                    lane with the extra fact that the body ALWAYS runs on the offload pool — a thread that
                    is not a lane — recorded as `unbound: true`. Since  (H5 withdrawn) it gates no
                    call; H6 reads it to know that a `@blocking` call in that body blocks no lane."""
                    ca = {}
                    if closure_lane and int(closure_lane.group(1)) == idx:
                        lane = closure_lane.group(2)
                        if lane == "pool":
                            ca.update({"lane": "background", "async": True, "unbound": True})
                        else:
                            ca.update({"lane": lane, "async": (lane == "background")})
                    if idx in closure_owners:
                        key, owner = closure_owners[idx]
                        ca[key] = owner
                    return ca
                params = [(c.get("name"), (c.get("type") or {}).get("qualType"))
                          for c in node.get("inner", []) if c.get("kind")=="ParmVarDecl" and not c.get("isImplicit")]
                params_desugared = [(c.get("type") or {}).get("desugaredQualType")
                                    for c in node.get("inner", []) if c.get("kind")=="ParmVarDecl" and not c.get("isImplicit")]
                if kk == "CXXConstructorDecl":
                    if not params:                          # default ctor -> [T init]
                        ci = ({"selector":"init","call":f"{NSQ}::{cls}{{{{}}}}"} if form in ("value","ref")
                              else {"selector":"init","call":f"::std::make_shared<{NSQ}::{cls}>()","returns":cls})
                        cdoc = doc_above(node.get("_line"), node.get("_file"))     # (O-DESC)
                        if cdoc: ci["description"] = cdoc
                        static_sels.append(ci)
                        continue
                    # (B-5 Geometry) ctor WITH args -> a named static constructor selector.
                    # YEET_API_AS is REQUIRED: a ctor has no method name, so there is nothing to
                    # derive the selector from (cf. YEET_SELF). value/ref -> ::NS::T({0}, ...);
                    # ptr/handle -> make_shared. param_types from the signature (phase 6; see below).
                    if not sel_as:
                        refuse_line(f"ctor {cls}(...) with parameters needs YEET_API_AS "
                                         f"(a ctor has no name to derive a selector from)"); continue
                    ph = ", ".join("{%d}"%i for i in range(len(params)))
                    call = (f"{NSQ}::{cls}({ph})" if form in ("value","ref")
                            else f"::std::make_shared<{NSQ}::{cls}>({ph})")
                    ci = {"selector": sel_as.group(1), "call": call, "returns": cls}
                    # Onevalue phase 6: a ctor-with-args declares its param_types like any
                    # method, so the generated boundary converts each argument by the
                    # DECLARED type (yeet_arg_int / yeet_arg_string …) instead of leaving a
                    # Value to the C++ overload set. Only the Yeet-expressible params are
                    # named; an unexpressible one stays None (the arg passes as it is).
                    pts = [map_type(pt) for _, pt in params]
                    if any(p is not None for p in pts): ci["param_types"] = pts
                    cdoc = doc_above(node.get("_line"), node.get("_file"))     # (O-DESC)
                    if cdoc: ci["description"] = cdoc
                    static_sels.append(ci)
                    continue
                nm = node.get("name","");
                if nm.startswith("operator"): continue
                is_static = node.get("storageClass") == "static"
                ret_qt = ret_of((node.get("type") or {}).get("qualType",""))
                # null_safety A: a nullable native return is typed `T?` in the manifest; the
                # rules (NonNull<T>, YEET_OPTIONAL, the derive_ptr_nullability flag, legacy
                # YEET_NULLABLE) live in return_type(). A NonNull<T> return's call template
                # gets `.shared()` so generated C++ stays shared_ptr-typed.
                _refused = []
                rt, is_nn = return_type(ret_qt, win,
                                        lambda msg: (_refused.append(msg),
                                                     refuse_line(f"{cls}::{nm}: {msg}")))
                if _refused: continue
                _decay = ".shared()" if is_nn else ""
                # (Homelane §6.1) the member's own `@lane service` override, if any — read once here
                # and attached to whichever surface(s) the member becomes below.
                _mlane = _member_lane(node.get("_line") or m.get("_line"), node.get("_file") or m.get("_file"),
                                      f"{cls}::{nm}")
                # a method is sent, never read with a dot ("if
                # it's a function make it bracket notation, no voodoo"). A marked `get_X` getter
                # is the no-argument selector `X` ([b count]), no longer a property; only a FIELD
                # (YEET_PROP on a data member, above) is a property. YEET_PROP on a method is
                # refused below.
                if re.search(r'\bYEET_PROP\b', win) and not is_static:
                    refuse_line(f"{cls}::{nm}: YEET_PROP marks a field (a property, read with a dot); "
                                f"this is a method, which Yeet sends — mark it YEET_API "
                                f"(YEET_API_AS(\"name\") to give it another Yeet name)")
                    continue
                # A QUERY (L2): a no-argument, non-void, const instance method. codegen reads it as
                # free of side effects — `[xs count]` is evaluated like the `xs.count` it replaced,
                # with no ordering wrapper and no hoist.
                _const = str((node.get("type") or {}).get("qualType", "")).rstrip().endswith("const")
                _said = query_above(node.get("_line") or m.get("_line"), node.get("_file") or m.get("_file"))
                if _said and (is_static or params or not rt or rt == "void" or not _const):
                    refuse_line(f"{cls}::{nm}: `/// @query` marks a no-argument const instance method that "
                                f"returns a value; this one is not that")
                    continue
                _is_query = _said or (nm.startswith("get_") and not is_static and not params
                                      and rt and rt != "void" and _const)
                if nm.startswith("get_") and not params and not is_static:     # no-argument query
                    entry = {"selector": sel_as.group(1) if sel_as else nm[4:],
                             "call": recv + nm + "()" + _decay}
                    if rt == "void": entry["returns"] = "void"
                    elif rt: entry["returns"] = rt
                    if _is_query: entry["query"] = True
                    # an Array result keeps its element type (HTTPResponse.headers -> Array#String)
                    entry = with_elem(entry, ret_of((node.get("type") or {}).get("qualType","")))
                    pdoc = doc_above(node.get("_line"), node.get("_file"))     # (O-DESC)
                    if pdoc: entry["description"] = pdoc
                    if _mlane: entry["lane_kind"] = _mlane
                    inst_sels.append(entry)
                    continue
                if sel_as: sel = sel_as.group(1)
                elif not params: sel = nm
                elif len(params)==1: sel = nm+":"
                else: sel = nm+":"+"".join(snake_to_camel(p[0])+":" for p in params[1:])
                ph = ", ".join("{%d}"%i for i in range(len(params)))
                entry = {"selector": sel}
                entry["call"] = (f"{NSQ}::{cls}::{nm}({ph})" if is_static else recv+f"{nm}({ph})") + _decay
                if rt == "void": entry["returns"] = "void"
                elif rt: entry["returns"] = rt
                if _is_query: entry["query"] = True
                mdoc = doc_above(node.get("_line") or m.get("_line"), node.get("_file") or m.get("_file"))   # (O-DESC)
                if mdoc: entry["description"] = mdoc
                closure_args, param_types = {}, []
                _fn_refused = False
                for idx,(pn,pt) in enumerate(params):
                    is_cl, inner = closure_of(pt)
                    _cl_qt = pt
                    if not is_cl and idx < len(params_desugared) and params_desugared[idx]:
                        is_cl, inner = closure_of(params_desugared[idx])   # an alias of a std::function (EventLoop::Handler)
                        _cl_qt = params_desugared[idx]
                    if is_cl:                               # a std::function handler: closure_args, not a value param
                        ca = {}
                        if inner: ca["param_type"] = inner  # the type the handler is called with (onReadable: -> Bytes)
                        elif closure_takes_nothing(_cl_qt): ca["no_payload"] = True
                        ca.update(_lane_ca(idx))            # lane + derived async alias, if this slot is marked
                        if "owner" not in ca and "owner_pending" not in ca:
                            # an exported closure slot must say who `self` is
                            # inside it — the one thing the type cannot say. Unmarked, it used to become
                            # a slot the schema (T1) then rejected, or a plain parameter when the
                            # std::function hid behind an alias.
                            refuse_line(f"{cls}::{nm}: parameter {idx} is a closure (std::function) with no "
                                        f"YEET_CLOSURE_OWNER({idx}, <Owner>) — an exported closure slot must name "
                                        f"its owner (who `self` is inside it)")
                            _fn_refused = True
                        closure_args[str(idx)] = ca
                        param_types.append(None)
                        continue
                    yt = map_type(pt)
                    if yt is None:
                        closure_args[str(idx)] = _lane_ca(idx)
                        param_types.append(None)
                    else: param_types.append(yt)
                if _fn_refused: continue
                if closure_args: entry["closure_args"] = closure_args
                # Onevalue phase 6: the value slots beside a closure are declared too (`after:do:`
                # is an Int and a closure), so the generated boundary converts them by type;
                # a closure slot is None in param_types and closure_args says what it is.
                if any(p is not None for p in param_types): entry["param_types"] = param_types
                apply_hints(entry, win, len(params), params,   # (B-4c) as_string/spread_arg; as_double derived
                            lambda msg: _refused.append(msg) or refuse_line(f"{cls}::{nm}: {msg}"))
                if _refused: continue
                if _mlane:
                    if is_static:
                        refuse_line(f"{cls}::{nm}: `@lane service` on a static member — the override is for "
                                    f"instance members (a static has no receiver to be homed)")
                        continue
                    entry["lane_kind"] = _mlane
                # `/// @blocking` on the member → `blocking: true` on the selector
                if blocking_above(node.get("_line") or m.get("_line"), node.get("_file") or m.get("_file")):
                    entry["blocking"] = True
                (static_sels if is_static else inst_sels).append(entry)
            # (B-Serial) a `handle` type (Core::NativeHandle subclass) exposes the base contract
            # `close`/`isOpen` — defined on NativeHandle, not in this class's own body, so marks can't
            # reach them. They are the universal handle surface, so emit them for every handle (unless
            # the class already supplied one). Bare calls, like the other handle sends.
            if form == "handle":
                have = {s["selector"] for s in inst_sels}
                _handle_doc = {"close": "Closes the handle, releasing its underlying resource.",
                               "isOpen": "True while the handle is open (not yet closed)."}
                for sel, ret in (("close", "void"), ("isOpen", "Bool")):
                    if sel not in have:
                        inst_sels.append({"selector": sel, "call": f"{sel}()", "returns": ret,
                                          "description": _handle_doc[sel]})
            # (B-5) a `types` entry maps a Yeet type to its C++ type for codegen — needed only for a
            # type with an instance surface. A static-only class (all static methods, like a namespace
            # of free functions: Sandbox, OS, Path) is a receiver with no instances and gets no entry.
            if inst_sels or cls in properties:
                te = {"cpp": type_cpp(cls, form), "form": form}
                if form == "handle" and cls in releases: te["release"] = releases[cls]   # (B-Serial, R5)
                if cls in serialized_types: te["serialized"] = True                       # (Step C, S9)
                _lane_entry(te, cls, form)                                                # (Homelane)
                types[cls] = te
            if static_sels: routing.append({"receiver_type": cls, "receiver_form": "static", "selectors": static_sels})
            if inst_sels:   routing.append({"receiver_type": cls, "receiver_form": form, "selectors": inst_sels})

    # (B-4a) merge receiver-first free-function groups: one routing group per
    # receiver type, receiver_form from the stub. A primitive receiver is an
    # export with no `types` entry; a class receiver already has both.
    for recv_yeet in sorted(free_groups):
        if recv_yeet not in exports: exports.append(recv_yeet)
        routing.append({"receiver_type": recv_yeet,
                        "receiver_form": forms.get(recv_yeet, "value"),
                        "selectors": free_groups[recv_yeet]})

    # (B-4c) sugar: verbatim routing groups the stub supplies for shapes that cannot
    # be derived from C++ marks — generic container factories (type_args), const_cast
    # subscripts, raw std::vector (Array) methods. Merged as-is; receiver types are
    # added to exports. The author owns these entries' correctness (no C++ is parsed).
    for grp in stub.get("sugar", []):
        rt = grp.get("receiver_type")
        for s in grp.get("selectors", []):                 # (O-DESC) attach backing decl's /// doc
            if "description" in s: continue                # author-supplied description wins
            dsc = sugar_desc(s.get("call"), rt)
            if dsc: s["description"] = dsc
        routing.append(grp)
        if rt and rt not in exports: exports.append(rt)

    # (B-5 Stream/Timer) bare exports: classes the stub names as exported with no Yeet surface
    # of their own — abstract handler protocols (TimerHandler) or polymorphic/marker types
    # (NullStream) that Yeet code names or implements but sends no selector to. They appear in
    # `exports` (and the .yeeti as an empty class) with no routing/properties/types. Class-line
    # marks are forbidden (R0), so this is stub-driven, like forms/enums/sugar; T2 (R0) still
    # checks each names a real same-named C++ type.
    for name in stub.get("bare_exports", []):
        if name not in exports: exports.append(name)

    # (B-NET TLS) a type Yeet holds but sends no selector to still needs a `types` entry so codegen
    # knows its C++ representation: a factory handle — TLSContext, returned by its own static
    # serverWithCertFile:keyFile: and then passed to TLSSocket acceptOn:context: — has no instance
    # surface of its own, so the inst_sels/properties rule above skips it. Emit an entry for any
    # exported class the stub gave a form (so this is opt-in, never accidental) that is named as a
    # selector's `returns`, in a `param_types`, or as a closure `param_type`.
    materialized = set()
    for r in routing:
        for s in r.get("selectors", []):
            if s.get("returns"): materialized.add(s["returns"].rstrip("?"))   # a `T?` return still needs T's types entry
            for pt in s.get("param_types") or []:
                if pt: materialized.add(pt)
            for ca in (s.get("closure_args") or {}).values():
                if ca.get("param_type"): materialized.add(ca["param_type"])
    # (Homelane) a class-level `@lane` is a type-level fact and lives in `types`, so a marked class is
    # materialized too — Core's Invocation, whose whole surface is stub sugar, has no entry otherwise
    # and yet is one of the crossing types (HOMELANE-design §6.3).
    materialized |= set(lane_marks)
    # A class whose instance surface is stub sugar (Core's Bytes: its one marked member was the
    # `length` property, and L2 made that a selector it no longer has) still has instances.
    materialized |= {r["receiver_type"] for r in routing if r.get("receiver_form") != "static"}
    for cls in exports:
        # (Bytes is the one primitive that is a C++ class, ::Yeet::Core::Bytes: its surface is
        # all stub sugar since L2 made its `length` property go, and it still needs its entry)
        if cls in materialized and cls not in types and cls in forms and (cls not in _PRIMITIVES or cls == "Bytes"):
            fm = forms[cls]
            te = {"cpp": type_cpp(cls, fm), "form": fm}
            if fm == "handle" and cls in releases: te["release"] = releases[cls]   # (B-Serial, R5)
            if cls in serialized_types: te["serialized"] = True                     # (Step C, S9)
            _lane_entry(te, cls, fm)                                                # (Homelane)
            types[cls] = te
    for cls in sorted(set(lane_marks) - set(types)):
        if stub.get("emit_types", True):
            refuse_line(f"class {cls}: carries `@lane {lane_marks[cls]}` but gets no `types` entry — it is not "
                        f"exported, or the stub gives it no form; a lane kind has nowhere to live")

    manifest = {"module":NS_DOT,"path":NS_DOT,"version":stub.get("version","0.1.0"),
                "contract":stub.get("contract","1.1"),"license":stub.get("license","stdlib-internal"),
                "exports":exports,"cpp":stub["cpp"],"build":stub["build"]}
    # (B-Core) `always_linked: true` — a build-linker directive (force-link this wad, e.g. Core, even with
    # no referenced symbol). Not derivable from C++; author-owned in the stub and passed through verbatim.
    if stub.get("always_linked"): manifest["always_linked"] = True
    # (Step C, S9) serialized registry types, as a module-level list. The per-`types`-entry
    # flag above covers modules that emit a types table; this also carries the flag for a
    # module with emit_types:false (UI widgets), where there is no types entry to hold it.
    if serialized_types: manifest["serialized"] = sorted(serialized_types)
    # (null-safety A) record that this module's bare `T` returns are honest (derived from the
    # C++ type: NonNull<T> -> T, bare shared_ptr -> T?), so a consumer can tell them from a
    # legacy module's unverified non-optional returns. Author-owned in the stub, passed through.
    manifest["derive_ptr_nullability"] = True
    # (B-5 Stream) `emit_types: false` suppresses the module's types table — a module that is
    # still half-served by hardcoded codegen (Stream, and later UI/Theme) ships none, even when a
    # type has an instance/property surface that would otherwise get one. Default true (emit as usual).
    if types and stub.get("emit_types", True): manifest["types"] = types   # (B-5) also omit when empty (static-only)
    # (B-Serial, R2) the flat C ABI a module declares: author-owned (the cstr-vs-buf distinction is
    # semantic — a NUL-terminated string vs a length-delimited buffer — not derivable from `char*`),
    # passed through from the stub. T1 schema-checks it; T2/R5 checks each handle `release` is in it.
    if stub.get("abi"): manifest["abi"] = stub["abi"]
    manifest["routing"] = routing
    if properties: manifest["properties"] = properties
    # every class's public C++ method names and its public bases, marked
    # or not. A send the manifest does not route is emitted as a call of the C++ method
    # with the selector's name; whether such a method exists was left to the C++ compiler
    # to say, in its own words, after the transpiler had passed the program. With this
    # table the transpiler can say it first ("Button has no method 'setLable:'"). It is
    # the C++ truth and nothing else: it does not make a method part of the API, and the
    # app kit does not read it.
    # `methods` maps each name to the argument counts it can be called with, as
    # [fewest, most] per overload (a defaulted parameter widens the range; -1 = no upper
    # limit, for a parameter pack or a C variadic).
    members = {}
    def _arity(fn):
        ps = [c for c in fn.get("inner", []) if c.get("kind") == "ParmVarDecl"]
        most = len(ps)
        fewest = len([c for c in ps if "init" not in c])
        if fn.get("variadic") or any(c.get("isParameterPack") for c in ps):
            fewest = len([c for c in ps if "init" not in c and not c.get("isParameterPack")])
            most = -1
        return [fewest, most]
    def _class_members(d):
        names, access = {}, ("public" if d.get("tagUsed") == "struct" else "private")
        for m in d.get("inner", []):
            kk = m.get("kind")
            if kk == "AccessSpecDecl": access = m.get("access", access); continue
            if access != "public" or m.get("isImplicit"): continue
            node = m
            if kk == "FunctionTemplateDecl":
                node = next((c for c in m.get("inner", []) if c.get("kind") == "CXXMethodDecl"), None)
                kk = "CXXMethodDecl" if node else kk
            if kk != "CXXMethodDecl" or not node.get("name"): continue
            nm = node["name"]
            if nm.startswith("operator") and not (nm[8:9].isalnum() or nm[8:9] == "_"): continue
            ar = _arity(node)
            if ar not in names.setdefault(nm, []): names[nm].append(ar)
        bases = []
        for b in d.get("bases", []) or []:
            if b.get("access", "public") != "public": continue
            qt = (b.get("type") or {}).get("desugaredQualType") or (b.get("type") or {}).get("qualType") or ""
            qt = qt.split("<", 1)[0].strip()
            for kw in ("class ", "struct "):
                if qt.startswith(kw): qt = qt[len(kw):]
            # the class's own name only: how much of the namespace Clang spells out varies
            # with its version, and the committed manifest must regenerate identically
            qt = qt.split("::")[-1].strip()
            if qt: bases.append(qt)
        return {"methods": {k: sorted(names[k]) for k in sorted(names)}, "bases": bases}
    def _walk_classes(n):
        for d in n.get("inner", []):
            k = d.get("kind")
            if k == "NamespaceDecl":              # a nested namespace of the module (rt, backend)
                _walk_classes(d); continue
            if k == "ClassTemplateDecl":
                d = next((c for c in d.get("inner", []) if c.get("kind") == "CXXRecordDecl"), None)
                k = "CXXRecordDecl" if d else k
            if k != "CXXRecordDecl" or not d.get("completeDefinition") or d.get("isImplicit") or not d.get("name"):
                continue
            entry = _class_members(d)
            # every class, a field-only struct included: "no methods" is an answer too
            if d["name"] not in members or (entry["methods"] and not members[d["name"]]["methods"]):
                members[d["name"]] = entry
    for ns in leaf_ns(objs): _walk_classes(ns)
    if members: manifest["members"] = {k: members[k] for k in sorted(members)}
    # (enum registry) every enum the stub names must exist as an `enum class` in the header
    for en in sorted(enum_exports - seen_enums):
        refuse_line(f"enums: '{en}' is not an enum declared in this module's header")
    if enum_table: manifest["enums"] = enum_table
    # (marks audit) the stub's own keys are checked against what the generator can see
    check_stub_keys(stub, routing, _flines, exports)
    # every Yeet type the finished surface names must resolve to an
    # authorized type (primitive / exported here / exported by a declared dependency).
    _check_type_resolution(manifest)
    # a no-argument selector is sent as `[x name]`, so its name cannot be a
    # Yeet keyword — `[d protocol]` does not parse (a dot read `d.protocol` used to). A keyword
    # PART of a longer selector (`subscribe:with:`) is fine: the colon makes it a label.
    # `init` and `repeat` are the two the parser takes as a selector (`[Bag init]`); the L2
    # test (test_dot_queries_l2.py) checks that every other keyword still fails to parse there.
    _kw = set(json.load(open(os.path.join(os.path.dirname(os.path.dirname(os.path.abspath(__file__))),
                                          "yeet_lexer", "lexer_tokens.json"))).get("keywords", [])) - SELECTOR_KEYWORDS
    for _r in routing:
        for _s in _r.get("selectors", []):
            if ":" not in _s.get("selector", ":") and _s["selector"] in _kw:
                refuse_line(f"{_r.get('receiver_type')} {_s['selector']}: '{_s['selector']}' is a Yeet keyword, "
                            f"so `[x {_s['selector']}]` cannot be written — name it with YEET_API_AS(\"…\") "
                            f"(USB's interfaceClass is the precedent)")
    if REFUSALS:
        sys.stderr.write(f"error: {NS_DOT}: {len(REFUSALS)} declaration(s) refused (above); the manifest was not written.\n")
        sys.exit(2)
    print(json.dumps(manifest, indent=2))

if __name__ == "__main__":
    main()
