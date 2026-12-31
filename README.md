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
  <img src="https://img.shields.io/badge/compiler-C%2B%2020-00599C?style=for-the-badge&logo=cplusplus&logoColor=white" alt="Compiler: C++20">
</p>

<p align="center"><a href="#quick-start">Quick start</a> · <a href="#why-nife">Why Nife?</a> · <a href="#language">Language</a> · <a href="#libraries">Libraries</a> · <a href="#examples">Examples</a> · <a href="#performance">Performance</a> · <a href="#documentation">Docs</a> · <a href="https://github.com/DauphinDM/nife/releases/tag/v0.9.0">Release v0.9.0</a></p>

| <a href="examples/README.md#landscape"><img src="assets/screenshots/landscape.png" width="190" alt="Software rasterizer"></a> | <a href="examples/README.md#preview"><img src="assets/screenshots/orbit.png" width="190" alt="SDL2 window"></a> | <a href="examples/README.md#crystal"><img src="assets/screenshots/prism.png" width="190" alt="OpenGL"></a> | <a href="examples/README.md#vulkan"><img src="assets/screenshots/vulkan.png" width="190" alt="Vulkan 1.0"></a> |
|:---:|:---:|:---:|:---:|
| Software rasterizer | SDL2 window | OpenGL | Vulkan 1.0 |

<p align="center">Click any image for build and run notes.</p>

I built Nife as a small systems language and a native x86-64 compiler that emits everything itself. `nifec` compiles `.nife` source directly to Linux ELF64 and Windows PE32+ executables or C-ABI shared libraries. The compiler is written in C++20 and generates machine code straight from the typed AST, with no LLVM, no external linker, and no bundled runtime.

Linux programs that do not use native imports are static, syscall-only ELF64 binaries. Programs with native imports link against system glibc and the named libraries. Version **0.9.0** is the current stable release and includes the `.nife` libraries, examples, and a C# engine plugin host.

## Why Nife?

- **Direct x86-64 emission.** Typed AST to ELF64/PE32+ with no LLVM or external linker. Linux binaries
  without native imports are static syscall-only ELF64 files.
- **Explicit memory, no GC.** Buffers have one owner, move on assignment/return, and drop at scope exit;
  borrows use `in`/`ref` with no lifetime annotations.
- **Small, direct type system.** Value structs, payload enums, exhaustive `match`, generics/const
  generics, interfaces, closures, and operators; no classes or inheritance.
- **Self-contained toolchain.** Compiler, Neat helper, libraries, and examples build from one CMake tree;
  the CLI needs no runtime bootstrap.

## Install

