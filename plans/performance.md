# Compiler and library performance pass

## Goal

Make generated Nife programs and the Nife task libraries faster, shrink emitted machine code, and publish verified improvements with benchmarks and updated docs. Continue with further measured passes until interrupted.

## Baseline (`feature/library-catalog` at `0328cf6`, Release x86-64 Linux)

- Tight 20M-iteration integer loop: 0.039s.
- Recursive `Fib(32)`: 0.017s.
- 4M bounded byte writes + reads: 0.020s.
- JSON validation of a 600k-value array: 0.198s for five passes.
- Base64 encode of 3 MB plus three decodes: 0.357s.
- 100k long glob matches: 1.095s.
- Disassembly shows repeated stack spills and reloads for binary operands and call arguments, wide 32-bit displacements for stack slots, 10-byte immediate moves for small constants, and 7-byte stack subtraction for small frames.

## Scope

- `src/codegen/`: compact x64 encodings (disp8, short `sub rsp`, compact immediate moves), direct loading of leaf binary operands without spill/reload, compound assignments with leaf right operands, and keeping the final call argument in a register.
- `lib/`: remove repeated string rescans and avoidable work in hot library loops (Base64/hex alphabets, glob matching, numeric parsing, raster/graphics paths where measurements justify).
- Add repeatable runtime/compile benchmark harness and results under `tests/`.
- Update README, source map, and benchmark documentation with reproducible commands and measured before/after results.
- Rebuild/test all compiler, library, package, and Windows installer artifacts; commit and publish code to GitHub. Keep published `0.5.0` release assets/tags and AUR publication stable.

## Verification

- Existing CTest suite (10 default checks plus optional OpenGL/Vulkan readback), library driver and library suites on both targets.
- Benchmark before/after on the same machine with deterministic outputs.
- Rebuild Linux formats/Nix, Windows installer and portable ZIP; smoke-test installed toolchains.
- `git diff --check`; one integrated review; commit and push.

## Results (2026-12-19, x86-64 Linux, Release)

Median of 5 runs after 1 warmup, compiled with `nifec --target linux-x64`; baseline commit `0328cf6`, measured with the same benchmark fixture and command.

| Case | Baseline | Current | Change | Binary bytes |
| --- | ---: | ---: | ---: | --- |
| `loop` | 39.162 ms | 19.872 ms | -49% | 1208 -> 936 |
| `fib` | 16.699 ms | 14.519 ms | -13% | 1208 -> 968 |
| `buffer` | 19.565 ms | 11.203 ms | -43% | 2064 -> 1632 |
| `json` | 197.927 ms | 64.660 ms | -67% | 12424 -> 6432 |
| `base64` | 354.518 ms | 127.788 ms | -64% | 7024 -> 4016 |
| `glob` | 545.586 ms | 497.182 ms | -9% | 3256 -> 3520 |
| `strlen` | 416.188 ms | 169.687 ms | -59% | 1320 -> 1168 |
| `cond` | 39.233 ms | 15.618 ms | -60% | 1288 -> 952 |
| `add` | 145.558 ms | 102.995 ms | -29% | 1256 -> 984 |
| `utf8` | 181.512 ms | 45.130 ms | -75% | 4008 -> 2528 |
| `divpow` | 222.818 ms | 29.306 ms | -87% | 1768 -> 1336 |
| `adler` | 119.776 ms | 49.020 ms | -59% | 2416 -> 1792 |
| `example-landscape` | 28.711 ms | 13.060 ms | -55% | 21400 -> 11064 |
| `example-terrain` | 35.613 ms | 25.907 ms | -27% | 14984 -> 9368 |
| `example-tone` | 5.036 ms | 3.205 ms | -36% | 6368 -> 3952 |

Implemented optimizations:

- `src/codegen/x64.*`: disp8 stack accesses, short `sub rsp` frames, compact immediate moves, immediate ALU/shift/imul instructions.
- `src/codegen/codegen.cpp`: pure/leaf operand fast paths, leaf compound assignments, pure call-argument direct placement, fused integer/boolean branch conditions, inline `Buffer.ReadByte`/`WriteByte`/`Read32`/`Write32`/`Length`/`Pointer`, literal `Str.Length`/`Str.ByteAt` folding, typed slot stores, immediate integer ALU/compare ops, power-of-two signed/unsigned division and modulo, and shared bounds-failure helper with Windows shadow space.
- `src/codegen/runtime_memory.cpp`: word-at-a-time `Str.Length` scanning.
- `src/frontend/lexer.*`, `src/frontend/ast.h`, `src/driver/driver.cpp`: zero-copy lexer input, reserved token/source buffers, cached qualified function names.
- `lib/`: arithmetic Base64/hex encoding, bufferized numeric parsing, prefix/suffix/trailing-star glob fast paths, UTF-8 ASCII fast path, direct Graphics/Image canvas loops and dimension caching, division-free audio sampling/volume/mix, conditional-subtract Adler-32, bitset/heap/sort/list shifts, hoisted checks.
- `tests/bench.py` and `tests/bench/`: reproducible benchmark harness; `tests/cases/pow2_div.nife`: edge cases for constant division/modulo.

