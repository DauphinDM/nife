# Field-level local views

Status: implemented on `feat/field-views` from `40838c8` (v0.8.4 + view aliases): codegen `39d18f0`, ownership `696565f`, sema `c5bf549`, tests `0b2fe9d`, docs `2ff36b5`, integrated review clean.
Scope: allow local `in`/`ref` views initialized from a field chain rooted at a named place, for concrete non-generic structs, concrete fixed arrays, and buffer fields. No new view kinds, runtime types, diagnostics, or ABI changes.

## Goal

Accept field-level local views through the existing view syntax:

```nife
in Point pv = holder.Inner;
in Point deep = holder.Inner.Deep;
ref Point rp = this.Inner;          // only in a mut method
in [i32; 2] av = row.Items;
in buffer bv = cell.Data;
in Point fromView = holderView.Inner;
```

Mutation through a `ref` field view is visible through the owner and other shared views; reads through `in` views see owner mutations. Each field view is a loan on the canonical root owner and follows existing view binding, escape, owned-use, NLL, and conflict rules. Unsupported field/view forms keep existing diagnostics and precedence.

## Findings and current anchors

- `Sema::checkViewDecl` (`src/frontend/sema.cpp:6079-6180`) treats `Expr::Kind::Member` as `deferredInitializer`, reports `E0609`, and only sets `owner` for `initNowVar`. `ownerSlot` is the root local slot or, for aliases, the source view's canonical `ownerSlot`; `ownerGeneric` is computed only from the root Var owner. `placeRoot` (`:1017`) skips both `Member` and `Index`, so it is not by itself a member-only-chain check.
- Method receivers are existing `LocalInfo` entries named `this` (`BorrowedParam`, slot allocated in `checkFunction`); `this` is mutable only for `mut` methods. `rewriteImplicitField` turns an implicit method field into `this.Field`.
- Existing view lowering (`src/codegen/codegen.cpp:7134-7142`) uses `loadSlot(RAX, s.expr->symbol, Type::Buffer)` for buffer views and `emitLvalueAddress(*s.expr, RAX)` otherwise. `emitLvalueAddress` (`:561-604`) already walks nested `Member` base addresses, including indirect view/borrowed bases and field offsets. `genExpr` for a scalar `Member` loads the field value from its lvalue address (`:2098`).
- `OwnerFlow` (`src/frontend/ownership.cpp`) builds its view list from valid views with `ownerSlot >= 0` (`:134-148`), maps view roots to canonical `ownerSlot` (`rootPlace`, `:189-202`), uses per-view liveness (`:911-960`), and has flat owner conflicts (`findConflict`, `:974+`). `ViewDecl` (`:786-810`) emits source `ViewUse` only for Var view aliases and `expression(init)` for Move declared types. `handlePlaceAssign` already roots owner field writes at the owner slot (`:380-425`).
- Existing tests pin field views as deferred: `tests/compile_fail/memory_view_e0609_field.nife`, `tests/compile_fail/owned_field_view.nife`, `tests/compile_fail/array_view_field.nife`, and `tests/unit/view_tests.cpp:582-585`. `memory_view_e0609_index.nife` remains an index-negative case. Active docs list field views as deferred (`lib/README.md`, `src/README.md`, `tests/README.md`, `CHANGELOG.md`, `plans/README.md`, `plans/memory-wave2.md`).

## Design decisions

### 1. Initializer scope and root model

- A field view initializer must be a chain containing only `Member` nodes ending at a `Var` root that resolves to an existing named place: local, owned/borrowed parameter (including `this`), match binding, or local view (`LocalKind::View`). Both `in` and `ref` roots are allowed subject to mode rules. Implicit method fields (`Inner`) are accepted after the existing rewrite to `this.Inner`.
- A field view through a source view (`hv.Inner`, nested or chained) is allowed. Its canonical `ownerSlot` is the source view's canonical root owner slot, not the source view slot. The source view itself remains the direct dependency for declaration liveness.
- Reject any initializer containing an `Index` node, including `data[0]`, `rows[0].Inner`, and `row.Items[0]`, with existing `E0609`. Capture-rooted chains report existing `E0712` (extend the current capture-root check to the member root). Constants do not provide storage and are not valid roots.
- Non-member initializers keep today's behavior (`Var` owner/view source accepted; calls, constructors, literals, match/ternary results report `E0607`). A `Member` chain rooted in a temporary/rvalue expression (call result, constructor, conditional, etc.) reports `E0607` when its declared type is otherwise supported. A missing/unknown root or invalid field is diagnosed by `checkExpr` (`E0321`/`E0327`/`E0329`/etc.); if `init->type == Type::Error`, mark the view invalid without adding field-shape, mismatch, or mutability diagnostics.
- Unsupported declared/view forms stay out of scope: scalar/bool/enum/void fields, `str` views, generic-derived declared/field/owner types, index subobjects, slices, returned views, field declarations in structs, and lifetime annotations.

