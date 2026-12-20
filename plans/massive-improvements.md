# Massive performance improvement handoff (GPT-6.3 Astra persistent)

## Repository and rules

- Root: `/home/snobbledev/src/nife`; branch `feature/library-catalog`; publish to both `feature/library-catalog` and `main` after fast-forward merge.
- Preserve public `v0.5.0` release tag/assets (`20d51f49d4db77ce04fd694ba3af0c65b1c02498`), AUR publication hold, existing Nife syntax/semantics, buffer ownership, zero-initialization of public `Buffer.New`, and the new README lockup logos from commit `fa1dbe2` (`assets/nife-lockup-*.png`, already active in README).
- Read `plans/performance.md` first. It records 70 passes, measured fixtures, and rejected prototypes. Do not retest rejected prototypes: Ppm 8-pixel, Noise Fbm scale, Audio Mix unroll/branchless clamp, Graphics GetPixel/SetPixel validation rewrite, guarded JSON Space call sites, nested JSON Space, Hex encode/decode unroll, weighted/32-byte Adler, shell/merge sort, general i32 Resize, Csv selected/unselected loop split, standard greedy Glob, extra Glob star return, Statistics 8x unroll, and register-direct read-modify-write lowering.
- Workflow per verified batch: inspect/reproduce, prototype + benchmark (`tests/bench.py`), tests (`ctest --test-dir build --output-on-failure -E '^(opengl|vulkan)$'`), integrated review, Linux/Nix/Windows packaging + smoke tests, update `README.md`, `lib/README.md`, `tests/README.md`, `src/README.md`, `plans/performance.md`, commit/push to both branches. Packaging commands are in `plans/performance.md` and prior pass history.
- Current benchmark hotspot order (see latest rows in `plans/performance.md` / README table): `stats` 65 ms (Variance 55 ms alone), `csv` 52 ms, `base64` 40 ms, `path` 35 ms, `hex` 32 ms, `json`/`jsonlit` 23 ms, `adler` 18 ms, `sort` 14 ms, `endian` 10 ms, `audio`/`ppm` ~7–10 ms; `landscape`/`terrain` examples also matter.

## Ready quick win (validated prototype, not yet committed)

### DateTime civil-date formulas

- Prototype: `/tmp/opencode/DateTime-new2.nife`; fixture: `/tmp/opencode/datetime.nife` (expected output `55592270346`); exhaustive verifier: `/tmp/opencode/test_datetime_all.nife` (checked all 3,652,059 valid dates, epoch range -719162..2932896, 117 ms).
- Replace `StartOfYear`/binary-search `FromEpochDay` and month loop `ToEpochDay` with Howard Hinnant civil-date formulas; inline `ToEpochDay` validation avoiding `IsValid`/`DaysInMonth`/`IsLeapYear` calls. Controlled pass-47 compiler old vs new library: 50k roundtrip pairs 11.0 → 2.1 ms (~81% faster). Existing `formats` tests pass; add boundary/leap tests + `datetime` fixture expected `55592270346`.

## Massive improvement directions (ranked; benchmark each before adopting)

### 1. Compiler register allocation / stack-slot traffic reduction

- Evidence: every local and parameter lives in `[rbp-...]` stack slots. `FunctionEmitter::loadSlot`/`storeSlot` (`src/codegen/codegen.cpp:88-103`), params copied to slots in `emitParamSetup` (`:107-118`), `genExpr` Var handling reloads/stores slots (`:637-680`), loop locals reload every iteration (`Statistics.Variance` 55 ms for 5M elements = ~11 ns/element; JSON/CSV/Csv/Ini loops all pay this).
- Scope: add a lightweight register-cache/peephole layer over emitted x86 or AST-level local allocation for hot loop variables/params; preserve ABI/call clobbers, Windows shadow space, spill slots, buffer drop ordering, and ownership rules. Start with a post-emission peephole pass eliminating redundant `mov [rbp-x],reg; mov reg,[rbp-x]`/repeated loads in basic blocks with no calls/stores, or a per-block cache for pure locals. Benchmark full suite; expect broad 10–40% gains.

### 2. Automatic inlining of small non-recursive library/private functions

- Evidence: Nife emits direct calls with full prologue/param slot setup for every function; manual inlining repeatedly won 20–90% (passes 36, 43, 44, 46, 47; e.g., JSON scalar fast paths, URL codec helpers, INI trim loops). Many private helpers remain (`Utf8.Decode`, `Csv` helpers, `Ini.Matches`, `Graphics` helpers, `Ppm.Digits`, etc.).
- Scope: AST inliner for small non-recursive functions (private and maybe small public leaf functions) with a size/call-depth budget and no ownership/drop semantic changes; respect `ref`/`in`/`buffer` modes and `take`/drop rules. Compiler compile-time budget matters. Add tests for recursion/ownership/side-effect ordering; benchmark all fixtures and binary sizes. Massive broad win and simplifies library code.

