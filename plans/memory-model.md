# Nife memory model: less ceremony without a GC

## Executive decision

Nife should keep deterministic, non-tracing memory management as a core property, but it should stop asking users to write Rust-style `in`/`ref` ceremony when the compiler already knows the answer. The recommended direction is **affine ownership plus local scope-inferred views, with explicit shared or bulk-allocation escape hatches added only when measurements justify them**:

1. **Near-term (Waves 0-1): make owning buffers less demanding.** Infer call-site argument modes from parameter declarations while keeping explicit modes valid, allow consuming by-value buffer parameters, allow `drop x;` and reassignment on mutable owners, allow moves out of enclosing scopes, and replace the current name-only `moved` flag with flow-sensitive definite/possible move and initialization analysis. No runtime or ABI change is required for this.
2. **Near-term, independent library package:** add a checkpoint/frame `Arena` library over one owned slab buffer. This delivers most of the practical value of scoped allocation for games, servers, and parsers now, without changing the `buffer` representation or `Buffer.Drop`.
3. **Next compiler milestone (Wave 2), after the move analysis:** add non-escaping local views (`in T v = owner;`, `ref T v = owner;`) with inferred lexical regions, shared-read versus exclusive-mutable borrow checking, and non-lexical last-use loan ends. No lifetime annotations are written. Buffer and whole-struct views have zero runtime representation cost beyond a pointer/descriptor.
4. **Gate 2B, not automatic:** add a built-in `slice` view type for byte ranges only if real workloads and a library integration path prove it pays for its type and bounds-check surface. Arrays and generic `view<T>` wait for arrays/generics.
5. **Deferred and gate-bound:** tracing GC is rejected for the core language. Reference-counted classes/strings/buffers (RC) are the chosen deterministic mechanism if the classes roadmap produces a demonstrated multi-owner need; they must pass a measured cost gate, use weak references for cycles, and stay opt-in. Owning buffer fields in structs are the right long-term answer for containers but require move-only aggregate types and drop glue; they are a separate, gated milestone, not part of the first implementation.

This plan authorizes Waves 0-2 for implementation after normal branch and review setup. RC, owned aggregate fields, and any language-level `arena` syntax are design directions with explicit decision gates; do not start those source changes from this plan until their gates pass and this plan is amended with measured evidence and an ownership table for the new files.

## Goal and intended user-visible behavior

The goal is a memory model that is **easier to use than Rust's ownership and borrow system without giving up deterministic release, fast startup, quick compilation, small binaries, or memory safety**. Concretely:

- A function declaration is the single source of truth for `in`, `ref`, or owned/consuming parameters. Call sites may omit the mode; the compiler infers it and reports the same mutability/variable/conflict errors. Existing explicit `in`/`ref` calls continue to compile.
- A function can consume an owned buffer parameter, return it, drop it, or reassign a mutable owned local/parameter. Users can move a buffer from an outer scope into an inner declaration. Moving in one branch is diagnosed as "possibly moved" rather than silently accepted or diagnosed as definitely moved.
- Users do not write lifetimes. A local `in`/`ref` view is valid only while the compiler-proven loan of its owner is live; views cannot escape their function or be stored in owned places. A mutating view is exclusive. A shared view permits concurrent reads.
- Temporary allocation for a frame/request can use an explicit checkpoint arena without making every buffer arena-allocated or adding a GC. Owning buffers remain the default and the only form accepted by `Buffer.New`/`Buffer.Drop`.
- Existing programs keep their behavior except where a previously rejected program becomes valid (`buffer` by-value parameter, buffer reassignment, move from an outer scope, omitted call-site mode). No existing valid program changes meaning.

Explicit non-goals for the first implementation waves:

- No tracing GC, finalizers, root scanning, write barriers, or a managed runtime in the core compiler.
- No mandatory lifetime annotations, no Polonius-style full borrow checker, and no returning references/views with inferred caller lifetimes.
- No general arrays or slices over arbitrary element types in Wave 2; only byte slices are proposed under Gate 2B, and arrays/generic views wait for arrays and generics.
- No buffer/array fields in structs, no payload-enum buffers, no generics over owning types, and no user-defined destructors in Waves 0-2.
- No change to `str`'s non-owning pointer representation, no implicit clone on assignment, and no change to `Buffer.New` zero-fill guarantees.
- No change to C ABI/export signatures in Waves 0-2. Buffer ownership remains internal to Nife.

## Current model: findings and exact anchors

### Types, modes, and syntax

- `Type` has fixed kinds plus `Struct`, `Enum`, and `PayloadEnum` (`src/frontend/ast.h:14`). `Mode` is only `Value`, `In`, or `Ref` (`ast.h:79`), and `Expr` carries `mode`, `indirect`, and `take` flags (`ast.h:143-157`). `Stmt::VarDecl` has only `isMut`, type, name, initializer, and slot (`ast.h:205-220`). There is no reference/view type, no array type, no class type, and no slice representation.
- `parseType` recognizes only scalar names, `str`, `buffer`, or a named struct/enum (`src/frontend/parser.cpp:112-143`). `parseMode` recognizes `in`/`ref` only as a prefix (`parser.cpp:145-147`). Parameters use `parseMode` then `parseType` (`parser.cpp:398-417`), with no `mut` modifier for by-value parameters. Local declarations parse either `mut` or a bare type and always require an initializer (`parser.cpp:474-485`); there is no local `in`/`ref` binding. Call arguments parse an optional mode and otherwise default to `Value` (`parser.cpp:990-1005`).
- `class` is not implemented; `impl`/`interface` are rejected through `skipUnsupportedItem` (`src/frontend/parser.cpp:159-177`, `:730-731`). The README lists owned buffer/array fields, arrays/slices beyond buffers, classes, user-defined destructors, and general lifetime annotations as not implemented (`README.md:297`).

### Ownership, moves, and drops

- The only owning type is `buffer`. A local buffer is an owner at its declaration scope; `checkOwner` accepts only a `Var` whose local mode is `Value`, or a call expression returning a fresh buffer (`src/frontend/sema.cpp:901-914`). Everything else in an ownership-transfer position reports `E0371` ("cannot transfer ownership of a borrowed buffer or an ambiguous expression").
- A move marks `LocalInfo.moved = true` (`sema.h:18-25`, `sema.cpp:913`). That flag is permanent for the local and is not path-sensitive. Reading the local afterward reports `E0373` (`sema.cpp:1567`). Conditionals and loops mutate the same shared `LocalInfo`, so a move in one branch or in a loop body affects the state seen on all later paths; there is no "may be moved" state.
- Moving an outer-scope buffer into a nested-scope declaration is prohibited by `E0372` (`sema.cpp:907-910`). Returning an outer-scope buffer is allowed because the function exits; note that the current `checkOwner` only marks a local moved when it is found in `scopes_.back()`, so return lowering relies on zeroing rather than a global move-state update (`sema.cpp:911-913`).
- Buffers cannot be reassigned (`E0374`, `sema.cpp:1710`), cannot be discarded as expression statements (`E0376`, `sema.cpp:2027-2029`), cannot be produced by a ternary (`E0375`, `sema.cpp:1742-1744`), and cannot be match-expression results (`E0432`, `sema.cpp:1989`). There is no explicit drop operation and no way to release early except ending a nested scope.
- Buffer parameters must be `in` or `ref`; a by-value buffer parameter is rejected with `E0370` (`sema.cpp:2201-2203`). Consequently a function cannot consume an owned buffer; it can only borrow a caller's buffer or return a newly created buffer. This is a larger capability limit than the syntax suggests.
- Binding mutability is separate from ownership. Only a `mut` local (or a `ref` parameter) is mutable for `ref` borrowing; by-value parameters are immutable (`sema.cpp:2228`). There is no way to declare a consuming parameter that is also mutable at the binding level.
- Sema assigns ownership transfer at the syntactic position: `VarDecl` initializers and `Return` expressions call `checkOwner` for buffer types only (`sema.cpp:2006-2021`, `:2034-2045`). Other types never carry ownership state.

### Borrows and mode repetition

- Call-site argument modes must match parameter modes exactly (`E0360`, `sema.cpp:1049-1054` for calls, `:1333-1342` for methods). Borrow arguments must be variables (`E0361`), a `ref` borrow requires a mutable local (`E0362`), and passing the same variable twice in one call is rejected if either use is `ref` (`E0363`) (`sema.cpp:890-899`, `:1054-1063`, `:1342-1350`). Borrow conflicts are checked only within the argument map of one call.
- Indexed buffer access synthesizes `in`/`ref` modes and runs the same borrow check (`sema.cpp:917-937`), which is why `mut buffer` is needed for writes. Method receivers synthesize a hidden first parameter with `Mode::In` for read-only methods and `Mode::Ref` for `mut` methods (`parser.cpp:369-373`); receiver mutability is enforced with `E0406`/`E0407`, and explicit `ref p.X`/`in p.X` field borrows remain rejected (`E0361`).
- A buffer parameter borrowed as `in`/`ref` cannot be returned or moved (`E0371`). The borrow ends when the call returns. There are no local reference bindings, so there is also no lexical view, slice/view syntax, or non-lexical borrow-end tracking.
- `str` is an immutable, non-owning, NUL-terminated pointer. Struct copies copy the pointer; no drop or ownership action exists for `str` (`plans/structs-m2.md:24`, `lib/README.md:88`). The only string-to-owning-buffer path is an explicit copy such as `Str.ToBuffer`/`Bytes.Slice`.

### Structs, enums, and the ownership boundary

