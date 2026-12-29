# Scalar match patterns

## Goal

Let `match` (statement and expression forms) work on scalar integer and `bool` scrutinees with literal and qualified-constant patterns, or-patterns, guards, bindings, wildcards, and literal subpatterns inside enum/struct patterns.

## Design

- AST `Pattern::Kind::Literal` stores parsed integer/bool literal data (`literalValue`, `literalIsBool`, `literalNegated`, `literalOverflow`) and the sema-resolved `literalBits` at the scrutinee width. Generic clones copy these fields.
- Parser accepts integer literals, optional unary `-` before an integer, and `true`/`false` in pattern position; float/string literal patterns report `E0440`. Bare identifiers remain bindings; qualified paths stay `Path` and sema resolves them as constants when the scrutinee is scalar.
- Sema `checkPattern` validates literal type/range:
  - bool literals require `bool`; integer literals require `i32`/`i64`/`u32`/`u64`; negative literals are rejected on unsigned types.
  - signed/unsigned limits match runtime literal checking (`E0302` out of range); bits are masked to the scrutinee width.
  - qualified paths try `ConstEvaluator::lookup`; a matching i32/u32/i64/u64/bool constant becomes a `Literal` pattern with its stored bits, type mismatches report `E0310`, unknown/ambiguous/private constants `E0465`/`E0332`. Paths that name enum variants fall through to existing enum-pattern diagnostics.
  - Literal patterns against enum/struct scrutinees report `E0440` (preserving existing fixture codes).
- `checkMatchArms` accepts `i32`/`i64`/`u32`/`u64`/`bool` scrutinees, tracks duplicate literal values across reachable arms (`E0422`), and requires a wildcard/binding/or-pattern or `else` for scalar exhaustiveness (`E0423`), except that `true` and `false` together cover `bool`. Guards do not commit coverage; `E0420` remains for other types.
- Ownership `matchFlow` for scalar scrutinees walks arms in source order: each non-irrefutable arm has a match edge to its body and a fallthrough edge to the next arm; guarded arms branch through the guard condition; `else`/irrefutable arms stop fallthrough. Backedge/fixed-point move analysis and view/borrow tracking reuse existing CFG logic.
- Codegen: `stageValue` stores scalars with the type's actual width (fixing 64-bit staged scalars); `emitPattern` for `Literal` loads the field at the pattern address and compares 32-bit/bool values with an immediate or 64-bit values through `R10`; sequential arm testing already handles guards and or-patterns. Nested literal patterns reuse the payload/field address offsets.

## Verification

- Positive `tests/cases/scalar_match_patterns.nife` (Linux + Wine exit 42): i32/i64/u32/u64/bool statement and expression matches, negative literals, min/max i32, large i64/u64 values, or-patterns with literals and constants, guarded arms with fallthrough and side-effect ordering, bool exhaustiveness via true+false, bool constant patterns, nested literal payload patterns (`Shape.Line(0, 0)`, `Shape.Line(1, y)`), wildcard-or pattern, typed binding.
- Compile-fail fixtures: `scalar_match_non_exhaustive` (`E0423`), `scalar_match_duplicate_literal` (`E0422`), `scalar_match_literal_range` (`E0302`), `scalar_match_type_mismatch` (`E0310`), `scalar_match_negative_unsigned` (`E0310`), `scalar_match_unknown_constant` (`E0465`), `scalar_match_constant_type` (`E0310`), `scalar_match_float_literal` (`E0440`), plus renamed `match_scrutinee_f64` (`E0420`) replacing the old i32 fixture.
- Unit fixtures updated: enum_match_tests non-scalar scrutinee uses `f64`; payload_enum_tests nested literal payload pattern is now a clean test and non-scalar match expression uses `f64`.
