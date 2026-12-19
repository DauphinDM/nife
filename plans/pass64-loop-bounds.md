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
