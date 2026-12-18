# Libraries and built-ins

Nife has a small set of compiler built-ins and three reusable libraries written in Nife itself. Add `using std;` to a file to call the built-ins by name. You can also write `std.Console.WriteLine(...)` without a `using` directive.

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
| `Buffer.ReadByte(in b, i)`, `Buffer.WriteByte(ref b, i, value)` | Read or write one byte. `b[i]` and `b[i] = value` are shorthand; writes keep the low 8 bits. |
| `Buffer.Read32(in b, i)`, `Buffer.Write32(ref b, i, value)` | Read or write a 32-bit value at byte offset `i`. |

Byte and 32-bit accesses are bounds-checked and exit with status `101` if the index is outside the buffer. The compiler cannot check lengths once a raw pointer has been passed to native code through `extern`, so keep native calls within the buffer.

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
- **Functions and namespaces.** Each program has one `public i32 Main()` or `public void Main()`. Functions may use block bodies or `=> expression;` bodies. Overloading is not supported. Each source file can declare one `namespace`; `private` functions are visible in the same namespace (even across files), while other namespaces need `public`.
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

## Native calls

Declare a native function with the Linux and Windows library filenames:

```nife
extern("libSDL2-2.0.so.0", "SDL2.dll") i32 SDL_Init(u32 flags);
```

Call it from `unsafe { ... }` or from an `unsafe` function. The compiler uses the System V AMD64 calling convention on Linux and the Windows x64 convention on Windows, including floating-point register arguments. A by-value `str` passes a NUL-terminated C string, `in` or `ref buffer` passes the data pointer without a length, and borrowed scalars pass pointers. Native declarations cannot use `bool`, return `str` or `buffer`, or take `ref str`.

**Verify the library and signature before calling it.** The compiler cannot check the native ABI, handle validity, buffer sizes, whether native code writes through a pointer passed as `in`, or whether it keeps a borrowed address after the call returns.

## Output formats

Linux programs without native imports are static ELF64 executables that make direct system calls and need no interpreter. Linux programs with explicit native imports use the glibc interpreter at `/lib64/ld-linux-x86-64.so.2`, load the named shared libraries, and enter through glibc startup so buffered library output is flushed on exit. Windows programs are PE32+ executables; the entry stub imports `ExitProcess` from `kernel32.dll`, along with any libraries named by native calls.
