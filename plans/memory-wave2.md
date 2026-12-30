# Wave 2 local views implementation plan

Status: implemented and verified on `dev/memory-views` (WP2.1 `067389c`, WP2.2a `04e282f`, WP2.2b `6859834`, docs `ae17ee1`, review fixes `5a72ea1`); full integrated CTest 22/22 and `memory_view --require-windows` 127/0 pass; ready for merge into `development`.

> Historical supersession note: the local view-of-view `E0606` restriction and deferred-list entry below are superseded by [Local view aliases](view-aliases.md). Local view declarations may now alias another local view of the same type (`in` from `in`/`ref`; `ref` only from `ref`); `E0606` now covers only unsupported declared view types. Field-level views are also no longer deferred; they are implemented by [Field views](field-views.md) (member-only field chains rooted at named places for concrete non-generic struct, concrete fixed-array, and buffer fields, with flat root-owner loans). Generic-derived views, returned views, byte slices, lifetime annotations, and view field declarations in structs remain deferred. The original Wave 2 design text below is preserved unchanged.

Scope: Wave 2 whole-object local views for `buffer` and value structs only. Byte slices (`slice`, range syntax, slice parameters/builtins, Gate 2B) are **not authorized** by this plan and must not be implemented from it.

## Goal and done criteria

Add non-escaping, scope-inferred local views:

```nife
in buffer ro = owner;   // shared read-only buffer view
ref buffer rw = owner;  // exclusive mutable buffer view
in Point pv = point;    // shared read-only struct view
ref Point pm = point;   // exclusive mutable struct view
```

A view is a local binding, not a new runtime type. It cannot escape its function or be stored in an owned value. Its loan starts at declaration and ends at the last use of that view (non-lexical lifetimes); owner moves, drops, reassignments, and conflicting borrows are rejected only while a loan is live. Buffer views are one pointer slot copied from the owner's data pointer. Struct views are one pointer slot pointing at the owner object (or its existing indirect parameter pointer). No allocator, runtime helper, ABI, FFI, or type-layout change is introduced.

Wave 2 is done when:

- Parser, sema, loan analysis, and codegen implement the syntax and rules below with `E0603`-`E0609` diagnostics and no regression in Wave 1 ownership or existing programs.
- New unit, positive, compile-fail, application, and benchmark coverage passes on Linux and Windows/Wine where available.
- Non-view programs emit unchanged code; view programs add no allocation/drop/runtime helper and satisfy the compile-time/binary-size budgets in `plans/memory-model.md`.
- Documentation is updated and integrated review has no open high-severity findings.

## Current code anchors and architecture

The Wave 2 implementation extends the existing frontend and direct AST-to-x64 lowering; there is no IR and no new runtime abstraction.

### Syntax, AST, and parser

- `src/frontend/token.h:28-30` already has `In`, `Ref`, and `Mut` tokens; `src/frontend/lexer.cpp:75-76` lexes `in`/`ref`/`mut` as keywords. `drop` remains a contextual identifier, not a keyword.
- `src/frontend/ast.h:13-77` defines `Type` (`Void` through `PayloadEnum`, structs/enums by id); there is no view or slice type. `Mode` is `Value`, `In`, `Ref` (`ast.h:91`).
- `Expr` (`ast.h:156-184`) carries `mode`, `indirect`, `take`, `symbol`, `field`, `builtin`, and match/constructor metadata. `Stmt` (`ast.h:201-216`) has kinds `VarDecl`, `ExprStmt`, `Drop`, `Return`, `If`, `While`, `Break`, `Continue`, `Block`, `Match`; `VarDecl` has `isMut`, `declaredType`, `name`, `localSlot`, `expr`. `Param` (`ast.h:218-225`) has `type`, `mode`, `name`, `slot`, `isMut`. `Program` (`ast.h:338-347`) holds concrete declarations plus generic template vectors.
- `src/frontend/parser.cpp:112-156` parses primitive/buffer/struct/enum type names and generic arguments; `parser.cpp:308-312` parses `in`/`ref` argument and parameter modes; `parser.cpp:584-607` parses parameters (`mut`, mode, type) and reports `E0611` for `mut` with `in`/`ref`; `parser.cpp:669-679` parses normal variable declarations; `parser.cpp:869-1029` parses statements, including contextual `drop x;` at `:973-981` and the generic-aware declaration lookahead at `:982-1023`; `parser.cpp:1244-1260` parses call argument modes.

### Sema, borrows, and Wave 1 ownership

