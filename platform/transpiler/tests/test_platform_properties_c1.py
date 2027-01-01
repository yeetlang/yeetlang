#!/usr/bin/env python3
"""
test_platform_properties_c1.py — a dot read on a platform object names a property its
manifest declares, or `check` refuses it.

Before: `Int w = o.widht;` on a ConsoleStream passed `yeet check`; codegen emitted a raw
`o->widht`, and only g++ (or C++ `private:`) stopped it — so a public C++ field the
manifest never published (a handle's descriptor, an atomic counter) was one typo away
from a read that skipped the Homelane H11 home check. Now any type a manifest declares
is checked against the manifest's properties, and the refusal names them.

The same holds class-side (`Console._instance`, `Math.tau`) and on `self` in a class that
derives from a native type (`self._horizontal` in a UIControl subclass): the surface is the
manifest, bases included.

Exception types carry Core's Exception properties (`message`) besides their own.
tools/field_inventory.py lists every public C++ field and whether a manifest publishes it.
"""
import json
import os
import re
import subprocess
import sys
import tempfile

_HERE = os.path.dirname(os.path.abspath(__file__))
_TRANSPILER = os.path.dirname(_HERE)
_REPO = os.path.dirname(os.path.dirname(_TRANSPILER))
YEETC = os.path.join(_TRANSPILER, "yeetc.py")
sys.path.insert(0, _HERE)
from _report import Reporter  # noqa: E402

R = Reporter("C1 platform properties   (a dot read names a manifest property, or check refuses it)")


def check(body, imports=""):
    d = tempfile.mkdtemp(prefix="yeet_c1_")
    path = os.path.join(d, "main.yeet")
    with open(path, "w") as f:
        f.write(f"{imports}\nclass App {{\n    + (void) main {{\n{body}\n    }}\n}}\n")
    p = subprocess.run([sys.executable, YEETC, "check", path], cwd=d, capture_output=True, text=True, timeout=300)
    return p.returncode, re.sub(r"\x1b\[[0-9;]*m", "", p.stdout + p.stderr)


R.section("an unknown name is refused, naming the real properties")
rc, out = check("        ConsoleStream o = [Console stdout];\n        Int w = o.widht;")
R.record("o.widht on a ConsoleStream: refused", rc != 0 and "'ConsoleStream' has no property 'widht'" in out, out[-600:])
R.record("... with the near miss, which is a method and so is sent (L2)", "did you mean 'width'?" in out
         and "[x width]" in out, out[-600:])
rc, out = check("        ConsoleStream o = [Console stdout];\n        Int n = o._fp;")
R.record("a public C++ field the manifest does not publish (ConsoleStream._fp): refused",
         rc != 0 and "has no property '_fp'" in out, out[-500:])
rc, out = check('        File f = [File openForWriting:"/tmp/yeet_c1_probe.txt"];\n        String p = f._path;',
                "import Yeet.Foundation.OS: File;")
R.record("a handle's internal field (File._path): refused before g++", rc != 0 and "has no property '_path'" in out,
         out[-500:])
rc, out = check("        ConsoleStream o = [Console stdout];\n        o._fp = o._fp;")
R.record("... and so is a write to one", rc != 0 and "has no property '_fp'" in out, out[-500:])

R.section("a no-argument method named in dot form says to send it")
rc, out = check('        ComponentStyle s = [ThemeRegistry styleFor:"button"];\n        String c = s.padding;',
                "import Yeet.Graphics.Theme: ComponentStyle, ThemeRegistry;")
R.record("s.padding on a ComponentStyle (a shorthand getter): 'a method of ComponentStyle, not a property'",
         rc != 0 and "'padding' is a method of 'ComponentStyle', not a property" in out, out[-500:])

R.section("what still reads")
rc, out = check('        ComponentStyle s = [ThemeRegistry styleFor:"button"];\n'
                '        String c = s.backgroundColor;\n        Int w = s.minWidth + s.fontSize;\n        s.minWidth = 40;',
                "import Yeet.Graphics.Theme: ComponentStyle, ThemeRegistry;")
R.record("ComponentStyle's fields are properties: read (String, Int) and written with a dot", rc == 0, out[-500:])
rc, out = check('        UIEvent e = [UIEvent init];\n        String t = e.topic;', "import Yeet.Graphics.UI: UIEvent;")
R.record("UIEvent.topic is a property", "has no property 'topic'" not in out, out[-500:])
rc, out = check("        ConsoleStream o = [Console stdout];\n        Int w = [o width];\n        Bool t = [o isTerminal];")
R.record("ConsoleStream's own properties", rc == 0, out[-500:])
rc, out = check("        try { throw [IndexOutOfBoundsException initWithIndex:3 count:2]; }\n"
                "        catch:(IndexOutOfBoundsException)e { String m = e.message; Int i = e.index; Int c = e.count; }\n"
                "        try { throw [Exception initWithMessage:\"x\"]; }\n"
                "        catch:(NetworkException)n { String m = n.message; String u = n.url; Int st = n.status; }\n"
                "        catch:(Exception)x { String m = x.message; }",
                "import Yeet.Net.HTTP: NetworkException;")
