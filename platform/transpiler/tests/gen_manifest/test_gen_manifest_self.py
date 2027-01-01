#!/usr/bin/env python3
"""
Regression + feature test for tools/gen_manifest.py.

  1. Regression: Thread and Logging must regenerate byte-identical to their
     committed manifests (guards every future generator change).
  2. B-4a (YEET_SELF): a fixture must produce the receiver-first free-function
     shape (the Core [Float …]/[Int …] helper form); primitives land in
     `exports` with no `types` entry; unmarked free functions stay hidden.
  3. B-4b (YEET_GET/YEET_SET): a value struct must produce field readers
     ({recv}.f), chainable setters (({recv}.f = {0}, {recv})), and value-form
     init (::NS::T{}); a set-only field gets no reader; unmarked fields stay
     hidden; a class exported via a marked field alone is picked up.
  4. B-4c (per-arg hints + sugar).
  5. O-DESC (/// harvested into `description`).
  7. null-safety Option A (section 15): NonNull<T> -> non-optional T with a
     `.shared()` call decay; a bare shared_ptr/TPtr return -> `T?`; YEET_NULLABLE is
     retired (refused everywhere); a stub without derive_ptr_nullability is a
     generator error (exit 2). Fixtures Yeet.Fixture.Null (the rules) /
     Yeet.Fixture.Legacy (the unflagged negative case).
  6. B-5 Geometry (ctor-with-args + YEET_PROP): a parameterised ctor marked
     YEET_API_AS becomes a static selector ::NS::T({0}, ...) with `returns` and
     NO param_types (value/ref) or make_shared (ptr); a ctor-with-args lacking
     YEET_API_AS is refused; a YEET_PROP field becomes a dot-access property
     ({recv}.f). Geometry itself regenerates byte-identical (section 1).
  8-9. L2: a method is sent, never read with a dot. YEET_PROP on a
     method is refused; a marked const no-argument get_X getter is the query
     selector X; `/// @query` flags a plain-named read; @query on anything but a
     no-argument const non-void member is refused.

Run:  python3 platform/transpiler/tests/gen_manifest/test_gen_manifest_self.py
Needs clang++ (the generator parses the headers via the Clang AST).
"""
import glob, json, os, subprocess, sys

HERE = os.path.dirname(os.path.abspath(__file__))


def find_root(d):
    while d != os.path.dirname(d):
        if os.path.isdir(os.path.join(d, "platform", "modules")):
            return d
        d = os.path.dirname(d)
    raise SystemExit(f"repo root (a dir with platform/modules) not found above {HERE}")


ROOT = find_root(HERE)
TOOL = os.path.join(ROOT, "platform", "transpiler", "tools", "gen_manifest.py")
FIXROOT = os.path.join(HERE, "fixture_root")


def gen(root, ns):
    r = subprocess.run([sys.executable, "-I", TOOL, root, ns], capture_output=True, text=True)
    if r.returncode != 0:
        raise SystemExit(f"generator failed for {ns}:\n{r.stderr}")
    return json.loads(r.stdout)


def committed(ns):
    p = glob.glob(os.path.join(ROOT, "platform", "modules", ns, "extern", "manifests", "*.manifest.json"))
    return json.load(open(p[0]))


def group(m, rt, form):
    for r in m["routing"]:
        if r["receiver_type"] == rt and r["receiver_form"] == form:
            return [(s["selector"], s["call"], s.get("returns")) for s in r["selectors"]]
    return None


def sels(m, rt, form):   # full selector dicts (keeps hint fields)
    for r in m["routing"]:
        if r["receiver_type"] == rt and r["receiver_form"] == form:
            return r["selectors"]
    return None


fails = []
def check(name, cond):
    print(f"  [{'PASS' if cond else 'FAIL'}] {name}")
    if not cond:
        fails.append(name)


print("1. no-regression (byte-identical to committed):")
for ns in ("Yeet.Foundation.Logging", "Yeet.Foundation.Geometry",
           "Yeet.Foundation.Stream", "Yeet.Foundation.Timer", "Yeet.System.FFI", "Yeet.Foundation.OS",
           "Yeet.Net.WebSocket", "Yeet.Net.Sockets", "Yeet.Net.HTTP",
           "Yeet.Foundation.ControlBus", "Yeet.Database.SQLite", "Yeet.Database.MySQL",
           "Yeet.Graphics.Theme", "Yeet.Hardware.Serial",
           # the guarded modules converted to loud-fail (O-NULLGUARD): guards removed, docs added
           #
           "Yeet.Foundation.Reflect", "Yeet.Media.Audio", "Yeet.Graphics.Bitmap", "Yeet.Graphics.RichText",
           # Crypto: fully mechanical (needs <argon2.h> on the include path to parse, as the build host has)
           "Yeet.Foundation.Crypto",
           # Core + Data: full generated:true — value-type properties from marks, everything else sugar
           "Yeet.Core", "Yeet.Foundation.Data"):
    check(f"{ns} regenerates identically", gen(ROOT, ns) == committed(ns))

print("1b. Core/Data generated:true specifics (always_linked passthrough, value-type props, sugar):")
_core = gen(ROOT, "Yeet.Core")
check("Core carries always_linked (new stub->manifest passthrough)", _core.get("always_linked") is True)
check("Core value-struct fields surface as properties (Match.value field, MatchResult.count field)",
      _core.get("properties", {}).get("Match", {}).get("value", {}).get("call") == "{recv}.value"
      and _core.get("properties", {}).get("MatchResult", {}).get("count", {}).get("call") == "{recv}.count")
# a marked get_X getter is the no-argument QUERY selector X, not a property
_ms_len = next((s for r in _core.get("routing", []) if r.get("receiver_type") == "MutableString"
                for s in r.get("selectors", []) if s.get("selector") == "length"), {})
check("Core get_ accessor is a query selector (MutableString length -> {recv}->get_length(), query)",
      _ms_len.get("call") == "{recv}->get_length()" and _ms_len.get("query") is True
      and "length" not in (_core.get("properties", {}).get("MutableString") or {}))
_data = gen(ROOT, "Yeet.Foundation.Data")
def _sel1(mani, rt, form, name):
    for r in mani.get("routing", []):
        if r["receiver_type"] == rt and r.get("receiver_form") == form:
            for s in r["selectors"]:
                if s["selector"] == name: return s
    return {}
# null_safety A (rev 2): a YEET_OPTIONAL value accessor declares its value type AND keeps the `?`.
check("Data value accessors are YEET_OPTIONAL (stringValue -> String?, intValue -> Int?, not None)",
      _sel1(_data, "DataTree", "ptr", "stringValue").get("returns") == "String?"
      and _sel1(_data, "DataTree", "ptr", "intValue").get("returns") == "Int?")
check("Data Serializable is a bare export", "Serializable" in _data.get("exports", []))

print("2. B-4a receiver-first free functions (YEET_SELF):")
m = gen(FIXROOT, "Yeet.Fixture.Math")
N = "::Yeet::Fixture::Math"
exp_float = [("sqrt", f"{N}::yeet_float_sqrt({{recv}})", "Float"),
             ("pow:", f"{N}::yeet_float_pow({{recv}}, {{0}})", "Float"),
             ("clamp:max:", f"{N}::yeet_float_clamp_max({{recv}}, {{0}}, {{1}})", "Float"),
             ("toString", f"{N}::yeet_float_toString({{recv}})", "String")]