### 2. Sema validation and error precedence

Keep the existing diagnostic codes and use this order; unchanged cases behave as before:

1. Resolve declared type, check duplicate name (`E0304`), capture root (`E0712`), and `checkExpr(*init)` as today.
2. Index-subobject initializer -> `E0609` (takes precedence over declared-type errors, matching current index fixtures).
3. Deferred type checks -> `E0609`: `declaredType == str`; `containsGenericDerived` on the declared type; on a field initializer's resolved final type (`init->type`); or on the immediate root owner/view type. Keep the current conservative rule that a generic-derived root owner is rejected even when the selected field type is concrete. `in i32 x = p.X` is not deferred: its declared type is simply unsupported, so it reports `E0606`.
4. Delegate declared type -> `E0704`; unsupported declared type -> `E0606`; declared error -> silent invalid, in the current order.
5. For a member initializer, validate the root/initializer form: non-place root -> `E0607`; unresolved root/field stays the `checkExpr` error only. For a plain `Var`, retain existing `E0607`/owner handling.
6. For a valid field chain, compare declared type with `init->type` (the final field type), not the root owner type. Mismatch -> `E0310` with the existing message shape.
7. `ref` mode requires a mutable immediate root binding: for a non-view root, `owner->isMutable`; for a view root, the source view's `LocalInfo.isMutable` (true only for `ref` views). Failure -> existing `E0362`. This makes `ref` field views from immutable locals, `in` parameters/views, and read-only `this` fail, while `mut` locals, mutable/mut-by-value parameters, `ref` parameters, `ref` views, and `mut` method `this` succeed.
8. For a view source, read `viewSlots_` as today: valid source with canonical `ownerSlot >= 0` resolves the new view's `ownerSlot` to that root; an invalid source makes the field view invalid with `ownerSlot = -1` and no extra alias-specific diagnostic after independent type/mode checks. For a non-view root, `ownerSlot = owner->slot`.
9. Store one slot and one `ViewInfo` as today: `LocalInfo.type = declaredType`, `LocalInfo.isMutable = (viewMode == Ref)` (view bindings stay immutable), `LocalKind::View`, merged provenance, canonical `ownerSlot`; `ViewInfo.valid = ok`.

No header or diagnostic-catalog changes are required.

### 3. Ownership: flat root-scoped field loans

- Treat every field view exactly like a whole-owner view for lending: canonical `ownerSlot` is the root, with no subobject identity or subobject-precise loan. A mutation to any field of the owner, or to a sibling field, conflicts while a field view is live. This conservative over-approximation is intentional.
- At `ViewDecl` for a member-root view, emit the root place use before the `ViewDecl` event: a view root yields `ViewUse(source)`; a movable non-view root yields `OwnerAccess` so a moved/maybe-moved owner is reported by existing `E0373`/`E0600`; a Copy non-view root needs no extra event. Keep the existing Var-source behavior unchanged (Move declared types already call `expression(init)`; view aliases already emit source `ViewUse`).
- Emit `ViewDecl` with canonical owner slot and the new view's own `viewSlot`; liveness remains per view slot. A source view is live through the field-view declaration because of the source `ViewUse`, so a source dead after declaration permits reborrow (`in` from `in`/`ref`; `ref` from `ref`), while an incompatible live source reports existing `E0605`. Source death does not end the field view.
- Expected outcomes through existing `OwnerFlow` logic: owner move/drop/reassign while a field view is live -> `E0603`; owner field mutation or conflicting call borrow -> `E0605`; same-call view/owner borrow conflicts -> `E0363`; field-view escape -> `E0604`; owned-value use -> `E0608`; view reassignment/drop -> `E0602`/`E0601`; moved-owner declaration/use -> `E0373`/`E0600`. Mutating through a `ref` field view uses existing `rootPlace` mapping to the canonical owner and excludes only its own view.
- Buffer field views use the same ownership rule: the loan protects the whole owning struct, so its buffer field cannot be reassigned or moved and the struct cannot be moved/dropped while the view is live. No new ownership event kind or liveness algorithm is needed.

