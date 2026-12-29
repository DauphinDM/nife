# Structural equality for Copy structs, payload enums, and arrays

## Goal

Implement built-in structural `==`/`!=` for matching Copy structs and Copy payload enums, extending the existing structural array equality to nested combinations of Copy structs, payload enums, fixed arrays, scalars, and `str`. Accessible user-defined operators retain precedence at every nominal type; Move, mismatch, private/ambiguous, and unsupported-leaf diagnostics remain unchanged; no layout, ABI, ownership, runtime helper, or C ABI changes.

## Design

- Sema replaces `Expr::arrayEqualityOp`/`arrayEqualityOpNegated` with per-type `EqualityOpBinding { Type type; int functionIndex; bool negated; }` entries in `Expr::equalityBindings`, cleared by generic template `cloneExpr` and repopulated during body checking.
- `Sema::resolveEquality(Expr&, const Type&, bool inequality)` recursively resolves the requested comparison mode:
  - numeric scalars, `bool`, payload-free scalar enums, and `str` use built-in equality (scalar-enum user operators remain ignored);
  - arrays recurse into their element;
  - structs/payload enums first consult `lookupOperator` in the current function's namespace/`using` context: `!=` checks explicit `Ne` first (`negated=true`), then `Eq` (`negated=false`); `==` checks `Eq` only. `Private` reports `E0404`, `Ambiguous` reports `E0482`; when not found, resolution recurses into all struct fields in declaration order or all payload-enum variant payload fields, tracking active struct/enum ids and stopping silently on revisits so invalid recursive layouts keep their `E0317`/`E0428`/`E0506` diagnostics without stack overflow or misleading equality errors;
  - an unsupported leaf (for example a delegate field) reports one `E0313` at the expression location naming the offending type.
- Both equality paths use the resolver: built-in `checkExpr` binary equality and the fallback paths of `checkBinaryWithOperators`. Top-level direct user-operator lookup/derivation in `checkBinaryWithOperators` stays first, so a struct with only `operator ==` still derives top-level `!=` as `!(Eq)`, while a struct with only `operator !=` compared with `==` falls back to field-by-field structural comparison. Move aggregates report `E0703` before structural resolution. Array literal opposite-side/expected-type handling in `checkPair` and operator-aware checking is preserved.
- Codegen replaces `emitArrayCompare`/`emitArrayEquality` with:
  - `emitValueCompare(const Expr& root, const Type& type, int leftPtrSlot, int rightPtrSlot, uint32_t mismatchLabel)`: loops/cursors/count slots for arrays; typed scalar/bool/scalar-enum loads or IEEE `emitFloatBinary(EqEq)` for floats; `$Str.Equal` for `str`; for nominal types with a binding, copies both values to stack temporaries and calls `emitAggregateCall` on a synthetic internal `Call`; for structs without a binding, recurses fields at `StructField.offset`; for payload enums without a binding, compares the `i32` tag then dispatches variants and recurses only the selected variant's payload fields at `def.payloadOffset + variant.payloadOffsets[i]`; saves/restores `nextSlot_` at every recursion level and invalidates state after calls.
  - `emitAggregateEquality(Expr&)` for same-type struct/payload-enum/array `==`/`!=`: evaluates left once into a stack temporary, then right, maps mismatch/equal to bool `0`/`1` with `!=` inversion, restores slots, and invalidates state. `genExpr` intercepts aggregate equality; `emitIntComparison` is restricted to scalar enums so payload-enum equality cannot be lowered as a scalar comparison.
- No layout, ABI, runtime, or ownership changes.

## Verification

- Positive `tests/cases/structural_equality.nife` (Linux + Wine exit 42): struct and payload-enum equality/inequality across i32/str/bool/scalar enum/float (`NaN`/`-0.0`)/nested struct/array/padded fields; payload tags, unit variants, nested payload enums, struct/str/float payloads; arrays and nested arrays of structs/payload enums with literals on either side; ternaries; generic `Box<i32>`/`Box<str>` and const-generic `Pair<i32, 2>`; operand-once side-effect counts; nested field operator precedence (custom `Key ==` ignoring Tag inside outer structs/arrays/payload enums), explicit field `!=` selection, only-`Ne` outer `==` field fallback, and Copy result independence.
- Compile-fail fixtures: retired `struct_equality`, `enum_payload_equality`, `array_equality_struct`, `array_equality_payload_enum`, `array_equality_operator_missing`; added `struct_delegate_equality`/`array_equality_delegate_field` (`E0313`), `struct_equality_move` (`E0703`), and recursive-layout equality regressions `struct_recursive_equality` (`E0317`) and `enum_payload_recursive_equality` (`E0428`); retained `array_equality_move` (`E0703`) and `array_equality_mismatch` (`E0310`).
- Unit tests: `array_tests.cpp` structural struct/payload array cases, only-`Ne`/unrelated-operator clean fallback, delegate-field `E0313`, Move array `E0703`; `payload_enum_tests.cpp` structural payload/nested cases and delegate-field `E0313`; `operator_tests.cpp` nested field lookup/privacy/ambiguity, explicit/first-`Ne` selection and Eq-only fallback codegen symbol checks on Linux and Windows, structural struct clean/Move/delegate sema checks.
- Docs updated in `README.md`, `lib/README.md`, `src/README.md`, `tests/README.md`, `CHANGELOG.md`, and `plans/README.md`.
- Focused verification: build, unit CTests (`array_unit`, `payload_enum_unit`, `operator_unit`, `enum_match_unit`), targeted integration filters (`structural`, `array`, `payload`, `operator`) with `--require-windows`, and compile-fail fixtures; full 15-minute `run_tests.py` left for the conductor before merge.

## Verification evidence

- `cmake --build build --parallel 8` succeeded.
- `ctest --test-dir build --output-on-failure -R '^(array_unit|payload_enum_unit|operator_unit|enum_match_unit)$'`: 4/4 passed; `delegate_unit` also passed.
- `python3 tests/run_tests.py --nifec build/nifec --filter structural --require-windows`: passed=25 failures=0 windows_runtime=yes.
- `--filter array --require-windows`: 119 passed/0 failures.
- `--filter payload --require-windows`: 109 passed/0 failures.
- `--filter operator --require-windows`: 113 passed/0 failures.
- `--filter struct_delegate --require-windows` and `--filter struct_equality --require-windows`: 25 passed/0 failures each (covering `struct_delegate_equality.nife` and `struct_equality_move.nife` on Linux and Wine); `array_equality_delegate_field.nife` was covered by the `array` filter.
- Follow-up regression: `struct_recursive_equality.nife` and `enum_payload_recursive_equality.nife` compile-fail with single `E0317`/`E0428` diagnostics on Linux and Windows/Wine without crashing; focused unit and targeted filters rerun after the fix.
- New positive `tests/cases/structural_equality.nife` also compiled and exited 42 directly on Linux and under Wine; retired E0313 fixtures no longer exist. Full `run_tests.py` was not run here (left for the conductor before merge).
