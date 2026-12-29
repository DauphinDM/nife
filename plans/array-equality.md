# Structural equality for fixed arrays

## Goal

Support built-in `==`/`!=` structural comparison for matching Copy fixed arrays, including numeric scalars (IEEE float behavior), `bool`, scalar enums, `str` content equality, nested arrays, and array literals on either side when the other operand supplies the expected type.

## Design

- Sema adds `arrayEqualitySupported(type)` recursively accepting numeric scalars, `bool`, `str`, and payload-free scalar enums; nested arrays recurse. Both equality paths (built-in `Binary` and `checkBinaryWithOperators` when any user `Eq`/`Ne` operator exists) check Move arrays first (`E0703`), then comparable Copy arrays (`E0313` for unsupported struct/payload-enum elements). `checkPair` checks an array literal against the opposite operand's array type so `[1, 2] == arr` and `arr == [1, 2]` both parse/check with expected context; mismatched lengths/types keep `E0310`.
- Equality stays a `Binary` node for arrays (no string rewrite); codegen intercepts `EqEq`/`BangEq` with array operand types in `genExpr`.
- Codegen `emitArrayEquality` evaluates the left array value once, copies it into a stack temporary, evaluates the right array value once and stores its pointer, then calls recursive `emitArrayCompare(arrayType, leftPtrSlot, rightPtrSlot, mismatchLabel)`:
  - allocates cursor/count stack slots per array level; for `length > 1` loops with pointer increments and count decrement;
  - nested arrays recurse with child pointer slots;
  - `str` elements load both values and call `$Str.Equal`, jumping to mismatch on zero;
  - scalar integer/bool/scalar-enum elements load both values and compare with `cmpRr` at the element width, jumping on not-equal;
  - float elements use existing `emitFloatBinary` `==` semantics so NaN mismatches and signed zero equality match scalar float rules.
- `emitArrayEquality` emits equal/mismatch result labels producing `i32` 0/1 in `RAX` for `EqEq` or inverted for `BangEq`, restores stack slots, invalidates state, and works in expression/condition/guard contexts (condition helpers fall back to `genExpr`). No layout, ABI, ownership, runtime helper, or unrolling for large arrays.

## Verification

- Positive `tests/cases/array_equality.nife` (Linux + Wine exit 42): i32 arrays, equal/unequal, `!=`, array literals both sides, length-1, nested `[[i32;2];2]`, `str`, `bool`, scalar enum, f64 NaN/`-0.0`, f32, side-effect count (each operand evaluated once), large 70-element `i64` loop arrays, bool result variables.
- Compile-fail fixtures: `array_equality_move` (`E0703`), `array_equality_struct`/`array_equality_payload_enum` (`E0313`), `array_equality_mismatch` (`E0310`); retired old `array_equality.nife` rejection fixture.
- Extended `tests/unit/array_tests.cpp` clean/diagnostic assertions for all supported/rejected array equality forms.
- Targeted `array` filter/unit checks with `--require-windows`, then full `run_tests.py --require-windows` before merge.
