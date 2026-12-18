<p align="center">
  <picture>
    <source media="(prefers-color-scheme: dark)" srcset="assets/nife-banner-dark.png">
    <source media="(prefers-color-scheme: light)" srcset="assets/nife-banner-light.png">
    <img src="assets/nife-banner-light.png" alt="Nife — native x86-64 systems language" width="100%">
  </picture>
</p>

<p align="center">
  <img alt="C++20" src="https://img.shields.io/badge/C%2B%2B-20-c2410c?style=flat-square">
  <img alt="Targets: Linux x64 and Windows x64" src="https://img.shields.io/badge/targets-linux--x64%20%7C%20windows--x64-be123c?style=flat-square">
  <img alt="Output: ELF64 and PE32+" src="https://img.shields.io/badge/output-ELF64%20%7C%20PE32%2B-9d174d?style=flat-square">
</p>

# Nife

Nife is a systems programming language. Its compiler, `nifec`, turns `.nife` files directly into x86-64 Linux ELF64 or Windows PE32+ executables. It needs no LLVM, external linker, or target SDK. Core programs are standalone: the compiler emits the routines they need, with no separate Nife runtime or garbage collector.

The [v0.3 applications milestone](plans/v0.3-applications.md) adds multi-file programs, console and file I/O, owned buffers, floating point, and native library calls. The [examples](examples/) range from a streaming word counter to an interactive OpenGL scene.

## Build

Use CMake 3.20+ and a C++20 compiler with its standard library. Neither SDL2 nor OpenGL is needed to compile the examples. From the repository root:

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
cmake --build build --target examples
```

The last command builds all five programs for **both** targets under `build/examples/`. For a multi-config generator, add `--config Release` to both build commands and look for the compiler in `build/Release/`.

To build one application yourself, pass its sources and library files together. `--target` and `-o` are required. The compiler resolves calls and links the executable in one invocation; `using` does not load files.

```sh
./build/nifec --target linux-x64 -o landscape examples/landscape.nife lib/Graphics.nife
./build/nifec --target windows-x64 -o landscape.exe examples/landscape.nife lib/Graphics.nife
```

## Run the examples

`wc` counts newlines, whitespace-delimited words, and bytes on stdin. `landscape` draws a BMP, and `bmp` transforms it. Neither the command-line tools nor the software rasterizer requires a graphics driver.

Only `preview` (animated software graphics) and `crystal` (3D graphics) need SDL2 at runtime. Linux uses `libSDL2-2.0.so.0`; on Windows, put an **x64 `SDL2.dll`** beside the executables. Nothing downloads the DLL automatically. `crystal` also needs an OpenGL compatibility context and `libGL.so.1` on Linux or `opengl32.dll` on Windows. Press Space to pause, use the arrow keys to adjust the animation, and press Esc to quit.

Linux (shell):

```sh
bin=./build/examples/linux-x64
printf 'hello Nife\n' | "$bin/wc"
"$bin/landscape" scene.bmp
"$bin/bmp" grayscale scene.bmp gray.bmp
"$bin/preview"
"$bin/crystal"
```

Windows (PowerShell):

```powershell
$bin = '.\build\examples\windows-x64'
'hello Nife' | & "$bin\wc.exe"
& "$bin\landscape.exe" scene.bmp
& "$bin\bmp.exe" grayscale scene.bmp gray.bmp
& "$bin\preview.exe"
& "$bin\crystal.exe"
```

`bmp <grayscale|invert|rotate> <input.bmp> <output.bmp>` rotates clockwise by 90° in `rotate` mode. It reads uncompressed 24- or 32-bit BMPs with 40-, 52-, 56-, 108-, or 124-byte DIB headers, including padded rows and either row order. The declared file size must match the file. The file and decoded canvas (four bytes per pixel plus eight bytes) must each fit in 64 MiB. Alpha is ignored. Output is top-down, uncompressed 32-bit BMP. Exit status is `2` for usage errors and `1` for invalid input or I/O errors.

`wc` and the `--test` modes of `preview` and `crystal` exit with status `1` when standard output fails.

## Writing Nife

This program prints `42`. Save it as `answer.nife` and compile it in place of the two source files in either `nifec` command above.

```nife
namespace Demo;
using std;

