"""Tests for the Payload asset-walk traversal guard (_embed_payload_assets).

A developer must not be able to reach outside <project>/assets via a symlink or
a '..'-escaping path when [Payload file:...] embeds assets. These build a real
temp project tree and assert the guard skips escapes while embedding valid files.
"""
import sys
import os
import tempfile
import shutil

sys.path.append(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from _report import Reporter
from yeetc import _embed_payload_assets


class _FakeCodegen:
    def __init__(self):
        self.build_assets = {}


def _make_project():
    """A temp project with assets/, a secret file outside it, and a nested dir."""
    root = tempfile.mkdtemp(prefix="payload_assets_test_")
    assets = os.path.join(root, "assets")
    os.makedirs(os.path.join(assets, "sub"))
    with open(os.path.join(assets, "ok.txt"), "w") as f:
        f.write("safe-content")
    with open(os.path.join(assets, "sub", "nested.txt"), "w") as f:
        f.write("nested-content")
    # A secret that lives OUTSIDE assets/ (sibling of assets/).
    with open(os.path.join(root, "secret.txt"), "w") as f:
        f.write("TOP SECRET")
    return root, assets


def test_valid_files_are_embedded():
    root, assets = _make_project()
    try:
        cg = _FakeCodegen()
        _embed_payload_assets(cg, root)
        assert cg.build_assets.get("ok.txt") == "safe-content", "top-level asset embedded"
        assert cg.build_assets.get(os.path.join("sub", "nested.txt")) == "nested-content", \
            "nested asset embedded with relative key"
    finally:
        shutil.rmtree(root, ignore_errors=True)


def test_symlink_to_file_outside_assets_is_skipped():
    """A symlink inside assets/ pointing at a file OUTSIDE assets/ must not leak."""
    root, assets = _make_project()
    try:
        link = os.path.join(assets, "escape.txt")
        os.symlink(os.path.join(root, "secret.txt"), link)   # -> ../secret.txt
        cg = _FakeCodegen()
        _embed_payload_assets(cg, root)
        assert "escape.txt" not in cg.build_assets, "symlink escaping assets/ must be skipped"
        assert "TOP SECRET" not in cg.build_assets.values(), "secret content must never be embedded"
        # sanity: the safe file is still there
        assert cg.build_assets.get("ok.txt") == "safe-content"
    except OSError:
        # Platform without symlink support — nothing to assert.
        pass
    finally:
        shutil.rmtree(root, ignore_errors=True)


def test_relative_parent_symlink_is_skipped():
    """A symlink inside assets/ with a RELATIVE '../' target (classic parent-dir
    traversal) must be skipped, not followed out of assets/."""
    root, assets = _make_project()
    try:
        os.symlink(os.path.join("..", "secret.txt"), os.path.join(assets, "up.txt"))  # -> ../secret.txt
        cg = _FakeCodegen()
        _embed_payload_assets(cg, root)
        assert "up.txt" not in cg.build_assets, "relative '../' symlink must be skipped"
        assert "TOP SECRET" not in cg.build_assets.values(), "parent-dir content must never be embedded"
    except OSError:
        pass
    finally:
        shutil.rmtree(root, ignore_errors=True)


def test_symlinked_subdir_is_skipped():
    """A symlinked directory inside assets/ (pointing outside) is not descended."""
    root, assets = _make_project()
    try:
        outside = os.path.join(root, "outside_dir")
        os.makedirs(outside)
        with open(os.path.join(outside, "leak.txt"), "w") as f:
            f.write("LEAK")
        os.symlink(outside, os.path.join(assets, "linkdir"))
        cg = _FakeCodegen()
        _embed_payload_assets(cg, root)
        assert not any(k.startswith("linkdir") for k in cg.build_assets), \
            "files under a symlinked dir must be skipped"
        assert "LEAK" not in cg.build_assets.values()
    except OSError:
        pass
    finally:
        shutil.rmtree(root, ignore_errors=True)


def test_no_assets_dir_is_noop():
    root = tempfile.mkdtemp(prefix="payload_assets_test_")
    try:
        cg = _FakeCodegen()
        _embed_payload_assets(cg, root)   # no assets/ -> nothing embedded, no crash
        assert cg.build_assets == {}, "missing assets/ embeds nothing"
    finally:
        shutil.rmtree(root, ignore_errors=True)


def run_payload_asset_tests():
    R = Reporter("Payload asset-walk traversal guard")
    for name, fn in [
        ("valid files embedded", test_valid_files_are_embedded),
        ("symlink to file outside assets skipped", test_symlink_to_file_outside_assets_is_skipped),
        ("relative '../' symlink skipped", test_relative_parent_symlink_is_skipped),
        ("symlinked subdir skipped", test_symlinked_subdir_is_skipped),
        ("no assets dir is a no-op", test_no_assets_dir_is_noop),
    ]:
        R.run(name, fn)
    return R.finish() == 0


if __name__ == "__main__":
    sys.exit(0 if run_payload_asset_tests() else 1)
