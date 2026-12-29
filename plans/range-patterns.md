# Integer range patterns in match

## Goal

Support integer range patterns (`low..=high` inclusive, `low..high` exclusive) over `i32`, `i64`, `u32`, and `u64` scrutinees, including negative signed literal bounds, or-patterns, match expressions, guards, and nested payload/struct subpatterns, with range/empty/overlap diagnostics and signed/unsigned width-correct codegen.

## Design

- Lexer/tokens: add `DotDot` (`..`) and `DotDotEq` (`..=`), emitted before single `.`. `lexNumber` only treats `.` as a float separator when the next character is not `.`, so `1..=2`/`1..2` lex as integer plus range tokens instead of a malformed float. Existing member access, ternaries, and float literals are unchanged.
- AST: `Pattern` gains `literalIsRange`, `rangeInclusive`, `rangeEndNegated`, `rangeEndOverflow`, `rangeEndValue`, and `rangeEndBits`; the existing low-bound fields (`literalValue`/`literalNegated`/`literalOverflow`) are reused for the start. `clonePattern` copies all fields for generic instantiation.
- Parser `parsePatternPrimary`: after a literal start (integer, negative integer, bool, or string), `..`/`..=` parses an integer end (optional unary `-` + integer) and marks a range. Bool/string starts and missing/non-integer end bounds report `E0440` through parser recovery (open-ended ranges were added in `open-range-patterns.md`). Literal starts without a range operator keep existing behavior.
- Sema `checkPattern`: shared `resolveBound` validates both endpoints with the same signed/unsigned 32/64-bit range rules as single literals (`E0302` overflow/out of range, `E0310` negative unsigned bound). Range patterns require an integer scrutinee (non-integer scrutinees report `E0310` integer range pattern error). Ordered keys map signed two's-complement values into monotonic unsigned keys; empty inclusive (`start > end`) and exclusive (`start >= end`) ranges report `E0440`. Resolved bounds are stored as scrutinee-width bits.
- Sema `checkMatchArms`: tracks reachable integer intervals (`NumericRange` using the same ordered keys) per unguarded arm; a single integer literal is `[v, v]`. Any new literal/range overlapping an earlier reachable literal/range reports `E0422` and is not added; guarded arms do not commit ranges/overlap (consistent with guard semantics). Boolean literal bookkeeping, string duplicate bookkeeping, wildcard/binding/or coverage, and non-exhaustive diagnostics (`E0423`; integer ranges do not by themselves prove exhaustiveness) are unchanged.
- Codegen `emitPattern`: loads the value and, for a range, compares against the low bound and jumps to `failure` on `value < start` (signed `L`, unsigned `B`), then against the high bound and jumps on `value > end` (inclusive signed `G`/unsigned `A`) or `value >= end` (exclusive signed `GE`/unsigned `AE`). 32-bit bounds use `cmpImm`; 64-bit bounds use `movRi R10` + `cmpRr`, preserving existing literal comparison style. Works through or-pattern emission and nested aggregate patterns unchanged.
- No layout, ABI, ownership, runtime helper, or symbol changes.

## Verification

- Positive `tests/cases/range_patterns.nife` (Linux + Wine exit 42): i32 inclusive/exclusive/negative bounds, overlapping-free or-range alternatives, nested payload enum and struct field ranges, i64 negative/positive large ranges, u64 wide ranges, guard success/failure, loop with statement-range match; generic clone `GenericRange<T>` exercises `clonePattern`.
- Compile-fail fixtures: `range_pattern_empty_inclusive`/`range_pattern_empty_exclusive`/`range_pattern_bool`/`range_pattern_string`/`range_pattern_open_start` (`E0440`), `range_pattern_negative_unsigned` (`E0310`), `range_pattern_overflow` (`E0302`), `range_pattern_overlap_literal`/`range_pattern_overlap_after` (`E0422`).
- Unit `pattern_match_tests.cpp` (`testRanges`): clean analysis for all integer widths, nested struct/payload ranges, generic clone, guard non-coverage; diagnostic checks for empty/overlap/overflow/open-start/bool/string/unsigned-negative; struct range pattern.
- Targeted unit/pattern/range integration with `--require-windows`, then full `run_tests.py --require-windows` before merge.
