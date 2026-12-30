# Index-level local views

Status: implemented on `feat/index-views` from `56d4bde` (v0.8.4 + view aliases + field views + concrete generic-derived views): sema `031d521`, ownership `f873cb2`, codegen audit no diff, tests `65bb6a1`, docs `8384c32`, integrated review clean. Scope: non-escaping local `in`/`ref` views initialized from fixed-array element subobjects and mixed field/index chains.

## Goal

Allow local views on array elements and element fields, including:

```nife
in [i32; 2] row = rows[i];          // dynamic index, one bounds check at declaration
ref [i32; 2] block = grid[i];       // mutable root, writes visible in grid
in Point pv = rows[0].Inner;        // field of an element
in [i32; 2] rv = row.Items[0];      // element of an array field
in Point p = this.Grid[i];          // this-rooted element/field
in Point e = viewArray[i];          // index through an array view
in Box<i32> gv = boxes[i];          // concrete generic array element
in buffer b = pair[i];              // buffer element of [buffer; 2]
```

An index view borrows the canonical root owner, not the selected element. It is a flat root-scoped loan like a field view: sibling element mutation and whole-owner move/drop/reassignment conflict while the view is live; the index value is evaluated once at declaration, and later index-variable changes do not retarget the view.

## Findings and current anchors

- `Sema::checkViewDecl` (`src/frontend/sema.cpp:6104-6249`) currently sets `deferred = initHasIndex || declaredStr`, so every index-subobject initializer reports `E0609` before type/root checks. `ViewRootChainInfo::viewRootChain` (`sema.cpp:641-664`) returns early on the first `Index`, and capture checking only follows direct `Var` or member roots.
- Field-view validation already checks the final field type against the declared type, immediate-root mutability for `ref`, capture roots (`E0712`), canonical source-view `ownerSlot`, and silent invalidation from invalid source views. Index views need the same final checks after removing the blanket index deferral.
- `checkIndex` (`sema.cpp:6251-6287`) already keeps array indexing as `Expr::Kind::Index`, returns the element type, checks the index operand once, and enforces the existing `E0702` Move-array owning-place rule. Buffer and string byte indexing lower to `$Buffer.ReadByte`/`$Str.ByteAt` `Call` nodes, so they are no longer lvalue index chains after `checkExpr`.
- `placeRoot` (`sema.cpp:1042-1047`) already walks both `Member` and `Index` to a `Var`. Ownership `rootPlace` (`src/frontend/ownership.cpp:195-210`) already maps those roots to the canonical owner or source-view owner.
- Ownership `ViewDecl` handling (`ownership.cpp:786-853`) emits source `ViewUse` for direct `Var` aliases and root `ViewUse`/`OwnerAccess` only for `memberRoot` (`:184-188`, members only). It does not evaluate index operands or recognize index/mixed chains. `visitIndices` (`:382-386`) already walks `Member`/`Index` bases and evaluates index operands left-to-right for assignment handling.
- Codegen `emitLvalueAddress` (`src/codegen/codegen.cpp:561-577`) already computes an index lvalue address: evaluates the base, evaluates the index once, bounds-checks against `e.a->type.arrayLength`, multiplies by `sizeOf(e.type)`, adds the base address, and preserves nested/indirect bases through `emitStructValue` (`:1588-1612`). `ViewDecl` lowering (`:7134-7142`) already loads a non-`Var` `Buffer` view handle from the lvalue address, so `pair[i]` is covered by the existing `Index` path.
- `[buffer; N]` is an existing Move array type when built from explicit elements (for example `owned_drop_order.nife`); buffer repetition literals remain `E0703` (`array_buffer.nife`). `in buffer b = pair[i]` is therefore in scope, while buffer byte indexing (`data[0]`) remains deferred.
- Current expectations that must change or remain:
  - `tests/compile_fail/array_view_element.nife` (`in [i32; 2] view = rows[0]`) and `memory_view_e0609_field_index.nife` (`rows[0].Inner`) become valid and are deleted.
  - `memory_view_e0609_index.nife` (`in buffer view = data[0]`) and `memory_view_e0609_string.nife` remain `E0609`.
  - `tests/unit/array_tests.cpp:243` (`in i32 v = a[0]`) becomes `E0606`.
  - `tests/unit/view_tests.cpp:2187-2194` and `:2671-2687` have index cases that become clean acceptance (`rows[0].Inner`, generic array element) or scalar-element `E0606`; buffer byte cases at `:618-620` stay `E0609`.
  - Current fixture totals are 72 `memory_view_*`, 5 `array_view_*`, and 15 `owned_*`.

