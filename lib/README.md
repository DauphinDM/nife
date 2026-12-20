# Libraries and built-ins

Nife has a small set of compiler built-ins and 44 reusable libraries written in Nife itself. Add `using std;` to a file to call the built-ins by name. You can also write `std.Console.WriteLine(...)` without a `using` directive. Add `using Base64;` (and any other libraries the file calls) to load reusable modules from the toolchain.

## Built-ins

Lengths, byte offsets, counts, and integer arguments use `i32`.

### Arguments and strings

| Call | Behavior |
| --- | --- |
| `Args.Count()` | Number of arguments after the executable. |
| `Args.Get(index)` | Argument at a zero-based index, or `""` when out of range. |
| `Str.Length(s)` | Byte length of a string. Compile-time locals bound to string literals and immutable copies fold to an immediate; other values use page-safe SSE2 scanning. |
| `Str.ByteAt(s, index)` | Byte value at `index`; `s[index]` is shorthand. Constant index on a tracked immutable literal local folds to an immediate; other values use runtime bounds checking. |
| `Str.LastByte(s, start, end, byteA, byteB) -> i32`, `Str.LastNotByte(...) -> i32` | Last index in `[start, end)` equal to either low byte value (`LastByte`) or different from both (`LastNotByte`), else `-1`; invalid or reversed bounds return `-1` without reading. Validates bounds against `Str.Length` and scans backward in 16-byte SSE2 blocks with a scalar tail. |
| `Str.ToBuffer(s) -> buffer` | Copy all bytes of `s` into a new owned buffer without a NUL terminator, using 16-byte SSE2 blocks, 8-byte words, and a byte tail. Linear time. |
| `Str.StartsWith(s, prefix)`, `Str.EndsWith(s, suffix)` | Compare a byte prefix/suffix without copying either string. Uses page-safe SSE2 16-byte blocks with NUL-mask checks and a scalar byte fallback near page boundaries. |
| `Str.EqualIgnoreCase(a, b)` | Compare ASCII letters case-insensitively without copying either string; non-ASCII bytes must match exactly. |
| `Str.Find(s, part, offset) -> i32` | First byte index of `part` in `s` at or after `offset`, or `-1` when missing or `offset` is negative/out of range. An empty `part` returns a valid `offset`. Scans for the first pattern byte 16 bytes at a time with page-safe aligned SSE2 blocks before verifying the full pattern. |
| `Str.ParseI64(s, ref value) -> bool` | Parse an optional `+`/`-` followed by one or more ASCII decimal digits into `i64` without copying the string. Returns `false` and leaves `value` unchanged on empty/sign-only input, non-digits, or overflow outside `-2^63..2^63-1`. |
| `s == t`, `s != t` | Compare string contents. |

`str` values are immutable, NUL-terminated UTF-8. Literal NUL bytes are rejected. Lengths and indices are bytes, not characters. Windows arguments and paths are converted from UTF-16 to UTF-8.

### Buffers

| Call | Behavior |
| --- | --- |
| `Buffer.New(size)` | Allocate an owned zero-filled buffer, or exit with status `101` on a negative size or allocation failure. Dropped buffers return to a free list up to 64 KiB, plus two retained medium blocks (up to 528,368 bytes) and two large blocks (up to 2,101,232 bytes); every reused byte visible through the new length is zero-filled, best-fit selection and release use the shared lock in shared libraries. |
| `Buffer.NewUninitialized(size)` | Unsafe-only allocation for code that writes every visible byte before returning; outside an `unsafe` block/function the compiler reports `E0380`. Same ownership, length, failure (`101`) and cache behavior as `Buffer.New`, but skips zeroing reused memory; contents are unspecified until written (fresh OS pages may still read zero). |
| `Buffer.Length(in b)` | Length in bytes. |
| `Buffer.Pointer(in b)` | Return the data address as `u64`, for storing in native structs or passing through raw pointers. Keep the buffer alive while native code uses the address. |
| `Buffer.Find(in b, part, offset) -> i32` | First byte index of a `str` `part` in the buffer at or after `offset`, or `-1`; never copies the pattern. Uses 16-byte SSE2 first-byte scans within bounds with a scalar tail. |
| `Buffer.AsciiEnd(in b, offset) -> i32` | First index at or after `offset` whose byte is at least 128, or the buffer length when the rest is ASCII; `-1` for an invalid offset. Uses bounded 16-byte SSE2 blocks with a scalar tail and never reads past the buffer. |
| `Buffer.IsHex(in b, length) -> bool`, `Buffer.IsBase64(in b, length) -> bool` | Check whether the first `length` bytes are in the ASCII hexadecimal or standard Base64 alphabet (no padding); `false` for negative or oversized lengths. Shared bounded SSE2 range-mask loops with scalar tails. |
| `Buffer.Adler32(in b) -> u32` | Compute the standard Adler-32 checksum (modulus 65521) with a native SSE2 prefix/column accumulator and exact scalar tail. |
| `Buffer.Variance32(in b, ref result) -> bool` | Population variance of packed signed little-endian `i32` samples with the same compensated summation order as `Statistics.Variance`; returns `false` and leaves `result` unchanged for empty or misaligned buffers. |
| `Buffer.MinMax32(in b, ref minimum, ref maximum) -> bool`, `Buffer.Mean32(in b, ref result) -> bool` | Signed packed little-endian `i32` summary helpers for nonempty 4-byte-aligned buffers; return `false` and leave outputs unchanged for empty or misaligned buffers. `MinMax32` processes four lanes per SSE2 block with signed compare/select and a scalar tail; `Mean32` accumulates exact signed 64-bit lane sums with SSE2 sign-extension and divides once as `f64`. |
| `Buffer.SkipJsonSpace(in b, start, end) -> i32` | First index in `[start, end)` whose byte is not JSON whitespace (`0x20`, `0x09`, `0x0A`, `0x0D`), else `end`; `-1` without reading for invalid or reversed bounds. Scalar fast path and bounded 16-byte SSE2 all-space block skipping. |
| `Buffer.JsonStringEnd(in b, start, n) -> i32` | Given `b[start] == '"'` and valid `0 <= start < n <= Buffer.Length(b)`, returns index one past the closing quote of the JSON string, or `-1` for invalid bounds/missing opening quote/control bytes/truncated or malformed escapes/invalid UTF-8/unterminated input. Scans 16-byte SSE2 blocks within `n` and performs scalar escape and strict UTF-8 validation; never reads past `n`. |
| `Buffer.CsvCount(in row) -> i32`, `Buffer.CsvField(in row, index, ref dest) -> i32` | Native one-record CSV scanners returning field count or selected field bytes written; `-1` on malformed quote/LF/CR, missing field (Field), negative index (Field), field-count overflow or short destination. Preserve pair skipping for two short single-byte fields, quoted commas/newlines/doubled quotes, embedded NUL/high bytes and progressive writes up to capacity. |
| `Buffer.SkipSpace(in b, start, end) -> i32`, `Buffer.TrimEndSpace(in b, start, end) -> i32` | Text whitespace (bytes 9–13 and 32 only) scans: `SkipSpace` returns first non-whitespace index or `end`; `TrimEndSpace` returns one past last non-whitespace index or `start`; `-1` without reads for invalid/reversed/out-of-range bounds. Forward/backward bounded 16-byte SSE2 block scans with scalar tails; bytes >=128 and NUL are not whitespace. |
| `Buffer.Base64Encode(in data, ref result) -> bool`, `Buffer.HexEncode(in data, ref result) -> bool` | Native all-length encoders into a preallocated result buffer; return `false` without writes when result capacity is below required size, otherwise write exact standard Base64 (with `=` padding) or lowercase hex and return `true`. Stack maps/frames, volatile GPRs only, 64-bit capacity checks. |
| `Buffer.Base64Decode(in text, ref dest) -> i32`, `Buffer.HexDecode(in text, ref dest) -> i32` | Native all-length decoders matching library contracts exactly: Base64 `len==0` returns 0, rejects `len%4 != 0`, validates trailing padding/bits and prefix alphabet with `Buffer.IsBase64`; Hex rejects odd length and validates with `Buffer.IsHex`; both reject short destinations and return bytes decoded or `-1`, writing nothing before validation completes. |
| `Buffer.Compare(in a, in b) -> i32` | Lexicographic byte comparison returning `-1`, `0`, or `1`, comparing 16-byte SSE2 blocks while both buffers have at least 16 bytes left, then 8-byte words and bytes. |
| `Buffer.Copy(in source, start, ref dest, offset, count) -> bool` | Copy a byte range with 4x16-byte SSE2 unrolled blocks, an 8-byte word loop, and a byte tail. Returns `false` and leaves `dest` unchanged when either range is invalid; source and destination must not overlap. |
| `Buffer.Move(ref data, start, offset, count) -> bool` | Overlap-safe copy within one buffer, copying backward when `offset > start` with the same 4x16-byte/8-byte/byte loops. Returns `false` and leaves `data` unchanged when either range is invalid. |
| `Buffer.ReadByte(in b, i)`, `Buffer.WriteByte(ref b, i, value)` | Read or write one byte. `b[i]` and `b[i] = value` are shorthand; writes keep the low 8 bits. |
| `Buffer.Read32(in b, i)`, `Buffer.Write32(ref b, i, value)` | Read or write a 32-bit value at byte offset `i`. |

