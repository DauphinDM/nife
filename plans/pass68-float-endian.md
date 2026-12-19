# Pass 68: inline float bits, Math.Sqrt wrapper, Endian bswap and small hot-loop wins

## Goal

Close remaining low-risk hotspots from the pass-67 scout: inline float bit builtins + inlineable Math.Sqrt wrapper, Endian bswap/hardware range checks, constant-folded compound updates (strlen residual), and CSV pair-loop duplicate loads; measure each and keep only real wins.

## Work packages

1. **Float bit builtins + Math.Sqrt inlining**: inline `$F64.Bits`/`$F64.FromBits`/`$F32.Bits`/`$F32.FromBits` in codegen (RAX-bit representation identity / zero-extend f32) with runtime helpers preserved; rewrite `lib/Math.nife` Sqrt as a pure single-return expression so `emitInlineCall` can inline it while preserving exact legacy behavior (negative/nonfinite/sNaN/±0/subnormal edge bits in `tests/cases/float_math.nife`). Aim `floatmath`/`floatops` further speedups.
2. **Endian**: add hardware `bswap` instruction encoder/builtins (`U32.Bswap`/`U64.Bswap` or internal helpers), rewrite `lib/Endian.nife` `Swap32` and 64-bit swaps to use bswap, and remove private `Range` call overhead by inlining its bounds check into public TryRead/Write functions while preserving validation order and no-write-on-failure. Test `tests/libraries/binary.nife`, both targets; benchmark `endian`.
3. **Constant compound update**: extend codegen assignment/compound-update fold to use tracked string literal lengths/bytes and other constant integer expressions so `t += Str.Length(literalLocal)` emits immediate add (strlen residual), preserving evaluation/overflow semantics. Test `tests/cases/str_constants.nife`, benchmark `strlen`.
4. **CSV pair load**: in native `Buffer.CsvCount`/`CsvField` pair loop load 4 bytes once instead of three loads while preserving exact quote/newline/field state machine; add/execute CSV oracle/guard tests; benchmark `csv`.
5. Optional if time and measured: `examples/landscape.nife` per-pixel idiv removal with precomputed row reciprocal + unsigned Mix constant math, exact BMP hash.

## Verification

- Separate worktree build, unit + focused Linux/Windows/Wine suites, full output-matched benchmark vs `8b9e319` baseline compiler, exact array/exceptions semantics; record accepted/rejected results in performance log during integration.
- No docs/plans edits by implementer; conductor updates docs, packaging, CTest, commits/pushes.

## Results

- `ad3fafc`: inlined `F64/F32.Bits`/`FromBits` builtins in codegen and rewrote `Math.Sqrt` to single pure ternary (`x != x ? x : F64.Sqrt(x)`) preserving exact legacy nonfinite/sNaN/subnormal bits; `floatmath` 7.410 -> 4.261 ms (-42.5%, -208 B), `floatops` 9.691 -> 8.815 (-9.0%, -64 B).
- `572329c`: added `bswap` encoder + `U32.Bswap`/`U64.Bswap` builtins with inline/runtime paths, unit byte tests; `lib/Endian.nife` inlines exact bounds checks (preserving order/no partial writes) and uses bswap; `endian` 9.471 -> 5.666 ms (-40.2%, -336 B); binary/math library suites passed Linux+Wine.
- `dc2cb48`: CSV pair loop loads 4-byte word once and reuses limits; `csv` 12.212 -> 11.492 ms (-5.9%, +0 B); CSV oracle/guard tests passed.
- Combined selected total 72.928 -> 64.479 ms (-11.6%), binaries -608 B; full 55-fixture suite aggregate 486.634 -> 480.259 ms (-1.3%) with all stdout/artifact hashes matched. WP3 constant compound update implemented locally but reverted (strlen branch-throughput bound: +0.1% runtime despite instruction reduction); WP5 landscape deferred. Integrated review caught missing Win64 RDI/RSI save in CSV pair loop; fixed in `940c84e` with a 16-byte Windows frame (Linux stays frameless) and reviewer recheck cleared. Full non-GPU CTest 10/10 passed (integration 211.3 s, applications 338.8 s, libraries 76.3 s, engine 25.2 s).