## Scope and non-goals

In scope: array element views (including nested arrays), field chains over elements, elements of array fields, dynamic index expressions, `this` and source-view roots, concrete generic array elements, `[buffer; N]` element views, index operand evaluation/borrows, declaration-time bounds checks, flat root loans, tests, and active documentation.

Out of scope: parser/AST changes, new diagnostic codes, slices or byte ranges, string views, view fields in structs, returned views or lifetime annotations, generic enum views, array-of-buffer repetition (`E0703` unchanged), new runtime/allocator/ABI behavior, and subobject-precise loans.

## Design decisions

### 1. Sema: index chains are lvalues rooted at named places

Extend the view root-chain helper to walk through both `Member` and `Index` base nodes to a named root `Var`, recording whether a member/index was present. Use it before `checkExpr` for the capture check so a captured root anywhere in a chain reports `E0712`, and after `checkExpr` to classify the final expression.

Keep one `checkExpr(*init)` call; do not re-check index operands separately. After it:

1. Classify byte-index initializers from the lowered call (`$Buffer.ReadByte`/`$Str.ByteAt` with a pre-check index chain) and `declaredType == str` as deferred `E0609`. This runs before `E0606`/`E0310`/`E0362`, preserving `E0609` for both `in buffer view = data[0]` and `in i32 x = data[0]`.
2. Keep delegate `E0704`, unsupported declared type `E0606`, and declared-error handling in their current order. Scalar array element views (`in i32 x = a[0]`, `row.Items[0]`) therefore report `E0606`, matching scalar field views.
3. For a supported declared type, accept an initializer chain whose base walk ends at an existing named place: local, owned/borrowed parameter, `this`, match binding, or local view, excluding constants as roots. If `checkExpr` already produced `Type::Error`, mark the view invalid without adding root/mismatch/mutability diagnostics. A chain whose base is a call, constructor, conditional, or other rvalue reports `E0607`; a non-chain rvalue retains its existing `E0607` behavior.
4. For a valid chain, compare `declaredType` with the final `init->type` (not the root type), reporting `E0310` on mismatch. For `ref`, require the immediate root binding to be mutable (`LocalInfo.isMutable`, covering `mut` locals/parameters, `ref` parameters, `ref` views, and mutable `this`); otherwise report `E0362`. `in` accepts mutable or immutable roots.
5. Resolve `ownerSlot` exactly like field views: a root local view contributes its canonical `ownerSlot` when valid; an invalid source view silently makes the new view invalid with `ownerSlot = -1`; a non-view root contributes its own slot. Merge root provenance and allocate one view slot as today.

Indexing a non-array through a wrong initializer keeps `checkExpr`'s existing diagnostic (`E0324`/`E0310`/etc.); a non-array index in a view initializer is not reclassified as `E0607`. Move-array indexing keeps `checkIndex`'s `E0702` owning-place rule.

### 2. Ownership: evaluate indices, then emit the root loan once

For a `ViewDecl` whose initializer is a `Member`/`Index` chain ending at a `Var` root:

- First call `visitIndices(init)` so every index operand is analyzed left-to-right for calls, borrows, moves, and pending-argument conflicts before the view exists. Do not add a second `expression(init)` pass, duplicate operand events, or an extra long-lived root `activeBorrows` entry; operand call borrows end normally before the view loan begins.
- Then emit the root place event: `ViewUse` on the source view's canonical owner when the root is a view, `OwnerAccess` when the root is a non-view movable place (`movePlace(root->symbol)`), and no event for a Copy non-view root. Keep direct `Var` view-alias handling unchanged.
- Emit `ViewDecl` on the new view's own slot with the canonical root `ownerSlot` after the root event. Do not fall through to the generic Move-initializer `expression(init)` branch for chains, which would double the source event.

