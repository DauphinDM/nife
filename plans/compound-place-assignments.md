# Compound assignments on numeric fields and array elements

## Goal

Support built-in compound assignment (`+= -= *= /= %= &= |= ^= <<= >>=`) on numeric struct fields and fixed-array elements, evaluating the place once, bounds-checking once, reading the old value before the RHS, and storing the result at the saved address. Preserve existing user-defined compound operator rewriting and reject unsupported targets with `E0323` (numeric type/op errors) and `E0325` (buffer indexing).

## Design

- Sema `Assign` place path (`Expr::Kind::Assign` with `Member`/`Index` LHS): built-in numeric compound ops are accepted when `isNumeric(lhsType)` and `integerOnly` ops reject floats. Non-numeric nominal fields still go through `tryUserCompoundAssign`; non-numeric/nominal indexed elements and invalid numeric ops report `E0323` with field/element-specific messages. Buffer compound indexing keeps `E0325` in `checkIndex` (message clarified to buffer-specific).
- Codegen adds `emitPlaceCompound`: evaluates `emitLvalueAddress(*e.a)` once, spills the address, loads the old value, evaluates `e.b`, applies `emitBinaryOp(compoundOp(e.op), t)` with RAX=old, RCX=RHS, reloads the saved address, and stores via `storeField`. `genExpr` routes scalar `Index`/`Member` compound assignments to this helper before existing aggregate/indexed/Member paths; scalar variables keep their existing optimized path. `compoundOp` maps `+=` etc. to binary tokens. Saves/restores stack slots (`nextSlot_ = dest`) and calls `invalidateForCall()` as existing place assignments do.
- `opSpelling` now formats `+= -= *= /= %=` used in diagnostics.
- No AST, ownership, parser, layout, ABI, or runtime changes; ownership's place assignment analysis already models member/index assignment as mutation.

## Verification

- Positive `tests/cases/compound_place_assignment.nife` (Linux + Wine exit 42): all operators on nested struct fields/floats, array field and element ops, mut method receiver fields/elements, `ref` struct/array parameters, nested arrays in a `for` loop, array-of-struct field compound, index/RHS side-effect counts (each once, old read before RHS via `Touch(ref a)` alias), u32/i64/u64/i64 widths, f32/f64 arithmetic.
- Compile-fail fixtures: `compound_field_bool`/`compound_field_float_shift`/`compound_index_float_mod`/`compound_index_bool` (`E0323`), `buffer_compound` (`E0325`); old `struct_field_compound`/`array_compound` E0323/E0325 fixtures retired because those forms are now valid.
- Unit updates in `array_tests.cpp`: clean analysis for numeric field/index ops and `E0323`/`E0325` rejects.
- Targeted checks plus full `run_tests.py --require-windows` before merge.
