<p align="center">
  <picture>
    <source media="(prefers-color-scheme: dark)" srcset="assets/nife-lockup-dark.png">
    <source media="(prefers-color-scheme: light)" srcset="assets/nife-lockup-light.png">
    <img src="assets/nife-lockup-light.png" alt="Nife, an x86-64 systems language" width="100%">
  </picture>
</p>

# Nife

Nife is a small systems programming language and compiler. `nifec` compiles `.nife` source into x86-64 Linux ELF64 or Windows PE32+ executables without LLVM, an external linker, libc, or a separate runtime for standalone programs.

It is currently at the working v0.4 milestone. You can write command-line tools, process files and images, and build SDL2, OpenGL, and Vulkan programs with it. The compiler is C++20; the reusable libraries are written in Nife.

## Examples

| Landscape | Preview | Crystal | Vulkan |
| :---: | :---: | :---: | :---: |
| [<img src="assets/screenshots/landscape.png" width="190" alt="Procedural landscape rendered by Nife">](examples/README.md#landscape) | [<img src="assets/screenshots/orbit.png" width="190" alt="Orbit demo in an SDL2 window">](examples/README.md#preview) | [<img src="assets/screenshots/prism.png" width="190" alt="Prism OpenGL crystal demo">](examples/README.md#crystal) | [<img src="assets/screenshots/vulkan.png" width="190" alt="Vulkan crystal scene with orbiting shards">](examples/README.md#vulkan) |
| Software rasterizer | SDL2 window | OpenGL | Vulkan |

Six runnable examples live in [`examples/`](examples/README.md), from a streaming `wc` clone to those graphical demos.

## Build

Requirements are CMake 3.20+ and a C++20 compiler. SDL2, OpenGL, and Vulkan are only needed at runtime for the graphical examples; building the compiler and examples doesn't require their headers or libraries.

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

This installs `nifec` under `bin/` and copies the `.nife` libraries under `share/nife/lib/`.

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

Nife keeps the rules small and explicit. Types are `i32`, `i64`, `u32`, `u64`, `f32`, `f64`, `bool`, `str`, and `buffer`. Locals are immutable unless marked `mut`, numbers do not convert implicitly (use `as`), and a `buffer` has one owner. Pass a buffer as `in` to read it or `ref` to change it; it is released when its scope ends. Native calls are declared with `extern` and must be called from an `unsafe` block or an `unsafe` function.

The full API and library reference is in [`lib/README.md`](lib/README.md).

## Command line

```text
usage: nifec --target <linux-x64|windows-x64> -o <output> <input.nife> [other.nife ...]
```

`--target` and `-o` are required. Pass all source and library files in one invocation. `--help` prints the usage line.

Exit status is `0` on success, `1` for a compile, emission, or file write error, and `2` for an invalid command line. Compiler diagnostics look like `path:line:column: error[Ecode]: message`. The driver will not overwrite an input file, including through a symlink or hard link.

## Status

The current language supports multi-file programs, namespaces and `using`, functions and recursion, `if`/`else`, `while`, `break`, `continue`, fixed-width integers, floating point, UTF-8 strings, owned buffers, console and file I/O, and native calls to Linux and Windows libraries. The libraries under [`lib/`](lib/README.md) add software drawing, BMP loading and saving, SDL2 windows, OpenGL, and a Vulkan 1.0 3D renderer with SPIR-V shaders and depth testing.

Not implemented yet: structs, enums, interfaces, generics, user-defined destructors, general lifetime annotations, aggregate or variadic native calls, an optimizing IR, and `match`, `Result`, or `Option`. Code generation lowers the typed syntax tree directly to x86-64 using stack slots.

Linux output with no native imports is a static syscall-only ELF64 executable. With native imports it uses the system glibc interpreter and the libraries named by `extern`. Windows output is PE32+. Linux and Windows output are tested on Linux with native execution and Wine; native Windows execution has not been verified yet. The Vulkan example's offscreen readback test passes on both Linux and Wine, and its Linux swapchain window was verified under Xvfb.

## Repository guide

GitHub renders the README in each directory as you browse it. The main ones are:

| Directory | Contents |
| --- | --- |
| [`examples/`](examples/README.md) | Commands, controls, and notes for the six sample programs |
| [`lib/`](lib/README.md) | Built-ins, buffer rules, native calls, and reusable libraries |
| [`shaders/`](shaders/README.md) | GLSL shader sources compiled to SPIR-V and embedded in `lib/Vulkan.nife` |
| [`src/`](src/README.md) | Compiler architecture and source map |
| [`tests/`](tests/README.md) | Test layout, commands, and optional runtime checks |
| [`plans/`](plans/README.md) | Milestone notes and design history |

## Tests

```sh
ctest --test-dir build --output-on-failure
```

See [`tests/README.md`](tests/README.md) for Wine, SDL2, Vulkan, and optional OpenGL checks.
