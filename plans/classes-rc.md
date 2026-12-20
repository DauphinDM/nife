# Classes and deterministic reference counting (Issue #9)

Status: proposed on `dev/classes-rc-plan` (base `development` at `321aab1`). Stage 1 is conditional on passing Gate G3 in Stage 0; no compiler source is changed until that evidence exists.

## Goal

Add nominal heap-allocated `class` reference types with deterministic, opt-in reference counting, weak handles for cycle breaking, and no tracing GC. Classes should fit Nife's existing struct/enum method syntax and explicit `in`/`ref`/value modes, own private immutable-capacity buffers, support nullable upgrade without implicit null, and remain internal to Nife with strict C ABI/FFI rejection. Programs that do not use classes must keep their existing bytes, runtime behavior, and zero-RC runtime footprint.

## Current findings

- The type system has no class kind: `Type::Kind` is fixed at `src/frontend/ast.h:14`, `Program` contains only structs, enums, functions, and templates (`ast.h:343-352`), and `Function::linkName()` formats free functions and methods as `Namespace.Owner$Method` (`ast.h:325-336`). `in`/`ref` are the only non-value modes (`ast.h:91`); `this` is already a hidden first receiver for struct/enum methods.
- `interface` and `impl` are rejected with `E0210` via `skipUnsupportedItem` (`src/frontend/parser.cpp:405-432`, `:1612-1615`). `parseStruct` already supplies the method grammar, hidden `In`/`Ref` receiver, visibility, and generic owner-type-parameter pattern to copy (`parser.cpp:659-749`).
- Struct fields cannot hold `buffer` (`E0319`) and payload enum fields cannot (`E0426`), so classes are the first type allowed to own buffers and recursively drop fields. Value structs stay Copy types; adding class handles to them would pull RC into every struct copy and is deliberately excluded from this milestone.
- Ownership analysis already has live/moved/maybe-moved buffer flow, explicit `drop`, reassignment RHS-before-drop ordering, and non-escaping local views (`src/frontend/ownership.cpp`, `src/frontend/sema.h:12-20`). It has no class handle facts, temp ownership model, nullable narrowing, or RC annotations.
- Code generation drops only buffer slots through a vector of buffer owners (`src/codegen/codegen.cpp:4482-4487`); scope/return/loop drops and return staging use that list. No type-driven drop plan exists. Runtime helpers are emitted on demand through the pending call-target loop (`codegen.cpp:6629-6647`), which is the natural place to schedule per-class helpers.
- The allocator in `src/codegen/runtime_memory.cpp` already returns 16-byte-aligned data, zero-fills on request, reuses cached blocks, and has shared-library locking (`runtime_memory.cpp:51-236`). Its buffer header sits immediately before the returned pointer, and `$Buffer.Drop` is null-safe. There is no class allocator, reference count, weak handle, or per-class drop helper.
- C ABI checks are centralized in `sema.cpp:4395-4462` and native/extern checks in `sema.cpp:4464-4489`; all reject unsupported owning/aggregate types before codegen. Class handles must be rejected there rather than reaching `abi.h`. `abi.h` classifies value aggregates only.
- Gate G3 requires two concrete multi-owner use cases, a measured prototype within the copy-overhead budget, a 16-byte header, and an acceptable weak/cycle design (`plans/memory-model.md:308-323`, `:460`). There is no `tests/bench/mem_shared_probe.nife` and no `research/rc-feasibility.md` in this checkout, so Stage 0 is a real entry gate, not a formality.

## Scope and non-goals

**In scope for the first release of this plan:** non-generic classes; single explicit constructor; scalar/`str`/enum/struct/strong class/`weak`/`C?`/private `buffer` fields; instance methods with read-only and `mut` receivers; strong and weak reference counting; nullable upgrade with flow narrowing; class identity equality; deterministic reverse-field destruction; RC trace and OOM test hooks; internal scalar ABI; C ABI/FFI rejection; native executable usage; then generic classes in Stage 2.

**Not in scope:** tracing GC or a cycle collector; inheritance/subtyping/virtual dispatch; interfaces, traits, `impl` blocks, default methods, or interface-object RC (separate language work); static methods, method overloading, constructor overloading, constructor delegation, field initializers, or generic methods with their own type parameters; arrays/slices/collections of classes; generic functions or value structs/enums parameterized by class handles; closures/delegates/event handlers; finalizers or user-defined destructors; automatic move syntax for classes; atomic counts or a thread-safety model; owned strings or changes to `str`/`buffer`/`Arena`; C ABI class/pointer/weak interop.

## Language and memory design

### Declarations, constructors, fields, and methods

`class` is a nominal reference type. A class body contains fields, one constructor, and instance methods. A representative shape:

```nife
public class Node {
    private i32 value;
    private weak Node parent;
    private Node? next;
    private buffer pixels;

    public Node(i32 value, weak Node parent, Node? next, buffer pixels) {
        this.value = value;
        this.parent = parent;
        this.next = next;
        this.pixels = pixels;
    }

    public i32 Value() => this.value;
    public mut void SetValue(i32 value) { this.value = value; }
}
```

