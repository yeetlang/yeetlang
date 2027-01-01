"""
test_output_determinism.py — a build's outputs do not depend on where it is built (C06.1).

The same project at `/…/alice/proj` and at `/…/bob/deep/proj` must emit the same
generated C++, byte for byte. Nothing an output carries may be an absolute path of
the project, of the toolchain, or of the directory the build was started from.

This suite reaches no compiler: it pins the path rule (srcpaths.py), the generated
C++ (`yeetc emit`), the `#line` text of a debug build, and `--remap-path-prefix`.
The binaries — debug info included — and the debugger against them are pinned in
test_output_determinism_compile.py (the Codegen-compile phase).
"""
import os
import shutil
import subprocess
import sys
import tempfile

_HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, _HERE)
sys.path.insert(0, os.path.dirname(os.path.dirname(_HERE)))
from _report import Reporter

from transpiler import srcpaths
from transpiler import line_directives as LD
from _determinism_fixture import FILES, write_project, YEETC, PLATFORM

R = Reporter("Output determinism    (C06.1: generated C++ is the same wherever the project is built)")

W = tempfile.mkdtemp(prefix="detout_")
A = write_project(os.path.join(W, "alice", "proj"))
B = write_project(os.path.join(W, "bob", "some", "where", "deep", "proj"))


def emit(proj, *flags, cwd=None, env=None):
    e = dict(os.environ, YEET_NO_SDK="1", NO_COLOR="1", **(env or {}))
    p = subprocess.run([sys.executable, YEETC, "emit", os.path.join(proj, "main.yeet"), *flags],
                       capture_output=True, text=True, cwd=cwd or proj, env=e)
    return p.returncode, p.stdout, p.stderr


