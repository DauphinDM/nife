# Match Guards

Status: implemented and verified on `dev/match-guards` (WP1 `3051653`, WP2 `113e943`, WP3 `5372dc7`, WP4 `54690e2`, docs `3561512`, review fixes `0bfd45b`); focused Linux/Wine suites pass and full CTest is 23/23 after rebuilding all targets; ready for merge into `development`.

## Goal

Implement guarded `match` arms for both statement and expression matches, tracked by GitHub issue #4. A guard follows the arm pattern list and precedes `=>`, for example `Result.Ok(n, text) if n > 0 => ...`. The scrutinee is still evaluated once; a guard runs only after its pattern matches and its bindings are available, must produce `bool`, and on failure continues to the next arm in source order. Guarded patterns do not establish exhaustiveness. This work replaces the M3.3 deferred-guard diagnostic with working syntax, semantics, ownership/view analysis, code generation, diagnostics, tests, and documentation.

## Current Findings

`plans/structs-m3.3.md` deliberately deferred guards (lines 13, 88, 271). It already records the two required semantic rules: guarded patterns must not count as coverage, and guards must be evaluated after bindings. Both arm structures lack a guard field: `MatchExprArm` and `MatchArm` in `src/frontend/ast.h:186-199` contain only patterns, body, `isElse`, and `loc`.

The parser already recognizes the `if` token in the guard position. `Parser::parsePatternList` (`src/frontend/parser.cpp:833-850`) reports `E0434`, calls `skipGuardToArrow()`, and discards the expression. `parseMatch` and `parseMatchExpr` (`parser.cpp:853-887` and `:1064-1090`) also detect `else if` and discard everything up to `=>`. No lexer or token change is needed because `if`, `=>`, parentheses, and commas already exist.

Sema resolves patterns and installs immutable binding locals inside the fresh arm scope in `Sema::checkMatchArmPatterns` (`src/frontend/sema.cpp:3696-3884`). `covered` is currently updated while patterns resolve, so any valid pattern covers its variant. `checkMatch` and `checkMatchExpr` (`sema.cpp:3886-4019`) check arm bodies afterward, then compute exhaustiveness from `covered`. `alwaysReturns` (`sema.cpp:4136-4153`) already relies on `s.exhaustive` and requires every arm body to return. Guard type checking, guard scope, and non-covering coverage do not exist yet.

Ownership and views do not see guard expressions. `OwnershipFlow::matchFlow` (`src/frontend/ownership.cpp:219-238`) visits only the scrutinee and arm bodies, treating each arm as an independent path from the same pre-match state. Guard moves, calls, mutations, and failures to continue to later arms are therefore invisible, and view liveness cannot include guard uses.

Codegen lowers matches in `emitMatchExpression` (`src/codegen/codegen.cpp:837-902`) and the statement `Match` case (`codegen.cpp:6359-6400`). `emitMatchArmTests` (`codegen.cpp:736-760`) tests all arm tags up front and jumps to arm labels; `emitPatternBindings` (`codegen.cpp:784-835`) copies bindings before the body. There is no path for guard evaluation, guard failure, or retesting later arms. Generic cloning in `src/frontend/generics.cpp:70-105` copies patterns and bodies but would silently drop a new guard field unless updated.

Existing tests expect the old deferred behavior: `tests/compile_fail/match_guard.nife` and `match_expr_guard.nife` expect `E0434` for currently valid guard syntax, and `tests/unit/payload_enum_tests.cpp:1340-1351` expects `E0434` for statement guards, expression guards, and guarded `else`. These must be repurposed, not left stale. Existing match/ownership/view regression tests live in `tests/unit/enum_match_tests.cpp`, `tests/unit/payload_enum_tests.cpp`, `tests/unit/ownership_tests.cpp`, `tests/unit/view_tests.cpp`, `tests/cases/payload_enums*.nife`, and `tests/cases/memory_view_*.nife`.

## Proposed Syntax and Semantics

The grammar remains pattern-first and uses `if` between the pattern list and `=>`:

```nife
match (r) {
    Result.Ok(n, text) if n > 0 => return n;
    Result.Ok(n, text) if Str.Length(text) > 2 => return n + 10;
    Result.Ok(n, text) => return -n;
    Result.Err(code) if code < 0 => return 100;
    else => return 0;
}
```

Multi-pattern unit arms may share one guard, for example `Mode.Fast, Mode.Safe if Retry() => ...`; its guard is tested once when either unit pattern matches. Binding patterns remain single-pattern arms, so `Result.Err(code), Result.None` is still rejected with `E0430`.

Expression matches use the same guard position:

```nife
i32 score = match (r) {
    Result.Ok(n, text) if n > 10 => n + Str.Length(text),
    Result.Ok(n, text) => n,
    Result.Err(code) if code == 0 => -1,
    else => 0,
};
```

A guard applies to the whole pattern list of its arm (`A, B if condition`), and is evaluated once when either listed pattern matches. Payload binding patterns remain single-pattern arms under the existing `E0430` rule. A guard is an ordinary expression parsed with `parseExpr()`: it may contain calls, comparisons, boolean short-circuiting, ternaries, and nested match expressions, but not statement blocks or `return`/`break`/`continue`. Those remain expression errors. Parentheses around the guard are optional.

`else` remains the unconditional, unique, last fallback and cannot carry a guard. `else if condition => ...` is rejected because a guarded fallback would require another fallback and conflicts with the unique-last-`else` rule. There is no wildcard pattern in the language yet, so guarded catch-all behavior requires guarding specific variants and ending with an unguarded `else`.

At runtime, statement and expression matches follow the same order:

1. Evaluate the scrutinee exactly once and stage it by value in temporary storage (unchanged from current lowering).
2. Scan arms in source order. For each non-`else` arm, test its pattern variants against the staged tag.
3. On the first matching arm, copy the matched payload bindings into their immutable arm slots, then evaluate the guard if present in that arm scope. Bindings are visible to both the guard and the body.
4. If the guard is false, discard the arm and continue testing later arms. The body does not execute, arm-local declarations/drops do not run, and pattern bindings are plain non-owning copies.
5. If the guard is true, or the arm has no guard, execute the body and exit the match. There is no fallthrough after a body. An `else` arm executes immediately when reached.

Guards must have type `bool` with no implicit integer truthiness. The scrutinee is staged before dispatch, so a guard that mutates the scrutinee's source variable cannot alter the value being matched or the extracted bindings.

## AST, Parser, and Diagnostics

Add `std::unique_ptr<Expr> guard` to both `MatchExprArm` and `MatchArm`. No new tokens are required. Change `Parser::parsePatternList` to accept a guard output parameter, used by both statement and expression matches. After parsing the pattern list, if the next token is `if`, consume it and parse `parseExpr()` into the arm guard. The guard parser stops at `=>` automatically.

If `if` is followed immediately by `=>`, `,`, `}`, or end of input, report `E0201` with a message such as `expected expression after 'if' in match guard`, skip to `=>` with `skipGuardToArrow()`, and leave the guard empty. If a parsed guard is not followed by `=>`, report `E0200` and recover to the arm arrow. For `else`, retain the existing recovery skip but change the `E0434` message to `an 'else' arm cannot have a guard` and do not attach a guard. Keep malformed-pattern recovery and the single-pattern binding rules unchanged.

Clone guards in `cloneExpr`/`cloneStmt` in `src/frontend/generics.cpp` so generic functions, methods, and concrete enum instances re-check guarded arms under substituted bindings. Clear/rebuild all derived fields exactly as the body is cloned.

Diagnostics reuse existing codes; no new diagnostic code is introduced:

| Situation | Code | Behavior |
| --- | --- | --- |
| Guard expression is not `bool` (including `void`, `buffer`, struct, enum, or an uncompared view) | `E0310` | `checkExpr(guard, Type::Bool)` reports the normal type mismatch. `E0432` remains match-expression-result-only. |
| Missing expression after guard `if` | `E0201` | Parser recovery to `=>`; no guard attached. |
| Missing `=>` after a parsed guard | `E0200` | Existing arrow-expectation diagnostic with recovery. |
| Guard on an `else` arm (`else if ...`) | `E0434` | Repurposed from "guards are not supported" to "an 'else' arm cannot have a guard". Parser skips to `=>`; sema also checks defensively if an AST guard is attached to `isElse`. |
| Guarded pattern for a variant already unconditionally covered by an earlier unguarded arm | `E0422` | Unreachable guarded pattern. |
| Duplicate variant inside one guarded arm, e.g. `A, A if cond` | `E0422` | Duplicate pattern within the arm. |
| No unguarded coverage and no `else` | `E0423` | Non-exhaustive match; guarded patterns do not count. Missing list ignores guarded-only variants. |
| Binding assignment or `ref` borrow in a guard | `E0320` / `E0362` | Existing immutable-binding diagnostics. |
| View passed to an owned/value parameter in a guard | `E0608` | Existing view-owned-use diagnostic. |

`E0434` is therefore a live diagnostic for invalid guard placement, not a retired/deferred marker. All active documentation and tests must stop describing guards as unsupported.

## Semantic Rules

Guard checking happens in the same arm scope where `checkMatchArmPatterns` installed bindings, before checking the body. Both `checkMatch` and `checkMatchExpr` must check `*arm.guard` against `Type::Bool` after pattern resolution and binding installation, then check the body. This makes bindings visible in the guard with the same types, shadowing, immutability, and shadow lifetime as in the body. A bad guard type must not prevent the body from being checked or corrupt the match-expression result type inference.

Coverage requires two sets: global `covered` for variants already covered by earlier unguarded arms, and a per-arm `armSeen` for duplicate detection within the current arm. For each resolved pattern variant:

- If the arm is guarded: report `E0422` when the variant is already in global `covered`; otherwise report `E0422` if it is already in `armSeen`; otherwise record it in `armSeen`. Never set global `covered`.
- If the arm is unguarded: report `E0422` when the variant is in `covered` or `armSeen`; record it in both. This preserves existing duplicate behavior and keeps arity-invalid unguarded patterns covering their variant to avoid redundant `E0423`.
- Multiple separate guarded arms for the same variant are allowed and tested in order: first matching guard wins; if all fail, a later unguarded arm or `else` can handle it.
- Patterns after `else` keep `E0422`; duplicate/non-last `else` keeps `E0424`; unknown/foreign/private/ambiguous patterns keep `E0421`/`E0413`/`E0332`; shape and binding errors keep `E0429`/`E0430`/`E0431`.

Exhaustiveness is `anyElse || every variant covered by an unguarded pattern`. A match whose only arms for a variant are guarded is non-exhaustive unless another unguarded arm or `else` covers it. `alwaysReturns` needs no new return-control logic because guards cannot contain `return`/`break`/`continue`; once `s.exhaustive` excludes guarded coverage, a function is still accepted only when the match is actually exhaustive and every arm body returns. Tests must cover both accepted exhaustive matches and `E0423`/`E0340` cases.

Guard expressions can read bindings, shadowed outer locals, parameters, implicit method fields, and outer views. They cannot assign an immutable binding or create a `ref` borrow of one, use a view where an owned value is required, or declare new locals/views because they are expressions. Pattern bindings remain confined to the arm scope and never escape.

## Ownership and Local Views

`OwnershipFlow` must model guard evaluation and failure as part of each match's control flow. The implementation should use the resolved enum variant metadata to keep separate dispatch paths per scrutinee variant for valid matches:

- After the scrutinee expression, create one dispatch path per enum variant. For each arm in source order, patterns map to their variant indices. A variant not matched by the arm keeps its current dispatch path.
- For a matching variant, create a matched path. If the arm has a guard, evaluate the guard from that path with the existing `condition()` CFG helper so short-circuit operators and side effects produce true and false branches. The true branch joins the shared arm body block. The false branch becomes that variant's next dispatch path, so a false guard continues to later arms that can actually match the same variant. If the arm is unguarded, the matched path joins the shared body block and that variant's dispatch path is consumed.
- The arm body is visited once from the shared body block and connects to the match end; arm-local `scopedStatement` handling, view declaration scopes, and drops remain unchanged. An `else` consumes every remaining dispatch path and has no guard. Any dispatch path not consumed by an unguarded arm or `else` connects to the end as the non-exhaustive fallthrough.
- Guard events on different variant paths may share source locations; existing diagnostic de-duplication by location and code prevents duplicate reports. Do not propagate a guard's side effects into arms that cannot be reached after that guard, such as an `Err` arm after a guard on `Ok`; that avoids false maybe-moved/conflict errors. A later arm for the same variant and an `else` must see the guard-failure state.
- If enum or pattern metadata is unresolved because sema already reported an error, fall back to a conservative arm-by-arm traversal that still visits guard and body expressions without crashing.

This makes moves, drops, reassignments, call borrows, and view uses inside guards visible to move-state and loan-liveness analysis. A move inside a guard affects its true body and the same-variant fallthrough/`else` paths; uses after the match observe a maybe-moved state where a guard may fail after moving an owner (`E0600`/`E0373`). A view use in a guard extends the view's live range to that point and keeps NLL conflict checks (`E0603`/`E0605`) accurate when the owner is mutated, moved, reassigned, or dropped while the view is live. Calling a mutating function or moving an owner in a guard while a view is live is diagnosed exactly like the same operation in an `if` branch. Guard failure performs no owner drop; pattern bindings are non-owning copies, and guard expressions cannot declare buffers or run `drop`.

## Code Generation

Keep the existing guard-free match lowering path unchanged when no arm has a guard, preserving current code shape, proof behavior, and existing tests. Add a guarded dispatch path used only when at least one arm has a guard. The same control-flow design serves statement and expression matches, with the existing result-temp handling.

1. Stage the scrutinee once as today: scalar enums in one slot, payload enums copied into aggregate slots. Allocate any expression-result temp before the scrutinee, and compute `armBase` after scrutinee staging.
2. For each arm in source order, create a test label and a matched-body label (unless it is `else`). Bind the test label, clear codegen state, and reset `nextSlot_` to `armBase`. For a non-`else` arm, reload the staged tag with `loadMatchTag` and compare it with each pattern discriminant; branch to the matched label on any match, otherwise jump to the next arm's test label, or the match end label after the last arm. Reloading the tag per arm is required because an earlier guard may call functions or otherwise clobber registers; the staged scrutinee itself is immutable.
3. At the matched label, copy bindings with `emitPatternBindings` before guard evaluation. For an arm with a guard, clear codegen state, reset `nextSlot_` to `armBase`, emit `emitConditionJumpFalse(*arm.guard, fallbackLabel)` so a false guard jumps to the next arm's test label (or match end after the last arm) and a true guard falls through, then clear state and reset `nextSlot_` again. Guard temporaries are therefore reclaimed and cannot overlap the result temp, staged scrutinee, or binding slots.
4. Emit the body only on the guard-true path. Statement bodies use `genScope(*arm.body)` so arm-local owners are dropped only when the body actually runs. Expression bodies evaluate into the existing scalar temp or aggregate result temp and jump to the match end. Reset `nextSlot_` to `armBase` after each body. An `else` arm goes directly to its body with no tag test and no guard; codegen should reject an attached guard on `else` as an invariant violation.
5. Bind the end label, clear state, restore `nextSlot_`, and return the scalar result or aggregate address as today. The no-else fallback after the last guard is unreachable for valid exhaustive programs, matching the existing statement-match fallback.

Guards must not affect aggregate/enum layout or internal ABI. They add only branching and guard evaluation inside the function body. The expression match result temp, hidden sret/Windows by-reference paths, and `emitStructValue` aggregate rules remain unchanged.

Update codegen traversals that inspect match arms: `collectBindingSlots` must visit guards to find nested-match binding slots, `countLoopUses` must count outer-local uses in guards, and `exprAssignsSlot` must traverse match-expression guards. Keep pattern binding slots excluded from register placement and constant/bounds propagation. Match nodes remain conservatively effectful and ineligible for vectorization/inlining, so proof state is cleared before and after guards and at every arm/test boundary. Existing proof and register tests must remain unchanged and pass.

