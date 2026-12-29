# Copy aggregate conditional expressions

## Goal

Allow `cond ? a : b` to produce Copy structs, Copy payload enums, and Copy fixed arrays (including nested arrays, arrays of Copy nominal elements, and array-literal branches) without changing layout, ABI, ownership, or C ABI boundaries. Retire the old aggregate `E0337` rejection while keeping Move/buffer/delegate restrictions.

## Design

- Sema `Expr::Kind::Ternary` keeps `checkPair` for branch unification (array-literal branches use the opposite branch's type or the surrounding expected type) and keeps existing `E0375` buffer, `E0703` Move, and `E0314` void diagnostics. Copy `Struct`, `PayloadEnum`, and `Array` results are now accepted; remaining aggregate `Delegate` results retain `E0337` (`conditional expressions cannot produce a delegate`).
- Codegen adds `emitAggregateTernary(Expr&)` invoked from `emitStructValue` (and `genExpr` rejects aggregate ternary like aggregate match, because aggregate values flow through `emitStructValue`):
  - reserves a stack result temporary sized for the aggregate, then evaluates the condition and jumps to the else label;
  - saves/restores flow state across branches like scalar ternary, evaluating only the selected branch with `emitStructValue`, copying its result bytes into the result temporary;
  - resets `nextSlot_` after each branch so branch temporaries reuse slots safely, joins flow state at the shared end label, returns the result temporary address in `RAX`, and keeps it reserved until the caller consumes the aggregate;
  - no fast-path changes to scalar ternary; fields/indexing/equality/method calls/copies reuse existing aggregate paths.
- No new runtime helpers, symbols, layout, ownership rules, or ABI changes.

## Verification

- Positive `tests/cases/aggregate_ternary.nife` (Linux + Wine exit 42): struct branches, nested member/method access on ternary results, Copy result independence, condition-once and lazy branch side-effect counts via `NextBool`/`MakeSmall`/`Bounce`, argument passing, array branches with both literal sides and expected-type propagation, element ternaries, arrays of structs, mixed bool/color/str/nested-grid struct, arrays of scalar enums/nested grids, payload-enum ternary + match, nested payload-enum ternary, and large 70-element struct copy/return (`PickBig`).
- Compile-fail: retired `struct_ternary.nife`/`enum_payload_ternary.nife` (`E0337` rejection); added `ternary_move_struct.nife`/`ternary_move_array.nife` (`E0703`) and `delegate_ternary.nife` (`E0337`). Existing `ownership_ternary.nife` buffer `E0375` remains.
- Unit tests: `payload_enum_tests.cpp` payload-enum ternary now clean; `array_tests.cpp` sema coverage for Copy struct, array, nested array, array literal branch, and Move struct/array `E0703`.
- Targeted array/payload/enum/delegate filters and units, then full `tests/run_tests.py --nifec build/nifec --require-windows` before merge.
