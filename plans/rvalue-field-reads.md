# Rvalue struct field reads

## Goal

Allow reading fields from Copy struct temporaries such as `Make().Y`, nested chains, constructor/method/match results, and generic constructors, while keeping owned temporaries and write/borrow/method receiver restrictions.

## Design

- Sema `checkExpr(Member)` previously required `readableBase` (a place root, `try`, or `EnvLoad`) and rejected all rvalues with `E0328`. It now allows a non-readable base when the base type is a struct and `!program_.isMove(baseType)`; owned/Move rvalue bases still report `E0328` ("rvalue owning struct"). Non-struct bases keep the existing "member access requires a struct" diagnostic.
- Because `placeRoot` still returns null for rvalue members, existing assignment/borrow/mutability paths continue to reject writes (`E0322`), `in`/`ref` borrows (`E0361`), and method receivers (`E0406`) without new rules.
- Codegen adds `isLvalueExpr` mirroring the readable-base shapes (`Var`, `Index`, `EnvLoad`, `Try`, lvalue `Member` chains). `emitLvalueAddress(Member)` evaluates a non-lvalue base with `emitStructValue` (which returns a temporary pointer in `RAX` for calls, constructors, aggregate match results, array literals, and nested rvalue members), moves it to the destination register when needed, and adds the field offset. `emitStructValue` reuses the same path, so nested rvalue reads, passing a rvalue field by value, and reading scalar/aggregate/str fields work; the base expression is evaluated once and temporary frame slots ride the existing expression-scoped `nextSlot_` reset.
- No ownership, layout, ABI, or runtime changes: Copy structs have no drop obligations and the base temporary stays within the expression.

## Verification

- Positive `tests/cases/rvalue_field_reads.nife` (Linux + Wine exit 42): function-returned structs, direct constructor results, nested `MakeLine(1).B.X`/`A.Y`, `str` field reads and indexing, combined arithmetic reads, passing rvalue aggregate fields by value, generic constructor `Box::<i32>(7).Value`, array-of-struct locals, struct method results returning structs (`factory.Make(2).Y`, `factory.MakeLine(1).B.X`), aggregate match-expression results and direct `match (...) { ... }.field`, and field reads inside loops.
- Compile-fail fixtures: renamed `struct_member_rvalue_owned` (`E0328` for owned/Move rvalue base), `struct_member_rvalue_assign` (`E0322`), `struct_member_rvalue_borrow` (`E0361`); existing `struct_member_nonstruct` (`E0328`) and rvalue method receiver diagnostics (`E0406`) remain.
- Unit tests: `method_tests` updated (Copy rvalue field read clean; owned rvalue base still `E0328`).
