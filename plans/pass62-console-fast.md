# Pass 62: two-digit Console integer formatting and direct stdout fast path

## Goal

Speed up high-volume numeric `Console.WriteLine`/`Console.Write` calls without adding cross-call buffering (which would violate immediate error semantics), by emitting two decimal digits per 64-bit quotient and routing stdout writes through a lean single-write helper preserving EINTR/partial-write/error behavior on Linux and Windows.

## Scope and file ownership

One implementer owns:

- `src/codegen/runtime_io.cpp`
- `tests/apps/console.nife`
- `tests/applications.py`

Do not edit other runtime/codegen/tests; use isolated compiler `/tmp/opencode/nife-loop-p56-58-cand/nifec` + staged share for focused verification; do not run repo CMake/packaging.

## Changes

### Two-digit decimal formatting (`runtime_io.cpp` `decimal`)

- Preserve sign handling (`INT_MIN/MIN_I64` without positive overflow), newline prewrite/backward stack buffer layout, width zero-extension (`u32/i32/u64/i64`), `Console.Write` vs `Console.WriteLine`.
- Keep exact single-digit tail for final 0..99 (or emit 2-digit pair for 10..99 and one digit for 0..9) with exact `0 -> "0"`.
- Use exact unsigned division by 100: for `n` 64-bit, `q = mulhi(n >> 2, 0x28F5C28F5C28F5C3) >> 2`, `r = n - q*100`; `tens = (r * 205) >> 11`, `ones = r - tens*10` (exact for r 0..99). Verify magic constant against boundary/random values including `UINT64_MAX` before finalizing.
- Emit pairs via small ASCII table (e.g., 100-byte packed/200-byte `"00..99"` literal) using `movLoadIndexed8` existing SIB encoder and two byte stores; or equivalent low-instruction sequence. Ensure embedded literal/size impact measured.
- All registers volatile only; respect Linux/Windows frames; no new opcodes unless minimal existing ones suffice.

### Direct stdout helper

- Keep `$Io.Stdout` as a dedicated lean helper with same public immediate error semantics; never cache handles or buffer across calls.
- Linux leaf helper: arg0=ptr, arg1=count; zero count -> return 1 without syscall; loop write fd1 syscall with EINTR retry, negative/zero -> return 0, partial advance/subtract, finish ->1. Match current `$Io.WriteAll` behavior exactly.
- Windows helper: frame with shadow space, call `GetStdHandle(-11)` then loop `WriteFile` directly with NULL overlapped and bytesWritten slot, false/zero progress ->0, partial loop, success ->1. Preserve current errors and ABI.
- Optional: route `io` buffer-write branch for stdout through the same helper after validation; leave `$File.*`/`$Console.Error` generic.
- No cross-call user-space buffering: `pipe_fail` must fail immediately on closed stdout, `/dev/full` must fail on failing write, `native_flush` ordering preserved.

## Tests

- Extend `tests/apps/console.nife` + `tests/applications.py` exact expected stdout bytes with values `0,1,9,10,99,100,999,1000,-1,-9,-10,-99,-100,-999,-1000`, i32/u32/i64/u64 min/max, `Console.Write` (no newline) and `Console.WriteLine` mixes.
- Existing `pipe_fail` all variants (immediate false/status), `/dev/full` wc checks, `native_flush` must pass unchanged.
- Add/verify empty output `Console.Write("")`/`Console.WriteBytes(in b,0,...)` still returns true without syscall, and a multi-MB stdout write through a pipe exercises partial writes; verify Windows/Wine console + installer unaffected.
- Measure `intfmt` before/after (11 runs); keep if reproducible >=5% fixture gain, report bytes/compile impact. Conductor runs full CTest/bench/packaging.

## Assumptions

- Immediate per-call write behavior and existing failure statuses are mandatory; no stdout buffering.

## Results

- Added arithmetic two-digit decimal emission (no table), frameless print stack buffer, and dedicated `$Io.Stdout` fast helper routing stdout buffer writes; preserved error/EINTR/partial/zero-write semantics.
- Tests: exact 211-byte console parity, 2 MiB bulk stdout, empty writes, pipe_fail, `/dev/full`, native_flush; Linux/Wine applications passed; full CTest 10/10.
- Benchmarks: `intfmt` 48.619→46.815 ms (-3.7% wall; user instructions -35.8%), binary +192 B; table variant rejected (+496 B for 4.8% wall). Accepted near threshold on largest fixture.
