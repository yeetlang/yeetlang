#!/usr/bin/env python3
"""
test_codegen.py — Yeet codegen unit tests  (v0.80)

Tests the Yeet→C++ transpiler at the codegen level.
Covers every Yeet→C++ semantic mapping row.

    python3 test_codegen.py
    python3 test_codegen.py -v         # show generated C++ on failure
    python3 test_codegen.py Types      # filter by name
"""

import subprocess, sys, re, os, shutil, tempfile, textwrap

VERBOSE = "-v" in sys.argv
FILTER  = [a for a in sys.argv[1:] if not a.startswith("-")]

# Category gate. 'emit' runs the transpile-only t() cases (pure transpiler,
# no g++); 'compile' runs the tc() cases that actually invoke the C++ compiler;
# 'all' (the default for a bare `python3 test_codegen.py`) runs both. The
# build-platform gate runs emit in the Transpiler phase and compile in the
# Codegen-compile phase, keeping each phase homogeneous.
CATEGORY = os.environ.get("YEET_CODEGEN_CATEGORY", "all").lower()
_RUN_EMIT    = CATEGORY in ("emit", "all")
_RUN_COMPILE = CATEGORY in ("compile", "all")

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from _report import Reporter, load_platform_dirs
R = Reporter("Codegen unit tests   (Yeet→C++ semantic mapping)")

# ── Harness ───────────────────────────────────────────────────────────────────
# Fixtures are written compactly (`import UI;` plus whatever the snippet uses);
# since step 1d a file must name every type it imports, so each fixture is put
# through `yeet migrate`'s single-file rewrite before compiling. Pass raw=True
# to compile a source exactly as written (import-error cases).
sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", ".."))
from transpiler.migrate import migrate_source as _migrate_source


def _fixture(src, raw):
    if raw:
        return src
    try:
        return _migrate_source(src)
    except Exception:
        return src          # a deliberately malformed snippet: let the compiler report it


def _script(src):
    """A fresh temp dir holding the snippet as main.yeet: a script's namespace
    is its file name (imports v0.14 M14), so every snippet is `::Main::`."""
    d = tempfile.mkdtemp(prefix="yeet_cg_")
    path = os.path.join(d, "main.yeet")
    with open(path, "w") as f:
        f.write(src)
    return d, path


def compile_yeet(src: str, env=None, raw=False):
    src = _fixture(src, raw)
    d, yf = _script(src)
    cf = os.path.join(d, "main.cpp")
    try:
        r = subprocess.run(["python3", os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "yeetc.py"), "emit", yf, "-o", cf],
                           capture_output=True, text=True,
                           env={**os.environ, **env} if env else None)
        if r.returncode != 0:
            return False, r.stdout + r.stderr
        with open(cf) as f:
            return True, f.read()
    finally:
        shutil.rmtree(d, ignore_errors=True)

def build_yeet(src, env=None, raw=False):
    """Emit AND compile a snippet, returning (ok, err). Reaches the C++ compiler,
    unlike compile_yeet() which stops at transpilation."""
    src = _fixture(src, raw)
    d, yf = _script(src)
    binp = os.path.join(d, "main.bin")
    try:
        r = subprocess.run(
            ["python3", os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "yeetc.py"),
             "build", yf, "-o", binp],
            capture_output=True, text=True,
            env={**os.environ, **env} if env else None)
        return (r.returncode == 0), (r.stdout + r.stderr)
    finally:
        shutil.rmtree(d, ignore_errors=True)

def t(name, src, assertions, compile=None, env=None, raw=False, raw_text=False):
    # Emit phase (_RUN_EMIT): assert the SHAPE of the generated C++ (the pattern
    # checks in `assertions`). Compile phase (_RUN_COMPILE): for non-UI cases,
    # additionally prove the generated C++ actually compiles with g++ — so a
    # green "compiled" means compiled, not merely transpiled.
    #
    # UI cases (source contains `import UI`) are auto-detected and stay emit-only
    # here: they need the windowing toolchain (blend2d/xcb) and are compiled by
    # the functional / run_ui_tests suites instead. Pass compile=False to keep a
    # case emit-only (e.g. a deliberately partial snippet that isn't a standalone
    # program); compile=True forces compilation.
    #
    # `env` overrides subprocess environment for this case (merged over os.environ)
    # — used by the interpolation cases to force the Python lexer, the only one
    # that currently understands `$"..."` (the native lexer mirror is pending; see
    # SPEC-string-interpolation.md §7; the parser is Python-only). Drop it once
    # the native lexer lands.
    if FILTER and not any(f.lower() in name.lower() for f in FILTER):
        return
    if R.left_out(name, _fixture(src, raw)):
        return          # needs a module the selection excludes (module selection design §3.8)
    ui = "import UI" in src
    do_compile  = (not ui) if compile is None else compile
    run_emit    = _RUN_EMIT
    run_compile = _RUN_COMPILE and do_compile
    if not (run_emit or run_compile):
        return

    failures = []
    cpp = ""
    if run_emit:
        ok, out = compile_yeet(src, env=env, raw=raw)
        err = None if ok else out
        cpp = out if ok else ""
        # The emitted-text assertions below read the program WITHOUT the receiver
        # null check: `yeet_nn(t, "Tally", "count")->count`
        # is matched as `t->count()`, which is what these cases pin — the operator, the
        # routing, the lane hop. The check itself has its own cases ("P2-7 — …"), which
        # pass raw_text=True to see it. The compile step below builds the real text.
        if not raw_text:
            cpp = _without_nil_checks(cpp)
        for desc, fn in assertions:
            try:
                result = fn(ok, cpp, err)
                if result is not True:
                    failures.append(f"{desc}: {result}")
            except Exception as e:
                failures.append(f"{desc}: raised {e}")

    if run_compile:
        cok, cerr = build_yeet(src, env=env, raw=raw)
        if not cok:
            # Show the TAIL of the build output — the actual compiler diagnostic
            # lands at the end, after the transpile/cmake-configure progress log.
            # (Truncating the head hid the real error behind build noise.)
            failures.append(f"real compile failed:\n{(cerr or '')[-4000:]}")

    if failures:
        detail = "\n".join(failures)
        if VERBOSE and cpp:
            detail += "\n" + textwrap.indent(cpp[-3000:], "| ")
        R.fail(name, detail)
    else:
        R.ok(name)

def app(body):
    return f"import UI;\nimport ControlBus;\nclass App {{\n    + (void) main {{\n{body}\n    }}\n}}\n"

def foundation(body):
    return f"// (Core only: no import needed)\nclass App {{\n    + (void) main {{\n{body}\n    }}\n}}\n"

# Assertion helpers
def compiled_ok(ok, cpp, err):
    return True if ok else f"compile failed:\n{(err or '')[:300]}"

def no_indented_classes(ok, cpp, err):
    bad = re.findall(r'^    class Yeet\w+', cpp or "", re.MULTILINE)
    return True if not bad else f"indented class: {bad[0]}"

_NN_CALL = re.compile(r'::Yeet::Core::yeet_nn\(([^()]*?), "[^"]*", "[^"]*"\)')


def _without_nil_checks(cpp):
    """`::Yeet::Core::yeet_nn(<recv>, "Type", "sel")` -> `<recv>`, innermost first
    (a receiver holding its own call keeps its check; none of the pinned shapes do)."""
    prev = None
    while prev != cpp:
        prev = cpp
        cpp = _NN_CALL.sub(r"\1", cpp or "")
    return cpp


def all_of(*fns):
    """Every check must pass (a bare `has(a) and has(b)` keeps only the second function)."""
    def fn(ok, cpp, err):
        for f in fns:
            r = f(ok, cpp, err)
            if r is not True:
                return r
        return True
    return fn


def has(pattern, desc=None):
    """Assert pattern appears in generated C++ (supports re.MULTILINE via ^ anchors)."""
    def fn(ok, cpp, err):
        if re.search(pattern, cpp or "", re.MULTILINE):
            return True
        return f"{desc or repr(pattern)} not found"
    return fn

def hasnt(pattern, desc=None):
    def fn(ok, cpp, err):
        m = re.search(pattern, cpp or "", re.MULTILINE)
        return True if not m else f"{desc or repr(pattern)} found: {m.group()[:60]}"
    return fn

def _load_stdlib_src():
    """Shipped static stdlib (headers + .cpp). Stdlib classes/runtime no longer
    inline into each program (package-manager/SDK model), so stdlib-content
    checks validate the stdlib source directly."""
    import glob as _g
    _plat = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
    _dirs = [os.path.join(_r, 'extern') for _r in load_platform_dirs().present_roots(_plat)]   # the tree's source (§3.10)
    _files = [f for _d in _dirs
              for f in _g.glob(os.path.join(_d, 'yeet_*.h')) + _g.glob(os.path.join(_d, 'yeet_*.cpp'))]
    return "".join(open(f).read() for f in sorted(_files))
_STDLIB_SRC = _load_stdlib_src()

def has_lib(pattern, desc=None):
    """Assert pattern appears in the shipped static stdlib source."""
    def fn(ok, cpp, err):
        if re.search(pattern, _STDLIB_SRC, re.MULTILINE):
            return True
        return f"{desc or repr(pattern)} not found in stdlib"
    return fn

WIN = "        Window win = [Window initWithTitle:\"T\" width:400 height:300];\n"

# ══════════════════════════════════════════════════════════════════════════════
# §3.1 — Variable declarations
# ══════════════════════════════════════════════════════════════════════════════

t("Types §3.1 — Int → int64_t", foundation("        Int x = 10;\n"), [
    ("compiled",      compiled_ok),
    # Phase 5 (D2) made every Int slot a Value; tranche 1 session 2a carries an eligible Int LOCAL as the raw int64_t again, with the RHS
    # through yeet_arg_int (identity on an int64_t, unbox on a Value). The raw helpers
    # then bind by overload resolution. Params, returns, properties stay Values.
    ("raw int64_t (tranche 1: an eligible Int local)", has(r'int64_t x = ::Yeet::Core::yeet_arg_int\(\(int64_t\)10\)')),
    ("not a Value",   hasnt(r'::Yeet::Core::Value x\s*=')),
    ("no bare int",   hasnt(r'\bint\s+x\b')),
])

t("Types §3.1 — Float → double", foundation("        Float f = 3.14;\n"), [
    ("compiled",      compiled_ok),
    # tranche 1 session 2b: an eligible Float LOCAL is a raw double, the RHS through
    # yeet_arg_float (identity on a double, unbox-and-widen on a Value).
    ("raw double (tranche 1: an eligible Float local)", has(r'double f = ::Yeet::Core::yeet_arg_float\(3\.14\)')),
    ("not a Value",   hasnt(r'::Yeet::Core::Value f\s*=')),
    ("no float",      hasnt(r'\bfloat\s+f\b')),
])

t("Types §3.1 — String → std::string", foundation("        String s = \"hello\";\n"), [
    ("compiled",      compiled_ok),
    ("String → Value (Onevalue phase 3)",   has(r'::Yeet::Core::Value s\s*=')),
    ("no char*",      hasnt(r'char\s*\*\s*s\b')),
])

t("Types §3.1 — Bool → bool", foundation("        Bool b = true;\n"), [
    ("compiled",      compiled_ok),
    # tranche 1 session 2b: an eligible Bool LOCAL is a raw bool through yeet_arg_bool.
    ("raw bool (tranche 1: an eligible Bool local)", has(r'bool b = ::Yeet::Core::yeet_arg_bool\(true\)')),
    ("not a Value",   hasnt(r'::Yeet::Core::Value b\s*=')),
])

t("Types §3.1 — Widget → shared_ptr via make_shared", app(
    WIN + "        Label lbl = [Label initWithText:\"x\"];\n        [win run];\n"), [
    ("compiled",      compiled_ok),
    ("make_shared",   has(r'make_shared<::Yeet::Graphics::UI::Label>')),
    ("no raw new",    hasnt(r'\bnew\s+YeetLabel\b')),
])

t("Types §3.1 — Array → std::vector", foundation(
    "        Array arr = @[\"a\", \"b\"];\n"), [
    ("compiled",      compiled_ok),
    ("vector",        has(r'std::vector')),
])

# ══════════════════════════════════════════════════════════════════════════════
# §3.2 — Control flow
# ══════════════════════════════════════════════════════════════════════════════

t("Control §3.2 — if/else → if/else", foundation(
    "        Int x = 10;\n        if (x > 5) { Int y = 1; } else { Int y = 2; }\n"), [
    ("compiled",      compiled_ok),
    ("if",            has(r'\bif\s*\(')),
    ("else",          has(r'\belse\s*\{')),
])

t("Control §3.2 — ternary → C++ ternary", foundation(
    "        Int x = 10;\n        String r = (x > 5) ? \"big\" : \"small\";\n"), [
    ("compiled",      compiled_ok),
    ("ternary",       has(r'\?')),
])

t("Control §3.2 — until(cond) → while(!(cond))", app(
    WIN + "        Int x = 0;\n        until (x >= 5) {\n            x = x + 1;\n        }\n        [win run];\n"), [
    ("compiled",      compiled_ok),
    # until (x >= 5) becomes while (!((x >= ...)))
    ("while+negation",has(r'while\s*\(!')),
])

t("Control §3.2 — repeat N as i → for loop", app(
    WIN + "        Int sum = 0;\n        repeat 5 as i {\n            sum = sum + i;\n        }\n        [win run];\n"), [
    ("compiled",      compiled_ok),
    ("loop emitted",  has(r'\bfor\s*\(|while\s*\(')),
])

t("Control §3.2 — forEach → C++ iteration", app(
    WIN + "        Array items = @[\"a\", \"b\", \"c\"];\n        Int total = 0;\n"
    "        [items forEach:@(String)item with:<total> do:{\n            total = total + 1;\n        }];\n"
    "        [win run];\n"), [
    ("compiled",      compiled_ok),
    ("iteration",     has(r'for\s*\(|begin\s*\(')),
])

# ══════════════════════════════════════════════════════════════════════════════
# §3.3 — Message sends
# ══════════════════════════════════════════════════════════════════════════════

t("Messages §3.3 — no-arg → recv->method()", app(WIN + "        [win run];\n"), [
    ("compiled",      compiled_ok),
    ("arrow call",    has(r'win->run\(\)')),
])

t("Messages §3.3 — multi-arg → single C++ call", app(
    WIN + "        [win setMinSize:300 height:200];\n        [win run];\n"), [
    ("compiled",      compiled_ok),
    ("setMinSize",    has(r'setMinSize')),
])

t("Messages §3.3 — [Class init] → make_shared<>()", app(
    WIN + "        VerticalList v = [VerticalList init];\n        [win run];\n"), [
    ("compiled",      compiled_ok),
    ("make_shared",   has(r'make_shared<::Yeet::Graphics::UI::VerticalList>')),
])

# ══════════════════════════════════════════════════════════════════════════════
# §3.4 — Closures / capture semantics
# ══════════════════════════════════════════════════════════════════════════════

SYNC_SRC = app(
    WIN + "        Label lbl = [Label initWithText:\"x\"];\n"
    "        [win addChild:lbl flexX:0.0 flexY:0.0 flexW:1.0 flexH:1.0];\n"
    "        [ControlBus subscribe:@(ControlBusPacket)msg with:<lbl> do:{\n"
    "            if (msg.key == \"go\") { [lbl setText:\"done\"]; }\n"
    "        }];\n        [win run];\n")

ASYNC_SRC = app(
    WIN + "        Label lbl = [Label initWithText:\"x\"];\n"
    "        [win addChild:lbl flexX:0.0 flexY:0.0 flexW:1.0 flexH:1.0];\n"
    "        [ControlBus subscribeAsync:@(ControlBusPacket)msg with:<lbl> do:{\n"
    "            if (msg.key == \"go\") { [lbl setText:\"done\"]; }\n"
    "        }];\n        [win run];\n")

t("Closures §3.4 — sync with:<x> → [&x] reference capture", SYNC_SRC, [
    ("compiled",         compiled_ok),
    ("ref capture",      has(r'\[&\w|\[&\]')),
])

# Closures as objects, Phase 1: a ControlBus closure is a local subclass of
# ClosurePacketHandler — its captures are fields (copies: the value-capture
# guarantee §3.4 pinned, in the object form), the body is handlePacket, and the
# send receives make_shared<…>(captures).
t("Closures §3.4 — async subscribeAsync with:<x> → a field of the closure object (a copy)", ASYNC_SRC, [
    ("compiled",            compiled_ok),
    ("closure object",      has(r'struct __YeetCb_\d+ final : public ::Yeet::Foundation::ControlBus::ClosurePacketHandler')),
    ("capture is a field",  has(r'__YeetCb_\d+_t_lbl lbl;')),
    ("body is handlePacket", has(r'void handlePacket\(::Yeet::Foundation::ControlBus::ControlBusPacket msg\) override')),
    ("handed to subscribeBackground", has(r'subscribeBackground\("\*", ::std::make_shared<__YeetCb_\d+>\(lbl\)\)')),
    ("no lambda, no ref",   hasnt(r'\[&?lbl\]', "lambda capture of lbl")),
])

t("Closures §3.4 — msg.key accessible in callback", ASYNC_SRC, [
    ("compiled",            compiled_ok),
    ("msg.key",             has(r'msg\.key')),
])

# ══════════════════════════════════════════════════════════════════════════════
# §3.5 — Classes
# ══════════════════════════════════════════════════════════════════════════════

CLASS_SRC = """\
// (Core only: no import needed)
class Counter {
    Int _count = 0;
    - (void) increment {
        self._count = self._count + 1;
    }
    - (Int) value {
        return self._count;
    }
}
class App {
    + (void) main {
        Counter c = [Counter init];
        [c increment];
        Int v = [c value];
    }
}
"""

t("Classes §3.5 — instance method → C++ method", CLASS_SRC, [
    ("compiled",      compiled_ok),
    ("void method",   has(r'void increment\(\)')),
    # tranche 2a: an eligible Int return is the raw int64_t (no override / protocol relation)
    ("raw int64_t return (tranche 2a)", has(r'int64_t value\(\)')),
    ("... and the body returns through yeet_arg_int", has(r'return ::Yeet::Core::yeet_arg_int\(')),
])

t("Classes §3.5 — instance variable → C++ field", CLASS_SRC, [
    ("compiled",      compiled_ok),
    ("field present, raw (tranche 2b: a declared Int property is an int64_t)", has(r'int64_t _count\s*=')),
])

t("Classes §3.5 — class method → virtual metaclass method", CLASS_SRC, [
    ("compiled",       compiled_ok),
    # `+` (class) methods are emitted as virtuals on a per-class `X_meta`
    # type and dispatched through the `X_class` singleton — this makes class
    # methods polymorphic. `App.main` is the program entry point.
    ("metaclass type", has(r'class App_meta')),
    ("virtual main",   has(r'virtual void main\(\)')),
])

# ══════════════════════════════════════════════════════════════════════════════
# §3.6 — Widgets
# ══════════════════════════════════════════════════════════════════════════════

t("Widgets §3.6 — applyRole → applyRole() C++ call", app(
    WIN + "        Label lbl = [Label initWithText:\"x\"];\n"
    "        [lbl applyRole:\"heading\"];\n"
    "        [win addChild:lbl flexX:0.0 flexY:0.0 flexW:1.0 flexH:1.0];\n"
    "        [win run];\n"), [
    ("compiled",         compiled_ok),
    ("applyRole call",   has(r'applyRole.*heading')),
])

# ══════════════════════════════════════════════════════════════════════════════
# §3.7 — ControlBus
# ══════════════════════════════════════════════════════════════════════════════

t("ControlBus §3.7 — publish → ControlBus::publish()", app(
    WIN + "        [ControlBus publish:\"topic\" payload:\"data\"];\n        [win run];\n"), [
    ("compiled",         compiled_ok),
    ("publish",          has(r'ControlBus::publish')),
])

t("ControlBus §3.7 — subscribeAsync: → C++ subscribeBackground (pool) call", ASYNC_SRC, [
    ("compiled",             compiled_ok),
    ("subscribeBackground",  has(r'ControlBus::subscribeBackground')),
    ("not old subscribeAsync", hasnt(r'ControlBus::subscribeAsync\b', "old subscribeAsync call")),
])

t("ControlBus §3.7 — subscribe: → C++ subscribeMain (main lane) call", SYNC_SRC, [
    ("compiled",         compiled_ok),
    ("subscribeMain",    has(r'ControlBus::subscribeMain')),
])

t("ControlBus §3.7 — subscribe:closureHandler: yields an owning Subscription handle", app(
    "        MutableString rec = [MutableString init];\n"
    "        Subscription s = [ControlBus subscribe:\"t.h\" closureHandler:@(ControlBusPacket)m with:<rec> do:{\n"
    "            [rec append:m.payload];\n"
    "        }];\n"
    "        [s deactivate];\n"), [
    ("compiled",              compiled_ok),
    ("Subscription decl",        has(r'Subscription\s+s\s*=')),                        # type_map: value, not auto/shared_ptr
    ("subscribeMain call",    has(r'ControlBus::subscribeMain\(')),              # call template intact under the new return
    ("deactivate routes",     has(r'\bs\.deactivate\(\)')),                      # Subscription value receiver
    ("stdlib: handle type",   has_lib(r'class Subscription')),                      # handle type present
    ("stdlib: main returns",  has_lib(r'Subscription ControlBusImpl::subscribeMain')),
    ("stdlib: responder owns", has_lib(r'SubscriptionState::~SubscriptionState')),     # subscriber-owned teardown (bus is weak)
])

# ── ScrollView: onScroll direct handler (scroll migrated off the ControlBus) ───
SCROLL_SRC = app(
    "        ScrollView sv = [ScrollView initWithContentHeight:600];\n"
    "        MutableString seen = [MutableString init];\n"
    "        [sv onScroll:@(UIEvent)ev with:<seen> do:{\n"
    "            [seen setTo:[ev.intValue toString]];\n"      # mutate a ref capture (not a rebind): §1f-legal
    "        }];\n"
)
t("ScrollView — onScroll: → C++ setOnScroll(EventHandler); scroll is off the bus", SCROLL_SRC, [
    ("app: setOnScroll call",       has(r'->setOnScroll\(::std::make_shared<::Yeet::Graphics::UI::EventHandler>')),
    ("app: handler reads intValue", has(r'\.intValue')),
    ("stdlib: setOnScroll exists",  has_lib(r'void setOnScroll\(')),
    ("stdlib: _fireScroll exists",  has_lib(r'void _fireScroll\(')),
    ("stdlib: scroll no longer publishes",
        lambda ok, cpp, err: True if not re.search(r'publish\(_msg_key, ::std::to_string\(_scroll_y\)', _STDLIB_SRC)
        else "ScrollView still publishes _scroll_y in stdlib"),
])

# ══════════════════════════════════════════════════════════════════════════════
# Structural / regression tests
# ══════════════════════════════════════════════════════════════════════════════

FULL = app(
    WIN + "        MenuBar bar = [MenuBar init];\n"
    "        Menu m = [Menu initWithTitle:\"File\"];\n"
    "        [m addItem:\"New\" itemKey:\"f.new\" shortcut:\"Ctrl+N\"];\n"
    "        [bar addMenu:m];\n        [win setMenuBar:bar];\n"
    "        Button btn = [Button initWithRole:\"primaryButton\"];\n"
    "        [btn setLabel:\"Go\"];\n"
    "        [btn setTooltip:\"Near edge\"];\n"
    "        VerticalList root = [VerticalList init];\n"
    "        [root applyRole:\"panel\"]; [root addChild:btn];\n"
    "        [win addChild:root flexX:0.0 flexY:0.0 flexW:1.0 flexH:1.0];\n"
    "        [win run];\n")

t("Structural — no indented class definitions", FULL, [
    ("compiled",             compiled_ok),
    ("no indented classes",  no_indented_classes),
    ("YeetTooltip col0",     has_lib(r'^class Tooltip')),
    ("YeetMenuBar col0",     has_lib(r'^class MenuBar')),
    ("YeetWindow col0",      has_lib(r'^class Window')),
    ("YeetContextMenu col0", has_lib(r'^class ContextMenu')),
    ("no drawText str align",hasnt(r'drawText\([^;]*?"(?:left|right|center|middle)"')),
    ("no auto* instance",    hasnt(r'auto\s*\*\s*\w+\s*=\s*YeetThemeRegistry::instance\(\)')),
])

t("MenuBar — checkmarks compile and generate correct code", app(
    WIN + "        MenuBar bar = [MenuBar init];\n"
    "        Menu m = [Menu initWithTitle:\"View\"];\n"
    "        [m addItem:\"Sidebar\" itemKey:\"v.side\"];\n"
    "        [m setItemChecked:\"v.side\" checked:true];\n"
    "        [bar addMenu:m];\n        [win setMenuBar:bar];\n        [win run];\n"), [
    ("compiled",            compiled_ok),
    ("checked field",       has_lib(r'bool checked')),
    ("setItemChecked",      has(r'setItemChecked')),
    ("toggleItemChecked",   has_lib(r'toggleItemChecked')),
])

t("MenuBar — Alt/F10 key handlers present", FULL, [
    ("compiled",            compiled_ok),
    ("Alt keycode 64",      has_lib(r'kp->detail == 64')),
    ("F10 handler",         has_lib(r'"F10"')),
])

t("Tooltip — smart edge avoidance present", FULL, [
    ("compiled",            compiled_ok),
    ("flip-left",           has_lib(r'tx\s*=\s*_x\s*-\s*tw')),
    ("flip-above",          has_lib(r'ty\s*=\s*_y\s*-\s*th')),
])

t("Splitter — horizontal compiles", app(
    WIN + "        Splitter sp = [Splitter initHorizontal];\n"
    "        [sp setSplitRatio:0.4];\n"
    "        VerticalList la = [VerticalList init]; [la applyRole:\"panel\"];\n"
    "        VerticalList ra = [VerticalList init]; [ra applyRole:\"panel\"];\n"
    "        [sp setFirst:la]; [sp setSecond:ra];\n"
    "        [win addChild:sp flexX:0.0 flexY:0.0 flexW:1.0 flexH:1.0];\n"
    "        [win run];\n"), [
    ("compiled",         compiled_ok),
    ("YeetSplitter",     has_lib(r'class Splitter')),
])

t("ThemeRegistry — no auto* pointer bug", app(
    WIN + "        [ThemeRegistry loadFromFile:\"warm_theme.json\"];\n        [win run];\n"), [
    ("compiled",          compiled_ok),
    ("no auto* instance", hasnt(r'auto\s*\*\s*\w+\s*=\s*YeetThemeRegistry::instance\(\)')),
    ("loadFromFile",      has(r'loadFromFile')),
])

t("Foundation — non-UI program compiles", foundation(
    "        Int x = 10;\n        Bool ok = (x == 10);\n        String s = \"hello\";\n"), [
    ("compiled",         compiled_ok),
    ("no indented",      no_indented_classes),
])

# ── Compile regression tests ──────────────────────────────────────────────────
# NOTE: `compiled_ok` above only checks that TRANSPILATION succeeds — compile_yeet
# runs `yeet emit` and inspects the return code, never the C++ compiler. Codegen
# that transpiles cleanly but emits invalid C++ sails through it. The tests below
# actually BUILD the program (emit + g++ + link) so the compiler is the judge.
# Kept to non-UI snippets so they need no blend2d.

def tc(name, src):
    """Compile-must-succeed codegen test (actually invokes the C++ compiler)."""
    if not _RUN_COMPILE:
        return
    if FILTER and not any(f.lower() in name.lower() for f in FILTER):
        return
    if R.left_out(name, _fixture(src, False)):
        return          # needs a module the selection excludes (module selection design §3.8)
    ok, err = build_yeet(src)
    if ok:
        R.ok(name)
    else:
        R.fail(name, f"compile failed:\n{(err or '')[:600]}")

# Regression: sibling match arms each declaring a local of the SAME name. Each
# arm is its own C++ block, so every arm must declare its own copy. A codegen
# that tracks declared locals across the whole method (no per-arm scope) turns
# the 2nd+ arm's declaration into a bare assignment into a scope where the
# variable does not exist → "'x' was not declared in this scope". Transpiles
# fine; only the compiler catches it.
tc("match/scope — string arms redeclaring the same local compile", """
class App {
    + (void) main {
        const cmd = "b";
        Int out = 0;
        match cmd {
            "a": { Int cur = 1; out = cur; }
            "b": { Int cur = 2; out = cur; }
            "c": { Int cur = 3; if (cur > 0) { Int inner = cur * 10; out = inner; } }
            _:   { Int cur = 0; out = cur; }
        }
    }
}
""")

tc("match/scope — enum arms redeclaring the same local compile", """
enum TcColor {
    red
    green
    blue
}
class App {
    + (void) main {
        const c = TcColor.green;
        Int out = 0;
        match c {
            TcColor.red   : { Int v = 1; out = v; }
            TcColor.green : { Int v = 2; out = v; }
            TcColor.blue  : { Int v = 3; out = v; }
            _             : { Int v = 0; out = v; }
        }
    }
}
""")

# Regression: local var types must be scoped to their method. _var_types used to
# accumulate across the whole (merged) compilation, so a local `Int v` in one
# declaration leaked its type into a later declaration where `v` is an enum
# payload binding — making `v.value` resolve against Int and fail to compile.
# This is the first codegen test that puts *two* declarations in one unit, which
# is the only way to catch cross-declaration leaks like this.
tc("scope — a local's type must not leak into a later declaration", """
class Leaker {
    - (void) leak {
        Int v = 42;
        [[Console stdout] writeLine:[v toString]];
    }
}
enum LEnum {
    ok: { Int value; }
    none
}
class Consumer {
    - (void) use:(LEnum)e {
        match e {
            LEnum.ok v : { [[Console stdout] writeLine:[v.value toString]]; }
            LEnum.none : { [[Console stdout] writeLine:"none"]; }
        }
    }
}
class App {
    + (void) main {
        Leaker l = [Leaker init];
        [l leak];
        Consumer c = [Consumer init];
        const e = LEnum { ok: { value: 7 } };
        [c use:e];
    }
}
""")

# ── Computed properties (§2.5): dot access routing ────────────────────────────
# Emit-level guards (run at the transpiler/emit tier — no g++). Dot access on a
# computed property must route to the generated get_/set_ accessors; before the
# fix it emitted a bare field reference and only failed later, in the C++ build.
t("Computed properties §2.5 — dot access routes to get_/set_ accessors",
  "class Cp {\n"
  "    Int y;\n"
  "    String nm;\n"
  "    computed Int age { get { return self.y; } }\n"
  "    computed String label { get { return self.nm; } set(v) { self.nm = v; } }\n"
  "    - (Int) readSelf { return self.age; }\n"
  "    - (Int) readObj:(Cp)o { return o.age; }\n"
  "    - (void) writeObj:(Cp)o { o.label = \"x\"; }\n"
  "    - (String) msgReceiver:(Cp)o { return [o.age toString]; }\n"
  "}\n"
  "class CpSub : Cp {\n"
  "    - (Int) readInherited:(CpSub)o { return o.age; }\n"
  "}\n",
  [
    ("emits",                               compiled_ok),
    ("self read routes to getter",          has(r"this->get_age\(\)")),
    ("object read routes to getter",        has(r"->get_age\(\)")),
    ("object write routes to setter",       has(r"->set_label\(")),
    ("no bare field access to a computed",  hasnt(r"->age\b")),
    ("computed as a message-send receiver resolves its type (no -> on the result)",
                                            hasnt(r"get_age\(\)\s*->")),
  ],
  compile=False)

t("Computed properties §2.5 — assigning a getter-only computed is rejected",
  "class Cp {\n"
  "    Int y;\n"
  "    computed Int ro { get { return self.y; } }\n"
  "    - (void) f:(Cp)o { o.ro = 5; }\n"
  "}\n",
  [("read-only computed rejected at transpile time with a clear message",
    lambda ok, cpp, err: True
        if ((not ok) and ("read-only computed property" in (err or "")))
        else f"expected transpile error mentioning read-only computed, got ok={ok}")],
  compile=False)