- `src/frontend/sema.h:20-25` has `LocalInfo { type, isMutable, slot, mode }`; it does not distinguish owners, borrowed parameters, bindings, and views. `sema.h:182-187` declares `checkBorrow`, `validateArgumentMode`, `checkArgument`, `checkOwner`, and `checkOwnership`; `sema.h:220-222` holds `scopes_`, `moveSlots_`, and `currentLocalCount_`.
- `sema.cpp:2073-2082` checks borrow arguments: non-variable `E0361`, immutable `ref` borrow `E0362`. `sema.cpp:2084-2101` infers omitted `in`/`ref` modes from parameters (`E0360` for explicit mismatch) and detects conflicting arguments in one call with an `unordered_map<int, Mode> borrows` (`E0363`).
- `sema.cpp:2103-2112` treats buffer by-value arguments specially via `checkOwner`; `sema.cpp:2114-2128` marks `e.take` and records `moveSlots_`, rejecting borrowed/ambiguous owners with `E0371` and non-owning drops with `E0601`. It only tracks `buffer` ownership; value structs are copyable and have no move/drop state.
- `sema.cpp:2130-2157` lowers buffer/str indexing into builtin calls (`$Buffer.ReadByte`/`$Buffer.WriteByte`), setting the base expression mode to `In`/`Ref` and calling `checkBorrow`; `sema.cpp:2910-3037` handles method receivers, mutability (`E0405`/`E0406`/`E0407`), receiver borrow entries, and rewrites method calls to ordinary `Call` nodes; `sema.cpp:3300-3338` resolves variable types and sets `indirect` for non-buffer indirect locals; `sema.cpp:3416-3505` handles assignment, field writes, buffer reassignment (`E0602`/`E0320`/`E0610`), and owner transfer on RHS; `sema.cpp:2760-2789` checks constructors by value; `sema.cpp:3513-3532` and `:3820-3841` reject buffer ternary/match-expression results (`E0375`/`E0432`).
- `sema.cpp:3843-3928` is the single-pass statement checker (`VarDecl`, `Drop`, `ExprStmt`, `Return`, `If`, `While`, `Break`, `Continue`, `Match`). `sema.cpp:3930-3949` computes `alwaysReturns`; `sema.cpp:3951-3967` maps aggregate sizes to frame slots; `sema.cpp:3969-4094` sets up parameters/local slots and runs `checkOwnership(fn)` at `:4087` when `moveSlots_` is nonempty; `sema.cpp:4096-4287` registers declarations, resolves layouts/signatures, and checks concrete functions and pending generic clones. `sema.cpp:1622-1655` already provides `containsGenericDerived` for generic-derived types and can be reused for deferred generic-view rejection.
- `src/frontend/ownership.cpp:1-240` is the existing Wave 1 flow pass. It builds block records (`Block` at `:22-26`), records `Access`es (`:10-15`), propagates three states (`Unknown`/`Live`/`Moved`/`MaybeMoved`) through structured statements (`OwnerFlow::statement` at `:147-193`), handles `if`/`while`/`match`/short-circuit/ternary edges (`:59-145`), computes state at each access by walking predecessor blocks (`stateAt` at `:195-220`), and emits `E0373`/`E0600`/`E0363` in `checkOwnership` (`:225-238`). It runs after `checkStmt`; it has no view metadata, no backward liveness, no loan sets, and no mutation/borrow events beyond `take` and per-call temporary `borrows`.

### Code generation

- `src/codegen/codegen.cpp:535-553` (`emitLvalueAddress`) returns a frame address for a direct variable and loads the pointer slot for an `indirect` variable, then adds field offsets. This is the existing mechanism for `in`/`ref` struct parameters and is directly reusable for struct views.
- `src/codegen/codegen.cpp:2182-2215` (`emitParamSetup`) adds owned by-value buffer parameters to `owners_` at `:2189`; indirect (non-buffer `in`/`ref`) parameters use pointer slots. `codegen.cpp:2563-2663` (`emitAggregateCall`) stages by-value aggregate arguments, passes indirect aggregate arguments by lvalue address (`:2628-2633`), and invalidates proof state after calls.
- `codegen.cpp:902-943` (`emitStructValue`) obtains aggregate values; `codegen.cpp:3928-3944` reads variables and zeroes a slot on `e.take`; `codegen.cpp:3336-3418` (`emitInlineBufferAccess`) uses a base variable slot for header/known-length bounds proof; `codegen.cpp:4106-4239` handles aggregate/field/buffer assignments (buffer reassignment at `:4130-4139` stages RHS with `spill()`, drops old owner, stores new pointer); `codegen.cpp:4241-4273` has `$Buffer.Length`, `$Buffer.Pointer`, and inline byte/word builtin fast paths.
- `codegen.cpp:4383-4394` emits `$Buffer.Drop` and `dropOwners`; `codegen.cpp:5997-6019` (`genScope`) saves/restores and drops `owners_`; `codegen.cpp:6021-6179` (`genStmt`) handles declarations, `drop`, returns (staging before owner drops), and control flow; loop `break`/`continue` preserve owner counts around `:6300+`. `clearCodegenState`/`invalidateSlot`/`invalidateIndirectAssignment`/`invalidateForCall` (`:2028-2111`) own proof invalidation. `allocateLoopSlots`/`countLoopUses` (`:995-1048`) exclude aggregate/indirect non-buffer variables from register allocation.
- Runtime allocator and `$Buffer.New`/`$Buffer.Drop` live outside this work (`src/codegen/runtime_memory.cpp`); they must not change. `src/frontend/builtins.h:25-63` already exposes buffer builtins with `In`/`Ref` parameters that views can be passed to.

