# Or-pattern alternative reachability

Status: implemented on `feat/nested-or-reachability`, based on `development` after PR #68. Scope: extend nested `E0422` reachability to `Or` alternatives at the top level and nested inside enum payloads/struct fields; no parser, AST, codegen, ownership, layout, or ABI changes.

## Goal

The reachability fallback added in PR #68 checks whole top-level patterns against preceding match rows, but alternatives inside one `Or` pattern were not checked against earlier alternatives. Cases still missed:

```nife
match (p) {
    Paint.Solid(Color.Red) | Paint.Solid(Color.Red) => 1, // second alt redundant
    Paint.Solid(Color.Green) => 2,
    Paint.Clear => 3,
}
```

```nife
match (p) {
    Paint.Solid(Color.Red | Color.Red) => 1, // nested second alt redundant
    Paint.Solid(Color.Green) => 2,
    Paint.Clear => 3,
}
```

```nife
match (p) {
    Paint.Solid(Color.Red) => 1,
    Paint.Solid(Color.Red) | Paint.Solid(Color.Green) => 2, // first alt covered by prior row
    Paint.Clear => 3,
}
```

## Implementation

`src/frontend/sema.cpp`:

- Generalize `isPatternUseful` to take an explicit matched type, so the same usefulness matrix can check nested `Or` alternatives against their own `Pattern::resolvedType` (e.g. `Color` payload or `bool` field), not only the outer scrutinee type.
- Add a recursive `checkOrAlternativeReachability` walk over each valid top-level pattern:
  - For an `Or` node, check each alternative in order against earlier alternatives **plus** any passed outer rows (preceding unguarded match rows for a top-level `Or`; none for nested `Or` nodes).
  - Report `E0422` via the existing `reportUnreachable` message when an alternative adds no value; skip recursion into that redundant alternative to avoid cascading diagnostics.
  - Recursively visit `subpatterns` and struct field patterns to find nested `Or` nodes.
- Run only under the existing safety gate: no `seenElse`, no diagnostics emitted by `checkPattern`/shallow coverage for the pattern, and the whole pattern is useful (if the whole pattern is redundant, report it once as before). Still never emits a false unreachable diagnostic for ranges/budget exhaustion (the usefulness matrix stays conservative).

Existing message text/locations for shallow `E0422` diagnostics are unchanged. Tests/positives remain compatible; no existing positive required edits.

## Tests and fixtures

- New compile-fail `E0422` fixtures:
  - `pattern_or_duplicate_alternative.nife`: duplicate top-level `Or` alternatives with nested `Color.Red`.
  - `pattern_or_nested_duplicate.nife`: duplicate alternatives inside a nested payload `Or` (`Color.Red | Color.Red`).
  - `pattern_or_prior_subsumed.nife`: top-level `Or` alternative covered by a preceding unguarded arm while another alternative keeps the whole pattern useful.
- Extend `tests/unit/pattern_match_tests.cpp` `testCoverage`:
  - top-level duplicate and prior-row-subsumed `Or` alternatives;
  - clean distinct top-level/nested `Or` alternatives and clean nested enum coverage;
  - nested duplicate `Or` inside struct field payloads;
  - guarded prior arm does not subsume a later unguarded `Or` alternative.

## Verification plan

- Build `cmake --build build --parallel 8`.
- Unit `pattern_match_unit`; Linux filters `pattern`, `payload`, `enum_pattern`, `match_guard`.
- Full `python3 tests/run_tests.py --nifec build/nifec --require-windows`.
- Integrated review before merge; record whether full default CTest and native Windows execution were run (do not claim unrun checks).

## Risks and limits

- Nested `Or` alternative checks compare only against earlier alternatives within that same `Or` node; an alternative covered by a preceding outer match row but not by sibling alternatives is not diagnosed yet (top-level `Or` alternatives do see preceding rows).
- As before, scalar ranges and budget/depth/row caps return useful conservatively.