`rootPlace` and flat `findConflict`/`anyLiveView` already cover index writes and call borrows rooted at the canonical owner, so no subobject tracking or new event kind is needed. Expected outcomes are: owner or sibling-index mutation and conflicting call borrows while live -> `E0605`; owner move/drop/reassignment while live -> `E0603`; source-view reborrow/NLL and live-source conflict follow existing `ViewUse`/`ViewDecl` rules; moved owner priority remains `E0373`/`E0600`; escape/owned use remain `E0604`/`E0608`; view assignment/drop remain `E0602`/`E0601`.

### 3. Codegen: reuse lvalue-index and buffer-handle paths

No new lowering path is expected. `emitLvalueAddress` already handles nested `Index` bases, indirect source-view roots, `this` member bases, dynamic indices, bounds checks, and element strides; `ViewDecl` already loads a `Buffer` handle for non-`Var` lvalues. The codegen owner audits these paths against `grid[i][j]`, `rows[0].Inner`, `this.Grid[i]`, `viewArray[i]`, and `pair[i]`. Edit `codegen.cpp` only if a concrete failing case proves an uncovered path; otherwise a no-diff audit report is the expected result. No runtime, allocator, ABI, or drop-helper changes are allowed.

Bounds checks execute once at declaration before the view pointer is stored. Failure keeps the existing array oracle: status `101`, stderr `array index out of bounds\n`. Later uses of the view do not re-check the original index, and changing the index variable does not change the bound element.

### 4. Tests and active documentation

The positive case must prove reads/writes through `in`/`ref` index views, mutation visibility in both directions, nested/dynamic indexing, `this`, array-field elements, source-view bases, aliases, generic elements, `[buffer; 2]` element views (pointer/byte visibility and owner mutation after last use), index evaluation once via a side-effecting index function, and index-variable reassignment not retargeting the view.

Negative coverage must exercise the distinctions above: buffer byte index and string view remain `E0609`; scalar element `E0606`; temporary/rvalue array root `E0607`; declared/final-type mismatch `E0310`; immutable `ref` root `E0362`; flat owner/sibling mutation `E0605`; owner drop/move/reassign `E0603`; escape `E0604`; owned use `E0608`; captured root `E0712`.

## Work packages

| WP | Specialist role | Owned files (disjoint) | Depends on |
| --- | --- | --- | --- |
| WP1 | `orchestra-implementer` — sema/frontend | `src/frontend/sema.cpp` | — |
| WP2 | `orchestra-implementer` — ownership flow | `src/frontend/ownership.cpp` | — |
| WP3 | `orchestra-implementer` — codegen audit/fix | `src/codegen/codegen.cpp` (only if a concrete defect requires a change) | — |
| WP4 | `orchestra-implementer` — tests/fixtures | `tests/unit/view_tests.cpp`, `tests/unit/array_tests.cpp`, optional `tests/unit/owned_field_tests.cpp`, `tests/cases/index_views.nife` (new), deleted and new `tests/compile_fail/*` listed below | WP1–WP3 |
| WP5 | `orchestra-scribe` — documentation | `README.md`, `lib/README.md`, `src/README.md`, `tests/README.md`, `CHANGELOG.md`, `plans/README.md`, `plans/memory-wave2.md` | WP4; final snapshot after WP6 |
| WP6 | `orchestra-verifier` — read-only verification | none | WP1–WP5 |
| WP7 | `orchestra-reviewer` — read-only integrated review | none | WP6 |

Waves: WP1, WP2, and WP3 start in parallel. WP4 follows their integration. WP5 updates scope, examples, and counts, then WP6 verifies; WP5 records observed verification results before WP7 review. Fixes return to the owning package; no two packages write the same file concurrently.

### WP1 — Sema

In `src/frontend/sema.cpp` only:

- Replace the member-only/index-rejecting root-chain logic with a `Member`/`Index` base walk to a root `Var`; keep pre-check root capture detection for all chains.
- Narrow deferred `E0609` to string views/string fields and byte-index initializers that lower to `$Buffer.ReadByte`/`$Str.ByteAt`; keep byte-index precedence over unsupported declared types.
- Classify array element and mixed chains as named-place lvalue chains, enforce final-type `E0310`, immediate-root `ref` mutability `E0362`, temporary/rvalue root `E0607`, named-place root validity, canonical source-view `ownerSlot`, and invalid-source propagation.
- Keep direct `Var`/alias behavior, scalar-element `E0606`, delegate `E0704`, capture `E0712`, Move-array `E0702`, and single-check index operand behavior unchanged. No header or diagnostic-catalog change.