### 3. Native SSE2/runtime helpers for bulk library loops

- Evidence: runtime already has SSE2 for buffer compare/copy/move/find/string scans (`src/codegen/runtime_memory.cpp`), but libraries are scalar for remaining hotspots. `Stats.Variance` 55 ms; `Csv` 52 ms; `Base64` 40 ms; `Hex` 32 ms; `Json` 23 ms; `Adler32` 18 ms. `src/frontend/builtins.h` lists builtins; `src/codegen/runtime_memory.cpp` emits helpers; `src/codegen/x64.h` has SSE2 primitives (`pcmpeqb`, `pand`, `pmovmskb`, etc.).
- Scope: add focused runtime builtins/helpers (or library-callable intrinsics) for:
  - SSE2 Adler-32 using 16-bit multiply-add/byte-weight accumulation or 32-byte chunks (replacing scalar serial chain).
  - SSE2 delimiter/class scanning for CSV/JSON/INI/UTF-8 (e.g., `Buffer.FindAny`/count special bytes), using page/bounds safety patterns from find/compare helpers and guard-page/oracle tests.
  - SSE2/SSE2-f64 Statistics MinMax/Mean/Variance with documented numeric accuracy (preserve test expectations/compensated precision; benchmark exact outputs).
  - Base64/Hex decode/validation vector range checks or grouped table loops if measurable after codegen/inliner.
- Always add guard-page/oracle tests (`tests/run_tests.py`) for new runtime helpers, and avoid unsafe reads past buffer/page bounds.

### 4. Allocator zeroing and large-buffer reuse

- Evidence: `Buffer.New` zeroes all bytes on allocation (`src/codegen/runtime_memory.cpp:37-95` allocate zeroChunks/zeroTail) even when library callers fully overwrite output (`Graphics.Create`, `Image.Crop`, `Image.Resize`, `Wav.Encode/Decode`, `Sort` hist/temp, `Ppm.Encode/Decode`). `release` (`:138-160`) caches only <=65536 bytes; larger buffers use `mmap`/`munmap` or `VirtualAlloc`/`VirtualFree` each call (Sort temp/hist, Wav 256 KiB, Ppm/Gfx images). This explains residual costs in `sort`, `wav`, `ppm`, `image`, `resize`, `landscape`.
- Scope: add internal uninitialized allocation entry for library paths that fully initialize every byte before returning (keep public `Buffer.New` zeroing contract and test buffer reuse zero-fill), and/or extend allocator cache for larger blocks with caps/eviction and thread-safe shared lock handling. Validate no data leaks/stale bytes, ownership/drop semantics, OOM behavior. Benchmark media/sort/collections fixtures.

### 5. Loop-invariant/bounds-check reduction in `Buffer.Read32`/`Write32` inline codegen

- Evidence: `emitInlineBufferAccess` (`src/codegen/codegen.cpp:462-489`) loads chunk length `[R10-8]` and compares bounds on every access; library loops using writes/reads pay a memory load+compare+branch each element (`Graphics` spans, `Image`/`Ppm`, `Sort`, `Statistics`). New deferred bounds-fail stubs removed taken jumps but bounds loads remain.
- Scope: add range-aware optimization for simple loops/guarded indices or cache immutable buffer length/base pointer for repeated accesses in a basic block (watch calls/mutations/drops, `take`, aliasing). Alternatively add explicit/efficient runtime slice/pointer helpers if codegen analysis is too risky. Guard-page/bounds failure tests required.

### 6. Remaining medium candidates (after the above)

- DateTime formulas (ready quick win above); CSV SWAR delimiter scanning beyond loop split (must handle quotes/doubled quotes/capacity/field count/overflow); Base64/Hex two-pass validation/decode merging or wider unroll experiments (measurement first); `Path` buffer API reuse; C# engine/renderer/examples hot paths (`examples/terrain.nife`, landscape Sky/Lake loops) after codegen/inlining; `Text.Trim`/whitespace word scans.

## Logo requirement

The new README lockup logos are already on the feature branch commit `fa1dbe2` (`assets/nife-lockup-dark.png` 1,416,118 B, `assets/nife-lockup-light.png` 1,360,928 B) and README lines 1–6 reference them. Keep them; do not restore the old compact images.

## Execution and assumptions

Start from `9c667d3` on `feature/library-catalog`. For each pass, save a copy of the previous Release compiler with its own staged libraries. Compare it with the candidate using the same `tests/bench.py` fixtures outside the checkout. Use repeated medians, check output and executable size, and keep repeatable improvements of about 5% or more. Record rejected approaches in `plans/performance.md`.