Byte and 32-bit accesses are bounds-checked and exit with status `101` if the index is outside the buffer, including negative and maximum integer offsets. Generated code shares one cold bounds-failure stub per function, so checked accesses in loops still test each access. The compiler cannot check lengths once a raw pointer has been passed to native code through `extern`, so keep native calls within the buffer.

### Bit reinterpreting

| Call | Behavior |
| --- | --- |
| `F32.Bits(value) -> u32`, `F32.FromBits(bits) -> f32` | Copy raw IEEE-754 single-precision bits between `f32` and `u32`; inlined in codegen with zero-extension to low 32 bits. |
| `F64.Bits(value) -> u64`, `F64.FromBits(bits) -> f64` | Copy raw IEEE-754 double-precision bits between `f64` and `u64`; inlined as identity in codegen. |
| `F64.Sqrt(value) -> f64`, `F64.Abs(value) -> f64` | Hardware double-precision square root (`sqrtsd`) and sign-bit clear; preserve IEEE edge/NaN behavior at the instruction level. `Math.Sqrt` adds legacy nonfinite handling and `Math.Abs` delegates to `F64.Abs`. |
| `U32.Bswap(value) -> u32`, `U64.Bswap(value) -> u64` | Byte-swap a 32/64-bit integer using the hardware `bswap` instruction (inline fast path and runtime helper). |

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

