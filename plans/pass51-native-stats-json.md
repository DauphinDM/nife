# Pass 51: native Statistics, JSON space scan, and register updates

## Goal

Reduce the two largest remaining scalar runtime paths in the library benchmarks and trim redundant register-resident local moves in codegen without changing public behavior, output values, bounds failures, or ABI.

## Current findings

- `stats` remains 27.0 ms after pass 50 because `Statistics.MinMax` and `Statistics.Mean` are still scalar 4-value loops, while `Variance` already delegates to native `Buffer.Variance32` (`lib/Statistics.nife:4-54`, `src/codegen/runtime_memory.cpp:480-542`). The `stats` fixture is 10x MinMax+Mean+Variance over 500k signed `i32`s.
- JSON `Space` is called millions of times from `Value`, `IsValidBytes`, and `FindKey` (`lib/Json.nife:5-29`, `lib/Json.nife:158-229`, `lib/Json.nife:285-307`). It is a normal Nife function doing per-call prologue/parameter handling and stack-slot traffic. `IsValidBytes` also duplicates a trailing 16-byte space loop.
- `emitRegisterUpdate` only lowers `+=`/`-=` with an immediate RHS (`src/codegen/codegen.cpp:566-576`); register-resident locals still load/store through `RAX` for `x += expr`, `x = x op expr`, and other compound integer ops (`src/codegen/codegen.cpp:870-930`).
- Pass 49/50 codegen and runtime helper patterns are the implementation references: bounded SSE2 buffers, volatile-only register use, shared bounds semantics, and published guard-page tests.

## Scope

### Package A: native Statistics and JSON whitespace helpers

Owner: one `orchestra-implementer`. Owned files:

- `src/frontend/builtins.h`
- `src/codegen/x64.h`
- `src/codegen/x64.cpp`
- `src/codegen/runtime_memory.cpp`
- `lib/Statistics.nife`
- `lib/Json.nife`
- `tests/libraries/math.nife`
- `tests/libraries/formats.nife`
- `tests/run_tests.py`
- `tests/cases/skip_space.nife` (new)

Contracts:

- `Buffer.MinMax32(in buffer data, ref i32 minimum, ref i32 maximum) -> bool`: reject `bytes <= 0` or `(bytes & 3) != 0` with `false` and unchanged outputs; otherwise write signed minimum/maximum and return `true`. Four signed `i32` lanes per SSE2 block (`pcmpgtd` plus SSE2 select/blend), scalar 4-byte tail. Bounds: only read 16 bytes while `bytes - pos >= 16`.
- `Buffer.Mean32(in buffer data, ref f64 result) -> bool`: same validation; accumulate exact signed `i32` sum in 64-bit SSE2 lanes (sign extend with `pcmpgtd` against zero plus `punpckldq`/`punpckhdq`/`paddq`), scalar tail, convert the exact `i64` sum once to `f64`, divide by `(bytes >> 2) as f64`, store result only on success. Count <= 536,870,911 so max magnitude sum fits `i64`.
- `Buffer.SkipJsonSpace(in buffer text, i32 start, i32 end) -> i32`: validate `0 <= start <= end <= Buffer.Length(in text)`; return `-1` on invalid bounds without reading. Return first index in `[start, end)` whose byte is not `0x20`, `0x09`, `0x0A`, or `0x0D`, else `end`. Fast scalar return on non-space; skip 16-byte all-space blocks safely only when `end - i >= 16`.
- `Statistics.MinMax` and `Statistics.Mean` delegate directly to the new builtins, preserving public signatures/return behavior. Remove now-dead private loops only.
- Replace all `Json.Space` calls with `Buffer.SkipJsonSpace`, remove private `Space`, and replace the trailing 16-space loop in `IsValidBytes` with `Buffer.SkipJsonSpace(in text, end, n) == n`. Preserve the exact JSON whitespace set and all `Value`/`FindKey` return conventions.
- Runtime helpers use only volatile registers/XMM0-5, preserve fresh stack alignment with `enterFrame`/`leaveFrame` when spills are needed, respect Linux SysV and Windows x64 argument registers, and never read before index 0 or past the buffer/end.
- Add SSE2 encoders only as needed to `x64.h`/`x64.cpp` following existing `packedReg`/REX conventions; keep bytes deterministic and encodings exact.

Focused tests:

- Extend `tests/libraries/math.nife` with reference MinMax/Mean comparisons for counts `1..33` (all tail remainders), `INT_MIN`/`INT_MAX`, all-equal, negative-only, alternating extremes, zero/misaligned buffers leaving outputs unchanged, and both functions after `Variance` coverage.
- Extend `tests/libraries/formats.nife` with direct `Buffer.SkipJsonSpace` cases: 0/1/15/16/17/31/32/33 spaces, mixed tabs/CR/LF, vertical tab/form feed stops, truncated `end`, `start == end`, all-whitespace, invalid bounds returning `-1`.
- Add `tests/cases/skip_space.nife` (auto-discovered, `// expect-exit: 0`) with a reference oracle over mixed whitespace and every valid/invalid range on several buffers.
- Extend the Linux guard-page probe in `tests/run_tests.py` to cover all three builtins at exact page end.

### Package B: register-resident read-modify-write lowering

Owner: one `orchestra-implementer`. Owned files:

- `src/codegen/codegen.cpp`
- `tests/cases/register_updates.nife` (new, auto-discovered)

Contract:

- Extend `emitRegisterUpdate` for expression statements only, when the LHS is a non-indirect/non-taken integer local in a placed register (`integerRegister`) and the RHS is pure (`isPure`) and does not use division/modulo:
  - Support `x op= pure_rhs` for `+ - * & | ^ << >>` (plus existing immediate `+`/`-`).
  - Support `x = x op pure_rhs` when both operands are the same placed, non-indirect integer local and types match.
- Evaluate the RHS first into `RAX`/`RCX` as needed, then apply the operation directly to the placed register, preserving exact 32-bit zero-extension and 64-bit wraparound behavior and left-to-right evaluation order.
- Skip when `inlineCall_` is active, RHS is impure or has calls/assignments/take/buffers, LHS/RHS are indirect/ref-mode/taken, operand widths differ, or the expression is not a statement (result is needed in `RAX`).
- Preserve all existing register placement exclusions and ABI/frame behavior.
- Add `tests/cases/register_updates.nife` with `// expect-exit: 0` covering i32/i64/u32/u64, all supported compound ops, shifts including shift-by-variable in `CL`, `x = x + y`/self ops, early returns, nested loops, ref-argument variables remaining stack-resident, and result-not-used statement form.

## Dependencies and integration

- Package A and Package B own disjoint files and may run in parallel. Neither owner runs repo-wide builds/tests in the shared checkout; both make careful local syntax checks only.
- Conductor builds Release after both return, fixes integration failures with the owning specialist or directly when minimal, and adds missing docs.
- Benchmark candidate vs `/tmp/opencode/nife-loop-p51-base/nifec` using `/tmp/opencode/nife-loop-bench.py` (same staged libraries per compiler), verifying deterministic outputs and executable sizes, then run the full non-GPU CTest suite.
- Update `README.md`, `lib/README.md`, `src/README.md`, `tests/README.md`, `plans/performance.md`, and `plans/massive-improvements.md` after verified results.
- Review the integrated diff once, rebuild Linux/Nix/Windows packages with refreshed AUR checksum, run smoke tests, commit and push both branches preserving `v0.5.0` tag/assets and README logos.

## Assumptions

- Existing public `Buffer.New` zero-fill behavior, buffer ownership, JSON whitespace rules, Statistics exact numeric results, and all diagnostics remain unchanged.
- New builtins are public compiler builtins following the existing `Buffer.*` table; no new Nife syntax or runtime dependencies.
- Only wins that do not regress other fixtures beyond noise are kept; rejected prototypes are recorded in `plans/performance.md`.

## Results

- Package A integrated and accepted: `Buffer.MinMax32`, `Buffer.Mean32`, and `Buffer.SkipJsonSpace` use bounded SSE2 with volatile registers only; `Statistics.MinMax`/`Mean` and all `Json.Space` sites delegate to them; focused library, oracle, and page-guard tests pass.
- Controlled 53-fixture comparisons (forward and reverse, 9 runs after 2 warmups, outputs matched): `stats` -24.6%, `json` -23.6%, `jsonlit` -26.7%, `jsonlookup` -9.4%, `jsonstr` -6.0%; aggregate median runtime -2.0% to -2.5%, executable bytes -0.9%.
- Package B (register-direct read-modify-write lowering) was implemented and tested but reverted: `loop`/`cond` changes stayed within +/-5% noise and gave no reliable size win, so the extra codegen special cases were rejected and recorded in `plans/performance.md`.
- Full non-GPU CTest passed 10/10 after integration and the integrated review found no issues. Linux/Nix/Windows packages and smoke tests cover both branches; the AUR checksum is refreshed from the rebuilt source tarball, preserving `v0.5.0` tag/assets and README lockups.
