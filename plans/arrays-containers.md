# Arrays, owned fields, and generic containers (issue #8)

## Goal and intended user-visible behavior

Add the smallest language and library surface that makes native applications practical without a GC or third-party dependency:

1. fixed-length inline arrays `[T; N]`, usable in locals, parameters, returns, struct fields, enum payloads, and generic type arguments;
2. owning struct fields (`buffer`, arrays, and nested owning structs) with deterministic recursive drops, move-only aggregates, and unchanged Copy-struct behavior;
3. a reusable generic `Stack<T>` library backed by one owned `buffer` field, plus reusable `Option<T>` and `Result<T, E>` library enums built on existing generic payload enums.

The first two milestones establish the type and ownership foundation; `Stack<T>` and `Option`/`Result` follow only after those semantics are verified on both targets. Owning payload enums, generic code over owning type arguments, and user-defined destructors remain gated and are not claimed.

## Current findings and evidence

- `Type` has fixed kinds plus `Struct`, `Enum`, and `PayloadEnum`; there is no array, slice, class, or reference kind (`src/frontend/ast.h:8-78`). `parseType` only accepts scalar names, `str`, `buffer`, or named types (`src/frontend/parser.cpp:194-235`), and `parseVarDecl` always requires a type and initializer (`parser.cpp:860-869`).
- Struct fields reject `void` and `buffer` with `E0319` (`src/frontend/sema.cpp:852-880`, `:1000-1020`, `:1318-1335`). Payload enum fields likewise reject `buffer` and `void` (`sema.cpp:573-592`, `:820-848`). `computeStructLayout` and `computeEnumLayout` only handle scalar/nested aggregate fields and reject cycles/overflow (`sema.cpp:428-715`).
- `buffer` is currently the only owning type. Affine ownership, `drop x;`, mutable-owner reassignment, flow-sensitive move state, and non-escaping local views for `buffer` and non-generic concrete structs are implemented in `src/frontend/ownership.cpp` and `sema.cpp`. Whole-object views are one pointer slot and never dropped. Field/index views, returned views, generic-derived views, and owned fields remain deferred (`plans/memory-model.md:243-306`, `:325-332`; `plans/memory-model.md:461`).
- Generic structs/enums/functions are monomorphized on demand; concrete clones are cached per `(template, argument tuple)` and use structural `$` mangling (`src/frontend/generics.cpp:112-220`; `plans/generics.md:11`, `:53`, `:276`). Allowed type arguments exclude `void` and `buffer` (`sema.cpp:195-215`, `:1250-1345`), and generic-derived types are rejected at the C ABI boundary with `E0507` (`sema.cpp:1792-1815`). A real `Stack<T>` is explicitly deferred because owned buffer fields and drop rules do not exist (`plans/generics.md:53`).
- Code generation lowers the typed AST directly to x86-64. `FunctionEmitter` keeps a vector of owner frame slots (`owners_`), drops them in reverse order via `$Buffer.Drop` (`src/codegen/codegen.cpp:4482-4489`), adds consumed `buffer`/`mut buffer` parameters to that list (`:2282`), and stages aggregate arguments, parameters, returns, and owner drops in stack slots (`:2227-2290`, `:2656-2745`, `:6215-6260`). There is no general drop-glue emitter or move-aware aggregate ABI yet.
- Internal aggregate ABI is in `src/codegen/abi.h`: System V splits small Copy aggregates into GPR/XMM chunks unless classified `MEMORY`; Windows passes only exact 1/2/4/8-byte aggregates directly and otherwise uses by-reference/sret; payload enums and structs containing them are always memory-class (`abi.h:1-340`; `plans/structs-m2.md:302`). C ABI signatures allow only numeric-only structs (`sema.cpp:738-805`, `:4385-4490`).
- Libraries use fixed-capacity `buffer` layouts and offsets (`lib/IntList.nife`, `lib/Queue.nife`, `lib/Heap.nife`); `Arena` is a manual checkpoint helper over one owned buffer slab, not a language feature (`lib/Arena.nife`; `plans/memory-model.md:295-306`). There are 44 library modules in eight groups; `tests/libraries.py:40-67` enforces that count/group cap and `lib/catalog.json` drives `cmake/Libraries.cmake`.
- No built-in `Option`/`Result` library exists; generic payload-enum syntax already supports user declarations such as `enum Option<T> { None, Some(T) }` (`tests/unit/generics_tests.cpp:1460-1461`, `:2221-2232`).
- Struct and enum methods already use hidden `Mode::In`/`Mode::Ref` `this` receivers; generic enum methods clone per concrete enum and substitute owner type parameters, while enum methods with their own type parameters report `E0508` and enums have no fields (`lib/README.md:99-104`, `plans/enum-methods.md`). That machinery is sufficient for library `Option`/`Result` convenience methods without new dispatch, but not for `Map<U>`/`AndThen` or traits.
- Existing fixtures that become valid when owned fields land must be retired/replaced: `tests/compile_fail/struct_buffer_field.nife` and `generic_buffer_field.nife` (both currently `E0319`), and the direct-buffer-field check in `tests/unit/generics_tests.cpp:962-964`. Buffer type arguments and `buffer` payloads remain rejected (`E0503`/`E0426`).

