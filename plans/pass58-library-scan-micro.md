# Pass 58: pure-library scan and exact-reciprocal micro wins

## Goal

Remove the remaining scalar string rescan in `Path.ExtensionStart` and replace exact power-of-two `f64` divisions in `Noise.Value2D`/`Random.Unit` with exact `2^-53` multiplication, preserving exact outputs and public APIs with no runtime/compiler changes.

## Scope and file ownership

One implementer owns:

- `lib/Path.nife`
- `lib/Noise.nife`
- `lib/Random.nife`
- `tests/libraries/text.nife`
- `tests/libraries/math.nife`

## Changes

1. `lib/Path.nife` `ExtensionStart`: replace `path[length - 1] == 46` scalar `Str.ByteAt` rescan (O(index) byte walk) with the existing validated bounded reverse helper `Str.LastByte(path, length - 1, length, 46, 46) >= 0`, keeping the `length == start ||` short-circuit so empty/start==length never calls with invalid range. Preserve exact rejection/offsets for `"."`, `".."`, `"a."`, `".env"`, `"a.b/.env"`, drive/trailing slash and long paths.
2. `lib/Noise.nife`: replace all four `/ 9007199254740992.0` in `Value2D` with `* 1.1102230246251565e-16` (exact `2^-53`); keep all other decimal divisions/literals unchanged. `lib/Random.nife` `Unit`: same exact reciprocal replacement. Add a brief count/check (no source comments) and verify `from_chars` parses the literal to exact `0x3CA0000000000000` (bit-exact; multiplication/division by exact power of two on the integer-derived range gives identical `f64` including signed zero).

## Tests

- Extend `tests/libraries/text.nife` Path cases with `"."`, `".."`, `"a.b."`, `"C:/"`, long path ending `.`/`.bin`, mixed separators; keep expected values exact.
- Extend `tests/libraries/math.nife` with bit-exact `F64.Bits` expectations for `Noise.Value2D` at several seeds/corners and `Random.Unit` fixed states/large state values; verify exact unchanged bits after reciprocal replacement. Do not loosen to tolerance checks. Also verify `Noise.Fbm2D`/terrain behavior through existing tests.

## Verification

- Use isolated baseline compiler `/tmp/opencode/nife-loop-p56-base/nifec` plus its staged share for compiling focused tests/bench while pass 56 owns repo build/runtime files; do not edit other files or run repo CMake/packaging.
- Run `tests/libraries/text.nife`, `tests/libraries/math.nife` on Linux and Windows/Wine if practical, focused path/terrain/random behavior; report deltas vs old logic using a small temporary timing harness if helpful.
- Conductor will integrate, full-test, benchmark and publish.

## Results

- `Path.ExtensionStart` now uses bounded reverse `Str.LastByte`; `Noise.Value2D`/`Random.Unit` use exact `2^-53` multiplication literal.
- Added exact Path edge tests in `text.nife` and F64.Bits exact reciprocal/Noise/Random tests in `math.nife`; Linux + Windows/Wine tests passed and Noise/Random bits matched pre-change probes.
- Benchmarks: `path` 18.102 -> 10.506 ms (-42.0%) focused / 18.149 -> 10.730 ms (-40.9%) combined, binary +32 B; terrain -2.9%, artifact hash exact.
