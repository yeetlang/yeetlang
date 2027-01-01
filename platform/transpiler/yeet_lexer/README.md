# Yeet-native lexer (multi-file project)

A Yeet implementation of the tokenizer. It reads a source file path and a config
path as its two arguments, and writes a tab-delimited token/error protocol to
stdout, which `../lexer.py` reconstructs into `Token` / `LexerError` objects.

It covers everything the Python engine lexes, including interpolated strings
(`$"...{expr}..."`).

```
lexer_app <source-file> <lexer_tokens.json>
```

## Layout

| File                 | Contents                                                              |
|----------------------|-----------------------------------------------------------------------|
| `yeet.json`          | Project manifest. Entry `lexer_app.yeet`, output `lexer_app`.         |
| `lexer_app.yeet`     | Composition root. Just `include App;` plus project documentation.     |
| `App.yeet`           | `App` — entry point (`+ main`); reads args, runs the lexer.           |
| `YeetLex.yeet`       | `YeetLex` — token tables, output buffer, scan logic.                  |
| `Cursor.yeet`        | `Cursor` — input + position, low-level read primitives.              |
| `StringClassify.yeet`| `extend String` — char-classification predicates.                    |
| `StringRadix.yeet`   | `extend String` — hex/octal digit value + string parsing.            |
| `lexer_tokens.json`  | Token definitions, shared with the Python lexer.                     |

Each class lives in its own file and `include`s its direct dependencies
(`App` → `YeetLex` → `Cursor` + the `String` extensions). The build follows the
include chain from the entry, de-duplicates shared files, and topologically sorts
declarations, so definition order across files does not matter.

The pure character/string helpers that used to live on `YeetLex` (digit /
identifier / hex / octal classification, and hex/octal parsing) are now `String`
extensions, brought in with `include`. Only `isWhitespace:`, which reads the
config-loaded whitespace set, remains on `YeetLex`.

Extension method names are deliberately distinct from String built-ins
(`isDigitSafe`, not `isDigit`, etc.) because built-ins always win and a
shadowing extension is a compile error.

## Protocol

One record per line. Values are escaped (`\` → `\\`, newline → `\n`, CR → `\r`, TAB → `\t`).

| Record | Meaning |
|---|---|
| `T<TAB>TYPE<TAB>line<TAB>col<TAB>value` | a token |
| `E<TAB>CODE<TAB>line<TAB>col<TAB>payload` | a lexing error; lexer.py maps `CODE` to the Python engine's message |
| `P<TAB>lit<TAB>0<TAB>0<TAB>text` | a literal chunk of the `FSTRING` token before it |
| `P<TAB>expr<TAB>line<TAB>col<TAB>source` | a `{slot}` of that `FSTRING`: its trimmed source, and the position just after its `{` |

An `FSTRING` token's value is the list of its parts, in order, so lexer.py collects the `P` records that follow the `T FSTRING` record. `$""` has no `P` records. The token and its parts are written only once the closing quote is reached, so an error leaves no half-built string behind.

The interpolation error codes are `FSTRING_UNTERMINATED`, `FSTRING_STRAY_CLOSE` (a lone `}`), `FSTRING_SLOT_QUOTE` (a `"` inside a slot), `FSTRING_SLOT_EMPTY` and `FSTRING_SLOT_UNTERMINATED`. Their messages live in lexer.py as `_MSG_FSTRING_*`, shared with the Python engine.

## Build

From this directory:

```bash
python3 ../yeetc.py build lexer_app.yeet -o lexer_app
```

The transpiler uses the native lexer only from the active SDK — `<sdk>/bin/lexer_app`,
which `yeet-platform build tools:lexer` builds in the scratch area and `install` copies —
and only when the record beside it (`lexer_app.source`) says it was built from this
folder's source as it is now; otherwise it uses the Python lexer, which always matches
(`frontend_bins.py`). A binary built here by hand is not picked up: point
`YEET_LEXER_BIN` at it to use it.

## Equivalence

Both backends produce byte-for-byte identical tokens. The golden-master harness
passes against the native binary:

```bash
YEET_LEXER_BIN=$(pwd)/lexer_app python3 ../tests/lexer/run_lexer_tests.py
```

The golden fixtures include `fstrings.yeet` and one `err_fstring_*.yeet` per interpolation error.

## Notes / limits

- `StringBuilder` is a value type: a builder passed to a method is a copy, and
  appends to it are lost. That's why `literalRecord:` returns its record instead
  of appending it.

- Indices are UTF-8 byte offsets (matching `String.length`); fixtures and typical
  `.yeet` source are ASCII. Non-ASCII source is not guaranteed to match the
  Python engine's codepoint-based positions.
- Known differences from the Python engine, all from before interpolation and
  the same in plain and interpolated strings:
  - A non-ASCII character outside a string (`é = 1`, a bare `✓`) is an
    identifier character to Python but an unexpected byte here.
  - A `\xNN` or octal escape above 0x7F gives one byte here, but the code point
    U+00NN in Python. So `"\xE2\x94\x80"` spells `─` here but `â\x94\x80` in
    Python. (demos/fractal.yeet and demos/tuidemo.yeet rely on this.)
- A slot's source is trimmed of the ASCII whitespace Python's `str.strip()`
  removes. Non-ASCII whitespace at the edge of a slot isn't trimmed.
- The parser re-lexes each slot's source with a fresh `Lexer`, so with this
  binary every slot costs one more process. Transpiling a large project (78 slots)
  takes about 1.0 s here, against 0.7 s for the same code without slots and
  0.45 s with the Python engine.
- The native binary reads token definitions from JSON via `JSON parse` and
  `DataTree` (`childKey:` for literal keys). Lexer logic not expressible as a
  table — hex/float number scanning, identifier vs. type-name classification, the
  `_` wildcard — stays in code, exactly as in `lexer.py`.

## Own tests

`tests/*Tests.yeet` are this tool's own YeetTest suites: Cursor, the String extensions and the scanner's record protocol.
Run them with `yeet test` in this folder (or `python3 ../yeetc.py test`). The
platform build runs them on every gated build, in its `tools` phase
(`yeet-platform test tools:lexer`), whether or not the binary is
rebuilt — a build product without a test project fails that phase.