## Language contract

### Milestone 1: fixed-length arrays `[T; N]`

**Syntax.** A type is `[T; N]` where `T` is any supported value type and `N` is a decimal integer literal greater than zero (`1 <= N`). Nested forms are recursive, for example `[[f32; 4]; 4]`. There are no const generics, length expressions, zero-length arrays, slices, or array-length inference from the declaration name. `N` and the total layout size must pass the existing `0x7FFFFFFF` layout bound (`E0700` on zero, negative, non-integer, or overflow).

Array values are constructed with:

- `[e0, e1, ...]`: exactly `N` elements, evaluated left-to-right, each checked against `T` under an expected `[T; N]` type. There is no empty literal `[]`.
- `[value; N]`: evaluates `value` once and copies it `N` times. It requires an expected `[T; N]` with matching `N` and requires `T` to be Copy (`E0703` for Move types).

An array literal needs an expected array type from a declaration, initializer, argument, field, return, or nested array element. There is no standalone literal type inference; missing or mismatched expected types report `E0701`. Arrays have no equality, ordering, casts, or ternary support beyond existing aggregate restrictions; compound indexed assignment remains `E0325`, and discarding an array expression remains `E0336`.

**Indexing.** `arr[i]` reads an element and `arr[i] = value` writes one. The base and index are evaluated once, left-to-right; the index has type `i32`; the bounds check is `0 <= i < N`. Failure exits with status `101` and exact stderr `array index out of bounds\n`; the cold failure path must not read or write the element. Index checks may be eliminated only when statically proven in-bounds by a later optimization; do not add array-loop vectorization or bounds proofs in this milestone. For a Copy element type, reads copy the element and writes copy the value into the slot.

**Copy-only first slice.** Milestone 1 accepts arrays whose element is a Copy value type: numeric/bool/`str`, payload-free enums, payload enums whose payloads are Copy, structs whose fields are Copy, and nested Copy arrays. `buffer`, Move structs, and Move arrays are rejected until Milestone 2 supplies ownership/drop rules (`E0703`). This stage adds no ownership semantics to Copy values.

**Layout and ABI.** Arrays are inline row-major values: `size = N * sizeof(T)`, `align = alignof(T)`, stride `sizeof(T)` (each element already rounded to its own alignment). An array is an aggregate value, but arrays, and structs containing arrays, are always memory-class internally on both targets: System V `MEMORY`/stack/sret and Windows by-reference/sret. Existing Copy structs with no arrays keep their exact current classification and lowered code. Arrays are Nife-only and rejected at every C ABI boundary.

**Borrowing and views.** Functions may declare `in [T; N]` and `ref [T; N]` parameters; `in` borrows read-only, `ref` requires a mutable root and borrows exclusively. Non-generic concrete arrays may also have whole-object local views (`in [T; N] v = owner;`, `ref [T; N] v = owner;`) under the existing Wave 2 rules: one pointer slot, no owner/drop entry, NLL last-use loan, owner move/drop/reassignment blocked while live (`E0603`), escape rejected (`E0604`), owned-use rejected (`E0608`), and generic-derived/field/element view declarations deferred (`E0609`). Element access through a whole-array view is allowed for Copy elements. Field-level and element-level local view declarations remain `E0609`; call-site borrows of elements arrive with owned-field place support in Milestone 2.

**Generics.** A Copy array is a valid generic type argument and may appear as a struct field, including in a generic struct (`struct Vec4<T> { [T; 4] Items; }` with Copy `T`). Type equality, `Type::typeName`, substitution, cache keys, and mangling must distinguish arrays deterministically, for example `A<N>:<encodedElement>`, and must encode the array length. Generic templates may refer to array types before substitution; concrete layout and Copy validation happen on the instantiated clone. Add one recursive Copy/Move predicate and an array-aware aggregate helper, and audit every `Type::isAggregate()`/`structId` use (layout, sema, ABI classification, codegen) so arrays never take struct-only paths.

### Milestone 2: owned fields, Move aggregates, and deterministic drops

**Copy/Move classification.** After concrete type and layout resolution, every value type is Copy or Move:

- scalar, `bool`, `str`, payload-free enum, and a payload enum whose payloads are all Copy are Copy; `str` remains a non-owning pointer copy;
- `buffer` is Move;
- a struct is Move if any field is Move; otherwise Copy;
- `[T; N]` is Move if `T` is Move; otherwise Copy;
- Type parameters in templates are not classified until substitution. In this plan generic type arguments remain restricted to Copy value types; `void`, `buffer`, and Move types are rejected as type arguments (`E0503`). Generic structs may however have owned fields of their own (`Stack<T>` has a `buffer` field), which makes each concrete instance Move.

Payload enums remain Copy-only in this milestone: `buffer`, Move structs, and Move arrays in payload fields stay rejected (`E0426`). Move payload enums wait for a dedicated move-binding/pattern plan.

**Owned fields and construction.** Struct fields may have any Copy or Move value type in Milestone 2: `buffer`, arrays (including arrays of Move elements), nested Move structs, Copy payload enums, and type-parameter fields. `void`/unknown/overflow fields keep `E0319`. Constructor positional arguments are evaluated left-to-right and are consumed by value: a Move argument is moved into the new struct (source zeroed); a Copy argument is copied. Generic struct clones run the same field checks, layout, classification, and drop-plan computation after substitution.

A struct containing any owned field is Move: there is no implicit copy. Whole values move on initialization, by-value argument passing, return, and whole-value assignment; `in`/`ref` borrows do not transfer ownership. Copy structs, arrays, and enums retain existing copy behavior.

**Borrowing, views, and subobjects.** Whole Move values support existing `in`/`ref` parameters and local whole-object views. In addition, call-site borrows of a field or fixed-array element are allowed as lvalue places rooted at a local, parameter, or `this` (`Buffer.Length(in this.Storage)`, `Update(ref s.Items[0])`, method receivers on nested fields). The analyzer records these as root-scoped loans for the duration of the call and pending argument evaluation; index expressions are evaluated once and bounds-checked before the call. For v1, borrow identity is conservative at the root: two borrows of the same root in one call conflict if either is `ref` (`E0363`), and a live loan blocks root moves/drops/reassignments (`E0603`). Whole-owner local views keep their existing NLL rules. Field-level and element-level local view declarations remain `E0609`; views of generic-derived aggregates remain `E0609`.

Subobject rules are deliberately narrow:

- Reading a Copy field or array element by value is allowed; writing a Copy field/element is allowed through a mutable root/`ref` parameter/`ref` view/`mut` receiver.
- Reading or moving a Move field/element by value is rejected with `E0702` (partial move); move the whole aggregate or borrow the subobject. Returning or passing a Move subobject as an owned value is also `E0702`.
- Assigning a Move field or array element (`s.Data = next;`, `arr[i] = next;`) is a drop-replace: evaluate the root/index/RHS once left-to-right, bounds-check the index, drop the old subobject in place, then store the new value. The root must be mutable (`E0320`/`E0602`/`E0407` as applicable).
- `drop` applies only to a whole owning value (`drop s;`, `drop arr;`); dropping an individual field or element is `E0704`.
- Whole-receiver assignment (`this = value;`) on a Move struct method is rejected with `E0702`; mutate fields individually or return a new value. Copy receivers keep existing behavior.
- Move types are not permitted as ternary or match-expression results (`E0703`/`E0432`), casts, equality operands, or Copy-required contexts (`E0703`), which keeps temporary ownership out of expression joins in this milestone.
- Self-assignment (`x = x`) for a Move aggregate is rejected with existing `E0610`, as for buffers.

**Ownership and drops.** Extend `OwnershipFlow` from buffer slots to every Move root local/parameter while keeping move state per root (Live, Moved, MaybeMoved). Because partial moves/drops are forbidden, one root state is sufficient; field/element operations add only loan/conflict events and drop-replace events. Existing branch/loop/match/return/break/continue flow joins, pending argument borrows, and owner proof invalidation apply to the extended owner set.

Drop order is deterministic:

1. scope exit drops owners in reverse declaration/parameter-entry order; `break`/`continue`/match-arm exit drop owners introduced since the join point; `return` stages the return value first, then drops remaining owners;
2. a Move struct drops fields in reverse declaration order, recursively;
3. a Move array drops elements from `N - 1` down to `0`, recursively;
4. `$Buffer.Drop` remains the leaf release and is null-safe on zeroed slots; moved or dropped sources are zeroed, so repeated/scope-exit drops are no-ops;
5. whole-value assignment evaluates RHS first, then drops the old destination, then stores the new value; reassigning a Move field applies the same order to that field.

No user-defined destructors, custom drop traits, or allocator changes are introduced.