check("Float group matches", group(m, "Float", "value") == exp_float)
check("Int group matches", group(m, "Int", "value") == [("mod:", f"{N}::yeet_int_mod({{recv}}, {{0}})", "Int")])
check("primitives in exports, none in types", m["exports"] == ["Float", "Int"] and m.get("types", {}) == {})

print("3. B-4b value-struct field readers/setters + value init (YEET_GET/YEET_SET):")
s = gen(FIXROOT, "Yeet.Fixture.Style")
S = "::Yeet::Fixture::Style"
check("Palette exported with a value types entry",
      s.get("types", {}).get("Palette") == {"cpp": f"{S}::Palette", "form": "value"})
check("value init -> aggregate T{} with no returns",
      group(s, "Palette", "static") == [("init", f"{S}::Palette{{{{}}}}", None)])
check("readers typed, set-only field has no reader, unmarked hidden",
      group(s, "Palette", "value") == [("background", "{recv}.background", "String"),
                                        ("fontSize", "{recv}.fontSize", "Int"),
                                        ("setAccent:", "({recv}.accent = {0}, {recv})", None)])
check("class exported via a marked field alone (Readout.label, secret hidden)",
      group(s, "Readout", "value") == [("label", "{recv}.label", "String")])

print("4. B-4c per-arg hint marks + stub sugar (YEET_AS_STRING/AS_DOUBLE/HANDLER_SELF/SPREAD):")
c = gen(FIXROOT, "Yeet.Fixture.Coll")
C = "::Yeet::Fixture::Coll"
check("as_string hint coexists with the derived param_type",
      {"selector": "add:", "call": "{recv}->add({0})", "returns": "void",
       "param_types": ["String"], "as_string": [0]} in sels(c, "Bag", "ptr"))
check("as_double is DERIVED from a double parameter (no mark; marks audit 2026-10-27)",
      {"selector": "scale:by:", "call": "{recv}->scale({0}, {1})", "returns": "void",
       "param_types": ["Int", "Float"], "as_double": [1]} in sels(c, "Bag", "ptr"))
check("an object handler slot keeps its type (self_args retired; a `self` there is a shared owner by codegen rule)",
      {"selector": "watch:handler:", "call": f"{C}::Bag::watch({{0}}, {{1}})", "returns": "void",
       "param_types": ["String", "Bag"]} in sels(c, "Bag", "static"))
check("spread_arg drops the all-None param_types (free fn)",
      sels(c, "String", "value") == [{"selector": "formatWith:",
       "call": f"{C}::yeet_coll_format({{recv}}, {{0}})", "returns": "String", "spread_arg": 0}])
check("stub sugar merged verbatim; receiver added to exports",
      sels(c, "Array", "static") == [{"selector": "initWithType:", "call": "::std::vector<{0}>()",
       "type_args": [0], "returns": "Array"}] and "Array" in c["exports"])
# (Step C, S9) a stub `serialized` list tags that type's `types` entry; opt-in, so a type not listed
# (Style's Palette at section 3, every other module's types entry) carries no `serialized` key.
check("stub `serialized` tags the type entry serialized:true (Step C S9)",
      c.get("types", {}).get("Bag", {}).get("serialized") is True)


def desc_of(mani, rt, form, selname):
    for r in mani["routing"]:          # every group for the receiver (sugar and header groups can both exist)
        if r["receiver_type"] == rt and r.get("receiver_form") == form:
            for s in r["selectors"]:
                if s["selector"] == selname:
                    return s.get("description")
    return None


print("5. O-DESC: /// behaviour docs harvested into `description` (only ///, not //):")
lg = gen(ROOT, "Yeet.Foundation.Logging")
check("selector /// harvested (Logging debug:)",
      desc_of(lg, "Logger", "ptr", "debug:") == "Log at debug level.")
check("query /// harvested (Logger level, a get_level getter)",
      desc_of(lg, "Logger", "ptr", "level") == "The current threshold level.")
check("fixture /// harvested (Math sqrt)",
      desc_of(gen(FIXROOT, "Yeet.Fixture.Math"), "Float", "value", "sqrt") == "Square root.")
check("plain // is NOT harvested (Coll add: has no description)",
      desc_of(c, "Bag", "ptr", "add:") is None)

print("6. B-5 Geometry generator features (ctor-with-args + YEET_PROP):")
# value ctor-with-args: ::NS::T({0}, {1}), returns the type, param_types from the C++
# signature (Onevalue phase 6: the generated boundary converts by the declared type;
# before phase 6 a ctor-with-args carried none); YEET_API_AS required.
check("value ctor-with-args -> ::NS::T({0}, ...) with returns",
      group(s, "Point", "static") == [("x:y:", f"{S}::Point({{0}}, {{1}})", "Point")])
check("ctor-with-args entry carries param_types from the signature (phase 6)",
      [e.get("param_types") for e in (sels(s, "Point", "static") or [])] == [["Float", "Float"]])
check("the marked ctor-with-args is the only Point constructor emitted",
      [e["selector"] for e in (sels(s, "Point", "static") or [])] == ["x:y:"])
check("YEET_PROP fields -> dot-access properties {recv}.f (no description here)",
      (s.get("properties") or {}).get("Point") ==
      {"x": {"call": "{recv}.x", "returns": "Float"}, "y": {"call": "{recv}.y", "returns": "Float"}})
# ptr-form ctor-with-args lowers to make_shared, returning the type.
check("ptr ctor-with-args -> make_shared<...>({0}) with returns and param_types (phase 6)",
      {"selector": "withCapacity:", "param_types": ["Int"], "call": f"::std::make_shared<{C}::Bag>({{0}})", "returns": "Bag"}
      in (sels(c, "Bag", "static") or []))
# a YEET_PROP field's /// is harvested as the property's description (O-DESC on properties).
gm = gen(ROOT, "Yeet.Foundation.Geometry")
check("YEET_PROP /// harvested as the property description (Geometry Vec3.x)",
      (((gm.get("properties") or {}).get("Vec3") or {}).get("x") or {}).get("description") == "The x component.")

print("7. B-5 bare exports + emit_types flag (Stream/Timer features):")
k = gen(FIXROOT, "Yeet.Fixture.Sink")
check("bare export in `exports`, with no routing / property / types entry",
      "Drainable" in k["exports"] and group(k, "Drainable", "value") is None
      and group(k, "Drainable", "static") is None and "Drainable" not in (k.get("properties") or {}))
check("emit_types:false suppresses the module `types` table",
      "types" not in k)
def _sel(m, rt, form, name):
    return next((x for r in m["routing"] if r["receiver_type"] == rt and r.get("receiver_form") == form
                 for x in r["selectors"] if x["selector"] == name), None)
check("selectors still emit with emit_types:false, and Jar has no property table (L2)",
      (_sel(k, "Jar", "ptr", "label") or {}).get("call") == "{recv}->get_label()"
      and "Jar" not in (k.get("properties") or {}))
# the macro-position guarantee the Timer rollout surfaced: a module that includes another marked
# module (which #undefs YEET_API) must still see every YEET_API selector — Timer has all four.
tm = gen(ROOT, "Yeet.Foundation.Timer")
check("YEET_API selectors survive a marked-module include (Timer start:/stop:/cancel:)",
      {"start:", "stop:", "cancel:", "register:withInterval:"} ==
      {s["selector"] for s in (sels(tm, "BackgroundTimer", "static") or [])})

