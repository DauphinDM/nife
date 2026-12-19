# Pass 54: provable bounds-check elision, duplicate checks and negative literals

## Goal

Reduce inline buffer-access overhead in safe code with conservative compile-time proofs only: eliminate provably redundant checks for freshly allocated constant-length buffers, skip immediately repeated checks on the same buffer variable and index variable, and fold negative integer literals into immediate/leaf forms. Preserve every existing failure point, diagnostic, exit status and emitted behavior on all unproven paths.

## Scope and file ownership

One implementer owns:

- `src/codegen/codegen.cpp`
- `tests/cases/known_bounds.nife` (new, auto-discovered, `// expect-exit: 0`)
- `tests/cases/neg_literals.nife` (new, auto-discovered, `// expect-exit: 0`)
- `tests/apps/bounds.nife`
- `tests/applications.py`

No runtime/library files change. No new syntax/API.

## 1. Known constant buffer lengths and expression bounds

- Record a `knownLength_` map `buffer local slot -> nonnegative length` only in `genStmt VarDecl` when:
  - declared type is `Buffer`, direct local slot, and initializer is a direct `Expr::Kind::Call` with builtin `$Buffer.New`, exactly one non-negative `IntLit` argument `<= 2147483647`.
  - Not for moves/copies, parameters, or unknown calls. Erase entry if the slot is subsequently taken/zeroed.
- Record `valueBounds_` map `local slot -> {max}` for non-negative scalar local slots proven in `[0, max]`, max `<= 2147483647`, only when `!inlineCall_` and slot is direct/non-indirect integer. Compute bounds from pure expressions before emission using current bounds; record on `VarDecl`; erase on any assignment to that slot, any `ref`/indirect call mutation, indirect assignment (clear all), and conservative joins.
- Bound evaluator (`std::optional<int>` max, all proofs nonnegative and <= INT_MAX):
  - `IntLit` with value `0..2147483647`.
  - direct non-indirect integer `Var` present in `valueBounds_`.
  - `Cast` between integer types when source bound max fits target positive range (max <= INT_MAX for signed; same for u32 since capped), preserving bound. Needed for `(x & 255) as i32`.
  - `$Buffer.ReadByte` call returns `[0,255]` (inline/read byte zero-extends).
  - `Binary`:
    - `Amp` with either operand a nonnegative `IntLit` mask `M <= INT_MAX` and other operand integer of any shape => max `M` (result bitmask has upper bit clear; signed negative values still produce `[0,M]`).
    - `GtGt` with valid nonnegative LHS bound and RHS `IntLit` shift `0..31` => `lhs.max >> shift`.
    - `LtLt` with valid LHS bound and RHS `IntLit` shift `0..31`; compute in 64-bit, accept only if result `<= INT_MAX`.
    - `Plus` with both bounds valid and sum `<= INT_MAX`.
    - `Pipe` with both bounds valid and `a.max + b.max <= INT_MAX` (since `a|b <= a+b` for nonnegative).
    - Reject `Minus`, `Star`, `/`, `%`, comparisons, logical ops, unknown operators, and overflow.
  - Reject all other kinds/calls (no assumptions about `Buffer.Read32`, parameters, `Buffer.Length`, etc.).
- In `emitInlineBufferAccess`:
  - Base is already validated as direct `Var` buffer; width is 4 for word or 1 for byte.
  - Look up `knownLength_[base.symbol]`. If found and `L >= width`:
    - If evaluator proves the index expression has max `<= L - width`: skip the `lea`/length-load/`cmp`/branch completely; still emit base load, `add R11, buffer`, access.
    - Otherwise replace the existing 64-bit `lea + cmp [buffer-8]` check with a 32-bit unsigned immediate check `cmp R11, L - width; ja boundsFail_` (R11 is zero-extended i32 index; negative index appears as large unsigned and still fails with identical status/message). Keep shared cold `boundsFail_` and fail position.
    - If `L < width`, leave the original check unchanged (no proof optimization).
  - Without known length, keep existing check; only duplicate cache (below) can skip it.
- Skip all these codegen-state optimizations when emitting an `unsafe` function or any `Stmt::unsafeBlock` body (conservative header-integrity assumption), and while `inlineCall_` is active. Safe target functions in Hex/Base64/Checksum/Image/Audio remain eligible.

## 2. Duplicate straight-line check cache

