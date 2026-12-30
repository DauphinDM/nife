# Generic views on concrete generic-derived types

Status: implemented on `feat/generic-views` from `67b22a5` (v0.8.4 + view aliases + field views): source `2b097b6`, unit tests `ea10a92`, positive/fixtures `4ed5351`, docs `2319b5a`, integrated review clean.

## Goal

Allow non-escaping local `in`/`ref` views on concrete generic-derived struct types and arrays of those types, including field views, generic roots, and `this` in concrete method clones. Concrete instances such as `Box<i32>`, a non-generic wrapper containing `Box<i32>`, `[Box<i32>; 2]`, and const-generic instances such as `Buf<4>` should behave like ordinary concrete structs. Generic-derived types remain rejected at C ABI boundaries (`E0507`); generic enum views remain unsupported (`E0606`).

## Findings

- `Sema::checkViewDecl` (`src/frontend/sema.cpp:6104`) computes `declaredGeneric`, `ownerGeneric`, `fieldGeneric`, and `rootGeneric` with `containsGenericDerived` (`sema.cpp:5271`) and folds them into `deferred` (`sema.cpp:6176`), which reports `E0609` at `sema.cpp:6197`.
- `containsGenericDerived` is also used by `checkGenericABIBoundary` (`sema.cpp:5311`) for `E0507` on exported/extern signatures. It must remain unchanged and continue to reject generic-derived structs/enums transitively.
- Generic instances are concrete `StructDef`s with concrete `id`, fields, and completed layout (`templateOrigin >= 0`/`typeArgs` are instance markers, not symbolic types). `instantiateStructTemplate` (`sema.cpp:4648`) calls `completePendingGenericLayouts` (`sema.cpp:2416`) before returning; failed/recursive instantiations complete with existing diagnostics before a view body can use them.
- Checked bodies are concrete: `Sema::analyze` skips generic method templates (`sema.cpp:11675-11677`), then checks pending concrete function, struct-method, enum-method, and interface-method clones (`sema.cpp:11680-11696`). Function/struct/enum/interface clone paths substitute owner and own arguments and resolve concrete signatures before queuing `checkFunction`. Closures checked inside clones inherit concrete scopes. No normal checked function body should retain a symbolic type parameter; if one does, `checkViewDecl` still treats a bare declared type parameter as unsupported (`E0606`), not `E0609`.
- View ownership and lowering are already concrete-type based: views use one pointer slot, canonical root-owner loans, flat field-view loans, and existing lvalue/member addressing. No generic-specific path exists in `ownership.cpp` or codegen; concrete generic struct fields and Move/buffer fields already have normal layout and drop handling.
- Current tests pin generic-derived views as `E0609`: `tests/unit/view_tests.cpp:623,627,653,2137,2146`, `tests/unit/array_tests.cpp:256-258`, and four compile-fail fixtures listed in WP3. Two unit cases will become type mismatches after the gate is removed: `in Point pv = w.Item` where `w.Item` is `GenBox<i32>` (`E0310`), and `in [i32; 2] v = w.Items` where `w.Items` is `[Box<i32>; 2]` (`E0310`). They need explicit acceptance/mismatch rewrites, not silent deletion.
- Active docs list generic-derived views as deferred in `README.md`, `lib/README.md`, `src/README.md`, `tests/README.md`, `plans/README.md`, `plans/memory-wave2.md`, and `CHANGELOG.md`. Historical plan bodies are otherwise left intact.

## Scope and non-goals

In scope: concrete generic-derived struct and array views, field views through concrete generic owners/fields, view aliases of those types, generic/const-generic method `this` views in concrete clones, generic function clones instantiated with concrete generic arguments, and generic Move structs with buffer fields. Tests and docs for the change.

