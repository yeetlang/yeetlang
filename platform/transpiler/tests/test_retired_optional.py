"""
test_retired_optional.py — the postfix `?.` optional operator is retired.

`recv?.prop` was the pre-prefix spelling; the canonical form is now the prefix
`recv.?prop`. The parser must REJECT `?.` with a clear "retired; use .?" message
(not silently accept it as an alias, and not fail with a cryptic ternary error),
and `yeet migrate` must still rewrite `?.` → `.?` while leaving `??` alone.
"""
import sys, os
_HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.dirname(os.path.dirname(_HERE)))  # platform/
from transpiler.lexer import Lexer
from transpiler.parser import Parser, ParseError
from transpiler.migrate import rename_pass

sys.path.insert(0, _HERE)
from _report import Reporter
R = Reporter("Retired optional     (postfix ?. retired; use prefix .?)")
def check(name, cond, detail=""):
    return R.record(name, bool(cond), detail)

def _parse(src):
    return Parser(Lexer(src).tokenize()).parse()

PROP_OLD = "class A { - (void) m { Int j = obj?.value; } }"
PROP_NEW = "class A { - (void) m { Int j = obj.?value; } }"

# 1. The canonical prefix `.?` still parses.
ok, why = True, ""
try:
    _parse(PROP_NEW)
except Exception as e:
    ok, why = False, f"{type(e).__name__}: {e}"
check("canonical .? parses", ok, why)

# 2. `?.` is rejected — and specifically as a ParseError, not some other failure.
raised = None
try:
    _parse(PROP_OLD)
except ParseError as e:
    raised = str(e)
except Exception as e:
    raised = f"__wrong__: {type(e).__name__}: {e}"
check("?. is rejected (ParseError)",
      raised is not None and not raised.startswith("__wrong__"),
      raised or "no error raised")

# 3. The message points at the fix rather than failing cryptically.
check("rejection names the fix (retired + .?)",
      bool(raised) and "retired" in raised and ".?" in raised,
      raised or "")

# 4. `yeet migrate` rewrites `?.` → `.?` and leaves `??` untouched.
migrated, _ = rename_pass("Int j = obj?.value; Int k = a ?? b;")
check("migrate rewrites ?. -> .?", "obj.?value" in migrated, migrated)
check("migrate leaves ?? untouched", "a ?? b" in migrated, migrated)

sys.exit(R.finish())
