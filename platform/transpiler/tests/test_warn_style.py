"""
test_warn_style.py — idiom/style build warnings.

Pins Y-STYLE-1: a redundant boolean comparison `expr == true/false` (or `!= …`)
warns, once, as a non-fatal build warning (the code still compiles). Idiomatic
code and comparisons without an explicit Bool literal must stay silent — the
rule is high-precision (no false positives).

Runs in-process through yeetc._parse_and_codegen, capturing stdout+stderr, like
test_warnings.py. Standalone or via run_all_tests.py.
"""
import sys, os, io, contextlib, tempfile, shutil
_HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.dirname(os.path.dirname(_HERE)))   # platform/ for transpiler.*
from transpiler import yeetc

sys.path.insert(0, _HERE)
from _report import Reporter
R = Reporter("Idiom warnings        (Y-STYLE-1: redundant boolean comparison)")
def check(name, cond, detail=""):
    return R.record(name, bool(cond), detail)


def run(src, name="main.yeet"):
    """(ok, out): compile `src` in-process; `out` is everything printed (warnings included)."""
    d = tempfile.mkdtemp(prefix="yeet_style_")
    path = os.path.join(d, name)
    with open(path, "w") as f:
        f.write("// yeet:allow-multiclass\n" + src)
    buf, ok = io.StringIO(), True
    try:
        with contextlib.redirect_stdout(buf), contextlib.redirect_stderr(buf):
            yeetc._parse_and_codegen(path)
    except SystemExit:
        ok = False
    except Exception as e:
        ok = False
        buf.write(f"\n__OTHER__ {type(e).__name__}: {e}")
    finally:
        shutil.rmtree(d, ignore_errors=True)
    return ok, buf.getvalue()


def prog(body):
    return ("class App {\n"
            "    + (void) main {\n"
            "        Bool ready = true;\n"
            f"        {body}\n"
            "    }\n"
            "}\n")


MARK = "redundant comparison"

# --- positives: the warning must fire, and the code must still compile (ok) ---
ok, out = run(prog("Bool hit = false; if (ready == true) { hit = true; }"))
check("== true warns", ok and MARK in out and "== true" in out)

ok, out = run(prog("Bool hit = false; if (ready != false) { hit = true; }"))
check("!= false warns", ok and MARK in out and "!= false" in out)

ok, out = run(prog("Bool z = (ready == false);"))
check("== false warns", ok and MARK in out and "== false" in out)

# --- negatives: no false positives ---
ok, out = run(prog("Bool hit = false; if (ready) { hit = true; }"))
check("idiomatic `if (ready)` silent", ok and MARK not in out)

ok, out = run(prog("Int a = 1; Int b = 2; Bool z = (a == b);"))
check("non-literal compare `a == b` silent", ok and MARK not in out)

# --- warnings are non-fatal: compilation still succeeds ---
ok, _ = run(prog("Bool hit = false; if (ready == true) { hit = true; }"))
check("warning is non-fatal (compiles)", ok)

raise SystemExit(R.finish())
