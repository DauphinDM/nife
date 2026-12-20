# Pass 74: general codegen and runtime follow-ups after pass 73

## Goal

Continue improving Nife runtime performance, generated binary size, and compile time against Rust/C after pass 73 and the M3.3 payload-enum work, using only general compiler/runtime/library mechanisms and benchmark-backed acceptance. This pass stays out of `src/frontend/*` so it does not conflict with M3.3 frontend work or the memory-model Wave 1 frontend work; every candidate is implementable in `src/codegen/*`, runtime helpers, or isolated tests. Exact output, internal ABI, bounds-failure status `101` with exact stderr, and `Buffer.New` zero-fill semantics remain unchanged.

## Repository state and screening baseline

- Worktree: `/tmp/opencode/nife-research-p74`, branch `research-p74`, base commit `e0b0d2a` (`docs: record pass 73 benchmark and Rust parity results`).
- Screening compiler: `/home/snobbledev/src/nife/build/nifec` (release build; `/home/snobbledev/src/nife` is at the same `e0b0d2a` commit). Screening numbers below are short runs only and are not acceptance measurements.
- Full no-examples screening command:

  ```sh
  python3 tests/bench.py --nifec /home/snobbledev/src/nife/build/nifec \
    --runs 3 --warmup 1 --compile-runs 1 --no-examples \
    --json /tmp/opencode/p74-baseline.json
  ```

  Result: 54 fixtures, runtime sum 462.343 ms, compile sum 81.855 ms, generated binary sum 188,576 bytes.

- Targeted 11-run screening command:

  ```sh
  python3 tests/bench.py --nifec /home/snobbledev/src/nife/build/nifec \
    --runs 11 --warmup 2 --compile-runs 1 --no-examples \
    --filter add,strlen,magicdiv,magicdiv64,floatops,floatmath,strcompare,fib,stats,csv,text \
    --json /tmp/opencode/p74-targets.json
  ```

| Fixture | Median (ms) | Binary (bytes) | Relevant observation |
| --- | ---: | ---: | --- |
| `add` | 17.589 | 832 | Scalar 7-instruction loop even though `Add` is inlined at emission; vectorizer rejects the original AST call. |
| `strlen` | 5.432 | 920 | Scalar loop with `add r13d,0x48`; `Str.Length` folds at emission, after vectorizer analysis rejects the call. |
| `magicdiv` | 19.100 | 1024 | `x / 1000` is emitted twice in one expression; the second slash/mod pair is not fused. |
| `magicdiv64` | 8.383 | 1056 | Quotient cache works for named locals; remaining cost is scalar magic sequences and constant reloads. |
| `floatops` | 8.781 | 1744 | Every scalar float operation round-trips through GPR bits and frame temporaries. |
| `floatmath` | 4.219 | 1056 | Hardware sqrt is in place; surrounding GPR/XMM round-trips remain. |
| `strcompare` | 8.225 | 1424 | 16-byte compare falls back to a scalar byte loop on mismatch; 256-byte unequal strings mismatch in the last block. |
| `fib` | 11.094 | 864 | Pre-prologue fast return works, but the slow path re-evaluates the same base guard and leaf branch. |
| `stats` | 20.637 | 3216 | Native variance is exact-order scalar Welford; fill loop still has a dynamic bounds check for `Buffer.New(count * 4)`. |
| `csv` | 10.665 | 3400 | Native scanner has a 4-byte pair fast path and scalar unquoted/quoted loops. |
| `text` | 7.465 | 3552 | SSE2 prefix/compare paths already exist; repeated length scans remain in helpers. |

Pass 73 already landed vector-loop constant hoisting/countdown (`2acd73c`) and pre-prologue fast returns (`fca3fb8`), and the current tree contains the M3.3 payload-enum/binding/match lowering (`b1eb11a`, `ec49501`). The candidates below are the next general gaps that remain after those changes.

## Candidate ranking

