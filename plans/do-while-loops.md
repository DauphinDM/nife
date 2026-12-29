# do-while loops

## Goal

Add a post-tested loop form `do { ... } while (cond);` alongside `while` and `for`.

## Design

- `do` is contextual: a statement starts a `DoWhile` only when the identifier `do` is immediately followed by `{`, so `impl ... for`, assignments, and variables named `do` are unaffected. The body is a single block statement and the trailing `while (cond);` is required.
- AST: `Stmt::Kind::DoWhile` reuses `thenBranch` for the block body and `expr` for the post-condition; generic cloning already copies both.
- Sema: the body is checked in its own scope with loop depth raised; the condition is checked afterwards in the enclosing scope as `bool` (`E0310`), so body locals never leak (`E0321`). `alwaysReturns` is true when the body always returns.
- Ownership flow: entry → body → condition → (body | exit), with `continue` targeting the condition block and `break` targeting the exit, so body owners drop on every path and the backedge reaches a fixed point.
- Codegen: one label pair for the body/condition with `continue` label at the condition and `break` label at exit; the body runs before the first test, the condition uses `emitConditionJumpFalse` to exit or jump back, and proof state is conservatively suspended for the loop body. No vectorization or loop-register promotion is attempted for this form.

## Verification

- Positive `tests/cases/do_while.nife` (Linux + Wine exit 42): basic post-test loop, false condition still executes once, `continue` reaches the post-condition, `break` skips a side-effecting condition call, nested `do` loops, body-owned buffers, capturing closure per iteration, `alwaysReturns` body, generic function and struct-method clones, `do` used as a variable name, infinite loop with `break`.
- Compile-fail fixtures: `do_while_condition_type` (`E0310`), `do_while_scope` (`E0321`), `do_while_missing_while` (`E0200`), `do_while_moved` (`E0600` flow across the backedge).
- `python3 tests/run_tests.py --nifec build/nifec --filter do_while --require-windows`: 33 passed, 0 failures, `windows_runtime=yes`.
