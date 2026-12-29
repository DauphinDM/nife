<p align="center">
  <picture>
    <source media="(prefers-color-scheme: dark)" srcset="assets/nife-lockup-dark.png">
    <source media="(prefers-color-scheme: light)" srcset="assets/nife-lockup-light.png">
    <img src="assets/nife-lockup-light.png" alt="Nife" width="420">
  </picture>
</p>

<p align="center">A systems programming language and native x86-64 compiler for Linux ELF64 and Windows PE32+.</p>

<p align="center">
  <a href="https://github.com/DauphinDM/nife/releases/latest"><img src="https://img.shields.io/github/v/release/DauphinDM/nife?style=for-the-badge&logo=github&label=release" alt="Latest release"></a>
  <a href="https://github.com/DauphinDM/nife/releases"><img src="https://img.shields.io/github/downloads/DauphinDM/nife/total?style=for-the-badge&logo=github&label=downloads" alt="Downloads"></a>
  <a href="https://github.com/DauphinDM/nife-installation-manager/releases/latest"><img src="https://img.shields.io/github/v/release/DauphinDM/nife-installation-manager?style=for-the-badge&label=manager" alt="Nife Installation Manager"></a>
  <img src="https://img.shields.io/badge/platform-Linux%20x64%20%7C%20Windows%20x64-35b9ff?style=for-the-badge&logo=linux&logoColor=white" alt="Linux x64 and Windows x64">
  <img src="https://img.shields.io/badge/compiler-C%2B%2B20-00599C?style=for-the-badge&logo=cplusplus&logoColor=white" alt="Compiler: C++20">
</p>

<p align="center"><a href="#quick-start">Quick start</a> · <a href="#language">Language</a> · <a href="#libraries">Libraries</a> · <a href="#examples">Examples</a> · <a href="#performance">Performance</a> · <a href="#documentation">Docs</a> · <a href="https://github.com/DauphinDM/nife/releases/tag/v0.8.3">Release v0.8.3</a></p>

| <a href="examples/README.md#landscape"><img src="assets/screenshots/landscape.png" width="190" alt="Software rasterizer"></a> | <a href="examples/README.md#preview"><img src="assets/screenshots/orbit.png" width="190" alt="SDL2 window"></a> | <a href="examples/README.md#crystal"><img src="assets/screenshots/prism.png" width="190" alt="OpenGL"></a> | <a href="examples/README.md#vulkan"><img src="assets/screenshots/vulkan.png" width="190" alt="Vulkan 1.0"></a> |
|:---:|:---:|:---:|:---:|
| Software rasterizer | SDL2 window | OpenGL | Vulkan 1.0 |

<p align="center">Click any image for build and run notes.</p>

`nifec` compiles `.nife` source to Linux ELF64 and Windows PE32+ executables or C-ABI shared libraries. Version **0.8.3** includes its `.nife` libraries, examples, and a C# engine plugin host. The C++20 compiler lowers the typed AST directly to x86-64 without LLVM, an external linker, or a bundled runtime; Linux programs without native imports are static, syscall-only ELF64 binaries, while native imports link to system glibc and named libraries.

## Install