- **Bindings and scope.** Locals are immutable unless declared `mut` (`mut i32 count = 0;`). Parameters are immutable; use a `ref` parameter to change a scalar through a call. A local is visible until the end of its `{ ... }` block or control-flow body. Shadowing an enclosing local is an error, though sibling blocks can reuse a name; match binding patterns may shadow outer locals, parameters, and implicit method fields inside their arm (see below).
- **Numbers.** `i32`, `i64`, `u32`, `u64`, `f32`, and `f64` are distinct types. There are no implicit conversions. Use `value as i64` or `angle as f32`. Integer casts truncate or extend according to the source type. Float-to-integer casts truncate toward zero, clamp to the destination range, and turn NaN into zero. Floating-point literals default to `f64` when there is no expected type; integers default to `i32`.
- **Floating point.** Floats support decimal and exponent literals, unary `+` and `-`, `+`, `-`, `*`, `/`, `+=`, `-=`, `*=`, `/=`, and comparisons, including IEEE NaN behavior. Negative literals fold at compile time to sign-XOR immediates, dynamic negation uses a sign-bit toggle, and division by an exact normal power-of-two literal lowers to reciprocal multiplication with identical IEEE results; non-power divisors and edge cases remain exact. Integer-only operators such as `%`, bitwise operators, and shifts are rejected on floats.
- **Buffers and ownership.** A `buffer` variable owns its allocation. Assigning it to another owner in the same scope, or returning it, moves ownership; using it after a move is a compile error. Buffers cannot be reassigned or discarded as expression statements. They are released at scope exit, including on `return`, `break`, and `continue`.
- **Borrows.** Buffer parameters require `in` (read-only) or `ref` (mutable). Repeat the mode at the call site: `Buffer.Length(in data)` or `Update(ref data)`. A `ref` call needs a mutable local or a `ref` parameter. Borrows only last for the call, so a borrowed buffer cannot be returned or moved. Passing the same variable twice in one call is an error if either argument is `ref`.
- **Structs (M1 value structs, M2a internal by-value, M2b numeric-only C ABI, M3.1 methods/`this`).** Declare namespace-aware `public`/`private struct Name { public/private Type Field; ... }` with scalar numeric/bool/str, C-like enum (payload-free or payload-carrying), or nested struct fields (no buffer or array fields yet). Layout is deterministic C-like: bool 1, 32-bit types (including payload-free enum discriminants) 4, 64-bit types/str 8, payload enums use their computed aggregate size/alignment, nested recursively, offsets aligned and final size rounded to max field alignment; padding is zero-initialized. Construct positionally with `Point(1, 2)`, read/write fields (`p.X`, `r.Min.X`), copy structs by value, and mutate fields/whole values only through a mutable root (`mut` local or `ref` parameter). `in T` and `ref T` parameters pass addresses using existing borrow rules. Internal non-extern functions may also take and return structs by value: arguments are evaluated left-to-right and copied into the callee, by-value parameters are immutable, returns copy into a caller temporary, recursion and nested structs work, and `str` fields copy by pointer value (contents alias with no drop; assigning a different `str` to the source later does not change the copy). Aggregate calls/assignments invalidate bounds proofs, and aggregate locals/parameters are excluded from loop register placement, inlining, leaf/pure operands and rvalue member access (`Make().X` stays rejected). Across the C ABI boundary, only numeric-only structs are allowed: every transitive field must be `i32`, `u32`, `i64`, `u64`, `f32`, or `f64`, or a nested struct of those; `bool`, `str`, `buffer`, `enum`, `void`, unknown/error fields, empty structs, and recursive paths are rejected with the field path (`E0391`/`E0393` for exports, `E0385` for native declarations). Exported functions accept numeric-only structs by value only (`in`/`ref` still `E0392`); native `extern` functions accept them by value and as `in`/`ref` struct pointer parameters (no copy). Internal M2a functions still allow `bool` and `str` fields. Payload-free enum fields are 4-byte naturally aligned scalars and classify as `INTEGER` for System V and by total size on Windows; payload-enum fields make the containing struct a conservative memory-class aggregate internally (System V `MEMORY`, Windows by-reference/sret). A C-boundary struct's layout must match the C declaration exactly; current layout is natural alignment with maximum alignment 8, and C structs containing pointers, `bool`, `str`, or enum equivalents are not accepted.
- **Struct methods and `this` (M3.1).** Declare instance methods inside a struct next to its fields: optional `public`/`private` (default private), optional `mut`, return type, method name, explicit parameters, then a block body or `=> expression;`. There is no receiver parameter in the signature; a hidden first `this` parameter is passed as an `in` pointer for read-only methods and a `ref` pointer for `mut` methods. Methods support recursion and mutual calls, by-value struct arguments/returns, enum-typed (including payload-enum) parameters/returns/fields/values, `str` fields, ownership/buffer parameters, and follow the same namespace visibility rules as functions/fields. `this.X`, whole-receiver use, and bare implicit field names (`X`) work inside methods (locals/parameters shadow fields); nested-field receivers such as `r.Min.GetX()` and `this.Min.GetX()` are lvalues. A `mut` method requires a mutable root (`mut` local, `ref` parameter, or mutable receiver), read-only methods work on immutable roots, and rvalue receivers (`Make().GetX()`) are rejected (`E0406`); explicit `ref p.X`/`in p.X` calls stay rejected (`E0361`), use the method syntax for field receivers. Method names may not collide with fields or other methods (`E0402`), and methods cannot be `export`, `extern`, `static`, or `unsafe` (`E0408`). Methods have internal link names (`Namespace.Owner$Method`), are excluded from free-function lookup, entry-point selection, exports, and inlining, and are not callable from C. Diagnostics include `E0401`–`E0408` plus existing arity/mode/borrow codes (`E0331`, `E0360`–`E0363`). Struct equality, struct casts, struct ternaries, discards, indexing, recursive/empty structs, and buffer fields remain rejected (see `tests/compile_fail/struct_*` and `method_*`); payload-free enum `==`/`!=` and enum ternaries are supported by M3.2, while payload-enum equality/ternary are rejected. Struct locals and by-value parameters use `ceil(size/8)` frame cells; copies are unrolled exact-width 1–8-byte moves.
- **C-like enums and statement `match` (M3.2).** Declare `public|private? enum Name { Variant (, Variant)* ,? }`. Each payload-free variant is an identifier with an optional explicit `[-]i32` discriminant (`= -1`); otherwise values start at 0 and increment by 1. Empty enums, duplicate variant names, duplicate discriminant values, non-integer or out-of-range discriminants, and enum names colliding with a struct, function, builtin, or enum are errors (`E0410`–`E0414`). Payload-free enums are nominal 32-bit values with size 4 and alignment 4: no implicit integer/enum conversion, ordering, arithmetic, casts, or direct constructor call (`Color(0)` reports `E0416`), and a bare enum type name is not a value (`E0416`). Enum constants use `Color.Red`, qualified `Namespace.Color.Red`, or a `using`-imported name and follow namespace visibility/privacy (`E0413`, ambiguity `E0332`) and unknown-variant diagnostics (`E0412`). Same-type `==`/`!=` and ternary expressions are supported. Enum-typed locals, parameters, returns, struct fields, and `in`/`ref` enum values are supported; payload-free enum fields lay out as 4-byte naturally aligned scalars and classify as 4-byte `INTEGER` for System V and by total size on Windows. Existing structs without enum fields keep identical layout and ABI. C-like enums are Nife-only: export parameter/return enums and enum-containing structs are rejected (`E0393`/`E0391`), native `extern` enum signatures and enum-containing structs are rejected (`E0385`), and enums are not added to the numeric-only allowlist. `match (expr) { Pattern (, Pattern)* => stmt, else => stmt }` is an exhaustive statement over an enum scrutinee; an arm body is a normal statement ending in `;` or a block written `=> { ... }`, `else` is optional but must be unique and last, and multiple comma-separated unit-variant patterns may share an arm. There is no fallthrough: after an arm runs, control leaves the match. Each arm has its own scope, arm-local owners drop at arm exit and on `return`/`break`/`continue`, and `break`/`continue` still target an enclosing `while`. `alwaysReturns` recognizes a match only when coverage is exhaustive and every arm always returns. Invalid patterns, duplicate or post-`else` patterns, non-exhaustive matches, and misplaced `else` report `E0420`–`E0424`; payload declaration, binding, and match-expression forms are covered below. Methods may consume, mutate, and return enum values and enum-typed struct fields.
- **Payload enums, binding patterns, and match expressions (M3.3).** An enum with at least one payload variant (`Variant(Type, ...)`) is a nominal aggregate; payload-free enums keep the 4-byte scalar rules above. Payload fields may be numeric types, `bool`, `str`, payload-free enums, structs, or nested payload enums. Empty payload lists `()`, `void`, `buffer`, and other disallowed payload fields report `E0426`; layout cycles involving a payload enum report `E0428` (struct-only cycles remain `E0317`), and layout overflow reports `E0427`. Layout places the `i32` tag at offset 0, pads to the maximum payload field alignment, stores the selected variant's fields in a naturally aligned union, and rounds the total size to the maximum of 4 and payload alignment; construction zeroes unused bytes, including padding. Construct payload variants positionally by value with `Enum.Variant(args...)`; wrong argument count reports `E0429`, wrong argument type `E0310`, and `in`/`ref` argument modes `E0360`. A unit variant is written `Enum.Variant`; for a payload enum it is an aggregate value with zeroed payload bytes. Direct calls to an enum type still report `E0416`. Payload-enum equality/inequality (`E0313`), ordering/arithmetic (`E0311`), casts (`E0315`), ternaries (`E0337`), and member/method access (`E0412`) are rejected. Binding patterns `Variant(name, ...)` copy payload fields by value into immutable arm-local bindings. A binding pattern must be the only pattern in its arm (`E0430`), binding names must be unique within the pattern (`E0430`), and payload/unit shape or binding count must match (`E0429`). Wildcard `_`, nested/destructuring, typed, and `mut`/`in`/`ref` bindings are rejected (`E0431`). Bindings shadow outer locals, parameters, and implicit method fields inside the arm, can be read or passed with `in`, cannot be assigned (`E0320`) or borrowed with `ref` (`E0362`), and do not escape the arm. Match expressions use `match (scrutinee) { Pattern => Expr, ... }` with comma-separated arm expressions and an optional trailing comma; `else` remains optional, unique, and last. All arms must have one common type; allowed results are scalars, `bool`, `str`, structs, and payload enums, while `void` and `buffer` results report `E0432`. Expression arms must be expressions: block bodies and `return`, `break`, or `continue` arms report `E0433`. Exhaustiveness, duplicate-pattern, and `else` rules match statement matches; the scrutinee is evaluated once, nested match expressions are allowed, and aggregate results use a result temporary (ternary expressions still reject aggregates with `E0337`). Match guards written with `if` are deferred and report `E0434`. Internally, payload enums and structs containing them are always memory-class aggregates — System V `MEMORY`/stack/sret and Windows by-reference temporaries/sret — while scalar-enum fields keep `INTEGER` classification. Payload enums and structs containing them remain Nife-only and rejected at the C ABI boundary (`E0385`/`E0391`/`E0393`). Methods on enums, enum C interop, and nested/wildcard/modified binding forms remain unsupported; `impl` and `interface` remain rejected (`E0210`).
- **Functions and namespaces.** Each program has one `public i32 Main()` or `public void Main()` unless it is compiled with `--shared`. Functions may use block bodies or `=> expression;` bodies. Overloading is not supported. Each source file can declare one `namespace`; `private` functions are visible in the same namespace (even across files), while other namespaces need `public`. Add `export` to a function to expose it from a shared library.
- **Shared libraries.** `nifec --shared` emits an ELF shared object (`.so`) on Linux or a PE32+ DLL on Windows instead of an executable. Exported functions use the platform C ABI and plain names, take parameters only by value, and must return `void`, a numeric scalar (`i32`, `i64`, `u32`, `u64`, `f32`, `f64`), or a numeric-only struct (transitively only numeric fields or nested numeric-only structs). `bool`, `str`, `buffer`, and enum parameters/returns, non-numeric struct parameters/returns (including enum fields), struct `in`/`ref` parameters (`E0392`), exported `extern` declarations, duplicate export names, and `Args` built-ins are rejected (`E0391`/`E0393` for enum/struct export signatures, `E0385` for native declarations). See [Shared libraries and exports](#shared-libraries-and-exports) and the [`engine/`](../engine/README.md) demo.
- **Unsafe code.** Calls to `extern` functions and to functions declared `unsafe` require an `unsafe { ... }` block or an `unsafe` function body. The standard window and OpenGL wrappers that accept raw handles are marked `unsafe`.

## Reusable libraries

The libraries are plain Nife source files under `lib/`. A complete toolchain installs them with the compiler, and `nifec` finds `using` imports automatically. `nifec --list-libs` prints the sorted module names. For example:

```nife
using std;
using Json;
using Base64;

public i32 Main() {
    buffer text = Str.ToBuffer(Args.Get(0));
    if (!Json.IsValidBytes(in text)) { return 1; }
    buffer encoded = Base64.Encode(in text);
    return Console.WriteBytes(in encoded, Buffer.Length(in encoded)) ? 0 : 2;
}
```

```sh
./build/nifec --target linux-x64 -o inspect inspect.nife
# Or use an explicit source directory (including with a compiler outside the repo):
./build/nifec --lib-dir lib --target windows-x64 -o inspect.exe inspect.nife
# Load a module explicitly, even without a using directive:
./build/nifec --lib Base64 --target linux-x64 -o inspect inspect.nife
```

Libraries have no hidden Nife library dependencies beyond those listed here. `Window` requires `Graphics`; `Image` and `Ppm` require `Graphics`; `Json` requires `Utf8`; `Vector` and `Quaternion` require `Math`. `WebFrame` has no Nife library dependencies but loads its staged native helper (`libnifeweb.so` or `nifeweb.dll`). The compiler loads these dependencies transitively. If you pass library sources explicitly, namespaces already supplied are not loaded again from the toolchain. `--lib-dir DIR` replaces that toolchain directory for both listing and compilation. Without `--lib-dir`, the compiler checks next to itself (`share/nife/lib`), the build tree layout used by CMake, and the Windows default-version layout `root\share\nife\lib` or `root\<version>\share\nife\lib`.

The catalog is in [`lib/catalog.json`](catalog.json). Libraries where an operation fails return `false`, an empty buffer, or a negative count as noted below. In `buffer` layouts, multi-byte integers are little-endian unless specified. Several libraries reserve metadata at the start of a buffer; treat their data as opaque and operate through the functions.

### Utilities for strings and files

Most new libraries accept `in buffer` data as well as `str`. Use `Str.ToBuffer(text)` to copy a string once when processing it repeatedly. The text functions are byte-oriented: a buffer index is a byte offset, not a Unicode character index. All buffer reads and writes are bounded by the buffer length.

| Module | Public operations |
| --- | --- |
| `Ascii` | `IsAscii`, `IsControl`, `IsPrintable`, `IsSpace`, `IsDigit`, `IsLower`, `IsUpper`, `IsLetter`, `IsAlphaNumeric`, `IsHexDigit` classify an `i32` code unit. `ToLower`/`ToUpper` change ASCII letters; `EqualsIgnoreCase(str, str)` compares ASCII case-insensitively via zero-copy, page-safe SSE2 `Str.EqualIgnoreCase` (non-ASCII and punctuation bytes must match exactly). |
| `Utf8` | `Width(scalar)` returns 1–4 code units or `-1` for invalid scalars. `Decode(in data, offset, ref scalar)` returns bytes consumed or `-1`; it rejects overlong forms, surrogates and values above U+10FFFF. `Encode(ref data, offset, scalar)` writes at the offset and returns bytes written or `-1`. `Count(in data)` returns code points or `-1`; `Validate(in data)` is its boolean form. Both `Count` and `Validate` skip ASCII runs with bounded `Buffer.AsciiEnd` SSE2 scans before decoding non-ASCII scalar code points. |
| `Text` | `StartsWith`/`EndsWith`, `Find(in buffer, part, offset) -> i32` (first byte index or `-1`, via zero-copy `Buffer.Find`), `IndexOf(str, str)` (via `Str.Find`), `Trim(in buffer) -> buffer` (trims spaces and tab/line-break whitespace), and `Replace(in buffer, part, replacement, ref output) -> i32` (non-overlapping replacements; bytes written or `-1` for an empty part or short output). `Trim` delegates leading/trailing edges to native bounded SSE2 `Buffer.SkipSpace`/`Buffer.TrimEndSpace` (ASCII 9–13 and 32 only), then copies the middle with `Buffer.Copy`. `Replace` scans with zero-copy `Buffer.Find`, and copied ranges use 16-byte SSE2 `Buffer.Copy`. |
| `Numbers` | `ParseI64(str, ref i64)` (delegating to allocation-free `Str.ParseI64`) and `ParseI32(str, ref i32)` accept an optional `+`/`-` and ASCII digits, check the destination range, and leave the output unchanged on failure. `FormatI64`/`FormatI32` write decimal digits at an offset without a terminator and return bytes written or `-1`; digit count comes from a power-of-ten threshold tree and emission computes `remaining / 100` once per two digits with exact `tens = (r * 205) >> 11` and `ones = r - tens * 10`. |
| `Path` | Syntactic path helpers without filesystem access: `IsSeparator`, `HasDrive` (`C:`), `IsAbsolute`, `FileNameStart`, `DirectoryLength`, and `ExtensionStart` (`-1` if none). Both `/` and `\` count as separators; the offsets are byte positions. Functions use one `Str.Length` plus direct indexed bytes and bounded reverse `Str.LastByte`/`Str.LastNotByte` scans without allocating or copying buffers. |
| `Glob` | `Matches(pattern, text) -> bool` and `MatchesBytes(in pattern, in text) -> bool`: case-sensitive byte wildcard match with `*` and `?`, using an iterative matcher with no recursive backtracking. `MatchesBytes` accepts buffers directly and avoids per-call string copies. |

### Math, random numbers and animation

| Module | Public operations |
| --- | --- |
| `Math` | `Pi`, `Abs(f64)`, `Clamp(x, low, high)`, `Lerp(a, b, t)`, `Sqrt(f64)`, `Sin(f64 radians)`, `Cos(f64 radians)`. `Abs` clears the sign bit via hardware `F64.Abs`. `Sqrt` is a pure inlineable ternary: NaNs (including signaling NaN bits) pass through unchanged, otherwise hardware `sqrtsd` produces exact positive finite/subnormal/±0/+Inf results and the canonical indefinite NaN for negative operands. Nonfinite or inverted clamp bounds return NaN where noted; `Lerp` avoids losing the midpoint for opposite large signs but does not clamp `t`. |
| `Random` | Deterministic SplitMix64: `Next(ref u64 state)` advances the state and returns the next raw `u64`; `Unit(ref state)` returns `[0, 1)`; `Range(ref state, low, high, ref i32 value)` returns a uniform integer in `[low, high)` and `false` when `low >= high` (state unchanged). Used for simulation, not cryptography. |
| `Statistics` | Operate on a nonempty packed little-endian `i32` buffer whose length is a multiple of 4: `MinMax(in data, ref i32 min, ref i32 max)`, `Mean(in data, ref f64)`, and population `Variance(in data, ref f64)`. Return `false` and leave outputs unchanged for an empty or misaligned buffer; `MinMax`/`Mean`/`Variance` delegate to native SSE2 `Buffer.MinMax32`, `Buffer.Mean32`, and ordered compensated `Buffer.Variance32` preserving exact results and sum order. |
| `Noise` | `Value2D(seed, x, y) -> f64` interpolates a seeded 2D lattice value in `[0, 1]`; `Fbm2D(seed, x, y, octaves) -> f64` combines 1–24 octaves, normalized. Nonfinite or out-of-range inputs return NaN. Both are deterministic and continuous across integer lattice cells. `Value2D` inlines floor/smooth interpolation and shares corner coordinate multiplications across the four lattice hashes. |
| `Easing` | Clamp the input to `[0, 1]` and evaluate `SmoothStep`, `InCubic`, `OutCubic`, `InOutCubic`, or `OutBounce` with `f64`. Nonfinite inputs propagate NaN. |

### Geometry and collision

Vector and quaternion operations take and return scalar components rather than structs. Angles are radians; points use `f32`.

| Module | Public operations |
| --- | --- |
| `Vector` | `Dot`, `Cross` (three `ref f32` outputs), `Length`, `Distance`, `Normalize` (returns `false` for zero or nonfinite length and leaves outputs unchanged), and `Lerp`. |
| `Quaternion` | Buffers store 16 bytes of four `f32` components `x, y, z, w` at offsets 0, 4, 8, 12. `Set`, `Identity`, `AxisAngle` (axis and radians), `Normalize`, `Conjugate`, `Multiply(out, left, right)`, and `Rotate(in q, vx, vy, vz, ref rx, ref ry, ref rz)`. Invalid lengths, zero axes, or nonfinite inputs or results return `false` without writing scalar outputs. |
| `Matrix` | Buffers store a 64-byte column-major `4×4` `f32` matrix. `Identity`, `Translation`, `Scale`, `Rotation(out, in quaternion)`, `Frustum(out, nearWidth, nearHeight, nearPlane, farPlane)` (Vulkan-style `0..1` depth, inverted Y), `Multiply(out, left, right)`, and `TransformPoint(in m, x, y, z, ref rx, ref ry, ref rz)` (divides by `w`; fails when `w == 0`). Outputs and matrix operands require at least 64 bytes; quaternion operands require 16 bytes. |
| `Geometry` | 2D predicates and queries: `Orient`, `InTriangle` (rejects degenerate triangles; includes boundaries), `ClosestOnSegment` (returns the interpolated parameter `t` in `[0, 1]`), and `SegmentsIntersect` (including endpoints and collinear overlaps). Exact `f32` comparisons are used. |
| `Collision` | Bounds are `(x, y, width, height)` rectangles or center/radius circles: `Circles`, `Boxes` (touching counts), `CircleBox`, `RayBox` (first nonnegative hit parameter in `ref time`), and `SweepBox` (first contact parameter in `[0, 1]` for a moving box; touching at time 0 counts). Negative sizes/radii and zero-length rays return `false`. |

### Binary data and codecs

| Module | Public operations |
| --- | --- |
| `Bytes` | `FromString(str) -> buffer` copies the exact UTF-8 bytes without a terminator. `Copy(in source, start, ref dest, offset, count)`, overlap-safe `Move(ref data, start, offset, count)` (both delegating to 16-byte SSE2 `Buffer.Copy`/`Buffer.Move` and leaving data unchanged on invalid ranges), `Slice(in source, start, count) -> buffer` (empty on invalid range), and `Compare(in left, in right) -> i32` (`-1`, `0`, or `1`, delegating to SSE2 `Buffer.Compare`). |
| `Endian` | `TryRead16`/`TryRead32`/`TryRead64(in data, offset, bool littleEndian, ref value)` read unsigned integers with inline bounds checks; `Write16`/`Write32`/`Write64` write them. 32- and 64-bit accesses use packed buffer loads/stores and hardware `bswap`/`U32.Bswap`/`U64.Bswap` for big-endian order. Invalid offsets or an out-of-range 16-bit value return `false` without writing. |
| `Hex` | `Encode(in data) -> buffer` writes lowercase hexadecimal. Payloads under 32 bytes use direct nibble branches; larger payloads delegate to native `Buffer.HexEncode` (stack 16-entry map, two 32-bit stores per 4 bytes). `TryDecode(in text, ref dest) -> i32` accepts upper or lower case, requires an even number of digits, returns bytes decoded or `-1` (validated first with `Buffer.IsHex` before writing). Inputs up to 64 characters decode with direct arithmetic; longer inputs delegate to native `Buffer.HexDecode` with stack map, validation before writes and scalar pair tails. |
| `Base64` | RFC 4648 standard alphabet with mandatory `=` padding, no whitespace or URL-safe variant. `Encode(in data) -> buffer`: payloads up to 45 bytes use inline ASCII arithmetic; larger payloads delegate to native `Buffer.Base64Encode` (stack 64-byte map, exact padding, 64-bit capacity check, false unchanged on short result). `TryDecode(in text, ref dest) -> i32` returns bytes decoded or `-1` for invalid length, noncanonical padding bits, invalid characters or short output. Empty input decodes to 0 bytes. Prefixes are validated with `Buffer.IsBase64`; inputs up to 64 characters use inline arithmetic validation/decode, while longer inputs delegate to native `Buffer.Base64Decode` with full validation order, stack 256-byte map, padding-bit checks and no write on failure. |
| `Checksum` | `Crc32(in data) -> u32` (IEEE/reflected polynomial `0xEDB88320`; buffers of at least 1024 bytes build eight 256-entry 32-bit lookup tables per call and process eight bytes per loop with eight table XORs, then a byte-table tail, while shorter inputs use the bitwise loop) and `Adler32(in data) -> u32` (modulus 65521; delegates to native SSE2 `Buffer.Adler32`, accumulating 16-byte blocks in prefix and weighted-column vectors with deferred reduction and a scalar byte tail). |

### Collections

Collections use packed `i32` buffers. `Create` returns an empty buffer for an invalid capacity; `Count`/`Capacity` return `-1`/`0` for malformed metadata. Mutating methods return `false` on full, empty, invalid or out-of-range operations and leave data unchanged.

| Module | Public operations and layout |
| --- | --- |
| `IntList` | Fixed-capacity indexed list: `Create(capacity)`, `Capacity`, `Count`, `Get`, `Set`, `Add`, `RemoveAt` (shifts the tail down with SSE2 `Buffer.Move`). The last `i32` slot stores the count; `Add` and `RemoveAt` validate the header size and count inline. |
| `IntMap` | Fixed-capacity integer-to-integer hash map with linear probing, tombstones and key reuse: `Create(capacity)`, `Capacity`, `Count`, `Put`, `Get`, `Remove`. Keys and values are `i32`; linear probes increment and wrap at capacity instead of taking a modulo per step, and `Put`/`Get`/`Remove` validate payload size and count inline. |
| `BitSet` | Fixed number of bits: `Create(bits)`, `Capacity`, `Get`, `Set`, `Count` (number of set bits). |
| `Queue` | Fixed-capacity FIFO: `Create(capacity)`, `Capacity`, `Count`, `Enqueue`, `Peek`, `Dequeue`. Enqueue and Dequeue use single-add wrap arithmetic for the head/tail indices instead of modulo division; all three operations validate header size, head, and count inline. |
| `Heap` | Fixed-capacity min-heap: `Create(capacity)`, `Capacity`, `Count`, `Push`, `Peek`, `Pop`. Smaller integers are popped first; `Push`/`Peek`/`Pop` validate header size and count inline, and `Pop` sifting reads both children once and reuses the smaller value. |
| `Sort` | `Ascending(ref buffer data, i32 count) -> bool` sorts the packed `i32` values in place: counts under 32 use insertion sort; larger counts use three-pass 11-bit LSD radix sort with a signed-key bias, histogram buffer, temporary packed buffer, and SSE2 `Buffer.Copy` back to the input, falling back to heap sort near the maximum count. Trailing bytes past `count` are preserved. `BinarySearch(in data, i32 count, value) -> i32` returns a matching index in a sorted range or `-1`; invalid counts return `false`/`-1`. |
| `Arena` | Fixed-capacity checkpoint arena over one owned `buffer` slab with a 16-byte header: `Create(capacity) -> buffer` (valid capacities `0..2147483631`; invalid returns an empty slab), `Capacity(in arena) -> i32`, `Used(in arena) -> i32`, `Alloc(ref arena, size, alignment) -> i32`, `AllocZeroed(ref arena, size, alignment) -> i32`, `Mark(in arena) -> i32`, `ResetTo(ref arena, mark) -> bool`, and `Reset(ref arena) -> bool`. Allocation aligns to a positive power-of-two alignment, returns an absolute slab byte offset or `-1` without changing state on invalid arguments, overflow, malformed slab, or exhaustion; `Reset`/`ResetTo` never zero bytes, while `AllocZeroed` clears its returned range. Reset marks are LIFO and must be in `[16, cursor]`. Separate arenas are independent, one arena needs external synchronization across threads, offsets are not lifetime-checked, and native pointers/offsets are valid only until reset or owner drop. Published as an ergonomics library: the frame benchmark is slower than per-block `Buffer.New`/`Buffer.Drop` on this compiler, so it is not a performance win. |

### Data formats

JSON, CSV, INI and URL functions accept `str` or exact byte buffers; line and field processing is byte-oriented.

| Module | Public operations |
| --- | --- |
| `Json` | `IsValid(str)` / `IsValidBytes(in buffer)` validate JSON syntax and UTF-8, rejecting trailing data and container nesting deeper than 64; all whitespace skipping delegates to bounded native SSE2 `Buffer.SkipJsonSpace` (space, tab, LF, CR only; 16-byte all-space block skipping within the validated range) with compact lookahead fast paths that avoid helper calls when the next byte is already a required token/delimiter; `StringEnd` delegates to native SSE2 `Buffer.JsonStringEnd` (16-byte blocks within `n`, scalar escape and strict UTF-8 handling); `NumberEnd` skips 4-byte plain-ASCII digit words in integer/fraction/exponent runs before scalar tails. `Quote(str, ref dest)` / `QuoteBytes(in text, ref dest)` write a quoted JSON string (escaping control characters) and return bytes written or `-1`; invalid UTF-8 or short output fails. `TryGet(in source, key, ref offset, ref length) -> bool` finds the first top-level object member with a matching decoded key (including `\u` escapes and UTF-8) and returns the raw value's byte range. It validates the whole document and leaves outputs unchanged on `false`. `TryGetBytes(in source, in key, ...)` takes a prebuilt key buffer but still validates the source and leaves outputs unchanged on `false`. `TryGetValidBytes(in source, in key, ...)` skips whole-document validation and key copying for callers that already validated the source with `IsValidBytes`, matching the same keys and leaving outputs unchanged on `false`. Escaped surrogate pairs in keys are decoded; validation checks `\uXXXX` syntax without rejecting lone escaped surrogates. Lookup validates and matches each key in one pass (4-byte plain-ASCII key words while still matching, scalar escape/surrogate/UTF-8 decoding, and it always validates the remainder of malformed nonmatching keys before returning `false`). Inside arrays/objects and lookup member values, `true`, `false`, and `null` literals are matched inline with 32-bit word reads, single-digit/simple numbers advance without a recursive value call, extended numbers call `NumberEnd` directly, and string values call `Buffer.JsonStringEnd` directly; nested arrays/objects recurse through `Value` with incremented depth. |
| `Csv` | `Count(str)` / `CountBytes(in row)` and `Field(str, index, ref dest)` / `FieldBytes(in row, index, ref dest)`. One record per call (no line terminator); quotes may contain commas, newlines and doubled quotes. Count returns number of fields or `-1` (CountBytes scans without allocating a destination); Field returns bytes written or `-1` for invalid input, missing field or short output. Delegates to native `Buffer.CsvCount`/`Buffer.CsvField`: pairs of short single-byte fields load one 32-bit word per pair and skip two commas, quoted/unquoted scanning preserves embedded high/NUL/newline bytes, doubled quotes emit one quote, malformed quotes/LF/CR return `-1`, and selected-field bytes copy progressively with capacity checks. |
| `Ini` | `Get(str, section, key, ref dest) -> i32` and `GetBytes(in text, section, key, ref dest) -> i32`. Section and key names are case-sensitive; `""` is the global section. Whole-line `#`/`;` comments, surrounding spaces/tabs, and `key = value` are supported. Returns value bytes or `-1` for malformed input, a missing key, or short output; line ends are found with 4-byte SWAR `\n`/`\r` checks and trim/section/key scans are inline, and values are copied with `Buffer.Copy`. |
| `Url` | `Encode`/`EncodeBytes(in text, ref dest) -> i32` percent-encode every byte except RFC 3986 unreserved `A-Z a-z 0-9 - . _ ~`; `Decode`/`DecodeBytes` decode `%XX`, leave `+` literal, and accept arbitrary decoded bytes. Encode/decode return bytes or `-1` on malformed escapes or short output; hex digit emission and validation use inline nibble arithmetic. |
| `DateTime` | Proleptic Gregorian dates `0001-01-01` through `9999-12-31`: `IsLeapYear`, `DaysInMonth`, `IsValid`, `ToEpochDay(year, month, day, ref result)` and `FromEpochDay(days, ref year, ref month, ref day)`. Both conversions use [Howard Hinnant’s civil-date formulas](https://howardhinnant.github.io/date_algorithms.html) with `1970-01-01` as day 0. Invalid dates or epoch days outside `-719162..2932896` return `false` without changing any `ref` output. |
| `VarInt` | Unsigned canonical LEB128 up to ten bytes: `Size(u64) -> i32` (1–10-byte threshold tree), `Write(ref dest, offset, value) -> i32` (bytes written or `-1`), and `TryRead(in data, offset, ref u64 value) -> i32` (bytes consumed, next offset, or `-1` on truncation, overflow or overlong encodings). |

### Graphics and media

`Graphics`, `Window`, `WebFrame`, `OpenGL`, and `Vulkan` are installed modules too; their APIs and dependencies are documented in the [Graphics](#graphics), [Window](#window), [WebFrame](#webframe), [OpenGL](#opengl), and [Vulkan](#vulkan) sections below. The media modules share `Graphics` canvases (`0x00RRGGBB` per pixel) and raw 16-bit mono PCM buffers.

| Module | Public operations |
| --- | --- |
| `Color` | Packed `0xRRGGBB` helpers: `Rgb(r, g, b)` clamps each channel to 0–255; `Red`/`Green`/`Blue` extract channels; `Gray(rgb)` uses integer luminance `(299R + 587G + 114B + 500) / 1000`; `Blend(background, foreground, alpha)` mixes channels with `alpha` clamped to 0–255; it inlines channel extraction, clamped alpha, and the `+127/255` rounded blend without helper calls. |
| `Image` | Requires `Graphics`. `Crop(in canvas, x, y, width, height) -> buffer` copies each row of an in-bounds crop with SSE2 `Buffer.Copy`; `Resize(in canvas, width, height) -> buffer` performs nearest-neighbor resampling with exact quotient/remainder steps, using an i32 byte-stride fast path when both row and column remainders are zero and the general accumulator loop otherwise; `FlipHorizontal(ref canvas) -> bool` swaps two pixel pairs per loop and handles the remaining pair. Invalid ranges or sizes return an empty canvas; `FlipHorizontal` returns `false` for an empty canvas. |
| `Ppm` | Requires `Graphics`. `Encode(in canvas) -> buffer` and `Decode(in data) -> buffer` are binary PPM `P6`, 8-bit RGB, maxval 255; 4-pixel loops pack/unpack 16 canvas bytes and 12 PPM bytes with 32-bit reads/writes, followed by scalar pixel and byte tails. `Save(in canvas, str path)` and `Load(str path)` read/write files. Headers may include whitespace and `#` comments; `Load` grows its header read buffer up to the 64 MiB file limit. Invalid headers, unsupported dimensions, truncated files and files over 64 MiB fail with an empty canvas or `false`. |
| `Audio` | Raw mono signed 16-bit little-endian PCM: `SampleCount(in pcm)` (`0` for an odd byte count), `GetSample`/`SetSample` (bounded; writes clamp to `-32768..32767`), `Square(sampleRate, frequency, samples, amplitude) -> buffer` (valid rates/frequencies, up to 32M samples, amplitude 0–32767; writes two samples per 32-bit word and compares phase against `(sampleRate + 1) / 2` for the half-period sign), `Volume(ref pcm, i32 percent)` (returns `false` for negative percent, empty audio, or an odd byte count; `100` returns `true` unchanged; percents under 100 use a direct i32 `sample * percent / 100` packed-word loop with arithmetic-shift i16 sign extension and no 64-bit scaling or clamping, while percents above 100 use saturating split multiply/divide and clamping; processes two samples per 32-bit read/write with an odd-sample tail), and `Mix(ref pcm, in other)` (equal lengths, arithmetic-shift i16 sign extension, two samples per 32-bit read/write with tail, saturating sum). |
| `Wav` | `Encode(in pcm, sampleRate) -> buffer` writes a 44-byte-header mono 16-bit PCM WAV at any valid sample rate; `Decode(in data, ref sampleRate) -> buffer` returns the raw PCM and sample rate, accepting standard `fmt ` and `data` chunks plus padded metadata chunks. Invalid headers, formats or truncated data return an empty buffer and set `sampleRate` to `0`. PCM payload copies use 16-byte SSE2 `Buffer.Copy`; output buffers use internal uninitialized allocation after proving every byte is written. |

### Graphics

`lib/Graphics.nife` implements drawing in an owned top-down `buffer`. Each pixel is four bytes holding `0x00RRGGBB` in little-endian order, starting at byte zero. The last eight bytes of the canvas store width and height.

| Function | Notes |
| --- | --- |
| `Create(width, height) -> buffer` | Allocate a canvas. Invalid or overflowing dimensions return an empty canvas (`Width == 0`). |
| `Width(in canvas) -> i32`, `Height(in canvas) -> i32` | Canvas size from the trailer; `0` for an invalid canvas. |
| `GetPixel(in canvas, x, y) -> i32`, `SetPixel(ref canvas, x, y, color)` | Pixel access with inline canvas-header validation. Out-of-range positions are ignored or return `0`; color is masked to 24 bits. |
| `Clear(ref canvas, color)`, `FillRect(ref canvas, x, y, w, h, color)` | Clear or fill an axis-aligned rectangle with clipping; row spans write four 32-bit pixels per loop iteration with a single-pixel tail. |
| `Line(ref canvas, x0, y0, x1, y1, color)` | Clipped straight line between two points; vertical and horizontal lines use direct column/span writes; other slopes use an incremental floor-quotient/remainder DDA when the interpolated endpoint pair shares a sign, removing per-pixel i64 division and multiplies, and fall back to the original exact formula when endpoint signs straddle zero. |
| `FillCircle(ref canvas, cx, cy, radius, color)` | Clipped filled circle. |
| `LoadBmp(str path) -> buffer` | Load a 24- or 32-bit uncompressed `BI_RGB` BMP. Returns an empty canvas on an invalid or truncated file. |
| `SaveBmp(in canvas, str path) -> bool` | Save as a top-down 32-bit BMP, copying canvas pixels with SSE2 `Buffer.Copy`. Returns `false` for an empty canvas or I/O failure. |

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

### WebFrame

`lib/WebFrame.nife` wraps the phase 1 Nife.WebFrame native helper (ABI version 1) and its fixed event-frame decoder. The library catalog has 44 modules in 8 groups; `WebFrame` is the fifth module in `Graphics` and has no `requires` entries. The real Linux helper is `share/nife/native/linux-x64/libnifeweb.so`, linked against the system WebKitGTK 4.1 and GTK 3 (runtime packages `libwebkit2gtk-4.1-0` and `libgtk-3-0`/equivalent; no bundled browser engine). The phase 1 Windows helper `share/nife/native/windows-x64/nifeweb.dll` exports the same eight `nifeweb_*` symbols but is an unsupported stub: it never links WebView2 and returns unsupported errors until a later WebView2 implementation. `nifec` discovers the active helper in the build tree or installed `share/nife/native/<target>/`, accepts `--native-dir DIR`, and stages an imported helper beside generated executables. Dynamic Linux executables also emit `DT_RUNPATH=$ORIGIN`; `--shared` output does not stage helpers.

`nifeweb-pack` creates the scaffold, packs assets, and inspects packs:

```sh
./build/nifeweb-pack create demo --name Demo
./build/nifeweb-pack pack demo -o demo.nwap
./build/nifeweb-pack inspect demo.nwap --json
./build/nifec --target linux-x64 -o demo-app demo/app.nife
./demo-app demo.nwap --test
```

`webframe.json` is a strict UTF-8 manifest with `name`, `entry` (a canonical `.html` path in the pack), `width`, and `height`. `pack` collects files under `web/`, validates canonical ASCII paths, content, and the MIME allowlist (`.html`, `.css`, `.js`, `.json`, `.svg`, `.png`, `.jpg`/`.jpeg`), and writes a deterministic read-only NWPK v1 `.nwap` file as an external asset (not embedded in the executable). Caps are 4096 entries, 64 MiB pack size, 512-byte paths, and a 4 KiB manifest; the manifest is never served as an asset. The helper serves only bodyless GET requests for canonical `nife://app/<path>` entries from a read-only mapping, with a fixed CSP (`default-src 'self'; script-src 'self'; style-src 'self'; img-src 'self' data:; connect-src 'none'; object-src 'none'; frame-src 'none'; base-uri 'none'; form-action 'none'`), `X-Content-Type-Options: nosniff`, `Cache-Control: no-store`, and navigation/new-window denial outside pack entries.

| Function | Notes |
| --- | --- |
| `Open(str title, i32 width, i32 height, str packPath) -> u64` | Validates dimensions, requires helper ABI version 1, and creates the host/window/WebView and mapped pack. Returns `0` on failure; startup text is available from `LastError(0, ...)`. |
| `Load(u64 host, str assetPath) -> i32` | Loads a canonical relative asset path as `nife://app/<assetPath>`. Returns `0` on success, negative on invalid host/path or helper error. |
| `Wait(u64 host, i32 timeoutMs) -> i32` | Blocking event-driven wait: `1` when activity/events are pending, `0` on timeout, negative on error/policy rejection; no sleep-poll loop. |
| `Poll(u64 host, ref buffer out, i32 capacity) -> i32` | Pops one event frame into caller memory. Returns bytes written (`> 0`), `0` when empty, or negative (`-5` when the frame does not fit and stays queued). `capacity` must be between 16 and the buffer length. |
| `LastError(u64 host, ref buffer out, i32 capacity) -> i32` | Writes NUL-terminated UTF-8 error text and returns bytes excluding the NUL, or negative. `host == 0` reads the thread-local startup error. |
| `Close(u64 host)` | Destroys the host/window/view and releases the pack mapping. Repeated or invalid handles are ignored. |
| `Run(str title, i32 width, i32 height, str packPath) -> i32` | Convenience `Open`/`Load("index.html")`/`Wait`/`Poll`/`Close` loop returning `0` on `CLOSE_REQUESTED`, `2` on synchronous default-entry `Load` failure or `LOAD_FAILED`, `4` if `Open` fails, or `5` on host/error frames. It closes the host before returning `2` on a synchronous `Load` failure. Use `Open` and `Load` directly for a custom entry path; the helper does not auto-load the manifest entry. |

Event frames are little-endian with a 16-byte header: `u32 total_size` (`16..1024`, includes header), `u16 kind`, `u16 flags` (must be `0`), and `u64 request_id` (reserved; phase 1 helpers emit `0`), followed by payload bytes. Asset bytes never travel in event frames. Constants are `EventHeaderSize() == 16`, `EventMaxSize() == 1024`, kinds `EventLoadStarted() == 1`, `EventLoadFinished() == 2`, `EventLoadFailed() == 3` (payload: little-endian `i32` error + UTF-8 message), `EventCloseRequested() == 4`, and `EventHostError() == 5`. `EventValid`, `EventSize`, `EventKind`, `EventFlags`, `EventRequestId`, `EventPayloadSize`, and `EventPayloadByte` decode validated frames; invalid headers return `-1`/`false`/`0` as documented in `lib/WebFrame.nife`. Helper error codes are `0` success, `-1` invalid argument/handle, `-2` unsupported, `-3` pack/I/O/format error, `-4` policy/security rejection, `-5` buffer too small/overflow, and `-6` internal/display error.

Limitations in phase 1: there is no JS↔Nife command/event IPC or callback ABI (the ported [`examples/webframe/tauri-vanilla`](../examples/webframe/tauri-vanilla/README.md) example computes its greet message in local JavaScript); assets are an external `.nwap` file with no compression or embedded resource blob; CSP/navigation and the MIME allowlist are fixed; there is no dev reload, multi-window, tray, dialog, or updater support; Windows WebView2 is not implemented and the stub returns unsupported results under Wine; real native Windows execution is unverified. No Chromium, Node, or WebView2 runtime is bundled.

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
| `Frame(ref state, in buffer pushConstants) -> bool` | Upload a frame using the current pipeline. Swapchain mode acquires, renders, and presents; offscreen mode renders and copies to the readback buffer. Reuses a scratch arena stored in the state buffer instead of allocating native structures per frame. |
| `ReadPixels(in state, ref buffer pixels) -> bool` | Offscreen mode only. Copy RGBA8 pixels into `pixels`, which must hold at least `width * height * 4` bytes. Call after `Frame`. |
| `Destroy(ref state)` | Wait for the device and destroy all renderer resources. This does not close the SDL window; call `Window.CloseVulkan` after it. Safe to call on an empty state. |

Matrix helpers write column-major `f32` data into buffers: `WriteIdentity`, `WritePerspective`, `WriteLookAt`, `WriteRotationX`, `WriteRotationY`, `WriteTranslation`, `WriteMultiply`, and `WriteMultiplyInPlace`. `WriteMultiplyInPlace(ref data, outOffset, leftOffset, rightOffset)` writes `left * right` into `data`; the output range must not overlap either input range. Small scalar helpers `Sqrt`, `Sin`, `Cos`, and `Radians` are also included; `Sin`/`Cos` use a range-reduced polynomial.

The vertex shader and fragment shader sources are in `shaders/vulkan.vert` and `shaders/vulkan.frag`. Their SPIR-V words are embedded in `lib/Vulkan.nife`; `examples/vulkan_scene.nife` shows how to build the vertex buffer, animation matrices, interactive loop, and offscreen pixel verification.

## Shared libraries and exports

Compile shared libraries with `nifec --shared`. A shared library does not need `Main`; it needs at least one `export` function. Namespaces still work for internal helper functions, but exports always use the plain function name. Struct methods are internal functions callable from exported free functions; they cannot themselves be exported or declared `extern`.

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

An exported function's parameters must be passed by value and use `i32`, `i64`, `u32`, `u64`, `f32`, or `f64`, or a numeric-only struct; the return type must be `void`, one of those numeric scalars, or a numeric-only struct. A struct is numeric-only when every transitive field is `i32`, `u32`, `i64`, `u64`, `f32`, or `f64`, or a nested numeric-only struct. `bool`, `str`, `buffer`, C-like enums, empty or recursive structs, and nested structs with enum or other disallowed fields are rejected (`E0391` for returns, `E0393` for parameters, `E0385` at native declarations); `in`/`ref` struct export parameters remain `E0392`, and exported `extern` declarations remain `E0390`. The struct layout must match the C declaration exactly: Nife uses natural alignment with maximum alignment 8, so C declarations with pointers, `bool`, or different packing/alignment do not match. Native `extern` functions cannot themselves be exported. Exports are called with the System V AMD64 ABI on Linux and the Windows x64 ABI on Windows, so C `cdecl` declarations, C# `[DllImport(..., CallingConvention = CallingConvention.Cdecl)]`, and Unity P/Invoke can call them directly. For example:

```nife
public struct Pair { public i32 A; public i32 B; }

export public Pair AddPair(Pair a, Pair b) => Pair(a.A + b.A, a.B + b.B);
```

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

Shared libraries can still call `extern` functions; imports resolve through `GLOB_DAT` relocations on Linux and the IAT on Windows, including aggregate-signature calls. Code generation is position-independent, so no separate PIC flag is needed. Exports support numeric value scalars and numeric-only structs by value; raw pointers, strings, `buffer`s, C-like enums, non-numeric structs (for example containing `bool`, `str`, or enum fields), and callbacks are not supported across an export. See [`engine/README.md`](../engine/README.md) for a complete host and [`tests/README.md`](../tests/README.md) for the shared-library and C struct interop tests.

## Native calls

Declare a native function with the Linux and Windows library filenames:

```nife
extern("libSDL2-2.0.so.0", "SDL2.dll") i32 SDL_Init(u32 flags);

public struct Pair { public i32 A; public i32 B; }
extern("libpair.so", "pair.dll") Pair c_add(Pair a, Pair b);
```

Call it from `unsafe { ... }` or from an `unsafe` function. The compiler uses the System V AMD64 calling convention on Linux and the Windows x64 convention on Windows, including floating-point register arguments. A by-value `str` passes a NUL-terminated C string, `in` or `ref buffer` passes the data pointer without a length, and borrowed scalars pass pointers. Native declarations may also use numeric-only structs (transitively only `i32`, `u32`, `i64`, `u64`, `f32`, `f64` fields or nested numeric-only structs) as by-value parameters and returns, and `in`/`ref` numeric-only struct parameters as C `const S*`/`S*` pointers with existing Nife borrow rules and no copy. Invalid struct fields are rejected with the field path under `E0385`; `bool`, `str`/`buffer` returns, `ref str`, C-like enum signatures and enum-containing structs, and the existing scalar restrictions remain. The compiler cannot check the library's real C declaration, so the Nife struct layout (natural alignment, maximum alignment 8) must match the C struct exactly; C structs with pointers, `bool`, `str`, or different packing do not match.

**Verify the library and signature before calling it.** The compiler cannot check the native ABI, handle validity, buffer sizes, whether native code writes through a pointer passed as `in`, or whether it keeps a borrowed address after the call returns.

## Output formats

Linux programs without native imports are static ELF64 executables that make direct system calls and need no interpreter. Linux programs with explicit native imports use the glibc interpreter at `/lib64/ld-linux-x86-64.so.2`, load the named shared libraries, and enter through glibc startup so buffered library output is flushed on exit. Windows programs are PE32+ executables; the entry stub imports `ExitProcess` from `kernel32.dll`, along with any libraries named by native calls. The Vulkan example imports `libvulkan.so.1` or `vulkan-1.dll` and SDL2 in addition to the usual system libraries.

With `--shared`, Linux output is an `ET_DYN` ELF shared object with exported symbols in `.dynsym`, a SysV `.hash` table, `.dynstr`, eager `GLOB_DAT` relocations for native imports, and a writable `.got`/`.dynamic` segment; it has no interpreter and a non-executable stack. Windows shared output is a PE32+ DLL with `IMAGE_FILE_DLL`, an export directory (`.edata`) listing sorted export names and ordinals, a DllMain stub that returns `TRUE`, and the same import table and relocations layout as executables when native imports are present. Exported code is 16-byte aligned in `.text`.
