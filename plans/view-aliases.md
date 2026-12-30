# View-of-view local aliases

Status: implemented on `feat/view-aliases` from development `540a8f7` (v0.8.4 + features): sema `4942583`, ownership `0f2b31c`, tests `8c037ba`, docs `2c0787f`, integrated review clean.
Scope: allow a local view declaration to use another local view of the same type as its source, removing the `E0606` view-of-view rejection. Non-escaping local views only; no new view kinds, runtime types, slices, field-level/generic-derived views, returned views, lifetime annotations, or ABI changes.

## Goal

Allow:

```nife
in Point pv = point;
in Point pv2 = pv;        // shared alias of shared alias
ref Point pm = point;
in Point pv3 = pm;        // shared alias of ref view (source dies at alias creation)
ref Point pm2 = pm;       // ref alias of ref view (source dies at alias creation)
```

Aliases resolve to the source view's canonical root owner slot (chain collapse), preserve existing per-view NLL liveness and conflict checks, use the existing pointer-copy lowering, and add no ownership/reborrow special cases unless tests prove one is needed.

## Findings and current anchors

- `Sema::checkViewDecl` (`src/frontend/sema.cpp:6079-6180`) currently rejects any view initialized from another view with `E0606` (`:6125`, `:6130-6131`) and sets `ownerSlot = -1` for view owners (`:6162`). `LocalInfo.isMutable = (viewMode == Ref)`, so a `ref` view source is already mutable and an `in` view source is immutable for the existing `E0362` check.
- `LocalInfo`/`ViewInfo` already store `ownerSlot`, `mode`, `type`, `slot`, and `valid`. `viewSlots_` records each declared view including invalid ones.
- Lowering (`src/codegen/codegen.cpp:7134-7142`) already has usable copy paths: buffer views use `loadSlot(..., Type::Buffer)`, struct/array views use `emitLvalueAddress` on the indirect source view `Var`. `checkExpr` marks view `Var` expressions indirect when `type != Buffer`, so an alias source view resolves to its stored pointer.
- `OwnerFlow` (`src/frontend/ownership.cpp`) already builds its view list from valid views with `ownerSlot >= 0` (`buildViewList` `:134-148`), maps view roots to canonical `ownerSlot` (`rootPlace` `:189-202`), computes independent per-view liveness (`computeLiveness` `:911-960`), and checks conflicts across all views sharing an owner (`findConflict` `:974+`). `ViewDecl`/`ViewUse` events are at `:786-810`; diagnostics are at `:1001-1100`.
- Current `ViewDecl` ownership handling only calls `expression(*s.expr)` for Move types (`:786-793`), which emits `ViewUse` for a view source but emits no source use for struct/array alias declarations.
- Existing tests/docs pin the old rejection: `tests/unit/view_tests.cpp:544-548`, `tests/unit/array_tests.cpp:245`, `tests/compile_fail/memory_view_e0606_view_of_view.nife`, `tests/compile_fail/array_view_chain.nife`, `README.md`, `lib/README.md`, `src/README.md`, `tests/README.md`, `CHANGELOG.md`, and `plans/memory-wave2.md`.

## Design decisions