# ── `.?` on a computed property / extension method (§2.7) ───────
# `recv.?member` lowers to an IIFE around a null check. The member expression
# inside it used to be a bare `tmp->member`, which is only right for a stored
# field: a computed property has no field (its read is get_x()) and a no-arg
# extension is a free function, so both died at g++. The access is now built
# through the ordinary dot-access path on a temporary of the receiver's type,
# and the null branch names the member's type (an unevaluated decltype) instead
# of evaluating the access on nullptr. Compiled AND run by
# tests/tests/ComputedPropertyTests.yeet; these pin the emitted shape.

t(".? on a computed property routes to the getter inside the null guard",
  "class Pet {\n"
  "    Int age;\n"
  "    computed Int dogYears { get { return self.age * 7; } }\n"
  "}\n"
  "class App {\n"
  "    + (void) main {\n"
  "        Pet? p = [Pet init];\n"
  "        Int? y = p.?dogYears;\n"
  "    }\n"
  "}\n",
  [("emits", compiled_ok),
   ("the guarded access calls get_dogYears()", has(r"yeet_make_opt\(_yopt\d+->get_dogYears\(\)\)")),
   ("the null branch is type-based (decltype), never a call on nullptr",
    has(r"yeet_null_like<decltype\(_yopt\d+->get_dogYears\(\)\)>::make\(\)")),
   ("no bare member reference to the nonexistent field", hasnt(r"->dogYears\b(?!\()", "bare ->dogYears"))],
  compile=True)

t("[?x m] on a no-argument extension method calls the extension function inside the guard (L2: sent, not read with .?)",
  "class Pet {\n"
  "    Int age;\n"
  "}\n"
  "extend Pet+Probe {\n"
  "    - (Int) doubled { return self.age * 2; }\n"
  "}\n"
  "class App {\n"
  "    + (void) main {\n"
  "        Pet? p = [Pet init];\n"
  "        Int? d = [?p doubled];\n"
  "    }\n"
  "}\n",
  [("emits", compiled_ok),
   ("the guarded send calls the extension free function", has(r"return ::Main::__ext_Pet_doubled\(_yopt\d+\); \}")),
   ("... and wraps its result", has(r"yeet_make_opt\(_ysend\d+\(\)\)")),
   ("no bare member reference", hasnt(r"->doubled\b", "bare ->doubled"))],
  compile=True)

t(".? on a stored field still reads the field (unchanged shape, type-based null)",
  "class Pet {\n"
  "    Int age;\n"
  "}\n"
  "class App {\n"
  "    + (void) main {\n"
  "        Pet? p = [Pet init];\n"
  "        Int? a = p.?age;\n"
  "    }\n"
  "}\n",
  [("emits", compiled_ok),
   ("field access", has(r"yeet_make_opt\(_yopt\d+->age\)")),
   ("type-based null", has(r"yeet_null_like<decltype\(_yopt\d+->age\)>::make\(\)"))],
  compile=True)

# ── Exception fields are typed (found fixing C1) ──────────────────────────────
# `e.message` on a catch binding had no inferred type, so a send on it
# (`[e.message contains:"x"]`) took the `->` default and died at g++, and
# `e.message.length` emitted a nonexistent member. Every exception class —
# Core's, a module's (SQLiteException) or the program's — carries Exception's
# String `message`.

t("catch binding — FilesystemException.path and HandleClosedException.type are Strings too",
  "class App {\n"
  "    + (void) main {\n"
  "        Int a = 0;\n"
  "        Int b = 0;\n"
  "        try { Int x = (10 / 0); }\n"
  "        catch:(FilesystemException)e { a = [e.path length]; }\n"
  "        catch:(HandleClosedException)e { b = [e.type length]; }\n"
  "        catch:(Exception)e { a = [e.message length]; }\n"
  "    }\n"
  "}\n",
  [("emits", compiled_ok),
   ("path routes to size()", has(r"e\.path\.size\(\)")),
   ("type routes to size()", has(r"e\.type\.size\(\)"))],
  compile=True)

t("catch binding — a send on e.message is routed as a String (no `->` on a std::string)",
  "class App {\n"
  "    + (void) main {\n"
  "        Bool b = false;\n"
  "        Int n = 0;\n"
  "        try { Int x = (10 / 0); }\n"
  "        catch:(Exception)e { b = [e.message contains:\"zero\"]; n = [e.message length]; }\n"
  "    }\n"
  "}\n",
  [("emits", compiled_ok),
   ("contains: routes through the String helper", has(r"yeet_string_contains\(e\.message, ")),
   ("length routes to size()", has(r"e\.message\.size\(\)")),
   ("no pointer access on the message", hasnt(r"e\.message->", "e.message->"))],
  compile=True)

# ── UI event-handler registration guard ──────────────────────────────────────
# Emit-level guards (Transpiler tier — no g++). An on<Event>: selector registers
# or clears a handler; it never fires the event. The bare unary form ([widget
# onEvent], no argument) used to compile to setOnX(nullptr) — a dropped `do:{}`
# clause silently *unregistered* the handler. It is now a clean CodeGenError,
# while :null (clear) and the closure/EventHandler forms are unchanged.

def rejects_bare(selector):
    """Assert: transpile fails and the message names the selector and both exits."""
    def fn(ok, cpp, err):
        e = err or ""
        if ok:
            return f"expected transpile error for bare [{selector}], got ok=True"
        if selector not in e:
            return f"error does not name the selector `{selector}`: {e[:200]}"
        if "do:{}" not in e or "null" not in e:
            return f"error does not teach `do:{{}}` closure / `null` exits: {e[:200]}"
        return True
    return fn

t("UI on<Event>: — bare [input onBlur] is rejected (silent-unregister guard)", app(
    '        TextInput input = [TextInput initWithPlaceholder:"x"];\n'
    '        [input onBlur];\n'),
  [("bare onBlur rejected at transpile time with a teaching message",
    rejects_bare("onBlur"))],
  compile=False)

t("UI on<Event>: — [input onBlur:null] still clears (setOnBlur(nullptr))", app(
    '        TextInput input = [TextInput initWithPlaceholder:"x"];\n'
    '        [input onBlur:null];\n'),
  [("emits", compiled_ok),
   ("explicit null clears the slot", has(r'->setOnBlur\(nullptr\)'))],
  compile=False)

# P2-12: a type-argument slot (Map/Array/Set constructors) takes a TYPE NAME, not a value.
# Passing a value used to splice it into a C++ template parameter and leak g++ ("temporary of
# non-literal type ... in a constant expression"); it is now a clean transpile-time diagnostic.
def rejects_value_in_type_slot(ok, cpp, err):
    e = err or ""
    if ok:
        return "expected transpile error for a value in a type-argument slot, got ok=True"
    if "expects a type name" not in e:
        return f"error does not teach the type-slot rule: {e[:200]}"
    return True

t("Map initWithKeys:withValues: — value arrays (not types) rejected with a Yeet diagnostic (P2-12)", app(
    '        Map scores = [Map initWithKeys:@["a","b"] withValues:@[1,2]];\n'),
  [("value-in-type-slot rejected at transpile time", rejects_value_in_type_slot)],
  compile=False)

t("Array initWithType: — a value (not a type) rejected with a Yeet diagnostic (P2-12)", app(
    '        Array a = [Array initWithType:@[1,2]];\n'),
  [("value-in-type-slot rejected at transpile time", rejects_value_in_type_slot)],
  compile=False)

t("UI on<Event>: — [input onBlur:...do:{}] still registers an EventHandler", app(
    '        TextInput input = [TextInput initWithPlaceholder:"x"];\n'
    '        [input onBlur:@(UIEvent)ev with:<input> do:{\n'
    '            [input setText:"y"];\n'
    '        }];\n'),
  [("emits", compiled_ok),
   ("do: closure registers a handler",
    has(r'->setOnBlur\(::std::make_shared<::Yeet::Graphics::UI::EventHandler>'))],
  compile=False)

t("UI on<Event>: — bare [button onClick] is rejected (parameterized message)", app(
    '        Button b = [Button initWithLabel:"Go"];\n'
    '        [b onClick];\n'),
  [("bare onClick rejected with a selector-specific message",
    rejects_bare("onClick"))],
  compile=False)

t("UI on<Event>: — bare [input onChange] is rejected (parameterized message)", app(
    '        TextInput input = [TextInput initWithPlaceholder:"x"];\n'
    '        [input onChange];\n'),
  [("bare onChange rejected with a selector-specific message",
    rejects_bare("onChange"))],
  compile=False)

t("UI on<Event>: — bare [win onKey] is rejected (window key handler, same guard)", app(
    '        Window win = [Window initWithTitle:"T" width:400 height:300];\n'
    '        [win onKey];\n'),
  [("bare onKey rejected instead of crashing on a missing capture list",
    rejects_bare("onKey"))],
  compile=False)

t("UI on<Event>: — [win onKey:...do:{}] still registers via addKeyHandlerRaw", app(
    '        Window win = [Window initWithTitle:"T" width:400 height:300];\n'
    '        [win onKey:@(UIEvent)ev do:{\n'
    '            String k = ev.stringValue;\n'
    '        }];\n'),
  [("emits", compiled_ok),
   ("do: closure registers a key handler", has(r'->addKeyHandlerRaw\('))],
  compile=False)

t("UI on<Event>: — [input onBlur:handlerVar] passes an EventHandler value through", app(
    '        TextInput input = [TextInput initWithPlaceholder:"x"];\n'
    '        EventHandler h = [EventHandler initWithClosure:@(UIEvent)ev do:{\n'
    '            String k = ev.stringValue;\n'
    '        }];\n'
    '        [input onBlur:h];\n'),
  [("emits", compiled_ok),
   ("EventHandler value is constructed (I-Phase 3: it IS the closure's object — a local EventHandler subclass)",
    has(r'static_pointer_cast<::Yeet::Graphics::UI::EventHandler>\(::std::make_shared<__YeetCb_')),
   ("handler variable is passed straight through to the setter",
    has(r'->setOnBlur\(h\)'))],
  compile=False)

# ── Malformed handler arguments (the guard's "Secondary", §2.5 / §2.6) ───────
# An on<Event>: argument that is neither a do:{} closure, an EventHandler value
# nor `null` used to pass `yeet check` and die at g++ (`setOnBlur((int64_t)5)`);
# [win onKey:null] crashed the transpiler (AttributeError in gen_closure) and the
# runtime had no clear for key handlers. Now: literals and values of a known
# non-EventHandler type are clean CodeGenErrors in the guard's voice, onKey:null
# routes to Window::clearKeyHandlers(), and an EventHandler value registers for
# a window's keys through the same fire() adapter widgets use.

def rejects_handler_arg(selector, what):
    """Assert: transpile fails; the message names the selector, what was passed,
    and all three valid forms (closure / EventHandler / null)."""
    def fn(ok, cpp, err):
        e = err or ""
        if ok:
            return f"expected transpile error for [{selector}:{what}], got ok=True"
        if f"`{selector}:`" not in e:
            return f"error does not name the selector `{selector}:`: {e[:200]}"
        if what not in e:
            return f"error does not say what was passed ({what}): {e[:200]}"
        if "do:{}" not in e or "EventHandler" not in e or "null" not in e:
            return f"error does not teach the closure / EventHandler / null forms: {e[:200]}"
        if "Traceback" in e or "AttributeError" in e:
            return f"transpiler crashed instead of reporting: {e[:200]}"
        return True
    return fn

t("UI on<Event>: — [input onBlur:5] is rejected (an Int literal is not a handler)", app(
    '        TextInput input = [TextInput initWithPlaceholder:"x"];\n'
    '        [input onBlur:5];\n'),
  [("Int literal rejected with the guard's message", rejects_handler_arg("onBlur", "an Int literal"))],
  compile=False)

t("UI on<Event>: — [input onChange:\"x\"] is rejected (a String literal is not a handler)", app(
    '        TextInput input = [TextInput initWithPlaceholder:"x"];\n'
    '        [input onChange:"x"];\n'),
  [("String literal rejected", rejects_handler_arg("onChange", "a String literal"))],
  compile=False)

t("UI on<Event>: — [b onClick:[s uppercased]] is rejected (a known non-EventHandler type)", app(
    '        Button b = [Button initWithLabel:"Go"];\n'
    '        String s = "a";\n'
    '        [b onClick:[s uppercased]];\n'),
  [("String-typed expression rejected", rejects_handler_arg("onClick", "a value of type String"))],
  compile=False)

t("UI on<Event>: — Float, Bool and array literals are rejected the same way", app(
    '        TextInput input = [TextInput initWithPlaceholder:"x"];\n'
    '        [input onChange:1.5];\n'),
  [("Float literal rejected", rejects_handler_arg("onChange", "a Float literal"))],
  compile=False)

t("UI on<Event>: — [cb onToggle:true] is rejected (a Bool literal is not a handler)", app(
    '        Checkbox cb = [Checkbox initWithLabel:"b"];\n'
    '        [cb onToggle:true];\n'),
  [("Bool literal rejected", rejects_handler_arg("onToggle", "a Bool literal"))],
  compile=False)

t("UI on<Event>: — [input onFocus:@[1]] is rejected (an array literal is not a handler)", app(
    '        TextInput input = [TextInput initWithPlaceholder:"x"];\n'
    '        [input onFocus:@[1]];\n'),
  [("array literal rejected", rejects_handler_arg("onFocus", "an array literal"))],
  compile=False)

t("UI on<Event>: — [win onKey:null] clears the window's key handlers (no crash)", app(
    '        Window win = [Window initWithTitle:"T" width:400 height:300];\n'
    '        [win onKey:null];\n'),
  [("emits", compiled_ok),
   ("explicit null routes to clearKeyHandlers()", has(r'->clearKeyHandlers\(\)')),
   ("nothing is registered", hasnt(r'->addKeyHandlerRaw\(', "addKeyHandlerRaw call"))],
  compile=False)

t("UI on<Event>: — [win onKey:5] is rejected (an Int literal is not a key handler)", app(
    '        Window win = [Window initWithTitle:"T" width:400 height:300];\n'
    '        [win onKey:5];\n'),
  [("Int literal rejected", rejects_handler_arg("onKey", "an Int literal"))],
  compile=False)

t("UI on<Event>: — [win onKey:handlerVar] adapts an EventHandler value to the key lane", app(
    '        Window win = [Window initWithTitle:"T" width:400 height:300];\n'
    '        EventHandler h = [EventHandler initWithClosure:@(UIEvent)ev do:{\n'
    '            String k = ev.stringValue;\n'
    '        }];\n'
    '        [win onKey:h];\n'),
  [("emits", compiled_ok),
   ("the handler is registered through addKeyHandlerRaw", has(r'->addKeyHandlerRaw\(\[__h = h\]')),
   ("and fired with the UIEvent", has(r'__h->fire\(__ev\)'))],
  compile=False)

# ── Imperative focus actions ──────────────────────────────────────────────────
# [widget focus] / [widget blur] are the sanctioned way to drive focus (the
# counterpart to the on<Event>: handlers). The runtime method is setFocus(), so
# [widget focus] must map to setFocus() — not the non-existent focus() that
# generic dispatch used to emit (a latent C++ error the emit tier can't catch).

t("UI imperative — [input focus] maps to the real setFocus() (not focus())", app(
    '        TextInput input = [TextInput initWithPlaceholder:"x"];\n'
    '        [input focus];\n'),
  [("emits", compiled_ok),
   ("focus routes to setFocus()", has(r'->setFocus\(\)')),
   ("no call to a non-existent focus()", hasnt(r'->focus\(\)', "bare focus() call"))],
  compile=False)

t("UI imperative — [input blur] maps to blur()", app(
    '        TextInput input = [TextInput initWithPlaceholder:"x"];\n'
    '        [input blur];\n'),
  [("emits", compiled_ok),
   ("blur routes to blur()", has(r'->blur\(\)'))],
  compile=False)

# ── Console stream handles (bare-noun accessors + instance reader/writer) ──────
# [Console stdout]/[Console stderr] -> writable ConsoleStream singleton;
# [Console stdin] -> readable ConsoleInputStream singleton. Bare-noun accessor
# convention (stdout, not getStdout); instance methods route via receiver_form
# "ptr". These compile against the shipped stdlib (compile defaults on).

t("Console handles — writer: [Console stdout]/[Console stderr] + writeText:/writeLine:/writeLines:/writeAll:/flush",
  foundation('        [[Console stdout] writeText:"a"];\n'
             '        [[Console stdout] writeLine:"b"];\n'
             '        [[Console stdout] writeLines:@["p", "q"]];\n'
             '        [[Console stdout] writeAll:@["r", "s"]];\n'
             '        [[Console stderr] writeLine:"e"];\n'
             '        [[Console stdout] flush];\n'),
  [("emits", compiled_ok),
   ("stdout accessor -> stdout_stream()", has(r'ConsoleStream::stdout_stream\(\)')),
   ("stderr accessor -> stderr_stream()", has(r'ConsoleStream::stderr_stream\(\)')),
   ("writeText routed to handle", has(r'->writeText\(')),
   ("writeLine routed to handle", has(r'->writeLine\(')),
   ("writeLines routed to handle", has(r'->writeLines\(')),
   ("writeAll routed to handle", has(r'->writeAll\(')),
   ("flush routed to handle", has(r'->flush\(\)')),
   ("bare-noun accessor, no get-prefix", hasnt(r'getStdout|getStderr|getStdin', "get-prefixed console accessor"))])

t("Console handles — reader: [Console stdin] + readLine/readLines/isEOF",
  foundation('        String line = [[Console stdin] readLine];\n'
             '        Array lines = [[Console stdin] readLines];\n'
             '        Bool done = [[Console stdin] isEOF];\n'
             '        [[Console stdout] writeLine:line];\n'
             '        if (done) { [[Console stdout] writeLine:"eof"]; }\n'
             '        if ([lines isEmpty]) { [[Console stdout] writeLine:"none"]; }\n'),
  [("emits", compiled_ok),
   ("stdin accessor -> stdin_stream()", has(r'ConsoleInputStream::stdin_stream\(\)')),
   ("readLine routed to handle", has(r'->readLine\(\)')),
   ("readLines routed to handle", has(r'->readLines\(\)')),
   ("isEOF routed to handle", has(r'->isEOF\(\)')),
   ("readLine yields an assignable String (a Value, not optional)", has(r'::Yeet::Core::Value line ='))])

# ── String interpolation ($"...{expr}...") ────────────────────────────────────
# Opt-in marker; each {slot} is stringified at its static type via yeet_to_string
# (compile-checked), literal chunks become ::std::string("..."), joined with '+'.
# The $"..." cases force the Python lexer (YEET_LEXER_BIN=/nonexistent): the native
# lexer doesn't yet understand $"..." (mirror + rebuild pending — SPEC §7). The
# parser is Python-only, so no override is needed for it.
_PY_FRONTEND = {"YEET_LEXER_BIN": "/nonexistent"}

t("Interpolation — literals via std::string, slots via yeet_to_string",
  foundation('        String who = "world";\n'
             '        Int n = 3;\n'
             '        Bool done = true;\n'
             '        [[Console stdout] writeLine:$"hi {who}, n={n}, sum={n + n}, done={done}"];\n'),
  [("compiled",                        compiled_ok),
   ("literal chunk -> std::string",    has(r'::std::string\("hi "\)')),
   ("string slot -> yeet_to_string",   has(r'yeet_to_string\(who\)')),
   ("int slot -> yeet_to_string",      has(r'yeet_to_string\(n\)')),
   ("expr slot keeps the expression",  has(r'yeet_to_string\(::Yeet::Core::yeet_int_add\(n, n\)\)')),
   ("bool slot -> yeet_to_string",     has(r'yeet_to_string\(done\)'))],
  env=_PY_FRONTEND)

t("Interpolation — {{ and }} escape to literal braces",
  foundation('        String who = "w";\n'
             '        [[Console stdout] writeLine:$"braces {{lit}} around {who}"];\n'),
  [("compiled",                        compiled_ok),
   ("{{ }} collapse to literal braces", has(r'::std::string\("braces \{lit\} around "\)')),
   ("real slot still interpolated",     has(r'yeet_to_string\(who\)'))],
  env=_PY_FRONTEND)

t("Interpolation — message-send slot is a full expression",
  foundation('        String s = "hello";\n'
             '        [[Console stdout] writeLine:$"len={[s length]}"];\n'),
  [("compiled",                        compiled_ok),
   ("send slot stringified",           has(r'yeet_to_string\(static_cast<int64_t>\(s\.size\(\)\)\)'))],
  env=_PY_FRONTEND)

t("Interpolation — opt-in: plain \"...\" with braces/$ stays a literal",
  foundation('        [[Console stdout] writeLine:"{x} literal $keep"];\n'),
  [("compiled",                        compiled_ok),
   ("plain string emitted verbatim",   has(r'"\{x\} literal \$keep"')),
   ("no interpolation applied",        hasnt(r'yeet_to_string'))])

# A nil-guarded send `[?recv sel]` to a method that itself returns optional<T>
# must stay a SINGLE optional<T>, so `[?recv sel] ?? default` is the accessor's
# plain type — not still-nullable. Every DataTree leaf accessor (boolValue /
# stringValue / intValue / floatValue → optional<T> in C++) is this shape. This
# is a compile-level guard: if yeet_make_opt / yeet_null_like ever double-wrap
# again, the `?? default` result is optional<optional<T>> → optional<T>, which
# does not convert to the declared Bool/String/Int/Float return and g++ fails.
t("Optional send — guarded send of an optional-returning method stays one optional",
  'import Yeet.Foundation.Data: DataTree, JSON;\n'
  'class App {\n'
  '    + (void) main {\n'
  '        DataTree cfg = [JSON parse:"{}"];\n'
  '        Bool pretty = [?[cfg at:"pretty"] boolValue] ?? true;\n'
  '        String name = [?[cfg at:"name"] stringValue] ?? "none";\n'
  '        Int count = [?[cfg at:"count"] intValue] ?? 0;\n'
  '        Float ratio = [?[cfg at:"ratio"] floatValue] ?? 0.0;\n'
  '        [[Console stdout] writeLine:name];\n'
  '    }\n'
  '}\n',
  [("compiled (result is Bool/String/Int/Float, not optional)", compiled_ok),
   # The send is wrapped in an evaluated `_ysend` lambda; the void test and
   # null-like type read `decltype(_ysend())` (the CALL), never the raw send — so a
   # closure argument in the send never lands in an unevaluated operand (C++20-only).
   ("send is wrapped in an evaluated _ysend lambda",
    has(r'auto _ysend\d+ = \[&\]\(\) -> decltype\(auto\) \{ return [^;]*boolValue\(\)')),
   ("nil-guard names the call's type (decltype of the _ysend call)",
    has(r'yeet_null_like<decltype\(_ysend\d+\(\)\)>::make\(\)')),
   ("value branch wraps the call once",
    has(r'yeet_make_opt\(_ysend\d+\(\)\)'))],
  env=_PY_FRONTEND)

# A nil-guarded send whose FINAL message returns void AND takes a closure — e.g.
# `[?[box btn] onClick:@(UIEvent)ev do:{…}]`. The closure lowers to a lambda; the
# earlier codegen placed the whole send inside `decltype(send)`, so the lambda sat
# in an unevaluated operand — a C++20 feature — and g++ (C++17) rejected it with
# "lambda-expression in unevaluated context" + "invalid use of void expression".
# The send is now wrapped in an evaluated `_ysend` lambda and the decltype reads the
# CALL, so a closure argument never lands in an unevaluated operand. (UI case → the
# codegen harness keeps it emit-only; the generated C++ is compiled by the functional
# UI phase. Regression for the null-safety × closures gap.)
t("Optional send — a void, closure-taking final on a ?[…] chain compiles (null_safety × closures)",
  "import UI;\n"
  "class Box { - (Button?) btn { Button? b = null; return b; } }\n"
  "class App {\n"
  "    + (void) main {\n"
  "        Box box = [Box init];\n"
  "        [?[box btn] onClick:@(UIEvent)ev do:{ }];\n"
  "    }\n"
  "}\n",
  [("emitted", compiled_ok),
   ("the void+closure final is wrapped in an evaluated _ysend lambda",
    has(r'auto _ysend\d+ = \[&\]\(\) -> decltype\(auto\) \{ return [^;]*setEventHandler')),
   ("the void test reads decltype of the _ysend call, never the raw send+lambda",
    has(r'is_void_v<decltype\(_ysend\d+\(\)\)>')),
   ("no lambda literal sits directly inside a decltype operand",
    hasnt(r'decltype\([^)]*\[\]\('))],
  env=_PY_FRONTEND)

# ══════════════════════════════════════════════════════════════════════════════
# Imports design phase 0 — removed names, moved routing, renamed C++ types
# ══════════════════════════════════════════════════════════════════════════════

def rejects_with(*needles):
    """Assert: transpile fails and the error text contains every needle."""
    def fn(ok, cpp, err):
        if ok:
            return "expected a transpile error, got ok=True"
        missing = [n for n in needles if n not in (err or "")]
        return True if not missing else f"error lacks {missing}: {(err or '')[:300]}"
    return fn


t("L2 — `.?` on a no-argument extension method is refused: a method is sent",
  "class Pet {\n"
  "    Int age;\n"
  "}\n"
  "extend Pet+Probe {\n"
  "    - (Int) doubled { return self.age * 2; }\n"
  "}\n"
  "class App {\n"
  "    + (void) main {\n"
  "        Pet? p = [Pet init];\n"
  "        Int? d = p.?doubled;\n"
  "    }\n"
  "}\n",
  [("rejected", rejects_with("'doubled' is a method of 'Pet', not a property", "[?p doubled]"))],
  compile=False, raw=True)

def plain(body, imports=""):
    return f"{imports}class App {{\n    + (void) main {{\n{body}\n    }}\n}}\n"

t("Phase 0 — [Assert ...] is a migration error naming the replacements",
  plain("        [Assert that:true];\n"),
  [("rejected with the migration hint",
    rejects_with("'Assert' was removed from the standard library",
                 "[self assert:", "guard"))],
  compile=False)

t("3-8a — Bytes is Core's: console byte I/O and Bytes compile with no import",
  plain("        const b = [[Console stdin] readAllBytes];\n"
        "        Bytes two = [[Console stdin] readBytes:2];\n"
        "        [[Console stdout] writeBytes:[Bytes fromString:\"x\"]];\n"
        "        Int n = [b count] + [two count];\n"),
  [("compiled",                        compiled_ok),
   ("Core's Bytes, in full",           has(r'::Yeet::Core::Bytes two = ')),
   ("the stream writes through Core",  has(r'::Yeet::Core::Bytes::writeToStream\(')),
   ("only Core's header",              hasnt(r'yeet_foundation_bytes'))],
  raw=True)

t("3-8a — importing the old Bytes module is an error naming the prelude",
  plain("        Bytes b = [Bytes empty];\n", imports="import Yeet.Foundation.Bytes: Bytes;\n"),
  [("rejected", rejects_with("module 'Yeet.Foundation.Bytes' is gone", "Bytes is in the prelude",
                             "yeet migrate"))],
  compile=False, raw=True)

# Core's Entry is a class template (Entry<K, V>), so an Entry parameter is a
# template parameter, as an untyped Array's is; T5 found it couldn't be one.
_ENTRY_T = r'template<typename _YK_e, typename _YV_e>\s+'
t("3-8b — an Entry parameter is a template parameter: methods, class methods, inits, extensions",
  "class Box {\n    Int n;\n    - initWithEntry:(Entry)e {\n        self.n = e.value;\n    }\n}\n"
  "extend String+Keyed {\n    - (String) keyed:(Entry)e {\n        return self ++ e.key;\n    }\n}\n"
  "class App {\n"
  "    - (String) line:(Entry)e {\n        return $\"{e.key}={e.value}\";\n    }\n"
  "    + (Int) doubled:(Entry)e {\n        return e.value * 2;\n    }\n"
  "    + (void) main {\n"
  "        Map m = [Map initWithKeys:String withValues:Int];\n"
  "        [m set:\"a\" to:21];\n"
  "        App app = [App init];\n"
  "        [[m entries] forEach:@(Entry)e with:<app> do:{\n"
  "            String s = [app line:e];\n"
  "            Int d = [App doubled:e];\n"
  "            Box b = [Box initWithEntry:e];\n"
  "            String k = [\"key \" keyed:e];\n"
  "        }];\n"
  "    }\n"
  "}\n",
  [("compiled",                               compiled_ok),
   ("an instance method",                     has(_ENTRY_T + r'::Yeet::Core::Value line\(const ::Yeet::Core::Entry<_YK_e, _YV_e>& e\)')),
   ("a class method (not virtual); its Int return is raw (tranche 2a)", has(_ENTRY_T + r'int64_t doubled\(const ::Yeet::Core::Entry<_YK_e, _YV_e>& e\)')),
   ("an init's constructor",                  has(_ENTRY_T + r'Box\(const ::Yeet::Core::Entry<_YK_e, _YV_e>& e\)')),
   ("... and its factory",                    has(_ENTRY_T + r'static ::std::shared_ptr<[\w:]*Box> initWithEntry\(')),
   ("an extension",                           has(_ENTRY_T + r'::Yeet::Core::Value __ext_String_keyed\(::Yeet::Core::Value __self, '
                                                  r'const ::Yeet::Core::Entry<_YK_e, _YV_e>& e\)')),
   ("no shared_ptr to the class template",    hasnt(r'shared_ptr<::Yeet::Core::Entry>'))])

t("3-8b — an untyped Array parameter of an init is a template too (its placeholder reached g++)",
  "class Box {\n    Int n;\n    - initWithItems:(Array)xs {\n        self.n = [xs count];\n    }\n}\n"
  + plain("        Box b = [Box initWithItems:@[1, 2, 3]];\n"),
  [("compiled",                     compiled_ok),
   ("the constructor",              has(r'template<typename _YT_xs>\s+Box\(const ::std::vector<_YT_xs>& xs\)')),
   ("its factory",                  has(r'template<typename _YT_xs>\s+static ::std::shared_ptr<[\w:]*Box> initWithItems\(')),
   ("no placeholder",               hasnt(r'__Yeet\w+T__'))])

for _kind, _param, _want in (("Array", "(Array)xs", "give the Array an element type, e.g. Array#Int"),
                             ("Entry", "(Entry)xs", "pass the entry's key and value instead")):
    t(f"3-8b — a protocol method can't take {'an untyped Array' if _kind == 'Array' else 'an Entry'}",
      f"protocol Shower {{\n    - (void) showAll:{_param}\n}}\n" + plain("        Int n = 1;\n"),
      [("rejected", rejects_with("Protocol Shower's method 'showAll:' takes", "('xs')",
                                 "its C++ is a virtual function, which can't be a template", _want))],
      compile=False)

t("Phase 0 — a program's own class named Assert is allowed (the name is free)",
  "class Assert {\n    + (Bool) holds:(Bool)b { return b; }\n}\n"
  + plain("        Bool ok = [Assert holds:true];\n"),
  [("compiled",                        compiled_ok),
   ("routes to the user class",        has(r'Assert_class->holds\(true\)'))])

t("1d — `import Text;` is an error saying it does nothing",
  plain('        StringBuilder sb = [StringBuilder init];\n', imports="import Text;\n"),
  [("rejected", rejects_with("'import Text;' does nothing", "folded into Core"))],
  compile=False, raw=True)

t("1d — the old module form `import OS;` is an error naming the full path",
  plain('        String p = [Path join:"a" with:"b"];\n', imports="import OS;\n"),
  [("rejected", rejects_with("'import OS;' must list the names this file uses",
                             "import Yeet.Foundation.OS: <names>;", "yeet migrate"))],
  compile=False, raw=True)

t("1d — a type used without an import is an error with the line to add",
  plain('        String p = [Path join:"a" with:"b"];\n'),
  [("rejected", rejects_with("'Path' is not imported", "add: import Yeet.Foundation.OS: Path;"))],
  compile=False, raw=True)

