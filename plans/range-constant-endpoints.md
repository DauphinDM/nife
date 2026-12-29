# Constant endpoints for integer range patterns

## Goal

Allow integer range pattern endpoints to be named constants in addition to stringless integer literals, e.g. `Cfg.Lo..=Cfg.Hi`, `NLo..=-1`, `-10..NLo`, with exact scrutinee-type checks, existing constant diagnostics, and empty/overlap tracking. Also fix exclusive-range interval bounds so adjacent exclusive/inclusive ranges are correctly treated as disjoint during reachability analysis.

## Design

- Parser: range parse after a literal uses a `parseRangeEnd` helper accepting an integer literal, negated integer literal, or dotted identifier path. A bare identifier immediately followed by `..`/`..=` enters the path branch (rather than being parsed as a binding) and starts a range with `rangeStartPath`; qualified/start constant paths and literal starts both parse a range end. Pattern AST gains `rangeStartPath`/`rangeEndPath`; `clonePattern` copies them. Bool/string starts and open-ended forms still report `E0440`.
- Sema `checkPattern`: range endpoints with paths resolve through `ConstEval` lookup (`E0465` private/unknown-qualified/unknown, `E0332` ambiguous); values must have the exact scrutinee type (`E0310`) and integer kind. Resolved constant bits feed the same ordered-key empty-range check (`E0440`) and overlap test. Literal endpoints keep existing signed/unsigned width/range checks. Negated or arithmetic constant expressions as endpoints are not accepted.
- Sema `checkMatchArms`: exclusive ranges now convert the end key to `endKey - 1` when building the reachable interval, matching the codegen `< end` condition; adjacent ranges such as `0..2` and `2..4` no longer falsely report overlap, while `1..=5` followed by constant `3` still reports `E0422`.
- Codegen/layout/ABI unchanged: constant endpoints are resolved to `literalBits`/`rangeEndBits` before existing range comparison emission.

## Verification

- Extended `tests/cases/range_patterns.nife` (Linux + Wine exit 42): qualified/constant ranges on i32/i64 (`Tests.Lo..=Tests.Hi`, `30..=Tests.Limit`, `NLo..=-1`, `-10..Tests.NLo`, `Tests.WLo..=Tests.WHi`) and adjacent exclusive/inclusive ranges (`0..2`, `2..4`, `4..=5`).
- New compile-fail fixtures `range_pattern_unknown_constant` (`E0465`), `range_pattern_wrong_constant_type` (`E0310`), `range_pattern_constant_empty` (`E0440`), `range_pattern_constant_overlap` (`E0422`).
- Extended `pattern_match_tests.cpp` (`testRanges` and constant collection in `analyzeFiles`): clean named-constant ranges + adjacent exclusive ranges, constant diagnostics.
- Targeted `range`/pattern/generic/unit checks plus full `run_tests.py --require-windows` before merge.