### Tests and build conventions

- Default CTest registration is `CMakeLists.txt:230-246` (11 unit targets plus Python-driven targets); unit sources are listed in `CMakeLists.txt:231`. Existing ownership unit conventions are in `tests/unit/ownership_tests.cpp:32-120` (`analyze`, `expectClean`, `expectCode`, `expectOne`); generic unit tests also demonstrate direct `Codegen::generate()` symbol checks (`tests/unit/generics_tests.cpp:1336-1394`).
- Positive `tests/cases/*.nife` are auto-discovered by `tests/run_tests.py:1922-1960` and use `// expect-exit: <code>`. Compile-fail `tests/compile_fail/*.nife` are auto-discovered at `tests/run_tests.py:1962-1990` and use `// expect-error: <CODE>`; both compile for Linux and Windows targets with Wine execution when available. Current ownership cases are `tests/cases/ownership_flow.nife` and `ownership_transfer.nife`; existing `tests/compile_fail/ownership_*.nife` must remain unchanged.
- Applications are compiled and run explicitly through `tests/applications.py` (`suite` at `:374-394`; explicit `app()` invocations from `:663-690`, including status-101 exact stderr `buffer index out of bounds\n` operations). Bench fixtures are registered in `tests/bench.py` `FIXTURES` at `:22-81` (and assembled in `build_cases` at `:107-124`); `tests/bench/mem_view_copy.nife` already exists as the copy baseline and `mem_moves`/`mem_frame_*`/`mem_slice_copy` are existing fixtures.

## Wave 2 language and diagnostic contract

### Syntax and AST

Add `Stmt::Kind::ViewDecl` and `Stmt::mode` (default `Mode::Value`) to `src/frontend/ast.h`. A view declaration is parsed only at statement start when the next token is `TokenKind::In` or `TokenKind::Ref`:

```nife
in|ref Type identifier = expression ;
```

`parseViewDecl(Mode mode)` parses the type with `parseType()`, requires an identifier, `=`, expression, and `;`. This is unambiguous because no existing valid statement starts with the keyword `in`/`ref`; call-argument modes and parameter modes keep their current parsing. `in mut`/`ref mut` and `mut in`/`mut ref` combinations are rejected with `E0611` (same code as parameter modifier misuse; wording is updated to mention view declarations). `drop` contextual parsing is untouched. A view declaration is a legal single statement in blocks, `if`/`while` bodies, and `match` arm bodies, and it scopes normally with its enclosing block.

Sema adds `LocalKind { Value, OwnedParam, BorrowedParam, Binding, View }` (or equivalent) and `ownerSlot` to `LocalInfo`; `Type` gains no view or slice kind. A view local reserves exactly one frame slot (including struct views), has `mode` = `In` or `Ref`, `type` = declared type, and stores the owner place identity (`ownerSlot`) for sema and flow analysis. View declarations are validated in `checkStmt`; all loan/liveness diagnostics are emitted by the post-check ownership/loan pass.

### View declaration rules and diagnostics