- **Fields.** Fields follow struct visibility (private by default), natural-alignment layout, and declaration order. Allowed field types are existing scalar/`str`/scalar-enum/payload-enum/value-struct types, `C` (non-null strong class handle), `C?` (nullable strong handle), `weak C`, and `buffer`. `str` remains a non-owning pointer. Class handles are not `isAggregate`; they are 8-byte pointer values and cannot be embedded in value structs, enum payloads, buffers, or local views.
- **Buffer fields.** `buffer` fields must be private and are initialized exactly once by the constructor. They cannot be reassigned, dropped explicitly, or exposed as local views. Methods may mutate buffer contents through existing checked indexing/`Buffer.Write*` and borrow the field directly for call arguments; the pointer and capacity never change while the object is alive, so aliases cannot invalidate a field pointer. Capacity changes require constructing a new object.
- **Constructor.** Exactly one constructor per class is required: optional `public`/`private` (default private), the class name, parameter list, and no return type. Its body is only a sequence of `this.Field = expr;` statements, one per field, in field declaration order. It cannot read `this`, call methods on `this`, return early, branch, declare locals, or let `expr` mention `this`; `expr` uses constructor parameters and ordinary expressions/functions only. This avoids a partial-construction escape state and definite-assignment machinery. Constructor arguments are evaluated left to right before entry; the body allocates first, then evaluates and stores each field expression in declaration order. OOM before all fields are initialized terminates with no unwinding (Nife has no recoverable exceptions).
- **Methods.** Methods use the struct/enum method grammar: optional visibility, optional `mut` receiver, return type, name, parameters, and block or `=>` body. The hidden receiver is `In` for read-only methods and `Ref` for `mut` methods. It is passed as the class handle value, not as the address of the caller's handle slot. A borrowed receiver may read fields, call read-only methods, and read buffer contents; a `mut` receiver may assign non-buffer fields, call `mut` methods, and mutate buffer contents. The receiver handle itself cannot be rebound: `this = ...` in a class method, and assigning an `in`/`ref` class parameter, are rejected. Methods cannot be `export`, `extern`, static, or `unsafe`; class method symbols are internal Nife functions (`Namespace.Class$Method`; generic forms follow the existing `$g<count>$<args>$` encoding). No implicit class-to-interface or virtual-dispatch ABI is introduced.
- **Access roots.** Class field access, field assignment, and method calls require an lvalue root: a local, parameter, `this`, a field chain rooted there, or a narrowed nullable local. Rvalue member/method access (for example `Node(...).Value()` or `Make().Field`) is rejected consistently with existing receiver rules. `Weak.Upgrade` results must be stored in a local, field, return, or by-value argument before being tested or dereferenced; `if (Weak.Upgrade(w) != null)` is rejected rather than creating an unowned temporary. Class handles are not supported as ternary or `match` expression results in v1.

### Object layout and reference-count protocol

Every object is allocated as one block through the existing allocator. `handle` points at the payload; the 16-byte control header is immediately before it:

| Address | Field |
| --- | --- |
| `handle - 16` | 64-bit strong count |
| `handle - 8` | 64-bit weak count |
| `handle + 0` | payload: fields in declaration order, natural alignment |

- Allocation requests `16 + round16(payloadSize)` zeroed bytes via the existing allocator core. The returned base is 16-byte aligned; the class header occupies its first 16 bytes and `handle = base + 16`, so the payload is 16-byte aligned and trailing padding is zero. The existing buffer header sits before the base and is used only for allocator ownership; class field drops never treat a class handle as a `buffer`.
- Construction initializes `strong = 1`, `weak = 1`. The implicit weak count represents the strong owner and keeps the header and payload allocation alive until strong destruction finishes.
- Copying a strong handle retains: increment `strong` (saturating at `UINT64_MAX` so overflow leaks rather than freeing early). Overwriting or dropping an owned strong handle releases: decrement `strong`; if it becomes zero, call the concrete class's cold drop helper. A nullable strong handle checks for zero before retain/release. Creating a weak handle from a strong or weak handle increments `weak`; copying a weak handle does the same. Releasing a weak handle decrements `weak`, and when it reaches zero calls `$Rc.Free(handle)`, which invokes `$Buffer.Drop(handle - 16)`.
- The per-class cold helper destroys fields in reverse declaration order: owned `buffer` fields call `$Buffer.Drop`; strong class fields release; `C?` fields release if non-zero; weak fields release weak; scalar/struct/enum/`str` fields have no drop action. After fields are destroyed it releases the implicit weak count (not a `Weak.Release` call), and frees only if `weak` becomes zero. No user code runs during destruction, so field destruction cannot re-enter or resurrect the object. A strong cycle therefore never reaches zero and leaks; `weak` is the only cycle-breaking mechanism.
- Counts are non-atomic by design. Nife has no language thread-safety model; all class graphs must stay on one thread. Atomic counts, thread-safe shared classes, and cross-thread message transfer are future explicit features, not retrofits.

