#!/usr/bin/env python3
"""
test_vim_check.py — the Vim plugin shows `yeet check --json`'s errors and warnings
.

Vim and Neovim had syntax, indent and debugging, but nothing showed a check's errors. The
plugin now runs `yeet check --json` on save (and on :YeetCheck) in the background and puts
the result in the window's location list, with signs on the lines in this file.

Vim runs headless here (`vim -N -u NONE -es`), against a stand-in `yeet` that is yeetc.py.
Neovim's path (jobstart) is not exercised: Neovim is not part of the toolchain.
"""
import json
import os
import shutil
import stat
import subprocess
import sys
import tempfile

_HERE = os.path.dirname(os.path.abspath(__file__))
_TRANSPILER = os.path.dirname(_HERE)
_REPO = os.path.dirname(os.path.dirname(_TRANSPILER))
_VIM_PKG = os.path.join(_REPO, "editors", "vim")
YEETC = os.path.join(_TRANSPILER, "yeetc.py")
sys.path.insert(0, _HERE)
from _report import Reporter  # noqa: E402

R = Reporter("Vim check             (T4: the Vim plugin lists check --json's errors and warnings)")

VIM = shutil.which("vim")
R.record("vim is installed (./check_deps.sh lists it)", VIM is not None)
if VIM is None:
    sys.exit(R.finish())

work = tempfile.mkdtemp(prefix="yeet_vim_")
fake = os.path.join(work, "bin", "yeet")
os.makedirs(os.path.dirname(fake))
with open(fake, "w") as f:
    f.write(f"#!/bin/sh\nexec {sys.executable} {YEETC} \"$@\"\n")
os.chmod(fake, os.stat(fake).st_mode | stat.S_IEXEC)


def vim(src_name, src, script):
    """Open `src_name` (written with `src`) in headless Vim with the plugin, run `script`,
    and return the JSON object the script writes with `call s:out(...)`, or None."""
    d = tempfile.mkdtemp(prefix="yeet_vim_", dir=work)
    path = os.path.join(d, src_name)
    with open(path, "w") as f:
        f.write(src)
    result = os.path.join(d, "result.json")
    lines = [
        "set nocompatible",
        f"set runtimepath^={_VIM_PKG}",
        "filetype plugin on",
        f"let g:yeet_path = '{fake}'",
        "let g:yeet_check_on_save = 1",
        f"function! Out(v)\n  call writefile([json_encode(a:v)], '{result}')\nendfunction",
    ]
    lines += [f"edit {path}"] + script + ["qall!"]
    vs = os.path.join(d, "t.vim")
    with open(vs, "w") as f:
        f.write("\n".join(lines) + "\n")
    p = subprocess.run([VIM, "-N", "-u", "NONE", "-i", "NONE", "-es", "-S", vs], cwd=d,
                       capture_output=True, text=True, timeout=300,
                       env=dict(os.environ, HOME=work))
    try:
        with open(result) as f:
            return json.load(f), path, p
    except (OSError, ValueError):
        return None, path, p


WAIT = ["let s:n = 0", "while empty(getloclist(0)) && s:n < 600 | sleep 100m | let s:n += 1 | endwhile"]
REPORT = ["call Out({'loc': map(getloclist(0), {i, v -> {'lnum': v.lnum, 'col': v.col, 'type': v.type,"
          " 'text': v.text, 'file': fnamemodify(bufname(v.bufnr), ':p')}}),"
          " 'title': getloclist(0, {'title': 1}).title,"
          " 'signs': map(sign_getplaced('%', {'group': 'yeet'})[0].signs, {i, v -> [v.lnum, v.name]}),"
          " 'here': yeet#diagnostics(bufnr('%'), 4)})"]
BAD = "class App {\n    + (void) main {\n        Int x = 1;\n        Int y = z;\n    }\n}\n"

R.section("on save, an error goes to the location list and the sign column")
data, path, p = vim("main.yeet", BAD, ["write"] + WAIT + REPORT)
loc = (data or {}).get("loc", [])
R.record("writing the file runs the check: one entry in the location list", len(loc) == 1, p.stdout + p.stderr)
e = loc[0] if loc else {}
R.record("... an error at line 4, col 17, in this file, with the message and the hint",
         e.get("type") == "E" and e.get("lnum") == 4 and e.get("col") == 17 and e.get("file") == path
         and "'z' is not declared" in e.get("text", "") and "→" in e.get("text", ""), json.dumps(e))