### 4. Codegen

- Struct and array field views need no lowering change: `emitLvalueAddress(*s.expr, RAX)` already resolves nested member offsets from locals, borrowed/indirect roots, `this`, and source-view pointers.
- Support buffer field views in codegen. For a `Buffer`-typed view whose initializer is a `Member` chain, load the 8-byte buffer handle from the field lvalue address (use the existing scalar `Member` path/`genExpr`, or `emitLvalueAddress` plus `loadField(..., Type::Buffer)`), then `storeSlot` into the view slot. Preserve the existing `Var` buffer fast path (`loadSlot(..., Type::Buffer)`) and all non-buffer behavior.
- No allocator, runtime helper, reference-counting, struct layout, or ABI change. A buffer field view is the existing non-owning buffer pointer view, not a pointer to the struct's handle slot.

### 5. `this` field views

`this` is resolved through its existing parameter `LocalInfo` and slot. `in` field views of `this.Inner` work in read-only and `mut` methods; `ref` field views are allowed only in `mut` methods and otherwise report `E0362`. Generic/interface `this` and generic-derived fields remain rejected by `E0609` under the existing generic checks. Ownership roots field views and mutations at the `this` slot, so receiver field mutation/drop conflicts follow the same rules.

## Work packages

| WP | Specialist role | Owned files (disjoint) | Depends on |
| --- | --- | --- | --- |
| WP1 | `orchestra-implementer` — sema/frontend | `src/frontend/sema.cpp` | — |
| WP2 | `orchestra-implementer` — ownership flow | `src/frontend/ownership.cpp` | WP1 contract (parallel start allowed) |
| WP3 | `orchestra-implementer` — codegen | `src/codegen/codegen.cpp` | — |
| WP4 | `orchestra-implementer` — tests/fixtures | `tests/unit/view_tests.cpp`, `tests/unit/array_tests.cpp`, `tests/cases/field_views.nife`, `tests/compile_fail/memory_view_*.nife`, deleted/added fixtures listed below; optional `tests/unit/owned_field_tests.cpp` only if adding a buffer-field-view probe | WP1–WP3 |
| WP5 | `orchestra-scribe` — documentation | `README.md`, `lib/README.md`, `src/README.md`, `tests/README.md`, `CHANGELOG.md`, `plans/README.md`, `plans/memory-wave2.md` | WP4 (final names/counts) |
| WP6 | `orchestra-verifier` — read-only verification | None | WP1–WP5 |
| WP7 | `orchestra-reviewer` — read-only integrated review | None | WP6 |

### WP1 — Sema

In `src/frontend/sema.cpp` only:

- Add an internal member-only root-chain helper (do not rely on `placeRoot` alone, since it crosses `Index`). Use it to classify `Member` initializers rooted at a named local/parameter/`this`/view and to reject index, temporary-root, capture-root, and non-place chains.
- Replace `deferredInitializer = initWasIndex || initNowMember` with the narrowed deferred logic above. Resolve the root local/view, the final field type via `init->type`, canonical `ownerSlot` via source view `viewSlots_` or root local slot, and generic checks for declared type, field type, and root type.
- Keep existing Var/view-alias behavior unchanged; enforce type mismatch against the field type, mutable-root rules for `ref`, invalid-source propagation, one-slot allocation, view binding immutability, and provenance merge.
- Ensure `in i32 x = p.X` reports `E0606` (declared unsupported), while index/`str`/generic-derived field forms report `E0609`, mismatches `E0310`, temporary field chains `E0607`, and `ref` immutable roots `E0362`. Do not add diagnostic codes.