### Ownership, copies, and borrows

- An owned `C` local/field/parameter holds one strong count. `C` is never null; `null` cannot initialize, assign to, compare with, or return as `C`. `C?` is a nullable strong handle; non-null values own one strong count. `weak C` is a nullable weak handle: an empty weak handle is the zero pointer, and a non-empty dead weak handle retains only the header allocation and can be upgraded to `C?` (null if strong is zero, new strong count if live). No implicit dereference or implicit conversion from `weak C` to `C` exists.
- For v1 the expression ownership convention is deliberately simple: reading a strong/weak/nullable handle as a **value** produces an owned copy (retain or weak increment, null-safe); constructing, returning from a call, or upgrading produces an owned value. Method/field receivers, `in`/`ref` arguments, identity comparisons, and null tests use borrowed reads with no count change. Storing an owned expression transfers its count to the destination; reassignment evaluates and retains the RHS first, then releases the old destination, then stores, so self-aliasing is safe. Temporary constructor/call results are consumed by their owning context or released if discarded. Last-use move elision is an optional later optimization, not part of correctness.
- Parameters keep Nife's modes: by-value `C`/`mut C`/`C?`/`weak C` copies a counted handle that the callee owns and drops at exit; `in C` and `ref C` borrow the object for the call with no count change. `ref C` permits object mutation/mut methods but cannot rebind the caller handle. Borrowed class handles may be copied into an owned local/field or returned because that operation retains a new strong count; this is safe and differs intentionally from affine buffers. `ref weak` is rejected in v1; weak handles are passed by value or `in`. Local views (`in`/`ref T x = owner`) remain limited to buffers and non-generic structs and do not apply to classes.
- `drop x;` and reassignment extend to owned class/`C?`/`weak C` locals and by-value parameters. `drop` releases and marks the slot moved; `in`/`ref` parameters, fields, and borrowed/nullable-upgraded temporaries cannot be dropped. Reassignment requires a mutable owner binding and uses the same RHS-first, retain-new-before-release-old sequence. `c = c` is rejected like buffer self-assignment. Flow analysis tracks live/moved/maybe-moved states for these slots so double drop and branch/loop use-after-drop remain diagnosed.
- When a method call or field write goes through a nested field receiver (for example `a.child.Method(...)`), the receiver object is retained for the call duration when it is not protected directly by a caller root, because argument evaluation or an alias can replace the field before the call. Direct local/parameter/`this` roots are protected by existing call borrow rules and need no extra pair. Buffer-field indexing and writes are always bounds-checked and use the immutable field pointer; calls may conservatively invalidate codegen proof facts.

### Nullable upgrade and narrowing

- Add the builtin `Weak.Upgrade(w)` for any concrete class type: argument `w` is read with an implicit/explicit `in` borrow without copying weak; result is owned `C?`. Upgrade returns null if strong is zero (including an empty weak handle), otherwise retains and returns the live strong handle. Because counts are non-atomic, no check/increment race exists under the single-thread assumption.
- Non-null facts are tracked only for local `C?` variables. `if (x != null)`, `if (x == null)`, `while (x != null)`, and early-exit forms narrow the corresponding branch to strong `C`; joins intersect facts and loops use a fixed point. Direct assignment resets the fact according to the RHS (`C` sets non-null, `C?`/`null` sets nullable). Nullable **fields are not narrowed in place**: copy the field to a local `C?`, retaining it, then test the local; this prevents aliases from changing the field between check and use. Using `C?` where `C` is required without a proof is `E0807`.
- Identity equality supports `C == C`/`!=` and `C? == C?`/`!=` plus `C? == null`/`!= null`; strong `C` comparisons with `null` are rejected (`E0806`). Comparisons borrow operands and never change counts. No ordering, casts, pointer arithmetic, or implicit `C?` to `C` conversion is added.

### Generics

Stage 2 adds generic class templates using the existing G2 clone/cache pattern: `class Box<T> { ... }` uses owner type parameters in fields, constructor, methods, and bytecode-free concrete layout. Type arguments are restricted to the existing concrete non-owning allowlist (integer/float/bool/`str`/concrete structs/scalar and payload enums/nested allowed generic instances). `void`, `buffer`, any class/weak/nullable class handle, uninstantiated templates, and type parameters are rejected as class template arguments in v1, and class handles remain rejected as arguments to existing generic functions/structs/enums. A generic class may still declare explicit class and buffer fields independent of `T`, and self-recursive fields such as `Node<T>` are handles and do not create layout cycles.

Concrete class instances are created lazily and cached; unused templates and instances emit no symbols. Methods and constructors use the concrete class type, with collision-free constructor/drop helper symbols derived from the same generic mangling. Methods cannot declare their own type parameters (`E0508`), matching generic enum/struct method rules. Generic-derived class handles remain rejected at C ABI/export/extern boundaries. Generic classes over class handles are deferred until generic owning containers/type categories are designed.

