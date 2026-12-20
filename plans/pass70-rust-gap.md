# Pass 70: Rust runtime-gap phase 1

## Goal

Implement phase 1 of `plans/rust-gap.md` with low-risk proof, constant, peephole, div/mod, and copy/move improvements, keeping only measured wins and exact outputs/artifact hashes.

## Work packages

1. Exact integer/string-length constant propagation, assignment bound reseeding, and `Buffer.New(var)` length aliases with sound mutation/call/alias invalidation.
2. Direct register updates and pure-expression temp ordering; avoid spilling direct index locals in inline buffer writes.
3. Bitmask comparison `test` lowering (`x64::testImm`) and safe implied-conjunct simplification in `&&` conditions.
4. Fused pure `(X / C) op (X % C)` expressions and straight-line quotient cache for `X % C`, preserving signed/negative/INT_MIN/U64 semantics.
5. 4x16-byte SSE2 unroll for `Buffer.Copy`/`Buffer.Move` forward/backward with existing 8/1-byte tails and overlap direction.
6. Tests: `constant_prop.nife`, `mask_compare.nife`, `divmod_fusion.nife`, extended `loop_bounds.nife`, negative bounds aliases in `tests/apps/bounds.nife`, binary codec oracle, x64 encoder tests.

## Assumptions

- No language/ABI/output changes; generated behavior and bounds-failure status `101` unchanged.
- No allocator zero-fill unroll or `rep movsb` unless measured win; no phase 2 vectorizer/phase 3 structural work in this pass.

## Results

- Commit `ef75306` (cherry-picked from `01a6944`): constant/bound/alias propagation, register updates/spill avoidance, `testImm` + implied masks, div/mod fusion and quotient cache, SSE2 copy/move 4x16 unroll, new tests.
- Targeted paired benchmark (11 runs, warmup 2, baseline pre-pass70): `loop` 15.139 -> 10.308 ms (-31.9%), `cond` 11.772 -> 10.993 ms (-6.6%), `divpow` 24.838 -> 16.082 ms (-35.3%), `magicdiv64` 21.652 -> 16.550 ms (-23.6%), `buffer` 9.132 -> 6.148 ms (-32.7%), `bytescopy` 4.711 -> 3.243 ms (-31.2%), `strlen` 10.280 -> 5.205 ms (-49.4%), `stats` 20.049 -> 20.363 ms (+1.6%), `sort` 9.668 -> 9.511 ms (-1.6%). Targeted binary delta 40 B smaller (17,496 -> 17,456 B total); compile 9.599 -> 9.471 ms.
- Full suite (7 runs, warmup 2, 55 fixtures): run sum 483.022 -> 435.472 ms (-9.8%); compile sum 79.022 -> 79.219 ms (+0.25%); binaries 212,912 -> 211,040 B (-1,872 B). All outputs/artifact hashes matched.
- Rust parity (7 runs, warmup 2, compile-runs 1): Nife wins `add`, `base64`, `hex`, `strlen`; 15 cases, runtime faster: Rust 9, Nife 4, tie 2; geomean ratios Rust/Nife: compile=74.82x, run=0.63x, binary=218.51x, stripped=166.01x. Nife times ms: loop 10.079, cond 10.468, divpow 15.818, magicdiv64 16.369, strlen 5.401, buffer 6.145, bytescopy 3.440, jsonlit 8.634, base64 11.829, hex 10.561, sort 9.613, stats 20.059.
- Verification: build clean; full non-GPU CTest 11/11 (670.39 s) after pass70; integrated with structs M2a and review fixes, final full CTest 12/12 passed (760.29 s); `tests/run_tests.py` 262 passed with Windows/Wine; `tests/applications.py` Linux + Wine; new focused tests and `tests/libraries/binary.nife` Linux + Wine; INT_MIN/-1 traps status 136.
- Integrated review found short-circuit `&&`/`||` condition lowering did not save/join `FlowState`, leaking constants/bounds/quotients seeded on a conditionally skipped RHS (e.g., `if (flag && ((b = 0) > 0))`). Fixed in `emitConditionJumpFalse`/`emitConditionJumpTrue` with `FlowState` save/join around each short-circuited operand, matching expression `&&`/`||`; added `short_circuit_state.nife` (and/or/ternary/while state checks) and `bounds.nife` `short-circuit-false` regression (exits 101 with exact buffer bounds stderr).
- Rejected/deferred: allocator zero-fill 64B unroll (grew `$Buffer.New` 48B and regressed `jsonlit` +5.4-6.5% via layout; reverted); magic constant hoist (all 5 callee-saved registers used in magicdiv64 loop; quotient cache already removes duplicate sequences); `rep movsb` skipped (SSE2 unroll measured win); phase 2/3 deferred.
