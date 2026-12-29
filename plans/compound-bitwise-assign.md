# Compound bitwise and shift assignments

Goal: add `&=`, `|=`, `^=`, `<<=`, and `>>=` compound assignment operators for integer
Nife values and user-defined `BitAnd`/`BitOr`/`BitXor`/`Shl`/`Shr` operators.

## Implementation

- Lexer/token: add `AmpEq`, `PipeEq`, `CaretEq`, `LtLtEq`, `GtGtEq` tokens, longest-match
  scanning (`<<=`/`>>=` before `<<`/`>>`).
- Parser: include the new tokens in `isAssignOp` (right-associative assignment parser
  already handles them).
- Sema: map compound tokens in `tryUserCompoundAssign` to `BitAnd`/`BitOr`/`BitXor`/
  `Shl`/`Shr` for user operators; reject integer-only compound operators on floats with
  `E0323`; keep same-type RHS checking and field/index restrictions.
- Codegen: map tokens in `compoundOp` so generic compound lowering uses existing
  `emitBinaryOp` bitwise/shift emission; register-update fast paths stay limited to
  arithmetic ops.
- Tests: positive runtime/exit-code case covering every integer width and all five
  operators plus user-defined compound bitwise operator; compile-fail cases for float
  operands and type mismatch; compile on Linux and Windows/Wine.
- Arc Nife parser/syntax highlighting follow-up (separate repo) so editor diagnostics
  accept the new operators.

## Verification

- Build `nifec`; run focused `tests/run_tests.py --filter compound --require-windows`
  (new case names) and existing arithmetic/operator/bitwise filters.
- `tests/libraries.py --require-windows`, `tests/applications.py --require-windows`.
- Update README operator table/docs and CHANGELOG.
