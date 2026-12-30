# Generic delegate types implementation plan

Status: implemented on `dev/generic-delegates`; focused verification complete, full suite and WP7 review pending (see the implementation and verification record at the end)
Base: `dev/generic-delegates`, branched from development `5c0f0bc` (Nife 0.9.0)
Scope: frontend monomorphization of generic delegate declarations; no runtime or ABI change

## Goal

Allow delegate types to declare ordinary type parameters and instantiate them as concrete delegate types without changing the runtime representation of delegates.

The target syntax is:

```nife
public delegate R Transform<T, R>(T value);
public delegate void Visit<T>(T item);

Transform<i32, str> renderer = Render;
Transform<i32, str> literal = (i32 x) => x > 0 ? "pos" : "neg";
```

A concrete instantiation such as `Transform<i32, str>` must behave exactly like an ordinary concrete delegate type: it is a nominal 16-byte Copy aggregate `{code, env}`, usable in locals, parameters (by value or `in`), returns, struct fields, assignment, ternaries, function references, function literals and closures with an expected type, and calls. The instantiated delegate template is cloned into a normal `DelegateDef` with concrete parameter and return types; existing thunk, literal, closure and indirect-call machinery is reused.

The feature unlocks higher-order library APIs such as `Map` and `AndThen`, but bundled `Option`/`Result` method additions are a separate follow-up. This plan does not change `lib/Option.nife` or `lib/Result.nife`.

## Verified current findings

- `Parser::parseDelegateRest` (`src/frontend/parser.cpp:2248`) currently rejects `delegate Name<...>` with `E0700 "delegate '...' cannot be generic"`. Concrete delegates are added to `Program.delegates` at `src/frontend/parser.cpp:3520-3531`. Generic type-parameter parsing and return-type fixup already exist in `parseTypeParameterList`, `applyTypeParams`, `pushTypeParamScope` and `popTypeParamScope` (`src/frontend/parser.cpp:1147-1310`). The delegate parser does not currently push a type-parameter scope because delegates cannot be generic.
- `DelegateDef` (`src/frontend/ast.h:600`) has only a name, namespace/usings/visibility, return type, params, source location and id. `Program` has only `Program.delegates`; generic structs, enums and functions already have separate `structTemplates`, `enumTemplates` and `functionTemplates` vectors (`src/frontend/ast.h:630-642`). The driver merges only concrete `Program.delegates` (`src/driver/driver.cpp:490`).
- `Type` (`src/frontend/ast.h:12-160`) already has `delegateId`, `typeArgs`, `hasExplicitTypeArgs`, equality over `delegateId`, `name` and `typeArgs`, and `typeName` for `Kind::Delegate`. `typeName` currently ignores delegate type arguments.
- Sema type lookup (`src/frontend/sema.cpp:2205-2386`) resolves concrete delegates at kind 4 and rejects arguments with `E0502`; it has no delegate-template candidate. Generic struct and enum lookup at kinds 2 and 3 already shows the desired all-or-nothing argument, `resolveConcreteTypeArgs`, symbolic-placeholder and lazy-instantiation pattern (`src/frontend/sema.cpp:2294-2377`).
- Concrete delegate signature validation lives in `resolveDelegates` (`src/frontend/sema.cpp:2930-2985`) and `validDelegateValueType` (`src/frontend/sema.cpp:2915-2928`). It allows value params and returns, allows `void` returns, rejects `void`/`buffer`/array/type-parameter values, rejects non-value or `mut` params, and allows concrete delegates as delegate parameter/return types.
- Delegate values are intentionally rejected in restricted contexts: generic type arguments (`E0704` in `resolveConcreteTypeArgs` at `src/frontend/sema.cpp:855-862` and inferred arguments at `src/frontend/sema.cpp:5640-5645`), array elements (`src/frontend/sema.cpp:2136-2140`), enum payloads (`src/frontend/sema.cpp:2893-2897` and `src/frontend/sema.cpp:4859-4863`), views (`src/frontend/sema.cpp:6167-6171`), constants (`src/frontend/const_eval.cpp:430-437`), `ref` delegate parameters (`src/frontend/sema.cpp:11265-11268`), and C ABI/export/extern signatures (`src/frontend/sema.cpp:11176-11190` via `typeContainsDelegate` at `src/frontend/sema.cpp:2837`). `isValidTypeArgument` (`src/frontend/sema.cpp:696-711`) excludes delegates by omission.
- Expected-delegate conversions are in `checkDelegateFunctionReference` (`src/frontend/sema.cpp:8872`), `checkDelegateFunctionLiteral` (`src/frontend/sema.cpp:8929`), and `finishDelegateCall` (`src/frontend/sema.cpp:9048`). Function references match exact by-value parameter and return types and reject generic, method and extern targets with `E0701`.
- `ensureDelegateThunk` (`src/frontend/sema.cpp:8806-8869`) currently caches only by target function index and uses `$delegate$thunk$` plus the target link name. That is insufficient once one target can be referenced through multiple concrete delegate instances. Literals use the unique global counter `$delegate$lit$N` at `src/frontend/sema.cpp:8951`.
- Generic template infrastructure already exists: template registration and validation (`src/frontend/sema.cpp:4372-4445`), lazy instantiation caches with in-progress/complete/failed states (`src/frontend/sema.cpp:4645-4762` for structs and `4763-4878` for enums), clone helpers and substitution (`src/frontend/generics.cpp:435-760`), import/symbol helpers (`src/frontend/sema.cpp:3900-4160`), and contract/inference helpers (`contractTypeEqual` near `src/frontend/sema.cpp:210`, `unifyContractType` near `src/frontend/sema.cpp:320`, `unifyGenericPattern` near `src/frontend/sema.cpp:5320`). `encodeConcreteTypeMangle` (`src/frontend/generics.cpp:449-451`) currently mangles every delegate as `G<id>:`.
- Codegen has no delegate-template concept and does not need one. `Type::Kind::Delegate` is always 16 bytes (`src/codegen/abi.h:144`, `src/codegen/codegen.cpp` delegate value/call paths at `1528-1565` and `3376-3515`), and layouts/ABI classify delegates only by `Kind::Delegate` and fixed size/alignment. Sema emits all thunks and literals as ordinary functions.
- Existing tests include the misleadingly named positive `tests/cases/delegate_generics.nife` (a non-generic delegate used inside generic functions; keep it), `tests/unit/delegate_tests.cpp`, and `tests/compile_fail/delegate_generic.nife` which expects `E0700` for a generic delegate declaration. That fixture becomes valid and must be removed or replaced. `tests/compile_fail/delegate_generic_arg.nife` expecting `E0704` for a delegate as a generic type argument must remain valid.

