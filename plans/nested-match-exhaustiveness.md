# Precise nested match exhaustiveness

Status: implemented on `feat/nested-match-exhaustiveness` (based on `development`). Scope: make exhaustiveness checking recurse through nested enum, struct, and bool patterns. Diagnostics, codegen, ownership, layout, and ABI are unchanged.

## Goal

Currently `checkMatchArms` marks a top-level enum variant covered only when every payload subpattern is irrefutable. Valid matches such as

```nife
match (p) {
    Paint.Solid(Color.Red) => 1,
    Paint.Solid(Color.Green) => 2,
    Paint.Clear => 0,
}
```

are rejected with `E0423` even though every value is covered. The checker is conservative but imprecise: nested patterns are never used to prove coverage, and product-like combinations (two payload columns) cannot be proven exhaustive.

This change adds a conservative, sound exhaustiveness fallback using a pattern matrix over constructor columns:

- finite constructors: enum variants (with their payload columns), struct fields, and `bool` (`true`/`false`);
- nested `Or` alternatives are expanded as separate rows;
- guarded arms and `else` arms do not contribute to coverage (existing behavior);
- wildcard/binding patterns stamp wildcard columns for every constructor;
- arity-mismatched enum patterns are treated as wildcard payloads so an existing `E0429` does not also produce a spurious `E0423` (preserves the existing unit test);
- a scalar column (`i32`/`i64`/`u32`/`u64`/`str`) is only proven complete through wildcard/binding rows by the original constructor pass; the follow-up below adds bounded integer-domain partitioning for integer columns with remaining columns, while `str`/floating and top-level scalar literal coverage stay conservative;
- the legacy shallow coverage result is kept as a fast path. The matrix fallback is only consulted when the shallow check says "not exhaustive", so the change can only accept valid matches; it never weakens existing `E0422` duplicate/unreachable diagnostics.

## Implementation

`src/frontend/sema.cpp`:

- Add a local recursive matrix checker in `checkMatchArms` (or an internal helper taking `Program`) for specialized constructor rows:
  - `isCompleteColumns(types, rows)` returns true when every value tuple of the remaining columns is matched by at least one unguarded row.
  - Enum specialization selects matching `Path` patterns by `enumId`/`variant`, splits payload subpatterns into columns, and treats malformed arity as null (wildcard) payload columns.
  - Struct specialization selects matching `Struct` patterns by `structId`, maps resolved `fieldIndex` values into field columns, and fills omitted fields with null.
  - Bool specialization checks `true` and `false` literal constructors.
  - Scalar specialization keeps only wildcard rows, drops the column, and recurses (conservative).
  - A type-aware totality check recognizes bool `true | false`, finite enum `Or` coverage with total payloads, and total struct patterns, and rows whose remaining patterns are all total short-circuit to complete immediately. This prevents deep wildcard payloads from walking the full constructor tree and keeps wide independently-covered bool products from branching into exponential rows.
  - A global matrix work budget bounds total row/call work, and recursion depth / row expansion are capped; exceeding any limit returns false (conservative).
- Build the fallback rows from all unguarded arm patterns (all comma-separated patterns in an arm) and consult it after the existing `std::all_of(covered...)` check.

No parser, AST, type-checking, ownership, or codegen changes are needed; codegen already recursively lowers nested patterns.

## Tests and fixtures

- Add `tests/cases/nested_match_exhaustiveness.nife` (exit 42):
  - enum-of-enum full coverage (`Paint.Solid(Color.Red)`, `Paint.Solid(Color.Green)`, `Paint.Clear`);
  - nested enum/struct patterns and omitted struct fields;
  - product coverage across multiple columns (`Variant(bool, bool)` pairs requiring the matrix, not just single-column recursion);
  - nested `Or` alternatives forming exhaustive coverage;
  - guarded arm excluded from coverage while the unguarded arm completes it;
  - match expression and `alwaysReturns` (no trailing `return` necessary when nested match is exhaustive);
  - `bool` payloads and nested bool pattern alternatives.
- Repurpose `tests/compile_fail/pattern_nested_nonexhaustive.nife` (`E0423`): keep the nested `Paint.Solid(Color)` form but add a third `Color.Blue` variant so it is genuinely non-exhaustive (fixture count unchanged).
- Extend `tests/unit/pattern_match_tests.cpp` `testCoverage` with:
  - clean nested full enum coverage and product bool coverage;
  - still-`E0423` missing nested constructor and guarded-only nested coverage;
  - struct field nested enum coverage with omitted fields;
  - arity-mismatch no-`E0423` preservation;
  - nested scalar literal-only remains conservative `E0423` unless a wildcard is present;
  - a 24-level two-variant payload-enum chain with nested wildcard `Or` coverage completes quickly (review regression for exponential matrix work);
  - a 16-bool payload variant matched with `true | false` per field and a 7-level two-variant enum chain matched with `_` and `true | false` per payload are accepted without row/shortcut regression (review follow-up).
- Update `tests/README.md`, `CHANGELOG.md`, and `plans/README.md` with exact counts and verification evidence.

## Verification plan

