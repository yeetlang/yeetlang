#!/usr/bin/env python3
"""
Cross-check lexer_tokens.json against the TokenType enum.

  - Every token-type *name* in the config must exist in TokenType (hard fail;
    load_lexer_config enforces this at construction, exercised here directly).
  - Reports any TokenType never referenced by the config. The expected set is
    the logic-only types the engine produces directly: INTEGER, FLOAT, STRING,
    FSTRING, IDENTIFIER, UNDERSCORE, EOF, NEWLINE. Anything *else*
    showing up here means the config dropped a token type — investigate.

Exit code is non-zero only on a hard failure (bad name) or an unexpected
unreferenced type; the known logic-only set is reported, not failed.
"""

import sys
import pathlib

TRANSPILER_DIR = pathlib.Path(__file__).resolve().parents[2]
sys.path.insert(0, str(TRANSPILER_DIR))

from lexer import TokenType, load_lexer_config  # noqa: E402

# Token types the engine emits from logic, never named in the config.
LOGIC_ONLY = {
    "INTEGER", "FLOAT", "STRING", "FSTRING",
    "IDENTIFIER", "UNDERSCORE",
    "EOF", "NEWLINE",
}


def main() -> int:
    try:
        cfg = load_lexer_config()  # raises ValueError on any unknown name
    except ValueError as e:
        print("FAIL config->enum:", e)
        return 1
    print("PASS config->enum: every name in lexer_tokens.json maps to a TokenType")

    referenced = set()
    for section in ("keywords", "single_char", "multi_char"):
        referenced |= {t.name for t in cfg[section].values()}

    all_names = {t.name for t in TokenType}
    unreferenced = all_names - referenced

    unexpected = unreferenced - LOGIC_ONLY
    print("Logic-only (expected, not in config):", ", ".join(sorted(unreferenced & LOGIC_ONLY)))
    if unexpected:
        print("FAIL: TokenType(s) unreferenced AND not logic-only:", ", ".join(sorted(unexpected)))
        return 1
    print("PASS enum->config: all non-logic token types are covered by the config")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