| Rank | Candidate | Main targets | Expected payoff | Risk | Primary files |
| ---: | --- | --- | --- | --- | --- |
| 1 | Vectorizer pure-expression view: inline pure calls and fold constant `Str.Length`/`ByteAt` during vector analysis | `add`, `strlen` | Very high: expected >50% on both targets | Medium | `src/codegen/codegen.cpp`, vector test cases |
| 2 | XMM-register lowering for pure float expressions | `floatops`, `floatmath`, float-heavy apps | High: expected 20-40% on `floatops` | Medium-high | `src/codegen/float.{h,cpp}`, `src/codegen/codegen.cpp`, float test case |
| 3 | Additive-chain slash/mod pair fusion with order-preserving quotient reuse | `magicdiv` | Medium-high: expected 15-25% | Low-medium | `src/codegen/codegen.cpp`, `tests/cases/divmod_fusion.nife` |
| 4 | SSE2 32-byte `Str.Equal`/`NotEqual` with mask-based mismatch/NUL resolution | `strcompare` | Medium: expected 15-35% | Medium | `src/codegen/runtime_memory.cpp`, `tests/cases/str_equal.nife`, `tests/run_tests.py` guard probe |
| 5 | Fast-return slow-path guard pruning | `fib` and all early-return helpers | Low-medium: expected 5-10% on `fib` | Low-medium | `src/codegen/codegen.cpp`, `tests/cases/early_return_fast_path.nife` |
| 6 | Optional pass-64 phase 2: affine scaled `Buffer.New`/index bounds facts | `stats` fill loops, library loops | Clarity and code-size win; remove dynamic checks | Medium-high (safety) | `src/codegen/codegen.cpp`, bounds tests |

## Candidate 1: Vectorizer pure-expression view (inline calls and fold constants)

### Mechanism

Pass 71 built the canonical i32 SSE2 vectorizer and pass 73 added constant hoisting and countdown control, but vectorizer analysis still runs on the unlowered AST before expression emission. Consequently a loop such as `t = Add(t, 1)` is scalar-vectorization-rejected because `Add` is still a `Call` node, even though `emitInlineCall` later inlines it, and `t += Str.Length(s)` is rejected because `$Str.Length` is still a `Call` node even though `genExpr` later folds it to an immediate.

Add a vectorizer-visible pure expression view:

- Resolve calls to internal, non-method, non-external, non-export, non-unsafe functions whose body is a single pure `return` expression, using the same eligibility and purity rules as `emitInlineCall` plus strict scalar-value/i32 argument typing, a bounded inline depth/budget, and recursion-cycle rejection. Substitute parameter `Var` symbols with argument expression views without mutating the AST.
- Fold `$Str.Length` and literal-index `$Str.ByteAt` on `StringLit` or tracked immutable `str` locals using the existing `trackedString`/`stringLiterals_` state, exactly matching emission-time folding.
- Feed the resolved i32 expression into the existing validation, register-need, and emission walkers; do not allow state mutation, `take`, indirect values, aggregate values, or unsupported operators.
- Keep the existing scalar fallback when resolution fails; vectorization must never change side-effect order or proof state.

### Current code anchors

- `src/codegen/codegen.cpp:4858` `analyzeVectorLoop`; strict two-statement body check at `:4862-4864`; assignment RHS validation at `:4897-4905`.
- `src/codegen/codegen.cpp:4502-4533` `vecParseAccUpdate`; `:4424-4435` `vecI32Literal`; `:4609-4665` `vecValidateCond`/`vecValidateExpr`; `:4698` `vecExprNeed`; `:5144` `emitVecExprInto`.
- `src/codegen/codegen.cpp:3809-3845` `emitInlineCall`; `:4194-4222` emission-time `Str.Length`/`Str.ByteAt` folding; `:1863-1871` `trackedString`; `:5820-5850` `stringLiterals_` seeding.
- Fixtures: `tests/bench/add.nife`, `tests/bench/strlen.nife`.

### Why not already done

Pass 71 placed vectorization before expression lowering and only validated literal/variable/operator trees. Pass 73 extended only validated expressions. The emit-time inliner and constant string folder run later in `genExpr`, so their results are invisible to `analyzeVectorLoop`. Disassembly confirms both fixtures remain scalar loops despite `Add` being inlined into the emitted loop and `Str.Length(s)` becoming the immediate `0x48`.

### Prototype and measurement plan

- Implement resolution helpers used by both analysis and vector emission; start with i32 scalar pure calls and `$Str.Length`/`$Str.ByteAt` on tracked strings only. Preserve the `stateEnabled()` guard and existing mutation/effect checks before touching `stringLiterals_`.
- Screening command after prototype:

  ```sh
  python3 tests/bench.py --nifec build/nifec --runs 11 --warmup 2 --no-examples \
    --filter add,strlen,loop,cond,divpow,vector
  ```