## Scope

In scope:

- Top-level generic delegate declarations with one or more ordinary, unbounded type parameters.
- Explicit concrete type arguments in type positions, including nested generic arguments and generic arguments that resolve to scalar, `str`, `bool`, enum, concrete struct or concrete generic-struct types.
- Concrete generic delegate instances in locals, function/method parameters (by value and `in`), returns, struct fields (including generic struct fields), function references, function literals, closures, calls, assignments, ternaries, and generic function/method/interface contexts after substitution.
- Concrete generic delegates nested as delegate parameter/return types of other delegates.
- Lazy, cached, deterministic cloning into ordinary `DelegateDef` entries with concrete signatures.
- Diagnostic tests, unit tests, codegen/reachability checks, and documentation.

Out of scope and explicitly rejected or left unchanged:

- `const` type parameters, bounded type parameters, type-parameter defaults, variadics, overloads, delegate methods, multiple constraint clauses, and type-argument inference in type positions. Delegate type parameters are ordinary unbounded type parameters only; `const N: i32` or `T: Iface` on a delegate declaration reports `E0700`.
- Delegate types as generic type arguments to any template remain rejected with `E0704` (and the accompanying invalid-type-argument diagnostic). This preserves the existing ban for `Box<Transform<i32, str>>` and `Option<Transform<i32, str>>`. Passing a concrete generic delegate as a method *parameter* such as `Option<T>.Map<U>(Transform<T, U> f)` does not use the delegate as an `Option` type argument and is supported.
- Arrays of delegates, enum payload fields of delegate type, views of delegates, delegate constants, `ref` delegate parameters, delegate equality, delegate casts, and C ABI/export/extern delegate boundaries remain rejected exactly as today, including for instantiated generic delegates. Existing delegate fields in structs remain allowed.
- Runtime representation, stack layout, calling convention, ownership model, closure capture rules, GC, heap closures, null delegates, variance and bound method values remain unchanged.
- `Option`/`Result` `Map`/`AndThen` library methods are not added in this change; see the follow-up section.
- No new user-visible link or export surface. Concrete delegate clones are type metadata only and emit no symbols by themselves; internal thunk link names gain collision-free delegate identity as described below.

## Design

### 1. AST and parser representation

Add template metadata to `DelegateDef`:

- `std::vector<TypeParam> typeParams`
- `int templateOrigin = -1`
- `std::vector<Type> typeArgs`
- helper `bool isGeneric() const { return !typeParams.empty(); }`

Add `std::vector<std::unique_ptr<DelegateDef>> delegateTemplates` to `Program`. Concrete non-generic delegates and concrete instantiated clones stay in `Program.delegates`; declaration templates go only in `Program.delegateTemplates`. This mirrors structs, enums and functions and keeps templates out of every code path that assumes a concrete delegate id, signature and layout.

`parseDelegateRest` order matters because the return type precedes the name and type-parameter list. It must:

1. Parse the raw return type and delegate name as today.
2. If the next token is `<`, call `parseTypeParameterList(decl->typeParams)` instead of rejecting the declaration. Keep the parser's existing malformed-list recovery and diagnostics.
3. Call `applyTypeParams(decl->returnType, decl->typeParams)` so a bare return type such as `R` becomes `Type::typeParam("R")`, including inside nested type arguments.
4. Push the delegate's type-parameter scope before parsing the parameter list, parse params with the existing `parseParameterList`, then pop the scope. Direct uses of `T` in params are therefore parsed as `TypeParam`; nested uses such as `Transform<T, str>` retain type arguments.
5. Continue rejecting a body, missing parameter list, and invalid declaration modifiers with the existing `E0700` diagnostics. At the top-level parse site, route a declaration with non-empty `typeParams` to `program.delegateTemplates`, otherwise to `program.delegates`, preserving the existing empty/malformed-name recovery.

Update the driver merge to append `file.delegateTemplates` to `program.delegateTemplates` alongside the existing struct/enum/function template merges. No owner-index fixup is needed because delegate templates do not own methods.

Update `typeName` for `Type::Kind::Delegate` to append `<arg, ...>` when the type has type arguments, matching struct/enum display. Keep `Type::delegateType` producing the base name; `Sema::delegateTypeFor` copies `typeArgs` from the concrete `DelegateDef` and clears `hasExplicitTypeArgs`. `Type::operator==` already includes `typeArgs`, so two instances of the same template with different arguments remain different types.

### 2. Template registration and validation

Add `delegateTemplateIndices_` to Sema mapping qualified names to template indices, and an `invalidDelegateTemplates_` set. Validate and register templates in `validateAndRegisterTemplates` alongside struct, enum and function templates. Registration order is fixed by declaration kind; delegate template validation must check collisions against all already-registered concrete types/functions/interfaces/templates/builtins/delegates/constants and against `delegateTemplateIndices_`. Reuse `E0700` for delegate name conflicts and duplicate delegate names, matching concrete delegate behavior.

Template declaration validation is deliberately shallow, in line with existing generic structs/functions:

- Validate type parameter structure with `validateTypeParams` (`E0501` for duplicate, builtin-conflicting or self-shadowing names).
- Reject const parameters and interface bounds with `E0700` ("delegate '...' cannot declare const type parameters" / "delegate '...' type parameters cannot have interface bounds"). This is a policy limit, not a parse limitation.
- Validate declaration-only parameter properties that do not depend on substituted types: every parameter must be `Mode::Value`, must not be `isMut`, and must have a non-empty unique name (`E0700`, same wording as concrete delegates).
- Do not resolve return/parameter types at template registration and do not validate value-type eligibility there. Unknown or invalid instantiated types are diagnosed lazily per used instantiation, matching unused generic bodies/templates in the existing template engine. An unused generic delegate template therefore produces no clone, no signature error and no symbol.

