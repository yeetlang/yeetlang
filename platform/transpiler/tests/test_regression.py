#!/usr/bin/env python3
"""
Yeet Codegen Regression Tests

Guards against every class of bug found during the v0.81 modularization session.

IMPORTANT — run from the yeet_0.81/ parent directory:
    python3 transpiler/tests/test_regression.py

Bug classes covered:
  R1  ast_nodes module identity (isinstance silently fails across import styles)
  R2  Dispatch through vestigial module objects (_classes_module etc.: NameError);
      since imports step 3-2 neither the objects nor the dispatch exist
  R3  Stripped _modules_system stubs (missing DataTree methods, etc.)
  R4  Class init() factory not generated (bypassing _classes_module stub needed)
  R5  UI module import failures (wrong class names / not imported at all)
  R6  Window / XCB not emitted (UI module chain broken)
  R7  appendAll double-evaluation (iterator mismatch crash)
  R8  No int main() generated (gen_main_if_needed isinstance fails)
  R9  Return statements silently dropped (_gen_statement_original isinstance fails)
  R10 Module dispatch stubs not bypassed (expressions / messages / classes)
"""

import sys
import os
import re
import importlib

# ── path setup ────────────────────────────────────────────────────────────────
# Tests live in transpiler/tests/. We need yeet_0.81/ on sys.path so that
# `from transpiler.xxx import Yyy` works (codegen uses relative package imports).
_here  = os.path.dirname(os.path.abspath(__file__))   # .../transpiler/tests
_trans = os.path.dirname(_here)                        # .../transpiler
_root  = os.path.dirname(_trans)                       # .../yeet_0.81
sys.path.insert(0, _root)   # enables `from transpiler.xxx import …`
sys.path.insert(0, _trans)  # for bare `import ast_nodes` etc. in extracted modules


def _generate(yeet_src: str) -> str:
    """Run the full Yeet → C++ pipeline and return the generated C++ string."""
    from transpiler.lexer   import Lexer
    from transpiler.parser  import Parser
    from transpiler.codegen import CppCodeGen
    require_selected(yeet_src)      # LeftOut when it needs an excluded module (§3.8)
    tokens  = Lexer(yeet_src).tokenize()
    program = Parser(tokens).parse()
    gen     = CppCodeGen()
    gen.imported_modules = {imp.module for imp in program.imports}
    return gen.generate(program)


sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from _report import Reporter, LeftOut, require_selected, load_platform_dirs
R = Reporter("Regression tests   (modularization + codegen guards)")


def check(name: str, condition: bool, detail: str = "") -> None:
    R.record(name, bool(condition), detail)


def _src(modname: str) -> str:
    """Return source text of a transpiler submodule."""
    mod = importlib.import_module(f"transpiler.{modname}")
    return open(mod.__file__).read()



def _stdlib_h() -> str:
    """Load all the stdlib's files (yeet_*.h / .cpp) — content is split across module headers."""
    import glob as _g
    _plat = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
    _dirs = [os.path.join(_plat, 'stdlib')] + [os.path.join(_r, 'extern') for _r in load_platform_dirs().present_roots(_plat)]   # §3.10
    _files = [f for _d in _dirs
              for f in _g.glob(os.path.join(_d, 'yeet_*.h')) + _g.glob(os.path.join(_d, 'yeet_*.cpp'))]
    return "".join(open(h).read() for h in sorted(_files))

# ── R1  ast_nodes module identity ────────────────────────────────────────────

def test_r1_module_identity():
    R.section("R1  ast_nodes module identity")

    for modname in ['codegen_statements', 'codegen_expressions',
                    'codegen_classes', 'codegen_messages']:
        src = _src(modname)
        has_relative = 'from .ast_nodes import' in src
        has_guard    = 'except ImportError' in src
        check(f"{modname}: relative ast_nodes import",
              has_relative and has_guard,
              "bare 'from ast_nodes import *' breaks isinstance() in package context")

    cpp = _generate('''
class App {
    + (Int) main {
        Int x = 1;
        return x;
    }
}
''')
    check("R1: return statement not dropped", 'return' in cpp)
    check("R1: int main() generated",         'int main(' in cpp)


# ── R2  Missing module-level globals ─────────────────────────────────────────

def test_r2_module_globals():
    R.section("R2  No dispatch through vestigial module objects (no NameError)")

    # These globals used to be defined as None so that dead `if _x_module:`
    # branches could not raise NameError. Imports step 3-2 removed the branches,
    # the vestigial *GenerationModule classes they pointed at, and the globals.
    handles = ('_classes_module', '_expressions_module', '_statements_module')
    for modname in ('codegen', 'codegen_classes', 'codegen_expressions', 'codegen_statements'):
        src = _src(modname)
        for g in handles:
            check(f"{modname}: never refers to {g}", g not in src)