print("8-9. L2 queries (a method is sent; YEET_PROP marks fields only):")
check("a marked const no-argument get_X getter is the query selector X (Jar label)",
      (_sel(k, "Jar", "ptr", "label") or {}).get("query") is True
      and (_sel(k, "Jar", "ptr", "label") or {}).get("returns") == "String")
check("/// @query flags a plain-named read (Jar ready)",
      _sel(k, "Jar", "ptr", "ready") == {"selector": "ready", "call": "{recv}->ready()", "returns": "Bool", "query": True})
check("without the directive a plain-named method is an ordinary selector (Jar size)",
      (_sel(k, "Jar", "ptr", "size") or {}).get("call") == "{recv}->size()"
      and "query" not in (_sel(k, "Jar", "ptr", "size") or {}))
check("YEET_API_AS renames the query (Jar itemCount -> count), and @query stays out of descriptions",
      _sel(k, "Jar", "ptr", "count") == {"selector": "count", "call": "{recv}->itemCount()", "returns": "Int", "query": True}
      and _sel(k, "Jar", "ptr", "itemCount") is None)
ff = gen(ROOT, "Yeet.System.FFI")
check("real FFI Pointer isNull/address are value-receiver query selectors, not properties",
      (_sel(ff, "Pointer", "value", "isNull") or {}).get("call") == "{recv}.isNull()"
      and (_sel(ff, "Pointer", "value", "isNull") or {}).get("query") is True
      and (_sel(ff, "Pointer", "value", "address") or {}).get("call") == "{recv}.address()"
      and "Pointer" not in (ff.get("properties") or {}))
om = gen(ROOT, "Yeet.Foundation.OS")
check("real OS Process pid and ProcessResult stdout (stdoutBytes) are query selectors",
      (_sel(om, "Process", "ptr", "pid") or {}).get("call") == "{recv}->pid()"
      and (_sel(om, "ProcessResult", "value", "stdout") or {}).get("call") == "{recv}.stdoutBytes()"
      and not ((om.get("properties") or {}).get("Process") or {}).get("pid"))

# the refusals: YEET_PROP on a method, and @query on a member that is not a no-argument const read
import shutil, tempfile
def _gen_bad(member):
    t = tempfile.mkdtemp(prefix="gm_l2_")
    try:
        src = os.path.join(FIXROOT, "platform", "modules", "Yeet.Fixture.Sink")
        dst = os.path.join(t, "platform", "modules", "Yeet.Fixture.Sink")
        shutil.copytree(src, dst)
        h = os.path.join(dst, "extern", "yeet_fixture_sink.h")
        txt = open(h).read().replace("    static ::std::shared_ptr<Jar> make()", member + "\n    static ::std::shared_ptr<Jar> make()")
        open(h, "w").write(txt)
        r = subprocess.run([sys.executable, "-I", TOOL, t, "Yeet.Fixture.Sink"], capture_output=True, text=True)
        return r.returncode, r.stderr
    finally:
        shutil.rmtree(t, ignore_errors=True)
rc, err = _gen_bad("    YEET_PROP int64_t depth() const { return 0; }")
check("YEET_PROP on a method is refused, and the manifest is not written",
      rc != 0 and "YEET_PROP marks a field" in err and "mark it YEET_API" in err)
rc, err = _gen_bad("    /// @query\n    YEET_API void shake() const {}")
check("@query on a void member is refused", rc != 0 and "@query" in err)
rc, err = _gen_bad("    /// @query\n    YEET_API bool fill(int64_t n) const { return n > 0; }")
check("@query on a member with an argument is refused", rc != 0 and "@query" in err)

print("10. B-NET generator features (closure param_type, Array element_type, materialized handle types):")
# Closures carry the handler's argument type, derived from std::function<void(Arg)>. The key
# regression: a shared_ptr nested in the handler (onConnection: function<void(shared_ptr<Socket>)>)
# must read as a closure carrying Socket, NOT be mis-resolved by map_type to a plain Socket param.
sk = gen(ROOT, "Yeet.Net.Sockets")
def sel_of(mani, rt, form, name):
    for s in sels(mani, rt, form) or []:
        if s["selector"] == name: return s
    return None
onr, onc = sel_of(sk, "Socket", "ptr", "onReadable:"), sel_of(sk, "Socket", "ptr", "onConnection:")
onw = sel_of(sk, "Socket", "ptr", "onWritable:")
# a Socket handler slot is on the `loop` lane with the Socket as its owner.
check("closure arg type derived from std::function<void(Bytes)> (onReadable:)",
      onr.get("closure_args") == {"0": {"param_type": "Bytes", "lane": "loop", "async": False, "owner": "Socket"}} and "param_types" not in onr)
check("shared_ptr inside the handler is a closure, not a plain param (onConnection:)",
      onc.get("closure_args") == {"0": {"param_type": "Socket", "lane": "loop", "async": False, "owner": "Socket"}} and "param_types" not in onc)
check("a void() handler is a closure slot with lane and owner, no param_type (onWritable:)",
      onw.get("closure_args") == {"0": {"no_payload": True, "lane": "loop", "async": False, "owner": "Socket"}})   # no_payload
# A std::vector<T> query keeps its element type (HTTPResponse headers -> Array#String).
# (Check the relevant keys, not an exact dict — the selector also carries a harvested description.)
ht = gen(ROOT, "Yeet.Net.HTTP")
hdr_q = _sel(ht, "HTTPResponse", "value", "headers") or {}
check("vector<string> query carries element_type (HTTP headers)",
      hdr_q.get("call") == "{recv}.get_headers()" and hdr_q.get("returns") == "Array"
      and hdr_q.get("element_type") == "String" and hdr_q.get("query") is True)
# A handle Yeet holds but sends no selector to still gets a types entry, materialized from routing
# (TLSContext: returned by its own serverWithCertFile:keyFile:, passed to TLSSocket acceptOn:context:).
check("materialized types entry for a passed-but-not-messaged handle (Sockets TLSContext)",
      sk.get("types", {}).get("TLSContext") == {"cpp": "::std::shared_ptr<::Yeet::Net::Sockets::TLSContext>", "form": "ptr",
                                                "lane_kind": "service"}
      and not any(r["receiver_type"] == "TLSContext" and r["receiver_form"] == "ptr" for r in sk["routing"]))
# YEET_OPTIONAL: a std::optional<T> return declares T when marked (default is no return — the OS
# readLine/environment: convention). And a vector<shared_ptr<T>> return is Array, not the element.
sq = gen(ROOT, "Yeet.Database.SQLite")
def _sel(mani, rt, form, name):
    for r in mani["routing"]:
        if r["receiver_type"] == rt and r.get("receiver_form") == form:
            for s in r["selectors"]:
                if s["selector"] == name: return s
    return {}
check("YEET_OPTIONAL unwraps an optional<T> return to its value type, kept nullable (SQLite DBRow int: -> Int?)",
      _sel(sq, "DBRow", "ptr", "int:").get("returns") == "Int?"
      and _sel(sq, "DBRow", "ptr", "text:").get("returns") == "String?")
check("vector<shared_ptr<T>> return is Array, not its element (SQLite DB query:)",
      _sel(sq, "DB", "ptr", "query:").get("returns") == "Array")
# B-Serial: a `handle` type is the bare C++ type (not shared_ptr) + a release; close/isOpen are
# auto-emitted from the NativeHandle base contract; the stub's flat C `abi` block is passed through.
se = gen(ROOT, "Yeet.Hardware.Serial")
check("handle type is the bare C++ type with a release (Serial SerialPort)",
      se.get("types", {}).get("SerialPort") ==
      {"cpp": "::Yeet::Hardware::Serial::SerialPort", "form": "handle", "release": "yeet_hardware_serial_close",
       "lane_kind": "handle"})