t("1d — StringBuilder / MatchResult (Core) need no import and pull in no Text header",
  plain('        StringBuilder sb = [StringBuilder init];\n'
        '        [sb append:"a"];\n'
        '        MutableString ms = [MutableString initWithString:"b"];\n'
        '        MatchResult r = ["abc" matches:"b"];\n'),
  [("compiled",                        compiled_ok),
   ("no yeet_stdlib_text include",     hasnt(r'yeet_stdlib_text')),
   ("StringBuilder is a Core value",   has(r'::Yeet::Core::StringBuilder sb = ::Yeet::Core::StringBuilder\(\)')),
   ("matches: routes to the Core helper",
    has(r'::Yeet::Core::MatchResult r = ::Yeet::Core::yeet_string_matches\(::std::string\("abc"\), "b"\)'))], raw=True)

t("Phase 0 — Core string types need no import at all",
  plain('        StringBuilder sb = [StringBuilder init];\n'
        '        MatchResult r = ["abc" matches:"b"];\n'),
  [("compiled",                        compiled_ok),
   ("StringBuilder emitted",           has(r'::Yeet::Core::StringBuilder sb = ::Yeet::Core::StringBuilder\(\)')),
   ("matches: emitted",                has(r'yeet_string_matches\('))])

t("Phase 0 — Stream module routes FileStream / NetworkStream and adds its header",
  plain('        FileStream fs = [FileStream openForWriting:"/tmp/yeet_p0_fs.txt"];\n'
        '        NetworkStream ns = [NetworkStream fromFd:3];\n',
        imports="import Stream;\n"),
  [("emits",                           compiled_ok),
   ("stream header included",          has(r'#include "yeet_foundation_stream\.h"')),
   ("FileStream factory",              has(r'::std::shared_ptr<::Yeet::Foundation::Stream::FileStream> fs = ::Yeet::Foundation::Stream::FileStream::openForWriting\(')),
   ("NetworkStream factory",           has(r'::std::shared_ptr<::Yeet::Foundation::Stream::NetworkStream> ns = ::Yeet::Foundation::Stream::NetworkStream::fromFd\('))],
  compile=False)

t("Phase 0 — Style routes through UI (moved from Theme)",
  plain('        Style st = [Style dark];\n'
        '        [st setBackgroundColor:"#000000"];\n',
        imports="import UI;\n"),
  [("emits",                           compiled_ok),
   ("static Style factory",            has(r'Style st = ::Yeet::Graphics::UI::Style::dark\(\)')),
   ("value setter",                    has(r'st\.backgroundColor = '))])

t("Phase 0 — Args and Window use their Yeet names in C++ (no YeetArgs / AppWindow)",
  plain('        Args a = [OS args];\n'
        '        Window win = [Window initWithTitle:"T" width:40 height:30];\n',
        imports="import OS;\nimport UI;\n"),
  [("emits",                           compiled_ok),
   ("Args value",                      has(r'::Yeet::Foundation::OS::Args a = ::Yeet::Foundation::OS::OS::args\(\)')),
   ("Window pointer",                  has(r'::std::shared_ptr<::Yeet::Graphics::UI::Window> win\b')),
   ("no YeetArgs",                     hasnt(r'\bYeetArgs\b')),
   ("no AppWindow",                    hasnt(r'\bAppWindow\b'))])

# DBus was pruned from the platform; MySQL is the facade class left to check.
t("Phase 0 — MySQL routes to its C++ facade class",
  plain('        const db = [MySQL connect:"127.0.0.1" port:3306 database:"d" user:"u" password:"p"];\n',
        imports="import MySQL;\n"),
  [("emits",                           compiled_ok),
   ("MySQL facade",                    has(r'= ::Yeet::Database::MySQL::MySQL::connect\("127\.0\.0\.1", \(int64_t\)3306, "d", "u", "p"\)'))],
  compile=False)

t("Imports 1b-1 — named import form compiles like the module form",
  plain('        String p = [Path join:"a" with:"b"];\n'
        '        FileStream fs = [FileStream openForWriting:"/tmp/yeet_named_import_case.txt"];\n'
        '        [fs writeLine:p];\n',
        imports="import Yeet.Foundation.OS: Path;\nimport Yeet.Foundation.Stream: FileStream;\n"),
  [("compiled",                        compiled_ok),
   ("Path routed",                     has(r'Path::join\(')),
   ("FileStream routed",               has(r'FileStream::openForWriting\('))])

# ── A2 — the `.`/`->` decision on a generic message send ─────────────────────
# A selector no manifest routes reaches the generic send path. That path used to
# default to `->` from a hand-kept value-type list, so a send to a stdlib value
# type missing from the list — MatchResult, Match, Datagram, Style, … — emitted
# `r->describe()` and failed in g++ ("base operand of '->' has non-pointer type
# 'MatchResult'"). The operator now comes from TypeMappingModule.receiver_form,
# the same tables map_type spells the type from. `describe` is a real, unrouted
# method of Core's Match and MatchResult, so these cases reach g++ and prove the
# emitted `.` compiles (and that a shared_ptr receiver still gets `->`). The
# emit-level breadth (every manifest type, the UI values, dot access) is in
# test_receiver_form.py.

t("A2 — a generic send to a MatchResult (a Core value) uses `.` and compiles",
  plain('        MatchResult r = ["abc" matches:"b"];\n'
        '        String d = [r describe];\n'
        '        [[Console stdout] writeLine:d];\n'),
  [("compiled",                        compiled_ok),
   ("r.describe()",                    has(r'\br\.describe\(\)')),
   ("no r->describe",                  hasnt(r'\br->describe'))])

t("A2 — a generic send to a Match local and to a Match closure parameter uses `.` and compiles",
  plain('        MatchResult r = ["abc" matches:"b"];\n'
        '        Match m = [r.matches at:0];\n'
        '        String s = [m describe];\n'
        '        [r.matches forEach:@(Match)mm do:{ [[Console stdout] writeLine:[mm describe]]; }];\n'
        '        [[Console stdout] writeLine:s];\n'),
  [("compiled",                        compiled_ok),
   ("m.describe()",                    has(r'\bm\.describe\(\)')),
   ("mm.describe()",                   has(r'\bmm\.describe\(\)')),
   ("no ->describe",                   hasnt(r'->describe'))])

t("A2 — a program class and its exception class keep their operators and compile",
  "class Boom : Exception {\n"
  "    - initWithMsg:(String)m {\n        self.message = m;\n    }\n"
  "    - (String) detail { return self.message; }\n"
  "}\n"
  "class Dog {\n    Int legs;\n    - (Int) size { return self.legs; }\n}\n"
  + plain('        Dog d = [Dog init];\n'
          '        Int n = [d size];\n'
          '        Boom b = [Boom initWithMsg:"x"];\n'
          '        String t = [b detail];\n'
          '        [[Console stdout] writeLine:$"{n} {t}"];\n'),
  [("compiled",                        compiled_ok),
   ("d->size()",                       has(r'\bd->size\(\)')),
   ("b.detail()",                      has(r'\bb\.detail\(\)'))])

# ── B.1: closure lane (lane: replaces async) ────────────────────────────────────

# A Socket handler runs on the EventLoop (the main lane), so a UI call from it is
# safe. Before B.1 the slot was marked async→'background', which made this a FALSE
# "UI-thread-only" error. After B.1 the slot is lane:'loop', so it emits. And because
# a lane-marked slot is a deferred handler, its captures must still COPY (by value),
# not reference — or the captured `win` would dangle when the handler later fires.
t("B.1 — a Socket (loop-lane) handler may call a UI selector, capturing by value",
  plain('        Window win = [Window initWithTitle:"m" width:10 height:10];\n'
        '        Socket s = [Socket connect:"localhost" port:9099 timeoutMs:0];\n'
        '        [s onReadable:@(Bytes)b with:<win> do:{\n'
        '            [win addChild:[Label init] atX:0 y:0 width:1 height:1];\n'
        '        }];\n'
        '        [win run];\n',
        imports="import Yeet.Net.Sockets: Socket;\nimport Yeet.Graphics.UI: Window, Label;\n"),
  # the receiver is reached through the home check: `yeet_home_check(s, …)->onReadable(`
  [("emits (no false UI-thread error)", has(r'"Socket"\)->onReadable\(')),
   ("captures win BY VALUE (deferred ⇒ copy)", has(r'->onReadable\(\[win\]')),
   ("does NOT capture win by reference",       hasnt(r'->onReadable\(\[&win\]')),
   ("the UI call is emitted",                  has(r'win->addChild\('))],
  compile=False)

# ── B.2: unified capture table (lifetime rule for every capture) ────────────────

# L3.5 — a stored widget handler fires long after the wiring method returns, so a
# read-only caller local must be captured BY VALUE (a copy that outlives the frame),
# not by reference (which would dangle). Before B.2 only two call sites passed
# `escaping`; every other stored-handler site (onClick here) captured by reference.
t("B.2 — a stored widget handler copies a read-only local (L3.5)",
  plain('        Button btn = [Button initWithLabel:"x"];\n'
        '        String label = "hi";\n'
        '        [btn onClick:@(UIEvent)ev with:<label> do:{\n'
        '            [[Console stdout] writeLine:label];\n'
        '        }];\n',
        imports="import Yeet.Graphics.UI: Button, UIEvent;\nimport Yeet.Core: Console;\n"),
  [("captures the local BY VALUE", has(r'setEventHandler\(::std::make_shared<[^(]*>\(\[label\]')),
   ("does NOT capture it by reference", hasnt(r'\[&label\]'))],
  compile=False)

# L3.4 — an ALIASED capture (`with:<x as y>`) in a deferred handler used to be
# emitted as a by-reference init-capture (`[&y = x]`) regardless of lifetime, so it
# dangled exactly like the read-only case. The unified table now copies it.
t("B.2 — an aliased capture in a stored handler copies (L3.4)",
  plain('        Button btn = [Button initWithLabel:"x"];\n'
        '        String count = "hi";\n'
        '        [btn onClick:@(UIEvent)ev with:<count as c> do:{\n'
        '            [[Console stdout] writeLine:c];\n'
        '        }];\n',
        imports="import Yeet.Graphics.UI: Button, UIEvent;\nimport Yeet.Core: Console;\n"),
  [("aliased capture copied BY VALUE", has(r'\[c = count\]')),
   ("NOT an aliased by-reference init-capture", hasnt(r'\[&c = count\]'))],
  compile=False)

# §1f / A11 — a capture the body REASSIGNS inside a DEFERRED handler is now a HARD ERROR.
# A stored handler outlives the wiring frame, so the by-reference capture that a reassignment
# would require dangles once that frame unwinds (a latent use-after-free). The onScroll
# read-back sites in WidgetStateTests were rewritten to set a field on a captured holder
# object (a field write, not a rebind, captured by value). Synchronous closures that reassign
# a capture are unaffected (they run during the call — see the §3.4 reference-capture case).
t("B.2 — a reassigned capture in a deferred handler is a hard error (A11)",
  plain('        ScrollView sv = [ScrollView init];\n'
        '        Int scrollSeen = 0;\n'
        '        [sv onScroll:@(UIEvent)ev with:<scrollSeen> do:{\n'
        '            scrollSeen = ev.intValue;\n'
        '        }];\n',
        imports="import Yeet.Graphics.UI: ScrollView, UIEvent;\n"),
  [("rejected: reassigning a captured local in a stored handler",
    rejects_with("outlives the frame", "holder object"))],
  compile=False)

# ── B.3: no raw `this` into escaping closures + generic self-scanner ─────────────

# L3.2 — a stored widget handler outlives the wiring frame, so a bare `self` in its
# body would capture a raw `this` that dangles when the handler later fires. B.3
# refused it. gave the handler its owner: `self` IS the widget
# (a weak back-reference, locked for the call), so a member of the ENCLOSING object
# is the owner-member error naming the widget — and never a raw `this`.
t("B.3 — bare self in a stored handler is the widget, never the enclosing object (L3.2 → I-Phase 3)",
  "import Yeet.Graphics.UI: Button, UIEvent;\n"
  "class Ctl {\n"
  "    Int _n = 0;\n"
  "    - (void) bump { self._n = self._n + 1; }\n"
  "    - (void) wire:(Button)btn {\n"
  "        [btn onClick:@(UIEvent)ev do:{ [self bump]; }];\n"
  "    }\n"
  "}\n",
  [("rejected: self is its Button, which has no bump; the enclosing object is `with:<self as app>`",
    rejects_with("`self` is its Button", "with:<self as app>"))],
  compile=False, raw=True)

# L3.2 — the explicit escape hatch: with:<self as app> holds a STRONG owner
# (shared_from_this), which keeps the object alive, so the handler is lifetime-safe.
t("B.3 — with:<self as app> captures the enclosing object by strong owner",
  "import Yeet.Graphics.UI: Button, UIEvent;\n"
  "class Ctl {\n"
  "    Int _n = 0;\n"
  "    - (void) bump { self._n = self._n + 1; }\n"
  "    - (void) wire:(Button)btn {\n"
  "        [btn onClick:@(UIEvent)ev with:<self as app> do:{ [app bump]; }];\n"
  "    }\n"
  "}\n",
  [("captures a strong owner of the enclosing object",
    has(r'\[app = ::std::static_pointer_cast<::Main::Ctl>\(shared_from_this\(\)\)\]')),
   ("no raw-this capture in the handler", hasnt(r'setEventHandler\([^;]*\[this'))],
  compile=False, raw=True)

# L3.3 — the scanner is a generic walk: a `self` reachable only through a ternary
# (a form the old hand-written scanner never descended) is still found, so the
# same stored handler is lowered as an owner object and `self.count` — a member the
# Button lacks — is the owner-member error. Before B.3 the ternary hid the self, the
# handler emitted with no `this` captured, and g++ failed downstream on `this`.
t("B.3 — self hidden in a ternary is still caught in a stored handler (L3.3)",
  "import Yeet.Graphics.UI: Button, UIEvent;\n"
  "import Yeet.Core: Console;\n"
  "class Ctl {\n"
  "    Int count = 0;\n"
  "    - (void) wire:(Button)btn {\n"
  "        [btn onClick:@(UIEvent)ev do:{ [[Console stdout] writeLine:((self.count > 0) ? \"a\" : \"b\")]; }];\n"
  "    }\n"
  "}\n",
  [("the ternary-hidden self is detected: it is the Button, which has no count",
    rejects_with("`self` is its Button", "with:<self as app>"))],
  compile=False, raw=True)

# ── Closures as objects, : `self` in a closure is its OWNER ──
# A bare `self` inside ANY closure is the closure's owner object, never the enclosing
# object through a raw `this`. Before an in-frame closure (forEach) silently
# injected `this`; that fallback is gone. A slot whose owner is only declared
# (owner_pending — the Array for a HOF, until its phase) refuses a bare `self`, naming
# the owner it will have; the enclosing object is reached as `with:<self as me>`.
# built the VALUE owners: the Array a HOF walks, the Broker cell
# `update:` runs on, the DataTree `traverse` was sent to — the owner IS the receiver. The
# send site binds the receiver ONCE (`auto&& __yeet_owner_N = <recv>;`), the owner class is
# defined in that binding's scope and holds a const reference to it, and the whole send is
# one expression (an immediately-invoked lambda), so a temporary receiver inside a loop
# condition is evaluated exactly once per evaluation of the condition. `self` in the body is
# the bound receiver — a read-only view; a member it lacks is the owner-member error.
t("I-2 — a HOF body naming self lowers to an owner object whose self is the bound receiver array",
  "class Ctl {\n"
  "    - (Int) sum:(Array#Int)xs {\n"
  "        Int total = 0;\n"
  "        [xs forEach:@(Int)x with:<total> do:{ total = total + x + [self count] + [self at:0]; }];\n"
  "        return total;\n"
  "    }\n"
  "}\n"
  "class App { + (void) main { Ctl c = [Ctl init]; const _ = [c sum:@[1, 2, 3]]; } }\n",
  [("compiled", compiled_ok),
   ("the receiver is bound once, by forwarding reference", has(r'auto&& __yeet_owner_\d+ = xs;')),
   ("the owner object holds a const reference to the receiver", has(r'const __YeetCb_\d+_t_owner& __yeet_owner;')),
   ("no Invocation, no shared_ptr: a stack object for the call", hasnt(r'::Yeet::Core::Invocation|make_shared<__YeetCb')),
   ("self.count reads the bound array", has(r'\(this->__yeet_owner\)\.size\(\)')),
   ("[self at:] routes on the bound array", has(r'yeet_array_at\(\(this->__yeet_owner\), ')),
   ("the in-frame capture is a reference field", has(r'__YeetCb_\d+_t_total& total;')),
   ("the HOF receives the bound receiver and the object", has(r'yeet_array_forEach\(__yeet_owner_\d+, __YeetCb_\d+\(__yeet_owner_\d+, total\)\)')),
   ("one expression: an immediately-invoked lambda", has(r'\(\[&\]\(\) -> decltype\(auto\) \{')),
   ("no raw this capture", hasnt(r'\[this\]\('))],
  raw=True)

t("I-2 — a HOF body that never names self is still a plain lambda (the optimisation)",
  "class App { + (void) main {\n"
  "    Array#Int xs = @[1, 2, 3];\n"
  "    Int total = 0;\n"
  "    [xs forEach:@(Int)x with:<total> do:{ total = total + x; }];\n"
  "} }\n",
  [("compiled", compiled_ok),
   ("no owner binding", hasnt(r'__yeet_owner')),
   ("a by-reference lambda", has(r'yeet_array_forEach\(xs, \[&total\]\('))],
  raw=True)

t("I-2 — a member the array lacks is the owner-member error naming the Array (never the enclosing object)",
  "class Ctl {\n"
  "    Int _n = 0;\n"
  "    - (void) sum:(Array)xs {\n"
  "        [xs forEach:@(Int)x do:{ self._n = self._n + x; }];\n"
  "    }\n"
  "}\n",
  [("refused: self is its Array, which has no _n; the enclosing object is `with:<self as me>`",
    rejects_with("`self` is its Array", "with:<self as app>"))],
  compile=False, raw=True)

t("I-2 — sortedBy: (two parameters) and map: (a returning body) lower to owner objects too",
  "class App { + (void) main {\n"
  "    Array#Int xs = @[3, 1, 2];\n"
  "    Array#Int s = [xs sortedBy:@(Int)a compare:(Int)b do:{ return (a < b) && ([self count] > 0); }];\n"
  "    Array#Int d = [xs map:@(Int)x do:{ return x * [self count]; }];\n"
  "} }\n",
  [("compiled", compiled_ok),
   ("two const-reference parameters", has(r'auto operator\(\)\(const int64_t& a, const int64_t& b\)')),
   ("a deduced return type for the returning body", has(r'auto operator\(\)\(const int64_t& x\)')),
   ("sortedBy receives the owner object", has(r'yeet_array_sortedBy\(__yeet_owner_\d+, __YeetCb_')),
   ("map receives the owner object", has(r'yeet_array_map\(__yeet_owner_\d+, __YeetCb_'))],
  raw=True)

t("I-2 — a Broker cell's update: body: self is the bound cell (folded selector `update:` routes)",
  "import Yeet.Foundation.ControlBus: Broker, BrokerCounter, BrokerStatus;\n"
  "class App { + (void) main {\n"
  "    Broker k = [Broker init];\n"
  "    BrokerCounter c = [k counter:\"c\" initial:5];\n"
  "    BrokerStatus st = [k status:\"s\" initial:\"a\"];\n"
  "    Int v = [c update:@(Int)n do:{ return n + [self get]; }];\n"
  "    String w = [st update:@(String)s do:{ return s ++ [self get]; }];\n"
  "} }\n",
  [("compiled", compiled_ok),
   ("the counter is bound once", has(r'auto&& __yeet_owner_\d+ = c;')),
   ("self is the bound counter: [self get] routes on it", has(r'\(this->__yeet_owner\)\.get\(\)')),
   ("update is sent to the bound cell with the owner object", has(r'__yeet_owner_\d+\.update\(__YeetCb_\d+\(__yeet_owner_\d+\)\)')),
   ("the status cell too", has(r'auto&& __yeet_owner_\d+ = st;')),
   ("a String parameter by const reference", has(r'auto operator\(\)\(const ::std::string& s\)'))],
  raw=True)

t("I-2 — traverse: self is the bound tree; the ancestors parameter is spelt from the slot's element type",
  "import Yeet.Foundation.Data: DataTree, JSON;\n"
  "class App { + (void) main {\n"
  "    DataTree t = [JSON parse:\"{\\\"a\\\": 1}\"];\n"
  "    Int seen = 0;\n"
  "    [t traverse:@(DataTree)node ancestors:(Array)ancestors with:<seen> do:{ seen = seen + [self count] + [ancestors count]; return true; }];\n"
  "} }\n",
  [("compiled", compiled_ok),
   ("the tree is bound once", has(r'auto&& __yeet_owner_\d+ = t;')),
   ("two parameters: the node and the ancestors vector of trees",
    has(r'auto operator\(\)\(const ::std::shared_ptr<::Yeet::Foundation::Data::DataTree>& node, const ::std::vector<::std::shared_ptr<::Yeet::Foundation::Data::DataTree>>& ancestors\)')),
   ("self is the bound tree", has(r'\(this->__yeet_owner\)->count\(\)')),
   ("traverse is sent to the bound tree", has(r'__yeet_owner_\d+->traverse\(__YeetCb_'))],
  raw=True)

t("I-2 — a receiver that is a temporary, inside a loop condition, is one expression evaluated per iteration",
  "class Src {\n"
  "    Int calls = 0;\n"
  "    - (Array#Int) pending { self.calls = self.calls + 1; return @[self.calls]; }\n"
  "    - (Int) spin {\n"
  "        Int n = 0;\n"
  "        until ([[self pending] any:@(Int)x with:<n> do:{ n = n + 1; return (x + [self count]) > 4; }]) { }\n"
  "        return n;\n"
  "    }\n"
  "}\n"
  "class App { + (void) main { Src s = [Src init]; const _ = [s spin]; } }\n",
  [("compiled", compiled_ok),
   ("the condition is the immediately-invoked lambda itself (nothing hoisted before the loop)",
    has(r'while \(!\(\(\[&\]\(\) -> decltype\(auto\) \{')),
   ("the temporary receiver is bound inside it (the direct impl call: a self-send inside an impl, D6)",
    has(r'auto&& __yeet_owner_\d+ = this->_pending_impl\(\);'))],
  raw=True)

# built the REFERENCE owners: the receiver of a send that STORES its
# closure — a widget's on*: handler, the Window's onKey:/onRightClick:/onMenuSelect:, a dialog
# completion, the canvas click, a Socket's handlers. The owner object holds a WEAK back-
# reference to the bound receiver (a strong one would be the cycle owner → handler → owner),
# copies its captures (deferred), and `self` in the body is the owner locked for the call; a
# void body whose owner is gone is a no-op. Every such slot is declared in its manifest
# (`stored` / a lane), and the hardcoded UI ladders render the closure form through it.
t("I-3 — a widget handler naming self is a weak-owner object; self is the locked widget",
  "// import UI (emit-only: needs the windowing toolchain)\n"
  "import Yeet.Graphics.UI: Button, UIEvent, Window;\n"
  "class App { + (void) main {\n"
  "    Window win = [Window headlessWidth:100 height:40];\n"
  "    Button btn = [Button init];\n"
  "    [btn onClick:@(UIEvent)e do:{ [self setActive:true]; }];\n"
  "} }\n",
  [("transpiled", compiled_ok),
   ("the widget is bound once", has(r'auto&& __yeet_owner_\d+ = btn;')),
   ("a weak back-reference, typed from the bound shared_ptr", has(r'::std::weak_ptr<__YeetCb_\d+_t_owner> __yeet_owner;')),
   ("self is the locked owner; a gone owner is a no-op", has(r'auto __yeet_self = ::Yeet::Core::yeet_weak_lock\(this->__yeet_owner\);\s*if \(!__yeet_self\) return;')),
   ("the send routes on it", has(r'__yeet_self->setActive\(true\)')),
   ("rendered through the declared slot: the EventHandler wrapper around the owned callable",
    has(r'__yeet_owner_\d+->setEventHandler\(::std::make_shared<::Yeet::Graphics::UI::EventHandler>\(::Yeet::Core::yeet_owned_call\(::std::make_shared<__YeetCb_'))],
  compile=False, raw=True)

t("I-3 — a widget handler that never names self is still a plain by-value lambda through the same slot",
  "// import UI (emit-only: needs the windowing toolchain)\n"
  "import Yeet.Graphics.UI: Button, UIEvent, Window;\n"
  "class App { + (void) main {\n"
  "    Button btn = [Button init];\n"
  "    MutableString log = [MutableString init];\n"
  "    [btn onClick:@(UIEvent)e with:<log> do:{ [log append:\"x\"]; }];\n"
  "    [btn onClick:null];\n"
  "} }\n",
  [("transpiled", compiled_ok),
   ("no owner binding", hasnt(r'__yeet_owner')),
   ("the declared template, a by-value lambda", has(r'btn->setEventHandler\(::std::make_shared<::Yeet::Graphics::UI::EventHandler>\(\[log\]\(')),
   ("the :null clear still goes to the declared setter", has(r'btn->setEventHandler\(nullptr\)'))],
  compile=False, raw=True)

t("I-3 — a member the widget lacks is the owner-member error naming the widget; category selectors are reachable",
  "// import UI (emit-only: needs the windowing toolchain)\n"
  "import Yeet.Graphics.UI: Button, UIEvent, Window;\n"
  "class App {\n"
  "    Int n = 0;\n"
  "    - (void) go { Button btn = [Button init]; [btn onClick:@(UIEvent)e do:{ self.n = 1; }]; }\n"
  "}\n",
  [("refused: self is its Button", rejects_with("`self` is its Button", "with:<self as app>"))],
  compile=False, raw=True)

t("I-3 — a widget's inherited (UIElement-routed) selector is a member of the owner",
  "// import UI (emit-only: needs the windowing toolchain)\n"
  "import Yeet.Graphics.UI: Button, UIEvent, Window;\n"
  "class App { + (void) main { Button btn = [Button init]; [btn onClick:@(UIEvent)e do:{ [self setVisible:false]; }]; } }\n",
  [("transpiled", compiled_ok),
   ("routed on the locked owner", has(r'__yeet_self->setVisible\(false\)'))],
  compile=False, raw=True)

t("I-3 — the Window's handlers and canvas click: self is the Window; every form renders through its slot",
  "// import UI (emit-only: needs the windowing toolchain)\n"
  "import Yeet.Graphics.UI: UIEvent, Window;\n"
  "class App { + (void) main {\n"
  "    Window win = [Window headlessWidth:100 height:40];\n"
  "    MutableString log = [MutableString init];\n"
  "    [win onKey:@(UIEvent)ev do:{ [self onKey:null]; }];\n"
  "    [win onKey:@(String)k with:<log> do:{ [log append:k]; [self onKey:null]; }];\n"
  "    [win onRightClick:@with:<log> do:{ [log append:\"rc\"]; [self onKey:null]; }];\n"
  "    [win onMenuSelect:@(UIEvent)e with:<log> do:{ [log append:e.stringValue]; [self onKey:null]; }];\n"
  "    [win fillRect:0 y:0 width:10 height:10 color:\"#ff0000\" onClick:@with:<log> do:{ [log append:\"hit\"]; [self onKey:null]; }];\n"
  "} }\n",
  [("transpiled", compiled_ok),
   # The file-dialog completions were removed here when the dialog left Window
   #: it is a FileDialogOverlay now — see its own pin below.
   ("five weak Window owners", lambda ok, cpp, err: ok and len(__import__('re').findall(r'::std::weak_ptr<__YeetCb_\d+_t_owner> __yeet_owner;', cpp)) == 5 or f"{len(__import__('re').findall(r'weak_ptr<__YeetCb', cpp))} owners"),
   ("self is the Window: the hardcoded instance ladder routes on the locked owner", has(r'__yeet_self->clearKeyHandlers\(\)')),
   ("onKey: UIEvent form", has(r'__yeet_owner_\d+->addKeyHandlerRaw\(::Yeet::Core::yeet_owned_call')),
   ("onKey: String form adapted to the key name", has(r'addKeyHandlerRaw\(\[__kh = ::Yeet::Core::yeet_owned_call\(::std::make_shared<__YeetCb_\d+>\([^)]*\)\)\]\(::Yeet::Graphics::UI::UIEvent __ev\) mutable \{ __kh\(__ev\.stringValue\); \}\)')),
   ("onRightClick: a no-parameter body", has(r'__yeet_owner_\d+->onRightClick\(::Yeet::Core::yeet_owned_call')),
   ("onMenuSelect:", has(r'__yeet_owner_\d+->setOnMenuSelect\(::std::make_shared<::Yeet::Graphics::UI::EventHandler>\(::Yeet::Core::yeet_owned_call')),
   ("the canvas click: the closure in slot 5", has(r'__yeet_owner_\d+->fillRectClick\(\(int64_t\)0, \(int64_t\)0, \(int64_t\)10, \(int64_t\)10, "#ff0000", ::Yeet::Core::yeet_owned_call'))],
  compile=False, raw=True)

t("the file dialog is a FileDialogOverlay, built and attached (not a Window launch verb)",
  "// import UI (emit-only: needs the windowing toolchain)\n"
  "import Yeet.Graphics.UI: UIEvent, Window, FileDialogOverlay;\n"
  "class App { + (void) main {\n"
  "    Window win = [Window headlessWidth:100 height:40];\n"
  "    MutableString log = [MutableString init];\n"
  "    FileDialogOverlay d1 = [FileDialogOverlay open:@(UIEvent)e with:<log> do:{ [log append:e.stringValue]; }];\n"
  "    [win attach:d1];\n"
  "    FileDialogOverlay d2 = [FileDialogOverlay save:@(UIEvent)e with:<log> do:{ [log append:e.stringValue]; } filename:\"a.txt\" startIn:\"/tmp\"];\n"
  "    [win attach:d2];\n"
  "    FileDialogOverlay d3 = [FileDialogOverlay directory:@(UIEvent)e with:<log> do:{ [log append:e.stringValue]; } startIn:\"/tmp\"];\n"
  "    [win attach:d3];\n"
  "} }\n",
  [("transpiled", compiled_ok),
   # The static factories build the overlay with the result continuation (an
   # EventHandler) and the dialog's args; [win attach:] presents it.
   ("open: routes to the FileDialogOverlay factory",
    has(r'::Yeet::Graphics::UI::FileDialogOverlay::makeOpen\(::std::make_shared<::Yeet::Graphics::UI::EventHandler>')),
   ("save:filename:startIn: keeps its two extra arguments",
    has(r'::Yeet::Graphics::UI::FileDialogOverlay::makeSave\(::std::make_shared<::Yeet::Graphics::UI::EventHandler>\([\s\S]*?\), "a\.txt", "/tmp"\)')),
   ("directory:startIn: keeps its extra argument",
    has(r'::Yeet::Graphics::UI::FileDialogOverlay::makeDirectory\(::std::make_shared<::Yeet::Graphics::UI::EventHandler>\([\s\S]*?\), "/tmp"\)')),
   ("the result closure captures by value (stored, fires on a later turn)", hasnt(r'makeOpen\(::std::make_shared<::Yeet::Graphics::UI::EventHandler>\(\[&\]')),
   ("presented through the overlay stack", has(r'->attachOverlay\(\w+\)')),
   # The launch verbs are gone from Window.
   ("no Window showFileDialog is emitted", hasnt(r'->showFileDialog\(')),
   ("no Window showSaveDialog is emitted", hasnt(r'->showSaveDialog\(')),
   ("no Window showDirectoryDialog is emitted", hasnt(r'->showDirectoryDialog\('))],
  compile=False, raw=True)