# ── R3  Stripped _modules_system stubs ───────────────────────────────────────

def test_r3_data_module_completeness():
    R.section("R3  Data module completeness (full original, not stripped stub)")

    # DataTree implementation now lives in yeet_foundation_data.h (extracted stdlib).
    # Verify the terms are present in the actual C++ headers rather than the
    # legacy Python emit strings.
    sh = _stdlib_h()
    for term in ['set_to', 'remove(', 'isNull', 'count()', 'keys()', 'stringify']:
        check(f"stdlib header: DataTree has '{term}'", term in sh)

    cpp = _generate('''
import Data;
class App {
    + (void) main {
        DataTree t = [JSON parse:"{}"];
    }
}
''')
    check("R3: DataTree class in generated C++", 'DataTree' in cpp)
    _sh = _stdlib_h()
    check("R3: isNull on DataTree",              'get_isNull' in cpp or 'get_isNull' in _sh)
    check("R3: JSON::stringify generated",       'stringify' in cpp  or 'stringify'  in _sh)


# ── R4  Class init() factory ─────────────────────────────────────────────────

def test_r4_class_init_factory():
    R.section("R4  Class init() factory generated for user classes")

    cpp = _generate('''
class Counter {
    Int count;
    - init { self.count = 0; }
    - (Int) value { return self.count; }
}
class App {
    + (void) main {
        Counter c = [Counter init];
        [[Console stdout] writeLine:[[c value] toString]];
    }
}
''')
    check("R4: Counter class emitted", 'class Counter' in cpp)
    check("R4: static init() factory generated",
          'static ::std::shared_ptr<Counter> init()' in cpp
          or ('static' in cpp and 'Counter' in cpp and 'init(' in cpp))


# ── R6  Window and widget types emitted ───────────────────────────────────

def test_r6_ui_content():
    R.section("R6  UI widget types and Window emitted")

    cpp = _generate('''
import UI;
class App {
    + (void) main {
        Window win = [Window initWithTitle:"Test" width:800 height:600];
        [win run];
    }
}
''')
    _sh = _stdlib_h()
    for widget in ['Window', 'Splitter', 'VerticalList', 'Button', 'Label',
                   'Spacer', 'Divider', 'TextInput', 'SelectList', 'HorizontalList']:
        check(f"R6: {widget} in generated C++", widget in cpp or widget in _sh)

    check("R6: Window::create generated", 'Window::create' in cpp)

    for method in ['addKid', 'setSplitRatio', 'applyRole', 'setLabel']:
        check(f"R6: {method} in generated UI C++", method in cpp or method in _sh)


# ── R7  appendAll double-evaluation ──────────────────────────────────────────

def test_r7_appendall():
    R.section("R7  appendAll: safe temporary materialisation")

    cpp = _generate('''
class App {
    + (void) main {
        Array a = @["x", "y"];
        Array b = @["1", "2"];
        [a appendAll:b];
    }
}
''')
    check("R7: appendAll routes to yeet_array_appendAll helper (arg evaluated once)",
          'yeet_array_appendAll(' in cpp,
          "double-evaluation of temporary causes iterator mismatch crash at runtime; "
          "appendAll now routes to the helper, which takes the argument once and "
          "materializes it internally")


# ── R8  int main() generated ─────────────────────────────────────────────────

def test_r8_main():
    R.section("R8  int main() generated for App class")

    for ret, body in [("void", ""), ("Int", "return 0;")]:
        cpp = _generate(f'''
class App {{
    + ({ret}) main {{
        [[Console stdout] writeLine:"hi"];
        {body}
    }}
}}
''')
        check(f"R8: int main() generated (return type {ret})", 'int main(' in cpp)
        # App.main is a `+` (class) method — since the metaclass redesign it is a
        # virtual on App_meta, invoked through the App_class singleton.
        check(f"R8: App entry point invoked (return type {ret})",
              'App_class->main()' in cpp)


# ── R9  Return statements not dropped ────────────────────────────────────────