### WP2 — Ownership

In `src/frontend/ownership.cpp` only:

- Replace/extend the member-root `ViewDecl` branch with a `Member`/`Index` chain root helper that excludes direct `Var` (handled by existing alias logic).
- Call `visitIndices(init)` before emitting the root `ViewUse`/`OwnerAccess` and before `ViewDecl`; skip the generic Move-initializer expression branch for chains to avoid duplicate events.
- Keep `placeRoot`/`rootPlace` canonical mapping, view liveness, flat owner conflicts, and event ordering unchanged. Verify sibling-index writes and call borrows resolve to the canonical owner and that invalid views emit no events.

### WP3 — Codegen audit

Audit `src/codegen/codegen.cpp` only; default to no diff. Confirm `emitLvalueAddress` handles nested `Index`, indirect view bases, `this`, and element strides; confirm `ViewDecl` buffer lowering loads the handle from a non-`Var` `Index` address. If a concrete case fails, make the smallest fix in `codegen.cpp` and report the failing case; do not alter runtime, allocator, ABI, drop helpers, or unrelated lowering.

### WP4 — Tests and fixtures

Owned test files:

- Update `tests/unit/view_tests.cpp`: replace the old index `E0609` expectations with clean index-view acceptance and scalar-element `E0606`; add canonical `ownerSlot`/validity/one-slot checks, invalid-source propagation, `ref` root mutability, temporary/conditional/call `E0607`, mismatch `E0310`, capture `E0712`, flat owner/sibling mutation `E0605`, owner move/drop/reassign `E0603`, source-live conflict, escape/owned-use, NLL last-use, `this`, source-view base, and generic array element cases. Keep buffer byte cases `E0609`.
- Update `tests/unit/array_tests.cpp`: change line 243 to `E0606`; add accepted element views for nested arrays, array-of-array elements, array-field elements, generic element arrays, and `in`/`ref` mutation.
- Optional `tests/unit/owned_field_tests.cpp`: add a focused `[buffer; 2]` element view compile/drop probe if it fits the existing harness; do not change Move/ABI expectations.
- Add `tests/cases/index_views.nife` with `// expect-exit: 42` covering the positive matrix in Design decision 4.
- Delete `tests/compile_fail/array_view_element.nife` and `tests/compile_fail/memory_view_e0609_field_index.nife` (now valid). Keep `memory_view_e0609_index.nife` and `memory_view_e0609_string.nife`.
- Add these `memory_view_*` compile-fail fixtures (one expected code each):
  - `memory_view_e0607_index_root_temp.nife` (`E0607`)
  - `memory_view_e0606_index_scalar.nife` (`E0606`)
  - `memory_view_e0310_index_mismatch.nife` (`E0310`)
  - `memory_view_e0362_index_immutable_root.nife` (`E0362`)
  - `memory_view_e0605_index_owner_mutation.nife` (`E0605`, use a sibling element write to prove flat root loans)
  - `memory_view_e0603_index_owner_drop.nife` (`E0603`)
  - `memory_view_e0603_index_owner_move.nife` (`E0603`)
  - `memory_view_e0603_index_owner_reassign.nife` (`E0603`)
  - `memory_view_e0604_index_escape.nife` (`E0604`)
  - `memory_view_e0608_index_owned_use.nife` (`E0608`)
  - `memory_view_e0712_index_capture_root.nife` (`E0712`)
- Expected fixture totals after these edits: 82 `memory_view_*` (72 - 1 + 11), 4 `array_view_*` (5 - 1), and 15 `owned_*`; 177 positive cases. Count them with `find` before WP5 documents them.

### WP5 — Documentation