A valid template is inserted into `delegateTemplateIndices_` even if it has type-parameter structure errors, unless its name conflicts; `instantiateDelegateTemplate` returns `-1` for invalid templates without cascading diagnostics. A name-conflicting template is not inserted.

### 3. Type lookup, concrete clones and caching

Extend the type-lookup switch in `resolveType` (`src/frontend/sema.cpp:2205-2386`) with a delegate-template candidate. Include it in ambiguity detection and reuse the existing `privateDelegate` flag so a private template used from another namespace reports `E0404`. Lookup must work through current namespace, whole/selective imports and qualified paths, using the same candidate ordering as other types.

Add `findDelegateTemplateIndex` if needed for consistency, but keep the canonical lookup in `resolveType` so cross-kind ambiguity (`E0332`) and privacy remain in one place. Add delegate templates to all symbol/namespace/import helpers that currently enumerate struct/enum/function templates and concrete delegates: `localSymbolExists`, `symbolVisibility`, `symbolExistsInNamespace` via visibility, `isNonInterfaceSymbol`, `isKnownNamespaceName`, and `resolveImports` (`processList(def->usings, def->namespaceName)` for each `program_.delegateTemplates` entry). Search every `delegates_` / template-map reference in `src/frontend/sema.cpp` and include `delegateTemplateIndices_` wherever generic enum/struct/function templates are treated as existing type symbols.

Lookup behavior:

- A concrete delegate used with type arguments keeps the existing `E0502` ("delegate '...' is not generic and does not take type arguments").
- A generic delegate template used without arguments reports `E0502` requiring all arguments with `<...>`.
- Wrong argument count reports `E0502` with expected and actual counts. Arguments are all-or-nothing.
- Resolve arguments with `resolveConcreteTypeArgs(rawArgs, tmpl.typeParams, tmpl.name, "delegate", namespaceName, usings, loc, args, allowLocalConstants)`. This reuses unknown-name resolution, const-parameter rejection (`E0901` when a const expression is supplied for a type parameter), invalid-type-argument checks (`E0503`), Move checks, and the explicit `E0704` delegate-as-generic-argument rejection.
- If resolved arguments still contain symbolic type/const parameters, return a delegate template placeholder rather than instantiating. Represent it as `Type::Kind::Delegate` with `delegateId = -1`, `name = qualifyName(tmpl.namespaceName, tmpl.name)`, `typeArgs = args`, and `hasExplicitTypeArgs = true`. Keeping the qualified template name lets the placeholder be re-resolved after substitution without needing a new `Type` field. `containsSymbolicParams`, `substituteTypeParams`, `typeContainsTypeParam` and equality already walk `typeArgs`.
- When `resolveType` sees a delegate placeholder whose arguments are now concrete, the normal template branch re-runs argument resolution, instantiates through the cache and returns a concrete `delegateTypeFor(id)`. This is the path used when cloning generic struct fields, generic function/method signatures and generic interface method specializations. A concrete delegate type with `delegateId >= 0` continues to return itself immediately.
- Add an explicit helper for discovering a type's generic delegate template identity (qualified template name from `templateOrigin` for concrete instances, or the stored qualified name for placeholders) for contract unification and inference.

`Sema::delegateTypeFor(id)` returns a concrete type whose `name` is the template base name and whose `typeArgs` are the clone's concrete `typeArgs`; `typeName` then renders `Transform<i32, str>`. Two uses that resolve to the same `(template, argument tuple)` must return the same `delegateId`, so nominal equality, assignment, field types, calls and contract checks agree.

Add `delegateInstances_` keyed by `templateIndex + "#" + genericArgsKey(args, program_)`, storing the existing in-progress/complete/failed state plus `delegateId`. Add `activeDelegateTemplates_` keyed by template index with the active argument key to catch growing recursion.

`instantiateDelegateTemplate(templateIndex, args, loc)`:

1. Reject invalid indices and invalid templates with `-1`.
2. Check the cache. Return the existing id for `Complete` or `InProgress` entries with a valid id. The `InProgress` reuse permits a self-referential delegate signature or mutual recursion at the same concrete argument tuple because the value representation is fixed 16 bytes and needs no layout computation. A `Failed` entry returns `-1`.
3. If the same template is active with a *different* argument key, report `E0506` ("recursive generic instantiation ... with different type arguments") and return `-1`. This is the fixed-size analogue of existing growing polymorphic recursion protection.
4. Build bindings and call a new generics helper `cloneDelegateTemplateForInstance(tmpl, bindings, templateIndex, args)`. The clone copies namespace/usings/visibility/location/name, substitutes `returnType` and each param type, preserves param names/modes and resets sema fields, clears `typeParams`, and sets `templateOrigin`, `typeArgs` and `id = -1`.
5. Assign the next concrete delegate id, append the clone to `program_.delegates` before resolving its signature, record an `InProgress` cache entry pointing at that id, and set the active-template marker to this argument key. Appending first is required so same-tuple self references can resolve to the cached id while its signature is being checked. `Program.delegates` stores `unique_ptr` pointees, so appending does not move existing `DelegateDef` objects.
6. Save `instantiationContext_`, clear `symbolicTypeParams_`/`symbolicConstParams_` for concrete signature resolution, and set the context to `genericInstanceDisplayName(tmpl.name, args)` (or append to an existing nested context). Resolve and validate the clone signature using the shared delegate-signature validator.
7. On success mark `Complete` and return the id. On failure mark `Failed`, retain the provisional entry for stable indices but return `-1`; callers propagate `Type::Error`. Always restore context, symbolic pointers and the active-template marker.

Refactor concrete delegate validation so the declaration path and the instantiation path share the exact signature logic. `resolveDelegates` should snapshot the original count of `program_.delegates` and skip entries not mapped by `delegates_` (concrete clones are never added to that name map). This prevents reprocessing clones appended by generic signatures resolved during `resolveDelegates`, and avoids unbounded loop growth if a concrete delegate signature uses a generic delegate. Concrete declarations retain conflict checks and the existing `E0700` diagnostics for unsupported return/parameter types, invalid modes and duplicate names. Cloned instances validate the same substituted value-type rules with the template source location and instantiation-context suffix. In particular, an instantiation whose type parameter becomes `void`, `buffer`, `TypeParam`, an array or another unsupported concrete delegate-signature value reports `E0700`; a nested concrete delegate parameter/return is accepted when its own id is valid.