| Code | Trigger and precedence |
| --- | --- |
| `E0606` | Declared type is not `buffer` or a value struct (scalar, `bool`, enum/payload enum, `void`, unresolved type parameter), or the initializer variable resolves to another view rather than a non-view local/parameter/binding place. Views of views as local bindings are not provided; use call reborrowing. |
| `E0609` | Requested view form is deferred: initializer is a member/index subobject expression (field/element-level view, e.g. `point.X` or `holder.Inner`), declared type is `str` (string view), or the declared/owner struct type is generic-derived (`containsGenericDerived`, including generic template instances and structs transitively containing them). Type/initializer classification takes precedence over `E0606` for these forms. |
| `E0607` | Initializer is a temporary/rvalue (call, constructor, literal, binary/ternary/match result, etc.); owners must be named places bound first. |
| `E0310` | Existing code: declared view type does not match the owner place type. `E0321`/`E0304` continue to cover unknown/duplicate names. |
| `E0362` | Existing code: `ref` view requested from an immutable non-mutable owner binding (including immutable owned parameters and `in` parameters). |
| `E0603` | Owner move, explicit `drop`, reassignment, or scope-exit drop occurs while a live local view loan exists on that owner. `E0373` (definitely moved) and `E0600` (maybe moved) take priority at the same owner operation. |
| `E0605` | A mutating operation or conflicting local borrow occurs while a live local view loan exists, or a view declaration conflicts with an existing live loan: any new mutable loan conflicts with a shared or mutable loan; a new shared loan conflicts with a mutable loan. Includes owner field/index writes, mutating methods/ref call arguments, and shared call borrows against a live mutable view. |
| `E0604` | Local view escapes its scope: returned from a function, assigned directly to a non-view variable or field (including buffer owner reassignment `owner = view`), or used as an aggregate match-expression value arm. |
| `E0608` | View used directly where an owned value is required: a by-value `buffer` or struct argument (including generic calls and enum payload constructors), a normal local initializer from a view, a constructor field argument, or any view argument to a native `extern` function. |

A view may be declared for `buffer` and non-generic concrete value-struct types only. The owner must be a non-view local or parameter place of the matching type (including owned/borrowed buffer and struct parameters, and struct match bindings); `this` is eligible only in a non-generic struct method. `in` views may be created from mutable or immutable owner bindings; `ref` views require a mutable owner binding (`mut` local/owned parameter or `ref` parameter). A view binding itself is never reassignable: assigning to a view name reports `E0602` for both `in` and `ref` views. Mutating through an `in` view uses the existing binding diagnostics (`E0320` for field writes, `E0362` for index/`ref` borrowing, `E0405` for mutating methods).

### Ownership, borrowing, NLL, and escape rules

- **Place identity:** every non-view owner local/parameter/binding has a stable place keyed by its local slot. Each view has a loan kind (`In`/`Ref`) and aliases exactly one owner place. `buffer` owner state remains the Wave 1 three-state (`Live`, `Moved`, `MaybeMoved`) analysis; struct values are always copyable and have no moved state.
- **Loan intervals:** a view's loan begins at its declaration and covers every program point from after the declaration through its last use on that path, including declaration itself as a point. A view with no later use has a loan only at its declaration. Liveness is computed by backward dataflow on the structured CFG (reachable blocks only); loops iterate to a fixed point so views used across backedges stay live at loop headers and body boundaries, while a view declared inside a loop does not leak to the next iteration/outside the loop. `break`/`continue`/`return` edges and unreachable arms do not contribute liveness.
- **Owner operations:** an owner move, `drop`, or reassignment point conflicts with any live view loan on that owner (`E0603`), after checking definite/maybe moved state (`E0373`/`E0600`). Reassignment evaluates its RHS events first, then checks/drops the old owner, so a view last used in the RHS does not conflict with the old owner drop. Scope-exit owner drops are included in the event graph.
- **View declarations:** at a declaration point, compare the new loan kind with loans of other live views on the same owner. Shared+shared is allowed; adding `Ref` to any live loan, or adding `In` to a live `Ref` loan, reports `E0605`. `E0362` mutability is checked before loan conflicts.
- **Calls/methods/builtins/rebinding:** calls create short-lived borrow records from argument modes and receiver modes, mapped to the canonical owner place when the argument is a view. Two arguments aliasing the same place in one call with a `Ref` mode report existing `E0363` (including owner+view, view+owner, and view+view aliases within that call). A call borrow that conflicts with a separate live local view not passed in that call reports `E0605`. A shared view may be reborrowed only as `in`; a mutable view may be reborrowed as `in` or `ref` when the binding is mutable; using a view as its own sole reborrow argument excludes its own loan from conflict checking. Passing a view where an owned/by-value parameter or native boundary is required is rejected (below).
- **Escape/owned-use split:** `E0604` is used for returning a view and for assigning a view directly to a non-view variable or field (scope/owned-place escape, including buffer owner reassignment `owner = view`). `E0608` is used for using a view directly where an owned value is required without exiting scope: a by-value `buffer` or struct argument (including generic calls and enum payload constructor arguments), a normal local initializer from a view, a constructor field argument, or any view argument to a native `extern` function (views are not accepted by native declarations). Reading scalar or nested-struct fields through a view is allowed; copying the read field value is an ordinary value copy. A direct view expression as a match-expression value arm is rejected as an owned-result use (`E0608`).
- **Direct owner mutation vs. reads:** owner field writes, indexed writes, mutating method receivers, and `ref` call borrows are mutation/borrow events checked against live view loans. Direct reads of an owner field/index that do not create a borrow record remain ordinary expressions; call arguments with `in`/`ref` parameters create borrow events. (This conservative boundary is recorded as an assumption/risk below.)
- **Diagnostic discipline:** collect loan/move facts to fixed point first, then emit diagnostics once in deterministic source/event order, deduplicating identical location/code pairs. Moved-state diagnostics (`E0373`/`E0600`) take priority over `E0603` on the same owner operation; `E0363` handles intra-call aliases while `E0605` handles local-view conflicts. No duplicate errors from sema single-pass checks and the post pass.