- Keep criteria: `add` at least 50% faster (from ~17.6 ms to <=8.8 ms) and `strlen` at least 40% faster (from ~5.4 ms to <=3.2 ms), no non-target regression above 5% after an 11-run recheck, and disassembly showing packed SSE2 loops with scalar tails intact.
- If folding/inlining cannot preserve exact wrapping, negative starts, guarded `<=`, or scalar-tail failure order, reject the prototype rather than widening the whitelist unsafely.

### Test/oracle additions

New `tests/cases/vector_call_fold.nife` (auto-discovered as a positive case) covering:

- pure single-return helper calls with parameter/literal arithmetic, nested pure calls, and helper calls inside accumulator updates;
- `Str.Length` and `Str.ByteAt` constant folding in vectorized loops, ASCII/UTF-8/escaped literals, and copy-propagated immutable strings;
- loop edge cases: negative starts, `<=` guard edges, i32 wrap/overflow, zero/one iterations, and scalar tails;
- negative invalidation cases that must stay scalar: mutable string reassignment, helper with side effects, `take`/indirect arguments, runtime string parameters, aggregate/buffer helpers, and a call after which string facts are cleared.

Existing `tests/cases/vector_loops.nife`, `tests/cases/vector_buffer.nife`, and vector bounds fallback applications must continue to pass on Linux and Windows/Wine.

## Candidate 2: XMM-register lowering for pure float expressions

### Mechanism

Float expressions currently use GPR bit patterns as the canonical expression value. `genExpr` returns float values in `RAX` as bits; `emitFloatBinary`/`emitFloatCast` hardcode `RAX`/`RCX` and `XMM0`/`XMM1`, round-tripping through `movq` on every operation; assignments then spill/reload frame temps. Disassembly of `floatops` shows repeated `movq rax,xmm0`/`movq xmm0,rax` pairs and stack temporaries around arithmetic chains.

Add a pure-float expression path that evaluates a pure float tree into XMM scratch registers and converts back to GPR bits only at the expression boundary required by the existing ABI/caller convention:

- Support float literals (including negative literals), direct `Var` loads, unary negation (bitwise sign toggle preserving NaN payload), arithmetic `+ - * /`, and float/float and integer-to-float casts for scalar types (with u64 conversion falling back to the existing helper if needed).
- Preserve the existing exact rules: same operation order and SSE scalar precision, existing power-of-two reciprocal-multiply lowering where applicable, no reassociation, no fast-math, signed-zero/NaN/subnormal bit identity, and f32/f64 width conversions.
- Fall back to the current GPR lowering for calls, `F64.Bits`/`F32.Bits` boundaries if not covered in the first cut, aggregates, ternaries, match expressions, memory/field expressions, or any impurity. Calls and ABI argument/return placement remain on the existing path.

### Current code anchors

- `src/codegen/float.cpp:99-148` `toXmm`/`fromXmm`/`emitFloatBinary`/`emitFloatCast`; `src/codegen/float.h:8-11` public helpers.
- `src/codegen/codegen.cpp:3847-3921` `genExpr` literal/var/cast/unary paths; `:3922-4050` binary lowering, including float reciprocal division at `:4020-4025`; `:3769` `emitBinaryOp` float handoff; `:2619` call-result float conversion.
- Fixture: `tests/bench/floatops.nife`, `tests/bench/floatmath.nife`, existing `tests/cases/float_math.nife`.

### Why not already done

Pass 66 added hardware sqrt/abs, negative-bit folding, and power-of-two reciprocal multiplication, and explicitly deferred GPR/XMM round-trip reduction because it had not shown measured benefit. Pass 68 inlined bits conversion helpers but did not change the expression value convention. The current code still sends every scalar operation through GPR temporaries.

### Prototype and measurement plan

- Add register-parameterized helpers in `float.cpp` for scalar binary operations and casts, then add a conservative pure-expression emitter in `codegen.cpp` used only when the top-level expression is float-typed and pure. Keep the existing `genExpr` contract of returning float bits in `RAX` at the boundary.
- Screening command:

  ```sh
  python3 tests/bench.py --nifec build/nifec --runs 11 --warmup 2 --no-examples \
    --filter floatops,floatmath,audio,example-terrain
  ```

- Keep criteria: at least 20% faster on `floatops` (from ~8.8 ms to <=7.0 ms), no exact bit/output change on `floatmath`, and no regression above 5% on non-target fixtures. Record binary bytes; helper growth must stay bounded and existing float code must not expand significantly when the fast path is not used.
- If the pure subset cannot preserve exact bit output for negative literals, power-of-two reciprocal division, NaN/signed zero, or f32/f64 casts, narrow the subset or record it as rejected.

