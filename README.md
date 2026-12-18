# Nife

Nife (`nifec`) is a from-scratch, cross-platform systems programming language compiler written in pure standard C++20. It compiles `.nife` source directly to x86-64 machine code and emits standalone ELF64 Linux executables or PE32+ Windows executables without LLVM, a linker, libc, or a runtime library.

Current milestone: **v0.2 core vertical slice**. The implementation plan for this slice is in [plans/v0.2-core-compiler.md](plans/v0.2-core-compiler.md).

## Build

Requirements: CMake 3.20+, a C++20 compiler (GCC, Clang, or MSVC), and standard library only.

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
```

Compiler targets:

- `nife_core` — static library with frontend, codegen, binary emitters, and driver.
- `nifec` — compiler executable.
- `nife_binary_tests` — unit tests for ELF64 and PE32+ emitters.

No OS-specific headers are used in the compiler. Target selection is explicit; there is no host-OS code path inside `nifec`.

## Usage

```sh
./build/nifec --target linux-x64 -o hello hello.nife
./build/nifec --target windows-x64 -o hello.exe hello.nife
```

`--target` is required. `-o <output>` is required. `using` directives and file-scoped `namespace` declarations are accepted; `using std;` is currently a no-op.

### Example

```nife
namespace Demo;
using std;

public i32 Mix(i32 a, i32 b, i32 c, i32 d, i32 e, i32 f, i32 g) {
    return a * b + c * d + e * f + g;
}