1. The library specialist owns `lib/DateTime.nife` and date cases in `tests/libraries/formats.nife`. The benchmark specialist owns `tests/bench/datetime.nife` and the fixture registration. Check the full supported calendar against consecutive epoch days, invalid dates and unchanged output parameters.
2. The compiler specialist owns each code generation prototype in sequence. Check both calling conventions, scalar widths, aliases, evaluation order, recursion and cleanup. The test specialist owns focused regression cases. Use the full benchmark suite for changes that affect arbitrary programs.
3. The runtime specialist owns each measured bulk operation and allocator change. The test specialist owns independent reference and memory boundary checks. Keep zero-fill visible to every caller and reject unchecked reads or changes in floating-point results. Then evaluate bounds checks and the remaining library workloads.
4. After measurements, the documentation specialist updates the relevant READMEs. The conductor integrates results, records timings, runs the non-GPU CTest suite, obtains one integrated review, builds and smoke-tests the packages, verifies the source checksum, and publishes both branches by fast-forward. Retain the feature branch between passes. No release or package-index publication is part of this work.

- Per-file refactor campaign assigned all 287 tracked text files to one-owner subagents (86 files changed, 201 NOCHANGE); integrated checks preserved APIs, outputs and formats, with one shadowing regression in `lib/Checksum.nife` repaired and full CTest 10/10 passing.

## Status update