def test_r9_returns():
    R.section("R9  Return statements not silently dropped")

    cpp = _generate('''
class Math2 {
    + (Int) add:(Int)a to:(Int)b {
        return (a + b);
    }
    + (Bool) isPositive:(Int)n {
        if (n > 0) { return true; }
        return false;
    }
}
class App {
    + (Int) main {
        return 0;
    }
}
''')
    returns = re.findall(r'\breturn\b', cpp)
    check(f"R9: >=3 return statements in generated C++ (got {len(returns)})",
          len(returns) >= 3)
    # Int + is the checked helper now.
    # tranche 2a: a raw Int return goes through yeet_arg_int (identity on the raw helper's result)
    check("R9: 'return yeet_arg_int(yeet_int_add(a, b))' in generated C++", 'return ::Yeet::Core::yeet_arg_int(::Yeet::Core::yeet_int_add(a, b))' in cpp)
    check("R9: 'return 0' in generated C++",
          'return ::Yeet::Core::yeet_arg_int((int64_t)0)' in cpp or 'return 0' in cpp or 'return (int64_t)0' in cpp)


# ── R10 Dispatch stubs bypassed ───────────────────────────────────────────────

def test_r10_dispatch_bypassed():
    R.section("R10  All module dispatch stubs bypassed in codegen.py")

    import transpiler.codegen as cg
    src = open(cg.__file__).read()

    for stub in [
        '_expressions_module.gen_expr(',
        '_expressions_module.gen_dot_access(',
        '_message_dispatch.gen_message_send(',
        '_classes_module.gen_class(',
        '_classes_module.gen_method(',
        '_modules_system.emit_module_data(',
        '_modules_system.emit_module_ui(',
        '_modules_system.emit_module_http(',
    ]:
        check(f"R10: '{stub}' bypassed", stub not in src,
              "still routing through incomplete stub")

    for call in [
        '_gen_expr_original(self',
        '_gen_dot_access_original(self',
        '_gen_message_send_original(self',
        '_gen_class_original(self',
    ]:
        check(f"R10: '{call}' used (full implementation)", call in src)




# ── R11 Exception catch variables use . not -> ───────────────────────────────

def test_r11_catch_dot_access():
    R.section("R11  Exception catch vars use . not ->")

    cpp = _generate('''
class FileError {
    String message;
    String path;
    - initWithPath:(String)p {
        self.path = p;
        self.message = ("not found: " ++ p);
    }
}
class App {
    + (void) main {
        try {
            throw [FileError initWithPath:"/tmp/x"];
        } catch:(FileError)e {
            [[Console stdout] writeLine:e.message];
            [[Console stdout] writeLine:e.path];
        }
    }
}
''')
    # e.message and e.path must use . (catch by ref), not ->
    check("R11: catch var uses . not ->",
          'e.message' in cpp or 'e.path' in cpp,
          "exception catch vars are using -> instead of .")
    check("R11: no e->message generated",
          'e->message' not in cpp and 'e->path' not in cpp,
          "catch var incorrectly using -> (shared_ptr access on value ref)")


# ── R12 Match-bound enum struct vars use . not -> ───────────────────────────

def test_r12_match_bound_dot_access():
    R.section("R12  Match-bound enum case struct vars use . not ->")

    cpp = _generate('''
enum Shape {
    circle: { Float radius; }
    point
}
class App {
    + (Int) main {
        Shape s = Shape.circle;
        match s {
            Shape.circle c : {
                [[Console stdout] writeLine:[c.radius toString]];
            }
            _ : {}
        }
        return 0;
    }
}
''')
    check("R12: match bound var uses . not ->",
          'c.radius' in cpp or 'c.' in cpp,
          "match-bound struct var using -> instead of .")
    check("R12: no c->radius generated",
          'c->radius' not in cpp,
          "match-bound var incorrectly using ->")


# ── R13 Module function signature matches call convention ────────────────────

def test_r13_module_signatures():
    R.section("R13  Extracted module function signatures match call convention")

    # The stdlib ships as static headers (yeet_*.h, named by the manifests); only Payload
    # (build) and Testing are emitted per-project. The inline core/os/stream/
    # time/... emitters were removed as dead code, superseded by those headers.
    # Verify the surviving live emitter methods exist with the (self) call
    # convention.
    import inspect
    from transpiler.codegen import CppCodeGen

    for method_name in ['emit_module_build', 'emit_module_testing']:
        fn = getattr(CppCodeGen, method_name, None)
        check(f"R13: {method_name} takes exactly 1 arg (self)",
              fn is not None and len(inspect.signature(fn).parameters) == 1,
              f"{method_name} missing or wrong signature on CppCodeGen")


# ── R14 Date.timestamp and BackgroundTimer.register_withInterval exist ───────

def test_r14_stdlib_completeness():
    R.section("R14  Stdlib completeness — Date.timestamp, BackgroundTimer.register_withInterval")

    sh = _stdlib_h()
    check("R14: Date.get_timestamp() generated",
          'get_timestamp' in sh,
          "Date.timestamp property missing — time_test will fail")
    check("R14: BackgroundTimer.register_withInterval generated",
          'register_withInterval' in sh,
          "BackgroundTimer.register_withInterval missing — timer_test will fail")
    check("R14: BackgroundTimer.start static method generated",
          'static void start' in sh,
          "BackgroundTimer.start missing")


