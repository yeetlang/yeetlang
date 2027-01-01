"""End-to-end test for compile-time [Payload file:] asset validation.

Referencing a Payload asset that isn't in the project's assets/ folder must FAIL
the build (at transpile), with a message naming the file — rather than embedding
nothing and crashing at runtime. A present asset must build cleanly.
"""
import sys
import os
import subprocess
import tempfile
import shutil

sys.path.append(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from _report import Reporter

YEETC = os.path.join(os.path.dirname(os.path.dirname(os.path.abspath(__file__))), "yeetc.py")

_YJSON = '{ "name": "payload_validate_test", "namespace": "PayloadValidateTest" }\n'
_MAIN_MISSING = ('class M {\n'
                 '    + (void) main {\n'
                 '        String s = [Payload file:"missing.json"];\n'
                 '        [[Console stdout] writeLine:s];\n'
                 '    }\n'
                 '}\n')
_MAIN_PRESENT = ('class M {\n'
                 '    + (void) main {\n'
                 '        String s = [Payload file:"there.json"];\n'
                 '        [[Console stdout] writeLine:s];\n'
                 '    }\n'
                 '}\n')


def _project(files):
    root = tempfile.mkdtemp(prefix="payload_validate_")
    os.makedirs(os.path.join(root, "assets"), exist_ok=True)
    for rel, content in files.items():
        p = os.path.join(root, rel)
        os.makedirs(os.path.dirname(p), exist_ok=True)
        with open(p, "w") as f:
            f.write(content)
    return root


def _build(root, entry):
    r = subprocess.run([sys.executable, YEETC, "build", entry],
                       cwd=root, capture_output=True, text=True, timeout=120)
    return r.returncode, (r.stdout + r.stderr)


def test_missing_asset_fails_build():
    root = _project({"yeet.json": _YJSON, "main.yeet": _MAIN_MISSING})
    try:
        code, out = _build(root, "main.yeet")
        assert code != 0, f"build must fail for a missing asset; output:\n{out}"
        assert "Payload asset not found" in out, f"expected the clear error; output:\n{out}"
        assert "missing.json" in out, f"error must name the missing file; output:\n{out}"
    finally:
        shutil.rmtree(root, ignore_errors=True)


def test_present_asset_builds():
    root = _project({"yeet.json": _YJSON, "main.yeet": _MAIN_PRESENT,
                     "assets/there.json": '{"ok":true}'})
    try:
        code, out = _build(root, "main.yeet")
        assert "Payload asset not found" not in out, f"present asset must not error; output:\n{out}"
        assert code == 0, f"present-asset build should succeed; output:\n{out}"
    finally:
        shutil.rmtree(root, ignore_errors=True)


def run_payload_validation_tests():
    R = Reporter("compile-time [Payload file:] asset validation")
    for name, fn in [
        ("missing asset fails the build with a naming message", test_missing_asset_fails_build),
        ("present asset builds cleanly", test_present_asset_builds),
    ]:
        R.run(name, fn)
    return R.finish() == 0


if __name__ == "__main__":
    sys.exit(0 if run_payload_validation_tests() else 1)
