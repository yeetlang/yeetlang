<!-- GENERATED FILE — do not edit by hand.
     Written by platform/transpiler/tools/gen_docs.py from
     platform/modules/Yeet.Core/extern/yeet_core_value.h and
     platform/transpiler/codegen_messages.py (_BOUNDARY_ARG).
     Regenerate: python3 platform/transpiler/tools/gen_docs.py --write -->

# Yeet Value ABI

Every Yeet primitive, and every nullable or untyped value, is carried at runtime as a
single tagged `::Yeet::Core::Value` (`yeet_core_value.h`). A declared object stays a
`shared_ptr<T>` and a typed primitive collection stays its raw `vector<T>`; everything
else is a `Value`. This file is generated from the header and codegen, so it cannot
drift from the implementation — it is informative, not a versioned part of any contract.

## Representation

- `sizeof(Value)` is **16 bytes**.
- The inline-string limit `kSmallMax` is **14 bytes**: a `String` of
  ≤ 14 bytes is stored inline (tag `SmallString`); a longer one is heap-backed (tag `String`).

## Tags (`Value::Tag`)

| Tag | Code |
|-----|------|
| `Null` | 0 |
| `Int` | 1 |
| `Float` | 2 |
| `Bool` | 3 |
| `Enum` | 4 |
| `String` | 5 |
| `SmallString` | 6 |
| `Object` | 7 |

## Native boundary helpers

A Yeet value crossing into a native route is converted by the route's declared
`param_types` (contract **R8**, checked by **B1** `check_boundary_decl`). Each primitive
form maps to exactly one helper, declared in `yeet_core_value.h`:

| Yeet type | Boundary helper |
|-----------|-----------------|
| `Int` | `yeet_arg_int` |
| `Float` | `yeet_arg_float` |
| `Bool` | `yeet_arg_bool` |
| `String` | `yeet_arg_string` |
| `Int?` | `yeet_arg_opt_int` |
| `Float?` | `yeet_arg_opt_float` |
| `Bool?` | `yeet_arg_opt_bool` |
| `String?` | `yeet_arg_opt_string` |