_handle_sels = {s["selector"] for r in se["routing"]
                if r["receiver_type"] == "SerialPort" and r.get("receiver_form") == "handle"
                for s in r["selectors"]}
check("handle auto-gets the NativeHandle close/isOpen contract (Serial)",
      {"close", "isOpen"} <= _handle_sels)
check("module abi block is passed through from the stub (Serial)",
      se.get("abi", {}).get("yeet_hardware_serial_close", {}).get("ret") == "void"
      and se["abi"]["yeet_hardware_serial_open"]["params"] == ["cstr", "i64"])

print("11. O-NULLGUARD: converted guarded modules emit plain sends, no null-guard (loud-fail):")
def _all_calls(mani):
    for r in mani.get("routing", []):
        for s in r.get("selectors", []):
            yield s.get("call", "")
    for props in (mani.get("properties") or {}).values():
        for e in props.values():
            if isinstance(e, dict): yield e.get("call", "")
def _has_guard(c):
    # the two committed guard shapes: value ternary `({recv} ? THEN : default)` and the
    # void IIFE `[&](){ if ({recv}) BODY; }()`. Neither may survive conversion.
    return c.startswith("({recv} ? ") or c.startswith("[&](){{ if ({recv})")
for ns in ("Yeet.Foundation.Reflect", "Yeet.Media.Audio", "Yeet.Graphics.Bitmap",
           "Yeet.Graphics.RichText", "Yeet.Foundation.Crypto"):
    check(f"{ns} has no null-guard in any call", not any(_has_guard(c) for c in _all_calls(gen(ROOT, ns))))
# and the plain send is what's actually emitted in place of each guard shape (Bitmap: both shapes)
bm = gen(ROOT, "Yeet.Graphics.Bitmap")
check("Bitmap setPixel is a plain void send (was a lambda/IIFE guard)",
      _sel(bm, "Bitmap", "ptr", "setPixel:y:to:").get("call") == "{recv}->setPixel({0}, {1}, {2})")
check("Bitmap width query is a plain get_ accessor (was a ternary guard)",
      (_sel(bm, "Bitmap", "ptr", "width") or {}).get("call") == "{recv}->get_width()")

# Core stays generated:false — its 13 console guards were removed directly in the hand-authored manifest
# (targeted loud-fail, not a full generated:true conversion), so assert on the committed manifest itself.
def _no_guards_committed(ns):
    m = committed(ns)
    # also catch Data's traverse void-closure guard shape `(void)(({recv}) ? ... : false)`
    def g(c): return _has_guard(c) or (isinstance(c, str) and c.startswith("(void)(({recv})"))
    return (not any(g(s.get("call", "")) for r in m.get("routing", []) for s in r.get("selectors", []))
            and not any(g(e.get("call", "")) for ps in (m.get("properties") or {}).values()
                        for e in ps.values() if isinstance(e, dict)))
check("Core committed manifest carries no null-guard (ConsoleStream/ConsoleInputStream loud-fail)",
      _no_guards_committed("Yeet.Core"))
# Data stays generated:false too — the 35 DataTree guards (incl. the traverse void-closure form) were
# stripped in the hand-authored manifest; NilTests/DataTests/BoolTests/JSONTests migrated to match.
check("Data committed manifest carries no null-guard (DataTree loud-fail)",
      _no_guards_committed("Yeet.Foundation.Data"))
# Stripping a guard off a non-atomic call (hasKey: -> `_get_child(..) != nullptr`) must keep an outer paren,
# or codegen's `![x hasKey:k]` becomes `!x->_get_child(k) != nullptr` → `(!ptr) != nullptr` (bool != nullptr).
import re as _re
for _rt, _ps, _c in [(r["receiver_type"], s.get("selector"), s.get("call", ""))
                     for r in committed("Yeet.Foundation.Data").get("routing", []) for s in r["selectors"]]:
    if _re.search(r'(?<![<>=!])(!=|==|&&|\|\|)(?!=)', _c):
        check(f"Data {_ps} call is parenthesized (precedence-safe under ! / binary ops)",
              _c.startswith("(") and _c.endswith(")"))

print("13. Crypto: mechanical (API_AS renames, property-only PEM accessors, param_types refinement):")
cr = gen(ROOT, "Yeet.Foundation.Crypto")
check("Password hash:iterations: comes from YEET_API_AS on hashWithIterations",
      _sel(cr, "Password", "static", "hash:iterations:").get("call")
      == "::Yeet::Foundation::Crypto::Password::hashWithIterations({0}, {1})")
check("KeyPair publicPEM/privatePEM are query selectors (plain-named accessors, /// @query)",
      all((_sel(cr, "KeyPair", "ptr", n) or {}).get("call") == "{recv}->" + n + "()"
          and (_sel(cr, "KeyPair", "ptr", n) or {}).get("query") is True for n in ("publicPEM", "privatePEM"))
      and "KeyPair" not in (cr.get("properties") or {}))
# the committed omitted param_types on Base64 encode:/decode:; the generator adds them (a refinement,
# consistent with Hash.sha256: and every other String selector).
check("Base64 encode:/decode: gain param_types [String] (refinement over committed)",
      _sel(cr, "Base64", "static", "encode:").get("param_types") == ["String"]
      and _sel(cr, "Base64", "static", "decode:").get("param_types") == ["String"])

print("14. O-DESC sugar/enum/template/inheritance harvest (a sugar selector takes its backing decl's ///):")
# free function backing a sugar selector
check("sugar free-fn doc (Core Float.sqrt <- yeet_float_sqrt ///)",
      desc_of(_core, "Float", "value", "sqrt") == "Square root.")
# instance method backing a sugar selector (YeetSet, keyed under the de-Yeeted 'Set')
check("sugar instance-method doc (Core Set.add: <- YeetSet::add ///)",
      desc_of(_core, "Set", "value", "add:") == "Adds a value to the set; a duplicate is ignored.")
# function TEMPLATE backing a sugar selector (yeet_array_map{elem_targ})
check("sugar function-template doc (Core Array.map: <- yeet_array_map ///)",
      desc_of(_core, "Array", "value", "map:") == "A new array holding the closure's result for each element.")
# inherited method resolved via the unique-name fallback (writeText is defined on the Stream base)
check("sugar inherited-method doc (Core ConsoleStream.writeText: <- Stream::writeText ///)",
      desc_of(_core, "ConsoleStream", "ptr", "writeText:") == "Writes a string to the stream.")
# chained call: the tail method is the semantic one (instance().styleFor), not instance()
_theme = gen(ROOT, "Yeet.Graphics.Theme")
check("sugar chained-call tail doc (Theme styleFor: <- ThemeRegistry::styleFor, not instance())",
      desc_of(_theme, "ThemeRegistry", "static", "styleFor:") == "The resolved component style for a role.")
# DataTree's marked methods and its sugar are two separate (DataTree, ptr) groups, so scan all groups.
def _desc_any(mani, rt, selname):
    for r in mani.get("routing", []):
        if r.get("receiver_type") == rt:
            for s in r.get("selectors", []):
                if s.get("selector") == selname: return s.get("description")
    return None