Instantiation can be triggered early by constant-type resolution in `const_eval` because delegate constants are rejected only after `resolveType` resolves their declared type. Delegate template registration and import resolution already precede const evaluation; the provisional cache and stable `unique_ptr` storage must therefore work before `resolveDelegates` runs. No change to `src/frontend/const_eval.cpp` is required: its existing resolved-`Kind::Delegate` check continues to report `E0704` for generic delegate constants.

### 4. Validation rules and diagnostics

Reuse existing delegate value-type rules on each concrete clone. A generic delegate's template parameters may appear as parameter or return types, including nested inside concrete generic struct/enum templates and inside other concrete generic delegate instances, subject to the substituted result passing `validDelegateValueType`.

Diagnostic ownership:

- `E0700`: malformed delegate shape, invalid modifiers/body/modes/names, duplicate or conflicting delegate/template names, unsupported delegate `const` parameters or bounds, and unsupported concrete types discovered while validating an instantiated delegate signature.
- `E0501`: duplicate, builtin-conflicting or declaration-shadowing type parameter names.
- `E0502`: missing, extra or wrong-shaped type arguments for delegate templates in type positions, and type arguments on a non-generic concrete delegate.
- `E0503`: invalid concrete type argument (for example `void`, `buffer`, Move struct) from shared type-argument validation; may be accompanied by `E0704` for a delegate type argument.
- `E0901`: a constant/const-expression argument supplied for a delegate type parameter.
- `E0205`: unknown type in an instantiated signature or use site.
- `E0404`: private delegate template access; `E0332`: ambiguous imported delegate/type name.
- `E0506`: growing recursive delegate instantiation with different type arguments.
- `E0704`: existing delegate restrictions, now including instantiated generic delegates: generic type argument, array element, enum payload, view, constant, `ref` parameter, and C ABI/export/extern boundary.
- `E0701`, `E0702`, `E0703`, `E0331`, `E0310`: unchanged function-reference, missing-literal-expected-type, non-callable, call-arity and call-type diagnostics.

Do not introduce new diagnostic codes. Do not retire or renumber existing codes.

### 5. Function references, literals, calls and thunks

`checkDelegateFunctionReference` and `checkDelegateFunctionLiteral` already accept any concrete delegate type with a valid `delegateId`; because generic instances produce ordinary concrete `DelegateDef` entries, their parameter/return checks, literal body checking, capture collection, environment layout and escape diagnostics work unchanged. A function literal with a generic delegate expected type obtains concrete parameter/return types from the concrete clone. Capturing literals follow the existing `E0710`/`E0711`/`E0712`/`E0713` rules; generic delegate expected types do not relax capture or escape restrictions.

Function-reference matching continues to require an exact, non-generic, non-method, non-extern accessible target with by-value parameters and exact return type. A target returning or accepting concrete generic delegate values is still an ordinary non-generic function and may be referenced by another delegate whose shape matches that target's concrete type. Generic targets remain rejected with `E0701`.

Change thunk caching from target-only to `(target function index, concrete delegate id)`. Change synthesized thunk link names to include the concrete delegate identity, for example `$delegate$thunk$<encoded-delegate-mangle>$<target.linkName()>`. This makes two concrete delegate instances referencing the same function produce two distinct internal thunks when their delegate types differ, while repeated references to the same delegate instance reuse one thunk. Literal symbols remain `$delegate$lit$N`, which is already unique per analyzed literal and per generic clone recheck.

Calls (`f(args)`, fields, implicit fields, ternaries) continue to pass the concrete delegate definition into `finishDelegateCall`, insert the hidden environment argument and lower as `DelegateCall`. No new expression kind or call path is needed.

### 6. Generic contexts and interface contracts

The placeholder/instantiation design must be exercised in every generic resolution path:

- `resolveInstanceSignature` resolves cloned generic function/method signatures. A cloned `Transform<T, R>` starts as a placeholder or raw templated type and becomes a concrete delegate after substitution and `resolveType`.
- `cloneStructTemplateForInstance` substitutes type arguments in fields. `instantiateStructTemplate` then resolves concrete delegate field types, allowing structs such as `Holder<T, R> { Transform<T, R> F; }`. Delegate fields remain permitted; delegate arrays and enum payloads remain rejected.
- Generic methods with owner and own type parameters, including methods on generic structs/enums, combine bindings through the existing generic-method helpers. Concrete delegate types in params, returns, locals and field accesses resolve after substitution. Const generic owners/methods remain orthogonal: a const `N` may coexist with generic delegate params but is not itself a delegate argument.
- Interface and impl method signatures resolve symbolically with own type and const parameters. `resolveType` returns delegate placeholders when template arguments are symbolic and concrete clones when all args are concrete.
- `contractTypeEqual` already compares delegate ids, names and type arguments; placeholders compare by qualified template name and recursively alpha-normalized arguments. Extend `unifyContractType` with a delegate-placeholder branch analogous to the generic-struct/enum placeholder branch so a non-generic impl override of a generic interface/default method can map interface own type parameters through a delegate template occurrence to concrete arguments. It must verify the concrete delegate's template identity matches the placeholder's qualified name and unify each type argument; a different template or non-delegate concrete value mismatches (`E0229` through the existing caller).
- Extend `unifyGenericPattern` so a delegate-template pattern can infer own type parameters from a concrete delegate argument's template identity and arguments. For example, a generic method with pattern `Transform<T, str>` may bind `T` from an actual `Transform<i32, str>`. Verify template identity, arity and each argument recursively; mismatch/unsupported cases continue through the existing `E0505` path. Explicit turbofish arguments remain the primary supported call form; this inference is consistency work for generic method parameter matching, not return-type inference.
- Generic interface bounds and impl target rules remain unchanged: interfaces themselves stay non-generic (`E0234`), impls for delegate types are unsupported as before, and concrete generic delegate instances can appear only in method signatures/values where ordinary delegate values are allowed.

### 7. Generics helpers, mangling, codegen and ABI

