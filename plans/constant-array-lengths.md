# Constant array lengths and repeat counts

## Goal

Allow `i32` compile-time constant expressions in fixed-array type lengths (`[T; expr]`) and array repeat counts (`[value; expr]`).

## Design

- `Type` carries an optional shared `arrayLengthExpr` for unresolved parser expressions (`arrayLength == 0` while pending; `typeName` renders `...`); equality includes it so unresolved arrays never compare equal accidentally. `Expr::ArrayRepeat` carries a shared `arrayCountExpr`.
- Parser `parseType` parses `[T; <expression>]` and stores the expression instead of requiring a decimal literal; parser repeat literals store `<expression>` in `arrayCountExpr`. `parseArrayLength` is removed.
- `ConstEvaluator::evaluateConstant(expr, expected, namespace, usings, out)` generalizes the quiet evaluator used for enum discriminants; `evaluateDiscriminant` now calls it.
- Constant evaluation now runs directly after `resolveImports` and before `resolveDelegates`, so every later `resolveType` call (delegate/interface signatures, enum payloads, struct fields/layouts, function signatures, local declarations, generic instances) can evaluate array lengths. `resolveType` evaluates `arrayLengthExpr` as `i32`, requires a positive result, stores `arrayLength`, and clears the expression; failures report `E0700` at the declaration location. Sema's `ArrayRepeat` check evaluates `arrayCountExpr` in the current function context and reports `E0701` on failure or non-positive counts before the existing length/type checks.
- Generic cloning shares the read-only count/length expression objects (`substituteTypeParams` copies `Type`, `cloneExpr` copies `arrayCountExpr`); evaluation happens per concrete declaration after substitution in the declaration's namespace/usings.
- No layout, codegen, ownership, or runtime changes: resolved array types lower exactly like literal-length arrays.

## Verification

- Positive `tests/cases/array_constant_lengths.nife` (Linux + Wine exit 42): public/private/qualified constants, arithmetic/shift/ternary expressions, struct fields and methods, parameters/returns, nested 2D arrays, generic struct `Batch<T>` and payload enum `Event<T>` arrays, repeat literals `[7; N]`, constant lengths in locals.
- Compile-fail fixtures: `array_length_unknown`, `array_length_type`, `array_length_nonconstant`, `array_length_negative`, `array_length_const_zero`, `array_length_i64` (all `E0700`), plus existing `array_zero`/`array_overflow`; repeat counts `array_repeat_unknown`, `array_repeat_const_zero`, `array_repeat_const_type` (`E0701`), plus existing `array_repeat_count`. Removed `array_length_expr.nife` since `[i32; 1 + 1]` is now valid.
- Manual cross-file check: `using AlCfg; [i32; DoubleSize]` compiled from a separate namespace and returned 42.
