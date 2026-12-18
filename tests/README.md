# Tests

The tests are split between C++ unit tests for the binary emitters and Python scripts that drive `nifec` against both targets.

Build and run the default suite from the repository root:

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
ctest --test-dir build --output-on-failure
```

## CTest targets

CMake registers the four Python-driven tests when Python 3 is found at configure time.

| Test | Entry point | Covers |
| --- | --- | --- |
| `binary_emitters` | `tests/unit/binary_tests.cpp` | ELF64 and PE32+ headers, program headers, sections, import tables, and fixups. |
| `elf_imports` | `tests/unit/elf_imports.cpp` | Dynamic ELF layout, `GLOB_DAT` relocations, import validation, and conflicting symbol rejection. |
| `pe_imports` | `tests/unit/pe_imports.cpp` | Multiple DLL import descriptors, table alignment, malformed imports, and deterministic output. |
| `integration` | `tests/run_tests.py` | Positive programs in `tests/cases/`, expected failures in `tests/compile_fail/`, and CLI argument checks. |
| `applications` | `tests/applications.py` | Console and file I/O, UTF-8 arguments and paths, ownership, bounds checks, BMP transforms, graphics tests, broken pipes, and native output flushing. |
| `window` | `tests/window.py` | Builds and runs `preview --test` on Linux and Windows targets, checking three frames by RGB readback. |
| `opengl` | `tests/window.py --opengl` | Optional; builds and runs `crystal --test`, checking three frames by RGBA readback. |
| `vulkan` | `tests/vulkan.py` | Optional; builds and runs `vulkan_scene --test` on Linux and Windows targets, checking three offscreen frames by RGBA readback. |

## Test layout

- `tests/cases/*.nife` are positive programs. Each starts with `// expect-exit: <code>` and is compiled for both targets.
- `tests/compile_fail/*.nife` are negative programs. Each starts with `// expect-error: <diagnostic code>` and must fail on both targets with that code.
- `tests/apps/*.nife` are test applications compiled by `tests/applications.py`.
- `tests/unit/*.cpp` are standalone C++ unit tests linked against the compiler library.
- `tests/run_tests.py`, `tests/applications.py`, `tests/window.py`, and `tests/vulkan.py` are the Python test drivers.

The runners put build products in temporary directories. They do not modify source files.

## Linux, Windows, and Wine

Linux target binaries run directly on a Linux host. Windows PE binaries run through Wine on Linux, or directly on Windows. If neither Wine nor Windows is available, Windows execution checks are skipped; the binaries are still compiled.

To require Windows execution instead of skipping it:

```sh
python3 tests/run_tests.py --nifec build/nifec --require-windows
python3 tests/applications.py --nifec build/nifec --require-windows
```

Both scripts also accept `--no-windows` to compile Windows targets without running them. `tests/window.py` uses `--require-both` to require both the Linux and Windows runtime checks.

Linux execution and Wine checks have been run in development. Native Windows execution of the compiler and generated PE binaries has not been verified yet.

## SDL2 and OpenGL checks

`preview --test` uses SDL2 at runtime. Linux needs `libSDL2-2.0.so.0`. For Wine, point `NIFE_SDL2_DLL` at an x64 `SDL2.dll`:

```sh
NIFE_SDL2_DLL=/path/to/SDL2.dll WINEPREFIX=/path/to/prefix ctest --test-dir build -R window --output-on-failure
```

The OpenGL test is disabled by default. Enable it at configure time:

```sh
cmake -S . -B build -DNIFE_TEST_OPENGL=ON
ctest --test-dir build -R opengl --output-on-failure
```

On Linux this uses SDL's offscreen driver and an OpenGL context. For the Wine side, set `NIFE_TEST_DISPLAY` to the display name of an isolated X server with GLX support, for example `:99`. Without that variable Wine skips the OpenGL runtime check while still compiling the Windows binary.

If a required runtime is missing, `window.py` exits with the CTest skip code `77`.

## Vulkan check

The Vulkan test is also disabled by default. Enable it at configure time:

```sh
cmake -S . -B build -DNIFE_TEST_VULKAN=ON
NIFE_SDL2_DLL=/path/to/SDL2.dll ctest --test-dir build -R vulkan --output-on-failure
```

Linux needs `libvulkan.so.1` and SDL2 with a working graphics device. Wine uses its built-in `vulkan-1.dll` plus the x64 `SDL2.dll`; native Windows needs a Vulkan driver installed. The test runs `vulkan_scene --test` without a window or display, renders three offscreen frames, and checks the readback. Direct runs of `tests/vulkan.py` accept `--require-both` to require both Linux and Windows runtime checks. If no Vulkan runtime is available, the test exits with skip code `77`.