t("I-3 — a shared EventHandler is the closure's own object (a callback_class slot)",
  "// import UI (emit-only: needs the windowing toolchain)\n"
  "import Yeet.Graphics.UI: EventHandler, UIEvent, Window;\n"
  "class App { + (void) main {\n"
  "    MutableString log = [MutableString init];\n"
  "    EventHandler h = [EventHandler initWithClosure:@(UIEvent)e with:<log> do:{ [log append:e.stringValue]; }];\n"
  "    EventHandler h2 = [EventHandler initWithClosure:@(UIEvent)e do:{ }];\n"
  "} }\n",
  [("transpiled", compiled_ok),
   ("a local EventHandler subclass whose fire is the body", has(r'struct __YeetCb_\d+ final : public ::Yeet::Graphics::UI::EventHandler')),
   ("fire overrides", has(r'void fire\(::Yeet::Graphics::UI::UIEvent e\) override')),
   ("the static route returns it as an EventHandler", has(r'::std::static_pointer_cast<::Yeet::Graphics::UI::EventHandler>\(::std::make_shared<__YeetCb_')),
   ("the empty-body (unfolded do:) form renders the same way", lambda ok, cpp, err: ok and cpp.count("static_pointer_cast<::Yeet::Graphics::UI::EventHandler>(::std::make_shared<__YeetCb_") == 2 or "forms")],
  compile=False, raw=True)

t("a `class <Overlay>` overrides the native overlay virtuals (incl. the INPUT virtuals)",
  "// import UI (emit-only: needs the windowing toolchain)\n"
  "import Yeet.Graphics.UI: Overlay, RenderContext, UIEvent;\n"
  "class Banner <Overlay> {\n"
  "    - (void) render:(RenderContext)ctx { }\n"
  "    - (Bool) capturesInput { return true; }\n"
  "    - (Bool) stacksOverActiveModal { return false; }\n"
  "    - (Bool) onClick:(UIEvent)e { return true; }\n"
  "    - (Bool) onKey:(UIEvent)e { return false; }\n"
  "    - (Bool) wantsDismiss { return false; }\n"
  "}\n",
  [("transpiled", compiled_ok),
   ("derives from the native Overlay base", has(r'class Banner : public ::Yeet::Graphics::UI::Overlay')),
   ("render overrides (single-arg, by shared_ptr)", has(r'void render\(const ::std::shared_ptr<::Yeet::Graphics::UI::RenderContext>& \w+\) override')),
   ("capturesInput overrides", has(r'bool capturesInput\(\) override')),
   ("stacksOverActiveModal overrides", has(r'bool stacksOverActiveModal\(\) override')),
   # The input virtuals are the piece with no in-tree precedent (WidgetBoundary
   # only overrode render:). They must emit exactly as the C++ base declares them:
   ("onClick overrides, UIEvent BY VALUE", has(r'bool onClick\(::Yeet::Graphics::UI::UIEvent \w+\) override')),
   ("onKey overrides, UIEvent BY VALUE", has(r'bool onKey\(::Yeet::Graphics::UI::UIEvent \w+\) override')),
   ("wantsDismiss overrides", has(r'bool wantsDismiss\(\) override')),
   # Regression guards for the signature convention the C++ base must match (a
   # const or const& virtual would NOT be overridden and `override` would fail to
   # compile on the host). Keep yeet_graphics_ui_overlay.h in lockstep.
   ("no const-qualified override is emitted", hasnt(r'capturesInput\(\) const override')),
   ("onClick is not emitted by const-ref", hasnt(r'onClick\(const ::Yeet::Graphics::UI::UIEvent'))],
  compile=False, raw=True)

t("[window attach:o] / [window detach:o] route to the C++ OverlayStack entry points",
  "// import UI (emit-only: needs the windowing toolchain)\n"
  "import Yeet.Graphics.UI: Window, Overlay, RenderContext;\n"
  "class Banner <Overlay> {\n"
  "    - (void) render:(RenderContext)ctx { }\n"
  "    - (Bool) capturesInput { return false; }\n"
  "}\n"
  "class App { + (void) main {\n"
  "    Window win = [Window headlessWidth:400 height:300];\n"
  "    Banner b = [Banner init];\n"
  "    [win attach:b];\n"
  "    [win detach:b];\n"
  "} }\n",
  [("transpiled", compiled_ok),
   # attach:/detach: are the single entry point to the overlay stack; the argument
   # is a shared_ptr to an Overlay subclass that up-casts implicitly in C++.
   ("attach: routes to attachOverlay", has(r'->attachOverlay\(\w+\)')),
   ("detach: routes to detachOverlay", has(r'->detachOverlay\(\w+\)'))],
  compile=False, raw=True)

t("the native ModalOverlay (generic modal panel) replaces the welded setModal:/setScrim:",
  "// import UI (emit-only: needs the windowing toolchain)\n"
  "import Yeet.Graphics.UI: Window, ModalOverlay, VerticalList;\n"
  "class App { + (void) main {\n"
  "    Window win = [Window headlessWidth:400 height:300];\n"
  "    VerticalList panel = [VerticalList init];\n"
  "    ModalOverlay m = [ModalOverlay initWithPanel:panel];\n"
  "    [m setScrimColor:\"#000000aa\"];\n"
  "    [win attach:m];\n"
  "    [win detach:m];\n"
  "} }\n",
  [("transpiled", compiled_ok),
   # initWithPanel: constructs the native overlay with the tree panel (which
   # up-casts to shared_ptr<UIElement> implicitly in C++).
   ("initWithPanel: constructs the native ModalOverlay",
    has(r'::std::make_shared<::Yeet::Graphics::UI::ModalOverlay>\(\w+\)')),
   ("setScrimColor: routes to the native setter", has(r'->setScrimColor\(')),
   # Presented and dismissed through the overlay stack, like any overlay — never a
   # welded Window member.
   ("attach: routes to attachOverlay", has(r'->attachOverlay\(\w+\)')),
   ("detach: routes to detachOverlay", has(r'->detachOverlay\(\w+\)')),
   # The welded modal scrim is gone: no setModal/clearModal/setScrim is emitted.
   ("no welded setModal is emitted", hasnt(r'->setModal\(')),
   ("no welded clearModal is emitted", hasnt(r'->clearModal\(')),
   ("no welded setScrim is emitted", hasnt(r'->setScrim\('))],
  compile=False, raw=True)

t("I-3 — a Socket handler naming self is a weak-owner object on the loop lane (deferred: by-value captures; no UI guard)",
  "import Yeet.Net.Sockets: Socket;\n"
  "class App { + (void) main {\n"
  "    Socket server = [Socket listenOnPort:38590];\n"
  "    MutableString log = [MutableString init];\n"
  "    [server onConnection:@(Socket)conn with:<log> do:{ [log append:\"c\"]; [self unwatch]; }];\n"
  "} }\n",
  [("compiled", compiled_ok),
   ("a weak Socket owner", has(r'::std::weak_ptr<__YeetCb_\d+_t_owner> __yeet_owner;')),
   ("the deferred capture is a by-value field", has(r'__YeetCb_\d+_t_log log;')),
   ("self is the locked socket", has(r'__yeet_self->unwatch\(\)')),
   ("the handler receives the owned callable", has(r'__yeet_owner_\d+->onConnection\(::Yeet::Core::yeet_owned_call'))],
  raw=True)

t("I-3 — onError:handler: is a ClosureFaultHandler object; self is the overridden Subscription",
  "import Yeet.Foundation.ControlBus: ControlBus, ControlBusPacket, Subscription, Broker, BrokerFault;\n"
  "class App { + (void) main {\n"
  "    Broker b = [Broker init];\n"
  "    Subscription s = [b subscribe:\"t\" closureHandler:@(ControlBusPacket)m do:{ throw [Exception initWithMessage:\"boom\"]; }];\n"
  "    [b onError:s handler:@(BrokerFault)f do:{ [self deactivate]; }];\n"
  "} }\n",
  [("compiled", compiled_ok),
   ("a local ClosureFaultHandler subclass", has(r'struct __YeetCb_\d+ final : public ::Yeet::Foundation::ControlBus::ClosureFaultHandler')),
   ("handleFault is the body", has(r'void handleFault\(::Yeet::Foundation::ControlBus::BrokerFault f\) override')),
   ("self is the subscription, through the weak back-reference", has(r'this->subscription\(\)\.deactivate\(\)')),
   ("installed through the object form", has(r'b->onErrorHandler\(s, ::std::make_shared<__YeetCb_'))],
  raw=True)


t("I-1 — with:<self as me> is the way to the enclosing object from an in-frame closure",
  "class Ctl {\n"
  "    Int _n = 0;\n"
  "    - (void) sum:(Array)xs {\n"
  "        [xs forEach:@(Int)x with:<self as me> do:{ me._n = me._n + x; }];\n"
  "    }\n"
  "}\n"
  "class App { + (void) main { Ctl c = [Ctl init]; [c sum:@[1, 2]]; } }\n",
  [("compiled", compiled_ok),
   ("the enclosing object is captured under its name, strongly", has(r'me = ::std::static_pointer_cast<::Main::Ctl>\(shared_from_this\(\)\)')),
   ("no raw this capture", hasnt(r'\[this\]\('))],
  raw=True)

# A bare Do block value is owned by an Invocation: a body that
# names `self` lowers to a local Invocation subclass; `self` is that object; an in-frame
# owner holds its captures BY REFERENCE (a reassignment still reaches the outer local).
t("I-1 — a Do value naming self lowers to an Invocation owner; captures stay by reference",
  "class Runner {\n"
  "    - (void) each:(Int)count action:(Int Do)handler { repeat count as i { [handler invoke:i]; } }\n"
  "    - (String) go {\n"
  "        String got = \"\";\n"
  "        Int total = 0;\n"
  "        Runner r = [Runner init];\n"
  "        [r each:3 action:@(Int)i with:<got, total> do:{ total = total + i; got = [self label]; }];\n"
  "        return got;\n"
  "    }\n"
  "}\n"
  "class App { + (void) main { Runner r = [Runner init]; const _ = [r go]; } }\n",
  [("compiled", compiled_ok),
   ("a local Invocation subclass", has(r'struct __YeetCb_\d+ final : public ::Yeet::Core::Invocation')),
   ("the in-frame fields are references", has(r'__YeetCb_\d+_t_total& total;')),
   ("self is the owner object", has(r'static_pointer_cast<::Yeet::Core::Invocation>\(this->shared_from_this\(\)\)->label\(\)')),
   ("the default label names the enclosing method", has(r'setLabel\("Runner::go closure"\)')),
   ("the slot receives the owned callable", has(r'yeet_owned_call\(::std::make_shared<__YeetCb_'))],
  raw=True)

t("I-1 — a Do value that never names self is still a plain lambda (the optimisation)",
  "class Runner {\n"
  "    - (void) each:(Int)count action:(Int Do)handler { repeat count as i { [handler invoke:i]; } }\n"
  "    - (Int) go {\n"
  "        Int total = 0;\n"
  "        Runner r = [Runner init];\n"
  "        [r each:3 action:@(Int)i with:<total> do:{ total = total + i; }];\n"
  "        return total;\n"
  "    }\n"
  "}\n"
  "class App { + (void) main { Runner r = [Runner init]; const _ = [r go]; } }\n",
  [("compiled", compiled_ok),
   ("no owner object", hasnt(r'::Yeet::Core::Invocation')),
   ("by-reference lambda capture", has(r'\[&total\]'))],
  raw=True)

# A deferred Invocation slot (offload: / after:do: / a Broker's fault handler) copies its
# captures (S3′) and `self` is the owner; `[self setLabel:]` routes (a keyword selector on
# the owner — the selector-key lookup bug fixed in ).
# ── B.4: Do blocks have a lifetime — ephemeral, invoke-only (L3.6) ───────────────

# A Do block is a by-reference lambda bound to the frame that supplies it. The one
# legitimate use of a Do PARAM is invoking it in the same method. These four cases
# were "verified to compile" before B.4 (the L3.6 holes) and are now rejected.

# Hole: capturing a Do param into a (stored) closure — the std::function would be
# copied with its by-reference captures into a handler that runs after the frame.
t("B.4 — a Do param can't be captured into a closure (L3.6)",
  "import Yeet.Graphics.UI: Button, UIEvent;\n"
  "class C {\n"
  "    - (void) wire:(Button)btn handler:(Do)handler {\n"
  "        [btn onClick:@(UIEvent)ev with:<handler> do:{ [handler invoke]; }];\n"
  "    }\n"
  "}\n",
  [("rejected as an uncapturable ephemeral block",
    rejects_with("Do block", "can't be captured"))],
  compile=False, raw=True)

# Hole: passing a Do param as a message argument (a collection stores it).
t("B.4 — a Do param can't be passed as a value argument (L3.6)",
  # `arr` is a LOCAL (appending to a value-typed *parameter* is independently an
  # error now — value_param_mutation — which would otherwise mask the Do rejection
  # under test); the subject here is the Do param handed in as a value argument.
  "class C {\n"
  "    - (void) stash:(Do)handler {\n"
  "        Array arr = @[];\n"
  "        [arr append:handler];\n"
  "    }\n"
  "}\n",
  [("rejected as an ephemeral value", rejects_with("Do block", "ephemeral"))],
  compile=False, raw=True)

# Hole: handing a Do VARIABLE to a lane/handler slot (after:do:) — its captures are
# already by-reference, so the lane's copy still dangles. (An INLINE block to the
# same slot is fine — the lane makes gen_closure copy its captures; see below.)
t("B.4 — a Do param can't be handed to a handler slot (L3.6)",
  "import Yeet.Foundation.OS: OS;\n"
  "class C {\n"
  "    - (void) sched:(Do)handler { [OS after:1 do:handler]; }\n"
  "}\n",
  [("rejected with the ephemeral-handler message",
    rejects_with("Do block handed to a handler slot"))],
  compile=False, raw=True)

# Hole: returning a Do param.
t("B.4 — a Do param can't be returned (L3.6)",
  "class C {\n"
  "    - (Do) give:(Do)handler { return handler; }\n"
  "}\n",
  [("rejected as a non-returnable ephemeral block",
    rejects_with("Do block", "ephemeral"))],
  compile=False, raw=True)

# Guard against over-triggering: the legitimate uses — invoking a Do param, and an
# INLINE block handed to a lane slot — still compile unchanged.
t("B.4 — invoking a Do param, and an inline block to a lane slot, still compile",
  "import Yeet.Foundation.OS: OS;\n"
  "class Timer {\n"
  "    - (void) tick:(Do)handler { repeat 2 { [handler invoke]; } }\n"
  "    - (void) each:(Int Do)step { [step invoke:3]; }\n"
  "    - (void) go { MutableString s = [MutableString init]; [OS after:1 do:@with:<s> do:{ [s append:\"x\"]; }]; }\n"
  "}\n",
  [("[handler invoke] lowers to a call",  has(r'\bhandler\(\)')),
   ("[step invoke:3] lowers to a call",   has(r'\bstep\(\(int64_t\)3\)')),
   ("the inline after:do: block still emits", has(r'after_do\('))],
  compile=False, raw=True)

# ── B.5: capture-type knowledge — Map value types through get: (L3.7) ────────────

# Before B.5 a Map value type was untracked, so `const v = [m get:k]` was type-
# unknown — a capturable local with no form for a lane rule to classify, and a send
# on it couldn't route (emitted a broken `v.uppercased()`). B.5 tracks the value
# type (from a `Map#V` declaration or `[Map initWithKeys:String withValues:V]`), so
# get: yields V and the send routes. (Typed-collection elements through at:/get:
# already inferred; the Map value side was the hole.)
# a Map get: is a `V?` — the binding is NOT narrowed non-null any more
# (it used to be, and `[v uppercased]` emitted `yeet_string_uppercased(v)` of an optional — C++ that
# never compiled; these pins were emit-only). The typed value routes once the optional is guarded.
t("B.5 — a Map#V get: result is typed and routes (L3.7)",
  "class C {\n"
  "    - (String) go {\n"
  "        Map#String m = [Map initWithKeys:String withValues:String];\n"
  "        const v = [m get:\"k\"];\n"
  "        if (v == null) { return \"\"; }\n"
  "        return [v uppercased];\n"
  "    }\n"
  "}\n",
  [("the get: value routes as a String (narrowed by the guard; a Value since Onevalue, read as its type)",
    has(r'::Yeet::Core::yeet_string_uppercased\(v\)')),
   ("not the broken unknown-receiver form", hasnt(r'\bv\.uppercased\(\)|\bv->uppercased\(\)'))],
  compile=False, raw=True)

t("B.5 / §3l — an unguarded send on a Map#V get: result is the null-safety error (it used to be a dereference)",
  "class C {\n"
  "    - (String) go {\n"
  "        Map#String m = [Map initWithKeys:String withValues:String];\n"
  "        const v = [m get:\"k\"];\n"
  "        return [v uppercased];\n"
  "    }\n"
  "}\n",
  [("rejected as a send to a nullable", rejects_with("may be null"))],
  compile=False, raw=True)

t("Life / §3l — `Int? c = [counts get:k]; c ?? 0` coalesces the OPTIONAL (not a dereference of it)",
  "class App { + (void) main { Map#Int counts = [Map initWithKeys:String withValues:Int];\n"
  "  Int? c = [counts get:\"a\"]; [counts set:\"a\" to:((c ?? 0) + 1)]; } }\n",
  [("compiled", compiled_ok),
   ("yeet_or_as<Int> over the Value itself (the `Int?` names its type, Onevalue)", has(r'yeet_or_as<int64_t>\(c, \(int64_t\)0\)')),
   ("never a dereference", hasnt(r'\(\*c\)|c\.unbox<'))],
  compile=False, raw=True)

# The value type is also inferred from an untyped local bound to the typed
# constructor (no Map#V annotation), through the same get:.
t("B.5 — Map value type inferred from initWithKeys:withValues: (L3.7)",
  "class C {\n"
  "    - (String) go {\n"
  "        const m = [Map initWithKeys:String withValues:String];\n"
  "        const v = [m get:\"k\"];\n"
  "        if (v == null) { return \"\"; }\n"
  "        return [v uppercased];\n"
  "    }\n"
  "}\n",
  [("the inferred Map value routes as a String",
    has(r'::Yeet::Core::yeet_string_uppercased\(v\)'))],
  compile=False, raw=True)

# ── B.6: the lane rule governs UI-thread safety (L3.8) ───────────────────────────

# The UI-thread guard is driven by the closure's LANE (B.1 derives _thread_context
# from it), not by an ad-hoc flag. These two cases pin both directions so the
# derivation can't regress, closing out Step B's UI-safety acceptance.

# (C.5 native tail) A background-lane body (subscribeAsync) issuing a VOID
# structural selector on a serialized Window now EMITS a plain call: the guard is
# retired and Window::addChild marshals to the main lane itself (the funnel), so a
# cross-lane void send queues instead of being a compile error. `win` is a
# serialized object, so capturing it via with:<win> is allowed (C.4), and a void
# send to it cross-lane is allowed (C.3 rejects only reads / non-void sends).
t("B.6 — a cross-lane VOID Window structural send compiles (guard retired; funnel marshals)",
  "import Yeet.Foundation.ControlBus: ControlBus, ControlBusPacket, Subscription;\n"
  "import Yeet.Graphics.UI: Label, Window;\n"
  "class C {\n"
  "    - (void) go:(Window)win {\n"
  "        Subscription s = [ControlBus subscribeAsync:@(ControlBusPacket)msg with:<win> do:{\n"
  # (N-3, : this was `[win addChild:win]` — one argument, and a Window as the
  # child. Window has no such method; the real selector is the five-part one.)
  "            [win addChild:[Label init] atX:0 y:0 width:1 height:1];\n"
  "        }];\n"
  "    }\n"
  "}\n",
  [("emits the call (no UI-thread guard)", has(r'win->addChild\(')),
   ("no false UI-thread error",            hasnt(r'UI-thread-only'))],
  compile=False, raw=True)

# A main-lane body (after:do: fires on the EventLoop/UI thread) MAY touch the widget
# tree — the lane says it is UI-safe, so no false guard (this is what B.1 fixed).
t("B.6 — a UI call from a main-lane (after:do:) body compiles (no false guard)",
  "import Yeet.Foundation.OS: OS;\n"
  "import Yeet.Graphics.UI: Window, Label;\n"
  "class C {\n"
  "    - (void) go:(Window)win {\n"
  "        [OS after:1 do:@with:<win> do:{ [win addChild:[Label init] atX:0 y:0 width:1 height:1]; }];\n"
  "    }\n"
  "}\n",
  [("the main-lane UI call emits (not guarded)", has(r'win->addChild\(')),
   ("no false UI-thread error", hasnt(r'UI-thread-only'))],
  compile=False, raw=True)

# ── C.2: serialized-object trampolines ──────────────────────────────────────────
# A `serialized class` gets enable_shared_from_this, a home-lane member captured at
# construction, and each public void instance method split into a trampoline
# (home-lane inline fast path; else a weak self-call queued on the home lane) + an
# `_impl` carrying the body. This case also COMPILES (non-UI), so the generated
# trampoline is proven to build, not merely string-matched. The fixtures import
# the bus: a program that provably has one thread gets the DIRECT trampoline instead (D6).
_BUS_IMPORT = "import Yeet.Foundation.ControlBus: ControlBus;\n"
SER_SRC = (
    _BUS_IMPORT +
    "class Tally {\n"
    "    Int n = 0;\n"
    "    - (void) bump { self.n = self.n + 1; }\n"
    "    - (void) add:(Int)x { self.n = self.n + x; }\n"
    "}\n\n"
    "class App {\n"
    "    + (void) main {\n"
    "        Tally t = [Tally init];\n"
    "        [t bump];\n"
    "        [t add:5];\n"
    "    }\n"
    "}\n"
)
t("C.2 — a class gets esft + a home-lane member captured at construction (bundle 4: the CREATING lane, nullable)",
  SER_SRC,
  [("compiled", compiled_ok),
   ("enable_shared_from_this", has(r'enable_shared_from_this<[^>]*Tally>')),
   ("home-lane member is the lane the constructor ran on (null off any lane), not pinned to main",
    has(r'_yeet_home_lane\s*=\s*::Yeet::Core::rt::Lane::current\(\)')),
   ("and never the old main() pin", hasnt(r'_yeet_home_lane\s*=\s*&::Yeet::Core::rt::LaneRegistry'))],
  raw=True)

t("C.2 — a void method splits into a trampoline (fast path + the waited cross-lane call, bundle 4) and an _impl",
  SER_SRC,
  [("compiled", compiled_ok),
   ("inline fast path: unhomed, home lane unbound (marshal's rule, Relay 2026-10-27), or already on the home lane",
    has(r'if \(_yeet_home_lane == nullptr \|\| !_yeet_home_lane->has_thread\(\) \|\| _yeet_home_lane->is_current\(\)\)')),
   ("weak self-capture (reserved-prefix local)", has(r'auto _yeet_weak_self = weak_from_this\(\);')),
   ("(bundle 5″) the trampoline is small — fast path, then the cold hop member — so it inlines at the send site",
    has(r'inline void Tally::bump\(\) \{\s*\n\s*if \(_yeet_home_lane == nullptr[^\n]*\) \{\s*\n\s*_bump_impl\(\);\s*\n\s*return;\s*\n\s*\}\s*\n\s*_bump_hop\(\);\s*\n\}')),
   ("the hop is declared never-inlined and cold", has(r'\[\[gnu::noinline\]\] \[\[gnu::cold\]\] void _bump_hop\(\);')),
   ("no-arg bump is queued to the home lane AND waited for (rt::yeet_run_on_home), a weak self-call to the impl",
    has(r'yeet_run_on_home\(_yeet_home_lane, "bump", "Tally", static_cast<const void\*>\(this\), \[_yeet_weak_self\]\(\) \{\s*\n\s*auto _yeet_self = ::std::static_pointer_cast<(?:::Main::)?Tally>\(_yeet_weak_self\.lock\(\)\);\s*\n\s*if \(!_yeet_self\) throw ::Yeet::Core::NullReferenceException\("a queued send of Tally bump found its receiver released"\);\s*\n\s*_yeet_self->_bump_impl\(\);')),
   ("no fire-and-forget post is left in the trampoline", hasnt(r'_yeet_home_lane->post\(')),
   ("the body lives in the impl, not the trampoline", has(r'void Tally::_bump_impl\(\)')),
   ("a self-send still routes through the trampoline (inline on the home lane)",
    has(r'\bbump\(\)'))],
  raw=True)

t("C.2 — a method argument is forwarded by value into the queued send (arguments-only, S5)",
  SER_SRC,
  [("compiled", compiled_ok),
   ("the arg is captured by value in the queued lambda", has(r'yeet_run_on_home\(_yeet_home_lane, "add:", "Tally", static_cast<const void\*>\(this\), \[_yeet_weak_self, x = ::Yeet::Core::yeet_lane_copy\(x\)\]')),
   ("and forwarded to the impl", has(r'_yeet_self->_add_impl\(x\)')),
   ("impl carries the typed parameter", has(r'void Tally::_add_impl\(::Yeet::Core::Value x\)'))],
  raw=True)

# A local declared in one loop body and again in a later sibling loop body is two
# declarations: each loop body is its own C++ block. Before loop bodies got their own
# declared-vars scope the second `Int x = …` emitted as a bare `x = …` ("'x' was not
# declared in this scope"). Found by the Broker demo's World#setup.
LOOP_SCOPE_SRC = (
    "class App {\n"
    "    + (void) main {\n"
    "        Int total = 0;\n"
    "        repeat 3 as i {\n"
    "            Int x = i * 2;\n"
    "            total = total + x;\n"
    "        }\n"
    "        repeat 2 as k {\n"
    "            Int x = k + 10;\n"
    "            total = total + x;\n"
    "        }\n"
    "        Int n = 0;\n"
    "        until (n >= 2) {\n"
    "            Int x = 100;\n"
    "            total = total + x;\n"
    "            n = n + 1;\n"
    "        }\n"
    "    }\n"
    "}\n"
)
t("scoping — a local redeclared in sibling loop bodies is a fresh declaration in each",
  LOOP_SCOPE_SRC,
  [("compiled", compiled_ok),
   ("three declarations of x, one per loop body",
    lambda ok, cpp, err: True if len(re.findall(r'int64_t x = ', cpp or "")) == 3
                         else f"expected 3 declarations of x, found {len(re.findall(r'int64_t x = ', cpp or ''))}")],
  raw=True)

# The trampoline's locals must not shadow the method's own parameters: before the
# reserved-prefix rename, `say:(String)s` emitted `if (auto s = w.lock()) s->_say_impl(s);`
# — the locked self passed as the string (found by the Broker demo's serialized Log).
SER_SHADOW_SRC = (
    _BUS_IMPORT +
    "class Journal {\n"
    "    String last = \"\";\n"
    "    Int width = 0;\n"
    "    - (void) say:(String)s { self.last = s; }\n"
    "    - (void) widen:(Int)w { self.width = self.width + w; }\n"
    "}\n\n"
    "class App {\n"
    "    + (void) main {\n"
    "        Journal j = [Journal init];\n"
    "        [j say:\"hello\"];\n"
    "        [j widen:3];\n"
    "    }\n"
    "}\n"
)
t("C.2 — a serialized method whose parameters are named `s` / `w` is forwarded intact (no shadowing)",
  SER_SHADOW_SRC,
  [("compiled", compiled_ok),
   ("the string parameter reaches the impl, not the locked self",
    has(r'_yeet_self->_say_impl\(s\);')),
   ("the `w` parameter is captured beside the reserved weak self", has(r'yeet_run_on_home\(_yeet_home_lane, "widen:", "Journal", static_cast<const void\*>\(this\), \[_yeet_weak_self, w = ::Yeet::Core::yeet_lane_copy\(w\)\]')),
   ("and forwarded", has(r'_yeet_self->_widen_impl\(w\)'))],
  raw=True)

t("C.2 — (D17/D6, bundle 5″) EVERY plain class is homed, with no keyword; a program that provably has ONE thread (no bus, no reactor) gets the DIRECT trampoline: no lane check, no hop, no lane bind",
  "class Plain {\n"
  "    Int n = 0;\n"
  "    - (void) tick { self.n = self.n + 1; }\n"
  "}\n\n"
  "class App {\n"
  "    + (void) main {\n"
  "        Plain p = [Plain init];\n"
  "        [p tick];\n"
  "    }\n"
  "}\n",
  [("compiled", compiled_ok),
   ("the home word, created-on", has(r'_yeet_home_lane = ::Yeet::Core::rt::Lane::current\(\)')),
   ("the impl split", has(r'void Plain::_tick_impl\(\)')),
   ("the trampoline is the direct call", has(r'inline void Plain::tick\(\) \{\s*\n\s*_tick_impl\(\);\s*\n\}')),
   ("no hop, no lane check anywhere", hasnt(r'yeet_run_on_home|_tick_hop|_yeet_home_lane == nullptr')),
   ("a compute-only program binds no lane: no main-lane bind, no wake, no exit drain", hasnt(r'main\(\)\.bind_current_thread\(\)|set_wake\(|main\(\)\.drain\(\)')),
   ("no fire-and-forget post anywhere", hasnt(r'->post\(\[w'))],
  raw=True)

t("C.2 — (D17) a class extending a NATIVE type (a TimerHandler) is not homed: no home word, no trampoline — its base owns the threading contract",
  "import Yeet.Foundation.Timer: TimerHandler;\n"
  "class Beat : TimerHandler {\n"
  "    Int n = 0;\n"
  "    - (void) onTick { self.n = self.n + 1; }\n"
  "    - (void) poke { self.n = self.n + 2; }\n"
  "}\n\n"
  "class App {\n"
  "    + (void) main {\n"
  "        Beat b = [Beat init];\n"
  "        [b poke];\n"
  "    }\n"
  "}\n",
  [("compiled", compiled_ok),
   ("no home word on Beat", lambda ok, cpp, err: True if (cpp or "").count("_yeet_home_lane = ::Yeet::Core::rt::Lane::current()") == 1   # App's only
                                                else f"home words: {(cpp or '').count('_yeet_home_lane = ::Yeet::Core::rt::Lane::current()')}"),
   ("no impl split on Beat", hasnt(r'_poke_impl|_onTick_impl'))],
  raw=True)

t("C.2 — (D17) a subclass inherits the root's home word; its overriding method's TRAMPOLINE is the virtual one and the impl is plain",
  _BUS_IMPORT +
  "class Animal {\n"
  "    String name = \"\";\n"
  "    - (String) speak { return \"...\"; }\n"
  "    - (String) describe { return self.name ++ [self speak]; }\n"
  "}\n"
  "class Dog : Animal {\n"
  "    - (String) speak { return \"woof\"; }\n"
  "}\n"
  "class App {\n"
  "    + (void) main {\n"
  "        Animal a = [Dog init];\n"
  "        String s = [a describe];\n"
  "    }\n"
  "}\n",
  [("compiled", compiled_ok),
   ("one home word (Animal's)", lambda ok, cpp, err: True if (cpp or "").count("_yeet_home_lane = ::Yeet::Core::rt::Lane::current()") == 2   # Animal + App
                                                else f"home words: {(cpp or '').count('_yeet_home_lane = ::Yeet::Core::rt::Lane::current()')}"),
   ("Animal::speak is virtual on the trampoline", has(r'virtual ::Yeet::Core::Value speak\(\);')),
   ("Dog's trampoline hops under its own name and casts the weak self back to Dog",
    all_of(has(r'yeet_run_on_home\(_yeet_home_lane, "speak", "Dog"'), has(r'static_pointer_cast<(?:::Main::)?Dog>\(_yeet_weak_self\.lock\(\)\)'))),
   ("the impls are plain", has(r'::Yeet::Core::Value _speak_impl\(\);')),
   ("(D6) `[self speak]` inside describe's impl stays on the VIRTUAL trampoline — speak is overridden",
    has(r'this->speak\(\)')),
   ("…and never the direct impl, which would skip Dog's body", hasnt(r'this->_speak_impl\(\)'))],
  raw=True)

