# Pass 55: native SSE2 whitespace trim scans for Text.Trim

## Goal

Replace `Text.Trim`'s Nife-level 4-byte SWAR loops and per-byte scalar tails with native bounded SSE2 forward/backward whitespace scans while preserving the exact Nife whitespace set, empty/all-whitespace results, output copy, and failure-free public behavior.

## Findings

- `tests/bench/trim.nife` runs 48 `Text.Trim` calls on 1 MiB buffers (16x three whitespace patterns); pass 51 median ~28.9 ms, one of the largest remaining fixtures.
- `lib/Text.nife:11-45`: `Trim` scans leading/trailing whitespace using private `Space(c)` (`c == 32 || 9 <= c <= 13`) and `SpaceWord` SWAR over `Buffer.Read32` per 4 bytes, then scalar byte tails with inline bounds checks, then `Buffer.New`/`Buffer.Copy` of the middle range.
- Existing native helpers `Buffer.SkipJsonSpace`, `Buffer.AsciiEnd`, `Str.LastByte` show safe bounded SSE2 scan/frame/ABI patterns; `Buffer.SkipJsonSpace` excludes VT/FF, so Text.Trim needs its own whitespace predicate.

## Scope and file ownership

One implementer owns:

- `src/frontend/builtins.h`
- `src/codegen/runtime_memory.cpp`
- `lib/Text.nife`
- `tests/libraries/text.nife`
- `tests/cases/trim_space.nife` (new, auto-discovered, `// expect-exit: 0`)
- `tests/run_tests.py`

No x64 assembler changes should be needed (existing SSE2 encoders suffice: `pcmpeqb`, `pcmpgtb`, `pand`, `por`, `pmovmskb`, `bsf`; add `bsrRr` already exists).

### Builtins

- `Buffer.SkipSpace(in buffer text, i32 start, i32 end) -> i32`: validate `0 <= start <= end <= Buffer.Length(text)` (signed), return `-1` on invalid bounds without reading; return first index in `[start,end)` whose byte is NOT Nife whitespace (`0x20`, `0x09`..`0x0D` inclusive), else `end`. Scan forward 16-byte blocks while `end - i >= 16`, scalar fast path/tail otherwise.
- `Buffer.TrimEndSpace(in buffer text, i32 start, i32 end) -> i32`: same validation; return one-past the largest index in `[start,end)` whose byte is not Nife whitespace, or `start` if all bytes in range are whitespace. Scan backward 16-byte blocks while `end - start >= 16`, scalar tail otherwise.
- SSE2 classification for 16 bytes: byte is whitespace iff `(signed byte > 8) && (signed 14 > byte)` OR byte == 0x20. This two-compare range excludes bytes >=128 (signed negative fails `>8`) and correctly includes 9..13 and 32 only. Use broadcast constants (0x08/0x0E or `pcmpgtb` against splatted 8 and 14, `pcmpeqb` against 0x20), combine masks with `pand`/`por`; `pmovmskb` low 16 bits identifies each byte's whitespace predicate (0xFF/0x00 lanes). Forward block: if all 16 whitespace advance, else `xor 0xFFFF` and `bsf` first non-whitespace. Backward block: if all whitespace shrink end, else `bsr` highest non-whitespace index and return blockStart + bit + 1. Scalar tails use `byte == 0x20 || (byte >= 9 && byte <= 13)` unsigned.
- Both helpers: only volatile GPRs + XMM0-3, no calls/frame required, preserve Linux SysV and Windows x64 args/ABI, never read before index 0 or past `end`/buffer length. XMM dispatch in `emitMemory`.
- `builtins.h` signatures with `{Buffer, In}`, `{I32}`, `{I32}` returning `I32`.

### Library rewrite

- `Text.Trim(in buffer text)`:
  - `length = Buffer.Length(in text)`.
  - `start = Buffer.SkipSpace(in text, 0, length)`; if negative fall back safely (should be impossible; e.g., return `Buffer.New(0)` or keep 0—choose conservative behavior preserving no-errors for valid buffers).
  - `end = Buffer.TrimEndSpace(in text, start, length)`; handle negative defensively.
  - Allocate `Buffer.New(end - start)`, copy middle with `Buffer.Copy` when nonempty, return result.
  - Remove now-unused private `Space`/`SpaceWord`; public API unchanged.
- Preserve exact whitespace set: tab/LF/VT/FF/CR/space (9..13,32) trim; NUL and >=128 do not trim; embedded NUL/high bytes remain part of core span.

### Tests

- Extend `tests/libraries/text.nife`: direct helper range/oracle checks: empty buffers, start==end, all-whitespace, leading/trailing only, mixed whitespace, VT/FF included, NUL/control/high bytes stop trimming, invalid/negative/reversed/oversized bounds returning `-1`; compare `Text.Trim` outputs against a naive reference for lengths around 0..40 and 63..66/16-byte block boundaries and long mixed runs.
- Add `tests/cases/trim_space.nife` (`// expect-exit: 0`): deterministic LCG random byte buffers with whitespace-heavy and extreme alphabets, compare both builtins against naive reference for all valid ranges plus invalid bounds, and verify trimmed buffer bytes.
- Add Linux PROT_NONE guard-page probe in `tests/run_tests.py`: buffers ending exactly at page end for lengths crossing 16-byte boundaries with leading/trailing whitespace runs, verifying both builtins and Text.Trim; add to guard list.
- Keep `tests/bench/trim.nife` output `true` unchanged.

## Verification

- Build Release, focused run_tests and library tests on Linux + Windows/Wine, then full non-GPU CTest 10/10.
- Controlled 53-fixture benchmark vs `/tmp/opencode/nife-loop-p55-base/nifec` with staged libraries, forward and reverse, deterministic outputs, executable bytes; expect large `trim` gain and aggregate improvement.
- Docs/plans updates, integrated review, packaging rebuild + refreshed AUR checksum + smoke tests, commit/push both branches; no new release tag unless batch is substantial enough later.

## Assumptions

- Nife whitespace for Text.Trim is exactly bytes 9,10,11,12,13,32.
- Buffer lengths are nonnegative signed i32; range validation failure returns `-1` without reading or writing.

## Results

- Implemented and verified `Buffer.SkipSpace`/`Buffer.TrimEndSpace` bounded SSE2 forward/backward scans (exact 9..13/32 classification, invalid-bounds `-1`, volatile registers/XMM0-3 only) and `Text.Trim` delegation with dead helpers removed.
- Tests: direct helper/oracle/edge checks in `text.nife`, exhaustive LCG `trim_space.nife`, Linux PROT_NONE page-guard probes; full non-GPU CTest 10/10.
- Benchmarks: `trim` 28.676 -> 4.435 ms (-84.5%), aggregate 618.492 -> 589.168 ms (-4.7%), executable bytes 219,384 -> 219,368 B, all outputs matched.
