# Vulkan scalar math helpers

## Scope

Branch `feat/vulkan-math-helpers`, base `development` `bffdd65`. Bounded
library fix for `Vulkan.Sqrt`, `Vulkan.Sin`, and `Vulkan.Cos`; no compiler,
codegen, layout, ABI, or graphics-path changes. No plan file existed on this
branch at work-package start, so this file records the plan and verification
retroactively.

## Root cause

- `lib/Vulkan.nife` `Sqrt` used Newton iteration with an initial guess of
  `1.0` for every value below `1.0` and only 16 iterations, leaving small
  inputs inaccurate (`1e-12` -> about `1.53e-05`, `1e-30` -> about
  `1.53e-05`). It returned `0.0` for negative inputs and divided infinity by
  infinity for `+Inf`.
- `lib/Vulkan.nife` `Sin` reduced angles with `while (x > pi) x -= twoPi`
  and its negative counterpart, which never terminated for +/-Inf and was
  very slow for large finite angles (`1e9` needed about 159M iterations).
  `Cos` forwarded to `Sin(angle + pi/2)`.
- `lib/Math.nife` already has tested robust `f64` implementations:
  `Sqrt` preserves NaNs and uses hardware square root with NaN for negative
  operands; `Sin`/`Cos` use quarter-turn reduction and return NaN for
  exponent-2047 inputs.

## Plan and changes

1. Add `using Math;` to `lib/Vulkan.nife` and add `["Math"]` to the `Vulkan`
   entry in `lib/catalog.json` so `using Vulkan;` loads `Math` transitively.
2. Delegate the three `f32` helpers to `Math` in `f64` and cast the result
   back to `f32`, matching the existing `Vector`/`Quaternion` convention:
   - `Sqrt(f32 value) => Math.Sqrt(value as f64) as f32`
   - `Sin(f32 angle) => Math.Sin(angle as f64) as f32`
   - `Cos(f32 angle) => Math.Cos(angle as f64) as f32`
   Public names and signatures stay unchanged. `Radians` is unchanged. No
   other Vulkan helpers use the broken loop/Newton pattern.
3. Add `tests/cases/vulkan_math.nife` (exit 42) importing only `std` and
   `Vulkan`, with no native Vulkan/SDL calls:
   - `Sqrt`: `1e-12` near `1e-6`, `1e-30` near `1e-15`, `+Inf` stays `+Inf`,
     negative input is NaN, `0` stays `0`, normal values, NaN input.
   - `Sin`/`Cos`: zero/small-angle known values, positive and negative `1e9`
     and max finite `f32` checked against known bits computed through `Math`,
     and +/-Inf/NaN inputs return NaN. `Radians(180)` sanity check.
4. Update `lib/README.md` dependency and helper semantics,
   `tests/README.md` positive inventory and coverage, `CHANGELOG.md`
   Unreleased Fixed, this plan, and `plans/README.md`.

## Assumptions

- Delegating through `f64` and casting to `f32` is the repository's accepted
  way to reuse `Math` for vector/quaternion `f32` callers.
- Relying on `using Vulkan;` alone in the new test verifies that the
  catalog/source dependency loads `Math` transitively.
- Historical `tests/README.md` and `CHANGELOG.md` notes keep their original
  inventory counts; current inventory statements are updated to 184 positive
  cases and 986 compile-fail fixtures.

## Verification

- `cmake -S . -B build -DCMAKE_BUILD_TYPE=Release && cmake --build build --parallel 8`
  succeeded.
- Direct `build/nifec` compile/run of `tests/cases/vulkan_math.nife` exited
  `42` on Linux and under Wine for `windows-x64`.
- `python3 tests/run_tests.py --nifec build/nifec --filter vulkan_math --require-windows`
  passed `25/0` with `windows_runtime=yes`.
- `python3 tests/libraries.py --nifec build/nifec --require-windows` passed
  48 libraries and 10 groups on both Linux and Windows/Wine, including the
  updated catalog dependency check.
- `python3 tests/vulkan.py --help` succeeded; `examples/vulkan_scene.nife`
  compiled for `linux-x64` and `windows-x64` both through automatic library
  loading and with the explicit source list used by `tests/vulkan.py`.

## Limits

- Full `run_tests.py`, full default CTest, and live Vulkan offscreen runtime
  checks were left to the conductor. Live Vulkan requires GPU/runtime support
  and was not exercised by this package.
- Native Windows execution remains unverified beyond Wine; only Linux and
  Wine execution were checked.
- No new C++ unit tests were added because the fix is confined to Nife
  library source and a positive integration case.