try:
    # ── the rule ────────────────────────────────────────────────────────────
    R.section("srcpaths: one file, three spellings")
    P = srcpaths.SourcePaths(project_root=A, platform_dir=PLATFORM)
    f = os.path.join(A, "src", "Worker.yeet")
    R.record("shown: relative to the project root, `/`-separated", P.shown(f) == "src/Worker.yeet", P.shown(f))
    R.record("debug: under the fixed project prefix", P.debug(f) == "/yeet-project/src/Worker.yeet", P.debug(f))
    R.record("debug of a shown spelling is the same", P.debug("src/Worker.yeet") == "/yeet-project/src/Worker.yeet")
    R.record("real: both spellings come back to the file",
             P.real("src/Worker.yeet") == f and P.real("/yeet-project/src/Worker.yeet") == f)
    t = os.path.join(PLATFORM, "Testing.yeet")
    R.record("a platform file: `yeet-platform/…` shown, `/yeet-platform/…` in debug info, and back",
             P.shown(t) == "yeet-platform/Testing.yeet" and P.debug(t) == "/yeet-platform/Testing.yeet"
             and P.real("yeet-platform/Testing.yeet") == t and P.real("/yeet-platform/Testing.yeet") == t)
    out = os.path.join(W, "elsewhere", "Lone.yeet")
    os.makedirs(os.path.dirname(out))
    open(out, "w").write("class Lone { }\n")
    R.record("a file outside the project and the platform: its bare name, never its absolute path",
             P.shown(out) == "Lone.yeet" and P.real("Lone.yeet") == out, P.shown(out))
    R.record("... and its debug spelling stays its real path (it cannot be relocated)", P.debug(out) == out)
    R.record("a sibling directory that only shares a name prefix is not 'inside' the root",
             srcpaths.SourcePaths(project_root=A).shown(os.path.join(A + "2", "x.yeet")) == "x.yeet")
    Q = srcpaths.SourcePaths(project_root=B, platform_dir=PLATFORM)
    R.record("two locations of the project spell the same file the same way",
             Q.shown(os.path.join(B, "src", "Worker.yeet")) == P.shown(f)
             and Q.debug(os.path.join(B, "src", "Worker.yeet")) == P.debug(f))
    R.record("the debugger's source map: each fixed prefix → its directory on this machine",
             P.source_map() == [["/yeet-project", A], ["/yeet-platform", PLATFORM]])
    maps = P.prefix_maps(extra=[("/tmp/b", "/yeet-build")], exact=[("/tmp/b/x_src.cpp", "/yeet-build/x_src.cpp")])
    R.record("compiler prefix maps: shortest directory first (GCC tries the last option first)",
             [len(a) for a, _ in maps] == sorted(len(a) for a, _ in maps)
             and (A, "/yeet-project") in maps and (PLATFORM, "/yeet-platform") in maps, str(maps))

    R.section("srcpaths: --remap-path-prefix")
    R.record("FROM=TO parses; FROM is made absolute", srcpaths.parse_remap(A + "=/src/det") == (A, "/src/det"))
    for bad in ("nonsense", "=/x"):
        try:
            srcpaths.parse_remap(bad)
            R.record(f"`{bad}` is refused", False)
        except srcpaths.RemapError:
            R.record(f"`{bad}` is refused", True)
    M = srcpaths.SourcePaths(project_root=A, platform_dir=PLATFORM,
                             remaps=[(A, "/src/det"), (os.path.join(A, "src"), "lib")])
    R.record("the longest FROM wins, and a remap wins over the project-relative rule",
             M.shown(f) == "lib/Worker.yeet" and M.shown(os.path.join(A, "main.yeet")) == "/src/det/main.yeet",
             M.shown(f) + " " + M.shown(os.path.join(A, "main.yeet")))
    R.record("an absolute TO is the debug spelling too; a relative one goes under the project prefix",
             M.debug(os.path.join(A, "main.yeet")) == "/src/det/main.yeet" and M.debug(f) == "/yeet-project/lib/Worker.yeet")
    R.record("a remapped spelling comes back to the file",
             M.real("/src/det/main.yeet") == os.path.join(A, "main.yeet") and M.real("lib/Worker.yeet") == f)
    E0 = srcpaths.SourcePaths(project_root=A, remaps=[(os.path.dirname(A), "")])
    R.record("an empty TO makes paths relative to FROM (a chosen path root)", E0.shown(f) == "proj/src/Worker.yeet", E0.shown(f))

    # ── the generated C++ ───────────────────────────────────────────────────
    R.section("yeetc emit: the generated C++")
    rc_a, cpp_a, err_a = emit(A)
    rc_b, cpp_b, err_b = emit(B)
    R.record("the sample emits", rc_a == 0 and rc_b == 0 and "int main(int argc" in cpp_a, (err_a + err_b)[-400:])
    R.record("the same project at two absolute paths → byte-identical C++", cpp_a == cpp_b and bool(cpp_a))
    R.record("no absolute path of the project, the scratch area or the toolchain is in it",
             W not in cpp_a and PLATFORM not in cpp_a and os.path.expanduser("~") + "/" not in cpp_a)
    marks = sorted({l for l in cpp_a.split("\n") if l.startswith("// yeetfile:")})
    R.record("`// yeetfile:` markers are project-relative", marks == ["// yeetfile:main.yeet", "// yeetfile:src/Worker.yeet"],
             str(marks))
    R.record("frame guards and the signal installer carry project-relative paths",
             '"src/Worker.yeet", ' in cpp_a and '_yeet_install_signals("main.yeet")' in cpp_a)
    _, cpp_c, _ = emit(A, cwd=os.path.dirname(A))
    _, cpp_d, _ = emit(A, cwd="/")
    R.record("started from another working directory: the same C++", cpp_c == cpp_a and cpp_d == cpp_a)
    tmp2 = os.path.join(W, "tmp2")
    os.makedirs(tmp2)
    _, cpp_e, _ = emit(A, env={"TMPDIR": tmp2, "LANG": "de_DE.UTF-8", "LC_ALL": "C", "TZ": "Asia/Tokyo", "STRAY": "1"})
    R.record("under another TMPDIR, locale, time zone and a stray variable: the same C++", cpp_e == cpp_a)

    R.section("yeetc emit --remap-path-prefix")
    rc, cpp_r, err = emit(A, "--remap-path-prefix", f"{A}=/src/det")
    R.record("FROM=TO is honoured in the markers and the frames",
             rc == 0 and "// yeetfile:/src/det/src/Worker.yeet" in cpp_r and '"/src/det/src/Worker.yeet", ' in cpp_r
             and A not in cpp_r, err[-300:])
    rc2, cpp_r2, _ = emit(B, "--remap-path-prefix", f"{B}=/src/det")
    R.record("... and two locations remapped to one TO emit the same C++", rc2 == 0 and cpp_r2 == cpp_r)
    rc, _, err = emit(A, "--remap-path-prefix", "nonsense")
    R.record("a value that is not FROM=TO is refused with a Yeet message (exit 2, no traceback)",
             rc == 2 and "FROM=TO" in err and "Traceback" not in err, err[-300:])

    # ── the `#line` text of a debug build ───────────────────────────────────
    R.section("debug build: the `#line` directives")
    from transpiler import yeetc
    import contextlib, io

    def lined(proj):
        cwd = os.getcwd()
        os.chdir(proj)
        try:
            with contextlib.redirect_stderr(io.StringIO()), contextlib.redirect_stdout(io.StringIO()):
                cpp = yeetc._parse_and_codegen(os.path.join(proj, "main.yeet"), line_marks=True)[3]
            return yeetc._with_line_directives(cpp, os.path.join(proj, "out", "app_src.cpp"),
                                               os.path.join(proj, "main.yeet"), "debug")
        finally:
            os.chdir(cwd)

    la, lb = lined(A), lined(B)
    names = sorted({l.split('"')[1] for l in la.split("\n") if l.startswith("#line ")})
    R.record("the text handed to g++ is identical at both locations", la == lb and LD.END_SENTINEL not in la)
    R.record("it names Yeet files under /yeet-project and the generated file under /yeet-build — nothing else",
             names == ["/yeet-build/app_src.cpp", "/yeet-project/main.yeet", "/yeet-project/src/Worker.yeet"], str(names))
    srcpaths.set_current(None)
finally:
    shutil.rmtree(W, ignore_errors=True)

raise SystemExit(R.finish())