## Next targets

- Replace per-buffer `mmap`/`munmap` with a small-buffer free-list allocator (requires a writable runtime data slot in ELF/PE emitters); it dominates allocation-heavy workloads such as `glob` and `Buffer.New` loops.
- Add magic-number strength reduction for non-power signed/unsigned constant division/modulo (`% 97`, `/ 100`).
- Optimize JSON validation to combine UTF-8 and syntax passes; add buffer overloads where APIs repeatedly copy strings.
- Optimize allocation-heavy repeated-call paths in `Text`, `Json` helpers, and renderer scratch buffers.
- Continue measuring with `tests/bench.py`, re-run CTest/libraries/packages, and publish each verified batch.

## Pass 2 results (small-buffer allocator and JSON validation)

Median of 5 runs after 1 warmup; `0328cf6` baseline, current `feature/library-catalog` with allocator. The 200k-allocation case is `tests/bench/alloc.nife`; its baseline is 937.109 ms.

| Case | Baseline | Current | Change |
| --- | ---: | ---: | ---: |
| `loop` | 39.162 ms | 19.707 ms | -50% |
| `fib` | 16.699 ms | 14.410 ms | -14% |
| `buffer` | 19.565 ms | 11.494 ms | -41% |
| `json` | 197.927 ms | 49.481 ms | -75% |
| `base64` | 354.518 ms | 129.256 ms | -64% |
| `glob` | 545.586 ms | 10.850 ms | -98% |
| `strlen` | 416.188 ms | 170.340 ms | -59% |
| `cond` | 39.233 ms | 14.096 ms | -64% |
| `add` | 145.558 ms | 103.964 ms | -29% |
| `utf8` | 181.512 ms | 40.719 ms | -78% |
| `divpow` | 222.818 ms | 29.513 ms | -87% |
| `adler` | 119.776 ms | 46.666 ms | -61% |
| `alloc` | 937.109 ms | 1.909 ms | -99.8% |
| `example-landscape` | 28.711 ms | 13.082 ms | -54% |
| `example-terrain` | 35.613 ms | 26.205 ms | -26% |
| `example-tone` | 5.036 ms | 3.120 ms | -38% |

Pass 2 changes:

- `src/machine/module.h`, `src/codegen/x64.*`, `src/codegen/codegen.cpp`, `src/binary/elf_emitter.cpp`, `src/binary/pe_emitter.cpp`: writable runtime data with PC-relative data fixups. Static/dynamic/shared ELF get a writable data segment/section; PE places the data in the existing writable `.idata` section so section-header layout stays bounded. `leaData` generates RIP-relative fixups.
- `src/codegen/runtime_memory.cpp`: 16-byte internal buffer header (capacity + visible length), free-list cache for buffers up to 64 KiB, cached buffers are zeroed before reuse, larger buffers are unmapped/freed immediately, and fresh OS pages stay lazily zeroed. `Buffer.New(0)`, negative sizes, allocation failures, and `Buffer.Drop(nullptr)` retain their prior behavior.
- `lib/Json.nife` validates UTF-8 bytes inside strings during the single syntax scan instead of a separate full-buffer pass.
- `lib/Csv.nife`, `lib/Url.nife`, `lib/Statistics.nife`: hoist output lengths, use shifts/masks for 4-byte alignment and mean/variance count.
- `tests/cases/buffer_alloc.nife`: allocator reuse, zero-fill, live-buffer isolation, and large-block release regression on Linux and Windows targets.
- `tests/bench/alloc.nife`: 200k small-buffer allocation benchmark.

Allocator design note: cached blocks are bounded per allocation size to the 64 KiB threshold, but a process retains some freed small blocks until exit. Shared-library builds guard the free list with a spinlock; executables use the unlockless path. Callers still must not share one Nife buffer across threads without external synchronization.

## Next targets (pass 3)

- Magic-number strength reduction for non-power signed/unsigned constant division/modulo (`% 97`, `/ 100`), with exhaustive edge tests.
- Optimize UTF-8/Text/JSON helper calls and avoid per-call pattern copies via buffer overloads (`Glob.MatchesBytes`, `Text.FindBytes`, etc.).
- Word-at-a-time `Str.Equal` and faster formatted integer output; more inline builtins (`Console`, `Bytes` loops) where measurement justifies.
- Review inline code size and ELF data-segment padding; improve binary size while preserving writable data isolation.

