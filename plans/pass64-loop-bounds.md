# Pass 64: canonical loop-induction bounds elimination

## Goal

Extend pass 54 bounds-check elimination with canonical `while` induction proofs so simple loops with known-length buffers and provable guard bounds avoid per-iteration checks, after pass 63's epoch fix.

## Scope and safe first cut

- Recognize only loops where `stateEnabled()` and existing effectful-loop suspension allow proofs.
- Require one direct local `i32` induction slot `i`, nonnegative pre-loop value bound, no condition writes, exactly one body update at end of body: `i += 1` or `i = i + 1`.
- Accept pure guards proving a body-entry upper bound `U`:
  - `i < X` -> `U = upper(X) - 1`
  - `i <= X` -> `U = upper(X)`
  - `X - i >= K` / `K <= X - i` -> `U = upper(X) - K`
  - `i + K < X` only with explicit overflow proof; otherwise reject.
- Guard `X` is a literal or an invariant bounded slot unwritten anywhere in the condition/body. Reject `||`, side effects, indirect/ref writes, unknown mutable headers, calls outside pass-54 whitelist.
- Seed `valueBounds_[i] = U` only after the condition succeeds (body entry), never inside condition; clear after body/loop as today. Require tail update last; reject mid-body/other updates.
- Handle width/off-by-one via existing `emitInlineBufferAccess` limit (`knownLen - width`): `i < L` proves bytes only; `i + 3 < L` or `L - i >= 4` proves word at `i`; `i+1` needs slack. Never infer lower bound; negative start must still fail.
- Overflow: require `U < INT_MAX` for `+1` update; guard arithmetic cannot wrap. Keep `checkEpoch_` gating for snapshots.

## Second phase

- Symbolic `length == Buffer.Length(in b)` relation for parameter-buffer loops (`Audio.Volume/Mix`, `Checksum.Crc32`), invalidated on header mutation/effects/unsafe/drop.
- Add `Star`/`Minus` constant-index bounds where provable (e.g. `i << 2` already supported; `i * 4` with bounded `i`).

## Tests

- New positive `tests/cases/loop_bounds.nife` covering `i < L`, `i <= L-1`, `L-i>=4`, `i+3<L`, word accesses, nonzero start, nested loop/continue/break, table loops `n < 256` with `n << 2`.
- Negative runtime cases in `tests/apps/bounds.nife`: weak guard byte/word, negative start, mutable guard operand, `i += 2`, mid-body update, overflow near INT_MAX, unsafe/header mutation, parameter buffer guard > length.
- Disassembly probes confirm immediate/dynamic compares removed; full non-GPU CTest and controlled benchmark vs pass 63 baseline; keep only measurable wins and zero behavior changes.

## Assumptions

- Pass 63 must land first so proof snapshots are epoch-gated.
- No new release during pass 64; publish feature and `main` after verification.

## Results

- `src/codegen/codegen.cpp`: added canonical loop-induction proof analysis for effect-free `while` loops: single nonnegative local `i32` induction, tail update `i += S`/`i = i + S`/`i = S + i` with positive literal step, mutation scan rejecting indirect/take/unsafe/condition assignments, absolute guard extraction (`i < X`, `i <= X`, `X > i`, `X >= i`, `X - i >= K`, `K <= X - i`, `i + K < X`/`<=` forms with overflow checks), and buffer-length relative extraction for `i < lengthAlias` and `lengthAlias - i >= K` using `i32 len = Buffer.Length(in b)` aliases. Seeded upper bounds apply only at proven body entry; `step` overflow and negative-start cases stay checked.
- Added `lengthAliases_` tracking (FlowState save/restore/join, invalidation on scalar/buffer writes, take/drop, calls, unsafe and indirect assignment), `relativeBounds_` to skip dynamic cyclic buffer checks when width + constant offset <= proven slack, and selective loop bound/alias/relative preservation across unmutated outer facts (nested loops keep outer facts after/through inner iterations). `$Buffer.New`/`$Buffer.NewUninitialized` calls no longer clear scalar/header proof state since they cannot mutate existing locals/headers; other calls remain full barriers.
- Tests: new `tests/cases/loop_bounds.nife` covers byte/word absolute guards, bounded locals, `<=`, conjunction min, table `n << 2`, nested `if`, and relative `Buffer.Length` byte/word/offset loops on Linux + Windows/Wine. `tests/apps/bounds.nife` + `tests/applications.py` add negative cases (`loop-mutable-limit`, `loop-offset`, `loop-word`, `loop-negative-start`, `loop-mid-update`, `loop-alias-other`, `loop-alias-weak`, `loop-alias-mutated`, `loop-alias-negative-start`, `loop-overflow-plus`) all exiting `101` with exact diagnostic; `loop-overflow-plus` covers wrapping `i + K` guards with large steps and review caught missing guard-offset overflow budget. Disassembly probes confirmed checks removed in absolute and relative loops.
- Benchmarks vs pass63 (`p63-cand`): targeted 11-run medians `audio` 5.845 -> 5.715 ms (-2.2%, -32 B), `crc32` 6.178 -> 6.047 (-2.1%, -48 B), `buffer` 8.389 -> 8.017 (-4.4%), `sort` 9.681 -> 9.459 (-2.3%); full 53-fixture 7-run aggregate within noise (539.4 -> 540.0 ms) with binaries 230,496 -> 230,384 B (-112 B). Focused loop/bounds cases and applications regressions passed Linux+Wine; integrated full non-GPU CTest passed all 10 tests (applications timeout raised to 480 s; engine re-run after freeing `/tmp` disk pressure).
