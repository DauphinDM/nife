# Nested exhaustiveness witness diagnostics

Status: implemented on `feat/nested-exhaustiveness-witness` (rebased onto `development` `1144798`). Scope: augment `E0423` non-exhaustive match diagnostics with a concrete nested missing-pattern witness when the existing finite-constructor pattern matrix proves fields missing. Diagnostics only; parser, AST, codegen, ownership, layout, and ABI are unchanged.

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
  - struct: `Type { Field: value, ... }` in declaration order for fields visible at the match site; private fields from another namespace are omitted (omitted fields are wildcards), and a witness is skipped when no field is visible or a required value cannot be formatted;
  - bool: `true` or `false`;
  - scalar leaves: `<type>` placeholder only for integer and `str` leaves (for example `<i32>`, `<str>`);
  - non-root nominal names are always fully namespace-qualified, including definitions in the current namespace (for example `A.Paint` inside namespace `A`), and root-namespace names stay unqualified; generic, array, and delegate type arguments use the same qualified formatter recursively, avoiding local/import/alias/type-parameter shadowing in nested type arguments. Witness formatting fails to `Unknown` whenever an emitted root nominal matches active/original generic type or const parameter names, a root nominal would be emitted from a named namespace where it cannot be qualified, any qualified path's first namespace segment matches a namespace alias, or display depth exceeds 64/length cap; the suffix is then omitted. Type/const parameter names come from a per-`checkFunction` scope stack populated from the current function's own/original template, owners, concrete method-template maps, and exact interface/impl method records, and enclosing scopes are inherited by function literals/closures; no global same-name method/template scans are used;
  - untouched nested payload/rest branches use deterministic defaults (first enum variant, `false` bool, integer/str placeholder) within the witness length cap.
- Integer scalar columns detect full-domain and union range coverage through ordered interval keys (`0..`, `..=max`, contiguous/overlapping ranges, parenthesized `Or` ranges, and binding/wildcard `Or` alternatives treated as the full domain), making those columns `Exhaustive` in both `patternTotal` and the matrix. A non-wildcard scalar column that is not proven fully covered returns `Unknown` instead of fabricating `<type>`, so witnesses never name covered values or malformed/unsupported columns.
- Unsupported columns (`Error`, `Void`, arrays, delegates, type parameters, floats, etc.) are never rendered as `<type>`; formatting fails to `Unknown` and the suffix is omitted.
- Top-level scalar placeholders are suppressed from `E0423` suffixes (a bare `<i32>`/`<str>` is not a value/pattern), while top-level bool literal witnesses remain. Nominal enum/struct witnesses keep their suffix.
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
  - integer/`str` missing-variant scalar placeholders, scalar `Or` wildcard alternatives preserving a witness (`E.A(1 | _, true)` → `E.A(<i32>, false)`), and scalar literal/range partial cases omitting the witness;
  - full-domain and union integer range coverage (`0..`, `0..=100` + `101..`, `Or` union, top-level signed/unsigned unions, partial top-level/nested messages);
  - unsupported/malformed Error, Void, array, and delegate columns omitting the witness;
  - generic concrete enum and struct witnesses (`Box<bool>.Value(true)`, `Box<Color> { Value: Color.Green }`);
  - cross-namespace witness qualification (direct, namespace/selective `using`, namespace alias, local/ambiguous/type-parameter shadowing, same-namespace generic type-argument shadowing, struct/enum/impl/interface generic method templates), root-namespace generic type-parameter shadowing omitting the witness (including closures inside generic functions inheriting enclosing type params), unrelated same-name generic interface methods not suppressing root witnesses, namespace-alias-shadowed qualified prefixes omitting the witness, array type-argument element qualification (`A.Box<[A.Color; 2]>.Empty`), deep nested foreign type arguments omitting the witness at display-depth cap, and public struct/private field omission without leaking the private name;
  - top-level scalar suffix suppression (including guarded scalar placeholder fallback) and retained top-level bool witness;
  - depth, row, global-work, and Or-pass cap exhaustion keeping the old message with no witness;
  - malformed/unknown variant and arity-error safety (existing gates unchanged).
- No new positive cases or compile-fail fixtures; inventory remains 183 positive cases and 977 compile-fail fixtures.
- Update `tests/README.md`, `plans/README.md`, and `CHANGELOG.md` (Unreleased Added).

## Verification

- Configure/build: `cmake -S . -B build -DCMAKE_BUILD_TYPE=Release`, `cmake --build build --parallel 8`.
- Focused units: `ctest --test-dir build --output-on-failure -R '^(pattern_match_unit|payload_enum_unit|enum_match_unit|match_guard_unit)$'` passed 4/4.
- Focused Linux filters with `--no-windows`: `pattern` 139/0, `payload` 110/0, `match_guard` 53/0.
- Sample diagnostics:
  - `non-exhaustive match on enum 'Paint'; missing Solid (for example Paint.Solid(Color.Blue))`
  - `non-exhaustive match on enum 'Paint'; missing Solid (for example A.Paint.Solid(A.Color.Blue))` (foreign/imported nominal types always fully qualified)
  - `non-exhaustive match on enum 'Box'; missing Empty (for example A.Box<[A.Color; 2]>.Empty)`
  - `non-exhaustive match on struct 'Spec' (for example Spec { C: Color.Green, B: true })`
  - `non-exhaustive match on struct 'Spec' (for example A.Spec { C: A.Color.Green })` (private `Secret` omitted)
  - `non-exhaustive match on 'i32'; add a wildcard, binding, or else arm` (top-level scalar placeholder suppressed)
- Full suite, default CTest, and Windows runtime (native or Wine) were not run by this work package; the conductor runs final integration verification.

## Risks and limits

- Scalar witnesses remain `<type>` placeholders and are omitted for non-wildcard scalar columns not proven fully covered; literal/range gap witnesses are not searched.
- Full-domain/union integer range coverage is proven precisely for single scalar columns (including enum payloads); scalar columns combined with remaining columns stay conservative unless wildcard rows prove them.
- Any matrix cap exhaustion returns `Unknown` and suppresses the witness rather than guessing.
- Struct witnesses include all visible fields in declaration order; omitted private fields are wildcards, and unsupported/delegate/array fields prevent witness formatting.
- Top-level enum `missing ...` names still come from the existing shallow coverage pass; the witness can point at a nested payload value under a variant whose shallow payload was not irrefutable.
