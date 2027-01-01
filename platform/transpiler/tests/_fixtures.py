"""_fixtures.py — keep compact test fixtures current (step 1d).

Fixtures are written with whatever imports are convenient (`import UI;` …).
Since step 1d a file must import, by name, every type it uses, so a fixture is
put through `yeet migrate`'s single-file rewrite before it is compiled. A
fixture that is meant to be compiled exactly as written doesn't use this.
"""
import os
import sys

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", ".."))
from transpiler.migrate import migrate_source  # noqa: E402


def current(src):
    try:
        return migrate_source(src)
    except Exception:
        return src      # a deliberately malformed snippet: let the compiler report it