Out of scope: generic enum views (`E0606`), returned views/borrows, byte slices, lifetime annotations, view fields declared in structs, symbolic generic view types, parser changes, new diagnostic codes, C ABI changes (`E0507` unchanged), and changes to ownership, codegen, runtime, allocator, or ABI. No new `src/frontend/sema.h` API is needed.

## Design

In `Sema::checkViewDecl` only:

1. Remove the four view-local `containsGenericDerived` classifications and set `deferred = initHasIndex || declaredStr`. Keep index-chain and `str` `E0609` behavior and precedence exactly.
2. Keep the existing declared-type support check (`buffer`, concrete array, or concrete `Struct` with `structId >= 0`), type equality, root/member place rules, mutability, alias canonicalization, capture checks, and diagnostics order unchanged. Update the stale `E0606` message from "non-generic concrete struct" to "concrete struct".
3. Leave `containsGenericDerived` and `checkGenericABIBoundary` untouched. After the edit, the helper's only callers should be the C ABI boundary check.
4. Before editing, confirm no checked-body path retains symbolic type parameters or incomplete layouts, record the evidence in the implementer report, and stop/amend the plan if a counterexample is found. Do not add speculative generic-layout logic.

Expected behavior after the change:

- Whole-object and field views are accepted for concrete generic structs, non-generic wrappers containing generic fields, arrays of generic structs, arrays/fields in generic structs, and const-generic struct instances.
- `in`/`ref` view rules, aliases, NLL, flat root loans, `E0603`/`E0605`/`E0604`/`E0608`, `E0310`, `E0362`, `E0607`, and `E0712` apply unchanged to these concrete types.
- Buffer field views through a concrete generic Move struct load the existing non-owning handle; owner move/drop/reassignment while live remains `E0603`, owner/field mutation conflict remains `E0605`.
- Generic-derived exported/extern signatures still report `E0507`; generic enum views still report `E0606`; index and `str` views still report `E0609`.

## Work packages

| WP | Specialist role | Owned files (disjoint) | Depends on |
| --- | --- | --- | --- |
| WP1 | `orchestra-implementer` — frontend/sema | `src/frontend/sema.cpp` | none |
| WP2 | `orchestra-implementer` — unit coverage | `tests/unit/view_tests.cpp`, `tests/unit/array_tests.cpp` | WP1 |
| WP3 | `orchestra-implementer` — integration coverage | `tests/cases/generic_views.nife`; delete four compile-fail fixtures listed below | WP1 |
| WP4 | `orchestra-scribe` — documentation | `README.md`, `lib/README.md`, `src/README.md`, `tests/README.md`, `CHANGELOG.md`, `plans/README.md`, `plans/memory-wave2.md` | WP2, WP3 |
| WP5 | `orchestra-verifier` — read-only verification | none | WP1–WP4 |
| WP6 | `orchestra-reviewer` — read-only integrated review | none | WP5 |

Waves: WP1 first. WP2 and WP3 run in parallel after WP1. WP4 follows test results and final names/counts. WP5 and WP6 run serially after WP4. The conductor owns this plan file and integration; no two packages share a writable file.

### WP1 — Sema

In `src/frontend/sema.cpp` only, implement the changes in Design. Record the audit of checked-body/layout contexts and the post-edit `containsGenericDerived` call sites. Do not touch `checkGenericABIBoundary`, `containsGenericDerived`, parser, ownership, codegen, runtime, CMake, or headers. Do not change diagnostic codes or unrelated message text.

### WP2 — Unit tests

In `tests/unit/view_tests.cpp` and `tests/unit/array_tests.cpp` only:

- Replace the generic `E0609` expectations with clean acceptance tests for concrete `Box<i32>` whole views, transitive non-generic wrappers, generic-owned field views, generic `this` views, const-generic struct/array fields, view aliases, and generic function clones instantiated with a generic struct argument. Exercise both `in` and `ref`.
- Rewrite the two type-mismatch cases noted in Findings to assert `E0310` for the mismatched declared type, and add clean matching-type views for the same generic field/array shapes.
- Add coverage for accepted arrays of generic structs (`[Box<i32>; 2]`), generic struct fields containing arrays, and an accepted field view of an array field with generic elements.
- Add concrete generic-owner negative checks confirming unchanged rules: `E0603` owner move/drop/reassignment while a generic view or generic buffer-field view is live; `E0605` owner field mutation conflict; `E0604`/`E0608` escape/owned use; `E0310` mismatch; `E0362` immutable `ref` root; `E0609` index/`str`; `E0606` unsupported scalar/generic enum view. Keep `generic instantiated scalar view type` as `E0606`; no checked concrete clone should produce an unresolved type-parameter view.
- Add one recursive/invalid generic layout probe used with a view declaration, asserting the existing layout/instantiation diagnostic (`E0506`) remains and no `E0609` is emitted.
- In `array_tests.cpp`, keep the index `E0609` case, replace the generic array-field mismatch expectation with `E0310`, and add clean whole-array/field acceptance for generic elements and const-generic lengths.
- Do not change `generics_tests.cpp` C ABI expectations; they remain the `E0507` regression coverage.

### WP3 — Positive case and fixture cleanup

- Add `tests/cases/generic_views.nife` with `// expect-exit: 42`. Cover:
  - whole-object `in`/`ref` views of concrete `Box<i32>`/`Box<i64>` with field reads/writes visible through owner and view;
  - a non-generic wrapper containing a generic struct, a nested generic field, and field views through generic owners and generic fields;
  - arrays of concrete generic structs, array fields in generic structs, const-generic struct instances with `[i32; N]` fields, and a const-generic struct method using a `this`/array-field view;
  - a generic function clone instantiated with a concrete generic struct argument and views in its body;
  - `in`/`ref` `this` views in generic and const-generic struct methods, including a mutation visible to the caller;
  - view aliases and field-of-alias chains on generic structs/arrays;
  - a generic Move struct with a `buffer` field: read/write buffer field views, pointer equality with the owner field, owner mutation after view last use, and clean owner drop/exit.
- Delete these four fixtures because their scenarios are now valid (and the field-generic one would otherwise become `E0310`):
  - `tests/compile_fail/memory_view_e0609_generic_struct.nife`
  - `tests/compile_fail/memory_view_e0609_field_generic_owner.nife`
  - `tests/compile_fail/memory_view_e0609_field_generic_field.nife`
  - `tests/compile_fail/array_view_generic.nife`
- Keep the remaining `E0609` fixtures for index/`str` (`memory_view_e0609_index.nife`, `memory_view_e0609_string.nife`, `memory_view_e0609_field_index.nife`, `memory_view_e0609_field_str.nife`, `array_view_element.nife`). No new compile-fail fixture is needed because no diagnostic code or policy is added; WP2 covers retained generic negative precedence.
- Verify counts before documentation: `memory_view_*` 75 -> 72, `array_view_*` 6 -> 5, `owned_*` 15; four compile-fail fixtures removed and one positive case added.

### WP4 — Documentation

Update only current/current-history statements; leave released history and historical plan bodies unchanged except the `memory-wave2.md` note.

- `README.md`: update the local-view summary to include concrete generic struct instances/arrays and remove the non-generic restriction; keep deferred items (slices, returned views, lifetime annotations, struct view fields) explicit.
- `lib/README.md`: update local-view allowed types/fields, `E0606` wording, `E0609` deferred wording (index/`str` only), enum/generic-limit and C ABI sections so `E0507` and generic-enum restrictions remain clear; remove generic-derived views from deferred lists.
- `src/README.md`: update frontend/view summary and the unsupported list; note that `E0609` no longer covers generic-derived views and `containsGenericDerived` remains for C ABI.
- `tests/README.md`: update `view_unit`, `array_unit`, integration positive coverage, fixture counts (72/5/15), and add a verification snapshot after WP5; keep earlier snapshots historical.
- `CHANGELOG.md`: add an Unreleased Added entry for generic-derived concrete views and tests. Adjust the existing Unreleased field-view bullet's present-tense `E0609`/fixture-count wording so it does not claim generic-derived views are still deferred; do not edit released sections.
- `plans/README.md`: add a `[Generic views](generic-views.md)` bullet with plan scope and verification summary after WP5.
- `plans/memory-wave2.md`: update the top supersession note to link `plans/generic-views.md` and state concrete generic-derived views are implemented; leave the original design text unchanged.

