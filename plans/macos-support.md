# macOS support (postponed until the language is complete)

## Status

**Postponed by user direction:** finish the language first (memory model, generics, classes/interfaces/arrays, WebFrame, tooling), then add macOS support. This plan keeps the scope, constraints, and work packages ready so the port can start cleanly without re-architecting the compiler later.

## Goal

Add native macOS targets to Nife without weakening the tiny-compiler/no-LLVM/no-external-linker/no-GC principles:

1. **Phase A (first):** `macos-x64` — Mach-O 64-bit executables and `.dylib` shared libraries, runnable on Intel Macs and under Rosetta 2 on Apple Silicon.
2. **Phase B (later):** `macos-arm64` — native Apple Silicon target with Universal Binary packaging. This is a separate large backend milestone (new assembler, ABI, runtime, tests), not a small port.

No claim of native Apple Silicon is made when only `macos-x64` works.

## Current findings and anchors

- `Target` has only `LinuxX64` and `WindowsX64` (`src/codegen/target.h:5`); the driver accepts only `linux-x64|windows-x64` (`src/driver/driver.cpp:47`, `:59-67`).
- Codegen emits x86-64 machine code only (`src/codegen/x64.{h,cpp}`), with SysV and Win64 runtime/ABI branches throughout `src/codegen/` (`codegen.cpp`, `runtime_*.cpp`, `abi.h`). SysV AMD64 calling convention is close to macOS x86-64, reducing ABI work for Phase A, but macOS still has target-specific stack/alignment, symbol, and red-zone/startup rules to verify.
- Binary emitters are ELF64 (`src/binary/elf_emitter.cpp`) and PE32+ (`src/binary/pe_emitter.cpp`) only. `MachineModule` (`src/machine/module.h:34`) carries text, data, entry, symbols, fixups, imports, exports, and library name. A Mach-O emitter needs segments (`__TEXT`/`__DATA`/`__LINKEDIT`), `LC_MAIN` (or startup symbol), symbol/string tables, dyld import stubs/GOT or libSystem binding, dylib export metadata, and ad-hoc code-signature handling where required by the OS.
- Runtime builtins emit raw Linux syscalls or Win32 API calls (`runtime_memory.cpp`, `runtime_io.cpp`, `runtime_args.cpp`, `runtime_math.cpp`, shared emitter helpers). Darwin needs its own allocation (mmap/munmap flags), console/file I/O, args/init, stack-probe/page-size handling, and error semantics. macOS syscall numbers/error conventions differ from Linux; either use Darwin syscalls carefully or link a small set of libSystem symbols (consistent with dynamic Linux/Windows builds), preserving immediate error reporting and no stdout buffering.
- Native imports on Linux use ELF GOT/PLT (`elf_emitter.cpp:78+`) and on Windows use IAT fixups (`pe_emitter.cpp`). macOS externs need dyld-compatible import stubs/GOT entries and framework/.dylib names; `extern("linuxlib", "winlib")` currently has only two library slots (`src/frontend/ast.h` `Function` fields; `codegen.cpp:2445`). A third macOS library slot or target-conditional declaration is required without breaking existing programs.
- Shared libraries: Linux emits `ET_DYN` `.so`, Windows emits PE32+ `.dll`. macOS needs Mach-O `MH_DYLIB` (`.dylib`), exported symbols via dyld info/export trie, and two-level namespace behavior for imports; exported Nife functions remain plain C ABI and numeric-only struct allowlists unchanged.
- Packaging/paths: Linux/Arch/Debian/RPM/AppImage/Nix and Windows installer/portable ZIP exist (`packaging/`, `.github/workflows/release.yml`). macOS needs `.app` bundle/PKG or tarball packaging, ad-hoc codesign (and Developer ID/notarization later), `nifec` runner/CLI support, and a macOS CI runner because Linux cannot execute Mach-O binaries.
- Tests currently compile/run `linux-x64` and `windows-x64` via `tests/run_tests.py`, `applications.py`, `libraries.py`, `struct_abi.py`, `window.py`, `engine.py`, `tests/bench.py`, `tests/rust_parity.py`, and CTest. macOS needs a target row plus platform-gated runtime checks; Linux can statically validate Mach-O structure/bytes before a macOS runner is available.
- `plans/language-completeness.md` and `plans/best-language.md` track platform completeness; macOS is intentionally excluded from the current phases until the language is complete.

## Scope and non-goals for Phase A (`macos-x64`)

- Targets: `nifec --target macos-x64 -o <output>` for executables (static-syscall or minimal libSystem dynamic path, whichever preserves exact runtime semantics and immediate diagnostics) and `--shared` dylibs.
- Preserve all language semantics, ABI rules, bounds failure status `101` with exact stderr, `Buffer.New` zero-fill, string/buffer ownership, and numeric-only C ABI allowlist.
- System WebView/WebFrame on macOS uses WKWebView through a future identical-symbol helper; not part of Phase A compiler port unless WebFrame helper already exists.
- No arm64 in Phase A, no native app-store notarization requirement for local/developer builds, no third-party linker or LLVM dependency.