# a method embedded in a larger expression is NOT auto-harvested; hasKey: is documented by an
# explicit stub `description` instead (precision guard: the generator must not pull _get_child's
# doc into hasKey: — if it had, the text below would differ). O-DESC pass,.
check("embedded-call not auto-harvested; Data hasKey: documented from the stub",
      _desc_any(_data, "DataTree", "hasKey:") == "True when a child with the given key exists.")
# templated MEMBER function backing a sugar selector (DataTree::traverse)
check("sugar template-member doc (Data traverse <- DataTree::traverse ///)",
      (_desc_any(_data, "DataTree", "traverse") or "").startswith("Visits this node and its descendants"))
# an `enums` export is manifest.enums.<Name>: C++ spelling + cases, with
# each enumerator's /// as the case's description; it has NO routing group (cases are not selectors).
_lge = gen(ROOT, "Yeet.Foundation.Logging")
check("enum registry: Logging's LogLevel is in manifest.enums with its C++ spelling and five cases in order",
      _lge.get("enums", {}).get("LogLevel", {}).get("cpp") == "::Yeet::Foundation::Logging::LogLevel"
      and [c["name"] for c in _lge["enums"]["LogLevel"]["cases"]] == ["Debug", "Info", "Warn", "Error", "Fatal"]
      and [c["value"] for c in _lge["enums"]["LogLevel"]["cases"]] == [0, 1, 2, 3, 4])
check("enum registry: the enumerator /// is the case's description (LogLevel.Debug)",
      _lge["enums"]["LogLevel"]["cases"][0].get("description") == "The most detailed level, for tracing execution step by step.")
check("enum registry: an enum is exported but has no routing group (no static Int selectors)",
      "LogLevel" in _lge.get("exports", []) and not any(r.get("receiver_type") == "LogLevel" for r in _lge.get("routing", [])))
check("enum registry: setLevel: takes the enum typed (the explicit interface)",
      _sel(_lge, "Logger", "ptr", "setLevel:").get("param_types") == ["LogLevel"])

print("15. null-safety Option A (NonNull<T>; nullability derived from the C++ type for every module):")
nf = gen(FIXROOT, "Yeet.Fixture.Null")
NF = "::Yeet::Fixture::Null"
check("the flag passes through to the manifest", nf.get("derive_ptr_nullability") is True)
check("NonNull<T> static return -> non-optional T, call decays with .shared()",
      _sel(nf, "Table", "static", "open:") == {"selector": "open:", "call": f"{NF}::Table::open({{0}}).shared()", "returns": "Table",
                                               "description": "Open a table; throws on failure, so the result is never null.", "param_types": ["String"]})
check("NonNull<T> instance return -> T with {recv}->m().shared()",
      _sel(nf, "Table", "ptr", "first").get("call") == "{recv}->first().shared()" and _sel(nf, "Table", "ptr", "first").get("returns") == "Row")
check("bare shared_ptr<T> return -> T? (call unchanged)",
      _sel(nf, "Table", "ptr", "find:").get("returns") == "Row?" and _sel(nf, "Table", "ptr", "find:").get("call") == "{recv}->find({0})")
check("TPtr alias return follows the same rule (RowPtr -> Row?)", _sel(nf, "Table", "ptr", "last").get("returns") == "Row?")
check("vector<shared_ptr<T>> stays Array, value-by-value stays T",
      _sel(nf, "Table", "ptr", "all").get("returns") == "Array" and _sel(nf, "Table", "ptr", "origin").get("returns") == "Pt")
check("a value optional<T> return -> Int? by its type (YEET_OPTIONAL retired)", _sel(nf, "Table", "ptr", "count").get("returns") == "Int?")
check("get_ query accessors: NonNull -> T with .shared(); bare -> T?",
      _sel(nf, "Table", "ptr", "head") == {"selector": "head", "call": "{recv}->get_head().shared()", "returns": "Row",
                                           "description": "The head row (a query; never null).", "query": True}
      and _sel(nf, "Table", "ptr", "tail").get("returns") == "Row?" and _sel(nf, "Table", "ptr", "tail").get("call") == "{recv}->get_tail()")
check("YEET_SELF free fn returning NonNull<T> -> T, call decays",
      group(nf, "Int", "value") == [("row", f"{NF}::yeet_int_row({{recv}}).shared()", "Row")])
check("a T? return still materializes T's types entry", nf.get("types", {}).get("Row", {}).get("form") == "ptr")
# the retired legacy mode: an UNFLAGGED stub is a generator error, not a fallback
_r = subprocess.run([sys.executable, "-I", TOOL, FIXROOT, "Yeet.Fixture.Legacy"], capture_output=True, text=True)
check("a stub without derive_ptr_nullability is refused outright (exit 2, names the flag)",
      _r.returncode == 2 and "derive_ptr_nullability" in _r.stderr and _r.stdout.strip() == "")
# every refusal FAILS the run: exit 2, no manifest, each named on stderr.
# Yeet.Fixture.Refused holds one of every refused shape — retired marks, an exported closure slot with
# no owner (plain and behind a typedef), and the stub-key checks (slot index, retired key, ghost names).
_r = subprocess.run([sys.executable, "-I", TOOL, FIXROOT, "Yeet.Fixture.Refused"], capture_output=True, text=True)
print("7b. refusals (Yeet.Fixture.Refused):")
check("a refused module exits 2 and writes no manifest", _r.returncode == 2 and _r.stdout.strip() == "")
for needle in ("Thing::maybe: YEET_NULLABLE is retired", "Thing::contradiction: YEET_NULLABLE is retired",
               "Thing::count: YEET_OPTIONAL is retired", "Thing::scale: YEET_AS_DOUBLE is retired",
               "Thing::watch: YEET_HANDLER_SELF is retired", "Thing::later: YEET_THREAD_CLOSURE is retired",
               "ctor Thing(...) with parameters needs YEET_API_AS",
               "Thing::onThing: parameter 0 is a closure (std::function) with no YEET_CLOSURE_OWNER(0",
               "Thing::onAlias: parameter 0 is a closure (std::function) with no YEET_CLOSURE_OWNER(0",
               "sugar Thing badSlot:: as_string names slot 1, but the call template has no {1}",
               "sugar Thing oldSelf:: `self_args` is retired",
               "sugar Thing ghostOwner:: closure slot 0 owner 'NoSuchClass' is neither",
               "sugar Thing ghostBase:: closure slot 0 callback_class.base '::Yeet::Nowhere::Phantom' is not a class",
               "sugar Thing noSlot:: closure_args slot 0 has no {0} in the call template",
               "enums: 'NoSuchEnum' is not an enum declared in this module's header"):
    check(f"refused: {needle[:60]}…", needle in _r.stderr)
check("the summary line counts them", "15 declaration(s) refused" in _r.stderr)
# the pilot: SQLite is the first converted module (derive_ptr_nullability set; DB::open wrapped NonNull)
check("pilot SQLite: derive flag in manifest, open: -> DB via .shared(), queryOne: -> DBRow? (bare, no mark)",
      sq.get("derive_ptr_nullability") is True
      and _sel(sq, "DB", "static", "open:").get("returns") == "DB"
      and _sel(sq, "DB", "static", "open:").get("call") == "::Yeet::Database::SQLite::DB::open({0}).shared()"
      and _sel(sq, "DB", "ptr", "queryOne:").get("returns") == "DBRow?"
      and _sel(sq, "DB", "ptr", "queryOne:params:").get("returns") == "DBRow?")
