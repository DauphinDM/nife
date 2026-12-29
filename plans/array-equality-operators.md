# Array equality for nominal elements with user-defined operators

## Goal

Extend structural `==`/`!=` for matching Copy fixed arrays to Copy struct and payload-enum elements that provide an accessible user-defined equality operator, preserving operator lookup, `!=` derivation, diagnostics, and nested-array/literal behavior without layout or ABI changes.

## Design

- Sema `Sema::resolveArrayEquality(Expr&, const Type&, bool inequality)` walks nested array types to the leaf element:
  - numeric scalars, `bool`, payload-free scalar enums, and `str` keep built-in equality (`arrayEqualityOp = -1`);
  - Copy struct/payload-enum leaves resolve operators through existing `lookupOperator` in the current function's namespace/`using` context;
  - array `==` requires accessible `Eq` (`E0404` private, `E0482` ambiguous, `E0313` missing);
  - array `!=` checks explicit `Ne` first (using it with `arrayEqualityOpNegated = true`), then falls back to `Eq` derivation, matching scalar operator precedence;
  - results are stored on `Expr::arrayEqualityOp`/`arrayEqualityOpNegated`, reset in generic template `cloneExpr`.
- Both equality paths call the resolver: built-in `checkExpr` binary equality and operator-aware `checkBinaryWithOperators`. The latter now checks an array literal against the opposite array operand before generic checking, fixing `arr == [..]`/`[..] == arr` when any user-defined equality operator exists.
- Codegen `emitArrayEquality` passes the resolved element operator through recursive `emitArrayCompare`:
  - nominal leaf levels reserve two stack temporaries, copy the current left/right elements by value from cursor pointers, build a synthetic internal `Call` expression, and invoke existing `emitAggregateCall` so System V and Windows aggregate ABI handling is reused;
  - the returned bool jumps to the shared mismatch label on `== 0` for `Eq` predicates or on nonzero for explicit `Ne` predicates; other elements keep scalar/`str`/float/nested logic;
  - loops, early exit, operand-once evaluation, `!=` result inversion, and slot restoration remain shared with built-in array equality.
- No new runtime symbols, layout/ABI changes, or unrolling for large arrays.

## Verification

- New positive `tests/cases/array_equality_operators.nife` (Linux + Wine exit 42): custom struct `operator ==` ignoring one field, nested arrays, array literals both sides, payload-enum `operator ==` with `match`, operand-once side-effect counts, 70-element loop arrays, explicit `operator !=` structs, and `!=`-only element types.
- New `array_equality_operator_missing.nife` compile-fail (`E0313`, `==` missing while only `!=` exists); existing `array_equality_struct`/`_payload_enum` `E0313`, `_move` `E0703`, `_mismatch` `E0310` remain.
- `tests/unit/array_tests.cpp`: clean and diagnostic coverage for struct/payload-enum operators, nested arrays, explicit/derived `!=`, unrelated operators, and scalar-enum built-in precedence.
- `tests/unit/operator_tests.cpp`: imported public array equality operator codegen symbol, ambiguous `E0482`, private imported `E0404`, and array `!=` using explicit `$op$Ne$` instead of `$op$Eq$` on Linux and Windows.
- Targeted `array` and `operator` filters with `--require-windows`, then full `run_tests.py --require-windows` before merge.