public void Main() {
    mut buffer data = Buffer.New(4);
    Buffer.Write32(ref data, 0, 42);
    Console.WriteLine(Buffer.Read32(in data, 0));
}
```

- **Functions and scope.** Supply exactly one `public i32 Main()` or `public void Main()` across all sources. Functions can have block or expression bodies (`private i32 Twice(i32 x) => x * 2;`). There is no overloading. A file can declare one `namespace`; it and all `using` directives apply to the entire file. Private functions are visible throughout the same exact namespace, even across files, but not in child namespaces. Cross-namespace calls require `public`.
- **Lookup.** A simple call first searches the caller's namespace. A dotted name first resolves as written. If neither finds a visible match, the compiler tries the file's `using` prefixes; multiple distinct matches are an error. `using std;` enables `Console.WriteLine` and the other built-ins below. `std.Console.WriteLine` works without it.
- **Values.** Locals are immutable unless declared `mut`. Types include `bool`, `i32`, `i64`, `u32`, `u64`, `isize` (`i64`), `usize` (`u64`), `f32`, `f64`, `str`, and `buffer`. Use `if`/`else`, `while`, `break`, `continue`, and `return`. Integer and decimal floating literals default to `i32` and `f64` without an expected type. Floats support exponent notation, `+ - * /`, and comparisons.
- **Conversions.** Numeric types do not mix implicitly. Use `count as i64` or `angle as f32`. Integer casts truncate or extend according to the source signedness. Float-to-integer casts truncate toward zero, clamp to the destination range, and map NaN to zero. Console output does not format floats.
- **Ownership.** A `buffer` owns zero-filled bytes. Initializing another owner in the same scope or returning the buffer moves ownership. Use after move, moving an outer owner into a nested declaration, reassignment, and discarding a returned buffer are errors. Owners are released on lexical scope exit, including `break`, `continue`, and `return`.
- **Borrows.** Buffer parameters require `in` (read-only) or `ref` (mutable). Scalars can also be borrowed. Repeat the marker at the call site and pass a variable; `ref` requires a mutable local or another `ref` parameter. Borrows last for the call. A variable cannot be borrowed twice in one call if either borrow is `ref`. A borrowed buffer cannot be returned as an owner.
- **Unsafe calls.** Native functions declared with `extern` are callable only inside `unsafe { ... }` or inside a function declared `unsafe` (`private unsafe bool Draw(...)`). An unsafe function gives its whole body unsafe context, so its callers need an unsafe block or must also be unsafe. Standard-library wrappers that accept raw handles use this rule.

## APIs

The [built-ins](src/frontend/builtins.h) need no extra source files. Lengths, offsets, byte values, and counts below use `i32`.

| API | Behavior |
| --- | --- |
| `Args.Count()`, `Args.Get(i)` | Exclude the executable. Indices start at zero; out-of-range lookup returns `""`. |
| `Str.Length(s)`, `Str.ByteAt(s, i)`, `s[i]` | `str` is immutable, NUL-terminated UTF-8 from literals or arguments. Literal NULs are rejected. Length and indexing use bytes, not characters; `==` compares contents. Windows arguments and file paths use UTF-8 conversion. |
| `Buffer.New(n)`, `Buffer.Length(in b)` | Allocate an owned buffer or query its byte length. |
| `Buffer.ReadByte(in b, i)`, `Buffer.WriteByte(ref b, i, value)` | Equivalent to `b[i]` and `b[i] = value`. Reads return 0–255; writes store the low byte. `Read32` and `Write32` use four little-endian bytes at the given byte offset. |
| `Console.Write(value)`, `Console.WriteLine(value)`, `Console.WriteLine()`, `Console.Error(s)` | Write a string, integer, or boolean to stdout. `WriteLine()` emits a newline. `Write` and `WriteLine` return `bool` success. `Error` writes a string to stderr. |
| `Console.Read(ref b)`, `File.Read(path, ref b)` | Read one stdin chunk or up to the buffer capacity from a file. Return bytes read, `0` for no bytes, or `-1` on error. |
| `Console.WriteBytes(in b, n)`, `File.Write(path, in b, n)` | Write the first `n` bytes to stdout or a file. Return `bool` success. |

Out-of-bounds string or buffer access, negative buffer length, and allocation failure print a diagnostic to stderr and exit with status `101`.

The reusable libraries are Nife source files:

- [Graphics](lib/Graphics.nife): `Create`, `Width`, `Height`, `GetPixel`, `SetPixel`, `Clear`, `FillRect`, `Line`, `FillCircle`, `LoadBmp`, `SaveBmp`. Colors use `0x00RRGGBB`. Invalid images have zero width and height.
- [Window](lib/Window.nife): SDL2 `Open`, `Poll`, `Present`, `Delay`, `Close`. `Open`, `Poll`, and `Delay` are safe; `Present` and `Close` use caller-supplied handles and are `unsafe`. Include `Graphics.nife` too.
- [OpenGL](lib/OpenGL.nife): context setup and teardown, perspective, transforms, triangles, lines, color, vertices, `ReadRGBA`, and `Present`. `Open`, transforms, drawing, and `Clear` are safe; `Perspective`, `ReadRGBA`, `Present`, and `Close` are `unsafe`. The `crystal` example also uses `Window.nife` and `Graphics.nife`. Handles must stay valid; `Close` invalidates them, and calling handle wrappers after that is undefined behavior.

## Native calls and output formats

`extern("libSDL2-2.0.so.0", "SDL2.dll") i32 SDL_Init(u32 flags);` declares a fixed-signature import. Calling it requires `unsafe { ... }` or an `unsafe` function. The compiler uses System V AMD64 on Linux and Windows x64 on Windows, including floating-point register arguments. A by-value `str` passes a C string, borrowed buffers pass data pointers without lengths, and scalar references pass addresses. Native signatures cannot use `bool`, return `str` or `buffer`, or take `ref str`.

**Trust the library and verify the signature before calling it.** The compiler cannot check the native ABI declaration, handle validity, buffer sizes, or whether native code writes through a read-only pointer or retains a borrowed address after the call.

Linux programs without native imports are static ELF64 executables using system calls. Explicit native imports require the glibc interpreter `/lib64/ld-linux-x86-64.so.2` and the named shared libraries; their entry point goes through glibc's startup so buffered library output is flushed on exit and command-line arguments work. Linux programs ignore `SIGPIPE` at startup, so output to a closed pipe reports failure instead of terminating the process. Windows PE32+ files import system functions from `kernel32.dll` and any additional DLLs needed by native calls.

## Tests and limits

```sh
ctest --test-dir build --output-on-failure
```

CMake registers binary emitter tests and, when Python 3 is available at configure time, integration, application, and window tests. Linux runs ELF files natively and can run PE files through Wine. Windows runs PE files directly. Unavailable runtimes can be skipped; pass `--require-windows` to `tests/run_tests.py` or `tests/applications.py` with `--nifec build/nifec` to require Windows execution.

`preview --test` and `crystal --test` each render three frames, check RGB or RGBA pixels by readback, and exit. The window test uses SDL's dummy driver. Set `NIFE_SDL2_DLL` to the path of an x64 `SDL2.dll` for Wine. To add the OpenGL test:

```sh
cmake -S . -B build -DNIFE_TEST_OPENGL=ON
ctest --test-dir build -R opengl --output-on-failure
```

Linux uses SDL's offscreen driver for this test. Wine also needs `NIFE_TEST_DISPLAY` set to an isolated X server with OpenGL support. Linux OpenGL readback has been verified offscreen and under an isolated software X server; Wine OpenGL readback has been verified with an isolated X server. Native Windows execution remains unverified.

The compiler lowers the typed syntax tree directly to x86-64. Later milestones such as an optimizing IR, user-defined structs and destructors, generics, general lifetime analysis, and aggregate or variadic native calls are not implemented.