Update active claims only; do not rewrite released changelog sections or historical plan bodies. In `README.md`, `lib/README.md`, and `src/README.md`, document element/mixed index chains, allowed roots and dynamic indices, `this`/source-view/generic/buffer-array cases, one-time index evaluation and declaration bounds checks, flat root loans, and the narrowed `E0609` boundary (`data[0]` byte indexing and `str` views remain deferred; scalar elements are `E0606`). In `tests/README.md`, update unit/case coverage, the 82/4/15 counts, and add the verification snapshot after WP6. Add an Unreleased `CHANGELOG.md` entry and adjust existing Unreleased view bullets that currently say all index/`str` forms remain `E0609`. Add the plan entry to `plans/README.md`, and extend the top supersession note in `plans/memory-wave2.md` to state that index view chains are implemented by `plans/index-views.md`, leaving the original design text intact.

### WP6 — Verification

Read-only; run from the repository root after WP1–WP5, report exact commands/results, fixture counts, `windows_runtime` status, and any skipped checks:

```sh
cmake --build build --parallel 8
ctest --test-dir build --output-on-failure -R '^(view_unit|ownership_unit|array_unit|owned_field_unit|generics_unit)$'
python3 tests/run_tests.py --nifec build/nifec --filter index_views --require-windows
python3 tests/run_tests.py --nifec build/nifec --filter memory_view --require-windows
python3 tests/run_tests.py --nifec build/nifec --filter array_view --require-windows
python3 tests/run_tests.py --nifec build/nifec --filter ownership --require-windows
python3 tests/run_tests.py --nifec build/nifec --filter field_views --require-windows
python3 tests/run_tests.py --nifec build/nifec --filter generic_views --require-windows
```

Direct positive on Linux and Wine (both must exit 42):

```sh
tmp=$(mktemp -d)
build/nifec --target linux-x64 -o "$tmp/index_views_linux" tests/cases/index_views.nife
"$tmp/index_views_linux"; status=$?; test "$status" -eq 42
build/nifec --target windows-x64 -o "$tmp/index_views_windows.exe" tests/cases/index_views.nife
WINEPREFIX="$tmp/wineprefix" WINEDEBUG=-all wine "$tmp/index_views_windows.exe"; status=$?; test "$status" -eq 42
```

Also compile and run a temporary out-of-range declaration probe (`in [i32; 2] row = grid[2];` with `[[i32; 2]; 2] grid`) under both targets and require exit `101` with exact stderr `array index out of bounds\n`. Before merge run the full suite:

```sh
python3 tests/run_tests.py --nifec build/nifec --require-windows
```

Native Windows execution is not claimed; if Wine is unavailable, report the limitation rather than claiming Windows runtime proof.

### WP7 — Integrated review

Review the integrated diff for diagnostic precedence and byte-index classification, capture checks through index chains, one-time `checkExpr`/index evaluation, canonical `ownerSlot` and invalid-source propagation, ownership event order and no duplicate `ViewUse`/`OwnerAccess`, flat root conflicts, codegen edge cases for nested/indirect/buffer indices, fixture counts and deleted expectations, and stale active documentation claiming all index views are deferred. Return findings to the owning WP; re-run affected WP6 checks after fixes.

## Actual results

Observed on `feat/index-views` after integration (`031d521`, `f873cb2`, `65bb6a1`, docs `8384c32`):

- `cmake --build build --parallel 8` succeeded.
- `view_unit`, `ownership_unit`, `array_unit`, `owned_field_unit`, and `generics_unit` passed 5/5.
- `python3 tests/run_tests.py --nifec build/nifec --filter index_views --require-windows`: 25 passed, 0 failed, `windows_runtime=yes`.
- `--filter memory_view --require-windows`: 199 passed, 0 failed, `windows_runtime=yes`.
- `--filter array_view --require-windows`: 33 passed, 0 failed, `windows_runtime=yes`.
- `--filter ownership --require-windows`: 67 passed, 0 failed, `windows_runtime=yes`.
- `--filter field_views --require-windows`: 25 passed, 0 failed, `windows_runtime=yes`.
- `--filter generic_views --require-windows`: 25 passed, 0 failed, `windows_runtime=yes`.
- Direct `tests/cases/index_views.nife` runs exited 42 on Linux and under Wine for the Windows target.
- WP3 codegen audit passed nested/indirect/`this`/source-view/buffer-index probes on Linux and Wine (exit 42; out-of-range declaration probe exit 101 with exact `array index out of bounds\n` stderr), with no codegen diff.
- Fixture totals: `memory_view_*` 82, `array_view_*` 4, `owned_*` 15; 177 positive cases.
- Integrated review found no issues.
- `python3 tests/run_tests.py --nifec build/nifec --require-windows` (full suite on final branch): 2233 passed, 0 failures, `windows_runtime=yes`.
- Full default CTest was not run; native Windows execution remains unverified beyond Wine.

