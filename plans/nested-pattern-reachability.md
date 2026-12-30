# Nested pattern reachability diagnostics

Status: implemented on `feat/nested-pattern-reachability`, based on `development` after PR #66/#67. Scope: extend `E0422` unreachable-pattern checking to nested enum, struct, bool, and scalar patterns using a conservative usefulness matrix; no codegen, ownership, layout, or ABI changes.

## Goal

The shallow coverage pass in `checkMatchArms` reports duplicate top-level variants/literals and some nested `Or` alternatives, but cannot see when a whole nested pattern is already covered by preceding rows. For example:

```nife
match (p) {
    Paint.Solid(Color.Red) => 1,
    Paint.Solid(Color.Red) => 2, // now E0422
    Paint.Solid(Color.Green) => 3,
    Paint.Clear => 4,
}
```

or a nested `Or` row subsuming a later row:

```nife
match (p) {
    Paint.Solid(Color.Red | Color.Green) => 1,
    Paint.Solid(Color.Red) => 2, // now E0422
    Paint.Clear => 3,
}
```

The nested exhaustiveness matrix from PR #67 proves coverage of all remaining values. Reachability needs the dual test: is there any value matched by the current pattern that is not matched by preceding unguarded rows?

## Implementation

`src/frontend/sema.cpp`:

- Extract the existing type-aware totality helper (`patternTotal`, bool/enum coverage helpers, including `true | false`, finite enum `Or`, and total struct patterns) to `checkMatchArms` scope so both exhaustiveness and reachability use the same semantics.
- Add a `useful` matrix query with a conservative work/depth/row budget:
  - Base: all columns consumed -> useful only when no prior row remains.
  - Type-aware total pattern cells normalize to wildcards; `Or` queries are useful when any alternative is useful; prior `Or` rows expand into rows up to the row cap.
  - If a prior row is total over all remaining columns, the query is covered (not useful).
  - Wildcard query over bool/enum/struct checks every constructor; over a scalar column it reduces to the default (wildcard-head) rows.
  - Constructor queries specialize prior rows and recurse over payload/field columns plus remaining sibling columns; query subpatterns come from the same resolved pattern metadata.
  - Bool/integer/string literal queries compare exact literal values at the nested column width (`i64`/`u64` keep all 64 bits; no outer-match 32-bit mask); integer/string ranges and unexpected/malformed forms return "useful" conservatively. Budget, depth, or row-cap exhaustion also returns "useful" (never emits a false unreachable diagnostic).
- Maintain `priorRows` across arms: only unguarded arms commit their patterns. Inside an arm each pattern is checked against `priorRows` plus earlier patterns in that arm; guarded arms still diagnose duplicates within themselves/against prior unguarded arms but are not committed for later arms.
- Only run the matrix fallback when the pattern's `checkPattern` and shallow coverage checks emitted no diagnostics (`diags_.errorCount()` unchanged), so existing error priorities and malformed-pattern behavior remain intact. Shallow `E0422` diagnostics keep their exact messages; the fallback uses `reportUnreachable` (`unreachable match pattern 'Path'` or generic message).

No parser, AST, codegen, ownership, layout, or ABI change.

## Existing positives updated

Stronger nested reachability correctly flags redundant catch-all/total arms that earlier compiled only because nested coverage was shallow:

- `tests/cases/pattern_generics.nife`: remove redundant `_` and `Tagged {}` arms after exhaustive nested patterns.
- `tests/cases/pattern_option_result.nife`: remove redundant `_` fallback arms after exhaustive nested `Option`/`Result` matches.
- `tests/cases/pattern_or_alternatives.nife`: remove redundant `_`/`Container {}` arms after exhaustive nested `Or` rows.
- `tests/cases/pattern_struct_patterns.nife`: remove redundant `Node {}` after exhaustive `State.Busy`/`Idle` matches.

Behavior/output of all positive executables is unchanged (exit 42).

## Tests and fixtures

- New compile-fail fixtures (expect `E0422`):
  - `pattern_nested_unreachable.nife`: nested duplicate `Paint.Solid(Color.Red)` arm.
  - `pattern_nested_or_unreachable.nife`: nested `Color.Red | Color.Green` row subsuming later `Color.Red`.
  - `pattern_nested_struct_unreachable.nife`: total nested struct pattern subsuming a later `Color.Red, true` row.
- Extend `tests/unit/pattern_match_tests.cpp` `testCoverage`:
  - duplicate nested enum payload; clean full coverage unchanged;
  - nested `Or` subsumption; catch-all `_` after nested exhaustive coverage;
  - guarded prior arm does not subsume later unguarded duplicate;
  - struct field subsumption and clean non-subsumed counterpart;
  - nested scalar/string/bool literal duplicates and string non-duplicate clean case;
  - nested `i64`/`u64` literals sharing low 32 bits (struct and enum payload) remain reachable while equal wide literals still report `E0422`.

## Verification plan

- Build `cmake --build build --parallel 8`.
- Focused units and filters (Linux and `--require-windows`): `pattern_match_unit`, `pattern`, `payload`, `enum_pattern`, `match_guard`.
- Direct Linux/Wine runs of updated positive cases and new negative fixtures.
- Full `python3 tests/run_tests.py --nifec build/nifec --require-windows`.
- Integrated review before merge; record whether full default CTest and native Windows execution were run (do not claim unrun checks).

