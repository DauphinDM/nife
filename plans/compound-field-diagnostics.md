# Compound field diagnostics

## Goal

Non-numeric struct, payload-enum, and scalar-enum field compound assignment must
be rejected with `E0323` whenever no matching user operator applies, regardless
of unrelated operator declarations, instead of silently skipping codegen
(aggregates) or performing integer arithmetic (scalar enums). Keep matching
Copy operators working on pure field chains and preserve existing diagnostic
precedence for Move values, impure field paths, and result/type mismatches.

## Root cause

`tryUserCompoundAssign` returned early on `!hasOperatorKind(kind)` before its
Move, pure-field-path, and exact lookup checks. The local-assignment fallback
still diagnosed non-numeric locals, but the field/index assignment branch had no
fallback after `tryUserCompoundAssign` returned false, so aggregate field
compound assignments emitted no code and scalar-enum fields reached
`emitPlaceCompound` integer lowering. Adding any unrelated operator kind made
`hasOperatorKind` true and changed the same program to `E0323`.

## Fix

- `src/frontend/sema.cpp`: remove the `!hasOperatorKind(kind)` early return so
  `tryUserCompoundAssign` always applies Copy/pure-path validation and exact
  lookup; add the missing `E0323` ("compound assignment is not supported on
  fields") fallback to the nominal field branch if it still returns false.
  Matching Copy operators still rewrite to one operator call plus assignment;
  Move/impure-path diagnostics (`E0481`) and mismatch diagnostics (`E0310`)
  retain precedence. Scalar-enum fields without a matching operator now reject
  with `E0323` instead of lowering as integers; locals/array elements remain
  rejected with their existing messages.
- `src/codegen/codegen.cpp`: defensive guards throw internal `logic_error`
  instead of silently skipping aggregate compound assignment or lowering a
  non-numeric place compound.

## Tests

- `tests/unit/operator_tests.cpp`: exact-code/message checks for struct,
  scalar-enum, and payload-enum fields with no operator and with an unrelated
  operator (`E0323`), Move field and Move local (`E0481`), impure member path
  (`E0481`), struct/scalar-enum/payload-enum locals (`E0323`), struct/enum array
  elements (`E0323`), plus AST rewrite checks for matching user operators on
  struct/scalar-enum/payload-enum fields.
- `tests/unit/array_tests.cpp`: non-numeric struct/enum/payload-enum array
  element compound rejections (`E0323`).
- Compile-fail fixtures: `compound_field_struct.nife`,
  `compound_field_enum.nife`, `compound_field_payload.nife`, and
  `compound_field_unrelated_operator.nife` (`E0323`).
- `tests/cases/operator_compound.nife` (exit 42): extends matching-operator
  runtime coverage with scalar-enum and payload-enum fields (including field
  methods).

## Documentation

Updates `lib/README.md`, `README.md`, `tests/README.md` (inventory 183 positive
cases, 983 compile-fail fixtures, 21 `pattern_*`), `CHANGELOG.md` Unreleased
Fixed, and this plan index link.

## Verification

- `cmake -S . -B build -DCMAKE_BUILD_TYPE=Release && cmake --build build --parallel 8`
- `ctest --test-dir build --output-on-failure -R '^(operator_unit|array_unit)$'`
  passed 2/2.
- `python3 tests/run_tests.py --nifec build/nifec --filter operator --require-windows`
  passed 117/0 (`windows_runtime=yes`).
- `python3 tests/run_tests.py --nifec build/nifec --filter array --require-windows`
  passed 121/0 (`windows_runtime=yes`).
- `python3 tests/run_tests.py --nifec build/nifec --filter compound --require-windows`
  passed 61/0 (`windows_runtime=yes`).

Full suite/default CTest and native Windows execution remain for the conductor
(Windows checks run under Wine only).
