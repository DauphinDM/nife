# Traits, Interfaces, Bounds, and Impl Dispatch (Issue #6)

Status: M1 implemented and landed through `5d50172`. WP-T1–WP-T5 landed, WP-T6 integrated verification was observed (see `WP-T6 integrated verification result` below), WP-T7 synced active docs, and WP-T8 integrated review source fixes were running separately. This plan records the first Nife-native interface and bounded-generic milestone (M1), with dynamic trait objects explicitly deferred as an optional, gated M2. The pre-implementation findings and design sections below are historical plan context; the M1 language rules and limits describe the delivered implementation.

## Goal and first milestone

Add `interface` declarations, interface implementations, type-parameter bounds, and static interface dispatch for Nife's existing value structs, scalar enums, payload enums, and concrete generic instances. The first milestone must let an application express contracts such as `Named`, `Storage`, or `EventHandler` and write generic functions, structs, enums, and methods constrained by those contracts without introducing a runtime object model, vtables, or new ABI.

M1 is intentionally **static dispatch through monomorphization**. Calls through a bound are resolved against the declared interface bounds, specialized to the concrete type argument, and lowered to an ordinary internal Nife function taking the existing hidden `this` pointer receiver. The concrete implementation function carries the interface identity in its internal link name. There is no interface-typed value, no vtable, no fat pointer, no heap allocation, no layout change, and no new codegen path.

This fits Nife's current design: generics already instantiate concrete clones into the normal concrete function/struct/enum vectors; methods already lower to internal functions with a hidden `In`/`Ref` receiver; codegen already emits only symbols reachable from `Main` or exports.

## Pre-implementation findings and evidence (historical)

### Syntax, AST, parser, and driver

- `interface` and `impl` are already lexer keywords (`src/frontend/lexer.cpp:74-75`, `src/frontend/token.h:26-27`), but parsing discards them through `skipUnsupportedItem()` with `E0210` (`src/frontend/parser.cpp:405-432`, `:1160-1161`, `:1612-1613`). There is no `for` token; `for` is currently an ordinary identifier.
- `TypeParam` carries only `name` and source location (`src/frontend/ast.h:238-241`). `parseTypeParameterList` accepts identifiers and commas only (`src/frontend/parser.cpp:299-358`), so bounded parameters such as `T: Named` have no representation yet.
- Struct methods are declared inside `struct` bodies with optional visibility and `mut`, a hidden `this` receiver, and block or `=>` bodies (`src/frontend/parser.cpp:659-772`). Enum methods reuse the same `Function` representation, with `ownerIsEnum`, `Owner$Method` link names, and separate method maps (`src/frontend/ast.h:293-336`; `src/frontend/sema.h:227-243`). `looksLikeEnumMethod` (`src/frontend/parser.cpp:129-133`) is the existing pattern for distinguishing typed members from variants and must be mirrored carefully for interface members.
- Active docs still claim `interface`/`impl` are rejected with `E0210` (`src/README.md:67`, `lib/README.md:97`, `:104`), and the compile-fail fixtures `tests/compile_fail/impl_unsupported.nife`, `tests/compile_fail/interface_unsupported.nife`, plus `tests/compile_fail/struct_nested_decl.nife`, encode the old behavior. These are active stale claims/fixtures to replace or update; historical plan text stays historical.
- `Program` has concrete and template vectors for structs, enums, and functions only (`src/frontend/ast.h:343-352`). The driver merges those vectors and adjusts template method owner indices across files (`src/driver/driver.cpp:461-478`). Interface and impl declarations must be added to this merge path.

### Generics and template substitution

- G1/G2 already use lazy, demand-driven concrete clones with separate identity/cache state and structural `$` mangling (`src/frontend/generics.h:7-39`, `src/frontend/generics.cpp:131-337`; `src/frontend/sema.cpp:1509-1752`). `cloneStructTemplateForInstance`, `cloneEnumTemplateForInstance`, and `cloneFunctionTemplateForInstance` substitute type parameters in signatures, bodies, pattern bindings, and guards, and reset sema-derived ids/symbols.
- There is no bound metadata on templates and no notion of a method call resolved from a type parameter's declared bounds. Because generic bodies are checked only after concrete substitution (per-instance checking, no abstract template checker), a bound call in a clone sees the concrete receiver type. The implementation must therefore preserve the fact that the receiver originated from a bounded type parameter; otherwise concrete inherent methods or another interface impl could silently change what a generic body calls.
- Existing generic link names are `Namespace.Name$g<count>$<encodedArgs...>` for functions and `Namespace.Owner$g<count>$<encodedArgs...>$Method` for methods (`src/frontend/generics.cpp:189-208`). Interface impl methods need a distinct, collision-free namespace of link names.

### Sema, methods, and C boundaries

- Method calls resolve instance methods on lvalue receivers, check visibility/arity/modes/borrows/mutability, and rewrite to ordinary `Call` nodes with the receiver as argument zero (`src/frontend/sema.cpp:3078-3365`). Struct and enum method maps are separate because raw struct and enum ids overlap (`src/frontend/sema.cpp:4526-4668`). Any new impl/interface maps must use kind-qualified or structurally qualified keys, not raw numeric owner ids alone.
- Interface/default-method bodies cannot be checked as concrete methods directly: they must be checked per implementation with a synthetic Self bound so concrete fields, inherent methods, or enum payload introspection cannot leak into the contract.
- C ABI checks are centralized in `checkFunction` and `checkGenericABIBoundary`: enums, non-numeric struct fields, and generic-derived types are rejected at export/extern boundaries (`src/frontend/sema.cpp:1792-1810`, `:4383-4501`), and only non-method exports enter the export list (`src/frontend/sema.cpp:4417`).

### Codegen, ABI, ownership, views, and WebFrame

- Codegen builds a function table by `Function::linkName()`, excludes methods from exports and entry-point selection, and schedules only functions reachable from `Main` or exported roots (`src/codegen/codegen.cpp:6592-6645`). Methods are also excluded from inlining and entry paths (`src/codegen/codegen.cpp:300`, `:3943`, `:5065`). Concrete impl methods lowered as ordinary `Call`s should therefore require no new codegen or reachability machinery unless the audit finds a symbol-table or path defect.
- Aggregate ABI classification is keyed only by concrete `StructDef`/payload-enum layout (`src/codegen/abi.h`); adding an interface implementation must not alter layout, field offsets, discriminants, copy semantics, or C ABI eligibility of numeric-only structs.
- Ownership is type/flow based and already covers methods, moves, drops, calls, enum payloads, and match guards; local views are limited to `buffer` and non-generic concrete structs (`src/frontend/sema.cpp:2281-2335`, `ownership.cpp`). M1 adds no interface-typed storage or returned borrows, so it must reuse these rules unchanged.
- WebFrame phase 1 deliberately has no Nife callbacks or function pointers: the native helper owns callbacks and Nife polls a bounded event queue through scalar/u64/str/`in`/`ref buffer` extern calls (`plans/webframe-phase1.md:31-33`, `:50-57`; `plans/webframe.md:59`, `:70`). Static interfaces do not need to change this boundary; callback-free event adapters can use static contracts or ordinary enum/struct dispatch, while a future heterogeneous handler registry can motivate M2 only after callback/collection prerequisites exist.

## M1 language rules

### Surface syntax