1. **Canonical owner slot.** For a view source, resolve `ownerSlot` to the source view's canonical root owner slot; for chained aliases this is the root non-view owner slot from the source's resolved alias/source. Use the source `ViewInfo` in `viewSlots_` as the validity authority: the source must have `valid == true` and canonical `ownerSlot >= 0`. A valid alias sets its own `LocalInfo.ownerSlot` and `ViewInfo.ownerSlot` to that canonical slot. `ownerSlot = -1` only when the source is invalid; an alias with an invalid source is marked `valid = false` silently (no extra diagnostic), after the alias's own independent type/mode checks.
2. **Mode matrix.** `in` alias is allowed from an `in` or `ref` view. `ref` alias is allowed only from a `ref` view (`source LocalInfo.isMutable == true`); `ref` from `in` reports existing `E0362`. Original owner mutability/borrow rules still apply through the canonical owner; a `ref` alias is not made mutable by the alias binding itself (view bindings remain immutable, `E0602`/`E0601`).
3. **Error precedence.** Remove the `viewOfView`/`E0606` branch. Keep existing order for deferred `E0609`, delegate/unsupported `E0606`, declared error, temporary `E0607`, non-variable/missing owner, type mismatch `E0310` (against the source view's declared type), and immutable `E0362`. Do not emit a new alias-specific diagnostic for an invalid source view; propagate invalid state with `ownerSlot = -1` to avoid cascades. `E0604` escape, `E0608` owned use, `E0603`/`E0605`/`E0363` conflict rules, and moved-state priority `E0373`/`E0600` remain unchanged.
4. **Ownership events and liveness.** Treat an alias declaration as a use of its source view: emit `ViewUse(source)` before `ViewDecl(alias)` for every valid view source, not only Move types. The alias gets its own view slot and own NLL liveness bit; its `ViewDecl` clears only the alias bit, and its `ViewUse` sets only the alias bit. `rootPlace`, call borrows, mutations, owner moves/drops/reassigns, and `anyLiveView`/`findConflict` all use the canonical `ownerSlot`. Exact expectations:
   - At `ViewDecl(alias)`, conflict checking considers views live *after* the declaration except the alias itself. A `ref` source that is dead after alias creation is therefore not live-after and does not conflict, so `in w = v` and `ref w = v` are valid reborrows when `v` is not used later.
   - If the source remains live after alias creation (used later), an incompatible alias (`in` alias from live `ref` source, or `ref` alias while any source view is live) reports `E0605` through existing `findConflict`.
   - The `ViewUse(source)` before `ViewDecl(alias)` extends source liveness up to alias creation, so owner mutation/conflict between source declaration and alias creation is caught while the source loan is needed for the alias, and moved/dropped buffer owners are caught at the source use.
   - Owner move/drop/reassign while either view is live reports `E0603`; owner mutation/call borrow conflict reports `E0605`; same-call alias conflicts report `E0363`; alias escape `E0604`; owned-use `E0608`; moved owner priority `E0373`/`E0600`.
   - Each alias remains a separate liveness interval: source death does not kill the alias, and alias last use does not require source use. No new event kind or alias-specific conflict branch is planned.
5. **Codegen unchanged.** No source change in `src/codegen/codegen.cpp` or runtime/allocator/ABI files. Verify buffer pointer copy, struct/array indirect pointer copy, double aliases, and mutation visibility on Linux and Wine. If verification exposes a real lowering bug, stop and amend this plan rather than editing codegen under this plan.
6. **Tests and docs.** Replace old `E0606` expectations with positive alias coverage; delete/repurpose old view-of-view compile-fail fixtures; add targeted negative fixtures for the matrix and ownership diagnostics; update active docs and add a historical note to `plans/memory-wave2.md` rather than rewriting its historical decisions.

## Work packages

| WP | Specialist role | Owned files (disjoint) | Depends on |
| --- | --- | --- | --- |
| WP1 | Frontend/sema specialist | `src/frontend/sema.cpp` | — |
| WP2 | Ownership-flow specialist | `src/frontend/ownership.cpp` | — (contract in WP1 design) |
| WP3 | Test specialist | `tests/unit/view_tests.cpp`, `tests/unit/array_tests.cpp`, `tests/cases/view_aliases.nife` (new), new/deleted `tests/compile_fail/*` listed below | WP1/WP2 contract for final runs |
| WP4 | Documentation specialist | `lib/README.md`, `src/README.md`, `README.md`, `tests/README.md`, `CHANGELOG.md`, `plans/README.md`, `plans/memory-wave2.md` | WP1/WP2 design |
| WP5 | Verification specialist | None (read-only; exact commands below) | WP1–WP4 |
| WP6 | Integrated reviewer | None (read-only); fixes return to the owning WP specialist | WP5 |

### WP1 — Sema alias resolution

Files: `src/frontend/sema.cpp` only.

- Remove `viewOfView` handling and its `E0606` branch in `checkViewDecl`.
- Resolve a view source through `viewSlots_`/`LocalInfo.ownerSlot`: valid source with canonical `ownerSlot >= 0` sets the alias's `LocalInfo.ownerSlot` and `ViewInfo.ownerSlot` to the canonical root; invalid source sets `ownerSlot = -1` and forces `ok = false` without an alias-specific diagnostic.
- Keep `LocalInfo.isMutable = (viewMode == Ref)`, `LocalKind::View`, one slot allocation per alias, provenance merge, and all existing validation order. Confirm `ref` alias from `in` source still reaches `E0362`; type mismatch still `E0310`; alias binding reassignment/drop still `E0602`/`E0601`.
- Update the `E0606` message only if needed to remove view-of-view wording; unsupported-type wording remains.

### WP2 — Ownership alias events and liveness

Files: `src/frontend/ownership.cpp` only.

- In `statement` for `ViewDecl`, when the initializer is a valid source view (`views` entry valid and `ownerSlot >= 0`), emit a `ViewUse` event for the source before the alias `ViewDecl` event, for all supported types. Preserve the existing non-view Move initializer path (`OwnerAccess` for buffer moves) and avoid emitting array `OwnerAccess` for non-Move owner array declarations.
- Emit the alias `ViewDecl` with canonical `slot`/`ownerSlot` from `vit->second.ownerSlot` and `viewSlot = vit->second.slot`.
- Keep `buildViewList` filtering invalid views/`ownerSlot < 0`, `rootPlace` canonical mapping, per-slot liveness, and `findConflict` semantics unchanged. Verify/cover exact event order and liveness expectations listed in Design decision 4.

### WP3 — Tests and fixtures

Files:
- `tests/unit/view_tests.cpp`
- `tests/unit/array_tests.cpp`
- `tests/cases/view_aliases.nife` (new, `// expect-exit: 42`)
- Delete `tests/compile_fail/memory_view_e0606_view_of_view.nife`
- Delete `tests/compile_fail/array_view_chain.nife` (replace with array alias owner-reassign coverage)
- Add new compile-fail fixtures:
  - `memory_view_e0362_ref_alias_from_in.nife` (`E0362`)
  - `memory_view_e0310_alias_mismatch.nife` (`E0310`)
  - `memory_view_e0602_alias_reassign.nife` (`E0602`)
  - `memory_view_e0601_alias_drop.nife` (`E0601`)
  - `memory_view_e0603_alias_owner_drop.nife` (`E0603`)
  - `memory_view_e0603_alias_owner_move.nife` (`E0603`)
  - `memory_view_e0605_alias_owner_mut.nife` (`E0605`)
  - `memory_view_e0605_alias_source_live.nife` (`E0605`)
  - `memory_view_e0605_alias_call_conflict.nife` (`E0605`)
  - `memory_view_e0604_alias_escape.nife` (`E0604`)
  - `memory_view_e0608_alias_owned_use.nife` (`E0608`)
  - `memory_view_e0363_alias_call.nife` (`E0363`)
  - `array_view_e0603_alias_owner_reassign.nife` (`E0603`)

Coverage required:
- Positive `view_aliases.nife`: `in` aliases from `in` and `ref` views; `ref` aliases from `ref` views; double/chained aliases; buffer, struct, and array aliases; field/element/byte mutations visible through alias and owner; pointer identity for buffer views; source-view NLL death after alias creation with alias continuing to work; alias last use allowing later owner mutation/drop; alias inside a block/loop/guard path; final checks return exit `42`.
- `view_tests.cpp`: replace the two `E0606` view-of-view cases at `:544-548` with acceptance checks. Assert canonical `ownerSlot` for alias and chained alias, alias `mode`/`isMutable`, one slot per alias, invalid source yields `ownerSlot = -1`/invalid view without a new cascade diagnostic, and all negative diagnostics above (`E0310`, `E0362`, `E0601`, `E0602`, `E0604`, `E0608`, `E0603`, `E0605`, `E0363`, moved priority `E0373`/`E0600`). Add liveness cases: ref source dead-after-alias allowed for `in`/`ref` alias; source used later while incompatible alias live reports `E0605`; source use at alias creation extends its loan to the declaration; alias dies at last use freeing owner move/mutation; branch/loop fixed-point coverage.
- `array_tests.cpp`: replace `analyze(... "in [i32; 2] v = a; in [i32; 2] u = v; }", "E0606")` at `:245` with an accepted array-alias analysis and add an array alias owner-reassignment `E0603` check if not covered by unit in `view_tests.cpp`.
- Update existing tests that assume the old `E0606` rejection only; keep unrelated view/ownership fixtures unchanged.

### WP4 — Documentation

Files listed in the table; do not edit `plans/view-aliases.md`.

- `lib/README.md`: local views section (`:96-100`) — allow local view sources, mode rules (`in` from `in`/`ref`; `ref` only from `ref`), canonical root owner, alias NLL/reborrow semantics, immutable alias binding, E0606 now unsupported declared type only, remove local view-of-view from deferred/limits lists.
- `src/README.md`: view/frontend summary (`:38`, `:69`) — describe canonical alias owner resolution, source `ViewUse` before alias `ViewDecl`, and remove view-of-view from rejected/unsupported lists.
- `README.md`: local views bullet (`:121`) — allow chained aliases.
- `tests/README.md`: update `view_unit` row, integration positive/negative coverage, `view_aliases.nife`, counts (`memory_view_*` 47 -> 58 after deleting `memory_view_e0606_view_of_view.nife` and adding the listed 12; `array_view_*` remains 7 after replacing `array_view_chain.nife`), and deferred wording.
- `CHANGELOG.md`: add an Unreleased Added entry describing view-of-view aliases, canonical ownership/NLL semantics, unchanged codegen, tests/docs.
- `plans/README.md`: add a link/bullet for this plan near Memory Wave 2.
- `plans/memory-wave2.md`: add a brief historical note that the local view-of-view `E0606` restriction and deferred list entry are superseded by `plans/view-aliases.md`; keep the historical implementation text intact.

### WP5 — Verification

Read-only; no source edits. Run from repository root with the existing `build` tree (rebuild after WP1–WP4):

```sh
cmake --build build --parallel 8
ctest --test-dir build --output-on-failure -R '^(view_unit|ownership_unit|array_unit)$'
python3 tests/run_tests.py --nifec build/nifec --filter view_aliases --require-windows
python3 tests/run_tests.py --nifec build/nifec --filter memory_view --require-windows
python3 tests/run_tests.py --nifec build/nifec --filter array_view --require-windows
python3 tests/run_tests.py --nifec build/nifec --filter ownership --require-windows
```

Direct positive on Linux and Wine (isolated temp prefix; expect exit `42` on both):

```sh
tmp=$(mktemp -d)
build/nifec --target linux-x64 -o "$tmp/view_aliases_linux" tests/cases/view_aliases.nife
"$tmp/view_aliases_linux"; test $? -eq 42
build/nifec --target windows-x64 -o "$tmp/view_aliases_windows.exe" tests/cases/view_aliases.nife
WINEPREFIX="$tmp/wineprefix" WINEDEBUG=-all wine "$tmp/view_aliases_windows.exe"; test $? -eq 42
```

Before merge run the full integration suite on both targets where available:

```sh
python3 tests/run_tests.py --nifec build/nifec --require-windows
```

Report exact commands, pass/fail counts, `windows_runtime` status, and any Wine/native-Windows skips. Do not claim native Windows execution unless it actually ran.

### WP6 — Integrated review

Read-only reviewer pass over the integrated diff. Check: canonical owner-chain collapse for chained/invalid-source aliases; source-vs-alias liveness and event ordering; reborrow allowed only when source dies after creation; `E0603`/`E0605`/`E0363`/`E0604`/`E0608`/`E0373`/`E0600` precedence and no diagnostics cascades; no codegen/runtime/ABI/lib/native/packaging edits; docs have no stale view-of-view deferred statements. Findings return to the owning WP specialist, then rerun affected WP5 commands.

## Actual results

Observed on `feat/view-aliases` after integration (`4942583`, `0f2b31c`, `8c037ba`, docs `2c0787f`):

- `cmake --build build --parallel 8` succeeded.
- `ctest --test-dir build --output-on-failure -R '^(view_unit|ownership_unit|array_unit)$'` passed 3/3.
- `python3 tests/run_tests.py --nifec build/nifec --filter view_aliases --require-windows`: 25 passed, 0 failed, `windows_runtime=yes`.
- `python3 tests/run_tests.py --nifec build/nifec --filter memory_view --require-windows`: 151 passed, 0 failed, `windows_runtime=yes`.
- `python3 tests/run_tests.py --nifec build/nifec --filter array_view --require-windows`: 39 passed, 0 failed, `windows_runtime=yes`.
- `python3 tests/run_tests.py --nifec build/nifec --filter ownership --require-windows`: 67 passed, 0 failed, `windows_runtime=yes`.
- Direct `tests/cases/view_aliases.nife` runs exited 42 on Linux and under Wine for the Windows target.
- Integrated review found no issues.
- `python3 tests/run_tests.py --nifec build/nifec --require-windows` (full suite on final branch): 2187 passed, 0 failures, `windows_runtime=yes`.
- Full default CTest was not run; native Windows execution remains unverified beyond Wine.

## Acceptance criteria

- `checkViewDecl` accepts `in`/`ref` aliases of the same type from local views under the mode matrix, resolves alias and chained-alias `ownerSlot` to the canonical root owner, and rejects `ref` alias from `in` with `E0362` and wrong type with `E0310`. `E0606` no longer rejects view-of-view; unsupported declared types still `E0606`.
- Invalid source views propagate as invalid aliases with `ownerSlot = -1`, without new cascade diagnostics; independent alias errors still report their existing codes. View bindings remain immutable (`E0602`/`E0601`) and existing escape/owned-use rules (`E0604`/`E0608`) are unchanged.
- Ownership: alias `ViewDecl` has canonical owner slot and its own liveness bit; valid source gets `ViewUse` before alias `ViewDecl`; source death after alias creation permits alias creation and continuation; live incompatible source reports `E0605`; owner move/drop/reassign while either view is live reports `E0603`; owner mutation/call conflicts report `E0605`; same-call aliases report `E0363`; moved-state priority remains `E0373`/`E0600`.
- `src/codegen/codegen.cpp` and runtime/allocator/ABI/native/packaging files are untouched; buffer/struct/array aliases copy pointers correctly and mutations are visible through aliases on Linux and Wine; `tests/cases/view_aliases.nife` exits `42`.
- Unit tests, new positive case, new compile-fail fixtures, and updated unit expectations pass; old view-of-view fixtures are removed; `memory_view_*` is 58 files and `array_view_*` is 7 files after the listed changes (verify actual counts in docs).
- Active docs and `plans/README.md`/`plans/memory-wave2.md` note describe the new behavior and no active deferred list still claims local view-of-view aliases are rejected.
- WP5 focused checks and full `run_tests.py --require-windows` pass before merge; WP6 integrated review has no open high-severity findings.

## Assumptions

- Autonomous mode: no user questions; conservative reversible defaults recorded here.
- Only local, non-escaping aliases of `buffer`, concrete fixed arrays, and non-generic concrete value structs are in scope. No slices, field-level/generic-derived views, returned views, lifetime annotations, runtime helpers, allocator/ABI changes, or new diagnostic codes.
- The loan model stays flat per canonical owner: views sharing an owner are checked together; there is no nested subloan stack. A `ref` source may be reborrowed only when it is dead after alias creation; if it is live/used later while an incompatible alias is live, `E0605` is expected, not a two-phase reborrow exemption.
- Alias declaration is treated as a source view use for all supported types (not only Move buffers). This is intentionally conservative for owner mutation between source declaration and alias creation and matches the existing Move behavior.
- Source validity is read from `viewSlots_` (`valid` and canonical `ownerSlot >= 0`), and invalid-source alias invalidation is silent after independent alias checks.
- Existing codegen lowering is expected to work unchanged; a lowering defect is an escalation/plan amendment, not an implicit codegen edit.
- Wine/MinGW may be unavailable for some runs; Windows checks mean Windows-target compilation plus Wine execution where available. Native Windows execution is not claimed.
- `plans/memory-wave2.md` is historical and receives only a supersession note; its original design text is not rewritten.

## Risks and mitigations

- **Source-vs-alias liveness bugs:** adding `ViewUse(source)` could reject valid reborrows if source remains marked live after alias creation, or miss conflicts if source use is not emitted. Mitigation: explicit event order `ViewUse(source)` -> `ViewDecl(alias)`, alias `ViewDecl` clears only alias bit, tests for ref-source death, live-source conflict, source-use-before-decl, alias last use, and loops/branches.
- **Chained alias canonicalization:** using the immediate source slot instead of the canonical root, or trusting invalid source `ownerSlot`, would break `rootPlace`/conflict checks. Mitigation: resolve through `viewSlots_` source canonical slot, set `ownerSlot = -1` for invalid sources, and unit-test double aliases, invalid-source propagation, and owner move/drop through a chained alias.
- **Codegen alias pointer copy:** buffer alias uses `loadSlot(...Buffer)` on a view slot; struct/array aliases use indirect `emitLvalueAddress`. A wrong slot kind copy would silently alias wrong memory. Mitigation: positive runtime checks for pointer identity and mutation visibility for all three types on Linux+Wine; no codegen edits under this plan.
- **Diagnostic precedence/cascades:** removing `E0606` can expose old E0606 expectations, and invalid source views could cascade `E0310`/`E0362`/ownership errors. Mitigation: keep independent checks ordered as today, silently invalidate aliases from invalid sources, update old tests/fixtures, add precedence tests for `E0310`/`E0362`/`E0603`/`E0605`/`E0363`/`E0373`/`E0600`.
- **Over-broad liveness change:** marking source use for struct/array aliases extends source loans to alias creation and may reject owner mutation that was previously outside any view use. Mitigation: this is the intended borrow semantics for a reborrow declaration; cover explicitly in unit tests and document in `lib/README.md`.
- **Stale docs/historical claims:** several READMEs and `plans/memory-wave2.md` state local view-of-view is deferred/rejected. Mitigation: WP4 updates all listed active docs and adds a historical supersession note; WP6 greps for stale claims.
- **Verification environment:** Wine/MinGW/display may be absent; report skips honestly and rely on Windows-target compilation plus Wine where installed. Full `run_tests.py` runtime can be long; run focused suites first, then full before merge.