### Test/oracle additions

New `tests/cases/float_xmm_expr.nife` with exact `F64.Bits`/`F32.Bits` comparisons covering:

- signed zero, subnormals, infinities, quiet/signaling NaN bit patterns through arithmetic and negation;
- negative literals, nested arithmetic, power-of-two and non-power-of-two division, `f32`/`f64` mixed casts, i32/u32/i64-to-float casts, and compound assignments;
- expression boundaries followed by calls, `F64.Bits`/`F32.Bits`, ternary/fallback shapes, and local stores;
- exact final outputs of existing `float_math.nife` and `floatops` benchmark oracle.

## Candidate 3: Additive-chain slash/mod pair fusion with order-preserving quotient reuse

### Mechanism

`tryEmitFusedDivMod` only fires when the current binary node has a division child and a modulo child with the same pure operand and constant divisor. Left-associative parsing of `x / 97 + x % 97 + x / 1000 + x % 1000` fuses the first pair, but the second pair is separated by the accumulated left subtree, so `x / 1000` is evaluated again for `x % 1000`.

Extend expression lowering to recognize matching slash/mod pairs across a pure additive/subtractive chain while preserving evaluation order and trap order:

- Identify a chain of pure integer `+`/`-` terms and matching `(operand, type, divisor)` slash/mod pairs. Only enable caching/fusion when a matching pair exists in the same chain, so single divisions do not pay an unnecessary temp spill.
- Prefer an order-preserving ephemeral quotient cache: when the slash term is evaluated, store its quotient in a chain-scoped temp slot; when the matching modulo term is reached, compute `x - q * C` using the existing constant-multiply helper. Do not reorder terms or evaluate impure operands twice. Preserve the existing immediate sibling fusion for simple cases.
- Restrict to pure terms with no assignments/calls/indirect effects, use existing `directDivModInfo`, magic/power-of-two fallbacks, and exact signed/unsigned/width wrapping; restore `nextSlot_` and any chain-scoped state on exit.
- If an operand is not a direct local, only spill it when the pair scan proves reuse; otherwise fall back to the existing path.

### Current code anchors

- `src/codegen/codegen.cpp:3218-3296` `tryEmitFusedDivMod`; caller at `:3984-3988`; quotient helper state at `:1878-1900` and `:3150-3185`; magic lowering at `:3014-3110`.
- `src/codegen/codegen.cpp:4001-4050` general binary/division lowering and `:4070-4180` compound assignment lowering.
- Fixture: `tests/bench/magicdiv.nife`; existing oracle `tests/cases/divmod_fusion.nife`.

### Why not already done

Pass 70 added only immediate sibling fusion and straight-line local quotient caching (`q = x / C` then `x % C`); pass 72 optimized the 64-bit magic sequence but did not change expression-tree association. Disassembly of `magicdiv` shows three magic-division sequences with `x / 1000` emitted once as a standalone quotient and again inside the modulo lower, plus frame spills around the chain.

### Prototype and measurement plan

- Implement chain detection plus ephemeral quotient reuse first for direct i32/u32 locals and constant divisors; then measure whether extending to i64/u64 helps `magicdiv64` without spills. Preserve current `tryEmitFusedDivMod` output for the already-fused simple pair.
- Screening command:

  ```sh
  python3 tests/bench.py --nifec build/nifec --runs 11 --warmup 2 --no-examples \
    --filter magicdiv,magicdiv64,divpow
  ```

- Keep criteria: `magicdiv` at least 15% faster (from ~19.1 ms to <=16.2 ms), no regression above 5% on `magicdiv64`/`divpow`, and disassembly showing one magic sequence per distinct slash/mod pair. Verify signed/unsigned edge outputs exactly.

### Test/oracle additions

Extend `tests/cases/divmod_fusion.nife` with a dedicated chain oracle verified against independent 64-bit reference division:

- `y + x / 97 + z + x % 97`, `(x / 97 + y) + x % 97`, subtraction forms, multiple mixed divisors, compound `+=`/`-=`, direct local and computed pure operands;
- signed/unsigned i32 and i64 boundaries including `INT_MIN`, negative operands/divisors, large fallback divisors, divisor 1, and exact truncation remainders;
- side-effect and evaluation-order guard cases prove impure operands are not reordered or duplicated;
- keep `tests/cases/magic_div.nife` edge vectors passing on Linux and Windows/Wine.

