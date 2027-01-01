"""Tests for `yeet doc` (plan v0.2). Golden fixtures are generated from the tool
and checked in; they guard rendering, /// capture, banner exclusion, visibility."""
import os, subprocess, sys
import pytest

HERE = os.path.dirname(__file__)
TC = os.path.join(HERE, "..", "yeetc.py")
FX = os.path.join(HERE, "fixtures", "doc")


def _doc(*args):
    p = subprocess.run([sys.executable, TC, "doc", *args],
                       capture_output=True, text=True, cwd=os.path.join(HERE, ".."))
    return p.returncode, p.stdout, p.stderr


def test_text_matches_golden():
    rc, out, _ = _doc(os.path.join(FX, "account.yeet"))
    assert rc == 0
    assert out == open(os.path.join(FX, "account.expected.txt")).read()


def test_private_flag_matches_golden():
    rc, out, _ = _doc("--private", os.path.join(FX, "account.yeet"))
    assert rc == 0
    assert out == open(os.path.join(FX, "account.private.expected.txt")).read()


def test_markdown_matches_golden():
    rc, out, _ = _doc("--markdown", os.path.join(FX, "account.yeet"))
    assert rc == 0 and out == open(os.path.join(FX, "account.expected.md")).read()


def test_json_matches_golden():
    rc, out, _ = _doc("--json", os.path.join(FX, "account.yeet"))
    assert rc == 0 and out == open(os.path.join(FX, "account.expected.json")).read()


def test_banner_not_treated_as_doc():
    _, out, _ = _doc(os.path.join(FX, "account.yeet"))
    assert "ACCOUNT" not in out            # //////// banner must not appear as doc text


def test_plain_comment_not_captured():
    _, out, _ = _doc(os.path.join(FX, "account.yeet"))
    assert "not a doc comment" not in out


def test_private_hidden_by_default_shown_with_flag():
    _, default, _ = _doc(os.path.join(FX, "account.yeet"))
    _, priv, _ = _doc("--private", os.path.join(FX, "account.yeet"))
    assert "reindex" not in default and "reindex" in priv


def test_parse_failure_is_nondestructive():
    rc, out, err = _doc(os.path.join(FX, "broken.yeet"))
    assert rc == 2 and out == "" and err.strip()
