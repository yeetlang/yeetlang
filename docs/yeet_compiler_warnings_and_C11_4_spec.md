# Compiler Warnings (idiom/style) + C11.4 behavioral re-anchor — spec v1.0

**Decision reached :** Yeet does **not** get a separate `yeet lint` tool or a
clippy/PHPStan-style static analyzer. The idiom/style tier lands as **compiler warnings**
through the existing `_warn` machinery, surfaced by `yeet check` — the Rust/Go model, and
consistent with Yeet's "checks live in the compiler" identity. The scorecard's C11.4
"lint" leg is renamed to **static analysis** and detected **behaviorally** (does `check`
warn on legal code?) rather than by sniffing for a `lint` verb.

Part of this is **built** in this session (see
Status); the rest is specced for a follow-up.

---

## 0. Why this shape (the terminology that settled it)

"Lint" names two different tools: a parse-check (`php -l` → Yeet's `yeet check`) and a
static analyzer (`clippy`/`go vet`/PHPStan). Yeet's strict compiler already does the
*correctness* half of static analysis (null-safety, exhaustiveness, strict-catch, overflow)
at compile time. What a permissive-language analyzer adds that Yeet lacked is only the thin
**idiom/style** residue — legal, compiling code that's probably-a-mistake or untidy. Rust
emits those as compiler warnings; Go makes some compile errors. Yeet already has the
emission machinery (`codegen.py::_warn`, the resolver `warnings` list; unused-*imports*
already warn). So the residue folds into the compiler as a few more warnings — no new tool,
no `lint` verb, no new vocabulary.

---

## 1. The warning-detector set

Each detector is a small check that calls `self._warn(line, message, hint)` when it matches.
Warnings are **non-fatal** (exit stays 0), surfaced by `yeet check` and `build`, deduped by
the existing `_warned_lines`. Report-only; a `--strict`/`-Werror` escalation is a trivial
later add but **off by default**. The bar for every rule is **near-zero false positives** —
a noisy rule trains people to ignore all warnings.

| Rule | Stage (has the context) | AST shape | False-positive guard |
|---|---|---|---|
| **Y-STYLE-1 redundant boolean compare** ✅ built | `codegen_expressions` (BinaryOp) | `op in ==/!=` and a side is `BoolLiteral` | require an *explicit* `BoolLiteral` operand; never fires on `a == b` |
| **Y-STYLE-2 dead code after return/throw** | `codegen_statements` (statement list) | statements following an unconditional `ReturnStmt`/`ThrowStmt` in the *same* block | only straight-line same-block code; never across `if`/`match` arms; skip trailing `}` |
| **Y-STYLE-3 unused local** | `resolver` (binds locals; where unused-imports already warn) | a local declared and never read on any path | exclude `_`-prefixed names (intentional), params required by a protocol signature, and `self.`-assigned readonly fields |
| **Y-STYLE-4 shadowed variable** | `resolver` (scope stack) | a local whose name shadows an enclosing binding | report only true shadows in nested scopes; allow distinct-scope reuse |

Only Y-STYLE-1 is built in this session (it's airtight — pure AST, no scope needed). The
other three need the stage noted and the guard noted; they are the enrichment path. Each
should ship with golden fixtures: a positive (warns) and a negative (idiomatic code, silent).

### Y-STYLE-1 as built (reference)
In `codegen_expressions.py`, at the top of the `BinaryOp` branch:
```python
if expr.op in ("==", "!=") and (isinstance(expr.left, BoolLiteral) or isinstance(expr.right, BoolLiteral)):
    _bl = expr.left if isinstance(expr.left, BoolLiteral) else expr.right
    _bv = bool(_bl.value); _lit = "true" if _bv else "false"
    _plain = (_bv == (expr.op == "=="))            # ==true / !=false -> expr; else -> negation
    self._warn(getattr(expr, "line", None),
               f"redundant comparison `{expr.op} {_lit}`",
               hint=f"drop it and use {'the expression alone' if _plain else 'its negation (`!…`)'}.")
```
Verified: `yeet check` on `if (ready == true)` → `warning: …: redundant comparison == true`,
exit 0; idiomatic `if (ready)` → no warning.

---

## 2. The C11.4 scorer change (built)

The old probe sniffed for a `lint`/`vet` *verb*, which a strict language that puts the
checks in the compiler can never satisfy — it measured the tool, not the capability. Fixed:

- **Rubric (Layer 1):** the leg is renamed from "lint" to **"static analysis — quality
  feedback on legal code beyond hard errors."** Per-language mapping: clippy (Rust), vet
  (Go), PHPStan (PHP), **compiler warnings via `yeet check` (Yeet)**.
- **Scorer (Layer 3):** `_static_analysis_probe(toolchain, fixture)` runs `yeet check` on
  `corpus/C11/C11_4_style_residue.yeet` (compiles, but contains `== true`) and credits the
  leg iff **check exits 0 AND emits a `warning:`**. Deterministic, and it tracks the real
  implementation: red before the detector landed, green after.
- **Asymmetry, by design:** `fmt`/`doc`/`dep-update` stay **verb-detected** (they are real
  commands you invoke); **static analysis is behavior-detected** (it lives in the compiler).
  Each leg is measured the way that capability actually manifests.

L3 threshold unchanged: ≥3 of the 4 quadrant legs. Yeet is now **3/4** (fmt, doc,
static-analysis; dep-update is the remaining, optional leg) → **C11.4 = L3**.

---

## 3. Status

**Built & verified this session:**
- Y-STYLE-1 (redundant boolean) in `codegen_expressions.py`; surfaces in `yeet check`, exit 0, no false positive on idiomatic code.
- C11.4 behavioral static-analysis probe + leg rename in `scorers/c11_dx.py`; fixture `corpus/C11/C11_4_style_residue.yeet`.
- Full board re-run on the current build: **C11.4 L2→L3**. (Separately, C05.3 L2→L3 because the current build now enforces catch-type classification — unrelated to this work; its stale corpus label was refreshed. See the scoreboard CHANGES.)

**Specced, not built (enrichment):** Y-STYLE-2/3/4 (dead code, unused local, shadowing),
each with its stage and guard above. None is needed for the L3 — Yeet already surfaces
quality warnings on legal code (pre-existing unused-import + the new redundant-compare) —
they deepen the capability.

**Explicitly not done (by decision):** no `yeet lint` verb, no separate static-analysis
tool, no rename of `yeet check`.

---

## 4. Note on the pre-existing capability
The static-analysis leg does **not** rest solely on the new detector: Yeet already warned on
unused imports (a quality warning on legal code). The verb-sniffing probe simply couldn't
see it. So the main correction was the probe; Y-STYLE-1 enriches an existing warning family.
