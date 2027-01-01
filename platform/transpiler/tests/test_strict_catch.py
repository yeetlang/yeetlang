"""
test_strict_catch.py — strict catch: an error cannot be dropped silently (C05.1).

A `catch` whose body is EMPTY swallows the error with no trace. That is a compile
error by default. The rule is deliberately narrow:

  * only an empty body is rejected (a comment is not a statement);
  * a body with any statement is the author's handling — it need NOT mention the
    error ("it failed, take this action" is a legitimate handler);
  * there is no in-source ignore marker: opting out is a build decision,
    YEET_STRICT_CATCH=0 (false / no / off), like YEET_STRICT_NULL / _LANES.

Transpiles in-process (no g++), plus the driver once for the env switch and the
rendered fix-it.
"""
import os
import subprocess
import sys
import tempfile

_HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.dirname(os.path.dirname(_HERE)))  # platform/
sys.path.insert(0, _HERE)
from _report import Reporter
from transpiler.lexer import Lexer
from transpiler.parser import Parser
from transpiler.codegen import CppCodeGen
from transpiler.codegen_core import CodeGenError

R = Reporter("Strict catch          (C05.1: an empty catch is a Yeet error; YEET_STRICT_CATCH=0 opts out)")

PRE = "class SomeError : Exception { }\n"


def _src(catches, pre=PRE):
    return (pre + "class App {\n    + (Int) work { return 1; }\n    + (void) main {\n"
            "        Bool failed = false;\n        try {\n            Int n = [App work];\n        } "
            + catches + "\n    }\n}\n")


def _gen(src, strict=None):
    gen = CppCodeGen()
    gen.imported_modules = set()
    if strict is not None:
        gen._strict_catch = strict      # force, independent of the environment
    return gen.generate(Parser(Lexer(src).tokenize()).parse())


def rejects(name, catches, strict=None, line=None, mentions=()):
    try:
        _gen(_src(catches), strict)
    except CodeGenError as e:
        text = str(e) + " " + (getattr(e, "hint", "") or "")
        ok = all(m in text for m in mentions) and (line is None or e.line == line)
        R.record(name, ok, f"line={e.line} text={text!r}")
        return
    except Exception as e:  # noqa: BLE001
        R.record(name, False, f"wrong error: {type(e).__name__}: {e}")
        return
    R.record(name, False, "no CodeGenError — the empty catch compiled")


def accepts(name, catches, strict=None):
    try:
        _gen(_src(catches), strict)
    except Exception as e:  # noqa: BLE001
        R.record(name, False, f"{type(e).__name__}: {e}")
        return
    R.record(name, True)


R.section("the default: an empty catch does not compile")
rejects("an empty body is rejected", "catch:(SomeError)e { }",
        line=8, mentions=("catch:(SomeError)e", "empty body"))
rejects("a comment-only body is empty (a comment is not a consequence)",
        "catch:(SomeError)e {\n            // swallow\n        }")
rejects("the fix-it names the ways out and the build switch", "catch:(Exception)err { }",
        mentions=("err.message", "throw err;", "YEET_STRICT_CATCH=0"))
rejects("the empty clause among several is the one reported",
        "catch:(SomeError)e { failed = true; }\n        catch:(Exception)e { }", line=9)
rejects("an empty catch nested inside a handling catch is still rejected",
        "catch:(Exception)e {\n            try { Int m = [App work]; } catch:(Exception)e2 { }\n        }", line=9)
rejects("there is no ignore spelling: a binding's name does not excuse an empty body",
        "catch:(SomeError)ignored { }")

R.section("a catch with a consequence compiles — the error itself need not be used")
accepts("a body that never mentions the error (a flag)", "catch:(SomeError)e { failed = true; }")
accepts("a body that uses the error", "catch:(SomeError)e { String m = e.message; }")
accepts("a re-throw", "catch:(SomeError)e { throw e; }")
accepts("a wrapped throw", 'catch:(SomeError)e { throw [Exception initWithMessage:"wrapped"]; }')
accepts("an early return", "catch:(SomeError)e { return; }")
accepts("several clauses, each with a body",
        "catch:(SomeError)e { failed = true; }\n        catch:(Exception)e { failed = true; }")

R.section("the opt-out is a build decision")
accepts("strict off: the empty catch compiles", "catch:(SomeError)e { }", strict=False)
rejects("strict on (forced): rejected", "catch:(SomeError)e { }", strict=True)


def _driver(env_value):
    """`yeetc check` on an empty-catch file under YEET_STRICT_CATCH=<env_value> (None: unset)."""
    with tempfile.TemporaryDirectory() as td:
        path = os.path.join(td, "empty.yeet")
        with open(path, "w") as f:
            f.write("// yeet:allow-multiclass\n" + _src("catch:(SomeError)e { }"))
        env = dict(os.environ, YEET_NO_SDK="1", NO_COLOR="1")
        env.pop("YEET_STRICT_CATCH", None)
        if env_value is not None:
            env["YEET_STRICT_CATCH"] = env_value
        p = subprocess.run([sys.executable, os.path.join(os.path.dirname(_HERE), "yeetc.py"), "check", path],
                           capture_output=True, text=True, env=env, cwd=td)
        return p.returncode, p.stdout + p.stderr


rc, out = _driver(None)
R.record("driver, variable unset: strict is the default (exit 1)", rc == 1 and "empty body" in out, out[-400:])
R.record("driver: the error is a located Yeet diagnostic with the fix-it line",
         "line 9" in out and "→" in out and "re-throw" in out and "Traceback" not in out, out[-600:])
for off in ("0", "false", "no", "off", "OFF"):
    rc, out = _driver(off)
    R.record(f"driver, YEET_STRICT_CATCH={off}: compiles (exit 0)", rc == 0, out[-300:])
rc, out = _driver("1")
R.record("driver, YEET_STRICT_CATCH=1: rejected (exit 1)", rc == 1, out[-300:])

sys.exit(R.finish())