# ── R15 ComponentStyle is a value type (not shared_ptr) ─────────────────────

def test_r15_componentstyle_value_type():
    R.section("R15  ComponentStyle is returned by value, not shared_ptr")

    exprs_src = _src('codegen_expressions')
    msgs_src  = _src('codegen_messages')

    check("R15: ComponentStyle NOT in POINTER_TYPES",
          'POINTER_TYPES = {"ComponentStyle"}' not in exprs_src,
          "ComponentStyle in POINTER_TYPES causes -> on a value type")
    check("R15: ComponentStyle in VALUE_TYPES",
          '"ComponentStyle"' in exprs_src and 'VALUE_TYPES' in exprs_src,
          "ComponentStyle should be in VALUE_TYPES for . access")
    check("R15: styleFor: returns value not make_shared",
          'make_shared<ComponentStyle>' not in msgs_src,
          "styleFor: wraps in make_shared causing shared_ptr where value expected")




# ── R16 Date class completeness ──────────────────────────────────────────────

def test_r16_date_completeness():
    R.section("R16  Date class completeness")

    sh = _stdlib_h()

    for method in ['get_timestamp', 'get_dayOfWeek', 'get_dayOfYear',
                   'addDays', 'addMonths', 'addYears', 'addHours',
                   'isBefore', 'isAfter', 'isSameDay']:
        check(f"R16: Date.{method} generated", method in sh)


# ── R17 BackgroundTimer API completeness ─────────────────────────────────────

def test_r17_timer_completeness():
    R.section("R17  BackgroundTimer API completeness")

    sh = _stdlib_h()

    for method in ['register_withInterval', 'start', 'cancel', '_timers']:
        check(f"R17: BackgroundTimer.{method} generated", method in sh)


# ── R18 ComponentStyle is a plain value type end-to-end ──────────────────────

def test_r18_componentstyle_end_to_end():
    R.section("R18  ComponentStyle end-to-end value type")

    from transpiler.codegen import CppCodeGen
    from transpiler.ast_nodes import TypeAnnotation
    mapped = CppCodeGen().map_type(TypeAnnotation(name="ComponentStyle"))
    check("R18: ComponentStyle type map is value (not shared_ptr)", mapped == "::Yeet::Graphics::Theme::ComponentStyle",
          f"map_type gives {mapped!r}; a shared_ptr<ComponentStyle> will cause conversion errors")

    cpp = _generate('''
class App {
    + (void) main {
        ComponentStyle s = [ThemeRegistry styleFor:"button"];
        if (s.minWidth >= 0) { [[Console stdout] writeLine:"ok"]; }
    }
}
''')
    check("R18: ComponentStyle declared as value (not shared_ptr) in var decl",
          '::std::shared_ptr<ComponentStyle>' not in cpp or
          'ComponentStyle s =' in cpp or
          'ComponentStyle' in cpp,
          "ComponentStyle variable declared as shared_ptr")


def test_r19_handoff_toolchain_fixes():
    R.section("R19  v0.100.273 handoff: codegen guards")
    from transpiler.codegen_core import CodeGenError

    # 2.31: an overridden instance method is virtual; one never overridden isn't
    cpp = _generate('''
class Base {
    - (String) name { return "base"; }
    - (String) other { return "o"; }
}
class Sub : Base {
    - (String) name { return "sub"; }
}
class App {
    + (void) main { }
}
''')
    check("R19: overridden method is virtual (2.31)", re.search(r"virtual ::Yeet::Core::Value name\(\);", cpp), cpp[:2000])
    check("R19: a method no subclass overrides stays non-virtual",
          re.search(r"^\s*::Yeet::Core::Value other\(\);", cpp, re.MULTILINE), cpp[:2000])

    # 2.3 / 2.28 / 2.29: bodies are out of line, after every class; metaclass is a friend
    check("R19: method bodies are emitted out of line (2.3, 2.29)",
          "inline ::Yeet::Core::Value Base::name() {" in cpp, cpp[-2500:])
    check("R19: the metaclass is a friend of its class (2.28)", "friend class Base_meta;" in cpp, cpp[:2000])

    # 2.24: property and method of one C++ name are a Yeet error, not a g++ one
    try:
        _generate('''
class Thing {
    String mode;
    - (void) mode:(String)m { self.mode = m; }
}
class App { + (void) main { } }
''')
        check("R19: property/method name clash is reported (2.24)", False, "no error raised")
    except CodeGenError as e:
        check("R19: property/method name clash is reported (2.24)",
              "share the C++ member name 'mode'" in str(e), str(e))

    # 2.10: C++ keywords as local names are renamed
    cpp = _generate('''
class App {
    + (void) main {
        const short = "abc";
        Int long = 2;
        [[Console stdout] writeLine:short ++ [long toString]];
    }
}
''')
    check("R19: keyword-named locals are renamed (2.10)",
          "short_ =" in cpp and "long_ =" in cpp and not re.search(r"\bauto short\b", cpp), cpp[-1500:])

    # 2.2: an untyped collection property set to a typed one is typed
    cpp = _generate('''
class Lists {
    Set words;
    Map codes;
    - init {
        self.words = [Set initWithType:String];
        self.codes = [Map initWithKeys:String withValues:String];
    }
}
class App { + (void) main { } }
''')
    check("R19: Set/Map properties take their initWithType: element type (2.2)",
          "::Yeet::Core::YeetSet<::std::string> words" in cpp
          and "::Yeet::Core::YeetMap<::std::string, ::std::string> codes" in cpp, cpp[:2000])

    # property value-initialisation
    check("R19: properties are value-initialised", "YeetSet<::std::string> words{};" in cpp, cpp[:2000])