# Batch 2 (MySQL, WebSocket, HTTP, Sockets): each verified against its .cpp — a factory that throws
# is NonNull<T> (call decays), one that hands back nil stays bare (T?), and the flag is in every manifest.
_my, _ws, _ht, _sk = (gen(ROOT, "Yeet.Database.MySQL"), gen(ROOT, "Yeet.Net.WebSocket"),
                      gen(ROOT, "Yeet.Net.HTTP"), gen(ROOT, "Yeet.Net.Sockets"))
check("batch 2: all four manifests carry derive_ptr_nullability",
      all(m.get("derive_ptr_nullability") is True for m in (_my, _ws, _ht, _sk)))
check("batch 2 MySQL (follow-up 5): connect throws when unreachable -> MySQLDB with .shared() (both entry points); queryOne: -> MySQLRow?",
      _sel(_my, "MySQL", "static", "connect:port:database:user:password:").get("returns") == "MySQLDB"
      and _sel(_my, "MySQL", "static", "connect:port:database:user:password:").get("call", "").endswith(").shared()")
      and _sel(_my, "MySQL", "static", "connectFromConfig:").get("returns") == "MySQLDB"
      and _sel(_my, "MySQLDB", "ptr", "queryOne:").get("returns") == "MySQLRow?")
check("batch 2 WebSocket (follow-up 5): every factory throws -> WebSocketConn; receive stays WebSocketMessage? (nil on close)",
      all(_sel(_ws, "WebSocket", "static", s_).get("returns") == "WebSocketConn" and _sel(_ws, "WebSocket", "static", s_).get("call", "").endswith(").shared()")
          for s_ in ("connect:", "connectVerify:verify:", "accept:", "acceptSecure:"))
      and _sel(_ws, "WebSocketConn", "ptr", "receive").get("returns") == "WebSocketMessage?")
check("batch 2 HTTP: the five make_shared factories are NonNull -> T with .shared()",
      _sel(_ht, "CancelToken", "static", "create") .get("call") == "::Yeet::Net::HTTP::CancelToken::create().shared()"
      and _sel(_ht, "HTTPOptions", "static", "create").get("returns") == "HTTPOptions"
      and _sel(_ht, "AsyncHTTP", "static", "get:").get("call") == "::Yeet::Net::HTTP::AsyncHTTP::get({0}).shared()"
      and _sel(_ht, "AsyncHTTP", "static", "request:url:body:headers:options:").get("returns") == "AsyncRequest")
check("batch 2 Sockets (follow-up 5): TCP listen/accept/connect throw -> Socket (sugar connect:port: too, with .shared()); acceptTimeoutMs: stays Socket?; UDP/TLS factories are NonNull",
      all(_sel(_sk, "Socket", "static", s_).get("returns") == "Socket" and _sel(_sk, "Socket", "static", s_).get("call", "").endswith(").shared()")
          for s_ in ("listenOnPort:", "listenOnHost:port:", "connect:port:timeoutMs:", "connect:port:"))
      and _sel(_sk, "Socket", "ptr", "accept").get("returns") == "Socket" and _sel(_sk, "Socket", "ptr", "accept").get("call") == "{recv}->accept().shared()"
      and _sel(_sk, "Socket", "ptr", "acceptTimeoutMs:").get("returns") == "Socket?"
      and _sel(_sk, "UDPSocket", "static", "new").get("call") == "::Yeet::Net::Sockets::UDPSocket::makeNew().shared()"
      and _sel(_sk, "TLSContext", "static", "serverWithCertFile:keyFile:").get("returns") == "TLSContext"
      and _sel(_sk, "TLSSocket", "static", "connect:port:verify:").get("call") == "::Yeet::Net::Sockets::TLSSocket::connectVerify({0}, {1}, {2}).shared()"
      and _sel(_sk, "TLSSocket", "static", "acceptOn:context:").get("returns") == "TLSSocket")
# Batch 3 — same discipline, each return read against its code.
# Crypto's header includes <argon2.h>; where that is missing the whole Crypto regen fails (see section 1), so its
# batch checks are skipped rather than failed here.
_rf, _os, _dt, _lg = (gen(ROOT, "Yeet.Foundation.Reflect"), gen(ROOT, "Yeet.Foundation.OS"),
                           gen(ROOT, "Yeet.Foundation.Data"), gen(ROOT, "Yeet.Foundation.Logging"))
check("batch 3: Reflect/OS/Data/Logging manifests carry derive_ptr_nullability",
      all(m.get("derive_ptr_nullability") is True for m in (_rf, _os, _dt, _lg)))
check("batch 3 Reflect: both Mirror factories are NonNull (an EMPTY Mirror for nil, never nil)",
      _sel(_rf, "Mirror", "static", "reflecting:").get("call") == "::Yeet::Foundation::Reflect::Mirror::reflecting({0}).shared()"
      and _sel(_rf, "Mirror", "ptr", "mirrorForField:") .get("call") == "{recv}->mirrorForField({0}).shared()"
      and _sel(_rf, "Mirror", "ptr", "mirrorForField:").get("returns") == "Mirror")
check("batch 3 OS (follow-up 5): File open*/FileLock lock*/Process start*/FileWatcher watch:/UnixSocket connect*,listen*,accept are NonNull; tryLock*, next, acceptTimeoutMs: are T?",
      all(_sel(_os, "File", "static", s_).get("call", "").endswith(").shared()") for s_ in ("open:", "openForWriting:", "openForAppending:"))
      and _sel(_os, "FileLock", "static", "lockExclusive:").get("returns") == "FileLock"
      and _sel(_os, "FileLock", "static", "tryLockExclusive:").get("returns") == "FileLock?"
      and _sel(_os, "Process", "static", "start:directory:").get("call") == "::Yeet::Foundation::OS::Process::startInDir({0}, {1}).shared()"
      and _sel(_os, "FileWatcher", "static", "watch:").get("returns") == "FileWatcher"
      and _sel(_os, "FileWatcher", "static", "watch:").get("call", "").endswith(").shared()")
      and _sel(_os, "FileWatcher", "ptr", "next").get("returns") == "WatchEvent?"
      and all(_sel(_os, "UnixSocket", "static", s_).get("returns") == "UnixSocket" for s_ in ("connectPath:", "connectAbstract:", "listenOnPath:", "listenOnAbstract:"))
      and _sel(_os, "UnixSocket", "ptr", "accept").get("returns") == "UnixSocket"
      and _sel(_os, "UnixSocket", "ptr", "acceptTimeoutMs:").get("returns") == "UnixSocket?")
check("batch 3 Data: parsers/decoders + init are NonNull (DataTree, .shared()); at:/attribute:/tryParse:/childKey: stay DataTree?",
      all(_sel(_dt, rt_, "static", s_).get("call", "").endswith(").shared()") and _sel(_dt, rt_, "static", s_).get("returns") == "DataTree"
          for rt_, s_ in (("DataTree", "init"), ("JSON", "parse:"), ("XML", "parse:"), ("CSV", "parse:"), ("CSV", "parseWithHeader:"),
                          ("TOML", "parse:"), ("MessagePack", "decode:"), ("CBOR", "decode:")))
      and _sel(_dt, "JSON", "static", "tryParse:").get("returns") == "DataTree?"
      and _sel(_dt, "DataTree", "ptr", "at:").get("returns") == "DataTree?"
      and _sel(_dt, "DataTree", "ptr", "attribute:").get("returns") == "DataTree?"
      and _desc_any(_dt, "DataTree", "childKey:") is not None and _sel1(_dt, "DataTree", "ptr", "childKey:").get("returns") == "DataTree?")