# a send or a property access on an object of the program's
# own classes checks its receiver: null is a NullReferenceException at the site, in every
# build (it used to run the method on null, or die on a signal). `self` is never checked.
_P27 = (
    "class Part {\n    Int x;\n    - (Int) seven { return 7; }\n    - (Int) plus:(Int)n { return self.x + n; }\n"
    "    - (Int) twice { return [self plus:self.x]; }\n}\n"
    "class Holder {\n    Part part = [Part init];\n    - (void) fill { self.part = [Part init]; }\n}\n"
    "class Main {\n    + (void) main {\n        Holder h = [Holder init];\n        [h fill];\n"
    "        Int a = [h.part seven];\n        Int b = [h.part plus:2];\n        Int c = h.part.x;\n"
    "        h.part.x = a + b + c;\n    }\n}\n")
t("P2-7 — a send to a program object is null-checked at the site; a self-send is not",
  _P27,
  # a send whose receiver is a borrowed object read (a property, here
  # `h.part`) now copies the receiver by value (yeet_pin, shared_ptr +1) so a method that
  # releases that slot cannot free the receiver mid-call. The null check (yeet_nn) is still
  # emitted, now inside the pin; a property READ is not a call and is not pinned; a self-send
  # is still a plain call and never wrapped.
  [("a unary send is null-checked and its receiver pinned", has(r'yeet_pin\(::Yeet::Core::yeet_nn\(.*->part, "Part", "seven"\)\)->seven\(\)')),
   ("a keyword send too", has(r'yeet_pin\(::Yeet::Core::yeet_nn\(.*->part, "Part", "plus:"\)\)->plus\(')),
   ("a property read is null-checked but not pinned", has(r'yeet_nn\(.*->part, "Part", "x"\)->x')),
   ("the outer receiver `h` is checked as well", has(r'yeet_nn\(h, "Holder", "part"\)->part')),
   ("a send to self is a plain call", has(r'this->\w*plus\w*\(')),
   ("… and is never wrapped", hasnt(r'yeet_nn\(this\b'))],
  raw_text=True)
t("P2-7 — the runtime's check throws NullReferenceException naming the send",
  "class Main {\n    + (void) main { }\n}\n",
  [("yeet_nn is defined beside the exception it throws",
    lambda ok, cpp, err: True if re.search(r'inline P&& yeet_nn\(P&& p, const char\* type, const char\* sel\)', _load_stdlib_src())
    else "yeet_nn not found in the runtime"),
   ("the failure path throws NullReferenceException",
    lambda ok, cpp, err: True if re.search(r'yeet_nil_send\(const char\* type, const char\* sel\) \{\s*throw NullReferenceException\(', _load_stdlib_src())
    else "yeet_nil_send does not throw NullReferenceException")],
  raw_text=True)

t("C.2 — (D19) every homed class gets a yeet_adopt_children walk: single property, Array#T, Set#T (._order), Map#T (._order/.second, P2-9 one-table); a subclass overrides and calls its base first",
  "// yeet:allow-multiclass\n"
  "class Leaf { Int v = 0; }\n"
  "class Branch { Array#Leaf leaves = @[]; Leaf? one; Set#Leaf bag; - init { self.bag = [Set initWithType:Leaf]; } }\n"
  "class Twig : Branch { Map#Leaf byName; - init { self.byName = [Map initWithKeys:String withValues:Leaf]; } }\n"
  "class App { + (void) main { Twig t = [Twig init]; } }\n",
  [("compiled", compiled_ok),
   ("a leaf with no homed children gets the empty root walk", has(r'virtual void yeet_adopt_children\(::Yeet::Core::rt::Lane\* home\) noexcept \{ \(void\)home; \}')),
   # the descent is rt::yeet_adopt_descend, which bounds its depth (:
   # a direct `_e->yeet_adopt_children(home)` recursed once per node and overflowed on a long chain)
   ("Array#Leaf: each element adopted if unhomed, then descended into",
    has(r'for \(auto& _e : this->leaves\) \{ if \(_e && _e->_yeet_home_lane == nullptr\) \{ _e->_yeet_home_lane = home; ::Yeet::Core::rt::yeet_adopt_descend\(_e\.get\(\), home\); \} \}')),
   ("single nullable property adopted", has(r'if \(this->one && this->one->_yeet_home_lane == nullptr\) \{ this->one->_yeet_home_lane = home; ::Yeet::Core::rt::yeet_adopt_descend\(this->one\.get\(\), home\); \}')),
   ("(P2-3) no walk calls a child's yeet_adopt_children directly", hasnt(r'->yeet_adopt_children\(home\)')),
   ("(P2-3) a class that owns objects releases them through the bounded yeet_release",
    all_of(has(r'~Branch\(\) noexcept \{'), has(r'::Yeet::Core::yeet_release\(this->one\);'))),
   ("Set#Leaf walks ._order (P2-9 one-table, as Map)", has(r'for \(auto& _e : this->bag\._order\)')),
   ("Map#Leaf walks ._order by .second", has(r'for \(auto& _kv : this->byName\._order\) \{ if \(_kv\.second && _kv\.second->_yeet_home_lane == nullptr\)')),
   ("the subclass overrides (declared in the class, defined out of line after every class) and calls the base walk first",
    all_of(has(r'void yeet_adopt_children\(::Yeet::Core::rt::Lane\* home\) noexcept override;'), has(r'inline void Twig::yeet_adopt_children\(::Yeet::Core::rt::Lane\* home\) noexcept \{\s*\n\s*::Main::Branch::yeet_adopt_children\(home\);')))],
  raw=True)

# ── C.3: cross-lane send/read rejection on a serialized object ───────────────────
# Inside a cross-lane body (a background subscribeAsync closure), a serialized
# object may be sent VOID selectors (queued to its home lane by C.2's trampoline),
# but a non-void send or a property read is a stale/racy cross-lane access and is a
# compile error naming the pub/sub fix (design §3.3, S4). On the home lane, both are
# fine (no false positive).
SER_BUS = (
    "import Yeet.Foundation.ControlBus: ControlBus, ControlBusPacket;\n"
    "class Tally {\n"
    "    Int n = 0;\n"
    "    - (void) bump { self.n = self.n + 1; }\n"
    "    - (Int) count { return self.n; }\n"
    "}\n"
    "class App {\n"
    "    + (void) main {\n"
    "        Tally t = [Tally init];\n"
    "        {BODY}\n"
    "    }\n"
    "}\n"
)
def _ser_bus(stmt):
    body = ("[ControlBus subscribeAsync:@(ControlBusPacket)m with:<t> do:{\n"
            "            " + stmt + "\n"
            "        }];")
    return SER_BUS.replace("{BODY}", body)

t("C.3 — a VOID send to a serialized object from a cross-lane body compiles (queued, C.2 trampoline)",
  _ser_bus("[t bump];"),
  [("compiled", compiled_ok),
   ("the send routes through the trampoline", has(r't->bump\(\)|bump\(\)'))],
  raw=True)

# every cross-lane call is synchronous: a non-void
# send from a subscribeAsync: body goes through the class's trampoline (queued to the home lane,
# waited for — a parked reactor lane serves the calls that reach it, so A→B→A cannot deadlock),
# and a property read is rt::yeet_run_on at the site. H5 ("a lane never waits") is withdrawn.
t("C.3 — a NON-VOID send to a serialized object from a cross-lane body compiles: the synchronous call (H5 withdrawn)",
  _ser_bus("Int k = [t count];"),
  [("compiled", compiled_ok),
   ("the send is a plain call at the site — the trampoline does the hop", has(r'::Yeet::Core::Value k = t->count\(\);')),
   ("the class's non-void method carries the waited trampoline", has(r'yeet_run_on_home\(_yeet_home_lane, "count", "Tally", static_cast<const void\*>\(this\), \[_yeet_weak_self\]')),
   ("nothing is rejected", hasnt(r'a lane never waits'))],
  compile=False, raw=True)

t("C.3 — a cross-lane READ of a serialized object's property is the call at the site (runs on the home lane, waited for)",
  _ser_bus("Int k = t.n;"),
  [("compiled", compiled_ok),
   ("the read is wrapped in rt::yeet_run_on naming the property and the type",
    has(r'::Yeet::Core::Value k = ::Yeet::Core::rt::yeet_run_on\(t, "\.n", "[^"]*Tally", \[=\]\(const auto& __yeet_r\) \{ return __yeet_r->n; \}\);'))],
  compile=False, raw=True)

t("C.3 — on the home (main) lane, a non-void send and a property read of a serialized object are fine",
  "class Tally {\n"
  "    Int n = 0;\n"
  "    - (void) bump { self.n = self.n + 1; }\n"
  "    - (Int) count { return self.n; }\n"
  "}\n"
  "class App {\n"
  "    + (void) main {\n"
  "        Tally t = [Tally init];\n"
  "        [t bump];\n"
  "        Int k = [t count];\n"
  "        Int j = t.n;\n"
  "    }\n"
  "}\n",
  [("compiled (no false cross-lane rejection on the home lane)", compiled_ok),
   ("the non-void send emits", has(r't->count\(\)')),
   ("the read emits", has(r't->n\b'))],
  raw=True)

# C.3-loop — a Socket (lane: loop) handler may run on the home lane (at one lane) or a
# worker reactor lane (connection sharding, YEET_LANES>1). Bundle 4: the same shape as every
# other cross-lane body — a read or a non-void send is the synchronous call (inline when the
# handler is on the home lane, a waited hop when it is sharded off it); the runtime
# home-lane ASSERT (yeet_read_on_home / yeet_call_on_home) is gone with it.
SER_LOOP = (
    "import Yeet.Net.Sockets: Socket;\n"
    "class Tally {\n"
    "    Int n = 0;\n"
    "    - (void) bump { self.n = self.n + 1; }\n"
    "    - (Int) count { return self.n; }\n"
    "}\n"
    "class App {\n"
    "    + (void) main {\n"
    "        Tally t = [Tally init];\n"
    "        Socket s = [Socket connect:\"localhost\" port:9099 timeoutMs:0];\n"
    "        {BODY}\n"
    "    }\n"
    "}\n"
)
def _ser_loop(stmt):
    body = ("[s onReadable:@(Bytes)b with:<t> do:{\n"
            "            " + stmt + "\n"
            "        }];")
    return SER_LOOP.replace("{BODY}", body)

t("C.3-loop — a loop-lane READ of a serialized object is the synchronous call at the site (no runtime assert)",
  _ser_loop("Int k = t.n;"),
  [("admitted", compiled_ok),
   ("the read is wrapped in rt::yeet_run_on naming the property and the type", has(r'yeet_run_on\(t, "\.n", "[^"]*Tally", \[=\]\(const auto& __yeet_r\) \{ return __yeet_r->n; \}\)')),
   ("the lane assert is gone", hasnt(r'yeet_(read|call)_on_home\('))],
  compile=False, raw=True)

t("C.3-loop — a loop-lane VOID send to a serialized object is a plain call (the trampoline hops and waits)",
  _ser_loop("[t bump];"),
  [("admitted", compiled_ok),
   ("no wrap at the site", hasnt(r'yeet_(read|call)_on_home\(|yeet_run_on\(t,')),
   ("the send emits", has(r't->bump\(\)'))],
  compile=False, raw=True)

t("C.3-loop — a loop-lane NON-VOID send to a serialized object is a plain call too (same trampoline, no assert)",
  _ser_loop("Int k = [t count];"),
  [("admitted", compiled_ok),
   ("the call is plain at the site", has(r'::Yeet::Core::Value k = t->count\(\);')),
   ("the lane assert is gone", hasnt(r'yeet_call_on_home\('))],
  compile=False, raw=True)

# ── C.4: the capture third row (cross-lane capture must be value or serialized) ──
# The classifier runs on every cross-lane (async) slot. The rule is ENFORCED by
# DEFAULT (Step D has landed): the first test below asserts the rejection with no
# env set. A serialized object or a value may cross; a plain user object, an
# unknown-typed capture, or `self as X` from a non-class is the error.
# YEET_STRICT_LANES=0 is the escape hatch (still exercised below).
STRICT = {"YEET_STRICT_LANES": "1"}
PERMISSIVE = {"YEET_STRICT_LANES": "0"}
_PLAIN_CAP = (
    "import Yeet.Foundation.ControlBus: ControlBus, ControlBusPacket;\n"
    "class Plain { Int n = 0; - (void) bump { self.n = self.n + 1; } }\n"
    "class App {\n"
    "    + (void) main {\n"
    "        Plain p = [Plain init];\n"
    "        [ControlBus subscribeAsync:@(ControlBusPacket)m with:<p> do:{ [p bump]; }];\n"
    "    }\n"
    "}\n"
)
t("C.4 — (D17) a plain-object cross-lane capture COMPILES: every class is homed, the body's send is its trampoline's hop",
  _PLAIN_CAP,
  [("compiled", compiled_ok),
   ("the send is a plain call at the site; the trampoline hops", all_of(has(r'p->bump\(\)'), has(r'yeet_run_on_home\(_yeet_home_lane, "bump", "Plain"')))],
  compile=False, raw=True)

t("C.4 — (D17) a class extending a native with no lane kind is still refused at the capture, naming the base",
  "import Yeet.Foundation.ControlBus: ControlBus, ControlBusPacket;\n"
  "import Yeet.Foundation.Timer: TimerHandler;\n"
  "class Beat : TimerHandler { Int n = 0; - (void) onTick { self.n = self.n + 1; } }\n"
  "class App {\n"
  "    + (void) main {\n"
  "        Beat b = [Beat init];\n"
  "        [ControlBus subscribeAsync:@(ControlBusPacket)m with:<b> do:{ [b onTick]; }];\n"
  "    }\n"
  "}\n",
  [("rejected naming the native base and the lane-kind rule", rejects_with("extends TimerHandler", "no lane kind", "--explain-lanes"))],
  compile=False, raw=True)

t("C.4 — YEET_STRICT_LANES=0 opts out: the same capture compiles (pre-migration escape hatch)",
  _PLAIN_CAP, [("compiled (opted out)", compiled_ok)], env=PERMISSIVE, raw=True)

t("C.4 — under strict, a SERIALIZED object may cross a lane (no error)",
  "import Yeet.Foundation.ControlBus: ControlBus, ControlBusPacket;\n"
  "class Tally { Int n = 0; - (void) bump { self.n = self.n + 1; } }\n"
  "class App {\n"
  "    + (void) main {\n"
  "        Tally t = [Tally init];\n"
  "        [ControlBus subscribeAsync:@(ControlBusPacket)m with:<t> do:{ [t bump]; }];\n"
  "    }\n"
  "}\n",
  [("compiled under strict (a serialized object is the sanctioned cross-lane object)", compiled_ok)],
  env=STRICT, raw=True)

t("C.4 — under strict, a VALUE may cross a lane (no error)",
  "import Yeet.Foundation.ControlBus: ControlBus, ControlBusPacket;\n"
  "class App {\n"
  "    + (void) main {\n"
  "        Int count = 7;\n"
  "        [ControlBus subscribeAsync:@(ControlBusPacket)m with:<count> do:{\n"
  "            Int local = count + 1;\n"
  "        }];\n"
  "    }\n"
  "}\n",
  [("compiled under strict (a value copy shares nothing)", compiled_ok)],
  env=STRICT, raw=True)

t("C.4 — (D17) under strict, `self as X` from a plain class compiles: the enclosing class is homed",
  "import Yeet.Foundation.ControlBus: ControlBus, ControlBusPacket;\n"
  "class Worker {\n"
  "    Int tallied = 0;\n"
  "    - (void) go {\n"
  "        [ControlBus subscribeAsync:@(ControlBusPacket)m with:<self as me> do:{\n"
  "            [me noop];\n"
  "        }];\n"
  "    }\n"
  "    - (void) noop { self.tallied = self.tallied + 1; }\n"
  "}\n",
  [("compiled", compiled_ok),
   ("the body's send is a plain call; Worker's trampoline hops", has(r'me->noop\(\)'))],
  compile=False, env=STRICT, raw=True)

# ── C.5: UI widgets are serialized — cross-lane access rejected by construction ──
# With the UI widgets marked serialized in their manifest, the C.3 rule applies to
# them automatically: inside a background (subscribeAsync) body, a widget GETTER
# (non-void) or property read is the synchronous call to the UI thread (rt::yeet_run_on at
# the site — queued to main, waited for), and a void setter is the same call
# (the widget's _ui_post, now waited). On the main lane, both are inline. This is the
# by-construction UI-thread safety (retiring B.6's audit guard).
_UIW = (
    "import Yeet.Graphics.UI: Window, Label;\n"
    "import Yeet.Foundation.ControlBus: ControlBus, ControlBusPacket;\n"
    "class App {\n"
    "    + (void) main {\n"
    "        Window win = [Window initWithTitle:\"T\" width:10 height:10];\n"
    "        Label lbl = [Label initWithText:\"x\"];\n"
    "        {BODY}\n"
    "        [win run];\n"
    "    }\n"
    "}\n"
)
t("C.5 — a cross-lane widget GETTER is the synchronous call to the UI thread (bundle 4; was an H5 rejection)",
  _UIW.replace("{BODY}",
    "[ControlBus subscribeAsync:@(ControlBusPacket)m with:<lbl> do:{ String t = [lbl getText]; }];"),
  [("compiled", compiled_ok),
   ("the getter is wrapped in rt::yeet_run_on at the site", has(r'yeet_run_on\(lbl, "getText", "Label", \[=\]\(const auto& __yeet_r\) \{ return __yeet_r->getText\(\); \}\)'))],
  compile=False, raw=True)

t("C.5 — a cross-lane widget VOID setter compiles (queued to the UI thread)",
  _UIW.replace("{BODY}",
    "[ControlBus subscribeAsync:@(ControlBusPacket)m with:<lbl> do:{ [lbl setText:\"hi\"]; }];"),
  [("emitted (allowed)", compiled_ok),
   ("the setter call is emitted", has(r'setText'))],
  compile=False, raw=True)

t("C.5 — on the main lane a widget getter is fine (no false positive)",
  _UIW.replace("{BODY}", "String t = [lbl getText];"),
  [("emitted (allowed on the home lane)", compiled_ok)],
  compile=False, raw=True)

# ── C.6: MutableString is serialized — cross-lane append queues, reads rejected ──
# MutableString is marked serialized in core.manifest.json, so the C.3 rule applies
# to it as a REGISTRY type (via bandolier.is_serialized): inside a background
# (subscribeAsync) body, a VOID mutator (append/setTo/clear) is allowed — it queues
# to the home lane via rt::Serialized::marshal — while a non-void send (toString) or
# a property read (length/isEmpty) is a stale/racy cross-lane read and a compile
# error naming the pub/sub fix. On the home (main) lane all are fine. This is the
# "append on the worker; read on the main lane after the pump" idiom (design §7).
_MS_BUS = (
    "import Yeet.Foundation.ControlBus: ControlBus, ControlBusPacket;\n"
    "class App {\n"
    "    + (void) main {\n"
    "        MutableString acc = [MutableString init];\n"
    "        {BODY}\n"
    "    }\n"
    "}\n"
)
def _ms_bus(stmt):
    body = ("[ControlBus subscribeAsync:@(ControlBusPacket)m with:<acc> do:{\n"
            "            " + stmt + "\n"
            "        }];")
    return _MS_BUS.replace("{BODY}", body)

t("C.6 — a cross-lane VOID append to a serialized MutableString compiles (queued via marshal)",
  _ms_bus("[acc append:\"x\"];"),
  [("emitted (allowed)", compiled_ok),
   ("the append call is emitted", has(r'->append\('))],
  compile=False, raw=True)

t("C.6 — a cross-lane non-void send (toString) to a serialized MutableString is the synchronous call at the site (bundle 4)",
  _ms_bus("String s = [acc toString];"),
  [("compiled", compiled_ok),
   ("wrapped in rt::yeet_run_on", has(r'yeet_run_on\(acc, "toString", "MutableString", \[=\]\(const auto& __yeet_r\) \{ return __yeet_r->toString\(\); \}\)'))],
  compile=False, raw=True)

t("C.6 — a cross-lane query (length) of a serialized MutableString is the synchronous call at the site (bundle 4)",
  _ms_bus("Int n = [acc length];"),
  [("compiled", compiled_ok),
   ("wrapped in rt::yeet_run_on", has(r'yeet_run_on\(acc, "length", "MutableString", \[=\]\(const auto& __yeet_r\) \{ return __yeet_r->get_length\(\); \}\)'))],
  compile=False, raw=True)

t("C.6 — on the main lane, append + toString + length of a MutableString are fine (no false positive)",
  "class App {\n"
  "    + (void) main {\n"
  "        MutableString acc = [MutableString init];\n"
  "        [acc append:\"x\"];\n"
  "        String s = [acc toString];\n"
  "        Int n = [acc length];\n"
  "    }\n"
  "}\n",
  [("compiled (no false cross-lane rejection on the home lane)", compiled_ok),
   ("append emits", has(r'->append\(')),
   ("toString emits", has(r'->toString\(')),
   ("length read emits", has(r'get_length\(\)'))],
  compile=False, raw=True)

# ── repeat-counter type: a message send on the `repeat … as i` counter ─────────
# The counter is an Int. A send on it (e.g. [i toString]) must route through the
# Int sugar; before the fix its type wasn't recorded in _var_types, so dispatch
# fell back to the pointer `->` default and failed at g++ ("base operand of '->'
# is not a pointer"). Regression pin for both the block and the inline (closure)
# repeat lowering.
t("a message send on a repeat counter routes through Int, not pointer ->",
  "class App {\n"
  "    + (void) main {\n"
  "        repeat 3 as i {\n"
  "            String s = [i toString];\n"
  "            [[Console stdout] writeLine:s];\n"
  "        }\n"
  "    }\n"
  "}\n",
  [("the Int sugar is emitted for the counter", has(r'yeet_int_toString\(i\)')),
   ("no pointer dispatch on the counter",       hasnt(r'\bi->toString'))],
  compile=False, raw=True)

# ── §3g: a closure argument begins with `@` ─────────────
# The grammar is `@(Type)name [with:<…>] do:{}` or `@with:<…> do:{}`; the `do:` belongs to the
# closure (which is why one send carries one closure). A bare `{ … }` after any other keyword
# used to parse as a closure with neither `@` nor `do:` — the one hole in the rule. The six probe
# cases of the ruling, pinned.

_G_IMPORTS = "import Yeet.Foundation.ControlBus: Broker;\nimport Yeet.Foundation.Coordinator: Coordinator;\n"
def _g(stmt):
    return _G_IMPORTS + "class App { + (void) main { Int x = 1; Coordinator c = [Coordinator on:[Broker init]]; " + stmt + " } }\n"

t("§3g — a bare block after a keyword is a parse error naming both legal spellings",
  _g("[c executeThen:{ }];"),
  [("rejected", rejects_with("a bare '{' after 'executeThen:'", "@(Type)name do:{", "@with:<captures> do:{"))],
  compile=False, raw=True)
t("§3g — the Do-value idiom too: [self didThrow:{ ... }] is the same bare block",
  "class T { - (Bool) didThrow:(Do)b { [b invoke]; return false; } - (void) go { Bool t = [self didThrow:{ Int y = 2; }]; } }\n",
  [("rejected", rejects_with("a bare '{' after 'didThrow:'"))],
  compile=False, raw=True)
t("§3g — `@do:{}` is a parse error (as before)",
  _g("[c executeThen:@do:{ }];"),
  [("rejected", rejects_with("'@' here must begin"))],
  compile=False, raw=True)
t("§3g — a bare `do:{}` with nothing before it is a parse error (as before)",
  _g("[c executeThen:do:{ }];"),
  [("rejected", rejects_with("Unexpected token"))],
  compile=False, raw=True)
t("§3g — `@(Type)name do:{}`, `@(Type)name with:<...> do:{}` and `@with:<...> do:{}` are the three legal spellings",
  _g("[c executeThen:@(InvocationResultSet)r do:{ }]; Coordinator d = [Coordinator on:[Broker init]]; [d executeThen:@(InvocationResultSet)r2 with:<x> do:{ Int z = x; }]; Coordinator e = [Coordinator on:[Broker init]]; [e register:\"u\" usingInvocation:@with:<x> do:{ return [x toString]; }]; [e execute];"),
  [("compiled", compiled_ok)],
  compile=False, raw=True)

# ── : the Coordinator ────────────
# The unit is Core's Invocation. Codegen's three contributions: (1) a callback_class slot
# whose method takes NO parameter and RETURNS a value (the inline unit's `run`), handing
# the OBJECT to the send; (2) the Invocation-subclass rule (§4.8): `run` compiled as a
# cross-lane body, fields classified like cross-lane captures, the reserved names;
# (3) the generated main's lane gates fire on a direct Coordinator import (fact 3).

_COORD_IMPORTS = ("import Yeet.Foundation.ControlBus: Broker;\n"
                  "import Yeet.Foundation.Coordinator: Coordinator;\n")

t("C-1 — an inline Invocation lowers to an Invocation subclass whose `run` IS the body, handed as the object",
  _COORD_IMPORTS +
  "class App {\n"
  "    + (void) main {\n"
  "        Broker b = [Broker init];\n"
  "        Coordinator c = [Coordinator on:b];\n"
  "        String sector = \"east\";\n"
  "        [c register:\"east\" usingInvocation:@with:<sector> do:{ return \"looked \" ++ sector ++ \" as \" ++ [self label]; }];\n"
  "        [c execute];\n"
  "    }\n"
  "}\n",
  [("compiled", compiled_ok),
   ("a local Invocation subclass", has(r'struct __YeetCb_\d+ final : public ::Yeet::Core::Invocation')),
   ("the body is a returning, parameterless run() override", has(r'::std::string run\(\) override \{')),
   ("the capture is a field, moved in", has(r'__YeetCb_\d+_t_sector sector;')),
   ("self in the body is the Invocation itself (label routed on it)",
    has(r'static_pointer_cast<::Yeet::Core::Invocation>\(this->shared_from_this\(\)\)->label\(\)')),
   ("the send receives the OBJECT, labelled by the string", has(r'c->registerInline\(::std::string\("east"\), ::std::make_shared<__YeetCb_\d+>\(sector\)\)')),
   ("no forwarding callable", hasnt(r'yeet_owned_call'))],
  compile=False, raw=True)

t("C-1 — the continuation receives the complete InvocationResultSet; its self is the Coordinator",
  _COORD_IMPORTS +
  "class Camp {\n"
  "    String plan = \"\";\n"
  "    - (void) adopt:(String)p { self.plan = p; }\n"
  "    - (void) recon:(Broker)b {\n"
  "        Coordinator c = [Coordinator on:b];\n"
  "        [c executeThen:@(InvocationResultSet)results with:<self as me> do:{\n"
  "            if ([results cancelled]) { return; }\n"
  "            [me adopt:[results valueNamed:\"north\"]];\n"
  "            Int n = [self count];\n"
  "        }];\n"
  "    }\n"
  "}\n",
  [("compiled", compiled_ok),
   ("a CoordinatorContinuation subclass", has(r'struct __YeetCb_\d+ final : public ::Yeet::Foundation::Coordinator::CoordinatorContinuation')),
   ("run takes the set by value", has(r'void run\(::Yeet::Core::InvocationResultSet results\) override')),
   ("the set's properties read as a value", has(r'results\.get_cancelled\(\)')),
   ("self is the Coordinator handle", has(r'this->coordinator\(\)->count\(\)')),
   ("the enclosing object is the named capture", has(r'me->adopt\(')),
   ("executeThen receives the object", has(r'c->executeThen\(::std::make_shared<__YeetCb_\d+>'))],
  compile=False, raw=True)

t("C-2 — executeWithTimeout:then: is the same continuation with a deadline; the set reads timedOut",
  _COORD_IMPORTS +
  "class Camp {\n"
  "    Int late = 0;\n"
  "    - (void) recon:(Broker)b {\n"
  "        Coordinator c = [Coordinator on:b];\n"
  "        [c register:\"east\" usingInvocation:@with:<> do:{ return \"x\"; }];\n"
  "        [c executeWithTimeout:250 then:@(InvocationResultSet)results with:<self as me> do:{\n"
  "            if ([results timedOut]) { [me noteLate]; }\n"
  "        }];\n"
  "    }\n"
  "    - (void) noteLate { self.late = self.late + 1; }\n"
  "}\n",
  [("compiled", compiled_ok),
   ("routed with the Int first", has(r'c->executeWithTimeoutThen\(\(int64_t\)250, ::std::make_shared<__YeetCb_\d+>')),
   ("the continuation object", has(r'final : public ::Yeet::Foundation::Coordinator::CoordinatorContinuation')),
   ("timedOut is a property read on the value", has(r'results\.get_timedOut\(\)'))],
  compile=False, raw=True)

t("C-1 — an inline Invocation refuses a bound parameter (the slot takes none)",
  _COORD_IMPORTS +
  "class App {\n"
  "    + (void) main {\n"
  "        Coordinator c = [Coordinator on:[Broker init]];\n"
  "        [c register:\"east\" usingInvocation:@(Int)x do:{ return \"x\"; }];\n"
  "    }\n"
  "}\n",
  [("rejected naming the @with: form", rejects_with("takes no parameter", "@with:<captures> do:"))],
  compile=False, raw=True)

t("C-1 — (D17) an inline Invocation's captures obey the cross-lane rule: a plain object is homed and crosses; a class on a kind-less native base is refused",
  _COORD_IMPORTS +
  "import Yeet.Foundation.Timer: TimerHandler;\n"
  "class Plain { Int n = 0; }\n"
  "class Beat : TimerHandler { Int n = 0; - (void) onTick { self.n = self.n + 1; } }\n"
  "class App {\n"
  "    + (void) main {\n"
  "        Plain p = [Plain init]; Beat b = [Beat init];\n"
  "        Coordinator c = [Coordinator on:[Broker init]];\n"
  "        [c register:\"east\" usingInvocation:@with:<p> do:{ return \"x\"; }];\n"
  "        [c register:\"west\" usingInvocation:@with:<b> do:{ return \"y\"; }];\n"
  "    }\n"
  "}\n",
  [("rejected for `b` only, naming its native base", rejects_with("'b' (a 'Beat')", "extends TimerHandler", "no lane kind"))],
  compile=False, raw=True)

# an Invocation's run is a cross-lane body (a Coordinator unit runs on the
# pool): a non-void send to a serialized object there is the synchronous call — through the
# class's generated trampoline (rt::yeet_run_on_home), a plain call at the site; a property
# read is rt::yeet_run_on at the site.
t("C-1 — an Invocation subclass's run is compiled as a cross-lane body (a serialized read inside it is the synchronous call)",
  _COORD_IMPORTS +
  "class World { Int alive = 3; - (Int) aliveCount { return self.alive; } }\n"
  "class Brain : Invocation {\n"
  "    World world = [World init];\n"
  "    - (String) run { Int n = [self.world aliveCount]; Int m = self.world.alive; return \"x\"; }\n"
  "}\n"
  # Brain has no initialiser, so `world` has a default (until that date
  # it was enough that the program assigned it somewhere — #11a).
  "class App { + (void) main { Brain b = [Brain init]; b.world = [World init]; String r = [b run]; } }\n",
  [("compiled", compiled_ok),
   ("the non-void method carries the waited trampoline", has(r'yeet_run_on_home\(_yeet_home_lane, "aliveCount", "World"')),
   ("the property read is the call at the site", has(r'yeet_run_on\(this->world, "\.alive", "[^"]*World"'))],
  compile=False, raw=True)

