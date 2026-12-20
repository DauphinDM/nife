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

## Pass 5 results (64-bit magic division and word string operations)

Median of 5 runs after 1 warmup; baseline is `0328cf6`. Baseline medians for the new fixtures were measured with the baseline compiler and its bundled libraries.

| Case | Baseline | Current | Change |
| --- | ---: | ---: | ---: |
| `magicdiv64` | 118.527 ms | 23.046 ms | -81% (binary 1640 -> 1256 bytes) |
| `i64fmt` | 35.825 ms | 18.231 ms | -49% |
| `strcompare` | 37.907 ms | 14.114 ms | -63% (binary 1648 -> 1320 bytes) |
| `glob` | 545.586 ms | 7.655 ms | -99% (pass 4: 9.850 ms; word-copy `Str.ToBuffer`) |

Pass 5 changes:

- `src/codegen/codegen.cpp`: `magic64Divisor` and `emitDivModMagic64` extend constant `/` and `%` strength reduction to `i64`/`u64` when the divisor is not a power of two and fits `0x7fffffff_ffffffff`. Magic derivation uses a 64-iteration host restoring division (no 128-bit extension), and generated code uses `mul` high word plus `add`/`adc` carry and `shrd` to form the 65-bit sum shift; signed path normalizes magnitude and restores sign, remainder via 64-bit multiply-subtract.
- `src/codegen/x64.{h,cpp}`: `adcRr`, `shrdImm`, `cmpAlMem`, `cmpRrMem`, `incR`, `andEaxImm32`, `cmpEaxImm32`; short branch fixups (`jmpShortLabel`, `jccShortLabel`) with range validation; `Str.Equal`/`NotEqual` word loop is kept compact enough that `example-tone` stays at 4392 bytes (one-page text).
- `src/codegen/runtime_memory.cpp`: `Str.Equal`/`NotEqual` compares 8-byte words with a single combined mismatch-or-NUL branch and page-boundary checks per pointer, falling back to a byte loop on mismatch/NUL/boundary. `Str.ToBuffer` copies eight bytes at a time with a byte tail.
- `lib/Numbers.nife` benefits without source changes: `FormatI64` `/ 10` and `% 10` now lower to 64-bit magic multiply/shift, halving its benchmark time. (A deferred experiment with accumulator-form immediates was reverted after regressing `adler`; the page-check helper uses dedicated non-hot encodings only.)
- `tests/cases/magic_div.nife`: 64-bit edge values (`INT64_MIN`, `INT64_MAX`, `UINT64_MAX`, large divisors, fallback >`INT64_MAX`), precomputed independent quotient/remainder reference vectors across divisor classes including shift-63 magic and >`INT64_MAX` fallback divisors, recurrence identity checks, and compound `/=`/`%=`.
- `tests/cases/str_equal.nife`, `tests/cases/str_buffer.nife`: empty/short/long/UTF-8 string equality and `Str.ToBuffer` lengths 0/1/7/8/9/16/17/33 with source immutability.
- `tests/apps/str_compare.nife` and `tests/applications.py`: distinct pointer equal/mismatched argument strings at short and 256-byte lengths.
- `tests/run_tests.py`: deterministic Linux guard-page harness extracts the emitted `Str.Equal` helper from a compiled program and calls it on strings at every page offset 4080..4095 with the following page mapped `PROT_NONE`, covering same-word trailing bytes after the NUL and empty/nonempty comparisons across the boundary.
- `tests/bench/magicdiv64.nife`, `tests/bench/i64fmt.nife`, `tests/bench/strcompare.nife`; benchmark fixture list updated.

Verified baseline-vs-new parity on a mixed 27-divisor 64-bit stress program (edges, recurrence, compound ops), 91 randomized string-equality cases including UTF-8, the guard-page helper harness (offsets 4080..4095), and Windows execution under Wine.

## Next targets (pass 6)

- Zero-copy string entry points: runtime `Str.StartsWith`/`Str.EndsWith`/`Str.Find` builtins (or buffer range helpers) and `Text` wrappers; public `Glob.MatchesBytes`; JSON `TryGetValidBytes`/buffer-key lookup overloads; `Ini`/`Csv` buffer-key overloads.
- Base64/Hex decode single-pass nibble validation and CSV CountBytes without dummy buffer allocation; `Numbers.ParseI64` copy avoidance.
- Renderer scratch buffer reuse in `examples/vulkan_scene.nife` and `lib/Vulkan.nife` `Frame`.
- Continue measuring with repo benchmarks, re-run full tests and packaging, review and publish each verified batch.

## Pass 6 results (zero-copy string search and CSV counting)

Median of 5 runs after 1 warmup; baseline is `0328cf6` with its bundled libraries. Both new fixtures use existing public APIs in the baseline compiler; current output matches the baseline byte-for-byte on every run.

| Case | Baseline | Current | Change |
| --- | ---: | ---: | ---: |
| `text` | 3715.003 ms | 58.875 ms | -98% |
| `csv` | 1132.093 ms | 82.465 ms | -93% |

Pass 6 changes:

- `src/frontend/builtins.h`, `src/codegen/runtime_memory.cpp`: added zero-copy `Str.StartsWith`, `Str.EndsWith`, `Str.Find`, and `Buffer.Find` runtime builtins. `Str.Find` and `Buffer.Find` share a bounded byte-search loop over NUL-terminated parts; both preserve empty-pattern, negative-offset, offset-at-end, and no-underflow semantics; `Buffer.Find` uses the 16-byte buffer length header and scans arbitrary binary data (including embedded NUL bytes).
- `src/codegen/x64.{h,cpp}`: added `cmpClMem` (`cmp cl, [base+disp]`) used by the finder.
- `lib/Text.nife`: `StartsWith`/`EndsWith`/`IndexOf` delegate directly to `Str` builtins; `Find(in buffer, ...)` delegates to `Buffer.Find`, removing per-call `Str.ToBuffer` copies and the `MatchesAt` helper.
- `lib/Glob.nife`: split `Matches` into `MatchesBytes(in buffer pattern, in buffer text)` plus a string wrapper; buffer callers avoid both per-call copies while the string API is unchanged.
- `lib/Csv.nife`: `CountBytes` uses a dedicated count-only scan with the same quote/escape/line-break validation as `Parse`, eliminating the dummy `Buffer.New(0)` allocation and destination branch on every call.
- `lib/README.md`: documented the new string and buffer builtins plus `Glob.MatchesBytes` and allocation-free `Csv.CountBytes`.
- `tests/cases/str_builtins.nife`: edge, UTF-8, embedded-NUL buffer, offset, empty-pattern, and underflow/out-of-range tests for all four builtins on Linux and Windows.
- `tests/libraries/text.nife`: `Glob.MatchesBytes` empty/miss/match checks; existing `Text` tests exercise the wrappers.
- `tests/bench/text.nife`, `tests/bench/csv.nife`: reproducible fixtures added to `tests/bench.py`.

## Next targets (pass 7)

- Base64/Hex decode: validate and decode using one nibble/character classification pass; preserve destination-unchanged-on-invalid behavior; add a `codecdecode` fixture.
- JSON lookup: add `TryGetValidBytes`/buffer-key overloads avoiding whole-document revalidation and key conversion per call; add a `jsonlookup` fixture.
- Renderer scratch buffers: reuse per-frame push/matrix scratch in `examples/vulkan_scene.nife` and evaluate `Vulkan.Frame` scratch layout.
- Numbers.ParseI64/Ascii.EqualsIgnoreCase copy avoidance; investigate `Str.Find` word-skip acceleration for long texts.
- Continue measure, full tests, package, review, and publish batches.

## Pass 7 results (Base64 and Hex decoding)

Median of 5 runs after 1 warmup; baseline is `0328cf6` with its bundled libraries; outputs matched baseline byte-for-byte.

| Case | Baseline | Current | Change |
| --- | ---: | ---: | ---: |
| `base64` | 354.518 ms | 62.479 ms | -82% (pass 6: 125.821 ms) |
| `hex` | 221.150 ms | 59.646 ms | -73% |

Pass 7 changes:

- `lib/Base64.nife`: build a 64-byte encode table once per call and encode 3-byte groups using one `Buffer.Read32` plus one `Buffer.Write32` while at least four input bytes remain, keeping the byte-path tail for final groups/padding. `TryDecode` builds a 256-byte value+1 map once per call (zero means invalid, avoiding a clear pass), validates characters in one branch-light loop, and decodes complete 4-character groups directly into 3 bytes, with the original bit-accumulator loop only for the final padding partial group. Padding bit checks and destination-unchanged-on-invalid behavior are preserved.
- `lib/Hex.nife`: `TryDecode` uses the same zero-sentinel value+1 map for validation and decodes two mapped nibbles per output byte; uppercase/lowercase behavior and invalid-input/capacity checks are unchanged.
- `tests/bench/hex.nife` and `tests/bench.py`: Hex encode + 3 decodes fixture added; Base64 fixture timing improved from the same implementation.
- `tests/libraries/binary.nife`: roundtrip vectors for every length 0..12 on both codecs (covering grouped fast paths and remainder/padding tails), plus capacity-failure checks confirming the destination remains unchanged.
- Verified parity with randomized Base64/Hex valid and malformed inputs against the pass-6 library (destination bytes, return values, and checksums matched), plus both-target `tests/libraries/binary.nife`.

Note: the larger Base64/Hex lookup loops push the `base64` executable text past the 4 KiB static ELF page boundary, so its file size moves from 4392 to 8488 bytes due to the emitter's page-aligned writable-data segment. Improving static ELF data placement is a pass-8 target.

## Next targets (pass 8)

- Reduce static ELF binary padding: emit zero-initialized runtime data as a BSS/NOBITS tail instead of a separate page-padded file segment, or otherwise avoid doubling binaries when `.text` crosses 4 KiB; update emitter unit tests and docs.
- JSON lookup fast paths: add validated/buffer-key `TryGet` entry points and keep old `TryGet` rejection semantics; add a lookup fixture.
- Renderer per-frame scratch buffer reuse in `examples/vulkan_scene.nife` and evaluate `Vulkan.Frame` scratch layout.
- Base64 small-input table setup tradeoff and optional grouped Hex encoding; `Numbers.ParseI64`/`Ascii.EqualsIgnoreCase` copy avoidance.
- Continue measure, full tests, package, review, publish.

## Pass 8 results (static ELF NOBITS BSS runtime data)

