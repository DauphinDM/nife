# Range pattern reachability union

## Goal

Fix top-level `match` arm coverage so integer range/literal reachability uses
the union of earlier reachable intervals: a new range or top-level `Or`
alternative is `E0422` only when fully covered by that union, partially
overlapping ranges remain reachable and extend the union, and a union covering
the full ordered integer domain acts as a catch-all so later wildcard/binding
arms, `_`/`else`, and covered patterns are diagnosed unreachable. This replaces
the old "any overlap is unreachable" and "only a single full-domain range is
catch-all" rules without changing nested range reachability or codegen.

## Design

- `checkMatchArms` reuses the existing top-level `scalarIntervalFor` interval
  semantics (signed/unsigned 32/64-bit ordering keys, open-ended bounds,
  exclusive end conversion, valid empty open-start exclusive-minimum ranges
  such as `u32 ..0` and `i32 ..MIN`, malformed/unsupported conservatism).
- A new `rangeUnionCovers` helper checks whether a sorted interval union covers
  `[lo, hi]` without gaps; `armRanges` holds the raw reachable intervals shared
  across literals, ranges, comma patterns, and top-level `Or` alternatives in
  the arm (and copied across arms as before).
- A valid new interval fully covered by `armRanges` reports the existing
  `E0422` `unreachable match pattern` at the pattern/alternative location and
  is not added. Otherwise it is appended and reachable, including partial
  overlaps.
- After appending, if `rangeUnionCovers(armRanges, 0, domainMax)` succeeds, the
  arm records `armCatchAll` and fills `armCovered` just like the old single
  full-domain span. Committed unguarded state propagates to later arms so
  `_`/binding patterns, later covered literals/ranges/alternatives, and `else`
  arms report `E0422` with the existing messages and order. Guarded arms still
  never commit coverage/ranges/catch-all state.
- Nested range reachability (`isPatternUseful` and the integer scalar matrix
  partition) is untouched, as are bool/string scalar handling, codegen,
  ownership, layout, and ABI surfaces.

## Tests and docs

- Unit `pattern_match_tests.cpp`: partial-overlap acceptance (`2` then
  `1..=3`, `..=5` then `3..`, `0..=1 | 1..=2`, two partial ranges, literal/Or
  shared arm state); fully covered `E0422` (`1..=3` then `2`, `..=5` then
  `3..=5`, union of multiple earlier ranges, prompt example `..=5`/`6..=10`
  then `7..=8`, covered Or alternatives); full split exhaustiveness and later
  `_`/binding/`else`/literal unreachability; signed/unsigned i32/u32/i64/u64
  min/max splits; empty `..MIN`/`..0` rows not covering; guarded arms not
  covering; exact message/count/order checks; nested partial range overlap
  conservatism.
- Positive `tests/cases/range_patterns.nife` (exit 42): removed now-unreachable
  `_` arms from full splits (`OpenRange`, `OpenWide`, `OpenLocal`) and added
  runtime precedence checks for partial overlaps (`PartialOverlap`,
  `OpenPartialOverlap`, `OrPartialOverlap`) plus full-split runtime checks
  (`SplitFull`, `SplitOr`).
- Compile-fail fixtures `range_pattern_overlap_literal.nife` and
  `range_pattern_open_end_overlap.nife` repurposed to fully covered pairs so
  they still fail `E0422`; inventory remains 183 positive cases and 977
  compile-fail fixtures.
- Updated `lib/README.md`, `README.md`, `tests/README.md`, and this plan link in
  `plans/README.md`; added `CHANGELOG.md` Unreleased entries.

## Verification

- `cmake -S . -B build -DCMAKE_BUILD_TYPE=Release && cmake --build build --parallel 8` succeeded.
- `ctest --test-dir build --output-on-failure -R '^(pattern_match_unit|payload_enum_unit|enum_match_unit|match_guard_unit)$'` passed 4/4.
- `python3 tests/run_tests.py --nifec build/nifec --filter range_pattern --require-windows` passed 59/0 with `windows_runtime=yes`.
- `python3 tests/run_tests.py --nifec build/nifec --filter pattern --require-windows` passed 149/0 with `windows_runtime=yes`.
- `python3 tests/run_tests.py --nifec build/nifec --filter payload --no-windows` passed 110/0 (3 Windows skipped).
- `python3 tests/run_tests.py --nifec build/nifec --filter match_guard --no-windows` passed 53/0 (2 Windows skipped).
- Full suite/default CTest and native Windows execution left to the conductor.
