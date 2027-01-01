# Yeet-native parser (multi-file project)

A Yeet implementation of the parser. It reads a token-stream file and writes a
JSON AST to stdout, which `../parser.py` reconstructs into `ast_nodes` objects.
It is a faithful port of `parser.py`: same recursive-descent grammar, the same
node positions (`@line:col`), and the same parse-error messages and offending
tokens. The golden-master harness (`tests/parser`) passes byte-for-byte against
both the native binary and the Python parser.

```
parser_app <tokens-file>
```

## Layout

| File              | Contents                                                                 |
|-------------------|--------------------------------------------------------------------------|
| `yeet.json`       | Project manifest. Entry `parser_app.yeet`, output `parser_app`.          |
| `parser_app.yeet` | Composition root. Just `include App;` plus project documentation.        |
| `App.yeet`        | `App` — entry point (`+ main`); reads the token file, runs the parser.   |
| `Tokens.yeet`     | `Token`, `TokenStream` (load/unescape/cursor), `PErr` (parse error).     |
| `Node.yeet`       | `Node` + `NField` generic AST node, `Json` helpers, JSON serialization.  |
| `YeetParse.yeet`  | `YeetParse` — the parser proper (every `parse_*` method).                |

Each class lives in its own file and `include`s its direct dependencies
(`App` → `YeetParse` → `Tokens` + `Node`). The build follows the include chain
from the entry, de-duplicates shared files, and topologically sorts
declarations, so definition order across files does not matter.

## Protocol

### Input (token stream)

`parser.py`'s bridge writes the lexer's tokens to a file, one per line, with the
value field escaped reversibly (`\` → `\\`, newline → `\n`, CR → `\r`, TAB →
`\t`):

```
TYPE<TAB>line<TAB>col<TAB>escapedValue
```

`TokenStream` loads it, unescapes values, and — exactly like `Parser.__init__` —
drops `NEWLINE` tokens so the grammar never sees them.

### Output (AST or error)

On success the parser prints a JSON object tree. Each node is
`{"node": "<DataclassName>", ...fields}`; lists are JSON arrays, `null` is JSON
null. Field *names* match the `ast_nodes` dataclasses but order is irrelevant —
the bridge reconstructs via generic keyword arguments. Any field left at its
dataclass default is simply omitted (and the default is filled on
reconstruction), so `is_const=False`, `params=[]`, `value=None`, etc. are
produced by omission.

On a parse error it prints a single record and exits 0:

```json
{"error":{"msg":"...","type":"RBRACE","value":"}","line":4,"col":5}}
```

which the bridge turns back into a `ParseError` carrying a `Token` with the exact
type, value, and position — so the frozen error golden is reproduced
byte-for-byte.

## Build

From this directory:

```bash
python3 ../yeetc.py build parser_app.yeet -o parser_app
```

The transpiler uses the native parser only from the active SDK — `<sdk>/bin/parser_app`,
which `yeet-platform build tools:parser` builds in the scratch area and `install` copies —
and only when the record beside it (`parser_app.source`) says it was built from this
folder's source as it is now; otherwise it uses the Python parser, which always matches
(`frontend_bins.py`). A binary built here by hand is not picked up: point
`YEET_PARSER_BIN` at it to use it.

## Equivalence

`parser.py` treats the native binary as the source of truth and runs it whenever
it's present. A genuine `ParseError` from the binary is surfaced as normal. If the
binary *malfunctions* (non-zero exit, unparseable output, a crash), the Python
parser transparently finishes the job — so the build still produces an executable
— but the failure is recorded and the process is forced to exit non-zero
(`NATIVE_DIVERGENCE_EXIT_CODE`, currently 3) at teardown, with a one-line
diagnostic on stderr. So a native regression yields **both a working artifact and
a definitive error**, never a silent pass.

This signalling is assumed on. Opt out with `YEET_PARSER_STRICT=0` (or
`false`/`no`/`off`) for a plain silent fallback and a clean exit. A *missing*
binary is not treated as a failure — it just means native isn't built yet, so the
Python parser is used quietly with a normal exit.

The golden-master harness passes against both backends:

```bash
# native (the active SDK's, when current, or via YEET_PARSER_BIN)
python3 ../tests/parser/run_parser_tests.py

# silent python fallback (no binary, clean exit)
YEET_PARSER_BIN=/nonexistent python3 ../tests/parser/run_parser_tests.py
```

Both report `RESULT: green (32 fixtures)` and full AST-node coverage.

## Differential dogfooding

`../tests/parser/diff_native.py` parses every `.yeet` file it can find with *both*
backends and compares their serialized ASTs byte-for-byte — the whole-codebase
check the 32 curated fixtures can't provide. It requires the native binary and
exits non-zero on the first divergence:

```bash
python3 ../tests/parser/diff_native.py            # defaults to the whole repo
python3 ../tests/parser/diff_native.py some/dir   # or any tree of .yeet files
```

## Notes / limits

- Positions are byte offsets via the lexer's `line`/`col`; fixtures and typical
  `.yeet` source are ASCII.
- `FloatLiteral` values are emitted as the verbatim numeric string so
  `json.loads` → `float` matches the Python parser's `float(token.value)`.
- The non-`ASTNode` helper types (`MessagePart`, `MethodParam`, `EnumAssocValue`,
  `CaptureItem`, `EnumLiteralField`) deliberately carry no `line`/`col`, so they
  reconstruct without positions, exactly as the serializer expects.

## Own tests

`tests/*Tests.yeet` are this tool's own YeetTest suites: the token stream, Node/Json, and the grammar (trees, precedence, errors).
Run them with `yeet test` in this folder (or `python3 ../yeetc.py test`). The
platform build runs them on every gated build, in its `tools` phase
(`yeet-platform test tools:parser`), whether or not the binary is
rebuilt — a build product without a test project fails that phase.