### ABI, FFI, and native app usage

- Internal class/`C?`/`weak` handles are one 64-bit `INTEGER`-like scalar on both System V AMD64 and Windows x64. Constructors return the handle in `RAX`; methods take the hidden receiver as their first scalar argument; by-value class arguments use ordinary scalar registers/stack, and structs containing classes are forbidden so `abi.h` value-aggregate classification is unchanged. Helper symbols obey the project's `enterFrame`/`leaveFrame` alignment, Windows shadow space, and argument-register conventions.
- Class types, nullable class handles, and weak handles are rejected in every `export` or `extern` signature, class method/constructor cannot be exported or extern, and they remain rejected transitively through value structs/enums/generic-derived types. No `Class.Pointer`/raw-handle builtin, cast, or unsafe conversion is added in v1. Passing a raw pointer via existing `Buffer.Pointer` escapes remains the user's unsafe contract; it cannot keep a class object alive.
- Native Nife executables use classes normally for scene/asset caches, shared mutable objects, and parent/child graphs with weak back-edges. A native app owns its single-threaded object graphs and must drop the last strong handle before process exit to get deterministic destruction. `--shared` plugins may use classes internally behind plain scalar/struct/buffer exports, but exported functions must not expose handles; the host must serialize calls that could touch a shared class graph. The existing C# engine plugin remains unchanged and is regression-tested. A small `examples/classes.nife` demonstrates shared buffers, weak parent links, and deterministic cleanup.

### Diagnostics

Reuse existing expression, visibility, receiver, mode, borrow, drop, and generic codes where the condition is identical (`E0310`, `E0320`, `E0331`, `E0360`-`E0363`, `E0373`, `E0401`-`E0408` where applicable, `E0501`-`E0508`, `E0600`-`E0602`, `E0610`). Add class-specific `E0800`-`E0810` codes so existing meanings do not drift:

| Code | Condition |
| --- | --- |
| `E0801` | Invalid class declaration, duplicate/unknown class type, unsupported or escaping field type, non-private buffer field, or layout size overflow. |
| `E0802` | Missing/multiple/invalid constructor or malformed constructor body (not exact declaration-order field assignments, `this` used in an initializer, missing field, early return). |
| `E0803` | Duplicate/colliding class member, field, constructor, or method name. |
| `E0804` | Unknown field, constructor, or method on a class/narrowed class value. |
| `E0805` | Private class field/method/constructor accessed outside its declaring scope. |
| `E0806` | Invalid null/weak operation: `null` to strong `C`, strong-to-null comparison, dereference of weak, unbound temporary upgrade in a test/dereference, or invalid class conversion. |
| `E0807` | Nullable strong handle `C?` used where non-null `C` is required without a non-null proof. |
| `E0808` | Invalid class mutation/receiver: whole `this` assignment, reassignment of borrowed class parameters, buffer-field assignment/drop after construction, or invalid weak borrow mode. |
| `E0809` | Class handle in unsupported context: value-struct/enum/buffer field, ternary/match expression result, cast, non-class generic type argument, or class template argument outside the allowed type set. |
| `E0810` | Class type or class helper crosses a C ABI/export/extern boundary. |

## Compiler, runtime, and codegen design

### Frontend contract

- Add `ClassDef` alongside `StructDef`/`EnumDef` with name, namespace/usings, visibility, fields, constructor, methods, concrete id, layout size/alignment, generic template origin/type args, and deterministic field-drop metadata. Add `Program::classes` and `classTemplates`, and transfer them through multi-file merging in `driver.cpp`. Add `Type::Kind` entries for strong, nullable, and weak class handles with `classId`/type arguments; class types are 8-byte scalar handles and never aggregates, and `is64Bit`, `sizeOf`, and scalar ABI/slot helpers must treat them as 8-byte integers while codegen rejects their use in value aggregates.
- Add `class`, `weak`, and `null` as reserved tokens, a class parser, `ClassDef`/constructor AST nodes, nullable/weak type parsing (`C?` postfix and `weak C` prefix), `this.Field = expr;` constructor-assignment parsing, hidden receivers for class methods, and weak upgrade/identity/null expressions. Extend generic type validation/mangling stubs only enough to reject classes in existing generics until Stage 2.
- Extend sema with class lookup/privacy, field layout (including class payload rounded to 16 and header constants), constructor validation, methods (`E0401`-`E0408` reuse), conversions/narrowing, class flow facts, and RC ownership annotations. Keep the no-class path byte-for-byte semantic. Ownership flow for class locals/fields/params must cover branches, loops, short-circuit conditions, returns, `break`/`continue`, and explicit drop/reassign; class expression annotations must expose whether a value is borrowed, owned, weak, nullable, fresh, or a transfer so codegen does not infer ownership from syntax alone.
- Enforce all C ABI/FFI exclusions at the existing `sema.cpp` boundary checks before codegen, including fields of export/extern-facing structs/enums and generic-derived class types.

### Runtime helpers