**Code generation and internal ABI.** Emit one lazily referenced internal drop helper per concrete Move type, keyed by type and taking a pointer to the object in the target's first integer argument register. It recursively calls child drop helpers in the order above, calls `$Buffer.Drop` for buffer fields and zeroes released buffer slots, and loops over array elements in reverse. Helpers are excluded from exports, the C ABI, and all optimization/inlining/register-placement paths; programs without Move types emit no such helper. Extend `owners_` entries to carry their root type and use the helper for scope drops, explicit drops, reassignment, and field drop-replace.

Move aggregates always use memory/indirect aggregate ABI on both targets: System V `MEMORY`/stack/sret and Windows by-reference/sret. Do not split Move fields into registers. For by-value Move arguments, the caller materializes the argument in the ABI location and zeroes the consumed source at evaluation time; the callee copies the incoming bytes into its own frame parameter slot and registers that slot as an owned parameter dropped at exit unless moved. For Move returns, stage/transfer the result into the caller-provided sret/temp, zero the moved local/temp, then drop remaining owners. Copy structs and enums keep their current ABI and must remain bit-for-bit unchanged. Arrays and structs containing arrays are always memory-class even when Copy.

Extend `checkNumericStructFields` and all export/native boundary checks so arrays, Move structs, and any struct containing `buffer`/arrays/Move fields are rejected (`E0391`/`E0393`/`E0385`/`E0507` as applicable); they must never enter the numeric-only C ABI allowlist.

### Milestone 3: typed buffer storage, `Stack<T>`, and `Option`/`Result`

**Typed buffer builtins.** Add the smallest intrinsics needed for generic byte-backed containers, in the existing std builtin style:

- `Buffer.SizeOf::<T>() -> i32` and `Buffer.AlignOf::<T>() -> i32`: compile-time layout constants for a concrete sized type `T` (including arrays); no runtime helper call.
- `Buffer.Load::<T>(in buffer data, i32 offset) -> T`: unsafe builtin; reads exactly `sizeof(T)` bytes at byte offset `offset` and returns `T`.
- `Buffer.Store::<T>(ref buffer data, i32 offset, T value)`: unsafe builtin; writes exactly `sizeof(T)` bytes at `offset`; arguments evaluate left-to-right.

`Load`/`Store` require explicit type arguments, require `T` to be Copy (`E0703`), reject `void`/invalid type arguments (`E0503`), and are unsafe-gated (`E0380`) like `Buffer.NewUninitialized`. They bounds-check `0 <= offset` and `offset <= Buffer.Length(data) - sizeof(T)` before any read/write; failure uses status `101` and exact stderr `buffer index out of bounds\n`. They perform exact-width byte copies independent of alignment (x86-64 unaligned access is safe); arbitrary bytes reinterpreted as types with validity constraints (`bool`, enums, `str` pointers) are the caller's unsafe responsibility. `SizeOf`/`AlignOf` are safe and return layout constants for concrete types. The parser's existing turbofish form for qualified calls (`Buffer.Load::<T>`) is extended only for these builtin resolution paths; `e.typeArgs` must be substituted in generic clones so library methods lower against concrete `T`.

**`lib/Stack.nife`.** Provide a generic Move struct and free constructor functions because there are no static methods/constructors with inference:

```nife
namespace Stack;
using std;

public struct Stack<T> {
    private buffer Storage;
    private i32 ItemCount;
    private i32 SlotCapacity;
    private i32 Stride;
    // methods below
}

public Stack<T> New<T>() { ... }                  // called as Stack.New::<i32>()
public Stack<T> WithCapacity<T>(i32 capacity) { ... }
```

Public operations: `Count()`, `Capacity()`, `IsEmpty()`, `Get(i32 index, ref T value) -> bool`, `Peek(ref T value) -> bool`, `Reserve(i32 capacity) -> bool` (`mut`), `Push(T value) -> bool` (`mut`), `Pop(ref T value) -> bool` (`mut`), and `Clear() -> bool` (`mut`). `T` is restricted by the generic type-argument rules to Copy value types (`Stack<buffer>`/`Stack<Stack<i32>>` report `E0503`). Storage uses `stride = alignUp(sizeof(T), alignof(T))`, a private buffer whose length is `SlotCapacity * stride`, and `ItemCount <= SlotCapacity`; `New` starts empty, `WithCapacity` reserves a positive bounded capacity, `Reserve` grows by `max(8, capacity * 2)` up to the bounded maximum, copies `ItemCount * stride` valid bytes with `Buffer.Copy`, and reassigns `Storage` (dropping the old buffer). `Push` grows before storing, `Pop` decrements then loads the top slot, `Peek` loads without decrementing, and `Clear` sets `ItemCount` to zero without freeing storage. Invalid/overflowing requests return `false` without modifying the stack. `Load`/`Store` calls are wrapped in `unsafe` blocks inside the library and only touch initialized slots; slots past `ItemCount` are never read. `Stack<T>` is Move solely because `Storage` is an owned field: moving it transfers `Storage` and leaves the source droppable/no-op; dropping it drops `Storage`; `Pop`/`Clear` do no per-element drops because `T` is Copy. No element pointer or storage field is exposed to users; one stack is not thread-safe without external synchronization, matching `buffer`/`Arena`.