The keyword is `interface` (matching the existing reserved keyword and C#-style application ergonomics). Impl blocks use Rust-style `impl Interface for Type` because the interface name comes first, matches qualified dispatch (`Interface.Method(value)`), and leaves implementation selection unambiguous. The `for` in an impl header is a **contextual identifier** checked as text after the interface name; it is not added to `TokenKind`, preserving existing programs that use `for` as an ordinary identifier.

```nife
public interface Named {
    str Name();
    i32 Score();
    bool IsPositive() => this.Score() > 0;   // default method
}

public interface Ranked : Named {             // supertrait
    i32 Rank();
}

struct Player {
    public str name;
    public i32 score;
}

impl Named for Player {
    str Name() => this.name;
    i32 Score() => this.score;
}

impl Ranked for Player {
    i32 Rank() => this.score / 10;
}

i32 Describe<T: Named>(in T value) => value.Score();

T Best<T: Named + Ranked>(in T a, in T b) {
    if (a.Rank() >= b.Rank()) { return a; }
    return b;
}
```

Rules:

- `interface Name { ... }` and `interface Name : Super1, Super2 { ... }` are top-level declarations with the existing `public`/`private` type visibility (default private). Supertrait names may be qualified.
- Interface members are instance method declarations only: optional `public` is accepted as redundant, optional `mut` marks a `Ref` receiver, the usual receiver mode is `In`, and parameters use the existing `mut`/`in`/`ref` grammar. A member ending in `;` is required; a `=> expr;` or block body makes it a default method. `private`, `export`, `extern`, `static`, and `unsafe` on an interface or impl member are rejected with `E0408`. A method's own generic parameter list is rejected with `E0508`, matching existing methods.
- `impl Interface for Type { ... }` is top-level with no visibility or export modifier. Impl methods use the same method grammar as struct methods, have bodies, and may omit or redundantly write `public`; `private` is rejected. Methods not declared by the interface are rejected (helpers belong in free functions or inherent methods).
- Type-parameter bounds use `T: Interface` and `T: InterfaceA + InterfaceB` inline in type-parameter lists on generic functions, generic structs, and generic enums (and therefore on methods using their owner's type parameters). Bounds must name interfaces (possibly qualified). Duplicate bounds, empty/malformed bound lists, bounds naming a non-interface, and cyclic supertraits are diagnosed; there is no `where` clause, default bound, auto trait, or higher-ranked bound in M1.
- Generic interface declarations (`interface Mapper<T>`) and generic/blanket impl headers (`impl<T: Named> Named for Box<T>`) are parsed enough to issue `E0234`; they are deferred, not silently accepted.
- A bound type argument may be any concrete value type accepted by G1/G2 (scalars, `bool`, `str`, structs, scalar/payload enums, and concrete generic instances) provided it has an implementation. Interfaces themselves are not value types in M1: using an interface name in a field, parameter, return, generic argument, cast, or local type position reports `E0234`.
- `Trait.Method(receiver, args...)` is the explicit interface-qualified call (UFCS). It is available when dot-call ambiguity or scope rules would otherwise hide an interface method. `Trait.Method` is not a free function and cannot be called without the receiver argument.

### Interface, impl, visibility, and coherence rules

- Interface names share the type namespace with structs, enums, templates, functions, and builtins. Duplicate interface names or cross-kind collisions report `E0224`. Interface signatures resolve types in the interface's namespace and `using` set; impl signatures and bodies resolve in the impl's namespace and `using` set.
- Interface visibility follows existing type visibility: public interfaces are accessible across namespaces; private interfaces are usable only in their declaring namespace. Contract method accessibility derives from the interface and target type; there is no independent per-method visibility. A private inherent method still blocks trait-method fallback with `E0404`.
- An impl target must be a nominal Nife struct or enum, including scalar enums, payload enums, and **concrete** generic instances such as `Box<i32>` or `Option<i32>`. Builtins, `str`, `buffer`, `void`, type parameters, interfaces, and non-nominal types are rejected with `E0227`. No generic/conditional impl headers are accepted in M1 (`E0234`).
- Orphan/coherence rule: an impl must be declared in the namespace that declares the interface or the namespace that declares the nominal target type (for a concrete generic instance, the target template's namespace). Otherwise report `E0227`. A second impl of the same interface for the same canonical concrete self type anywhere in the program reports `E0228`. Because M1 has no generic impls, overlap checking is exact duplicate detection using the canonical type key/mangle, not unification.
- An impl must provide every required interface method or inherit its default, and must implement every transitive supertrait for the same self type. Missing required methods, extra methods, receiver mutability mismatches, parameter arity/type/mode mismatches, return-type mismatches, and missing supertrait impls report `E0229`. Duplicate method names inside one interface or impl report `E0402`.
- Default methods are not inherited as shared code and are not virtual slots. For each concrete impl missing a default method, sema synthesizes a concrete impl method specialized to that self type, using the interface declaration's namespace/usings for body name resolution and the impl's self type for the receiver. An impl method with the same name overrides the default. Default bodies are checked with a synthetic Self bound: only methods in the interface and its supertrait closure may be called on `this` (resolved to the concrete impl/default), and `this` cannot access concrete fields, inherent methods, or enum payload patterns. Default recursion and calls to overridden methods resolve to the concrete impl. `this.Score()` in a default method therefore calls the impl's override when present. Ownership and borrow checking run on every synthesized method.
- Supertrait obligations are explicit: implementing `Ranked : Named` requires an existing `impl Named for Player` for the same type. There is no implicit impl inheritance, diamond, or subtyping between interfaces. Cycles and duplicate supertraits report `E0226`. Implementing a subinterface does not require a new impl block for supertrait methods if the separate supertrait impl/default already exists.

### Bounds and monomorphized dispatch

- Bounds are declarations on templates, not runtime constraints. They are validated syntactically and resolved to interface ids on the template. A concrete instantiation of a bounded generic function, struct, enum, or method must have an impl of each required interface (transitively including supertraits) for every concrete type argument; a missing impl reports `E0230` at the instantiation site. This applies even when the generic declaration is not called from a checked body if it is materialized as a type used by a field/impl/signature.
- Checking stays consistent with G1/G2 per-instantiation checking: there is no abstract constraint solver over template bodies. Bounds are satisfied against concrete substituted types, and a generic body is checked once per concrete clone. Therefore a nested call requiring a stronger bound succeeds only for concrete type arguments that satisfy it, and fails with `E0230` for those that do not.
- Bound closure: `T: Sub` includes `Sub` and all transitive supertraits for method lookup and satisfaction. `T: A + B` unions both closures. If two bounds or two in-scope interfaces provide the same method name for a dot call, the call is ambiguous (`E0231`); use `Interface.Method(value, ...)` or narrow the bound set.
- Dispatch must be determined by interface identity, never by the concrete type's accidental method names. A call such as `value.Score()` in a template with `T: Named` resolves to `Named.Score`. After substituting `T = Player`, it must call the `impl Named for Player` function even if `Player` also has an inherent `Score` or an impl of another interface `Other.Score`. This requires preserving bound provenance through cloning (detailed below), not re-running ordinary concrete name lookup.
- Concrete method resolution order on a value of known concrete type is:
  1. Existing inherent method on that struct/enum, preserving current visibility, receiver, borrow, and `E0404` behavior. An inaccessible inherent method is an error; do not fall back to a trait method.
  2. Otherwise, interface methods whose declaring interface is accessible and in scope (current namespace or `using`), restricted to impls for the receiver's concrete type. One match dispatches statically; multiple matches report `E0231`; a method that exists only through an out-of-scope interface reports `E0232` with a `using`/qualified-call hint; no match reports `E0403`.
  3. `Interface.Method(receiver, ...)` bypasses dot-call scope and ambiguity. It resolves that exact interface and requires an impl for the receiver's concrete type; no impl or an invalid receiver for that contract reports `E0233`. Receiver mutability/lvalue/borrow checks reuse `E0405`/`E0406`/`E0363`.
- On a generic receiver whose type is a bounded type parameter, only declared bounds (including supertraits) participate. Concrete impls/inherent methods are not visible at that point. If provenance says the receiver came from a bounded type parameter, the bound-chosen interface is recorded on the call before the concrete impl is selected, so substitution cannot change dispatch.
- Receiver rules stay aligned with existing methods: hidden `this` is always a borrowed pointer (`Mode::In` for read-only, `Mode::Ref` for `mut`), calls require an lvalue root in a local/parameter/`this` (including nested fields/views as existing methods allow), and no by-value receiver or implicit copy is introduced. Static functions, associated types/constants, operators, conversions, and fields in interfaces are out of scope.

### Ownership, views, and lifetimes

- No lifetime annotations, returned borrows, or interface-typed values are added. Static dispatch lowers to existing concrete method calls, so receiver borrows, argument evaluation order, `in`/`ref`/value modes, buffer moves/drops, pending argument borrows, view loan conflicts, match guards, and ownership flow reuse the existing rules without a parallel checker.
- Interface methods may use the same parameter and return forms as existing methods, including `buffer`, `mut buffer`, `in`/`ref buffer`, structs, enums, and concrete generic values. Implementation signatures must match modes exactly. Generic type parameters remain restricted by G1/G2 (no `buffer` or `void` type arguments), so generic bounds never move owned buffers.
- Existing local views (`in`/`ref` of `buffer` or non-generic concrete structs) are unchanged. There are no interface-typed views, view fields, or trait-object references in M1. Methods called through a view/concrete receiver continue through the existing view/borrow checks. Synthesized default methods and impl methods are checked per concrete receiver, so `mut` default methods and buffer parameters get normal borrow/move diagnostics.

### ABI, FFI, exports, link names, and reachability

- Interface and impl declarations are Nife-internal. They cannot be `export` or `extern`, and interface names cannot appear in C ABI signatures (`E0234` for interface value types; existing `E0385`/`E0391`/`E0393` and `E0507` remain for enums, non-numeric structs, and generic-derived types).
- Adding an impl changes no layout or ABI: a numeric-only struct that implements interfaces remains eligible under the existing by-value numeric-only C ABI rules, with identical field offsets, size, classification, and exported wrapper behavior. Scalar/payload enums and generic-derived types remain rejected at the C boundary exactly as today. Exported non-generic wrappers may call bounded generic/interface code internally; only the wrapper's plain name is exported.
- All impl/default functions are internal methods with `isExport = false`, `isMethod = true`, and an explicit unique link name. Suggested formula, with `self` encoded by the existing structural concrete-type mangle (length/count prefixes are already unambiguous):
  `encodeConcreteTypeMangle(self) + "$tr" + len(qualifiedInterface) + ":" + qualifiedInterface + "$" + methodName`.
  For example a non-generic `Player` implementing `Named.Score` uses `T6:Player0:$tr5:Named$Score`; a concrete generic instance includes its encoded arguments (`T8:Game.Box1:I$tr10:Game.Named$Score`). User identifiers cannot contain `$`, and the qualified interface length prefix prevents concatenation ambiguity; the `$tr` segment cannot collide with existing inherent `Namespace.Owner$Method` or generic `...$g<count>$...$Method` names. Defaults and overrides for one `(impl, method)` share one concrete function; different interfaces/self types/namespaces remain distinct.
- Bound calls and UFCS calls are rewritten to ordinary `Call` nodes pointing at the concrete impl/default function. Codegen should need no new call lowering: existing method exclusion from exports/entry/inlining, link-name function table, and reachability walk (`src/codegen/codegen.cpp:6592-6645`) apply unchanged. Implementations/defaults that are never reachable from `Main` or exports must not emit symbols; reachable ones must emit exactly once. A shared build still requires a real export (`E0396`), and interface/impl symbols must never appear in ELF `.dynsym` or PE `.edata`.
- WebFrame/native helper code is not modified. No callbacks, indirect calls, vtable data, function pointers, or rodata relocations are introduced.

### Diagnostics

New codes use the unused `E0222`–`E0234` range. Existing codes are reused where their meaning already matches. `E0210` is retired: no parser or sema path emits it. In particular, the current "items are not supported in this compiler slice" path is removed, and nested declarations get `E0222`.

| Code | Condition |
| --- | --- |
| `E0210` | Retired; must not be emitted. Historical plan text may mention it. |
| `E0222` | Nested `struct`, `enum`, `interface`, or `impl` declaration; declarations must be top-level. Replaces `E0210` placement uses. |
| `E0223` | Invalid declaration-level interface/impl shape (for example visibility/export/static modifier on an impl). Member-level invalid modifiers/field shapes use `E0408`. |
| `E0224` | Duplicate interface name or collision with a struct, enum, template, function, or builtin. |
| `E0225` | Unknown or ambiguous interface in a supertrait list, bound, impl header, or interface-qualified call. |
| `E0226` | Invalid interface constraint: bound/supertrait target is not an interface, duplicate bound/supertrait, or cyclic supertrait graph. |
| `E0227` | Invalid impl target (non-nominal/builtin/`str`/`buffer`/`void`/type parameter/interface) or orphan impl (impl namespace matches neither interface nor target type namespace). |
| `E0228` | Duplicate/conflicting impl for the same canonical interface and concrete self type. |
| `E0229` | Impl contract mismatch: missing required method, extra impl method, signature/receiver/parameter-mode mismatch, or missing supertrait impl. |
| `E0230` | Concrete type argument does not satisfy a generic bound, including transitive supertrait obligations. |
| `E0231` | Ambiguous interface dot-call (multiple eligible in-scope impls, or multiple declared bounds/supertraits with the same method name). |
| `E0232` | Dot-call names an interface method that exists for the receiver type but whose interface is not in scope. |
| `E0233` | Invalid `Interface.Method(receiver, ...)` call: no impl for the receiver type or invalid qualified receiver. Mutability/lvalue/borrow failures still use `E0405`/`E0406`/`E0363`. |
| `E0234` | Gated M1 feature: generic interface declaration, generic/blanket impl header, interface used as a value/type in fields/params/returns/generic arguments/expressions, or other interface-as-type use. |

Existing diagnostics remain in force: `E0402` duplicate method in an interface/impl, `E0403` unknown method or method absent from declared bounds, `E0404` private inherent method/interface access blocking fallback, `E0405`/`E0406`/`E0407` receiver rules, `E0408` invalid member modifier/field-shaped member, `E0501`/`E0502`/`E0503`/`E0506`/`E0507`/`E0508` generic and ABI rules, `E0310`/`E0331`/`E0360`–`E0363` body/argument rules, and `E0600`–`E0611` ownership/view rules.

## Technical design

### AST, parser, and driver

Add `InterfaceDef` and `ImplDef` to `Program` (with namespace, usings, visibility, source locations, raw/resolved names, supertraits, and member `Function`/method records). Add parsed bound references with source locations to `TypeParam` (for example `TypeBound { Type type; SourceLoc loc; }`), and add sema metadata on impl/default functions sufficient to distinguish inherent, interface-impl, and synthesized-default methods without overloading `ownerId`. Concrete impl methods stay out of normal function lookup until sema validates them.

Parser work:

- Remove `skipUnsupportedItem` and the `E0210` interface/impl paths. Parse top-level `interface` declarations, supertrait lists, required/default members, `impl` headers, and impl method blocks. Reuse the existing type, parameter-list, and function-body parsers; use non-diagnosing lookahead like `looksLikeEnumMethod` and handle `GtGt` closing tokens in signature types.
- Extend `parseTypeParameterList` to parse `Name: Bound + Bound` sequences, preserving raw type names and locations for sema. Do not use `ColonColon` or `<` comparison context changes.
- Parse impl headers as `impl` + qualified trait/type name + contextual identifier `for` + target type + block, plus optional `<...>` after `impl` solely so sema can issue `E0234`. No lexer change is needed; test that ordinary identifiers named `for` still parse.
- Update nested-declaration diagnostics for struct/enum/interface/impl to `E0222`; reject impl declaration modifiers with `E0223`/`E0408` as appropriate. Keep parser recovery from swallowing the next declaration.
- Driver merges `interfaces` and `impls` across files with their namespace/usings. No template index remap is needed for M1 interfaces (non-generic); concrete generic target types are resolved later by name in sema.

### Sema phases and data structures

Add separate maps keyed by qualified interface name/id and a kind-qualified impl table keyed by canonical `(interfaceId, encoded concrete self type)`, not raw numeric ids. Add per-impl method maps keyed by `(implKey, methodName)`. Reset all state in `Sema::analyze()`.

Analysis order matters because interface signatures and impl target types may mention generic concrete types, and bounds/impl obligations can refer forward:

1. **Register names:** existing concrete struct/enum/function registration, plus interface registration and duplicate/cross-kind collision checks against all type/function/builtin names. Extend template registration collision checks to include interface names.
2. **Resolve interface declarations:** validate supertrait interfaces (`E0225`/`E0226`), detect supertrait cycles/duplicates, resolve method signatures in the interface namespace/usings, reject invalid member shape and duplicate methods (`E0402`/`E0408`/`E0508`/`E0234`), and store the resolved supertrait closure. Default bodies stay parsed but are not semantically checked until an impl synthesizes them.
3. **Resolve generic bounds:** validate/resolve bound names against interfaces (`E0225`/`E0226`), attach resolved interface ids to template type parameters. Bound satisfaction is not checked yet.
4. **Register impl headers:** resolve interface and target types, instantiate a concrete generic self type if needed, check target validity/orphan (`E0227`), canonical duplicate impl (`E0228`), and register the impl skeleton. Record any bound obligations triggered by instantiating the target type as pending checks so forward-ordered impls can satisfy them.
5. **Check impl contracts and defaults:** compare resolved interface and impl signatures (`E0229`), check supertrait impls exist, synthesize default methods for omitted defaults with the interface namespace/usings and concrete self receiver, and register all concrete impl/default functions into `Program.functions` with explicit link names and method metadata.
6. **Validate pending generic obligations:** after the impl table and supertrait obligations are complete, evaluate pending bound checks and all later instantiations, reporting `E0230` at each concrete instantiation site. Do not instantiate/check bodies before impls are available unless the resulting obligation is deferred to this phase.
7. **Existing concrete/body pipeline:** layouts, signatures, body checking, and pending generic clone checks. Impl/default functions participate as concrete methods; `this` uses the concrete struct/enum receiver, implicit struct fields follow existing visibility and only apply in accessible namespaces, enum impl methods have no fields and use `match (this)` as existing enum methods do.

`resolveType` must recognize interface names and report `E0234` when an interface appears in a value/type position or generic argument rather than a bound/supertrait/impl-trait slot. Generic-interface/generic-impl declarations report `E0234` during template/impl header validation.

### Bound provenance and monomorphized dispatch

Because generic template bodies are checked only after substitution, add sema-only provenance that survives template cloning without changing codegen-visible types:

- Represent a receiver's origin as the original template type plus its resolved bound set (for `this` in a default method, a synthetic Self bound to the implemented interface and its supertraits). Preserve it through `cloneFunctionTemplateForInstance` and `cloneStmt`/`cloneExpr`/`clonePattern` for parameters, locals, struct-field reads, and enum payload bindings. `Expr`/pattern fields that are normally reset on cloning must not erase origin metadata.
- When checking a method call on a receiver with a bounded-type-parameter origin, resolve the method from the union of the bound closures, choose one interface (or `E0231`), and record that interface on the call. The call is then resolved to the concrete `(interface, concrete self)` impl function after substitution. Never consult the concrete type's inherent methods or unrelated impls for that bound call. For default methods, apply the same rule using the synthetic Self interface closure; reject concrete field/enum payload/inherent-only operations.
- Provenance propagates through member access on a generic struct/enum clone: from `Box<T>` field `Value` of template type `T`, the read expression carries `T`'s bounds. For generic enum patterns, the binding carries the substituted template payload type's origin. Calls whose receiver is an rvalue or non-lvalue continue to fail existing receiver rules; only lvalue receiver chains need provenance here.
- Concrete (non-type-parameter-origin) calls use the resolution order in the language rules: inherent first, then in-scope interface impls, then UFCS. `Interface.Method(receiver, ...)` explicitly selects the interface regardless of scope/ambiguity. Receiver first-argument handling reuses `resolveResolvedMethodCall`-style lvalue/mutability/borrow and argument forwarding checks, so the lowered AST is an ordinary `Call` with the receiver first.

### Link names, defaults, and codegen reuse

`src/frontend/generics.h/.cpp` gains the trait-impl link-name helper and any interface/default clone helpers. Sema sets explicit link names on impl/default functions before they enter `Program.functions`; `Function::linkName()` is never allowed to fall back to an inherent `Owner$Method` name for them. One function exists per concrete interface impl method/default; no vtable or thunk is generated.

No codegen change is planned. The audit package must confirm:

- The function table has unique names for inherent, enum, generic, impl, and default methods across namespaces and concrete generic instances.
- Bound/UFCS calls are ordinary `Call`s so reachability includes reachable impl/default functions and excludes unreachable ones and unused impls.
- Impl/default methods are never entry points, exports, shared exports, or exported C symbols, and remain excluded from existing inlining where methods are excluded.
- Receiver `In`/`Ref` pointer lowering and aggregate by-value/in/ref argument/return lowering use existing concrete struct/enum/payload-enum paths on both Linux and Windows.

If the audit finds no defect, `src/codegen/codegen.cpp`, `src/codegen/abi.h`, and `src/frontend/ownership.cpp` stay unchanged.

## Milestones and gated follow-ons

### M1 — required

- Interface declarations with required/default instance methods, `mut` receivers, optional redundant `public`, and supertraits.
- `impl Interface for Type` for concrete scalar enums, payload enums, structs, and concrete generic instances; orphan/coherence, contract checking, default synthesis, and internal link names.
- Generic type-parameter bounds on functions, structs, enums, and owner methods; concrete bound satisfaction; bound provenance; monomorphized static dispatch for dot-calls, UFCS, fields, and enum payload bindings.
- Existing ownership/views, generic machinery, C ABI allowlist, layout, and codegen reachability preserved; complete tests and docs.

### Explicit M1 non-goals

Dynamic dispatch/trait objects/vtables/fat pointers; heterogeneous collections of interface values; function pointers/callbacks; generic interfaces; generic, blanket, conditional, or negative impls; impls for builtins/`str`/`buffer`/interfaces; inherent impl blocks; associated types/constants, operator/conversion traits, auto traits, specialization; trait objects in fields/returns/exports/C ABI; default method access to concrete fields, payload patterns, or inherent methods; lifetime annotations/returned borrows; any WebFrame/native-helper or FFI ABI change.

### Optional M2 — dynamic trait objects, gated

M2 is not part of this implementation. Revisit only when a concrete native-app or WebFrame phase 2 handler/registry requirement cannot be expressed by static bounds plus enum/struct dispatch **and** the prerequisites below exist. Dynamic dispatch buys heterogeneous runtime collections/callbacks but costs a new value representation, object-safety rules, vtable data/relocations, indirect-call lowering, lifetime/borrow rules, and runtime metadata that conflict with Nife's current zero-overhead concrete model. M1's interface declarations are deliberately object-safety-friendly (no static/generic methods, no Self value type, no by-value receiver), but that does not commit M2.

Entry gates for M2:

- Arrays/slices or owned containers and a non-escaping borrowed-view model exist for storing heterogeneous values; current local views exclude enums/generic types and there are no returned borrows or owned fields.
- A concrete application/WebFrame use case requires runtime dispatch rather than static bounds.
- A separate design fixes trait-object syntax, representation (likely borrowed `{data, vtable}` only), vtable layout with supertrait-prefix compatibility, object safety (no by-value `Self`, no generic/static methods, receiver mutability rules), null/empty behavior, drop/lifetime rules, and reachability. If added, trait objects remain forbidden at the C ABI boundary, and codegen/relocation work gets its own plan and Linux/Wine ABI tests.

## Work packages and dependency waves

One accountable specialist owns each package. Files listed in a package are exclusive within its wave; later-wave packages may edit a file only after the earlier owner's wave is integrated. The conductor owns integration, shared-contract decisions, and final acceptance.

### Wave 1 — syntax and AST plumbing (depends: none)

**WP-T1: Interface/impl syntax, bounds, AST, and driver merge** — specialist: `orchestra-implementer` (frontend syntax).

Owned files: `src/frontend/ast.h`, `src/frontend/parser.h`, `src/frontend/parser.cpp`, `src/driver/driver.cpp`. Do not edit lexer/token, sema, generics, codegen, tests, CMake, or docs.

- Add `InterfaceDef`, `ImplDef`, bound references on `TypeParam`, Program vectors/merge, and sema metadata needed to distinguish inherent, interface-impl, and default methods without raw owner-id ambiguity.
- Remove `skipUnsupportedItem`/`E0210` interface/impl paths; parse interfaces, supertraits, required/default members, `impl Trait for Type` with contextual `for`, optional generic headers for gated diagnostics, and top-level placement errors (`E0222`).
- Preserve existing struct/enum/function parsing and identifiers named `for`; report files changed and parser recovery/edge cases.

### Wave 2 — interface and impl semantic core (depends: WP-T1)

**WP-T2: Interfaces, impl obligations, supertraits, defaults, concrete dispatch** — specialist: `orchestra-implementer` (frontend types/sema).

Owned files: `src/frontend/sema.h`, `src/frontend/sema.cpp`, `src/frontend/generics.h`, `src/frontend/generics.cpp`, `src/frontend/ast.h` only if sema metadata added in Wave 1 is insufficient. Do not edit parser/driver, codegen, ownership, tests, CMake, or docs.

- Register interfaces and impls, resolve supertraits/cycles, signatures, impl targets (including concrete generic instances), orphan/coherence keys, contract matching, and pending obligation ordering; add `E0222`–`E0229` and reuse existing diagnostics.
- Synthesize and check default methods per impl with synthetic Self-bound context, supertrait obligations, and overrides; append concrete impl/default methods with unique internal link names.
- Add concrete inherent-first dot-call resolution, trait scope/ambiguity, UFCS `Interface.Method(receiver, ...)`, receiver/borrow reuse, and interface-as-value/generic-boundary rejections (`E0234`). Resolve bound names on type parameters and store interface ids.
- Preserve all existing struct/enum/generic/ABI behavior; report maps, ordering guarantees, and diagnostics.

### Wave 3 — bounded generics and dispatch provenance (depends: WP-T2)

**WP-T3: Bound obligations, bound provenance, monomorphized generic dispatch** — specialist: `orchestra-implementer` (frontend generics/sema).

Owned files: `src/frontend/sema.h`, `src/frontend/sema.cpp`, `src/frontend/generics.h`, `src/frontend/generics.cpp`, `src/frontend/ast.h` only for provenance metadata. Do not edit parser/driver, codegen, ownership, tests, CMake, or docs.

- Enforce bounds at every concrete instantiation (`E0230`) with forward-order-safe pending checks for functions, structs, enums, owner methods, and concrete generic impl targets.
- Preserve bound provenance across template substitution/deep clones for parameters, locals, struct fields, and enum pattern bindings; resolve bound calls against declared bounds/supertrait closures, record interface identity, and lower to the concrete impl/default function independent of concrete inherent/other-trait methods.
- Make default Self-bound checking and generic bound calls share the same provenance invariant; support multiple bounds, supertrait closure, UFCS inside generic code, and ambiguity `E0231`; reject generic interfaces/generic impl headers with `E0234`.
- Verify unused templates/instances/methods create no clones or codegen symbols; report cache keys/edge cases.

### Wave 4 — audit and tests (parallel after Waves 1–3 are integrated)

**WP-T4: Codegen, ABI, reachability, ownership/view audit** — specialist: `orchestra-implementer` (runtime/ABI).

Owned files: `src/codegen/codegen.cpp`, `src/codegen/abi.h`, `src/frontend/ownership.cpp` (edit only if a concrete defect is demonstrated). Do not edit frontend, tests, CMake, or docs.

- Audit unique link names against inherent/enum/generic methods; method exclusion from entry/exports/inlining; reachability of impl/default functions; aggregate receiver/parameter/return ABI on Linux/Windows; hidden `this` modes; ownership/view/guard handling in synthesized defaults and impl methods.
- Confirm no layout/ABI change for structs/enums with impls and no interface symbols in shared exports; report exact checks or a concrete minimal defect.

**WP-T5: Interface tests, fixtures, apps, interop, and CTest wiring** — specialist: `orchestra-implementer` (tests).

Owned files:
- New: `tests/unit/interface_tests.cpp`; `tests/cases/interfaces_basic.nife`, `tests/cases/interfaces_generics.nife`, `tests/cases/interfaces_enums.nife`, `tests/cases/interfaces_abi.nife`; `tests/compile_fail/interface_*.nife` and new `tests/compile_fail/impl_*.nife` (except removals below); `tests/apps/interfaces_app.nife`.
- Modified: `tests/compile_fail/struct_nested_decl.nife` (`E0222`); remove `tests/compile_fail/impl_unsupported.nife` and `tests/compile_fail/interface_unsupported.nife` (their old expectations must disappear); `tests/applications.py`; `tests/struct_abi.py` (and new interop sources if needed); `CMakeLists.txt` only to register `nife_interface_tests`/`interface_unit`. Do not edit frontend/codegen/ownership or Markdown docs.

Required coverage:

- **Unit:** parser/AST metadata for interfaces, supertraits, bounds, defaults, contextual `for`, and recovery; identifier `for` regression; interface/impl name and duplicate maps including struct/enum/interface id-0 collisions and namespaces; supertrait closure/cycles/duplicates; orphan/coherence including concrete generic instances; contract/default override/supertrait obligations; method resolution inherent-first, private inherent blocking fallback, in-scope/out-of-scope/ambiguous/UFCS, receiver modes/borrows; bound checks on function/struct/enum/method/concrete self impl and pending forward obligations; provenance dispatch against same-named inherent/other impl methods, generic struct fields, enum bindings, and default Self-bound leakage; link-name collisions and reachability/codegen-symbol assertions (reachable impl/default emitted, unused/unreachable absent, no Main/export leakage, shared wrapper only plain export); layout/ABI classifier unchanged for impl-bearing structs and payload enums; every new diagnostic plus `E0210` absence.
- **Positive runtime cases:** struct/scalar-enum/payload-enum impls; `mut` receivers and whole enum receiver assignment; implicit fields where accessible; nested-field receivers; read-only and mut defaults, override dispatch, supertrait defaults, recursion; concrete generic instance impls (`Box<i32>`, `Option<i32>`); multi-interface same method disambiguated with UFCS; scalar/struct/payload-enum/`str`/enum methods; buffer parameters and ownership flow inside impl/default methods; internal aggregate ABI (8/16/24-byte structs, payload enums, nested values, `in`/`ref`/by-value) on Linux and Windows/Wine.
- **Generic cases:** bounded generic functions, structs, enums, and methods; multiple bounds and supertrait closure; nested generic calls and bound strengthening; explicit/inferred type arguments (existing rules unchanged); per-instantiation failures and successes; bound dispatch when concrete type has an inherent/other-interface method of the same name; field and enum-binding provenance; empty/marker interfaces; unsupported generic interface/impl headers.
- **Compile-fail fixtures:** map each new diagnostic to at least one fixture, covering nested declarations (`E0222`), impl modifiers (`E0223`), interface name collisions (`E0224`), unknown/ambiguous interfaces (`E0225`), non-interface/duplicate/cyclic constraints (`E0226`), orphan/builtin targets (`E0227`), duplicate exact/generic-instance impls (`E0228`), missing/extra/mismatched methods and missing supertraits (`E0229`), missing function/struct/enum/method bounds (`E0230`), ambiguous dot-calls and bounds (`E0231`), out-of-scope interface calls (`E0232`), UFCS without impl/receiver (`E0233`), generic interface/impl and interface-as-value/type/generic-arg uses (`E0234`), plus reused `E0402`/`E0403`/`E0404`/`E0405`/`E0406`/`E0407`/`E0408`/`E0508`/`E0310`/`E0331`/`E0360`–`E0363`/`E0507`/`E0391`/`E0393`/`E0385`. Include a fixture showing an impl method/default body with invalid buffer/borrow/mut use.
- **Application/multi-file and ABI:** generated multi-file namespace/`using` lookup and private-interface rejection; impl declared in trait namespace vs type namespace vs orphan; shared library wrapper exporting only its plain symbol while dispatching through bounds internally; `applications.py` runs Linux + Windows/Wine; `struct_abi.py` proves a numeric-only impl-bearing struct still follows the C ABI unchanged and no interface/impl symbols leak into `.dynsym`/`.edata`. Include a callback-free event-adapter app modeled on WebFrame polling (no helper required) to show static dispatch covers the native-app use case without FFI/trait objects.

### Wave 5 — verification

**WP-T6: Integrated verification** — specialist: `orchestra-verifier`; no file ownership. Depends on WP-T4/WP-T5. Runs the commands below, records exact counts/results and any missing Wine/tool limitation, and reports failures without modifying files.

### Wave 6 — documentation and review

**WP-T7: Documentation and roadmap sync** — specialist: `orchestra-scribe`. Depends on WP-T6 observed results. Owned files: `README.md`, `lib/README.md`, `src/README.md`, `tests/README.md`, `plans/README.md`, `plans/language-completeness.md`, `plans/rust-parity.md`, `CHANGELOG.md`. Do not edit source, tests, CMake, or this plan.

- Document interface/impl/bounds syntax, resolution/coherence/visibility, defaults/supertraits, monomorphized dispatch and bound provenance, ownership/view/ABI rules, link names/reachability, diagnostic table, `E0210` retirement, and explicit M1 limits/M2 gate.
- Update counts only from observed verification; remove active stale claims such as `impl`/`interface` remaining `E0210`; keep historical plan statements historical.

**WP-T8: Integrated review** — specialist: `orchestra-reviewer`; no file ownership. Runs alongside/after WP-T7; review the full diff for parser recovery/ambiguity, registration ordering, orphan/coherence holes, default Self-bound leakage, bound provenance loss under cloning/substitution, method-resolution regressions, id-key collisions, link-name/export leaks, ownership/view/ABI changes, and missing fixtures. Findings return to the owning package or conductor; fix material findings and rerun affected verification plus the final suite.

## Verification commands and acceptance criteria

Run from the repository root after integration (Linux + Wine where required; native Windows execution remains unverified unless a real Windows host runs it):

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
ctest --test-dir build -R 'interface_unit|method_unit|enum_method_unit|generics_unit|ownership_unit|view_unit|struct_abi_unit|payload_enum_unit' --output-on-failure
python3 tests/run_tests.py --nifec build/nifec --filter interface --require-windows
python3 tests/run_tests.py --nifec build/nifec --filter generic --require-windows
python3 tests/run_tests.py --nifec build/nifec --filter struct --require-windows
python3 tests/run_tests.py --nifec build/nifec --filter enum --require-windows
python3 tests/run_tests.py --nifec build/nifec --filter method --require-windows
python3 tests/run_tests.py --nifec build/nifec --filter ownership --require-windows
python3 tests/run_tests.py --nifec build/nifec --filter memory_view --require-windows
python3 tests/applications.py --nifec build/nifec --require-windows
python3 tests/struct_abi.py --nifec build/nifec --require-windows
python3 tests/libraries.py --nifec build/nifec --require-windows
python3 tests/run_tests.py --nifec build/nifec --require-windows
ctest --test-dir build --output-on-failure
```

Also run the stale-claim/diagnostic search and require no active `E0210` emitter or old unsupported fixtures:

```sh
rg -n "E0210|impl_unsupported|interface_unsupported|items are not supported" src tests README.md lib/README.md src/README.md tests/README.md plans/README.md CHANGELOG.md
```

Acceptance criteria:

1. `interface` declarations, supertraits, required/default methods, bounds, `impl Interface for Type`, and contextual `for` parse unambiguously; existing syntax/programs, including identifiers named `for`, remain valid. `E0210` is retired and nested declarations report `E0222`.
2. Interfaces and impls obey namespace/visibility, orphan, coherence, contract, and supertrait rules; target types are concrete Nife structs/enums (including concrete generic instances); defaults synthesize and check per impl without concrete-field/inherent-method leakage.
3. Generic functions, structs, enums, and owner methods enforce concrete bounds at instantiation (`E0230`); bound calls resolve through declared interface/supertrait closures and provenance, never accidentally through concrete inherent or unrelated impl methods; ambiguity and out-of-scope/qualified calls follow the documented order and diagnostics.
4. Static dispatch lowers to ordinary internal calls. Impl/default methods have collision-free link names, respect receiver/borrow/ownership/view rules, and are emitted only when reachable; unused impls/defaults/templates create no codegen symbols. No trait objects, vtables, fat pointers, or new codegen paths are introduced.
5. Layout, discriminants, copy semantics, C ABI eligibility, export restrictions, and shared-library symbol surfaces are unchanged; numeric-only structs with impls keep the existing C ABI, enum/generic boundaries stay rejected, and interface/impl symbols never leak into ELF `.dynsym` or PE `.edata`. WebFrame/native helper files are untouched.
6. New unit/positive/generic/compile-fail/app/ABI coverage passes focused checks on Linux and Windows/Wine, the regression filters and default suite pass, `E0210`/unsupported-fixture checks are clean, and documentation/roadmap claims match observed results.
7. M2 dynamic trait objects remain gated and unimplemented; no callback/FFI ABI is changed.

## Assumptions and risks

### Assumptions

- Surface choices are `interface Name : Supertraits`, `impl Interface for Type`, inline `T: Interface + Other`, and `Interface.Method(receiver, ...)`; `for` is handled contextually without making it a lexer keyword.
- M1 supports non-generic interfaces, concrete self types including concrete generic instances, required/default methods, and supertraits. Generic interfaces, generic/blanket impl headers, builtins/`str`/`buffer` impl targets, and interface value types are deliberately deferred with `E0234`.
- Impl target scope is concrete structs and scalar/payload/generic-instance enums; methods are instance methods with hidden borrowed `this` (`In`/`Ref`) and lvalue receivers. No static methods, associated items, operator traits, or `Self` type.
- Bounds are checked per concrete instantiation with no abstract solver, consistent with existing G1/G2 per-instance checking. Default methods and generic bound calls share a sema-only provenance invariant.
- Diagnostics are allocated in `E0222`–`E0234`; `E0210` is retired without reuse. Existing parser recovery codes remain unchanged.
- Codegen/ABI/ownership changes are not expected; the audit package edits those files only for a demonstrated defect. WebFrame and native helper ABI are out of scope.
- Verification uses Linux and Windows/Wine via `--require-windows`; native Windows hardware remains unverified. No benchmark/binary-size claim is required for M1.

### Risks and mitigations

- **Bound provenance lost during cloning/substitution:** a concrete inherent method could hijack a generic bound call or a default method could access concrete members. Mitigate with explicit provenance on parameters/locals/field reads/pattern bindings, interface identity recorded on the call, default Self-bound checks, and tests where concrete types deliberately have same-named inherent/other-trait methods and fields.
- **Registration ordering and forward impls:** resolving interface/impl signatures can instantiate generic types before all impls exist, producing spurious `E0230` or unchecked clones. Mitigate with staged registration, deferred pending bound checks after the impl table/supertrait obligations are complete, and forward-order/multi-file unit tests.
- **Parser ambiguity/recovery:** interface members mix declarations, defaults, and types; `impl` headers use contextual `for` and generic closing tokens. Mitigate with non-diagnosing lookahead, reuse of type/body parsers, recovery tests, and a regression test for ordinary `for` identifiers.
- **Id/map collisions:** struct, enum, interface, and impl ids overlap and generic instances are appended dynamically. Mitigate with qualified/encoded keys, separate maps/metadata, and unit tests with overlapping id zero values and same-named types in different namespaces.
- **Default/default supertrait recursion or override mistakes:** synthesized defaults could call the wrong method or recurse through defaults. Mitigate by resolving defaults against the concrete impl method map after overrides are registered, caching before checking bodies, and testing override calls, supertraits, and recursion.
- **Coherence/orphan holes:** namespace and generic-instance canonicalization could admit duplicate or foreign impls. Mitigate with exact canonical `(interface, self)` keys, template-namespace orphan checks, and tests across files/namespaces/generic instances.
- **Scope creep into dynamic dispatch:** object model and vtable work would expand ABI/backend risk. Keep M2 gated behind concrete need, collection/lifetime prerequisites, and a separate design; reject interface-as-value in M1 clearly.
- **E0210/stale fixture fallout:** active tests/docs currently claim impl/interface are unsupported and `struct_nested_decl.nife` expects `E0210`. Update/remove fixtures and run the stale-claim search; historical plan notes are left as history.

## WP-T3 same-file #6 correctness audit addendum

Reproduced on the temp Linux probes after WP-T3; fixes stay in `src/frontend/sema.cpp` with no repository test edits.

- **Early generic layout completion:** resolving interface method signatures can instantiate a concrete generic before `deferGenericLayout_`/concrete field resolution; `Box<Outer>` where `Outer` contains `Leaf` then marks layouts failed and crashes codegen (`vector::_M_range_check`). Defer generic layout completion before resolving interfaces; complete in the existing post-field layout pass.
- **Generic interface args in impl header:** `impl Named<i32> for P` silently succeeds because only raw interface name is looked up. Reject `def.interfaceType.hasTypeArgs()` with `E0234`.
- **Exact interface vs free-function hijack:** `A.I.M(s)` in namespace `A.I` resolves a free function `A.I.M` before interface `A`, hijacking UFCS; local/field value roots such as `A.F()` named like a namespace function are also hijacked. Prioritize non-default value roots and exact interface UFCS before qualified free-function lookup.
- **Synthetic default implicit-field shadowing:** default methods treat concrete owner fields as implicit value roots (`field I` shadows `I.M(this)`) and mark `enumPathRootIsValue`. Exclude `SynthesizedDefault` from implicit-field value-root/enum-path shadowing.
- **Default verified Self visibility:** a public interface default body using `I.M(this)` for a private target type in another namespace reports `E0404` at UFCS target accessibility even though the receiver is the verified synthetic Self. Skip concrete target visibility for verified Self receivers in default bodies.
- **Explicit UFCS receiver mode:** `I.M(ref s)` overwrites the explicit receiver mode in `resolveMethodTarget` without checking it. Enforce non-default receiver modes against the method receiver mode with `E0360` before rewriting.
- **Explicit type arguments bypass:** `this.M::<i32>()` in a default method and `I::<i32>.M(s)` bypass `E0502` because default/bound dispatch precedes method-type-arg checks and UFCS ignores qualifier type arguments. Reject both with `E0502`.
- **Interface declaration parameter checks:** interface methods without an impl never reach `checkFunction`, so duplicate parameter names and `void` parameters are accepted. Validate duplicate/`this` names (`E0304`) and `void` parameter types (`E0305`) during interface declaration resolution.
- **Distinct bound origins:** provenance remains keyed per parameter/local/field/binding/declared parameter rather than concrete type, preserving distinct `T` vs `U` bound sets when both substitute to the same concrete type; verify with a focused probe.

## WP-T4 codegen, ABI, reachability, and ownership/view audit addendum

Audited at `135213d` with Release build `/tmp/opencode/ti-t4-build` (`BUILD_TESTING=ON`). No defect was found in `src/codegen/codegen.cpp`, `src/codegen/abi.h`, or `src/frontend/ownership.cpp`; those files remain unchanged from the plan base and contain no trait-specific branches (`Codegen` only consults `isMethod`, `isExport`, and `Function::linkName()`). Targeted probes live outside the repository under `/tmp/opencode/ti-t4-probes`.

- **Link names and function table:** direct Sema/Codegen inspection of probes combining inherent, enum, generic, interface-impl, and synthesized-default methods across namespaces and concrete generic instances (`Item`, `Tag`, generic `Box<i32>`, `Box<i64>`) found zero duplicate `Function::linkName()` values and zero duplicate emitted symbols. Inherent/enum/generic forms (`Ns.Item$Score`, `E$Score`, `Box$g1$I$Score`) and trait forms (`T8:Ns.Item0:$tr9:Ns.Named$Score`, `E7:Ns.Tag0:...`) stay disjoint; an override and its interface default share one explicit trait link and produce one function; recursion (`Fact`) emits once; interface declarations append no functions except concrete impl/default clones.
- **Entry/export/reachability:** impl/default functions have `isMethod=true`, `isExport=false`; methods named `Main` are neither entry points nor exports (no free `Main` reports `E0350`, shared with no export reports `E0396`, `export` on a member reports `E0408`). Shared Linux `.dynsym` and Windows PE `.edata` contain only the declared plain export names (`EchoPair`, `RunAll`, `ShiftPair`, `TotalExport`, and multi-namespace `RunA`/`RunB`); raw images contain no `$tr`, impl/default, or unused-type names. `MachineModule.symbols` contains only reachable impl/default clones and their transitive dependencies; unused impls, methods, and defaults are absent, confirmed also by unique marker constants (used `0x0BADF00D` present once; unused `0x2468ACE0`, `0x12345678`, `0x55667788` absent from both ELF and PE images). Shared ctypes calls returned expected results.
- **ABI/layout:** Linux runtime probes exited 42 for 8/16/24-byte structs, scalar and payload enums, nested aggregates, hidden `In`/`Ref` receivers, by-value/`in`/`ref` parameters, register/sret returns, aggregate-returning defaults, and methods with a receiver plus six scalar and aggregate arguments; mutating whole struct and enum receivers through impl/default methods passed. Windows probes cross-compiled with `nifec --target windows-x64`; disassembly confirmed Windows x64 lowering (`DefaultMake16`/`Make24`: hidden sret in `RCX`, receiver in `RDX`, args in `R8`/`R9`/stack; `Sum16`: by-reference aggregate pointer in `RDX`; `Set` methods: `RCX` receiver pointer). No-impl vs impl inspection showed identical struct sizes, alignment, field offsets, SysV chunk classes, and Windows direct/byref/sret classification; enum, payload-enum, and generic-derived export boundaries still report `E0391`/`E0393`/`E0507`.
- **Ownership/views/guards:** impl/default bodies run the existing `checkFunction`/`checkOwnership` path. Probes reported `E0373` for use after move in impl and default bodies, `E0373`/`E0600` for moves in match guards, `E0605` for conflicting views/owner mutation (including implicit fields and trait-call borrows on `this`), and `E0403` for direct field access, `match (this)`, and value use of `this` in defaults; valid buffer moves/views, borrowed-parameter views, `mut` defaults, and guarded defaults compiled and returned 42. Generic-derived views still report `E0609`. Focused CTest targets (`struct_abi_unit`, `method_unit`, `enum_match_unit`, `payload_enum_unit`, `ownership_unit`, `view_unit`, `generics_unit`, `match_guard_unit`, `enum_method_unit`, `shared_emitters`) passed 10/10.

## WP-T6 integrated verification result

Observed on Linux with Wine and isolated Xvfb at code commit `5d50172` (the subsequent docs/plan commits differ only in docs and plans):

- Full default CTest: 25/25 passed (1196.52 s).
- `integration` (`tests/run_tests.py --require-windows`): 1137 passed, 0 failures, `windows_runtime=yes`.
- Targeted `python3 tests/run_tests.py --nifec build/nifec --filter interface --require-windows`: 171 passed, 0 failures, `windows_runtime=yes`.
- Windows SDL2 runtime was skipped because `NIFE_SDL2_DLL` was not set; native Windows execution remains unverified.

Earlier focused snapshot on the same code commit, before the final Wine run: `interface` 167 passed/0 failures and `impl` 75 passed/0 failures with `--no-windows`, applications Linux pass plus Windows compile, and the `InterfaceScore` shared export-surface check. The 167/0 count is the earlier no-Windows snapshot, distinct from the final targeted `--require-windows` 171/0 result.

## Integrated review fixes addendum (DeepSeek findings)

Reproduced at `c6e12d6` with a Release build in `/tmp/opencode/tr-fix-build` and probes under `/tmp/opencode/tr-fix-probes`. The fixes are in `d8e7df7`; these post-fix focused checks do not repeat the earlier full CTest run.

- **Nested generic bound provenance was dropped:** `provenanceForTemplateType` only recognized a direct type parameter against the template's own bounds. For `Read<T: Named>` constructing unbounded `Box<T>`, `cloneStmt` recorded no origin on `b: Box<T>` and the shared unbounded `Box<Player>` clone has no field origin, so `b.V.Score()` resolved concrete `Player.Score()` (exit 232 = 1000, expected 5). For `Outer<T: Sub>` field `Inner<T>` with `Inner<U: Base>`, `this.I.V.SubM()` saw only `Base` and reported spurious `E0403` in both `Outer<Player>.Run` and `Use<Player>`. Enum payloads had the analogous loss for unbounded wrappers. Fix: extend sema-only `BoundProvenance` in `src/frontend/ast.h` with recursive per-type-argument origins (provenance metadata, allowed by WP-T3), compute origins recursively in `generics.cpp` for params/locals/fields/enum payloads, and compose template-own bounds with receiver type-argument origins at struct field access and enum binding creation in `sema.cpp`. Direct value origin still gates bound dispatch, so `b.Get()` and concrete `Box<Player>` values with no origin keep concrete resolution while `b.V` carries `Named`.
- **Default method `match` rejection was over-broad:** `exprRootedAtThis` followed `MethodCall` receivers, so `match (this.Get())` in a default method reported `E0403` even when `Get()` is an interface method returning an enum. Change it to follow only `Var`/`Member`, preserving rejection of `match (this)` and field-rooted scrutinees and keeping method-call receivers lvalue-restricted elsewhere.
- **Parser recovery consumed enclosing `}`:** `skipNestedDeclaration` scanned the malformed header through `RBrace`; `struct S { interface I } public i32 Main() => 0;` emitted `E0222` then `E0200` at EOF and lost `Main`. Stop the header scan at `RBrace` without consuming it, leaving the enclosing body's closing brace and following declaration intact.
- **Cross-namespace verified-Self default visibility test was vacuous:** `public default UFCS on private struct with field I` put interface, private target, impl, and caller in one `DefField` namespace, where `isTargetTypeAccessible` is trivially true and the 135213d `verifiedSelf` bypass was never exercised. Split it across `IfaceNs` (public interface/default), `TypeNs` (private target, impl, `Run`), and `App` (caller), and assert the synthesized default's namespace differs from the private target's namespace.

After the fixes, the probes returned 5 (`p1a`), compiled and returned 8 (`p1b`), returned 5 (`p1c`), compiled and returned 0 (`p2`), emitted only `E0222` while retaining `Main` (`p3`), and compiled/ran 7 (`p4`). Runtime regressions were added to `tests/cases/interfaces_generics.nife`. Post-fix focused results: 15/15 unit targets passed; `interface` 167/0, `impl` 75/0, `generic` 213/0, `enum` 301/0, and `method` 166/0 with `--no-windows`. No post-fix Wine or full-suite rerun was performed; full CTest results above cover the pre-fix code commit `5d50172`.