## Scope and Non-Goals

In scope: guards on unit, multi-pattern unit, and payload binding arms; statement and expression matches; generic enum/function/method clones; guard scope/bindings; coverage/exhaustiveness/`alwaysReturns`; ownership, views, buffer owners, drops, and borrow checks; scalar/aggregate result lowering; diagnostics; Linux and Windows/Wine tests; active documentation.

Out of scope: wildcard, nested, typed, or borrowed patterns (`E0431` remains); guards on `else`; per-pattern guards or `when`; guard-local declarations, blocks, or control flow; enum methods; C ABI changes; enum layout/payload changes; an IR or general optimization pass. Historical statements in `plans/structs-m3.3.md` remain as the record of M3.3 and are not rewritten.

## Work Packages and Dependencies

**WP1 — Frontend syntax, AST, and sema** (`orchestra-implementer`, frontend). Owns `src/frontend/ast.h`, `src/frontend/parser.h`, `src/frontend/parser.cpp`, `src/frontend/sema.h`, `src/frontend/sema.cpp`, and `src/frontend/generics.cpp`. Adds guard fields, parsing/recovery, guard checking, coverage/duplicate rules, `alwaysReturns` integration, generic cloning, and `E0434` repurposing. Depends on nothing.

**WP2 — Ownership and view flow** (`orchestra-implementer`, ownership). Owns `src/frontend/ownership.cpp`. Implements per-variant guarded match CFG, guard expression traversal, guard-failure continuation, `else`/fallthrough, move states, view liveness, and conservative fallback for unresolved metadata. Depends on WP1.

**WP3 — Codegen lowering** (`orchestra-implementer`, codegen). Owns `src/codegen/codegen.cpp`. Adds guarded dispatch while retaining the guard-free fast path, binding extraction before guard, fallback to later arm tests, tag reloads, state/slot resets, and guard traversal in binding/loop/mutation scans. Depends on WP1.

**WP4 — Test suite** (`orchestra-implementer`, tests). Owns all new and modified test files plus test target registration: `tests/unit/match_guard_tests.cpp` (new), `tests/unit/payload_enum_tests.cpp`, `tests/unit/ownership_tests.cpp`, `tests/unit/view_tests.cpp`, `tests/unit/generics_tests.cpp` as needed, `tests/cases/match_guards.nife`, `tests/cases/match_guards_abi.nife`, `tests/cases/memory_view_guards.nife`, `tests/apps/match_guards_app.nife`, `tests/applications.py`, `tests/compile_fail/match_guard*.nife`, `tests/compile_fail/match_expr_guard*.nife`, and `CMakeLists.txt` only for the `match_guard_unit` target. Depends on WP1 for the AST/parser contract; can author tests in parallel with WP2/WP3 but final execution waits for WP2 and WP3.

**WP5 — Documentation and change log** (`orchestra-scribe`). Owns `README.md`, `src/README.md`, `lib/README.md`, `tests/README.md`, `plans/README.md`, and `CHANGELOG.md`. Updates active claims that guards are deferred, describes guard syntax/semantics and repurposed `E0434`, documents the new unit target/cases/counts from the verified run, and adds the Unreleased entry. Depends on WP4 verification so counts and results are factual.

**Integration and review** (conductor plus `orchestra-verifier` and one `orchestra-reviewer`, no file ownership). Integrate in dependency order, run the verification commands below, inspect the integrated diff for coverage, control-flow, register/proof, ownership/view, and stale-diagnostic issues, and return findings to the owning package. WP1 is wave 1; WP2, WP3, and WP4 authoring are wave 2; WP4 verification and WP5 docs are wave 3.

## Tests and Verification

Unit coverage in `tests/unit/match_guard_tests.cpp` and the existing unit files must include:

- Parser AST shape: guards on statement/expression arms, bare and binding patterns, multi-pattern guards, nested match guards, `else` guard rejection (`E0434`), missing guard expression (`E0201`), and shadowing.
- Sema: bool/non-bool guards (`E0310`), guarded-only non-exhaustiveness (`E0423`), guarded plus `else` and guarded plus unguarded coverage, multiple guarded arms for one variant, guarded-after-unguarded unreachable (`E0422`), duplicate patterns within a guarded arm, guarded patterns after `else`, match-expression result typing unaffected by guards, and `alwaysReturns` accept/reject cases.
- Generic cloning: guarded `Option<T>`/`Result<T, E>` and generic struct methods re-check guards with substituted binding types; guard uses in clones survive deep copy.
- Ownership/views: guard moves on a variant path (later same-variant/`else` use reports maybe-moved), guard move not leaking into disjoint variants where it cannot run, moves/drops/reassignments after a guard, guard mutation/call conflict with a live view (`E0605`), owner move while borrowed (`E0603`), guard view use participating in NLL, guard `ref`/owned-use diagnostics (`E0362`/`E0608`), and binding immutability (`E0320`).

Runtime cases in `tests/cases/match_guards.nife` (expected exit 42) must verify source-order guard evaluation, single scrutinee evaluation with side-effect counting, guard-false continuation and guard-true short-circuiting of later arms, one guard evaluation for matching multi-pattern arms, binding values in guards and bodies, nested match expressions in guards/bodies, scalar and payload enums, statement and expression matches, `else` fallback, short-circuit boolean side effects, guarded matches in loops/recursion, and guard-free match non-regression. `tests/cases/match_guards_abi.nife` must cover aggregate match-expression results (structs, payload enums, nested aggregates), guarded methods and by-value/`in`/`ref` functions, and correct internal ABI returns on Linux and Wine. `tests/cases/memory_view_guards.nife` must exercise views and owned buffers across guarded arms, including guard reads, guard calls, NLL release after the match, guard-false fallbacks, and arm-local drops.

`tests/apps/match_guards_app.nife` adds an application run in `tests/applications.py` for both targets (normal exit 0, plus a guard-selected bounds-failure operation with exact status 101 stderr if included). Add compile-fail cases for every external diagnostic path: repurpose `match_guard.nife` and `match_expr_guard.nife` to non-bool guards (`E0310`); add `match_guard_else.nife` and `match_expr_guard_else.nife` (`E0434`); add guard missing-expression (`E0201`), guarded-only non-exhaustive (`E0423`), guarded-after-covered and within-arm duplicate (`E0422`), guard binding assignment/ref (`E0320`/`E0362`), guard view owned-use/conflict (`E0608`/`E0605`), guard move followed by use (`E0600`/`E0373`), and generic guarded non-exhaustiveness (`E0423`). Update `tests/unit/payload_enum_tests.cpp:1340-1351` so valid guarded statement/expression matches analyze cleanly and only guarded `else` expects `E0434`.

Verification commands:

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j

ctest --test-dir build -R 'enum_match_unit|payload_enum_unit|ownership_unit|view_unit|generics_unit|match_guard_unit' --output-on-failure
python3 tests/run_tests.py --nifec build/nifec --filter match_guard --require-windows
python3 tests/run_tests.py --nifec build/nifec --filter memory_view --require-windows
python3 tests/applications.py --nifec build/nifec --require-windows
python3 tests/struct_abi.py --nifec build/nifec --require-windows