## Pass 3 results (magic-number division and allocator hardening)

Median of 5 runs after 1 warmup; baseline is `0328cf6`, current is pass 3. The new `magicdiv` fixture uses 5M iterations of signed `/ 97`, `% 97`, `/ 1000`, and `% 1000`; its baseline median was 119.177 ms with a 1352-byte binary.

| Case | Baseline | Current | Change |
| --- | ---: | ---: | ---: |
| `magicdiv` | 119.177 ms | 24.342 ms | -80% (binary 1352 -> 1160 bytes) |
| `loop` | 39.162 ms | 19.937 ms | -49% |
| `fib` | 16.699 ms | 14.421 ms | -14% |
| `buffer` | 19.565 ms | 11.212 ms | -43% |
| `json` | 197.927 ms | 49.467 ms | -75% |
| `base64` | 354.518 ms | 124.962 ms | -65% |
| `glob` | 545.586 ms | 11.064 ms | -98% |
| `strlen` | 416.188 ms | 170.389 ms | -59% |
| `cond` | 39.233 ms | 13.624 ms | -65% |
| `add` | 145.558 ms | 103.802 ms | -29% |
| `utf8` | 181.512 ms | 25.261 ms | -86% |
| `divpow` | 222.818 ms | 29.571 ms | -87% |
| `adler` | 119.776 ms | 48.166 ms | -60% |
| `alloc` | 937.109 ms | 2.028 ms | -99.8% |
| `example-landscape` | 28.711 ms | 13.004 ms | -55% |
| `example-terrain` | 35.613 ms | 26.213 ms | -26% |
| `example-tone` | 5.036 ms | 2.558 ms | -49% |

Pass 3 changes:

- `src/codegen/x64.{h,cpp}`: `mulR` and `xchgStore` encodings (32/64-bit multiply high, implicitly locked exchange).
- `src/codegen/codegen.cpp`: magic-number multiply/shift lowering for `i32`/`u32` constant division and modulo when the divisor is not a power of two; computes `((abs(n) * magic_hi) + abs(n)) >> shift` with sign restoration, plus remainder via multiply-subtract. Falls back to `idiv`/`div` for larger divisors or `i64`/`u64`.
- `src/codegen/runtime_memory.cpp`: fix free-list unlink to splice from the predecessor link instead of overwriting the head, so blocks before a matched non-head block stay cached; add a spinlock in runtime data (offset 8, alongside free-list head at offset 0) used only for `--shared` modules so concurrent native callers cannot corrupt the list. `emitMemory` receives the `shared` flag.
- `tests/cases/buffer_alloc.nife`: interleaved-size reuse regression (matches a non-head block, then checks the preceding cached block is still reusable).
- `tests/cases/magic_div.nife`: edge cases (`INT_MIN`, negative operands, unsigned top values, fallback divisor, compound `/=`/`%=`), plus 40k-iteration comparisons against 64-bit reference division for signed and unsigned 32-bit values.
- `tests/bench/magicdiv.nife` and `tests/bench.py`: reproducible magic-number division benchmark.
- `tests/engine.py`: added a shared allocator probe compiled for both targets and loaded via ctypes (Linux) or a native MinGW loader under Wine (Windows). It checks interleaved-size non-head reuse (which catches unlocking the wrong address after a free-list scan) and runs four concurrent callers of a `Buffer.New`/`Buffer.Drop`-heavy export.

## Next targets (pass 4)

- Word-at-a-time `Str.Equal`/`Str.NotEqual` while preserving page-boundary safety.
- Avoid full-string copies in `Text.StartsWith`/`EndsWith`/`Find` and library pattern matching by adding buffer/string slice helpers or runtime range compares.
- Optimize integer formatting (`runtime_io.cpp`) and `Console.WriteLine` output paths; consider buffering small writes.
- Further library hot paths: `Json` object key matching, `Csv`, `Url`, `Ppm` pixel loops, and renderer scratch allocations.
- Continue benchmark, test, package, review, and publish batches.

## Pass 4 results (JSON/PPM/Audio/integer formatting)

Median of 5 runs after 1 warmup; baseline is `0328cf6` (same machine), current is pass 4. New fixtures were compiled with the baseline compiler and its bundled libraries for baseline medians; existing fixture baselines are from the pass-1 baseline JSON. The `intfmt` sink runs discard stdout while formatting 180k numeric lines.

