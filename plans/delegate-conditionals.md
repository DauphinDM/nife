# Copy delegate conditional expressions

## Goal

Complete Copy aggregate conditional support by allowing `cond ? a : b` where both branches have the same Copy delegate type (delegate locals, top-level function references, and non-capturing or capturing function literals). Retire aggregate `E0337`.

## Design

- Sema `Expr::Kind::Ternary` already validates Copy/Move (`E0703`), buffer (`E0375`), void (`E0314`), and branch type unification via `checkPair`; remove the aggregate exception for delegates. Propagate `delegateFrameEnv`/`delegateInParam` from either branch onto the ternary result (same rule as match expressions), so capturing closures cannot escape through a conditional (`E0711`) and `in delegate` restrictions remain.
- Expected delegate types propagate into both branches, allowing direct function references/function literals; nested and local delegate branches work. Codegen `emitAggregateTernary` already copies the selected 16-byte delegate aggregate into a stack temporary with single condition evaluation/lazy branch evaluation; no layout/ABI/ownership changes.
- No new diagnostics; `E0337` retired.

## Verification

- Positive `tests/cases/delegate_ternary.nife` (Linux+Wine exit 42): delegate locals, direct function references, capturing closures, nested ternaries, ternary passed to a delegate parameter, `Pick(bool)` returning function references, condition-once side-effect helper.
- Fixture `closure_ternary_escape.nife` expects `E0711` for escaping capturing delegate ternary; retired `delegate_ternary.nife` E0337 fixture.
- Unit `delegate_tests.cpp`: clean ternary/local/function-ref/nested cases and capturing escape `E0711`.
- Targeted delegate/closure filters with `--require-windows`, units, then full `run_tests.py --require-windows` before merge.
