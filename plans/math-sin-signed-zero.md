# Math Sin signed zero

## Scope

Branch `feat/math-sin-signed-zero`, base `development` `6dcd9ba`. Bounded
stdlib fix for `Math.Sin(-0.0)` returning `+0.0` instead of `-0.0`; no
compiler, codegen, layout, ABI, or runtime changes.

## Root cause

- `lib/Math.nife` `Sin` branched only on `radians < 0.0`. For `-0.0`,
  `-0.0 < 0.0` is false, so `Trig(-0.0, 0)` ran the odd-quadrant polynomial.
  Its initial `sum` is `-0.0`, but `term *= z / ...` adds positive terms and
  produces `+0.0`; the final result had bits `0x0000000000000000` instead of
  `0x8000000000000000`.
- `Math.Sqrt(-0.0)` already preserves `-0.0` via hardware square root and has
  bit coverage in `tests/libraries/math.nife`.
- `Vulkan.Sin` delegates to `Math.Sin` in `f64` and casts to `f32`, so it
  inherits the bug and fix.

## Plan and changes

1. In `lib/Math.nife` `Sin`, return `radians` unchanged when
   `radians == 0.0` before the sign branch. This preserves both `+0.0` and
   `-0.0`; `NaN` (comparison false), infinities, and all other inputs keep
   their existing paths, and normal sine results are unchanged.
2. Extend `tests/libraries/math.nife` with bit checks for
   `Math.Sin(0.0)` (`0x0000000000000000`) and `Math.Sin(-0.0)`
   (`0x8000000000000000`) while keeping existing trig/NaN/Inf/range checks.
3. Extend `tests/cases/vulkan_math.nife` with `F32.Bits` checks for
   `Vulkan.Sin(0.0)` (`0x00000000`) and `Vulkan.Sin(-0.0)`
   (`0x80000000`), relying on the `f32` parameter and cast preserving the
   sign bit; keep existing Vulkan math checks.
4. Update `lib/README.md` Math/Vulkan helper notes, `tests/README.md`
   coverage and verification notes, `CHANGELOG.md` Unreleased Fixed, and
   `plans/README.md`.

## Assumptions

- IEEE-754 comparison `-0.0 == 0.0` is true and the return does not
  canonicalize the sign bit.
- `f32` to `f64` and `f64` to `f32` casts preserve signed zero, matching the
  existing `F32.Bits(-0.0)` coverage in `math.nife`.
- Historical `tests/README.md` and `CHANGELOG.md` notes keep their original
  counts; current inventory remains 184 positive cases and 986 compile-fail
  fixtures because no case or fixture is added.

## Verification

- `cmake -S . -B build -DCMAKE_BUILD_TYPE=Release && cmake --build build --parallel 8`
  succeeded.
- `python3 tests/libraries.py --nifec build/nifec --require-windows` passed
  48 libraries and 10 groups on Linux and Windows/Wine.
- `python3 tests/run_tests.py --nifec build/nifec --filter vulkan_math --require-windows`
  passed 25/0 with `windows_runtime=yes`.
- `python3 tests/run_tests.py --nifec build/nifec --filter math --require-windows`
  passed 27/0 with `windows_runtime=yes`.

## Limits

- Full `run_tests.py`, full default CTest, and live Vulkan runtime checks were
  left to the conductor.
- Native Windows execution remains unverified beyond Wine; only Linux and
  Wine execution were checked.
- No C++ unit test was added because the fix is confined to Nife library
  source and positive test coverage.