R.record("an exception's own fields, and Exception's `message` on every exception type",
         "has no property 'message'" not in out and "has no property 'index'" not in out, out[-600:])
# NetworkException's url and status, and MySQLException's code, are published
R.record("... NetworkException.url and .status read (published 2026-12-23)", rc == 0, out[-600:])
rc, out = check("        try { throw [Exception initWithMessage:\"x\"]; }\n"
                "        catch:(MySQLException)e { Int? c = e.code; String m = e.message; }\n"
                "        catch:(Exception)x { String m = x.message; }",
                "import Yeet.Database.MySQL: MySQLException;")
R.record("... MySQLException.code reads, as Int? (nil when the server didn't send the error)", rc == 0, out[-600:])
rc, out = check("        try { throw [Exception initWithMessage:\"x\"]; }\n"
                "        catch:(NetworkException)n { Int c = n.code; }\n"
                "        catch:(Exception)x { String m = x.message; }",
                "import Yeet.Net.HTTP: NetworkException;")
R.record("... and a field an exception doesn't have is refused, naming the ones it has",
         "'NetworkException' has no property 'code'" in out and "message" in out and "url" in out
         and "status" in out, out[-600:])

R.section("class-side: a platform type has no class properties but the ones its manifest lists")
rc, out = check("        Int n = Console._instance;")
R.record("Console._instance (a C++ static member): refused", rc != 0
         and "'Console' has no class property '_instance'" in out, out[-500:])
rc, out = check("        Console._instance = 0;")
R.record("... and so is a write to one", rc != 0 and "has no class property '_instance'" in out, out[-500:])
rc, out = check("        String s = OS._cache;", "import Yeet.Foundation.OS: OS;")
R.record("OS._cache: refused", rc != 0 and "'OS' has no class property '_cache'" in out, out[-500:])
rc, out = check("        Float y = Math.tau;")
R.record("Math.tau (not a listed constant): refused, naming Math.pi and Math.e", rc != 0
         and "'Math' has no class property 'tau'" in out and "Math.pi" in out and "Math.e" in out, out[-500:])
rc, out = check("        Float y = Math.abs;")
R.record("Math.abs (a class method): 'send it'", rc != 0 and "is a class method: send it" in out, out[-500:])
rc, out = check("        Float x = Math.pi + Math.e;")
R.record("Math.pi and Math.e still read", rc == 0, out[-500:])


def check_src(src):
    d = tempfile.mkdtemp(prefix="yeet_c1_")
    path = os.path.join(d, "main.yeet")
    with open(path, "w") as f:
        f.write(src)
    p = subprocess.run([sys.executable, YEETC, "check", path], cwd=d, capture_output=True, text=True, timeout=300)
    return p.returncode, re.sub(r"\x1b\[[0-9;]*m", "", p.stdout + p.stderr)


def sub(body):
    return ("import Yeet.Graphics.UI: UIControl;\nclass MyButton : UIControl {\n    Int taps;\n"
            "    - (void) f {\n" + body + "\n    }\n}\n")


R.section("a class deriving from a native type sees only that type's published surface on self")
rc, out = check_src(sub("        Bool h = self._horizontal;"))
R.record("self._horizontal in a UIControl subclass: refused", rc != 0
         and "'MyButton' has no property '_horizontal'" in out, out[-500:])
rc, out = check_src(sub("        self._frame_x = 3;"))
R.record("... and so is a write to a native base's field (self._frame_x)", rc != 0
         and "has no property '_frame_x'" in out, out[-500:])
rc, out = check_src(sub("        Int w = self.frameWidth + self.taps;\n        Bool p = self.controlPressed;"))
R.record("the bases' published properties (UIElement.frameWidth, UIControl.controlPressed) and its own still read",
         rc == 0, out[-500:])

R.section("the field inventory (tools/field_inventory.py)")
inv = os.path.join(_TRANSPILER, "tools", "field_inventory.py")
p = subprocess.run([sys.executable, inv, _REPO, "--json"], capture_output=True, text=True, timeout=900)
try:
    rows = json.loads(p.stdout)
except ValueError:
    rows = []
R.record("it runs over every present module and lists public fields", p.returncode == 0 and len(rows) > 100,
         (p.stderr or "")[-400:])
by = {(r["type"], r["field"]): r for r in rows}
R.record("Exception.message is published", by.get(("Exception", "message"), {}).get("published") is True,
         str(by.get(("Exception", "message"))))
R.record("ConsoleStream._fp is listed and not published", by.get(("ConsoleStream", "_fp"), {}).get("published") is False,
         str(by.get(("ConsoleStream", "_fp"))))

sys.exit(R.finish())