## Acceptance criteria

1. `in`/`ref` views accept array elements and mixed member/index chains rooted at named local, parameter, `this`, match-binding, or view places, including dynamic and nested indices, elements of array fields, source-view bases, concrete generic array elements, and `[buffer; N]` elements.
2. Buffer/string byte-index initializers and `str` views remain `E0609`; scalar/unsupported element views report `E0606`; temporary/rvalue roots report `E0607` for supported declared types; mismatches report `E0310`; immutable `ref` roots report `E0362`; captured roots report `E0712`; check errors do not cascade. Index operands are checked once.
3. Index views use canonical root `ownerSlot` and flat root loans: index operands are evaluated before the root event and `ViewDecl`, root `ViewUse`/`OwnerAccess` is emitted exactly once, owner/sibling mutation or call borrow while live reports `E0605`, owner move/drop/reassign reports `E0603`, and existing NLL/source-reborrow, moved-priority, escape, owned-use, and view-binding rules are unchanged.
4. Codegen evaluates the index once at declaration, computes the correct nested/indirect/buffer address, checks bounds once with status `101` and exact array stderr, and does not retarget on later index changes. No runtime, allocator, ABI, or drop behavior changes.
5. Unit tests, the new exit-42 positive on Linux and Wine, focused filters, the temporary bounds probe, and the full `run_tests.py --require-windows` suite pass with `windows_runtime=yes`. Fixture counts match 82/4/15.
6. Active docs, changelog, tests notes, plan index, and Wave 2 supersession note are consistent; no stale active claim says array element views are deferred.
7. Integrated review has no open high-severity findings.

## Assumptions

- Autonomous mode: no questions; conservative defaults are recorded here.
- Byte indexing (`data[0]`) lowers to a call and is not an lvalue subobject. It stays deferred with `E0609`, while array indexing (including `[buffer; N]` element selection) stays an `Index` lvalue and is supported.
- `[buffer; N]` arrays already exist with explicit element construction; making buffer repetition literals Copy is not part of this work.
- No parser, AST, header, diagnostic code, CMake, runtime, allocator, or ABI change is required. Codegen changes are conditional on a proven defect.
- No committed application fixture is added; declaration-time bounds behavior is checked with the temporary WP6 probe against the existing array oracle.
- Wine is assumed available for Windows-target runtime checks; native Windows execution remains unverified unless actually run.

## Risks and mitigations

- **Diagnostic precedence regression:** removing blanket index `E0609` exposes `E0606`/`E0607`/`E0310`/`E0362` paths, while byte-index `E0609` must stay ahead of unsupported-type errors. Mitigation: classify byte access from the post-check call, keep the ordered validation above, retain buffer-byte fixtures, and add explicit unit/fixture precedence cases.
- **Double event or double evaluation:** ownership could emit both a chain root event and the old Move-initializer event, or sema/codegen could evaluate index operands twice. Mitigation: chain branch precedes the Move fallback, ownership uses `visitIndices` only for operand analysis, sema calls `checkExpr` once, and the positive case includes a side-effecting index function.
- **Subobject-loan leak:** treating the element as the loan root would allow sibling mutation or miss owner moves. Mitigation: reuse canonical `placeRoot`/`rootPlace`, add sibling-index `E0605` and owner move/drop/reassign `E0603` coverage.
- **Indirect/nested address bug:** source-view bases, nested arrays, or `this` may expose a path not exercised by field views. Mitigation: dedicated WP3 audit and positive matrix on Linux/Wine; WP3 owns any minimal fix.
- **Stale docs/counts:** active docs and Unreleased changelog bullets currently say all index views are deferred. Mitigation: explicit WP5 file list, 82/4/15 count check, stale-claim grep before review.
