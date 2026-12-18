# Libraries and built-ins

Nife has a small set of compiler built-ins and four reusable libraries written in Nife itself. Add `using std;` to a file to call the built-ins by name. You can also write `std.Console.WriteLine(...)` without a `using` directive.

## Built-ins

Lengths, byte offsets, counts, and integer arguments use `i32`.

### Arguments and strings

| Call | Behavior |
| --- | --- |
| `Args.Count()` | Number of arguments after the executable. |
| `Args.Get(index)` | Argument at a zero-based index, or `""` when out of range. |
| `Str.Length(s)` | Byte length of a string. |
| `Str.ByteAt(s, index)` | Byte value at `index`; `s[index]` is shorthand. |
| `s == t`, `s != t` | Compare string contents. |

`str` values are immutable, NUL-terminated UTF-8. Literal NUL bytes are rejected. Lengths and indices are bytes, not characters. Windows arguments and paths are converted from UTF-16 to UTF-8.

### Buffers

| Call | Behavior |
| --- | --- |
| `Buffer.New(size)` | Allocate an owned zero-filled buffer, or exit with status `101` on a negative size or allocation failure. |
| `Buffer.Length(in b)` | Length in bytes. |
| `Buffer.Pointer(in b)` | Return the data address as `u64`, for storing in native structs or passing through raw pointers. Keep the buffer alive while native code uses the address. |
| `Buffer.ReadByte(in b, i)`, `Buffer.WriteByte(ref b, i, value)` | Read or write one byte. `b[i]` and `b[i] = value` are shorthand; writes keep the low 8 bits. |
| `Buffer.Read32(in b, i)`, `Buffer.Write32(ref b, i, value)` | Read or write a 32-bit value at byte offset `i`. |

Byte and 32-bit accesses are bounds-checked and exit with status `101` if the index is outside the buffer. The compiler cannot check lengths once a raw pointer has been passed to native code through `extern`, so keep native calls within the buffer.

### Bit reinterpreting

| Call | Behavior |
| --- | --- |
| `F32.Bits(value) -> u32`, `F32.FromBits(bits) -> f32` | Copy raw IEEE-754 single-precision bits between `f32` and `u32`. |
| `F64.Bits(value) -> u64`, `F64.FromBits(bits) -> f64` | Copy raw IEEE-754 double-precision bits between `f64` and `u64`. |

Unlike `as`, these functions do not convert the numeric value; they preserve the exact bit pattern. They are useful for writing float data into a `buffer` for native APIs.

### Console and files

| Call | Behavior |
| --- | --- |
| `Console.Read(ref b)` | Read one chunk from stdin into `b`. Returns bytes read, `0` at end of input, or `-1` on error. |
| `Console.Write(value)`, `Console.WriteLine(value)` | Write a string, integer, or boolean to stdout. `WriteLine()` with no argument writes a newline. Both return `bool` success. |
| `Console.WriteBytes(in b, count)` | Write the first `count` bytes to stdout. Returns `bool` success. |
| `Console.Error(s)` | Write a string to stderr. |
| `File.Read(path, ref b)` | Read up to the buffer capacity from a file. Returns bytes read, `0` at end of file, or `-1` on error. |
| `File.Write(path, in b, count)` | Write the first `count` bytes to a file, creating or truncating it. Returns `bool` success. |

Console output formats integers and booleans, plus strings as UTF-8. Floating-point values are not formatted by `Console.Write` or `Console.WriteLine`.

On Linux, `SIGPIPE` is ignored at startup so writes to a closed pipe return failure instead of killing the process.

## Language rules worth knowing