### WP5 — Verification

Read-only; run from the repository root after WP1–WP4 and report exact commands, pass/fail counts, `windows_runtime` status, and any Wine/native-Windows skips:

```sh
cmake --build build --parallel 8
ctest --test-dir build --output-on-failure -R '^(view_unit|ownership_unit|array_unit|owned_field_unit|generics_unit)$'
python3 tests/run_tests.py --nifec build/nifec --filter generic_views --require-windows
python3 tests/run_tests.py --nifec build/nifec --filter generic --require-windows
python3 tests/run_tests.py --nifec build/nifec --filter memory_view --require-windows
python3 tests/run_tests.py --nifec build/nifec --filter array_view --require-windows
python3 tests/run_tests.py --nifec build/nifec --filter ownership --require-windows
```

Also run `--filter field_views` and `--filter view_aliases` with `--require-windows` as focused regressions of existing view forms.

Direct positive on Linux and Wine (both must exit 42):

```sh
tmp=$(mktemp -d)
build/nifec --target linux-x64 -o "$tmp/generic_views_linux" tests/cases/generic_views.nife
"$tmp/generic_views_linux"; status=$?; test "$status" -eq 42
build/nifec --target windows-x64 -o "$tmp/generic_views_windows.exe" tests/cases/generic_views.nife
WINEPREFIX="$tmp/wineprefix" WINEDEBUG=-all wine "$tmp/generic_views_windows.exe"; status=$?; test "$status" -eq 42
```

Before merge, run the full integration suite:

```sh
python3 tests/run_tests.py --nifec build/nifec --require-windows
```

### WP6 — Integrated review

Review the integrated diff for: removal of only the four view-local generic classifications; unchanged `containsGenericDerived`/`E0507` calls; unchanged index/`str` `E0609`, delegate/unsupported/type/mutability diagnostic precedence; no checked-body symbolic or incomplete-layout path; concrete generic field/array/const-generic layouts; aliases and `this` views in clones; generic Move/buffer-field loan and drop behavior; no codegen/runtime/ABI/CMake changes; stale docs/fixture counts. Return findings to the owning WP; rerun affected WP5 checks after fixes.

## Actual results

Observed on `feat/generic-views` after integration (`2b097b6`, `ea10a92`, `4ed5351`, docs `2319b5a`):

- `cmake --build build --parallel 8` succeeded.
- `view_unit`, `array_unit`, and `generics_unit` passed.
- `python3 tests/run_tests.py --nifec build/nifec --filter generic_views --require-windows`: 25 passed, 0 failed, `windows_runtime=yes`.
- `python3 tests/run_tests.py --nifec build/nifec --filter memory_view --require-windows`: 179 passed, 0 failed, `windows_runtime=yes`.
- `python3 tests/run_tests.py --nifec build/nifec --filter array_view --require-windows`: 35 passed, 0 failed, `windows_runtime=yes`.
- Direct `tests/cases/generic_views.nife` runs exited 42 on Linux and under Wine for the Windows target.
- Fixture totals: `memory_view_*` 72, `array_view_*` 5, `owned_*` 15.
- Integrated review found no issues.
- `python3 tests/run_tests.py --nifec build/nifec --require-windows` (full suite on final branch): 2213 passed, 0 failures, `windows_runtime=yes`.
- Full default CTest was not run; native Windows execution remains unverified beyond Wine.