- Refactor the allocator in `runtime_memory.cpp` into a reusable internal allocation core so `$Class.Alloc` can share free-list/cache/mmap/VirtualAlloc logic while preserving existing `$Buffer.New`/`$Buffer.NewUninitialized`/`$Buffer.Drop` generated bytes and messages exactly. `$Class.Alloc(payloadBytes)` allocates zeroed `16 + payloadBytes`, sets strong/weak to 1/1, and returns `base + 16`; failure uses status 101 and exact stderr `class allocation failed\n`. Buffer OOM/negative-size messages remain unchanged.
- Add `runtime_class.cpp` (new, linked through `CMakeLists.txt`) and declarations in `runtime.h` for `$Class.Alloc`, `$Rc.Free(handle)` (calls `$Buffer.Drop(handle-16)`), and the optional trace helpers. On-demand emission in `codegen.cpp` must schedule only helpers reachable from the program so class-free binaries contain no `$Class`/`$Rc` symbols.
- Per-class constructor and cold drop helpers are generated internal functions with deterministic mangled symbols distinct from user method symbols (`$Class.Ctor.<mangled>` and `$Class.Drop.<mangled>`). Constructors spill parameters around allocation, initialize fields in declaration order, transfer/move buffer fields and counted class values without leaks, and return the owned handle. Drop helpers use frame storage across nested release calls and protect the handle across calls.
- Strong retain/release use inline fast paths (increment; decrement and branch to the cold class drop helper), with explicit null checks for nullable handles. Weak retain/release/upgrade use inline check/count paths with calls only to `$Rc.Free`. The implementation must spill all live values across release/drop calls, keep return values staged across owner drops, clear proof caches on any Class call/drop/release, and exclude class/weak/nullable locals, methods, constructors, and class-returning calls from existing inlining, loop-register placement, and proof/constant folding in v1.

### Test/debug hooks

- `--rc-trace` is an opt-in `nifec` test flag that replaces inline RC operations with traced wrappers only for modules that use classes. It writes deterministic lines to stderr in the form `<event> <qualified-class>` (or `<event> <qualified-class>.<field>` for `buffer-drop`), with no addresses or timings. Events are `alloc`, `retain`, `release`, `destroy`, `buffer-drop`, `weak+`, `weak-`, `upgrade-hit`, `upgrade-miss`, and `free`. Per-class constructor/drop helpers emit the `destroy`, `buffer-drop`, and `free` events when tracing is enabled. The event sequence reconstructs every count change, is identical on Linux and Wine for the same fixture, and produces no output or helper code when absent. Trace is a test/diagnostic facility, not a runtime ABI.
- `--rc-fail-alloc N` is an opt-in compile flag for deterministic OOM tests: the Nth class allocation in that module jumps to the class allocation fail stub, which exits 101 with `class allocation failed\n`; it never affects `Buffer.New` and emits no counter data when absent. Flags are validated and documented as internal test hooks; normal programs, non-class programs, and binaries without the flags are unchanged.

## Staged work packages and ownership

File ownership is exclusive within each parallel wave; packages in the same stage that reuse a file are serialized by the "Depends on" column and may start only after the previous owner has landed and the conductor has integrated the file. The conductor owns shared interface decisions, integration, cross-package contract changes, final CMake conflict resolution, and reporting; specialists do not edit files outside their package. No two packages write the same file concurrently. Tests requiring Wine are serialized through the existing CTest Wine resource lock.

### Stage 0: Gate G3 evidence (blocking)

| Package | Specialist role | Owned files | Depends on | Deliverable |
| --- | --- | --- | --- | --- |
| WP0.1 Gate G3 spike | `orchestra-implementer` | `research/rc-feasibility.md` (new), `tests/bench/mem_shared_probe.nife` (new), `tests/bench.py` (registration only) | none | Build two concrete multi-owner workloads that arenas/owned buffers cannot serve: a shared scene-asset cache (many nodes strong-reference one buffered mesh, cache holds weak entries) and a parent/child graph with strong child edges and weak parent back-edges. Record manual baseline versus a throwaway measured RC prototype (not landed; scratch branch/worktree allowed) with the real 16-byte header/retain/release/weak protocol: designated copy-light workload median overhead must be at most 10% over manual baseline with 11 runs/3 warmups on Linux, header exactly 16 bytes, acceptable allocator/free behavior, and acceptable cycle/weak behavior. Run the prototype/fixtures for Linux and Wine correctness where available; record compile/binary deltas and a PASS/FAIL verdict in the research note. No compiler source changes. If FAIL, stop: issue #9 remains deferred and no later package starts. |

### Stage 1: Non-generic classes and deterministic RC core