### WP2 — Ownership

In `src/frontend/ownership.cpp` only:

- In `Stmt::Kind::ViewDecl`, detect a valid member-root initializer and emit the root place use before `ViewDecl`: `ViewUse` for a view root, `OwnerAccess` for a movable non-view root, none for a Copy non-view root. Do not duplicate the existing source-use path for plain Var aliases.
- Keep `ViewDecl` on the field view's canonical owner slot from `ViewInfo` and its own view slot; do not add subobject offsets to the loan. Preserve current `buildViewList`, `rootPlace`, liveness, and conflict logic; verify that owner field mutation, move/drop/reassign, call borrow, and escape/owned-use paths reach field-view owners.
- Confirm a buffer field view gets the same loan as any other field view and that source-view live/dead reborrow rules behave like aliases.

### WP3 — Codegen

In `src/codegen/codegen.cpp` only:

- In the `ViewDecl` lowering, keep `loadSlot(..., Type::Buffer)` for a Var buffer source; for a `Member` buffer source, resolve the lvalue address and load the 8-byte buffer handle from it before storing the view slot. Keep `emitLvalueAddress` for struct/array views. Do not touch runtime, allocator, ABI, or other codegen paths.

### WP4 — Tests and fixtures

Files and cases owned by this package:

- Update `tests/unit/view_tests.cpp`:
  - Replace the old `E0609` field-initializer expectation at `:582-583` with clean acceptance coverage; keep an explicit regression for `in i32 x = p.X` now expecting `E0606`.
  - Assert canonical `ownerSlot`/view validity/one-slot allocation for `h.Inner`, `h.Inner.Deep`, `hv.Inner`, nested field chains, and `this.Inner`; assert field type matching uses the field type and `ref` mutability uses the immediate root/view mode.
  - Add diagnostics for temporary/call/constructor/conditional member roots (`E0607`), generic root/field (`E0609`), index (`E0609`), `str` field (`E0609`), scalar/enum field (`E0606`), mismatch (`E0310`), immutable local/`in` view/read-only `this` (`E0362`), captured root (`E0712`), owner mutation/call conflict (`E0605`), live source view (`E0605`), owner move/drop/reassign (`E0603`), moved owner at declaration (`E0373`/`E0600`), escape (`E0604`), and owned use (`E0608`). Cover alias-of-field-view and field-of-alias combinations, NLL last use, and a field view inside a block/loop.
- Update `tests/unit/array_tests.cpp`: add accepted array-field `in`/`ref` views, `E0310` field mismatch, `E0609` generic array field, and owner reassignment `E0603`. Keep `data[0]` `E0609` expectations unchanged.
- Add `tests/cases/field_views.nife` with `// expect-exit: 42` covering:
  - struct field and nested field (`holder.Inner.Deep`) read/write visibility and nonzero field offsets;
  - mutable owner field/this methods and `ref` field views (`this.Inner`), plus `in` field views in read-only methods;
  - fixed-array field views in/ref with element mutations visible to the owner;
  - buffer field views in/ref: pointer equality with `cell.Data`, length/read/write visibility, and mutation through `ref buffer` visible to the owner;
  - field views through source views (`hv.Inner`), source-view reborrow when the source dies at declaration, aliases of field views, and nested field-of-alias combinations;
  - owner mutation after the field view's last use, block/loop scope liveness, and final exit code 42.
- Delete `tests/compile_fail/memory_view_e0609_field.nife`, `tests/compile_fail/owned_field_view.nife`, and `tests/compile_fail/array_view_field.nife` (all three become valid). Keep `memory_view_e0609_index.nife`, `memory_view_e0609_string.nife`, `memory_view_e0609_generic_struct.nife`, `array_view_generic.nife`, `array_view_element.nife`, `owned_view_loan.nife`, and `owned_pending_loan.nife` unchanged.
- Add these `memory_view_*` compile-fail fixtures (each with the stated single expected code):

