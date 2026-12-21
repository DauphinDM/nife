# Generic Methods with Independent Type Parameters (Issue #7)

Status: implemented and merged (issue #7, merge `4171474`; implementation `1d0608d`, review fix `f111036`). Targeted post-fix checks passed; no post-fix full CTest was run, and native Windows remains unverified. Depends on issue #6's bounded-generics core (`06a6d5a:plans/traits-interfaces.md` M1).

## Goal

Let methods declared inside concrete or generic structs and enums declare their own type parameters, in addition to using their owner's type parameters. A method call must instantiate one concrete method clone from the owner's concrete arguments plus the method's own arguments, check it with the existing concrete method rules, and lower through existing method/codegen/ABI paths.

This closes the deferred generic-method limit in `plans/generics.md` and permits patterns such as `Box<T>.Convert<U>(U seed)`, `Player.Describe<U>(U value)`, and `Option<T>.Zip<U>(...)`. It does not add traits, vtables, arrays, or const generics; const generics for arrays are tracked separately in issue #19.

## Findings and dependency on #6

- Generic structs and enums already retain template methods and parse optional method type parameters (`src/frontend/ast.h:238-338`, `src/frontend/parser.cpp:516-545`, `:721-750`). Parsing currently accepts the shape but sema rejects every struct/enum method with non-empty `typeParams` via `E0508` (`src/frontend/sema.cpp:1033-1036`, `:1104-1108`, `:4607-4612`, `:4642-4647`). The parser also already accepts turbofish syntax after a dot (`value.Method::<T>(...)`, `src/frontend/parser.cpp:1437-1467`); sema currently rejects method type arguments with `E0502` (`src/frontend/sema.cpp:3291-3293`, `:3339-3341`).
- Owner-method instantiation currently keys only on `(concrete owner id, method name)`, binds only owner template parameters, clears template type parameters on the clone, and uses `Owner$g...$Method` link names (`src/frontend/sema.cpp:1588-1678`, `:1683-1760`; `src/frontend/generics.cpp:196-209`, `:308-337`). Generic method instantiation needs a composite owner+own-argument cache, combined substitution, and a distinct link-name component.
- `GenericIdentity`/`checkGenericChain` identify a method by owner template and method name with a single `argsKey` (`src/frontend/sema.cpp:1208-1229`). It must include both owner and method concrete arguments so same-key recursion reuses a clone and a different active key reports `E0506`.
- Existing rejection tests encode the old limit: `tests/compile_fail/generic_method_own_concrete_owner.nife`, `generic_method_own_generic_owner.nife`, `generic_enum_method_own_type_param.nife`, `enum_method_own_type_param.nife`, plus assertions in `tests/unit/generics_tests.cpp:958`, `:3334`. `enum_method_type_args.nife` must still reject type arguments on a non-generic method.
- Issue #6 (`06a6d5a:plans/traits-interfaces.md`) will add bounds to `TypeParam` (`T: Interface + Other`), bound satisfaction at concrete instantiations, and sema-only provenance so bound-origin receivers keep calling the declared interface after substitution. Its M1 explicitly keeps **interface methods** with their own type parameters rejected as `E0508` and keeps generic interfaces/impl headers deferred. Therefore `E0508` stays reserved for interface methods; it stops being emitted for struct/enum methods.
- #6 also reserves interface-qualified dispatch (`Interface.Method(receiver, ...)`) and inherent-first resolution for known concrete receivers. #7 must not let a newly supported concrete generic/inherent method hijack a call whose receiver came from a bounded type parameter. Combined cloning must preserve #6 provenance metadata; it must not re-run concrete lookup for bound calls.

Because #6 and #7 both edit `ast.h`, `parser.cpp`, `generics.*`, and `sema.*`, #7 implementation starts only after #6 M1 is integrated. This avoids duplicate bound/provenance machinery. Until then this document is the coordinate point for #7.

## Language rules

### Declarations and scopes

- A struct or enum method may declare its own non-empty comma-separated type-parameter list after the method name, in addition to using the owner's type parameters:
  ```nife
  struct Box<T> {
      U Convert<U>(U seed, T value) => seed;
  }

  enum Option<T> {
      U Fold<U>(U initial) { ... }
  }

  struct Player {
      str Describe<U>(U value) => ...;
  }
  ```
  Own parameters use the same identifier rules as other type parameters (duplicates, builtins, malformed/empty lists are `E0501`) and, once #6 lands, the same inline `U: Interface + Other` bound syntax. Own parameters may not shadow an owner type parameter or the method's own declaration name (`E0501`). No defaults, const parameters, or variadic lists.
- The hidden receiver is always the owner type with the owner's type parameters (or concrete owner instance). An own type parameter cannot appear in the receiver; `this` is not parameterized by `U`.
- Own parameters may appear in the return type, explicit parameters, locals, body, nested generic types, casts, constructors, enum constructions, patterns, bindings, and guards, exactly where owner parameters already may appear. Parameter/return/field restrictions remain those of concrete types: `void`/`buffer` and unresolved parameters are `E0503`; `buffer` remains usable only as an explicit method parameter with normal ownership rules.
- Existing methods with no own parameters, including owner-parameter-only generic methods, keep their syntax, behavior, and internal symbols. Methods remain instance methods: no static/associated functions, no overloads, and no methods on builtins or type parameters themselves.

### Owner and method substitution

- Resolve the receiver type first. Its concrete owner type supplies **owner arguments** (for example, receiver `Box<i32>` supplies `T = i32`; a concrete `Player` supplies none). The call's explicit turbofish or value-argument inference supplies **method arguments** only.
- Build an owner binding map from the owner template's parameters and a method binding map from the method's own parameters. The maps are disjoint by the shadowing rule. Instantiate the concrete method clone with their union: receiver substituted by the owner, all method signature/body/pattern sites substituted by owner plus method bindings. Replace `T` and `U` everywhere in the same clone; do not perform two separate clones or lose nested substitutions such as `Box<U>` inside an owner-parameterized field.
- Preserve the concrete owner metadata (`ownerId`, owner kind struct/enum, owner name, template origin, visibility, `mut` receiver) and ordinary method flags on the clone. Clear only template/sema-derived metadata; resolve and body-check the clone once as an ordinary concrete struct or enum method. Enum clones keep `ownerIsEnum` and use existing payload/match/guard rules; struct clones keep implicit-field rewriting scoped to concrete fields.
- Cache key is `(owner kind, concrete owner instance or concrete owner id, method template/name, canonical method args)`. Different own arguments produce different clones; different owner arguments remain different concrete owners and clones. Insert the in-progress entry before checking the body so ordinary recursion to the same owner+method+arguments reuses it. Re-entering the same method template while active with a different concrete owner+method argument tuple reports `E0506` (non-terminating polymorphic recursion). Unused method templates and unused specializations produce no clone and no body check.
- Extend method identity and pending-check bookkeeping so display, failed/complete state, and recursion checks include both arguments. Do not use raw numeric ids alone: struct and enum ids overlap, and one owner can have several specializations of the same method name.

### Calls and inference

- Explicit form: `value.Method::<A, B>(args)`. The turbofish covers the method's **entire** own parameter list; owner arguments are never repeated at the call (the receiver already determines them). Omitted or partial explicit lists, extra arguments, or explicit arguments on a non-generic method remain `E0502`. Existing `Type` restrictions apply (`E0503`).
- Inferred form: `value.Method(args)` and `this.Method(args)`, including nested lvalue receivers such as `holder.box.Method(args)`. Infer own parameters only from explicit value arguments using the existing conservative structural unification: substitute already-known owner parameters first, unify remaining method-parameter patterns such as `U`, `Box<U>`, or `Pair<U, T>` with concrete argument types, and report `E0504` for unbound parameters and `E0505` for conflicting bindings. There is no inference from return/assignment type, no owner re-inference, and no default type argument.
- Preserve literal behavior: positions with a concrete expected type after owner substitution keep literal adaptation; positions containing unresolved own parameters are checked without an expected type and then validated after substitution. After arguments are concrete, check ordinary arity, type compatibility, parameter modes (`in`/`ref`/value), receiver lvalue/mutability, borrow conflicts, visibility, and evaluation order through the existing method-call path. The hidden receiver is first argument zero with `Mode::In` or `Mode::Ref`; own arguments follow in source order.
- No new call syntax is needed beyond the existing dot turbofish. Type-qualified inherent calls such as `Box.Method::<...>(...)`, fields with type arguments, partial application, and static methods are not added. Constructor/enum-path turbofish (`Option::<i32>.Some(...)`) and interface UFCS from #6 are unchanged. An interface method with own type parameters remains `E0508`.

### Bounds and provenance (#6)

- Owner type parameters retain their declared bounds. Method own parameters may declare bounds using #6's syntax and rules (including multiple bounds and supertrait closure). Validate/resolve own bounds against interfaces exactly as free-function type parameters; unknown/cyclic/duplicate bounds use #6's diagnostics, not new codes.
- At concrete method instantiation, require every concrete argument to satisfy its parameter's bounds, including transitive supertraits (`E0230` at the call/instantiation site when #6 defines that obligation). Owner obligations are normally satisfied when the owner is concrete; method instantiation still checks the full concrete owner+method pair so an unchecked or indirect path cannot bypass an owner bound. Do not emit duplicate identical diagnostics for one failing specialization.
- Bound calls inside a method body must use #6's recorded interface identity and provenance after combined substitution. A receiver originating as bounded owner `T` or bounded own `U` continues resolving only against declared bounds; a concrete inherent method or unrelated interface method with the same name must not capture it. Calls on a genuinely concrete receiver retain #6's inherent-first order. Preserve provenance through `cloneFunctionTemplateForInstance`/deep clone for parameters, locals, fields, and enum bindings when adding combined bindings.
- A generic method's body is still checked per concrete specialization, so unconstrained operations succeed or fail according to the substituted concrete type using existing operator/body diagnostics, as with other generics.

### Mangling, ABI, visibility, and reachability

- Keep existing link names unchanged when a method has no own type parameters. For a method with own type arguments, append a distinct method-argument segment after the method name:
  - concrete owner: `Owner$Method$mg<count>$<encodedArgs>` (for example `Player$Describe$mg1$L`);
  - generic owner: `Owner$g<ownerCount>$<encodedOwnerArgs>$Method$mg<count>$<encodedMethodArgs>` (for example `Box$g1$I$Convert$mg1$L`).
  Use the existing structural concrete-type encoding and qualified owner name. Owner and method argument lists are separately counted; `$` cannot occur in user identifiers, and the `$mg` segment cannot collide with existing `Owner$Method` or `Owner$g...$Method` symbols. Add a dedicated helper in `generics.h/.cpp`; do not compose link names ad hoc in sema.
- Every specialization is an internal method (`isMethod = true`), never `Main`, an export, a shared-library export, an entry point, or an inlining candidate under current method exclusions. Reachable clones are emitted once through the ordinary `Call.symbol`/link-name graph; unreachable or unused clones and templates emit no symbols. A non-generic exported wrapper may call generic methods internally, but only its plain name appears in ELF `.dynsym`/PE `.edata`. Generic declarations/derived types remain rejected at C ABI boundaries with `E0507`; methods cannot be `export`/`extern`.
- No layout or ABI addition: no vtable, fat pointer, hidden metadata, heap allocation, or new runtime helper. A clone uses the existing hidden `In`/`Ref` receiver pointer, ordinary argument modes, and concrete struct/enum return classification (including payload-enum memory-class returns and Windows by-reference/sret paths). No value-type, enum layout, discriminant, field offset, ownership, or view rule changes.

## Explicit follow-on: const generics for arrays

Const generics and arrays are **out of scope** here and tracked separately in issue #19. This plan does not add const parameter syntax (`N: ...`/`const N`), array types `[T; N]`, array literals or indexing, const expressions or evaluation, const bounds, array layout/codegen, or generic array storage. None should be accepted as a placeholder.

They are tracked in issue #19 and need a separate plan after arrays/slices and compile-time constant evaluation exist: array element layout/copy/drop/index checks, a const value/key representation with overflow and invalid-expression diagnostics, inference for const arguments, ABI treatment of array-containing aggregates, and codegen. Keep #7's cache key, concrete-argument encoding, and link-name helpers centralized so a later design can add distinct kind-tagged const arguments to both owner and method tuples without ambiguous concatenation. That follow-on also decides whether const parameters may appear on owners, free functions, and method own parameter lists and how they interact with type-parameter bounds; no speculative const machinery is added now.

## Work packages and dependency waves

One accountable specialist owns each package. File ownership is exclusive within a wave; later packages touch earlier files only after integration. The conductor owns cross-package interfaces and final acceptance.

### Wave 0 — prerequisite gate (no package)

Land issue #6 M1's syntax, bounds, impl/interface core, and bound provenance (`traits-interfaces.md` WP-T1 through WP-T3 and their integration) before editing #7 frontend files. If #6 is delayed, keep #7 proposed; do not duplicate its `TypeParam`/provenance work on a parallel branch.

### Wave 1 — syntax, method metadata, and generic helpers

**WP-GM1: Method-scope parsing and generic-method plumbing** — specialist: `orchestra-implementer` (frontend syntax/generics).

Owned files: `src/frontend/ast.h`, `src/frontend/parser.h` only if needed, `src/frontend/parser.cpp`, `src/frontend/generics.h`, `src/frontend/generics.cpp`. Do not edit sema, driver, codegen, ownership, tests, CMake, or docs.

- Rebase on #6's `TypeParam` bounds. Ensure methods on concrete and generic structs/enums retain own type parameters with bounds, parser scoping for owner then own parameters, and receiver construction that never uses own parameters. Keep `.Method::<...>` parsing and report parser-level malformed lists via existing `E0501`; leave semantic shadowing/arity checks to sema.
- Add/centralize composite method identity/mangling helpers for owner arguments plus own method arguments, preserving existing symbols when no own parameters exist. Ensure generic function-template cloning accepts the union of owner and method bindings and preserves #6 provenance metadata; no provenance reset in clone paths.
- Preserve existing declarations, expressions, and non-generic/generic-owner methods without own parameters. Report files, helper contracts, and parser edge cases covered.

### Wave 2 — semantic instantiation, inference, and bounds

**WP-GM2: Generic method resolution and monomorphization** — specialist: `orchestra-implementer` (frontend sema). Depends on WP-GM1.

Owned files: `src/frontend/sema.h`, `src/frontend/sema.cpp`. Do not edit AST/parser/generics, codegen, tests, or docs.

- Remove struct/enum method `E0508` rejection while keeping `E0508` for interface methods under #6. Validate own parameter lists and owner/method name disjointness (`E0501`); register generic methods in existing owner method tables without treating templates as concrete functions.
- Implement receiver-first owner resolution, method lookup, explicit `.Method::<...>` validation, conservative own-parameter inference, argument checks, and lazy instantiation from combined owner+method bindings for concrete/generic struct and enum owners. Preserve receiver kind, visibility, `mut`, implicit-field/enum-match behavior, and all existing call diagnostics.
- Extend method cache keys, `GenericIdentity`, recursion-chain comparison, pending checks, and clone completion to composite concrete argument tuples. Keep same-key recursion reusing a clone, reject growing recursion with `E0506`, and emit no clone for unused templates/specializations.
- Integrate #6 bounds on own parameters and recheck owner obligations at specialization time; preserve bound provenance across combined clones so declared-bound dispatch still wins over accidental concrete methods (`E0230`/`E0231` behavior belongs to #6). Report cache keys, resolution order, and any #6 hook changes required.

### Wave 3 — ABI audit and tests (parallel; disjoint files)

**WP-GM3: Generic-method codegen, ABI, and ownership audit** — specialist: `orchestra-implementer` (codegen/ABI). Depends on WP-GM2.

Owned files: `src/codegen/codegen.cpp`, `src/codegen/abi.h`, `src/frontend/ownership.cpp` only if a concrete defect is proven. Do not edit tests, CMake, docs, or other frontend files.

- Audit composite link names against existing inherent/enum/generic-method symbols; method exclusion from `Main`/exports/shared exports/inlining; function-table uniqueness; reachability of only used specializations; and absence of unused template/specialization symbols.
- Confirm concrete clones use unchanged hidden receiver/argument/return/aggregate ABI on Linux and Windows/Wine, and ownership/views/guards/borrow maps work through generic receivers and arguments. Prefer no code change when invariants hold; report exact checks or a minimal demonstrated fix.

**WP-GM4: Generic-method tests, fixtures, apps, and CTest wiring** — specialist: `orchestra-implementer` (tests). Depends on WP-GM2.

Owned files: new `tests/unit/generic_method_tests.cpp`; modified `tests/unit/generics_tests.cpp`, `tests/unit/enum_method_tests.cpp` only for old `E0508` assertions; new `tests/cases/generic_methods_*.nife`; new/repurposed `tests/compile_fail/*generic_method*` and `*method_own*` fixtures; `tests/applications.py`; `tests/struct_abi.py`; `examples/generics.nife`; `tests/cases`/`compile_fail` directories as needed; `CMakeLists.txt` only to add the new unit target. Do not edit frontend, codegen, or Markdown docs.

- Repurpose/remove the old positive-rejection fixtures for struct/enum methods (`generic_method_own_concrete_owner`, `generic_method_own_generic_owner`, `generic_enum_method_own_type_param`, `enum_method_own_type_param`); keep `enum_method_type_args.nife` as the non-generic-method `E0502` check. Do not edit #6's interface fixtures except to verify interface methods still report `E0508`.
- Unit coverage: parser/AST own-parameter retention, bounds from #6, scope/shadowing/recovery, receiver exclusion; combined substitution into signatures/bodies/nested generics/patterns/guards; cache identity, separate specializations, same-key recursion reuse, growing recursion `E0506`, unused templates/methods absent; mangling collisions across owners/namespaces/owner-vs-method args; inference success/incomplete/conflict/partial-explicit; bounds on owner and own parameters with provenance dispatch against same-named concrete methods; codegen symbol/reachability assertions and unchanged layout/ABI classifiers.
- Positive runtime cases on Linux and Windows/Wine: concrete struct and scalar/payload/generic enum methods with own parameters; generic struct/enum owners with both owner and own parameters (`Box<T>.Convert<U>`, `Option<T>.Map<U>` returning `Option<U>`, nested `Box<Pair<T,U>>`); explicit and inferred calls, `this` calls, nested-field lvalue receivers, `mut` receivers, recursion, implicit struct fields, match patterns and guards, local generic construction, values passed/returned by value/`in`/`ref` with aggregate ABI. Multi-file namespace/using/private access, shared wrapper exporting only its plain symbol, and an example demonstrating one generic method.
- Compile-fail coverage: malformed/duplicate/shadowed own parameters (`E0501`), wrong/partial/unexpected method type arguments (`E0502`), `void`/`buffer`/unresolved arguments (`E0503`), missing inference (`E0504`), conflicting inference (`E0505`), growing recursion (`E0506`), generic C ABI boundaries (`E0507`), missing bound obligations and bound ambiguity when #6 is present (`E0230`/`E0231`), reused receiver/arity/type/borrow diagnostics, and `E0508` only for interface method own parameters.

### Wave 4 — integrated verification

**WP-GM5: Verification** — specialist: `orchestra-verifier`; no file ownership. Depends on WP-GM3 and WP-GM4. Run commands below, record exact counts/failures, and report without editing files.

### Wave 5 — documentation and review (parallel; review owns no files)

**WP-GM6: Documentation sync** — specialist: `orchestra-scribe`. Depends on observed verification results. Owned files: `README.md`, `lib/README.md`, `src/README.md`, `tests/README.md`, `plans/README.md`, `plans/language-completeness.md`, `plans/rust-parity.md`, `CHANGELOG.md` (and `examples/README.md` only if the example description changes). Do not edit source, tests, or this plan. Document two-scope declarations, `.Method::<...>`/inference, mangling, bounds interaction, ABI/exports, `E0508` now being interface-only, and the explicit const-generics/arrays follow-on. Update counts only from observed results.

**WP-GM7: Integrated review** — specialist: `orchestra-reviewer`; no file ownership. Review the full #7 diff for scope ambiguity/shadowing, combined binding leaks, cache/chain/pending-state defects, bound-provenance loss, accidental concrete-method capture, link-name collisions, export/reachability leaks, ABI/ownership regressions, and missing fixtures. Findings return to the owning package or conductor; fix material findings and rerun affected checks.

## Verification commands and acceptance criteria

After #6 and #7 integration, from the repository root:

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
ctest --test-dir build -R 'generic_method_unit|generics_unit|enum_method_unit|method_unit|interface_unit|ownership_unit|view_unit|struct_abi_unit' --output-on-failure
python3 tests/run_tests.py --nifec build/nifec --filter generic --require-windows
python3 tests/run_tests.py --nifec build/nifec --filter enum --require-windows
python3 tests/run_tests.py --nifec build/nifec --filter method --require-windows
python3 tests/run_tests.py --nifec build/nifec --filter ownership --require-windows
python3 tests/applications.py --nifec build/nifec --require-windows
python3 tests/struct_abi.py --nifec build/nifec --require-windows
python3 tests/libraries.py --nifec build/nifec --require-windows
python3 tests/run_tests.py --nifec build/nifec --require-windows
ctest --test-dir build --output-on-failure
```

Also check stale diagnostics/fixtures and documentation:

```sh
rg -n "generic methods are not supported|E0508" src tests README.md lib/README.md src/README.md tests/README.md
```

`E0508` may remain only on interface-method rejection paths/fixtures owned by #6; no struct/enum generic-method path, old rejection fixture, or active doc claim may remain.

Acceptance criteria:

1. Methods on concrete and generic structs/enums, including scalar/payload/generic enums, accept own type parameters alongside owner parameters; receiver never depends on own parameters; scope conflicts use `E0501`; existing methods retain syntax, behavior, and symbols.
2. Owner and method arguments are substituted together through signatures, bodies, locals, nested generic types, constructions, patterns, and guards. Clones preserve concrete owner kind/metadata and are cached per owner plus own arguments; same-key recursion reuses a clone, different active arguments report `E0506`, and unused templates/specializations create no clones or symbols.
3. `.Method::<...>` accepts a full own-argument list and `.Method(...)` infers conservatively from value arguments only; `E0502`/`E0503`/`E0504`/`E0505` cover arity/kind/unbound/conflict cases. Non-generic methods still reject explicit arguments, and interface UFCS/construction syntax is unchanged.
4. With #6 integrated, bounds on owner and own parameters are enforced at concrete instantiation (`E0230`), and bound provenance survives combined cloning so bounded calls continue dispatching to declared interfaces rather than newly available concrete inherent/generic methods; bound ambiguity follows #6.
5. Link names are deterministic, collision-free, and unchanged for methods without own parameters. Every specialization is an internal method, emitted at most once only when reachable; no method specialization is an entry point/export/shared export, and generic C ABI rejection (`E0507`) remains.
6. Layout, discriminants, copies, C ABI eligibility, ownership, views, guards, receiver modes, argument evaluation order, and Linux/Windows aggregate ABI are unchanged. No vtable, runtime metadata, heap allocation, or new generic backend path is introduced.
7. Unit, positive, compile-fail, multi-file/application, shared-symbol, and ABI tests covering all acceptance points pass on Linux and Windows/Wine, the full suite is green, and documentation has no stale unsupported claim. Native Windows hardware remains unverified unless run separately.
8. No const-generic or array syntax/behavior is added; const generics for arrays remain an explicit follow-on tracked in issue #19.

## Assumptions and risks

- **Assumption:** #6 M1 is integrated before #7 frontend work, supplying `TypeParam` bounds, bound validation, interface dispatch, and provenance. If its helper names differ, #7 adapts to the delivered API without changing user-visible rules. #6 interface methods with own parameters stay `E0508`.
- **Assumption:** calls use existing dot syntax with turbofish for own parameters only; owner arguments come from the receiver; inference is value-argument-only and literal defaults stay `i32`/`f64`; no method overloading. `E0501`–`E0507` are reused; #6's `E0222`–`E0234` cover interface bounds. `E0508` is retained solely for the interface limit.
- **Risk — #6 drift or concurrent edits:** shared frontend files would conflict and provenance could be dropped. Mitigation: Wave 0 gate, one owner per file/wave, rebase WP-GM1 on #6, and tests where bounded owner/own receivers meet same-named concrete methods.
- **Risk — binding/scope confusion:** owner and own parameters with overlapping names or partial substitutions could substitute the wrong scope. Mitigation: reject shadowing, disjoint binding maps, owner-first resolution, combined clone, and nested `Box<Pair<T,U>>` cases.
- **Risk — cache/recursion bugs:** reusing the old owner-only cache key would conflate specializations or recurse incorrectly. Mitigation: composite keys with owner kind, method-argument tuple, in-progress insertion before checking, and focused recursion/mutual-call tests.
- **Risk — symbol or ABI assumptions:** appending method arguments may collide with existing mangling or accidentally export clones. Mitigation: dedicated helper + collision unit tests, reachability/export checks on both object formats, and a codegen audit that prefers no changes.
- **Risk — old rejection fallout:** `E0508` tests and docs describe the old limit. Mitigation: repurpose fixtures only in the implementation change, keep interface rejection tests owned by #6, and run the stale-claim search.
- **Risk — scope creep into const generics/arrays:** adding compile-time values or arrays here would expand parser, types, layout, const evaluation, codegen, and ABI. Mitigation: explicit non-goal and issue #19 as the separately gated follow-on; keep argument-key/mangle helpers centralized for later extension only.

## WP-GM3 codegen, ABI, reachability, and ownership/view audit addendum

Audited at `c1fe533` with Release build `/tmp/opencode/gm3-build` (`BUILD_TESTING=ON`). No defect was found in `src/codegen/codegen.cpp`, `src/codegen/abi.h`, or `src/frontend/ownership.cpp`; those files remain unchanged and contain no generic-method-specific branches (`Codegen` only consults `isMethod`, `isExport`, and `Function::linkName()`; `abi.h` classifies concrete `Type`/`StructDef` layout; `ownership.cpp` operates on the stamped concrete clone AST). Targeted probes live outside the repository under `/tmp/opencode/gm3-probes`.

- **Link names and function table:** custom Sema/Codegen probes (`inspect`, `inspect_multi`) combining inherent, enum, generic-owner, generic-method, and interface-impl/default methods across concrete/generic struct and enum owners, nested type arguments, and two namespaces reported zero duplicate `Function::linkName()` values and zero duplicate emitted symbols (52, 74, 34, 21, 12, and 11-function programs). Composite forms stayed disjoint: concrete-owner `Item$Describe$mg1$L`, generic-owner `Box$g1$I$Mix$mg1$L`, payload-enum owner `Maybe$g1$I$MapSome$mg1$S`, concrete enum `Color$Pass$mg1$L`, interface impl/default `T...$tr5:Named$Score` / `$Boost`, and plain multi-namespace `A.Box$g1$I$Convert$mg1$S` / `B.Box$g1$I$Convert$mg1$S`. Nested method args rendered structurally (`Box$g1$I$Convert$mg1$T3:Box1:I`, `T4:Pair2:LS`) without collisions. Existing no-own-parameter links (`Owner$Method`, `Owner$gN$...$Method`) were unchanged.
- **Entry/export/reachability:** every generic-method specialization had `isMethod=true` and `isExport=false`, including a generic method named `Main` (`MainMethod$Main$mg1$I` emitted once while free `Main` stayed the entry). A method-only `Main` reports `E0350` (shared: `E0396`), member `export` reports `E0408`, exported generic function and exported `Box<i32>` parameter still report `E0507`. Shared Linux `.dynsym` and Windows PE `.edata` contained only the declared plain exports (`RunA`, `RunB`); raw shared ELF/PE images contained no `$`-mangled/internal/type names. Reachability probes showed only reachable specializations in emitted symbols; unused templates (`TemplateOnly`), unused generic-owner methods, and clones instantiated only from a dead caller existed in `Program.functions` where applicable but were absent from emitted symbols and raw ELF/PE marker bytes (`0x55667788`, `0x11223344`, `0x2468ACE0`, and shared `0x12345678` absent; used markers present). Recursive and nested generic-method calls emitted each clone once. Shared Linux ctypes returned `RunA(1)=5` and `RunB(2)=5`.
- **ABI and layout:** Linux runtime probes exited 42 for generic-method specializations on concrete and generic structs, scalar and payload enums, generic enums, and nested generic types, covering 8/16/24-byte structs and mixed/nested aggregates by value and `in`, payload-enum/scalar-enum arguments/returns, hidden `In`/`Ref` receivers, `mut` receivers, aggregate and payload-enum sret returns, `Pair<S24,str>`, and receiver plus six scalar arguments. Windows cross-compiles (`nifec --target windows-x64`) succeeded; disassembly of selected Windows probes confirmed unchanged classifications: hidden sret in `RCX` followed by receiver pointer in `RDX` and arguments in `R8`/`R9`/stack for 24-byte structs, payload-enum and generic returns; 16-byte structs passed by reference pointer; 4/8-byte structs direct; mut receivers and `Option<S24>`/`MaybePoint` receivers as pointers; `Pair<S24,str>` sret plus by-reference aggregate pointer. Linux disassembly confirmed SysV equivalents (sret in `RDI`, receiver pointer next, 16-byte structs in registers, 24-byte/payload-enum memory arguments on stack, later scalars still in registers). `abi.h` classifiers and observed struct sizes/offsets/chunk classes were unchanged from the concrete ABI; `dataSize=0` and only `ExitProcess` imported on Windows/Linux had no new runtime imports, vtables, heap calls, or metadata.
- **Ownership/views/guards/bounds:** valid runtime probes exited 42 for generic-method clones using buffer moves and `in`/`ref` views, views of own-parameter types substituted to concrete structs (`ParamView<Point>`, `RefParamView<Point>`), guarded `match` arms with buffer reads, local struct moves, explicit/implicit generic-owner fields, payload-enum match binding views and guards, and mutating receivers. Compile-fail probes reported the ordinary diagnostics with instantiation context: use after move `E0373` (concrete owner, generic owner, payload enum), guard moves `E0373`/`E0600`, conflicting views and owner mutation `E0605` (including implicit field mutation), same-receiver `ref` self-borrow and call borrow conflicts `E0363`, and view-as-owned generic argument `E0608`. Views of generic-derived types, including generic `this` and fields, still report pre-existing `E0609` (confirmed against a non-generic baseline field-view probe). Bounds through owner and own parameters and supertraits dispatched to ordinary concrete interface impl/default functions (`$tr` links), including default methods, and did not get hijacked by same-named concrete inherent methods (runtime values confirmed; direct inherent calls still resolved separately).
- **Limits:** Wine/native Windows execution and the full unit/integration suites were not run by this package (left to WP-GM5); Windows evidence is cross-compile plus disassembly, Linux evidence is focused runtime/diagnostic probes.

## Review-fix diagnosis addendum (generic-method bound provenance)

Reproduced on `dev/generic-methods-fixes` at `1d0608d` with `/tmp/opencode/gm-sema-build/nifec` and probes in `/tmp/opencode/gm-review-probes` plus `/tmp/opencode/gm-fix-probes/pre_inferred.nife`.

- **View local provenance loss:** `checkViewDecl` creates `LocalInfo` for a view without copying `s.provenance` or merging the aliased owner's `provenance`. A generic method body is cloned with `Stmt::provenance` populated from the original bounded declared type (`generics.cpp` `cloneStmt`), and parameters/locals carry bound origins, but `in U v`/`in T v`/`ref U v` views start empty. `viewbound.nife` therefore printed `1007/1009/1007` (concrete `Tricky.Score`) instead of `8/10/8` (declared `I.Score`), while plain bounded locals already dispatched correctly. Fix: initialize the view `LocalInfo::provenance` from `s.provenance` and merge the owner local's provenance so a concrete-spelled alias of a bounded parameter also keeps its origin, while truly concrete owners remain origin-free.
- **Constructed generic enum provenance loss:** `checkGenericEnumVariantCall` rewrites explicit and inferred constructions to `Expr::Kind::EnumConstruct` and sets `e.type` but never populates `e.provenance`. `constructmatch.nife` exited `100` (`1007*100 + 1007`), and the inferred probe printed `1007` for both `Option.Some(u)` and nested `Option::<Box<U>>.Some(Box::<U>(u))`, because neither the enum construction nor the nested generic struct construction records the concrete argument provenance needed to build `BoundProvenance::typeArgs` aligned with the result type arguments; `composePatternBindingProvenance` therefore derives empty binding provenance. Fix: compose constructed generic enum/struct result provenance from template payload/field patterns and checked argument provenance, preserving type-argument nesting without adding origins to concrete arguments that have none; existing template bound origins still flow through pattern-binding/field provenance composition. Cover explicit/inferred match bindings, guards, nested wrappers/payloads, declared locals, and same-named concrete inherent dispatch.
- **Scope:** source change stays in owned `src/frontend/sema.cpp`; runtime regression in new `tests/cases/generic_methods_provenance.nife` and focused unit coverage if useful. No codegen/ABI/schema changes. Verification is targeted only; no post-fix full CTest or native Windows run is claimed.

### Targeted verification after review fix

Built Release `/tmp/opencode/gm-fix-build` (`BUILD_TESTING=ON`): `nifec` plus the targeted unit tests. Post-fix targeted results only (no post-fix full CTest): 11/11 targeted CTest units passed; `run_tests.py --require-windows` filters `generic_method` 93/0, `generic_enum_method` 55/0, `generic` 307/0, `enum` 329/0, `method` 255/0, and `ownership` 63/0; `--filter memory_view --no-windows` 123/0; `applications.py` and `struct_abi.py` passed Linux and Wine. The new `generic_methods_provenance.nife` compiles and exits 42 on Linux (Windows cross-compile via harness). Review/bug probes: `viewbound.nife` prints `8`, `10`, `8`, `1007` (exit 0); `constructmatch.nife` exits 40 (`808 mod 256`); `directconstruct_explicit.nife` prints `1`; nested/inferred probe prints `8`, `8`, `8`; `deepbound.nife` prints `8`, `8`, `8`; `bound_indirect.nife` prints `8`. Remaining limits: no post-fix full CTest run; native Windows execution unverified.