- Pass 48 landed the validated DateTime civil-date quick win (`c393056`).
- Pass 49 landed the first codegen batch (hot loop-local register placement, bounded pure inlining, register-direct comparisons/updates, shared bounds-fail stub) with ~21% aggregate 52-case runtime reduction and ~7% smaller executables; published as `2f4868d`.
- Pass 50 landed native SSE2 bulk helpers (Adler-32, AsciiEnd, IsHex/IsBase64, Variance32), medium/large buffer cache reuse, CSV short-field pair scanning, word-wise Text.Trim and codec-library integration; controlled 52-case aggregate runtime 716.7 -> 622.4 ms (-13.2%) with all outputs matching; published as `2ef50e2`.
- Pass 51 landed native SSE2 `Buffer.MinMax32`, `Buffer.Mean32`, and bounded `Buffer.SkipJsonSpace`, delegating `Statistics.MinMax`/`Mean` and all JSON whitespace scans; targeted wins `stats` -24.6%, `json` -23.6%, `jsonlit` -26.7%, `jsonlookup` -9.4%, `jsonstr` -6.0%, aggregate runtime -2.0% to -2.5%, bytes -0.9%; register-direct read-modify-write prototype rejected as noise; full CTest 10/10.
- Pass 52 landed bounded backward SSE2 `Str.LastByte`/`Str.LastNotByte` and zero-copy `Path` scans; `path` 20.31 -> 18.34 ms (-9.7%), executable -624 B, aggregate 631.9 -> 626.5 ms, outputs matched; full CTest 10/10; `RELEASE_GUIDE.md` added.
- Pass 53 landed native `Buffer.CsvCount`/`Buffer.CsvField` scanners and delegated `Csv.CountBytes`/`FieldBytes`; `csv` 22.09 -> 12.34 ms (-44.1%), executable -784 B, aggregate 632.8 -> 617.6 ms (-2.4%), outputs matched; full CTest 10/10.
- Pass 54 landed codegen known-length/duplicate bounds-check elision, expression bounds and negative-literal folding with full call barriers and effectful-loop proof suspension; `hex` -7.2%, `base64` -7.7%, `crc32` -5.1%, `audio` -6.2%, `jsonstr` -5.6%, aggregate -0.9% to -1.1%, bytes -2,240 B; CTest 10/10.
- Pass 55 landed native SSE2 `Buffer.SkipSpace`/`Buffer.TrimEndSpace` and `Text.Trim` delegation; `trim` 28.68 -> 4.44 ms (-84.5%), aggregate 618.5 -> 589.2 ms (-4.7%), outputs matched; full CTest 10/10.
- Pass 56 landed native Base64/Hex codec large-path helpers and SIB byte map loads; `base64` 26.20 -> 14.04 ms (-46.4%), `hex` 19.20 -> 10.96 ms (-42.9%), small paths preserved.
- Pass 57 landed direct pixel/audio loops and literal-scale `Mix` in examples; landscape ~-27%, tone -43.2%, artifacts byte-identical.
- Pass 58 landed Path `ExtensionStart` reverse scan and exact `2^-53` reciprocal in Noise/Random; `path` 18.15 -> 10.73 ms (-40.9%), terrain -2.9%, exact bits verified. Combined suite 585.4 -> 557.5 ms (-4.8%), bytes -5,264 B; CTest 10/10.
- Pass 59 landed compact JSON delimiter fast paths; `json` -12.7%, `jsonlit` -33.6%, `jsonlookup` -14.0%.
- Pass 60 landed two-digit `Numbers.FormatI64` emission; `i64fmt` 9.08 -> 6.55 ms (-27.9%), exact boundary/oracle tests.
- Pass 61 landed SIB indexed buffer accesses and multiply strength reductions (buffer/image/endian wins, smaller non-console code); unit encoder byte tests.
- Pass 62 landed arithmetic two-digit Console formatting + lean `$Io.Stdout` fast path; `intfmt` ~-3.7% wall (user cycles -29%), exact console/bulk/pipe/error tests. Combined 59-62 aggregate 555.8 -> 550.1 ms, CTest 10/10.
- Pass 63 landed bounds-proof epoch fix (`f63927f`), two-slot medium/large allocator cache + unsafe-gated `Buffer.NewUninitialized` (used by `$Str.ToBuffer` and `Wav`), and R15 fifth loop register with `$Args` data-slot migration; aggregate 549.5 -> 540.8 ms (-1.6%), `wav` -49.9%, `alloc` -13.8%, `ppm` -8.4%, `image` -9.9%, `bytescompare` -20.8%, full CTest 10/10.
- Remaining top items: media/example and language roadmap items. Pass 66 landed hardware `F64.Sqrt`/`F64.Abs` with inline fast paths + Math delegation, negative float literal folding/BTC negation, and exact power-of-two float division lowering; `floatmath` -84.2%, `floatops` -25.8%, terrain -1.8%, binaries -512 B on selected suite. Pass 67 landed constant string length/byte folding; `strlen` -86.4%, full suite aggregate -12.7%, binaries -96 B. Combined 66+67 aggregate 599.4 -> 491.0 ms (-18.1%), binaries -608 B. Pass 68 landed inline float bit builtins + pure ternary Math.Sqrt wrapper, hardware bswap + inlined Endian bounds, and CSV single-load pair scan; `floatmath` 4.26 ms (-42.5%), `endian` 5.67 ms (-40.2%), `csv` 11.49 ms (-5.9%), selected binaries -608 B; all outputs matched; Rust parity harness added (`tests/rust_parity.py`, 15 cases: Nife compile ~69x faster, binaries ~199x smaller, Rust runtime ~1.83x geomean faster; closing plan in `plans/rust-gap.md`). Pass 69 landed iterative x64 branch relaxation and static-linked nifec C++ runtime; generated binaries 232,504 -> 212,912 B (-8.43%), compile median total 99.3 -> 74.3 ms (-25.2%), runtime noise-level; find guard probe updated for relaxed branches; full CTest 10/10. Structs M1 landed (`e399124`): value structs, layout, construction, field access, copies/nesting, in/ref params, diagnostics and tests; full run_tests 236 passed both targets; M2 ABI/methods/enums/generics/classes next on language roadmap. Pass 70 (`ef75306`) landed Rust-gap phase 1: targeted wins `loop` -31.9%, `divpow` -35.3%, `buffer` -32.7%, `bytescopy` -31.2%, `strlen` -49.4%, `magicdiv64` -23.6%; full 55-fixture runtime sum 483.0 -> 435.5 ms (-9.8%), binaries -1,872 B, all outputs matched; Rust parity Nife wins `add`/`base64`/`hex`/`strlen`, geomean compile 74.82x faster, binary 218.51x smaller, runtime Rust/Nife 0.63x. Structs M2a (`997d5d8`, `fa4b719`, `9239730`) added internal by-value struct params/returns with System V/Windows x64 aggregate classification (`src/codegen/abi.h`), staged calls/returns, hidden sret, Windows by-reference temps, ABI unit tests, five new by-value cases, `struct_values_app`, and compile-fail negatives; integrated CTest 12/12 (751.36 s), `run_tests.py` 262 passed Linux+Wine. Structs M2b (`5ad2b22`, `e72398b`, `2d5bd78`) added memoized numeric-only struct validation for C ABI exports and native `extern` signatures (numeric fields/transitive numeric structs only; `bool`/`str`/empty/recursive rejected with field paths), an audit confirming existing aggregate call/export codegen needed no changes, a GCC/MinGW/Wine harness (`tests/struct_abi.py`, `tests/interop/struct_abi_*`) covering both Nife→C and C→Nife directions including sret, Windows by-reference temps, register-exhaustion rollback, >4 KB structs, ELF GOT/.dynsym, and PE .edata/IAT, plus `struct_interop` CTest; full `run_tests.py` 300 passed Linux+Wine, `struct_interop` 15.4 s, full CTest 13/13 (777.00 s) before the final review-fix commit (focused post-fix suites pass). Phase 2 SSE2 loop/buffer vectorization, phase 3 structural work, and structs M3 methods/enums remain next.