| Case | Baseline | Current | Change |
| --- | ---: | ---: | ---: |
| `loop` | 39.162 ms | 19.644 ms | -50% |
| `fib` | 16.699 ms | 14.445 ms | -13% |
| `buffer` | 19.565 ms | 11.298 ms | -42% |
| `json` | 197.927 ms | 30.765 ms | -84% |
| `base64` | 354.518 ms | 124.806 ms | -65% |
| `glob` | 545.586 ms | 9.850 ms | -98% |
| `strlen` | 416.188 ms | 169.707 ms | -59% |
| `cond` | 39.233 ms | 14.212 ms | -64% |
| `add` | 145.558 ms | 103.062 ms | -29% |
| `utf8` | 181.512 ms | 25.009 ms | -86% |
| `divpow` | 222.818 ms | 29.775 ms | -87% |
| `adler` | 119.776 ms | 44.791 ms | -63% |
| `alloc` | 937.109 ms | 2.026 ms | -99.8% |
| `magicdiv` | 119.177 ms | 24.297 ms | -80% |
| `ppm` | 27.437 ms | 11.502 ms | -58% |
| `audio` | 40.421 ms | 16.445 ms | -59% |
| `jsonlit` | 194.682 ms | 30.274 ms | -84% |
| `intfmt` | 100.555 ms | 47.930 ms | -52% |
| `example-landscape` | 28.711 ms | 13.104 ms | -54% |
| `example-terrain` | 35.613 ms | 25.891 ms | -27% |
| `example-tone` | 5.036 ms | 2.563 ms | -49% |

Pass 4 changes:

- `src/codegen/codegen.cpp`: `emitConditionJumpFalse`/`True` save and restore `nextSlot_` after `emitIntComparison`, so spilled comparisons reuse temporary slots instead of permanently growing function frames.
- `src/codegen/runtime_io.cpp`: decimal formatting replaces 64-bit `div` per digit with reciprocal `mulhi(n, 0xCCCCCCCCCCCCCCCD) >> 3` and multiply-subtract remainder for all integer widths. Numeric and bool `Console.WriteLine` format the newline in the same stack buffer and issue one `$Io.Stdout` call; string `WriteLine` keeps its two-write path.
- `lib/Json.nife`: `Space` scans runs of four spaces with `Buffer.Read32`; `true`/`false`/`null` compare bytes directly; `NumberEnd` inlines digit scans; `Value` fast-paths single-digit numbers followed by separators; `KeyMatches` compares ASCII source bytes directly before falling back to UTF-8/escape decoding. `json` fell from 49.467 ms in pass 3 to 30.765 ms.
- `lib/Ppm.nife`: decoding reads overlapping 32-bit words while at least four bytes remain, and encoding writes overlapping 32-bit RGB words with a three-byte tail path; byte order and header output are unchanged.
- `lib/Audio.nife`: `Volume` splits `percent` into `whole * 100 + frac` once, replacing per-sample 64-bit division with 64-bit multiply/add plus a 32-bit magic division by 100, preserving truncation and clamping.
- `lib/Image.nife`: `Resize` computes quotient/remainder coordinate steps once per axis and advances with one carry check instead of repeated subtraction, preventing large downscales from executing `sourceWidth` subtraction steps per output pixel; added `sourceHeight <= 0` guard.
- `tests/bench.py`: added `ppm`, `audio`, `jsonlit`, and stdout-sink `intfmt` fixtures; example runs now verify output artifact size and SHA-256 on every timed run.
- `tests/libraries/formats.nife`: invalid literal prefix cases. `tests/libraries/media.nife`: downscale coordinate mapping, single/odd-pixel PPM tails, and Audio `Volume` truncation/clamping at 33%, 133%, and `2147483647`. `tests/apps/pipe_fail.nife` and `applications.py`: closed-pipe failure checks for numeric/bool `WriteLine`.
- Verified old/new parity on 4,800 `Image.Resize` target sizes against a 64x48 gradient canvas, 16,008 formatted integer lines, `Audio.Volume` percents 0..300 plus `INT_MAX`, and 253 valid/invalid JSON documents.

## Next targets (pass 5)

- Page-safe word-at-a-time `Str.Equal`/`Str.NotEqual` with mismatch/length/empty tests and a `strcompare` fixture.
- Avoid per-call string copies in `Text.StartsWith`/`EndsWith`/`Find`, `Glob.Matches`, `Ini.Get`, and `Json.TryGet` via buffer overloads or runtime range helpers; add a lookup/text fixture.
- 64-bit magic division/modulo and reciprocal `Numbers.FormatI64` formatting.
- Reuse per-frame push/scratch buffers in `vulkan_scene`/`Vulkan.Frame`; evaluate buffered console output without breaking pipe-failure semantics.
- Continue benchmark, test, package, review, and publish batches.