check("batch 3 Logging: the single factory is NonNull",
      _sel(_lg, "Logger", "static", "initWithName:outputStream:").get("call") == "::Yeet::Foundation::Logging::Logger::initWithName({0}, {1}).shared()")
# A module that does not regenerate because its system headers are missing is a missing
# dependency of a selected module: a failure (module selection design §6). An EXCLUDED
# module is not part of this build: its checks are left out, by name.
sys.path.insert(0, os.path.join(ROOT, "platform", "transpiler"))
import platform_dirs as _pdirs  # noqa: E402
_EXCLUDED = set(_pdirs.selection(os.path.join(ROOT, "platform"))["excluded"])


def not_regenerated(label, ns, why):
    if ns in _EXCLUDED:
        print(f"  [LEFT OUT] {label}: {ns} is excluded from this platform build (platform/modules.local.json)")
    else:
        check(f"{label}: {ns} regenerates to its committed manifest (needs {why})", False)


_cr = gen(ROOT, "Yeet.Foundation.Crypto")
if _cr == committed("Yeet.Foundation.Crypto"):     # a box without <argon2.h> regenerates a partial manifest (section 1)
    check("batch 3 Crypto (follow-up 5): KeyPair factories and Certificate fromPEM:/fromDER: are NonNull (throw on failure)",
          _cr.get("derive_ptr_nullability") is True
          and all(_sel(_cr, "KeyPair", "static", s_).get("call", "").endswith(").shared()") for s_ in ("generateRSA:", "generateEC:", "fromPrivatePEM:", "fromPublicPEM:"))
          and _sel(_cr, "Certificate", "static", "fromPEM:").get("returns") == "Certificate"
          and _sel(_cr, "Certificate", "static", "fromDER:").get("returns") == "Certificate"
          and _sel(_cr, "Certificate", "static", "fromDER:").get("call", "").endswith(").shared()"))
else:
    not_regenerated("batch 3 Crypto checks", "Yeet.Foundation.Crypto", "<argon2.h>: libargon2-dev")
# Batch 4.
# Audio's header needs <alsa/asoundlib.h>; where it is missing its regen is partial (as Crypto's is
# without <argon2.h>), so its checks are gated on regen-equality.
_se = gen(ROOT, "Yeet.Hardware.Serial")
check("batch 4: Serial's manifest carries derive_ptr_nullability", _se.get("derive_ptr_nullability") is True)
check("batch 4 Serial: a value handle has no pointer return — open:baud: unchanged (bare SerialPort, no .shared())",
      _sel(_se, "SerialPort", "static", "open:baud:").get("returns") == "SerialPort"
      and _sel(_se, "SerialPort", "static", "open:baud:").get("call") == "::Yeet::Hardware::Serial::SerialPort::open({0}, {1})")
for _ns, _rt, _sels in (("Yeet.Media.Audio", "AudioClip", ("fromWavFile:", "fromFile:")),):
    _m = gen(ROOT, _ns)
    if _m == committed(_ns):
        check(f"batch 4 {_ns.split('.')[-1]}: factories throw -> NonNull with .shared()",
              _m.get("derive_ptr_nullability") is True
              and all(_sel(_m, _rt, "static", s_).get("call", "").endswith(").shared()") and _sel(_m, _rt, "static", s_).get("returns") == _rt for s_ in _sels))
    else:
        not_regenerated(f"batch 4 {_ns} checks", _ns, "<alsa/asoundlib.h>: libasound2-dev")
# Batch 5.
# Bitmap's stb include is in its .cpp only.
_bm, _rx, _mm = (gen(ROOT, "Yeet.Graphics.Bitmap"), gen(ROOT, "Yeet.Graphics.RichText"), gen(ROOT, "Yeet.System.Memory"))
check("batch 5: all three manifests carry derive_ptr_nullability",
      all(m.get("derive_ptr_nullability") is True for m in (_bm, _rx, _mm)))
check("batch 5 Bitmap (follow-up 5): blank, decoders and transforms are all NonNull -> Bitmap (decoders/transforms throw on failure)",
      _sel(_bm, "Bitmap", "static", "blankWidth:height:").get("call") == "::Yeet::Graphics::Bitmap::Bitmap::blank({0}, {1}).shared()"
      and _sel(_bm, "Bitmap", "static", "blankWidth:height:").get("returns") == "Bitmap"
      and all(_sel(_bm, "Bitmap", "static", s_).get("returns") == "Bitmap" and _sel(_bm, "Bitmap", "static", s_).get("call", "").endswith(").shared()") for s_ in ("fromFile:", "fromBytes:"))
      and all(_sel(_bm, "Bitmap", "ptr", s_).get("returns") == "Bitmap" and _sel(_bm, "Bitmap", "ptr", s_).get("call", "").endswith(").shared()") for s_ in ("resizeTo:height:", "crop:y:width:height:")))
check("batch 5 RichText/Memory (follow-up 5): create and every MemoryMap factory are NonNull -> T (the factories throw on failure)",
      _sel(_rx, "RichText", "static", "create").get("call") == "::Yeet::Graphics::RichText::RichText::create().shared()"
      and all(_sel(_mm, "MemoryMap", "static", s_).get("returns") == "MemoryMap" and _sel(_mm, "MemoryMap", "static", s_).get("call", "").endswith(").shared()")
              for s_ in ("mapFile:", "mapFileWritable:", "createShared:", "fromFd:size:")))
# Batch 6 (Core, UI, Stream + the pointer-free rest): every module now carries the flag; no YEET_NULLABLE remains.
# Every PRESENT module: a check of the tree's source (module selection design §3.10).
sys.path.insert(0, os.path.join(ROOT, "platform", "transpiler"))
import platform_dirs as _pdirs  # noqa: E402
_PRESENT = _pdirs.present_roots(os.path.join(ROOT, "platform"))
_PRESENT_MANIFESTS = [p for r in _PRESENT for p in glob.glob(os.path.join(r, "extern", "manifests", "*.manifest.json"))]
_PRESENT_HEADERS = [p for r in _PRESENT for p in glob.glob(os.path.join(r, "extern", "*.h"))]
# UI needs Blend2D to regenerate (its cpp/variants block), so its checks are gated on regen-equality like Crypto's.
check("batch 6: EVERY committed manifest carries derive_ptr_nullability",
      all(json.load(open(p_)).get("derive_ptr_nullability") is True
          for p_ in _PRESENT_MANIFESTS))
check("batch 6: no header in the tree still defines YEET_NULLABLE (bare is the only nullable signal now)",
      not any("#define YEET_NULLABLE" in open(h_).read()
              for h_ in _PRESENT_HEADERS))
# (Step C.6) MutableString is a serialized object: its two factories are NonNull (decay with
# .shared()); its mutators are VOID (they marshal to the home lane), no longer chainable.
check("batch 6 Core: MutableString's two factories are NonNull (sugar calls decay with .shared()); its mutators are void",
      _core.get("derive_ptr_nullability") is True
      and _sel1(_core, "MutableString", "static", "init").get("call") == "::Yeet::Core::MutableString::init().shared()"
      and _sel1(_core, "MutableString", "static", "initWithString:").get("call") == "::Yeet::Core::MutableString::initWithString({0}).shared()"
      and all(_sel1(_core, "MutableString", "ptr", s_).get("returns") in (None, "void")
              for s_ in ("append:", "appendLine:", "appendAll:", "appendLines:", "prepend:", "setTo:", "insert:at:", "deleteFrom:length:", "clear"))
      and _sel1(_core, "MutableString", "static", "init").get("description") == "A new, empty mutable string.")   # sugar_desc sees through .shared()
