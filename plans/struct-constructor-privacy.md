# Struct constructor privacy

## Scope

Branch `feat/struct-constructor-privacy`, base `development` `b6dcaad`. Bounded
sema fix so non-generic positional struct construction enforces field privacy
like the existing generic constructor path; no layout, ABI, codegen, ownership,
or parser changes, no new diagnostic code/message, and no widening to field
access or pattern privacy rules.

## Root cause

- `Sema::checkGenericConstruct` rejects foreign construction of a generic
  struct template with any private field at `e.loc` with `E0329`
  `cannot initialize private field '<name>'`, returning `Type::Error` before
  arity or argument checks.
- Non-generic `Sema::checkConstruct` checked arity, modes, views, and field
  values but never checked `field.isPublic`.
- Repro: a namespace `Invalid` caller using `tests/apps/helpers.nife`
  `public struct Pair { public i32 X; private i32 Y; }` compiled
  `Helpers.Pair(1, 2)` and ran with exit 3; generic construction already
  rejected.
- `tests/apps/structs_multi.nife` relied on foreign `Pair(...)` calls;
  `tests/applications.py` E0329 coverage accidentally tested both constructor
  and private field access in one program.

## Plan and changes

1. In `Sema::checkConstruct`, after resolving the `StructDef` and before arity
   checking, reject foreign construction when `currentFunction_->namespaceName`
   differs from `def.namespaceName` by scanning fields in declaration order and
   reporting `E0329` `cannot initialize private field '<field.name>'` at
   `e.loc`, then returning `Type::Error`. This mirrors
   `checkGenericConstruct`: exact namespace equality (same namespace allowed,
   foreign all-public allowed), first private field, early return with no
   argument-check cascade; the generic path and existing diagnostic shape are
   unchanged.
2. Extend `tests/unit/struct_layout_tests.cpp` multi-file coverage: foreign
   private-field construction reports one exact `E0329` diagnostic;
   foreign private-field construction with wrong arity reports only `E0329`
   (no cascade); same-namespace construction clean; foreign all-public clean;
   generic foreign rejection and same-namespace generic acceptance parity.
   Merge `structTemplates` in the test `analyzeFiles` helper for two-file
   generic coverage.
3. Update `tests/applications.py`: obtain `Helpers.Pair` via
   `Helpers.MakePair(1, 2)` for the existing private field-access `E0329` case;
   add a separate `Helpers.Pair(1, 2)` constructor-only check expecting one
   `E0329` with `cannot initialize private field 'Y'`. Update
   `tests/apps/structs_multi.nife` foreign `Pair` constructions to use
   `MakePair`/`Helpers.MakePair`, keeping same-namespace constructions in
   `helpers.nife` unchanged and preserving all exit codes.
4. Docs: mark the constructor-privacy caveat fixed in
   `plans/arrays-containers.md`, document constructor privacy in `README.md`
   and `lib/README.md`, update `tests/README.md` coverage, add the
   `CHANGELOG.md` Unreleased Fixed entry, and update `plans/README.md`.

## Assumptions

- Field privacy uses exact namespace equality, matching generic constructors,
  field access (`E0329`), and struct patterns; a nested `A.Sub` namespace is
  foreign to `A`.
- The privacy diagnostic takes precedence over arity/argument checks at the
  constructor location and suppresses argument diagnostics by early return,
  matching the generic path.
- No positive case or compile-fail fixture is added; inventory remains 184
  positive cases and 986 compile-fail fixtures.
- Same-namespace construction in `tests/apps/helpers.nife` stays valid and
  foreign callers continue using the existing public `MakePair`/`ShiftPair`
  helpers rather than weakening privacy.

## Verification

- `cmake -S . -B build -DCMAKE_BUILD_TYPE=Release && cmake --build build --parallel 8`
  succeeded.
- `ctest --test-dir build --output-on-failure -R '^(struct_layout|method_unit)$'`
  passed 2/2.
- `python3 tests/run_tests.py --nifec build/nifec --filter struct --require-windows`
  passed 253/0 (`windows_runtime=yes`).
- Direct Linux checks: `Helpers.Pair(1, 2)` from namespace `Invalid` reports
  `error[E0329]: cannot initialize private field 'Y'` at the constructor;
  same-namespace `Pair(3, 4)` compiled and returned 7; field access via
  `Helpers.MakePair(1, 2)` reports `field 'Y' of struct 'Pair' is private`.
- `python3 tests/run_tests.py --nifec build/nifec --filter private --require-windows`
  passed 27/0 (`windows_runtime=yes`).
- `python3 tests/applications.py --nifec build/nifec --require-windows` passed
  Linux and Windows/Wine (`linux-x64: application checks passed`,
  `windows-x64: application checks passed`).
- Inventory from disk: 184 positive cases and 986 compile-fail fixtures
  (unchanged).

## Limits

- Only non-generic positional struct construction changed; generic
  construction, field access, pattern privacy, enum payload construction, and
  nested/friend namespace visibility remain as before.
- Full `run_tests.py`, full default CTest, and native Windows execution remain
  for the conductor; Windows checks ran under Wine.