- Maintain `checked_` entries `{baseSlot, indexSlot, maxWidth}` during `emitInlineBufferAccess` for direct `Var` base and direct non-indirect `Var` index.
- After evaluating index/value and loading base, if an entry matches `(baseSlot,indexSlot)` with `maxWidth >= width`, skip the bounds check for this access (an earlier check on every straight-line path already proved this index in bounds; buffer length and index value are unchanged). Otherwise emit the normal/proved check and record/upgrade width to max.
- Exact invalidation:
  - Clear an entry on any assignment/update to its `indexSlot` (including register-update fast path); indirect assignment clears all.
  - Clear all on `take`/scope exit? At minimum clear all for any non-inline call (conservative; target loops have no intervening calls) and for `Return`, `Break`, `Continue`.
  - Clear all around/after `If`, `While` condition/body boundaries, `Ternary`, `&&`/`||` branches; within a straight-line loop body entries emitted before later accesses are valid each iteration, but clear at loop body entry and after loop emission so state cannot leak across iterations/joins.
  - Buffer content writes do not invalidate (length unchanged, index variable unchanged).
- Never skip the first access; only a check statically emitted earlier on every path reaching the second access can eliminate it.

## 3. Negative integer literal folding

- Recognize a negative integer literal AST shape (`Unary Minus` of an `IntLit`, using existing overflow/type information; do not fold if marked overflow or unsupported type).
- Treat it as a leaf for integer operands (`isLeaf`/`emitRawLeaf`) and emit a single `movRi` of the two's-complement bit pattern masked to the operand width (32-bit zero-extension, 64-bit sign bits per type value).
- Extend `immediate32`/ALU immediate handling to accept negative literals when the mathematical value fits the signed 32-bit immediate for the instruction width (sign-extension rules for 64-bit targets must be exact). Reject when unsafe/out of range; fall back to existing load/neg path.
- Preserve exact behavior for `INT_MIN`/`INT_MAX`, u32/u64 wrap, comparisons, shifts and casts.

## 4. Tests

- `tests/cases/neg_literals.nife`: arithmetic/comparison/shift/mixed-width behavior with negative immediates, `INT_MIN`/`INT_MAX`, 32/64-bit signed/unsigned wraparound, negative literal function args and ternary operands, expected exit 0.
- `tests/cases/known_bounds.nife`: `Buffer.New` constant-length buffers with proven and unproven index expressions (`&` masks, shifts, casts, additions, byte reads), exact-last valid element/tail boundaries, repeated same-variable accesses, writes then reads, and normal control-flow use; expected exit 0.
- Extend `tests/apps/bounds.nife` and `tests/applications.py` with runtime out-of-bounds operations on constant-length buffers and repeated-access sequences that must still exit 101 with the exact `"buffer index out of bounds\n"` stderr, including negative/high indices, off-by-one width, index mutated between accesses, indirect `ref` mutation, and a constant buffer whose length is smaller than the access width.
- Keep all existing integration/applications/cases, Windows/Linux, and library tests green.

## Verification

- Build Release, focused `run_tests.py` filters and applications, then full non-GPU CTest 10/10.
- Controlled 53-fixture benchmark vs `/tmp/opencode/nife-loop-p54-base/nifec` with each compiler's staged libraries, forward and reverse, checking deterministic outputs, executable size and fixture deltas (`hex`, `base64`, `crc32`, `audio`, `image`, plus full aggregate).
- Update docs/plans, integrated review, packaging rebuild + refreshed AUR checksum + smoke tests, commit/push both branches preserving `v0.5.0`/`v0.6.0` releases.

## Non-goals for this pass

- No canonical loop-guard induction analysis (`len - idx >= K` elision), no SIB indexed addressing, no buffer-parameter length tracking, no interprocedural analysis, no changes to unsupported/unsafe functions. Keep those for a later measured pass.

## Results

- Implemented and verified: constant-length local `Buffer.New` tracking, nonnegative expression bounds (`&` masks, bounded shifts, integer casts, byte reads, safe `+`/`|`), proven check elision/immediate compares, straight-line duplicate same-index check cache, and negative-literal leaf/immediate folding.
- Review fixes landed: every generic non-inline call clears all proof/cache state; loops whose condition/body can call generic/unsafe code suspend proofs for the entire loop (safe inline buffer builtins keep optimizations); tests now cover VarDecl-bound ref invalidation, register-updated straight-line indices, generic-call loops, and an unsafe extern header-mutation loop regression.
- Verification: full non-GPU CTest 10/10 after fixes; both targets exact bounds status 101/stderr; 53 outputs matched. Full aggregate 622.116 -> 615.009 ms forward (-1.1%) and 619.788 -> 614.107 ms reverse (-0.9%); bytes -2,240 B. Focused gains: `hex` -7.2%, `base64` -7.7%, `crc32` -5.1%, `audio` -6.2%, `jsonstr` -5.6%. Loop-induction elimination deferred.