**Library `Option` and `Result`.** Add reusable `lib/Option.nife` (`namespace Option; public enum Option<T> { None, Some(T) }`) and `lib/Result.nife` (`namespace Result; public enum Result<T, E> { Ok(T), Err(E) }`) using existing generic payload-enum rules. Provide only usable, non-panicking convenience methods: `Option.IsSome()`, `IsNone()`, `UnwrapOr(T fallback)`; `Result.IsOk()`, `IsErr()`, `UnwrapOr(T fallback)`, `UnwrapErrOr(E fallback)`. `T`/`E` are Copy payload types only in this plan; `Option<Stack<T>>`, `Result<buffer, ...>`, `Map`/`AndThen` (own method type parameters are `E0508`), `?`, and panicking unwrap are out of scope. The modules use no compiler magic; they are ordinary library definitions loaded by `using Option;`/`using Result;` and qualified names.

**Catalog and groups.** Add `Stack`, `Option`, and `Result` to `lib/catalog.json`: keep the established Collections group at six modules, add a new `containers` group (`Stack`, `Option`, `Result`), update `tests/libraries.py` from 44/8 to 47/9 modules/groups and add `tests/libraries/containers.nife`. The group checker must accept turbofish library calls (for example `Stack.New::<i32>()`) while still verifying all new modules are exercised.

## Diagnostics

Existing codes are reused where their meaning still fits. New codes use the unused `E07xx` range and are added only for new conditions:

| Code | Condition |
| --- | --- |
| `E0700` | Invalid fixed-array type length or layout: zero/negative/non-integer/overflowing `N`, or unsupported length expression in `[T; N]`. |
| `E0701` | Array literal error: empty `[]`, wrong element count for the expected `[T; N]`, repeat count mismatch, or no expected array type to check/elaborate a literal. |
| `E0702` | Partial move/copy of an owned subobject: reading/moving/returning a Move field or array element by value, or whole-receiver assignment on a Move struct method. |
| `E0703` | Move type used where Copy is required: Move array repeat element, `Buffer.Load`/`Buffer.Store` with non-Copy `T`, Move aggregate in a copy-only context (including ternary/match result restrictions). |
| `E0704` | Attempt to `drop` an individual owned field or array element; only a whole owning value may be dropped. |

Reused diagnostics include `E0310` mismatches, `E0319` unsupported/layout fields, `E0320`/`E0602`/`E0407` mutation through immutable/borrowed receivers, `E0325` compound indexed assignment, `E0336` discarded aggregate, `E0360`-`E0363` modes/borrows, `E0373`/`E0600` moved/maybe-moved use, `E0380` unsafe calls, `E0391`/`E0393`/`E0385` C ABI rejection, `E0426` Move/buffer payload rejection, `E0432` invalid match-expression result, `E0503` invalid generic type argument, `E0507` generic-derived C ABI rejection, `E0603`/`E0605` live-loan conflicts, and `E0609` deferred field/element/generic views. Runtime failures are fixed oracles: array bounds status `101`, stderr `array index out of bounds\n`; typed buffer bounds status `101`, stderr `buffer index out of bounds\n`.

## Work packages, ownership, and waves

Each package has one accountable specialist. File ownership is exclusive within a wave; a later wave may reuse a file only after the earlier owner has landed and the conductor has integrated it. The conductor owns shared contract decisions, integration, and `CMakeLists.txt` registration unless assigned below. No package edits another package's owned files. Test-fixture packages may author disjoint fixtures in parallel with implementation but must not change compiler source; their execution waits for the corresponding implementation wave.