t("C-1 — an Invocation subclass's run on the home lane shape: a value snapshot in a field is fine",
  "class Brain : Invocation {\n"
  "    Array#Int snapshot;\n"
  "    String name = \"\";\n"
  "    - initWithName:(String)n { self.name = n; [self setLabel:n]; }\n"
  "    - (String) run { if ([self isCancelled]) { return \"\"; } return self.name ++ \":\" ++ [[self.snapshot count] toString]; }\n"
  "}\n"
  "class App { + (void) main { Brain b = [Brain initWithName:\"b\"]; Invocation i = b; String r = [i run]; } }\n",
  [("compiled", compiled_ok),
   ("the subclass derives Invocation", has(r'class Brain : public ::Yeet::Core::Invocation')),
   ("run is emitted, keeping Invocation's std::string return (an override of a native virtual)", has(r'::std::string Brain::run\(\)')),
   ("the base selectors route on self", has(r'this->isCancelled\(\)'))],
  compile=False, raw=True)

t("C-1 — (D17) an Invocation subclass may hold a plain object (homed; its run's calls to it are marshalled) but not one on a kind-less native base",
  "import Yeet.Foundation.Timer: TimerHandler;\n"
  "class Plain { Int n = 0; }\n"
  "class Beat : TimerHandler { Int n = 0; - (void) onTick { self.n = self.n + 1; } }\n"
  "class Brain : Invocation {\n"
  "    Plain p = [Plain init];\n"
  "    Beat b = [Beat init];\n"
  "    - (String) run { return \"x\"; }\n"
  "}\n",
  [("rejected naming the native-based field and the remedy", rejects_with("property 'b' is a 'Beat'", "no lane kind"))],
  compile=False, raw=True)

# an empty `do:{ }` used to be mis-assembled by both parsers (the empty body has the
# @with:<…> stub's shape), leaving the send routed as `offload_do`, which exists nowhere. It now
# compiles through g++ as a closure that runs nothing — and warns (test_warnings.py pins the warning).
t("C-1 — an Invocation subclass may hold a serialized object or a registry object",
  "import Yeet.Foundation.ControlBus: Broker, BrokerCounter;\n"
  "class Log { Int n = 0; - (void) bump { self.n = self.n + 1; } }\n"
  "class Brain : Invocation {\n"
  "    Log log = [Log init];\n"
  "    BrokerCounter? cell;\n"
  "    Broker? net;\n"
  "    - (String) run { [self.log bump]; [?self.cell add:1]; return \"x\"; }\n"
  "}\n"
  # Brain has no initialiser, so `log` has a default and the two
  # registry objects, which only the program can supply, are optional.
  "class App { + (void) main { Brain b = [Brain init]; b.log = [Log init]; String r = [b run]; } }\n",
  [("compiled (a void send to a serialized object and a cell op are fine from a pool thread)", compiled_ok)],
  compile=False, raw=True)

t("C-1 — the reserved names: a property named label hides Invocation's own",
  "class Brain : Invocation {\n"
  "    String label = \"\";\n"
  "    - (String) run { return self.label; }\n"
  "}\n",
  [("rejected", rejects_with("may not be named 'label'", "Invocation's own"))],
  compile=False, raw=True)

t("C-1 — the reserved names: a method named cancel is Invocation's own",
  "class Brain : Invocation {\n"
  "    - (void) cancel { }\n"
  "    - (String) run { return \"x\"; }\n"
  "}\n",
  [("rejected", rejects_with("may not be named 'cancel'"))],
  compile=False, raw=True)

t("C-1 — the override must be `- (String) run`",
  "class Brain : Invocation {\n"
  "    - (Int) run { return 1; }\n"
  "}\n",
  [("rejected naming the shape", rejects_with("- (String) run"))],
  compile=False, raw=True)

t("C-1 — a program importing only the Coordinator gets the lane gates (bind, exit drain, shutdown)",
  "import Yeet.Foundation.Coordinator: Coordinator;\n"
  "class App { + (void) main { Int x = 1; } }\n",
  [("compiled", compiled_ok),
   ("the main lane is bound at startup", has(r'main\(\)\.bind_current_thread\(\)')),
   ("the bus is shut down at exit (joins the pool)", has(r'ControlBus::ControlBus::shutdown\(\)')),
   ("the main lane is drained before shutdown", has(r'main\(\)\.drain\(\);')),
   ("the loop is drained (EventLoop reached through the Coordinator's manifest)", has(r'runUntilEmpty\(\)')),
   ("the loop-driven main-lane wake is installed", has(r'main\(\)\.set_wake\('))],
  compile=False, raw=True)

t("C-1 — a compute-only program is byte-identical: none of the lane gates",
  "class App { + (void) main { Int x = 1; } }\n",
  [("compiled", compiled_ok),
   ("no bind", hasnt(r'bind_current_thread')),
   ("no shutdown", hasnt(r'ControlBus::shutdown'))],
  compile=False, raw=True)

# ── Found by the Lighthouse demo: `self` handed out as a shared owner ──
# Four places hand `self` to someone else: `return self`, `obj.prop = self`, `with:<self as me>`
# and — new — `[k take:self]`, a message argument. All lower to a shared owner of this object
# (class values are shared_ptrs; `this` is raw), and the hierarchy's ROOT derives
# enable_shared_from_this. Two gaps the demo hit: an argument `self` stayed `this`
# ("cannot convert 'Thing*'" in g++), and a class on top of a MODULE interface base (Timer's
# TimerHandler, a bare export) never got esft at all ("'shared_from_this' was not declared").

t("self-arg — `[k take:self]` hands a shared owner, and the class derives enable_shared_from_this",
  "class Keeper { Array#Thing things; - init { self.things = [Array initWithType:Thing]; } - (void) take:(Thing)t { [self.things append:t]; } }\n"
  "class Thing { - init { } - (void) joinInto:(Keeper)k { [k take:self]; } }\n"
  "class App { + (void) main { Keeper k = [Keeper init]; Thing t = [Thing init]; [t joinInto:k]; } }\n",
  [("compiled", compiled_ok),
   ("the argument is a shared owner", has(r'k->take\(::std::static_pointer_cast<[:\w]*Thing>\(this->shared_from_this\(\)\)\)')),
   ("Thing derives esft", has(r'class Thing : public ::std::enable_shared_from_this<[:\w]*Thing>'))],
  compile=False, raw=True)

t("self-arg — a module static taking an object slot gets it too (`[BackgroundTimer cancel:self]` in the handler)",
  "import Yeet.Foundation.Timer: BackgroundTimer, TimerHandler;\n"
  "class Beat : TimerHandler { Int n = 0; - init { } - (void) onTick { self.n = self.n + 1; if (self.n > 2) { [BackgroundTimer cancel:self]; } } }\n"
  "class App { + (void) main { Beat b = [Beat init]; [BackgroundTimer register:b withInterval:10]; [BackgroundTimer start:b]; } }\n",
  [("compiled", compiled_ok),
   ("the argument is a shared owner", has(r'BackgroundTimer::cancel\(::std::static_pointer_cast<[:\w]*Beat>\(this->shared_from_this\(\)\)\)')),
   ("a class on a module interface base is its own esft root", has(r'class Beat : public ::std::enable_shared_from_this<[:\w]*Beat>, public [:\w]*TimerHandler'))],
  compile=False, raw=True)

t("self-arg — `with:<self as me>` on a TimerHandler subclass compiles (the esft gap the demo hit)",
  "import Yeet.Foundation.Timer: BackgroundTimer, TimerHandler;\n"
  "class Beat : TimerHandler { Array#String names; Int hits = 0; - init { self.names = @[\"a\"]; } - (void) onTick { [self.names forEach:@(String)n with:<self as me> do:{ me.hits = me.hits + 1; }]; } }\n"
  "class App { + (void) main { Beat b = [Beat init]; [BackgroundTimer register:b withInterval:10]; } }\n",
  [("compiled", compiled_ok),
   ("Beat derives esft", has(r'class Beat : public ::std::enable_shared_from_this<[:\w]*Beat>, public [:\w]*TimerHandler'))],
  compile=False, raw=True)

t("self-arg — an Invocation subclass does NOT add a second esft base (Core's Invocation has one)",
  "class Keeper { Array#Unit units; - init { self.units = [Array initWithType:Unit]; } - (void) take:(Unit)u { [self.units append:u]; } }\n"
  "class Unit : Invocation { Keeper k; - initWithKeeper:(Keeper)kk { self.k = kk; } - (void) enlist { [self.k take:self]; } - (String) run { return \"x\"; } }\n"
  "class App { + (void) main { Keeper k = [Keeper init]; Unit u = [Unit initWithKeeper:k]; [u enlist]; } }\n",
  [("compiled", compiled_ok),
   ("one esft base only, the runtime's", hasnt(r'enable_shared_from_this<[:\w]*Unit>')),
   ("the argument is a shared owner", has(r'->take\(::std::static_pointer_cast<[:\w]*Unit>\(this->shared_from_this\(\)\)\)'))],
  compile=False, raw=True)

t("self-arg — `Mint me = self;` (a local) is the fifth hand-out: a shared owner (YeetCoin, 2026-10-26)",
  "class Keeper { Array#Thing things; - init { self.things = [Array initWithType:Thing]; } - (void) take:(Thing)t { [self.things append:t]; } }\n"
  "class Thing { - init { } - (void) joinInto:(Keeper)k { Thing me = self; [k take:me]; } }\n"
  "class App { + (void) main { Keeper k = [Keeper init]; Thing t = [Thing init]; [t joinInto:k]; } }\n",
  [("compiled", compiled_ok),
   ("the local is a shared owner", has(r'me = ::std::static_pointer_cast<[:\w]*Thing>\(this->shared_from_this\(\)\)')),
   ("Thing derives esft", has(r'class Thing : public ::std::enable_shared_from_this<[:\w]*Thing>'))],
  compile=False, raw=True)

t("self-arg — in a constructor `self` stays `this` (no owner exists yet)",
  "class Keeper { Array#Thing things; - init { self.things = [Array initWithType:Thing]; } - (void) take:(Thing)t { [self.things append:t]; } }\n"
  "class Thing { - initWithKeeper:(Keeper)k { [k take:self]; } }\n"
  "class App { + (void) main { Keeper k = [Keeper init]; Thing t = [Thing initWithKeeper:k]; } }\n",
  [("not a shared owner in init", hasnt(r'take\(::std::static_pointer_cast'))],
  compile=False, raw=True)

# ── Found by the Relay demo ──────────────────────────────────────
t("Relay — a program with a class and NO bus import still gets the main-lane bind, wake and exit drain",
  "import Yeet.Foundation.Timer: BackgroundTimer, TimerHandler;\n"
  "class Hub { Int n = 0; - init { } - (void) bump { self.n = self.n + 1; } }\n"
  "class Beat : TimerHandler { Hub hub; - initWithHub:(Hub)h { self.hub = h; } - (void) onTick { [self.hub bump]; } }\n"
  "class App { + (void) main { Hub h = [Hub init]; Beat b = [Beat initWithHub:h]; [BackgroundTimer register:b withInterval:10]; [BackgroundTimer start:b]; } }\n",
  [("compiled", compiled_ok),
   ("the main lane is bound", has(r'main\(\)\.bind_current_thread\(\)')),
   ("the loop-driven wake is installed", has(r'main\(\)\.set_wake\(')),
   ("the main lane is drained at exit", has(r'main\(\)\.drain\(\);')),
   ("but no bus shutdown (no bus)", hasnt(r'ControlBus::shutdown')),
   ("the trampoline's fast path includes an unbound home lane (marshal's rule) and an unhomed object (bundle 4)",
    has(r'if \(_yeet_home_lane == nullptr \|\| !_yeet_home_lane->has_thread\(\) \|\| _yeet_home_lane->is_current\(\)\)'))],
  compile=False, raw=True)

t("Relay — `Socket? s = [m get:k]` on a Map of an OBJECT type collapses the optional to the pointer",
  "import Yeet.Net.Sockets: Socket;\n"
  "class Room { Map#Socket conns; - init { self.conns = [Map initWithKeys:String withValues:Socket]; }\n"
  "  - (Bool) has:(String)k { Socket? s = [self.conns get:k]; if (s == null) { return false; } Socket? r = [self.conns remove:k]; return r != null; } }\n"
  "class App { + (void) main { Room r = [Room init]; Bool b = [r has:\"x\"]; } }\n",
  [("compiled", compiled_ok),
   ("get: collapses", has(r'conns\.get\(k\)\.value_or\(nullptr\)')),
   ("remove: collapses", has(r'conns\.remove\(k\)\.value_or\(nullptr\)'))],
  compile=False, raw=True)

t("Relay — a Map of a VALUE type keeps its optional (unchanged)",
  "class Tally { Map#Int counts; - init { self.counts = [Map initWithKeys:String withValues:Int]; }\n"
  "  - (Int) of:(String)k { Int? n = [self.counts get:k]; return n ?? 0; } }\n"
  "class App { + (void) main { Tally t = [Tally init]; Int n = [t of:\"x\"]; } }\n",
  [("compiled", compiled_ok),
   ("no collapse on a value", hasnt(r'value_or\(nullptr\)'))],
  compile=False, raw=True)

# ── Owner rulings of ───────────────────────────────────────────────
t("weak capture — `with:<weak self as x>` in a lambda-lowered handler: a weak_ptr capture, locked at the top, x nullable in the body",
  "import Yeet.Net.Sockets: Socket;\n"
  "class Service { Socket listener; Int hits = 0; - init { }\n"
  "  - (String) reply { return \"pong\"; }\n"
  "  - (void) start { self.listener = [Socket listenOnPort:47990];\n"
  "    [self.listener onConnection:@(Socket)conn with:<weak self as svc> do:{ String r = [?svc reply] ?? \"\"; [conn writeString:r]; }]; } }\n"
  "class App { + (void) main { Service s = [Service init]; [s start]; } }\n",
  [("compiled", compiled_ok),
   ("a weak_ptr init-capture of the enclosing object", has(r'__weak_svc = ::std::weak_ptr<[:\w]*Service>\(::std::static_pointer_cast<[:\w]*Service>\(shared_from_this\(\)\)\)')),
   ("locked at the top of the body", has(r'auto svc = ::Yeet::Core::yeet_weak_lock\(__weak_svc\);')),
   ("no strong capture of the object", hasnt(r'svc = ::std::static_pointer_cast<[:\w]*Service>\(shared_from_this\(\)\)\]'))],
  compile=False, raw=True)

t("weak capture — the body must treat x as nullable (a plain send to it is the null-safety error)",
  "import Yeet.Net.Sockets: Socket;\n"
  "class Service { Socket listener; - init { }\n"
  "  - (String) reply { return \"pong\"; }\n"
  "  - (void) start { self.listener = [Socket listenOnPort:47991];\n"
  "    [self.listener onConnection:@(Socket)conn with:<weak self as svc> do:{ String r = [svc reply]; [conn writeString:r]; }]; } }\n"
  "class App { + (void) main { Service s = [Service init]; [s start]; } }\n",
  [("rejected as a send to a nullable", rejects_with("null"))],
  compile=False, raw=True)

# ── weak capture of a LOCAL: the qualifier applies to any capture, not just self ──
# ── copy of a COLLECTION of primitives: a ::std::vector copies by value, ──
# elements included, so a collection of primitives is a by-value snapshot; a collection of
# non-primitives is refused (a shared user object would ride inside the "copy").
# ── Enum registry: a module's enum is a value spelt Name.Case ─────
t("enum registry — Name.Case lowers to the C++ enumerator for every registered enum (LogLevel, BrokerOverflow, UIEventType)",
  "import Yeet.Foundation.Logging: Logger, LogLevel;\n"
  "import Yeet.Foundation.ControlBus: Broker, BrokerOverflow;\n"
  "import Yeet.Graphics.UI: Button, UIEvent, UIEventType;\n"
  "class App { + (void) main { Logger log = [Logger new]; [log setLevel:LogLevel.Warn];\n"
  "  Broker b = [Broker new]; [b setOverflow:BrokerOverflow.DropOldest];\n"
  "  Button btn = [Button initWithLabel:\"go\"]; [btn onClick:@(UIEvent)ev do:{ Bool h = (ev.type == UIEventType.HoverStart); }]; } }\n",
  [("compiled", compiled_ok),
   ("LogLevel.Warn", has(r'::Yeet::Foundation::Logging::LogLevel::Warn')),
   ("BrokerOverflow.DropOldest", has(r'::Yeet::Foundation::ControlBus::BrokerOverflow::DropOldest')),
   ("UIEventType.HoverStart", has(r'::Yeet::Graphics::UI::UIEventType::HoverStart'))],
  compile=False, raw=True)

t("enum registry — an enum is a value as a parameter, a local and a property; `log.level` infers to LogLevel",
  "import Yeet.Foundation.Logging: Logger, LogLevel;\n"
  "class Gate { LogLevel floor = LogLevel.Info;\n"
  "  - (Bool) passes:(LogLevel)l { LogLevel f = self.floor; return (l == f) || (LogLevel.Debug < LogLevel.Fatal); } }\n"
  "class App { + (void) main { Logger log = [Logger new]; Gate g = [Gate init]; Bool ok = [g passes:[log level]]; } }\n",
  [("compiled", compiled_ok),
   ("a value parameter", has(r'passes\(::Yeet::Foundation::Logging::LogLevel l\)')),
   ("a value local", has(r'::Yeet::Foundation::Logging::LogLevel f = ')),
   ("never a shared_ptr", hasnt(r'shared_ptr<::Yeet::Foundation::Logging::LogLevel>'))],
  compile=False, raw=True)

t("enum registry — the retired bracket form `[LogLevel info]` is an error that names the dot spelling",
  "import Yeet.Foundation.Logging: Logger, LogLevel;\n"
  "class App { + (void) main { Logger log = [Logger new]; [log setLevel:[LogLevel info]]; } }\n",
  [("rejected with the hint", rejects_with("'LogLevel' is an enum", "LogLevel.Info"))],
  compile=False, raw=True)

t("enum registry — an unknown case is an error that lists the cases",
  "import Yeet.Foundation.Logging: Logger, LogLevel;\n"
  "class App { + (void) main { Logger log = [Logger new]; [log setLevel:LogLevel.Verbose]; } }\n",
  [("rejected, cases listed", rejects_with("'LogLevel' has no case 'Verbose'", "LogLevel.Debug", "LogLevel.Fatal"))],
  compile=False, raw=True)

t("enum registry — a program enum of the same name shadows the module's (L1)",
  "import Yeet.Foundation.Logging: Logger;\n"
  "enum LogLevel {\n    Loud\n    Quiet\n}\n"
  "class App { + (void) main { LogLevel l = LogLevel.Loud; } }\n",
  [("compiled", compiled_ok),
   ("the program's enum", has(r'LogLevel::Loud')),
   ("not the module's", hasnt(r'::Yeet::Foundation::Logging::LogLevel::Loud'))],
  compile=False, raw=True)

# ── Life ─────────────────────────────────────────────────────
t("Life — a ternary's string-literal branches are ::std::string (a bare char literal picked StringBuilder's append(bool))",
  "class App { + (void) main { StringBuilder sb = [StringBuilder init]; Int n = 1;\n"
  "  [sb append:((n == 1) ? \"#\" : \".\")]; String s = (n > 0) ? \"yes\" : [sb toString]; } }\n",
  [("compiled", compiled_ok),
   ("both literal branches wrapped", has(r'\? ::std::string\("#"\) : ::std::string\("\."\)')),
   ("a literal against a String expression: both arms as Value (Onevalue phase 3)",
    has(r'\? ::Yeet::Core::yeet_as_value\("yes"\) : ::Yeet::Core::yeet_as_value\(sb\.toString\(\)\)'))],
  compile=False, raw=True)

# ── Onevalue phase 6: the module boundary is generated from the manifest ──
# A route whose manifest declares `param_types` gets each argument through the helper
# its declared type names — the seam is visible in the call; a literal stays bare; a
# route without declared types keeps the implicit conversion (B1 counts those).
t("Onevalue phase 6 — a declared route's arguments cross through the named seam",
  "class App { + (void) main {\n"
  "    String s = \"abcdef\"; Int n = 3; String t = \"cd\"; Float f = 1.5;\n"
  "    String u = [s substringFrom:n to:6];\n"
  "    String v = [s substringFrom:1 to:2];\n"
  "    Bool c = [s contains:t];\n"
  "    Bool d = [s startsWith:\"ab\"];\n"
  "    Int i = [s indexOf:t];\n"
  "    Int r = [f rounded];\n"
  "} }\n",
  [("compiled", compiled_ok),
   ("an Int argument through yeet_arg_int", has(r'yeet_string_substringFrom_to\(s, ::Yeet::Core::yeet_arg_int\(n\), \(int64_t\)6\)')),
   ("a literal stays bare", has(r'yeet_string_substringFrom_to\(s, \(int64_t\)1, \(int64_t\)2\)')),
   ("a String argument is the view", has(r'yeet_string_contains\(s, ::Yeet::Core::yeet_arg_string\(t\)\)')),
   ("a String literal stays bare", has(r'yeet_string_startsWith\(s, "ab"\)')),
   ("the receiver is never wrapped", hasnt(r'yeet_arg_string\(s\)'))],
  compile=True, raw=True)

# ── Onevalue phase 5: an Int / Float / Bool slot is a Value (D2) ──────
# Every primitive slot — local, parameter, return, property, loop counter — is a
# ::Yeet::Core::Value; a literal stays a literal (Value's mixed operators take it);
# an uninitialised slot starts at its zero; a typed literal array is still the raw
# vector (D7); a method overriding a NATIVE virtual keeps the raw signature, return
# and parameters both (the String rule of phase 3, widened).
t("Onevalue phase 5 — primitive slots are Values, literals stay literals, zeros are zeros",
  "class Acc {\n"
  "    Int total; Float ratio; Bool done; String tag;\n"
  "    - (Int) addTo:(Int)n { self.total = self.total + n; return self.total; }\n"
  "    - (Float) half:(Float)f { return f / 2.0; }\n"
  "    - (Bool) big { return self.total > 100 && !self.done; }\n"
  "}\n"
  "class App { + (void) main {\n"
  "    Acc a = [Acc init]; Int k; Float g; Bool b; Int i = 0;\n"
  "    repeat (3) as j { i = i + j; }\n"
  "    Array#Int xs = @[1, 2, 3]; Array ys = @[i, k];\n"
  "    [xs append:i]; Int e = [xs at:i];\n"
  "} }\n",
  [("compiled", compiled_ok),
   # tranche 2b: declared scalar properties are the raw carriers, starting at their zero
   ("an Int property is a raw int64_t with a zero", has(r'int64_t total = 0;')),
   ("a Float property is a raw double with a zero", has(r'double ratio = 0\.0;')),
   ("a Bool property is a raw bool with a zero", has(r'bool done = false;')),
   ("a String property is a Value with a zero", has(r'::Yeet::Core::Value tag\{""\};')),
   ("an Int local without an initialiser starts at 0 (raw, tranche 1)", has(r'int64_t k = 0;')),
   ("a Float local without an initialiser starts at 0.0 (raw, tranche 1 / 2b)", has(r'double g = 0\.0;')),
   ("a Bool local without an initialiser starts at false (raw, tranche 1 / 2b)", has(r'bool b = false;')),
   ("an Int parameter is a Value in the signature; the Int return is raw (tranche 2a)", has(r'int64_t Acc::_addTo_impl\(::Yeet::Core::Value n\)|int64_t addTo\(::Yeet::Core::Value n\)')),
   ("Int + Int is the checked helper on the two Values", has(r'yeet_int_add\(this->total, n\)|yeet_int_add\(self->total, n\)|yeet_int_add\(.*total, n\)')),
   ("a literal stays a literal beside a Value", has(r'f / 2\.0')),
   ("a repeat counter is a raw int64_t (tranche 1)", has(r'for \(int64_t j = 0; j < ')),
   ("a typed literal array is the raw vector (D7)", has(r'::std::vector<int64_t> xs = ::std::vector<int64_t>\{')),
   ("a literal array of Int Values names the raw vector too", has(r'::std::vector<int64_t>\(\{i, k\}\)')),
   ("an Int local fed from a typed array element is raw too (tranche 1)", has(r'int64_t e = ::Yeet::Core::yeet_arg_int\(::Yeet::Core::yeet_array_at\(xs, ')),
   ("a String property is still a Value (D1)", has(r'::Yeet::Core::Value tag\{""\};')),
   ("a parameter keeps its Value in the signature (2c)", has(r'::Yeet::Core::Value n\)')),
   ("... and is rebound raw in the body (2c)", has(r'int64_t n = ::Yeet::Core::yeet_arg_int\(__yeet_p_n\);'))],
  compile=True, raw=True)

t("Onevalue phase 5 — a method overriding a native virtual keeps the native's raw signature",
  "class Tag : YTObject {\n"
  "    Int n = 1;\n"
  "    - (String) describe { return $\"Tag {self.n}\"; }\n"
  "}\n"
  "class App { + (void) main { Tag t = [Tag init]; String d = [t describe]; } }\n",
  [("compiled", compiled_ok),
   ("describe keeps std::string", has(r'::std::string describe\(\) const override')),
   ("the Int property is raw (tranche 2b); describe reads it through yeet_to_string", has(r'int64_t n = ::Yeet::Core::yeet_arg_int\(\(int64_t\)1\);'))],
  compile=True, raw=True)

# ── Onevalue phase 3: the yeet CLI's `cond ? ("@" ++ v) : ""` ──────
# A String is a Value and a literal arm was a ::std::string; Value and std::string
# each convert to the other, so `?:` was ambiguous (cli/src/CmdWad.yeet:707). Both
# arms now pass through yeet_as_value (a Value by reference, a literal boxed).
t("Onevalue — a ternary mixing a String expression and a literal agrees on Value",
  "class App { + (void) main { String version = \"1\";\n"
  "  String ver = [version length] > 0 ? (\"@\" ++ version) : \"\";\n"
  "  String other = [version length] > 5 ? \"\" : version; } }\n",
  [("compiled", compiled_ok),
   ("literal false arm boxed", has(r'yeet_as_value\("\"\)\)')),
   ("String true arm through yeet_as_value", has(r'\? ::Yeet::Core::yeet_as_value\(\(::std::string\("@"\)')),
   ("the plain Value arm by reference", has(r': ::Yeet::Core::yeet_as_value\(version\)')),
   ("no bare ::std::string arm against a Value", hasnt(r'\? ::std::string\("[^"]*"\) : version'))],
  compile=True, raw=True)

# ── Double-eval of a temporary receiver (multi-{recv} routing templates) ───────
# A routing template that places {recv} more than once (Array first/last/prepend:/
# insert:at:, the Style setters, …) must not re-evaluate a temporary receiver. The
# fix binds a non-trivial receiver once (a forwarding-ref lambda param); a plain
# variable receiver is left substituted directly. (The Bytes.toString crash was the
# acute case; this locks the general fix.)
t("a multi-{recv} template on a temporary receiver evaluates it once",
  "class M { + (Int) go {\n"
  "    Array#Int a = @[3, 1, 2];\n"
  "    Int x = [[a sorted] first];\n"   # temporary receiver -> bound once
  "    Int y = [a first];\n"            # plain variable -> substituted directly
  "    return x + y;\n"
  "} + (void) main { } }\n",
  [("compiled", compiled_ok),
   ("the temporary receiver is bound once", has(r'__yr')),
   ("its call is emitted once, not twice",
    lambda ok, cpp, err: (cpp.count("yeet_array_sorted(a)") == 1)
        or (err or f"emitted {cpp.count('yeet_array_sorted(a)')}x")),
   ("a plain variable receiver stays un-wrapped", has(r'\(a\.empty\(\) \? throw'))],
  compile=False, raw=True)


# ══════════════════════════════════════════════════════════════════════════════
# adversarial audit — transpiler-side fixes (finding IDs in the names)
# ══════════════════════════════════════════════════════════════════════════════

t("Audit B11 — \\xFF / \\377 escapes are single bytes, not UTF-8 of U+00FF",
  plain('        String hx = "\\xFF\\x80";\n        String oc = "\\377";\n'),
  [("compiled", compiled_ok),
   ("\\xFF emitted as one octal byte", has(r'"\\377\\200"')),
   ("\\377 emitted as one octal byte", has(r'"\\377"')),
   ("no two-byte UTF-8 for \\xFF", hasnt("\u00ff", "U+00FF character in the C++"))],
  compile=False, raw=True)

t("Audit B11 — an octal escape above \\377 is a lexer error, not a silent code point",
  plain('        String s = "\\777";\n'),
  [("rejected", rejects_with("octal escape", "out of range"))],
  compile=False, raw=True)

t("Audit B13 — a class that declares a protocol it does not implement is a Yeet error",
  "protocol Described { - (String) describe }\n"
  "class Cat <Described> { - init {} }\n"
  "class App { + (void) main { Cat c = [Cat init]; } }\n",
  [("rejected with the missing selector",
    rejects_with("declares conformance to 'Described'", "does not implement 'describe'",
                 "- (String) describe"))],
  compile=False, raw=True)

t("Audit B13 — a protocol method implemented in a protected block or a superclass satisfies the protocol",
  "protocol Sized { - (Int) size - (String) label:(String)prefix withCount:(Int)n }\n"
  "class Base { - init {} - (Int) size { return 1; } }\n"
  "class Derived : Base <Sized> { - init {} protected { - (String) label:(String)prefix withCount:(Int)n { return prefix; } } }\n"
  "class App { + (void) main { Derived d = [Derived init]; Sized s = d; Int n = [s size]; } }\n",
  [("compiled", compiled_ok),
   ("a forwarder overrides the protocol slot for the inherited method",
    has(r'::Yeet::Core::Value size\(\) override \{ return ::Main::Base::size\(\); \}'))],
  compile=True, raw=True)

t("Audit A5 — an untyped Array can't be captured into a cross-lane closure",
  "import Yeet.Foundation.ControlBus: ControlBus, ControlBusPacket, Subscription;\n"
  "class Box { Int n; - init { self.n = 0; } }\n"
  "class App { + (void) main {\n"
  "    Box b = [Box init];\n"
  "    Array boxes = @[b];\n"
  "    Array mystery = [App make];\n"
  "    Subscription s = [ControlBus subscribeAsync:@(ControlBusPacket)m with:<boxes> do:{ Int k = [boxes count]; }];\n"
  "    Subscription s2 = [ControlBus subscribeAsync:@(ControlBusPacket)m with:<mystery> do:{ Int k = mystery.count; }];\n"
  "} + (Array) make { Array a = @[]; return a; } }\n",
  # the literal's element type is now inferred (Box → the precise element message); an
  # Array whose element type is unknowable gets the untyped-Array refusal.
  [("rejected", rejects_with("captured into a cross-lane (background) closure"))],
  compile=False, raw=True)

t("Audit A5 — an Array whose element type can't be seen is refused at the lane boundary",
  "import Yeet.Foundation.ControlBus: ControlBus, ControlBusPacket, Subscription;\n"
  "class App { + (void) main {\n"
  "    Array mystery = [App make];\n"
  "    Subscription s2 = [ControlBus subscribeAsync:@(ControlBusPacket)m with:<mystery> do:{ Int k = mystery.count; }];\n"
  "} + (Array) make { Array a = @[]; return a; } }\n",
  [("rejected naming the untyped Array", rejects_with("'mystery' is an untyped Array", "cross-lane", "Array#T"))],
  compile=False, raw=True)

t("Audit A5 — a typed value Array still crosses a lane",
  "import Yeet.Foundation.ControlBus: ControlBus, ControlBusPacket, Subscription;\n"
  "class App { + (void) main {\n"
  "    Array#Int nums = @[1, 2];\n"
  "    Subscription s = [ControlBus subscribeAsync:@(ControlBusPacket)m with:<nums> do:{ Int k = [nums count]; }];\n"
  "} }\n",
  [("compiled", compiled_ok)],
  compile=False, raw=True)

t("Audit C9 — an error inside an interpolation slot is reported at the slot's line, not line 1",
  "import Yeet.Foundation.Data: JSON, DataTree;\n"
  "class App { + (void) main {\n"
  "    DataTree tree = [JSON parse:\"{}\"];\n"
  "    String s = $\"n = {[[tree at:\"n\"] intValue]}\";\n"
  "} }\n",
  [("rejected (null send) at line 4", rejects_with("line 4", "may be null"))],
  compile=False, raw=True, env=_PY_FRONTEND)

