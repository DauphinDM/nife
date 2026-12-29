# Enum constant discriminants

## Goal

Let enum variant discriminants use the compile-time constant evaluator instead of only integer literals: `Base`, `Cfg.Limit`, `-Hidden`, `1 << 4`, `Base * 2 + 1`, ternaries, and numeric casts typed as `i32`.

## Design

- Parser stores the explicit discriminant as an expression (`EnumVariant::explicitValueExpr`) instead of evaluating `[-]Integer` inline.
- `ConstEvaluator::evaluateDiscriminant` evaluates the expression as `i32` in the enum's namespace/usings with diagnostics quieted; any failure maps to `E0414` at the expression location so existing decimal/float/overflow/underflow fixtures keep their code.
- `Sema::validateEnumDeclaration` validates names and emptiness only; `Sema::resolveEnumDiscriminants` assigns explicit/auto values and checks duplicates/overflow.
- Constant evaluation now runs right after imports are resolved and before generic/payload resolution, so concrete and generic enum templates get resolved values before any struct field or expression can instantiate a template. `validateEnumDeclaration`/template validation does not need discriminant values.
- Evaluation failure keeps the deterministic error location even if variants later transpose; next value advances from the assigned value as before.

## Verification

- Positive `tests/cases/enum_constants.nife`: literals, named/private/qualified constants, arithmetic/shift/bitwise, numeric cast, ternary, payload and generic enum templates, match dispatch, equality, delegates, Linux + Wine exit 42.
- Compile-fail fixtures proving exact resolved values through duplicate detection: `enum_const_duplicate`, `enum_const_expression_duplicate`, `enum_const_negative_duplicate`; plus `enum_const_overflow` (auto increment after `Max`), `enum_const_type` (i64 constant), `enum_const_nonconstant` (unknown name), `enum_const_call` (function call).
- Existing `enum_*` fixtures (349 enum-filtered checks), `const_*` (107), `import_*` (53), and unit targets `enum_match_unit`, `payload_enum_unit`, `const_eval_unit`, `imports_unit`, `generic_method_unit`, `enum_method_unit`, `pattern_match_unit`, `array_unit` pass with `--require-windows` where applicable.