- **Bindings and scope.** Locals are immutable unless declared `mut` (`mut i32 count = 0;`). Parameters are immutable; use a `ref` parameter to change a scalar through a call. A local is visible until the end of its `{ ... }` block or control-flow body. Shadowing an enclosing local is an error, though sibling blocks can reuse a name.
- **Numbers.** `i32`, `i64`, `u32`, `u64`, `f32`, and `f64` are distinct types. There are no implicit conversions. Use `value as i64` or `angle as f32`. Integer casts truncate or extend according to the source type. Float-to-integer casts truncate toward zero, clamp to the destination range, and turn NaN into zero. Floating-point literals default to `f64` when there is no expected type; integers default to `i32`.
- **Floating point.** Floats support decimal and exponent literals, unary `+` and `-`, `+`, `-`, `*`, `/`, `+=`, `-=`, `*=`, `/=`, and comparisons, including IEEE NaN behavior. Integer-only operators such as `%`, bitwise operators, and shifts are rejected on floats.
- **Buffers and ownership.** A `buffer` variable owns its allocation. Assigning it to another owner in the same scope, or returning it, moves ownership; using it after a move is a compile error. Buffers cannot be reassigned or discarded as expression statements. They are released at scope exit, including on `return`, `break`, and `continue`.
- **Borrows.** Buffer parameters require `in` (read-only) or `ref` (mutable). Repeat the mode at the call site: `Buffer.Length(in data)` or `Update(ref data)`. A `ref` call needs a mutable local or a `ref` parameter. Borrows only last for the call, so a borrowed buffer cannot be returned or moved. Passing the same variable twice in one call is an error if either argument is `ref`.
- **Functions and namespaces.** Each program has one `public i32 Main()` or `public void Main()` unless it is compiled with `--shared`. Functions may use block bodies or `=> expression;` bodies. Overloading is not supported. Each source file can declare one `namespace`; `private` functions are visible in the same namespace (even across files), while other namespaces need `public`. Add `export` to a function to expose it from a shared library.
- **Shared libraries.** `nifec --shared` emits an ELF shared object (`.so`) on Linux or a PE32+ DLL on Windows instead of an executable. Exported functions use the platform C ABI and plain names, take parameters only by value, and must return `void` or a numeric scalar (`i32`, `i64`, `u32`, `u64`, `f32`, `f64`). `bool`, `str`, and `buffer` parameters, `in`/`ref` parameters, exported `extern` declarations, duplicate export names, and `Args` built-ins are rejected. See [Shared libraries and exports](#shared-libraries-and-exports) and the [`engine/`](../engine/README.md) demo.
- **Unsafe code.** Calls to `extern` functions and to functions declared `unsafe` require an `unsafe { ... }` block or an `unsafe` function body. The standard window and OpenGL wrappers that accept raw handles are marked `unsafe`.

## Reusable libraries

The libraries are plain Nife source files under `lib/`. Pass them alongside your program when invoking `nifec`; they are not compiled into the compiler.

### Graphics

`lib/Graphics.nife` implements drawing in an owned top-down `buffer`. Each pixel is four bytes holding `0x00RRGGBB` in little-endian order, starting at byte zero. The last eight bytes of the canvas store width and height.

| Function | Notes |
| --- | --- |
| `Create(width, height) -> buffer` | Allocate a canvas. Invalid or overflowing dimensions return an empty canvas (`Width == 0`). |
| `Width(in canvas) -> i32`, `Height(in canvas) -> i32` | Canvas size from the trailer; `0` for an invalid canvas. |
| `GetPixel(in canvas, x, y) -> i32`, `SetPixel(ref canvas, x, y, color)` | Pixel access. Out-of-range positions are ignored or return `0`; color is masked to 24 bits. |
| `Clear(ref canvas, color)`, `FillRect(ref canvas, x, y, w, h, color)` | Clear or fill an axis-aligned rectangle with clipping. |
| `Line(ref canvas, x0, y0, x1, y1, color)` | Clipped straight line between two points. |
| `FillCircle(ref canvas, cx, cy, radius, color)` | Clipped filled circle. |
| `LoadBmp(str path) -> buffer` | Load a 24- or 32-bit uncompressed `BI_RGB` BMP. Returns an empty canvas on an invalid or truncated file. |
| `SaveBmp(in canvas, str path) -> bool` | Save as a top-down 32-bit BMP. Returns `false` for an empty canvas or I/O failure. |

`LoadBmp` accepts DIB header sizes 40, 52, 56, 108, and 124, both row orders, and padded rows. The declared file size must match the file. Input files and decoded canvases are each limited to 64 MiB, and alpha is ignored.

### Window

`lib/Window.nife` wraps SDL2 windows, renderers, textures, and events using opaque `u64` handles. It uses `Graphics.Width` and `Graphics.Height`, so include `Graphics.nife` as well.

| Function | Safe? | Notes |
| --- | --- | --- |
| `Open(title, in canvas, headless, ref window, ref renderer, ref texture) -> bool` | yes | Create the window, renderer, and streaming texture. `headless` selects SDL's dummy video driver. |
| `OpenVulkan(str title, i32 width, i32 height, ref u64 window) -> bool` | yes | Create an SDL2 window with `SDL_WINDOW_VULKAN`. Use the resulting window handle with `Vulkan.CreateWindow`. |
| `CloseVulkan(ref u64 window)` | no | Destroy a Vulkan window and call `SDL_Quit`; resets the handle to zero. |
| `Poll(ref event) -> i32` | yes | Drain SDL events into a buffer of at least 56 bytes. Returns a key code, `-1` on quit, or `0` when nothing else is queued. Drag-and-drop event strings are freed. |
| `Present(renderer, texture, in canvas, verify) -> bool` | no | Upload the canvas and present it. With `verify`, read the frame back and compare RGB pixels. |
| `Delay(u32 milliseconds)` | yes | Sleep through SDL. |
| `Close(ref window, ref renderer, ref texture)` | no | Destroy remaining resources and reset the handles to zero. |

### OpenGL

`lib/OpenGL.nife` wraps an SDL2 OpenGL context and fixed-function compatibility calls. It does not include `Window.nife`; programs that need both event polling and drawing pass both libraries.

| Function | Safe? | Notes |
| --- | --- | --- |
| `Open(title, width, height, hidden, ref window, ref context) -> bool` | yes | Create a hidden or visible SDL2 OpenGL window and context. |
| `Perspective(window, halfHeight, near, far) -> bool` | no | Set viewport and perspective projection for the window's drawable size. |
| `Clear(r, g, b)`, `Translate(x, y, z)`, `Rotate(angle, x, y, z)` | yes | Basic state and transform calls for the active context. |
| `Triangles()`, `Lines()`, `Color(r, g, b)`, `Vertex(x, y, z)`, `End()` | yes | Fixed-function drawing wrappers. |
| `ReadRGBA(window, x, y, width, height, ref pixels) -> bool` | no | Read pixels into a buffer after checking bounds. |
| `Present(window) -> bool` | no | Check GL errors and swap buffers. |
| `Close(ref window, ref context)` | no | Destroy the context and window and clear the handles. |

The `unsafe` functions must be called inside an `unsafe` block or another `unsafe` function. Handles must be valid; `Close` invalidates them, and using an invalid handle is undefined behavior.

### Vulkan

`lib/Vulkan.nife` is a self-contained Vulkan 1.0 renderer for triangle-list meshes. It wraps instance and device setup, `VK_KHR_swapchain`, depth buffering, SPIR-V shaders, a graphics pipeline with dynamic viewport/scissor state, vertex upload, command buffers, semaphores, and offscreen readback. Native calls are kept inside `unsafe` helpers; the public API validates its state buffer and returns `false` on failure.

The vertex layout is fixed at 36 bytes: `position` (`f32` × 3 at byte 0), `normal` (`f32` × 3 at byte 12), and `color` (`f32` × 3 at byte 24). Triangles are stored as a flat vertex list. The pipeline takes 128 bytes of push constants: `mvp` (`mat4` at byte 0) followed by `model` (`mat4` at byte 64), both column-major `f32`.

| Function | Notes |
| --- | --- |
| `CreateWindow(u64 window, i32 width, i32 height, in buffer vertices) -> buffer` | Create a swapchain renderer for a window from `Window.OpenVulkan`. Returns a state buffer, or an empty buffer (`Buffer.Length == 0`) on failure. |
| `CreateOffscreen(i32 width, i32 height, in buffer vertices) -> buffer` | Create a renderer with an `R8G8B8A8_UNORM` color image, depth image, and host-visible readback buffer. Returns a state buffer or an empty buffer. |
| `Width(in state) -> i32`, `Height(in state) -> i32` | Current render target size, including any swapchain extent adjustment. |
| `Frame(ref state, in buffer pushConstants) -> bool` | Upload a frame using the current pipeline. Swapchain mode acquires, renders, and presents; offscreen mode renders and copies to the readback buffer. |
| `ReadPixels(in state, ref buffer pixels) -> bool` | Offscreen mode only. Copy RGBA8 pixels into `pixels`, which must hold at least `width * height * 4` bytes. Call after `Frame`. |
| `Destroy(ref state)` | Wait for the device and destroy all renderer resources. This does not close the SDL window; call `Window.CloseVulkan` after it. Safe to call on an empty state. |

Matrix helpers write column-major `f32` data into buffers: `WriteIdentity`, `WritePerspective`, `WriteLookAt`, `WriteRotationX`, `WriteRotationY`, `WriteTranslation`, and `WriteMultiply`. Small scalar helpers `Sqrt`, `Sin`, `Cos`, and `Radians` are also included; `Sin`/`Cos` use a range-reduced polynomial.

The vertex shader and fragment shader sources are in `shaders/vulkan.vert` and `shaders/vulkan.frag`. Their SPIR-V words are embedded in `lib/Vulkan.nife`; `examples/vulkan_scene.nife` shows how to build the vertex buffer, animation matrices, interactive loop, and offscreen pixel verification.

## Shared libraries and exports

Compile shared libraries with `nifec --shared`. A shared library does not need `Main`; it needs at least one `export` function. Namespaces still work for internal helper functions, but exports always use the plain function name.

```nife
namespace Gameplay;
using std;

private i32 ClampId(i32 id) => id < 0 ? 0 : id;

export i32 EntityCount() => 12;

export f32 EntityX(i32 id, f32 time) {
    return (ClampId(id) as f32) + time;
}
```

```sh
./build/nifec --shared --target linux-x64 -o libgameplay.so engine/gameplay.nife
./build/nifec --shared --target windows-x64 -o gameplay.dll engine/gameplay.nife
```

An exported function's parameters must be passed by value and use `i32`, `i64`, `u32`, `u64`, `f32`, or `f64`; the return type must be `void` or one of those numeric scalars. Native `extern` functions cannot themselves be exported. Exports are called with the System V AMD64 ABI on Linux and the Windows x64 ABI on Windows, so C `cdecl` declarations, C# `[DllImport(..., CallingConvention = CallingConvention.Cdecl)]`, and Unity P/Invoke can call them directly. For example:

```csharp
using System.Runtime.InteropServices;

public static class Gameplay
{
    [DllImport("gameplay", CallingConvention = CallingConvention.Cdecl)]
    public static extern int EntityCount();

    [DllImport("gameplay", CallingConvention = CallingConvention.Cdecl)]
    public static extern float EntityX(int id, float time);
}
```

Shared libraries can still call `extern` functions; imports resolve through `GLOB_DAT` relocations on Linux and the IAT on Windows. Code generation is position-independent, so no separate PIC flag is needed. The ABI is currently scalar-only: there is no way to pass pointers, strings, buffers, structs, aggregates, or callbacks across an export. See [`engine/README.md`](../engine/README.md) for a complete host and [`tests/README.md`](../tests/README.md) for the shared-library tests.

## Native calls

Declare a native function with the Linux and Windows library filenames:

```nife
extern("libSDL2-2.0.so.0", "SDL2.dll") i32 SDL_Init(u32 flags);
```

Call it from `unsafe { ... }` or from an `unsafe` function. The compiler uses the System V AMD64 calling convention on Linux and the Windows x64 convention on Windows, including floating-point register arguments. A by-value `str` passes a NUL-terminated C string, `in` or `ref buffer` passes the data pointer without a length, and borrowed scalars pass pointers. Native declarations cannot use `bool`, return `str` or `buffer`, or take `ref str`.

**Verify the library and signature before calling it.** The compiler cannot check the native ABI, handle validity, buffer sizes, whether native code writes through a pointer passed as `in`, or whether it keeps a borrowed address after the call returns.

## Output formats

Linux programs without native imports are static ELF64 executables that make direct system calls and need no interpreter. Linux programs with explicit native imports use the glibc interpreter at `/lib64/ld-linux-x86-64.so.2`, load the named shared libraries, and enter through glibc startup so buffered library output is flushed on exit. Windows programs are PE32+ executables; the entry stub imports `ExitProcess` from `kernel32.dll`, along with any libraries named by native calls. The Vulkan example imports `libvulkan.so.1` or `vulkan-1.dll` and SDL2 in addition to the usual system libraries.

With `--shared`, Linux output is an `ET_DYN` ELF shared object with exported symbols in `.dynsym`, a SysV `.hash` table, `.dynstr`, eager `GLOB_DAT` relocations for native imports, and a writable `.got`/`.dynamic` segment; it has no interpreter and a non-executable stack. Windows shared output is a PE32+ DLL with `IMAGE_FILE_DLL`, an export directory (`.edata`) listing sorted export names and ordinals, a DllMain stub that returns `TRUE`, and the same import table and relocations layout as executables when native imports are present. Exported code is 16-byte aligned in `.text`.