- Struct fields allow numerics, `bool`, `str`, enums, or nested structs; `void` and `buffer` are rejected with `E0319` (`src/frontend/sema.cpp:590-599`). Payload enum fields reject `void` and `buffer` with `E0426` (`sema.cpp:563-568`). Therefore there are no owning aggregates, no container structs, and no arrays of owning values. `tests/compile_fail/struct_buffer_field.nife` covers the struct-field rejection.
- Value structs are copied by value and have no drop entry (`plans/structs-m2.md:21`, `:70`). Struct methods, by-value parameters/returns, and aggregate ABI already work for non-owning fields (`plans/structs-m2.md:7-12`, `src/frontend/ast.h:222-260`). Making a struct contain a buffer would require a new move-only value category, recursive drop glue, partial-move policy, and ABI rules; it cannot be added by relaxing `E0319` alone.
- `str` fields are safe today only because `str` has no owning producer beyond literals, process arguments, and copies. A future owned/COW string type must not silently become a `str` without defining its lifetime; this is a design constraint on later RC/COW work.
- Generics currently exclude `buffer` type arguments and buffer fields to avoid exactly this drop/move machinery (`plans/generics.md:11`, `:69-72`, `:92`). Generic containers and `Option<buffer>`/`Result<buffer, str>` are blocked by the same boundary.

### Code generation, runtime, and allocator

- Lowering tracks owners with a lexical vector `owners_` of local slots. A buffer `VarDecl` pushes its slot (`src/codegen/codegen.cpp:4956`); scope exit drops all slots added since entry (`genScope`, `codegen.cpp:4861-4888`); return drops all owners after staging a return value (`codegen.cpp:5005-5017`); loop `break`/`continue` drop back to the loop's owner count (`codegen.cpp:5208`); `dropOwners` loads each slot and calls `$Buffer.Drop` (`codegen.cpp:3745-3755`).
- A move marks `Expr::take` in sema. Lowering reads the pointer, then clears the source frame slot to zero (`codegen.cpp:3276-3289`). Since `$Buffer.Drop` checks for a null pointer before reading the header (`src/codegen/runtime_memory.cpp:190-195`), zeroed moved slots make lexical drops safe without a separate drop flag. Parameters are not added to `owners_`, which is consistent with buffer parameters currently always being borrowed.
- `$Buffer.New` and `$Buffer.NewUninitialized` allocate through generated runtime code; `$Buffer.Length` reads a 64-bit length stored at `data - 8`; `$Buffer.Drop` releases through the same header (`runtime_memory.cpp:2903-2912`). The private 16-byte header stores capacity at `data - 16` and visible length at `data - 8` (`runtime_memory.cpp:165-190`).
- The allocator keeps global free-list state in generated writable data. Small blocks up to 64 KiB - 16 are kept in a singly linked list with best-fit scanning; two medium slots (up to 512 KiB + 4 KiB - 16) and two large slots (up to 2 MiB + 4 KiB - 16) are retained; larger blocks go directly to `munmap`/`VirtualFree` (`runtime_memory.cpp:38-40`, `:51-188`, `:190-236`). Reused `Buffer.New` blocks are zero-filled over the requested length; `Buffer.NewUninitialized` skips zeroing and is unsafe-gated (`builtins.h:23-25`, `lib/README.md:31-32`).
- Executables use the lockless allocator path; `--shared` modules guard free-list mutation with a spinlock (`runtime_memory.cpp:24-36`, `:77-79`, `:131-132`, `:203-230`). The runtime has no per-thread allocator and no thread-safety language model. `Buffer.Pointer` merely returns the data address (`runtime_memory.cpp:2916-2918`; `lib/README.md:34`), and native code can retain it without compiler knowledge.
- Generated code already has enough pointer-level infrastructure for buffer views (a `buffer` value is its data pointer) and indirect local/param handling for non-buffer modes (`Expr.indirect`, `src/codegen/codegen.cpp:227-234`, `:1695-1697`). It has no general drop-glue machinery for aggregates, no refcount runtime, and no managed heap.

### FFI and unsafe contract

- Native calls require `unsafe` (`E0380`, `sema.cpp` call checking around `:1070`), and `Buffer.NewUninitialized` is unsafe-gated. Native `extern` buffer parameters are only `in`/`ref` and pass the raw data pointer without a length (`lib/README.md:329-331`). Native declarations cannot return `str` or `buffer` (`E0382`, `sema.cpp:2130`) and exported functions reject buffers (`E0391`/`E0393`). The compiler cannot check pointer size, retention, aliasing, or native writes through an `in` pointer; that is explicitly documented as the user's verification responsibility (`lib/README.md:331`).
- Allocator concurrency is only about the free list. Two threads sharing a Nife buffer or a `Buffer.Pointer` value have no language-level synchronization or aliasing guarantee (`plans/performance.md:103`). RC and views must not claim thread safety that the language does not enforce.

### Existing test coverage and gaps

- Positive ownership coverage is concentrated in `tests/apps/ownership.nife` (move into a mutable local, `in`/`ref` forwarding, loop-created buffers, `break`/`continue` drops, and content checks), `tests/cases/structs_by_value_ownership.nife` (buffer drops on struct returns, nested-scope reuse and pointer checks), `tests/cases/buffer_uninit.nife`, and `tests/cases/buffer_alloc.nife`. The allocator is additionally stressed concurrently by `tests/engine.py`'s shared-library probe, and `tests/bench/alloc.nife` is the 200k-allocation benchmark.
- Generated rejection tests in `tests/applications.py:118-130` cover `E0360`, `E0361`, `E0362`, `E0363`, `E0371`, and `E0373`; `Buffer.NewUninitialized` outside unsafe is covered at `tests/applications.py:165-171`. Relevant flat compile-fail files include `struct_buffer_field.nife` (`E0319`), `struct_borrow_member.nife` (`E0361`), `struct_borrow_temp.nife`/`struct_borrow_temp_return.nife` (`E0361`), `struct_by_value_ref_param.nife` (`E0362`), `struct_call_mode_mismatch.nife` (`E0360`), `method_borrow_conflict.nife` (`E0363`), and `method_mode_mismatch.nife` (`E0360`). There is no `tests/compile_fail/ownership/` directory in this checkout; the ownership-related compile-fail cases are flat files plus generated cases.
- There are no direct fixtures for `E0370`, `E0372`, `E0374`, `E0375`, or `E0376`; those restrictions exist in sema and docs but are not individually pinned by compile-fail files. There is no test for conditional or loop-path moves, moving an outer local into an inner scope, reassignment after drop, double drop, drop order across returns/breaks, or a by-value buffer parameter. There are no local refs, views, slices, or buffer-field tests because the syntax/semantics do not exist.
- Test drivers already compile and run positive cases and compile-fail cases on Linux and Windows targets (`tests/run_tests.py`), with Wine execution when available, and `tests/README.md:71-87` documents `--require-windows`. Native Windows execution is not verified by the repository; Windows claims must be stated as Wine-verified only.

### Performance baseline relevant to memory decisions

- The current allocator is already fast for cached small buffers: `plans/performance.md:71-103` records `alloc` going from 937.109 ms to 1.909 ms, and later passes refined medium/large cache slots (`plans/performance.md:1498-1504`). A new allocator or GC cannot justify itself by replacing this free list; arena/region work must reduce allocation *counts*, peak memory, or per-frame library/distribution overhead.
- Libraries still allocate temporary buffers on hot paths where a caller-owned/checkpoint allocation would avoid repeated `Buffer.New`/`Drop`: `Sort.Ascending` allocates `hist` and `temp` per call (`lib/Sort.nife:97-98`), while `Json` APIs return offsets/lengths into caller buffers rather than borrowing a slice. The Vulkan renderer already hand-builds a 512-byte frame arena inside a state buffer and reduced 13-19 transient allocations per offscreen frame (`plans/performance.md:362-370`), which is direct evidence of demand for a reusable arena.
- Compiler compile-time and binary-size baselines matter: existing plans treat compile median, generated binary bytes, and non-target runtime regressions as acceptance data (`plans/performance.md:15-24`, `:1498-1504`). Any move/borrow analysis or runtime type must be measured against those, not only against runtime throughput.

## Candidate models compared

| Candidate | What it improves | Main costs and failure modes | Fit for Nife |
| --- | --- | --- | --- |
| 1. Refine affine single-owner buffers | Removes call-site mode repetition and most rejections that annoy users; enables consuming functions, early drop, reassignment, path-correct moves; preserves deterministic release and existing ABI. | Real flow analysis in an AST-only compiler; codegen must handle moves of outer locals/params and drop-before-store carefully; no sharing or slices; buffer fields still require aggregate drop glue. | **Adopt first.** Lowest runtime risk, direct ergonomics win, zero allocator/ABI change. |
| 2. Scope/region-inferred views | Local aliases, slices of buffers/structs, read-only sharing and exclusive mutation without lifetime syntax; views are zero-cost pointers/descriptors; enables safer APIs and zero-copy parsers. | Escape and alias analysis across calls/loops/methods; returning views needs lifetime relations and is excluded; reborrow and temporary rules are subtle; generic views wait for generics; slice type needs new builtins/API surface. | **Adopt local views in Wave 2; gate byte slices.** No annotations, no escaping views. |
| 3. Deterministic reference counting | Shared ownership and classes/strings with immediate deterministic destruction, no tracing pauses; fits future classes and COW value types. | Per-copy retain/release cost and object header; ARC optimization is hard without an IR; weak handles/cycles; non-atomic counts are unsound with threads, atomic counts cost more; needs destructor/drop glue and ABIs. | **Opt-in, gated for classes/strings later.** Do not convert `buffer` to RC; no GC replacement. |
| 4. Arena/checkpoint allocators | Bulk free, bump allocation, low per-object overhead, ideal for frame/request/parser temporaries; deterministic; trivial memory-safety story inside the slab. | Fixed capacity or chained blocks; reset invalidates offsets invisibly to the compiler; stale reads within a slab; no per-object destructor; growth/overflow policy; not suitable for long-lived or variable-lifetime objects. | **Adopt now as a library.** Language `arena` blocks only if evidence shows syntax/safety is needed beyond library checkpoints. |
| 5. Tracing GC or ownership+GC hybrid | Easiest graph/shared mutation; cycles handled automatically. | Stop-the-world or concurrent pauses; barriers; root maps/stack maps; multi-MB runtime and startup; pinning/FFI complexity; conflicts with no-GC/tiny-binary identity and deterministic frame budgets. C#/.NET already supplies GC on the engine host side. | **Reject for core.** An optional host-managed boundary is already possible through the C# engine; no in-core GC runtime. |
| 6. Full linear/borrow checker, Polonius-like lifetimes, lifetime inference | Proves complex returned/aliasing borrows safely and catches more at compile time. | Lifetime annotations or whole-program inference; high diagnostic/compile-time cost; substantial checker complexity; fights the chosen low-ceremony direction. | **Reject full system.** Use local inferred loans and explicit owned/shared alternatives instead. |

