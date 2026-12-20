# Language completeness roadmap

Goal: remove temporary language, platform, library and tooling limits so Nife can build arbitrary native apps without artificial constraints.

Performance ambition: be measurably **better than Rust** — faster runtime on head-to-head benchmarks, faster compiles, faster startup, smaller binaries, deterministic no-GC memory, easier ownership/borrow ergonomics, full app/platform capability, and C#-like class/struct/generic ergonomics without lifetime friction. Track head-to-head Nife-vs-`rustc -O` benchmark tables and compile-time/binary-size comparisons as acceptance evidence once language features land.

## Current known limits to remove

- Language: value structs M2 complete (M1 layout/construction/fields/copies/nesting/`in`+`ref`; M2a internal by-value params/returns with nested/`str` fields, recursion, copy isolation, and System V/Windows aggregate ABI; M2b numeric-only C ABI exports and native `extern` by-value/pointer struct interop, verified Linux+Wine), struct methods/`this` landed in M3.1 (`8d6d16f`, `8fc0158`, `263fe05`, `f48edff`: methods declared inside structs, hidden read-only/`mut` receiver, explicit/implicit fields, nested-field lvalue receivers, visibility, recursion, diagnostics `E0401`–`E0408`, internal `Namespace.Owner$Method` symbols; not exported), and C-like enums with statement `match` landed in M3.2 (`6e34b39`, `dd4e621`, `e5f002d`, `a7dbfc7`: nominal 4-byte i32 discriminants with explicit or incrementing values, `Color.Red`/qualified/`using` constants, same-type `==`/`!=` and ternary, enum-typed locals/parameters/returns/fields/`in`+`ref` values, exhaustive `match` with multi-pattern arms and optional last `else`, no fallthrough, arm scopes/drops/`alwaysReturns`, diagnostics `E0410`–`E0414`/`E0416`/`E0420`–`E0425`, enum C ABI rejection; `impl`/`interface` remain `E0210`). Still missing: owned fields, non-numeric C struct fields, struct equality/ternary/casts and rvalue member access, arrays/slices beyond buffers, payload enums/unions and binding patterns (M3.3 deferred; `E0425`), match expressions/bindings/guards and methods on enums, generics/monomorphized containers, interfaces/traits/impls, classes, limited namespaces/modules, general pattern matching beyond enum variants, limited error handling, closures/delegates, user-defined operators/conversions.
- Compiler/tooling: no debug symbols/stack traces, no LSP/formatter/linter, limited diagnostics, JSON nesting cap 64 and any other artificial caps must be justified or raised/removed.
- Platform: native Windows runtime and Unity engine integration verified only via Wine/limited checks; no native Linux desktop widget toolkit; OS/network/threading APIs only via extern/small wrappers.
- Libraries: missing broad GUI/widget toolkit, networking, HTTP, SQLite/databases, compression, archives, TLS/crypto beyond checksums/encodings, XML/YAML/TOML, regex, logging, CLI/UI helpers.
- Ecosystem: package manager/registry, versioned dependencies, documentation generator, test framework ergonomics, cross-compilation/toolchains, release channels beyond core packages.

## Execution phases

1. Finish current verified performance batch, commit/push, and release next version.
2. Core language type system: structs M2 complete (M2b numeric-only C ABI exports/extern interop landed in `5ad2b22`/`e72398b`/`2d5bd78`); M3.1 methods/`this` landed (`8d6d16f`/`8fc0158`/`263fe05`/`f48edff`); M3.2 C-like enums and statement `match` landed (`6e34b39`/`dd4e621`/`e5f002d`/`a7dbfc7` per `plans/structs-m3.md`; full CTest 15/15 passed (896.22 s)). Next: payload enums and binding patterns (M3.3 deferred), match expressions/guards, methods on enums, tuples/value aggregates, generics with monomorphization and type inference, interfaces/traits/impl dispatch, classes; tests and ABI/layout rules.
3. Language expressiveness/safety: general pattern matching beyond enum variants, option/result-style errors, closures/delegates, destructors/RAII where compatible with buffer ownership, compile-time constants/generics, module visibility; remove arbitrary caps.
4. Platform/runtime: native Windows CI/runtime verification, Unity/NifeEngine host verification, GUI widget toolkit on SDL2/OpenGL/Vulkan, OS/network/threading/filesystem APIs, debug info/stack traces.
5. Libraries/tooling: networking/HTTP/TLS, compression/archives, databases, regex/XML/YAML/TOML, package manager, formatter/linter/LSP, docs and app scaffolding.
6. Keep performance passes running in parallel so capabilities arrive without regressions; preserve existing syntax/semantics and public releases.

## Rules

- Do not claim limits are permanent; implement general mechanisms rather than one-off special cases.
- Every new capability needs both Linux and Windows target tests, exact behavior coverage, docs and packaging verification.
- Preserve ownership/buffer-zeroing/ABI/security contracts and existing public APIs unless explicitly deprecated.
- Keep releases frequent (small verified batches) while the roadmap phases land.