Add to `src/frontend/generics.h/.cpp`:

- `cloneDelegateTemplateForInstance(...)` using the same substitution rules as other clone helpers.
- Stable delegate instance mangling. Preserve legacy `G<id>:` for non-generic concrete delegates if desired, and encode generic delegate instances from their template's qualified namespace/name plus encoded concrete type arguments using the existing length-prefixed aggregate style (for example `G<qualified-length>:<qualified><arg-count>:<encoded-args>`). This must be independent of instantiation order and distinguish template identity and argument tuples. `encodeConcreteTypeMangle` uses this helper for concrete `Kind::Delegate` values. Placeholders never carry a callable id and must not be used to emit symbols; defensive fallback must not collide with concrete encodings.

No changes are planned in `src/codegen/codegen.cpp`, `src/codegen/abi.h`, `src/frontend/ownership.cpp`, the lexer or token definitions. Delegate values remain 16-byte Copy aggregates with the existing memory-class internal ABI; generic delegate clones are metadata and normal synthesized functions. The sema changes to thunk link names are the only symbol-name change, and they use the new delegate mangle. Codegen reachability continues to emit only thunks/literals referenced by reachable functions, and unused templates/instances emit nothing. The implementation must verify both Linux and Windows/Wine symbol uniqueness and shared-export isolation without inventing codegen work.

## Test plan

### Positive runtime cases

Add positive `tests/cases/generic_delegates*.nife` cases with `// expect-exit: 42`, run on Linux and Windows/Wine by the existing runner:

1. `tests/cases/generic_delegates.nife`: declaration and explicit instantiation of `Transform<T, R>`, `Visit<T>` (void return), multi-argument delegates, scalar/`str`/struct type arguments, function references including `str Render(i32)`, function literals with expected generic delegate type, locals, mutable slots/reassignment, by-value and `in` parameters, returns, struct fields, ternaries, calls, and unused generic delegate templates. Include a concrete delegate instance nested as a parameter of another delegate and a non-capturing literal returned from a function. Include an `in` generic-delegate parameter and mutable slot replacement.
2. `tests/cases/generic_delegates_generics.nife`: generic structs with `Transform<T, R>` fields, generic functions/methods whose signatures use owner and own type parameters, a generic enum method such as `Maybe<T>.Map<U>(Transform<T, U>) -> Maybe<U>`, nested generic delegate instances, and a const-generic function/method alongside generic delegate parameters. Verify substitution produces the concrete callback signatures at runtime.
3. `tests/cases/generic_delegates_interfaces.nife`: a non-generic interface and concrete/generic impl methods using concrete generic delegate signatures and own method type parameters such as `Apply<T>(Transform<T, i32>, T)`, with direct dispatch and generic-bound dispatch if practical. Exercise alpha-renamed placeholder contract matching and invocation through the interface method.

Include closure coverage in one of these cases (or a fourth `generic_delegates_closures.nife`): capturing literals with expected generic delegate types, local snapshots, passing to `in` params, recursive mutable local delegate slots, and a generic function clone creating literals. Negative escape/mutation combinations stay covered by existing closure/delegate rules and focused new compile-fail fixtures.

### Unit tests

Extend `tests/unit/delegate_tests.cpp` (and, where contract/inference asserts fit best, `tests/unit/generics_tests.cpp`, `tests/unit/generic_method_tests.cpp` and `tests/unit/interface_tests.cpp`; no new CMake target is required):

- Parser/AST metadata: generic delegate lands in `Program.delegateTemplates`, has type params, `Program.delegates` stays empty; concrete declarations still land in `Program.delegates`.
- Lookup/instantiation: first use creates one concrete clone, repeated use returns the same id, different argument tuples get distinct ids and display names, unused templates/instances create no clones, clone signatures are resolved concrete types, and layout plus SysV/Windows ABI classification stay 16 bytes/memory-class for each instance and for structs with generic delegate fields.
- Symbol/codegen checks for both `Target::LinuxX64` and `Target::WindowsX64`: same target referenced through two distinct concrete delegate instances produces unique thunk symbols; two references to one instance reuse a thunk; literals have unique symbols; unused template/instance/thunk/literal target symbols are absent; shared exports expose only the plain exported wrapper.
- Generic/interface unit checks: placeholder resolution through structs/functions/methods/interfaces, alpha-aware contract equality/unification through delegate type arguments, generic-method inference from a concrete delegate argument, and `$delegate$thunk$` collision avoidance.
- Multi-file namespace/import/privacy coverage for generic delegate templates (public cross-namespace use, private `E0404`, selective/alias imports, ambiguity `E0332`) and conflict diagnostics.
- Self-referential same-tuple delegate signature resolves without a new instance; growing different-argument recursion reports `E0506`.

### Compile-fail fixtures

Add focused `tests/compile_fail/generic_delegate_*.nife` fixtures and remove the now-valid `tests/compile_fail/delegate_generic.nife`. Keep `delegate_generic_arg.nife` unchanged. At minimum cover:

- Missing type arguments (`E0502`), too many/too few (`E0502`), and arguments on a non-generic delegate (`E0502`).
- Const type parameter and interface-bound type parameter on a delegate declaration (`E0700`); duplicate/builtin/shadowing type parameter (`E0501`).
- Duplicate template and name conflicts with concrete delegate/struct/enum/function/interface/generic template (`E0700`).
- Unknown type argument (`E0205`); `void`, `buffer` and Move struct arguments (`E0503`); const-expression argument (`E0901`); delegate type as a type argument, including to another generic delegate (`E0704`, with `E0503` where applicable).
- Instantiation whose substituted parameter/return type is unsupported, for example an array type argument (`E0700`).
- Generic delegate function-reference mismatch and generic target reference (`E0701`); literal without expected type (`E0702`).
- Existing restrictions applied to a generic delegate instance: array element, enum payload, view, constant, `ref` parameter, export signature and extern signature (`E0704`; use a concrete generic delegate instance in each).
- Growing recursive delegate instantiation (`E0506`).
- Capturing generic-delegate literal escaping the function (`E0711`) and captured generic delegate value where existing rules reject it (`E0710`/`E0712`).