_st = gen(ROOT, "Yeet.Foundation.Stream")
check("batch 6 Stream: FileStream openForWriting:/openForAppending: and NetworkStream fromFd: are NonNull",
      _st.get("derive_ptr_nullability") is True
      and _sel(_st, "FileStream", "static", "openForWriting:").get("call") == "::Yeet::Foundation::Stream::FileStream::openForWriting({0}).shared()"
      and _sel(_st, "FileStream", "static", "openForAppending:").get("returns") == "FileStream"
      and _sel(_st, "NetworkStream", "static", "fromFd:").get("call") == "::Yeet::Foundation::Stream::NetworkStream::fromFd({0}).shared()")
_ui = gen(ROOT, "Yeet.Graphics.UI")
if _ui == committed("Yeet.Graphics.UI"):
    check("batch 6 UI: Menu addItem:... is NonNull; both itemWithKey: stay MenuItem? with no mark",
          _ui.get("derive_ptr_nullability") is True
          and _sel(_ui, "Menu", "value", "addItem:itemKey:shortcut:").get("call") == "{recv}.addItem({0}, {1}, {2}).shared()"
          and _sel(_ui, "Menu", "value", "itemWithKey:").get("returns") == "MenuItem?"
          and _sel(_ui, "MenuBar", "value", "itemWithKey:").get("returns") == "MenuItem?")
else:
    not_regenerated("batch 6 UI checks", "Yeet.Graphics.UI", "Blend2D")

print("17. Homelane (HOMELANE-design §6, bundle 1): the `/// @lane` directive -> lane_kind:")
ln = gen(FIXROOT, "Yeet.Fixture.Lane")
L = "::Yeet::Fixture::Lane"
check("class-level @lane -> types.<T>.lane_kind (handle / record / data)",
      ln["types"]["Port"] == {"cpp": f"::std::shared_ptr<{L}::Port>", "form": "ptr", "lane_kind": "handle"}
      and ln["types"]["Snapshot"].get("lane_kind") == "record" and ln["types"]["Note"].get("lane_kind") == "data")
check("the directive is left out of the class's and members' descriptions",
      not any("@lane" in json.dumps(v) for v in (ln.get("types"), ln.get("routing"), ln.get("properties"))))
check("a member `@lane service` -> lane_kind on its selector (Port writeLine:), the description intact",
      _sel(ln, "Port", "ptr", "writeLine:").get("lane_kind") == "service"
      and _sel(ln, "Port", "ptr", "writeLine:").get("description") == "Write a line; the C++ posts to the owning lane when called off it."
      and "lane_kind" not in _sel(ln, "Port", "ptr", "readLine"))
check("... and on a query (Port pending), not on its unmarked siblings (fd, isOpen)",
      _sel(ln, "Port", "ptr", "pending").get("lane_kind") == "service" and _sel(ln, "Port", "ptr", "pending").get("query") is True
      and "lane_kind" not in _sel(ln, "Port", "ptr", "fd") and "lane_kind" not in _sel(ln, "Port", "ptr", "isOpen"))
check("a marked sugar-only class is materialized into `types` (Ledger, the Invocation shape)",
      ln["types"].get("Ledger") == {"cpp": f"::std::shared_ptr<{L}::Ledger>", "form": "ptr", "lane_kind": "handle"})
check("a sugar selector's stub lane_kind is merged verbatim (Ledger isSealed)",
      _sel(ln, "Ledger", "ptr", "isSealed").get("lane_kind") == "service" and "lane_kind" not in _sel(ln, "Ledger", "ptr", "total"))
check("an unmarked type is silently unmarked here (absence is T2 R7.lane's finding)",
      "lane_kind" not in ln["types"]["Pair"])
print("17b. Homelane (HOMELANE-design §3.4 H5/H6, bundle 3): `/// @blocking` and the `pool` closure lane:")
check("a member `/// @blocking` -> blocking: true on its selector (instance and static), the description intact, the line out of it",
      _sel(ln, "Port", "ptr", "readLine").get("blocking") is True
      and _sel(ln, "Port", "ptr", "readLine").get("description") == "Read the next line (home lane only)."
      and _sel(ln, "Port", "static", "drain:").get("blocking") is True
      and "blocking" not in _sel(ln, "Port", "ptr", "writeLine:")
      and not any("@blocking" in json.dumps(v) for v in (ln.get("types"), ln.get("routing"), ln.get("properties"))))
check("YEET_LANE_CLOSURE(n, pool) -> the background lane plus unbound: true; a plain background slot has no unbound",
      _sel(ln, "Port", "static", "offload:")["closure_args"]["0"] == {"no_payload": True, "lane": "background", "async": True, "unbound": True, "owner": "Invocation"}
      and _sel(ln, "Port", "static", "later:")["closure_args"]["0"] == {"no_payload": True, "lane": "background", "async": True, "owner": "Invocation"})   # no_payload
_r = subprocess.run([sys.executable, "-I", TOOL, FIXROOT, "Yeet.Fixture.LaneRefused"], capture_output=True, text=True)
_refusals = [l_ for l_ in _r.stderr.splitlines() if l_.startswith("refuse:")]
check("the six refused @lane shapes each produce a refusal and the run exits 2 with no manifest",
      _r.returncode == 2 and _r.stdout.strip() == "" and len(_refusals) == 6
      and any("`@lane actor` is not a lane kind" in l_ for l_ in _refusals)
      and any("more than one `@lane` directive" in l_ for l_ in _refusals)
      and any("Thing::poke: `@lane handle` on a member" in l_ for l_ in _refusals)
      and any("Thing::make: `@lane service` on a static member" in l_ for l_ in _refusals)
      and any("Vec::x: `@lane` on a field" in l_ for l_ in _refusals)
      and any("class Vec: `@lane record` on a value-form type" in l_ for l_ in _refusals))
# the real tree: every ptr-form type of the 57 carries its §6.3 kind; the member overrides are where §6.1 says
check("Sockets: Socket is a handle with the D11 service members; TLSContext is a service",
      sk["types"]["Socket"].get("lane_kind") == "handle" and sk["types"]["TLSContext"].get("lane_kind") == "service"
      and all(_sel(sk, "Socket", "ptr", s_).get("lane_kind") == "service"
              for s_ in ("writeString:", "writeBytes:", "close", "setOutboundLimit:policy:"))
      and all(_sel(sk, "Socket", "ptr", p_).get("lane_kind") == "service" for p_ in ("outboundPending", "outboundDropped"))
      and "lane_kind" not in _sel(sk, "Socket", "ptr", "readLine") and "lane_kind" not in _sel(sk, "Socket", "ptr", "rawFd"))
check("Core: Invocation is materialized as a handle with isCancelled a service member; MutableString is data; ConsoleStream a service",
      _core["types"].get("Invocation", {}).get("lane_kind") == "handle"
      and _sel1(_core, "Invocation", "ptr", "isCancelled").get("lane_kind") == "service"
      and _core["types"]["MutableString"].get("lane_kind") == "data" and _core["types"]["ConsoleStream"].get("lane_kind") == "service")

print("\nRESULT:", "ALL PASS" if not fails else f"{len(fails)} FAILURE(S): " + "; ".join(fails))
sys.exit(1 if fails else 0)