## Work packages

| Package | Specialist | Owned files | Depends on | Deliverable |
| --- | --- | --- | --- | --- |
| **WP-M1 — Mach-O emitter and static tests** | `orchestra-implementer` (binary) | `src/binary/macho_emitter.{h,cpp}`, `src/machine/module.h` only if a fixup field is required, `tests/unit/macho_tests.cpp`, `CMakeLists.txt` (register unit target) | None; independent of frontend | Emit minimal Mach-O x86-64 executable and dylib: headers/load commands, `__TEXT`/`__DATA`/`__LINKEDIT`, symbol/string tables, dyld import stubs/GOT or minimal libSystem binding, exports, fixup application, branch-relaxation-safe text placement, optional ad-hoc signature; deterministic byte-level structure tests and `file`/`llvm-objdump`-compatible fixtures when available on CI. |
| **WP-M2 — Target plumbing and macOS runtime** | `orchestra-implementer` (codegen/runtime) | `src/codegen/target.h`, `src/codegen/runtime_*.cpp`, `src/codegen/runtime.h`, `src/codegen/codegen.cpp`, `src/codegen/abi.h`, `src/driver/driver.cpp`, `src/frontend/ast.h` (only if a third extern library slot is added), `src/frontend/parser.cpp`/`sema.cpp` only for extern arity if needed | WP-M1 contract; can start against emitter API stub | Add `Target::MacOSX64`; emit Darwin-compatible startup/args/allocator/I/O/float helpers with exact semantics; import/extern library resolution and dylib export rules; driver target option/output permissions (`+x` on executables, not dylibs); preserve Linux/Windows byte-identical paths for existing targets. |
| **WP-M3 — Tests, CI, and packaging** | `orchestra-implementer` (tests/packaging) | `tests/run_tests.py`, `tests/applications.py`, `tests/libraries.py`, `tests/struct_abi.py`, `tests/window.py` (only platform branching), `tests/unit/macho_tests.cpp` (if shared), `packaging/` macOS scripts/README, `.github/workflows/` macOS job, `plans/macos-support.md` status notes | WP-M1, WP-M2 | Add target matrix support (`macos-x64`) with Linux static validation and macOS runner runtime gates; `.app`/tarball/.dylib packaging and ad-hoc codesign smoke; x86-64 macOS/Linux/Windows C ABI tests; release workflow macOS artifacts gated until green; no claim of arm64. |
| **WP-M4 — Integrated review and docs** | `orchestra-reviewer` + `orchestra-scribe` | no source ownership; docs files only for scribe | WP-M1..M3 | Review for ABI/syscall/relocation/code-sign/import/export bugs and cross-target regressions; document installation, Rosetta caveat, target syntax, packaging, and remaining Phase B (arm64) scope. |

### Phase B (`macos-arm64`) — later large milestone

Requires a new arm64 assembler/encoder, calling convention and aggregate ABI implementation, runtime helpers, register allocator integration, Mach-O arm64e/arm64 load commands, ad-hoc signatures mandatory on Apple Silicon, Universal Binary (`lipo`-style) packaging, and native Apple Silicon tests. Do not start Phase B by hacking arm64 into the x64 emitter; plan it with the IR/backend work (`plans/ir-backend.md`) so the backend can become target-parameterized cleanly.

## Verification and acceptance gates

- **Byte structure:** Mach-O unit tests validate headers, load commands, segments, symbols, relocations/fixups, stubs/GOT, exports, and deterministic output; `otool`/`llvm-objdump` checks on macOS runner.
- **Runtime:** on a macOS GitHub runner (or real Mac), full `run_tests.py --filter ...` + `applications.py` + `libraries.py` + `struct_abi.py`; bounds failures exit `101` with exact stderr; `Buffer.New` zero-fill; shared dylib exports/imports; console/file I/O, args, allocator reuse; benchmark/parity smoke with no Linux/Windows regressions.
- **ABI:** numeric-only struct exports/imports and internal aggregate ABI behave identically; System V x86-64 rules verified for stack alignment/sret/padding.
- **Packaging:** executable permissions, `.dylib` naming/install-name, ad-hoc codesigning where required; release workflow stays green for existing 9 assets; macOS assets only added when verified.
- **Honesty:** Linux CI cannot run Mach-O; mark macOS runtime as unverified until macOS runner passes. Phase A does not claim native Apple Silicon; arm64 remains planned separately.

## Postponement rule

Do not start macOS implementation work packages until the core language roadmap (memory model, generics, interfaces/classes/arrays, error handling/closures, WebFrame phase 1 and tooling basics) is far enough that another platform backend will not need repeated ABI/runtime rewrites. Keep this plan linked from the roadmap and revisit when the language is ready.
