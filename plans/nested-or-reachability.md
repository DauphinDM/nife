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
- Add a recursive `checkOrAlternativeReachability` walk over each valid top-level pattern, carrying the root query pattern, root type, prior-row context and ancestor `Or` choice overrides:
  - Top-level `Or` alternatives are checked in order against preceding unguarded match rows plus earlier top-level alternatives; when recursing into a chosen root alternative it becomes the query root for that branch.
  - Nested `Or` alternatives are checked both (a) with the enclosing full pattern context using `isPatternUsefulWithOverrides` (override map selects ancestor and current `Or` choices, so preceding match rows and earlier outer alternatives that subsume the nested alternative are seen), and (b) against earlier sibling alternatives of the same `Or` via `isPatternUseful(localEarlier, alt, resolvedType)`.
  - Report `E0422` via the deduplicating `reportUnreachable` message when an alternative adds no value; skip recursion into that redundant alternative to avoid cascading diagnostics.
  - Recursively visit `subpatterns` and struct field patterns to find nested `Or` nodes; `isPatternUsefulWithOverrides` applies override entries whenever the `Or` node pointer reaches the query front during matrix traversal, and query totality collapse is skipped while overrides are active so a total enclosing pattern cannot hide an overridden nested `Or` choice.
- Safety gates: require no `seenElse` and no `checkPattern` errors for the pattern; whole-pattern usefulness is checked even if shallow coverage reported an error, `reportUnreachable` deduplicates exact locations, and nested traversal is skipped when the enclosing non-`Or` pattern is already reported unreachable (preventing cascaded diagnostics) while top-level `Or` alternatives still walk independent nested patterns. Still never emits a false unreachable diagnostic for ranges/budget exhaustion (the usefulness matrix stays conservative).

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
  - guarded prior arm does not subsume a later unguarded `Or` alternative; guarded current-arm duplicate is still rejected;
  - comma-separated arm alternatives, nested bool/scalar/string `Or` duplicates, generic-enum clone `Or` duplicate, malformed pattern fallback gate, total enclosing struct pattern hiding nested overrides, and no cascades after enclosing/root unreachability (exact `E0422` count checks: 1, 2, 0, plus enclosing-total and shallow-sibling-plus-nested cases).

## Verification plan

- Build `cmake --build build --parallel 8`.
- Unit `pattern_match_unit`; Linux filters `pattern`, `payload`, `enum_pattern`, `match_guard`.
- Full `python3 tests/run_tests.py --nifec build/nifec --require-windows`.
- Integrated review before merge; record whether full default CTest and native Windows execution were run (do not claim unrun checks).

## Risks and limits

- Earlier alternatives of nested ancestor `Or` nodes are not materialized as virtual prior rows; coverage from siblings at each node and from preceding top-level rows/earlier top-level alternatives is checked, while deeper cross-ancestor sibling subsumption remains conservative.
- As before, scalar ranges and budget/depth/row caps return useful conservatively.

## Verification results

- Build succeeded; `pattern_match_unit` passed including final total-enclosing override and anti-cascade exact-count cases.
- Focused Linux (`--no-windows`): `pattern` 139/0, `payload` 110/0, `enum_pattern` 33/0, `match_guard` 53/0; updated positives compile/run.
- Integrated review fixes: `820678c` context-aware nested overrides and per-location dedupe; `07504e4` exact-count/context/bool/scalar/string/comma/guarded/malformed tests; `dec970a` skip query total collapse under overrides and suppress cascades; `b601f30` total-enclosing/anti-cascade regressions. Final re-review clean.
- Full `python3 tests/run_tests.py --nifec build/nifec --require-windows` passed 2343/0 with `windows_runtime=yes`. Full default CTest was not run; native Windows execution remains unverified beyond Wine.
- Inventory: 183 positive cases and 977 compile-fail fixtures.
