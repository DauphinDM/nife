# Rust parity and "better than Rust" campaign

## Goal

Make Nife measurably better than Rust on the axes that matter for native apps: runtime speed, compile time, startup, binary size, deterministic no-GC memory, syntax/ownership ergonomics, and full app/platform capability. Track honest head-to-head evidence instead of claims.

## Current baseline

- Nife 0.7.0 has 42 libraries, ELF64/PE32+ native output, no-GC owned buffers, value structs M1, fast startup/compile times, and strong microbenchmark results, but lacks classes/generics/traits/methods/pattern matching/closures/networking/GUI/package tooling.
- Host has `rustc 1.99.1` / `cargo 1.99.1`; Nife benchmark suite lives in `tests/bench.py` with deterministic fixtures and artifact hashes.
- Language roadmap is in [`language-completeness.md`](language-completeness.md); low-memory OS-WebView framework plan is in [`webframe.md`](webframe.md).
- Head-to-head harness added in commit `93cebaa`: `tests/rust_parity.py` + 15 Rust std-only equivalents in `tests/bench/rust/`. Baseline against Nife pass66+67 (`/tmp/opencode/nife-rust-parity.json`, 11 runs after 2 warmups):
  - Compile: Nife ~1.24–2.69 ms vs Rust ~76–232 ms (Nife ~69.5x faster geomean).
  - Binary: Nife ~896–7,912 B vs Rust ~445–457 KB default / 338–347 KB stripped (Nife ~199x smaller default, ~151x stripped).
  - Runtime: Nife faster in 3/15 (`add`, `base64`, `hex`), within 5% in 3 (`jsonlit`, `stats`, `example-tone`), Rust faster in 9/15 (`loop`, `cond`, `divpow`, `buffer`, `bytescopy` etc. via LLVM auto-vectorization/closed-form optimization; Rust runtime geomean ~1.83x faster).
  - `example-tone` WAV artifact matched exact hash/size for both.
  - Honest gap: runtime codegen/loop optimization needs work to beat `rustc -O` broadly; Nife already leads compile speed, binary size, and codec cases.
  - Re-run after pass69 branch relaxation/static linking (`--runs 11`): Nife compile 0.84–2.42 ms vs Rust 75–205 ms (geomean 88.0× faster), binaries default 215.8× / stripped 163.9× smaller; runtime Nife wins 3/15 (`add`, `base64`, `hex`; `jsonlit`/`stats`/`tone` near parity), Rust geomean ~1.9× faster.

## Execution plan

### 1. Head-to-head benchmark harness and baseline

- Add `tests/rust_parity.py` + `tests/bench/rust/*.rs` equivalents for representative fixtures (loop, fib, divpow, magicdiv64, strlen/string, buffer/bytescopy, JSON, Base64, Hex, CSV, sort, stats, matrix/geometry, WAV/PPM/terrain examples where fair).
- Measure per case: compile time (cold median), runtime (median/min after warmup), binary size (default rustc `-O` and stripped), startup/no-op executable time, peak RSS where meaningful; verify exact stdout/artifact parity.
- Record results in this plan and a README table; distinguish stdlib/runtime differences fairly and never claim wins without repeated paired runs.

### 2. Performance closure

- Use hotspot scouts each pass; keep only >=5% targeted or major clarity wins; shrink binaries where possible.
- Close remaining measured loss fixtures against `rustc -O`; run head-to-head after each accepted batch.
- Keep testing bounds-safety, zero-init, ABI and exact output contracts.

### 3. Language capability milestones (from language-completeness)

1. **Value structs M1**: declarations, C-like layout, positional construction, field read/write, value copy/nesting, `in`/`ref` params, mutations, diagnostics, Linux+Windows tests. Plan detail to be saved in `plans/structs-m1.md`.
2. **M2 ABI**: by-value struct params/returns, SysV/Windows aggregate classification, exports/native interop where safe.
3. **Methods/`impl`/`this` + enums/pattern matching**.
4. **Generics/monomorphization, traits/interfaces, collections/iterators, error/option/result types, closures/delegates, RAII/destructors where ownership-safe**.
5. **Classes**: deterministic ownership/reference counting, no tracing GC; integrate with buffer/struct drop rules.
6. Remove arbitrary caps (JSON depth, argument counts, etc.) or justify each; add tooling/diagnostics.

### 4. Platform, libraries, ecosystem

- Networking/HTTP/TLS, compression/archives, SQLite, regex, XML/YAML/TOML, logging, CLI/UI helpers, cross-platform filesystem/threading/time/process APIs.
- Nife.WebFrame (Tauri-style low-memory OS-WebView desktop framework, no bundled Chromium/Node) per `webframe.md`.
- Native Windows verification, Unity/NifeEngine validation, GUI widget toolkit on SDL2/OpenGL/Vulkan.
- Formatter/linter/LSP/debug info/stack traces, package manager/registry, docs generator, project scaffolding.

### 5. Ergonomics and workflow

- Buffer/ownership ergonomics without lifetime annotation friction; safe defaults with explicit `unsafe` escape hatches.
- Fast compiles, small binaries, clear diagnostics.
- Each accepted milestone: full CTest, Linux/Nix/Windows packaging smoke tests, updated README/lib/tests/src docs, commit/push both `feature/library-catalog` and `main`, periodic release tags without moving old tags; AUR publish remains on hold.

## Acceptance evidence

- `tests/rust_parity.py` table: Nife vs `rustc -O` for compile ms, run ms, binary bytes, startup ms, peak RSS (where measured), all with identical output/artifacts.
- Feature matrix in README/language-completeness marked supported only with both-target tests and docs.
- Release notes call out measured improvements and remaining gaps honestly.