| Fixture | Expected |
| --- | --- |
| `memory_view_e0607_field_root_temp.nife` | `E0607` |
| `memory_view_e0609_field_generic_owner.nife` | `E0609` |
| `memory_view_e0609_field_generic_field.nife` | `E0609` |
| `memory_view_e0609_field_index.nife` | `E0609` |
| `memory_view_e0609_field_str.nife` | `E0609` |
| `memory_view_e0606_field_scalar.nife` | `E0606` |
| `memory_view_e0310_field_mismatch.nife` | `E0310` |
| `memory_view_e0362_field_immutable_root.nife` | `E0362` (local/`in`-view root) |
| `memory_view_e0362_field_this_immutable.nife` | `E0362` (read-only `this`) |
| `memory_view_e0373_field_owner_moved.nife` | `E0373` |
| `memory_view_e0605_field_owner_mutation.nife` | `E0605` |
| `memory_view_e0605_field_source_live.nife` | `E0605` |
| `memory_view_e0603_field_owner_drop.nife` | `E0603` |
| `memory_view_e0603_field_owner_move.nife` | `E0603` |
| `memory_view_e0603_field_owner_reassign.nife` | `E0603` |
| `memory_view_e0603_buffer_field_reassign.nife` | `E0603` |
| `memory_view_e0604_field_view_escape.nife` | `E0604` |
| `memory_view_e0608_field_view_owned_use.nife` | `E0608` |

- Optional `tests/unit/owned_field_tests.cpp` probe: compile/run a buffer-field-view case without adding a `$Drop:` helper or changing Move/ABI expectations.
- Expected fixture totals after these changes (verify with `find` before editing docs): `memory_view_*` 75 (58 - 1 + 18), `array_view_*` 6 (7 - 1), `owned_*` 15 (16 - 1).

### WP5 — Documentation

Update active docs only; do not rewrite historical plans except a brief supersession note:

- `lib/README.md`: document field-chain syntax and roots (including `this` and source views), supported field types including buffer fields, mode/type/generic rules, flat root-owner loan semantics, NLL/source-use behavior, diagnostics, and removal of field views from deferred lists.
- `src/README.md`: update view/frontend/ownership summary, `E0609` wording (field views no longer deferred; index/`str`/generic remain), and buffer-field lowering note.
- `README.md` and `plans/README.md`: list the new capability and plan link.
- `tests/README.md`: update `view_unit`, integration positive case `field_views.nife`, fixture totals/names, and deferred wording.
- `CHANGELOG.md`: add an Unreleased Added entry for field-level local views, unchanged runtime/ABI, and flat owner loan behavior.
- `plans/memory-wave2.md`: add a historical supersession note that field-level views are implemented by `plans/field-views.md`; leave original design text intact.

### WP6 — Verification

Read-only. Run from repository root after WP1–WP5:

```sh
cmake --build build --parallel 8
ctest --test-dir build --output-on-failure -R '^(view_unit|ownership_unit|array_unit|owned_field_unit)$'
python3 tests/run_tests.py --nifec build/nifec --filter field_views --require-windows
python3 tests/run_tests.py --nifec build/nifec --filter memory_view --require-windows
python3 tests/run_tests.py --nifec build/nifec --filter array_view --require-windows
python3 tests/run_tests.py --nifec build/nifec --filter owned_field --require-windows
python3 tests/run_tests.py --nifec build/nifec --filter ownership --require-windows
python3 tests/run_tests.py --nifec build/nifec --filter view_aliases --require-windows
```

Direct positive on Linux and Wine (isolated prefix; both must exit 42):

```sh
tmp=$(mktemp -d)
build/nifec --target linux-x64 -o "$tmp/field_views_linux" tests/cases/field_views.nife
"$tmp/field_views_linux"; test $? -eq 42
build/nifec --target windows-x64 -o "$tmp/field_views_windows.exe" tests/cases/field_views.nife
WINEPREFIX="$tmp/wineprefix" WINEDEBUG=-all wine "$tmp/field_views_windows.exe"; test $? -eq 42
```

Before merge run the full integration suite:

```sh
python3 tests/run_tests.py --nifec build/nifec --require-windows
```

Report exact commands, pass/fail counts, `windows_runtime` status, and any Wine/native-Windows skips. Native Windows execution is not claimed unless it actually ran.

### WP7 — Integrated review