Release files are on [GitHub Releases](https://github.com/DauphinDM/nife/releases/tag/v0.9.0). Full installs include all `.nife` libraries. Windows binaries are not code-signed. Prefer a desktop app? [Nife Installation Manager](https://github.com/DauphinDM/nife-installation-manager/releases/latest) installs, updates, repairs, and removes Nife toolchains and components.

| Platform | Downloads |
|---|---|
| Linux x64 | [tarball](https://github.com/DauphinDM/nife/releases/download/v0.9.0/nife-0.9.0-linux-x64.tar.gz), [AppImage](https://github.com/DauphinDM/nife/releases/download/v0.9.0/Nife-0.9.0-x86_64.AppImage), [`.deb`](https://github.com/DauphinDM/nife/releases/download/v0.9.0/nife_0.9.0-1_amd64.deb), [`.rpm`](https://github.com/DauphinDM/nife/releases/download/v0.9.0/nife-0.9.0-1.x86_64.rpm), [Arch package](https://github.com/DauphinDM/nife/releases/download/v0.9.0/nife-0.9.0-1-x86_64.pkg.tar.zst) |
| Windows x64 | [ZIP](https://github.com/DauphinDM/nife/releases/download/v0.9.0/nife-0.9.0-windows-x64.zip) |
| Source | [tarball](https://github.com/DauphinDM/nife/releases/download/v0.9.0/nife-0.9.0.tar.gz) |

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

Install selected parts with CMake `--component` flags. On Windows, extract the portable ZIP or use [Nife Installation Manager](https://github.com/DauphinDM/nife-installation-manager/releases/latest) to install, update, repair, and remove components.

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

Nife is intentionally compact. Values are explicit, aggregates are copied or moved according to ownership rules, and control flow is expression-friendly. These snippets compile as written. Full diagnostics and edge-case rules live in [lib/README.md](lib/README.md) and the other docs linked at the bottom.

### Memory and ownership

```nife
using std;

private void Fill(ref buffer data, i32 value) {
    i32 n = Buffer.Length(in data);
    for (mut i32 i = 0; i < n; i += 1) {
        data[i] = value;
    }
}

public i32 Main() {
    mut buffer data = Buffer.New(16);
    Fill(ref data, 42);
    return data[0];
}
```

- `buffer` has one owner. Assignment and return move it; using a moved buffer is a compile error; scope
  exit drops it.
- Parameters take `in` for read access or `ref` for mutation, repeated at call sites (`Buffer.Length(in
  data)`).
- Borrows last for the call. Borrowed buffers cannot be returned or moved, and one variable cannot be
  passed twice if either argument is `ref`.
- Non-escaping local views (`in Type x = owner;` / `ref Type x = owner;`) alias buffers, whole fixed
  arrays, and concrete structs, including concrete generic-derived struct instances (`Box<i32>`,
  `Box<i64>`, non-generic wrappers containing generic instances, arrays of generic structs, and
  const-generic instances with their array fields). Field chains rooted at a named place
  (`in Point pv = holder.Inner;`, `in Point deep = holder.Inner.Deep;`, `ref Point rp = this.Inner;`,
  `in Point v = holderView.Inner;`) and fixed-array element or mixed member/index chains
  (`in [i32; 2] row = rows[i];`, nested `grid[i]`, `in Point pv = rows[0].Inner;`,
  `in [i32; 2] rv = row.Items[0];`, `in Point p = this.Grid[i];`, `in Point e = viewArray[i];`,
  concrete generic elements such as `in Box<i32> gv = boxes[i];`, and `[buffer; N]` elements such as
  `in buffer b = pair[i];`) are accepted. These work for concrete struct, fixed-array, and buffer
  fields, including fields through concrete generic owners and generic fields, view aliases and
  field-of-alias chains, generic function clones instantiated with concrete generic arguments, and
  `in`/`ref` `this` views in concrete generic and const-generic struct method clones. Index views
  evaluate the index once at declaration (with one bounds check; status `101` and
  `array index out of bounds\n` on failure), do not retarget when an index variable later changes,
  and reuse the canonical root-owner loan (mutating the owner or a sibling element, or borrowing the
  owner, while the view is live conflicts). A local view may alias another local view of the same
  type (`in` from an `in` or `ref` view, `ref` only from a `ref` view); chained aliases and
  field/index views share the flat, owner-scoped loan checks. Existing view rules apply unchanged,
  including for generic Move structs with `buffer` fields. Buffer/string byte
  indexing (`data[0]`) and `str` views remain deferred (`E0609`); scalar array element views report
  `E0606`, temporary/rvalue roots `E0607`, mismatches `E0310`, immutable `ref` roots `E0362`, and
  captured roots `E0712`. Byte slices, returned views/borrows, lifetime annotations, view fields
  declared in structs, and GC remain deferred; generic enum views remain unsupported (`E0606`).

### Control flow and matching

```nife
private str Bucket(i32 n) => match (n) {
    0..=9 => "small",
    10..100 => "medium",
    100.. => "large",
    else => "negative",
};

public i32 Main() {
    return Bucket(42) == "medium" ? 0 : 1;
}
```

- `for` takes an optional declaration/expression/empty initializer, a `bool` condition (empty means true),
  and an optional expression step; the initializer is scoped to the loop.
- `continue` runs the `for` step before the next condition check; `break` exits. `for` stays usable as an
  identifier.
- `do { ... } while (cond);` runs its block once, then checks the `bool` condition; `continue` jumps to
  the check, `break` exits, and block locals stay local.
- `do` starts a loop only when followed by `{` and stays usable as an identifier.
- `match` works on `i32`, `i64`, `u32`, `u64`, `bool`, and `str` with literals, negative literals, and
  integer ranges.
- Ranges support inclusive `..=`, exclusive `..`, open ends (`..=10`, `..20`, `10..`),
  literal/named-constant/negated bounds, and or-ranges.
- Patterns include or-patterns, guards, bindings, `_`, `else`, `true`/`false`, string literals, qualified
  constants, and nested struct/enum subpatterns. Bare identifiers bind.
- Pattern bindings may be prefixed `mut` (`Variant(mut x)`, nested `Variant(Inner(mut x))`,
  `Variant(mut x: i32)`, scalar `mut x`/`mut x: T`, struct shorthand `Point { mut X, Y }`, and
  struct colon `Point { X: mut x }`). Bindings remain by-value arm-local copies, so mutations never
  affect the scrutinee or original. Mutable bindings allow assignment, compound assignment, `ref`
  borrows, and `ref` views via normal mutability rules; guards and bodies see mutations, and
  bindings do not escape the arm. `in`/`ref` bindings, `mut _`, and `mut` before non-binding
  paths/structs stay rejected (`E0431`); or-pattern alternatives must agree on binding names,
  types, and mutability (`E0441`).
- Top-level integer literal/range coverage uses the union of earlier reachable intervals: a literal
  or range fully covered by earlier reachable values reports `E0422`, while a partially overlapping
  range stays reachable and adds its uncovered values. An integer range union covering the full
  ordered domain (`0..` for unsigned, `..=MAX` or `MIN..` for signed, or a split such as `..=5`
  followed by `6..` / `..=5 | 6..`) is exhaustive and makes later wildcard/binding/`else` arms
  unreachable; empty open-start exclusive-minimum ranges (`..0` for unsigned, `..MIN` for signed)
  match no values. Nested integer literal/range/`Or`/wildcard/binding patterns in payload enum
  fields, struct fields, and multi-column products follow the same interval-union coverage across
  earlier unguarded rows and all remaining columns: fully covered nested patterns report `E0422`
  (including mixed integer/bool products where every bool cell is covered, total full-domain range
  queries after a full partition, and total bool `Or` queries reported once at the root), while
  partial overlaps and conservative empty/malformed/cap fallbacks remain reachable. Float patterns, bool/string ranges, and closed
  empty ranges are rejected (`E0440`); non-exhaustive matches report `E0423`. `true` plus `false`
  covers `bool`.
- `match` is exhaustive and evaluates the scrutinee once. Payload enums are tagged aggregates with
  arm-local scopes; `Some(v)` copies payload fields into arm-local bindings, mutable only when
  declared `mut`.
- Payload-free enums are nominal 4-byte scalars with `i32` discriminants (explicit, incrementing, or
  negative) and same-type `==`, `!=`, and ternary.

### Values, structs, and aggregates

- Scalars are `i32`, `i64`, `u32`, `u64`, `f32`, `f64`, `bool`, `str`, and `buffer`. Integers default to
  `i32`, floats to `f64`, and `as` converts explicitly.
- Float-to-int conversion truncates toward zero and clamps; NaN becomes `0`. Float comparisons follow IEEE
  rules (`NaN != NaN`, `+0.0 == -0.0`).
- String escapes: `\n`, `\r`, `\t`, `\\`, `\"`, `\xNN`, and UTF-8 `\uNNNN`/`\u{H...}`. NUL bytes,
  surrogates, malformed escapes, and out-of-range code points are compile errors.
- `+=`, `-=`, `*=`, `/=`, `%=`, and integer `&=`, `|=`, `^=`, `<<=`, `>>=` work on locals, numeric struct
  fields, and fixed-array elements.
- Compound assignments evaluate the place once, bounds-check once, and read the old value before the RHS;
  bitwise and shift forms reject floats.
- `struct` values hold scalars, `bool`, `str`, enums, structs, and fixed arrays. Methods use hidden
  `this`; mutating methods need a mutable receiver; methods stay internal.
- Constructors are positional and by-value. Constructing a struct with any private field from
  another namespace reports `E0329` (`cannot initialize private field '<name>'`); same-namespace
  construction and foreign all-public structs are accepted. Field reads and writes use the same
  namespace privacy rule.
- Copy struct temporaries expose fields directly (`Make().Y`, `MakeLine().B.X`, `Box::<i32>(7).Value`);
  read-only methods run on Copy rvalues (`Make().Get()`, `P(1).Sum()`, `Color.Red.Code()`,
  interface-qualified `Score.Score(MakeP(1))`).
- Owned rvalue structs, borrowing or assigning temporary fields, and mutating/owned/type-qualified method
  receivers are rejected. Methods cannot be `export` or `extern`.
- Copy structs, payload enums, Copy delegates, and fixed arrays support `cond ? a : b`: the condition
  runs once and only the selected branch runs.
- The chosen value copies into a temporary, so fields, elements, and methods work on the result
  (`(pick ? a : b).X`, `cond ? [1, 2, 3] : arr`). Move aggregates and buffers cannot be selected by
  `?:`.
- Matching Copy structs, payload enums, fixed arrays, and nested combinations support structural
  `==`/`!=`.
- Structs compare fields in declaration order; payload enums compare the `i32` tag then the active
  variant's payload; arrays loop with early exit; padding is ignored.
- Built-in equality covers numeric scalars, `bool`, scalar enums, and `str` content; floats follow IEEE
  rules (`NaN != NaN`, `+0.0 == -0.0`).
- At each nominal struct/payload-enum level an accessible `operator ==` in the caller's namespace/`using`
  context (or explicit `operator !=` for `!=`) takes precedence; otherwise comparison recurses
  structurally.
- Structural equality evaluates operands once left-to-right and accepts array literals on either side with
  expected type context.
- Generic and const-generic Copy instances compare structurally; Move values, unsupported elements such as
  delegates, and mismatched types are rejected.

### Generics, constants, and interfaces

```nife
public struct Fixed<T, const N: i32> {
    public [T; N] Items;
    public i32 Len() => N;
}

public i32 Sum<const N: i32>([i32; N] values) {
    mut i32 total = 0;
    for (mut i32 i = 0; i < N; i += 1) {
        total += values[i];
    }
    return total;
}

public i32 Main() {
    Fixed<i32, 3> b = Fixed::<i32, 3>([1, 2, 3]);
    return Sum::<3>([10, 20, 12]) == 42 && b.Len() == 3 ? 0 : 1;
}
```

- Generic functions, value structs with methods, generic payload enums, and const generics work; `enum
  Option<T> { None, Some(T), }` can be defined in user code.
- `Option` and `Result` libraries ship in the `core` catalog group, with `Mapper<T, U>` delegate
  templates and `Map`/`MapErr`/`AndThen` callback methods (see [lib/README.md](lib/README.md#option-and-result)).
- Interfaces declare required/default methods; `impl Interface for Type` covers structs, scalar/payload
  enums, and concrete generic instances. Bounds like `T: Interface` dispatch statically.
- Interface and impl methods may declare their own type and `const N: i32` parameters, with optional
  interface bounds on type parameters (`i32 Score<U: Named>(in U v)`,
  `i32 Sum<const N: i32>(in [i32; N] a)`). They work unused or in signatures (`[i32; N]`, `Buf<N>`,
  nested arguments, const expressions), bodies, defaults, and returns, and are called with explicit
  `.Method::<...>` arguments or inferred from value arguments over dot, bound, default-self, and
  `Interface.Method` UFCS calls; const parameters are `i32`-only with no bounds, defaults, or variadic
  lists. Generic interface defaults monomorphize lazily per receiver and argument tuple; generic-over-generic
  contracts compare alpha-renamed parameter names and structural const-expression shape (not algebraic
  equality; closed values compare by evaluation), and a non-generic override of a const-generic default
  maps direct const params from const arguments or direct `[T; N]` array lengths (`E0229` for invalid
  mappings). Parenthesized direct const params `(N)` count as `N` for inference and contract matching
  (`Buf<N>` matches `Buf<(M)>`; non-direct forms such as `Buf<(M + 1)>` still mismatch `E0229`), and
  concrete generic struct fields/enum payloads resolve global constants without inheriting an enclosing
  symbolic method const name. `E0508` is retired (generic interfaces and generic impl headers remain
  `E0234`; interface type arguments keep `E0502`/`E0503` limits).
- Typed `const` declarations work at top level and block scope (inside functions, methods, and blocks).
  Values are evaluated at compile time and substituted as typed literals.
- Constants support numeric scalars, `bool`, and `str`. Initializers accept literals, constants,
  unary/binary arithmetic, bitwise, shift, comparison, equality, logic, ternaries, numeric casts, and
  string equality.
- Constants cannot be assigned, borrowed, dropped, or used as storage; `const` declarations directly
  inside struct or enum bodies are rejected.
- `i32` constants supply enum discriminants and fixed-array lengths/repeat counts (`[T; N]`, `[T; Base * 2
  + 1]`, `[value; N]`).
- Local constants are scoped, may reference earlier locals or globals, and work in runtime expressions,
  array lengths/repeat counts, and range endpoints.
- Const generic parameters (`const N: i32`) work on generic functions, structs, enums, methods, and
  interface required/default and impl methods, including in `[T; N]`, `[value; N]`, `[T; N * 2 + 1]`,
  `Buf<N>`, nested arguments, and const expressions. Symbolic interface/impl signatures resolve at
  instantiation before layout/codegen; closed expressions resolve eagerly in the declaration namespace
  and usings. Direct `[T; N]`/`Buf<N>` interfaces infer `N`; non-invertible patterns require explicit
  arguments (`E0902`), and stored non-generic override bindings reject mismatches with `E0310`.
  Explicit raw-identifier const args resolve against the nearest visible lexical local binding: a
  local `const i32` shadows a same-named global and is used, while a non-`i32` local `const` or a
  nonconstant local variable/parameter/view shadow reports `E0901` instead of falling back to the
  global. Qualified names use global lookup, and declaration-time template expressions still use
  declaration globals only. Value bindings (parameters, locals/consts/views, loop initializers,
  match bindings, and closure parameters) lexically shadow an own const parameter in cloned value
  expressions without leaking out of scope; type positions still substitute the const parameter.
- Explicit const args take integer/negative literals, named or local `i32` constants, const parameters,
  and top-level expressions using `+ - * / % & | ^ <<` or unary `+ - ~`. Parenthesized expressions also
  accept boolean/float literals, unary `!`, comparisons/equality (`== != < <= > >=`), short-circuit
  logical `&& ||`, right-associative ternary `cond ? a : b`, right shift `>>` (arithmetic for signed,
  logical for unsigned), and chained numeric `as` casts (`i32/i64/u32/u64/f32/f64`). Extended operators
  and casts must be parenthesized in generic-argument position; top-level `>>` remains nested-generic
  closing.
- `[T; N]` parameter, field, and payload patterns infer `N` from concrete array lengths (`First(arr)`).
  Constant-expression arguments are evaluated with the constant evaluator; boolean intermediates are
  allowed in conditions, but every const parameter and final argument is `i32`.
- Invalid const kinds, arguments, inference, and conflicts are compile errors.
- Generic type arguments and enum payloads must be Copy. Generic declarations cannot be `export` or
  `extern`.

### Operators and conversions

```nife
public struct Vec2 {
    public i32 X;
    public i32 Y;
}

public Vec2 operator +(Vec2 a, Vec2 b) => Vec2(a.X + b.X, a.Y + b.Y);
public Vec2 operator *(Vec2 v, i32 k) => Vec2(v.X * k, v.Y * k);
public bool operator ==(Vec2 a, Vec2 b) => a.X == b.X && a.Y == b.Y;

public i32 Main() {
    Vec2 a = Vec2(1, 2);
    Vec2 b = Vec2(3, 4);
    Vec2 r = (a + b) * 2;
    return r == Vec2(8, 12) ? 42 : 1;
}
```

- Top-level operators cover binary `+ - * / % == != < <= > >= & | ^ << >>`, unary `- ! ~`, and conversions
  written `Target operator as(Source value)`.
- Operators resolve on exact concrete types and need a nominal struct/enum operand; built-in numeric,
  string, bool, and scalar-enum operations are never shadowed.
- `!=` derives from `==` unless an explicit `!=` exists. Structural equality invokes matching operators
  element-wise at every nominal level, using explicit `!=` for `!=` and otherwise `==`.
- User-defined `+=`/`-=`/etc. work on Copy nominal locals and pure field chains with one operator call and
  one assignment; built-in compound operators remain numeric-only, and non-numeric struct, payload-enum,
  and scalar-enum places without a matching operator report `E0323`; compound buffer indexing is rejected.
- Conversions are explicit: built-in numeric `as` casts come first, then exact `(source, target)` lookup.
  There are no implicit or chained conversions.
- Operator calls clone with generics, participate in normal reachability/inlining, and may use buffers,
  ownership, and views in their bodies. Operators have no compile-time evaluation or generic-inference
  role.

### Importing modules, delegates, closures, and C interop

- `using Namespace;` imports a whole namespace; `using Path.Join;` imports one symbol; `using Math as M;`
  creates a namespace alias (`M.Sqrt`, `O.Option.Some`).
- Current-namespace declarations win over imports, whole imports come before selective ones, and aliases
  work only in explicit qualified paths. Invalid or ambiguous imports fail.
- Every `using` path's first segment names a library root; `using Base64;` auto-loads that module and its
  dependencies, and transitive imports load their roots through `--lib`/`--lib-dir`. A matching library
  file still auto-loads when an input declares only a subnamespace under that root
  (`namespace Base64.Client;`); when no library file exists, a root covered by a provided namespace
  (`namespace A.B;` with `using A.B;`) remains a whole-namespace import. Explicit source files declaring
  the root namespace skip auto-loading.
- `delegate` declares a nominal first-class function type (`public delegate i32 Transform(i32 value);`).
  Generic delegate declarations take ordinary unbounded type parameters and may return `void`
  (`public delegate R Transform<T, R>(T value);`, `public delegate void Visit<T>(T item);`). Concrete
  type positions instantiate them with explicit concrete type arguments only (`Transform<i32, str>`);
  used instances monomorphize lazily and cache into ordinary 16-byte Copy concrete delegates, while
  unused templates and instances produce no clones or symbols. Same-template/same-argument uses share
  one instance. Concrete generic delegate values work in locals and mutable slots/reassignment, by-value
  and `in` parameters, returns, struct fields (including generic structs), functions and methods
  (including generic owner/own and const-generic contexts), interface/impl signatures, calls, ternaries,
  assignments, expected-type function references/literals/closures, and nested concrete generic-delegate
  parameter/return types.
- Top-level functions and function literals (expression or block body) convert to a delegate when the
  expected type is known.
- Delegates live in struct fields, pass, return, and call directly or through fields. Non-capturing
  literals carry a zero environment; delegates cannot cross the C ABI. Internal thunks are cached per
  target function and concrete delegate instance, and their link names include a collision-free
  delegate mangle (`Gg...` stable template+arguments; legacy `G<id>:`; defensive `Gp...` placeholders)
  so distinct instances get distinct reachability-only symbols; shared exports remain plain wrappers.
- Generic delegate limits: type arguments are explicit and all-or-nothing (`E0502`); declaration type
  parameters are ordinary and unbounded only (const parameters or bounds report `E0700`); const
  arguments report `E0901`; invalid arguments report `E0503`/`E0704`; delegate values remain rejected as
  generic type arguments (`E0704`, including nested generic delegates), array elements, enum payloads,
  views, constants, `ref` parameters, and C ABI/export/extern signatures (`E0704`). Instantiated
  signatures that substitute to an unsupported delegate value type (such as an array) report `E0700`.
  Delegate types have no methods, variadics, defaults, or overloads, and there is no default
  type-argument inference in type positions. Delegate declarations cannot be exported or extern.
  Symbolic delegate placeholders in generic/interface signatures use alpha-aware contracts, and generic
  method own parameters are inferred from concrete generic delegate arguments. `Option` and `Result`
  export `Mapper<T, U>` delegate templates and `Map`/`MapErr`/`AndThen` callback methods that
  use these generic delegates.
- Capturing closures reuse delegate syntax and expected types: `(i32 x) => x + base` copies enclosing
  numeric/bool/enum/struct values into a stack environment and stays non-escaping.
- Captured snapshots are read-only; `in delegate` parameters are callable without copying out; local
  delegate slots support synchronous recursion.
- Heap and escaping closures are out of scope.
- `extern` calls and `unsafe` functions require `unsafe`. `export` functions accept and return `void`,
  numeric scalars, or numeric-only structs.
- Linux aggregate calls follow System V AMD64. On Windows x64, direct by-value struct passing covers
  1/2/4/8-byte numeric structs; larger ones use by-reference or sret.
- `--shared` emits a Linux `.so` or Windows DLL. Methods cannot be exported or extern, and `Args`
  built-ins are unavailable in shared mode.

## Libraries

Use `using Stack;` to load the growable [Stack library](lib/README.md#stack).
`mut Stack.Stack<i32> values = Stack.New::<i32>();` creates an empty stack.
`values.Push(42)` adds an item; `values.Pop(ref result)` removes it into a mutable local.

The compiler installs `.nife` libraries in ten groups. `using Base64;` auto-loads the module and dependencies from the toolchain; `using Base64.Encode;` and `using Base64 as B;` load the same module through selective and alias forms.

`std` is built in, and an explicit source file declaring a library's root namespace skips auto-loading that library. `nifec --list-libs` lists modules; `--lib Name` loads explicitly; `--lib-dir DIR` overrides the library directory.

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

`Window`, `Image`, and `Ppm` depend on `Graphics`; `Json` on `Utf8`; `Vector` and `Quaternion` on `Math`. `Neat` has no Nife library dependencies: it renders XML+CSS UI markup and CSS natively through its own GTK 3/Win32 helper (`libneatui.so`/`neatui.dll`) without `WebFrame` or asset packs. Optional repeatable `webview`/`webframe` elements embed the platform WebView.

`WebFrame` is the lower-level WebView pages and `.nwap` pack library; its ABI v3 helper supports custom/frameless title bars and native window controls on Linux and Windows (`lib/WebFrame.nife` window wrappers plus `window.nife.window`), see [lib/README.md](lib/README.md#webframe-window-controls), [tools/neat/README.md](tools/neat/README.md), and [plans/neat-native-ui.md](plans/neat-native-ui.md). The Arc Nife plugin adds a drag-and-drop Neat UI editor and project creator on the same markup.

The Nife Installation Manager is maintained separately at [DauphinDM/nife-installation-manager](https://github.com/DauphinDM/nife-installation-manager). It is not built or packaged by Nife releases.

## Examples

`cmake --build build --target examples` builds all examples for `linux-x64` and `windows-x64` under `build/examples/`. Individual targets are `example_<name>`. Commands use Linux paths.

- `landscape [out.bmp]`: 800x450 sunset-lake software rasterizer (`lib/Graphics.nife`); writes a top-down
  32-bit BMP, default `landscape.bmp`; no graphics driver needed.
- `preview`: 640x360 SDL2 window with an orbiting software-rendered planet; needs SDL2. `--test` renders 3
  frames with a dummy driver and checks RGB readback.
- `crystal`: 800x500 OpenGL compatibility window with crystal, orbit rings, and starfield; needs SDL2 and
  OpenGL. `--test` verifies 3 frames by RGBA readback.
- `vulkan_scene`: 800x600 Vulkan 1.0 crystal and shard scene with depth buffer; GLSL sources embed as
  SPIR-V in `lib/Vulkan.nife`. Needs SDL2 and a Vulkan loader/device interactively; `--test` verifies 3
  offscreen frames at 640x360.
- `bmp grayscale|invert|rotate in.bmp out.bmp`: uncompressed 24/32-bit `BI_RGB` BMPs, top-down or
  bottom-up, 64 MiB input cap; writes a top-down 32-bit BMP.
- `wc`: streaming stdin lines, words, and bytes in 16 KiB chunks; handles NUL bytes and split lines.
- `codec base64|unbase64|hex|unhex|crc32 <text>`: encodes to stdout or decodes raw bytes with no added
  newline.
- `stats <i32 ...>`: prints count, minimum, median, and maximum; an even count averages the two middle
  values.
- `terrain [out.ppm]`: 320x180 procedural island map from seeded noise, elevation colors, and slope
  shading; default `terrain.ppm`.
- `tone [out.wav]`: 1.5 s mono 44.1 kHz PCM WAV with three triangle waves; default `tone.wav`.
- `generics`: generic structs, functions, and methods; prints `generics: ok`.

## Engine plugin

`engine/` holds a .NET 10 C# host that loads a Nife gameplay library with `NativeLibrary` and draws 12 entities on three rings in a 960x600 SDL2 and OpenGL window. `engine/gameplay.nife` exports eight C-ABI functions in namespace `Gameplay`: `EntityCount`, `EntityKind`, `EntityX`, `EntityY`, `EntityZ`, `EntityScale`, `EntitySpin`, and `EntityColor`.

```sh
cmake --build build --target engine_plugin
./build/engine/host/NifeEngine --plugin ./build/engine/linux-x64/libgameplay.so --test
# NifeEngine: loaded plugin with 12 entities; verified 120 simulated frames
```

Building `engine_plugin` requires the .NET 10 SDK; interactive use needs SDL2 and OpenGL. Space pauses, Left/Right sets time scale 0.125x to 4x, and Esc quits. See [engine/README.md](engine/README.md).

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
usage: nifec --target <linux-x64|windows-x64> -o <output> [--shared] [--lib-dir DIR] [--native-dir DIR] [--lib Name ...] <input.nife> [other.nife ...]
       nifec --list-libs [--lib-dir DIR]
```

`--target` and `-o` are required. `--shared` emits a C-ABI shared library. `--lib` loads explicitly; `--lib-dir` overrides the library directory; `--native-dir` overrides the native helper directory (which is otherwise discovered next to `nifec`); `--list-libs`, `--version`, and `--help` inspect the toolchain.

`Args` built-ins are unavailable in shared mode; methods cannot be exported or extern. Output never overwrites an input file, including through symlink or hardlink. Exit codes are 0 for success, 1 for compile/emission/write errors, and 2 for invalid command lines. Diagnostics include `path:line:column`, severity, and a message.

## Development and tests

Run `ctest --test-dir build --output-on-failure`. C++ units cover emitters, layout, ABI, matching, ownership, and generics; Python integration covers applications, libraries, struct interop, the engine host, and OpenGL/Vulkan.

Optional tests report skip 77 when prerequisites are missing. Window readback uses SDL dummy drivers or offscreen rendering. Windows tests compile both targets and run via Wine; native Windows execution is unverified. Test outputs use temporary directories.

More commands: [tests/README.md](tests/README.md).

## Limits

- No optimizing IR, general register allocator, variadic native calls, classes, user-defined destructors,
  or general lifetime annotations.
- Generic operators, operator traits, custom precedence, implicit conversions, and C ABI operators are
  unsupported.
- Owned structs and fixed arrays move as whole values. Individual owned fields and elements can be
  borrowed or replaced, but cannot be moved out or dropped separately.
- Move aggregates and delegates cannot be compared structurally; arrays and Move values, enums, `bool`,
  `str`, and non-numeric structs cannot cross the C ABI.
- Generic type arguments and enum payloads must be Copy. Constants are top-level or block-scoped
  numeric/`bool`/`str` values only.
- Const generics accept only `i32` parameters with literal, negative, named/local constant,
  const-parameter, and inline-expression arguments (top-level arithmetic/bitwise/left shift/unary;
  parenthesized comparisons, equality, short-circuit logical, ternary, right shift, numeric casts,
  boolean/float literals, and `!`), plus `[T; N]` inference for array lengths, repeat counts, and
  patterns. Interface required/default and impl methods accept own non-const type parameters and
  `const N: i32` parameters, with no const bounds, defaults, or variadic lists; contract/override
  limits remain as documented in [lib/README.md](lib/README.md). `E0508` is retired; generic interfaces
  and generic impl headers remain `E0234`, and generic declarations cannot be `export` or `extern`
  (`E0507`).
- Generic delegates accept explicit concrete type arguments in type positions only, with ordinary
  unbounded type parameters. Delegate values remain invalid as generic type arguments, array elements,
  enum payloads, views, constants, `ref` parameters, and C ABI values; delegate methods, variadics,
  defaults, overloads, default type-argument inference, and C callbacks are unsupported. `Option` and
  `Result` `Mapper` callbacks use the supported generic delegates; see
  [lib/README.md](lib/README.md#option-and-result).
- Fixed arrays support Copy elements; owning arrays are fixed-length values, not growable containers. The
  `Stack` library provides growable owned storage.
- Match pattern bindings support local `mut` copies; `in`/`ref` pattern bindings, `mut _`, and `mut`
  before non-binding paths or structs remain unsupported (`E0431`).
- Native Windows execution is unverified; Windows tests compile both targets and run binaries through
  Wine.

## Documentation

- [lib/README.md](lib/README.md): built-ins, ownership, native calls, libraries, and full diagnostics/edge
  cases.
- [examples/README.md](examples/README.md): commands, controls, outputs.
- [engine/README.md](engine/README.md): host, exports, build notes.
- [packaging/README.md](packaging/README.md): packages, repositories, Windows packaging.
- [tests/README.md](tests/README.md): tests, optional checks, benchmarks.
- [src/README.md](src/README.md): source map; [shaders/README.md](shaders/README.md): Vulkan GLSL.
- [plans/performance.md](plans/performance.md): performance log.
- [CHANGELOG.md](CHANGELOG.md): release changes.
