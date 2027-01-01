#!/usr/bin/env python3
"""
test_error_paths.py — an error panel names the file by its PROJECT-RELATIVE path,
wherever the build was launched (diagnostics handoff §9a; the §2b report).

The owner's report: `yeet build` on a project printed

    ╭── compile error  UITree.yeet  line 65, col 9 ──╮

for a file that lives at src/ui/UITree.yeet. _report_codegen_error computed the
root-relative path correctly — and _error_banner then threw it away with
os.path.basename(). Now the banner renders yeetc._display_path(): relative to the
project root when the file is under it, else cwd-relative when that is a plain
descent, else the path as given. Never a bare basename.

Runs yeetc.py as a subprocess from several working directories against a throwaway
project whose imported file (a sub-namespace, M2) has a null-safety error.
"""
import os
import re
import subprocess
import sys
import tempfile

_HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, _HERE)
from _report import Reporter

R = Reporter("Error paths           (§9a/§2b: a panel names the file relative to the project root)")
YEETC = os.path.join(os.path.dirname(_HERE), "yeetc.py")

root = tempfile.mkdtemp(prefix="errpath_")
os.makedirs(os.path.join(root, "src", "Ui"))
with open(os.path.join(root, "yeet.json"), "w") as f:
    f.write('{ "name": "calc", "namespace": "Calc.App" }\n')
with open(os.path.join(root, "src", "Ui", "UITree.yeet"), "w") as f:
    f.write("class UIElement { Int x; }\nclass UITree {\n    - (UIElement) find:(String)id {\n        return null;\n    }\n}\n")
with open(os.path.join(root, "src", "App.yeet"), "w") as f:
    f.write("import Calc.App.Ui: UITree;\nclass App {\n    + (void) main {\n        UITree t = [UITree init];\n        [t find:\"x\"];\n    }\n}\n")

_ANSI = re.compile(r"\x1b\[[0-9;]*m")


def panel_file(cwd, entry):
    env = dict(os.environ, YEET_NO_SDK="1", YEET_STRICT_NULL="1")
    r = subprocess.run([sys.executable, YEETC, "emit", entry], cwd=cwd, env=env, capture_output=True, text=True)
    out = _ANSI.sub("", r.stderr + r.stdout)
    m = re.search(r"compile error\s+(\S+)\s+line (\d+)", out)
    return (m.group(1), int(m.group(2))) if m else out[-400:]


R.section("the same file, four working directories")
R.record("from the project root", panel_file(root, "src/App.yeet") == ("src/Ui/UITree.yeet", 4), panel_file(root, "src/App.yeet"))
R.record("from src/ (the entry's own folder — where the build used to print a bare basename)",
         panel_file(os.path.join(root, "src"), "App.yeet") == ("src/Ui/UITree.yeet", 4), panel_file(os.path.join(root, "src"), "App.yeet"))
R.record("from the erroring file's own folder", panel_file(os.path.join(root, "src", "Ui"), "../App.yeet") == ("src/Ui/UITree.yeet", 4),
         panel_file(os.path.join(root, "src", "Ui"), "../App.yeet"))
R.record("from an unrelated directory, with an absolute entry path",
         panel_file(tempfile.gettempdir(), os.path.join(root, "src", "App.yeet")) == ("src/Ui/UITree.yeet", 4),
         panel_file(tempfile.gettempdir(), os.path.join(root, "src", "App.yeet")))

R.section("the owner's layout: the erroring file is inside a vendored wad")
vroot = tempfile.mkdtemp(prefix="errpath_vendor_")
wad = os.path.join(vroot, "vendor", "local", "Acme.Widgets")
os.makedirs(os.path.join(wad, "src"))
with open(os.path.join(vroot, "yeet.json"), "w") as f:
    f.write('{ "name": "calculator", "namespace": "Calc.App" }\n')
with open(os.path.join(wad, "yeet.json"), "w") as f:
    f.write('{ "name": "Widgets", "namespace": "Acme.Widgets" }\n')
with open(os.path.join(wad, "src", "UITree.yeet"), "w") as f:
    f.write("class UIElement { Int x; }\nclass UITree {\n    - (UIElement) find:(String)id {\n        return null;\n    }\n}\n")
with open(os.path.join(vroot, "App.yeet"), "w") as f:
    f.write("import Acme.Widgets: UITree;\nclass App {\n    + (void) main {\n        UITree t = [UITree init];\n        [t find:\"x\"];\n    }\n}\n")
_want = ("vendor/local/Acme.Widgets/src/UITree.yeet", 4)
R.record("`yeet build` from the project root names the wad file by its full project-relative path (was a bare `UITree.yeet`)",
         panel_file(vroot, "App.yeet") == _want, panel_file(vroot, "App.yeet"))
R.record("... and from inside the wad's own src/ folder", panel_file(os.path.join(wad, "src"), os.path.join(vroot, "App.yeet")) == _want,
         panel_file(os.path.join(wad, "src"), os.path.join(vroot, "App.yeet")))

R.section("_display_path on its own")
sys.path.insert(0, os.path.dirname(os.path.dirname(_HERE)))
from transpiler import yeetc
yeetc._DISPLAY_ROOT = root
R.record("a file under the root is root-relative", yeetc._display_path(os.path.join(root, "src", "Ui", "UITree.yeet")) == "src/Ui/UITree.yeet")
R.record("a relative path is left as given", yeetc._display_path("src/App.yeet") == "src/App.yeet")
_outside = os.path.join(tempfile.gettempdir(), "elsewhere.yeet")
R.record("a file outside the root is cwd-relative when that descends, else absolute",
         yeetc._display_path(_outside) in (os.path.relpath(_outside), _outside))
yeetc._DISPLAY_ROOT = None
R.record("with no root known, an absolute file is cwd-relative (or absolute when that would climb)",
         yeetc._display_path(os.path.join(root, "src", "App.yeet")) in (os.path.relpath(os.path.join(root, "src", "App.yeet")), os.path.join(root, "src", "App.yeet")))

sys.exit(R.finish())