Read-only review of the integrated diff. Check: member-only root classification and index/capture/temporary handling; field-type vs owner-type mismatch and generic checks; canonical `ownerSlot` for field views of source views; mutable-root rules for `this`, parameters, locals, and views; flat owner loan conflicts across owner move/drop/reassign, sibling/field mutation, call borrows, escape, and owned use; source `ViewUse` ordering and NLL reborrow; buffer member handle load and offset/indirection lowering; no runtime/allocator/ABI changes; fixture/documentation counts and stale deferred claims. Findings return to the owning WP specialist; rerun affected WP6 checks.

## Actual results

Observed on `feat/field-views` after integration (`39d18f0`, `696565f`, `c5bf549`, `0b2fe9d`, docs `2ff36b5`):

- `cmake --build build --parallel 8` succeeded.
- `ctest --test-dir build --output-on-failure -R '^(view_unit|ownership_unit|array_unit|owned_field_unit)$'` passed 4/4.
- `python3 tests/run_tests.py --nifec build/nifec --filter field_views --require-windows`: 25 passed, 0 failed, `windows_runtime=yes`.
- `python3 tests/run_tests.py --nifec build/nifec --filter memory_view --require-windows`: 185 passed, 0 failed, `windows_runtime=yes`.
- `python3 tests/run_tests.py --nifec build/nifec --filter array_view --require-windows`: 37 passed, 0 failed, `windows_runtime=yes`.
- `python3 tests/run_tests.py --nifec build/nifec --filter owned_field --require-windows`: 23 passed, 0 failed, `windows_runtime=yes`.
- `python3 tests/run_tests.py --nifec build/nifec --filter ownership --require-windows`: 67 passed, 0 failed, `windows_runtime=yes`.
- `python3 tests/run_tests.py --nifec build/nifec --filter view_aliases --require-windows`: 25 passed, 0 failed, `windows_runtime=yes`.
- Direct `tests/cases/field_views.nife` runs exited 42 on Linux and under Wine for the Windows target.
- Fixture totals: `memory_view_*` 75, `array_view_*` 6, `owned_*` 15.
- Integrated review found no issues.
- `python3 tests/run_tests.py --nifec build/nifec --require-windows` (full suite on final branch): 2219 passed, 0 failures, `windows_runtime=yes`.
- Full default CTest was not run; native Windows execution remains unverified beyond Wine.

## Acceptance criteria

- `checkViewDecl` accepts field chains rooted at named locals, parameters/`this`, match bindings, and views for concrete non-generic structs, concrete fixed arrays, and buffer fields. It resolves canonical `ownerSlot` through source views, resolves `this` receiver mutability, enforces type equality against the final field type, and rejects immutable `ref` roots with `E0362`.
- Deferred/unsupported precedence is exact: index chains, `str`, and generic-derived declared/field/owner forms report `E0609`; scalar/enum/void fields report `E0606`; temporary member roots report `E0607`; mismatches report `E0310`; capture roots report `E0712`; no new diagnostic codes or cascades.
- Ownership treats every field view as a flat loan on the canonical root owner. Owner move/drop/reassign while the view is live reports `E0603`; owner mutation/call conflict reports `E0605`; same-call conflicts report `E0363`; escape/owned-use report `E0604`/`E0608`; moved state reports `E0373`/`E0600`; source-view liveness and NLL reborrow match alias semantics. No liveness or ABI changes.
- Codegen lowers struct/array field views through existing lvalue addressing and buffer field views by loading the 8-byte field handle. Mutations through `ref` field views and owner mutations are visible in both directions; pointer identity, nested offsets, `this`, source-view bases, and buffer fields work on Linux and Wine.
- Old field-view rejection fixtures are removed, the new positive case exits 42 on Linux and Wine, unit and filtered integration suites pass, and the full `run_tests.py --require-windows` suite passes before merge.
- Active docs and test counts are updated; no active deferred list claims field-level views are rejected; historical notes mark the supersession.
- No source changes outside `src/frontend/sema.cpp`, `src/frontend/ownership.cpp`, and `src/codegen/codegen.cpp`; no runtime, allocator, ABI, parser, or diagnostic changes. Integrated review has no open high-severity findings.

## Assumptions