### Why not GC, and why not make arenas the whole model

A tracing GC would solve sharing and cycles, but it changes the product: managed runtime size/startup, pauses in frame loops, write barriers, stack/register root maps in the direct AST-to-x64 backend, pinning rules for every `extern` call and exported ABI, and finalizer/drop interactions with existing buffer zeroing and FFI. Go and .NET accept those costs for their own value propositions; Nife's current value proposition is deterministic native behavior and very small static syscall-only binaries. A hybrid GC would add all of the memory-model complexity of ownership plus GC barriers and two object worlds. The engine host already uses C#/.NET on the other side of the shared-library boundary, so GC-based app-layer object graphs already have a home without putting a collector in every Nife executable.

Arenas are not a replacement for owning buffers either: long-lived caches and request-scoped data with different lifetimes need individual release. The plan therefore keeps `Buffer.New`/`Drop` as the default, adds arena checkpoints for bounded-lifetime work, and keeps `Buffer.New`/`Drop` independent from arena slabs. A buffer allocated from the global allocator must never be dropped by arena reset, and an arena offset must never be passed to `$Buffer.Drop`.

### Rejected alternatives

These are explicit non-goals, not deferred work hidden behind a vague "later":

- **Tracing GC or ownership+GC hybrid in the core**: rejected for pauses, runtime size/startup, root-map/barrier complexity, and FFI pinning; C#/.NET already covers managed app graphs at the engine host boundary.
- **Making `buffer` reference-counted or copy-on-write by default**: rejected because it changes the successful move-only contract, adds count overhead to every copy, and complicates `Buffer.New` zeroing and `Buffer.Drop`. If COW is ever added, it belongs to a new value-type name (for example an owned string) sharing an opt-in RC runtime.
- **Implicit clone on assignment**: rejected because it hides allocation and copy traffic and destroys the deterministic move story. Explicit copies (`Bytes.Slice`, `Str.ToBuffer`, or a future named clone API) are required.
- **Atomic refcounts for all classes**: rejected for the first RC milestone because Nife has no thread-safety model and atomic operations tax every copy; a future thread model needs explicit thread-safe shared types, not universal atomic counts.
- **A tracing cycle collector for RC**: rejected as the worst of both worlds here; cycles are broken with weak references and otherwise leak, which is deterministic and documented.
- **A full lifetime/Polonius checker or lifetime annotations**: rejected for annotation burden, diagnostics complexity, compile-time cost, and the absence of an IR; local inferred loans plus non-escaping views cover the useful cases without returned-view lifetimes.
- **A language-level arena block or allocator-tagged buffers now**: rejected until library adoption proves a need. It would add syntax and buffer-header/ABI complexity before there is evidence that library checkpoints are insufficient.
- **Duplicate all `Buffer.*` builtins for `slice` as part of the slice gate**: rejected to avoid parallel APIs before a real overload/conversion/generic design exists.
- **Relaxing `E0319`/`E0426` to allow buffer fields or payloads without a Move type/drop-glue design**: rejected because raw copies would double-free immediately.

## Recommended model in detail

### Wave 1: affine buffer ergonomics

#### 1. Call-site mode elision

**Syntax.** Parameter declarations remain authoritative:

```nife
private i32 Read(in buffer data) => data[0];
private void Update(ref buffer data, i32 value) { data[0] = value; }
private buffer Consume(buffer data) => data;       // owned by value
private void MutateOwned(mut buffer data) { data[0] = 1; }

Read(data);                  // inferred in
Update(data, 7);             // inferred ref; data must be mutable
buffer moved = Consume(out); // inferred owned move
```

Explicit modes stay legal and checked: `Read(in data)` and `Update(ref data)` are unchanged. Omitting a mode is inferred only when the resulting parameter mode is `In` or `Ref`. A parameter with `Mode::Value` accepts an omitted mode; an explicit `in`/`ref` on a by-value parameter still reports `E0360`. The parser does not need a new argument representation: an omitted argument has `Mode::Value`, which sema interprets as "unspecified" for a non-`Value` parameter. Explicit `Mode::In`/`Mode::Ref` that differs from the parameter remains `E0360`.

**Semantics and checks.** Use one shared helper for free functions, methods, builtins, and constructor arguments (constructor arguments are by value and should not infer borrows). For each argument whose parameter mode is `In` or `Ref` and whose parsed mode is `Value`:

1. Check the expression with the expected parameter type.
2. Set the argument's mode to the parameter's mode.
3. Run `checkBorrow` and the per-call conflict check exactly as if the mode had been written.

A missing mode on a non-variable expression for an `in`/`ref` parameter reports `E0361` ("borrow requires a variable"), not a silent temporary. A missing mode that resolves to `ref` on an immutable variable reports `E0362`. A missing mode on an explicit mutable argument that conflicts with itself or another argument reports `E0363`. Methods keep `E0406` for rvalue/implicit receiver mutability and use the same argument inference for explicit arguments. Builtin `ref` parameters such as `Buffer.Write32` therefore accept `Buffer.Write32(data, ...)` and enforce that `data` is mutable.

**Compatibility/test updates.** Existing explicit library code is untouched. Tests that currently rely on *omitting* a mode to produce `E0360` become valid under inference and must be repurposed to use an explicitly wrong mode: `tests/applications.py:122` (`Buffer.Length(b)`), `tests/compile_fail/struct_call_mode_mismatch.nife` (the `TakeRef(p)` half), and `tests/compile_fail/method_mode_mismatch.nife` (`p.AddIn(q)`). Keep one explicit-mismatch case for each of free function, method, and builtin. Add positive cases for omitted `in`, omitted `ref`, and explicit modes still accepted.

#### 2. Owned parameters and `mut` value parameters

**Syntax and semantics.** A buffer parameter without `in`/`ref` is an owned by-value parameter and consumes its argument. Add an optional `mut` modifier before the type for by-value parameters:

```nife
private void Reset(mut buffer data) {
    data[0] = 0;                 // mutable binding
    Buffer.Write32(data, 0, 9);  // inferred ref, allowed
}
private buffer Forward(buffer data) => data; // data moved out to caller
```

Rules:

- `buffer b` (owned, immutable binding): reading, `in` borrowing, returning/moving, and dropping are allowed; `ref` borrowing and byte writes are not.
- `mut buffer b` (owned, mutable binding): all owner operations and `ref` borrowing are allowed. `mut` is a binding modifier, not an ABI mode; `in`/`ref` combined with `mut` on the same parameter is diagnosed with a new code `E0611`.
- The parameter is initialized as an owner on function entry and added to the callee's drop set. If it is moved out (returned or forwarded), its slot is zeroed and the callee's scope-exit drop is a no-op. If not moved, it is dropped at function exit.
- At an owned buffer argument position, a call expression that returns a fresh buffer is accepted directly. A local/owned parameter variable is moved (`take`) and its source slot zeroed. A borrowed parameter or borrowed view is rejected with `E0371`. An ambiguity such as a non-call expression that is not a variable remains `E0371` until a later language feature defines ownership for ternaries/match results.
- Native `extern`/`unsafe` declarations keep the current restriction: buffer parameters require `in` or `ref` and never become owned (`E0370` narrowed to external/native declarations, with the same code for compatibility). Exported signatures still reject buffers entirely. Internal ABI is unchanged because a buffer value is still one 64-bit data pointer. No allocator or runtime call changes.
- Constructor and call argument evaluation order stays left-to-right. A moved argument is zeroed at the point it is consumed; later arguments cannot read the moved variable.

**Why a parameter `mut` modifier is included.** Without it, an owned buffer parameter could not be mutated by its owner, making consuming builders and `Read`/`Write` APIs impossible. `mut` on by-value parameters is also consistent with local declaration syntax and does not alter calling convention. Generalized mutable by-value scalar/struct parameters may be accepted by the same parser path, but no new struct/enum ownership semantics are implied.

#### 3. Explicit drop and mutable-owner reassignment

**Syntax.**

```nife
mut buffer data = Buffer.New(16);
drop data;                 // early release; data is now moved
data = Buffer.New(32);     // reassign on a mutable owner
data = Buffer.New(Buffer.Length(data) * 2); // RHS evaluated first, old owner dropped after
```

`drop` is a contextual statement: it is recognized only when the statement begins with the identifier `drop` followed by one identifier and `;`. It is not a new lexer keyword, so existing identifiers named `drop` continue to work as calls or variables.

Rules and lowering:

- `drop x;` consumes an owning local or owned parameter of type `buffer`, calls the release path, and marks `x` as moved. It requires an owning `Value` binding; dropping an `in`/`ref` parameter, a borrowed view, or a literal/call expression reports `E0601`. `drop` on a definitely moved value reports `E0373`; on a possibly moved value reports `E0600`.
- `b = expr;` is allowed only when `b` is a mutable owning binding (`mut buffer` local, mutable owned parameter, or a future move-only local). For an immutable binding, existing `E0320` applies. Assignment through an `in`/`ref` buffer parameter is rejected with `E0602`; a borrowed parameter is not an owner. `b = b` is rejected with `E0610` rather than treated as a no-op.
- Evaluate the right-hand side fully first, while the old `b` is still valid for reads/borrows in the RHS (for example `b = Bytes.Slice(b, 0, Buffer.Length(b) / 2);`). Then consume/drop the old `b` and store the new owner. The new pointer must be spilled across the `$Buffer.Drop` call because the runtime call clobbers caller-saved registers; existing return lowering already follows the same staging principle (`src/codegen/codegen.cpp:4989-5017`). If the RHS terminates or does not produce a buffer, the assignment does not happen.
- If the old `b` was moved/uninitialized, assignment initializes it without a drop. If `b` is live, assignment drops the old allocation exactly once before storing the new one. A scope-exit drop later sees only the current pointer; a moved/dropped slot is zero.
- Remove `E0374`. Keep `E0376` for bare buffer expression statements; `drop x;` is the explicit replacement. Keep `E0375` (no buffer ternaries) and `E0432` (no buffer match-expression results) in Wave 1; supporting those requires a temporary-owner lowering across branch joins and is not needed for the ergonomics win.
- Buffer drop order remains deterministic: reverse order of successful owner declarations/parameter entry, except explicit drops and reassignment drops happen at the statement position. A function return stages the returned owner first, then drops all remaining owners; break/continue drop owners introduced since the loop entry as today.

#### 4. Flow-sensitive move/initialization analysis

Replace the permanent `LocalInfo.moved` flag with a per-function dataflow analysis over the structured AST. No third-party library or IR is required; implement a small worklist over statement nodes with explicit `if`, `while`, `match`, `return`, `break`, and `continue` transfer/join rules.

State per owner local:

- `Live`: owns a value and may be read/borrowed/moved/dropped/reassigned.
- `Moved` (definitely unavailable): moved or explicitly dropped on every path reaching this point.
- `MaybeMoved`: live on some paths and moved/unavailable on others.

Transfer rules:

- Declaration initializer: if it is a fresh call expression, state becomes `Live`; if it consumes a variable, that source becomes `Moved` and the declared local becomes `Live`.
- Move (`VarDecl`, owned argument, return, pattern binding once applicable): source must not be `Moved`/`MaybeMoved`; set source `Moved`.
- `drop x;`: requires `Live`; sets `Moved`.
- Assignment to an owner: allowed from `Live`, `Moved`, or `MaybeMoved`; the RHS is checked against the pre-assignment state, then lowering evaluates the RHS, releases the current slot if nonzero (null-safe on moved paths), and stores the new pointer. Result is `Live`.
- `if`/`else`: analyze both branches from the same entry state; join reachable exits. A branch that always returns/breaks/continues contributes no normal exit state.
- `while`: iterate to a fixed point at the loop header. The condition is evaluated at the header state. Normal body fallthrough and `continue` join into the backedge. The loop-exit state joins the zero-iteration header state, condition-false exit, and all `break` exit states. This is standard may/must dataflow; it must not assume the body runs at least once.
- `match`: join normal exits of all non-returning arms; unreachable arms do not contribute. Arm bindings are local mutable-state entries scoped to the arm.
- Reads, borrows, method receivers, and indexed accesses of a `Moved` owner report `E0373`; of a `MaybeMoved` owner report `E0600`. Borrows additionally check mutability as today.
- Remove `E0372`: moving from an outer local into an inner declaration is valid once the outer state becomes `Moved` after the move. The outer slot is zeroed, the inner owner drops the allocation at inner scope exit, and the outer scope's later drop is a null no-op. Assignment can reinitialize the outer slot if it is mutable and live/moved as above.

**Diagnostics.** Keep existing `E0320`, `E0321`, `E0371`, `E0373`, `E0376` meanings. Remove `E0372` and `E0374` after repurposing/removing any stale references. Narrow `E0370` to native/extern declarations. Add the new `E06xx` codes in the table below; unused numbers remain reserved. Do not renumber existing `E03xx`/`E04xx`/`E05xx` diagnostics.

| Code | Meaning | Stage |
| --- | --- | --- |
| `E0600` | Use of a buffer/value that may have been moved on some path. | Wave 1 |
| `E0601` | Cannot drop a borrowed, non-owning, or otherwise non-droppable value. | Wave 1 |
| `E0602` | Cannot reassign through a borrowed (`in`/`ref`) parameter or view; only an owning binding can be reassigned. | Wave 1 |
| `E0603` | Owner value is borrowed by a live local view; cannot move, drop, or reassign it. | Wave 2 |
| `E0604` | Local view cannot escape its scope (return, assignment to an outer/owned place, or storage in an owned value). | Wave 2 |
| `E0605` | Mutable local borrow conflicts with an existing shared or mutable borrow of the same owner. | Wave 2 |
| `E0606` | View declaration requires `buffer` or a struct type and a named lvalue owner. | Wave 2 |
| `E0607` | A view cannot be initialized from a temporary/rvalue; bind the owner first. | Wave 2 |
| `E0608` | View used where an owned value is required (owned parameter, owned initializer, return, or constructor field). | Wave 2 |
| `E0609` | Requested view form is deferred (field-level views, arrays, generic views, string slices). | Wave 2 |
| `E0610` | Cannot assign a buffer to itself (`b = b`). | Wave 1 |
| `E0611` | `mut` parameter modifier is only valid on by-value parameters, or is combined with `in`/`ref`. | Wave 1 |

**Compiler analysis integration.** The sema checker currently checks statements in a single forward pass over scopes (`checkStmt`, `src/frontend/sema.cpp:1990-2070`) with `checkOwner` mutating `LocalInfo`. Introduce an ownership analysis module inside `sema.cpp` (or a new `src/frontend/ownership.{h,cpp}` added to the compiler target). Resolve declarations, types, and local slots first, then run the dataflow pass and have body checking consume its per-node facts: local/parameter owner kind, moved state at each read/borrow/move/drop/assignment, and whether each buffer argument/initializer/return is a move. The old `LocalInfo.moved` mutation must not remain as a second source of truth. Keep the analysis deterministic, allocation-light, and near-linear in AST size; avoid emitting duplicate diagnostics. Use the same analysis as the foundation for Wave 2 loans.

**Codegen changes.** Add owner slots for owned value parameters at function entry; treat `drop x;` as an explicit release node; treat mutable owner assignment as staged RHS, drop old, store new; remove `E0372` assumptions from move lowering. Preserve the existing invariant that every moved source is zeroed (`Expr::take` path) and that all owner slots are null-safe at drop. Ensure codegen clears proof/codegen state on new drop/assignment effects (`knownLength_`, value bounds, alias caches) just like existing calls/drops. No runtime helper is needed; `$Buffer.Drop` remains idempotent for null.

### Wave 2: inferred non-escaping views

**Syntax.** Add local view declarations only for `buffer` and value structs in Wave 2:

```nife
in buffer ro = owner;       // shared read-only view of a buffer owner
ref buffer rw = owner;      // exclusive mutable view; owner must be mutable
in Point pv = point;        // read-only view of a struct
ref Point pm = point;       // mutable view of a mutable struct
```

Rules:

- A view binding is a new local kind, not a normal variable and not a new runtime type. `in` is read-only; `ref` is exclusive mutable. There is no `mut` combined with `in`/`ref` on a view declaration. The owner must be a named local/parameter place (`E0606`/`E0607` for rvalues and unsupported types). Field-level view declarations (`in i32 x = point.X`, `ref buffer b = s.Data`) are deferred with `E0609` in this milestone; use methods or whole-object views.
- A buffer view has the same pointer value as its owner and can be passed to `in`/`ref buffer` parameters or used with existing buffer indexing/builtins. A struct view is represented as a pointer to the owned stack object (or the existing indirect parameter pointer) and supports field reads, field writes when mutable, and methods; it does not copy the struct. No new ABI, runtime helper, or allocator layout is introduced.
- A view cannot be returned, assigned to an outer variable, passed to an owned/by-value parameter, stored in a struct/enum/constructor field, or used as an owned initializer. Those are `E0604`/`E0608`. Views are local-only; this is what lets the compiler avoid lifetime annotations and returning-view signatures.
- A shared view permits concurrent reads and other shared views. A mutable view is exclusive: it cannot coexist with a shared or mutable view of the same owner, and it cannot be created from an immutable owner (`E0362` for the mutability check, `E0605` for conflicts). Mutating the owner while any view is live is forbidden, even if the view is read-only, because it would invalidate the borrowed identity/contents.
- Loans start at view declaration and end at the last use of that view (non-lexical lifetimes), computed from backward liveness at each program point. Ending a loan earlier lets the owner be moved, dropped, or reassigned after that point. The declaration itself counts as a use, so a view with no later uses has a loan that ends at its declaration point. The binding remains in scope but is immutable and cannot be reassigned; any later read is a use and would have extended the loan, so it cannot resurrect a stale view after the owner moves.
- Reborrowing: passing a view to an `in` or `ref` parameter borrows the view's underlying owner, not the view slot. A mutable view may be reborrowed as `in` or `ref` at a call; a shared view only as `in`. If the view itself is used as the sole argument for its own reborrow, that is allowed and does not conflict with its own active loan. Using another argument that aliases the same owner while a mutable borrow is requested reports `E0363` for a single call and `E0605` for a local view conflict.
- A `ref` view can be mutated through indexing, field assignment, or `mut` methods. A mutating operation through a view invalidates codegen proof facts for possible aliases of the owner (conservatively clear `knownLength_`/value bounds/aux caches for the owner and all views; length facts for a buffer remain valid while the owner cannot be dropped/reassigned and no header access is exposed). This matches the current conservative invalidation around calls/writes.
- Lifetime parameter syntax is not added. Parameters remain `in`/`ref` borrows, valid for the call; callers with local views pass them as ordinary borrow arguments. Returning a view is always rejected in this milestone. Generic views over arrays/struct element types are deferred until arrays/generics exist.