## Candidate 4: SSE2 32-byte `Str.Equal`/`NotEqual` with mask-based mismatch/NUL resolution

### Mechanism

`compareStrings` currently checks both pointers for a 16-byte page-safe window, loads/comparisons 16 bytes, and on any non-all-equal mask jumps to a scalar byte loop starting at the block beginning. Thus a 256-byte unequal string that differs in the last byte of a block performs 16 scalar byte comparisons after already loading the block. It also pays two page-boundary checks per 16 bytes.

Improve the helper with:

- a 32-byte unrolled loop using two pairs of XMM loads, enabled only after checking both pointers against the 4096-32 boundary (or an equivalent safe combined check); keep the existing 16-byte/byte fallback near page boundaries so it never reads across a page;
- mask-based resolution for mismatch/NUL: compute equality and NUL masks, find the first mismatch and first NUL index; decide equality from which comes first without a scalar 16-byte rescan;
- preserve `Str.Equal`/`NotEqual` semantics for empty strings, equal short strings, embedded bytes/high-bit bytes, and page-guard cases, with no external calls or fixups so the helper remains position-independent.

### Current code anchors

- `src/codegen/runtime_memory.cpp:2848-2893` `compareStrings`; dispatch at `:2977-2978` (see `emitMemory` at `:2902`).
- `tests/run_tests.py:38-65` `check_str_equal_page_guard` extracts the emitted helper by exact byte signature (`660fefd2...` and `0f94c00fb6c0c3`); this probe must be updated if the encoding changes while preserving its guard-page execution coverage.
- Fixture: `tests/bench/strcompare.nife`; existing positive oracle `tests/cases/str_equal.nife`.

### Why not already done

Pass 5 replaced the byte loop with a page-safe 16-byte word/SSE2 loop; later passes did not revisit its mismatch fallback or unroll. `strcompare` strands the scalar fallback on the last block of unequal strings, and 48-256 byte comparisons pay two boundary checks per 16 bytes.

### Prototype and measurement plan

- Port the current semantics to a 32-byte fast path and mask resolution; keep byte fallback for the last page-risk window. Add an internal test helper or compile probe to verify emitted helper stays fixup-free and guard-page safe.
- Screening command:

  ```sh
  python3 tests/bench.py --nifec build/nifec --runs 11 --warmup 2 --no-examples \
    --filter strcompare,glob,text
  ```

- Keep criteria: `strcompare` at least 10% faster (from ~8.2 ms to <=7.4 ms), exact output and page-guard probe passing, and no regression above 5% on other fixtures. If mask resolution is slower on short strings, retain a short-string/16-byte fallback.

### Test/oracle additions

- Extend `tests/cases/str_equal.nife` (or add `tests/cases/str_equal_masks.nife`) with equal/unequal strings for lengths around 0, 1, 15, 16, 17, 31, 32, 33, 47, 48, 49, 63, 64, 65; mismatches at every position inside blocks; NUL/end differences at every position; high-bit and UTF-8 bytes.
- Extend the Linux page-guard probe in `tests/run_tests.py` to place strings at offsets that exercise the 32-byte boundary condition and mismatch at the final byte before a guard page; keep pointer independence and guard failures as test failures.
- Verify both Linux and Windows/Wine target builds and exact benchmark output.

## Candidate 5: Fast-return slow-path guard pruning

### Mechanism

Pass 73 emits a pre-prologue fast return for simple scalar guards (`analyzeFastReturn`), but the slow path then enters the normal prologue and regenerates the original first statement, including the same guard comparison and leaf branch. For `fib`, the slow body repeats `cmp ebx, 2; jge` and the base-leaf move/jump even though the fast path already returned for the true branch. For leading `if (cond) return leaf;`, the slow path still evaluates the condition and skips the dead then-branch.

Add slow-path pruning using the already-validated pure `FastReturnPlan`:

- For a leading `if (cond) return leaf;` with no else, skip that first statement while emitting the slow body because the slow path is only reachable when the pure condition is false.
- For a leading `return cond ? leaf : other;`, generate only the non-leaf `other` branch on the slow path (with the normal return/owner-drop/epilogue path), because the slow path is only reachable when the condition selects `other`.
- Only prune when the existing `analyzeFastReturn` proves the condition/leaf are pure parameter/literal comparisons and no state/mutation exists; otherwise leave the body unchanged. Do not alter the fast path encoding or argument-register invariants.

### Current code anchors