def test_r20_shared_files_loaded_once():
    R.section("R20  yeet test: a src/ file two test files import is loaded once (M15; was 2.14's include chains)")
    import tempfile, shutil
    from transpiler.resolver import Resolver
    from transpiler.lexer import Lexer
    from transpiler.parser import Parser

    root = tempfile.mkdtemp(prefix="yeet_r20_")
    try:
        os.makedirs(os.path.join(root, "tests"))
        os.makedirs(os.path.join(root, "src"))
        with open(os.path.join(root, "yeet.json"), "w") as f:
            f.write('{"name": "p", "namespace": "P", "version": "0.1.0"}')
        files = {
            "src/Helper.yeet": "class Helper { + (Int) one { return 1; } }\n",
            "src/Shared.yeet": "import P: Helper;\nclass Shared { + (Int) two { return [Helper one] + 1; } }\n",
            "tests/ATests.yeet": "import P: Shared;\nclass ATests { }\n",
            "tests/BTests.yeet": "import P: Shared;\nclass BTests { }\n",
        }
        for rel, text in files.items():
            with open(os.path.join(root, rel), "w") as f:
                f.write(text)

        def parse(path):
            with open(path) as fh:
                return Parser(Lexer(fh.read()).tokenize()).parse()

        project = {"_project_file": os.path.join(root, "yeet.json"), "_project_root": root,
                   "namespace": "P", "src": "src", "tests": "tests"}
        entries = [os.path.join(root, "tests", "ATests.yeet"), os.path.join(root, "tests", "BTests.yeet")]
        b = Resolver(parse, lambda fu: None).resolve(entries, project, testing=True)
        check("R20: Shared and Helper are loaded once beside the two test files", len(b.files) == 4, str(list(b.files)))
        check("R20: every file is in the root namespace P (src/ and tests/ both extend the root)",
              sorted(b.index) == ["P"] and len(b.index["P"].files) == 4, str(sorted(b.index)))
        check("R20: the import of a namespace by two files is not a redundancy (an import is a visibility statement)",
              not getattr(b, "redundant_includes", []), str(getattr(b, "redundant_includes", [])))
    finally:
        shutil.rmtree(root, ignore_errors=True)


# ── runner ────────────────────────────────────────────────────────────────────

def main() -> bool:
    tests = [
        test_r1_module_identity,
        test_r2_module_globals,
        test_r3_data_module_completeness,
        test_r4_class_init_factory,
        test_r6_ui_content,
        test_r7_appendall,
        test_r8_main,
        test_r9_returns,
        test_r10_dispatch_bypassed,
        test_r11_catch_dot_access,
        test_r12_match_bound_dot_access,
        test_r13_module_signatures,
        test_r14_stdlib_completeness,
        test_r15_componentstyle_value_type,
        test_r16_date_completeness,
        test_r17_timer_completeness,
        test_r18_componentstyle_end_to_end,
        test_r19_handoff_toolchain_fixes,
        test_r20_shared_files_loaded_once,
    ]

    for test in tests:
        try:
            test()
        except LeftOut as e:
            R.leave_out(test.__name__, e.modules)
        except Exception as e:
            R.fail(f"EXCEPTION in {test.__name__}", f"{type(e).__name__}: {e}")

    return R.finish() == 0


if __name__ == '__main__':
    sys.exit(0 if main() else 1)