## Work packages, ownership, and waves

Each package has one accountable specialist and exclusive file ownership within its wave. The conductor owns shared interface decisions, integration, and final reporting, and edits no file concurrently with a package. Files may be reused by a later wave only after the earlier package has landed and been integrated.

| Package | Specialist role | Exclusive files | Depends on | Deliverable |
| --- | --- | --- | --- | --- |
| **WP2.1 View syntax, sema, and loan analysis** | `orchestra-implementer` (frontend/borrow analysis) | `src/frontend/ast.h`, `src/frontend/parser.h`, `src/frontend/parser.cpp`, `src/frontend/sema.h`, `src/frontend/sema.cpp`, `src/frontend/ownership.cpp`, new `tests/unit/view_tests.cpp`, `CMakeLists.txt` (add only view unit target/CTest) | none (after conductor confirms this plan) | Parse local `in`/`ref` view declarations; add AST/local-kind metadata; validate view declarations, mutable-owner checks, escapes, and owned-use diagnostics; extend ownership flow into shared CFG/move/loan analysis with backward NLL liveness, loop fixed points, canonical call-borrow places, and `E0603`-`E0609`; add unit tests. Do not edit codegen, runtime, or Python tests/docs. |
| **WP2.2a View lowering** | `orchestra-implementer` (codegen) | `src/codegen/codegen.cpp` only | WP2.1 | Lower `ViewDecl`: buffer view copies owner data pointer into one non-owner slot; struct view stores lvalue/indirect pointer into one slot; mark struct view reads indirect, support field/method/borrow lowering, never add view slots to `owners_`, never drop views, preserve owner zero-on-move/staging and proof-cache invalidation. No runtime/allocator/ABI edits. |
| **WP2.2b View tests and benchmark** | `orchestra-implementer` (tests/integration) | new `tests/cases/memory_view_*.nife`, new `tests/compile_fail/memory_view_*.nife`, new `tests/apps/memory_views.nife`, `tests/applications.py`, new `tests/bench/mem_view_parse.nife`, `tests/bench.py` (register new fixture only) | WP2.1 contract; final verification after WP2.2a (may draft files once WP2.1 lands) | Add positive runtime cases, compile-fail fixtures for every new code, unit-independent application coverage with bounds status-101 oracles, benchmark view/parse fixture against existing `mem_view_copy` baseline. Do not edit `tests/unit/**`, `tests/run_tests.py`, `CMakeLists.txt`, or existing ownership fixtures. |
| **WP2.4 Documentation** | `orchestra-scribe` | `README.md`, `lib/README.md`, `tests/README.md`, `src/README.md`, `plans/language-completeness.md`, `plans/rust-parity.md` | WP2.2b | Document view syntax/rules, NLL/conflict/escape behavior, `E0603`-`E0609`, limits (no slices/returned views/field views/generic-derived views), test counts and example/benchmark status. Do not claim byte slices or native Windows execution. |
| **WP2.5a Verification** | `orchestra-verifier` | no source ownership | WP2.2b, WP2.4 | Run build, unit, targeted/general suites, applications/libraries, benchmarks on Linux and Windows/Wine where available; report exact commands, counts, timings, binary/compile deltas, skips, and failures. |
| **WP2.5b Integrated review** | `orchestra-reviewer` | no source ownership | WP2.5a | Review the integrated diff for alias/loan soundness, loop/branch fixed points, reborrow/conflict/E0363 split, escape diagnostics, zero-on-move/drop invariants, view slot/drop behavior, proof invalidation, and test coverage; findings return to owning package; no direct edits. |