- Autonomous mode: no user questions. Conservative reversible defaults are recorded above.
- Buffer field views are in scope and supported through the existing non-owning buffer pointer view; `in buffer v = cell.Data` is allowed from an immutable owner, and `ref buffer` requires a mutable root. A field view of a buffer field does not own or extend the buffer allocation and cannot replace the field or drop/move the owner while live.
- Field views through local source views are supported via canonical root owner plus a source `ViewUse`; there is no field-path identity in `ViewInfo` or `OwnerFlow`.
- Flat root-scoped loans are intentionally conservative: sibling fields are not disjointly tracked, so mutating any owner field while a field view is live conflicts with `E0605` even if the fields are disjoint. No subobject-precise loan stack is planned.
- Scalar fields report `E0606` (the initializer form is ordinary now, but the declared type is unsupported); `str` fields remain deferred with `E0609`. `E0609` generic/index/str checks retain precedence over `E0606`, `E0310`, and `E0362` as in the order above.
- `in i32 x = p.X` changes from `E0609` to `E0606`; existing unit expectation and docs are updated accordingly. Existing direct `in i32 x = a[0]` stays `E0609`.
- Field views are ordinary local views and stay non-escaping; passing/returning the view binding follows existing `E0608`/`E0604`. Copying a field value (e.g. `Point p = h.Inner` without a view) is unchanged.
- `this.Inner` uses the existing hidden receiver parameter, including its mutability and generic-derived restrictions; no parser changes are needed.
- Wine/MinGW may be unavailable; Windows checks mean Windows-target compilation plus Wine execution where available. Native Windows execution is not claimed.
- Existing public APIs and `ViewInfo` fields suffice; if implementation reveals a need to change headers, diagnostics, parser, runtime, or ABI, stop and amend this plan rather than expanding scope silently.

## Risks and mitigations

- **Root-chain misclassification:** `placeRoot` crosses `Index`; using it blindly could accept `data[0].Field` or miss a temporary root. Mitigation: dedicated member-only traversal, explicit index/temp/capture tests, and fixtures for every rejected shape.
- **Wrong owner or type for field views:** comparing against the root owner type or using the source view slot would break nested fields, source-view field views, and mismatch precedence. Mitigation: compare against final `init->type`, canonicalize through `viewSlots_`, and unit-test canonical `ownerSlot` chains, runtime offsets, and `E0310`/`E0362`.
- **Buffer member lowering loads the wrong address:** loading the view slot as a Var or storing the field address instead of the 8-byte handle would crash or alias the handle storage. Mitigation: use the scalar Member value-load path, assert pointer equality and length/mutation visibility, and verify nonzero-offset and indirect/`this` bases on Linux and Wine.
- **Move-state gaps for root owners:** a Copy field inside a Move struct could be viewed after the struct moved if only the view type is inspected. Mitigation: emit the root `OwnerAccess`/`ViewUse` before `ViewDecl`, preserve existing moved-state priority, and cover moved owners and field-view owner moves/drops/reassigns.
- **Source-view liveness conflicts:** adding a source `ViewUse` can reject a valid reborrow or miss a live source conflict. Mitigation: event order `ViewUse(source)` before field `ViewDecl`, per-view liveness unchanged, and tests for dead-source reborrow, live-source `E0605`, and source death while the field view continues.
- **Over-conservative sibling conflicts:** a field view blocks mutation of any owner field or call borrowing the owner. This is accepted for soundness and documented; tests pin `E0605`/`E0603` rather than treating it as a bug.
- **Owner field mutation path misses field views:** `handlePlaceAssign` must continue to root owner field writes at the canonical owner slot. Mitigation: test `h.Inner.X = ...`, `h.Other = ...`, mut receiver methods, and `ref` field-view writes; no new ownership event kinds.
- **Fixture churn and stale docs:** three fixtures become valid, scalar-field and unit expectations change, and multiple READMEs pin old deferred wording/counts. Mitigation: explicit delete/add list, verify actual counts with `find`, update all WP5 files, and have WP7 grep for stale field-view deferred claims.
- **Verification environment:** Wine/MinGW may be absent; report skips honestly, run focused suites first, and run the full integration suite before merge.