Do not write fixtures for unsupported syntax that remains rejected by the parser without a semantic path unless an existing parser code is clearly expected. Each new fixture must name one `// expect-error:` code and fail for that reason on both targets; avoid accidental extra cascades becoming the only checked code.

### Documentation and counts

After final verification, update:

- `README.md` delegate section/examples and limits to mention explicit generic delegate instantiation.
- `lib/README.md` delegates/generics sections and limits: remove "generic delegates" from unsupported items, document explicit instantiation/restrictions, and keep Option/Result `Map`/`AndThen` described as a follow-up.
- `src/README.md` frontend architecture paragraph with lazy generic delegate template cloning, placeholders and thunk identity.
- `tests/README.md`: `delegate_unit` coverage, positive case list, compile-fail fixture details, CTest/current counts and verification snapshot. Recompute actual fixture/case/check counts from disk and test output; do not guess.
- `plans/README.md`: add this plan to the index/records and record final verification.
- `CHANGELOG.md`: user-visible feature entry and limits.
- Append a factual implementation/verification record to this plan after verification (commands, pass counts, any skipped checks, native Windows caveat).

## Work packages and ownership

Each package has one accountable specialist and disjoint file ownership. The conductor owns the shared contracts named above and integration decisions; defects outside a package return to that package's owner rather than being edited concurrently.

### WP1 — Parser, AST and driver

Specialist: `orchestra-implementer`

Owned files: `src/frontend/ast.h`, `src/frontend/parser.h`, `src/frontend/parser.cpp`, `src/driver/driver.cpp`.

Deliverables: `DelegateDef` template fields/helper, `Program.delegateTemplates`, delegate type-name rendering, parser generic delegate support with return-type fixup and param scope, top-level routing, driver merging. Do not edit sema, generics helpers, tests or docs.

Local check: rebuild after the edit. Existing `delegate_generic.nife` is expected to stop reporting `E0700` until WP3/tests update; compilation of the project must remain clean.

### WP2 — Generics clone and mangling helpers

Specialist: `orchestra-implementer`

Owned files: `src/frontend/generics.h`, `src/frontend/generics.cpp`.

Deliverables: `cloneDelegateTemplateForInstance` with substitution and metadata copy; stable generic delegate instance mangle used by `encodeConcreteTypeMangle`; retain non-generic behavior unless a clearly documented collision-safe encoding is needed. The agreed callable contract is `cloneDelegateTemplateForInstance(...)` plus `encodeConcreteTypeMangle(const Type&, const Program&)` supporting concrete generic delegate instances; no sema edits. Coordinate the helper declaration with the plan before WP3 integration.

Dependency: WP1 AST fields. Can run in parallel with WP3 after the interface contract is fixed in this plan.

### WP3 — Sema resolution, instantiation, conversions and thunk identity

Specialist: `orchestra-implementer`

Owned files: `src/frontend/sema.h`, `src/frontend/sema.cpp`.

Deliverables: template registry/validation, lookup candidate and privacy/ambiguity, placeholder resolution, argument checking, cache/recursion states, cloned signature validation, import/visibility/symbol-helper updates, contract unification and generic-pattern inference, thunk cache key and link-name identity. Audit that no edits are required in const evaluation, codegen, ABI, ownership, lexer or tokens; report anything that contradicts this plan before touching an unowned file.

Dependencies: WP1 and WP2 APIs. WP3 may start after WP1 while WP2 is finishing, but the integrated build waits for both.

### WP4 — Tests and fixtures

Specialist: `orchestra-implementer`

Owned files: new `tests/cases/generic_delegates*.nife`, new `tests/compile_fail/generic_delegate_*.nife`, `tests/compile_fail/delegate_generic.nife` removal/replacement, and unit test edits in `tests/unit/delegate_tests.cpp`, `tests/unit/generics_tests.cpp`, `tests/unit/generic_method_tests.cpp`, `tests/unit/interface_tests.cpp`.

Deliverables: all positive, negative and unit coverage described above. Do not edit CMakeLists (no new target) or source files. Update existing unit expectations that intentionally assumed generic delegates were rejected. Fixture names and expected codes must match the diagnostic contract. Start after WP1 is merged/available so AST test fields are stable; source behavior verification follows WP2/WP3 integration.

### WP5 — Integration and verification

Specialists: conductor for integration; `orchestra-verifier` for read-only verification.

Owned files: none for the verifier. The conductor resolves conflicts and returns defects to package owners.

Deliverables: build the combined work, fix compile/integration issues through owners, run the focused commands below, then the full `run_tests.py --require-windows` suite. Record exact commands, pass/fail counts, Wine availability and any skipped checks for the scribe. Do not mark the plan complete before full verification.

### WP6 — Documentation and count updates

Specialist: `orchestra-scribe`

Owned files: `README.md`, `lib/README.md`, `src/README.md`, `tests/README.md`, `plans/README.md`, `CHANGELOG.md`, and the implementation/verification record appended to `plans/generic-delegates.md`.

Deliverables: documentation and measured count updates listed above, based on verified results from WP5. Do not change source or tests to make documentation match; report discrepancies to the conductor.

Dependency: after WP5's focused and full verification, before the final review.

### WP7 — Integrated review

Specialist: `orchestra-reviewer`

Owned files: none; read-only diff review.

Deliverables: one integrated review of the complete change for correctness, cache/reentrancy/ref-invalidation bugs, placeholder leaks, type identity/equality issues, diagnostic regressions, symbol collisions, missing tests, and scope creep. Findings return to the owning package for fixes. After material fixes, re-run the affected checks and one final focused verification before reporting.

### Dependency waves

- Wave 1: WP1.
- Wave 2: WP2, WP3 and WP4 in parallel (disjoint files; fixed contracts above).
- Wave 3: integrate; build and fix through owners; focused verification.
- Wave 4: full `run_tests.py --require-windows`; then WP6 documentation/count updates.
- Wave 5: WP7 review, fix findings through owners, final affected/full checks, report.

## Verification commands