t("Audit — interpolation slots are sequenced (braced-init list, not `+` chain)",
  foundation('        String who = "w";\n        Int n = 1;\n'
             '        [[Console stdout] writeLine:$"a {who} b {n}"];\n'),
  [("compiled", compiled_ok),
   ("lowered through yeet_interpolate({...})", has(r'yeet_interpolate\(\{::std::string\("a "\), ::Yeet::Core::yeet_to_string\(who\)')),
   ("no unsequenced + chain between slots", hasnt(r'yeet_to_string\(who\) \+ ::std::string', "`+` between slots"))],
  env=_PY_FRONTEND)

t("Audit — try and catch bodies have their own declaration scope",
  foundation('        Int seen = 0;\n'
             '        try { Int b = 1; seen = seen + b; } catch:(Exception)e { Int c = 10; seen = seen + c; }\n'
             '        try { Int b = 2; seen = seen + b; } catch:(Exception)e { Int c = 20; seen = seen + c; }\n'),
  [("compiled", compiled_ok),
   ("the second try declares its own b", lambda ok, cpp, err: (cpp.count("int64_t b = ") == 2) or f"declared {cpp.count('int64_t b = ')}x"),
   ("the second catch declares its own c", lambda ok, cpp, err: (cpp.count("int64_t c = ") == 2) or f"declared {cpp.count('int64_t c = ')}x")])

t("Audit B5 — `%` on Int routes through the zero-checking remainder helper like `/`",
  foundation('        Int a = 7; Int b = 2;\n        Int r = a % b;\n        Int q = a / b;\n'),
  [("compiled", compiled_ok),
   ("% → yeet_int_remainder", has(r'yeet_int_remainder\(a, b\)')),
   ("/ → yeet_int_divide (unchanged)", has(r'yeet_int_divide\(a, b\)'))])

t("Audit C12 — a binary carries no absolute source path",
  foundation('        Int x = 1;\n'),
  [("compiled", compiled_ok),
   ("the signal installer gets a project-relative or bare file name",
    has(r'_yeet_install_signals\("main\.yeet"\)')),
   ("frame guards name the file without a directory",
    lambda ok, cpp, err: (re.search(r'_YeetFrameGuard _yeet_frame\("[^"]*", "/', cpp or "") is None) or "an absolute path in a frame guard")])

t("Audit A5 — an untyped literal Array keeps the deduced HOF path (no any_cast template argument)",
  "class App { + (void) main {\n"
  "    Array xs = @[\"a\", \"b\"];\n"
  "    Int n = 0;\n"
  "    [xs forEach:@(String)s with:<n> do:{ n = n + [s length]; }];\n"
  "} + (void) other { Array xs = @[1, 2]; Int m = 0; [xs forEach:@(Int)i with:<m> do:{ m = m + i; }]; } }\n",
  [("compiled", compiled_ok),
   ("the literal's element type does not reach the routing template",
    hasnt(r'yeet_array_forEach<', "an explicit element template argument on a concrete vector")),
   ("plain deduced call", has(r'yeet_array_forEach\(xs, '))],
  compile=True, raw=True)


# ── : readonly / const properties ────────────────────────────────────
# A const is bound at its declaration and never assigned; a readonly instance
# property is set exactly once, in every init of the declaring class, and nowhere
# else. All of it is a build-time error (codegen_readonly.py).

_RO_ANIMAL = ("class Animal {\n"
              "    readonly String species;\n"
              "    - initWithSpecies:(String)spec { self.species = spec; }\n"
              "}\n")

t("Audit B12 — readonly set once in every init, on every path, compiles and runs as a plain member",
  "class Animal {\n"
  "    readonly String species;\n"
  "    readonly Int legs;\n"
  "    - initWithSpecies:(String)spec { self.species = spec; if (spec == \"bird\") { self.legs = 2; } else { self.legs = 4; } }\n"
  "    - init { self.species = \"Unknown\"; self.legs = 0; }\n"
  "    - (String) describe { return self.species; }\n"
  "}\n"
  "class Dog : Animal {\n"
  "    readonly String name;\n"
  "    - initWithName:(String)n { [super initWithSpecies:\"dog\"]; self.name = n; }\n"
  "}\n"
  "class App { + (void) main { Animal a = [Animal initWithSpecies:\"cat\"]; Animal u = [Animal init]; Dog d = [Dog initWithName:\"rex\"]; [a describe]; } }\n",
  [("compiled", compiled_ok),
   ("a readonly property is an ordinary member (no runtime constant); a String starts empty", has(r'::Yeet::Core::Value species\{""\};')),
   ("no implicit [Dog init] factory: Dog has no `- init` and inherits a readonly", hasnt(r'static ::std::shared_ptr<::Main::Dog> init\(\)'))],
  compile=True, raw=True)

t("Audit B12 — an init that does not set a readonly property is rejected",
  "class Animal {\n    readonly String species;\n"
  "    - initWithSpecies:(String)spec { self.species = spec; }\n"
  "    - initEmpty { Int x = 1; }\n}\n"
  "class App { + (void) main { } }\n",
  [("rejected", rejects_with("initialiser 'initEmpty' of Animal does not set the readonly property 'species'"))],
  compile=False, raw=True)

t("Audit B12 — a readonly property set on only one branch is rejected (definite assignment)",
  "class Animal {\n    readonly String species;\n"
  "    - initWithSpecies:(String)spec { if (spec == \"\") { self.species = \"?\"; } }\n}\n"
  "class App { + (void) main { } }\n",
  [("rejected", rejects_with("does not set the readonly property 'species' on every path"))],
  compile=False, raw=True)

t("Audit B12 — a readonly property set twice in one init is rejected",
  "class Animal {\n    readonly String species;\n"
  "    - initWithSpecies:(String)spec { self.species = spec; self.species = \"again\"; }\n}\n"
  "class App { + (void) main { } }\n",
  [("rejected", rejects_with("may be set more than once"))],
  compile=False, raw=True)

t("Audit B12 — a path that throws before setting a readonly is not a construction path",
  "class Animal {\n    readonly String species;\n"
  "    - initWithSpecies:(String)spec { guard (spec != \"\") : throw [Exception initWithMessage:\"empty\"]; self.species = spec; }\n}\n"
  "class App { + (void) main { Animal a = [Animal initWithSpecies:\"x\"]; } }\n",
  [("compiled", compiled_ok)],
  compile=True, raw=True)

t("Audit B12 — a method cannot assign a readonly property",
  "class Animal {\n    readonly String species;\n"
  "    - initWithSpecies:(String)spec { self.species = spec; }\n"
  "    - (void) rename:(String)s { self.species = s; }\n}\n"
  "class App { + (void) main { } }\n",
  [("rejected", rejects_with("readonly property 'species' of Animal can only be set in an initialiser of Animal", "method 'rename:'"))],
  compile=False, raw=True)

t("Audit B12 — a subclass's init cannot assign an inherited readonly property",
  _RO_ANIMAL +
  "class Dog : Animal {\n    - initWithName:(String)n { [super initWithSpecies:\"dog\"]; self.species = n; }\n}\n"
  "class App { + (void) main { } }\n",
  [("rejected", rejects_with("declared by Animal and set only by Animal's initialisers", "Dog cannot set it"))],
  compile=False, raw=True)

t("Audit B12 — a readonly property cannot be assigned through another reference",
  _RO_ANIMAL +
  "class App { + (void) main { Animal a = [Animal initWithSpecies:\"x\"]; a.species = \"y\"; } }\n",
  [("rejected", rejects_with("readonly property 'species' of Animal cannot be assigned through another reference"))],
  compile=False, raw=True)

t("Audit B12 — an extension method cannot assign a readonly property",
  _RO_ANIMAL +
  "extend Animal+Renaming {\n    - (void) rename:(String)s { self.species = s; }\n}\n"
  "class App { + (void) main { } }\n",
  [("rejected", rejects_with("readonly property 'species' of Animal can only be set in an initialiser"))],
  compile=False, raw=True)

t("Audit B12 — a class with a readonly property and no initialiser is rejected",
  "class Animal {\n    readonly String species;\n}\n"
  "class App { + (void) main { } }\n",
  [("rejected", rejects_with("declares the readonly property 'species' but no initialiser"))],
  compile=False, raw=True)

t("Audit B12 — [X init] is rejected when X has readonly properties but no `- init`",
  _RO_ANIMAL +
  "class App { + (void) main { Animal a = [Animal init]; } }\n",
  [("rejected", rejects_with("[Animal init] would leave the readonly property 'species'", "initWithSpecies:"))],
  compile=False, raw=True)

t("Audit B12 — a subclass init that chains implicitly past a readonly-bearing parent without `- init` is rejected",
  _RO_ANIMAL +
  "class Dog : Animal {\n    - initWithName:(String)n { Int k = 1; }\n}\n"
  "class App { + (void) main { } }\n",
  [("rejected", rejects_with("does not call an initialiser of Animal"))],
  compile=False, raw=True)

t("Audit B12 — a subclass with no init of its own needs the parent's `- init` when the parent has readonly properties",
  _RO_ANIMAL +
  "class Dog : Animal { }\n"
  "class App { + (void) main { } }\n",
  [("rejected", rejects_with("class Dog declares no initialiser", "Animal's readonly property 'species'"))],
  compile=False, raw=True)

t("Audit B12 — a subclass chains implicitly to a parent `- init` that sets the readonly (allowed)",
  "class Animal {\n    readonly String species;\n    - init { self.species = \"Unknown\"; }\n}\n"
  "class Dog : Animal {\n    Int legs;\n    - initWithLegs:(Int)n { self.legs = n; }\n}\n"
  "class Cat : Animal { }\n"
  "class App { + (void) main { Dog d = [Dog initWithLegs:4]; Cat c = [Cat init]; } }\n",
  [("compiled", compiled_ok)],
  compile=True, raw=True)

t("Audit B12 — a const property is never an assignment target, not even in init",
  "class Animal {\n    const Int legs = 4;\n    - init { self.legs = 3; }\n}\n"
  "class App { + (void) main { } }\n",
  [("rejected", rejects_with("const property 'legs' of Animal cannot be assigned"))],
  compile=False, raw=True)

t("Audit B12 — an object-typed const property is never an assignment target either",
  "class Tag { - init { } }\n"
  "class Animal {\n    const Tag tag = [Tag init];\n    - (void) retag { self.tag = [Tag init]; }\n}\n"
  "class App { + (void) main { } }\n",
  [("rejected", rejects_with("const property 'tag' of Animal cannot be assigned"))],
  compile=False, raw=True)

t("Audit B12 — `const Type name;` on a property is a parse error that points at readonly",
  "class Animal {\n    const String species;\n}\n",
  [("rejected", rejects_with("const property 'species' has no value", "readonly String species;"))],
  compile=False, raw=True)

t("Audit B12 — `readonly` on a local is a parse error",
  "class App { + (void) main { readonly Int k = 1; } }\n",
  [("rejected", rejects_with("readonly is for instance properties"))],
  compile=False, raw=True)

t("Audit B12 — `const Int k;` on a local is a parse error",
  "class App { + (void) main { const Int k; k = 1; } }\n",
  [("rejected", rejects_with("const 'k' has no value"))],
  compile=False, raw=True)

t("Audit B12 — a readonly reference is a fixed ownership edge like a const one (auto-weakened back-reference)",
  "class Department {\n    readonly Manager lead;\n    - initWithLead:(Manager)m { self.lead = m; }\n}\n"
  "class Manager {\n    Department? dept;\n    - init { }\n}\n"
  "class App { + (void) main { } }\n",
  [("compiled", compiled_ok),
   ("the back-reference is weak", has(r'::std::weak_ptr<::Main::Department>> dept\{\};'))],
  compile=False, raw=True)


# ── : Int overflow and shift range throw ──────────────────────────────

t("Audit B5 — Int + - * and unary - route through the checked helpers; Float, mixed and String do not",
  "class App { + (void) main {\n"
  "    Int a = 7; Int b = 3; Float f = 2.5;\n"
  "    Int s = a + b; Int d = a - b; Int m = a * b; Int n = -a; Int lit = -5;\n"
  "    Float g = a + f; Float h = f * 2.0; String str = \"x\" ++ \"y\"; String cat = str ++ \"z\";\n"
  "    Int sh = a << 2; Int shr = a >> 1;\n"
  "} }\n",
  [("compiled", compiled_ok),
   ("+ checked", has(r'yeet_int_add\(a, b\)')),
   ("- checked", has(r'yeet_int_sub\(a, b\)')),
   ("* checked", has(r'yeet_int_mul\(a, b\)')),
   ("unary - checked", has(r'yeet_int_negate\(a\)')),
   ("a negative literal stays a literal (into a raw local, tranche 1)", has(r'int64_t lit = ::Yeet::Core::yeet_arg_int\(\(-\(int64_t\)5\)\)')),
   # tranche 1 / 2b: the Float locals are raw doubles, so these are C++'s own operators on
   # int64_t / double — the same IEEE result the Value operator gave (add_slow_ / mul_slow_).
   ("Int + Float is the plain operator (Int/Float → Float, as C++ promotes)", has(r'double g = ::Yeet::Core::yeet_arg_float\(\(a \+ f\)\)')),
   ("Float * Float is the plain operator (IEEE)", has(r'double h = ::Yeet::Core::yeet_arg_float\(\(f \* 2\.0\)\)')),
   ("String ++ untouched (C2: + on Strings is now an error)", has(r'::std::string\("x"\) \+ "y"')),
   ("<< checked", has(r'yeet_int_shl\(a, \(int64_t\)2\)')),
   (">> checked", has(r'yeet_int_shr\(a, \(int64_t\)1\)'))],
  compile=True, raw=True)


# `unchecked { }`: inside the block the same five operators
# take their *_wrapping forms; `/` `%` do not; outside the block nothing changes; the
# block is a C++ scope and nests. Runtime semantics are pinned in
# Yeet.Core/tests/AuditRegressionTests.yeet (testUncheckedBlockWraps).
t("unchecked { } — Int + - * unary - << >> route to the wrapping helpers inside, the checked ones outside",
  "class App { + (void) main {\n"
  "    Int a = 7; Int b = 3; Int w = 0; Int x = 0; Int y = 0; Int z = 0; Int sh = 0; Int shr = 0; Int q = 0; Int r = 0;\n"
  "    unchecked {\n"
  "        w = a + b; x = a - b; y = a * b; z = -a; sh = a << 2; shr = a >> 1; q = a / b; r = a % b;\n"
  "        unchecked { Int inner = a + b; }\n"
  "        Int after = a + b;\n"
  "    }\n"
  "    Int outside = a + b; Int neg = -a;\n"
  "} }\n",
  [("compiled", compiled_ok),
   ("+ wraps", has(r'w = ::Yeet::Core::yeet_arg_int\(::Yeet::Core::yeet_int_add_wrapping\(a, b\)\)')),
   ("- wraps", has(r'x = ::Yeet::Core::yeet_arg_int\(::Yeet::Core::yeet_int_sub_wrapping\(a, b\)\)')),
   ("* wraps", has(r'y = ::Yeet::Core::yeet_arg_int\(::Yeet::Core::yeet_int_mul_wrapping\(a, b\)\)')),
   ("unary - wraps", has(r'z = ::Yeet::Core::yeet_arg_int\(::Yeet::Core::yeet_int_negate_wrapping\(a\)\)')),
   ("<< masks", has(r'sh = ::Yeet::Core::yeet_arg_int\(::Yeet::Core::yeet_int_shl_wrapping\(a, \(int64_t\)2\)\)')),
   (">> masks", has(r'shr = ::Yeet::Core::yeet_arg_int\(::Yeet::Core::yeet_int_shr_wrapping\(a, \(int64_t\)1\)\)')),
   ("/ stays checked inside", has(r'q = ::Yeet::Core::yeet_arg_int\(::Yeet::Core::yeet_int_divide\(a, b\)\)')),
   ("% stays checked inside", has(r'r = ::Yeet::Core::yeet_arg_int\(::Yeet::Core::yeet_int_remainder\(a, b\)\)')),
   ("nested block wraps", has(r'int64_t inner = ::Yeet::Core::yeet_arg_int\(::Yeet::Core::yeet_int_add_wrapping\(a, b\)\)')),
   ("after the inner block the outer still wraps", has(r'int64_t after = ::Yeet::Core::yeet_arg_int\(::Yeet::Core::yeet_int_add_wrapping\(a, b\)\)')),
   ("outside: + checked", has(r'int64_t outside = ::Yeet::Core::yeet_arg_int\(::Yeet::Core::yeet_int_add\(a, b\)\)')),
   ("outside: unary - checked", has(r'int64_t neg = ::Yeet::Core::yeet_arg_int\(::Yeet::Core::yeet_int_negate\(a\)\)')),
   ("a C++ block scope", has(r'\{   // unchecked'))],
  compile=True, raw=True)
t("unchecked { } — a missing brace is a parse error at the keyword",
  "class App { + (void) main { unchecked Int a = 1; } }\n",
  [("rejected", rejects_with("{"))], compile=False, raw=True)

# ── : message arguments are type-checked by Yeet, not g++ ─────────────

_A3_SVC = ("class Svc {\n    - init { }\n"
           "    - (Int) takesInt:(Int)n { return n; }\n"
           "    - (Float) takesFloat:(Float)f { return f; }\n"
           "    - (void) setAdmin:(Bool)flag { }\n"
           "    - (String) greet:(String)s { return s; }\n"
           "    + (Int) sq:(Int)n { return n * n; }\n}\n"
           "class Pt { Int x; - initX:(Int)x { self.x = x; } }\n")

t("Audit A3 — matching scalars and the Int -> Float widening compile",
  _A3_SVC + "class App { + (void) main { Svc s = [Svc init]; Int three = 3;\n"
  "    [s takesFloat:3]; [s takesFloat:three]; [s takesFloat:3.5]; [s takesInt:4]; [s greet:\"hi\"];\n"
  "    [s setAdmin:true]; [Svc sq:2]; Pt p = [Pt initX:1]; } }\n",
  [("compiled", compiled_ok)], compile=True, raw=True)

for _case, _needle in [
    ("[s takesInt:3.7];",          "expects Int, but the argument is Float"),
    ("[s takesInt:true];",         "expects Int, but the argument is Bool"),
    ("[s setAdmin:\"false\"];",    "expects Bool, but the argument is String"),
    ("[s setAdmin:2.5];",          "expects Bool, but the argument is Float"),
    ("[s takesInt:\"nope\"];",     "expects Int, but the argument is String"),
    ("[s greet:5];",               "expects String, but the argument is Int"),
    ("[Svc sq:1.5];",              "'sq:' expects Int, but the argument is Float"),
    ("Pt q = [Pt initX:2.5];",     "'initX:' expects Int, but the argument is Float"),
    ("Float f = 2.0; [s takesInt:f];", "expects Int, but the argument is Float"),
]:
    t(f"Audit A3 — {_case} is a Yeet error at the send",
      _A3_SVC + "class App { + (void) main { Svc s = [Svc init]; " + _case + " } }\n",
      [("rejected", rejects_with(_needle))], compile=False, raw=True)

# Owner decision (after tranche 1 session 2b): the shapes on which a raw
# scalar carrier and a Value disagreed are compile errors. Each was a runtime type error
# or an unstated oddity before (a Value is non-null-truthy, an int64_t is non-zero-truthy),
# so no valid program is lost. Float -> Int at a store joins the parameter rule.
for _case, _needle in [
    ("Int n = 0; if (n) { }",                      "a condition is an Int, not a Bool"),
    ("Float f = 0.0; until (f) { f = 1.0; }",      "a condition is a Float, not a Bool"),
    ("Int n = 0; Bool b = !n;",                    "the operand of `!` is an Int, not a Bool"),
    ("Int n = 1; Bool b = true; Bool c = b && n;", "the right operand of `&&` is an Int, not a Bool"),
    ("Int n = 1; Int k = n ? 1 : 0;",              "a condition is an Int, not a Bool"),
    ("Bool b = true; Bool c = b + b;",             "the left operand of `+` is a Bool: Yeet does not do arithmetic on a Bool"),
    ("Bool b = true; Bool c = false; Bool d = b < c;", "the left operand of `<` is a Bool: Yeet does not compare a Bool"),
    ("Bool b = true; Int n = 1; Int m = n * b;",   "the right operand of `*` is a Bool"),
    ("Bool b = true; Bool c = -b;",                "the operand of unary `-` is a Bool"),
    ("Float f = 1.5; Int s = f << 1;",             "the left operand of `<<` is a Float: shifts and bitwise operators take Ints"),
    ("Int n = 3; Float f = 1.5; Int s = n & f;",   "the right operand of `&` is a Float"),
    ("Bool b = true; Int n = 1; Bool c = b == n;", "`==` between a Bool and an Int: they are never equal"),
    ("Bool b = true; Float f = 1.0; Bool c = f != b;", "`!=` between a Bool and a Float"),
    ("Float f = 1.5; Int n = f;",                  "cannot assign a Float to 'n', which is Int: there is no implicit Float -> Int truncation"),
    ("Float f = 1.5; Int n = 0; n = f;",           "cannot assign a Float to 'n', which is Int"),
]:
    t(f"scalar rules 2026-11-24 — {_case} is a Yeet error",
      "class App { + (void) main { " + _case + " } }\n",
      [("rejected", rejects_with(_needle))], compile=False, raw=True)

t("scalar rules 2026-11-24 — an Int property assigned a Float is the same error",
  "class Box { Int n; - init { self.n = 0; } - (void) set:(Float)f { self.n = f; } }\n"
  "class App { + (void) main { Box b = [Box init]; [b set:1.5]; } }\n",
  [("rejected", rejects_with("cannot assign a Float to 'self.n', which is Int"))], compile=False, raw=True)

t("scalar rules 2026-11-24 — what still compiles: Bool conditions, optionals' presence test, Int -> Float, Bool == Bool",
  "class App { + (void) main {\n"
  "    Int n = 3; Float f = n; Bool b = n > 1; Int? m = null; Bool? q = null;\n"
  "    if (b) { } if (m) { } if (!b && (n != 0)) { } until (n < 0) { n = n - 1; }\n"
  "    Bool c = b == true; Bool d = (q ?? false) || b; Int k = b ? 1 : 0; Float g = f % 2.0;\n"
  "    Int neg = -n; Int bits = n & 1; Float h = -f; Int t = [f toInt]; Int r = [f rounded];\n"
  "} }\n",
  [("compiled", compiled_ok)], compile=True, raw=True)

# / §8: the same check now covers native (manifest) routes, which used to
# slip through to a silent C++ truncation (a Float literal bare in an int64 slot) or a
# runtime throw from yeet_arg_int. The Array#Int index is an Int parameter.
_A3_NATIVE_HEAD = ("class App { + (void) main {\n"
                   "    Array#Int xs = [Array initWithType:Int]; [xs append:1];\n")
t("Audit A3 §8 — native route with a matching Int index compiles",
  _A3_NATIVE_HEAD + "    Int i = 0; Int a = [xs at:0]; Int b = [xs at:i]; } }\n",
  [("compiled", compiled_ok)], compile=True, raw=True)
# A route whose param_types has a null slot (insert:at: is [null, 'Int'] — the element
# type is not declared scalar) must not crash the check and must still guard the Int slot.
t("Audit A3 §8 — native route with a null param_types slot compiles",
  _A3_NATIVE_HEAD + "    [xs insert:9 at:0]; Int v = [xs at:0]; } }\n",
  [("compiled", compiled_ok)], compile=True, raw=True)
t("Audit A3 §8 — the Int slot of a null-bearing route is still checked",
  _A3_NATIVE_HEAD + "    [xs insert:9 at:1.5]; } }\n",
  [("rejected", rejects_with("'insert:at:' parameter 2 expects Int, but the argument is Float"))],
  compile=False, raw=True)

# ── Value → const std::string& is explicit (value-string handoff step 5, zip 18) ────────
# Every place a String Value used to slip into a std::string slot through Value's implicit
# conversion now converts by name. Each case compiles for real (the explicit operator is the
# proof) and pins the emitted form so a regression is a text diff, not a g++ error.
t("explicit Value→string — a String-returning native override (Invocation run) materialises its Value with yeet_std_string",
  "// yeet:allow-multiclass\n"
  "class Unit : Invocation {\n"
  "    String tag;\n"
  "    - initWithTag:(String)t { self.tag = t; [self setLabel:t]; }\n"
  "    - (String) run { return [self label] ++ \":\" ++ self.tag; }\n"
  "}\n"
  "class App { + (void) main { Unit u = [Unit initWithTag:\"a\"]; String r = [u run]; } }\n",
  [("compiled", compiled_ok),
   ("the override keeps the native std::string signature", has(r'inline ::std::string Unit::run\(\)')),
   ("the return is materialised", has(r'return ::Yeet::Core::yeet_std_string\(')),
   ("[self setLabel:] on the Invocation subclass goes through the native base's route (a YeetStrArg view)",
    has(r'this->setLabel\(::Yeet::Core::yeet_arg_string\(t\)\)'))],
  compile=True, raw=True)

t("explicit Value→string — a closure standing in for a String-returning native method (an Invocation unit's run) is materialised too",
  "import Yeet.Foundation.ControlBus: ControlBus, Broker;\n"
  "import Yeet.Foundation.Coordinator: Coordinator;\n"
  "class App {\n"
  "    + (void) main {\n"
  "        String sector = \"north\";\n"
  "        Broker b = [Broker init]; Coordinator c = [Coordinator on:b];\n"
  "        [c register:\"look\" usingInvocation:@with:<sector> do:{ return \"looked \" ++ sector ++ \" as \" ++ [self label]; }];\n"
  "        [c execute];\n"
  "        [ControlBus shutdown];\n"
  "    }\n"
  "}\n",
  [("compiled", compiled_ok),
   ("the callback override returns std::string", has(r'::std::string run\(\) override')),
   ("its return is materialised", has(r'return ::Yeet::Core::yeet_std_string\('))],
  compile=True, raw=True)

t("explicit Value→string — an unrouted send to a native type hands a String Value as a YeetStrArg view (no manifest inheritance: FileStream's writeLine: is ConsoleStream's route)",
  plain('        String p = "line";\n'
        '        FileStream fs = [FileStream openForWriting:"/tmp/yeet_explicit_unrouted_case.txt"];\n'
        '        [fs writeLine:p];\n'
        '        [fs writeLine:"literal"];\n',
        imports="import Yeet.Foundation.Stream: FileStream;\n"),
  [("compiled", compiled_ok),
   ("the Value argument is a view", has(r'fs->writeLine\(::Yeet::Core::yeet_arg_string\(p\)\)')),
   ("a literal passes through", has(r'fs->writeLine\("literal"\)'))],
  compile=True)

t("explicit Value→string — an `as_string` slot given something the transpiler cannot type (an enum member into an untyped Array) still compiles: yeet_arg_string passes a non-String through",
  "// yeet:allow-multiclass\n"
  "enum Dir {\n    north\n    south\n}\n"
  "class App { + (void) main {\n"
  "    Array dirs = [Array initWithType:Dir]; [dirs append:Dir.north]; [dirs prepend:Dir.south];\n"
  "    [dirs insert:Dir.north at:1]; [dirs set:0 to:Dir.south];\n"
  "    String s = \"x\"; Array#String names = @[]; [names append:s]; [names append:\"lit\"];\n"
  "} }\n",
  [("compiled", compiled_ok),
   ("the String Value crosses as a view", has(r'yeet_array_append\(names, ::Yeet::Core::yeet_arg_string\(s\)\)'))],
  compile=True, raw=True)

t("explicit Value→string — [resp header:name] goes through its manifest route (the hardcoded HTTPResponse path that pre-empted it is gone)",
  "import Yeet.Net.HTTP: HTTPResponse;\n"
  "class App {\n"
  "    + (void) probe:(HTTPResponse)r name:(String)n { String v = [r header:n]; String w = [r header:\"Content-Type\"]; }\n"
  "    + (void) main { }\n"
  "}\n",
  [("compiled", compiled_ok),
   ("the String Value crosses as a view", has(r'r\.header\(::Yeet::Core::yeet_arg_string\(n\)\)')),
   ("a literal stays bare", has(r'r\.header\("Content-Type"\)'))],
  compile=True, raw=True)

t("explicit Value→string — a user-class receiver is NOT a native: its String arguments stay Values",
  "// yeet:allow-multiclass\n"
  "class Sink { - (void) take:(String)s { } }\n"
  "class App { + (void) main { Sink k = [Sink init]; String p = \"x\"; [k take:p]; } }\n",
  [("compiled", compiled_ok),
   ("no view on a user method", hasnt(r'take\(::Yeet::Core::yeet_arg_string'))],
  compile=True, raw=True)

t("explicit Value→string — a Reflectable's String field (plain and nullable) is read into the ReflectField slot by name",
  "import Yeet.Foundation.Reflect: Mirror, Reflectable;\n"
  "class R <Reflectable> { String city; String? nick; Int zip; - init { self.city = \"Bend\"; self.zip = 1; } }\n"
  "class App { + (void) main { Mirror m = [Mirror reflecting:[R init]]; String c = [m stringForField:\"city\"]; } }\n",
  [("compiled", compiled_ok),
   ("the String field", has(r'_r\.s=::Yeet::Core::yeet_arg_string\(city\)')),
   ("the nullable String field", has(r'_r\.s=::Yeet::Core::yeet_arg_string\(nick\)')),
   ("the Int field is raw (tranche 2b) and converts through the identity overload", has(r'_r\.i=::Yeet::Core::yeet_arg_int\(zip\)'))],
  compile=True, raw=True)

t("explicit Value→string — a hop prelude binds a String view as an owned std::string (yeet_hop_bind), so the posted body can copy it",
  "import Yeet.Foundation.ControlBus: ControlBus, ControlBusPacket, Subscription;\n"
  "class App {\n"
  "    + (void) main {\n"
  "        MutableString got = [MutableString init];\n"
  "        Subscription r = [ControlBus subscribeAsync:@(ControlBusPacket)msg with:<got> do:{ [got setTo:msg.payload]; }];\n"
  "        [ControlBus shutdown];\n"
  "    }\n"
  "}\n",
  [("compiled", compiled_ok),
   ("the String argument evaluated on the caller is bound through yeet_hop_bind (a YeetStrArg is a view: it is materialised)",
    has(r'auto __yeet_a0 = ::Yeet::Core::yeet_hop_bind\(::Yeet::Core::yeet_arg_string\(msg\.payload\)\);')),
   ("the posted body copies the bound local", has(r'__yeet_r->setTo\(__yeet_a0\)'))],
  compile=True, raw=True)
for _case, _needle in [
    ("Float f = 2.0; Int v = [xs at:f];", "expects Int, but the argument is Float"),
    ("Int v = [xs at:2.7];",              "expects Int, but the argument is Float"),
    ("Int v = [xs at:true];",             "expects Int, but the argument is Bool"),
]:
    t(f"Audit A3 §8 — native {_case} is a Yeet error at the send",
      _A3_NATIVE_HEAD + "    " + _case + " } }\n",
      [("rejected", rejects_with(_needle))], compile=False, raw=True)


# ── : find: on a value array is a T? ──────────────────────────────────

t("Audit A6 — find: on a value array is nullable: binds to T?, coalesces, and is rejected into a bare T",
  "class App { + (void) main {\n"
  "    Array#Int nums = @[10, 21, 30];\n"
  "    Int miss = [nums find:@(Int)n do:{ return n > 100; }] ?? -1;\n"
  "    Int? maybe = [nums find:@(Int)n do:{ return n > 20; }];\n"
  "    const u = [nums find:@(Int)n do:{ return n > 100; }];\n"
  "    if (u == null) { Int k = 1; }\n"
  "} }\n",
  [("compiled", compiled_ok),
   ("the helper is the optional-returning one", has(r'yeet_array_find'))],
  compile=True, raw=True)