Release files are on [GitHub Releases](https://github.com/DauphinDM/nife/releases/tag/v0.8.3). Full installs include all `.nife` libraries. Windows binaries are not code-signed. Prefer a desktop app? [Nife Installation Manager](https://github.com/DauphinDM/nife-installation-manager/releases/latest) installs, updates, repairs, and removes Nife toolchains and components.

| Platform | Downloads |
|---|---|
| Linux x64 | [tarball](https://github.com/DauphinDM/nife/releases/download/v0.8.3/nife-0.8.3-linux-x64.tar.gz), [AppImage](https://github.com/DauphinDM/nife/releases/download/v0.8.3/Nife-0.8.3-x86_64.AppImage), [`.deb`](https://github.com/DauphinDM/nife/releases/download/v0.8.3/nife_0.8.3-1_amd64.deb), [`.rpm`](https://github.com/DauphinDM/nife/releases/download/v0.8.3/nife-0.8.3-1.x86_64.rpm), [Arch package](https://github.com/DauphinDM/nife/releases/download/v0.8.3/nife-0.8.3-1-x86_64.pkg.tar.zst) |
| Windows x64 | [ZIP](https://github.com/DauphinDM/nife/releases/download/v0.8.3/nife-0.8.3-windows-x64.zip), [installer](https://github.com/DauphinDM/nife/releases/download/v0.8.3/NifeInstaller.exe) |
| Source | [tarball](https://github.com/DauphinDM/nife/releases/download/v0.8.3/nife-0.8.3.tar.gz) |

Signed APT, DNF, and pacman repositories: [nife-packages](https://dauphindm.github.io/nife-packages/) (public key `nife-packages.asc`, fingerprint `6956B753A5C1751DA32C42AB6CB270459AF64E01`).

Homebrew, Scoop, and Nix:

```sh
brew tap DauphinDM/nife && brew trust --formula dauphindm/nife/nife && brew install nife
scoop bucket add nife https://github.com/DauphinDM/scoop-nife && scoop install nife
nix build github:DauphinDM/nife#nife
```

Build with CMake 3.20+ and a C++20 compiler. SDL2, OpenGL, and Vulkan are runtime requirements for graphical examples; the engine host needs the .NET 10 SDK.

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
cmake --build build --target examples
cmake --install build --prefix /usr/local
```

Install selected parts with CMake `--component` flags or Windows installer `--list` and `--install`. Reusing a version or root replaces the selection and removes omitted components.

## Quick start

Create `hello.nife`:

```nife
using std;

public void Main() {
    Console.WriteLine("Hello from Nife");
}
```

```sh
./build/nifec --target linux-x64 -o hello hello.nife
./hello
```

Linux output is `Hello from Nife`. `--target windows-x64 -o hello.exe hello.nife` produces a PE32+ x86-64 console executable.

## Language

- Scalar types: `i32`, `i64`, `u32`, `u64`, `f32`, `f64`, `bool`, `str`, and `buffer`. Integers default to `i32`, floats to `f64`; conversions use `as`. Float-to-int truncates toward zero and clamps; NaN becomes `0`.
- String literals support `\n`, `\r`, `\t`, `\\`, `\"`, `\xNN` byte escapes, and `\uNNNN` / `\u{H...}` Unicode scalar escapes encoded as UTF-8. Malformed escapes, surrogates, and out-of-range code points report `E0106`; NUL reports `E0105`.
- Compound assignments include `+=`, `-=`, `*=`, `/=`, `%=` and integer bitwise/shift `&=`, `|=`, `^=`, `<<=`, `>>=`. Built-in numeric forms work on scalar locals, numeric struct fields, and fixed-array elements (`p.X += 1`, `p.Arr[i] <<= 1`, nested arrays), evaluating the place once (bounds-checking once) and reading the old value before the RHS; bitwise/shift forms require integers and reject floats with `E0323`. Matching user-defined operators remain supported on Copy nominal locals and pure field chains, and compound buffer indexing stays `E0325`.
- C-style `for` loops: `for (mut i32 i = 0; i < n; i += 1) { ... }`. The initializer may be a variable declaration, an expression, or empty; the condition must be `bool` (empty means always true); the step is an optional expression. `continue` runs the step before the next condition check, `break` leaves the loop, and the initializer is scoped to the loop. `for` is contextual and remains usable as an identifier elsewhere.
- Post-tested `do` loops: `do { ... } while (cond);`. The braced block runs at least once, then the `bool` condition is checked after each iteration. `continue` jumps to the condition check, `break` leaves immediately, and variables declared in the block are not visible in the condition or after the loop. `do` is contextual (only `do {` starts a loop) and remains usable as an identifier.
- `match` works on `i32`, `i64`, `u32`, `u64`, `bool`, and `str` with integer literals (including negative literals), integer ranges (`0..=9` inclusive, `10..20` exclusive, open-ended `..=10`, `..20`, `10..` with literal/named-constant/negated bounds, or-ranges, nested subpatterns), `true`/`false`, string literals, qualified constant patterns (`Cfg.Limit`, `Cfg.Greeting`), or-patterns (`1 | 2`), guards, bindings, `_`, and `else`; bare identifiers remain bindings, float literal patterns and bool/string/open-ended ranges are rejected (`E0440`), empty ranges report `E0440`, overlapping literals/ranges report `E0422`, and `true` plus `false` covers `bool`.
- Buffers have one owner. Assignment and return move; use-after-move is a compile error; scope exit drops the buffer. Parameters use `in` (read) or `ref` (mutate), repeated at the call site (`Buffer.Length(in data)`). Borrows last for the call; borrowed buffers cannot be returned or moved; passing the same variable twice is invalid if either argument is `ref`.
- Structs are values with scalar, `bool`, `str`, enum, or struct fields. Methods live inside the struct with hidden `this`; mutating methods need a mutable receiver. Methods are internal and cannot be `export` or `extern`. Fields of Copy struct temporaries can be read directly (`Make().Y`, nested `MakeLine().B.X`, `Box::<i32>(7).Value`); owned rvalue structs, assigning to or borrowing temporary fields, and mutating/owned/type-qualified method receivers remain rejected, while read-only methods can be called on Copy rvalues (`Make().Get()`, `P(1).Sum()`, `Color.Red.Code()`, interface-qualified `Score.Score(MakeP(1))`).
- Payload-free enums are nominal 4-byte scalars with `i32` discriminants (explicit, incrementing, or negative) and same-type `==`, `!=`, and ternary. Payload enums are tagged aggregates with arm-local scopes; `match` is exhaustive and evaluates the scrutinee once. `Some(v)` copies immutable payload fields.
- Copy structs, payload enums, and fixed arrays support conditional expressions (`cond ? a : b`): the condition is evaluated once, only the selected branch is evaluated, the selected aggregate is copied into a temporary result, and fields/elements/methods work on the result (`(pick ? a : b).X`, `cond ? [1, 2, 3] : arr`); Move aggregates report `E0703`, buffers `E0375`, and delegates remain `E0337`.
- Matching Copy structs, Copy payload enums, and Copy fixed arrays (including nested combinations) support built-in structural `==`/`!=`. Structs compare fields in declaration order, payload enums compare their `i32` tag then the selected variant's payload fields, arrays compare elements in order with loops and early mismatch exit, and padding is ignored. Elements/fields use built-in numeric (IEEE float `NaN != NaN`, `+0.0 == -0.0`), `bool`, scalar-enum, and `str` content equality; at every nominal struct/payload-enum level an accessible matching `operator ==` (and explicit `operator !=` for `!=`) in the caller's namespace/`using` context takes precedence, otherwise comparison falls back structurally. Top-level `!=` still derives from `==` when no explicit `!=` exists, array literals are accepted on either side with expected type context, operands evaluate once left-to-right, and generic/const-generic Copy instances work. Move aggregates report `E0703`, private/ambiguous operators `E0404`/`E0482`, unsupported leaves such as delegates `E0313`, and mismatched types/lengths `E0310`; no layout, ABI, or C ABI changes.
- Typed constants (`public const i32 Max = 64;` at top level, or block-scoped `const i32 N = 3;` inside functions, methods, and blocks) are evaluated at compile time and substituted as typed literals; local constants are scoped, may reference earlier local/global constants, and work in runtime expressions, array lengths/repeat counts, and range endpoints. Supported types are numeric scalars, `bool`, and `str`; constant expressions support literals, constant references, unary and binary arithmetic/bitwise/logical operators, ternaries, numeric casts, and string equality. Constants cannot be assigned, used as storage places, or borrowed/dropped (`E0467`); local constants report `E0461`/`E0463`/`E0304`/`E0460` for invalid initializers, unsupported types, redefinition, and missing initializers, while `const` declarations directly inside struct/enum bodies stay `E0460`. `i32` constant expressions can supply enum variant discriminants, fixed-array type lengths (`[T; N]`, `[T; Base * 2 + 1]`), and array repeat counts (`[value; N]`). Const generic parameters (`const N: i32`) work on generic functions, structs, enums, and methods, including in fixed-array lengths/repeat counts (`[T; N]`, `[value; N]`, `[T; N * 2 + 1]`): explicit arguments take integer/negative literals, named i32/local constants, const parameter references, or parenthesized constant expressions using `+ - * / % & | ^ <<` and unary `+ - ~` (`Size::<4>()`, `Buf<Base * 2 + 1>`, `Add::<N + 1>()`), and `[T; N]` parameter/field/payload patterns infer N from concrete argument array lengths (`First(arr)`). Inline comparisons, ternaries, and right shifts are not accepted in type-argument expressions, and non-`i32` const kinds are not supported; bad declarations report `E0900`, bad/inferred-out-of-range arguments `E0901`, unbound/non-invertible inference `E0902`, and conflicting inference `E0903`. See [compile-time constants](lib/README.md#compile-time-constants-m4) and [const generics](lib/README.md#const-generics-issue-19-first-slice).
- Imports preserve whole-namespace `using Namespace;` and add selective `using Path.Join;` / `using Option.Option;` plus namespace aliases `using Math as M;` with qualified alias lookups (`M.Sqrt`, `O.Option.Some`). Selective imports follow whole imports after current-namespace declarations; alias misuse and ambiguous imports report `E0470`–`E0474`. See [module imports](lib/README.md#module-imports-m5).
- Nominal `delegate` types hold first-class function values (`public delegate i32 Transform(i32 value);`). Referenced top-level functions and function literals (`(i32 x) => x + x`, block bodies supported) convert to delegates, can be stored in struct fields and passed/returned, and are invoked directly or through fields; non-capturing literals carry a zero environment, while capturing literals follow the stack-environment closure rules below. Delegates are internal-only, Copy values and cannot cross the C ABI. See [delegates](lib/README.md#delegates-and-non-capturing-closures-m6).
- Capturing closures reuse delegate syntax and expected types: `(i32 x) => x + base` copies enclosing numeric/bool/enum/struct values into a stack frame environment and stays non-escaping (`E0710`–`E0713`). Captured snapshots are read-only inside the closure; `in delegate` parameters are callable without copying out; synchronous recursion through local delegate slots is supported; heap/escaping closures remain out of scope. See [capturing closures](lib/README.md#capturing-closures-m8).
- User-defined operators and explicit conversions: top-level `public Vec operator +(Vec a, Vec b) => ...;`, `public bool operator ==(Vec a, Vec b) => ...;`, unary `- ! ~`, and `public f64 operator as(Vec v) => ...;`. Operators are resolved by exact concrete operand types, require at least one nominal struct/enum operand, and never shadow built-in numeric/string/bool/scalar-enum operations. `!=` derives from `==` (unless an explicit `!=` exists); structural equality invokes matching operators at every nominal struct/payload-enum type element-wise, using explicit `!=` for `!=` when present and otherwise `==`, with field/payload structural fallback when no accessible operator applies; `+= -= *= /= %=` and integer/nominal `&= |= ^= <<= >>=` work on Copy nominal locals and pure field chains; conversions are explicit only. See [operators](lib/README.md#user-defined-operators-and-explicit-conversions-m7).
- Generic functions, generic value structs with methods, and generic payload enums work. `enum Option<T> { None, Some(T), }` can be defined in user code; opt-in `Option` and `Result` libraries ship in the `core` catalog group.
- `extern` calls and `unsafe` functions require `unsafe`. `export` functions accept and return `void`, numeric scalars, or numeric-only structs. On Windows x64, direct by-value struct passing is limited to 1/2/4/8-byte numeric structs; larger structs use by-reference or sret. Linux follows System V AMD64. `--shared` emits a Linux `.so` or Windows DLL.

## Libraries

Use `using Stack;` to load the growable [Stack library](lib/README.md#stack).
`mut Stack.Stack<i32> values = Stack.New::<i32>();` creates an empty stack.
`values.Push(42)` adds an item; `values.Pop(ref result)` removes it into a mutable local.

The compiler installs `.nife` libraries in ten groups. `using Base64;` auto-loads the module and dependencies from the toolchain; `using Base64.Encode;` and `using Base64 as B;` load the same module through selective and alias forms. `std` is built in, and explicit source files skip auto-loading. `nifec --list-libs` lists modules; `--lib Name` loads explicitly; `--lib-dir DIR` overrides the library directory.

| Group | Modules |
|---|---|
| Core | Option, Result |
| Math | Math, Random, Statistics, Noise, Easing |
| Geometry | Vector, Matrix, Quaternion, Geometry, Collision |
| Text and paths | Ascii, Utf8, Text, Numbers, Path, Glob |
| Binary | Bytes, Endian, Hex, Base64, Checksum, BitSet |
| Collections | IntList, IntMap, Queue, Heap, Sort, Arena |
| Containers | Stack |
| Data formats | Json, Csv, Ini, Url, DateTime, VarInt |
| Media | Color, Image, Ppm, Audio, Wav |
| Graphics | Graphics, Window, OpenGL, Vulkan, WebFrame, Neat |

`Window`, `Image`, and `Ppm` depend on `Graphics`; `Json` on `Utf8`; `Vector` and `Quaternion` on `Math`. `Neat` has no Nife library dependencies: it renders XML+CSS UI markup and CSS natively through its own GTK 3/Win32 helper (`libneatui.so`/`neatui.dll`) and does not require `WebFrame` or asset packs. Optional repeatable `webview`/`webframe` elements embed the platform WebView. `WebFrame` remains a separate low-level library for WebView pages and `.nwap` packs; its ABI v3 helper supports custom/frameless title bars and native window controls on Linux and Windows (`lib/WebFrame.nife` window wrappers plus `window.nife.window`), see [lib/README.md](lib/README.md#webframe-window-controls) and [tools/neat/README.md](tools/neat/README.md)/[plans/neat-native-ui.md](plans/neat-native-ui.md). The Arc Nife plugin adds a drag-and-drop Neat UI editor and project creator on top of the same markup.

The Nife Installation Manager is maintained separately at [DauphinDM/nife-installation-manager](https://github.com/DauphinDM/nife-installation-manager). It is not built or packaged by Nife releases.

## Examples

`cmake --build build --target examples` builds all examples for `linux-x64` and `windows-x64` under `build/examples/`. Individual targets are `example_<name>`. Commands use Linux paths.

- `landscape [out.bmp]`: 800x450 sunset-lake software rasterizer (`lib/Graphics.nife`); top-down 32-bit BMP, default `landscape.bmp`; no graphics driver needed.
- `preview`: 640x360 SDL2 window with an orbiting software-rendered planet; needs SDL2. `--test` renders 3 frames with a dummy driver and checks RGB readback.
- `crystal`: 800x500 OpenGL compatibility window with crystal, orbit rings, and starfield; needs SDL2 and OpenGL. `--test` verifies 3 frames by RGBA readback.
- `vulkan_scene`: 800x600 Vulkan 1.0 crystal and shard scene with depth buffer; GLSL sources embed as SPIR-V in `lib/Vulkan.nife`. Interactive use needs SDL2 and a Vulkan loader/device; `--test` verifies 3 offscreen frames at 640x360.
- `bmp grayscale|invert|rotate in.bmp out.bmp`: uncompressed 24/32-bit `BI_RGB` BMPs, top-down or bottom-up, 64 MiB input cap; writes a top-down 32-bit BMP.
- `wc`: streaming stdin lines, words, and bytes in 16 KiB chunks; handles NUL bytes and split lines.
- `codec base64|unbase64|hex|unhex|crc32 <text>`: encodes to stdout or decodes raw bytes with no added newline.
- `stats <i32 ...>`: prints count, minimum, median, and maximum; an even count averages the two middle values.
- `terrain [out.ppm]`: 320x180 procedural island map from seeded noise, elevation colors, and slope shading; default `terrain.ppm`.
- `tone [out.wav]`: 1.5 s mono 44.1 kHz PCM WAV with three triangle waves; default `tone.wav`.
- `generics`: generic structs, functions, and methods; prints `generics: ok`.

## Engine plugin

`engine/` holds a .NET 10 C# host that loads a Nife gameplay library with `NativeLibrary` and draws 12 entities on three rings in a 960x600 SDL2 and OpenGL window. `engine/gameplay.nife` exports eight C-ABI functions in namespace `Gameplay`: `EntityCount`, `EntityKind`, `EntityX`, `EntityY`, `EntityZ`, `EntityScale`, `EntitySpin`, and `EntityColor`.

```sh
cmake --build build --target engine_plugin
./build/engine/host/NifeEngine --plugin ./build/engine/linux-x64/libgameplay.so --test
# NifeEngine: loaded plugin with 12 entities; verified 120 simulated frames
```

Building `engine_host` requires the .NET 10 SDK; interactive use needs SDL2 and OpenGL. Space pauses, Left/Right sets time scale 0.125x to 4x, and Esc quits. See [engine/README.md](engine/README.md).

## Performance

`nifec` emits compact x86-64 directly, with bounded inlining, loop register placement, SSE2 vector paths, and branch relaxation. Development x86-64 Linux Release medians from [plans/performance.md](plans/performance.md); results depend on hardware and version.

| Benchmark | Baseline | Current | Change |
|---|---:|---:|---:|
| 20M integer loop | 39.16 ms | 15.16 ms | -61% |
| 4M byte writes and reads | 19.57 ms | 10.27 ms | -48% |
| JSON array validation | 199.57 ms | 11.87 ms | -94.1% |
| Base64 encode and 3 decodes | 359.59 ms | 14.04 ms | -96.1% |
| 100k 240-byte case-insensitive compares | 1364.44 ms | 3.87 ms | -99.7% |
| Landscape example | 29.75 ms | 6.87 ms | -77% |

Pass 73 against 15 Rust equivalents (7 runs, 2 warmups): Nife wins 7, Rust 4, ties 4. Rust/Nife geometric mean: compile 71.38x, runtime 1.05x in Nife's favor, binary size 203.81x, stripped 154.85x.

```sh
python3 tests/bench.py --nifec build/nifec --runs 5 --warmup 1 --json build/bench/results.json
python3 tests/rust_parity.py --nifec build/nifec --runs 11 --warmup 2
```

## Command line

```text
usage: nifec --target <linux-x64|windows-x64> -o <output> [--shared] [--lib-dir DIR] [--lib Name ...] <input.nife> [other.nife ...]
       nifec --list-libs [--lib-dir DIR]
```

`--target` and `-o` are required. `--shared` emits a C-ABI shared library. `--lib` loads explicitly; `--lib-dir` overrides the library directory; `--list-libs`, `--version`, and `--help` inspect the toolchain. Args built-ins are unavailable in shared mode; methods cannot be exported or extern. Output never overwrites an input file, including through symlink or hardlink. Exit: 0 success, 1 compile/emission/write error, 2 invalid command line. Diagnostics: `path:line:column: error[Ecode]: message`.

## Development and tests

Run `ctest --test-dir build --output-on-failure`. C++ units cover emitters, layout, ABI, matching, ownership, and generics; Python integration covers applications, libraries, struct interop, the engine host, and OpenGL/Vulkan. Optional tests report skip 77 when prerequisites are missing. Window readback uses SDL dummy drivers or offscreen rendering. Windows tests compile both targets and run via Wine; native Windows execution is unverified. Test outputs use temporary directories.

More commands: [tests/README.md](tests/README.md).

## Limits

- No optimizing IR, general register allocator, variadic native calls, classes, user-defined destructors, or general lifetime annotations.
- Owned structs and fixed arrays move as whole values. Individual owned fields and elements can be borrowed or replaced, but cannot be moved out or dropped separately. Matching Copy structs, payload enums, and arrays support structural `==`/`!=` recursively (numeric with IEEE float semantics, `bool`, scalar enum, `str`, nested aggregates/arrays; fields/payload fields in order with padding ignored), with accessible user-defined operators taking precedence at each nominal type (explicit `!=` for `!=`, otherwise `==`; array literals on either side). Move aggregates report `E0703`, unsupported leaves such as delegates report `E0313` (private `E0404`, ambiguous `E0482`), and mismatched types/lengths report `E0310`.
- Generic type arguments and enum payloads must be Copy. Constants are top-level or block-scoped numeric/`bool`/`str` values only; const generics accept only `i32` parameters with literal/negative/named-constant/local-constant/const-parameter/inline-expression arguments and conservative `[T; N]` inference (constant array lengths, repeat counts, and patterns are also supported). Generic declarations cannot be `export` or `extern`. Arrays, Move values, enums, `bool`, `str`, and non-numeric structs cannot cross the C ABI.
- Native Windows execution is unverified; Windows tests compile both targets and run binaries through Wine.

## Documentation

- [lib/README.md](lib/README.md): built-ins, ownership, native calls, libraries.
- [examples/README.md](examples/README.md): commands, controls, outputs.
- [engine/README.md](engine/README.md): host, exports, build notes.
- [packaging/README.md](packaging/README.md): packages, repositories, Windows installer.
- [tests/README.md](tests/README.md): tests, optional checks, benchmarks.
- [src/README.md](src/README.md): source map; [shaders/README.md](shaders/README.md): Vulkan GLSL.
- [plans/performance.md](plans/performance.md): performance log.
- [CHANGELOG.md](CHANGELOG.md): release changes.
