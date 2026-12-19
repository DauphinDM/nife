# Structs M1: value structs (first language-completeness milestone)

## Goal

Add deterministic value-only, non-owning structs to Nife without breaking existing syntax/semantics: declarations, C-like layout, positional construction, field read/write, local copies/nesting, `in`/`ref` parameters, mutations, diagnostics, and Linux+Windows tests. No heap ownership inside structs, no methods/generics/enums/classes yet.

## Syntax and rules

```nife
public struct Point { public i32 X; private i32 Y; }
public struct Rect { public Point Min; public Point Max; public i64 Tag; }
mut Point p = Point(3, 4);
Point q = p;
r.Min.X = 5;
private i32 Sum(in Point p) => p.X + p.Y;
private void Shift(ref Point p, i32 dx) { p.X = p.X + dx; }
```

- Field visibility defaults private (same namespace) like functions; optional `public`/`private`. Fields are scalar numeric/bool/str or nested structs; reject `void`/`buffer`/layouts overflow (buffer fields later).
- Constructor `TypeName(args...)` reuses identifier-call syntax; exact declaration-order positional fields; constructs into temp before overwriting destination so self-swap `p = Point(p.Y, p.X)` works; zero padding deterministically.
- Layout: bool size1/align1, i32/u32/f32 size4/align4, i64/u64/f64/str size8/align8, nested structs recursively; alignUp offsets, final size rounded to max align. No packing, empty structs rejected, recursive/cyclic layout rejected.
- Frame slots stay 8-byte cells: direct struct local consumes ceil(size/8) cells starting at localSlot; address = RBP+slotDisp+fieldOffset; `in`/`ref` params are pointers (existing mode-to-U64 ArgLayout) and existing borrow rules apply (`ref` only variable/mutable root). Struct locals are copy values with no drop/owners entry; mutable whole reassignment allowed; immutable/in fields reject writes.
- Reject M1: by-value struct params/returns (E0345/E0346), struct exports/native signatures (E0391/E0393 positive scalar allowlist fix; E0385), methods/`this`, struct equality/casts/ternary/discard/index base, enum/interface/impl remain unsupported E0210.
- `Type` becomes small value `{Kind kind; int structId; std::string name;}` preserving `Type::I32`-style constants and equality; dynamic `typeName`; add `isAggregate`. Add AST `Member`/`Construct` or equivalent field metadata, `StructField`/`StructDef`, `Program.structs`.
- Sema prepass registers structs/functions and rejects conflicts/duplicates; resolves field/signature types with namespace/usings/visibility; computes layouts + cycle detection; resolves function signatures; then checks bodies. Diagnostics: E0316 duplicate struct/field/conflict, E0317 recursive layout, E0318 private struct, E0319 illegal field (void/buffer/overflow), E0326 empty struct, E0327 unknown field, E0328 member access non-struct/rvalue, E0329 private field, E0335 constructor arity, E0336 discard struct, E0337 ternary struct, E0345/E0346 by-value param/return, E0385 extern struct, plus existing E0320/E0322/E0323/E0361/E0391/E0393.

## File changes

- `src/frontend/ast.h`: value Type + structs/fields/member/construct metadata.
- `src/frontend/parser.{h,cpp}`: parse `struct` declarations/fields, qualified type names, member postfix `.field` after primary; remove Struct from skipUnsupportedItem; keep Enum/Interface/Impl E0210; file usings on struct defs.
- `src/frontend/sema.{h,cpp}`: `types_` map + struct collection/prepass/layout/cycle check; constructor/member checking/visibility/mutability; slot width for direct struct locals; reject struct by-value params/returns/exports/extern; update assignment/checkBorrow/operators/ternary/discard.
- `src/driver/driver.cpp`: move `file.structs` into Program alongside functions.
- `src/codegen/codegen.cpp`: `emitStructAddress` for direct/indirect roots; scalar field loads/stores; temp-based construct/copy with unrolled 8/4/1-byte copies; struct-aware VarDecl/whole assignment; exclude aggregates from loop register placement/inliner/isLeaf/isPure; Member/Construct conservative in mutation scans/bounds proofs; keep Windows frame probes/ABI.
- No lexer/token/emitter/runtime changes. Tests: `tests/cases/structs_values.nife`, `structs_layout_types.nife`, `structs_refs.nife`, `structs_loops_scopes.nife`, multi-file namespace public/private tests via applications harness; compile_fail cases for each diagnostic; replace `struct_unsupported.nife` with enum/interface/impl negative; unit `struct_layout_tests.cpp` optional.

## Phasing after M1

M2 by-value params/returns + SysV/Windows aggregate ABI and exports/native interop; M3 owned fields (buffer) moves/drop/partial moves/RAII; M4 methods/impl/this, enums/pattern matching, generics/monomorphization, traits/interfaces, deterministic ref-count classes.