t("Audit A6 — a bare Int cannot be bound from find: (same rule as Map get:)",
  "class App { + (void) main {\n"
  "    Array#Int nums = @[10, 21, 30];\n"
  "    Int bad = [nums find:@(Int)n do:{ return n > 20; }];\n"
  "} }\n",
  [("rejected", rejects_with("'bad' is not optional", "'find:' can return null ('Int?')"))],
  compile=False, raw=True)


t("Audit A6 follow-up — Array .first / .last are not properties (L2: methods are sent), with the send in the hint",
  "class App { + (void) main {\n    Array#Int xs = @[1, 2, 3];\n    Int f = xs.first;\n} }\n",
  [("rejected", rejects_with("'first' is a method of 'Array', not a property", "[xs first]"))],
  compile=False, raw=True)

t("Audit A6 follow-up — .last likewise; [xs count] and [xs isEmpty] are sends",
  "class App { + (void) main {\n    Array#Int xs = @[1, 2, 3];\n    Int n = [xs count]; Bool e = [xs isEmpty];\n    Int l = xs.last;\n} }\n",
  [("rejected", rejects_with("'last' is a method of 'Array', not a property", "[xs last]"))],
  compile=False, raw=True)

# ── : a non-enum match needs a wildcard arm ───────────────────────────

t("Audit C3 — a match on a String with no '_' arm is rejected (a value no arm names fell through silently)",
  "class App { + (void) main {\n"
  "    String cmd = \"stop\";\n"
  "    match cmd {\n"
  "        \"start\" : { Int a = 1; },\n"
  "        \"stop\"  : { Int b = 2; }\n"
  "    }\n"
  "} }\n",
  [("rejected", rejects_with("Non-exhaustive match on a value of type 'String'", "Add a wildcard arm"))],
  compile=False, raw=True)

t("Audit C3 — the same on an Int, and inside a closure (the inline lowering shares the check)",
  "class App { + (void) main {\n"
  "    Array#Int xs = @[1, 2];\n"
  "    [xs forEach:@(Int)n do:{ match n { 1 : { Int a = 1; }, 2 : { Int b = 2; } } }];\n"
  "} }\n",
  [("rejected", rejects_with("Non-exhaustive match on a value of type 'Int'"))],
  compile=False, raw=True)

t("Audit C3 — with a '_' arm it compiles, and a Bool match naming both true and false needs none",
  "class App { + (void) main {\n"
  "    String cmd = \"stop\"; Int hit = 0;\n"
  "    match cmd {\n"
  "        \"start\" : { hit = 1; },\n"
  "        \"stop\"  : { hit = 2; },\n"
  "        _ : { hit = 9; }\n"
  "    }\n"
  "    Bool on = true;\n"
  "    match on { true : { hit = hit + 10; }, false : { hit = hit + 20; } }\n"
  "} }\n",
  [("compiled", compiled_ok)],
  compile=True, raw=True)

t("Audit C3 — enum matches are unchanged: exhaustive by cases with no wildcard",
  "enum Light {\n    Red\n    Green\n}\n"
  "class App { + (void) main {\n"
  "    Light l = Light.Red; Int hit = 0;\n"
  "    match l { .Red : { hit = 1; }, .Green : { hit = 2; } }\n"
  "} }\n",
  [("compiled", compiled_ok)],
  compile=True, raw=True)

# ── : String toInt / toFloat are Int? / Float? ─────────────────────────

t("Audit C1 — a bare Int cannot be bound from [s toInt] (the same rule as get:, find:, toIntWithRadix:)",
  "class App { + (void) main {\n    String s = \"42\";\n    Int n = [s toInt];\n} }\n",
  [("rejected", rejects_with("'n' is not optional", "'toInt' can return null ('Int?')"))],
  compile=False, raw=True)

t("Audit C1 — toFloat likewise, and through a method's return type",
  "class App {\n  + (Float) parse:(String)s { return [s toFloat]; }\n  + (void) main { Float f = [App parse:\"1.5\"]; }\n}\n",
  [("rejected", rejects_with("may be null", "'toFloat' can return null ('Float?')"))],
  compile=False, raw=True)

t("Audit C1 — the three accepted forms compile: ?? default, a T? binding, a guarded const",
  "class App { + (void) main {\n"
  "    String s = \"42\";\n"
  "    Int a = [s toInt] ?? 0;\n"
  "    Float b = [s toFloat] ?? 0.0;\n"
  "    Int? c = [s toInt];\n"
  "    const d = [s toInt];\n"
  "    guard (d != null) else { return; }\n"
  "    Int e = d + 1;\n"
  "} }\n",
  [("compiled", compiled_ok),
   ("the helpers are the optional-returning ones", has(r'yeet_string_toInt\(')),],
  compile=True, raw=True)

# ── : `+` is arithmetic; Strings join with `++` ────────────────────────

t("Audit C2 — '+' with a String operand is rejected, with '++' in the hint",
  "class App { + (void) main {\n    String s = \"a\";\n    String t = s + \"b\";\n} }\n",
  [("rejected", rejects_with("'+' is arithmetic; it does not join Strings", "joined with '++'"))],
  compile=False, raw=True)

t("Audit C2 — a String literal on the left, a number on the right: rejected before g++ sees it",
  "class App { + (void) main {\n    Int n = 3;\n    String t = \"n=\" + n;\n} }\n",
  [("rejected", rejects_with("'+' is arithmetic", "left operand is 'String', right is 'Int'"))],
  compile=False, raw=True)

t("Audit C2 — '++' joins, '+' on numbers is untouched, and an interpolation counts as a String",
  "class App { + (void) main {\n"
  "    String s = \"a\"; Int n = 1; Float f = 1.5;\n"
  "    String t = s ++ \"b\" ++ [n toString] ++ $\"{f}\";\n"
  "    Int k = n + 2; Float g = f + 2.0; Float h = n + f;\n"
  "} }\n",
  [("compiled", compiled_ok)],
  compile=True, raw=True)

t("Audit C2 — interpolation + String is rejected too",
  "class App { + (void) main {\n    Int n = 1;\n    String t = $\"{n}\" + \"!\";\n} }\n",
  [("rejected", rejects_with("'+' is arithmetic"))],
  compile=False, raw=True)

# ── Interpolation review: $"…" is a String to the checker; a slot never stringifies an object ──

t("Interpolation — the checker knows $\"…\" is a String: .length, a String send, ++ and a const binding all lower",
  "class App { + (void) main {\n"
  "    Int n = 3;\n"
  "    const s = $\"n={n}\";\n"
  "    Int len = [s length];\n"
  "    Bool b = [$\"{n}\" contains:\"3\"];\n"
  "    const t = [s uppercased];\n"
  "    String u = $\"{n}\" ++ \"!\" ++ t;\n"
  "} }\n",
  [("compiled", compiled_ok),
   (".length lowered as the String property, not a raw member (into a raw Int local, tranche 1)", has(r'int64_t len = ::Yeet::Core::yeet_arg_int\(')),
   ("the send routed through the String helper", has(r'yeet_string_contains'))],
  compile=True, raw=True)

t("Interpolation — passing $\"…\" to an (Int) parameter gets the A3 message, not a g++ one",
  "class App {\n  + (void) take:(Int)n { }\n  + (void) main { Int n = 3; [App take:$\"{n}\"]; }\n}\n",
  [("rejected", rejects_with("parameter 'n' of 'take:' expects Int, but the argument is String", "[s toInt]"))],
  compile=False, raw=True)

t("Interpolation — an object in a slot is a Yeet error naming the type, with the explicit call in the hint",
  "class Spy { - (String) toString { return \"spy\"; } }\n"
  "class App { + (void) main {\n    Spy sp = [Spy init];\n    String a = $\"{sp}\";\n} }\n",
  [("rejected", rejects_with("a 'Spy' cannot be put in an interpolated string", "no method runs implicitly inside a literal", "[x toString]"))],
  compile=False, raw=True)

t("Interpolation — an optional object and a collection likewise; scalars, enums and their optionals still stringify",
  "enum Light {\n    Red\n    Green\n}\n"
  "class Spy { }\n"
  "class App { + (void) main {\n"
  "    Array#Int xs = @[1];\n    String a = $\"{xs}\";\n} }\n",
  [("rejected", rejects_with("a 'Array' cannot be put in an interpolated string", "[xs join:"))],
  compile=False, raw=True)

t("Interpolation — the written call is allowed: {[sp toString]}, and Int?/enum/Bool slots compile",
  "enum Light {\n    Red\n    Green\n}\n"
  "class Spy { - (String) toString { return \"spy\"; } }\n"
  "class App { + (void) main {\n"
  "    Spy sp = [Spy init]; Int? on = 3; Light l = Light.Red; Bool b = true; Float f = 1.5;\n"
  "    String a = $\"{[sp toString]} {on} {l} {b} {f}\";\n} }\n",
  [("compiled", compiled_ok)],
  compile=True, raw=True)

# ── Optional operands: arithmetic / ordering on a T? is a Yeet error; presence narrows ──

t("Optional operand — `a + 1` with an Int? a is rejected in Yeet terms (was g++'s 'cannot convert long int?')",
  "class App { + (void) main {\n    String s = \"3\";\n    Int? a = [s toInt]; Float? f = [s toFloat];\n    Int b = a + 1;\n} }\n",
  [("rejected", rejects_with("the left operand of `+` may be null", "'a' is nullable ('Int?')", "(a ?? <value>) + …", "guard (a != null)"))],
  compile=False, raw=True)

t("Optional operand — right side, unary minus, %, <<, Float? and ++ on a String? all rejected",
  "class App { + (void) main {\n    String s = \"3\";\n    Int? a = [s toInt]; Float? f = [s toFloat];\n    Int c = 2 * a;\n} }\n",
  [("rejected", rejects_with("the right operand of `*` may be null"))], compile=False, raw=True)
t("Optional operand — unary minus",
  "class App { + (void) main {\n    String s = \"3\";\n    Int? a = [s toInt]; Float? f = [s toFloat];\n    Int d = -a;\n} }\n",
  [("rejected", rejects_with("the operand of unary `-` may be null"))], compile=False, raw=True)
t("Optional operand — Float? in subtraction (was g++'s 'no match for operator-')",
  "class App { + (void) main {\n    String s = \"3\";\n    Int? a = [s toInt]; Float? f = [s toFloat];\n    Float h = f - 1.5;\n} }\n",
  [("rejected", rejects_with("the left operand of `-` may be null", "'f' is nullable ('Float?')"))], compile=False, raw=True)
t("Optional operand — a String? in ++",
  "class App { + (void) main {\n    Map#String m = [Map initWithKeys:String withValues:String];\n    String t = \"x\" ++ [m get:\"k\"];\n} }\n",
  [("rejected", rejects_with("the right operand of `++` may be null", "Yeet does not join an optional"))], compile=False, raw=True)

t("Optional operand — an ORDERING comparison on an optional is rejected (it used to compile: nullopt < everything, so `a > 2` was silently false)",
  "class App { + (void) main {\n    String s = \"3\";\n    Int? a = [s toInt]; Float? f = [s toFloat];\n    Bool e = a > 2;\n} }\n",
  [("rejected", rejects_with("the left operand of `>` may be null", "Yeet does not compare an optional"))],
  compile=False, raw=True)

t("Optional operand — what still works: == / != with a value, == null, ??, !a (presence), and every narrowing form",
  "class App { + (void) main {\n    String s = \"3\";\n    Int? a = [s toInt]; Float? f = [s toFloat];\n"
  "    Bool g = a == 3; Bool g2 = a != 3; Bool m = a == null; Bool k = !a;\n"
  "    Int l = (a ?? 0) + 1;\n"
  "    if (a) { Int n = a + 1; }\n"
  "    if (a != null && a > 2) { Int w = 1; }\n"
  "    if (a == null || a > 2) { Int w2 = 1; }\n"
  "    Int y = a != null ? a + 1 : 0;\n"
  "    Int x = a == null ? 0 : a * 2;\n"
  "    Int u = a ? a + 1 : 0;\n"
  "    until (a == null || a > 100) { a = a + 1; }\n"
  "    guard (a != null && f != null) else { return; }\n"
  "    Float z = a + f;\n"
  "    if (!a) { return; }\n"
  "    Int q = a << 1;\n"
  "} }\n",
  [("compiled", compiled_ok),
   ("a narrowed value-optional read is its typed unbox (Onevalue)", has(r'a\.unbox<int64_t>\(\)')),
   ("the loop condition narrows its own body", has(r'while \(!\(\(\(!a\.has_value\(\)\) \|\| \(a\.unbox<int64_t>\(\) > '))],
  compile=True, raw=True)

t("Optional operand — narrowing does not leak: after the if-block the optional is optional again",
  "class App { + (void) main {\n    String s = \"3\";\n    Int? a = [s toInt]; Float? f = [s toFloat];\n    if (a != null) { Int n = a + 1; }\n    Int o = a + 1;\n} }\n",
  [("rejected", rejects_with("the left operand of `+` may be null"))], compile=False, raw=True)

# ── Element inference: literal arrays and typed parameters are typed; an unknown element is a Yeet error ──

t("Element inference — an `Array xs = @[\"7\"]` and a `const ys = @[…]` know their element type: sends on [xs at:i] lower",
  "class App { + (void) main {\n"
  "    Array raw = @[\"7\", \"8\"]; const ys = @[\"9\"]; Array nums = @[1, 2];\n"
  "    Int m = [[raw at:0] toInt] ?? 0;\n"
  "    Bool b = [[raw at:0] contains:\"7\"];\n"
  "    Int l = [[raw at:1] length];\n"
  "    Int k = [[ys at:0] toInt] ?? 0;\n"
  "    Int n = [nums at:1] + 1;\n"
  "} }\n",
  [("compiled", compiled_ok),
   ("the String send routes through the String helper", has(r'yeet_string_contains')),
   ("the Int element adds through the checked helper", has(r'yeet_int_add\('))],
  compile=True, raw=True)

t("Element inference — an (Array#String) / (Map#Int) PARAMETER is typed like a local",
  "class App {\n"
  "  + (Int) first:(Array#String)a { return [[a at:0] toInt] ?? 0; }\n"
  "  + (Int) look:(Map#Int)m { return [m get:\"k\"] ?? -1; }\n"
  "  + (void) main { Array#String xs = @[\"4\"]; Int x = [App first:xs]; }\n"
  "}\n",
  [("compiled", compiled_ok)],
  compile=True, raw=True)

t("Element inference — a send on an element of a plain (Array) parameter is a Yeet error with both ways out",
  "class App {\n  + (Int) first:(Array)a { return [[a at:0] toInt] ?? 0; }\n  + (void) main { }\n}\n",
  [("rejected", rejects_with("'toInt' is sent on an element of a, but a's element type is not known", "Array#String a", "String s = [a at:i]"))],
  compile=False, raw=True)

t("Element inference — a send that an OBJECT type also answers is not rejected: the element may be an object (pointer dispatch is right for it)",
  "import Yeet.Foundation.Data: DataTree;\n"
  "class App {\n  + (String) first:(Array)kids { return [[kids at:0] stringValue] ?? \"\"; }\n  + (void) main { }\n}\n",
  [("compiled", compiled_ok)],
  compile=True, raw=True)

t("Element inference — the typed-local workaround compiles on a plain Array parameter",
  "class App {\n  + (Int) len:(Array)a { String s = [a at:0]; return [s length]; }\n  + (void) main { }\n}\n",
  [("compiled", compiled_ok)],
  compile=True, raw=True)

# ── Homelane H11: the home check on a native `handle` ──
# A non-`service` member of a `handle` type (its manifest `lane_kind`) is reached through
# rt::yeet_home_check — one load, one compare, a LaneException off-home. A `service` member
# (Socket writeString:/close, the counters: `/// @lane service`), a `service` type, a `data` or
# `record` type, and a program with no lanes at all are untouched. A handle captured into a
# `background` body is adopted by that body's lane on entry (H9, bundle-1 form).
H11_PROG = (
    "import Yeet.Net.Sockets: Socket;\n"
    "import Yeet.Foundation.ControlBus: ControlBus;\n"
    "import Yeet.Foundation.Data: DataTree;\n"
    "import Yeet.Foundation.Logging: Logger;\n"
    "class App {\n"
    "    + (void) main {\n"
    "        Socket s = [Socket connect:\"localhost\" port:9099 timeoutMs:0];\n"
    "        {BODY}\n"
    "    }\n"
    "}\n"
)
def _h11(body):
    return H11_PROG.replace("{BODY}", body)

t("H11 — a non-service send on a handle goes through yeet_home_check, naming member and type",
  _h11("String line = [s readLine];"),
  [("compiled", compiled_ok),
   ("the receiver is wrapped", has(r'yeet_home_check\(s, "readLine", "Socket"\)->readLine\(\)'))],
  compile=False, raw=True)

t("H11 — a query on a handle is checked too (its name, no dot, in the member name)",
  _h11("Int fd = [s rawFd];"),
  [("compiled", compiled_ok),
   ("the read is wrapped", has(r'yeet_home_check\(s, "rawFd", "Socket"\)->rawFd\(\)'))],
  compile=False, raw=True)

t("H11 — a `service` member of a handle is NOT checked (Socket writeString:/close, the counters — §6.1)",
  _h11("[s writeString:\"x\"]; [s close]; Int p = [s outboundPending];"),
  [("compiled", compiled_ok),
   ("no check on the service members", hasnt(r'yeet_home_check\(s, "(writeString:|close|\.outboundPending)"')),
   ("the sends emit plain", all_of(has(r's->writeString\('), has(r's->close\(\)')))],
  compile=False, raw=True)

t("H11 — a registration member (onReadable:, the owner-bound closure path) is checked",
  _h11("[s onReadable:@(Bytes)b with:<> do:{ Int n = [b count]; }];"),
  [("compiled", compiled_ok),
   ("the bound receiver is the checked one", has(r'yeet_home_check\(s, "onReadable:", "Socket"\)'))],
  compile=False, raw=True)

t("H11 — a `service` type (Logger) and a `data` type (DataTree) are not home-checked (bundle 3's trampoline owns data)",
  _h11("Logger lg = [Logger initWithName:\"t\" outputStream:[Console stdout]]; [lg info:\"m\"];\n"
       "        DataTree d = [DataTree init]; [d setInt:\"n\" to:1];"),
  [("compiled", compiled_ok),
   ("no check on either", hasnt(r'yeet_home_check\((lg|d),'))],
  compile=False, raw=True)

t("H11 — a program with no lanes (no reactor, no bus, no serialized class) compiles byte-identical: no check, no adopt",
  "import Yeet.Foundation.OS: File;\n"
  "class App {\n"
  "    + (void) main {\n"
  "        File f = [File open:\"/dev/null\"];\n"
  "        [f close];\n"
  "    }\n"
  "}\n",
  [("compiled", compiled_ok),
   ("nothing emitted", hasnt(r'yeet_home_check|yeet_adopt_handle'))],
  compile=False, raw=True)

# an inheritance cycle used to loop forever in the superclass walk.
# It is now a clean CodeGenError (and must not hang — the harness runs with a timeout).
def _rejects_cycle(ok, cpp, err):
    e = err or ""
    if ok:
        return "expected a compile error for an inheritance cycle, got ok=True"
    if "inheritance cycle" not in e:
        return f"error does not name the cycle: {e[:200]}"
    return True

t("inheritance — a class that is its own superclass is a clean error, not a hang",
  "class A : A {\n}\n" + app("        [[Console stdout] writeLine:\"x\"];\n"),
  [("A : A rejected", _rejects_cycle)],
  compile=False)

t("inheritance — a two-class cycle (A : B, B : A) is a clean error, not a hang",
  "class A : B {\n}\nclass B : A {\n}\n" + app("        [[Console stdout] writeLine:\"x\"];\n"),
  [("A : B : A rejected", _rejects_cycle)],
  compile=False)

# P2-12: YeetTest is defined only in a `yeet test` build (Testing.yeet). Extending it in an
# ordinary program used to leak g++ "expected class-name"; it is now a clean Yeet diagnostic.
def _rejects_yeettest_outside_test(ok, cpp, err):
    e = err or ""
    if ok:
        return "expected a diagnostic for YeetTest outside a test, got ok=True"
    if "yeet test" not in e:
        return f"error does not point at the test harness: {e[:200]}"
    return True

t("YeetTest — extending it in an ordinary build is a Yeet diagnostic, not a g++ leak (P2-12)",
  "import Yeet.Testing: YeetTest;\n"
  "class Foo : YeetTest {\n    - (void) testThing { [self assert:true message:\"x\"]; }\n}\n"
  "class App {\n    + (void) main { [[Console stdout] writeLine:\"x\"]; }\n}\n",
  [("YeetTest-outside-test rejected", _rejects_yeettest_outside_test)],
  compile=False, raw=True)

t("inheritance — a valid deep chain (C : B : A) still compiles",
  "class A {\n    Int x;\n    - init { self.x = 1; }\n}\nclass B : A {\n}\n"
  "class C : B {\n    Int y;\n    - init { [super init]; self.y = 2; }\n}\n"
  + app("        C c = [C init];\n        [[Console stdout] writeLine:[(c.x + c.y) toString]];\n"),
  [("emits", compiled_ok)])

# a user identifier in the generated `_yeet…` namespace, or named
# like a std typedef, used to collide with emitted code. They are now pushed out of the
# reserved space (renamed with a trailing `_`), so the program compiles and is correct.
t("name hygiene — a local named `_yeet_i` does not collide with the generated loop counter",
  app("        Int _yeet_i = 2;\n        repeat 2 {\n            _yeet_i = _yeet_i + 10;\n        }\n"
      "        [[Console stdout] writeLine:[_yeet_i toString]];\n"),
  [("emits", compiled_ok),
   ("the user's name is renamed out of the reserved space", has(r'_yeet_i_')),
   ("the generated counter is still present", has(r'_yeet_i\b'))])

t("name hygiene — locals named like std typedefs (int64_t, size_t) compile",
  app("        Int int64_t = 4;\n        Int size_t = 3;\n"
      "        [[Console stdout] writeLine:[(int64_t + size_t) toString]];\n"),
  [("emits", compiled_ok),
   ("int64_t renamed", has(r'int64_t_'))])

# made stricter : a
# non-optional reference property of a class with NO initialiser is null in every new object
# — the implicit `init` assigns nothing — so it is a compile error unless it has a default,
# is optional, or is weak. Before, it was refused only when nothing anywhere assigned it and
# something read it; "assigned by a factory or a setup method" compiled, and the property's
# type said "never null" about a field that was null until that method ran.
def _rejects_uninitialised(ok, cpp, err):
    e = err or ""
    if ok:
        return "expected a compile error for a reference property no initialiser assigns, got ok=True"
    if "has no initialiser" not in e or "non-optional reference property" not in e:
        return f"error does not say the class has no initialiser to assign it: {e[:200]}"
    return True

t("N1 — a non-optional ref property of a class with no initialiser is an error",
  "class Node { Int x; Node next; }\n"
  + app("        Node n = [Node init];\n        [[Console stdout] writeLine:[n.next.x toString]];\n"),
  [("rejected", _rejects_uninitialised)],
  compile=False)

t("N1 — … also when a factory assigns it afterwards (the type would still lie in between)",
  "class Bag { Int v; - init { self.v = 1; } }\n"
  "class Box { Bag bag;\n    + (Box) make { Box b = [Box init]; b.bag = [Bag init]; return b; }\n"
  "    - (Int) peek { return self.bag.v; } }\n"
  + app("        Box b = [Box make];\n        [[Console stdout] writeLine:[[b peek] toString]];\n"),
  [("rejected", _rejects_uninitialised)],
  compile=False)

t("N1 — … and when nothing reads it",
  "class Box { Box spare; Int v = 0; }\n"
  + app("        Box b = [Box init];\n        [[Console stdout] writeLine:[b.v toString]];\n"),
  [("rejected", _rejects_uninitialised)],
  compile=False)

t("N1 — the three ways to say what is meant compile: a default, an initialiser, an optional",
  "class Bag { Int v; - init { self.v = 1; } }\n"
  "class WithDefault { Bag bag = [Bag init]; - (Int) peek { return self.bag.v; } }\n"
  "class WithInit { Bag bag; - initWith:(Bag)b { self.bag = b; } - (Int) peek { return self.bag.v; } }\n"
  "class WithOptional { Bag? bag; Box? spare; - (Int) peek { return [?self.bag v] ?? 0; } }\n"
  "class Box { Int v = 0; }\n"
  + app("        WithDefault a = [WithDefault init];\n        WithInit b = [WithInit initWith:[Bag init]];\n"
        "        WithOptional c = [WithOptional init];\n"
        "        [[Console stdout] writeLine:[([a peek] + [b peek] + [c peek]) toString]];\n"),
  [("emits", compiled_ok)])

# getOrDefault:default:null on a Map of a non-optional reference type.
def _rejects_god_null(ok, cpp, err):
    e = err or ""
    if ok:
        return "expected a compile error for getOrDefault default:null, got ok=True"
    if "getOrDefault" not in e or "null default" not in e:
        return f"error does not explain the null default: {e[:200]}"
    return True

t("#11b — getOrDefault:default:null on a Map of a non-optional class is rejected",
  "class A { Int x; - init { self.x = 5; } }\n"
  + app("        Map#A m = [Map initWithKeys:String withValues:A];\n"
        "        A a = [m getOrDefault:\"k\" default:null];\n"
        "        [[Console stdout] writeLine:[a.x toString]];\n"),
  [("null default on a ref-valued map rejected", _rejects_god_null)],
  compile=False)

t("#11b — getOrDefault:default: with a real default (value map) compiles",
  app("        Map#Int m = [Map initWithKeys:String withValues:Int];\n"
      "        Int n = [m getOrDefault:\"k\" default:0];\n"
      "        [[Console stdout] writeLine:[n toString]];\n"),
  [("emits", compiled_ok)])

# ── Class constants of an immutable class ───────────────────────
# `const RGB RED = [RGB initWithR:…];` where every property of RGB is readonly:
# one shared object behind a build-on-first-use accessor, not a field of each
# instance. A const of a class with a mutable property stays a per-instance field.

_OCC_RGB = ("class RGB {\n    readonly Int r;\n    - initWithR:(Int)r { self.r = r; }\n"
            "    - (Int) twice { return self.r * 2; }\n}\n")

def _occ_shared(ok, cpp, err):
    if not ok:
        return f"did not transpile: {(err or '')[:300]}"
    if "RGB>& RED();" not in cpp:
        return "no static accessor declared for RED"
    if "_yeet_const = new" not in cpp:
        return "RED is not built on first use"
    if "Palette::RED()" not in cpp:
        return "a read of Palette.RED does not go through the accessor"
    if "this->RED" in cpp or "->RED," in cpp:
        return "RED is still read as an instance field somewhere"
    return True

t("class const — a const of an immutable class is one shared object behind an accessor",
  _OCC_RGB
  + "class Palette {\n    const RGB RED = [RGB initWithR:255];\n"
    "    - (Int) viaSelf { return self.RED.r; }\n}\n"
  + app("        const p = [Palette init];\n"
        "        Int a = Palette.RED.r + [Palette.RED twice] + [p viaSelf] + p.RED.r;\n"
        "        [[Console stdout] writeLine:[a toString]];\n"),
  [("shared, lazily built, read through the accessor", _occ_shared)])

def _occ_per_instance(ok, cpp, err):
    if not ok:
        return f"did not transpile: {(err or '')[:300]}"
    if "_yeet_const" in cpp or "Ink>& accent();" in cpp:
        return "a const of a mutable class was promoted to a class constant"
    return True

t("class const — a const of a class with a mutable property stays a per-instance field",
  "class Ink {\n    Int v = 3;\n}\n"
  "class Palette {\n    const Ink accent = [Ink init];\n}\n"
  + app("        const p = [Palette init];\n"
        "        [[Console stdout] writeLine:[p.accent.v toString]];\n"),
  [("not shared", _occ_per_instance)])

t("class const — a const whose value is computed from self stays a per-instance field",
  _OCC_RGB
  + "class Palette {\n    Int base = 4;\n    const RGB mine = [RGB initWithR:self.base];\n}\n"
  + app("        const p = [Palette init];\n"
        "        [[Console stdout] writeLine:[p.mine.r toString]];\n"),
  [("not shared", lambda ok, cpp, err: True if ok and "_yeet_const" not in cpp
     else f"promoted or failed: {(err or '')[:200]}")])

# ── Immutable value classes are lane-free ───────────────────────
# A class whose whole hierarchy holds only readonly/const state (and holds some)
# carries no home-lane machinery: no home word, no trampolines. Anything else —
# one ordinary property, a readonly collection, a mutable subclass, or no stored
# state at all — keeps it.

def _lane_free(cls):
    def check(ok, cpp, err):
        if not ok:
            return f"did not transpile: {(err or '')[:300]}"
        body = cpp.split(f"class {cls} ", 1)
        if len(body) < 2:
            return f"class {cls} not emitted"
        decl = body[1].split("\n};", 1)[0]
        if "_yeet_home_lane" in decl:
            return f"{cls} still declares a home lane"
        if f"{cls}::_twice_hop" in cpp:
            return f"{cls} still has a hop trampoline"
        return True
    return check

def _homed(cls):
    def check(ok, cpp, err):
        if not ok:
            return f"did not transpile: {(err or '')[:300]}"
        body = cpp.split(f"class {cls} ", 1)
        if len(body) < 2:
            return f"class {cls} not emitted"
        decl = body[1].split("\n};", 1)[0]
        if "_yeet_home_lane" not in decl:
            return f"{cls} lost its home lane"
        return True
    return check

_LF_USE = app("        [[Console stdout] writeLine:\"x\"];\n")

t("lane-free — an immutable value class carries no home lane and no trampolines",
  "class Shade {\n    readonly Int r;\n    - initWithR:(Int)r { self.r = r; }\n"
  "    - (Int) twice { return self.r * 2; }\n}\n" + _LF_USE,
  [("no home word, no hop", _lane_free("Shade"))])

t("lane-free — a class with one ordinary property keeps its home lane",
  "class Shade {\n    readonly Int r;\n    Int uses = 0;\n    - initWithR:(Int)r { self.r = r; }\n"
  "    - (Int) twice { return self.r * 2; }\n}\n" + _LF_USE,
  [("homed", _homed("Shade"))])

t("lane-free — a class holding a readonly collection keeps its home lane",
  "class Shade {\n    readonly Array#Int xs;\n    - init { self.xs = @[1]; }\n"
  "    - (Int) twice { return 2; }\n}\n" + _LF_USE,
  [("homed", _homed("Shade"))])

t("lane-free — a class with no stored state keeps its home lane",
  "class Shade {\n    const Int LIMIT = 4;\n    - (Int) twice { return 2; }\n}\n" + _LF_USE,
  [("homed", _homed("Shade"))])

t("lane-free — a hierarchy with a mutable subclass is homed as a whole",
  "class Shade {\n    readonly Int r;\n    - initWithR:(Int)r { self.r = r; }\n"
  "    - (Int) twice { return self.r * 2; }\n}\n"
  "class Tint : Shade {\n    Int alpha = 1;\n    - initWithR:(Int)r { [super initWithR:r]; }\n}\n" + _LF_USE,
  [("the root is homed", _homed("Shade"))])

t("lane-free — an immutable hierarchy is lane-free as a whole",
  "class Shade {\n    readonly Int r;\n    - initWithR:(Int)r { self.r = r; }\n"
  "    - (Int) twice { return self.r * 2; }\n}\n"
  "class Tint : Shade {\n    readonly Int alpha;\n"
  "    - initWithR:(Int)r { [super initWithR:r]; self.alpha = 1; }\n"
  "    - (Int) more { return self.alpha + self.r; }\n}\n" + _LF_USE,
  [("the root has no home word", _lane_free("Shade")),
   ("no trampoline on the subclass", lambda ok, cpp, err: True if ok and "Tint::_more_hop" not in cpp
     else "Tint still has a hop trampoline")])

# ── Summary ───────────────────────────────────────────────────────────────────

raise SystemExit(R.finish())
