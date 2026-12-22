# Goal: make Nife the best native application language

## Standard

Nife does not claim to be best until measurable scoreboards show it beating Rust, C, C++, and C# in Nife's target domains: native CLI tools, codecs/media, desktop applications, game/engine plugins, and native services.

"Best" means winning on the axes users actually feel:

1. **Compile speed and iteration** — fastest full rebuilds and smallest compiler binary; currently ~70x faster than `rustc -O`.
2. **Binary size and startup** — smallest standalone native output and fastest cold start; currently hundreds of times smaller than default Rust.
3. **Runtime performance** — win the full head-to-head Rust suite on geomean, not just codecs; close `fib`, vector-loop, and memory-copy gaps with general optimizations only.
4. **Memory and safety** — deterministic no-GC ownership, borrow/move correctness, zeroed buffers, bounds checks, no hidden runtime, safe FFI boundary.
5. **Language completeness** — generics, traits/interfaces, classes/refcount, owned fields/RAII, arrays/slices, closures, `Option`/`Result`, exhaustive pattern matching (payload enums/bindings/match expressions), methods, enums, full modules.
6. **Tooling** — package manager/registry, build/run/test/bundle, formatter, linter, LSP, debugger, stack traces/DWARF, profiler, docs generator, test framework.
7. **Platform and interop** — native Linux and Windows verification, C ABI both directions, shared libraries, OS/network/threading/process APIs, WebFrame OS-WebView desktop stack, native widgets fallback; macOS support is postponed until the language is complete (`plans/macos-support.md`: `macos-x64` first, native `macos-arm64` later).
8. **Standard library and ecosystem** — batteries included for JSON, codecs, compression, TLS/crypto, HTTP, SQLite, regex, XML/YAML/TOML, logging, CLI, GUI, audio/graphics; real applications and third-party packages.
9. **Developer experience** — clear diagnostics, fast tests, stable syntax/semantics, readable docs, low ceremony, C#-like ergonomics without lifetime annotation friction.

## Scoreboard gates

Every milestone updates `tests/rust_parity.py`, `tests/bench.py`, packaging checks, and docs. No "better than X" claim without:

- exact output/artifact parity on all benchmark fixtures;
- reproducible paired medians vs `rustc -O` (and comparable C/C++/C# baselines where relevant);
- full CTest, `run_tests.py`, applications, C interop, and Linux/Wine checks;
- fresh compile-time and binary-size totals;
- review findings fixed;
- honest remaining-gap list.

## Bare C# / NativeAOT comparison baseline (2026-12-20)

"Bare C# without .NET" cannot execute directly: C# compiles to IL and needs a runtime/BCL. The closest self-contained baseline is `.NET 10.0.113` NativeAOT (`dotnet publish -c Release -r linux-x64 -p:PublishAot=true --self-contained true`), which still embeds the NativeAOT runtime, GC, and minimal BCL. Measured on the development host (AMD Ryzen 5 3600, Linux 7.2.15):

| Metric (same program) | C# NativeAOT | Nife | Nife advantage |
| --- | ---: | ---: | ---: |
| Hello binary size | 1,274,952 B (plus 2.86 MB `.dbg` unless disabled) | 768 B static syscall-only ELF | ~1,660x smaller |
| Hello process startup median (21 runs, includes exec) | 2.936 ms | 0.167 ms | ~17.6x faster |
| Compile (warm NuGet cache) | 2.6–3.0 s (`dotnet publish`) | ~1 ms | >2,500x faster |
| Cold compile (first restore) | 13.8 s | ~1 ms | >10,000x faster |
| 10M-iteration i64 accumulator loop | 9.265 ms (1.27 MB binary) | 6.679 ms (832 B binary) | ~1.39x faster |

Links: NativeAOT output is a dynamically linked PIE against `libc`/`libm`; Nife hello is statically linked with no runtime/GC. C# still wins massively on language surface and ecosystem (generics, classes/interfaces, LINQ, async, exceptions, reflection, BCL, IDE/debugger); closing that is the language roadmap, while Nife already wins deployment footprint, startup, compile time, and deterministic no-GC memory. Keep this as a scoreboard row once NativeAOT is installed; do not compare against full runtime-dependent C# for binary/startup claims.

## WebFrame phase 1 baseline (2026-12-20)

Nife.WebFrame phase 1 is recorded as a separate Linux-first row, not as a win over other frameworks. Measured with
`python3 tests/webframe.py --nifec build/nifec --nifeweb-pack build/nifeweb-pack --build-dir build --bench` on the development host (Linux 7.2.15 x86-64, WebKitGTK 2.54.1, GTK 3.24.52, Wine 11.20, isolated private Xvfb display); the machine-readable output is in [`webframe-baseline.json`](webframe-baseline.json) and the implementation notes are in [`webframe.md`](webframe.md).

| Metric | Measured | Status / limitation |
| --- | ---: | --- |
| Generated host executable (`app`) | 9,280 B | Linux dynamic ELF with `DT_RUNPATH=$ORIGIN` |
| Non-WebFrame hello executable (reference) | 488 B | Linux static syscall-only ELF |
| Linux helper `libnifeweb.so` | 155,816 B | Dynamic links system WebKitGTK 4.1/GTK 3; no bundled engine |
| Windows helper `nifeweb.dll` | 1.3 MB | Real WebView2 backend; uses installed Evergreen runtime and staged loader/license; 8 KB AOT Nife host |
| Deterministic asset pack (`demo.nwap`) | 1,994 B | 3 entries (`index.html`, `app.css`, `app.js`), external read-only file |
| Cold startup, spawn to scaffold `--test` exit | 334.472 ms median | 11 runs (min 327.816, max 341.932) under isolated Xvfb; no Tauri baseline |
| Helper asset counters | `asset_requests=3`, `asset_bytes=1856`, `asset_copies=0`, `events_dropped=0` | Mapped pack served over `nife://app/`; asset bytes never cross Nife event frames |
| Real Linux runtime | pass | WebKitGTK 4.1 window + scheme + Content-Type regression probe under Xvfb |
| Windows runtime | not implemented / unverified | Current ABI v2 stub exports all ten symbols and returns unsupported under Wine only |
| Tauri / Electron / Rust / C# baselines | not measured here | No paired same-host build/run; no comparative claim is made |
| Host/helper memory | not measured here | Current harness does not record `smaps_rollup`/process-tree metrics |

The ported `examples/webframe/tauri-vanilla` app preserves the Tauri vanilla look with local JavaScript only. ABI v2 now provides bounded UTF-8 JS↔Nife messaging, but the example still computes its greet message in the page. Remaining WebFrame gaps are tracked in [`webframe.md`](webframe.md): typed commands/capabilities, embedded/compressed packs, dev reload, multi-window/dialogs/tray, WebView2/native Windows verification, paired framework baselines, and memory counters. No framework performance win is claimed without paired measurements.

## Execution order

1. **Finish M3.3** payload enums, binding patterns, match expressions; land tests/review/docs.
2. **Land pass 73** vector loop hoist/end precompute, pre-prologue early-return fast path, fair `bytescopy` oracle; flip Rust runtime geomean and document residual gaps.
3. **Generics G1/G2** per `plans/generics.md`, then traits/interfaces/impl, arrays/slices, closures/delegates, error types, classes/refcount, owned fields/RAII.
4. **Backend**: optimizing IR/register allocator, loop/branch/vectorization depth, debug symbols/backtraces, sanitizer/fuzz harness; no benchmark-specific hacks or semantic shortcuts.
5. **Platform/runtime**: native Windows CI/runtime verification, complete C ABI, threading/network/process/filesystem APIs, typed WebFrame commands/capabilities (landed), WebView2 backend (landed, native CI smoke), portable app bundling (landed), GUI/widget path remaining.
6. **Tooling/ecosystem**: package manager/registry, formatter/linter/LSP/debugger, docs generator, framework/library breadth, real app ports and third-party packages.
7. **Hardening**: long-run fuzzing, compatibility corpus, security audit, license clarity, release discipline without moving published tags; AUR publish remains on hold until credentials exist.

## Guardrails

- Prefer general compiler/runtime/library mechanisms over fixture-specific shortcuts.
- Keep only benchmark-proven wins; record rejected prototypes with measurements.
- Preserve outputs, ABI, bounds-failure status `101`, zero-init contract, and published tags.
- Be honest about native Windows (Wine-only locally) and ecosystem maturity until proven otherwise.