R.record("... titled 'yeet check'", (data or {}).get("title") == "yeet check", json.dumps(data))
R.record("... and a YeetError sign on line 4", (data or {}).get("signs") == [[4, "YeetError"]], json.dumps(data))
R.record("... and the line's diagnostic is known for the cursor echo",
         len((data or {}).get("here", [])) == 1, json.dumps(data))

R.section("warnings, a fix, and :YeetCheck")
WARN = ("import Yeet.Foundation.ControlBus: ControlBus, ControlBusPacket;\n"
        "class App {\n    + (void) main {\n"
        "        [ControlBus subscribe:@(ControlBusPacket)m with:<> async:{ }];\n    }\n}\n")
data, path, p = vim("main.yeet", WARN, ["YeetCheck"] + WAIT + REPORT)
loc = (data or {}).get("loc", [])
R.record(":YeetCheck: warnings (type W) at their line, with one YeetWarning sign",
         any(x["type"] == "W" and x["lnum"] == 4 and "empty closure body" in x["text"] for x in loc)
         and all(x["type"] == "W" for x in loc) and (data or {}).get("signs") == [[4, "YeetWarning"]],
         json.dumps(data))
FIX = ["write"] + WAIT + ["4delete", "write", "let s:n = 0",
                          "while !empty(getloclist(0)) && s:n < 600 | sleep 100m | let s:n += 1 | endwhile"] + REPORT
data, path, p = vim("main.yeet", BAD, FIX)
R.record("fixing the error and saving again empties the list and removes the sign",
         data is not None and data["loc"] == [] and data["signs"] == [], json.dumps(data))
data, path, p = vim("main.yeet", BAD, ["let g:yeet_check_on_save = 0", "write", "sleep 3", "call Out({'loc': getloclist(0)})"])
R.record("g:yeet_check_on_save = 0: saving checks nothing", data is not None and data["loc"] == [], json.dumps(data))

R.section("an error in another file of the project")
d = tempfile.mkdtemp(prefix="yeet_vim_proj_", dir=work)
os.makedirs(os.path.join(d, "src"))
with open(os.path.join(d, "yeet.json"), "w") as f:
    f.write('{ "name": "t", "namespace": "Test.V", "src": "src" }\n')
with open(os.path.join(d, "src", "Gizmo.yeet"), "w") as f:
    f.write("class Gizmo {\n    - (Int) n {\n        return q;\n    }\n}\n")
main = os.path.join(d, "main.yeet")
with open(main, "w") as f:
    f.write("import Test.V: Gizmo;\nclass App {\n    + (void) main {\n        Gizmo g = [Gizmo init];\n    }\n}\n")
script = os.path.join(d, "t.vim")
result = os.path.join(d, "result.json")
with open(script, "w") as f:
    f.write("\n".join(["set nocompatible", f"set runtimepath^={_VIM_PKG}", "filetype plugin on",
                       f"let g:yeet_path = '{fake}'", f"edit {main}", "YeetCheck"] + WAIT + [
        f"call writefile([json_encode({{'loc': map(getloclist(0), {{i, v -> [fnamemodify(bufname(v.bufnr), ':p'), v.lnum]}}),"
        f" 'signs': sign_getplaced('%', {{'group': 'yeet'}})[0].signs}})], '{result}')", "qall!"]) + "\n")
subprocess.run([VIM, "-N", "-u", "NONE", "-i", "NONE", "-es", "-S", script], cwd=d, capture_output=True,
               text=True, timeout=300, env=dict(os.environ, HOME=work))
try:
    data = json.load(open(result))
except (OSError, ValueError):
    data = None
R.record("the entry names src/Gizmo.yeet line 3, and no sign is put in main.yeet",
         data is not None and data["loc"] == [[os.path.join(d, "src", "Gizmo.yeet"), 3]] and data["signs"] == [],
         json.dumps(data))

R.section("finding the CLI")
data, path, p = vim("main.yeet", BAD, [f"let g:yeet_path = '{os.path.dirname(fake)}'", "call Out({'bin': yeet#bin()})"])
R.record("g:yeet_path may be the folder the CLI is in", (data or {}).get("bin") == fake, json.dumps(data))
data, path, p = vim("main.yeet", BAD, ["let g:yeet_path = '/nonexistent/yeet'", "redir => g:m", "YeetCheck",
                                       "redir END", "call Out({'msg': g:m, 'loc': getloclist(0)})"])
R.record("a missing CLI says so and lists nothing", data is not None and "was not found" in data["msg"]
         and data["loc"] == [], json.dumps(data))

shutil.rmtree(work, ignore_errors=True)
sys.exit(R.finish())
