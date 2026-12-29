# Open-ended integer range patterns

## Goal

Extend integer match range patterns with open endpoints: `..=end` (values <= end), `..end` (values < end), and `start..` (values >= start), including literal, named-constant, and local-constant endpoints, nested/or/guard usage, full-domain catch-all coverage, and correct overlap/empty diagnostics.

## Design

- AST: `Pattern` adds `rangeOpenStart`/`rangeOpenEnd`; `clonePattern` copies them.
- Parser: a leading `..`/`..=` starts an upper-only range (`..=end` inclusive, `..end` exclusive); missing endpoint forms (`..` alone, `..=` without end) report `E0440`. `parseRangeEnd` treats a pattern boundary as an open end for `start..` (lower-only inclusive) and rejects `start..=` without an end bound. Existing literal/negated/constant endpoints work for upper and lower bounds.
- Sema `checkPattern`: open start skips low-bound resolution; open end skips high-bound resolution; `..` alone is rejected by the parser (`E0440`); empty-range validation runs only when both bounds exist (`E0440`); negative/invalid literal bounds and constant type checks apply to the present bound(s).
- Sema `checkMatchArms`: integer intervals use full-domain key bounds (`0..domainMax` with `domainMax` 32/64-bit); open start uses 0, open end uses `domainMax`, and exclusive closed ends use `endKey - 1`. Overlap with any previously reachable interval reports `E0422`. A single interval spanning the full domain marks the arm as catch-all/covered, so later arms/else are unreachable and the match can be exhaustive without a wildcard; partial ranges still require `_`/binding/or/else (`E0423`).
- Codegen `emitPattern`: emits only the bound comparisons that exist (`openStart` skips low compare, `openEnd` skips high compare) using existing widened signed/unsigned compare logic.
- No layout/ABI/runtime helper changes.

## Verification

- Extended `tests/cases/range_patterns.nife` (Linux + Wine exit 42): `OpenRange` (`..-10`, `-10..0`, `0..Tests.Lo`, `Tests.Lo..`), `OpenWide` i64 (`..=-100`, `-99..100`, `100..`), `OpenLocal` using local `const i32 N`, full-domain catch-all `OpenExhaustive` (`0..` on u32).
- Compile-fail fixtures: `range_pattern_open_both`/`range_pattern_open_exclusive_missing_end` (`E0440`), `range_pattern_open_overlap`/`range_pattern_open_end_overlap` (`E0422`), `range_pattern_open_negative_unsigned` (`E0310`); retired `range_pattern_open_start`.
- Extended `pattern_match_tests.cpp` clean/error/open/full-domain assertions.
- Targeted pattern/match/const unit and `range` integration checks with `--require-windows`, then full `run_tests.py --require-windows` before merge.
