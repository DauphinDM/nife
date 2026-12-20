# Rust parity and "better than Rust" campaign

## Goal

Make Nife measurably better than Rust on the axes that matter for native apps: runtime speed, compile time, startup, binary size, deterministic no-GC memory, syntax/ownership ergonomics, and full app/platform capability. Track honest head-to-head evidence instead of claims.

## Current baseline

- Nife 0.8.0 has 43 libraries, ELF64/PE32+ native output, no-GC owned buffers, value structs M1 plus M2a internal by-value, M2b numeric-only C ABI struct interop, M3.1 struct methods/`this`, M3.2 C-like enums with statement `match` (`6e34b39`, `dd4e621`, `e5f002d`, `a7dbfc7`), and M3.3 payload enums, binding patterns, and match expressions (`b1eb11a`, `ec49501`, `33736ed`), fast startup/compile times, and strong microbenchmark results. Unreleased generics work adds G1/G2 generic functions/value structs/methods and payload enums (`6814c0f`/`ef62ae5`/`6324667`/`87e36de`/`5738222`/`4d6b672`/`44306ae` G1, `58c724b` G2a, no-codegen G2b audit, `b419d66` G2c; 76 generic compile-fail files including 28 `generic_enum_*`, expanded `generics_enums.nife`, unit clone/layout/match/ABI checks, shared `Option`/`Result` wrapper, and generic filters 189/103/223 passing with `--require-windows`; applications/libraries pass Linux/Wine; clean Release at `09c045e` passed 20/21 CTest with Wine disabled plus `struct_interop` separately with Wine). Memory-model work adds affine buffer ownership (call-site `in`/`ref` elision; consuming `buffer`/`mut buffer` parameters; `drop x;`; mutable-owner reassignment; flow-sensitive move joins across branches, loops, matches, ternaries, short-circuit expressions, and pending argument borrows; `E0600`/`E0601`/`E0602`/`E0610`/`E0611`) alongside the fixed-capacity `Arena` checkpoint library (ergonomics over one owned slab, no performance claim). Wave 2 adds non-escaping local `in`/`ref` views for `buffer` and non-generic concrete value structs (`067389c`/`04e282f`/`6859834`) with NLL inferred loans, reborrow/conflict/escape rules, `E0603`–`E0609`, one pointer slot, and no runtime/ABI change; verified on Linux and Windows/Wine (12/12 unit targets including `view_unit`, 22 default CTest targets, `run_tests.py --filter memory_view` 122 checks with `--no-windows` and 127 with `--require-windows` and `windows_runtime=yes`, applications Linux+Windows/Wine pass, 44 libraries pass with `--no-windows`, and `mem_view_parse` 19.173 vs `mem_view_copy` 21.669 ms = -11.5%, compile 3.32 vs 3.42 ms, binary 12,712 vs 13,304 B, checksum 4266347456). Match guards (`Pattern if expr => ...`, issue #4) landed through `54690e2` (`plans/match-guards.md`) with guarded statement/expression and multi-pattern unit arms, bool-only `E0310`, parser `E0201`/`E0200`, `E0434` repurposed for `else if` guards, guarded-only non-exhaustiveness (`E0423`) and duplicate/after-covered guarded patterns (`E0422`), per-variant guard ownership/view flow, generic guard cloning, unchanged guard-free lowering, and no layout/ABI change; verification on Linux and Windows/Wine (native Windows unverified) covers 13 C++ unit targets (23 default CTest targets), focused six-unit pass, three positive cases, `match_guard` 55, `memory_view` 129, `--no-windows` enum 224/payload 103/guard 58, applications pass, and `struct_abi.py` PASS. Still lacks byte slices, returned views or borrows, field-level or generic-derived views, local view-of-view aliases, lifetime annotations, methods on enums, traits/bounds/interfaces, generic methods with own type parameters, generic enum methods, const generics, owned aggregate fields and generic containers (`Stack<T>`), built-in `Option`/`Result` library types, classes, closures, networking, GUI, and package tooling.
- Host has `rustc 1.99.1` / `cargo 1.99.1`; Nife benchmark suite lives in `tests/bench.py` with deterministic fixtures and artifact hashes.
- Language roadmap is in [`language-completeness.md`](language-completeness.md); low-memory OS-WebView framework plan is in [`webframe.md`](webframe.md).
- Head-to-head harness added in commit `93cebaa`: `tests/rust_parity.py` + 15 Rust std-only equivalents in `tests/bench/rust/`. Baseline against Nife pass66+67 (`/tmp/opencode/nife-rust-parity.json`, 11 runs after 2 warmups):
  - Compile: Nife ~1.24–2.69 ms vs Rust ~76–232 ms (Nife ~69.5x faster geomean).
  - Binary: Nife ~896–7,912 B vs Rust ~445–457 KB default / 338–347 KB stripped (Nife ~199x smaller default, ~151x stripped).
  - Runtime: Nife faster in 3/15 (`add`, `base64`, `hex`), within 5% in 3 (`jsonlit`, `stats`, `example-tone`), Rust faster in 9/15 (`loop`, `cond`, `divpow`, `buffer`, `bytescopy` etc. via LLVM auto-vectorization/closed-form optimization; Rust runtime geomean ~1.83x faster).
  - `example-tone` WAV artifact matched exact hash/size for both.
  - Honest gap: runtime codegen/loop optimization needs work to beat `rustc -O` broadly; Nife already leads compile speed, binary size, and codec cases.
  - Re-run after pass69 branch relaxation/static linking (`--runs 11`): Nife compile 0.84–2.42 ms vs Rust 75–205 ms (geomean 88.0× faster), binaries default 215.8× / stripped 163.9× smaller; runtime Nife wins 3/15 (`add`, `base64`, `hex`; `jsonlit`/`stats`/`tone` near parity), Rust geomean ~1.9× faster.
  - Re-run after pass70 Rust-gap phase 1 (`tests/rust_parity.py`, 7 runs, warmup 2): geomean Rust/Nife compile=74.82×, run=0.63×, binary=218.51×, stripped=166.01×. Nife wins 4/15 (`add`, `base64`, `hex`, `strlen`); Rust faster in 9, tie 2. Nife medians (ms): loop 10.079, cond 10.468, divpow 15.818, magicdiv64 16.369, strlen 5.401, buffer 6.145, bytescopy 3.440, jsonlit 8.634, base64 11.829, hex 10.561, sort 9.613, stats 20.059. Next: phase 2 SSE2 loop/buffer vectorization, then phase 3 structural work (`plans/rust-gap.md`).
  - Re-run after pass71 SSE2 loop/buffer vectorization (`tests/rust_parity.py`, 7 runs, warmup 2): Nife wins 6/15, Rust 7, tie 2; geomean Rust/Nife compile 73.48×, run 0.93×, binary 202.17×, stripped 153.59×. Nife wins `add`, `strlen`, `buffer`, `jsonlit`, Base64, and Hex; `buffer` is now a clear Nife win (1.385 vs 2.131 ms), while `loop` (3.377 vs 3.267 ms), `cond` (2.547 vs 2.038 ms), and `divpow` (5.243 vs 4.918 ms) remain close. Rust's larger remaining wins include `fib`, `magicdiv64`, `bytescopy`, `sort`, and `example-tone`; phase 2 is complete and phase 3 structural work is next.
  - Re-run after pass72 WP3 magicdiv/expression-temp (`5a17e9e`; `tests/rust_parity.py`): Nife wins 5/15, Rust 5, tie 5; geomean Rust/Nife compile 73.36×, run 0.98×, binary 203.81×, stripped 154.84×. `magicdiv64` is now close (8.300 vs 7.733 ms, down from ~2.15× gap); `fib` remains 14.539 vs 7.917 ms and `bytescopy` remains a Rust win. Pass 72 combined Sort radix cleanup (`99e3bba`), non-loop register placement (`d9659fb`, `3ac527d`), and WP3 magicdiv/expression-temp/`mayMutateState` (`5a17e9e`); WP2 callee-saved temp spill was rejected after `fib` regressed.

| Pass 72 WP3 key case (historical) | Nife ms | Rust ms | Result |
| --- | ---: | ---: | --- |
| `magicdiv64` | 8.300 | 7.733 | close Rust win |
| `loop` | ~3.4 | ~3.2 | tie/slight Rust |
| `buffer` | ~1.4 | ~2.1 | Nife win |
| `fib` | 14.539 | 7.917 | Rust win |

Pass 72 parity summary: Nife 5 wins, Rust 5, tie 5; geomean Rust/Nife compile 73.36×, run 0.98×, binary 203.81×, stripped 154.84×; `fib` 14.539 vs 7.917 ms, `magicdiv64` 8.300 vs 7.733 ms, with `bytescopy` still a Rust win.

## Execution plan

### 1. Head-to-head benchmark harness and baseline

- Add `tests/rust_parity.py` + `tests/bench/rust/*.rs` equivalents for representative fixtures (loop, fib, divpow, magicdiv64, strlen/string, buffer/bytescopy, JSON, Base64, Hex, CSV, sort, stats, matrix/geometry, WAV/PPM/terrain examples where fair).
- Measure per case: compile time (cold median), runtime (median/min after warmup), binary size (default rustc `-O` and stripped), startup/no-op executable time, peak RSS where meaningful; verify exact stdout/artifact parity.
- Record results in this plan and a README table; distinguish stdlib/runtime differences fairly and never claim wins without repeated paired runs.

### 2. Performance closure

- Use hotspot scouts each pass; keep only >=5% targeted or major clarity wins; shrink binaries where possible.
- Close remaining measured loss fixtures against `rustc -O`; run head-to-head after each accepted batch. Pass 70 closed Rust-gap phase 1; pass 71 closed phase 2 SSE2 loop/buffer vectorization; pass 72 kept non-loop register placement (`d9659fb`, `3ac527d`), Sort radix cleanup (`99e3bba`), and WP3 64-bit magic division/expression-temp/`mayMutateState` (`5a17e9e`), and rejected callee-saved temp spill across calls after a `fib` latency regression. Optional follow-ups: `bytescopy`, structural `fib`; closed-form reduction deferred.
- Keep testing bounds-safety, zero-init, ABI and exact output contracts.

### 3. Language capability milestones (from language-completeness)

1. **Value structs M1**: declarations, C-like layout, positional construction, field read/write, value copy/nesting, `in`/`ref` params, mutations, diagnostics, Linux+Windows tests. Plan detail to be saved in `plans/structs-m1.md`.
2. **M2 ABI**: M2a internal by-value struct params/returns, System V/Windows aggregate classification, staged calls/returns and hidden sret landed (`997d5d8`, `fa4b719`, `9239730`). M2b numeric-only C ABI struct exports and native `extern` by-value/pointer interop landed (`5ad2b22`, `e72398b`, `2d5bd78`), verified Linux natively and under Wine; non-numeric C struct fields remain rejected.
3. **Methods/this + enums/pattern matching**: M3.1 struct methods/`this` landed (`8d6d16f`, `8fc0158`, `263fe05`, `f48edff`) with `method_unit` and Linux/Wine coverage; M3.2 C-like enums with exhaustive statement `match` landed (`6e34b39`, `dd4e621`, `e5f002d`, `a7dbfc7`) with `enum_match_unit` (15 CTests total at M3.2), enum-field ABI cases, and Linux/Wine coverage; M3.3 payload enums, immutable binding patterns, and match expressions landed (`b1eb11a`, `ec49501`, `33736ed`) with `payload_enum_unit` (default CTest registered 16 targets at M3.3; now 23 with `generics_unit`, `view_unit`, and `match_guard_unit`), `run_tests.py --require-windows` 528 passed, and Linux/Wine coverage in `applications.py` and `struct_abi.py`; match guards landed through `54690e2` (issue #4, `plans/match-guards.md`) with `match_guard_unit`, three positive cases, 16 guard compile-fail fixtures, and Linux and Windows/Wine coverage (native Windows unverified); methods on enums and enum values across the C ABI remain deferred.
4. **Generics follow-ups, traits/interfaces, collections/iterators, error/option/result types, closures/delegates, RAII/destructors where ownership-safe**: G1/G2 landed with Linux/Windows/Wine tests (including G2c at `b419d66`); then add generic methods with own parameters, generic enum methods, const generics, traits/bounds, owned generic containers/iterators, built-in `Option`/`Result`, closures, and RAII where ownership-safe.
5. **Classes**: deterministic ownership/reference counting, no tracing GC; integrate with buffer/struct drop rules.
6. Remove arbitrary caps (JSON depth, argument counts, etc.) or justify each; add tooling/diagnostics.

### 4. Platform, libraries, ecosystem

- Networking/HTTP/TLS, compression/archives, SQLite, regex, XML/YAML/TOML, logging, CLI/UI helpers, cross-platform filesystem/threading/time/process APIs.
- Nife.WebFrame (Tauri-style low-memory OS-WebView desktop framework, no bundled Chromium/Node) per `webframe.md`.
- Native Windows verification, Unity/NifeEngine validation, GUI widget toolkit on SDL2/OpenGL/Vulkan.
- Formatter/linter/LSP/debug info/stack traces, package manager/registry, docs generator, project scaffolding.

### 5. Ergonomics and workflow

- Buffer/ownership ergonomics without lifetime annotation friction: affine ownership (call-site mode elision, consuming `buffer`/`mut buffer` parameters, `drop`, reassignment, flow joins, and pending argument borrows), the fixed-capacity `Arena` checkpoint library, and non-escaping local `in`/`ref` views with inferred non-lexical loans are implemented; next are gated byte slices (Gate 2B), returned/field-level/generic-derived views, owned fields, and safe defaults with explicit `unsafe` escape hatches.
- Fast compiles, small binaries, clear diagnostics.
- Each accepted milestone: full CTest, Linux/Nix/Windows packaging smoke tests, updated README/lib/tests/src docs, merge verified changes into long-lived `development` and push `development` only (short-lived local `dev/<topic>` branches from `development`, since Git disallows `development/<topic>`; delete merged temporary branches); release tags are created only from `main` after verified, clean, frozen `development` is promoted by fast-forward, without moving old tags; AUR publish remains on hold.

## Acceptance evidence

- `tests/rust_parity.py` table: Nife vs `rustc -O` for compile ms, run ms, binary bytes, startup ms, peak RSS (where measured), all with identical output/artifacts.
- Feature matrix in README/language-completeness marked supported only with both-target tests and docs.
- Release notes call out measured improvements and remaining gaps honestly.
