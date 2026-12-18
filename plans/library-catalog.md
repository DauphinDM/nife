# Cross-platform Nife library catalog

## Goal and findings

Deliver a practical set of reusable Nife libraries, individually selectable in the offline Windows installer and available from the same sources on Linux. A developer should be able to install the toolchain, run `nifec --list-libs`, and compile a program containing `using Base64;` without locating a source file by hand.

At `9318f3e`, `lib/` has four modules. `./build/nifec --list-libs` exits 2 and compiling `examples/landscape.nife` alone reports E0330 for `Graphics` calls. `src/driver/driver.cpp` discards file imports after parsing; the parser already records namespaces and `using` directives. The Win32 layout only has room for five visible components, the builder packages all modules into one marker, and the default compiler is copied to `<root>/bin`. Every Linux format installs CMake's `share/nife/lib` layout. The working tree began clean on `main`, the only branch.

## Scope and contracts

- Use release version `0.6.0` for new local packages. Keep `0.5.0` (`569af62`) and `0.4.0` (`8f69ed1`) available in the offline installer with their original components. Do not change published release assets, reassign old tags, publish to AUR or change the project's licensing.
- Keep the compiler standard C++20 with no new dependencies or platform headers. Use file names and declared namespaces for library identity. `using Name;` loads `Name.nife` transitively from the toolchain unless already provided explicitly. `using std;` stays built in. Support repeatable `--lib Name`, a directory override `--lib-dir DIR`, and `--list-libs` (available names sorted, one per line). Keep explicit source arguments, error locations, shared mode, and overwrite checks. Resolve installed, symlink, PATH, build-tree, portable, and Windows default compiler paths without searching unrelated working directories. Reject invalid library names and mismatched namespaces, deduplicate imports, and terminate on cycles.
- `lib/catalog.json` is an array of objects with `name` (file stem and namespace), `group`, `description` (short, plain English) and `requires` (array of library names). Validate it against the actual files and their non-std `using` declarations. `Window`, `Image`, and `Ppm` require `Graphics`. `Json` uses `Utf8`, and `Vector` and `Quaternion` use `Math` for shared numerical routines. CMake stages source libraries next to build-tree compilers and installs the full set by default. Support selective `cmake --install ... --component lib-<lowercase-name>` with dependencies.
- Each new module has public, useful operations, explicit bounds/error behavior and deterministic tests. Prefer checked `in buffer` / `ref buffer`, `str` input, `i32` byte counts, and `bool` plus `ref` outputs when a sentinel would be ambiguous. No external runtime dependencies for new modules. Put each group's test program in `tests/libraries/<group>.nife` with `public i32 Main()`, zero on success, small distinct nonzero status on failure. Import modules via `using`, qualify calls, and keep tests headless.
- Latest Windows version: use component IDs `lib-<lowercase-name>` and accept `libraries` as a CLI shorthand for the entire set. Keep `all`, per-version state, default selection, repair, modification and uninstall. Provide a visible, keyboard-accessible library picker with category navigation, module names, descriptions, selected counts and group/all toggles. Automatically include required modules, prevent removing an active dependency silently, and avoid overlapping payloads. The portable ZIP includes the complete suite.

## Ownership and sequence

1. Conductor owns this plan, catalog data, shared contracts, CMake integration, and final verification. Establish the plan first. Run disjoint implementations in parallel.
2. Driver specialist: `src/driver/`, `tests/library_driver.py`. Handle discovery, transitive loading and CLI diagnostics, including malformed and missing modules. Conductor adds `using Graphics;` to `lib/Window.nife` and updates existing example imports.
3. Each library specialist owns only the matching `lib/<Name>.nife` files and one test program:

   | Test | Libraries |
   | --- | --- |
   | `math` | Math, Random, Statistics, Noise, Easing |
   | `geometry` | Vector, Matrix, Quaternion, Geometry, Collision |
   | `text` | Ascii, Utf8, Text, Numbers, Path, Glob |
   | `binary` | Bytes, Endian, Hex, Base64, Checksum, VarInt |
   | `collections` | IntList, IntMap, BitSet, Queue, Heap, Sort |
   | `formats` | Json, Csv, Ini, Url, DateTime |
   | `media` | Color, Image, Ppm, Audio, Wav |

4. Installer specialist: `packaging/windows/installer.cpp` and `packaging/windows/build_installer.py`; implement the picker, linked CLI behavior and legacy builds. Windows test specialist owns `tests/windows_installer.py` after the UI contract is fixed. Linux distribution specialist owns `VERSION`, Linux package metadata and `packaging/build_linux.py`, including staged library checks. Preserve existing index metadata for prior published versions. Refresh the local source recipe checksum only after all inputs settle.
5. Integration specialist: `tests/libraries.py` covering catalog, execution and installed use. A CLI examples specialist owns `examples/{codec,stats}.nife`; a media examples specialist owns `examples/{terrain,tone}.nife`. Documentation specialists update affected usage guides from verified behavior. Conductor registers tests and examples with CMake, coordinates integration and one review.
6. During integration, `Bytes.FromString` on a 65,536-byte argument took 1.07 seconds. The bounds check in `scanString` rescans from byte zero for each subscript. A runtime specialist owns `src/frontend/builtins.h` and `src/codegen/runtime_memory.cpp` to add `Str.ToBuffer(str) -> buffer`, an owned byte copy in linear time. The text, binary and formats owners will use this operation for bulk processing, including direct buffer inputs for file data, and the geometry owner will reuse `Math`. Check empty and multibyte data, input preservation, indexing bounds, file buffers and large inputs on both targets. No change to the string ABI.

## Verification

- Build release-mode CMake targets, examples for both targets and run CTest, serialized for Wine. Compile each test with the old compiler and explicit paths during development. Verify Linux execution, Windows PE execution under Wine, dependency closure and errors, and a shared export that uses a library.
- Stage a fresh prefix with CMake, compile outside the source tree via PATH and symlink, verify optional component installs, and exercise the installed toolchain against the same tests. Build `python3 packaging/build_linux.py --format all --update-aur-checksum` and the Nix derivation where supported. Inspect and run the actual packages in isolated environments. Keep generated outputs under ignored `build/`, `dist/` or temporary storage.
- Build `python3 packaging/windows/build_installer.py` and `python3 packaging/windows/build_portable.py`. Run `tests/windows_installer.py` with a disposable prefix. Check individual selection, dependencies, repair, partial removal, default compiler lookup, legacy coexistence, and ZIP contents. GUI testing uses only a separate Xvfb display with approval. Run one integrated review, fix material issues, then rerun the affected checks.

## Assumptions

The Windows UI means the existing native component manager. Linux packages include all modules by default; optional selection from CMake uses the same IDs. The new libraries are Nife source modules; the compiler still emits standalone x86-64 binaries. Linux and Wine are available here. Native Windows and real device verification require separate hardware. The user chose local work on `feature/library-catalog` from `main` and approved builds, one integrated review, and isolated Wine/Xvfb verification. Protect the existing `0.5.0` tag, pending upstream submissions, signing credentials and AUR hold.