**Not authorized package:** memory-model `WP2.3 Gated byte slices` is deferred behind Gate 2B. Do not add `slice` type/descriptor/range syntax, `Slice.*` builtins, slice parameters, bounds-failure stubs, slice tests/benchmarks, or runtime changes in this wave. Keep `plans/memory-model.md`'s Gate 2B open; revisit only with measured workload evidence and a separate slice integration design.

### Dependency waves

1. **Wave A:** WP2.1 only; it is the sole writer of frontend files and freezes the AST/sema contract used by lowering and tests.
2. **Wave B:** WP2.2a only, after WP2.1 integration. Its `codegen.cpp` changes are isolated from runtime files.
3. **Wave C (parallel):** WP2.2b and WP2.4, both after WP2.2a. Their file sets are disjoint (tests/Python vs Markdown). WP2.2b may begin drafting against the landed AST before WP2.2a finishes, but runtime verification waits for WP2.2a; WP2.4 must use observed results from WP2.5a where it reports counts/timings and may be revised after verification.
4. **Wave D:** WP2.5a verification after WP2.2b and WP2.4 are integrated.
5. **Wave E:** WP2.5b integrated review after WP2.5a. Any findings are assigned by the conductor back to the owning package, followed by focused re-verification; reviewers do not edit source.

No two packages write the same file concurrently. `cmake/Libraries.cmake`, `cmake/WebFrame.cmake`, `lib/**`, `native/**`, `tools/**`, `packaging/**`, `src/codegen/runtime_memory.cpp`, `src/codegen/runtime_*.cpp`, `src/binary/**`, `src/machine/**`, and `tests/unit/ownership_tests.cpp` are outside this wave's ownership.

## Test matrix

| Layer | Files | Required coverage and oracles |
| --- | --- | --- |
| Unit (`view_unit`) | new `tests/unit/view_tests.cpp`; registered in `CMakeLists.txt` next to `ownership_tests.cpp` | Parser/AST shape for `in`/`ref` view declarations in blocks, if/while branches, and match arms; `E0611` mut combinations; no regression in call-mode parsing/inference or contextual `drop`. Sema/AST checks for every diagnostic `E0603`-`E0609`, one exact diagnostic per focused case where practical (`expectClean`/`expectOne`), plus retained `E0310`/`E0320`/`E0362`/`E0363`/`E0373`/`E0600`/`E0601`/`E0602`/`E0405` interactions. Loan tests: shared+shared allowed, ref exclusivity, NLL last-use ending, declaration-only loan, owner move/drop/reassign after last use allowed, live-view owner operations rejected, branch/return joins, loop zero-iteration/backedge/break/continue fixed points, view-in-loop scope, owner mutation vs shared/ref views, same-call canonical alias `E0363` (owner+view/view+owner/view+view), self-reborrow allowed, separate live-view conflict `E0605`, owned/escape `E0604`/`E0608` including native boundary, deferred `E0609` (field/index/generic-derived/string), view slot count and `currentLocalCount_` one-slot behavior, view local not eligible as owning buffer. |
| Positive runtime cases | new `tests/cases/memory_view_buffer.nife`, `memory_view_struct.nife`, `memory_view_nll.nife`, `memory_view_loops.nife`, `memory_view_control.nife` (all `// expect-exit: 0`, distinct nonzero failure codes for checks) | Auto-discovered by `tests/run_tests.py` for both targets. Buffer: shared reads, concurrent shared views, `in`/`ref` builtins and user parameters, pointer identity, `ref` write visibility, no extra drops/allocations. Struct: field/nested field reads, `ref` field writes, methods through `in`/`ref` views, struct views of locals/parameters/bindings (including `this` where applicable), value copies from fields. NLL: declaration-only loan then owner drop/move/reassign; last-use before owner reuse; RHS view use then owner reassignment; stale view after owner move rejected by negative tests only. Loops/control: view declared inside loop, view used across iterations, break/continue/return paths, branch joins, match arm scopes. |
| Compile-fail cases | new `tests/compile_fail/memory_view_*.nife` (`// expect-error: CODE`) auto-discovered for both targets | At minimum one fixture per code/condition: `E0603` owner move while view live, drop while live, reassign while live; `E0604` return view and assignment/field escape; `E0605` ref-vs-shared declaration conflict, ref-vs-ref conflict, shared-vs-ref view conflict, owner field/index/mut-method mutation while shared/ref view live, shared/ref call borrow conflict with separate live view; `E0606` unsupported type and view-of-view owner; `E0607` call/constructor/rvalue initializer; `E0608` owned buffer/struct argument, normal local initializer, constructor field, enum payload constructor, native `extern` argument; `E0609` field/subobject initializer, generic-derived struct view, string view; plus existing-code checks `E0362` immutable owner for `ref` view, `E0320`/`E0405`/`E0362` mutation through shared view, `E0611` invalid mut/view combination, and moved-state priority (`E0373`/`E0600`) where a view operation touches an already moved owner. Existing `tests/compile_fail/ownership_*.nife` remain unchanged and pass. |
| Application | new `tests/apps/memory_views.nife`; `tests/applications.py` registers it in the suite and adds explicit operations | Realistic runtime program combining buffer/struct views, shared/exclusive borrows, NLL owner drop/reassign after last use, loops, methods/fields, and deterministic checksum/exit. Add view bounds operations (e.g., `bounds-view-read`, `bounds-view-write`) that exit `101` with exact stderr `buffer index out of bounds\n`; verify view reads/writes preserve ordinary buffer bounds behavior and do not corrupt owners. Must compile/run for Linux and Windows/Wine via existing app harness. |
| Benchmark | new `tests/bench/mem_view_parse.nife`; register `mem_view_parse` in `tests/bench.py` `FIXTURES` | Mirror `tests/bench/mem_view_copy.nife` scanning/validating a fixed large buffer but pass/use whole-buffer views (`in buffer`) instead of copying with `Bytes.Slice`; deterministic expected stdout checksum, zero `Buffer.New`/drop calls in measured loop, no new runtime helper. Compare 11 runs/3 warmups against existing `mem_view_copy` and inspect generated code/size; target views alone within 1% runtime/code footprint and no allocations, no non-target fixture regression beyond 3% median (5% outer ceiling) per `plans/memory-model.md`. |
| Regression | existing suites unchanged | All existing unit targets, `tests/cases/*`, `tests/compile_fail/*`, `tests/applications.py`, `tests/libraries.py`, `tests/struct_abi.py`, `generics`/`webframe` checks remain green; non-view generated programs/binary hashes and ABI/runtime behavior stay unchanged. |