public i32 Main() {
    mut i32 sum = 0;
    mut i32 i = 1;
    while (i <= 5) {
        sum = sum + Mix(i, 2, 3, 1, 2, 3, 4);
        i = i + 1;
    }
    return sum;
}
```

Both targets exit with status `95`. The seven-argument call exercises register arguments, stack arguments, Windows shadow space, and stack alignment on both ABIs.

## Language Supported in This Slice

- **Types:** `i32`, `i64`, `u32`, `u64`, `bool`, `void`; aliases `isize` → `i64`, `usize` → `u64`. Explicit types are required; there are no implicit numeric conversions. Unsuffixed integer literals take the expected integer type and are range-checked; a literal-only integer expression with no surrounding typed context defaults to `i32`.
- **Bindings:** immutable by default (`i32 x = 1;`), mutable with `mut` (`mut i32 x = 1;`). Assignment requires `mut`; parameters are immutable. Locals are lexically scoped to their block or control-flow body; names are not visible after that scope ends, and declaring a local that shadows an enclosing local is an error (disjoint sibling blocks may reuse a name).
- **Functions:** free functions, visibility modifiers, multiple parameters, recursion, `void` or scalar return types, block bodies and expression-bodied functions (`public i32 F(i32 x) => x * 2;`). No overloading.
- **Entry point:** exactly one public free function `i32 Main()` or `void Main()`. `public` is enforced for `Main`; other `public`/`private` modifiers are parsed but visibility is not enforced beyond that.
- **Namespaces:** a file-scoped `namespace` and `using` directives are accepted, but all functions share one flat namespace in this slice; `using` has no semantic effect.
- **Expressions:** integer/bool literals (decimal, `0x` hex, `0b` binary, underscores), variables, calls, parentheses, unary `- + ! ~`, arithmetic `+ - * / %`, bitwise `& | ^ << >>`, comparisons `< <= > >= == !=`, short-circuit `&& ||`, ternary `?:`, assignment `=`, compound assignment `+= -= *= /= %=`.
- **Control flow:** `{}` blocks, `if`/`else`, `while`, `break`, `continue`, `return`.
- **Arithmetic:** fixed-width two's-complement wrapping for `+ - *`; signed division truncates toward zero; division by zero and `MIN / -1` trap; shifts use `CL`/x86 masking; unsigned operations use unsigned division, shifts, and comparisons.
- **Static checking:** undefined names, duplicate declarations, mutability, type matching, integer literal ranges, call arity, `break`/`continue` placement, missing returns, valid `Main`.
- **Integer widths:** values are slot-canonicalized; 32-bit operations use 32-bit x86 instructions (zero-extending upper halves); 64-bit operations use REX.W instructions.

## Code Generation and Targets

- **ABI layer:** Windows x64 uses `RCX, RDX, R8, R9` and 32 bytes of shadow space; System V AMD64 uses `RDI, RSI, RDX, RCX, R8, R9`. Stack arguments follow at `[rsp + 0x20 + 8k]` (Windows) or `[rsp + 8k]` (Linux).
- **Frames:** `push rbp; mov rbp, rsp; sub rsp, frameSize` with `frameSize` always a multiple of 16, so `RSP` is 16-byte aligned before every call. Parameters, locals, temporaries, and outgoing call areas are addressed relative to `rbp`/`rsp`.
- **Entry stubs:** Linux `_start` calls `Main`, moves the result to `edi`, and invokes `exit_group` (syscall 231). Windows PE entry subtracts `0x28` (32-byte shadow space plus 8-byte alignment), calls `Main`, moves the result to `ecx`, and calls `ExitProcess` through the IAT.
- **ELF64 emitter:** `ET_EXEC` at `0x400000`, RX `PT_LOAD` covering headers and `.text`, `PT_GNU_STACK` with RW (non-executable stack), no interpreter or dynamic section, plus `.text`/`.shstrtab` section headers for `objdump`.
- **PE32+ emitter:** DOS/PE headers, PE32+ optional header, `.text` (RX) and `.idata` (RW), one `kernel32.dll` import descriptor with ILT/IAT/hint-name table, `ExitProcess` import, RIP-relative `FF 15 disp32` IAT calls, and a null-terminated import directory. Section RVAs, raw pointers, and `SizeOfImage` are computed for arbitrary `.text` sizes.
- **Portability:** byte emission uses explicit little-endian writes; output is deterministic (zero PE timestamp, fixed ordering). The Linux target receives execute permission bits via `std::filesystem::permissions`.

## Tests

```sh
ctest --test-dir build --output-on-failure
python3 tests/run_tests.py --nifec build/nifec
python3 tests/run_tests.py --nifec build/nifec --require-windows
```

- `tests/unit/binary_tests.cpp`: standalone ELF64/PE32+ field, section, import, and IAT-fixup checks.
- `tests/cases/*.nife`: compiled for both targets. Linux binaries run natively; Windows PE binaries run through Wine (or natively on Windows). Exit codes are checked.
- `tests/compile_fail/*.nife`: must fail compilation on both targets with the expected diagnostic code.
- Test coverage includes seven- and eight-argument calls, mixed-width stack arguments, 64-bit signed/unsigned arithmetic, short-circuit evaluation that would otherwise trap, nested calls, recursive functions, loops with `break`/`continue`, compound assignment, void functions and void `Main`, and a function large enough to push `.idata` to a later RVA.

If Wine is not installed, the runner still compiles Windows PE files and reports Windows runtime checks as skipped unless `--require-windows` is passed. On Windows hosts the runner executes PE files directly and skips Linux execution.

## Not Yet Implemented (Planned Later Milestones)

- Platform-agnostic SSA-lite IR and linear-scan register allocator; current codegen lowers typed AST directly to frame-slot x86-64 with temporary stack slots.
- Multiple input files, namespace-qualified lookup, module systems, and visibility enforcement beyond `Main`.
- Structs, enums, interfaces, generics, methods, `impl` blocks, interfaces objects.
- Ownership, moves, `in`/`ref` borrows, lifetimes, borrow checking, `Drop`.
- `Option`, `Result`, `match`, `if let`, `?`, string/`str` runtime values, `Console.WriteLine`, `Environment.Exit`, heap allocation, and embedded `std`.
- C ABI aggregate classification, Windows `.pdata`/`.xdata` unwind metadata, base relocations/ASLR, DWARF source debugging.