ctest --test-dir build --output-on-failure
python3 tests/run_tests.py --nifec build/nifec --require-windows
```

Also run a stale-claim check over active source, library docs, tests, and root docs:

```sh
rg -n "match guards are not supported|guards are deferred|deferred match guards|E0434" src lib README.md tests plans/README.md CHANGELOG.md
```

Remaining matches should describe the new `else`-guard restriction, compile-fail expectations, or historical release/plan notes rather than saying guards are unsupported.

Acceptance criteria:

1. Guard syntax works in statement and expression matches for unit, multi-pattern, payload binding, generic, and nested match forms, with the scrutinee evaluated once.
2. Guards are checked in the arm binding scope, must be `bool` (`E0310`), and only run after pattern match and binding extraction; guard failure continues to the next arm without executing the body or dropping arm-local owners.
3. Guarded patterns never contribute to coverage; only unguarded patterns and `else` establish exhaustiveness; `alwaysReturns` accepts only genuinely exhaustive all-returning matches and rejects guarded-only coverage.
4. `E0434` is emitted only for invalid guard placement on `else` (or defensive sema AST checks), missing expressions use `E0201`, duplicate/unreachable patterns use `E0422`, and non-exhaustive guarded matches use `E0423`.
5. Ownership, borrow, view liveness, and buffer move/drop diagnostics observe guards and guard-failure paths without false errors for unreachable variant paths.
6. Guard-free matches retain current lowering and behavior; guarded lowering preserves scalar/aggregate match-expression results, internal ABI, binding immutability, register placement exclusions, and proof state clearing.
7. New unit, runtime, compile-fail, and application tests pass on Linux and under `--require-windows`/Wine; existing enum, payload, ownership, view, generic, register, proof, and ABI suites remain green.
8. Active docs and test counts match verified behavior; no stale deferred-guard claims remain, and historical M3.3 material stays intact.

## Assumptions

- A guard attaches to the whole arm pattern list (`A, B if cond`); there are no per-pattern guards. Guard evaluation occurs once on a matched arm.
- `else` remains an unguarded unconditional fallback and must be unique and last; `else if` reports `E0434`.
- Guards are value expressions with no implicit truthiness and no statement control flow.
- Multiple guarded arms for the same variant are legal; only unguarded coverage affects exhaustiveness and duplicate/unreachable checks.
- `E0434` is repurposed for guard-on-`else`; no new diagnostic numbers are added. Existing type, parser, duplicate, coverage, binding, and view codes are reused.
- Ownership flow uses variant-aware paths for valid matches rather than correlating runtime values. Guard side effects remain conservative joins on the paths that can reach them; no constant folding of guards is attempted.
- Guard-free match codegen stays on the existing path; no performance optimization for guards is required beyond correct single-scrutinee and branch lowering.
- Native Windows execution remains unverified; Wine is the Windows verification environment, consistent with the existing test harness.

## Risks and Mitigations

- **Coverage/`alwaysReturns` mistakes:** treating guarded patterns as covered can falsely accept non-exhaustive matches or suppress `E0340`. Mitigate with separate global `covered` and per-arm `armSeen`, no guard coverage writes, and focused coverage/return tests.
- **False ownership errors across disjoint variants:** blindly joining guard side effects into every later arm would reject valid `Err` arms after a guarded `Ok` arm that moves a buffer. Mitigate with per-variant dispatch paths and guard-failure edges only for matching variants and `else`.
- **Missed guard ownership effects:** omitting guards from `matchFlow` would miss moves/conflicts and could generate invalid code with moved buffers. Mitigate by visiting guards through the existing `condition()` CFG and testing moves/views in guards and fallback paths.
- **Wrong guard dispatch order:** evaluating guards before tag tests or jumping to the body on false violates semantics. Mitigate with explicit test/matched labels, bindings copied before the guard, false jumps to the next arm test, and side-effect-order runtime tests.
- **Stale tag after a guard:** a guard call can clobber the tag register. Reload the staged tag at every arm test and test with guards that call functions or mutate outer state.
- **Slot/proof state corruption:** guard temporaries or nested match expressions can overlap result/scrutinee/binding slots or leak bounds facts. Mitigate by resetting `nextSlot_` to `armBase`, clearing codegen state before/after guards and at arm boundaries, excluding binding slots from register placement, and running existing proof/register/aggregate suites.
- **Generic clone omissions:** failing to clone guards silently loses guard semantics for generic instances. Clone guards in both arm types and add generic guard unit/runtime cases.
- **Regression from refactoring guard-free matches:** preserve the existing no-guard dispatch path and run the full match, payload-enum, ownership, view, generics, and ABI suites on Linux and Wine.
- **Stale deferred-guard expectations:** old compile-fail and unit tests expect `E0434` for valid guards. Repurpose those fixtures and run the stale-claim search before review.