**Compiler analysis.** Extend the Wave 1 dataflow with a loan set at each program point:

- Each owner local/parameter has a place identity (slot plus local kind). A view has a place alias to its underlying owner. The analysis records, per view, its underlying place and loan kind.
- Compute view liveness with a backward pass over the structured AST/CFG; a view is live from its declaration while it may be read later. Loan intervals are the union of points where the view is live, plus the declaration point.
- At each owner move/drop/reassignment, reject if any live loan on that place exists (`E0603` for move/drop/assign; `E0373`/`E0600` still take priority for already-moved state). At each view declaration, reject conflicts with currently live loans (`E0605`).
- At call/method/builtin argument checking, create short-lived borrow records for arguments instead of the current per-call `borrows` map only. Keep the existing `E0363` code for conflicting arguments in one call; use the generalized loan check to catch conflicts with local views and across call boundaries.
- Loops need fixed-point loan liveness: a view declared or live across a loop backedge remains live at the loop header; a view created inside a loop does not leak outside its body. Handle `break`/`continue` like Wave 1 flow edges.
- Because views cannot escape, no interprocedural lifetime inference is needed. Function parameters stay call-scoped borrows as today; a callee cannot return a borrowed parameter (`E0371` retained).

**Codegen.** Buffer view locals allocate one pointer slot and copy the owner's data pointer; they are not pushed to `owners_` and never dropped. Struct view locals allocate one pointer slot pointing at the owner object; reuse `Expr.indirect`/`emitLvalueAddress` and existing field/method lowering. `genScope` must drop only owners, never views. Move/drop/reassign codegen on an owner zeroes the owner slot as usual; borrow analysis guarantees no live view remains afterward. No runtime/allocator/ABI/FFI changes.

### Gate 2B: byte slices

Only implement after Gate G2B passes. A byte slice is a 16-byte local descriptor `{data pointer, length}` for a half-open range of a buffer. Proposed syntax:

```nife
in slice part = data[start..end];       // read-only view
ref slice out = data[start..end];       // mutable view; requires mutable owner
i32 first = part[0];
i32 count = Slice.Length(part);
```

Rules if authorized:

- `start` and `end` are `i32` expressions evaluated once left-to-right; `data` is evaluated once; require `0 <= start <= end <= Buffer.Length(data)`. Failure uses the existing status-101 fail path with a cold stub and an exact new stderr message (`slice bounds out of range\n` to be frozen by tests). It never reads out of the source buffer.
- The descriptor is Nife-only: local view or `in slice`/`ref slice` parameter only; never by value, returned, stored in a struct/field, exported, or passed to C. `in slice`/`ref slice` parameters pass a pointer to the descriptor like struct `in`/`ref` parameters and require no aggregate ABI classification. Indexing is checked against the descriptor length; writes require a `ref slice`.
- Add only the minimal builtin surface first: `Slice.Length(in slice) -> i32`, checked index read/write lowering, and `Slice.ReadByte`/`Slice.WriteByte` if lowering needs explicit builtins. Do not duplicate all `Buffer.*` builtins before a library migration plan exists. Functions accepting `in buffer` cannot accept `slice` without an overload/conversion design; full library adoption is a separate gate.
- Slices borrow their source buffer exactly like buffer views: the owner cannot be moved, dropped, or reassigned while a slice is live; shared slices may coexist; a `ref slice` is exclusive. String slices are deferred until owned strings exist (`E0609` if requested).
- If Gate G2 fails, keep whole-object views and do not add `slice`. Offset+length structs/libraries remain the fallback.

### Arena library (Wave 1, compiler-independent)

The first arena deliverable is a pure Nife library, not a language feature:

- `lib/Arena.nife` stores an arena header inside a normal owned `buffer` slab (reserved header for cursor/capacity/alignment metadata) and exposes `Create`, `Alloc`, `AllocZeroed`, `Mark`, `ResetTo`, `Reset`, `Used`, and `Capacity`. `Alloc` returns a byte offset into the slab, validates nonnegative size and power-of-two alignment, checks overflow before advancing the cursor, and returns `-1` on exhaustion without modifying state. `AllocZeroed` additionally clears the returned range. `Mark` returns the current cursor; `ResetTo` accepts only a mark between the header end and the current cursor; `Reset` restores the initial cursor.
- Memory in the slab is owned by the arena buffer and has one deterministic release point: reset/checkpoint or arena buffer scope exit. Reset does not zero memory; callers that need fresh zero bytes use `AllocZeroed` or overwrite before reading. Because arena offsets are ordinary integers and are not borrow-checked, stale reads are possible but remain bounds-safe within the slab; this is documented as manual lifetime discipline, not memory unsafety.
- The library does not call `Buffer.New` per allocation and does not call `Buffer.Drop` on offsets. It works with the existing allocator free list at the slab level, is independent of the core `buffer` representation, and can be used by games, parsers, and request loops now.
- API use is explicit checkpoint discipline, not hidden automatic destruction: create one arena for a frame/request, `Reset` each iteration, or `Mark`/`ResetTo` around a nested phase. Nested checkpoints are LIFO. Fixed capacity is the first version; growable chained arenas are deferred until there is a concrete need.
- Add `tests/libraries/arena.nife` (alignment, zeroed versus dirty reuse, overflow, mark validation, LIFO nested reset, slab isolation, owner drop) and `tests/bench/mem_frame_arena.nife` paired with a baseline fixture that allocates/drops scratch buffers per frame. Update `lib/catalog.json`, `tests/libraries.py`, and `lib/README.md`.
- Document thread rule: separate arena buffers may be used independently, but one arena buffer is not thread-safe without external synchronization; passing an arena pointer/offset to native code is valid only until the next reset/reset-to/drop, under the same unsafe contract as `Buffer.Pointer`.

Do not add a language-level `arena` block or allocator handles in Wave 1. If library adoption shows measurable ceremony or safety problems after Gate G-Arena, revisit with a new plan that keeps buffer headers/tags out of the hot path and ties arena views to borrowed regions; do not silently change `$Buffer.Drop`.

### Gated design: deterministic reference counting (Wave 3+)

RC is the only candidate for convenient multi-owner graphs that preserves deterministic destruction. It is intentionally not part of Waves 0-2.

If Gate G3 passes, the recommended first visible form is **`class` reference types as the home for RC** (matching the existing class/roadmap direction), with `weak` handles for cycle breaking. Do not bolt an ad-hoc `shared buffer` type onto `buffer` first: it would require a second header/tag or a conversion copy, and it would complicate the existing `Buffer.Drop` contract. COW `string`/value buffers can reuse the same RC runtime after classes have proven the layout/codegen, but `buffer` itself stays move-only and affine.

Recommended semantics if authorized:

- A class instance is allocated as one object with a 16-byte control header before object data: strong count and weak count, 16-byte aligned. Constructing gives strong count 1 and an implicit weak count of 1 while strong is nonzero. A class handle copy/field store/argument copy performs a retain; overwrite/scope exit performs a release. `in`/`ref` class borrows do not touch counts and follow the Wave 2 call-scoped borrow rules. Moves elide retain/release where the compiler proves a handle is consumed.
- Strong count reaching zero runs deterministic field drops (including owned buffers and nested class/weak fields) in a frozen order, then releases the implicit weak reference; the header and object are freed when weak count reaches zero. `weak` handles do not keep the object alive; upgrading yields a valid strong handle only if strong is nonzero, otherwise a well-defined failure result (`Option`/nullable class syntax to be defined with classes; do not introduce nullable references implicitly).
- Cycles are allowed but leak unless broken by a `weak` edge; no tracing cycle collector is added. Debug allocation counters/leak reporting can be offered later for tests and diagnostics; production correctness does not depend on a cycle collector.
- Counts are **non-atomic** in the first RC milestone because Nife has no language thread-safety model and atomic counts add cost to every copy. Shared objects must not cross threads; a future threading model must add `send`/atomic shared types or message passing rather than retrofitting atomics to every reference. FFI/export boundaries reject class handles; native code may only receive pinned raw pointers through unsafe helpers with a documented manual lifetime, or transfer a handle through a future explicit ABI. This deliberately refuses to promise thread safety the compiler cannot enforce.
- Codegen emits inline fast paths (increment; decrement and branch to zero) and a per-class cold drop helper; runtime helpers are emitted only into modules that use RC so non-RC binaries stay unchanged. No runtime helper in core programs that do not opt in.
- **Insertion analysis without an IR:** after class types are resolved, annotate each AST ownership event as consume/move, copy/share, borrow, overwrite, or scope exit. Copy/share and overwrite/scope-exit events insert retain/release; consume/move events transfer the existing strong reference without a count operation; `in`/`ref` borrows insert none; field stores/returns/drop-glue assignments are handled recursively. Peephole cancellation of a retain immediately followed by a move/release in the same expression is an optimization, not a correctness requirement. A class drop helper recursively performs releases for fields using the same precomputed field-drop plan as struct drop glue.

RC requires destructor/field-drop glue and class ABI work; it must be planned with the classes milestone. Gate G3 requires at least two concrete multi-owner workloads, a measured prototype showing copy/borrow overhead within budget, and an acceptable cycle/weak design. If those fail, keep arenas, views, and owned values; defer RC.

### Gated design: owning struct fields (Wave 4+)

Owning buffer/array fields are needed for real containers and RAII wrappers, but they are a separate language-category change:

- Classify value types as Copy (existing structs/enums/scalars/str) or Move (contains any owning field). A struct containing `buffer` is Move: no implicit by-value copy; `in`/`ref` borrow it; by-value parameters/returns/constructor arguments move it; assignment drop-replaces and `drop` consumes it. Existing Copy structs keep their exact layout/copy/ABI behavior.
- Compute recursive drop glue from fields: buffer fields drop directly; nested Move fields drop recursively in reverse declaration order; zero padding remains deterministic. For v1, disallow partial moves out of struct fields; read/mutate fields through borrows/methods, or move the whole struct. Pattern-matching moves and enum payloads containing buffers come later.
- C ABI continues to reject owning types and structs containing them. Internal aggregate ABI must move ownership rather than raw-copying without dropping/double-dropping; by-value aggregate staging must zero the source and add callee-owned destination drops. This is the highest-risk item and needs both System V and Windows tests.
- Generics over owning types and monomorphized drop glue wait until this category exists. Gate G4 requires the generics/container milestone, a concrete ABI/drop design for both targets, and no regression to Copy-struct ABI. Do not start by removing `E0319`/`E0426`; that would create double frees immediately.

## Change-surface summary

| Stage | Compiler analysis/codegen | Runtime/allocator | ABI/FFI |
| --- | --- | --- | --- |
| Wave 1 mode elision | Sema argument-mode inference and borrow checks; codegen already consumes the filled modes. | None. | None; explicit modes still accepted, exported/native signatures unchanged. |
| Wave 1 affine lifecycle | Frontend flow-sensitive move/init state; owned parameter slots and drop entries; explicit drop/reassign lowering; zero-on-move preserved. | No new helper; `$Buffer.Drop`/`$Buffer.New` and allocator layout unchanged. | Internal buffer parameter is still one data pointer; no layout/ABI change. Native/extern buffer parameters stay `in`/`ref`; exports still reject buffers. |
| Arena library | None. | None; arena is a normal owned buffer slab with library-managed offsets. | Raw pointer/offset passed through `unsafe` remains valid only until reset/drop under the existing contract. |
| Wave 2 views | Frontend loan liveness/conflict analysis; codegen pointer/indirect local handling; no drop entries for views. | None. | None; views are local-only, not exported or accepted by native declarations. |
| Gate 2B slice | Minimal `slice` type descriptor, range bounds cold stub, `Slice.Length` and checked indexing; frontend loan integration. | No allocator change; status-101 fail stub, no extra runtime helper if inline bounds check is used. | Nife-only local/param descriptor; no C ABI/exports and no by-value returns. |
| Gate G3 RC | Class/scope analysis for retain/release insertion, inline fast paths, per-class cold drop helper, weak upgrade check. | New opt-in RC helpers emitted only when used; 16-byte count header; no collector. | Class handles rejected at exports/native declarations; raw FFI use remains unsafe/manual; non-atomic counts are single-thread only. |
| Gate G4 owning fields | Copy/Move type classification, recursive drop glue, move-aware aggregate staging/return. | Uses existing buffer drops; no allocator change. | Internal aggregate ABI changes for Move types; C ABI continues to reject owning structs. |

## Performance targets and benchmarks

All comparisons must use the same machine, compiler revision baseline, library snapshot, target settings, deterministic outputs/artifact hashes, and existing `tests/bench.py` protocol (`--runs`, `--warmup`). Report Linux native timings and Windows/Wine correctness; do not claim native Windows performance.

### New/changed fixtures

- Keep existing `alloc`, `buffer`, `json`, `jsonlookup`, `bytescopy`, and `bytescompare` as regression baselines.
- `tests/bench/mem_moves.nife`: repeated buffer allocation, return, owned-parameter forwarding, move, reassignment, and drop over a fixed count with a checksum of contents and lengths. Compare generated code and runtime against an equivalent current-style in/out helper pattern. Target: Wave 1 lowering overhead is within noise; no new runtime calls beyond `$Buffer.New`/`Buffer.Drop`; `drop`/reassign paths perform exactly one drop per allocation.
- `tests/bench/mem_frame_baseline.nife` and `mem_frame_arena.nife`: a fixed number of frames (for example 50,000) with a constant number (for example 8) of transient scratch blocks per frame, same written/read bytes and final checksum. Baseline uses scoped `Buffer.New`/`Buffer.Drop` per block; arena uses one slab and `Reset` per frame. Target: arena version at least **2.0x** faster and does not increase peak RSS beyond the slab size (measure `/usr/bin/time -v` maximum resident set on Linux; Windows checks are correctness-only). If the measured gain is below 1.2x, keep the library but do not pursue language arena syntax.
- `tests/bench/mem_view_copy.nife` (baseline), `mem_view_parse.nife` (view version), and, if Gate 2B passes, `mem_slice_scan.nife`: scan/parse a large fixed buffer once by copying source buffers (current style) versus passing a whole-buffer view or slice without allocation. Target for views alone: generated code for whole-buffer/struct views within 1% and no new allocations. Target for slices, if implemented: at least **1.5x** faster than the copy baseline on a 1 MiB scanning fixture and zero `Buffer.New` calls in the measured loop, with invalid-range failures exiting 101 and exact stderr.
- `tests/bench/mem_shared_probe.nife` (for Gate G3 only): quantify the copy/borrow patterns a class/string RC type would need versus manual owned/unsafe baselines; it does not add RC syntax.

### Wave 0 baseline results (WP0.1, 2026-12-20)

`e78f7e1` added `tests/bench/mem_moves.nife`, `mem_view_copy.nife`, and `mem_slice_copy.nife` using only pre-Wave-1 syntax, all verified on Linux and Windows/Wine. Screening with `tests/bench.py --runs 5 --warmup 2 --no-examples`: `mem_moves` 16.837 ms median (3,536 B binary, 1.29 ms compile), `mem_view_copy` 24.517 ms (13,304 B, 3.30 ms compile), `mem_slice_copy` 5.667 ms (3,072 B, 1.11 ms compile). The frame pair measures 49.025–51.631 ms baseline vs 58.468–60.156 ms Arena as recorded under G-Arena. These are the comparison baselines for Wave 1 affine lowering and Wave 2 views/slices.

### Acceptance budgets

- **Correctness:** all existing CTest-eligible tests pass; `run_tests.py`, `applications.py`, `libraries.py` pass on Linux and Windows/Wine (`--require-windows` where Wine is available); new unit tests pass. Existing valid programs keep identical stdout/exit/artifact hashes.
- **Runtime regressions:** no non-target benchmark fixture regresses by more than 3% median in paired runs; any noisy result above 3% is rechecked with at least 11 runs/3 warmups before acceptance. The existing practice of a 5% hard ceiling on unrelated fixtures remains the outer stop (`plans/rust-gap.md` gates).
- **Compile time:** median compile-time sum over the benchmark suite increases by no more than 5% after Wave 1 and no more than 5% again after Wave 2, with largest single-file compile increases no more than 10%; run per-function flow/borrow analysis after declaration and type resolution and avoid whole-program analysis. If exceeded, optimize or downgrade flow precision (for example conservative loop fixed point) before landing.
- **Binary size:** programs that do not use new syntax/features stay byte-identical or within 0.5% of baseline; new memory test binaries grow no more than 2% and no more than 1 KiB unless they exercise a new runtime helper. No runtime helper may be linked into programs that do not reference it.
- **Allocator behavior:** `Buffer.New` zero-fill, `Buffer.NewUninitialized` unsafe gate, free-list slot thresholds, large-block direct free, shared-library spinlock, and OOM/negative-size exit 101 behavior remain unchanged. Arena offsets are never passed to `$Buffer.Drop`.
- **Arena:** at least 2.0x faster on the frame fixture and no memory retention beyond the slab; otherwise report as a convenience library, not a performance win.
- **Arena result (WP1.3, 2026-12-20):** failed the 2.0x / 1.2x gate. On paired 50,000-frame × 8-block fixtures with identical writes/reads and checksum `647204608` (11 runs, 3 warmups), baseline `Buffer.New`/scope-drop was 49.025 ms median and Arena was 60.074 ms median (~0.82x speed); `tests/bench.py` recorded Arena at 58.468 ms, 3,600-byte binary, 1.45 ms compile median. Peak child RSS was 11,824 KB baseline vs 11,760 KB Arena (no retention beyond the 528-byte slab). The slab's `Valid`/offset checks and byte-wise `AllocZeroed` path cost more than the allocator free-list saves. Per Gate G-Arena, `Arena` is shipped only as an ergonomic fixed-capacity checkpoint library with no performance claim; do not add language-level arena syntax from this evidence.
- **RC (if reached):** shared copy/retain overhead no more than 10% on the designated copy-light workload versus the manual baseline; object header exactly 16 bytes; non-RC fixtures byte-identical with no RC helper emitted; no claim of thread safety.

## Compatibility and migration

- Explicit `in`/`ref` call syntax stays valid and is never removed. The compiler should continue accepting current libraries unchanged. New code and documentation prefer omitted modes; migration of libraries is optional and should be done only when touching those files, with output parity tests.
- Making `buffer` value parameters, mutable reassignment, inner-scope moves, and explicit `drop` valid changes only programs that currently fail to compile. Remove stale errors/tests that used those failures as diagnostics. `E0370` remains for native/extern declarations; `E0371`, `E0373`, `E0375`, `E0376` retain their current meanings; `E0372` and `E0374` are removed from active diagnostics after tests/docs are updated.
- The three omitted-mode `E0360` test cases listed above must be repurposed, not deleted: keep coverage for explicit mode mismatch alongside new inferred-mode positives. Add missing negative coverage for `E0370`, `E0375`, `E0376`, `E0380` interactions, and all new `E06xx` codes.
- Structs without owning fields, `str` pointer semantics, enums, payload enums, methods, aggregate ABI, exports, and C interop are unchanged in Waves 0-2. Existing callers of `Buffer.New`, `Buffer.Pointer`, and libraries see no signature or layout change.
- Arena is additive: a new library module and catalog entry. It does not change `Buffer.New`/`Drop`, buffer headers, or allocator constants. A future language-level arena/slice or RC type would be a new opt-in feature, not a silent reinterpretation of `buffer`.
- FFI/unsafe rules are unchanged for existing types: buffers still pass raw pointers only as `in`/`ref` to native calls, `Buffer.Pointer` remains a documented unsafe-by-contract escape, and no buffer/class can be exported through the C ABI.