| Package | Specialist role | Owned files | Depends on | Deliverable |
| --- | --- | --- | --- | --- |
| WP1.1 Class frontend | `orchestra-implementer` | `src/frontend/token.h`, `src/frontend/lexer.h`, `src/frontend/lexer.cpp`, `src/frontend/ast.h`, `src/frontend/parser.h`, `src/frontend/parser.cpp`, `src/frontend/sema.h`, `src/frontend/sema.cpp`, `src/frontend/ownership.cpp`, `src/frontend/generics.h`, `src/frontend/generics.cpp`, `src/driver/driver.cpp` | WP0.1 PASS | Add class/nullable/weak types, tokens, parser/constructors/methods, class layout and field rules, semantic checks, diagnostics `E0800`-`E0810`, nullable narrowing, class RC/drop/reassign flow annotations, C ABI/FFI/generic rejection, and multi-file class transfer. Do not edit codegen/runtime/tests/docs or add generic class instantiation yet. |
| WP1.2 Class runtime | `orchestra-implementer` | `src/codegen/runtime.h`, `src/codegen/runtime_memory.cpp`, `src/codegen/runtime_class.cpp` (new), `CMakeLists.txt` (only adding `runtime_class.cpp` to `nife_core`) | WP0.1 PASS; disjoint from WP1.1 | Refactor allocator core without changing existing buffer helper bytes/messages; implement `$Class.Alloc`, `$Rc.Free`, trace helpers, and deterministic class OOM path; preserve shared-module allocator locking and both target ABIs. Unit/codegen integration waits for WP1.3. |
| WP1.3 Class lowering and RC insertion | `orchestra-implementer` | `src/codegen/codegen.cpp`, `src/codegen/codegen.h`, `src/codegen/class_codegen.h` (new), `src/codegen/class_codegen.cpp` (new), `src/codegen/x64.h`/`x64.cpp` (only if an encoder is missing), `src/driver/driver.cpp` (only `--rc-trace`/`--rc-fail-alloc` plumbing after WP1.1 landed), `CMakeLists.txt` (only adding `class_codegen.cpp`) | WP1.1 and WP1.2 | Lower class construction, methods, field reads/writes, strong/weak/nullable RC operations, weak upgrade, nullable tests, drop/reassign/scope/return/loop cleanup, per-class ctor/drop helpers, receiver call protection, proof invalidation, and trace/OOM plumbing. Preserve class-free output and keep helpers lazy. |
| WP1.4 Class tests, traces, OOM, app, benchmark | `orchestra-implementer` | `tests/unit/class_tests.cpp` (new), `tests/classes.py` (new), `tests/cases/classes_*.nife` (new), `tests/compile_fail/class_*.nife` (new), `tests/apps/classes_*.nife` (new, including `classes_app.nife`, trace/leak fixtures, and dedicated OOM fixtures), `examples/classes.nife` (new), `tests/bench/mem_class_probe.nife` (new), `tests/bench.py` (register class fixture after WP0.1), `CMakeLists.txt` (register class unit, `classes_runtime`, `nife_example(classes)`) | WP1.3 | Add positive lifecycle/methods/buffer/weak/narrowing/flow/ABI-internal/trace/leak fixtures, compile-fail diagnostics, exact refcount trace assertions, deterministic `--rc-fail-alloc` OOM assertions on Linux and Wine, reuse/cleanup app checks, example, and paired class benchmark against the manual baseline. |
| WP1.5 Stage 1 verification | `orchestra-verifier` | no source ownership | WP1.4 | Build Release, run focused and full tests on Linux and `--require-windows` (Wine) checks, inspect trace/OOM output, verify non-class binaries byte parity and no RC symbols, run paired benchmarks, report exact commands/results/skips. |
| WP1.6 Stage 1 review | `orchestra-reviewer` | no source ownership | WP1.5 | Review the integrated diff for double release, missing retain, use-after-free across calls/aliases, header/weak-count off-by-one, constructor/drop order, nullable narrowing holes, buffer-field lifetime holes, C ABI bypasses, and non-class regressions. Findings go to owning packages; no reviewer edits. |

### Stage 2: Generic class templates

Stage 2 starts only after Stage 1 passes WP1.5/WP1.6 and the conductor records the Stage 1 gate.

| Package | Specialist role | Owned files | Depends on | Deliverable |
| --- | --- | --- | --- | --- |
| WP2.1 Generic class frontend | `orchestra-implementer` | `src/frontend/ast.h`, `src/frontend/parser.h`, `src/frontend/parser.cpp`, `src/frontend/generics.h`, `src/frontend/generics.cpp`, `src/frontend/sema.h`, `src/frontend/sema.cpp`, `src/driver/driver.cpp` | Stage 1 gate | Parse/validate generic class templates, lazy concrete clones, allowed type-argument checks, owner-parameter methods/constructors, concrete layout/drop metadata, uninstantiated-template exclusion, collision-free mangling, and multi-file offsets. Do not edit codegen/tests/docs. |
| WP2.2 Generic class lowering | `orchestra-implementer` | `src/codegen/codegen.cpp`, `src/codegen/class_codegen.h`, `src/codegen/class_codegen.cpp` | WP2.1 | Emit per-instantiation ctor/drop helpers and methods with concrete class ids/symbols; enforce reachability/no unused templates; preserve class-free output and class handle scalar ABI. |
| WP2.3 Generic class tests | `orchestra-implementer` | `tests/unit/class_generic_tests.cpp` (new), `tests/cases/classes_generic_*.nife` (new), `tests/compile_fail/class_generic_*.nife` (new), `tests/classes.py` (generic cases only after WP1.4), `CMakeLists.txt` (register generic class unit) | WP2.2 | Cover generic class fields/methods/constructors, self-recursive class fields, lazy instance caching, mangling collisions, unused templates absent, class/buffer/weak type-argument rejections, and ABI/export rejection. |

