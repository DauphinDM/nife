# Pass 56: native Base64/Hex large-path encode and decode kernels

## Goal

Move large Base64/Hex encode/decode loops into native bounded runtime helpers, removing per-byte inline buffer checks and Nife map accesses while preserving exact small paths, validation order, padding rules, capacities, output bytes, and failure/non-write contracts on both Linux and Windows.

## Findings

- Pass 55 medians: `base64` ~26.6-28.8 ms (3 MB encode + 3 decodes), `hex` ~19.2-20.7 ms (2 MB encode + 3 decodes); both remain among the largest fixtures.
- `lib/Base64.nife`: `Encode` builds a 64-byte map for >45 bytes and encodes two 3-byte groups per loop; `TryDecode` validates prefix via SSE2 `Buffer.IsBase64`, builds a 256-byte decode map for >64 chars, and decodes 4-char groups with overlapping 32-bit writes. Small paths `EncodeSmall`/`DecodeSmall` are benchmarked by `smallencode`/`smalldecode`.
- `lib/Hex.nife`: `Encode` builds a 16-entry map for >=32 bytes and encodes 4->8; `TryDecode` validates with SSE2 `Buffer.IsHex`, builds 256-byte map for >64 chars, decodes 8->4. Small Hex paths are benchmarked.
- Runtime helper dispatch collects transitive `a.calls` targets, so new helpers may call existing `$Buffer.IsBase64`/`$Buffer.IsHex` validation helpers.
- No SIB indexed addressing exists; map lookups in runtime assembly must compute address (`mov scratch,index; add scratch,mapBase; movLoad8`) or use a small helper/add encoder if clearly beneficial. Keep only volatile registers and map/locals on stack.

## Scope and file ownership

One implementer owns:

- `src/frontend/builtins.h`
- `src/codegen/x64.h` / `src/codegen/x64.cpp` (only if a minimal encoder is needed)
- `src/codegen/runtime_memory.cpp`
- `lib/Base64.nife`
- `lib/Hex.nife`
- `tests/libraries/binary.nife`
- `tests/cases/codec_oracle.nife` (new, auto-discovered, `// expect-exit: 0`)
- `tests/run_tests.py`

### Builtin contracts

- `Buffer.Base64Decode(in buffer text, ref buffer dest) -> i32`: exact full `Base64.TryDecode` contract for all lengths: length 0 -> 0; reject `length % 4 != 0`; compute trailing padding end (one or two `=`); reject `(length / 4) * 3 - padding > dest length`; validate non-padding chars with `Buffer.IsBase64(in text, end)` (`-1` on invalid); if padding > 0 reject bad padding bits `(last & ((1 << (2*padding)) - 1)) != 0`; decode bytes into dest, return bytes decoded. Validate completely before first destination write. Use a stack decode map for valid base64 alphabet; exact group/tail output must match existing `DecodeSmall`/large loops.
- `Buffer.HexDecode(in buffer text, ref buffer dest) -> i32`: exact `Hex.TryDecode` contract: odd length or `length/2 > dest length` -> -1; validate with `Buffer.IsHex(in text, length)`; decode upper/lower hex pairs to bytes and return bytes decoded (0 for empty); validate before writes; exact destination bounds.
- `Buffer.Base64Encode(in buffer data, ref buffer result) -> bool`: validate `result` capacity >= `((length+2)/3)*4` (using 64-bit safe calculation); return false and leave result unchanged if too short; otherwise write exact standard Base64 bytes with `=` padding for all lengths and return true. Library already allocates exact capacity/overflow guard.
- `Buffer.HexEncode(in buffer data, ref buffer result) -> bool`: validate `result` capacity >= `length*2` (overflow-safe; false unchanged if too short); write lowercase hex for all lengths and return true.

Helpers must use signed-extended buffer length headers (reject negative defensively), never read before data/after length, never write past declared capacity, preserve Windows x64 shadow space/alignment around `$Buffer.IsBase64`/`$Buffer.IsHex` calls, and use only volatile GPRs + XMM0-5 (save/restore any callee-saved if used). Keep map/locals on a properly aligned frame with Windows shadow space.

### Library rewrites

- `Base64.Encode`: keep overflow guard and exact allocation; keep `EncodeSmall` path for `length <= 45`; for larger lengths call `Buffer.Base64Encode(in data, ref result)` and return result (on false return empty/allocated as conservative; impossible with exact allocation).
- `Base64.TryDecode`: read `length`; if `length > 64` return `Buffer.Base64Decode(in text, ref dest)` immediately; otherwise retain the exact existing small-path validation/padding/`DecodeSmall` code (remove unreachable large map/decode tail). Preserve empty input returning 0.
- `Hex.Encode`: keep overflow guard/allocation and `<32` small path; for >=32 call `Buffer.HexEncode`.
- `Hex.TryDecode`: read `length`; if `length > 64` return `Buffer.HexDecode(in text, ref dest)`; otherwise retain exact existing small path (remove large map/decode tail).
- Remove dead large-only maps/code only where unreachable; keep private `EncodeSmall`/`DecodeSmall`.
- Preserve `smallencode`/`smalldecode` performance (no helper call/map build for small paths).

### Tests

- Extend `tests/libraries/binary.nife`: direct builtin checks and public roundtrips for large sizes around 65/66/80/128/129/130 and all padding residues, exact-capacity destinations, invalid char first/middle/last with sentinel destination unchanged, bad padding bits, too-short destination unchanged, Hex odd rejection/uppercase/lowercase, encode helper false on short result, and boundary/page sizes.
- Add `tests/cases/codec_oracle.nife` (`// expect-exit: 0`): deterministic LCG random bytes with NUL/high bytes; naive reference Base64/Hex encode/decode; compare public and direct builtin results/failures for lengths 0..160 and multiple padding/capacity cases; verify destination sentinels unchanged on failures.
- Add Linux PROT_NONE guard-page probe in `tests/run_tests.py` for encode/decode helpers: source/invalid text buffers ending at page edge across 16-byte validation boundaries, exact-capacity destination ending at page edge, and failure paths not overreading/overwriting; register in guard list.
- Keep bench outputs `base64` 0, `hex` 0, `smallencode`/`smalldecode` unchanged.

## Verification

- Build Release, focused codec/library tests Linux + Windows/Wine, full non-GPU CTest 10/10.
- Controlled 53-fixture benchmark vs `/tmp/opencode/nife-loop-p56-base/nifec` with staged libraries, forward and reverse, all outputs matched, executable bytes; expect large `base64`/`hex` gains, neutral small codec fixtures and aggregate improvement.
- Docs/plans updates, integrated review, packaging rebuild + refreshed AUR checksum + smoke tests, commit/push both branches.

## Assumptions

- Existing small-path code remains source of truth for lengths <=45 (Base64 encode), <=64 (both decodes); helper contracts cover all lengths for public safety and direct tests.
- Validation order and failure behavior exactly match existing library implementation; no writes on validation/capacity failures.

## Results

- Implemented and verified all four native helpers with stack maps, full validation/padding/capacity contracts, no writes on failure, volatile GPRs only and aligned frames; added minimal `movLoadIndexed8` SIB map-load encoder.
- Library large paths delegate; small paths preserved and neutral-to-faster.
- Tests: direct boundary/padding/sentinel tests in `binary.nife`, LCG `codec_oracle.nife`, Linux PROT_NONE codec guard; full CTest 10/10 and Linux/Windows/Wine library suites passed.
- Benchmarks: `base64` -46.4% (binary -1,952 B), `hex` -42.9% (binary -912 B); combined pass56-58 aggregate -4.8%, bytes -5,264 B; all outputs matched.