## Verification commands

Run from the repository root after integration; use the project's Release build and a temporary work dir on `/tmp/opencode` if needed. Linux commands are required; Windows/Wine commands are required where Wine/MinGW are available, and any missing prerequisite must be reported as a skip/unverified, never as a pass. (This planning task itself runs no Wine or runtime tests.)

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
ctest --test-dir build -R view_unit --output-on-failure
ctest --test-dir build -R "ownership_unit|generics_unit|method_unit|enum_match_unit|payload_enum_unit|struct_layout|struct_abi_unit" --output-on-failure
python3 tests/run_tests.py --nifec build/nifec --filter memory_view --require-windows
python3 tests/applications.py --nifec build/nifec --require-windows
python3 tests/libraries.py --nifec build/nifec --require-windows
python3 tests/struct_abi.py --nifec build/nifec --require-windows
ctest --test-dir build --output-on-failure
python3 tests/bench.py --nifec build/nifec --filter alloc,buffer,json,jsonlookup,mem_moves,mem_view_copy,mem_view_parse --runs 11 --warmup 3
```

Also verify:

- `git diff --stat` / ownership audit confirms no edits to runtime/allocator/ABI files, `lib/**`, `native/**`, `packaging/**`, or unrelated fixtures; no new runtime helper is emitted in view-only binaries, and non-view fixtures retain baseline output/bytes.
- Record compile median and binary-size deltas from `tests/bench.py` (or its JSON output) against the Wave 1/current baseline; Wave 2 compile median budget is at most 5% and new view binaries grow at most 2% and at most 1 KiB (no non-view growth beyond existing baseline). Report Wine skips and native-Windows limitations explicitly.

## Assumptions and risks

### Assumptions recorded for autonomous execution

- Byte slices and Gate 2B remain deferred and unauthorized; no slice syntax/types/builtins/descriptors/tests or runtime changes are in scope.
- Views cover `buffer` and non-generic concrete value structs only. Generic-derived struct types (including template instances and structs transitively containing them) are rejected with `E0609` until a later amendment; generic functions instantiated with non-generic struct arguments may use views in the concrete clone because substitution leaves ordinary concrete types. Local view-of-view aliases are rejected (`E0606`); reborrowing at call sites is supported.
- `E0603`-`E0609` are allocated as in `plans/memory-model.md`; no existing diagnostic codes are renumbered. `E0611` is reused for invalid `mut` combinations on view declarations. The `E0604`/`E0608` overlap in the source plan is resolved by the explicit sink mapping above. Exact human-readable messages may be refined, but codes, locations, and precedence are frozen for tests.
- Direct owner expressions that are plain field/index reads are not borrow events; explicit call/index/method borrows and mutations are. Owner reads while a mutable view is live may therefore be accepted if no borrow/mutation event is formed; this is the deliberately conservative scope boundary for Wave 2.
- No new compiler source file or runtime helper is required; the loan analysis lives in `src/frontend/ownership.cpp` with the existing Wave 1 flow pass. If implementation size requires a private helper file, it remains inside WP2.1 ownership and must be added to `CMakeLists.txt` by WP2.1 without changing other package ownership.
- Native Windows execution is unverified; Windows checks mean Windows-target compilation and Wine execution where available. No Wine/runtime run is part of this planning-only task.

### Risks and mitigations

- **Liveness/alias bugs:** missed view uses, wrong event ordering for assignment RHS vs old-owner drop, unreachable branches, or loop fixed-point mistakes could allow owner drop/move while a view is live or reject valid NLL programs. Mitigation: one shared structured CFG/event graph for move state, view uses, borrows, mutations, and drops; compute fixed points before emitting diagnostics; explicit reachability filtering; unit tests for every control-flow edge and path; review focuses on loop/break/continue/return and self-reborrow semantics.
- **Diagnostic conflicts/cascades:** `E0603`/`E0605`/`E0363` and moved-state diagnostics can overlap; sema and post-pass could emit duplicates. Mitigation: fixed precedence table, canonical owner/place keys, suppress `E0605` for same-call aliases already reported as `E0363`, suppress lower-priority loan errors when moved-state errors fire, and deduplicate by location/code.
- **Codegen misuse of view slots:** accidentally adding a view slot to `owners_` or dropping a view would double-free/free borrowed memory; treating a struct view as an inline aggregate could copy instead of alias; struct view slots must stay out of aggregate frame-slot assumptions. Mitigation: one-slot allocation in sema, `emitLvalueAddress` pointer path for indirect struct views, direct `ViewDecl` lowering, never pushing to `owners_`, runtime tests checking owner drop counts/pointers and mutation visibility, review of `genScope`/`genStmt`/call argument paths.
- **Proof-cache staleness:** writes through `ref` views or aliasing owner/view expressions could leave codegen bounds/length facts stale. Mitigation: do not copy owner proof facts to view slots; `emitInlineBufferAccess` reads headers for unknown view slots; any write/method call/field assignment through a view uses existing conservative invalidation (`invalidateForCall`/member assignment invalidation), and `knownLength_`/bounds facts for owners must be audited and conservatively invalidated where aliasing is possible. No runtime helper is added.
- **Parser/sema compatibility:** `in`/`ref` statements, `mut` handling, implicit method fields, match arm single statements, and generic clones could regress existing syntax/diagnostics. Mitigation: add view parsing only for statement-start tokens (currently invalid starts), keep call-argument/parameter grammar unchanged, reuse `containsGenericDerived`, and run full existing parser/ownership/generics suites.
- **Compile-time/binary budgets:** CFG/liveness analysis on every function could exceed the Wave 2 compile-time budget; per-function views are small but loops require fixed-point work. Mitigation: run analysis only when a function has views or ownership moves (`viewSlots_`/`moveSlots_`), use compact bitsets/worklists, keep deterministic block order, measure median compile time and largest-file deltas, and optimize before landing if over 5%.
- **Deferred-feature scope creep:** field-level views, string slices, lifetime annotations, returned views, generic-derived views, and slices are tempting adjacent features. Mitigation: gate them with `E0606`/`E0609` and keep Gate 2B closed; any extension requires a plan amendment and explicit ownership table.
- **Verification environment:** Wine/MinGW/display-dependent checks may skip. Mitigation: report exact commands and skips, never claim native Windows execution, and keep runtime oracles deterministic for both targets where execution exists.

### Known gaps for review

- `E0609` covers generic-derived struct views even though G2 generics are landed on this branch; enabling views of concrete generic instances would need a follow-up ownership/ABI test decision and plan amendment.
- Direct field/index reads of an owner are not tracked as shared borrow events while a mutable view is live; this is intentionally narrower than a full borrow checker and should be reviewed against intended ergonomics/soundness.
- Slices, returned views, field-level views, view-of-view local aliases, and lifetime annotations remain deferred.
- Native Windows execution remains unverified; only Linux and Windows/Wine results can be claimed.
