# Collision nonfinite inputs

## Scope

Branch `feat/collision-nonfinite`, base `development` `61013db`. Bounded
stdlib fix for `Collision` predicates accepting `NaN` and infinities; no
compiler, codegen, layout, ABI, or runtime changes, and no widening to `f64`
or finite-input overflow handling.

## Root cause

- `lib/Collision.nife` `Clamp` compares with `<` and `>`, so `NaN` fails both
  comparisons and returns the input fallback; `CircleBox(0, 0, 1, 0, 0, NaN, 10)`
  reaches `Circles` with finite arguments and returns `true`.
- `Slab` computes `near`/`far` using `delta > 0.0`; for `NaN` deltas both
  comparisons are false, `first`/`last` become `NaN`, the `enter`/`leave`
  updates are skipped, and `enter <= leave` remains true. `RayBox` therefore
  returns `true` with `time = 0` for a `NaN` direction or component.
- `SweepBox` delegates to `RayBox`; `NaN` velocity components likewise return
  `true` at time `0`.
- `lib/README.md` documents only negative sizes/radii and zero-length rays.

## Plan and changes

1. In `lib/Collision.nife`, add one private `Finite(f32)` helper using the
   exponent-bit test `(F32.Bits(x) & 0x7f800000) != 0x7f800000`, matching
   `lib/Quaternion.nife`. Guard every scalar parameter of `Circles`, `Boxes`,
   `CircleBox`, `RayBox`, and `SweepBox` before arithmetic or `time` writes so
   any nonfinite input returns `false` with `ref time` untouched. Existing
   finite behavior and the negative-size/zero-length-ray checks stay unchanged;
   `Clamp` and `Slab` need no separate changes because all callers guard first.
2. Extend `tests/libraries/geometry.nife` with return codes 62-66 covering
   `NaN`, `+Inf`, and `-Inf` in every scalar argument position of all five
   predicates, including `CircleBox` width, `RayBox` direction, and `SweepBox`
   velocity, and sentinel checks that `RayBox`/`SweepBox` leave `time`
   unchanged on failure. Existing finite tests remain.
3. Update `lib/README.md` Collision contract, `tests/README.md` coverage and
   verification notes, `CHANGELOG.md` Unreleased Fixed, `plans/README.md`, and
   this plan. Inventory remains 184 positive cases and 986 compile-fail
   fixtures.

## Assumptions

- `NaN`, `+Inf`, and `-Inf` are the nonfinite `f32` classes to reject; finite
  inputs whose arithmetic overflows to infinity keep existing behavior and are
  out of scope.
- The existing `F32.Bits` exponent mask treats both quiet/signaling NaN and
  both infinities as nonfinite, consistent with `Quaternion`.
- No positive case or compile-fail fixture is added, so the inventory is
  unchanged.

## Verification

- `cmake -S . -B build -DCMAKE_BUILD_TYPE=Release && cmake --build build --parallel 8`
  succeeded.
- Direct Linux compile/run of `tests/libraries/geometry.nife` exited 0; direct
  `windows-x64` compile and Wine run also exited 0.
- `python3 tests/libraries.py --nifec build/nifec --require-windows` passed 48
  libraries, 10 groups, Str.ToBuffer, and examples on Linux and Windows/Wine.
- Inventory from disk: 184 positive cases and 986 compile-fail fixtures
  (unchanged).

## Limits

- Full `run_tests.py`, full default CTest, and native Windows execution remain
  for the conductor; Windows checks ran under Wine.
- No C++ unit test was added because the change is confined to Nife library
  code and its group test.
- Only nonfinite inputs are rejected; finite overflow, `f64` APIs, and other
  library modules are unchanged.