Build and unit targets:

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build --parallel 8
ctest --test-dir build --output-on-failure -R '^(delegate_unit|generics_unit|generic_method_unit|interface_unit|closure_unit)$'
```

Focused integration filters (Linux and Windows/Wine when Wine is installed):

```sh
python3 tests/run_tests.py --nifec build/nifec --filter generic_delegate --require-windows
python3 tests/run_tests.py --nifec build/nifec --filter delegate --require-windows
python3 tests/run_tests.py --nifec build/nifec --filter generic --require-windows
python3 tests/run_tests.py --nifec build/nifec --filter closure --require-windows
python3 tests/run_tests.py --nifec build/nifec --filter interface --require-windows
```

Direct Linux and Wine checks for the primary positive case (expected exit 42 for each target):

```sh
mkdir -p /tmp/opencode/generic-delegates
build/nifec --target linux-x64 -o /tmp/opencode/generic-delegates/generic_delegates tests/cases/generic_delegates.nife
/tmp/opencode/generic-delegates/generic_delegates
build/nifec --target windows-x64 -o /tmp/opencode/generic-delegates/generic_delegates.exe tests/cases/generic_delegates.nife
WINEDEBUG=-all wine /tmp/opencode/generic-delegates/generic_delegates.exe
```

Full integration before merge:

```sh
python3 tests/run_tests.py --nifec build/nifec --require-windows
```

If the host has the GUI/Wine prerequisites for the full default CTest set, also run it before merge; if a prerequisite is unavailable, record the exact skipped CTest target rather than claiming it passed:

```sh
ctest --test-dir build --output-on-failure
```

The final verification report must include the build result, focused unit result, each filter count, direct Linux and Wine exit statuses, full `run_tests.py` passed/failed/Windows-skipped counts, and any commands that could not run. `--filter` counts must be re-read from the actual output when updating `tests/README.md`.

## Acceptance criteria

- `public delegate R Transform<T, R>(T value);` parses and validates as a template; concrete uses require explicit arguments and produce deterministic cached concrete `DelegateDef` clones with concrete signatures.
- `Transform<i32, str>` renders and behaves as a distinct nominal delegate type; same template + same argument tuple share one id, different tuples/templates are distinct, and unused templates/instances produce no clones and no codegen symbols.
- Type positions and values work in locals, assignments, ternaries, params (by value and `in`), returns, concrete and generic struct fields, generic functions/methods (including owner/own/const-generic contexts), and interface/impl method signatures. Concrete generic delegate-typed values can be called and passed as fields.
- Function references and literals convert to exact concrete generic delegate instances; literals receive concrete parameter/return types; closures retain existing capture and escape rules.
- Concrete generic delegate parameters/returns nested in other concrete delegates work; generic delegate values as generic type arguments, array elements, payload fields, views, constants, `ref` params and C ABI/export/extern signatures remain rejected with the documented existing codes.
- Delegate type parameters accept only ordinary unbounded type parameters; const/bounded declarations report `E0700`. Wrong arity/kind/invalid/unknown arguments report the documented codes, and growing recursive instantiation reports `E0506`.
- Thunks are cached per target + concrete delegate id and link-named with collision-free delegate identity; two delegate instances targeting one function emit distinct symbols and same-instance reuse emits one; generated symbols are unique on both codegen targets and shared exports expose only plain wrappers.
- Existing delegate layout/ABI tests and new generic delegate instances all classify as 16-byte Copy aggregates with memory-class internal ABI; no runtime, ABI, ownership or codegen behavior changes are required. No edits to lexer/token/codegen/ABI/ownership/const_eval are made unless a verified blocker is reported and the plan is updated.
- Positive, negative, unit, Linux and Windows/Wine checks in this plan pass; existing `delegate`, `generic`, `generic_method`, `closure` and `interface` regressions pass; full `run_tests.py --require-windows` passes before merge (or the exact environment blocker is reported).
- Documentation, fixture/count records, `tests/README.md`, `plans/README.md` and `CHANGELOG.md` match the verified implementation. One integrated review has no unresolved material findings.

## Assumptions and conservative defaults

1. This is autonomous planning/execution on the existing `dev/generic-delegates` branch from `5c0f0bc`; no user confirmation questions are needed.
2. Delegate templates support ordinary type parameters only. Const parameters and interface bounds are rejected with `E0700` because delegates have no bodies/dynamic dispatch where bounds could be used and const parameters have no useful occurrence in allowed delegate value types. This can be relaxed later without changing the runtime representation.
3. Type arguments are always explicit in type positions; no expected-type or return-type inference is added for selecting a delegate template instance. Existing generic-call inference is extended only so an already-selected generic method can bind its own type parameters when a parameter pattern is a concrete generic delegate.
4. Keeping the existing `E0704` restrictions is the safe, reversible choice: generic delegates are usable as callback values, not as stored generic type arguments, arrays, payloads, views, constants or C ABI values. `Option`/`Result` callbacks remain method parameters and therefore need no delegate-as-type-argument change.
5. Template clone signatures are validated lazily per used instantiation. Unused templates produce no errors beyond declaration shape/name/type-parameter validation, consistent with existing generic templates.
6. Same-tuple recursive delegate type references are allowed because the representation is fixed-size; only growing recursion with a different argument tuple is rejected (`E0506`).
7. No codegen source change is planned. Thunk link names are synthesized in sema and the existing indirect-call/codegen reachability paths consume ordinary concrete functions.
8. `Option`/`Result` `Map`/`AndThen` are intentionally deferred to a separate follow-up so the compiler feature and its ABI/diagnostic tests stay bounded. The follow-up should add callback methods only after this plan lands and is verified.

## Risks and mitigations

- **Vector/reference invalidation during instantiation.** Resolving a delegate signature can append another concrete delegate while iterating concrete declarations. Use stable `unique_ptr` pointees, snapshot the original concrete declaration range in `resolveDelegates`, and skip clones that are not in `delegates_`. Keep provisional cache/id assignment explicit.
- **Early instantiation ordering.** Const evaluation can resolve a delegate type before `resolveDelegates` runs, and interface resolution uses symbolic placeholders. Register templates before type resolution, resolve template imports before const evaluation, clear symbolic contexts for concrete clone signature resolution, and keep cache states consistent across early/late triggers. Re-run const/delegate/interface filters.
- **Placeholder loss or mismatch.** Generic struct/function/interface cloning and substitution must preserve delegate placeholders' qualified template name and type arguments. Add helpers rather than open-coding checks; unit-test placeholder substitution and contract unification with differently named interface/impl type parameters.
- **Duplicate/missing diagnostics from name maps.** Adding a new type category requires updating every import/visibility/ambiguity helper, not only `resolveType`. Audit all `delegates_`, `structTemplateIndices_` and `enumTemplateIndices_` occurrences and add multi-file privacy/import tests.
- **Thunk/symbol collisions.** Target-only caching and target-only link names collide across delegate instances. Pair the cache key and include the concrete generic delegate mangle in the thunk link; assert unique codegen symbols and reachability for both targets.
- **Growing recursion.** Provisional same-key reuse makes direct/mutual fixed-size recursion terminate; a different active argument key must report `E0506`. Cover both accept and reject cases.
- **Diagnostic/regression churn.** Removing `delegate_generic.nife` must not weaken the existing `E0704` generic-argument ban or other boundary fixtures. Keep existing non-generic delegate fixtures passing and run the full `delegate` and `generic` filters.
- **Scope creep into runtime or library code.** Generic delegates require no runtime/ABI change and no `lib/Option.nife`/`lib/Result.nife` edit. Reject any implementation that changes layout, adds helpers, or broadens delegate type-argument rules; record any necessary deviation before editing.

## Follow-up after this plan

A separate plan can add bundled callbacks using generic method type parameters that already exist in Nife:

- `Option<T>.Map<U>(Transform<T, U> f) -> Option<U>` and `AndThen<U>(Transform<T, Option<U>> f) -> Option<U>`.
- `Result<T, E>.Map<U>(Transform<T, U> f) -> Result<U, E>`, `MapErr<F>(Transform<E, F> f) -> Result<T, F>`, and `AndThen<U>(Transform<T, Result<U, E>> f) -> Result<U, E>`.

That follow-up must cover library namespace/import interactions, explicit `Map::<U>`/`AndThen::<U>` call syntax, callback literal expected-type inference, closures/escape limits inside library methods, `Option`/`Result` library tests and `lib/README.md`. It is not part of this plan's file ownership or acceptance surface.

## Implementation and verification record

Status at WP6 documentation: implementation and focused verification are complete; full-suite verification and WP7 review are pending and not claimed.

Implementation commits on `dev/generic-delegates` (base `5c0f0bc`, Nife 0.9.0):

- `b17ba5f` — parser/AST/driver: `DelegateDef` template metadata, `Program.delegateTemplates`, generic delegate return-type fixup and parameter type-parameter scope, delegate `typeName` argument rendering, and driver template merging.
- `da84ff9` — generics helpers: `cloneDelegateTemplateForInstance`, `genericDelegateTemplateName`/argument helpers, legacy `G<id>:` preservation for non-generic delegates, order-independent `Gg...` concrete generic-instance mangle, and defensive `Gp...` placeholder mangle.
- `9ee8132` — sema: delegate template validation/registration/lookup, explicit all-or-nothing argument resolution with `E0502`/`E0503`/`E0704`/`E0901`, lazy `(template, argument tuple)` clone cache, same-tuple recursive reuse and growing `E0506`, lazy signature validation, symbolic delegate placeholders, contract unification and generic-pattern inference through delegate placeholders, import/privacy/ambiguity updates, `(target function, concrete delegate id)` thunk cache, and delegate-mangled thunk link names.
- `7bd6e88` — fix: non-generic override inferred calls resolve substituted concrete expected delegate types before checking arguments, so bare function references/literals work and mismatched callbacks/values keep `E0701`/`E0310`.
- `e9cb7fa`, `2cc78fc`, `86f7c5a` — tests: four positive cases, 42 `generic_delegate_*` compile-fail fixtures, removal of now-valid `delegate_generic.nife` (keeping `delegate_generic_arg.nife` at `E0704`), unit coverage in `delegate_tests.cpp`/`generics_tests.cpp`/`generic_method_tests.cpp`/`interface_tests.cpp`, and bare-callback override regressions.

Source changes are confined to `src/frontend/{ast.h,parser.cpp,generics.h,generics.cpp,sema.h,sema.cpp}` and `src/driver/driver.cpp`; no lexer/token, codegen, ABI, ownership, or const-evaluation changes were made. Delegate instances remain 16-byte Copy aggregates with the existing memory-class internal ABI.

Verified results so far:

- `cmake --build build --parallel 8` succeeded.
- `ctest --test-dir build --output-on-failure -R '^(delegate_unit|generics_unit|generic_method_unit|interface_unit|closure_unit)$'` passed 5/5 (`delegate_unit`, `generics_unit`, `generic_method_unit`, `interface_unit`, `closure_unit`).
- `python3 tests/run_tests.py --nifec build/nifec --filter generic_delegate --require-windows` passed 115/0 with `windows_runtime=yes`.
- `--filter delegate --require-windows` passed 183/0 with `windows_runtime=yes`.
- `--filter generic --require-windows` passed 645/0 with `windows_runtime=yes`.
- `--filter closure --require-windows` passed 105/0 with `windows_runtime=yes`.
- `--filter interface --require-windows` passed 329/0 with `windows_runtime=yes`.
- Direct runs of all four positives (`tests/cases/generic_delegates.nife`, `generic_delegates_generics.nife`, `generic_delegates_interfaces.nife`, `generic_delegates_closures.nife`) exited 42 on Linux and under Wine for `windows-x64`.
- Focused scratch checks were reported by the conductor.
- Inventory verified from disk at WP6: 181 positive cases and 969 compile-fail fixtures, including 42 `generic_delegate_*`, 23 `delegate_*`, 160 `generic_*` (42 `generic_delegate_*`, 30 `generic_method_*`, 43 `generic_enum_*` including 16 `generic_enum_method_*`).

Pending verification and conductor updates:

- Full `python3 tests/run_tests.py --nifec build/nifec --require-windows` has not been run/recorded for this change.
- Full default `ctest --test-dir build --output-on-failure` has not been run/recorded for this change.
- WP7 integrated review has not run.
- Native Windows execution remains unverified; Windows checks run under Wine.
- The conductor should append final full-suite counts, any skipped-check details, and the WP7 review outcome before merge; this record must not be read as claiming those checks passed.
