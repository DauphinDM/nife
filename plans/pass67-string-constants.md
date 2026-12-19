# Pass 67: constant string lengths and string-literal propagation

## Goal

Fold `Str.Length`/`Str.ByteAt` for immutable `str` locals initialized from string literals (and propagate through immutable copies) without changing runtime string semantics.

## Scope

- Track compile-time string literal contents for non-`mut`, non-indirect local slots initialized from `StringLit` or from another tracked immutable local.
- `Str.Length(s)` on tracked slot loads immediate byte length; `Str.ByteAt(s, IntLit)` loads immediate byte when in range.
- Do not fold parameters, mutable/uninitialized locals, indirect/taken vars, or values changed by assignment/flow; reset on slot invalidation.
- Tests: positive UTF-8 length/byte constants, immutable copy propagation, mutable local not folded (reassignment works), params/refs unchanged, both targets; benchmark `strlen` fixture before/after and full regression suite outputs.
- Keep changes minimal; record measured results and rejected ideas in plans/performance.md during integration.

## Assumptions

- `str` values are immutable; non-`mut` locals cannot be reassigned or passed as `ref`.
- No new syntax/ABI changes; compiler-only optimization.

## Results

- `src/codegen/codegen.cpp`: added `stringLiterals_` tracking with FlowState/selective-loop save-restore and invalidation; `$Str.Length`/`$Str.ByteAt` fold for tracked immutable locals. New `tests/cases/str_constants.nife` passed Linux+Wine.
- Benchmarks: `strlen` 76.221 -> 10.359 ms (-86.4%, -96 B), isolated full suite aggregate 544.016 -> 474.547 ms (-12.7%), outputs matched; combined pass66+67 integrated aggregate 599.365 -> 490.974 ms (-18.1%), binaries -608 B.
