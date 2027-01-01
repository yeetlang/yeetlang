# Yeet.Core — a platform module (compulsory)

A wad of native modules only, hosted by the platform (platform modules design v0.1). Yeet.Core is Core — the prelude: part of the compulsory set (Core + Foundation, §7.4), always installed. Moved out of `platform/stdlib` in step P6, which emptied and removed the stdlib.

`yeet test` runs its Yeet suites; `yeet-platform test Yeet.Core` runs them and `tests/cpp` against the scratch SDK; the gate runs both for every installed module.

## Language semantics: Int and String (decided, ADV §1/§2)

**`Int` is a 64-bit signed integer that WRAPS on overflow.** Arithmetic that
exceeds the 64-bit range wraps around in two's-complement (the same rule as Java),
it is never undefined behaviour. This is enforced by building all generated C++
with `-fwrapv`, so the optimiser can never assume overflow "cannot happen". Two
operations cannot be expressed as a wrap and therefore *throw* a catchable
`Exception` instead: `INT64_MIN / -1` and `INT64_MIN % -1` (the mathematical
result is out of range), and `Math.abs(INT64_MIN)`. Converting a `Float` to an
`Int` (`toInt`, `rounded`, `floor`, `ceiling`, and `Math.floor/ceil/round`) throws
if the value is NaN, infinite, or outside the `Int` range, rather than producing a
garbage value. Integer division or modulo by zero throws, as before.

**`String` is a sequence of BYTES (UTF-8), not of Unicode code points.** This is a
deliberate, documented choice — the byte APIs are honest about it:

- `length`, `charAt:`, `byteAt:`, `substring…:`, `reversed`, `split:`, `padLeft:`
  / `padRight:`, and indexing all operate on **bytes**. For ASCII text byte and
  code-point counts coincide; for text with multibyte characters (e.g. `"héllo"`)
  `length` is the byte count (6), not the character count (5), and slicing or
  reversing by byte can split a multibyte sequence.
- `uppercased` / `lowercased` fold ASCII only; bytes ≥ 0x80 are left unchanged.
- When you need Unicode code points, decode the bytes explicitly rather than
  indexing the `String` directly.

Treat a `String` as a UTF-8 byte buffer: safe to store, concatenate, compare and
pass through unchanged; use byte offsets deliberately, and do code-point-aware work
only where you have decoded it. Full Unicode-aware `String` operations (grapheme-
or code-point-indexed `length`/`charAt`/`reversed`, Unicode case folding) are a
possible future addition and would be a breaking change to these semantics.