- `src/codegen/codegen.cpp:29-65` `emit()` fast path prefix and slow `genScope(*fn_.body)` at `:42`; `:297-367` `analyzeFastReturn`; `:54-64` fast assembler.
- `src/codegen/codegen.cpp:3847` `genExpr`; return lowering at `:5868-5915`; leading `if`/ternary generation in `genScope`/`genStmt`.
- Fixture: `tests/bench/fib.nife`; existing oracle `tests/cases/early_return_fast_path.nife`.

### Why not already done

Pass 73 added the pre-prologue fast path and measured `fib` 14.804 -> 10.844 ms, but did not carry the known condition negation into slow-body generation. Disassembly shows the duplicate guard and leaf branch inside the slow body.

### Prototype and measurement plan

- Record the active `FastReturnPlan` plus first-statement identity on the emitter, and add a focused slow-body path for the two validated shapes only. Verify no labels/fixups/flow-state joins are disturbed; conditions are pure so skipping re-evaluation has no side effects.
- Screening command:

  ```sh
  python3 tests/bench.py --nifec build/nifec --runs 11 --warmup 2 --no-examples \
    --filter fib,early
  ```

- Keep criteria: `fib` at least 5% faster (from ~11.1 ms to <=10.5 ms), no change to `early_return_fast_path` / recursive results, and disassembly shows no duplicate guard/leaf branch in the slow body. Reject the prototype if the gain stays below 5% or recursive call latency regresses.

### Test/oracle additions

- Extend `tests/cases/early_return_fast_path.nife` with functions whose slow paths mutate locals/run loops/call helpers after the guarded early return, to catch accidental skipping or flow-state leakage.
- Add negative-shape functions where the condition has side effects, captures mutable state, or has a non-literal/non-parameter operand; those must not be fast-path optimized and must still compile to exact existing behavior.
- Verify all existing scalar i32/i64/u32/u64/bool boundary, ternary, recursive Fib, and both-target cases.

## Candidate 6 (optional, later): affine scaled bounds facts from `Buffer.New(expr)`

### Mechanism

Pass 64's canonical loop bounds proof and pass 70's `Buffer.New(var)` length alias cover direct variable aliases, but `Buffer.New(count * 4)` and scaled index expressions (`i * 4`, `i << 2`) are not related. `stats`'s fill loop still emits a dynamic bounds check (`cmp rax, [rbx-8]; ja boundsFail`) and an index temp spill because `newBufferAlias` requires a direct local argument and `inductionOffset` handles only `Var`/`Var + const`.

Extend the proof state conservatively with affine scaled length facts: for a buffer allocated with `newLength = var * K` (and safe `var << S` forms), record the symbolic relation; prove an access safe only when a canonical loop induction guard plus index scale implies `index + width <= length` with overflow checks, negative-start rejection, and the existing proof epoch. Keep all existing dynamic checks and failure order when any fact is mutated, aliased, indirect, or unsafe.

### Current code anchors

- `src/codegen/codegen.cpp:1423-1435` `constantBufferLength` only handles literal `Buffer.New`; `:5797-5850` direct length alias seeding; `:5852-5860` slash quotient cache seeding.
- `src/codegen/codegen.cpp:1827-1857` `inductionOffset`/`relativeAccessSafe`; `:1684-1741` relative guard extraction; `:1743-1825` `analyzeLoopProof`; `:3298-3370` inline buffer access check blocking.
- Fixture: `tests/bench/stats.nife` (`Buffer.New(count * 4)` plus `Buffer.Write32(... i * 4 ...)`) and existing bounds suite `tests/apps/bounds.nife` / `tests/applications.py`.

### Why not already done

Pass 64 explicitly deferred its second phase (`plans/pass64-loop-bounds.md`: symbolic `length == Buffer.Length(in b)` relations and `Star`/`Minus` constant-index bounds), and pass 70 only added direct `Buffer.New(var)` aliases. The safety requirement (never elide a real failure; status `101` with exact stderr) makes this lower priority than measured runtime wins.

### Prototype and measurement plan

- Prototype only the narrow relation `newLength = var * K` with `i < var` and access index `i * K` (plus existing `+ const` offsets), using saturating/overflow-checked 64-bit arithmetic and existing invalidation rules. Measure a fill-loop micro-fixture and `stats`; verify disassembly for check removal.
- Acceptance for this candidate is a major clarity/code-size win: at least one dynamic check removed in `stats` fill and equivalent safe loops, no binary growth, and zero negative-bounds regressions; no runtime percentage threshold is required if no measurable runtime gain, but it must not regress other fixtures. Defer to a later pass if implementation risk exceeds the measured benefit.