### Stage 3: Documentation, final verification, release gate

| Package | Specialist role | Owned files | Depends on | Deliverable |
| --- | --- | --- | --- | --- |
| WP3.1 Documentation and Gate G3 record | `orchestra-scribe` | `README.md`, `src/README.md`, `tests/README.md`, `examples/README.md`, `CHANGELOG.md`, `plans/memory-model.md`, `plans/language-completeness.md`, `plans/rust-parity.md`, `plans/README.md` | WP1.6 and WP2.3 verified | Document syntax, constructors, fields, modes, weak/nullable rules, no-GC cycle leaks, single-thread/non-atomic contract, C ABI restrictions, native app and `--shared` usage, test hooks, diagnostics, and deferred features. Amend `plans/memory-model.md` Gate G3 with WP0 evidence, the 16-byte header result, and the decision to authorize this plan; record results in completeness/roadmap docs. Do not change source. |
| WP3.2 Final verification | `orchestra-verifier` | no source ownership | WP2.3, WP3.1 | Run the full verification commands below on Linux and Wine, including class-free byte parity, class-free symbol absence, leak/trace/OOM fixtures, generic classes, existing suites, and paired benchmarks. |
| WP3.3 Final integrated review | `orchestra-reviewer` | no source ownership | WP3.2 | Review all Stage 1 and Stage 2 changes together for RC/ownership/ABI/generics/regression risks; return findings to owners and require re-verification of fixes. |

## Verification and tests

