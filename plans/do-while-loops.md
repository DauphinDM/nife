# do-while loops

## Goal

Add a post-tested loop form `do { ... } while (cond);` alongside `while` and `for`.

## Design

- `do` is contextual: a statement starts a `DoWhile` only when the identifier `do` is immediately followed by `{`, so `impl ... for`, assignments, and variables named `do` are unaffected. The body is a single block statement and the trailing `while (cond);` is required.
- AST: `Stmt::Kind::DoWhile` reuses `thenBranch` for the block body and `expr` for the post-condition; generic cloning already copies both.
- Sema: the body is checked in its own scope with loop depth raised; the condition is checked afterwards in the enclosing scope as `bool` (`E0310`), so body locals never leak (`E0321`). `alwaysReturns` must hold only when every reachable body path returns before escaping via `break`/`continue`; see the follow-up analysis below.
- Ownership flow: entry → body → condition → (body | exit), with `continue` targeting the condition block and `break` targeting the exit, so body owners drop on every path and the backedge reaches a fixed point.
- Codegen: one label pair for the body/condition with `continue` label at the condition and `break` label at exit; the body runs before the first test, the condition uses `emitConditionJumpFalse` to exit or jump back, and proof state is conservatively suspended for the loop body. No vectorization or loop-register promotion is attempted for this form.

## Verification

- Positive `tests/cases/do_while.nife` (Linux + Wine exit 42): basic post-test loop, false condition still executes once, `continue` reaches the post-condition, `break` skips a side-effecting condition call, nested `do` loops, body-owned buffers, capturing closure per iteration, `alwaysReturns` body, generic function and struct-method clones, `do` used as a variable name, infinite loop with `break`.
- Compile-fail fixtures: `do_while_condition_type` (`E0310`), `do_while_scope` (`E0321`), `do_while_missing_while` (`E0200`), `do_while_moved` (`E0600` flow across the backedge).
- `python3 tests/run_tests.py --nifec build/nifec --filter do_while --require-windows`: 33 passed, 0 failures, `windows_runtime=yes`.

## Return-analysis follow-up

### Bug and evidence

`alwaysReturns` treated a `Block` as returning when any child returned, and `DoWhile` as returning solely when the body returned. It ignored reachability and interleaved `break`/`continue`, so this compiled and returned stale register data instead of `E0340`:

```nife
public i32 Pick(bool stop) {
    do {
        if (stop) { break; }
        return 7;
    } while (true);
}
public i32 Main() { return Pick(true); }
```

`continue` before a later `return` (`while (false)`), nested conditional breaks, and unreachable returns after `break`/`continue` had the same unsound acceptance. Existing `while`/`for` analysis is conservative: loops are never proof of returning, including `while (true) { return 1; }` (`E0340`), so infinite-loop nontermination is not accepted as a return proof.

### Fix scope

- Replace `alwaysReturns`'s ad-hoc recursion with a small statement outcome summary (`fallthrough`, `returns`, `breaks`, `continues`). `Block` sequences only while fallthrough is possible and accumulates earlier exits; `Return`/`Break`/`Continue` stop reachability; `If` and exhaustive `Match` union arm outcomes; non-exhaustive/missing-arm matches still permit fallthrough.
- `While`/`For` consume body `break`/`continue` and keep conservative fallthrough (no termination proof, consistent with existing policy); nested loops therefore keep their own `break`/`continue` internal.
- `DoWhile` consumes its body's `break`/`continue`; the loop is always-returning only when the body returns on every path with no fallthrough, break, or continue. Any break/continue/fallthrough path means the loop may fall through (or a `while (true)` path may be nonterminating), so it cannot satisfy `E0340`; a trailing return after the loop can still satisfy it.
- Keep parser, AST, ownership, codegen, ABI, diagnostic code/message/location unchanged. Update docs, inventory, positive coverage, unit tests, and three `E0340` fixtures.

### Assumptions

- Conservative return analysis: loops do not prove termination or nontermination, matching existing `while`/`for` behavior. A `do` body with a `continue`/`break` path is not an always-returning body even when its condition is literal `true`; a later return after the loop is analyzed normally.
- Unreachable statements after a reachable `return`/`break`/`continue` are ignored for return analysis.

### Verification

- Configure/build Release; focused `enum_match_unit`; `run_tests.py` filters `do_while` (`--require-windows`), `return` (`--require-windows`), and `pattern` (`--no-windows`); positive `do_while.nife` Linux exit 42. Full suite left to the conductor.
- Results: Release configure/build succeeded; `enum_match_unit`/`payload_enum_unit`/`match_guard_unit` passed 3/3; filters passed `do_while` 39/0, `return` 127/0, and `pattern` 143/0 (`windows_runtime=no`, `windows_skipped=10`).