### Test/oracle additions

- New positive `tests/cases/scaled_bounds.nife` covering `Buffer.New(n * 4)` with `i < n` and `i * 4`, shifts, offsets, nested loops, and mutation/alias invalidations.
- Add negative runtime cases to `tests/apps/bounds.nife` and `tests/applications.py`: guard off-by-one, negative `n`, overflow near `INT_MAX`, mutated length variable, wrong buffer alias, side-effecting index calls, and unsafe/indirect writes; each must exit `101` with exact bounds diagnostic and no partial write.

## Recommended first work package split

All packages have one accountable specialist and disjoint file ownership within each wave. The conductor owns shared interface decisions, integration, final verification, and `plans/performance.md` result recording. Only one package may write `src/codegen/codegen.cpp` in a wave.

### Wave 1 (parallel)

- **WP-A: Vectorizer pure-expression view** — specialist role: `orchestra-implementer` (codegen vectorizer).
  - Exclusive ownership: `src/codegen/codegen.cpp` (vectorizer/expression-resolution sections only), new `tests/cases/vector_call_fold.nife`.
  - Do not edit: `src/codegen/runtime_memory.cpp`, `src/codegen/float.*`, `src/frontend/*`, `tests/run_tests.py`.
- **WP-B: SSE2 32-byte string equality** — specialist role: `orchestra-implementer` (runtime string scans).
  - Exclusive ownership: `src/codegen/runtime_memory.cpp` (`compareStrings`/dispatch only), `tests/cases/str_equal.nife` (or new mask test case), `tests/run_tests.py` (guard probe extraction/coverage only).
  - Do not edit: `src/codegen/codegen.cpp`, `src/codegen/float.*`, `src/frontend/*`.

### Wave 2 (after WP-A merges)

- **WP-C: Additive-chain slash/mod fusion** — specialist role: `orchestra-implementer` (codegen div/mod lowering).
  - Exclusive ownership: `src/codegen/codegen.cpp` (div/mod expression lowering only), `tests/cases/divmod_fusion.nife`.
  - Do not edit runtime, float, frontend, or vectorizer test files.

### Wave 3 (after WP-C merges)

- **WP-D: Pure float XMM expression lowering** — specialist role: `orchestra-implementer` (codegen float lowering).
  - Exclusive ownership: `src/codegen/float.h`, `src/codegen/float.cpp`, `src/codegen/codegen.cpp` (pure float expression hook/entry only), new `tests/cases/float_xmm_expr.nife`.
  - Do not edit runtime scans, vectorizer tests, or frontend.

### Wave 4 (after WP-D merges)

- **WP-E: Fast-return slow-path pruning** — specialist role: `orchestra-implementer` (codegen control flow).
  - Exclusive ownership: `src/codegen/codegen.cpp` (fast-return/emit/return-body sections only), `tests/cases/early_return_fast_path.nife`.
  - Do not edit runtime, float, vectorizer, or frontend.

### Wave 5 (optional, only after Waves 1-4 accepted)

- **WP-F: Affine scaled bounds facts** — specialist role: `orchestra-implementer` (codegen bounds proofs).
  - Exclusive ownership: `src/codegen/codegen.cpp` (proof state/loop proof/buffer access sections only), new `tests/cases/scaled_bounds.nife`, `tests/apps/bounds.nife`, `tests/applications.py` (bounds ops only).
  - This package is deferred if safety review or measured benefit does not clear its gate.

## Verification commands and acceptance criteria

### Build and test

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
ctest --test-dir build --output-on-failure
python3 tests/run_tests.py --nifec build/nifec
python3 tests/applications.py --nifec build/nifec
python3 tests/libraries.py --nifec build/nifec
```

Use `--require-windows` where Wine is available; otherwise run both targets with `--no-windows` and record that Windows execution was not verified. For focused checks, use `python3 tests/run_tests.py --nifec build/nifec --filter vector`, `--filter float`, `--filter str_equal`, `--filter divmod`, or `--filter early` as appropriate.

### Benchmarks and parity

```sh
python3 tests/bench.py --nifec build/nifec --runs 11 --warmup 2 --no-examples \
  --filter add,strlen,magicdiv,magicdiv64,floatops,floatmath,strcompare,fib,stats