- Build with `cmake --build build --parallel 8`.
- Focused units: `pattern_match_unit`, `payload_enum_unit`, `enum_match_unit`, `match_guard_unit`, `generics_unit`.
- Focused filters with `--require-windows`: `pattern`, `match_guard`, `payload`, `enum`, and direct Linux/Wine runs of the new positive case (exit 42).
- `python3 tests/run_tests.py --nifec build/nifec --require-windows` full suite.
- Record whether full default CTest and native Windows execution were run; do not claim unrun checks.

## Risks and limits

- Pattern matrix performance on deeply nested `Or` patterns; capped/conservative fallback prevents pathological blowups.
- Generic pattern clones must already carry resolved variant/struct ids; if an unresolved pattern is encountered, the matrix skips it conservatively (cannot create false exhaustiveness).
- Non-integer nested scalar columns (`str`, floating) and top-level scalar literal coverage remain conservative (wildcard/binding required); top-level scalar coverage is unchanged.
- Integer partition coverage requires the full ordered domain, including signed negatives (for example `..=5`/`6..` for `i32`; `0..=5`/`6..` is exhaustive only for unsigned types).
- Partition cells are capped at 256 boundaries and counted in the global matrix work budget; cap/unsupported/overflow fall back to Unknown (old diagnostic, no witness).
- No change to reachability diagnostics (`E0422`) beyond existing behavior.

## Verification results

- Build: `cmake --build build --parallel 8` succeeded.
- Unit: `./build/nife_pattern_match_tests` and CTest `pattern_match_unit` passed (including the new nested enum/struct/bool matrix cases).
- Pre-merge focused Linux filters: `pattern` 124/0, `enum_pattern` 33/0, `match_guard` 53/0, `payload` 110/0, `generic_enum` 109/0.
- Pre-merge `--require-windows` filter `nested_match_exhaustiveness` passed 25/0 with `windows_runtime=yes`.
- Direct Linux and Wine runs of `tests/cases/nested_match_exhaustiveness.nife` exited 42; the repurposed `pattern_nested_nonexhaustive.nife` reported `E0423`.
- After merging `feat/mutable-pattern-bindings` (PR #66), full `python3 tests/run_tests.py --nifec build/nifec --require-windows` passed 2331/0 with `windows_runtime=yes`.
- Integrated review follow-ups: `69e4ce5` bounded matrix total work, `cba6103` added the 24-level deep regression; `9a611b3` added type-aware total-pattern pruning (`true | false`, finite enum `Or`, total structs), `c3ab6d0` added 16-bool and 7-level wide-product regressions; final re-review clean and post-fix full `run_tests.py --require-windows` passed 2331/0 with `windows_runtime=yes`.
- Inventory at that milestone: 183 positive cases, 971 compile-fail fixtures. Full default CTest was not run, and native Windows execution remains unverified beyond Wine.
- Follow-up `feat/scalar-matrix-exhaustiveness` (bounded integer scalar partition): when the matrix solver reaches an integer column that still has remaining columns, it converts each row's wildcard/binding or supported integer literal/range pattern to an ordered key interval (`scalarOrderKey`/`scalarIntervalFor`, width-correct signed/unsigned min/max, open/inclusive/exclusive/adjacent bounds, Or alternatives already expanded), splits the domain at every interval boundary into at most 256 representative cells, and requires every cell's matching rows to be exhaustive over the remaining columns. An unsupported/malformed/overflowing scalar pattern, non-integer scalar column, row/depth/work overflow, or cell cap returns Unknown and keeps the old `E0423` message without a witness. Valid empty open-start exclusive-min ranges (`u32 ..0`, `i32 ..-2147483648`) are treated as non-matching rows: ignored for coverage/partition/overlap, contributing no cells or witness coverage, while shallow scalar-range overlap avoids the `endKey == 0` underflow; exhaustive matches with such rows are accepted and empty-only partitions stay non-exhaustive. Missing partition cells produce a concrete scalar literal plus the remaining-column witness (e.g. `S { N: 6, B: false }`); existing wildcard-placement witness text and `E0422`/Or reachability behavior are unchanged. The historically reported `i32` example with only `0..=5` and `6..` is not exhaustive (negative `i32` values are uncovered, matching existing top-level scalar coverage which rejects the same split); exhaustive signed partitions such as `..=5`/`6..` are accepted and the incomplete split reports a `-2147483648` witness. No parser/AST/codegen/ownership/layout/ABI changes. Extends `pattern_match_unit` (signed/unsigned min/max, inclusive/exclusive adjacency, open ends, empty open-start rows ignored/no coverage contribution, Or alternatives, struct/enum/two-column partitions, missing-cell witnesses, guarded exclusion, `str`/float conservatism, cell-cap fallback) and `tests/cases/nested_match_exhaustiveness.nife` (exit 42) with no new cases/fixtures (183 positive cases, 977 compile-fail fixtures). Verified: `cmake -S . -B build -DCMAKE_BUILD_TYPE=Release && cmake --build build --parallel 8` succeeded; `ctest --test-dir build --output-on-failure -R '^(pattern_match_unit|payload_enum_unit|enum_match_unit|match_guard_unit)$'` passed 4/4; `python3 tests/run_tests.py --nifec build/nifec --filter pattern --require-windows` passed 149/0 (`windows_runtime=yes`), `--filter nested_match_exhaustiveness --require-windows` passed 25/0, `--filter payload --no-windows` passed 110/0, and `--filter match_guard --no-windows` passed 53/0. Full suite/default CTest left to conductor; native Windows remains unverified beyond Wine.