## Risks and limits

- Usefulness was conservative for nested scalar ranges in this slice (returned useful rather than risking false `E0422`); the follow-up below makes nested integer literal/range/`Or` queries exact using bounded interval-union product coverage.
- Work budget exhaustion returns useful (may miss an unreachable diagnostic on pathological patterns but never hangs or rejects a value).
- Deeper nested `Or` alternative duplicates within a single top-level pattern remain governed by existing reachability checks unless the whole pattern is covered.

## Verification results

- Build succeeded; `pattern_match_unit` passed, including nested duplicate/`Or`/struct/bool/scalar/string reachability cases, guard exclusion, and wide `i64`/`u64` literal width regressions.
- Linux focused filters (`--no-windows`): `pattern` 133/0, `payload` 110/0, `enum_pattern` 33/0, `match_guard` 53/0.
- Updated positives `pattern_generics.nife`, `pattern_option_result.nife`, `pattern_or_alternatives.nife`, and `pattern_struct_patterns.nife` still exit 42; the three new `E0422` fixtures fail with expected code on both compile targets.
- Integrated review found the nested literal width mask bug; fixed in `ecf5453` with `3140c28` regressions and re-review clean.
- Full `python3 tests/run_tests.py --nifec build/nifec --require-windows` passed 2337/0 with `windows_runtime=yes` after the fix.
- Final inventory: 183 positive cases, 974 compile-fail fixtures. Full default CTest was not run, and native Windows execution remains unverified beyond Wine.

## Follow-up: nested scalar range reachability

Implemented on `feat/nested-range-reachability` without touching the nested
exhaustiveness solver, witness formatting, parser/AST, codegen, ownership,
layout, or ABI.

- `isPatternUsefulWithOverrides` now handles integer query columns directly
  (literal/range/wildcard/binding and nested `Or` alternatives after the
  existing query-Or split) by reusing `scalarIntervalFor` ordering keys for
  `i32`/`i64`/`u32`/`u64`. It collects all earlier expanded rows' scalar
  intervals (wildcards/bindings cover the full domain, prior `Or` alternatives
  are already expanded, total patterns normalize to wildcards, empty
  open-start rows contribute nothing), partitions the query interval (full
  domain for wildcard/binding queries) at clipped row boundaries into at most
  256 cells, charges the existing 200000 usefulness work budget including
  `scalarRows.size()` per cell scan, and for every cell recurses on all
  remaining columns with the rows that cover that cell. The query is useful if
  any cell's remaining query is useful, so multi-column products require
  coverage of every cell (for example `i32`+`bool` needs both `true` and
  `false` rows; `Pair` needs both `X` and `Y` products).
- Full coverage reports the existing `E0422` at the existing root/alternative
  location with existing message/order/dedupe rules; partial overlaps remain
  reachable and extend coverage, guards never commit prior rows, and nested
  `Or` alternatives still use context overrides plus sibling checks. Unsupported,
  malformed, overflow, both-open, cell-cap, and work-cap states return useful
  (never a false `E0422`). Wildcard/binding integer fields now use full-domain
  interval coverage, so total nested full-domain range/grid queries after full
  partitions and total nested bool `Or` queries collapsed to wildcards by
  total-query pruning report one root `E0422` rather than staying conservative
  or reporting per-alternative bool `Or` errors.
- Empty open-start ranges stay conservative/non-diagnosed: prior empty rows add
  no coverage, and empty query ranges return useful (preserving the existing
  `nested_match_exhaustiveness.nife` rows after full nested coverage and positive
  semantics). `E0422`/`E0423` diagnostics, witness text, and codegen output are
  unchanged.
- Extends `pattern_match_unit` with covered nested literal/range, union of
  earlier rows, partial overlaps, wildcard/binding prior rows, mixed bool and
  two-integer product coverage, nested/prior `Or`, signed/unsigned min/max,
  exclusive/open/empty ranges, guarded rows, total nested full-domain range/grid
  queries after full partitions, total nested bool `Or` root diagnostics,
  malformed/overflow/cell-cap/work-cap fallbacks, and exact
  count/message/order/no-duplicate checks. Extends
  `tests/cases/nested_match_exhaustiveness.nife` (exit 42) with runtime partial
  overlap, guard, multi-column product, nested `Or`, and payload-enum range
  precedence checks. Adds `pattern_nested_range_unreachable.nife` and
  `pattern_nested_range_literal_unreachable.nife` (`E0422`), bringing inventory
  to 183 positive cases and 979 compile-fail fixtures.
- Verification: Release configure/build succeeded; focused units
  `pattern_match_unit`/`payload_enum_unit`/`enum_match_unit`/`match_guard_unit`
  passed 4/4; `--filter range_pattern --require-windows` 59/0
  (`windows_runtime=yes`), `--filter pattern --require-windows` 153/0
  (`windows_runtime=yes`), `--filter nested_match_exhaustiveness
  --require-windows` 25/0 (`windows_runtime=yes`), `--filter payload
  --no-windows` 110/0 (3 Windows skipped), `--filter match_guard --no-windows`
  53/0 (2 Windows skipped). Full suite/default CTest and native Windows left to
  the conductor.
