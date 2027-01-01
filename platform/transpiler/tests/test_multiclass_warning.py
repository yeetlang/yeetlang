"""Tests for the default one-class-per-file warning (_warn_multiclass_files).

It must warn for project files with >1 class, but stay meaningful by exempting:
single-class files, *Tests.yeet (fixtures), a '// yeet:allow-multiclass' directive,
vendored wads (vendor/...), and files outside the project (injected framework).
"""
import sys
import os
import tempfile
import shutil
import io
import contextlib

sys.path.append(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from _report import Reporter
from yeetc import _warn_multiclass_files


class ClassDecl:  # type name must be "ClassDecl" — the helper checks type(d).__name__
    def __init__(self, name, src):
        self.name = name
        self._source_file = src


class _Prog:
    def __init__(self, decls):
        self.declarations = decls


def _w(path, text):
    os.makedirs(os.path.dirname(path), exist_ok=True)
    with open(path, "w") as f:
        f.write(text)


def _run_warn(root, decls):
    buf = io.StringIO()
    with contextlib.redirect_stderr(buf):
        _warn_multiclass_files(_Prog(decls), root)
    return buf.getvalue()


def _decls(root, rel, *names):
    return [ClassDecl(n, os.path.join(root, *rel.split("/"))) for n in names]


def test_warns_and_excludes():
    root = tempfile.mkdtemp(prefix="multiclass_test_")
    try:
        _w(os.path.join(root, "Single.yeet"), "class Single {\n}\n")
        _w(os.path.join(root, "Two.yeet"), "class A {\n}\nclass B {\n}\n")
        _w(os.path.join(root, "FooTests.yeet"), "class Fix {\n}\nclass FooTests {\n}\n")
        _w(os.path.join(root, "Allowed.yeet"), "// yeet:allow-multiclass\nclass C {\n}\nclass D {\n}\n")
        _w(os.path.join(root, "vendor", "local", "X", "Wad.yeet"), "class E {\n}\nclass F {\n}\n")

        decls = (
            _decls(root, "Single.yeet", "Single")
            + _decls(root, "Two.yeet", "A", "B")
            + _decls(root, "FooTests.yeet", "Fix", "FooTests")
            + _decls(root, "Allowed.yeet", "C", "D")
            + _decls(root, "vendor/local/X/Wad.yeet", "E", "F")
        )
        out = _run_warn(root, decls)

        assert "Two.yeet defines 2 classes (A, B)" in out, f"expected Two.yeet warning; got: {out!r}"
        assert "Single.yeet" not in out, "single-class file must not warn"
        assert "FooTests.yeet" not in out, "*Tests.yeet fixtures must be exempt"
        assert "Allowed.yeet" not in out, "'yeet:allow-multiclass' directive must silence"
        assert "Wad.yeet" not in out, "vendored wad must be exempt"
    finally:
        shutil.rmtree(root, ignore_errors=True)


def test_outside_project_is_skipped():
    root = tempfile.mkdtemp(prefix="multiclass_root_")
    outside = tempfile.mkdtemp(prefix="multiclass_out_")
    try:
        _w(os.path.join(outside, "Ext.yeet"), "class G {\n}\nclass H {\n}\n")
        out = _run_warn(root, _decls(outside, "Ext.yeet", "G", "H"))
        assert "Ext.yeet" not in out, "files outside the project (injected framework) must be exempt"
    finally:
        shutil.rmtree(root, ignore_errors=True)
        shutil.rmtree(outside, ignore_errors=True)


def run_multiclass_tests():
    R = Reporter("one-class-per-file warning")
    for name, fn in [
        ("warns for 2-class files; exempts single / Tests / directive / vendor", test_warns_and_excludes),
        ("files outside the project are exempt", test_outside_project_is_skipped),
    ]:
        R.run(name, fn)
    return R.finish() == 0


if __name__ == "__main__":
    sys.exit(0 if run_multiclass_tests() else 1)
