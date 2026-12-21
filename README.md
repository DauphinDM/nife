<p align="center">
  <picture>
    <source media="(prefers-color-scheme: dark)" srcset="assets/nife-lockup-dark.png">
    <source media="(prefers-color-scheme: light)" srcset="assets/nife-lockup-light.png">
    <img src="assets/nife-lockup-light.png" alt="nife, an x86-64 systems language" width="100%">
  </picture>
</p>

# Nife

Nife is a small systems programming language and compiler. `nifec` compiles `.nife` source into x86-64 Linux ELF64 or Windows PE32+ executables, or C-ABI shared libraries with `--shared`, without LLVM, an external linker, or a separate runtime for standalone programs.

This checkout builds **0.8.1** for local development. It includes 46 [Nife libraries](lib/README.md) for tasks ranging from parsing JSON and encoding bytes to generating audio and rendering 3D scenes. The compiler is C++20; the libraries and gameplay plugin are written in Nife.

## Examples

| Landscape | Preview | Crystal | Vulkan |
| :---: | :---: | :---: | :---: |
| [<img src="assets/screenshots/landscape.png" width="190" alt="Procedural landscape rendered by Nife">](examples/README.md#landscape) | [<img src="assets/screenshots/orbit.png" width="190" alt="Orbit demo in an SDL2 window">](examples/README.md#preview) | [<img src="assets/screenshots/prism.png" width="190" alt="Prism OpenGL crystal demo">](examples/README.md#crystal) | [<img src="assets/screenshots/vulkan.png" width="190" alt="Vulkan crystal scene with orbiting shards">](examples/README.md#vulkan) |
| Software rasterizer | SDL2 window | OpenGL | Vulkan |

The [eleven examples](examples/README.md) include `codec` for Base64, hex and CRC-32, `stats` for integer summaries, `terrain` for procedural maps, `tone` for WAV synthesis, and `generics` for generic structs, functions, and methods.

## Engine plugin

[`engine/`](engine/README.md) contains a small Unity-style C# host that loads Nife gameplay code as a native plugin. `nifec --shared` emits `libgameplay.so` or `gameplay.dll` with exported C-ABI functions; the .NET 10 host loads that library at runtime, calls the gameplay functions every frame, and renders 12 animated crystal, cube, and octahedron entities with SDL2 + OpenGL. The same DLL can be dropped into Unity as a native plugin and called with P/Invoke.

```sh
cmake --build build --target engine_plugin
cmake --build build --target engine_host   # when dotnet is found at configure time
./build/engine/host/NifeEngine --plugin ./build/engine/linux-x64/libgameplay.so --test
```

The headless check prints `NifeEngine: loaded plugin with 12 entities; verified 120 simulated frames`. See [`engine/README.md`](engine/README.md) for controls, the plugin ABI, exit codes, and the Unity `DllImport` wrapper.

## Nife.WebFrame (ABI v2)

[`lib/WebFrame.nife`](lib/README.md#webframe) is the OS-WebView desktop app library. On Linux the native helper `share/nife/native/linux-x64/libnifeweb.so` embeds system WebKitGTK 4.1 on GTK 3; on Windows the build provides `share/nife/native/windows-x64/nifeweb.dll`, an identical-symbol unsupported stub (no WebView2 SDK or runtime yet). `nifeweb-pack` creates a starter project, packs deterministic read-only `.nwap` asset files, and inspects them. No Chromium, Node, npm, bundler, localhost server, or WebView2 runtime is bundled.

Build-tree helpers are staged next to `nifec` at `<nifec-dir>/share/nife/native/<target>/` in both single- and multi-config generators. `nifec` stages imported helpers beside generated executables and emits `DT_RUNPATH=$ORIGIN` on dynamic Linux executables; Windows uses the loader's executable-directory search for `nifeweb.dll`. The helper serves only validated pack entries over `nife://app/` with a fixed CSP/navigation policy and a minimal MIME allowlist, and never serves the manifest. `WebFrame` exposes lifecycle, load, event polling, error text, metrics, and fixed event-frame decoding; `WebFrame.Run` loads the default `index.html` entry, while custom entry paths use `Open` and `Load`. On Linux, `Open` requires ABI 2. Use `Wait`, `PollMessage` and `SendBuffer` for [UTF-8 messaging](lib/README.md#webframe-messaging) with `window.nife.send` and `window.nife.onmessage` (65,536 bytes per message). `Run` discards messages. Typed commands and permissions are not implemented.

The real Linux helper requires `pkg-config` with the `webkit2gtk-4.1` and `gtk+-3.0` development packages (Debian/Ubuntu `libwebkit2gtk-4.1-dev`, `libgtk-3-dev`; runtime `libwebkit2gtk-4.1-0`, `libgtk-3-0` or distro equivalents). Without them CMake builds the unsupported stub unless `-DNIFE_WEBFRAME_REQUIRE_WEBKITGTK=ON` is passed; Linux release packaging sets it and fails instead of shipping a stub. Installed toolchains place `nifeweb-pack` under `bin/` and the active helper under `share/nife/native/<target>/` in the `compiler` component.

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build --parallel
./build/nifeweb-pack create demo --name Demo
./build/nifeweb-pack pack demo -o demo.nwap
./build/nifec --target linux-x64 -o demo-app demo/app.nife
./demo-app demo.nwap --test   # 0 after LOAD_FINISHED; needs a display
python3 tests/webframe.py --nifec build/nifec --nifeweb-pack build/nifeweb-pack --build-dir build --bench
```

[`examples/webframe/tauri-vanilla`](examples/webframe/tauri-vanilla/README.md) is the Tauri vanilla template ported to WebFrame phase 1 with local JavaScript only (the greet button is computed in the page). `tests/webframe.py --bench` runs the real helper under an isolated private Xvfb display; missing Xvfb/xauth, WebKitGTK runtime, or a real helper reports skip `77`/unverified instead of a pass. The Linux-only WebFrame CTest checks include runtime security regressions: invalid `nife://` assets are rejected, CSP blocks inline/remote script execution and network fetches, and remote navigation or new windows are denied with zero loopback hits while a local `ok.html` control loads. On Windows, Wine loads the stub, calls all ten exports, and confirms unsupported results; native Windows WebView2 execution is not implemented or claimed. Phase 1 baseline: [`plans/webframe-baseline.json`](plans/webframe-baseline.json) and [`plans/webframe.md`](plans/webframe.md).

## Build

Requirements are CMake 3.20+ and a C++20 compiler. SDL2, OpenGL, and Vulkan are only needed at runtime for the graphical examples; building the compiler and examples doesn't require their headers or libraries. Building the engine host also needs the .NET 10 SDK. Building the real Linux WebFrame helper needs `pkg-config` plus WebKitGTK 4.1 and GTK 3 development packages (`libwebkit2gtk-4.1-dev` and `libgtk-3-dev` on Debian/Ubuntu); without them CMake builds an unsupported stub unless `-DNIFE_WEBFRAME_REQUIRE_WEBKITGTK=ON` is set.

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
cmake --build build --target examples
```

The compiler is created at `build/nifec`. The examples are built for both targets under `build/examples/linux-x64/` and `build/examples/windows-x64/`. For a multi-config generator, add `--config Release` to the build commands.

To install the compiler and the Nife libraries:

```sh
cmake --install build --prefix /usr/local
```

This installs `nifec` under `bin/`, copies the `.nife` libraries, examples, shaders, and engine sources under `share/nife/`, and installs the README files under `share/doc/nife/`.

## Performance

Generated machine code uses compact x86-64 encodings (iterative rel32-to-rel8 branch relaxation with dead jump removal), immediate ALU operations, direct leaf and pure operand handling, fused boolean and ternary branches, bounded inlining of small pure single-return user functions, function-wide register placement for up to five hot value-only loop locals (RBX/R12–R15), inline buffer access uses indexed SIB loads/stores (dropping the address add), compile-time elimination of redundant bounds checks for constant-length buffers, repeated same-index accesses in straight-line code, canonical loop-induction guards and buffer-length-relative loop bounds (proofs revalidated after index evaluation), constant folding of `Str.Length`/`Str.ByteAt` for immutable string-literal locals, negative integer/float literal folding, multiply-by-constant strength reduction to xor/neg/shift, exact power-of-two float division lowering to reciprocal multiplication, hardware `F64.Sqrt` (`sqrtsd`) and `F64.Abs` bit clear with inlined float bit builtins and pure ternary `Math.Sqrt` wrapper inlining, one shared cold bounds-failure stub per function and length operations, exact integer and string-length constant propagation, assignment bound reseeding and `Buffer.New(variable)` length aliases with mutation/call invalidation, direct register updates and pure temporary ordering with buffer-write spill avoidance, `test` bitmask comparisons with safe implied `&&` conjuncts, fused division/modulo evaluation with a quotient cache, register placement for pure call arguments, power-of-two and magic-number 32- and 64-bit constant division/modulo, SSE2 16-byte page-safe string length/equality/case-fold scans and first-byte search scanning, SSE2 16-byte `Str.ToBuffer` copies, allocation-free decimal integer parsing, two-digit reciprocal decimal formatting with a direct stdout write helper, and single-write numeric/bool `Console.WriteLine`. A free-list allocator reuses dropped small buffers and retains two medium and two large allocations up to 2.5 MiB, zero-filling every byte exposed by `Buffer.New` reuse; an unsafe-gated `Buffer.NewUninitialized` skips zeroing for internal callers that overwrite every byte before returning, and shared libraries protect cache state with a spinlock. Libraries avoid repeated string rescans, scan `Path` components/extensions with one length read and bounded reverse SSE2 scans instead of buffer copies, specialize `Endian` 16/32/64-bit reads and writes with inlined bounds checks, 32-bit buffer loads/stores, and hardware `bswap` (`U32.Bswap`/`U64.Bswap`), validate JSON literals/numbers/UTF-8 in one pass with word-wise literal checks, native SSE2 `Buffer.JsonStringEnd` for string values/keys with exact escape/UTF-8 validation, SWAR digit-run skipping in number scans, single-pass key validation/matching, and inline scalar member values, inline scalar fast paths inside containers, compact delimiter lookahead with native bounded SSE2 whitespace scan fallback, use page-safe SSE2 16-byte `Str.StartsWith`/`EndsWith` compares, zero-copy `Str.Find` and `Buffer.Find` paths in `Text` (search uses SSE2 first-byte scans), expose buffer-only `Glob.MatchesBytes`, scan CSV field counts and extract fields with native bounded pair-skipping quote/unquote scanners (single word load per short-field pair) and progressive capacity-checked destination writes, scan INI lines with SWAR newline/CR skipping and inline section/key trimming, search strings without length rescans, compare buffers and copy or move ranges with 4x16-byte SSE2 blocks, 8-byte words, and byte tails (reused by `Text.Replace`/`Trim`, `Ini.GetBytes`, and `Wav` payloads while `Text.Replace` scans with zero-copy `Buffer.Find`), and fold/compare strings case-insensitively with SSE2 without copies, add validated/buffer-key JSON lookup entry points, compare 4-byte plain-ASCII JSON keys by word, inline URL hex nibble encode/decode arithmetic, encode large Hex 4 input bytes to 8 characters with a nibble map and two 32-bit stores, encode small Base64 with inline ASCII arithmetic and large payloads with a native bounded stack-map encoder, validate Base64/Hex prefixes with shared bounded SSE2 range-mask scans, decode small Base64 with inline arithmetic and large paths with native bounded stack-map decoders for Base64 and Hex, format decimal integers with power-of-ten digit-count branches and two digits per quotient, size `VarInt` encodings with a 1–10-byte threshold tree, inline pixel bounds checks, axis-aligned line paths, incremental quotient/remainder diagonal line strokes, and 4-pixel unrolled span writes in `Graphics`, scan ASCII UTF-8 runs with a bounded SSE2 helper, compute Adler-32 with a native SSE2 prefix/column accumulator, trim whitespace with bounded native SSE2 forward/backward scans, build eight 256-entry reflected CRC-32 tables for buffers of at least 1024 bytes and consume eight bytes per lookup round, with byte-table/bitwise fallbacks for shorter inputs, inline lattice mixing and floor/smooth step in `Noise.Value2D`, blend `Color` channels without helper calls, write canvas/image pixels with overlapping 32-bit PPM loops, 4-pixel packed PPM encode/decode, row-copy `Image.Crop` via SSE2 `Buffer.Copy`, two-pair `Image.FlipHorizontal` swaps, an exact integer-scale byte-stride path in `Image.Resize`, and copy `Graphics.SaveBmp` canvases with `Buffer.Copy`, use insertion sort for small `Sort` counts and three-pass 11-bit LSD radix sort for large counts with a heapsort fallback near the maximum count, compute Statistics MinMax and Mean with native SSE2 signed-lane MinMax/select and exact i64 lane-sum helpers, and ordered compensated Variance natively with scalar SSE2, replace modulo with wrap arithmetic in `IntMap` probing and `Queue` head/tail updates, inline malformed-header checks in collection `Put`/`Get`/`Remove`/`Enqueue`/`Peek`/`Dequeue`/`Push`/`Pop`/`Add`/`RemoveAt` paths, read heap children once in `Heap.Pop`, and shift `IntList.RemoveAt` tails with SSE2 `Buffer.Move`, sign-extend packed i16 audio samples with arithmetic shifts, scale under 100% with i32 multiply/divide and two samples per 32-bit read/write, mix saturating packed words, and generate packed `Audio.Square` output with a half-period phase compare, and advance image resampling with exact quotient/remainder steps instead of repeated subtraction.

Pass 71 adds canonical pure i32 `while` loop SSE2 vectorization (8 lanes in 2 XMM registers with horizontal reduction, guarded strict/`<=` bounds, signed shifts, power-of-two signed div/mod and fused `(i/C)+(i%C)`, constant multiply shift/add decomposition, conditional mask updates with implied-conjunct handling and exact i32 wrapping) plus byte-buffer `paddb` fill and `psadbw`/`paddq` sum vectorization with runtime guards and scalar tails that preserve failure order and status `101`. Paired against the M2a baseline (11 runs, warmup 2): `loop` 10.267 -> 3.441 ms (-66.5%), `cond` 10.388 -> 2.526 ms (-75.7%), `divpow` 15.977 -> 5.326 ms (-66.7%), and `buffer` 6.453 -> 1.425 ms (-77.9%), all targets met; full 55-fixture suite runtime 438.006 -> 399.451 ms (-8.8%) with all outputs and artifact hashes matching.

Pass 72 also lowers 64-bit magic division with unsigned-multiply sign-mask correction and unsigned power-of-two factoring, treats read-only builtins as non-mutating for index spill avoidance, and emits pure right-hand expressions into scratch temporaries: `magicdiv64` drops 16.614 -> 8.253 ms (-50.3%), `i64fmt` -25.2%, full-suite runtime sum -3.4%, and binaries shrink by ~1.5 KB with all outputs matched.

A repeatable stdlib-only benchmark suite lives in [`tests/bench.py`](tests/bench.py), with deterministic programs in [`tests/bench/`](tests/bench):

```sh
python3 tests/bench.py --nifec build/nifec --runs 5 --warmup 1 --json build/bench/results.json
```

Head-to-head Nife vs `rustc -O` measurements (compile time, runtime, binary size, artifact parity) use [`tests/rust_parity.py`](tests/rust_parity.py) and 15 Rust equivalents in `tests/bench/rust/`:

```sh
python3 tests/rust_parity.py --nifec build/nifec --runs 11 --warmup 2
```

Pass 72 places eligible direct non-loop parameters and locals used at least twice in otherwise unused callee-saved registers (RBX, R12–R15) after loop allocation, with direct argument-register-to-register parameter setup and register-to-register LEA immediates, and trims `Sort` radix histogram/scatter temporaries. The sort fixture drops 9.438 -> 7.904 ms (-16.3%, 15-run paired), binaries shrink by 840 B across the suite, and there are no regressions over 5%.

Pass 73 reserves spare XMM registers for loop-invariant vector constants, precomputes vector block counts in 64-bit GPRs, adds a pre-prologue fast return for simple scalar guard functions using incoming argument registers, and makes the Rust `bytescopy` oracle keep all 30 rounds fairly: `cond` -13.0%, `divpow` -12.1%, `fib` -24.0%, `loop` -4.0%, full-suite runtime -1.42%, binaries +64 B with all outputs matched.

Current honest baseline on the development host (pass 73 rerun): Nife compiles ~71× faster, emits ~204× smaller binaries (default Rust) and ~155× smaller stripped binaries, and wins 7 of 15 runtime cases with 4 ties while Rust wins 4 (Rust/Nife runtime geomean 1.05×, Nife faster). Remaining gaps and language capabilities are tracked in [`plans/rust-parity.md`](plans/rust-parity.md), [`plans/best-language.md`](plans/best-language.md), and [`plans/language-completeness.md`](plans/language-completeness.md).

Example medians on the development x86-64 Linux machine (Release build, `0328cf6` baseline -> current):

| Case | Baseline | Current | Change |
| --- | ---: | ---: | ---: |
| 20M integer loop | 39.16 ms | 15.16 ms | -61% |
| Recursive `Fib(32)` | 16.70 ms | 14.27 ms | -15% |
| 4M byte writes + reads | 19.57 ms | 10.27 ms | -48% |
| JSON array validation | 199.57 ms | 11.87 ms | -94.1% |
| JSON literal validation | 197.60 ms | 9.20 ms | -95.3% |
| Base64 encode + 3 decodes | 359.59 ms | 14.04 ms | -96.1% |
| Hex encode + 3 decodes | 223.87 ms | 10.96 ms | -95.1% |
| 50k glob matches | 545.59 ms | 5.17 ms | -99.1% |
| 20M `Str.Length` loop | 417.63 ms | 10.35 ms | -97.5% |
| Guard-rich 20M loop | 39.23 ms | 11.63 ms | -70% |
| 20M power-of-two div/mod | 222.82 ms | 24.93 ms | -89% |
| 5M magic-number 32-bit div/mod | 119.18 ms | 23.66 ms | -80% |
| 3M magic-number 64-bit div/mod | 118.53 ms | 21.90 ms | -82% |
| 200k `Numbers.FormatI64` calls | 36.27 ms | 6.54 ms | -82% |
| 200k long string comparisons | 38.42 ms | 9.06 ms | -76% |
| 200k `Str.ToBuffer` copies of a 124-byte string | 994.05 ms | 4.33 ms | -99.6% |
| 400k Text prefix/suffix/find ops | 3782.84 ms | 7.68 ms | -99.8% |
| 200k CSV count + field calls | 1145.41 ms | 12.34 ms | -98.9% |
| 50k `DateTime` round trips (11 runs after 3 warmups; `9c667d3`: 11.088 ms) | 25.704 ms | 2.12 ms | -92% |
| 16x `Text.Trim` on 3x1 MiB mixed whitespace (pass-49 baseline) | 76.92 ms | 4.44 ms | -94% |
| 200k mixed 16/32/64-bit endian ops | 30.69 ms | 8.95 ms | -71% |
| 100k long path operations | 729.52 ms | 10.73 ms | -98.5% |
| 10x string/number JSON validation | 63.67 ms | 2.75 ms | -95.7% |
| JSON key lookup (`TryGetValidBytes`, pass-45 baseline) | 14.97 ms | 6.88 ms | -54.0% |
| 200x URL encode + decode of 2 KiB | 19.37 ms | 3.81 ms | -80% |
| 400x lookup in 6 KiB INI config | 22.55 ms | 4.00 ms | -82% |
| 200k VarInt write+read cycles | 17.66 ms | 6.58 ms | -63% |
| 100k 240-byte case-insensitive compares | 1364.44 ms | 3.87 ms | -99.7% |
| 100 1MB buffer comparisons | 458.57 ms | 6.75 ms | -98.5% |
| 30x (1 MiB copy + 1 MiB move) | 237.33 ms | 4.32 ms | -98.2% |
| 300k decimal i64 parses | 56.07 ms | 5.12 ms | -91% |
| 200k small Base64+Hex decodes | 32.79 ms | 9.35 ms | -71% |
| 20x `Text.Replace` over 64 KiB | 15.61 ms | 0.57 ms | -96% |
| 10x 256 KiB WAV encode/decode | 19.91 ms | 1.01 ms | -95% |
| 200k small Base64 encodes | 1022.66 ms | 4.50 ms | -99.6% |
| 5x 4MB UTF-8 ASCII validation | 184.49 ms | 8.01 ms | -96% |
| 4x 4MB Adler-32 checksums | 122.42 ms | 6.20 ms | -95% |
| 5x 1MB CRC-32 checksums | 248.53 ms | 6.23 ms | -97.5% |
| PPM encode + decode | 27.76 ms | 7.08 ms | -74.5% |
| Audio volume + mix | 41.21 ms | 5.79 ms | -86% |
| 10x sort 50k packed i32s | 107.98 ms | 7.90 ms | -92.7% |
| 10x MinMax+Mean+Variance on 500k i32s | 99.57 ms | 20.03 ms | -80% |
| Collection workload (IntMap/Queue/Heap/IntList) | 31.68 ms | 2.09 ms | -93% |
| 180k formatted integer lines | 100.56 ms | 46.62 ms | -53.6% |
| 200k small-buffer allocations | 937.11 ms | 1.19 ms | -99.9% |
| `landscape` example | 29.75 ms | 6.87 ms | -77% |
| 10x 800x600 `FillRect` | 12.44 ms | 3.22 ms | -74% |
| 20x 50 diagonal lines | 5.67 ms | 2.82 ms | -50% |
| 20x Image Crop/Flip/Resize workload | 176.03 ms | 2.61 ms | -98.5% |
| 50x exact 2x `Image.Resize` downscale | 56.83 ms | 2.24 ms | -96% |
| `terrain` example | 36.45 ms | 16.93 ms | -54% |
| `tone` example | 5.04 ms | 1.36 ms | -73% |

Compile times for small programs stay around 1-2 ms. `nifec` statically links its Linux C++ runtime to cut process startup overhead; static ELF runtime state is emitted as NOBITS `.bss`, avoiding page padding when text crosses a 4 KiB boundary (for example the Base64 benchmark shrank from 8488 to 6280 bytes), and iterative branch relaxation shrinks generated binaries broadly (~8.4% across the benchmark suite). Example benchmarks also verify generated artifact sizes and SHA-256 checksums across runs. The full table and follow-up targets are in [`plans/performance.md`](plans/performance.md).

## Install and packages

This checkout and the [packaging scripts](packaging/README.md) target **0.8.1**. The latest published release and assets are listed on the [GitHub releases page](https://github.com/DauphinDM/nife/releases). Local **0.8.1** artifacts are written under the ignored `dist/` directory; the packaging scripts do not upload to AUR.

GitHub releases have two channels. **Stable** releases are immutable annotated `v*` tags from `main` and are the latest non-prerelease release. **Nightly** builds are rolling prereleases tagged `nightly`, built from the latest `development` commit with the same artifact formats and the base root `VERSION` (no nightly version suffix); they are never marked latest and never update stable tags, AUR, or package indexes. See the [release guide](RELEASE_GUIDE.md) for both channels, the nightly schedule, and verification rules.

| Format | Build / artifact |
| --- | --- |
| Arch / AUR | `packaging/aur/nife/` and `packaging/aur/nife-git/`; local package `dist/arch/nife-0.8.1-1-x86_64.pkg.tar.zst` |
| Debian / Ubuntu | `packaging/debian/`; `dist/deb/nife_0.8.1-1_amd64.deb` |
| Fedora / RPM | `packaging/rpm/nife.spec`; `dist/rpm/nife-0.8.1-1.x86_64.rpm` |
| AppImage | `packaging/appimage/`; `dist/appimage/Nife-0.8.1-x86_64.AppImage` |
| Installation Manager AppImage | `packaging/linux/build_manager.py`; `dist/appimage/NifeInstallationManager-0.8.1-x86_64.AppImage` |
| Nix | root `flake.nix` + `nix/package.nix`; `nix build .#nife` |
| Portable Linux | `dist/linux/nife-0.8.1-linux-x64.tar.gz` |
| Windows | Legacy `dist/windows/NifeInstaller.exe`, portable ZIP, and `NifeInstallationManagerSetup.exe` (build from source) |

```sh
python3 packaging/build_linux.py --format all --update-aur-checksum
python3 packaging/linux/build_manager.py
python3 packaging/windows/build_manager.py
python3 packaging/windows/build_installer.py
```

The Linux compiler-package builder needs Python 3, CMake/C++20, `makepkg`, `podman`, and `curl`; it does not install anything on the host. The legacy Windows component installer is a static Win32 executable built with MinGW-w64 and embeds offline payloads.

The Nife Installation Manager is a separate graphical tool for users who prefer not to use the CLI. Its Windows setup offers per-user or all-users installation and adds a Start Menu entry; its Linux build is a Nife.WebFrame AppImage. Both managers check stable and nightly GitHub releases on launch, verify each archive's SHA-256 digest, and install selected compiler/library components only after the user requests it. Repair, default-version switching, and uninstall are manual. Manager assets are being added to development/nightly packaging; already-published `v0.8.1` assets are unchanged. See the [Windows guide](packaging/windows/README.md) and [Linux guide](packaging/linux/README.md).

### Selecting libraries

Full Linux installs and the portable Windows ZIP include all 46 modules (9 groups; Graphics has 5, including `WebFrame`; `core` has `Option` and `Result`). For a smaller Linux install, select the compiler and one component per CMake command. For example, `lib-ppm` also installs its dependency `Graphics`:

```sh
cmake --install build --prefix "$PWD/build/minimal" --component compiler
cmake --install build --prefix "$PWD/build/minimal" --component lib-ppm
./build/minimal/bin/nifec --list-libs
```

On Windows, choose libraries in the installer or use Command Prompt with a fresh install root. **Reusing a version and root replaces its selection and removes omitted components.** Use `compiler,libraries` for the compiler and every module, or `all` for every component.

```bat
dist\windows\NifeInstaller.exe --list
dist\windows\NifeInstaller.exe --install "%LOCALAPPDATA%\NifeDev" 0.8.1 compiler,lib-ppm
"%LOCALAPPDATA%\NifeDev\0.8.1\bin\nifec.exe" --list-libs
```

### Package repositories and indexes

Signed APT, DNF/RPM, and pacman repositories are hosted on GitHub Pages at
<https://dauphindm.github.io/nife-packages/> with the public signing key
`https://dauphindm.github.io/nife-packages/nife-packages.asc` (fingerprint
`6956B753A5C1751DA32C42AB6CB270459AF64E01`).

Debian / Ubuntu:

```sh
sudo install -d /etc/apt/keyrings
curl -fsSL https://dauphindm.github.io/nife-packages/nife-packages.asc | sudo gpg --dearmor -o /etc/apt/keyrings/nife.gpg
echo "deb [signed-by=/etc/apt/keyrings/nife.gpg] https://dauphindm.github.io/nife-packages/apt stable main" | sudo tee /etc/apt/sources.list.d/nife.list
sudo apt update && sudo apt install nife
```

Fedora / RHEL-family:

```sh
sudo tee /etc/yum.repos.d/nife.repo <<'EOF'
[nife]
name=Nife
baseurl=https://dauphindm.github.io/nife-packages/rpm/x86_64
enabled=1
gpgcheck=1
gpgkey=https://dauphindm.github.io/nife-packages/nife-packages.asc
EOF
sudo dnf install nife
```

Arch Linux:

```sh
curl -fsSL https://dauphindm.github.io/nife-packages/nife-packages.asc -o /tmp/nife-packages.asc
sudo pacman-key --add /tmp/nife-packages.asc
sudo pacman-key --lsign-key 6956B753A5C1751DA32C42AB6CB270459AF64E01
sudo tee -a /etc/pacman.conf <<'EOF'
[nife]
SigLevel = Required DatabaseRequired
Server = https://dauphindm.github.io/nife-packages/arch/x86_64
EOF
sudo pacman -Sy nife
```

If your keyring was never initialized, run `sudo pacman-key --init && sudo pacman-key --populate archlinux` before adding the key.

Other indexes:

- Homebrew tap: `brew tap DauphinDM/nife && brew trust --formula dauphindm/nife/nife && brew install nife`
- Scoop bucket: `scoop bucket add nife https://github.com/DauphinDM/scoop-nife && scoop install nife`
- Nix flake: `nix build github:DauphinDM/nife#nife`
- winget and Chocolatey manifests live under [`packaging/winget/`](packaging/winget/README.md) and [`packaging/chocolatey/`](packaging/chocolatey/README.md); official submissions depend on account/license acceptance.

## Hello, Nife

Save this as `hello.nife`:

```nife
using std;

public void Main() {
    Console.WriteLine("Hello from Nife");
}
```

Compile it for either target:

```sh
./build/nifec --target linux-x64 -o hello hello.nife
./build/nifec --target windows-x64 -o hello.exe hello.nife
./hello
```

On Windows, run `nifec.exe` instead (it is under `build\Release\` for a multi-config build) and run `hello.exe`.

Here is a slightly larger program that prints `42`:

```nife
namespace Demo;
using std;

private i32 Double(i32 n) => n * 2;

public i32 Main() {
    mut buffer data = Buffer.New(4);
    Buffer.Write32(ref data, 0, Double(21));
    Console.WriteLine(Buffer.Read32(in data, 0));
    return 0;
}
```

Nife keeps the rules small and explicit. Types are `i32`, `i64`, `u32`, `u64`, `f32`, `f64`, `bool`, `str`, `buffer`, user-defined value structs, and C-like enums (including payload-carrying variants). Locals are immutable unless marked `mut`, numbers do not convert implicitly (use `as`), and a `buffer` has one owner that is released deterministically. Borrow a buffer with `in` (read-only) or `ref` (mutable), or pass it by value to consume it; call-site modes may be omitted when the parameter declaration is clear, and owning buffers can be dropped or reassigned. A local `in`/`ref` view can also alias a `buffer` or value struct without taking ownership. Native calls are declared with `extern` and must be called from an `unsafe` block or an `unsafe` function. See [Buffers and ownership](#buffers-and-ownership).

The full API and library reference is in [`lib/README.md`](lib/README.md).

## Buffers and ownership

A `buffer` has one owner, held in a local or an internal by-value parameter. `in buffer` is a read-only borrow, `ref buffer` is a mutable borrow, and a plain `buffer` or `mut buffer` parameter consumes ownership. Call sites may omit `in`/`ref` and the compiler infers the mode from the parameter declaration, while explicit modes remain legal and are checked (`E0360`). An owned `buffer` parameter is an immutable binding: it can be read, borrowed with `in`, moved, returned, or dropped, but byte writes and `ref` borrowing need `mut buffer`. `mut` is a binding modifier, not an ABI mode; combining it with `in`/`ref` reports `E0611`, and it is also accepted on ordinary by-value scalar and struct parameters.

```nife
namespace Demo;
using std;

private buffer Reset(mut buffer data) {
    data = Buffer.New(16);
    data[0] = 7;
    return data;
}

public i32 Main() {
    mut buffer data = Buffer.New(8);
    Buffer.Write32(data, 0, 21); // inferred ref
    buffer inner = data;         // move into a nested owner
    data = Reset(inner);         // pass ownership and reassign the outer slot
    if (Buffer.Read32(data, 0) != 7) { return 1; }
    drop data;                   // early release
    return 0;
}
```

The compiler tracks each owning buffer as live, moved, or maybe moved. `if`/`else`, `match` statements and expressions, ternaries, short-circuit `&&`/`||`, and `while` fixed points join paths; branches ending in `return`, `break`, or `continue` do not join the normal path, and loops account for zero iterations. Using a definitely moved buffer reports `E0373`; using one moved on only some paths reports `E0600`. Moving an outer local into a nested scope or into an owned argument or return is allowed, and the source becomes moved. `drop data;` releases an owning buffer early; dropping a definitely moved or maybe-moved buffer reports `E0373` or `E0600`. A mutable owner can be reassigned with `data = expr;`: the right-hand side is evaluated first (it may read, borrow, or move the old owner), then any allocation still in the slot is dropped and the new owner is stored, restoring a maybe-moved owner to live. `data = data;` reports `E0610`. `drop` is contextual: only `drop identifier;` is a drop statement, so identifiers named `drop` and calls such as `drop(data)` keep their normal meaning.

Borrows last for their call. A borrowed buffer cannot be moved, returned, dropped, or reassigned (`E0371`, `E0601`, `E0602`), and passing the same variable twice in one call is an error if either use is `ref` (`E0363`). Arguments evaluate left-to-right, and a borrow created by an earlier argument stays pending while later arguments of that call are evaluated. For example, when `Read` borrows its first argument and `Consume` takes ownership, both `Read(data, Consume(data))` and `data[0] = Consume(data)` report `E0363` because the write destination also borrows `data`. Once a nested call argument completes, its borrow is released, so `F(Buffer.Length(data), data)` can move `data` in the later argument. Inferred borrows still require a variable (`E0361`) and a mutable binding for `ref` (`E0362`). Slices and returned borrows remain unsupported.

Local views are non-escaping read-only or mutable aliases to a `buffer` or a non-generic concrete value struct:

```nife
in buffer ro = data;   // shared read-only buffer view
ref buffer rw = data;  // exclusive mutable buffer view; data must be mutable
in Point pv = point;   // shared read-only struct view
ref Point pm = point;  // exclusive mutable struct view; point must be mutable
```

A view is a local binding, not a new type or runtime object, and reserves one pointer-sized frame slot. It can only be initialized from a named owner place (a non-view local or parameter, a match binding, or `this` in a non-generic struct method); `ref` requires a mutable owner binding (`E0362`), while `in` works from mutable or immutable owners. Views are immutable bindings: assigning to one reports `E0602`, and dropping one reports `E0601`. Mutating through an `in` view reports the existing diagnostics (`E0320` for a field write, `E0362` for an indexed write or `ref` borrow, `E0405` for a mutable method). A view cannot be returned, assigned to a non-view variable or field (including buffer owner reassignment `owner = view`), or otherwise escape its scope (`E0604`), and it cannot be used where an owned value is required (`E0608`): by-value buffer or struct arguments (including generic calls and enum payload constructors), normal local initializers from a view, constructor field arguments, native `extern` arguments, and match-expression value arms. Reading scalar or nested fields through a view is allowed and copies the value.

Loans are inferred without lifetime annotations and end at the view's last use (non-lexical lifetimes), computed by backward liveness over the control-flow graph including loop backedges, branch joins, and scope exits. A declaration-only view has a loan only at its declaration. Moving, dropping, or reassigning an owner (including its scope-exit drop) while a view is live reports `E0603`; `E0373`/`E0600` take priority if the owner is already definitely or possibly moved. Reassignment evaluates its right-hand side first, so a view last used in the RHS does not conflict with dropping the old owner. Conflicting view declarations, owner mutations (field/index writes, mutating method receivers, `ref` call borrows), and shared or mutable call borrows against a separate live local view report `E0605`. Passing a view to `in`/`ref` parameters reborrows its underlying owner: a shared view may be reborrowed only as `in`, a mutable view may be reborrowed as `in` or `ref`, and a view used as its own sole reborrow does not conflict with itself. Two arguments aliasing the same owner in one call with a `ref` use report `E0363`; a call borrow conflicting with a separate live view reports `E0605`.

A view always has one pointer slot (`buffer` views copy the owner's data pointer; struct views point at the owner object) and is never added to the owner list or dropped; lowering adds no runtime helper, allocator change, ABI or FFI change. Direct owner struct-field reads do not create borrow events (a deliberately narrow boundary), while buffer indexing lowers to checked read builtins and creates an `in` borrow: it conflicts with a live `ref` view but coexists with shared views. Byte slices (`slice` ranges, Gate 2B), returned views, field/element-level views, generic-derived struct views, local view-of-view aliases, lifetime annotations, owned fields, and GC remain deferred; field/index initializers, `str` views, and generic-derived types report `E0609`, unsupported view types and view-of-view report `E0606`, and temporary/rvalue initializers report `E0607`.

Owners drop in reverse declaration and parameter-entry order at scope exit, including on `return`, `break`, and `continue`; `return` stages the result before dropping remaining owners, and `break`/`continue` drop owners introduced since the loop entry. Moved or dropped slots are zeroed and `$Buffer.Drop` is null-safe, so each allocation is released once. `Buffer.New` zero-fill, allocator behavior, the runtime drop path, and internal buffer ABI are unchanged.

Ownership and view diagnostics include `E0600` (maybe moved), `E0601` (non-owning or borrowed drop, including a view), `E0602` (borrowed or view reassignment), `E0603` (owner move, drop, or reassignment while a live view borrows it), `E0604` (view escape), `E0605` (local-view conflict), `E0606` (unsupported view type or view-of-view), `E0607` (view initialized from a temporary), `E0608` (view used where an owned value is required), `E0609` (deferred field/index, `str`, or generic-derived view), `E0610` (self-assignment), and `E0611` (invalid `mut`, including view declarations); `E0372` and `E0374` are retired, and `E0370` now applies only to native `extern` buffer parameters. Still unsupported are buffer ternaries (`E0375`), buffer match-expression results (`E0432`), buffer fields in structs/enums/generics, arrays and owned containers, byte slices (Gate 2B), returned views or borrows, field-level or generic-derived views, local view-of-view aliases, lifetime annotations, and user-defined destructors; `str` remains non-owning. Native `extern` buffer parameters remain `in`/`ref`, and exported C ABI functions reject buffers. View slots are one pointer each with no owner/drop entry, and view lowering adds no runtime helper, allocator, ABI, or FFI change. The `Arena` library provides explicit fixed-capacity checkpoints over one owned buffer slab; reset never zeroes memory and offsets are not lifetime-checked. See [Language rules worth knowing](lib/README.md#language-rules-worth-knowing) for the full reference.

## Generics

Nife supports generic functions, value structs, methods on concrete and generic structs and enums, and generic payload enums. Declarations take a comma-separated type-parameter list after the name, types use `Box<T>`, `Pair<A, B>`, and nested forms such as `Box<Box<i32>>`, and explicit expression arguments use the turbofish form `Identity::<i32>(42)` or `Option::<i32>.Some(41)`. Without explicit arguments, Nife infers all type parameters from value arguments, positional struct fields, or payload values; inference is conservative, so unbound parameters (including payloadless variants such as `Option.None`) require explicit `::<...>`, and there is no inference from assignment or return type. Body and method checks happen after substitution; type parameters may declare interface bounds (`T: Named`, `T: Left + Right`) for static interface dispatch as described below. `void` and `buffer` type arguments are rejected, and no owned or `buffer` generic fields, arrays, or containers such as `Stack<T>` exist yet; const generics for arrays remain an explicit follow-on tracked in issue #19.

Methods on concrete or generic structs and enums (scalar, payload, or generic) may also declare their own non-empty type-parameter list after the method name alongside the owner's parameters, for example `Player.Describe<U>(U value)`, `Box<T>.Convert<U>(U seed)`, or `Option<T>.Map<U>(U value)`. The owner's parameters come from the receiver and the own parameters come from the call; the hidden receiver/`this` uses owner parameters only. Own parameters may appear in the return type, explicit parameters, locals, body, nested generic types, casts, constructors, enum constructions, patterns, bindings, and guards, and support the same inline interface bounds (`U: Named`, `U: Left + Right`). Duplicate, builtin, malformed, or empty own lists and own parameters that shadow an owner type parameter or the method name report `E0501`. Explicit method turbofish `value.Method::<A, B>(...)` covers the entire own parameter list and never repeats owner arguments; omitted arguments are inferred conservatively from explicit value arguments only after substituting known owner parameters, with no inference from return or assignment types, so unbound own parameters report `E0504` and conflicting bindings report `E0505`. `E0502` covers wrong, partial, extra, or unexpected method type arguments (including explicit arguments on a non-generic method), and `E0503` covers invalid `void`/`buffer`/unresolved arguments. Existing arity, type, mode, receiver mutability/lvalue, borrow, visibility, and evaluation-order checks run on each concrete clone. Method specializations are cached lazily per concrete owner and owner+method argument tuple; same-key recursion reuses the in-progress clone, re-entry with different active arguments reports `E0506`, and unused templates or specializations produce no clones or symbols. Concrete arguments must satisfy own-parameter bounds (`E0230`), owner obligations are rechecked for the combined specialization, and bound provenance survives combined cloning so declared-bound calls keep dispatching by interface identity (`E0231` for ambiguity) instead of being captured by same-name concrete inherent or other-interface methods; concrete receivers remain inherent-first. Methods without own parameters keep their existing internal symbols (`Owner$Method`, `Owner$g<count>$<args>$Method`); own-argument specializations append `$mg<count>$<encodedArgs>` (for example `Player$Describe$mg1$L` or `Box$g1$I$Convert$mg1$L`). Every specialization is an internal method excluded from `Main`/entry selection, exports, shared exports, and inlining and is emitted once only when reachable; non-generic exported wrappers may call generic methods internally, while generic declarations and generic-derived types remain rejected at the C ABI boundary (`E0507`). `E0508` now applies only to interface and impl methods declaring their own type parameters. No vtable, fat pointer, heap metadata, layout, discriminant, field-offset, ownership, view, or runtime ABI change is introduced.

Generic payload enums reuse payload-enum layout and `match` rules; `match` on a concrete enum substitutes binding types from the scrutinee (`Option.Some(x)` against `Option<i32>` binds `x` as `i32`). All generic declarations and generic-derived types are rejected at the C ABI boundary (`E0507`), though non-generic exported wrappers may call generic instances internally. Generic diagnostics are `E0501`–`E0508` with `E0508` reserved for interface/impl methods; interface and bound diagnostics are `E0222`–`E0234`. See [`lib/README.md`](lib/README.md#language-rules-worth-knowing) and [`examples/generics.nife`](examples/generics.nife).

```nife
namespace Demo;
using std;

public struct Box<T> { public T Value; }
public enum Option<T> { None, Some(T) }

private T Identity<T>(T value) => value;

public i32 Main() {
    Box<i32> inferred = Box(Identity(21));
    Option<i32> some = Option::<i32>.Some(inferred.Value);
    Option<i32> none = Option::<i32>.None;
    i32 picked = match (some) {
        Option.Some(x) => x,
        Option.None => 0,
    };
    i32 empty = match (none) {
        Option.Some(x) => x,
        Option.None => 0,
    };
    Console.WriteLine(picked + empty);
    return 0;
}
```

It prints `21` and exits `0`; the example source is [`examples/generics.nife`](examples/generics.nife).

## Interfaces, impls, and bounds

Interfaces declare instance-method contracts, `impl Interface for Type` implements them for a concrete struct, enum, or concrete generic instance, and type-parameter bounds write generic code against those contracts. Design follows Nife's value model: calls are statically resolved and monomorphized to ordinary internal methods, with no interface-typed values, vtables, fat pointers, heap allocation, layout change, or new ABI.

```nife
public interface Named {
    str Name();
    i32 Score();
    bool IsPositive() => this.Score() > 0; // default method
}

public interface Ranked : Named { // supertrait
    i32 Rank();
}

public struct Player {
    public str name;
    public i32 score;
}

impl Named for Player {
    str Name() => this.name;
    i32 Score() => this.score;
}

impl Ranked for Player {
    i32 Rank() => this.score / 10;
}

i32 Describe<T: Named>(in T value) => value.Score();
T Best<T: Named + Ranked>(in T a, in T b) {
    if (a.Rank() >= b.Rank()) { return a; }
    return b;
}

public i32 Main() {
    Player p = Player("ada", 24);
    if (Named.Score(p) != Describe(p) || !p.IsPositive()) { return 1; }
    Player best = Best(p, p);
    return best.Rank();
}
```

- **Syntax.** `interface Name { ... }` and `interface Name : Super1, Super2 { ... }` are top-level with the existing `public`/`private` type visibility (default private); supertraits may be qualified. Members are instance methods only: optional redundant `public`, optional `mut` for a `Ref` receiver (read-only methods use `In`), existing parameter modes, and either a required `;` or a default `=> expr;`/block body. `impl Interface for Type { ... }` is top-level with no visibility or export modifier; `for` is a contextual identifier, not a keyword. Impl methods have bodies and may omit or redundantly write `public`; `private`, `export`, `extern`, `static`, and `unsafe` members report `E0408`, `private` impl methods report `E0408`, interface/impl methods with their own type parameters report `E0508`, and interface/impl declaration modifiers report `E0223`. Nested declarations report `E0222`.
- **Visibility, targets, and coherence.** Interface names share the type namespace and a collision with a struct, enum, template, function, or builtin reports `E0224`. Interface signatures resolve in the interface's namespace/usings; impl signatures and bodies use the impl's. An impl target must be a nominal struct or enum, including scalar/payload enums and concrete generic instances such as `Box<i32>` or `Option<i32>`; builtins, `str`, `buffer`, `void`, type parameters, interfaces, and non-nominal types report `E0227`. An impl must be declared in the interface's namespace or the target type's namespace (the template namespace for a concrete generic instance); otherwise `E0227`. A second impl of the same interface for the same canonical concrete self type anywhere reports `E0228`. Every required method must be present, every method must match receiver mutability, arity, parameter types/modes, and return type, and every transitive supertrait must have its own impl for that self type; mismatches and missing supertraits report `E0229`. Supertrait obligations are explicit (no implicit impl inheritance or subtyping); duplicate supertraits or cycles report `E0226`, and unknown/ambiguous interfaces `E0225`. Private interfaces are usable only in their namespace; a private inherent method still blocks interface fallback (`E0404`).
- **Defaults and overrides.** Defaults are not virtual slots or shared code: for each concrete impl that omits a default, sema synthesizes a concrete method specialized to that self type using the interface's namespace/usings for name resolution. An impl method with the same name overrides the default. Default bodies are checked against a synthetic `Self` bound, so `this` may call only methods from the interface and its supertrait closure (resolved to the concrete impl/default) and cannot access concrete fields, inherent methods, enum payload patterns, or unrelated interfaces (`E0403`). Recursion and calls to overridden methods resolve to the concrete impl. Ownership and borrow checks run on every synthesized method.
- **Bounds and static dispatch.** Type parameters on generic functions, structs, and enums accept `T: Interface` and `T: A + B` (including qualified interface names); bounds must name interfaces (`E0226` for non-interfaces, duplicates, or cycles; `E0225` for unknown/ambiguous names). A concrete instantiation must implement each required interface and its transitive supertraits for every concrete type argument, otherwise `E0230` is reported at the instantiation site; this covers generic functions, structs, enums, owner methods, and concrete generic impl targets, with forward-ordered impls resolved before obligations are finalized. Bound closure unions declared bounds and supertraits. A bounded call resolves by interface identity with bound provenance preserved through cloning/substitution for parameters, locals, struct fields, and enum bindings, so `value.Score()` with `T: Named` always calls `impl Named for T` even when the concrete type also has an inherent `Score` or another interface's `Score`. Two eligible interfaces with the same method name report `E0231`. On a value of known concrete type, dot-call resolution tries the inherent method first (preserving visibility, receiver, borrow, and `E0404` behavior without fallback), then accessible in-scope interface impls for that type (one static match; multiple `E0231`; out-of-scope `E0232` with a `using`/qualified hint; none `E0403`).
- **UFCS.** `Interface.Method(receiver, args...)` (including qualified `Namespace.Interface.Method(...)`) calls the exact interface impl around dot-call scope and ambiguity. It is not a free function and requires the receiver; no impl or an invalid/missing receiver reports `E0233`, receiver mutability/lvalue/borrow failures reuse `E0405`/`E0406`/`E0363`, and an explicit receiver mode that conflicts with the declared receiver mode reports `E0360`. Explicit type arguments report `E0502`. In bounded generic code, UFCS must name an interface in the declared bound closure (`E0403`).
- **Receivers, ownership, and ABI.** Hidden `this` is a borrowed pointer (`In` read-only, `Ref` for `mut`), so calls require an lvalue root and add no by-value receiver or copy; interface methods may use `buffer`/`mut buffer`/`in`/`ref` parameters and struct/enum/concrete-generic returns under the existing ownership, view, and borrow rules (no interface-typed storage or views). Interface and impl declarations are Nife-internal: they cannot be `export`/`extern`, and interface names in C ABI positions report `E0234` while existing enum/non-numeric/generic boundary errors remain. Impls change no layout or ABI: a numeric-only struct with impls keeps the existing C ABI and exported wrapper behavior, and non-generic exported wrappers may call bounded/interface code internally. Impl/default methods are internal methods with link names `encodeConcreteTypeMangle(self) + "$tr" + len(qualifiedInterface) + ":" + qualifiedInterface + "$" + methodName` (for example `T7:CG.Used0:$tr4:CG.I$F` or `T6:CG.Box1:I$tr4:CG.I$F`), are excluded from entry/export/inlining, and are emitted once only when reachable from `Main` or an export; unused impls/defaults emit no symbols, and interface/impl symbols never appear in ELF `.dynsym` or PE `.edata`.
- **Diagnostics and M1 limits.** New codes are `E0222`–`E0234`; `E0210` is retired and no parser or sema path emits it. Existing codes are reused (`E0402` duplicates, `E0403` unknown method/not in bounds, `E0404` privacy, `E0405`–`E0407` receiver rules, `E0408` invalid member modifiers/fields, `E0502` method type arguments, `E0508` interface/impl method own parameters, `E0304`/`E0305` interface parameter validation, `E0310`/`E0331`/`E0360`–`E0363` arguments/borrows, and ownership/view codes). M1 support is limited to non-generic interfaces, concrete self types including concrete generic instances, defaults/overrides, supertraits, bounds, and static monomorphized dispatch. Struct/enum methods may declare their own type parameters and bounds via issue #7; interface and impl methods still reject their own type parameters (`E0508`). Unsupported or deferred (diagnosed as `E0234`, `E0227`, or `E0508` where applicable): dynamic trait objects/vtables/fat pointers and interface-typed values/fields/params/returns/generic arguments/casts (gated M2), generic interfaces (`interface Mapper<T>`), generic/blanket/conditional impls (`impl<T: Named> Named for Box<T>`), impls for builtins/`str`/`buffer`/interfaces, static/associated items, operator/conversion traits, and interface/impl methods declaring their own type parameters. See [`lib/README.md`](lib/README.md#language-rules-worth-knowing) and [`plans/traits-interfaces.md`](plans/traits-interfaces.md).

## Enum methods

Scalar, payload, and generic enums accept instance methods inside the enum body next to variants. Methods use the struct-method syntax: optional `public`/`private` (default private), optional `mut`, return type (`void` allowed), name, explicit parameters, then a block body or `=> expression;`. There is no receiver parameter; methods get a hidden first `this` parameter passed as an `in` pointer for read-only methods and a `ref` pointer for `mut` methods.

```nife
public enum Result {
    Ok(i32, str), Err(i32), None,
    public i32 Score() => match (this) {
        Result.Ok(n, text) => n + Str.Length(text),
        else => -1,
    };
    public mut void Clear() { this = Result.None; }
}
```

`this` may be read, passed, returned, matched, or used as a method-call receiver (`this.Helper()`), and whole-receiver assignment `this = value;` is allowed only in a `mut` method. Enum values have no fields or implicit fields: inspect payloads through `match (this)` (statement or expression), bindings remain immutable copies, and `this.X`/`c.X` report `E0412`. Calls require an lvalue receiver rooted in a local, parameter, or `this` (including nested struct-field receivers); rvalue, constant, constructor, and type-qualified instance-method receivers report `E0406`. A read-only receiver borrows as `in`; a `mut` call borrows as `ref` and reports `E0405` on an immutable root or read-only `this`. Unknown method calls on enum values report `E0403`, duplicate method names or variant collisions report `E0402`, and cross-namespace private calls report `E0404`. Methods are internal functions (`Namespace.Enum$Method`) and cannot be `export`, `extern`, `static`, or `unsafe` (`E0408`).

Methods declared in a generic enum may use the owner's type parameters and their own independent type-parameter lists in their signature, body, patterns, guards, and enum constructions (`Option::<T>.None`, `Option::<T>.Some(value)`, `Option<T>.Map<U>(U value)`); the hidden receiver uses owner parameters only. Each concrete enum plus own-argument tuple instantiates a method lazily on first call as a cached clone with a collision-free symbol such as `N.Option$g1$I$UnwrapOr` or, with own arguments, `N.Option$g1$I$Map$mg1$S`. Ordinary recursion and mutual calls with the same owner+method argument tuple reuse the in-progress clone; recursive instantiation with different active arguments reports `E0506`, and unused template methods or unused concrete enum instances produce no clones or codegen symbols. Own-parameter bounds, explicit `.Method::<...>` calls, conservative value-argument inference, composite cache/mangling, and provenance rules follow the generic-method rules in [Language rules worth knowing](lib/README.md#language-rules-worth-knowing); `E0508` remains only for interface/impl methods declaring their own type parameters. Generic enum methods and C ABI rejection are independent: enum-typed C ABI signatures remain rejected (`E0391`/`E0393`/`E0385`, generic-derived `E0507`), and enum methods add no enum layout, internal ABI, ownership/view, or codegen path. See [Language rules worth knowing](lib/README.md#language-rules-worth-knowing).

## Option and Result

`Option` and `Result` are opt-in bundled library modules (`lib/Option.nife`, `lib/Result.nife`) in the `core` catalog group. Import them explicitly with `using Option;` and `using Result;`; there is no implicit prelude. Both enums and their methods are `public`.

```nife
using std;
using Option;
using Result;

Option<i32> Find(bool found) {
    if (found) { return Option.Some(7); }
    return Option::<i32>.None;
}

i32 Score(Result<i32, str> r) => r.UnwrapOr(0);
```

| Type | Variants | Public methods |
| --- | --- | --- |
| `Option<T>` | `None`, `Some(T)` | `IsSome()`, `IsNone()`, `UnwrapOr(T fallback) -> T` |
| `Result<T, E>` | `Ok(T)`, `Err(E)` | `IsOk()`, `IsErr()`, `UnwrapOr(T fallback) -> T`, `ErrOr(E fallback) -> E` |

Construct with explicit type arguments (`Option::<i32>.None`, `Result::<i32, str>.Ok(11)`) or infer all type parameters from payload values (`Option.Some(7)`); payloadless variants require explicit `::<...>` (`E0504`). Payload type arguments follow existing generics rules (`void`/`buffer` rejected with `E0503`), and `match`/`match` expressions use ordinary payload-enum binding patterns (`Option.Some(v)`, `Option.None`, `Result.Ok(v)`, `Result.Err(e)`), including nested `Option<Result<...>>` values. The bundled methods use only their owner's type parameters; `Map` and `AndThen` remain out of scope for issue #16 M1 and are not declared, although own-parameter generic methods are now supported (issue #7) and do not require `E0508`. A user-declared local `enum Option` or `enum Result` shadows the imported module's type unqualified, while the library types stay reachable through qualified paths (`Option.Option<T>`/`Option.Option.Some(...)`, `Result.Result<T, E>`/`Result.Result::<i32, str>.Ok(...)`). These modules add no compiler source, layout, codegen, runtime, or C ABI changes: enum/generic-derived C ABI restrictions remain (`E0391`/`E0393`/`E0385`/`E0507`).

## Command line

```text
usage: nifec --target <linux-x64|windows-x64> -o <output> [--shared] [--lib-dir DIR] [--lib Name ...] <input.nife> [other.nife ...]
       nifec --list-libs [--lib-dir DIR]
```

`using Base64;` loads `Base64.nife` from the toolchain. The compiler follows dependencies automatically, skips namespaces supplied by explicit source files, and treats `std` as built in. `--list-libs` lists available names in sorted order. Repeat `--lib Name` to load modules explicitly. `--lib-dir DIR` replaces the default library directory for listing or compilation.

```sh
./build/nifec --list-libs
./build/nifec --target linux-x64 -o codec examples/codec.nife
./codec base64 Nife
./build/nifec --lib-dir ./lib --target windows-x64 -o codec.exe examples/codec.nife
```

Compilation requires `--target` and `-o`. By default `nifec` emits an executable with a `Main` entry point. Add `--shared` to emit an ELF shared object (`.so`) on Linux or a PE32+ DLL on Windows instead; shared libraries do not need `Main`, and top-level functions marked `export` become plain C-ABI exports. Exported functions take and return value scalars (`void`, `i32`, `i64`, `u32`, `u64`, `f32`, `f64`) or numeric-only structs by value (transitively containing only `i32`, `u32`, `i64`, `u64`, `f32`, and `f64` fields or nested numeric-only structs); C-like enums (including payload enums) and enum-containing structs are rejected at the C ABI boundary, as are generic declarations and any generic-derived struct or enum signatures (`E0507`); non-generic exported wrappers may call generic or interface-bounded code internally, and only the wrapper's plain name is exported (internal generic-method and interface/impl symbols never leak into `.dynsym`/`.edata`). `Args` built-ins are unavailable in shared mode. `--help` prints usage and `--version` identifies the compiler (`nifec 0.8.1` in this checkout).

Exit status is `0` on success, `1` for a compile, emission, or file write error, and `2` for an invalid command line. Compiler diagnostics look like `path:line:column: error[Ecode]: message`. The driver will not overwrite an input file, including through a symlink or hard link.

## Status

The current language supports multi-file programs, namespaces and `using`, functions and recursion, `if`/`else`, `while`, `break`, `continue`, fixed-width integers, floating point, UTF-8 strings, owned buffers (call-site `in`/`ref` elision; consuming `buffer` and `mut buffer` parameters; explicit `drop x;`; mutable-owner reassignment; moves from outer scopes into nested scopes; flow-sensitive move checks across branches, loops, matches, ternaries, short-circuit expressions, and pending argument borrows; non-escaping local `in`/`ref` views for `buffer` and non-generic concrete value structs with one pointer slot, inferred non-lexical loans, reborrow rules, and `E0603`–`E0609` diagnostics), value structs (declarations with private/public fields, C-like layout, positional construction, field reads/writes, local value copies and nesting, `in`/`ref` struct parameters, internal by-value struct parameters/returns with copy isolation and `str` field pointer aliasing, numeric-only struct by-value signatures for C-ABI exports and native `extern` calls, and instance methods declared inside structs with explicit or implicit `this`, read-only and `mut` receivers, nested-field receivers, visibility rules, and recursion), C-like enums (payload-free nominal 32-bit scalar enums with explicit or incrementing values, enum-typed locals/parameters/returns/fields, `in`/`ref` enum values, same-type `==`/`!=` and ternary, and namespace/usings visibility; payload enums with positional typed variants `Variant(Type, ...)`, allowed numeric/bool/`str`/scalar-enum/struct/nested-payload-enum fields, an `i32` tag at offset 0 plus a naturally aligned payload union with zeroed padding, by-value `Enum.Variant(args...)` construction, unit variants, memory-class internal aggregate ABI, and instance methods declared inside scalar, payload, and generic enum bodies with hidden `in`/`ref` receivers, `match (this)` payload inspection, whole-receiver `mut` assignment, visibility/collision checks, and lazy generic instantiation), statement `match` over enum variants with immutable by-value binding patterns `Variant(name, ...)`, multi-pattern unit arms, optional `else`, exhaustiveness checking, no fallthrough, arm-local scopes and owner drops, and `alwaysReturns`, match expressions (`match (scrutinee) { Pattern => Expr, ... }`) with scalar/`str`/struct/payload-enum results, nested matches, and single scrutinee evaluation, guarded arms (`Pattern if expr => ...`) on statement and expression matches including multi-pattern unit arms, with bool-only guard checks (`E0310`), guard binding scope/immutability, guard-failure continuation to later arms, guarded-only non-exhaustiveness (`E0423`), and `E0434` reserved for `else if ...` guards, generic functions, value structs, methods on structs and enums with owner and/or own type parameters, and generic payload enums (explicit `::<...>` arguments and conservative inference, on-demand concrete instantiations, structural internal mangling, composite owner+method symbols, per-instantiation checking, generic-derived C ABI rejection, and scrutinee-driven match bindings; see [Generics](#generics)), interfaces with required/default methods and supertraits, `impl Interface for Type` for structs, enums, and concrete generic instances, type-parameter bounds (`T: Interface` / `T: A + B`), interface-qualified UFCS calls, and monomorphized static interface dispatch with no interface values, vtables, ABI, or layout change (see [Interfaces, impls, and bounds](#interfaces-impls-and-bounds)), console and file I/O, `export` functions in C-ABI shared libraries, and native calls to Linux and Windows libraries. Standard `Option`/`Result` types ship as opt-in library modules (see [Option and Result](#option-and-result)). The libraries under [`lib/`](lib/README.md) add a fixed-capacity checkpoint `Arena` helper, software drawing, BMP loading and saving, SDL2 windows, OpenGL, and a Vulkan 1.0 3D renderer with SPIR-V shaders and depth testing.

Not implemented yet: byte slices, returned views or borrowed buffers, field-level or generic-derived views, local view-of-view aliases, or lifetime annotations; buffer ternary (`E0375`) or match-expression (`E0432`) results; owned buffer or array fields in structs, struct equality/ternary/casts or rvalue member access, non-numeric struct fields across the C ABI (`bool`, `str`, pointers, enums, or nested non-numeric fields), guards on `else` (`E0434`), wildcard/nested/typed/modified binding forms, enum values across the C ABI (including payload enums), dynamic trait objects/vtables/fat pointers or interface-typed values (`E0234`), generic interfaces, generic/blanket/conditional impls, impls for builtins/`str`/`buffer`/interfaces, static/associated items, operator/conversion traits, interface/impl methods with their own type parameters (`E0508`), const generics and arrays (const generics for arrays are tracked separately in issue #19, with no placeholder syntax), `void`/`buffer` type arguments or owned/`buffer` generic fields and containers such as `Stack<T>`, classes, user-defined destructors, variadic native calls, and an optimizing IR. Methods are internal Nife functions and cannot be exported or declared `extern`; interface impl/default methods are likewise internal and never appear in shared-library exports. `E0210` is retired. Code generation lowers the typed syntax tree directly to x86-64 with frame slots. Payload-free enum values are 4-byte scalar tags; payload enums are nominal aggregates with a 4-byte `i32` tag at offset 0, a naturally aligned payload union, and zeroed padding. Enum equality uses 32-bit comparisons for scalar enums, and scalar enum struct fields classify as 4-byte `INTEGER` values in the aggregate ABI. Payload enums and structs containing them are always memory-class internally: System V `MEMORY`/stack/sret and Windows by-reference temporaries/sret. `match` statements and expressions evaluate their scrutinee once into temporary storage before dispatching arms without fallthrough; binding patterns copy selected payload fields into immutable arm-local slots, and match-expression results use a temporary slot or aggregate temp. A guard `Pattern if expr => ...` runs after its pattern matches and bindings are copied, must produce `bool`, and on false continues to later arms without running the body or arm-local drops; guarded patterns do not establish exhaustiveness, guarded dispatch reloads the staged tag per arm, guard-free matches keep their existing lowering, and guards add no enum layout or ABI change. Persistent value locals used in loops may occupy callee-saved registers for the whole function; after loop allocation, unused RBX/R12–R15 registers are filled with eligible direct non-loop parameters and locals used at least twice, while indirect scalar locals and reference-mode scalars stay in memory. Calls follow the target ABI, including aggregate classification in `src/codegen/abi.h`: System V AMD64 passes up to 16-byte structs in independent GPR/XMM registers with atomic rollback (or on the stack and through a hidden return pointer), while Windows x64 passes/returns only exact 1/2/4/8-byte structs directly and uses by-reference temporaries or a hidden return pointer for other sizes; payload enums and structs containing them never use those direct paths. By-value struct arguments and returns are staged through temporaries, hidden sret slots and Windows by-reference/outgoing space are included in frame sizing and stack probes, and exact-width 1–8-byte copies avoid overreads. The compiler also inlines small pure single-return user functions when their value parameters and buffer-free expression fit a bounded budget, preserving left-to-right argument evaluation. Aggregate locals, parameters and returns stay out of loop register placement, inlining, leaf/pure operand handling and bounds proofs. There is no intermediate representation or general register allocator yet.

Linux output with no native imports is a static syscall-only ELF64 executable. With native imports it uses the system glibc interpreter and the libraries named by `extern`. Shared Linux output is `ET_DYN` with `.dynsym` exports and eager `GLOB_DAT` imports and no interpreter. Windows output is PE32+ executables or DLLs with an export directory and IAT imports. Linux and Windows output, including the Windows x64 aggregate struct ABI and numeric-only C struct interop, are tested on Linux with native execution and Wine; native Windows execution has not been verified yet. The Vulkan example's offscreen readback test passes on both Linux and Wine, and its Linux swapchain window was verified under Xvfb. The engine plugins load with `ctypes` on Linux and with a native test loader under Wine on Windows; the C# host's headless test passes on Linux, and its interactive window was verified under an isolated Xvfb + Mesa setup.

## Repository guide

GitHub renders the README in each directory as you browse it. The main ones are:

| Directory | Contents |
| --- | --- |
| [`CHANGELOG.md`](CHANGELOG.md) | Release-by-release changelog; each section feeds the matching GitHub release notes |
| [`engine/`](engine/README.md) | Unity-style C# engine host, Nife gameplay plugin, plugin ABI, and Unity notes |
| [`examples/`](examples/README.md) | Commands, controls, and notes for the eleven sample programs |
| [`lib/`](lib/README.md) | Built-ins, buffer rules, native calls, and reusable libraries |
| [`shaders/`](shaders/README.md) | GLSL shader sources compiled to SPIR-V and embedded in `lib/Vulkan.nife` |
| [`src/`](src/README.md) | Compiler architecture and source map |
| [`tests/`](tests/README.md) | Test layout, commands, benchmarks, and optional runtime checks |
| [`plans/`](plans/README.md) | Milestone notes and design history |
| [`packaging/`](packaging/README.md) | AUR/Arch, Debian, RPM, AppImage, Nix, and Windows component-manager packaging |

## Tests

```sh
ctest --test-dir build --output-on-failure
```

See [`tests/README.md`](tests/README.md) for Wine, SDL2, Vulkan, and optional OpenGL checks.