| Package | Specialist role | Owned files | Depends on | Deliverable |
| --- | --- | --- | --- | --- |
| WP1.1 Array frontend and types | `orchestra-implementer` | `src/frontend/ast.h`, `src/frontend/parser.h`, `src/frontend/parser.cpp`, `src/frontend/sema.h`, `src/frontend/sema.cpp`, `src/frontend/generics.h`, `src/frontend/generics.cpp`, `tests/unit/array_tests.cpp`, `CMakeLists.txt` | none | Parse `[T; N]`, array literals/repeat/indexing, type identity/name/mangling, Copy-only validation, layout/cycle/overflow, array views and generics metadata; add `array_unit` CTest target. No codegen edits. |
| WP1.2 Array ABI and lowering | `orchestra-implementer` | `src/codegen/abi.h`, `src/codegen/codegen.cpp`, `src/codegen/runtime_memory.cpp` | WP1.1 | Memory-class array ABI and struct-containing-array rejection from register classification, array literal/index/assignment/param/return lowering, bounds cold path/`$Array.BoundsFail` only when referenced, exclusions from inlining/register/vector optimizations; no change to existing Copy-struct codegen. |
| WP1.3 Array fixtures | `orchestra-implementer` | `tests/cases/array_*.nife`, `tests/compile_fail/array_*.nife`, `tests/apps/arrays_app.nife`, `tests/applications.py` (array app registration only) | none to author; run after WP1.2 | Positive/nested/field/generic/array views/bounds cases, diagnostics `E0700`/`E0701`/`E0703`/C ABI rejection, exact stderr cases, and app registration; any milestone-1 copy-only element rejection case is repurposed in WP2.3 when Move arrays become valid. |
| WP1.4 Gate A verification | `orchestra-verifier` | no source ownership | WP1.1, WP1.2, WP1.3 | Build and run focused array checks plus existing suites on Linux and Windows/Wine; confirm baseline ABI and unchanged non-array binaries/tests. |
| WP2.1 Move classification, owned fields, and flow | `orchestra-implementer` | `src/frontend/ast.h`, `src/frontend/sema.h`, `src/frontend/sema.cpp`, `src/frontend/ownership.cpp`, `src/frontend/generics.cpp`, `tests/unit/owned_field_tests.cpp`, `CMakeLists.txt` | Gate A | Copy/Move predicate, owned fields/arrays of Move, recursive drop-plan metadata, field/element place borrows and drop-replace diagnostics, Move flow/generic validation; add `owned_field_unit`. |
| WP2.2 Move ABI, drop glue, and lowering | `orchestra-implementer` | `src/codegen/abi.h`, `src/codegen/codegen.cpp` | WP2.1 | Synthesized internal drop helpers, typed owner entries/recursive drops, drop-replace for fields/elements, move-aware by-value aggregate args/params/returns, Move memory-class ABI on both targets, field/element call borrows, existing Copy ABI untouched. |
| WP2.3 Owned-field fixtures | `orchestra-implementer` | `tests/cases/owned_*.nife`, `tests/compile_fail/owned_*.nife`, `tests/apps/owned_fields_app.nife`, `tests/applications.py` (owned app registration only) | none to author; run after WP2.2 | Drop order, reassignment, partial move/drop diagnostics, Move arrays, nested Move structs, buffer fields, generic structs with buffer fields, parameter/return moves, C ABI rejection, and repurposing the two obsolete buffer-field compile-fail fixtures. |
| WP2.4 Gate B verification | `orchestra-verifier` | no source ownership | WP2.1, WP2.2, WP2.3 | Linux and Windows/Wine focused and regression checks; stress double-drop/leak/use-after-move paths; verify existing Copy-struct ABI and numeric C interop unchanged. |
| WP2.5 Gate B review | `orchestra-reviewer` | no source ownership | WP2.4 | Review integrated ownership/drop/ABI code for double drop, leaks, use-after-move, drop-order/return staging, register clobbering, and C ABI leaks; findings return to owners, no reviewer edits. |
| WP3.1 Typed builtin frontend | `orchestra-implementer` | `src/frontend/ast.h`, `src/frontend/builtins.h`, `src/frontend/parser.h`, `src/frontend/parser.cpp`, `src/frontend/sema.h`, `src/frontend/sema.cpp`, `src/frontend/generics.cpp`, `tests/unit/container_tests.cpp`, `CMakeLists.txt` | Gate B | Recognize `Buffer.Load::<T>`, `Buffer.Store::<T>`, `Buffer.SizeOf::<T>`, `Buffer.AlignOf::<T>` with explicit type args, substitution, Copy checks, unsafe gating, and bounds contract; add `container_unit`. |
| WP3.2 Typed builtin lowering | `orchestra-implementer` | `src/codegen/codegen.cpp` | WP3.1, WP2.2 | Lower size/align constants, exact-width load/store with bounds and unsafe semantics, aggregate return/argument handling for typed values, no allocator/runtime changes. |
| WP3.3 Container and Option/Result libraries | `orchestra-implementer` | `lib/Stack.nife`, `lib/Option.nife`, `lib/Result.nife`, `lib/catalog.json`, `tests/libraries/containers.nife`, `tests/libraries.py` | WP3.1 to author; run after WP3.2 | Implement `Stack<T>` and reusable `Option`/`Result` APIs, private storage invariant, catalog entries and new `containers` group/count checks. |
| WP3.4 Container fixtures and integration app | `orchestra-implementer` | `tests/cases/stack_*.nife`, `tests/compile_fail/stack_*.nife`, `tests/cases/option_result_*.nife`, `tests/apps/containers_app.nife`, `tests/applications.py` (containers app/shared-wrapper registration only) | none to author; run after WP3.2 and WP3.3 | Stack growth/empty/clear/pop/peek/struct/array/str/enum tests, intrinsic unsafe/bounds/type-arg negatives, Option/Result library behavior, shared-wrapper export isolation case. |
| WP4.1 Documentation sync | `orchestra-scribe` | `README.md`, `lib/README.md`, `tests/README.md`, `src/README.md`, `plans/README.md`, `plans/language-completeness.md`, `plans/rust-parity.md`, `CHANGELOG.md` | WP3.2, WP3.3, WP3.4 | Document exact syntax, Copy/Move/drop/borrow/ABI/FFI rules, diagnostics, library APIs/limits, catalog counts, verification results, and deferred gates. No source/test changes. |
| WP4.2 Final verification | `orchestra-verifier` | no source ownership | WP4.1 | Run full build/CTest and Linux/Windows/Wine suites and report exact commands/results; Gate C. |
| WP4.3 Integrated review | `orchestra-reviewer` | no source ownership | WP4.2 | Final review of all milestones for correctness, regressions, data loss/leaks, ABI/FFI, diagnostics, and missing tests; findings fixed by owners and affected checks rerun. |