## Acceptance criteria

1. Concrete generic-derived structs, transitive wrappers, arrays, const-generic instances, and concrete generic function/method clones accept whole-object and field `in`/`ref` views under existing view rules.
2. `containsGenericDerived` and `checkGenericABIBoundary` are byte-for-byte behaviorally unchanged: generic-derived export/extern signatures still report `E0507`, including generic enums.
3. Generic enum views remain `E0606`; index and `str` views remain `E0609`; existing type mismatch, mutability, capture, temporary, escape, owned-use, loan-conflict, and moved-state diagnostics retain their codes and precedence.
4. Invalid/recursive generic layout failures still report existing layout/instantiation diagnostics before body checking, with no `E0609` cascade or incomplete-layout codegen.
5. Ownership, NLL, aliases, buffer-field handle loading, drops, and Windows/Linux execution work unchanged for concrete generic views; no source changes outside `src/frontend/sema.cpp`.
6. The four obsolete `E0609` fixtures are removed, `generic_views.nife` exits 42 on Linux and Wine, focused units/filters pass, full `run_tests.py --require-windows` passes before merge, and active docs/counts are consistent.
7. Integrated review has no open high-severity findings.

## Assumptions

- Autonomous mode: no questions; conservative defaults are recorded here.
- A generic instance is concrete for view purposes once monomorphized with a concrete `structId` and completed layout; `templateOrigin`/`typeArgs` markers do not make the type symbolic.
- No checked view can legitimately contain an unresolved generic type parameter. Bodies of uninstantiated templates are not checked; clones substitute concrete arguments. If an unresolved parameter survives into a checked context, existing `E0606` handling remains.
- Generic enum layouts/views are not added; enum declared types stay unsupported even when concrete generic. Generic-derived C ABI rejection remains `E0507`.
- Views of concrete generic Move structs, including structures with buffer fields, use the existing flat root-loan and drop rules; buffer field views load the existing non-owning handle.
- No new diagnostics, parser syntax, AST fields, CMake targets, or runtime/ABI changes are required. Wine is assumed available for Windows execution checks; native Windows execution is not claimed unless actually run, and unavailable Wine must be reported.
- If implementation contradicts these assumptions (for example, a checked body with symbolic type parameters or incomplete generic layout), stop and amend this plan rather than expanding scope.

## Risks and mitigations

- **Hidden symbolic/incomplete-layout check context:** an interface/default, nested closure, or clone path might check a view before substitution or layout completion. Mitigation: WP1 audit with explicit call-site evidence, WP2 recursive-layout probe, and `generics_unit` plus full generic/interface suite; do not patch codegen speculatively.
- **C ABI regression:** removing the helper or changing it would weaken `E0507`. Mitigation: leave helper and ABI function untouched; audit call sites; run `generics_unit` and generic fixtures that assert generic-derived export/extern rejection.
- **Diagnostic precedence changes:** generic cases may newly reach `E0310`/`E0603`/`E0605`; deletion of fixtures could hide mismatches. Mitigation: explicitly update the two known `E0310` cases and add generic concrete negative unit checks for retained codes; verify index/`str`/enum behavior.
- **Ownership/codegen assumptions for generic Move/buffer fields:** concrete layout may be correct but a view path may assume non-generic field handling. Mitigation: runtime pointer/length/mutation tests on a generic struct with a buffer field, unit loan-conflict checks, and direct Linux/Wine runs; if a codegen change appears necessary, stop and amend scope.
- **Const-generic layout timing:** array lengths/field offsets must be concrete when a view is checked. Mitigation: test `Buf<N>` instances and array fields in type-checked positive/unit cases and rely on existing layout completion; verify no `E0506`/layout regressions.
- **Fixture and documentation drift:** old counts (75/6) and stale "non-generic/generic-derived deferred" text appear in several files. Mitigation: WP3 count check, WP4 explicit file list, and WP6 stale-claim grep.
