"""
version_range.py — the version ranges yeet.json writes, in Python: the same rules as the CLI's
cli/src/Version.yeet (imports design v0.14 M11), which resolves wads with them.

    ^X.Y.Z   compatible: >= X.Y.Z, < next major (for 0.Y.Z: < next minor; for 0.0.Z: exactly Z)
    ~X.Y.Z   >= X.Y.Z, < next minor
    X.Y.Z    exactly that version
    X.Y      reads as ^X.Y.0;  ^X.Y / ~X.Y / ^X fill the missing segments with 0

A module's yeet.json may say which platforms it works on, `"platform": "^0.100"` (yeet-platform
commands spec, A module's platform version): `yeet-platform add` refuses a module
the tree's version doesn't satisfy, a platform build refuses a tree with such a module in it,
and `yeet wad check` checks it against the SDK. Only X.Y.Z counts: an installed SDK's fourth
segment (X.Y.Z.N) says which install of X.Y.Z it is, not another platform.
"""

import re

_RANGE = re.compile(r"^[\^~]?\d+(\.\d+){0,2}$")


def is_range(text: str) -> bool:
    r = (text or "").strip()
    if not _RANGE.match(r):
        return False
    return r[0] in "^~" or r.count(".") >= 1


def _parts(text: str):
    nums = [int(x) for x in text.split(".")]
    return tuple(nums + [0] * (3 - len(nums)))[:3], len(nums)


def platform_part(version: str):
    """X.Y.Z of 'X.Y.Z' or 'X.Y.Z.N' (a leading v allowed), or None."""
    v = (version or "").strip().lstrip("v")
    m = re.match(r"^(\d+)\.(\d+)\.(\d+)(\.\d+)?$", v)
    return (int(m.group(1)), int(m.group(2)), int(m.group(3))) if m else None


def satisfies(version: str, range_text: str) -> bool:
    """Whether `version` (X.Y.Z, or an SDK's X.Y.Z.N) is in `range_text`."""
    v = platform_part(version)
    r = (range_text or "").strip()
    if v is None or not is_range(r):
        return False
    op = r[0] if r[0] in "^~" else ""
    lo, segments = _parts(r[1:] if op else r)
    if not op:
        if segments == 3:
            return v == lo
        op = "^"
    if v < lo:
        return False
    if op == "~":
        return v[:2] == lo[:2]
    if lo[0] > 0:
        return v[0] == lo[0]
    if lo[1] > 0 or segments < 3:
        return v[0] == 0 and v[1] == lo[1]
    return v[0] == 0 and v[1] == 0 and v[2] == lo[2]


def problem(module: str, range_text, version: str):
    """Why a module declaring `range_text` can't go into a platform at `version`, or None."""
    if range_text is None:
        return None
    if not isinstance(range_text, str) or not is_range(range_text):
        return (f"{module}: yeet.json 'platform' is {range_text!r}, not a version range "
                f"(^X.Y[.Z], ~X.Y[.Z], X.Y.Z or X.Y)")
    if not satisfies(version, range_text):
        return f"{module} works on platform {range_text}; this one is {version}"
    return None