**Dependency waves.** Wave 1: WP1.1 and WP1.3 author in parallel; WP1.2 after WP1.1; WP1.4 after all three. Gate A must pass before Wave 2. Wave 2: WP2.1 and WP2.3 author in parallel; WP2.2 after WP2.1; WP2.4 after WP2.2/2.3; WP2.5 after WP2.4 and resolution of material findings. Gate B must pass before Wave 3. Wave 3: WP3.1; then WP3.2 and WP3.3 in parallel (WP3.4 may author in parallel from the contract); run WP3.4 after WP3.2/3.3; then WP4.1, WP4.2, WP4.3. Wine-using verification runs are serialized through CTest's existing `RESOURCE_LOCK wine`/driver execution, never concurrent.

## Verification commands and tests

Build and full checks from the repository root:

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
ctest --test-dir build --output-on-failure
python3 tests/run_tests.py --nifec build/nifec --require-windows
python3 tests/applications.py --nifec build/nifec --require-windows
python3 tests/libraries.py --nifec build/nifec --require-windows
python3 tests/struct_abi.py --nifec build/nifec --require-windows
```

Focused milestone runs:

```sh
python3 tests/run_tests.py --nifec build/nifec --filter array --require-windows
python3 tests/run_tests.py --nifec build/nifec --filter owned --require-windows
python3 tests/run_tests.py --nifec build/nifec --filter stack --require-windows
python3 tests/run_tests.py --nifec build/nifec --filter option_result --require-windows
```

Add `array_unit`, `owned_field_unit`, and `container_unit` C++ targets to `CMakeLists.txt`; run the binaries directly as well as through CTest. `--require-windows` is Wine unless a native Windows host is available; missing Wine/GCC/MinGW prerequisites are reported as skipped/blocked, never pass. Native Windows execution remains unverified. If performance is measured, use the existing `tests/bench.py` protocol with 11 runs/3 warmups for any regression signal; do not claim Windows native timings.

Test matrix:

- **Arrays (Gate A):** `[i32; 4]`, `[bool; 3]`, `[str; 2]`, nested arrays, scalar/payload enums, Copy structs, array fields and generic arguments; layout/alignment and `Type` equality/mangling unit assertions; literals, repeat, element reads/writes, loops, params/returns, whole-array `in`/`ref` params and local views; bounds failure status `101` with exact stderr; diagnostics `E0700`/`E0701`/`E0703`, compound index `E0325`, discard `E0336`, equality/cast rejection, export/extern rejection; Linux and Windows/Wine execution.
- **Owned fields and Move (Gate B):** `buffer` fields in concrete and generic structs, nested Move structs, arrays of `buffer`/Move structs, constructor moves, by-value parameter and return ownership, explicit `drop`, scope order, field/element drop-replace, RHS-before-drop ordering, loops/branches/matches/early returns, moved-source zeroing, partial move/drop diagnostics `E0702`/`E0704`, self-assignment `E0610`, field/element call borrows/conflicts, Move C ABI rejection, and unchanged `struct_abi.py` plus existing Copy-struct ABI tests.
- **Typed storage and containers (Gate C):** `Buffer.SizeOf/AlignOf` constants for scalars/structs/arrays; `Load/Store` bounds failure, unsafe gating, non-Copy rejection, unaligned offsets and nested Copy values; `Stack<T>` for scalars/structs/arrays/str/enums including growth, reserve, push/pop/peek/get/clear, empty/invalid behavior, content preservation across reallocations, drop/move lifecycle and many-iteration stress; `Option`/`Result` construction, matching, methods, nested Copy payloads, rejected Move payload/type arguments; all 47 libraries and new group on Linux and Windows/Wine; shared wrapper exporting only a plain numeric wrapper while using generic/Stack code internally; no leaked extra exports or runtime helpers in programs that do not use new features.

## Acceptance criteria and gates

- **Gate A (arrays):** all new array unit/positive/negative tests pass on Linux and Windows/Wine; existing suites pass; only `E0700`, `E0701` (and `E0703` where applicable) are added in this stage; existing Copy-struct layout/ABI/codegen outputs are unchanged; programs not using arrays emit no `$Array.BoundsFail` helper. Do not start Wave 2 before Gate A.
- **Gate B (owned fields and Move):** all owned-field/array tests, existing suites, and `struct_abi.py` pass on Linux and Windows/Wine; reviewer finds no unresolved double-drop, leak, use-after-move, drop-order, return-staging, register-clobber, or C-ABI bypass issues; Move values never enter exports/extern/shared signatures; partial moves/drops are rejected as designed; no allocator/GC change. Do not start Wave 3 before Gate B.
- **Gate C (containers and libraries):** typed builtins, `Stack<T>`, `Option`, and `Result` tests pass; library catalog/group checks pass for 47 modules and 9 groups; C ABI and shared-wrapper isolation checks pass; all focused and full commands above pass on Linux and Windows/Wine (or documented environment skips); documentation matches measured behavior; final review findings resolved.
- **Compatibility/performance:** existing valid Copy programs retain behavior and unchanged ABI/layout; existing numeric C interop remains strict. No unrelated benchmark median regresses by more than 3%; recheck any >3% result with 11 runs/3 warmups rather than accepting it. New features have no performance claim beyond amortized `Stack` growth and no per-push allocation while capacity is available.
- **Scope discipline:** no tracing GC, refcount classes, third-party dependencies, user destructors, Move payload enums, generic Move type arguments, C ABI arrays/containers, or language-level slices are added by this plan.

## Assumptions, risks, and non-goals

- Autonomous defaults: `[T; N]` uses a literal positive length; array literals require an expected type; whole-array views are local-only like existing struct views; generic type arguments remain restricted to Copy value types (so `Stack<T>` elements are Copy and generic `Stack<Stack<T>>`/`Option<Stack<T>>` are rejected with `E0503`); `Option`/`Result` are ordinary library enums, not compiler built-ins; `Buffer.Load`/`Store` are unsafe intrinsics hidden behind safe `Stack<T>` operations; fields of library structs are private by declaration.
- **Move payload enums gate (deferred):** `Option<buffer>`, `Result<Stack<T>, E>`, matching/binding Move payloads, partial moves out of enum payloads, and Move type arguments need a separate plan covering move bindings, guard failure, per-variant drops, and binding temporaries. Current `E0426`/`E0503` behavior remains until then.
- **Existing constructor privacy caveat:** current positional struct construction does not enforce field privacy everywhere (`tests/apps/helpers.nife` relies on constructing a public struct with a private field across a namespace). `Stack<T>` therefore exposes no storage-field access and its methods bounds-check typed loads/stores; external construction with forged fields can only cause API failures/bounds exits, not out-of-bounds memory access. Adding constructor-privacy rules is a separate language change.
- **Highest risks and mitigations:** move-aware aggregate lowering can double-drop or leak if staging copies are not zeroed/transferred; isolate with one helper/owner invariant, explicit tests for every staging site, and Gate B review. Array-of-Move drops can be superlinear or stack-overflow if unrolled; emit reverse-loop drop helpers and keep large arrays as loops. ABI changes can silently alter existing Copy structs; force only new arrays/Move aggregates to memory-class paths and assert unchanged existing classifier/codegen behavior. Typed load/store can fabricate invalid values; mark them unsafe, document the invariant, and keep all library uses inside checked storage. Generic cloning must substitute array element types and builtin type arguments; add clone/cache/mangle tests. Ownership flow growth could approach compile-time budgets; keep per-root state and conservative root-level loans, and measure only if compile times regress.
- **Explicit non-goals:** byte slices/slicing syntax, returned views or borrows, field/element-level local view declarations, expanded generic views, const generics/length expressions, dynamic arrays beyond `Stack<T>`, array/struct C ABI layouts, `Result`/`Option` operators or traits, custom destructors, RC/classes, closures, and GC. `str` remains non-owning and `buffer` remains affine move-only.
