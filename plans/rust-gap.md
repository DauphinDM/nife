# Closing the Rust runtime gap (loop/codegen/vectorization plan)

## Baseline gaps (rustc 1.99.1 -O vs Nife p66+67)

| Fixture | Nife ms | Rust ms | Main cause |
| --- | ---: | ---: | --- |
| loop | 15.36 | 3.33 | scalar loop, spill/reload accumulator, no SSE2 vector/unroll |
| cond | 11.47 | 2.02 | scalar branch/mask, no vectorization/implied-mask simplification |
| divpow | 25.39 | 5.01 | separate `/8` and `%8` magic sequences, spills; no vectorization |
| buffer | 8.25 | 2.20 | per-iteration bounds checks/spills; variable `Buffer.New(size)` no length proof |
| bytescopy | 4.37 | 1.72 | single-XMM copy/move loop vs glibc memcpy/memmove |
| fib | 14.56 | 8.28 | parameter/result stack traffic, no loopification |
| magicdiv64 | 22.16 | 7.72 | duplicate magic division for `/` and `%`; magic constants reloaded |
| strlen | 10.46 | 6.62 | folded 72 not treated as immediate compound update -> spill/reload |
| sort | 9.73 | 7.80 | near parity (radix) |
| stats | 20.89 | 20.19 | near parity (native SSE2) |
| add/base64/hex | -- | -- | Nife already wins |

## Phase 1: low-risk proof/constant/peephole

1. **Exact constant + assignment-bound propagation** in `FlowState`/codegen (`codegen.cpp:230-289,736-789,933-1062,1578-1946,2000-2038`): fold pure integer/string-length expressions with exact wrapping; reseed `valueBounds_` after direct local assignment of nonnegative constant (e.g. `i = 0`). Fixes strlen compound immediate add and unlocks buffer/vector guards.
2. **`Buffer.New(var)` length alias** (`codegen.cpp:291-303,1304-1377,2000-2039`): when allocating from direct non-indirect local var, seed `lengthAliases_[argSlot] = bufferSlot`; existing invalidation handles mutation/drop. Enables buffer loop relative bounds proof.
3. **Direct register updates/spill peepholes** (`codegen.cpp:884-889,1304-1390,1709-1790,2042-2044`): expand `emitRegisterUpdate` for `x = x + imm`, folded immediate calls, pure RHS; avoid index spill in inline buffer writes when pure/direct; direct pure expression temp placement to avoid left-result spills. Targets strlen/loop/cond/buffer.
4. **Bitmask comparison peephole** (`x64 testImm` + `emitIntComparison`/condition): recognize `(reg & mask) == 0`/`!= 0` and safe implied-mask conjuncts in pure `&&`; preserve short-circuit side effects.
5. **Div/mod pair fusion + quotient reuse** (`codegen.cpp:1143-1302,1685-1802,1948-2211`): fuse same-operand `X/C`+`X%C` pairs; conservative last-quotient cache keyed by slot/divisor/type, remainder `x - q*C` (shift for pow2); hoist magic constants; preserve signed truncation/INT_MIN/U64 semantics. Targets divpow/magicdiv64.
6. **Runtime copy/move/zero unroll** (`runtime_memory.cpp:134-145,1425-1601`): 4x16-byte XMM unroll with 8B/1B tails and overlap directions; test/opt rep movsb only if measured better. Targets bytescopy.

## Phase 2: SSE2 loop/buffer vectorization (complete, pass 71)

1. **Canonical i32 SSE2 loop vectorizer** (landed `89191e1`): recognizes a strict whitelist canonical pure i32 `while` (single i32 induction + tail increment, one accumulator, supported `+ - & | ^ << >> const`, power-of-two signed div/mod, fused `(i/C)+(i%C)`, constant multiply shift/add decomposition without `pmulld`, conditional updates with implied-conjunct handling; no calls/break/return/bounds effects). Emits 8 lanes (2 XMM) + horizontal reduce + scalar tail with strict `<` and guarded `<=`, negative starts, `INT_MIN`/`INT_MAX` edges, signed shifts, exact i32 wrapping, and uses XMM0–5 plus volatile GPRs (no RDI/RSI). Packed SSE2 encoders `psubd`/`pcmpeqd`/`pandn`/immediate `pslld`/`psrld`/`psrad` added with byte unit tests. Targets met: `loop` 3.441 ms (<=4), `cond` 2.526 ms (<=2.8), `divpow` 5.326 ms (<=6.5); M2a-baseline paired deltas -66.5%, -75.7%, -66.7%.
2. **Specialized Buffer byte-fill/sum vectorization** (landed `89191e1`, tests `9370f36`): fill `(i*A+B)&255` via 32-byte `paddb` stores; byte-sum via 2x-unrolled `psadbw`/`paddq`; 64-bit signed runtime guards require `i >= 0`, nonnegative header length, and `min(limit, Buffer.Length(b)) - i >= 32`, with scalar tails preserving failure order, status `101`, and exact stderr. Optional `pandn` encoder remains unused; strict `<` only for buffer vectorization; condition trees above 3 XMM temps fall back scalar. Target met: `buffer` 6.453 -> 1.425 ms (-77.9%, <=2.8).

Pass 71 outcomes: full 55-fixture runtime sum 438.006 -> 399.451 ms (-8.8%), compile median 80.492 -> 79.936 ms (-0.7%), binaries 211,040 -> 213,904 B (+1.36%), all outputs/artifact hashes matched, max non-target regression +3.5%. Rust parity 7-run rerun: Nife wins 6, Rust 7, tie 2; `buffer` now Nife 1.385 vs 2.131 ms, `loop` 3.377 vs 3.267 ms, `cond` 2.547 vs 2.038 ms, `divpow` 5.243 vs 4.918 ms; geomean Rust/Nife compile 73.48x, run 0.93x, binary 202.17x, stripped 153.59x. Review found no findings; disassembly confirmed packed SSE2 without scalar fallbacks. Next: phase 3.

## Phase 3: structural (next)

1. **Non-loop register placement + callee-saved temp spill**: score parameters/non-loop locals for RBX/R12-R15; callee-saved temp for spill live across calls; targets fib <=10ms with Windows/ABI tests.
2. **Optional closed-form loop reduction** for pure invariant accumulators with exact wrap and no side effects/memory/calls; strict whitelist and oracles (fairness note).
3. Sort/stats regression guards only (near parity).

## Gates

- Full CTest (currently 14 targets), Linux+Windows/Wine focused tests, exact stdout/artifact parity.
- No non-target regression >5%; compile median overhead <10%; bounded binary growth; disassembly confirms intended loops/no spills.
- Track against `tests/rust_parity.py` after each phase.