Static ELF modules with zero-initialized runtime data (the allocator's free-list head and shared lock word) now emit a NOBITS `.bss` section in a separate RW LOAD segment (`p_offset = 0`, `p_filesz = 0`, `p_memsz = dataSize`) instead of padding the file to a page boundary and appending 16 zero bytes. Non-dynamic modules with any non-zero data byte retain the file-backed `.data` path, and dynamic/shared ELF and PE layouts are unchanged.

| Executable | Pass 7 bytes | Pass 8 bytes | Change |
| --- | ---: | ---: | ---: |
| `base64` | 8488 | 6280 | -2208 (-26%) |
| `hex` | 4392 | 3720 | -672 (-15%) |
| `example-tone` | 4392 | 4368 | -24 |

Pass 8 changes:

- `src/binary/elf_emitter.cpp`: detect all-zero static `module.data`, emit `.bss` (`SHT_NOBITS`) at the next page-aligned virtual offset without extending the file, and encode the RW LOAD program header with `p_filesz = 0` / `p_memsz = size`; patch data fixups against the BSS virtual address as before. Non-zero static data keeps the previous page-aligned file-backed `.data` segment.
- `tests/unit/binary_tests.cpp`: new `testElfZeroData` covers program/section counts, BSS LOAD fields, `.bss` section metadata, data-fixup displacement, and the non-zero `.data` fallback.
- Verified generated executables (`base64`, `hex`, `example-tone`) still execute with allocator state in BSS and produce expected outputs; runtime/native ELF loader accepts the BSS-only segment.

## Next targets (pass 9)

- JSON lookup fast paths: add buffer-key/validated `TryGet` APIs without weakening old `TryGet` rejection behavior, plus a lookup fixture and tests.
- Renderer per-frame scratch buffer reuse in `examples/vulkan_scene.nife`; evaluate `Vulkan.Frame` scratch layout.
- Optional Base64 small-input map setup strategy and grouped Hex encode; `Numbers.ParseI64`/`Ascii.EqualsIgnoreCase` copy avoidance.
- Continue benchmark, CTest, package, review, and publish each verified batch.

## Pass 9 results (incremental string search and JSON lookup)

`text` is the harness fixture (`400k Text prefix/suffix/find ops`); JSON lookup is a targeted repeat-lookup measurement on the same compiler/library comparing old `Json.TryGet` (full validation + key copy per call) with new `Json.TryGetValidBytes` on a 2 KB, 200-key object looking up the first key 10,000 times.

| Case | Pass 8 | Pass 9 | Change |
| --- | ---: | ---: | ---: |
| `text` | 58.875 ms | 33.882 ms | -42% (baseline `0328cf6`: 3715.003 ms, -99.1%) |
| 10k `Json.TryGet` → `TryGetValidBytes` | 98.76 ms | 0.76 ms | -99.2% |

Pass 9 changes:

- `src/codegen/runtime_memory.cpp`: `Str.Find` no longer scans text length or computes a last index; it advances a text cursor by `offset` while rejecting NUL before the offset (so negative/out-of-range offsets return `-1`), then compares the NUL-terminated pattern at successive cursor positions, returning the current byte index on match. `Str.EndsWith` now calls the word-at-a-time `$Str.Length` helper for suffix and text lengths and compares only the suffix bytes, with a proper frame/shadow-space save around calls. `stringFind` fuzz parity against the pass-8 library matched on 120 random ASCII/UTF-8/offset cases; `Str.StartsWith` remains the byte-prefix loop.
- `lib/Json.nife`: extracted robust `FindKey` helper; `TryGet` still validates the whole document and preserves unchanged outputs on failure; `TryGetBytes` validates source while accepting an `in buffer` key; `TryGetValidBytes` skips whole-document validation and key conversion for callers that already validated the source with `IsValidBytes`. All three decode escaped/UTF-8 keys identically via `KeyMatches`.
- `lib/README.md`: documented the new JSON lookup entry points.
- `tests/libraries/formats.nife`: buffer-key and validated lookup coverage including UTF-8 keys, failed lookups leaving outputs unchanged, and malformed source rejection through `TryGetBytes`.
- Verified `Str.Find`/`EndsWith` via `tests/cases/str_builtins.nife`, `tests/libraries/text.nife`, randomized old/new parity, and Windows execution under Wine.

## Next targets (pass 10)

- Renderer scratch buffer reuse: `examples/vulkan_scene.nife` per-frame `BuildPush`/matrix allocations and `lib/Vulkan.nife` `Frame` transient buffers.
- `Numbers.ParseI64`/`ParseI32` and `Ascii.EqualsIgnoreCase` copy avoidance / buffer overloads.
- Base64 small-input table setup tradeoff, grouped Hex encode, and revisit `lib/Base64.nife` code size.
- Continue measure, CTest, optional GPU, package, review, publish.

## Pass 10 results (word buffer compare and zero-copy ASCII-fold compare)

Median of 5 runs after 1 warmup; baseline is `0328cf6` with its bundled libraries, current is pass 10. Outputs matched baseline byte-for-byte.

| Case | Baseline | Current | Change |
| --- | ---: | ---: | ---: |
| `ascii` (100k 240-byte case-insensitive compares) | 1333.104 ms | 25.308 ms | -98% |
| `bytescompare` (100 1MB compares) | 442.292 ms | 9.317 ms | -98% |

Pass 10 changes:

- `src/frontend/builtins.h`, `src/codegen/runtime_memory.cpp`: added `Buffer.Compare` and `Str.EqualIgnoreCase` builtins. `Buffer.Compare` reads buffer length headers and compares 8-byte words with `cmp` against memory while both sides have at least eight bytes, then falls back to a byte loop for the tail or first differing word; byte ordering is unsigned and length ordering matches the old library. `Str.EqualIgnoreCase` copies both argument pointers before folding only `A`–`Z` to lowercase and comparing bytes until matching NUL; punctuation and non-ASCII bytes are untouched.
- `lib/Bytes.nife`: `Compare` delegates directly to `Buffer.Compare`.
- `lib/Ascii.nife`: `EqualsIgnoreCase` delegates to `Str.EqualIgnoreCase`, removing both `Str.ToBuffer` copies per call.
- `lib/README.md`: documented both builtins and updated `Ascii`/`Bytes` rows; `src/README.md` and `tests/README.md` updated.
- `tests/libraries/binary.nife`: `Bytes.Compare` short ordering/prefix/zero-byte cases plus >=8-byte word-loop cases for unequal first word, mismatch in a later word, unsigned high-bit ordering (127 vs 128), and 8-byte equal-prefix length mismatch; `tests/libraries/text.nife`: punctuation boundary cases (`[`/`{`, `_`/`?`, `@`/`` ` ``), case folding, and length mismatch checks.
- `tests/bench/ascii.nife`, `tests/bench/bytescompare.nife`, `tests/bench.py`: reproducible fixtures added.

## Next targets (pass 11)

- Renderer scratch buffer reuse in `examples/vulkan_scene.nife` (`BuildPush`/matrix scratch) and `lib/Vulkan.nife` `Frame` transient buffers.
- `Numbers.ParseI64`/`ParseI32` and `Path`/`Ini` copy avoidance or range helpers; consider `Str.Find` first-byte/word skip for long text.
- Optional `Bytes.Copy`/`Move` word-copy builtins and `Base64` small-input table setup strategy; grouped Hex encode.
- Continue measure, full tests, package, review, publish.

## Pass 11 results (renderer scratch reuse and embedded frame arena)

Pass 11 changes:

- `examples/vulkan_scene.nife`: `BuildPush` now writes projection, view, rotations, translation, and intermediate products into one 512-byte caller-owned scratch buffer using `WriteMultiplyInPlace` for non-overlapping intermediates, and copies the final `mvp`/`model` matrices into a reused 128-byte push-constant buffer. `RunTest` and `RunInteractive` allocate scratch and push buffers once before their frame loops instead of allocating ten 64-byte matrix buffers plus a 128-byte push buffer per frame. `RunTest` also verifies `WriteMultiplyInPlace` matches `WriteMultiply` byte-for-byte on a deterministic matrix pair.
- `lib/Vulkan.nife`: added `WriteMultiplyInPlace(ref data, outOffset, leftOffset, rightOffset)`; `Frame` now packs all transient Vulkan structures (`VkCommandBufferBeginInfo`, barriers, viewport, scissor, clear values, render-pass begin info, buffer copy regions, submit/present infos) into a 512-byte arena appended to the state buffer (`ArenaOffset = 768`, `StateBytes = 1280`) instead of allocating thirteen temporary buffers per offscreen frame (nineteen in swapchain mode). All fields Vulkan reads (including `pNext` links, counts, and pointers) are explicitly written each frame so arena reuse cannot leak stale values; present-related handles are 8-byte aligned.
- `lib/README.md`, `examples/README.md`: documented the arena reuse, `WriteMultiplyInPlace`, and loop-level buffer reuse.
- Verified `tests/vulkan.py --require-both` offscreen 3-frame color readback on Linux and Windows under Wine with lavapipe, plus the interactive SDL/Vulkan window test under Xvfb; default `libraries` and `integration` CTest suites passed.

## Next targets (pass 12)

- `Numbers.ParseI64`/`ParseI32` and `Path`/`Ini` copy avoidance or range helpers; `Str.Find` first-byte/word skip for long text.
- Optional `Bytes.Copy`/`Move` word-copy builtins and `Base64` small-input table setup strategy; grouped Hex encode.
- Investigate remaining library allocations in `Json` parsing/token building and `Url`/`Csv`/`Ini` hot paths.
- Continue benchmark, full tests, package, review, publish.

## Pass 12 results (word-copy Buffer.Copy and Buffer.Move)

`bytescopy` runs 30 rounds of a 1 MiB `Bytes.Copy` plus a 1 MiB overlapping `Bytes.Move`, median of 5 runs after 1 warmup; baseline is `0328cf6` with its bundled libraries. Outputs matched baseline byte-for-byte.

| Case | Baseline | Current | Change |
| --- | ---: | ---: | ---: |
| `bytescopy` (30x 1 MiB copy + 1 MiB move) | 223.546 ms | 7.489 ms | -97% |

Pass 12 changes:

- `src/frontend/builtins.h`, `src/codegen/runtime_memory.cpp`: added `Buffer.Copy(in source, start, ref dest, offset, count) -> bool` and `Buffer.Move(ref data, start, offset, count) -> bool`. Both sign-extend and validate all indices and both ranges before touching destination bytes, pack/unpack 8-byte words with byte tail loops, and return `false` unchanged on invalid input. `Buffer.Copy` reads its fifth argument from `[rsp+40]` on Windows x64 (caller stack slot after the 32-byte shadow space) and uses `R8` on System V. `Buffer.Move` chooses backward word/byte copy when `offset > start` so overlapping ranges behave like memmove, and skips copies when offset equals start.
- `lib/Bytes.nife`: `Copy` and `Move` delegate directly to the new builtins; `Slice` benefits automatically.
- `lib/README.md`, `src/README.md`, `README.md`, `tests/README.md`: documented the builtins, validation/overlap semantics, and fixture.
- `tests/libraries/binary.nife`: added 29-byte unaligned copy with sentinels, exhaustive 0..17-byte copy boundaries with reset destination, invalid copy leaving destination unchanged, 0..17-byte overlapping moves in both directions for shifts 1..3, and invalid/no-op move cases.
- `tests/bench/bytescopy.nife`, `tests/bench.py`: reproducible fixture.
- Verified randomized parity for 3,000 start/offset/count cases against naive loop reference on Linux and Windows under Wine (including negative and out-of-range inputs); `tests/libraries/binary.nife` passed on both targets.

## Next targets (pass 13)

- `Numbers.ParseI64`/`ParseI32` zero-copy parse path; `Base64`/`Hex` small-input decode without per-call 256-byte map allocation; grouped Hex encode.
- Investigate `Text.Replace` buffer copy reuse and `Path`/`Ini` string indexing costs; `Url` encode/decode table lookup or grouped writes.
- Evaluate optional `Buffer.Zero`/fill word helper for allocation/clear hot paths and image/PPM clears.
- Continue benchmark, full tests, package, review, publish.

## Pass 13 results (allocation-free Str.ParseI64)

`numberparse` calls `Numbers.ParseI64("-123456789012345", ref value)` 300,000 times; median of 5 runs after 1 warmup. Baseline is `0328cf6` with its bundled libraries. Outputs matched baseline byte-for-byte.

| Case | Baseline | Current | Change |
| --- | ---: | ---: | ---: |
| `numberparse` (300k decimal i64 parses) | 56.070 ms | 4.918 ms | -91% |

Pass 13 changes:

- `src/frontend/builtins.h`, `src/codegen/runtime_memory.cpp`: added `Str.ParseI64(str, ref i64) -> bool` runtime builtin. It scans the NUL-terminated string once without allocating, handles optional `+`/`-`, validates ASCII digits, accumulates the magnitude in negative `i64` form with the same overflow boundary rules as the library parser, writes the result pointer only on success, and returns `0` leaving the output slot unchanged on invalid input or overflow.
- `lib/Numbers.nife`: `ParseI64` now delegates to `Str.ParseI64(text, ref value)`; `ParseI32` keeps its range check over the shared parser.
- `tests/libraries/text.nife`: added `+9223372036854775807`, long-leading-zero `-0`, invalid signs/spaces/trailing-char cases with output-unchanged assertions.
- `lib/README.md`, `src/README.md`, `README.md`, `tests/README.md`: documented the new builtin and parse behavior.
- `tests/bench/numberparse.nife`, `tests/bench.py`: reproducible fixture.
- Verified 282 generated edge/random cases against a strict Python integer reference on Linux and Windows under Wine, including overflow boundaries, leading zeros, signs, whitespace, letters, UTF-8 bytes, and unchanged output on failure.

## Next targets (pass 14)

- `Base64`/`Hex` small-input decode without per-call 256-byte lookup-map allocation (hybrid arithmetic path), while keeping map fast path for large payloads.
- Investigate `Csv` count/field scan costs, `Text.Replace` buffer copy reuse, `Path`/`Ini` repeated string scans, and `Url` encode/decode writes.
- Evaluate SSE2/16-byte `Str.Length`/`Str.Equal` scanning (align-safe within pages) and optional `Buffer.Zero`/fill word helper.
- Continue benchmark, full tests, package, review, publish.

## Pass 14 results (hybrid small-input Base64/Hex decode)

`smalldecode` runs 200,000 rounds of decoding 4 Base64 characters (`Zm9v`, 3 bytes) and 8 Hex characters (`00112233`, 4 bytes) into fixed 4-byte buffers; median of 5 runs after 1 warmup. Baseline is `0328cf6` with its bundled libraries. Outputs matched baseline byte-for-byte.

| Case | Baseline | Current | Change |
| --- | ---: | ---: | ---: |
| `smalldecode` (200k small Base64+Hex decode pairs) | 31.749 ms | 13.262 ms | -58% |
| `base64` large fixture (encode + 3 decodes, 3-run check) | 354.52 ms (`0328cf6`) | 58.763 ms | -83% |
| `hex` large fixture (encode + 3 decodes, 3-run check) | 221.15 ms (`0328cf6`) | 53.250 ms | -76% |

Pass 14 changes:

- `lib/Base64.nife`: added `DecodeSmall`, used when input length is at most 64 characters. It validates padding bits and every character through `Digit` before writing, then decodes 4-character groups directly; no 256-byte lookup map is allocated or filled for short payloads. Larger inputs keep the existing lookup-map path after the same range checks.
- `lib/Hex.nife`: inputs up to 64 characters validate ASCII hex digits and decode pairs with direct arithmetic branches before writing, avoiding the 256-byte map allocation; longer inputs keep the lookup-map path.
- `lib/README.md`, `README.md`, `tests/README.md`: documented the small-input/large-input decode split and fixture.
- `tests/libraries/binary.nife`: added Base64/Hex roundtrips at 48/49-byte and 32/33-byte boundaries covering the 64-character split, plus invalid 66/68-character inputs that must leave the destination unchanged.
- `tests/bench/smalldecode.nife`, `tests/bench.py`: reproducible fixture for repeated small decodes.
- Verified `tests/libraries/binary.nife` on Linux and Windows under Wine; large Base64/Hex fixtures remained within improved/no-regression range (58.76 ms and 53.25 ms).

## Next targets (pass 15)

- Replace byte-copy loops in `Text.Trim`/`Text.Replace`, `Ini.GetBytes`, and `Wav` encode/decode with `Buffer.Copy` and measure a baseline-compatible fixture.
- Investigate `Csv` count/field scan costs and `Base64.Encode` small-input map setup.
- Evaluate SSE2/16-byte `Str.Length`/`Str.Equal` scanning (align-safe within pages) and optional `Buffer.Zero`/fill helper.
- Continue benchmark, full tests, package, review, publish.

## Pass 15 results (Buffer.Copy reuse in Text, Ini, and Wav)

Medians of 5 runs after 1 warmup; baseline is `0328cf6` with its bundled libraries. Outputs matched baseline byte-for-byte.

| Case | Baseline | Current | Change |
| --- | ---: | ---: | ---: |
| `textreplace` (20x 64 KiB buffer replacement) | 15.819 ms | 6.098 ms | -61% |
| `wav` (10x 256 KiB PCM encode + decode) | 19.909 ms | 3.213 ms | -84% |

Pass 15 changes:

- `lib/Wav.nife`: private payload copy now calls `Buffer.Copy` instead of a per-byte loop, accelerating both WAV `Encode` and `Decode` for large PCM.
- `lib/Text.nife`: `Trim` copies the remaining slice with `Buffer.Copy`, and `Replace` copies source segments and replacement inserts with `Buffer.Copy` instead of byte loops while preserving the precomputed-capacity/-1 semantics.
- `lib/Ini.nife`: `GetBytes` copies the selected value with `Buffer.Copy` after the existing bounds check.
- `lib/README.md`, `README.md`, `tests/README.md`: documented the reuse and new fixtures.
- `tests/libraries/media.nife`: added a 4096-byte 22050 Hz WAV roundtrip compared byte-for-byte via `Bytes.Compare`; `tests/libraries/formats.nife`: added a 36-byte `Ini.GetBytes` value test covering the word-copy path; `tests/libraries/text.nife`: added a 19-byte trimmed slice assertion and a full-output `Replace` assertion with 8-byte unmatched segments and an 8-byte replacement.
- `tests/bench/wav.nife`, `tests/bench/textreplace.nife`, `tests/bench.py`: reproducible baseline-compatible fixtures.
- Verified `text`/`formats`/`media` library tests on Linux and Windows under Wine.

## Next targets (pass 16)

- Investigate `Base64.Encode` small-input 64-byte map allocation; consider direct arithmetic path for short payloads.
- Optimize `Csv` count/field scans (reduce repeated bounds checks/scanning, maybe runtime helper or grouped checks).
- Evaluate SSE2 16-byte `Str.Length`/`Str.Equal` scanning with page-safe alignment and guard-page tests; compare against current 8-byte word loop.
- Continue benchmark, full tests, package, review, publish.

## Pass 16 results (small Base64 encode and Buffer.Find-based Text.Replace)

`smallencode` calls `Base64.Encode` 200,000 times on a 4-byte buffer; `textreplace` runs 20 replacements over a 64 KiB buffer with 16-byte matches every 1024 bytes. Medians of 5 runs after 1 warmup; baseline is `0328cf6` with its bundled libraries. Outputs matched baseline byte-for-byte.

| Case | Baseline | Current | Change |
| --- | ---: | ---: | ---: |
| `smallencode` (200k 4-byte Base64 encodes) | 1017.930 ms | 6.949 ms | -99% |
| `textreplace` (20x 64 KiB replacement) | 15.568 ms | 1.987 ms | -87% |
| `base64` large fixture (3-run check) | 354.52 ms (`0328cf6`) | 57.023 ms | -84% |

Pass 16 changes:

- `lib/Base64.nife`: added `EncodeSmall` for payloads up to 45 bytes. It fills 4-character groups directly with `Char` calls and handles 1/2-byte tails with `=` padding, avoiding allocating and filling the 64-byte encode map; larger payloads keep the lookup-map path. The large `base64` fixture improved slightly and did not regress.
- `lib/Text.nife`: `Replace` now locates matches with the zero-copy `Buffer.Find(in text, part, offset)` builtin instead of copying `part` into a buffer and scanning byte loops, while retaining the two-pass capacity check, empty-part rejection, unchanged-on-short-output behavior, and `Buffer.Copy` segment/insert copies.
- `lib/README.md`, `README.md`, `tests/README.md`: documented the small-encode path and `Text.Replace` scan change; fixture list updated.
- `tests/libraries/binary.nife`: added 45-byte and 46-byte Base64 roundtrips straddling the 45-byte encode threshold.
- `tests/bench/smallencode.nife`, `tests/bench.py`: reproducible fixture; `textreplace` fixture now measures the `Buffer.Find` path.
- Verified `binary` and `text` library tests on Linux and Windows under Wine.

## Next targets (pass 17)

- Optimize `Csv.CountBytes`/`FieldBytes` scan loops; evaluate a zero-copy `Buffer.Find`-style byte-class or delimiter scan helper.
- Evaluate SSE2 16-byte `Str.Length` and page-safe `Str.Equal` scanning, updating guard-page coverage.
- Investigate `Base64.Encode`/`TryDecode` medium-input overhead, `Url` encode/decode loops, and `Graphics.SetPixel` per-pixel validation in examples.
- Continue benchmark, full tests, package, review, publish.

## Pass 17 results (SSE2 aligned-block Str.Length)

`strlen` loops over a 72-byte string 20,000,000 times; median of 5 runs after 1 warmup. Baseline is `0328cf6` with its bundled libraries. Outputs matched baseline byte-for-byte.

| Case | Baseline | Pass 16 | Current (Pass 17) | vs baseline |
| --- | ---: | ---: | ---: | ---: |
| `strlen` (20M `Str.Length` calls) | 417.625 ms | 170.000 ms | 89.044 ms | -79% |

Pass 17 changes:

- `src/codegen/x64.h`, `src/codegen/x64.cpp`: added SSE2 encoding helpers `movdqaXmmLoad`, `pxorXmm`, `pcmpeqbXmm`, `pmovmskb`, and 32-bit `bsfRr` (with REX handling for high registers).
- `src/codegen/runtime_memory.cpp`: rewrote the non-`ByteAt` `Str.Length` runtime helper. It aligns the input pointer down to a 16-byte block, computes the byte offset, loads one aligned block with `movdqa`, compares against zero with `pcmpeqb`, extracts the NUL mask with `pmovmskb`, shifts out bytes before the input offset with `shr cl`, and returns the first set bit via `bsf` (length is the bit index in the first block). If no NUL is in the first block, it advances 16-byte blocks and returns `(block + bit_index) - start`; aligned block loads stay within a page so no byte alignment loop or page-crossing overread is possible.
- `tests/run_tests.py`: added `check_str_length_page_guard`, which extracts the emitted `Str.Length` helper signature from a compiled ELF, calls it from an executable mmap, and checks strings at page offsets 4080..4095 ending before a `PROT_NONE` guard page, cross-block strings (start 4065 length 15 with NUL at the next 16-byte block; start 4000 length 95 ending at 4095), and a NUL byte before the start offset.
- `README.md`, `src/README.md`, `tests/README.md`: documented SSE2 length scans and guard-page coverage.
- Verified `str_builtins` and the full Linux case/guard suite (`run_tests.py --no-windows`: 85 passed, 0 failed) on the rebuilt compiler, plus `str_builtins` Windows execution under Wine; `strlen` measured 89.04 ms (vs 170.00 ms previous, 417.63 ms baseline).

## Next targets (pass 18)

- Extend page-safe SSE2 to `Str.Equal`/`Buffer.Compare` (16-byte compare with NUL/equality masks) and update guard-page checks.
- Optimize `Csv.CountBytes`/`FieldBytes` scanning; consider grouped byte checks or a reusable delimiter-scan helper.
- Explore `Base64.Encode` medium sizes, `Url` loops, and `Graphics.SetPixel` per-pixel validation overhead in examples.
- Continue benchmark, full tests, package, review, publish.

## Pass 18 results (SSE2 page-safe Str.Equal)

`strcompare` runs 200,000 iterations, each with one 256-byte `Str.Equal` (`a == b`) and one `Str.NotEqual` (`a != c`) comparison (400,000 comparisons total; the fixture's 600,000 output is a weighted hits score, not a comparison count); median of 5 runs after 1 warmup. Baseline is `0328cf6` with its bundled libraries. Outputs matched baseline byte-for-byte.

| Case | Baseline | Pass 17 | Current (Pass 18) | vs baseline |
| --- | ---: | ---: | ---: | ---: |
| `strcompare` (200k `==` + 200k `!=` long string checks) | 38.416 ms | 14.787 ms | 9.095 ms | -76% |

Pass 18 changes:

- `src/codegen/x64.h`, `src/codegen/x64.cpp`: added `movdquXmmLoad` (via `modrmMem` for SIB/displacement handling) and reg-reg `movdqaXmm`.
- `src/codegen/runtime_memory.cpp`: rewrote `compareStrings` (`Str.Equal`/`Str.NotEqual`). While both pointers are at page offsets <= 4080, it loads 16 bytes from each with `movdqu`, compares with `pcmpeqb`/`pmovmskb`, checks `0xFFFF`, and checks for a NUL in an equal block with a zero-mask `pcmpeqb` before advancing 16 bytes. Any differing block or pointer near a page boundary falls back to the byte loop; equal/NUL termination sets ZF=1 for the shared `setcc` return.
- `tests/run_tests.py`: updated the guard-page helper extraction for the new SSE2 `Str.Equal` signature/terminator and added guard-safe multi-block equal/mismatch cases (95-byte string ending at page offset 4095), an unaligned block-ending NUL case (start 4065), and a same-block NUL-before-tail case.
- `README.md`, `src/README.md`: documented SSE2 equality scanning and page safety.
- Verified Linux `run_tests.py --no-windows` (85 passed, 0 failed) and Windows `str_builtins`/`str_equal` under Wine; `strcompare` measured 9.10 ms (vs 14.79 ms pass 17, 38.42 ms baseline).

## Next targets (pass 19)

- Optimize `Csv.CountBytes`/`FieldBytes` scanning (grouped byte checks or a reusable delimiter helper); examine `Json` literal/Space word checks.
- Explore SSE2 `Str.Find`/first-byte scanning and page-safe SSE2 `Buffer.Compare` for large buffers.
- Investigate `Graphics.SetPixel` validation overhead in example loops and `Console` integer formatting throughput.
- Continue benchmark, full tests, package, review, publish.

## Pass 19 results (grouped large codec decode and JSON word literals)

Medians of 5 runs after 1 warmup; baseline is `0328cf6` with its bundled libraries. Outputs matched baseline byte-for-byte.

| Case | Baseline | Current | Change |
| --- | ---: | ---: | ---: |
| `base64` (3 MiB encode + 3 decodes, grouped map path) | 355.917 ms | 47.776 ms | -87% |
| `hex` (2 MiB encode + 3 decodes, grouped map path) | 221.479 ms | 40.376 ms | -82% |
| `jsonlit` (100k true/null literals x20 validation) | 194.281 ms | 28.464 ms | -85% |

Pass 19 changes:

- `lib/Base64.nife`: large `TryDecode` inputs (over 64 characters) now read 4 input characters with `Buffer.Read32` in both the validation pass and the 4-character decode loop, extracting masked bytes before map lookups; tail length/padding handling and pre-write validation remain unchanged.
- `lib/Hex.nife`: large `TryDecode` inputs now validate 4 characters per 32-bit read and decode 8 characters (two 32-bit reads) into one 4-byte `Buffer.Write32`, with the existing pair loop handling the tail; destination-unchanged-on-failure is preserved by the full validation pass.
- `lib/Json.nife`: `Value` matches `true`/`null` with one 32-bit read and `false` with one 32-bit read of `"alse"` plus the final byte, replacing per-byte bounds-checked comparisons while preserving short-input rejection. The `jsonlit` fixture exercises true/null; the false-literal branch is covered by the valid mixed-value document in `tests/libraries/formats.nife`.
- `lib/README.md`, `README.md`, `tests/README.md`: documented grouped decode reads and word-wise literal validation.
- `tests/libraries/binary.nife`: added an 80-character map-path Hex input with an invalid character inside an early 4-byte group into a 40-byte destination that satisfies the capacity guard, verifying grouped validation rejection and unchanged destination.
- Verified `binary` and `formats` library tests on Linux and Windows under Wine.

## Next targets (pass 20)

- Optimize `Csv.CountBytes`/`FieldBytes` scan loops (grouped byte checks or reusable buffer scanning).
- Investigate SSE2 `Str.Find`/first-byte scanning and `Buffer.Compare` for large buffers.
- Reduce `Graphics.SetPixel` validation overhead in example loops; investigate console integer formatting throughput.
- Continue benchmark, full tests, package, review, publish.

## Pass 20 results (UTF-8 ASCII fast path, unrolled Adler-32, Graphics hot paths)

Medians of 5 runs after 1 warmup; baseline is `0328cf6` with its bundled libraries. Outputs matched baseline byte-for-byte, including the `landscape` example BMP SHA-256.

| Case | Baseline | Current | Change |
| --- | ---: | ---: | ---: |
| `utf8` (5x 4MB ASCII validation) | 182.383 ms | 12.973 ms | -93% |
| `adler` (4x 4MB Adler-32) | 119.978 ms | 33.077 ms | -72% |
| `example-landscape` | 29.256 ms | 10.897 ms | -63% |

Pass 20 changes:

- `lib/Utf8.nife`: `Validate` and `Count` now scan 8-byte blocks using two `Buffer.Read32` reads and `(word & 0x7F7F7F7F) == word`; any block containing a high-bit byte breaks to the existing scalar/UTF-8 decoder, preserving rejection of invalid sequences and exact code-point counts.
- `lib/Checksum.nife`: `Adler32` processes four bytes per iteration from one 32-bit read, applying the same per-byte 65521 modular reduction, with a byte tail for the remainder.
- `lib/Graphics.nife`: `GetPixel`/`SetPixel` inline the canvas-header validation (removing `Offset`/`PixelCount` helper calls), and `Line` adds direct vertical column-write and horizontal span-write fast paths with clipping before the general DDA `/ length` loop.
- `tests/libraries/text.nife`: added 17-byte ASCII `Utf8.Validate`/`Count` checks before and after corrupting a byte to high-bit invalid.
- `lib/README.md`, `README.md`, `tests/README.md`: documented ASCII fast paths, Adler chunking, and `Graphics` fast paths.
- Verified `text`, `binary`, and `graphics` tests on Linux and Windows under Wine; the example artifact hash matched expected.

## Next targets (pass 21)

- Optimize `Csv.CountBytes`/`FieldBytes` scanning; evaluate grouped reads or a reusable buffer delimiter helper.
- Investigate SSE2 `Str.Find`/first-byte scanning and `Buffer.Compare` for large buffers; consider faster `Console` integer formatting.
- Investigate `Text.Trim` word skip, `Path` string index rescans, and `Color`/`Ppm` hot loops.
- Continue benchmark, full tests, package, review, publish.

## Pass 21 results (SSE2 first-byte scanning for Str.Find and Buffer.Find)

Medians of 5 runs after 1 warmup; baseline is `0328cf6` with its bundled libraries. Outputs matched baseline byte-for-byte.

| Case | Baseline | Current | Change |
| --- | ---: | ---: | ---: |
| `text` (400k prefix/suffix/find ops) | 3728.319 ms | 8.394 ms | -99.8% |
| `textreplace` (20x 64 KiB replacement) | 15.606 ms | 0.717 ms | -95% |

Pass 21 changes:

- `src/codegen/x64.h`, `src/codegen/x64.cpp`: added `movdXmm` (`movd xmm, r32`) and `pshufdXmm` helpers for broadcasting a byte into an XMM register.
- `src/codegen/runtime_memory.cpp`: rewrote `findSearch` (used by `Buffer.Find`) to broadcast the first pattern byte into `xmm2` and scan 16 bytes at a time with `movdqu`/`pcmpeqb`/`pmovmskb`/`bsf`, only when 16 candidate positions fit inside the buffer bound (`last - pos >= 15`), with a scalar tail and full-pattern verification. Rewrote `stringFind` (`Str.Find`) to validate the offset with its existing NUL-aware advance loop, handle empty patterns, then align the cursor down to a 16-byte block and compare both first-byte and NUL masks with `pcmpeqb`/`pmovmskb`, masking pre-offset bytes with `shr cl`; matches before the first NUL go to full-pattern verification, while a NUL before any match returns `-1`. All SSE loads are aligned to 16 bytes in `Str.Find` and strictly within buffer length in `Buffer.Find`.
- `tests/cases/str_builtins.nife`: added 16-byte-block-boundary `Str.Find`/`Buffer.Find` cases (match at 32, offset 33, pattern `"DLE0"` crossing into the following bytes, empty pattern at end, long unmatched pattern).
- `tests/run_tests.py`: added `check_find_page_guard`, extracting the emitted `Str.Find` and `Buffer.Find` helpers (prologue signature, distinct length/string load opcodes, terminator marker) and calling them from executable mmaps. It checks `Str.Find` on page offsets 4080..4095 ending at a `PROT_NONE` page, 95-byte multi-block strings, bytes after NUL containing the pattern byte, invalid/negative offsets and empty patterns; and checks `Buffer.Find` with fake length headers and data ending at the page boundary for sizes 1..64 and pattern lengths 1..17, including last-valid-start, missing-pattern, empty-pattern, negative and overlength offsets.
- `tests/cases/find_oracle.nife`: committed deterministic 400-iteration randomized oracle comparing `Buffer.Find` against a naive byte search across lengths 0..96, negative/overlength offsets, and pattern lengths 0..17 (including buffer NUL bytes), plus direct `Str.Find` literal comparisons against the same reference.
- `lib/README.md`, `README.md`, `src/README.md`, `tests/README.md`: documented SSE2 first-byte scanning and page/bounds safety.
- Verified the committed Find oracle, `str_builtins`, and the Linux guard-page suite (`run_tests.py --no-windows`: 86 passed, 0 failed) on Linux and Windows/Wine; `text` measured 8.39 ms and `textreplace` 0.72 ms.

## Next targets (pass 22)

- Optimize `Csv.CountBytes`/`FieldBytes` scanning; examine word-wise field skipping or a reusable delimiter scan helper.
- Consider SSE2 `Buffer.Compare` for large buffers and `Str.EqualIgnoreCase` case-folding scans.
- Investigate `Console` integer formatting throughput and `Noise`/`Matrix` helper call overhead in examples.
- Continue benchmark, full tests, package, review, publish.

## Pass 22 results (inlined Noise and Color blending)

Median of 5 runs after 1 warmup; baseline is `0328cf6` with its bundled libraries. The `terrain` example PPM SHA-256 matched baseline exactly.

| Case | Baseline | Current | Change |
| --- | ---: | ---: | ---: |
| `example-terrain` | 36.445 ms | 18.340 ms | -50% |

Pass 22 changes:

- `lib/Noise.nife`: `Value2D` now inlines `Floor` and `Smooth`, shares the x/y lattice offset multiplications between corner keys, and hashes all four corners inline instead of calling the private `Lattice` helper four times; removed the now-unused private helpers. The hash arithmetic, coordinate offsets, division by 2^53, and interpolation order are unchanged.
- `lib/Color.nife`: `Blend` inlines the clamped alpha and background/foreground channel extraction, computes each channel with the same `(a*(255-t) + b*t + 127)/255` formula, and packs the result directly instead of calling `Clamp`/`Channel`/`Rgb`/`Red`/`Green`/`Blue`.
- `lib/README.md`, `README.md`: documented inlined noise/blend paths and updated the terrain benchmark.
- Verified `math`, `geometry`, and `media` library tests on Linux and Windows under Wine; the terrain output hash matched expected.

## Next targets (pass 23)

- Optimize `Csv.CountBytes`/`FieldBytes` scan loops; prototype word/byte-class scanning against the 200k count+field fixture.
- Consider SSE2 `Buffer.Compare` and `Str.EqualIgnoreCase`; investigate remaining `Base64.Encode` large-path costs and `Console` integer formatting.
- Explore `Ini`/`Url`/`Path` hot loops and more `Noise`/`Matrix` reductions in examples.
- Continue benchmark, full tests, package, review, publish.

## Pass 23 results (split CSV quoted/unquoted scan loops)

Median of 5 runs after 1 warmup; baseline is `0328cf6` with its bundled libraries. Outputs matched baseline byte-for-byte.

| Case | Baseline | Current | Change |
| --- | ---: | ---: | ---: |
| `csv` (200k count + field calls on a 56-byte row) | 1130.065 ms | 66.746 ms | -94% |

Pass 23 changes:

- `lib/Csv.nife`: split `Parse` and `CountBytes` into dedicated quoted-field and unquoted-field inner loops instead of checking the `quoted` state on every byte; preserved doubled-quote unescaping, validation order/errors, field count overflow checks, destination capacity checks, and empty/trailing field behavior.
- `lib/README.md`, `README.md`: documented the split scan loops and updated the CSV benchmark.
- Verified `formats` and `binary` library tests on Linux and Windows under Wine.

## Next targets (pass 24)

- Investigate grouped 32-bit scanning for `Csv` quoted/unquoted loops and remaining `Buffer.Find`/`Json` scan hot paths.
- Consider page-safe SSE2 `Str.EqualIgnoreCase` and `Buffer.Compare`; evaluate `Console` integer formatting throughput.
- Explore `Text.Trim` whitespace scanning and `Url` encode/decode write loops.
- Continue benchmark, full tests, package, review, publish.

## Pass 24 results (chunked deferred-modulo Adler-32)

Median of 5 runs after 1 warmup; baseline is `0328cf6` with its bundled libraries. Outputs matched baseline byte-for-byte.

| Case | Baseline | Current | Change |
| --- | ---: | ---: | ---: |
| `adler` (4x 4MB Adler-32) | 121.056 ms | 19.423 ms | -84% |

Pass 24 changes:

- `lib/Checksum.nife`: `Adler32` now processes full 4096-byte chunks with 8-byte unrolled reads, accumulating `a`/`b` without per-byte modular branches (bounded to stay below 2^32), then reduces both modulo 65521 once per 4096-byte chunk; the final chunk/tail uses the original byte-wise reduction. Empty and short inputs keep exact prior results.
- `tests/libraries/binary.nife`: added boundary checks at 4095, 4096, 4097, 8191, 8192, 8193, and 16384 bytes against reference checksums, covering chunk/tail transitions and multi-chunk reduction.
- `lib/README.md`, `README.md`: documented deferred modulo/chunk sizes and updated the Adler-32 benchmark.
- Verified `binary` tests on Linux and Windows under Wine; `adler` 121.06 → 19.42 ms.

## Next targets (pass 25)

- Add page-safe SSE2 ASCII case-fold comparison for `Ascii.EqualsIgnoreCase` (prototype measured `ascii` ~28.4 → ~4.0 ms).
- Add guard-page/oracle tests for SSE2 case-fold comparison.
- Consider grouped 32-bit CSV scanning and remaining `Console`/`Json` hot paths.
- Continue benchmark, full tests, package, review, publish.

## Pass 25 results (SSE2 ASCII case-fold comparison)

Median of 5 runs after 1 warmup; baseline is `0328cf6` with its bundled libraries. Outputs matched baseline byte-for-byte.

| Case | Baseline | Current | Change |
| --- | ---: | ---: | ---: |
| `ascii` (100k 240-byte `Ascii.EqualsIgnoreCase` compares) | 1364.441 ms | 3.908 ms | -99.7% |

Pass 25 changes:

- `src/codegen/x64.h`, `src/codegen/x64.cpp`: added SSE2 helpers `pandXmm`, `paddbXmm`, and `pcmpgtbXmm`.
- `src/codegen/runtime_memory.cpp`: rewrote `equalIgnoreCase` (`Str.EqualIgnoreCase`, used by `Ascii.EqualsIgnoreCase`). While both string pointers are at page offsets <= 4080, it loads 16 bytes from each with `movdqu` and folds only bytes in signed range 65..90 using two `pcmpgtb` masks, `pand`, and `paddb` with `0x20202020`; it then compares with `pcmpeqb`/`pmovmskb` and checks NUL via a zero-mask `pcmpeqb`. Any differing block or near-page pointer falls back to the scalar ASCII fold/byte loop, preserving exact non-ASCII and punctuation byte comparisons.
- `tests/run_tests.py`: added `check_casefold_page_guard`, extracting the emitted `Str.EqualIgnoreCase` helper and calling it from an executable mmap. It tests page offsets 4080..4095 against a `PROT_NONE` next page, multi-block full-alphabet mixed-case/non-ASCII strings, NUL-before-garbage tails, all 255 byte values paired with `value ^ 0x20` (verifying only ASCII letters fold), and a deterministic 1000-iteration LCG oracle against Python ASCII-folding semantics with random case flips across all letters.
- `README.md`, `src/README.md`, `tests/README.md`, `lib/README.md`: documented SSE2 case-fold scanning, guard-page/oracle coverage, and updated the benchmark.
- Verified `text` library tests on Linux and Windows/Wine; `run_tests.py --no-windows`: 88 passed, 0 failed; `ascii` 1364.44 → 3.91 ms.

## Next targets (pass 26)

- Investigate grouped 32-bit CSV scanning and remaining `Json` parsing/validation hot paths.
- Consider page-safe SSE2 `Buffer.Compare` and `Str.ToBuffer`/`Buffer.Copy` or library copy-loop audits.
- Evaluate `Console` integer formatting throughput and remaining `Noise`/`Matrix` example overhead.
- Continue benchmark, full tests, package, review, publish.

## Pass 26 results (16-byte UTF-8 ASCII fast path and word-packed Audio)

Medians of 5 runs after 1 warmup; baseline is `0328cf6` with its bundled libraries. Outputs matched baseline byte-for-byte.

| Case | Baseline | Current | Change |
| --- | ---: | ---: | ---: |
| `utf8` (5x 4MB ASCII validation) | 184.944 ms | 12.825 ms | -93% |
| `audio` (Audio Square/Volume/Mix/GetSample rounds) | 41.203 ms | 11.264 ms | -73% |

Pass 26 changes:

- `lib/Utf8.nife`: `Validate` and `Count` now scan 16-byte all-ASCII blocks with four `Buffer.Read32` checks (`word & 0x7F7F7F7F == word`), then the existing 8-byte block check, before scalar decoding; loop bounds use wrapping-safe `size - offset >= 16`/`>= 8`.
- `lib/Audio.nife`: `Volume` and `Mix` process two 16-bit samples per `Buffer.Read32`/`Buffer.Write32` with a single-sample tail loop, preserving clamping and rounding formulas; `Square` unrolls two samples and writes them packed into one 32-bit word, with an odd-sample tail; loop bounds use wrapping-safe `bytes - pos >= 4`.
- `tests/libraries/text.nife`: added 16-byte ASCII boundary checks and corrupted-byte rejection. `tests/libraries/media.nife`: added odd-sample-count (9 samples) `Square`, `Volume`, and `Mix` tail checks.
- `lib/README.md`, `README.md`: documented 16-byte UTF-8 fast path, word-packed audio paths, and updated benchmark rows.
- Verified `text` and `media` library tests on Linux and Windows under Wine.

## Next targets (pass 27)

- Add SSE2 16-byte `Buffer.Compare` fast path (prototype measured `bytescompare` ~9.70 → ~8.07 ms) with page/bounds-safe tail handling.
- Investigate `Json` validation/number loops, `Console` buffering/syscall tradeoffs, and `Str.Length` 32-byte block unrolling.
- Continue benchmark, full tests, package, review, publish.

## Pass 27 results (SSE2 16-byte Buffer.Compare/Copy/Move)

Medians of 5 runs after 1 warmup; baseline is `0328cf6` with its bundled libraries. Outputs matched baseline byte-for-byte.

| Case | Baseline | Current | Change |
| --- | ---: | ---: | ---: |
| `bytescompare` (100 1MB buffer comparisons) | 458.567 ms | 8.295 ms | -98.2% |
| `bytescopy` (30x 1 MiB copy + 1 MiB overlapping move) | 237.329 ms | 5.055 ms | -97.9% |

Pass 27 changes:

- `src/codegen/x64.h`, `src/codegen/x64.cpp`: added `movdquXmmStore` (`F3 0F 7F /r` unaligned 16-byte XMM store).
- `src/codegen/runtime_memory.cpp`: `bufferCompare` scans 16-byte blocks with `movdqu` loads, `pcmpeqb`, `pmovmskb`, and `cmp 0xFFFF` before the existing 8-byte word and byte tails. `bufferCopy`, `bufferMove` forward, and `bufferMove` backward copy add 16-byte `movdqu` load/store loops ahead of the existing 8-byte word and byte tails; validation, invalid-range no-write contracts, Windows fifth-argument stack read, and overlap direction selection are unchanged.
- `tests/libraries/binary.nife`: added `ComparePattern`/`CompareLengths` (sizes 0–65, equal, last-byte and offset-16 differences in both directions with unsigned expected signs), `CompareLengthsPair`/`ComparePrefixes` (unequal lengths around the 16/32/64-byte boundaries in both orders), `CopyPattern`/`CopyLengths` (sizes 0–65 with unaligned source/destination offsets), `CopyExactSize`/`CopyExactBounds` (source/destination ranges ending exactly at buffer bounds), and `MovePattern`/`MoveLengths`/`MoveExactPattern`/`MoveExactBounds` (sizes 0–65 in forward-overlap, backward-overlap, disjoint, and exact-bound directions).
- `README.md`, `src/README.md`, `lib/README.md`, `tests/README.md`: documented the 16-byte SSE2 buffer loops and updated the comparisons/copy benchmarks.
- Verified `binary` library tests on Linux and Windows under Wine; `bytescompare` 458.57 → 8.30 ms, `bytescopy` 237.33 → 5.06 ms.

## Next targets (pass 28)

- Prototype grouped 32-bit `Hex.Encode` with a 16-entry nibble map and two `Buffer.Write32` stores per 4 input bytes (`hex` ~42.8 → ~35.6 ms, custom `hexencode` ~32.5 → ~20.7 ms; `formats` tests passed).
- Prototype 16-space skipping in `Json.Space` with overflow-safe `n - i` bounds (`json` ~31.3 → ~29.4 ms; `formats` tests passed).
- Review scout findings for remaining library/runtime hot loops; continue benchmark, full tests, package, review, publish.

## Pass 28 results (grouped codecs, JSON space runs, single-division formatting)

Medians of 5 runs after 1 warmup; baseline is `0328cf6` with its bundled libraries. Outputs matched baseline byte-for-byte.

| Case | Baseline | Current | Change |
| --- | ---: | ---: | ---: |
| `json` (5x JSON array validation) | 200.728 ms | 29.082 ms | -85.5% |
| `jsonlit` (JSON literal validation) | 198.038 ms | 27.721 ms | -86.0% |
| `base64` (Base64 encode + 3 decodes of 3MB) | 359.576 ms | 44.035 ms | -87.8% |
| `hex` (Hex encode + 3 decodes of 2MB) | 225.397 ms | 35.073 ms | -84.4% |
| `i64fmt` (200k `Numbers.FormatI64` calls) | 36.609 ms | 15.769 ms | -56.9% |

Pass 28 changes:

- `lib/Hex.nife`: `Encode` keeps the direct nibble branch loop for payloads under 32 bytes; larger payloads build a 16-entry nibble map and encode 4 input bytes per loop with two `Buffer.Write32` stores (8 hex characters) plus a byte tail. `TryDecode` large path validates 8 characters per loop with two 32-bit reads before the existing 8-character-to-4-byte decode loop; validation and decode loop bounds use `length - i` to avoid wrapping.
- `lib/Base64.nife`: `Encode` large path unrolls two 3-byte groups per loop via two 32-bit loads at `i`/`i+3` and two `Buffer.Write32` stores, with overflow-safe `length - i >= 7` bounds; `TryDecode` large path validates 8 characters per loop and decodes nonfinal 4-character groups with one overlapping `Buffer.Write32` (masking each byte lane) before the scalar final group and partial tail, preserving no-write-on-invalid validation order and exact destination bounds.
- `lib/Json.nife`: `Space` advances 16 spaces per iteration when four 32-bit words equal `0x20202020`, then 4 spaces, then 1 whitespace byte, using `n - i` bounds.
- `lib/Numbers.nife`: `FormatI64` computes `q = remaining / 10` once and derives the digit from `remaining - q * 10`, removing the duplicate modulo division per digit.
- `tests/libraries/binary.nife`: added `CodecRoundtripSize`/`CodecSizes` Base64 and Hex roundtrips for every size 0–130 (exact-capacity destinations). `tests/libraries/formats.nife`: added JSON whitespace checks for 15/16/17-space runs, leading/trailing runs, mixed tabs/CR/LF, and invalid spaced input.
- `README.md`, `lib/README.md`, `tests/README.md`: documented grouped Hex encode, unrolled Base64 encode, overlapping Base64 decode stores, 16-space JSON runs, single-division `FormatI64`, and boundary test coverage.
- Verified `binary`, `formats`, `text` library tests on Linux and Windows under Wine; `json` 200.73 → 29.08 ms, `jsonlit` 198.04 → 27.72 ms, `base64` 359.58 → 44.04 ms, `hex` 225.40 → 35.07 ms, `i64fmt` 36.61 → 15.77 ms.

## Next targets (pass 29)

- Inline Base64 small-path ASCII arithmetic and remove private `Char`/`Digit` helpers (prototype `smalldecode` ~13.1 → ~11.2 ms, `smallencode` ~7.0 → ~6.3 ms).
- Add 16-byte SSE2 `Str.ToBuffer` copy loop and a `strtobuf` benchmark fixture (custom prototype ~6.4 → ~5.1 ms).
- Unroll Adler-32 chunk loop to 16 bytes per iteration (prototype `adler` ~19.4 → ~18.5 ms); continue full tests, packaging, review, publish.

## Pass 29 results (inline Base64 small paths, 16-byte Str.ToBuffer and Adler-32 loops)

Medians of 5 runs after 1 warmup; baseline is `0328cf6` with its bundled libraries. Outputs matched baseline byte-for-byte.

| Case | Baseline | Current | Change |
| --- | ---: | ---: | ---: |
| `strtobuf` (200k `Str.ToBuffer` copies of 124 bytes) | 994.045 ms | 4.942 ms | -99.5% |
| `smalldecode` (200k small Base64+Hex decodes) | 32.793 ms | 12.215 ms | -62.8% |
| `smallencode` (200k small Base64 encodes) | 1022.658 ms | 6.240 ms | -99.4% |
| `adler` (4x 4MB Adler-32 checksums) | 122.423 ms | 18.402 ms | -85.0% |
| `base64` (Base64 encode + 3 decodes of 3MB) | 362.586 ms | 43.859 ms | -87.9% |

Pass 29 changes:

- `src/codegen/runtime_memory.cpp`: `stringToBuffer` copies 16 bytes per loop with `movdqu` load/store before the existing 8-byte word and byte loops.
- `lib/Base64.nife`: inline ASCII arithmetic in `EncodeSmall`/`DecodeSmall` and the map initialization, removing the private `Char`/`Digit` helper calls; small-path validation and decode read each character once per pass, preserving padding-bit checks and no-write-on-invalid behavior.
- `lib/Checksum.nife`: `Adler32` chunk loop unrolls to 16 bytes via four 32-bit reads before the 8-byte loop and byte tail, using `end - i` bounds to avoid wrapping.
- `tests/bench/strtobuf.nife`, `tests/bench.py`: added a `strtobuf` benchmark fixture measuring 200k `Str.ToBuffer` copies of a 124-byte string (`27392`).
- `tests/libraries/binary.nife`: added `ToBufferMatches`/`ToBufferBoundaries` covering empty, sub-word, 7/8-byte, 15/16/17-byte, 31/32/33-byte, and 63/64/65-byte strings against `Str.Length` and `Str.ByteAt`.
- `README.md`, `src/README.md`, `lib/README.md`, `tests/README.md`: documented 16-byte `Str.ToBuffer`, 16-byte Adler-32 chunks, inline Base64 small paths, the `strtobuf` benchmark, and boundary tests.
- Verified `binary`, `formats`, and `text` library tests on Linux and Windows under Wine; `strtobuf` 994.05 → 4.94 ms, `smalldecode` 32.79 → 12.22 ms, `smallencode` 1022.66 → 6.24 ms, `adler` 122.42 → 18.40 ms, `base64` 362.59 → 43.86 ms.

## Next targets (pass 30)

- Prototype two-digit `Console` decimal formatting in `runtime_io.cpp` to halve digit-loop iterations (`intfmt` ~48.9 ms, syscall-dominated).
- Evaluate page-safe 16-byte/word `Str.StartsWith`/`EndsWith` prefix/suffix comparisons and remaining `text`/`glob` cost.
- Investigate remaining `Ppm`, `Noise`, `Csv`, and `Console` hot paths; continue benchmark, full tests, package, review, publish.

## Pass 30 results (SSE2 prefix/suffix compares and 4-pixel PPM loops)

Medians of 5 runs after 1 warmup; baseline is `0328cf6` with its bundled libraries. Outputs matched baseline byte-for-byte.

| Case | Baseline | Current | Change |
| --- | ---: | ---: | ---: |
| `text` (400k Text prefix/suffix/find operations) | 3782.840 ms | 7.399 ms | -99.8% |
| `ppm` (4 rounds PPM encode + decode of 640x360) | 27.761 ms | 9.668 ms | -65.2% |

Pass 30 changes:

- `src/codegen/runtime_memory.cpp`: `startsWith` scans 16-byte blocks with `movdqu` only when both pointers are at page offsets at most 4080, compares with `pcmpeqb`/`pmovmskb`, finds the pattern NUL with a zero-mask `pcmpeqb`, and checks equality bits below the first NUL; page-boundary cases fall back to the scalar NUL-terminated loop. `endsWith` keeps the two `Str.Length` calls, aligns the text pointer to the suffix length, and uses the same page-gated 16-byte compare with scalar fallback before returning.
- `lib/Ppm.nife`: `Decode` unpacks four pixels per iteration from 12 input bytes (three `Buffer.Read32` reads) into four 32-bit canvas writes; `Encode` converts four canvas pixels (four 32-bit reads) into three packed `Buffer.Write32` outputs (12 PPM bytes) with the same red/blue swap, followed by the existing scalar pixel/byte tails. Bounds use `size - pos >= 12` / `end - pos >= 12`.
- `tests/libraries/text.nife`: added `StartsWith`/`EndsWith` cases for empty strings, 32-byte prefixes/suffixes, mismatches inside the second 16-byte block and adjacent to it, longer/shorter texts, repeated suffixes, and multi-byte UTF-8.
- `tests/run_tests.py`: added `check_prefix_suffix_page_guard`, extracting the emitted `Str.StartsWith`, `Str.EndsWith`, and `Str.Length` helpers into executable memory (relocating the two EndsWith length calls) and checking both calls at page offsets 4080–4095 against a `PROT_NONE` next page for matching, mismatched, longer/shorter, empty, multi-block, and bytes-after-NUL patterns; `run_tests.py --no-windows`: 89 passed, 0 failed.
- `README.md`, `src/README.md`, `lib/README.md`, `tests/README.md`: documented page-safe SSE2 prefix/suffix compares, 4-pixel PPM packing, and the new benchmark numbers.
- Verified `text`, `media`, and `formats` library tests on Linux and Windows under Wine; `text` 3782.84 → 7.40 ms, `ppm` 27.76 → 9.67 ms. (Rejected a nested 16-space `Json.Space` prototype: it improved `json` ~2 ms but regressed `jsonlit` ~1.8 ms.)

## Next targets (pass 31)

- Hoist non-space checks at `Json` whitespace call sites to avoid millions of tiny `Space` calls in `jsonlit`, then retest nested long-space skipping.
- Investigate `Csv` unquoted field span scanning/copy and remaining `Noise`/`terrain`, `Graphics`, and `Wav` hot paths.
- Continue benchmark, full tests, package, review, publish.

## Pass 31 results (division-free digit count and trailing JSON space chunks)

Medians of 5 runs after 1 warmup; baseline is `0328cf6` with its bundled libraries. Outputs matched baseline byte-for-byte.

| Case | Baseline | Current | Change |
| --- | ---: | ---: | ---: |
| `json` (5x JSON array validation) | 199.877 ms | 27.454 ms | -86.3% |
| `i64fmt` (200k `Numbers.FormatI64` calls) | 36.267 ms | 10.143 ms | -72.0% |

Pass 31 changes:

- `lib/Numbers.nife`: `FormatI64` counts magnitude digits with a nested power-of-ten threshold tree (1–19 digits) instead of dividing `scan /= 10` up to 18 times; `size` is `digits + sign`, then emission keeps the single `q = remaining / 10` division per digit. Verified all digit boundaries from 0/9/-9 through 10^18 and min/max i64.
- `lib/Json.nife`: `IsValidBytes` now skips trailing 16-byte chunks of `0x20202020` words with `n - i >= 16` bounds before handing the remainder to `Space`; `Space` itself is unchanged so `jsonlit`'s repeated non-space calls do not regress. Rejected prototypes: nested 16-space `Json.Space` improved `json` ~2 ms but regressed `jsonlit` ~1.8 ms; guarding `Space` call sites with inline whitespace checks regressed both `json` and `jsonlit` by ~20%.
- `tests/libraries/text.nife`: added `FormatMatches` and 1–19-digit boundary cases including sign flips and min/max `i64`.
- `tests/libraries/formats.nife`: added an 80-byte buffer with a 79-space trailing run, trailing space-then-`x` rejection, mixed tab/newline acceptance, and invalid vertical-tab rejection.
- `README.md`, `lib/README.md`, `tests/README.md`: documented the digit-count tree, trailing-space chunks, and boundary tests.
- Verified `text`, `formats`, and `binary` library tests on Linux and Windows under Wine; `json` 199.88 → 27.45 ms, `i64fmt` 36.27 → 10.14 ms.

## Next targets (pass 32)

- Optimize the Adler-32 16-byte inner loop with independent accumulators or a weighted byte-sum formula to shorten the serial `a`/`b` dependency chain (`adler` ~18.4 ms).
- Investigate `Csv` unquoted field span scanning/copy and SSE2 delimiter scanning helpers for `Csv`/`strlen` residual costs.
- Continue benchmark, full tests, package, review, publish.

## Pass 32 results (single-read CSV field scanning)

Medians of 5 runs after 1 warmup; baseline is `0328cf6` with its bundled libraries. Outputs matched baseline byte-for-byte.

| Case | Baseline | Current | Change |
| --- | ---: | ---: | ---: |
| `csv` (200k CountBytes + FieldBytes on a 56-byte row) | 1143.731 ms | 61.526 ms | -94.6% |

Pass 32 changes:

- `lib/Csv.nife`: `CountBytes` and `Parse` now read the field-start byte once and carry the current byte through the unquoted loop instead of re-reading `row[i]` for the outer quote test, inner special-byte checks, and post-field comma check. Empty rows, empty/trailing fields, quoted doubled quotes, quoted newlines, capacity errors, and field-count overflow checks keep their original results; the field-index write check remains inside the loop.
- `tests/libraries/formats.nife`: added CSV checks for an empty leading field, field 2 (`end`), a trailing empty field, field index past the end, and a quoted field with a doubled quote.
- `README.md`, `lib/README.md`, `tests/README.md`: documented the single-read CSV loops, extra field checks, and updated benchmark numbers.
- Verified `formats` and `binary` library tests on Linux and Windows under Wine. Same-compiler before/after on the `csv` fixture measured ~76.1 → ~62.0 ms (-18.5%); fresh `bench.py` baseline/current: 1143.73 → 61.53 ms (-94.6%).

## Next targets (pass 33)

- Test a 32-byte serial unroll for `Adler32` (the weighted 16-byte formula prototype was slower at ~20.5 ms vs ~18.4 ms and was rejected).
- Evaluate remaining `Graphics`/`Ppm`/`Wav` and example hot paths; consider compiler bounds-check elimination for guarded `row[i]` reads.
- Continue benchmark, full tests, package, review, publish.

## Pass 33 results (merged 64-byte UTF-8 ASCII fast path)

Medians of 5 runs after 1 warmup; baseline is `0328cf6` with its bundled libraries. Outputs matched baseline byte-for-byte.

| Case | Baseline | Current | Change |
| --- | ---: | ---: | ---: |
| `utf8` (5x 4MB ASCII validation) | 184.487 ms | 12.312 ms | -93.3% |

Pass 33 changes:

- `lib/Utf8.nife`: `Count` and `Validate` now skip 64-byte all-ASCII blocks by OR-ing 16 `Buffer.Read32` values into one accumulator and testing `(merged & 0x7F7F7F7F) == merged`, then process 16-byte and 8-byte blocks with merged-OR checks before scalar UTF-8 decoding. Bounds use `size - offset`; a non-ASCII byte breaks to the narrower loops and scalar decoder at the same offset. Controlled same-compiler comparison measured ~13.0 → ~11.9 ms (~8%).
- `tests/libraries/text.nife`: added ASCII/no-UTF8 checks for 63–65 and 127–129-byte buffers in both `Validate` and `Count`, plus a high-byte rejection at each last position.
- `README.md`, `lib/README.md`, `tests/README.md`: documented merged 64/16/8-byte ASCII checks and block-boundary tests.
- Verified `text`, `formats`, and `binary` library tests on Linux and Windows under Wine; `utf8` 184.49 → 12.31 ms.

## Next targets (pass 34)

- Evaluate 32-byte Adler serial unroll (prototype ~1.5% gain, not merged yet) and `Audio`/`Wav` residual loops; weighted Adler formula was slower and rejected.
- Investigate `Glob` matcher overhead, `Noise.Fbm2D` scale multiplication, and remaining example hot paths (`landscape`, `terrain`, `tone`).
- Continue benchmark, full tests, package, review, publish.

## Pass 34 results (i32 short path for sub-100% audio volume)

Medians of 5 runs after 1 warmup; baseline is `0328cf6` with its bundled libraries. Outputs matched baseline byte-for-byte.

| Case | Baseline | Current | Change |
| --- | ---: | ---: | ---: |
| `audio` (Audio Square/Volume/Mix/GetSample rounds) | 41.306 ms | 9.368 ms | -77.3% |

Pass 34 changes:

- `lib/Audio.nife`: `Volume` handles `percent < 100` with a dedicated packed-word loop computing `out = (sample * percent) / 100` in i32, avoiding the i64 `whole` multiply and per-sample saturation clamp (the result is mathematically within `[-32768, 32767]` for `percent <= 99`); it still processes two samples per 32-bit read/write with a single-sample tail. `percent == 100` returns unchanged as before, and `percent > 100` keeps the split `whole`/`frac` i64 path with clamping.
- `tests/libraries/media.nife`: added volume checks for 99% on min/max i16 samples (`-32768 → -32440`, `32767 → 32439`), 0% zeroing all 8 samples, 250% saturating ±20000 samples to `32767`/`-32768`, and 100% returning true with bytes unchanged.
- `README.md`, `lib/README.md`, `tests/README.md`: documented the sub-100% i32 path and new tests.
- Verified `media` and `formats` library tests on Linux and Windows under Wine; same-compiler before/after ~11.3 → ~9.3 ms; fresh benchmark 41.31 → 9.37 ms (-77.3%).

## Next targets (pass 35)

- Evaluate `Audio.Mix`/`Square` residual packed-loop costs and `Graphics.GetPixel`/`SetPixel` validation cost in `landscape` Lake loops.
- Investigate `Noise.Fbm2D` multiply-by-scale instead of repeated division and other example hot paths.
- Continue benchmark, full tests, package, review, publish.

## Pass 35 results (arithmetic-shift audio sign extension and half-period compare)

Medians of 5 runs after 1 warmup; baseline is `0328cf6` with its bundled libraries. Outputs matched baseline byte-for-byte.

| Case | Baseline | Current | Change |
| --- | ---: | ---: | ---: |
| `audio` (Audio Square/Volume/Mix/GetSample rounds) | 41.210 ms | 7.335 ms | -82.2% |

Pass 35 changes:

- `lib/Audio.nife`: `Mix` and the sub-100% `Volume` loop extract both signed 16-bit samples with arithmetic shifts (`(word << 16) >> 16` and `word >> 16`) instead of masks plus signed ternary adjust, removing intermediate locals; clamping/saturation and packed 32-bit reads/writes are unchanged. `Square` compares `phase` against `(sampleRate + 1) / 2` (equivalent to `phase * 2 < sampleRate` for valid positive rates/frequencies) for both packed samples and the odd tail.
- `tests/libraries/media.nife`: added an odd-rate (`48001 Hz`, 123 Hz, 5 samples) `Audio.Square` check and an exact odd-rate boundary case (`Square(5, 1, 4, 1000)` → `+,+,+,-` across phases 0–3 with half-period 3); existing tests cover 0/99/100/250% volume, min/max i16, tails, and mix saturation.
- `README.md`, `lib/README.md`, `tests/README.md`: documented shift sign extension, half-period compare, and test coverage.
- Verified `media` and `formats` library tests on Linux and Windows under Wine; same-compiler before/after ~9.3 → ~7.4 ms; fresh benchmark 41.21 → 7.34 ms (-82.2%).

## Next targets (pass 36)

- Evaluate `Json.Value` inline scalar fast paths inside array/object loops for `jsonlit`/`json`; rejected Ppm 8-pixel unroll (no gain) and Noise `Fbm2D` scale-multiply (~1% slower).
- Investigate `Graphics.GetPixel`/`SetPixel`/`Span` validation and loop overhead in `landscape` Lake/Sky loops.
- Continue benchmark, full tests, package, review, publish.

## Pass 36 results (inline JSON scalar fast paths inside containers)

Medians of 5 runs after 1 warmup; baseline is `0328cf6` with its bundled libraries. Outputs matched baseline byte-for-byte.

| Case | Baseline | Current | Change |
| --- | ---: | ---: | ---: |
| `json` (5x JSON array validation) | 200.574 ms | 25.081 ms | -87.5% |
| `jsonlit` (JSON literal validation) | 197.698 ms | 25.005 ms | -87.4% |

Pass 36 changes:

- `lib/Json.nife`: inside the container `Value` element loop, parse scalar values inline before recursing: `true`/`false`/`null` use the existing 32-bit word checks and advance 4/5/4 bytes, digits with a non-`.`/`e`/`E`/digit next byte advance by 1, numeric continuations call `NumberEnd` directly, `-` calls `NumberEnd` directly, and `"` calls `StringEnd` directly; nested `[`/`{` and unexpected bytes still fall through to `Value` with `depth + 1`. Invalid literal prefixes return `-1` without entering `Value`.
- `lib/Json.nife`: added an `i == n` guard before reading the in-container scalar byte, so an object value missing after `:` (for example `{"a":` or trailing whitespace) returns invalid instead of reading past the buffer.
- `tests/libraries/formats.nife`: added valid container cases covering all scalar kinds, escaped strings/Unicode, and objects, plus invalid in-container cases (`tru`, `truex`, `falsex`, `nul`, `1x`, `1.`, `1e`, `-`, unterminated/escaped-bad strings, malformed objects, missing object values after `:` with/without whitespace, trailing comma, leading zero).
- `README.md`, `lib/README.md`, `tests/README.md`: documented inline container scalar parsing and tests.
- Verified `formats`, `binary`, and `text` library tests on Linux and Windows under Wine; same-compiler before/after ~26.9 → ~25.1 ms (`json`), ~28.9 → ~24.8 ms (`jsonlit`); fresh benchmark 200.57 → 25.08 ms and 197.70 → 25.01 ms.

## Next targets (pass 37)

- Investigate `Json.StringEnd`/`NumberEnd` byte loops and `FindKey`/`TryGet` scanning; evaluate `Graphics.GetPixel`/`SetPixel` validation cost and `Span` loops for `landscape`.
- Continue benchmark, full tests, package, review, publish.

## Pass 37 results (256-entry CRC-32 byte table)

Medians of 5 runs after 1 warmup; baseline is `0328cf6` with its bundled libraries. Outputs matched baseline byte-for-byte.

| Case | Baseline | Current | Change |
| --- | ---: | ---: | ---: |
| `crc32` (5x 1MB CRC-32 checksums) | 247.433 ms | 17.228 ms | -93.0% |

Pass 37 changes:

- `lib/Checksum.nife`: `Crc32` builds a 256-entry 32-bit reflected lookup table in a 1024-byte temporary buffer for inputs of at least 1024 bytes and updates `crc = (crc >> 8) ^ table[(crc ^ byte) & 255]` once per byte; shorter inputs keep the existing bitwise loop (`crc & 1` branch per bit). Table construction uses the same `0xEDB88320` reflected polynomial and eight-step shift logic.
- `tests/bench/crc32.nife`, `tests/bench.py`: added a `crc32` benchmark fixture (5x 1MB checksums XORed; expected `3550519002`).
- `tests/libraries/binary.nife`: added `CrcMatches` boundary checks at 1023, 1024, 1025, and 4096 bytes matching standard IEEE CRC-32 values.
- `README.md`, `lib/README.md`, `tests/README.md`: documented the table/fallback threshold, fixture, and tests.
- Verified `binary` and `formats` library tests on Linux and Windows under Wine; same-compiler before/after ~196 → ~17 ms for 5x1MB; fresh benchmark 247.43 → 17.23 ms (-93.0%).

## Next targets (pass 38)

- Evaluate `Graphics` `Span`/`GetPixel`/`SetPixel` validation and example `landscape` Lake/Sky loops; consider SSE2/word helpers for remaining library hot loops.
- Investigate JSON `StringEnd`/`NumberEnd` and `Glob` matcher residual costs; continue benchmark, full tests, package, review, publish.

## Pass 38 results (4-pixel Graphics span writes)

Medians of 5 runs after 1 warmup; baseline is `0328cf6` with its bundled libraries. Outputs matched baseline byte-for-byte.

| Case | Baseline | Current | Change |
| --- | ---: | ---: | ---: |
| `fillrect` (10x 800x600 `FillRect`) | 12.437 ms | 5.285 ms | -57.5% |

Pass 38 changes:

- `lib/Graphics.nife`: private `Span` (used by `Clear`, `FillRect`, and horizontal `Line`) writes four 32-bit pixels per loop iteration while `end - pos >= 16`, then finishes the remaining pixels one at a time; pixel value masking and bounds remain unchanged.
- `tests/bench/fillrect.nife`, `tests/bench.py`: added a `fillrect` fixture (ten full 800x600 fills, expected pixel `1193046`).
- `README.md`, `lib/README.md`, `tests/README.md`: documented 4-pixel span writes, the new fixture, and benchmark numbers.
- Verified `media` and `formats` library tests on Linux and Windows under Wine; controlled before/after span microbench ~6.7 → ~5.2 ms, landscape output hash unchanged (timing ~10.6 ms unchanged), fresh benchmark 12.44 → 5.29 ms (-57.5%). Rejected: `Audio.Mix` unroll (~1% gain) and branchless clamp (slower ~7.4 → ~7.8 ms), `Graphics.GetPixel`/`SetPixel` validation rewrite (slower ~7.5 → ~7.8 ms), and earlier Ppm 8-pixel/Noise scale prototypes.

## Next targets (pass 39)

- Look for word-level helpers in remaining library loops (`Glob` matcher, JSON `StringEnd`/`NumberEnd`, `Url`/`Ini`) and evaluate any measurable benchmark wins.
- Continue benchmark, full tests, package, review, publish.

## Pass 39 results (Image row copies and two-pair horizontal flips)

Medians of 5 runs after 1 warmup; baseline is `0328cf6` with its bundled libraries. Outputs matched baseline byte-for-byte.

| Case | Baseline | Current | Change |
| --- | ---: | ---: | ---: |
| `image` (20x Crop 280x160 + Flip + Resize 160x90 + Flip) | 176.077 ms | 5.209 ms | -97.0% |

Pass 39 changes:

- `lib/Image.nife`: `Crop` computes `rowBytes = width * 4` once and copies each contiguous row with `Buffer.Copy` (16-byte SSE2 blocks, 8-byte words, byte tails) instead of a per-pixel read/write loop. `FlipHorizontal` swaps two pixel pairs per loop iteration (`x + 2 <= half`) and handles the remaining pair in a tail; column offsets and header validation are unchanged.
- `tests/bench/image.nife`, `tests/bench.py`: added an `image` fixture (20 rounds of 280x160 Crop + Flip and 160x90 Resize + Flip, output `767295420`).
- `tests/libraries/media.nife`: added a 5x2 wide `Image.Crop` check with a nonzero pixel in the last copied column (`Buffer.Copy` span plus tail verified) and a 7x1 odd-width `Image.FlipHorizontal` check asserting all swapped columns (paired and final-pair swaps).
- `README.md`, `lib/README.md`, `tests/README.md`: documented row copies, paired flips, tests, and benchmark numbers.
- Verified `media` and `formats` library tests on Linux and Windows under Wine; controlled pre-pass before/after ~7.25 → ~5.25 ms (~28% faster), fresh benchmark 176.08 → 5.21 ms (-97.0%).

## Next targets (pass 40)

- Evaluate `Image.Resize` nearest-neighbor inner loop and `Statistics`/collection library loops; look for remaining word/SIMD wins in `Glob`, `Json` strings/numbers, and `Url`/`Ini`.
- Continue benchmark, full tests, package, review, publish.

## Pass 40 results (exact integer-scale Image.Resize stride path)

Medians of 5 runs after 1 warmup; baseline is `0328cf6` with its bundled libraries. Outputs matched baseline byte-for-byte.

| Case | Baseline | Current | Change |
| --- | ---: | ---: | ---: |
| `resize` (50x exact 2x `Image.Resize` downscale 320x180 → 160x90) | 56.829 ms | 2.411 ms | -95.8% |
| `image` (20x Crop/Flip/Resize workload) | 176.026 ms | 5.010 ms | -97.2% |

Pass 40 changes:

- `lib/Image.nife`: `Resize` detects `colCarry == 0 && rowCarry == 0` and runs an i32 byte-stride nearest-neighbor loop (`source += colStep * 4`, `rowOffset += rowStep * sourceWidth`) instead of maintaining i64 quotient/remainder accumulators per output pixel; the general fractional-step loop is unchanged, as are dimension validation and the 16,777,214-pixel output cap.
- `tests/bench/resize.nife`, `tests/bench.py`: added a `resize` fixture measuring 50 exact 2x downscales (expected `618428100`).
- `tests/libraries/media.nife`: added a 4x2 → 2x1 exact `Image.Resize` check verifying selected source pixels `(0,0)` and `(2,0)`.
- `README.md`, `lib/README.md`, `tests/README.md`: documented the exact-step path, fixture, tests, and benchmark rows.
- Verified `media` and `formats` library tests on Linux and Windows under Wine; controlled pass-39→pass-40 `resize` ~2.97 → ~2.35 ms (~21%); fresh benchmark `resize` 56.83 → 2.41 ms (-95.8%), `image` 176.03 → 5.01 ms (-97.2%).

## Next targets (pass 41)

- Evaluate `Statistics`/collection library loops (`MinMax`/`Mean`/`Variance`, `Sort`, `IntList`) and general non-exact `Image.Resize` upscaling.
- Evaluate `Glob` matcher and remaining `Json` string/number scanning; consider compiler codegen opportunities in hot runtime helpers. Continue benchmark, full tests, package, review, publish.

## Pass 41 results (single-read heapsort sink and 4x Statistics loops)

Medians of 5 runs after 1 warmup; baseline is `0328cf6` with its bundled libraries. Outputs matched baseline byte-for-byte.

| Case | Baseline | Current | Change |
| --- | ---: | ---: | ---: |
| `sort` (10x heapsort of 50k packed i32s) | 108.091 ms | 59.921 ms | -44.6% |
| `stats` (10x MinMax+Mean+Variance on 500k i32s) | 99.567 ms | 67.283 ms | -32.4% |

Pass 41 changes:

- `lib/Sort.nife`: `Sink` caches the left child value and reads the right child once when two children exist, choosing the larger without re-reading the selected child before comparing against the sifted value; the single-child branch reads that child once. `Ascending` heap construction/extraction order is unchanged.
- `lib/Statistics.nife`: `MinMax`, `Mean`, and `Variance` process four packed `i32` values per loop iteration when at least 16 bytes remain, then finish with the original scalar loop. `Mean` sums exact integer terms; `Variance` preserves the per-element compensated summation order.
- `tests/bench/sort.nife`, `tests/bench/stats.nife`, `tests/bench.py`: added packed-sort and statistics fixtures (`41260` and `2147483647`).
- `tests/libraries/math.nife`: added 4- and 5-element Mean/Variance/MinMax checks covering unrolled loops and tails.
- `README.md`, `lib/README.md`, `tests/README.md`: documented the sink/statistics loops, fixtures, and benchmark rows.
- Verified `collections` and `math` library tests on Linux and Windows under Wine; controlled before/after ~62 → ~60 ms (`sort`) and ~73 → ~67 ms (`stats`); fresh benchmark `sort` 108.09 → 59.92 ms (-44.6%), `stats` 99.57 → 67.28 ms (-32.4%).

## Next targets (pass 42)

- Evaluate collection/index loops (`IntMap`, `IntList`, `Heap`, `Queue`, `Sort.BinarySearch`) and `Wav`/`Ppm` residual paths; look for worthwhile fixtures and avoid micro-changes below ~5% unless they simplify code.
- Continue benchmark, full tests, package, review, publish.

## Pass 42 results (collection wrap arithmetic, heap child reads and SSE2 list shifts)

Medians of 5 runs after 1 warmup; baseline is `0328cf6` with its bundled libraries. Outputs matched baseline byte-for-byte.

| Case | Baseline | Current | Change |
| --- | ---: | ---: | ---: |
| `collections` (IntMap/Queue/Heap/IntList workload, 5 rounds) | 31.862 ms | 3.388 ms | -89.4% |

Pass 42 changes:

- `lib/IntMap.nife`: `Slot` increments the linear-probe index and wraps to zero when it reaches capacity instead of `% capacity` on every probe; the initial key modulo and all tombstone/key-reuse behavior are unchanged.
- `lib/Queue.nife`: `Enqueue` computes `tail = head + count` and subtracts `capacity` once when at least capacity (sum is below `2 * capacity`); `Dequeue` increments head and wraps to zero at capacity instead of `% capacity`.
- `lib/Heap.nife`: `Pop` sifting reads both child values once when two children exist, selecting the smaller and reusing it for comparison, and reads the lone child once.
- `lib/IntList.nife`: `RemoveAt` shifts the remaining elements with one SSE2 `Buffer.Move` of `(count - index - 1) * 4` bytes instead of a per-element read/write loop.
- `tests/libraries/collections.nife`: added a 20-element list removal at index 5 verifying the shifted tail contents.
- `tests/bench/collections.nife`, `tests/bench.py`: added a `collections` fixture covering map put/get, queue enqueue/dequeue, heap push/pop, and list add/remove-at-front (expected `266356320`).
- `README.md`, `lib/README.md`, `tests/README.md`: documented wrap arithmetic, single-read heap children, SSE2 list shifts, fixture, and benchmark row.
- Verified `collections` library tests on Linux and Windows under Wine; controlled pass-41→pass-42 ~15.2 → ~3.4 ms (~78%); fresh benchmark 31.86 → 3.39 ms (-89.4%). The concurrent docs commit `fa1dbe2` replaced the README lockup images with new logos (~3 MiB source tarball); its assets are preserved and reflected in the AUR checksum.

## Next targets (pass 43)

- Review remaining library loops (`Wav`, `Ppm`, `Ini`, `Url`, `Path`, `DateTime`, `VarInt`, `Endian`, `IntMap.Put/Get` header validation) and compiler codegen/runtime hot paths; prioritize changes with reproducible ~10%+ fixtures.
- Continue benchmark, full tests, package, review, publish.

## Pass 43 plan (inline collection header validation)

- Goal: remove redundant `Buffer.Length`/`Capacity`/`Count` helper calls from collection hot operations while preserving malformed-metadata rejection.
- Prototype evidence: controlled `bench_collections.nife` 3.4 ms → 2.3 ms (~32%) with `collections`, `binary`, `formats` library tests passing.
- Scope: `lib/Queue.nife`, `lib/IntMap.nife`, `lib/Heap.nife`, `lib/IntList.nife`; add malformed-size metadata checks in `tests/libraries/collections.nife` if gaps remain.
- Verification: build, fresh `tests/bench.py --filter collections` baseline/current, full CTest, review, Linux/Nix/Windows packaging smoke tests, then publish.

## Pass 43 results (inline collection header validation)

Medians of 7 runs after 2 warmups; baseline is `0328cf6` with its bundled libraries. Outputs matched baseline byte-for-byte.

| Case | Baseline | Current | Change |
| --- | ---: | ---: | ---: |
| `collections` (IntMap/Queue/Heap/IntList workload, 5 rounds) | 31.632 ms | 2.317 ms | -92.7% |

Pass 43 changes:

- `lib/Queue.nife`: `Enqueue`, `Peek`, and `Dequeue` validate the byte length, alignment, capacity, head, and count directly instead of calling `Count`/`Capacity`, and read the head/count once per call. Wrap arithmetic and results are unchanged.
- `lib/IntMap.nife`: `Put`, `Get`, and `Remove` validate `(length - 4)` payload size and count directly and pass the computed capacity into `Slot`, removing helper calls while keeping modulo, probing, tombstone, and key-reuse behavior.
- `lib/Heap.nife`: `Push`, `Peek`, and `Pop` compute capacity with a shift and validate header size/count once inline before the existing sift logic.
- `lib/IntList.nife`: `Add` and `RemoveAt` validate size, alignment, and capacity inline before the existing write or SSE2 `Buffer.Move` tail shift.
- `tests/libraries/collections.nife`: added short/malformed buffer rejection checks for all four collection operations (return codes 37–40).
- `README.md`, `lib/README.md`, `tests/README.md`: documented inline header validation and test coverage.
- Verified `collections`, `binary`, and `formats` library tests on Linux and Windows under Wine; controlled pass-42→pass-43 `collections` ~3.4 → ~2.3 ms (~32%); fresh benchmark 31.63 → 2.32 ms (-92.7%).

## Next targets (pass 44)

- Evaluate inlining `IntMap.Slot` probing, power-of-two map capacity masking, and remaining library loops (`Ini`, `Url`, `Path`, `DateTime`, `VarInt`, `Endian`, `Wav`, `Ppm`, `Graphics.Line`, `Text.Trim`/`Replace`, `Json.StringEnd`/`NumberEnd`/`FindKey`); benchmark before adopting.
- Continue benchmark, full tests, package, review, publish.

## Pass 44 results (deferred bounds-fail stubs, radix sort, slicing-by-8 CRC, BMP copy)

Medians of 5 runs after 1 warmup; baseline is `0328cf6` with its bundled libraries. Outputs and the landscape BMP SHA-256 matched baseline byte-for-byte.

| Case | Baseline | Current | Change |
| --- | ---: | ---: | ---: |
| `sort` (10x heapsort of 50k packed i32s) | 107.979 ms | 13.942 ms | -87.1% |
| `crc32` (5x 1MB CRC-32 checksums) | 248.526 ms | 7.933 ms | -96.8% |
| `example-landscape` | 29.751 ms | 10.402 ms | -65.0% |
| `json` (5x JSON array validation) | 199.571 ms | 23.844 ms | -88.1% |
| `jsonlit` (JSON literal validation) | 197.604 ms | 23.215 ms | -88.3% |
| `base64` (Base64 encode + 3 decodes of 3MB) | 359.592 ms | 40.123 ms | -88.8% |
| `hex` (Hex encode + 3 decodes of 2MB) | 223.867 ms | 32.061 ms | -85.7% |
| `csv` (200k count + field calls) | 1145.414 ms | 51.612 ms | -95.5% |
| `collections` (IntMap/Queue/Heap/IntList workload) | 31.681 ms | 2.355 ms | -92.6% |
| `fillrect` (10x 800x600 `FillRect`) | 12.679 ms | 5.302 ms | -58.2% |

Pass 44 changes:

- `src/codegen/codegen.cpp`: inline `Buffer.ReadByte`/`WriteByte`/`Read32`/`Write32` bounds checks now record a cold label and leave the valid path falling straight through; per-function `$Buffer.BoundsFail` call stubs are emitted after `leaveFrame`, preserving `maxOutgoing_`/Windows shadow-space accounting and never-returning failure semantics. Controlled same-library codegen comparison (`old` vs `new` compiler): `json` 25.53 → 23.69 ms (-7.2%), `jsonlit` 25.21 → 23.38 ms (-7.2%), `csv` 61.87 → 53.61 ms (-13.4%), `hex` 35.46 → 32.10 ms (-9.5%), `base64` 44.06 → 40.39 ms (-8.3%); binaries shrank (for example `collections` 8032 → 7824 bytes, `json` 8184 → 7944 bytes).
- `lib/Sort.nife`: `Ascending` uses insertion sort for counts under 32; larger counts use three-pass 11-bit LSD radix sort over a signed-key XOR (`u32` key biased by `0x80000000`) with an 8 KiB histogram buffer and temporary packed buffer, then SSE2 `Buffer.Copy` back to the caller buffer; counts above 536,805,375 keep the cached-child heapsort fallback. Trailing bytes past `count` are preserved. Controlled pass-43→pass-44 `sort` ~59.4 → ~13.9 ms (-76.5%); the two-pass 16-bit prototype was slower (~15.2 ms).
- `lib/Checksum.nife`: `Crc32` for inputs ≥1024 bytes builds eight 256-entry reflected tables (8 KiB) and consumes eight bytes per loop with eight table XORs, falling through to the byte-table loop for the remaining 0–7 bytes; shorter inputs keep the bitwise loop. Controlled pass-43→pass-44 `crc32` ~17.4 → ~7.8 ms (-55%).
- `lib/Graphics.nife`: `SaveBmp` copies all canvas pixels with one SSE2 `Buffer.Copy` instead of a per-pixel 32-bit loop. Controlled `example-landscape` ~10.7 → ~10.2 ms (~4.3%).
- `tests/libraries/collections.nife`: added `CheckSort` reference checks across counts 0, 1, 31, 32, 33, 64, 257, and 1024 with full-range signed seeds, min/max values, sum/XOR preservation, sortedness, and trailing-slot preservation (return code 41).
- `tests/libraries/binary.nife`: added CRC-32 boundary checks at 1026–1031 bytes (all 8-byte tail residues) alongside 1023/1024/1025/4096 (return code 64).
- `README.md`, `lib/README.md`, `src/README.md`, `tests/README.md`: documented deferred bounds-fail stubs, radix sort, slicing-by-8 CRC, `SaveBmp` copy, tests, and benchmark rows.
- Verified `collections`, `binary`, `formats`, `media`, `text`, and `math` library tests on Linux and Windows under Wine; landscape BMP SHA-256 matched; fresh benchmark rows above.

## Next targets (pass 45)

- Evaluate scout candidates with fixtures and measurements: `Graphics.Stroke` incremental DDA (remove per-pixel i64 division), specialized `Endian` 16/32/64-bit buffer reads/writes, `Json.NumberEnd` single-read digits and word-wise `StringEnd`/`KeyMatches`, `Path` buffer-based helpers avoiding repeated `Str.ByteAt` rescans, and `IntMap` inlined probing with power-of-two capacity masking (correctness prototype already passes `collections`).
- Continue benchmark, full tests, package, review, publish.

## Pass 45 results (specialized Endian/Path/JSON scanning and incremental diagonal lines)

Medians of 5 runs after 1 warmup; baseline is `0328cf6` with its bundled libraries. Outputs matched baseline byte-for-byte.

| Case | Baseline | Current | Change |
| --- | ---: | ---: | ---: |
| `endian` (200k mixed 16/32/64-bit read/write ops) | 30.694 ms | 9.926 ms | -67.7% |
| `path` (100k long path component scans) | 729.522 ms | 34.927 ms | -95.2% |
| `jsonstr` (10x string/number JSON validation) | 63.674 ms | 5.789 ms | -90.9% |
| `line` (20x 50 diagonal lines + sample checksum) | 5.669 ms | 3.048 ms | -46.2% |
| `json` (5x JSON array validation, regression check) | 200.888 ms | 23.236 ms | -88.4% |
| `jsonlit` (JSON literal validation, regression check) | 196.812 ms | 23.119 ms | -88.3% |
| `example-landscape` (regression check) | 29.534 ms | 10.398 ms | -64.8% |

Pass 45 changes:

- `lib/Endian.nife`: `TryRead16`/`TryRead32`/`TryRead64` and `Write16`/`Write32`/`Write64` now perform one range check and use packed 32-bit reads/writes with byte-swap arithmetic for big-endian order; 16-bit accesses read/write the two bytes directly with endian branch. Invalid offsets and out-of-range 16-bit values remain non-mutating. Controlled pass-44→pass-45 `endian` 18.13 → 9.98 ms (-45%).
- `lib/Path.nife`: private buffer/length helpers (`HasDriveBytes`, `IsAbsoluteBytes`, `FileNameStartBytes`) let `FileNameStart`, `DirectoryLength`, and `ExtensionStart` convert the string once via `Str.ToBuffer` and scan buffer indices, removing repeated `Str.ByteAt` rescans and duplicate `Str.Length` calls; `HasDrive`/`IsAbsolute` keep direct string checks. Controlled `path` 497.55 → 34.79 ms (-93%).
- `lib/Json.nife`: `StringEnd` skips 4-byte blocks when all bytes are plain printable ASCII without quote/backslash using SWAR high-bit, control-range (`+0x60606060`), and zero-byte XOR checks, falling back to scalar handling at the first special byte for escapes/UTF-8/control errors; `NumberEnd` reads each digit once in break loops and hoists the exponent check byte. Existing `json`/`jsonlit` stayed unchanged; controlled `jsonstr` 7.84 → 5.66 ms (-27.8%).
- `lib/Graphics.nife`: `Stroke` computes the first numerator and uses a floor-quotient/remainder recurrence (`dq = delta / length`, `dr = delta % length` adjusted to nonnegative remainder) for shared-sign endpoint pairs, eliminating per-pixel i64 division and interpolation multiplies while converting floor back to trunc; the rounding bias uses `(b > 0 || d > 0) ? half : -half` so zero/negative endpoint pairs use `-half`, and straddling-sign endpoints keep the original formula. Pixel checksum matched on 2000 random offscreen lines and zero/negative endpoint regressions; controlled `line` 4.13 → 3.01 ms (-25%).
- Tests/fixtures: added `tests/bench/endian.nife` (`1765636213`), `tests/bench/path.nife` (`24100000`), `tests/bench/jsonstr.nife` (`true`), and `tests/bench/line.nife` (`1348146815`) to `tests/bench.py`; extended `tests/libraries/formats.nife` with 4-byte JSON string-boundary/escape/UTF-8 and long-number validity checks (return 69), `tests/libraries/media.nife` with a clipped diagonal-line pixel checksum including zero/negative endpoint pairs (`(4,0)→(10,-4)`, `(20,-5)→(26,0)`) (return 49), and `tests/libraries/text.nife` with long-path component expectations (return 63).
- `README.md`, `lib/README.md`, `tests/README.md`: documented specialized Endian/Path/JSON paths, incremental line strokes, fixtures, tests, and benchmark rows.
- Verified `binary`, `text`, `formats`, `media`, and `collections` library tests on Linux and Windows under Wine; landscape BMP SHA-256 matched; full benchmark rows above.
- Rejected/deferred: IntMap full inlined probing changed map-only 0.82 → 0.72 ms (~12%) but left the `collections` fixture unchanged at 2.30 ms; power-of-two mask inside `Slot` was ~4-6% map-only. Kept out to avoid probe-loop duplication for no shared-fixture win.

## Next targets (pass 46)

- Evaluate remaining scout/library targets with measurable fixtures: JSON key lookup (`FindKey`/`KeyMatches` word compares) and `Json.TryGetValidBytes` fixture, CSV 4-byte scan skipping, `Ini`/`Url` hot loops, `VarInt`/`Wav`/`Ppm` residual costs, and further `Graphics.Stroke` optimization (initial division removal / unrolled pixel writes).
- Continue benchmark, full tests, package, review, publish.

## Pass 46 results (word-wise JSON key matching and inlined URL codecs)

Controlled comparison after pass 45 (same pass-45 compiler, old vs new library, 7 runs) and fresh baseline results (`0328cf6` where available):

| Case | Baseline | Current | Change |
| --- | ---: | ---: | ---: |
| `jsonlookup` (5000 lookups of last key in 32-key object; pass-45 baseline) | 14.971 ms | 11.340 ms controlled / 11.457 ms fresh | -24.3% controlled |
| `url` (200x encode+decode of 2 KiB random bytes; `0328cf6` baseline) | 19.374 ms | 4.782 ms | -75.3% |
| `json` (5x JSON array validation) | 199.864 ms | 23.619 ms | -88.2% |
| `jsonlit` (JSON literal validation) | 197.576 ms | 23.385 ms | -88.2% |
| `jsonstr` (10x string/number JSON validation) | 65.312 ms | 5.768 ms | -91.2% |

Pass 46 changes:

- `lib/Json.nife`: `KeyMatches` now checks 4 plain-ASCII source bytes by word when the remaining source slice is at least 4 bytes, all bytes are below 128 and none is backslash; if the cached key has fewer than 4 bytes remaining or the words differ, it returns `false` immediately, otherwise advances both cursors by 4. Escaped or multibyte source bytes still use existing scalar/escape/UTF-8 decoding, so mixed keys such as `"abcd\u0065f"` work unchanged.
- `lib/Url.nife`: removed private `Hex`/`Digit` helper calls from `EncodeBytes`/`DecodeBytes`; hex emission uses inline `c >> 4`/`c & 15` branches, and percent decoding validates both hex digits inline before combining with `(high << 4) | low`. Public string wrappers and output bounds are unchanged.
- `tests/bench/jsonlookup.nife`, `tests/bench.py`: added a deterministic 32-key object lookup fixture (expected `20000`, offsets/values checked in the fixture program). Fresh baseline `0328cf6` cannot compile this fixture because `TryGetValidBytes` was added after that baseline, so its pass-45 controlled numbers are reported.
- `tests/bench/url.nife`, `tests/bench.py`: added a 200-round URL encode/decode fixture over 2 KiB of pattern bytes (expected `1427200`).
- `tests/libraries/formats.nife`: added long-key lookup checks for 4/8/6/5-character keys including a mixed `\u0065` escape, verifying exact value offsets and 3/7-character misses (return code 70).
- `README.md`, `lib/README.md`, `tests/README.md`: documented word-wise key compares, inline URL hex codecs, fixtures, tests, and benchmark rows.
- Verified `formats`, `text`, and `binary` library tests on Linux and Windows under Wine; regression runs for `json`/`jsonlit`/`jsonstr` stayed within noise.
- Rejected: Statistics 8x unrolling with four independent integer mean accumulators changed `stats` only ~0.8% (65.71 → 65.19 ms) and was kept out.

## Next targets (pass 47)

- Evaluate and optimize remaining measurable library loops: CSV 4-byte/word field scanning, `Ini.GetBytes` helper/line scans, `Statistics.Variance` independent ILP without changing results (or confirm no safe gain), `Audio`/`Ppm`/`Wav` residual costs, `Glob` string-overload allocation/copy costs, and `Base64`/`Hex` validation/decode two-pass costs.
- Continue benchmark, full tests, package, review, publish.

## Pass 47 results (word-wise INI line scanning and branch-tree VarInt sizes)

Medians of 5 runs after 1 warmup; baseline is `0328cf6` with its bundled libraries. Outputs matched baseline byte-for-byte.

| Case | Baseline | Current | Change |
| --- | ---: | ---: | ---: |
| `ini` (400x lookup of last key in 48-section/8-key config) | 22.548 ms | 6.422 ms | -71.5% |
| `varint` (200k VarInt write + read roundtrips) | 17.664 ms | 8.511 ms | -51.8% |

Pass 47 changes:

- `lib/Ini.nife`: line-end scans now check 4-byte words with SWAR zero-byte tests against `\n` (`0x0A0A0A0A`) and `\r` (`0x0D0D0D0D`) before a scalar tail; `Skip`/`TrimEnd` loops were changed to single-read break loops with inline copies in `GetBytes` for leading spaces/tabs, trailing spaces/tabs, section close detection, first/last section-name trimming, key trailing trim, and value start skip. Starts/ends, CRLF treatment, comments, malformed-line returns, capacity checks, and `Buffer.Copy` value extraction are unchanged. Controlled pass-46→pass-47 (same compiler) 6.46 → 4.65 ms (-28%).
- `lib/VarInt.nife`: `Size` uses a threshold branch tree (`<128`, `<2^14`, …, `<2^63`) returning 1–10 instead of shifting in a loop; `Write`/`TryRead` encodings and canonical overlong checks are unchanged. Controlled 8.44 → 7.83 ms (-7.2%).
- `tests/bench/ini.nife`, `tests/bench.py`: added a deterministic 48-section × 8-key config lookup fixture (`3200`).
- `tests/bench/varint.nife`, `tests/bench.py`: added a 200k write/read roundtrip fixture (`1533945`).
- `tests/libraries/formats.nife`: added CRLF/LF config lookups with line lengths 3–6 verifying values (return 71).
- `tests/libraries/binary.nife`: added `VarInt.Size` threshold boundary checks from 0/127/128 through 2^63−1/2^63 and `0xffffffffffffffff` (return 65).
- `README.md`, `lib/README.md`, `tests/README.md`: documented word-wise INI scanning, inline trim loops, VarInt size tree, fixtures, tests, and benchmark rows.
- Verified `binary` and `formats` library tests on Linux and Windows under Wine.
- Rejected: Csv selected/unselected field loop split was ~0.5% on `csv`; standard greedy Glob (17.4 ms vs 3.9 ms MatchesBytes) and extra star early return were slower because existing suffix anchoring/star branch already short-circuits.

## Next targets (pass 48)

- Evaluate remaining library/codegen opportunities with fixtures: CSV word-level field scanning beyond simple splits, Base64/Hex validation/decode unrolling, `Audio`/`Ppm`/`Wav` residual cycles, `Text.Trim`/whitespace helpers, `DateTime` conversions, and any compiler codegen wins that reduce repeated stack-slot traffic in tight library loops.
- Continue benchmark, full tests, package, review, publish.

## Pass 48 results (Gregorian date conversion)

`python3 tests/bench.py --filter datetime --runs 11 --warmup 3` measures 50,000 round trips and checks `55592270346`. Each Release compiler used its own staged libraries. The last two columns use the same compiler.

| Case | `0328cf6` | `9c667d3` | Pass 48 |
| --- | ---: | ---: | ---: |
| `datetime` | 25.704 ms | 11.088 ms | 2.248 ms |

`DateTime.ToEpochDay` validates the date before writing the result. Both conversions use [Howard Hinnant's civil calendar algorithms](https://howardhinnant.github.io/date_algorithms.html) with a March-based year and 400-year eras. This removes the year search and month walks. A repeat measured 11.086 → 2.258 ms, about 80% less time. The fixture executable grew from 2,728 to 3,416 bytes.

`tests/libraries/formats.nife` checks both endpoints, the February transitions around 1900 and 2400, invalid components and unchanged outputs on failure. A separate exhaustive check on Linux and Windows under Wine enumerated all 3,652,059 dates in years 1–9999, compared the forward conversion with consecutive epoch days from −719162 to 2932896 and checked the inverse for each date.

## Pass 49 results (register placement, bounded pure inlining, register-direct operations)

Integrated CTest: 10/10 passed (`integration`: 118 passed, `windows_runtime=yes`; `applications` both targets; `libraries`, `window`, `engine` passed).

Clean 52-case benchmark comparison (`/tmp/opencode/nife-loop-bench.py pass49-clean p48 pass49 --runs 11 --warmup 3`; each compiler used its own staged libraries):

| Metric | Pass 48 | Pass 49 | Change |
| --- | ---: | ---: | ---: |
| Sum of median run times (52 cases) | 899.435 ms | 713.501 ms | -20.7% |
| Sum of median compile times | 97.722 ms | 96.173 ms | -1.6% |
| Total executable bytes | 241,152 B | 225,032 B | -6.7% |

Selected case medians (all fixture outputs matched byte-for-byte):

| Case | Pass 48 | Pass 49 | Change |
| --- | ---: | ---: | ---: |
| `add` (50M calls to tiny pure helper) | 104.466 ms | 17.530 ms | -83.2% |
| `fillrect` (10x 800x600 FillRect) | 5.268 ms | 3.224 ms | -38.8% |
| `path` (100k long path operations) | 34.734 ms | 22.245 ms | -36.0% |
| `sort` (10x sort 50k packed i32s) | 14.095 ms | 10.534 ms | -25.3% |
| `loop` (20M integer loop) | 20.040 ms | 15.160 ms | -24.4% |
| `strlen` (20M Str.Length loop) | 90.537 ms | 68.889 ms | -23.9% |
| `cond` (guard-rich 20M loop) | 14.328 ms | 11.631 ms | -18.8% |
| `jsonlit` (JSON literal validation) | 23.044 ms | 18.765 ms | -18.6% |
| `json` (5x JSON array validation) | 23.676 ms | 19.600 ms | -17.2% |
| `url` (200x URL encode/decode) | 4.596 ms | 3.811 ms | -17.1% |
| `jsonstr` (10x string/number JSON validation) | 5.677 ms | 4.719 ms | -16.9% |
| `divpow` (20M power-of-two div/mod) | 29.855 ms | 24.926 ms | -16.5% |
| `varint` (200k VarInt write/read cycles) | 7.850 ms | 6.576 ms | -16.2% |
| `audio` (volume/mix/square workload) | 7.236 ms | 6.137 ms | -15.2% |
| `ini` (400x 6 KiB INI lookup) | 4.709 ms | 3.998 ms | -15.1% |
| `hex` (Hex encode + 3 decodes) | 31.537 ms | 26.890 ms | -14.7% |
| `jsonlookup` (5000 key lookups) | 11.421 ms | 9.774 ms | -14.4% |
| `line` (20x50 diagonal lines) | 2.978 ms | 2.563 ms | -13.9% |
| `crc32` (5x 1MB CRC-32) | 7.869 ms | 6.939 ms | -11.8% |
| `image` (Crop/Flip/Resize workload) | 4.832 ms | 4.283 ms | -11.4% |
| `base64` (Base64 encode + 3 decodes) | 40.164 ms | 36.229 ms | -9.8% |
| `endian` (200k mixed endian ops) | 9.926 ms | 8.951 ms | -9.8% |
| `ppm` (PPM encode/decode) | 9.619 ms | 8.739 ms | -9.1% |
| `utf8` (5x 4MB UTF-8 ASCII validation) | 11.734 ms | 10.445 ms | -11.0% |
| `bytescompare` (100 1MB comparisons) | 9.563 ms | 8.595 ms | -10.1% |
| `stats` (10x MinMax+Mean+Variance) | 65.650 ms | 62.219 ms | -5.2% |
| `csv` (200k count+field calls) | 51.803 ms | 49.409 ms | -4.6% |

Small-fixture noise/minor regressions in the batch (stable 31-run recheck where noted): `alloc` ~1.97 → 2.18 ms (+10.3%), `resize` ~2.44 → 2.52 ms (+3.3%), `wav` ~2.89 → 2.97 ms (+2.9%), `strtobuf` ~5.11 → 5.19 ms (+1.6%). Aggregate runtime and size wins are broad; no output regressions.

Pass 49 changes:

- `src/codegen/codegen.cpp`: added function-wide register placement for up to four hot integer/value local slots (RBX, R12, R13, R14; R15 remains reserved for process arguments). `countLoopUses` counts vector/pointer uses inside `while` statements; indirect non-buffer slots and reference-mode/taken slots are excluded, while buffer pointer slots remain eligible. Selected registers are saved to their stack slots at entry and restored at a shared epilogue before `leaveFrame`; explicit returns jump to the epilogue. `loadSlot`/`storeSlotTyped` transparently resolve register-resident slots.
- `src/codegen/codegen.cpp`: bounded inlining (`emitInlineCall`) for non-external, non-unsafe, non-export user functions with a single pure `Return` expression, at most four value parameters, no buffer/void/take return, and an AST budget of 16. Leaf arguments substitute directly; non-leaf arguments evaluate left-to-right once into consecutive spill slots before the inlined expression. Recursive/non-pure bodies remain calls.
- `src/codegen/codegen.cpp`: direct register/immediate integer comparisons (`emitIntComparison`), direct register `+=`/`-=` immediate updates, boolean binary comparisons emitted via setcc, ternary conditions via `emitConditionJumpFalse`, inline buffer accesses using `cmpRrMem` against the length header at `[buffer-8]` and one shared cold `boundsFail_` stub per function (emitted after `leaveFrame`), and `emitLeaf`/`emitRawLeaf` inlining-aware parameter resolution.
- Excluding buffer handles from register placement was measured in isolation and rejected: it regressed `strtobuf` ~17% and `fillrect` ~11% and changed no tested result semantics; owned buffer handles remain register-eligible while their heap contents do not move.
- `tests/cases/inline_values.nife`, `tests/cases/loop_registers.nife`: integration coverage for inlining semantics (recursive functions not inlined, side-effecting `ref` arguments evaluated once left-to-right, mixed 64/32-bit, f32/f64, buffers, indirect argument reading) and register-allocated loop locals with references, nested calls, buffers and early returns (expected exit 42).
- `tests/applications.py`, `tests/apps/bounds.nife`: added out-of-range bounds checks for wide 32-bit accesses, negative offsets and `2147483647` offsets on byte and 32-bit reads/writes (status 101 with exact diagnostic on both targets).
- `README.md`, `lib/README.md`, `src/README.md`, `tests/README.md`: documented register placement, bounded inlining, shared bounds-failure stub, updated codegen limits, bounds coverage, and new integration cases.
- Verified with the pass-49 CTest run (10/10), full clean 52-case benchmarks above, and integrated codegen review (no issues).

## Pass 50 results (native bulk helpers, large-buffer cache and library fast paths)

Two controlled full-suite runs compared pass 49 and pass 50 with each compiler's own staged libraries and opposite case order, 9 runs after 2 warmups. All 53 deterministic fixture outputs matched. Median total runtime fell from 716.734 ms to 622.412 ms (-13.2%; reverse order 712.535 -> 621.887 ms, -12.7%). Executable bytes fell from 225,032 to 223,480 (-0.7%), and compile time stayed flat (95.943 -> 96.212 ms). The largest reproducible changes:

| Case | Pass 49 | Pass 50 | Change |
| --- | ---: | ---: | ---: |
| `adler` | 16.642 ms | 6.341 ms | -61.9% |
| `stats` | 62.674 ms | 27.025 ms | -56.9% |
| `csv` | 50.055 ms | 23.933 ms | -52.2% |
| `alloc` | 2.255 ms | 1.266 ms | -43.9% |
| `wav` | 2.991 ms | 1.985 ms | -33.6% |
| `image` | 4.289 ms | 3.016 ms | -29.7% |
| `utf8` | 10.379 ms | 8.010 ms | -22.8% |
| `hex` | 26.949 ms | 20.999 ms | -22.1% |
| `strtobuf` | 5.262 ms | 4.172 ms | -20.7% |
| `base64` | 35.685 ms | 29.041 ms | -18.6% |
| `bytescompare` | 8.611 ms | 7.018 ms | -18.5% |
| `ppm` | 8.781 ms | 8.028 ms | -8.6% |
| `sort` | 10.511 ms | 9.926 ms | -5.6% |

Pass 50 changes:

- `src/frontend/builtins.h`, `src/codegen/x64.{h,cpp}`, `src/codegen/runtime_memory.cpp`: add `Buffer.AsciiEnd`, shared bounded SSE2 `Buffer.IsHex`/`Buffer.IsBase64` prefix validation, native SSE2 `Buffer.Adler32` (16-byte prefix/weighted-column accumulators, 2,048-byte deferred modulo chunks and scalar tail), and ordered scalar SSE2 `Buffer.Variance32` (signed `i32` to `i64` sum, `f64` mean, element-order compensated variance, exact `4`-byte reads). All use volatile registers, preserve both ABIs and never read past the buffer.
- `runtime_memory.cpp` allocator: retain one medium cached block up to 528,368 bytes and one large block up to 2,101,232 bytes alongside the existing 64 KiB free list; oversized or displaced blocks are freed, reused blocks are cleared over the rounded 16-byte span of the requested length after releasing the shared lock, and full slots free incoming blocks. Public `Buffer.New` zero-fill behavior and locking are unchanged.
- `lib/Checksum.nife`, `lib/Statistics.nife`, `lib/Utf8.nife`, `lib/Text.nife`, `lib/Hex.nife`, `lib/Base64.nife`, `lib/Csv.nife`: delegate Adler-32 and variance to native helpers; skip UTF-8 ASCII runs via `Buffer.AsciiEnd`; scan 4-byte whitespace words in `Text.Trim`; validate codec prefixes with SSE2 and use zero-based decode maps; skip pairs of short comma fields per 32-bit read in CSV count/parse.
- `tests/cases/ascii_end.nife`, `tests/cases/buffer_alloc.nife`, `tests/libraries/binary.nife`, `tests/libraries/math.nife`, `tests/libraries/formats.nife`, `tests/libraries/text.nife`, `tests/run_tests.py`, `tests/engine.py`: add scalar and bit-exact oracles, invalid/capacity/unchanged-output cases, both cached-slot reuse/zero-fill/isolation/oversize checks, shared-library concurrency probes and one Linux `mprotect` guard probe covering all five new helpers at an exact page end. `tests/bench/trim.nife` and `tests/bench.py` add a long mixed-whitespace fixture. `README.md`, `lib/README.md`, `src/README.md`, `tests/README.md` updated.
- Isolated comparisons used the same baseline compiler with staged libraries; deterministic outputs and artifact hashes matched. Focused 13-run checks confirmed the wins; the `text` fixture rose 7.047 -> 7.754 ms because the allocator expansion shifted its otherwise instruction-identical hot functions by 0x70 bytes, while sub-millisecond `jsonstr`/`textreplace` changes stayed within short-case variance. Revisit runtime function alignment in a later compiler pass.
- Full non-GPU CTest, Linux and Windows target checks, package builds and smoke tests cover both branches.

## Next targets (pass 51)

Evaluate the next layer after these wins: faster JSON/CSV/INI delimiter and string classification helpers, remaining Base64/Hex encode paths, Statistics MinMax/Mean vectorization with exact outputs, broader allocator reuse/zeroing policy, loop bounds-check hoisting in codegen, and the language/compiler medium targets recorded in `plans/massive-improvements.md`. Record rejected experiments and keep publishing each accepted batch to both branches.

## Pass 51 results (native Statistics MinMax/Mean and JSON whitespace scan)

Controlled comparisons used `/tmp/opencode/nife-loop-bench.py` with pass 50/refactor baseline `p51-base` and candidate `p51-cand2`, each with its own staged libraries, 53 fixtures including examples, 9 runs after 2 warmups, forward and reverse case order. All 53 deterministic outputs matched. Aggregate median runtime fell from 648.544 to 635.259 ms forward (-2.0%) and 646.814 to 630.596 ms reverse (-2.5%); executable bytes fell from 225,160 to 223,032 B (-0.9%) and compile medians were flat. The forward run had one transient `buffer` outlier (8.381 -> 13.063 ms); three direct reversed 11-run pairs returned `buffer` to 8.33-8.45 ms with identical 1,960-byte output, unrelated to any changed code path.

| Case | Baseline | Pass 51 | Change |
| --- | ---: | ---: | ---: |
| `stats` (10x MinMax+Mean+Variance on 500k i32s) | 26.561 ms | 20.033 ms | -24.6% |
| `json` (JSON array validation) | 19.493 ms | 14.885 ms | -23.6% |
| `jsonlit` (JSON literal validation) | 19.238 ms | 14.111 ms | -26.7% |
| `jsonlookup` (5000 key lookups) | 9.754 ms | 8.839 ms | -9.4% |
| `jsonstr` (10x string/number JSON validation) | 4.591 ms | 4.317 ms | -6.0% |

Pass 51 changes:

- `src/frontend/builtins.h`, `src/codegen/x64.{h,cpp}`, `src/codegen/runtime_memory.cpp`: add `Buffer.MinMax32`, `Buffer.Mean32`, and `Buffer.SkipJsonSpace`. `MinMax32` processes four signed `i32` lanes per 16-byte block with `pcmpgtd`/SSE2 select blends and a scalar tail; `Mean32` sign-extends lanes with `pcmpgtd` against zero plus `punpckldq`/`punpckhdq`/`paddq`, accumulates exact `i64` sums, scalar-tails, converts once to `f64` and divides by count; both reject empty/misaligned buffers and leave outputs unchanged on failure. `SkipJsonSpace` validates `0 <= start <= end <= length`, returns `-1` on invalid bounds, fast-returns non-whitespace, skips 16-byte all-space blocks within bounds, and accepts only `0x20/0x09/0x0A/0x0D`. New `paddq`/`pcmpgtd`/`punpckldq`/`punpckhdq` encoders use existing `packedReg`. Helpers use volatile GPRs and XMM0-5 only and preserve both Linux SysV and Windows x64 ABIs.
- `lib/Statistics.nife`, `lib/Json.nife`: `MinMax`/`Mean` delegate to the new native helpers; `Variance` remains on `Buffer.Variance32`. Remove private `Json.Space` in favor of `Buffer.SkipJsonSpace` at every call site and remove the duplicated trailing 16-space loop in `IsValidBytes`.
- `tests/libraries/math.nife`, `tests/libraries/formats.nife`, `tests/cases/skip_space.nife`, `tests/run_tests.py`: add MinMax/Mean oracle checks for counts 1-33, extremes/equal/negative/alternating buffers and unchanged outputs on failure; direct whitespace range/limit/VT/FF checks; an exhaustive range oracle test case; and exact-page-end guard probes for all three helpers. `README.md`, `lib/README.md`, `src/README.md`, `tests/README.md` updated.
- Rejected prototype: register-direct read-modify-write lowering in `src/codegen/codegen.cpp` (`x op= pure_rhs`, `x = x op pure_rhs`) produced no reproducible gain on `loop` or `cond` (results within +/-5% noise across forward/reverse runs, no reliable binary-size change beyond 16 B) and added ~80 lines of special-case code; reverted along with its probe test.

## Next targets (pass 52)

Evaluate zero-copy Path string scans via bounded reverse-match helpers, canonical loop bounds-check elimination or one-buffer length caching in codegen, Base64/Hex decode paths, CSV/INI delimiter classification, and broader allocator/media reuse or vectorization recorded in `plans/massive-improvements.md`. Record rejected experiments and keep publishing each accepted batch to both branches.

## Pass 52 results (zero-copy Path reverse scans)

Controlled 53-fixture comparison of pass 51 baseline `p52-base` vs candidate `p52-cand` (each compiler with its own staged libraries, 7 runs after 2 warmups): all outputs matched, `path` fell from 20.310 to 18.338 ms (-9.7%) and its executable shrank 624 B (4,128 -> 3,504 B). A focused 15-run recheck measured `path` 20.253 -> 17.992 ms (-11.2%). Full-suite aggregate median runtime moved 631.918 -> 626.477 ms (-0.86%, effectively the `path` delta plus run noise) and total executable bytes 223,032 -> 222,408 B; unrelated fixtures have +0 B changes.

Pass 52 changes:

- `src/frontend/builtins.h`, `src/codegen/x64.{h,cpp}`, `src/codegen/runtime_memory.cpp`: add `Str.LastByte(str, start, end, byteA, byteB)` and `Str.LastNotByte(...)`. Both validate `0 <= start <= end <= Str.Length(str)` (else `-1` without reading), scan backward in safe 16-byte blocks only while remaining >= 16 with broadcast low-byte patterns, `pcmpeqb`/`por`/`pmovmskb`, `bsr` highest match for equal or complemented mask for not-equal, and scalar byte tail; frames preserve SysV/Windows alignment/shadow space and the Windows fifth argument at `[rsp+40]`. New `bsrRr` encoder (`0F BD /r`). Only volatile GPRs and XMM0-3 used.
- `lib/Path.nife`: remove private `Str.ToBuffer` conversions; `IsAbsolute`/`HasDrive`/`FileNameStart`/`DirectoryLength`/`ExtensionStart` compute one `Str.Length` and direct drive/root bytes, delegating reverse separator/dot searches to the new builtins. Edge behavior for empty/trailing/root/UNC/mixed-separator paths preserved.
- `tests/libraries/text.nife`, `tests/cases/reverse_scan.nife`, `tests/run_tests.py`: add exact edge-path checks, exhaustive range oracle for both helpers (same bytes, masked args, NUL/non-ASCII boundaries), and a Linux page-guard probe across page-edge string offsets and multi-block scans. `RELEASE_GUIDE.md` added for versioned release procedure.

## Next targets (pass 53)

Evaluate native large-path Base64/Hex encode/decode kernels or native CSV count/field scanners (both preserve existing small paths, validation order, exact destinations and bounds), then canonical loop bounds-check elimination or length caching in codegen and broader allocator/media reuse. Record rejected experiments and keep publishing each accepted batch to both branches.

## Pass 53 results (native CSV count and field scanners)

Controlled 53-fixture comparison of pass 52 baseline `p53-base` vs candidate `p53-cand` (each with own staged libraries, 7 runs after 2 warmups): all deterministic outputs matched. `csv` fell 22.088 -> 12.338 ms (-44.1%) in the focused 15-run check and executable shrank 784 B (4,048 -> 3,264 B); full-suite aggregate median runtime 632.801 -> 617.561 ms (-2.4%), total executable bytes 222,408 -> 221,624 B, compile medians 94.785 -> 92.518 ms. Unrelated fixtures have +0 B changes.

Pass 53 changes:

- `src/frontend/builtins.h`, `src/codegen/runtime_memory.cpp`: add `Buffer.CsvCount(in row) -> i32` and `Buffer.CsvField(in row, index, ref dest) -> i32` emitted by one parameterized `bufferCsv` helper. Mirrors the exact state machine: 4-byte pair skip for two short single-byte fields, quote/doubled-quote handling, malformed quote/LF/CR rejection, field-count overflow guard, progressive destination writes with capacity check, negative index rejection and final `index < field` result. Signed-extended header lengths, pointer-bounded loads/writes, volatile GPRs only, no frame/calls/XMM, both ABIs.
- `lib/Csv.nife`: `CountBytes` and `FieldBytes` delegate to the new builtins; dead private `Parse` removed; string wrappers unchanged.
- `tests/libraries/formats.nife`, `tests/cases/csv_oracle.nife`, `tests/run_tests.py`: add large/quoted/NUL/high-byte/capacity/partial-write edge cases, deterministic LCG oracle over generated malformed/valid rows and all indices/capacities, and Linux PROT_NONE row/destination guard-page probes across scalar/pair boundaries. Full non-GPU CTest 10/10 and Linux/Windows library suites passed.

## Next targets (pass 54)

Implement safe codegen bounds-check elimination for freshly allocated constant-length buffers and duplicate same-index check elision, plus negative-literal folding and immediate forms, targeting `hex`, `base64`, `crc32`, `audio` and `image` without changing failure semantics. Record rejected experiments and keep publishing each accepted batch to both branches.

## Pass 54 results (known-length/duplicate bounds elision and negative literals)

Controlled 53-fixture comparison of pass 53 baseline `p54-base` vs candidate `p54-cand2` (each with own staged libraries, 7 runs after 2 warmups, forward and reverse order): all deterministic outputs matched. Full aggregate median runtime 622.116 -> 615.009 ms forward (-1.1%) and 619.788 -> 614.107 ms reverse (-0.9%); total executable bytes 221,624 -> 219,384 B (-2,240 B, -1.0%). Reproducible focused gains:

| Case | Baseline | Pass 54 | Change |
| --- | ---: | ---: | ---: |
| `hex` (Hex encode + 3 decodes) | 20.704 ms | 19.210 ms | -7.2% |
| `base64` (Base64 encode + 3 decodes) | 28.775 ms | 26.570 ms | -7.7% |
| `crc32` (5x 1MB CRC-32) | 6.968 ms | 6.615 ms | -5.1% |
| `audio` (volume/mix workload) | 6.445 ms | 6.043 ms | -6.2% |
| `jsonstr` (10x string/number JSON validation) | 4.289 ms | 4.048 ms | -5.6% |

Pass 54 changes:

- `src/codegen/codegen.cpp`: track `knownLength_` for direct local `Buffer.New(constant)` <= INT_MAX and `valueBounds_` for nonnegative scalar locals proven through `IntLit`, direct `Var`, integer `Cast`, `$Buffer.ReadByte`, masks, bounded shifts, `Plus` and `Pipe` (overflow rejected). Inline buffer checks skip entirely when the index bound fits, otherwise use a 32-bit immediate unsigned compare against `length - width`; `length < width` keeps the original 64-bit check. Shared failure stub/message/exit behavior remains.
- `src/codegen/codegen.cpp`: straight-line duplicate-check cache keyed by direct buffer/index variable slots and max width, skipped only when an earlier emitted check covers the later access on the same path; invalidated on index updates, generic calls, control-flow boundaries, take/scope exit. Every generic non-inline call is a full state barrier; loops that may execute unsafe/extern calls or generic calls suspend proofs for the whole loop so earlier accesses cannot rely on stale state after later-iteration mutation; unsafe functions/blocks and `inlineCall_` disable state tracking. Flow joins intersect constant lengths and keep maximum upper bounds.
- `src/codegen/codegen.cpp`: fold negative integer literals (`Unary Minus(IntLit)`) into single masked `movRi` leaves and exact signed-32-bit immediate operands, preserving 32-bit zero-extension and 64-bit wraparound.
- `tests/cases/known_bounds.nife`, `tests/cases/neg_literals.nife`, `tests/apps/bounds.nife`, `tests/applications.py`: add positive edge/boundary cases and runtime failure regressions (negative/max/wide/constant-buffer/ref-call/register-update/loop-call/loop-header-mutation ops) verified on both targets with status 101 and exact diagnostic. Full non-GPU CTest 10/10 passed.
- Rejected/deferred from this pass: loop-induction guard elimination (`len - idx >= K` across canonical loops), SIB indexed addressing, and interprocedural length tracking. They need larger proof surface; measure separately later.

## Next targets (pass 55)

Evaluate native large-path Base64/Hex encode/decode kernels on top of the codegen wins, then canonical loop-induction bounds proofs or SIB indexed addressing, and broader allocator/media reuse recorded in `plans/massive-improvements.md`. Record rejected experiments and keep publishing each accepted batch to both branches.

## Pass 55 results (native SSE2 whitespace trim scans)

Controlled 53-fixture comparison of pass 54 baseline `p55-base` vs candidate `p55-cand` (each with own staged libraries, 7 runs after 2 warmups): all outputs matched, `trim` fell 28.676 -> 4.435 ms (-84.5%; focused 11-run 28.877 -> 4.494 ms, -84.4%), `text` stayed within noise (+2.4%), and full-suite aggregate median runtime fell 618.492 -> 589.168 ms (-4.7%) with total executable bytes 219,384 -> 219,368 B.

Pass 55 changes:

- `src/frontend/builtins.h`, `src/codegen/runtime_memory.cpp`: add `Buffer.SkipSpace(in buffer, start, end) -> i32` and `Buffer.TrimEndSpace(in buffer, start, end) -> i32`. Validate signed `0 <= start <= end <= length` (invalid returns `-1` without reads); forward/backward 16-byte SSE2 blocks classify bytes as whitespace iff signed `byte > 8 && 14 > byte` or `byte == 0x20` (exactly 9..13 and 32; bytes >=128 excluded), using `pcmpgtb`/`pcmpeqb`/`pand`/`por`/`pmovmskb` and `bsf`/`bsr`, plus scalar tails. Volatile GPRs + XMM0-3 only, no frame/calls, both ABIs.
- `lib/Text.nife`: `Trim` delegates leading/trailing scans to the new builtins and keeps `Buffer.New`/`Buffer.Copy` core copy; dead private `Space`/`SpaceWord` removed. Public whitespace set and NUL/high-byte behavior preserved.
- `tests/libraries/text.nife`, `tests/cases/trim_space.nife`, `tests/run_tests.py`: direct range/edge/oracle and invalid-bound tests, LCG trim/range/copy oracle, and Linux PROT_NONE page-end probes for both helpers and Text.Trim. Full non-GPU CTest 10/10 passed.

## Next targets (pass 56)

Evaluate native large-path Base64/Hex encode/decode kernels, then canonical loop-induction bounds proofs or SIB indexed addressing, and broader allocator/media reuse or output formatting/buffering candidates recorded in `plans/massive-improvements.md`. Record rejected experiments and keep publishing each accepted batch to both branches.

## Pass 56 results (native Base64/Hex codec kernels)

Combined pass 56-58 controlled comparison of pass 55 baseline `p56-base` vs candidate `p56-58-cand` (each with own staged libraries, 7 runs after 2 warmups; examples compiled from current source for both): all outputs matched, full aggregate median runtime 585.439 -> 557.535 ms (-4.8%), total executable bytes 220,808 -> 215,544 B (-5,264 B). Codec gains: `base64` 26.203 -> 14.039 ms (-46.4%; binary 9,672 -> 7,720 B), `hex` 19.195 -> 10.960 ms (-42.9%; binary 5,224 -> 4,312 B). Small codec paths stayed within noise (`smallencode` -1.8%, `smalldecode` -1.3%) and shrank binaries.

Pass 56 changes:

- `src/frontend/builtins.h`, `src/codegen/runtime_memory.cpp`, `src/codegen/x64.{h,cpp}`: add `Buffer.Base64Encode`, `Buffer.HexEncode`, `Buffer.Base64Decode`, `Buffer.HexDecode` with full all-length validation/contracts and stack encode/decode maps; add minimal `movLoadIndexed8` SIB encoder for map lookups. Decode helpers use exact validation order (`len==0`, modulo/odd, padding, capacity, `$Buffer.IsBase64`/`$Buffer.IsHex`, padding bits) and no destination writes on failure; encode helpers validate 64-bit capacity and return false unchanged on short result. Only volatile GPRs, aligned frames with Windows shadow space around validator calls.
- `lib/Base64.nife`, `lib/Hex.nife`: keep small paths (`EncodeSmall`/`DecodeSmall`, Hex small encode/decode) unchanged and delegate large paths to helpers; remove dead large maps/loops.
- `tests/libraries/binary.nife`, `tests/cases/codec_oracle.nife`, `tests/run_tests.py`: add direct helper/large boundary/padding/capacity/sentinel tests, LCG oracle lengths 0..160, and Linux PROT_NONE codec page guard. Full non-GPU CTest 10/10 and Linux/Windows library tests passed.

## Pass 57 results (example pixel/audio loops)

- `examples/landscape.nife`: direct `Buffer.Read32`/`Write32` row loops for Sky/Lake replacing ~391k Graphics pixel validation calls, and literal-scale `Mix` helpers (`Mix96/120/162/168/256/60000`) removing runtime divisions. Same-compiler source comparison: landscape 9.453 -> 6.93 ms (~-27%); BMP hash exact (`bed931cd...`, 1,440,054 B).
- `examples/tone.nife`: fixed-rate `Note` constants (44100/22050/441/43659) enabling magic-number division and two-sample packed writes with exact Audio.SetSample clamping; tone 2.297 -> 1.304 ms (-43.2%); WAV hash exact (`078861f3...`, 132,344 B).
- `examples/terrain.nife`: direct row pixel writes; PPM hash exact (`e345a379...`, 172,815 B); source-level gain small (~0.7%).

## Pass 58 results (Path extension scan and exact reciprocal scaling)

- `lib/Path.nife`: `ExtensionStart` last-byte check uses `Str.LastByte(path, length - 1, length, 46, 46) >= 0`, removing a full scalar `Str.ByteAt` scan (~one third of Path helper instructions). Combined `path` 18.149 -> 10.730 ms (-40.9%; earlier 9-run 18.102 -> 10.506 ms -42.0%); binary +32 B; all edge tests exact.
- `lib/Noise.nife`, `lib/Random.nife`: replace exact `/ 9007199254740992.0` with `* 1.1102230246251565e-16` (`2^-53` bits `0x3CA0000000000000`), removing ~1.38M `divsd` ops in terrain; combined terrain -2.9% (17.504 -> 16.995 ms); bit-exact `F64.Bits` tests added for Value2D/Random.Unit.
- Tests: Path edge cases in `text.nife`, exact reciprocal/Noise/Random bits in `math.nife`; Linux/Windows/Wine tests passed.

## Next targets (pass 59)

Evaluate compact JSON delimiter fast paths, two-digit `Numbers.FormatI64` formatting, codegen SIB indexed addressing/loop-induction bounds proofs and immediate multiply strength reduction/R15 register allocation, and allocator uninitialized/internal buffer reuse recorded in `plans/massive-improvements.md`. Record rejected experiments and keep publishing each accepted batch to both branches.

## Pass 59 results (compact JSON delimiter fast paths)

Isolated staged-compiler benchmark (`tests/bench.py --filter json --runs 11 --warmup 2 --no-examples`, paired before/after): `json` 14.848 -> 11.823 ms (-20.4%; repeat 11.722), `jsonlit` 15.047 -> 9.629 ms (-36.0%; repeat 9.654), `jsonlookup` 9.222 -> 8.321 ms (-9.8%; repeat 8.298), `jsonstr` 4.030 -> 3.982 ms (-1.2%, noise). Outputs unchanged; binaries grew ~624-1,424 B due to compact fast-path code.

Pass 59 changes:

- `lib/Json.nife`: after parsing a value/container item, peek the next byte; accept compact close/comma directly, call native `Buffer.SkipJsonSpace` only for exact JSON whitespace (`0x20/0x09/0x0A/0x0D`), and reject unexpected bytes. Similar fast paths for object key/colon/value-start tokens and `FindKey` compact lookups; preserve depth 64, malformed rejection, UTF-8/escaped keys, lookup offsets and unchanged failure outputs.
- `tests/cases/json_compact.nife`, `tests/libraries/formats.nife`: exhaustive whitespace-gap variants (including VT/FF rejection), compact/spaced containers, 64/65 nesting, malformed/trailing data, escaped/UTF-8 keys, all lookup APIs and sentinel failure checks. Linux + Windows/Wine tests passed.

## Pass 60 results (two-digit FormatI64 emission)

`lib/Numbers.nife` now emits two decimal digits per `/100` quotient using `tens = (r * 205) >> 11` and `ones = r - tens * 10`, preserving exact thresholds/sign/capacity/return semantics and `INT64_MIN`. Exhaustive 0..99 magic check had 0 mismatches; staged benchmark `i64fmt` 8.921 -> 6.540 ms (-26.7%), output `566513766` identical, binary 2,952 -> 3,288 B (+336 B). `tests/cases/number_format_oracle.nife` adds LCG/boundary/powers-of-ten/min-max naive reference checks and capacity/sentinel tests; Linux + Windows/Wine `text.nife` and oracle passed.

## Next targets (pass 61)

Evaluate SIB indexed buffer access, multiply strength reduction, console formatting/stdout fast path, allocator uninitialized reuse and R15 fifth loop register; record accepted/rejected measurements before publishing.

## Pass 61 results (SIB indexed access and multiply strength)

- `src/codegen/x64.{h,cpp}`: added shared ModRM+SIB helper and indexed load/store encoders (32/64-bit and byte widths, scale support prepared, REX W/R/X/B with forced REX for low-byte registers, RBP/R13 disp0 forced disp8, index RSP rejected while R12 index allowed); preserved pass-56 `movLoadIndexed8` wrapper.
- `src/codegen/codegen.cpp`: `emitInlineBufferAccess` now uses indexed load/store directly (removes `add R11,buffer` per access); integer multiply by immediate strength-reduces 0→xor, 1→noop, -1→neg, positive power-of-two→shift, falling back to `imulImm`.
- Tests: `tests/unit/binary_tests.cpp` exact encoder byte assertions (bases RSP/R12/RBP/R13, indexes, disp boundaries, low-byte registers), `sib_registers.nife`, `multiply_immediates.nife`; Linux/Windows/Wine focused cases passed; selected fixture checks showed buffer 8.477→7.961 ms, image 2.864→2.704 ms, endian 9.496→9.343 ms, binaries smaller 16–32 B on non-console fixtures (combined after pass62 offsets).
- Deferred: canonical loop-induction bounds proofs and R15 fifth loop register (designs complete, later pass).

## Pass 62 results (two-digit console formatting and stdout fast path)

- `src/codegen/runtime_io.cpp`: decimal conversion now emits two digits per `/100` quotient using exact `(r * 205) >> 11` tens split with arithmetic ASCII pair generation (no 400-byte table); `print` uses an aligned frameless stack buffer (40 B Linux / 72 B Windows incl. shadow); `$Io.Stdout` is a dedicated lean write helper (Linux leaf syscall loop, Windows frame with shadow), preserving EINTR, partial-write, zero-length no-syscall, immediate error behavior and no cross-call buffering. `io` routes stdout buffer writes through the helper while File/Stderr stay generic.
- Tests: `tests/apps/console.nife` + `tests/applications.py` exact 211-byte formatted parity, 2 MiB bulk stdout parity, empty writes, closed-pipe immediate false/exit 10, `/dev/full` error and empty-console success, `native_flush`; Linux + Wine applications suites passed.
- Benchmarks: arithmetic variant `intfmt` 48.619→46.815 ms (-3.7% wall; user instructions -35.8%, user cycles -28.6%), binary 1,264→1,456 B (+192 B). The earlier 400-byte table variant gave 4.8% wall but +496 B to every numeric-console binary and was replaced for size efficiency. Accepted as near-threshold improvement on the largest fixture (48 ms, mostly fixed syscall floor).
- Combined passes 59-62 final comparison vs pass 56-58 baseline (`p56-58-cand` -> `p59-62-final`, 7 runs after 2 warmups): all outputs matched; aggregate runtime 555.765 -> 550.086 ms (-1.0%); target gains `json` -12.7%, `jsonlit` -33.6%, `jsonlookup` -14.0%, `i64fmt` -27.9%, `intfmt` -3.2%; binary +6,784 B across suite from compact JSON code + console fast paths (offset partially by SIB/multiply shrink). Full non-GPU CTest 10/10 passed.

## Pass 63 results (bounds-proof epoch fix, allocator reuse and R15 loop register)

- `f63927f` fix: `emitInlineBufferAccess` now revalidates the proof epoch after index/value evaluation, so a side-effecting index call that shrinks/mutates the buffer can no longer reuse a stale known-length immediate bound. Reproducer in `tests/apps/bounds.nife` (`index-call`, also registered in `tests/applications.py`) exited `0` on the old compiler and exits `101` with `buffer index out of bounds` after the fix; `ref-no-effect` still passes.
- Allocator (`runtime_memory.cpp`, `builtins.h`, `sema.cpp`, `lib/Wav.nife`): two medium cache slots (data offsets 16/24) and two large slots (32/40) selected best-fit under the shared lock, with release into first empty slot and incoming free when both full. Added unsafe-gated `Buffer.NewUninitialized` (E0380 outside unsafe block/function) sharing allocation/failure/ownership semantics without zeroing cached bytes. `$Str.ToBuffer` and `Wav.Encode`/`Decode` (via private safe wrapper) use it after proving full overwrite; `Buffer.New` remains fully zero-filled. Library switches for `Audio.Square`, `Ppm.Encode`, `Sort` temp, `Checksum` table, `Hex.Encode`, `Bytes.Slice`, `Base64.Encode` were measured and reverted (no consistent >=5% win or binary/proof-state regression); `Ppm.Load` was rejected as not fully overwritten.
- R15 loop register (`codegen.cpp`, `runtime.h`, `runtime_args.cpp`): process-args pointer moved from R15 to runtime data offset 48, initialized on Linux static, Linux dynamic CRT, and Windows entry stubs; stub data fixups now copied into the module. Loop pool now `RBX,R12,R13,R14,R15`. Added `tests/cases/r15_loop.nife`, `tests/apps/args_r15.nife` (harness args `alpha beta` and no-args exit 10), and exact-byte R15 SIB base/index tests in `tests/unit/binary_tests.cpp`.
- Tests: `tests/cases/buffer_alloc.nife` extended for two-slot best-fit/reverse-order/third-block/boundary/zero-fill; new `tests/cases/buffer_uninit.nife`; `tests/engine.py` shared allocator probe expanded to both slot classes under concurrent Linux/Wine load. Focused Linux/Wine case/library/engine checks passed.
- Controlled 53-fixture comparison (`p59-62-base` -> `p63`, 7 runs after 2 warmups, all outputs/artifacts matched): aggregate runtime 549.497 -> 540.843 ms (-1.6%), binary 222,328 -> 230,496 B (+8,168 B, mostly allocator runtime growth ~112 B/program). Wins: `wav` 2.015 -> 1.009 ms (-49.9%), `alloc` 1.384 -> 1.193 (-13.8%), `ppm` 7.732 -> 7.079 (-8.4%), `image` 2.895 -> 2.607 (-9.9%), `bytescompare` 8.528 -> 6.754 (-20.8%), `bytescopy` 4.696 -> 4.315 (-8.1%), `strtobuf` 4.597 -> 4.326 (-5.9%), `sort` 9.893 -> 9.399 (-5.0%), `url` 3.598 -> 3.415 (-5.1%), `line` 2.707 -> 2.562 (-5.4%), `example-landscape` 7.320 -> 6.867 (-6.2%); R15 probes were ~0-1% (capacity/headroom, neutral suite) and `Noise.Fbm2D` reciprocal scaling prototype was rejected (-0.5%, +48 B). An 11-run recheck of 18 affected/noisy fixtures confirmed `wav` -44.8%, `ppm` -13.7%, `bytescompare` -17.9%, `bytescopy` -9.9%, `alloc` -5.8%, `strtobuf` -5.2%, `url` -6.2%, with initial `textreplace`/`fillrect`/`trim`/`crc32` swings settling to -1.2%/-0.3%/+1.0%/0.0%.
- Deferred/rejected: canonical loop-induction bounds proofs (plan `pass64-loop-bounds.md`), JSON scanners (`pass65-json-scanners.md`), hardware Math/float cleanup (`pass66-float-math.md`). Full non-GPU CTest 10/10 passed.

## Next targets (pass 64)

Implement canonical loop-induction bounds proofs per `plans/pass64-loop-bounds.md` with negative runtime cases and disassembly verification; then JSON scanning (pass 65) and hardware Math/float codegen (pass 66). Record rejected experiments and keep publishing each accepted batch to both branches.

## Pass 64 results (canonical loop-induction and relative buffer-length bounds)

- `src/codegen/codegen.cpp`: added conservative loop proof analysis for effect-free `while` loops: one nonnegative local `i32` induction with tail update step `S >= 1`, whole-loop mutation scan rejecting condition assignments/indirect/take/unsafe, absolute guard facts (`i < X`, `i <= X`, reversed forms, `X - i >= K`, `K <= X - i`, `i + K < X`/`<=` with overflow limits), and relative facts from `i32 len = Buffer.Length(in b)` aliases (`i < len`, `len - i >= K`). Relative accesses with index `i` or `i + C` skip the dynamic header check when `C + width <= slack`; buffer/length alias facts are tracked in FlowState (join/restore), invalidated on writes/take/drop/calls/unsafe/indirect writes, and preserved selectively across unmutated outer facts of nested effect-free loops. `$Buffer.New`/`$Buffer.NewUninitialized` no longer act as proof barriers for existing scalar/header facts.
- Tests: new `tests/cases/loop_bounds.nife` (absolute byte/word guards, bounded locals, joins, table loop, relative word/offset/byte loops) passed Linux+Wine; new negative bounds ops in `tests/apps/bounds.nife` + `tests/applications.py` cover mutable guard limits, weak byte/word guards, negative start, mid-body update, wrong alias buffer, alias slack too small, mutated alias, alias negative start, and wrapping `i + K` guard with large step (`loop-overflow-plus`), all exiting `101` with exact diagnostic. Integrated review caught the plus-guard offset overflow budget, fixed via `overflowOffset` in the proof gate.
- Disassembly probes verified both immediate and dynamic bounds checks removed in absolute/relative loops. Benchmarks vs pass63: targeted 11-run medians `audio` 5.845 -> 5.715 ms (-2.2%), `crc32` 6.178 -> 6.047 (-2.1%), `buffer` 8.389 -> 8.017 (-4.4%), `sort` 9.681 -> 9.459 (-2.3%); full 53-fixture aggregate within noise, binaries -112 B. Accepted as measured small library wins plus broad bounds-proof capability; integrated full non-GPU CTest passed all 10 tests (with applications timeout raised to 480 s).

## Next targets (pass 65)

Land JSON scanner optimizations per `plans/pass65-json-scanners.md` (library number/key scans and native SSE2 `Buffer.JsonStringEnd`), then hardware Math/float codegen (pass 66). Record rejected experiments and keep publishing each accepted batch to both branches.

## Pass 65 results (JSON number, string and key scanning)

- `lib/Json.nife`: `NumberEnd` reads integer/fraction/exponent digit runs 4 bytes at a time with guarded SWAR digit-lane checks (`w ^ 0x30303030`, high-bit mask plus `((x | 0x80808080) - 0x0A0A0A0A)`) and scalar tails, preserving leading-zero/`-0`/required-fraction/exponent rules. `FindKey` validates and matches each key in one pass (4-byte plain-ASCII words, scalar escape/surrogate/UTF-8 decoding; mismatch sets a flag but still validates the remainder of malformed keys) and skips simple scalar/member values inline instead of calling `Value` per member. String values/container keys call `Buffer.JsonStringEnd`.
- `src/frontend/builtins.h`, `src/codegen/runtime_memory.cpp`: added `Buffer.JsonStringEnd(in buffer, start, n) -> i32` frameless SSE2 helper: validates `0 <= start < n <= Buffer.Length` and opening quote, scans 16-byte blocks only while remaining >=16 using signed `pcmpgtb 0x20` (controls and high bytes), quote/backslash `pcmpeqb`/`por`/`pmovmskb`/`bsf`, and scalar tail with exact escape (`\" \\ \/ \b \f \n \r \t \uXXXX`) and UTF-8 strict validation (width/overlong/surrogate/>U+10FFFF), returning index after closing quote or `-1`. Uses only volatile GPRs/XMM0-5, no reads past `n`, both ABIs.
- Tests: new `tests/cases/json_scan.nife` covers string lengths 15/16/17/31/32/33, controls `0x00`/`0x1F`, `0x20`/`0x7F`, escape/hex truncation, lone surrogates, UTF-8 crossing 16-byte blocks, number grammar/chunk boundaries/high bytes, key lengths 0..33, escapes/surrogate/UTF-8/malformed nonmatching keys and unchanged sentinels; `tests/run_tests.py` adds a Linux PROT_NONE 4080-byte `Buffer.JsonStringEnd` guard probe. `json_scan` + existing formats/json_compact suites passed Linux and Windows/Wine.
- Benchmarks vs pass63/64 (`p63-cand` -> integrated `p64p65` staged compiler, 7-run 53-fixture full suite; all outputs matched): `jsonstr` 3.995 -> 2.748 ms (-31.2%, binary -712 B), `jsonlookup` 8.015 -> 6.881 ms (-14.1%, +1,840 B for inlined key/value path), `json` 11.895 -> 11.865 (-0.3%, -712 B), `jsonlit` 9.309 -> 9.201 (-1.2%, -712 B); combined aggregate 542.128 -> 539.655 ms (-0.5%), binaries 230,496 -> 230,088 B (-408 B). Specialist isolated 11-run run matched: `jsonstr` 4.082 -> 2.694 (-34.0%), `jsonlookup` 7.856 -> 6.731 (-14.3%). Full non-GPU CTest passed all 10 tests (applications timeout raised to 480 s after a slow-host 300 s timeout; engine re-run after clearing `/tmp` disk pressure).

## Next targets (pass 66)

Land hardware Math and float codegen per `plans/pass66-float-math.md`: benchmark fixtures + exact oracles first, then negative FloatLit folding, `F64.Sqrt`/`F64.Abs` hardware builtins with Math delegation/inlining, exact power-of-two float division lowering, and safe constant folding. Record rejected experiments and keep publishing each accepted batch to both branches.

## Pass 66 results (hardware Math and float codegen)

- Fixtures/tests: added `tests/bench/floatmath.nife` (900k Math.Sqrt/Abs checksum), `tests/bench/floatops.nife` (300k f32/f64 recurrence with negative literals, dynamic negate, `/2.0` `/4.0` `/-2.0`, `/=`, nested expr), registered in `tests/bench.py`; new `tests/cases/float_math.nife` plus math library exact bit oracles cover Sqrt/Abs edges, qNaN/sNaN contract, signed zero/Inf/subnormals, negative literal bits, f32/f64 power-of-two and non-power division.
- `src/codegen/codegen.cpp`, `x64.{h,cpp}`, `runtime_math.cpp`, `builtins.h`, `lib/Math.nife`: negative float literals fold to exact sign-XOR immediates; dynamic float negation uses `BTC rax/eax, signbit` (with `BTR` for Abs) instead of movabs+xor; added `F64.Sqrt` (hardware `sqrtsd`, inline XMM0 fast path) and `F64.Abs` (clear bit 63, inline fast path); `Math.Abs` delegates and is pure-inlinable, `Math.Sqrt` delegates for positive finite/subnormal values while preserving legacy ±0/+Inf/NaN/sNaN-unchanged and negative->indefinite-NaN behavior; exact power-of-two literal float division (f64 exp 1..2045, f32 1..253) lowers to reciprocal multiplication for `/` and `/=`. Nested inline-call state saved/restored and args spilled safely. Rejected/deferred constant float folding and GPR<->XMM round-trip reduction (no measured benefit/risks).
- Paired benchmark vs pass64/65 baseline (`p64p65-cand` -> pass66, 11 runs): `floatmath` 47.287 -> 7.470 ms (-84.2%, -368 B), `floatops` 12.767 -> 9.469 (-25.8%, -96 B), `example-terrain` 16.936 -> 16.633 (-1.8%, -48 B), `example-landscape` -1.2%, `example-tone` -2.0%; selected regression suite within noise, all outputs/artifact hashes matched. Full `run_tests.py` 158 passed including Windows/Wine; libraries suite 42 modules both targets.

## Pass 67 results (constant string lengths and bytes)

- `src/codegen/codegen.cpp`: tracks string literal bytes for immutable direct non-take `str` locals initialized from `StringLit` or tracked immutable copies, including FlowState/selective loop save-restore and invalidation on calls/unsafe/indirect/assignment/take/drop. `Str.Length(v)` folds to immediate byte length and `Str.ByteAt(v, IntLit)` to immediate byte when in range; mutable/parameter/ref/runtime-index paths remain runtime.
- Tests: new `tests/cases/str_constants.nife` covers ASCII/UTF-8/escaped byte lengths, copy propagation, ByteAt boundaries, mutable reassignment, params/ref helpers, runtime index and comparisons; passed Linux+Wine (16 passed with str filter).
- Benchmarks: `strlen` 76.221 -> 10.359 ms (-86.4%, binary 1,096 -> 1,000 B) in isolated 11-run paired run; full-suite 7-run outputs all matched with aggregate 544.016 -> 474.547 ms (-12.7%) and binaries -96 B. Disassembly confirmed runtime `$Str.Length` call replaced by `mov eax, 72`.
- Combined integrated pass 66+67 vs pass64/65 (`p64p65-cand` -> `p66p67-cand`, 7 runs, 55 fixtures incl. floatmath/floatops): `strlen` -86.5%, `floatmath` -84.0%, `floatops` -24.9%, `example-terrain` -2.0%, aggregate 599.365 -> 490.974 ms (-18.1%), binaries 233,720 -> 233,112 B (-608 B); all outputs matched. Full non-GPU CTest 10/10 passed (integration 211.4 s, applications 341.1 s within 480 s timeout, libraries 74.9 s, engine 26.3 s).

## Next targets (pass 68)

Continue with hotspot/compile-size scout findings (e.g., remaining loop/codegen/string/library targets and compile-speed/binary-size wins), then start language-completeness capability work (value structs/enums/generics/classes roadmap). Record rejected experiments and keep publishing each accepted batch to both branches.

## Pass 68 results (inline float bits, Endian bswap, CSV pair load)

- `ad3fafc`: inline `$F64/$F32.Bits`/`FromBits` in codegen; rewrite `Math.Sqrt` as single pure ternary preserving exact nonfinite/sNaN/subnormal/negative bits, enabling wrapper inlining; `floatmath` 7.410 -> 4.261 ms (-42.5%, -208 B), `floatops` 9.691 -> 8.815 (-9.0%, -64 B).
- `572329c`: `bswap` encoder + `U32.Bswap`/`U64.Bswap` builtins with inline/runtime paths and byte unit tests; `lib/Endian.nife` inlined exact bounds checks preserving order/no partial writes and switched big-endian swaps to hardware bswap; `endian` 9.471 -> 5.666 ms (-40.2%, -336 B); binary/math library suites passed Linux+Wine.
- `dc2cb48`: `Buffer.CsvCount`/`CsvField` pair loop single 4-byte load reuse; `csv` 12.212 -> 11.492 ms (-5.9%, +0 B), oracle/guard tests passed.
- Selected 7-case total 72.928 -> 64.479 ms (-11.6%), binaries -608 B; full 55-fixture suite 486.634 -> 480.259 ms (-1.3%), all outputs/artifact hashes matched. Rejected WP3 constant compound update (strlen runtime +0.1% despite fewer instructions; branch-throughput bound). Deferred landscape per-pixel idiv optimization. Integrated review found CSV pair loop clobbered nonvolatile Win64 RDI/RSI; fixed in `940c84e` with 16-byte Windows frame save/restore (Linux frameless) and recheck cleared. Full non-GPU CTest 10/10 passed (integration 211.3 s, applications 338.8 s, libraries 76.3 s, engine 25.2 s).

## Pass 69 results (branch relaxation and static compiler runtime)

- `67267d6`: iterative rel32->rel8 branch relaxation in `Assembler` with jump-to-next removal and compaction updates for labels, branch fixups, calls/IAT/data fixups; exact boundary/fixup unit tests. Zero-immediate `xor` peephole deferred (flag liveness).
- `6bbe496`: Linux GNU/Clang `nifec` statically links libstdc++/libgcc; GCC/Clang builds verified and Nix flake build passed.
- Benchmark vs pass68 baseline (7 runs, 55 fixtures): all outputs/artifact hashes matched; generated binaries 232,504 -> 212,912 B (-19,592 B, -8.43%), compile median total 99.334 -> 74.342 ms (-25.2%), runtime 483.683 -> 478.496 ms (-1.1%, noise). Unit tests 4/4, libraries/applications/engine focused checks passed. Updated find guard-page byte probe in `tests/run_tests.py` to accept both rel32 and relaxed rel8 branches; `--filter find` passed 16/16 Linux+Wine. Full non-GPU CTest 10/10 passed after integration.

## Pass 70 results (Rust-gap phase 1: constants, bounds, bitmasks, div/mod, copy unroll)

- `ef75306` (phase 1 of `plans/rust-gap.md`, cherry-picked from `01a6944`): exact integer/string constant propagation, assignment bound reseeding, and `Buffer.New(var)` length aliases with mutation/call/alias invalidation; direct register updates, pure-expression temporary ordering, and buffer-write spill avoidance; `x64::testImm` mask comparisons with safe implied `&&` conjuncts; fused div/mod evaluation with quotient cache; `Buffer.Copy`/`Buffer.Move` 4x16-byte SSE2 unroll. New tests: `constant_prop.nife`, `mask_compare.nife`, `divmod_fusion.nife`, extended `loop_bounds.nife`, negative bounds aliases in `tests/apps/bounds.nife`, binary codec oracle checks, and x64 encoder tests.
- Paired targeted benchmark (11 runs, warmup 2, pre-pass70 baseline): `loop` 15.139 -> 10.308 ms (-31.9%), `cond` 11.772 -> 10.993 ms (-6.6%), `divpow` 24.838 -> 16.082 ms (-35.3%), `magicdiv64` 21.652 -> 16.550 ms (-23.6%), `buffer` 9.132 -> 6.148 ms (-32.7%), `bytescopy` 4.711 -> 3.243 ms (-31.2%), `strlen` 10.280 -> 5.205 ms (-49.4%), `stats` +1.6%, `sort` -1.6%; targeted binaries 17,496 -> 17,456 B (-40 B); compile 9.599 -> 9.471 ms.
- Full 55-fixture suite (7 runs, warmup 2): runtime sum 483.022 -> 435.472 ms (-9.8%); compile sum 79.022 -> 79.219 ms (+0.25%); binaries 212,912 -> 211,040 B (-1,872 B); all outputs/artifact hashes matched.
- Rust parity (7 runs, warmup 2, `tests/rust_parity.py`): Nife wins `add`, `base64`, `hex`, `strlen`; runtime faster Rust 9, Nife 4, tie 2; geomean Rust/Nife compile 74.82x, run 0.63x, binary 218.51x, stripped 166.01x. Nife medians (ms): loop 10.079, cond 10.468, divpow 15.818, magicdiv64 16.369, strlen 5.401, buffer 6.145, bytescopy 3.440, jsonlit 8.634, base64 11.829, hex 10.561, sort 9.613, stats 20.059.
- Rejected/deferred: allocator zero-fill 64-byte unroll (grew `$Buffer.New` and regressed `jsonlit` +5.4–6.5% through layout); magic constant hoist deferred (callee-saved registers full); `rep movsb` skipped. Phase 2 SSE2 loop/buffer vectorization and phase 3 structural work remain.
- Verification: full CTest 11/11 after pass70; integrated with structs M2a and review fixes, final full CTest 12/12 (760.29 s); `run_tests.py` 262 passed Linux + Windows/Wine; applications Linux + Wine. Integrated reviews found and fixes landed for a short-circuit condition `FlowState` leak and SysV/Windows classifier edge cases (`3d0409a`).

## Structs M2b results (numeric-only C ABI struct interop)

- `5ad2b22`: frontend numeric-only struct allowlist (`i32/u32/i64/u64/f32/f64` recursively, active-path cycle guard, path-qualified diagnostics) for exports (by-value params/returns; `E0391`/`E0393`; `E0392` retained for in/ref) and native `extern` (by-value and in/ref pointer params/returns; `E0385`), preserving internal M2a bool/str structs and all existing scalar/share diagnostics.
- `e72398b`: `tests/struct_abi.py` + `tests/interop/{struct_abi.h,struct_abi_lib.c,struct_abi_host.c,struct_abi_exports.nife,struct_abi_calls.nife}` C host/library/Nife bidirectional ABI harness, CTest `struct_interop` (13 CTests total, Linux + Windows/Wine, skip 77), repurposed 4 M1 export/extern negatives to disallowed-field structs, and added export/extern allowlist compile-fail cases (55 `struct_*` negatives total). Codegen audit confirmed M2a aggregate call/return lowering already handles extern IAT/GOT and exported symbols with no emitter changes.
- `2d5bd78`: review fixes: memoized valid struct IDs per allowlist walk (28-level DAG regression in `struct_abi_unit`), plus mutating 16-byte by-value C callees (`PairI64`/`NestedF32`) asserting Nife caller locals stay unchanged on Windows by-reference paths.
- Verification: `struct_layout`/`struct_abi_unit`/`struct_interop` 3/3; `struct_interop` 15.4 s Linux+Wine; struct export/extern/conflict filters 38/34/16; full `run_tests.py` 300 passed; engine shared checks passed; full CTest 13/13 (777.00 s) before final `2d5bd78` memo/test fix, focused post-fix tests passed; final integrated full CTest after pass 71 will be recorded separately.

## Pass 71 results (Rust-gap phase 2: SSE2 loop and byte-buffer vectorization)

- `89191e1`: canonical pure i32 `while` loop vectorizer emits 8 lanes in 2 XMM registers with horizontal reduction, strict `<` and guarded `<=` bounds, negative starts plus `INT_MIN`/`INT_MAX` edges, signed shifts, power-of-two signed div/mod, fused `(i/C)+(i%C)`, constant multiply shift/add decomposition (no SSE4.1 `pmulld`), and conditional mask updates with implied-conjunct skip and `&&`/`||`/`!`, preserving exact i32 wrapping. Buffer fill/sum vectorizer emits 32-byte `paddb` fills and 2x-unrolled `psadbw`/`paddq` byte sums behind 64-bit signed runtime guards (`i >= 0`, nonnegative header length, `min(limit, length)-i >= 32`); scalar tails preserve failure order, status `101`, and exact stderr. Vector code uses only XMM0–5 and volatile GPRs (no RDI/RSI), leaves `FlowState` untouched, and accounts for scratch slots. x64 encoder adds `psubd`/`pcmpeqd`/`pandn`/immediate `pslld`/`psrld`/`psrad` and byte unit tests.
- `9370f36`: new `tests/cases/vector_loops.nife` and `vector_buffer.nife`, six vector bounds fallback ops in `tests/apps/bounds.nife` and `applications.py`.
- Paired benchmark vs M2a baseline (11 runs, warmup 2): `loop` 10.267 -> 3.441 ms (-66.5%, +288 B), `cond` 10.388 -> 2.526 ms (-75.7%, +288 B), `divpow` 15.977 -> 5.326 ms (-66.7%, +352 B), `buffer` 6.453 -> 1.425 ms (-77.9%, +400 B); compile median 3.837 -> 3.614 ms; targeted binaries 4,872 -> 6,200 B. All targets met (loop <=4, cond <=2.8, divpow <=6.5, buffer <=2.8 ms).
- Full 55-fixture suite (7 runs, warmup 2): runtime sum 438.006 -> 399.451 ms (-8.8%); compile median 80.492 -> 79.936 ms (-0.7%); binaries 211,040 -> 213,904 B (+1.36%); all outputs and artifact hashes matched; max non-target regression +3.5% (`datetime`). Bonus wins: `adler` -62.3%, `bytescopy` -26.8%, `wav` -26.0%, `crc32` -13.6%, `hex` -12.6%, `resize` -7.5%.
- Rust parity (`tests/rust_parity.py`, 7 runs, warmup 2): Nife wins 6, Rust 7, tie 2; geomean Rust/Nife compile 73.48x, run 0.93x, binary 202.17x, stripped 153.59x. `loop` 3.377 vs 3.267 ms, `cond` 2.547 vs 2.038 ms, `divpow` 5.243 vs 4.918 ms, `buffer` 1.385 vs 2.131 ms (Nife now wins buffer).
- Verification: specialist full CTest 12/12 (754.99 s) before M3 integration; `run_tests.py` 268 passed; applications Linux + Wine including six vector bounds ops; libraries 42 modules both targets; disassembly confirmed packed SSE2 with no scalar fallback. Integrated review: NO FINDINGS.
- Deferred: buffer vectorization supports strict `<` only; condition temp trees needing more than 3 XMM registers fall back to scalar; `pandn` encoder added/tested but currently unused.

## Structs M3.1 results (methods and `this`)

- `8d6d16f`: frontend method parsing inside structs next to fields (optional `public`/`private`, optional `mut` receiver, block or `=>` bodies), hidden first `this` parameter (`Mode::In` read-only / `Mode::Ref` mut), `this.X` plus implicit field access shadowed by locals/parameters, nested-field receivers, method calls via lvalues rooted in local/parameter/`this`, visibility, recursion/mutual calls, by-value struct args/returns, `str` fields, ownership, and buffers. Methods are excluded from the free-function table, entry `Main`, exports, and shared symbols; internal link name is `Namespace.Owner$Method`. Diagnostics `E0401`–`E0408` plus existing `E0331`/`E0360`–`E0363`; explicit `ref p.X`/`in p.X` remains `E0361`.
- `8fc0158`: new CTest `method_unit` (`tests/unit/method_tests.cpp`; 14 CTests total), positive `structs_methods.nife`/`structs_methods_abi.nife` (8/12/16/24-byte returns, hidden receiver plus struct/float args, Windows by-reference/sret), app `structs_methods_app.nife` with bounds modes plus multi-file/privacy and shared export-to-method client in `applications.py`, repurposed `struct_method.nife` (E0402) and `struct_this.nife` (E0401), and 18 new `method_*` compile-fail files.
- `263fe05`: codegen fixes to exclude methods from the `Main` entry point/export/inliner, throw on unlowered `MethodCall`, silence switch warnings, and add a regression method named `Main`.
- `f48edff`: test hardening with a unique failure code off 42 and actual ELF `.dynsym`/PE `.edata` export-table assertions that only `MethodApi` is exported.
- Verification: `method_unit` passes; `run_tests.py` 340 passed Linux + Windows/Wine (`--filter method` 56, `--filter struct` 146); applications Linux + Wine pass. Full integrated CTest 14/14 passed (849.76 s).
- Remaining after M3.1: M3.2 C-like enums and `match` subsequently landed (see below); M3.3 payload enums/bindings deferred; struct equality/ternary/casts and rvalue member access still unsupported; generics/interfaces/classes remain roadmap.

## Structs M3.2 results (C-like enums and `match`)

- `6e34b39`: frontend C-like enums and statement `match`: `EnumDef`/`EnumVariant`, `Type::Kind::Enum` 4-byte scalar, `Program.enums`, `Expr::Kind::EnumValue`, `Stmt::Kind::Match`/`MatchArm`. Enums support optional explicit `[-]i32` discriminants defaulting to increments from 0, nominal values, same-type `==`/`!=` and ternary, enum-typed locals/parameters/returns/struct fields/`in`+`ref` values, namespace/usings visibility, diagnostics `E0410`–`E0414`/`E0416`/`E0420`–`E0425`, and C ABI rejection (`E0385`/`E0391`/`E0393`); `impl`/`interface` remain `E0210`. `match` supports single and multi-pattern arms, `else`, exhaustive coverage without `else`, no fallthrough, arm scopes/owner drops/`return`/`break`/`continue`, and `alwaysReturns`; payload variants and patterns report deferred `E0425`.
- `dd4e621`: codegen/ABI lowers enums as 4-byte 32-bit scalars (`EnumValue` leaf, enum `==`/`!=` 32-bit comparisons) and classifies enum struct fields as 4-byte `INTEGER` in `abi.h` (System V and Windows total-size predicates) without changing existing struct classification. `match` evaluates one scrutinee into a temporary, dispatches arms without fallthrough, emits arm `genScope`s for owner drops and control flow, conservatively clears `FlowState`, and is covered by loop-use/effect/mutation scans.
- `e5f002d`: tests add CTest `enum_match_unit` (15 CTests total), cases `enums_values.nife`/`enums_match_abi.nife` (enum-only/padded/16/24-byte/mixed enum+float ABI, returns from match arms, method interactions), app `enums_app.nife` with four bounds ops (`bounds-read`, `bounds-write`, `bounds-match`, `bounds-loop`; status `101` exact stderr), generated multi-file privacy/usings/E0413 rejection checks in `applications.py`, repurposed `enum_unsupported.nife` to payload `E0425`, and 34 `enum_*`/`match_*` compile-fail files (25 `enum_*` + 9 `match_*`). `struct_abi_tests.cpp` extends the enum-field classifier matrix; `enum_match_tests.cpp` covers metadata/AST/diagnostics/multi-file lookup.
- `a7dbfc7`: review fixes unify lookup (`lookupCall` includes enums with current-namespace shadowing and cross-kind ambiguity `E0332`; `lookupEnumName` shares the enum/struct/function/builtin namespace with ambiguity handling) and make test failure codes unique.
- Verification: five unit targets (`binary_emitters`, `struct_layout`, `struct_abi_unit`, `method_unit`, `enum_match_unit`) pass 5/5; focused `run_tests.py` filters are 70 enum, 40 match, 158 struct, and 58 method (after Pass 72 register cases); full `run_tests.py` passed 414 checks in the E3 worktree before those two cases were added; `applications.py` passed Linux and Wine including four enum bounds ops and generated multi-file privacy/E0413 checks; `struct_abi.py` passed Linux+Wine. The full integrated CTest 15/15 passed (896.22 s).

## Pass 72 results (Sort radix cleanup and non-loop register placement)

- `99e3bba` (Sort WP4, `lib/Sort.nife`): dropped key/slot temporaries in radix histogram/scatter, computed the byte position once, and kept signed i32 key math exact. Paired 15-run benchmark: sort 9.438 -> 7.904 ms (-16.3%), binary -96 B, `stats` +0.3% (noise); full-suite sort -15.6%, collections -6.7%, no regression >5%, non-sort binaries byte-identical; Linux+Wine library tests passed.
- `d9659fb` + `3ac527d` (register WP1): after loop allocation, fill unused callee-saved RBX/R12–R15 with eligible direct non-loop parameters/locals used at least twice; direct argument-register-to-register parameter setup and register-to-register LEA immediate support; loop ranking, frames, probes, and raw slots unchanged. New `tests/cases/nonloop_registers.nife` and `call_live_registers.nife`. Full 55-fixture 7-run vs pass71 baseline: runtime sum 398.772 -> 397.280 ms (-0.37%), compile median 83.562 -> 85.892 ms (+2.79%, noisy), binaries 213,904 -> 213,064 B (-840 B). Call-heavy wins: `smalldecode` -10.8%, `collections` -10.1%, `endian` -9.9%, `resize` -8.7%, `datetime` -6.7%, `ini` -5.6%; 11-run retests cleared noisy >5% regressions (`audio` +3.2%, `url` +2.7%, `alloc` binaries identical). `fib` remains 14.539 vs Rust 7.917 ms (Rust partially loopifies the second recursion).
- WP2 (callee-saved temporary spill across calls) was implemented and measured, then rejected: `fib` regressed +3.2% over WP1 and +5.3% over WP1+WP2 due to save/restore latency, so it was not retained.
- `5a17e9e` (register/expression WP3): `readOnlyBuiltin` keeps safe read/float/bswap builtins non-mutating (excluding New/Write/Drop) to remove index spills in buffer read-modify-write loops; pure RHS scratch lowering avoids cast/chain frame spills; 64-bit magic division uses unsigned multiply with sign-mask correction for signed divisors and power-of-two factoring for unsigned divisors, sharing `emitConstantMultiply` remainders while preserving fallback semantics and exact traps. `tests/cases/magic_div.nife` adds `/1000` signed/unsigned and `/2147483646` edge vectors. Paired 11-run: `magicdiv64` 16.614 -> 8.253 ms (-50.3%, -64 B), `sort` 9.449 -> 7.951 ms (-15.9%, -168 B), other targets within ±3.3%, targeted binaries 18,984 -> 18,752 B. Full 55-fixture 7-run vs pass71 baseline: runtime sum 400.835 -> 387.077 ms (-3.43%), compile sum 82.786 -> 83.093 ms (+0.37%), binaries 213,904 -> 212,376 B (-1,528 B), all outputs/artifact hashes matched; wins `magicdiv64` -50.5%, `i64fmt` -26.3%, `sort` -16.4%, `buffer` -15.8%, `resize` -13.6%, `wav` -10.9%, `smalldecode` -10.8%, `collections` -10.2%; max regression `url` +4.91%.
- WP3 Rust parity: `magicdiv64` 8.300 vs Rust 7.733 ms; geomean Rust/Nife compile 73.36x, run 0.98x, binary 203.81x, stripped 154.84x; Nife wins 5, Rust 5, tie 5. Review: NO FINDINGS; full `run_tests.py` 418 passed Linux+Wine, libraries/applications pass.
- Verification: full integrated CTest 15/15 passed (896.22 s) before WP3, then final 0.8.0 CTest 15/15 (895.97 s) after WP3; full `run_tests.py` 418 passed; release packaging/Nix/Windows installer/portable/Wine GUI tests passed.

## Pass 73 results (vector loop hoist/countdown and pre-prologue fast return)

- `2acd73c`: vector loops reserve spare XMM registers for loop-invariant constants (`step8`, condition mask/zero, fused power-of-two clear mask) when validated scratch demand allows, precompute vector block counts in 64-bit GPRs after the existing entry guards, and shorten fused power-of-two div/mod accumulation. Paired 11-run: `loop` -7.9%, `cond` -14.0%, `divpow` -11.2%, `buffer` -16.4%, +0 B binaries; guarded `<=` overflow edges, scalar tails, bounds failure order, frames/probes, and XMM0-5/volatile-only constraints preserved. Vector/loop suites pass Linux+Wine.
- `fca3fb8`: simple internal scalar functions whose first statement is a pure parameter/literal comparison guard returning a parameter or literal (or a leading return ternary with a literal leaf) evaluate the guard before the prologue using incoming ABI argument registers and return directly on the fast path; the slow path enters untouched with argument registers intact, using only volatile scratch RAX/R10. Fib keeps its early base return before push/save. New `early_return_fast_path.nife` covers i32/i64/u32/u64/bool boundaries, slow loops/calls/side effects, ternary bodies, recursive Fib oracle, and both targets. Paired 11-run `fib` 14.804 -> 10.844 ms (-26.7%).
- `579ac28`: fair `bytescopy` Rust oracle keeps all 30 copy/move rounds with a per-round `black_box(work.as_ptr())` so `rustc -O` cannot dead-store-eliminate 29 rounds; emitted loop keeps both `memcpy` and `memmove` calls and still prints `60`. Nife runtime copy path unchanged.
- Combined pass 73 vs pre-pass73 baseline: full-suite runtime 383.823 -> 378.357 ms (-1.42%), compile median +0.36%, binaries 212,376 -> 212,440 B (+64 B); `cond` -13.0%, `divpow` -12.1%, `fib` -24.0%, `loop` -4.0%; all outputs and artifact hashes matched. Rust parity (7 runs, warmup 2): Nife wins 7, Rust 4, tie 4; Rust/Nife geomean compile 71.38×, runtime 1.05× (Nife faster overall), binary 203.81×, stripped 154.85×; `bytescopy` 2.700 vs Rust 2.596 ms. Review: NO FINDINGS; focused vector/loop/early-return suites pass Linux+Wine.

## Pass 74 results (WP-A vectorizer pure-expression view, WP-B 32-byte Str.Equal; WP-C/D/E pending)

- **WP-A (`57b0b03`, fix `284d0d5`)**: vector loop analysis now resolves pure single-return internal helper calls (i32 parameters, strict value/non-take/non-indirect, bounded depth/nodes, recursion rejection) and folds constant `Str.Length`/`Str.ByteAt` on tracked strings without mutating the AST; `safeLoopCall` allows eligible pure helpers so proof suspension does not block vectorization. Unused helper parameters discard args only when every unused arg is a side-effect-free non-trapping leaf; non-leaf/trapping args stay scalar (trap parity). Added `tests/cases/vector_call_fold.nife` and `check_vector_call_fallback` opcode/trap probes in `tests/run_tests.py`.
- **WP-B (`2abece0`)**: `compareStrings` uses a 32-byte two-pair SSE2 loop behind the combined 4096-32 page guard, 16-byte/byte page-safe fallbacks, and mask-based equality/NUL resolution without a scalar rescan; PIC/fixup-free on Linux and Windows-compatible. Added `tests/cases/str_equal_masks.nife` and extended the `Str.Equal` guard-page probe (every mismatch position, mixed page offsets, NUL/UTF-8 tails).
- Paired 11-run benchmark (base `v0.8.1` compiler vs candidate, same machine/harness): `add` 17.216 -> 3.386 ms (-80.3%), `strlen` 5.192 -> 1.462 ms (-71.8%), `strcompare` 7.801 -> 6.312 ms (-19.1%), `glob` 4.545 -> 4.480 ms (-1.4%), `text` 7.343 -> 7.349 ms (+0.1%, noise); binaries: `add`/`strlen` +272 B each, `strcompare` +352 B, `glob`/`text` unchanged. Focused Linux/Wine tests passed; full `run_tests.py --require-windows` 541 passed on the pass74 tree; WP-B review NO FINDINGS, WP-A review bug fixed and re-reviewed.
- Remaining pass74 candidates (optional, deferred behind language/generics work): WP-C additive-chain div/mod fusion, WP-D pure float XMM expressions, WP-E fast-return slow-path pruning, WP-F affine scaled bounds.

## Pass 73+ next targets

- Rust-gap phase 3 follow-ups: optional `bytescopy` 128B/`rep movsb` experiment, and revisit `fib` only with a structural approach that does not regress recursive call latency; closed-form pure invariant loop reduction remains deferred (fairness + exact-wrap/no-side-effect complexity). Rerun `tests/rust_parity.py` after accepted batches.
- Structs M3.3 and language roadmap: payload enums and binding patterns (`E0425` deferred), match expressions/bindings/guards, methods on enums, then generics, interfaces/classes, tuple/value aggregates, owned struct fields, struct equality/ternary/casts, rvalue member access, and non-numeric C struct fields.
- Other measured hotspots and compile/binary-size targets; verify each accepted batch with full tests (currently 15 CTest targets), Linux/Wine parity, packaging checks, and `tests/rust_parity.py`.
