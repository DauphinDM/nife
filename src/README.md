# Compiler source

`nifec` is a C++20 compiler with no third-party dependencies and no OS-specific headers. It uses only the C++ standard library. It parses and type-checks `.nife` files, lowers the checked syntax tree to x86-64 machine code, and emits executable or shared-library images directly.

```text
.nife files
    -> lexer -> parser -> typed AST -> semantic analysis
                                              -> x86-64 code generation
                                                    -> ELF64 (Linux) or PE32+ (Windows)
                                                       executables and shared libraries
```

## Source map

| Path | Role |
| --- | --- |
| `src/main.cpp` | Calls the driver and returns its exit status. |
| `src/driver/` | Parses command-line options, discovers libraries, loads sources, reports diagnostics per file, protects inputs from being overwritten, and writes the output image. |
| `src/frontend/` | Lexer, tokens, recursive-descent parser, AST, semantic analysis, and the compiler built-in signatures. |
| `src/codegen/` | x86-64 instruction encoder, SSE2 float operations, AST lowering, and emitters for compiler runtime routines. |
| `src/binary/` | ELF64 and PE32+ image layout, sections, segments, imports, and relocations. |
| `src/machine/` | Small shared `MachineModule` contract between code generation and the binary emitters. |
| `src/support/` | Diagnostic formatting, source locations, and little-endian byte writing. |

## What happens to a program

The driver parses explicit inputs first, recording their namespaces and queuing `using` directives alongside any `--lib Name` requests. For each missing namespace it loads `Name.nife`, checks the namespace declaration, and queues that file's imports. Already provided namespaces, including built-in `std`, are skipped, so repeated imports and cycles do not reload modules.

The driver locates `share/nife/lib` relative to the compiler, not the application source. `--lib-dir DIR` replaces that directory. `--list-libs` lists valid module filenames without their extension in sorted order, without compiling them. The [catalog](../lib/catalog.json) describes the 42 bundled modules for packaging; the compiler reads the source files directly.
For example, [DateTime.nife](../lib/DateTime.nife) implements civil-date conversions in Nife without special code generation.

The frontend checks names, types, mutability, buffer ownership and borrows, unsafe-call rules, return paths, and the scalar-only rules for `export` functions.

Code generation keeps frame slots as the baseline, while assigning the most-used value locals in loops to callee-saved registers function-wide. Indirect scalar locals and reference-mode scalars stay in memory; buffer handles are eligible, while buffer contents stay in the heap allocation.

It also takes fast paths for leaf and pure operands, immediate ALU operations and comparisons, power-of-two and magic-number 32/64-bit constant division/modulo, fused boolean branches and ternary conditions, leaf call arguments, register-direct integer comparisons and `+=`/`-=` loop updates, and inline bounds-checked buffer accesses. A function shares one cold bounds-failure call stub after the epilogue, so the hot path falls through without a jump. Non-unsafe user functions with one pure return expression and at most four value parameters are inlined within a small syntax budget when the body contains no buffer or taken values; non-leaf arguments are evaluated left to right before the substituted expression. Condition comparisons restore temporary slot allocation after emitting branches so repeated conditions reuse the same spill slots instead of growing frames. Calls follow the target ABI: System V AMD64 on Linux and Windows x64 on Windows, including floating-point register arguments. Stack displacements use short encodings, small immediates use compact moves, and temporary slots are reused between expressions. Frames get stack probes on Windows when needed. Normally only runtime routines actually reachable from `Main` are emitted. With `--shared`, `Main` is not required, the reachable graph starts at every `export` function, and a small `mov eax, 1; ret` stub occupies the entry slot for the PE loader.

The result is a `MachineModule` containing `.text`, entry information, symbols, call fixups, import records, and export names/offsets when building a shared library. The target emitters turn that into standalone binary bytes:

- `src/binary/elf_emitter.cpp` writes static ELF64 executables when no native imports are present. Explicit native imports produce a dynamic ELF64 that enters through glibc and uses eager `GLOB_DAT` relocations. Shared libraries are `ET_DYN` with `.dynsym`, `.dynstr`, `.hash`, `.dynamic`, and (when imports exist) `.rela.dyn`/`.got`, without an interpreter or startup stub. Modules that use runtime buffer state get a writable data segment patched through PC-relative data fixups. Static executables place zero-initialized runtime state in a NOBITS `.bss` LOAD segment (`p_filesz = 0`) so it consumes no file space or page padding; non-zero module data falls back to a file-backed `.data` segment.
- `src/binary/pe_emitter.cpp` writes PE32+ executables with `.text` and `.idata`, one import descriptor per DLL, and patched IAT call sites. Shared output sets `IMAGE_FILE_DLL`, keeps a `DllMain`-compatible entry stub, and adds an `.edata` export directory with sorted names, ordinals, and RVAs. Runtime buffer state is appended to the existing writable `.idata` section to avoid growing the PE section table.

The driver writes the bytes itself. Linux executable output gets execute permission bits on the host filesystem; shared objects do not. No linker or system compiler runs as part of `nifec`.

## Runtime routines

Some built-ins have small machine-code implementations emitted into the output only when called:

- `runtime_io.cpp` handles console and file I/O, UTF-8 Windows paths, reciprocal-multiply decimal formatting, single-write numeric/bool `Console.WriteLine`, and booleans.
- `runtime_args.cpp` reads UTF-8 arguments from the process stack on Linux and builds a decoded argument block on Windows.
- `runtime_memory.cpp` implements buffer allocation, release, inline bounds failure, raw buffer addresses, and string operations (SSE2 16-byte page-safe `Str.Length` scans and page-safe 16-byte `Str.Equal`/`Str.NotEqual` comparisons, 16-byte SSE2 `Str.ToBuffer` copies with 8-byte word and byte tails, page-safe SSE2 16-byte `Str.StartsWith`/`Str.EndsWith`, zero-copy `Str.Find`, `Str.EqualIgnoreCase`, and `Buffer.Find`/`Buffer.Compare`/`Buffer.Copy`/`Buffer.Move`, plus allocation-free `Str.ParseI64`, bounded SSE2 `Buffer.AsciiEnd`, shared SSE2 `Buffer.IsHex`/`Buffer.IsBase64` alphabet checks, native SSE2 `Buffer.Adler32`, and ordered scalar SSE2 `Buffer.Variance32`). `Str.Find` advances to the offset while checking the NUL terminator and never rescans the text length. `Str.StartsWith`/`Str.EndsWith` load 16-byte blocks with `movdqu` only while both pointers are at page offsets at most 4080, compare with `pcmpeqb`/`pmovmskb`/`cmp 0xFFFF`, detect the pattern NUL with a zero-mask `pcmpeqb` and check equality bits before the first NUL, and fall back to the scalar NUL-terminated byte loop near page boundaries; `Str.EndsWith` first compares lengths with SSE2 `Str.Length` and aligns the text pointer to the suffix length. `Buffer.Compare` scans 16-byte blocks with `movdqu`/`pcmpeqb`/`pmovmskb`/`cmp 0xFFFF` before 8-byte word and byte tails. `Buffer.Copy` and `Buffer.Move` validate both ranges before modifying anything, copy 16-byte blocks with `movdqu` load/store before 8-byte word and byte tails, read the fifth `Buffer.Copy` argument from `[rsp+40]` on Windows, and move backward for overlapping destination-after-source ranges. `Str.Length` aligns the input down to a 16-byte block, loads one aligned block with `movdqa`, compares zero bytes with `pcmpeqb`, masks away bytes before the input offset with `pmovmskb`/`shr`, and uses `bsf` plus block pointer advance for later blocks; aligned block loads never cross a page boundary. `Str.Find` and `Buffer.Find` broadcast the first pattern byte with `movd`/`pshufd` and scan 16 bytes at a time with `pcmpeqb`/`pmovmskb`/`bsf`; `Str.Find` uses page-safe aligned blocks and masks NUL positions with a zero-compare, while `Buffer.Find` only loads 16 bytes when all candidate starts fit inside the remaining buffer and falls back to scalar comparisons for the tail. `Str.Equal`/`Str.NotEqual` use unaligned 16-byte loads only while both pointers are at page offsets at most 4080 (so neither load can touch an unmapped next page), compare with `pcmpeqb`/`pmovmskb`, detect a NUL in an equal block with a zero-mask `pcmpeqb`, and fall back to the byte loop when a block differs or is near a page boundary. `Str.EqualIgnoreCase` uses the same page-offset gate and byte fallback, but first folds only signed bytes in `A`-`Z` (65..90) to lowercase with `pcmpgtb` range masks (`>64` and `<91`), `pand` with `0x20202020`, and `paddb`, preserving punctuation and non-ASCII bytes exactly. A 16-byte internal header stores capacity and length; dropped buffers up to 64 KiB capacity return to a free list, one medium block up to 528,368 bytes and one large block up to 2,101,232 bytes stay cached, and larger mappings are released immediately. Reused blocks are zero-filled to the new requested length before return, full slots free incoming blocks, and shared libraries protect all reuse state with a spinlock. `Buffer.AsciiEnd` uses 16-byte SSE2 blocks within the buffer length with a byte tail; `Buffer.IsHex`/`Buffer.IsBase64` use bounded signed range-mask comparisons and scalar tails; `Buffer.Adler32` accumulates prefix and weighted-column vectors over 16-byte blocks and reduces with exact scalar divisions; `Buffer.Variance32` sums signed samples in `i64`, computes the `f64` mean, and applies ordered compensated summation one element at a time; `Buffer.MinMax32` reduces four signed `i32` lanes per SSE2 block with `pcmpgtd` select blends and a scalar tail; `Buffer.Mean32` sign-extends lanes with `pcmpgtd` plus `punpckldq`/`punpckhdq` into `paddq` `i64` accumulators, scalar-tails, then converts and divides once as `f64`; `Buffer.SkipJsonSpace` validates ranges, fast-returns non-whitespace bytes, and skips bounded 16-byte all-space SSE2 blocks for JSON whitespace only (`0x20`/`0x09`/`0x0A`/`0x0D`), with `MinMax32`/`Mean32` returning `false` and leaving outputs unchanged on empty or misaligned buffers.
- `runtime_math.cpp` implements raw `F32`/`F64` bit-reinterpretation routines used by the float bit-cast built-ins.
- `float.cpp` implements SSE/SSE2 scalar conversions, arithmetic, and comparisons for `f32` and `f64`.

On Linux, startup ignores `SIGPIPE` before calling `Main`. Static programs then leave with the `exit_group` syscall. Dynamic programs go through glibc's startup with a small C `main` wrapper so libc buffered output is flushed normally. Windows startup calls `Main` and then `ExitProcess`.

## Known limits

The compiler does not have an intermediate representation or general register allocator; it lowers typed syntax directly to x86-64 with frame slots, limited function-wide register placement for hot scalar loop locals, and bounded inlining of small pure single-return functions. It has no DWARF debug info, Windows unwind metadata, or support for aggregate/variadic native calls. Export signatures are limited to scalar value types (`void`, `i32`, `i64`, `u32`, `u64`, `f32`, `f64`); pointers, strings, buffers, structs, callbacks, `SONAME`, export forwarders, and init/shutdown exports are not supported yet.

The compiler recognizes and rejects `struct`, `enum`, `interface`, and `impl` items for now. Generics, `match`, `Option`, and `Result` are not implemented. See [`plans/README.md`](../plans/README.md) for milestone notes and [`lib/README.md`](../lib/README.md) for the language and library reference.