Run from the repository root after building Release:

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
ctest --test-dir build --output-on-failure
python3 tests/classes.py --nifec build/nifec --require-windows
python3 tests/run_tests.py --nifec build/nifec --filter class --require-windows
python3 tests/applications.py --nifec build/nifec --require-windows
python3 tests/libraries.py --nifec build/nifec --require-windows
python3 tests/struct_abi.py --nifec build/nifec --require-windows
python3 tests/engine.py --nifec build/nifec --require-windows
python3 tests/bench.py --nifec build/nifec --filter mem_shared_probe,mem_class_probe,mem_moves,alloc,buffer --runs 11 --warmup 3
```

`tests/classes.py` owns the class-specific runs that need compiler flags: it compiles a trace fixture with `--rc-trace` and compares its exact stderr event sequence; compiles with `--rc-fail-alloc 1` and `--rc-fail-alloc 2`, runs the native executable, and expects status 101 with exact stderr `class allocation failed\n`; checks that the same fixtures without flags emit no trace/RC helpers; and executes the class app and example on Linux and Windows/Wine. All Windows-target results are Wine checks unless explicitly run on native Windows; native Windows remains unverified.

Required coverage:

- **Unit (`class_tests.cpp`, later `class_generic_tests.cpp`):** lexer/parser AST shapes, class type/field layout and 16-byte header constants, constructor order diagnostics, `E0801`-`E0810`, method/receiver/privacy/mode rules, nullable narrowing joins and assignment resets, drop/reassign flow, multi-file lookup, class-free codegen symbol absence, class helper/mangling uniqueness, lazy generic instances, allocation/drop helper ABI metadata, and C ABI rejections.
- **Positive cases:** constructor/all-field initialization and argument/field evaluation order; local/parameter/field/return/argument copies; mutable reassignment/self-alias; explicit drop and reinitialization; loop/branch/`break`/`continue` cleanup; reverse field drop order; buffer fields moving into objects, content mutation, and buffer release on object destruction; methods with `in`/`ref`/by-value/mut receivers; nested receivers and receiver lifetime across argument calls; weak create/copy/drop/empty, upgrade hit/miss, multiple weak handles, self-weak edge, parent-child weak back-edge, strong-cycle leak until `weak` break; nullable narrowing in `if`/`else`/early-return/`while` with invalidation on assignment; identity equality; internal ABI calls with mixed scalars/structs/handles and register exhaustion; generic class instances (Stage 2).
- **Compile-fail cases:** invalid class/duplicate names, unsupported/public buffer fields, missing/multiple/malformed/out-of-order constructors, `this` escape from constructor and method rebinding, unknown/private/colliding members, null-to-strong and weak dereference, unbound upgrade temporary, unnarrowed nullable/field narrowing, immutable or borrowed reassignment, buffer-field reassignment/drop, class in struct/enum/buffer/ternary/match/cast/generic contexts, export/extern/class-method export rejection, and generic own-method type parameters.
- **Refcount traces and leaks:** exact `--rc-trace` sequences for alloc/retain/release/destroy/buffer-drop/weak+/weak-/upgrade hit/miss/free across copy, assignment, call, return, field store, nested object, buffer field, and cycle cases; trace-confirmed zero live objects after normal exit and after breaking a weak cycle; strong-cycle leak documented by trace (no destroy/free until cycle broken).
- **OOM:** `--rc-fail-alloc 1` and `2` exit 101 with exact stderr on both Linux and Wine; class allocation failure does not alter buffer allocation messages, and no destructors/unwinding are expected on fatal OOM.
- **Race/alias regression:** shared object fields and buffer contents, alias argument mutation of a field receiver, self-assignment, repeated weak upgrade/release, multiple weak holders releasing last, object freed only after last weak, and buffer pointer reuse after object drop. Tests are single-threaded; no thread-safety claim is tested.
- **Baseline preservation:** representative class-free binaries (`wc`, `generics`, and existing memory fixtures) are byte-identical to `321aab1` or the recorded pre-change baseline; class-free modules contain no `$Class`/`$Rc` symbols; existing `libraries`, `applications`, `struct_interop`, and `engine` checks pass unchanged; no unrelated benchmark regresses beyond the project's paired threshold (3% paired, 5% hard ceiling).

## Acceptance criteria

1. WP0.1 records **G3 PASS** with two concrete workloads, measured copy overhead at most 10% on the designated copy-light workload versus manual baseline, exact 16-byte header, acceptable weak/cycle behavior, and no GC fallback. Otherwise this plan stops with no source changes.
2. Every class instance has a 16-byte control header (`strong` at `handle - 16`, `weak` at `handle - 8`), 16-byte-aligned payload, deterministic reverse-field destruction, and exact retain/release/weak/free behavior confirmed by trace tests and the integrated review.
3. Non-generic classes support the declared syntax, single declaration-order constructor, fields/methods, strong nullable class handles, weak handles, `Weak.Upgrade`, local nullable narrowing, identity equality, `drop`/reassignment flow, and private immutable-capacity buffer fields. Unsupported forms produce the planned diagnostics and never silently copy/free.
4. Strong cycles leak by design unless a weak edge breaks them; weak upgrades are null after strong reaches zero and never dereference destroyed fields; counts are non-atomic and documented single-threaded only.
5. Class/weak/nullable types are rejected at all C ABI/export/extern and unsupported value/generic boundaries with clear diagnostics; class methods and constructors remain internal; native app and `--shared` wrapper regressions pass.
6. Stage 2 generic classes satisfy lazy instantiation, concrete layout/drop helpers, allowed type-argument restrictions, collision-free symbols, unused-template absence, and the same RC/ABI rules; if Stage 2 fails, Stage 1 can ship without generic classes and the limitation is recorded.
7. Class-free programs remain byte-identical (or within the recorded baseline rule), emit no RC helpers or trace/OOM code, and pass all existing suites on Linux and Windows/Wine. New class tests, trace/OOM/leak checks, and paired benchmarks pass on Linux and Windows/Wine with explicit Wine reporting.
8. Full integrated review has no unresolved correctness, memory-safety, ABI, or regression finding; documentation and the Gate G3 amendment match verified behavior.

## Assumptions and unresolved blockers

- **G3 evidence is currently missing.** No `mem_shared_probe` fixture or feasibility note exists in the checkout. WP0.1 is the only authorized preparatory package; Stage 1 must not start until its PASS is recorded. This is the sole blocking dependency for implementation.
- In autonomous mode the conservative defaults are: non-atomic 64-bit saturating counts; single-threaded object ownership; no GC or cycle collector; strong `C` non-null; nullable strong `C?` values arise from `Weak.Upgrade`, `null`, or a non-null `C` conversion, never implicit null; weak handles nullable and non-owning; no inheritance/interfaces/virtual dispatch; classes final; one constructor with declaration-order initializer assignments; private immutable-capacity buffer fields; no class type arguments in existing generics; and no raw-pointer class access. If a default conflicts with a later requirements decision, revise this plan before source work.
- `class`, `weak`, and `null` become reserved keywords in the lexer. Existing valid programs using those words as identifiers would need renaming; the repository currently has no such `*.nife` identifiers, and source compatibility is otherwise preserved.
- New diagnostics occupy the unused `E0800`-`E0810` range; existing codes are not renumbered and `E0700`-`E0704` remain reserved for arrays (issue #8). Drop/flow diagnostics reuse existing `E0373`/`E0601`/`E0602`/`E0610` semantics where they already describe the condition.
- `--rc-trace` and `--rc-fail-alloc` are internal compiler test hooks, not stable user runtime APIs; they must not affect builds that omit them. `--shared` allocator locking remains only for allocator state; it does not make class counts thread-safe.
- Windows verification in this repository is Wine execution plus compilation; native Windows execution is not available here. Benchmarks measure Linux native timings; Windows/Wine results are correctness-only and are not claimed as performance measurements.
