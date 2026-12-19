# Pass 66: hardware Math and float codegen

## Goal

Replace slow software `Math.Sqrt`/`Math.Abs` and clean float literal/division codegen with exact IEEE behavior, adding benchmark fixtures because current suite does not measure Math.

## Work packages

1. Fixtures + oracle tests first: add `tests/bench/floatmath.nife`, optional `trig.nife`/`floatops.nife` (~5-20 ms), register in `tests/bench.py`; add bit-exact Sqrt/Abs edge tests (`+0/-0`, subnormal min/max, normal, Inf, negative, qNaN payload, sNaN contract) and float literal/division edge tests.
2. Negative FloatLit folding + bit toggle/clear encoders (`BTC`/`BTR` with byte unit tests), preserving `-0.0` and NaN sign.
3. Hardware `F64.Sqrt` (`sqrtsd`) and `F64.Abs` (clear bit 63) builtins in `builtins.h`/`runtime_math.cpp`; delegate `lib/Math.nife`; optionally inline builtins and make `Math.*` wrappers pure-inlinable. Decide/document sNaN quieting vs old return semantics in exact tests.
4. Power-of-two float division lowering to exact reciprocal multiply only when divisor and reciprocal are normal (F64 exp 1..2045, F32 1..253); preserve signed zero, Inf, NaN, subnormal rounding; test edges.
5. Constant float folding for finite literal trees + canonical x86 0/0 NaN / nonzero÷0 Inf; skip nonfinite operand folding; bit tests.
6. Defer GPR↔XMM round-trip reduction until fixtures quantify and pure-subtree evaluator can be isolated safely.

## Assumptions

- x86-64 SSE2 default MXCSR matches existing runtime assumptions.
- Both Linux SysV and Windows x64 pass f64 args/results in XMM0.
- Record all rejected/prototype results in plans/performance.md; publish after full CTest and benchmark.

## Results

- Added floatmath/floatops fixtures and exact float edge tests; implemented negative FloatLit sign-XOR folding, BTC/BTR sign-bit encoders with byte tests, `F64.Sqrt`/`F64.Abs` hardware builtins with inline fast paths and Math delegation (preserving legacy Math.Sqrt nonfinite/sNaN behavior), and normal power-of-two float division reciprocal multiplication for `/` and `/=`; deferred constant float folding and GPR<->XMM round-trip reduction.
- Paired 11-run results: `floatmath` 47.287 -> 7.470 ms (-84.2%, -368 B), `floatops` 12.767 -> 9.469 (-25.8%, -96 B), `example-terrain` 16.936 -> 16.633 (-1.8%, -48 B); all outputs/artifact hashes matched; full run_tests 158 passed Windows/Wine, libraries 42 modules both targets.
