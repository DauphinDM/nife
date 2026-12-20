# Design notes

The [library catalog plan](library-catalog.md) covers local 0.6.0 development: 42 modules, automatic loading with `using`, selective installation, and planned verification.

The following historical milestone labels are not package versions:

- [v0.2 core compiler](v0.2-core-compiler.md) covers the first vertical slice: scalar types and expressions, functions, control flow, ELF64 and PE32+ output, and the original test harness.
- [v0.3 applications](v0.3-applications.md) covers multi-file builds, console and file I/O, owned buffers, floating point, native library calls, the graphics libraries, and the example applications.
- [v0.4 Vulkan](v0.4-vulkan.md) covers the Vulkan 1.0 3D renderer, SPIR-V shaders, swapchain window path, offscreen pixel verification, and the compiler built-ins added for native interop.
- [v0.5 engine](v0.5-engine.md) covers `nifec --shared`, `export` functions, ELF shared objects, PE32+ DLLs, and the Unity-style C# engine host with its Nife gameplay plugin.
- [v0.6 distribution](v0.6-distribution.md) covers versioned release metadata, Arch/AUR, Debian, RPM, AppImage, and Nix packages, and the Windows component-manager installer.
- [v0.7 indexes](v0.7-indexes.md) covers signed GitHub Pages apt/dnf/pacman repositories, the Homebrew tap, Scoop bucket, winget/Chocolatey manifests, and official index submission checks.

## Language and performance roadmaps

- [Language completeness](language-completeness.md) tracks removal of temporary language, platform, library and tooling limits.
- [Best native application language](best-language.md) defines the scoreboard and roadmap for beating Rust, C, C++, and C# in Nife's target domains.
- [Structs M1](structs-m1.md) records the first value-struct milestone (layout, construction, fields, copies/nesting, `in`/`ref` parameters).
- [Structs M2](structs-m2.md) records M2a internal by-value params/returns and aggregate ABI and M2b numeric-only C ABI exports/extern interop (both landed).
- [Structs M3](structs-m3.md) covers M3.1 methods/`this` (`8d6d16f`, `8fc0158`, `263fe05`, `f48edff`), M3.2 C-like enums with statement `match` (`6e34b39`, `dd4e621`, `e5f002d`, `a7dbfc7`), and M3.3 payload enums, binding patterns, and match expressions (`b1eb11a`, `ec49501`, `33736ed`), all landed; [Structs M3.3](structs-m3.3.md) is the historical design plan for the M3.3 work, which deferred match guards as `E0434`.
- [Match guards](match-guards.md) records the WP1-WP5 plan and delivery for guarded match arms on statement and expression matches (GitHub issue #4, landed through `54690e2`), replacing M3.3's deferred-guard behavior while keeping historical M3.3 notes unchanged.
- [Enum methods](enum-methods.md) records the WP1-WP7 plan and delivery for instance methods on scalar, payload, and generic enums (GitHub issue #5): enum-body method syntax and hidden `In`/`Ref` `this` receivers, `match (this)` payload access, visibility/collision diagnostics, internal `Namespace.Enum$Method` and generic `Namespace.Enum$g...$Method` symbols, lazy per-instance generic enum method clones using owner type parameters (`E0508` own parameters, `E0506` growing recursion), and unchanged enum layout/C ABI/codegen paths. WP1-WP5 landed through `95d0226`; WP6 review findings were addressed in follow-up fix `5bd9eac` and focused re-verification passed after full CTest 24/24, while historical M3.3/earlier plan notes stay unchanged.
- [Memory model](memory-model.md) plans affine buffer ergonomics, inferred local views, arena library, and gate-bound refcount/owning-field/GC alternatives; [Memory Wave 2](memory-wave2.md) records the local-view implementation plan and verification.
- [Generics](generics.md) covers G1 generic functions/value structs/methods with cached monomorphization and inference and G2 generic payload enums (`58c724b` G2a, no-codegen G2b audit, `b419d66` G2c tests), all landed with tests; remaining limits documented. Generic enum methods use the owner's type parameters and are covered in [Enum methods](enum-methods.md).
- [Rust parity](rust-parity.md) and [Rust gap](rust-gap.md) track the head-to-head `rustc -O` harness and phased codegen work to close the runtime gap.
- [Nife.WebFrame](webframe.md) covers the OS-WebView desktop app framework; [WebFrame phase 1](webframe-phase1.md) splits its first platform slice into work packages. Phase 1 landed (WP1-WP6): Linux WebKitGTK 4.1/GTK 3 helper, Windows unsupported stub, deterministic NWPK v1 pack/`nifeweb-pack`, `WebFrame` wrapper/catalog, packaging/CI, and tests, plus review fixes for config-relative staging, Linux-only tests, runtime security coverage, and `Run` loading default `index.html`; measured baseline in [`webframe-baseline.json`](webframe-baseline.json); typed IPC/WebView2/native Windows remain phase 2+.
- [macOS support](macos-support.md) is postponed until the language is complete: plans the `macos-x64` Mach-O/Darwin runtime/packaging port and defers native `macos-arm64` to a later backend milestone.

For current usage, see the [root README](../README.md), [examples guide](../examples/README.md), [library reference](../lib/README.md), [source map](../src/README.md), and [test notes](../tests/README.md).