## Work packages, waves, and file ownership

File ownership below is exclusive within a wave. Later waves may reuse the same files only after the earlier owner has landed and the conductor has integrated. The conductor owns shared interface decisions, `CMakeLists.txt` only where assigned, integration, and final reporting; no two packages write a file concurrently. Test packages must not rewrite unrelated fixtures.

### Wave 0: baseline (no compiler changes)

| Package | Specialist role | Owned files | Depends on | Deliverable |
| --- | --- | --- | --- | --- |
| WP0.1 Memory benchmarks and baseline | `orchestra-implementer` | `tests/bench/mem_moves.nife`, `tests/bench/mem_frame_baseline.nife`, `tests/bench/mem_view_copy.nife`, `tests/bench/mem_slice_copy.nife`, `tests/bench.py` (if fixture registration is needed) | none | Add `mem_moves`, frame baseline and copy-based view/slice fixtures using only current valid Nife; record baseline runtime, compile median, binary bytes, and frame RSS with existing bench protocol. No source/runtime edits. The arena fixture is owned separately by WP1.3. |

### Wave 1: affine ergonomics and Arena

| Package | Specialist role | Owned files | Depends on | Deliverable |
| --- | --- | --- | --- | --- |
| WP1.1 Mode elision | `orchestra-implementer` | `src/frontend/ast.h`, `src/frontend/parser.h`, `src/frontend/parser.cpp`, `src/frontend/sema.h`, `src/frontend/sema.cpp`, `tests/unit/ownership_tests.cpp`, `CMakeLists.txt`, `tests/cases/call_mode_inference.nife`, `tests/compile_fail/method_mode_mismatch.nife`, `tests/compile_fail/struct_call_mode_mismatch.nife`, `tests/applications.py` (only the mode-elision test updates in this wave) | WP0.1 | Infer omitted `in`/`ref` at free-function/method/builtin call sites; preserve explicit mismatch checks; repurpose omitted-mode negative tests; add unit tests and a new CTest target registration. No codegen/runtime changes. |
| WP1.2a Affine frontend analysis | `orchestra-implementer` | `src/frontend/ast.h`, `src/frontend/parser.h`, `src/frontend/parser.cpp`, `src/frontend/sema.h`, `src/frontend/sema.cpp` (and a new `src/frontend/ownership.{h,cpp}` if needed, added to the compiler build by the conductor), `tests/unit/ownership_tests.cpp` | WP1.1 | Parse owned/`mut` parameters and contextual `drop x;`; implement owned parameter semantics, mutable-owner reassignment, inner-scope moves, and flow-sensitive move/init dataflow; add new diagnostics and unit tests. Do not edit codegen in this package. |
| WP1.2b Affine lowering and runtime-facing tests | `orchestra-implementer` | `src/codegen/codegen.cpp` (only runtime file if a helper is proven necessary: `src/codegen/runtime_memory.cpp`), `tests/cases/memory_*.nife` (including owned params, `drop`, reassign, outer-scope moves, path moves, nested scopes, return/drop ordering), `tests/compile_fail/memory_*.nife`, `tests/applications.py` (generated ownership cases and app registrations) | WP1.2a | Lower owned parameters, explicit drops, mutable reassignment, and flow-verified moves; preserve zero-on-move and null-safe drops; ensure evaluation order and drop staging across calls; add Linux/Windows/Wine tests for all Wave 1 rules. `Buffer.New`/`Drop` runtime semantics must stay unchanged. |
| WP1.3 Arena library and docs section | `orchestra-implementer` | `lib/Arena.nife`, `lib/catalog.json`, `tests/libraries/arena.nife`, `tests/libraries.py`, `lib/README.md` (Arena section only), `tests/bench/mem_frame_arena.nife`, `tests/bench.py` (register the arena fixture after WP0.1 has landed) | WP0.1; disjoint from compiler files and WP0.1's fixtures | Implement fixed-capacity checkpoint arena on one buffer; document limitations, zeroed vs dirty allocations, overflow (`-1`), checkpoint LIFO, thread/FFI rules; add library tests and the arena variant of the frame benchmark. |
| WP1.4 Documentation | `orchestra-scribe` | `README.md`, `lib/README.md` (final Wave 1 merge), `tests/README.md`, `src/README.md`, `plans/language-completeness.md`, `plans/rust-parity.md` | WP1.2b, WP1.3 | Document omitted-mode inference, owned/`mut` parameters, drop/reassignment/flow rules, diagnostic changes, Arena API/limits, and updated ownership limits. Do not claim Windows native execution; state Wine where applicable. |
| WP1.5 Verification | `orchestra-verifier` | no source ownership | WP1.4 | Run the commands in the verification section on Linux and Windows/Wine; run paired benchmarks; report exact commands, pass/fail counts, timing/compile/binary deltas, and skips. |
| WP1.6 Integrated review | `orchestra-reviewer` | no source ownership | WP1.5 | Review the integrated Wave 1 diff for double drop/leak/use-after-move, path-merge errors, evaluation-order/drop staging bugs, diagnostic regressions, and test/runtime coverage. Findings return to owning package; reviewer does not edit. |

Wave 1 concurrency: WP1.1 and WP1.3 may run in parallel (disjoint files) after WP0.1. WP1.2a must wait for WP1.1 because it edits the same frontend files. WP1.2b waits for WP1.2a. WP1.4 waits for code and library results. WP1.5 and WP1.6 run once after integration; tests that share Wine are serialized by CTest's resource lock.

### Wave 2: non-escaping views (authorized after Gate G1)

| Package | Specialist role | Owned files | Depends on | Deliverable |
| --- | --- | --- | --- | --- |
| WP2.1 View frontend and loans | `orchestra-implementer` | `src/frontend/ast.h`, `src/frontend/parser.h`, `src/frontend/parser.cpp`, `src/frontend/sema.h`, `src/frontend/sema.cpp`, new ownership/loan implementation if separate, `tests/unit/view_tests.cpp`, `CMakeLists.txt` | WP1.2a/WP1.2b, Gate G1 | Parse local `in`/`ref` view declarations for buffer and struct types; implement loan liveness, conflict checks, escape rejection, and `E0603`-`E0609` diagnostics; no codegen edits in this package. |
| WP2.2 View lowering and tests | `orchestra-implementer` | `src/codegen/codegen.cpp`, `tests/cases/memory_view_*.nife`, `tests/compile_fail/memory_view_*.nife`, `tests/applications.py` (view generated cases), `tests/bench/mem_view_parse.nife`, `tests/bench.py` (register the view fixture after WP1.3 has landed) | WP2.1 | Lower buffer pointer views and indirect struct views; no owner/drop entries for views; add tests for shared/exclusive borrows, NLL last use, owner move after last use, nested scopes, loops, methods, field access through struct views, and diagnostics. No runtime/ABI changes. |
| WP2.3 Gated byte slices (only if Gate G2B passes) | `orchestra-implementer` | `src/frontend/*`, `src/codegen/codegen.cpp`, `src/frontend/builtins.h`, `tests/cases/memory_slice_*.nife`, `tests/compile_fail/memory_slice_*.nife`, `tests/unit/view_tests.cpp`, `tests/bench/mem_slice_scan.nife`, `tests/bench.py` (register the slice fixture after earlier waves have landed) | Gate G2B after WP2.2 | Add `slice` descriptor, range syntax/bounds failure with status 101, minimal `Slice.Length` and checked index lowering, borrow integration, tests, and benchmark. Do not migrate existing libraries or add C ABI support. |
| WP2.4 Documentation | `orchestra-scribe` | `README.md`, `lib/README.md`, `tests/README.md`, `src/README.md`, `plans/language-completeness.md`, `plans/rust-parity.md` | WP2.2 (and WP2.3 if authorized) | Document view syntax, inferred loans, reborrow rules, escape limits, supported types, slice rules if landed, and explicit deferred forms. |
| WP2.5 Verification and review | `orchestra-verifier`, then `orchestra-reviewer` | no source ownership | WP2.4 | Run Linux and Windows/Wine suites and benchmarks; review alias/loan analysis, loop fixed points, method receiver interactions, and codegen proof invalidation. |

Wave 2 may start only after Wave 1 is integrated and G1 passes. WP2.1 and WP2.2 are serial because both touch compiler behavior through a shared AST contract. Byte slices are serial after WP2.2 and gated. No package in Wave 2 may edit `lib/Arena.nife` or allocator/runtime constants.

### Gated Wave 3+ packages (not authorized by this plan)

- **WP3.1 RC feasibility spike** — `orchestra-implementer`; owns `tests/bench/mem_shared_probe.nife` and a research note only (for example `research/rc-feasibility.md`); no compiler source changes. Requires G3 preconditions and a named use case. It measures manual ownership/move patterns and the expected cost of retains/releases, plus layout/weak/cycle requirements. If G3 passes, amend this plan with the class syntax, runtime file ownership, ABI, and work packages before implementing RC.
- **WP4.1 Owning aggregate design** — `orchestra-planner`; research/plan only, no source changes. Requires G4 and the generics/classes roadmap milestone. It must specify Copy/Move classification, partial-move policy, drop glue, aggregate ABI both targets, and generic drop instantiation before a new implementation plan is written.
- **GC** — no work package. If someone requests a managed runtime later, it is a separate product/runtime boundary (for example a host-side runtime) and must not be inserted into the core buffer model.

## Verification commands and oracles

