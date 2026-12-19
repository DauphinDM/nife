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