python3 tests/bench.py --nifec build/nifec --runs 7 --warmup 2
python3 tests/rust_parity.py --nifec build/nifec --runs 7 --warmup 2
```

Measure against a baseline compiler built from `e0b0d2a` on the same machine with the same fixtures/arguments and paired run settings. Compare full-suite runtime, compile median, and generated binary bytes, and record rejected prototypes with measurements in `plans/performance.md` (or a dedicated results section after integration).

### Acceptance gates

- Every accepted work package has at least a 5% targeted runtime win or a documented major clarity/compile/binary win; otherwise it is rejected and recorded.
- No non-target runtime regression above 5% after an 11-run recheck; no compile-median overhead above 10%; generated binary growth stays bounded and recorded per fixture (full-suite growth should stay within the existing budget, targeting <=1.5% with per-fixture justification; prefer net non-positive code size where possible).
- Exact stdout and artifact hashes match for every benchmark fixture and example; all existing positive/compile-fail tests pass on Linux and Windows/Wine where available.
- No change to internal ABI, exported symbols, calling conventions, `Buffer.New` zero-fill, bounds failure status `101`, or exact stderr diagnostics.
- Focused disassembly checks confirm intended code for each accepted package: vector packed SSE2 loops for WP-A, one division/magic sequence per slash/mod pair for WP-C, no GPR/XMM round-trip in pure float chains for WP-D, and no duplicate slow-path guard for WP-E.
- One integrated review of the final diff, followed by the full CTest/application/library/benchmark pass before commit and publication.

## Assumptions

- The repository stays on the current codegen/runtime/library scope; no frontend, lexer, parser, sema, or memory-model Wave 1 changes are made. M3.3 payload-enum frontend work and its tests remain untouched.
- Payload-enum aggregate lowering already in codegen is treated as a fixed contract; new expression/vector/float paths must fall back safely for aggregate, payload-enum, match, and buffer values.
- The release `build/nifec` in the main tree is used only for read-only screening; all acceptance numbers come from a clean build of the candidate branch/worktree with paired baseline.
- Recursive/inline depth limits, register scratch conventions (`XMM0-5` where applicable, volatile GPR rules), proof epoch validation, and existing scalar fallbacks are preserved; no benchmark-specific constants, fixture names, or output recognition are allowed.
- If a candidate improves one fixture but regresses another beyond the gates, its prototype is either narrowed to a proven-safe subset or rejected rather than forcing a win.

## Risks and mitigations

- **WP-A unsound folding/inlining:** A mutable string or side-effecting helper could be treated as constant pure state. Mitigation: reuse `stateEnabled()`, existing mutation/effect scans, pure single-return eligibility, and add reassignment/side-effect/take tests; fall back to scalar loops whenever resolution is uncertain.
- **WP-B page overread or wrong NUL/mismatch decision:** A 32-byte load can cross a page or a mask/NUL comparison can invert equal/not-equal semantics. Mitigation: 4096-32 combined page guard, byte fallback near boundaries, explicit mask/NUL unit oracle over every offset, and preserve the Linux guard-page probe.
- **WP-C evaluation/trap order or quotient reuse stale value:** Reusing a quotient across a chain can be wrong if operands mutate, widths differ, or a divisor traps. Mitigation: restrict to pure chains and matching width/divisor, use chain-scoped temp state invalidated by mutation, preserve left-to-right evaluation, and test signed/unsigned edge values plus side-effect guards.
- **WP-D bit-level float divergence:** Reassociation, reciprocal-lowering drift, or NaN/signed-zero changes alter exact hash/output. Mitigation: no reassociation, same SSE scalar opcodes, preserve existing reciprocal-multiply rule, pure-only subset, and exhaustive bit-pattern oracles.
- **WP-E skipped slow-path code:** A non-pure condition or altered flow state could skip required work. Mitigation: only use the already-strict `analyzeFastReturn` plan, verify pure operands/literals, add mutation/call/side-effect guard tests, and keep fast-path emission unchanged.
- **WP-F bounds-proof unsoundness:** Affine scaling can wrap or alias invalidly and regress status `101`. Mitigation: overflow-checked 64-bit proof arithmetic, epoch gating, conservative invalidation, negative runtime bounds cases, and defer the package if review finds uncertainty.
- **Binary/compile budget drift:** New vector or helper code can grow tiny binaries. Mitigation: record per-fixture binary deltas, keep helper bodies compact, and reject or shrink changes whose full-suite growth exceeds budget.

## Open blockers

None for the recommended Wave 1 package split. WP-F is explicitly optional and depends on a safety review; no unavailable credentials, hardware, or external service is required for the core candidates.
