# Nested exhaustiveness witness diagnostics

Status: implemented on `feat/nested-exhaustiveness-witness` (based on `development` `ee9c3dd`). Scope: augment `E0423` non-exhaustive match diagnostics with a concrete nested missing-pattern witness when the existing finite-constructor pattern matrix proves fields missing. Diagnostics only; parser, AST, codegen, ownership, layout, and ABI are unchanged.

## Goal

The type-aware nested exhaustiveness fallback in `Sema::checkMatchArms` proves nested enum/struct/bool matches, but a partial nested match still reports only shallow coverage, for example:

```text
error[E0423]: non-exhaustive match on enum 'Paint'; missing Solid
```

for `Paint.Solid(Color.Red)`, `Paint.Solid(Color.Green)`, and `Paint.Clear` on a `Color` enum with `Red`, `Green`, `Blue`. The missing value should include the nested `Color.Blue` constructor:

```text
error[E0423]: non-exhaustive match on enum 'Paint'; missing Solid (for example Paint.Solid(Color.Blue))
```

Existing test substrings and top-level missing-variant lists must remain intact.

## Implementation

`src/frontend/sema.cpp`:

- Replace the boolean nested matrix `complete` lambda with a solver returning `Exhaustive`, `Missing`, or `Unknown`, plus one formatted witness value per active column when `Missing`.
- Reuse the existing matrix behavior and caps: total-pattern/`Or` expansion, all-total row short-circuit, type-aware `patternTotal` pruning, depth `128`, row `4096`, Or-pass `64`, and global work `200000`. Exceeding any cap or `Type::Error` returns `Unknown`, omitting the witness and keeping the old message.
- Finite constructors are witnessed from resolved `EnumDef`/`StructDef` metadata and concrete types:
  - enum: `Type.Variant` for unit variants and `Type.Variant(payload...)` for payload variants;
  - struct: `Type { Field: value, ... }` with every field in declaration order (unit/empty structs as `Type {}`);
  - bool: `true` or `false`;
  - scalar leaves: `<type>` placeholder (for example `<i32>`), matching the matrix's conservative scalar rule;
  - untouched nested payload/rest branches use deterministic defaults (first enum variant, `false` bool, scalar placeholder) within the witness length cap.
- Or-patterns expand as separate rows, so the witness picks an uncovered constructor/value. Guarded and `else` arms remain excluded from initial rows. Malformed patterns are handled with the same existing conservative arity/wildcard rules and are never rendered into the witness text; the existing error gate is untouched.
- Append ` (for example <witness>)` to the enum message after the preserved `missing ...` list, to the struct message, and to the scalar message when a witness is available. No witness suffix is added on `Unknown` (depth/row/work/pass cap), preserving old output exactly.
- No parser/AST/codegen/ownership/layout/ABI changes.

## Tests and docs

- Extend `tests/unit/pattern_match_tests.cpp` with `testCoverageWitness` asserting exact `E0423` messages for:
  - nested enum missing `Color.Blue`;
  - nested `Or` coverage missing `Color.Blue`;
  - top-level missing variant list intact with witness;
  - guarded-arm exclusion;
  - missing unit variant with no payload parentheses;
  - bool payload missing `false` and missing `true`;
  - nested struct field missing (`Spec { C: ..., B: ... }`);
  - struct field missing inside an enum payload;
  - scalar payload and scalar struct field `<i32>` placeholder;
  - generic concrete enum and struct witnesses (`Box<bool>.Value(true)`, `Box<Color> { Value: Color.Green }`);
  - depth-cap exhaustion keeping the old message with no witness;
  - malformed/unknown variant and arity-error safety (existing gates unchanged).
- No new positive cases or compile-fail fixtures; inventory remains 183 positive cases and 977 compile-fail fixtures.
- Update `tests/README.md`, `plans/README.md`, and `CHANGELOG.md` (Unreleased Added).

## Verification

- Configure/build: `cmake -S . -B build -DCMAKE_BUILD_TYPE=Release`, `cmake --build build --parallel 8`.
- Focused units: `ctest --test-dir build --output-on-failure -R '^(pattern_match_unit|payload_enum_unit|enum_match_unit|match_guard_unit)$'` passed 4/4.
- Focused Linux filters with `--no-windows`: `pattern` 139/0, `payload` 110/0, `match_guard` 53/0.
- Sample diagnostic: `non-exhaustive match on enum 'Paint'; missing Solid (for example Paint.Solid(Color.Blue))`.
- Full suite, default CTest, and Windows runtime (native or Wine) were not run by this work package; the conductor runs final integration verification.

## Risks and limits

- Scalar leaves report a `<type>` placeholder rather than searching literal/range gaps; nested scalar-literal matches remain conservatively non-exhaustive.
- Any matrix cap exhaustion returns `Unknown` and suppresses the witness rather than guessing.
- Struct witnesses include all declared fields in declaration order; default values for fields not needed to distinguish the missing case may include placeholders.
- Top-level enum `missing ...` names still come from the existing shallow coverage pass; the witness can point at a nested payload value under a variant whose shallow payload was not irrefutable.