Run from the repository root after building with the project's existing Release configuration:

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
ctest --test-dir build --output-on-failure
```

Focused and required-target checks after Wave 1/2:

```sh
python3 tests/run_tests.py --nifec build/nifec --require-windows
python3 tests/applications.py --nifec build/nifec --require-windows
python3 tests/libraries.py --nifec build/nifec --require-windows
python3 tests/struct_abi.py --nifec build/nifec --require-windows
python3 tests/bench.py --nifec build/nifec --filter alloc,buffer,json,jsonlookup,mem_moves,mem_frame_baseline,mem_frame_arena --runs 11 --warmup 3
```

Optional/required environment checks:

- `struct_abi.py` requires GCC and MinGW plus Wine for both halves; if a prerequisite is missing report it as a skip, never as a pass. Native Windows execution remains unverified; all Windows target runs in this plan are Wine checks.
- Add the new C++ unit target(s) to `CMakeLists.txt` in the package that introduces them, run them directly, and include them in `ctest`.
- For arena/allocator checks, run the frame benchmark under `/usr/bin/time -v` (or equivalent) on Linux to record maximum RSS and compare against baseline; inspect generated code or the source-level allocation loop to confirm zero per-frame `Buffer.New`/`Buffer.Drop` calls in the arena variant.
- For move/drop correctness add deterministic expected-exit cases for: move in one branch (`E0600` on later read), move in both branches, drop then reassign, reassign RHS reading old owner, self-assignment (`E0610`), moving an outer local into a nested block and reinitializing it, loop moves with zero iterations, loop moves with reinitialization, `break`/`continue` drop order, return staging with other owners still live, owned parameter returned/forwarded/dropped, immutable owned parameter `ref` rejection, explicit-mode mismatch, and all existing `E0360`-`E0373` cases.
- For views add deterministic cases for shared views, mutable view exclusivity, NLL owner move after last use, view passed to a call, reborrow of a mutable view, field access/write through a struct view, method calls through views, views in loops/branches, escape return/store (`E0604`/`E0608`), rvalue view (`E0607`), immutable mut view (`E0362`), conflicting local views (`E0605`), and deferred field views (`E0609`).
- For each new diagnostic, add at least one `tests/compile_fail/*.nife` fixture and/or unit assertion; add at least one positive test per feature. Every runtime test must pass both `linux-x64` and `windows-x64` through the existing harness.
- Review output must explicitly cover: zero-on-move invariants, drop-path ordering, register clobbering across drops, normalization of `take` in codegen proofs, loop fixed-point soundness, loan liveness/aliasing, and unchanged `Buffer.New` zeroing/allocator thresholds.

## Decision gates

- **G0 (baseline):** WP0.1 recorded reproducible baseline metrics and deterministic oracles on the same machine. If benchmarks cannot reproduce or required test prerequisites are unavailable, record limits and proceed only with correctness work; do not claim performance wins.
- **G1 (Wave 1 adoption):** all Wave 1 correctness tests pass Linux and Windows/Wine; no non-target benchmark regression above the 3% paired threshold (5% hard ceiling); compile median and binary budgets satisfied; new tests cover every diagnostic/feature; review findings resolved or recorded. If flow analysis exceeds compile budget, first simplify loop analysis to a conservative fixed point; if still over, keep mode elision/owned params/drop/reassign and defer `E0372` relaxation rather than shipping a compile-time regression.
- **G-Arena:** arena frame benchmark is at least 2x faster with no retention/leak regression, or the library is documented only as an ergonomic convenience with no performance claim. Language-level `arena` syntax is considered only after real library adoption shows it is needed.
- **G2 (views):** Wave 2 views have zero runtime overhead on non-view code, compile overhead within budget, and diagnostics/analysis pass; then adopt views. **G2B (byte slices):** requires at least two non-benchmark workload candidates with a concrete library/API integration path (existing `in buffer` functions cannot accept `slice` without a separate design) and a prototype or equivalent measurement showing a >=1.5x win on the slice scanning workload with zero allocations in the measured loop. If either is missing, defer slices and keep offset/length APIs.
- **G3 (RC):** at least two concrete use cases needing shared mutable identity or graphs that arenas/owned values cannot serve; a prototype/measurement shows copy overhead within 10%, acceptable header/byte growth, weak/cycle behavior acceptable, and the classes milestone is ready. Otherwise defer RC; do not add GC as a fallback.
- **G4 (owning fields):** generics/containers milestone is active, Copy/Move and drop-glue semantics are designed, internal ABI on System V and Windows has a tested plan, and C ABI rejection remains strict. Otherwise do not relax `E0319`/`E0426`.
- **G5 (GC):** rejected for the core. Revisit only as an explicit host/product runtime boundary with separate binary/runtime ownership, never as a default or implicit memory model.

## Risks, edge cases, and mitigations

- **Double drop or leak after flow changes.** The current zero-on-move plus null-safe drop invariant is the primary protection. New owners (parameters, outer-scope moves, reassign RHS staging) must be audited so every successful move zeroes the source exactly once and every scope exit drops only live pointers. Tests cover every path merge and early exit; reviewer checks codegen `owners_` updates and return staging.
- **Drop-call register clobbering.** Reassignment must stage the new pointer across the drop of the old value; aggregate returns already stage before dropping owners (`codegen.cpp:4989-5017`). A future move-only aggregate return needs even more careful staging. Never evaluate a drop between a value computation and its store without spilling.
- **Flow-analysis false confidence.** An unsound branch/loop join could allow use-after-move and crash. Use a simple three-state lattice with explicit unreachable handling; compare with conservative fallback if fixed-point complexity grows. Unit-test loop zero-iteration, break/continue, nested ifs, matches, and `return` paths.
- **Borrow/alias bugs with views.** Method receivers, indirect parameters, builtins, and view reborrows all touch the same owner place. Extend one shared loan checker rather than adding ad-hoc checks; conservatively invalidate codegen proof caches on any write through a view. Explicit FFI calls remain unsafe boundary; views do not bypass `E0380`.
- **Slice API scope creep.** `slice` does not interoperate with existing `in buffer` library signatures without overloads/conversions. Gate 2B exists to prevent a large duplicate API. If authorized, start with minimal builtins and new APIs, not mass library rewrites.
- **Arena misuse.** Offsets escaping a reset are not compiler-checked; stale reads are memory-safe only while the slab lives, but can leak old in-process data. Document `AllocZeroed` for sensitive data, keep checkpoints LIFO, and do not let reset free anything except the slab's bump region; the slab stays owned by its buffer and dropped only by its owner. A growable/chained arena or allocator-tagged buffers would need a separate safety/header design.
- **Compile-time and binary regressions.** AST dataflow/loan analysis can grow superlinear on large library functions. Use worklists and per-function structures, avoid whole-program lifetime inference, measure compile median/largest-file time at every gate, and emit no runtime helpers for compile-time-only features. Non-RC/non-slice programs should stay byte-identical where possible.
- **Thread and FFI claims.** Current code has lockless executable allocator state, a spinlocked shared-library free list, and no thread-safety model. Do not claim `buffer`, views, arenas, or future RC classes are safe across threads. Non-atomic RC is a deliberate single-thread assumption; future threading needs explicit atomic shared types or message passing. FFI raw pointers remain valid only by user contract (`lib/README.md:331`).
- **`str` lifetime gap.** `str` fields and copies are non-owning aliases; views/slices do not repair arbitrary `str` backing lifetime. If owned/COW strings are added later, define their conversions to `str` and lifetime rules explicitly instead of silently making `str` owning.
- **Diagnostics churn.** Removing/renaming `E0372`/`E0374` and narrowing `E0370` can break tests or downstream expectations. Search all docs/tests/references, preserve codes where the condition still exists, add new codes only for genuinely new conditions, and include a diagnostic compatibility table in docs.
- **Test/runtime environment limits.** Wine may be missing or flaky; Windows native execution is not verified. Keep tests deterministic, require exact stdout/stderr/exit oracles, use CTest's Wine resource lock, and report skips explicitly.

## Assumptions

- The recommended defaults were selected in autonomous mode without user questions: preserve explicit `in`/`ref` syntax indefinitely; infer omitted modes; allow consuming by-value buffer parameters with optional `mut`; allow `drop x;` and mutable reassignment; permit outer-to-inner moves with flow analysis; keep `buffer` affine and non-COW; keep `Buffer.New`/`Drop` and allocator layout unchanged; reject core GC; gate slices, RC, and owning struct fields.
- New user-visible diagnostics use the unused `E06xx` range; existing codes are not renumbered. `E0372` and `E0374` are removed because the corresponding programs become valid; `E0370` is narrowed to native/extern buffer parameters.
- `drop` is a contextual statement, not a lexer keyword, to minimize source compatibility impact. Optional `mut` parameter modifiers apply to by-value parameters; `in`/`ref` plus `mut` is rejected.
- Whole-object buffer and struct views are the first view types. Field-level views, string slices, array/generic views, returned views, and lifetime annotations are out of scope until later gates.
- Arena is library-first and fixed-capacity; language-level arena blocks, allocator handles, and growable chained arenas are not assumed. RC, if reached, is non-atomic and single-threaded with weak handles; no GC runtime is added to core.
- Native Windows execution is unavailable/untested here; Windows-target verification means compilation plus execution under Wine where available. No network access or third-party dependency is required for the plan's compiler work.

## Unresolved decisions and blockers

- **Gate 2B (byte slices)** needs measured workload evidence and a decision on how slices will interoperate with existing `in buffer` libraries (overloads, conversion, or new slice-native APIs). No blocker exists for Waves 0-1 or for whole-object views.
- **Gate G3 (RC)** needs a concrete shared-ownership/class use case and the classes milestone; no RC source work should begin before then. A tracing GC is not an unresolved alternative for the core; it is rejected unless the product explicitly creates a separate managed runtime boundary.
- **Gate G4 (owning struct fields)** needs the generics/container milestone and a dedicated aggregate ABI/drop design. It is a known long-term requirement for real containers, not a blocker for this plan's Waves 0-2.
- **External verification limitation:** native Windows tooling/execution is not present in the verified repository workflow; use Wine results and state that limitation honestly until a native Windows runner exists.
