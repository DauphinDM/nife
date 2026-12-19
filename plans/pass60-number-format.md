# Pass 60: two-digit FormatI64 emission

## Goal

Halve the serial decimal quotient chain in `Numbers.FormatI64` by emitting two digits per division while preserving exact output bytes, signs, thresholds, return values, and destination unchanged on failure.

## Scope and file ownership

One implementer owns:

- `lib/Numbers.nife`
- `tests/cases/number_format_oracle.nife` (new, auto-discovered, `// expect-exit: 0`)

Do not edit `tests/libraries/text.nife` (pass 58 owns it concurrently), runtime, codegen or other files. Use isolated compiler `/tmp/opencode/nife-loop-p56-58-cand/nifec` with staged share for tests/timing; no repo CMake/build/packaging.

## Change

- Keep existing threshold digit-tree/value magnitudes/capacity check/negativity handling and `FormatI32` delegation.
- Replace the one-digit loop (`remaining / 10`) with two-digit pairs:
  - while `remaining <= -100`: `q = remaining / 100`; `r = (q * 100 - remaining) as i32` (0..99); `tens = (r * 205) >> 11` exact floor for 0..99; `ones = r - tens * 10`; `pos -= 2`; write `48 + tens` at `pos`, `48 + ones` at `pos + 1`; `remaining = q`.
  - Final remainder in `[-99,0]`: if `remaining <= -10`, write final two-digit pair similarly and decrement pos by 2; else write one final digit `48 - (remaining as i32)` at `pos - 1`.
- Preserve `INT64_MIN` handling without positive overflow, zero case, offset handling, return byte count (`20` for min, `19` for max), and `-1` unchanged output on invalid offset/capacity.
- Keep no source comments; exact decimal bytes.

## Tests

- Add `number_format_oracle.nife`: deterministic LCG signed i64 values plus boundaries `0, ±1, ±9, ±10, ±99, ±100, ±999, ±1000`, powers of ten, min/max, compare against an independent naive decimal reference, test positive/negative offsets, exact/tight capacity and sentinel unchanged on failure, and verify output bytes/return values.
- Run existing `tests/libraries/text.nife` against new library (compile with isolated stage) to confirm its boundary tests still pass, Linux + Windows/Wine if practical.
- Measure `i64fmt` before/after with 11 runs; keep if win reproducible; report bytes.

## Verification

- Conductor integrates docs, full CTest, benchmark, packaging/publish.

## Results

- Landed two-digit pair emission in `Numbers.FormatI64` (`remaining / 100`, exact `(r*205)>>11` tens split), preserving exact boundaries/sign/capacity/sentinels/INT64_MIN.
- Exhaustive pair formula check 0 mismatches; new `number_format_oracle.nife` covers LCG/boundaries/powers-of-ten/min-max/offset/capacity/sentinels; Linux + Windows/Wine text/oracle passed.
- Benchmark `i64fmt` 8.921 -> 6.540 ms (-26.7%), stdout identical, binary +336 B.
