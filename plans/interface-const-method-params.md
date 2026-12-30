# Interface and impl const generic method parameters

Status: implemented on `feat/interface-const-method-params` from `development` `73bb978` (v0.8.4 plus interface generic methods, delegate ternaries, and expanded const generic expressions): frontend `a0b4a69`, tests `1cd685f`, multi-file unit helper fix `8cba117`, review fixes `42b6444`, regression tests `1983a27`, final fixes `2b011d3`, regression tests `719907c`, and documentation sync on the branch. Targeted verification and the full `run_tests.py --require-windows` suite are recorded below; full default CTest was not run.

## Goal

Support own `const N: i32` parameters on required and default interface methods and on impl methods, including const parameters used only in signatures, array lengths, generic type arguments, and const expressions. Reuse the existing generic interface method monomorphization, inference, cache, mangling, recursion, and lazy-emission machinery. A non-generic impl method may override a generic interface default when the concrete signature determines every interface own parameter, type or const; calls must still check against that stored binding.

## Current findings

- Parser and AST already accept const own parameters. `Type` carries `ConstInt`, `ConstParam`, `ConstExpr` (expression plus pending-param flag), and parser-only deferred `arrayLengthExpr`/`arrayLengthHasConstParam` (`src/frontend/ast.h:24-30`). `Type::operator==` compares expression shared pointers (`src/frontend/ast.h:125-133`), so it is not usable for symbolic const expression equivalence.
- At the pre-implementation base, interface and impl resolution explicitly rejected const own parameters with `E0508` before signature resolution (`src/frontend/sema.cpp:849-864`, `:1418-1444`). Non-const own parameters are resolved symbolically through `symbolicTypeParams_` (`src/frontend/sema.cpp:885-898`, `:1461-1478`); only non-const names were placed in that set then.
- `resolveType` eagerly evaluates every array length (`src/frontend/sema.cpp:1727-1752`), rejects standalone `ConstParam`/`ConstExpr` as types (`:1789-1801`), and creates qualified generic placeholders only when type arguments contain symbolic type parameters (`:1910-1941`, `:1955-1986`). `resolveConcreteTypeArgs` rejects raw `ConstParam` as `E0901` (`:452-460`), eagerly evaluates `ConstExpr` (`:461-477`), and uses `containsSymbolicTypeParam` to keep unresolved type arguments (`:527-530`; helper `:115-124` does not inspect expressions).
- Contract matching alpha-renames only `TypeParam`/`ConstParam` names, not const expression variables (`src/frontend/sema.cpp:126-134`), then relies on `Type::operator==`. Generic-over-generic comparison is at `:1662-1690`. Non-generic default override unification `unifyContractType` (`:136-203`) binds only type parameters and compares array lengths numerically; mapping validation requires `isValidTypeArgument`, which rejects all const kinds (`:421-425`, mapping loop `:1597-1668`).
- Calls and specializations are already const-aware: `resolveInterfaceNonGenericOverrideCall` (`:7075-7200`) compares explicit/inferred arguments against stored bindings; `resolveInterfaceGenericMethodCall` (`:7201-7302`) and `instantiateInterfaceMethod` (`:7303-7402`) accept concrete `ConstInt` method arguments. `unifyGenericPattern` (`:4934-5199`) infers direct const params and array lengths, evaluates bound expressions, and reports `E0902` for non-invertible expressions; `finalizeInferredGenericArgs` (`:5200-5244`) enforces missing/range rules. `substituteTypeParams`, `cloneExpr`, `encodeConcreteTypeMangle` (`K<u32>:`), `methodTypeArgsMangle`, and `interfaceImplLinkName` handle constants (`src/frontend/generics.cpp:310-347`, `:349-386`, `:451-463`). `resolveInstanceSignature` concretizes clones (`src/frontend/sema.cpp:3848-3856`).
- Recursion and lazy emission already use the method argument tuple: `GenericIdentity::argsKey` contains `K`-encoded values, `checkGenericChain` (`src/frontend/sema.cpp:4213-4244`) reuses equal tuples and reports `E0506` for different active tuples, and generic defaults are never synthesized eagerly because `appendImplFunctions` skips every method with nonempty `typeParams`.
- Existing rejection coverage changed: `tests/compile_fail/interface_generic_const_param.nife`, `impl_generic_const_param.nife`, `tests/unit/interface_tests.cpp:947-953`, and `tests/unit/generic_method_tests.cpp:694-703`. `E0508` has no remaining emitters after this feature.

## Design

### Symbolic const representation and deferred evaluation

Use the existing `Type` kinds rather than adding a parallel type model:

- A bare own const reference remains `Type::ConstParam(name)`.
- A compound const argument remains `Type::ConstExpr` with its expression AST and `constArgHasConstParam = true` while an own const parameter remains.
- A symbolic array length remains in `Type::arrayLengthExpr`, with `arrayLength = 0` and `arrayLengthHasConstParam = true`.
- Concrete `ConstInt` values replace all of these after substitution and resolution; layout, codegen, cache keys, and link names never see symbolic constants.

Add `symbolicConstParams_` beside `symbolicTypeParams_` in `src/frontend/sema.h:530`, reset it in `Sema::analyze`, and set/restore both around interface and impl method signature resolution. Include every own parameter in the appropriate set; type and const names share one declaration namespace, but kind is tracked separately.

Defer evaluation only when an expression actually references an active symbolic const parameter:

- `resolveType` array branch: before `evaluateConstant`, test whether `arrayLengthExpr` references a name in `symbolicConstParams_`. If so, keep the expression, leave `arrayLength` unset, set `arrayLengthHasConstParam`, resolve the element recursively, and skip concrete positive/layout checks. Closed lengths still evaluate eagerly and retain today's `E0700` behavior. Standalone `ConstParam`/`ConstExpr` remain invalid as types (`E0503`).
- `resolveConcreteTypeArgs` const-position branch: accept a raw `ConstParam` or `ConstExpr` that references an active symbolic const parameter, preserve it, and mark pending; do not range-check or report `E0901`. A raw identifier naming an active symbolic const parameter is preserved the same way before constant lookup. `ConstInt`, closed expressions, and global/local constant lookups keep existing evaluation and `E0901` behavior. Type-parameter positions still reject all const forms with `E0901`.
- Generic aggregate resolution: treat `ConstParam`, symbolic `ConstExpr`, and arrays with deferred symbolic lengths as unresolved type arguments, so `Buf<N>`, `Buf<N * 2 + 1>`, `Box<Buf<N>>`, and `[i32; N]` arguments produce qualified placeholders instead of forcing instantiation. Extend the symbolic detection to walk expression `Var` nodes and deferred array lengths (do not rely only on parser flags, which are not cleared by substitution).
- Concrete instantiation is unchanged: `cloneMethodTemplateForInstance` substitutes own parameters into signatures and bodies (`cloneExpr` replaces `N` with an `i32` literal), then `resolveInstanceSignature` resolves arrays, type arguments, and expressions in the clone namespace/usings with no caller locals. Invalid concrete values surface as `E0700`/`E0701`/`E0901` at that point. Never evaluate a symbolic own parameter at declaration or with caller-local constants.

Update the `Type` field comments in `src/frontend/ast.h` to say these fields may persist from parser through symbolic interface/impl signature resolution, not parser-only.

### Contract equivalence for generic-over-generic overrides

Do not change `Type::operator==`. Add a contract-only recursive comparator used by `checkImplContracts`:

- Alpha-rename every own parameter, type or const, to the existing canonical positional name (`$m0`, `$m1`, ...) and require equal count and equal kind at each position.
- Compare type parameters and const parameters by canonical name; arrays by element recursively and by length expression (or concrete number when both are resolved); `ConstInt` by value; `ConstExpr` by alpha-aware structural expression equality; generic placeholders and concrete aggregates/enums by kind/name or id plus recursive type arguments; builtins and delegates by existing identity fields.
- Expression equality compares node kinds and operators, integer/bool/float literal payloads, member paths, unary/binary/ternary/cast structure, and cast target types. A `Var` is canonicalized only when it names an own parameter; other identifiers/global constant paths are compared as written. Parentheses are already absent from the AST.
- Closed const arguments are evaluated before contract comparison and compare by value. Symbolic expressions compare structurally modulo own-parameter renaming; there is no algebraic normalization, commutativity, or constant-path canonicalization (`N + 1` and `1 + N` do not match; write the same qualified shape on both sides). This is intentionally conservative and avoids inventing equivalence rules stronger than the compiler can guarantee for wrapping `i32` arithmetic.
- Keep existing bounds compatibility for type parameters (`implBoundsAllowed`); const parameters have no bounds. Kind mismatch, expression mismatch, parameter/return mismatch, and missing overrides remain `E0229`.

### Non-generic override of a const-generic default

Extend override unification in `unifyContractType` to accept separate interface type-param and const-param sets and classify failure as mismatch or non-invertible:

- A bare interface `ConstParam` in a const argument position binds to a concrete impl `ConstInt`; repeated occurrences must agree. This covers `Buf<N>`, nested forms such as `Box<Buf<N>>`, and other direct type-argument positions.
- A deferred interface array length that is directly `Var(N)` where `N` is an interface const parameter binds `N` to the concrete impl array length; the elements still unify recursively. This covers `[i32; N]` parameters and returns.
- A compound expression involving an interface const parameter (`Buf<N * 2>`, `[i32; N + 1]`, `Buf<(N > 0 ? N : 1)>`) is not invertible in this slice. Report `E0229` naming the undetermined const parameter, and do not also emit a duplicate unmapped-parameter diagnostic. Comparisons of concrete values continue to use value equality.
- Interface type parameters and generic placeholder recursion keep their existing mapping behavior. The impl side of this override path is concrete, so symbolic impl const types are rejected as mismatches.

After unification, validate and store every interface own parameter in `genericOverrideBindings`:

- Const parameter: the binding must be `Type::constInt` in `i32` range (always true for concrete array lengths and const arguments, but checked explicitly). No bounds check applies.
- Type parameter: retain `isValidTypeArgument` and `mappedTypeSatisfiesBounds`.
- Missing/unmapped, non-invertible, inconsistent repeated, or invalid mappings report `E0229` and suppress storing the binding.

The mapping may be determined from any parameter type or the return type. A return-only const parameter therefore maps for explicit calls but cannot be inferred from value arguments, so an omitted argument reports `E0902`. Non-generic override of a generic required method and generic override of a non-generic default remain `E0229`.

### Calls, dispatch, inference, and specialization

No new call path is required once signatures and mappings exist:

- `dispatchSelectedInterfaceMethod` already selects the non-generic override path when `impl.methods` contains the method and otherwise the generic/default path; const own parameters make `typeParams` nonempty exactly as type parameters do.
- Non-generic override explicit calls resolve const turbofish arguments with existing rules: wrong arity `E0502`; wrong kind, nonconstant, invalid expression, or out-of-range `E0901`; successfully resolved arguments that differ from the stored binding report `E0310`. Inferred calls use the interface method patterns, then compare inferred arguments with the stored binding (`E0310`), preserving missing `E0902`, conflicts `E0903`, and non-invertible pattern `E0902`. Explicit arguments are never inferred from or replaced by the binding.
- Generic defaults and generic impl overrides instantiate through `instantiateInterfaceMethod` with concrete `ConstInt` arguments. Explicit arity/kind/expression/range rules are unchanged. Omitted arguments infer only from explicit value arguments through `unifyGenericPattern`: direct `[T; N]` lengths and nested `Buf<N>` parameters bind; expressions evaluate once their parameters are bound and otherwise report `E0902`; missing parameters report `E0902`; conflicts report `E0903`. There is no inference from return or assignment context, and inference remains in parameter order.
- Dot calls, bound provenance, default-self calls, and `Interface.Method` UFCS all converge on the same dispatch path; default bodies may use `N` in runtime expressions, local arrays, nested constructors, and recursive calls. After cloning, `this.Helper::<N>(...)` carries a concrete `ConstInt`.
- `E0230` obligations skip const parameters. Same-value recursion reuses the cached instance; recursion with a different const tuple reports `E0506` through existing `GenericIdentity::argsKey` and `checkGenericChain`.
- Specialization keys and link names keep `$mg<count>$<encodedArgs>` with `K<u32>:` encoding. No eager default synthesis, reachability-only emission, clone metadata, or exported-symbol rules change.

### Diagnostics and documentation

Remove both `E0508` emitters and the now-unused const-probe branches. No new diagnostic code is added. `E0508` is retired; update the diagnostic ledger and active docs rather than leaving "const own parameters unsupported" claims.

## Work packages

All packages have disjoint file ownership. Wave 1 packages can be authored in parallel; integration and verification run after both return.

| Package | Specialist | Owned files | Work |
| --- | --- | --- | --- |
| WP1: Frontend implementation | `orchestra-implementer` | `src/frontend/sema.cpp`, `src/frontend/sema.h`, `src/frontend/ast.h` (comments only) | Add `symbolicConstParams_` and symbolic expression traversal; remove interface/impl `E0508`; defer symbolic arrays/const args/placeholders; add contract type/expression equivalence and direct const override unification; validate/store const bindings; keep concrete resolution, runtime, layout, ABI, and codegen untouched. |
| WP2: Tests and fixtures | `orchestra-implementer` | `tests/unit/interface_tests.cpp`, `tests/unit/generic_method_tests.cpp`, new `tests/cases/interface_const_methods*.nife`, new `tests/compile_fail/interface_const_*.nife`, deletion of `tests/compile_fail/interface_generic_const_param.nife` and `tests/compile_fail/impl_generic_const_param.nife` | Replace old `E0508` assertions; add positive runtime and unit coverage for symbolic signatures, contracts, mappings, calls, inference, recursion, cache/link identity, lazy reachability, ownership/modes, and unaffected non-generic methods; add focused compile-fail fixtures listed below. Do not edit source or docs. |
| WP3: Documentation sync | `orchestra-scribe` | `README.md`, `lib/README.md`, `src/README.md`, `tests/README.md`, `CHANGELOG.md`, `plans/README.md`, `plans/diagnostics-catalog.md` | Document supported const own parameters, exact deferred/equivalence/override/inference limits, retired `E0508`, new fixture/case names, and the new plan entry. Use only observed commands/counts from verification. Do not rewrite historical feature plans or this plan. |

Wave 2 is WP3 after WP1 and WP2 are integrated and verified. The conductor owns final integration, runs the verification commands, and requests one `orchestra-reviewer` pass on the integrated diff.

## Tests and fixtures

Positive cases (exit 42, runnable on Linux and Windows/Wine):

- `tests/cases/interface_const_methods.nife`: required methods with unused const params, default methods, generic impl overrides, and non-generic overrides; mixed type+const own parameter lists; dot calls, interface UFCS, bounded receiver dispatch, and default-self calls; explicit and inferred `[i32; N]` and `Buf<N>` calls; mode/receiver checks; enum receiver coverage; default bodies using `N` in locals, arrays, constructors, and recursive calls; non-generic interface methods retaining existing behavior.
- `tests/cases/interface_const_method_exprs.nife`: signature expressions `[i32; N * 2]`, `Buf<N * 2 + 1>`, and i32-valued ternaries such as `Buf<((N > 0) ? N + 1 : 0)>`; alpha-equivalent generic impl overrides including renamed parameters; non-generic override mappings through array params, nested `Buf<N>` params, mixed type/const params, and return types; explicit calls for non-invertible patterns; global/imported constants and cross-namespace `using` resolution inside symbolic expressions.

Compile-fail fixtures:

- Contract: kind mismatch (`E0229`), generic-over-generic expression shape mismatch (`E0229`), non-invertible non-generic override (`E0229`), conflicting repeated const mapping (`E0229`), unmapped const param (`E0229`), non-generic override of generic required method (`E0229`), generic override of non-generic default (`E0229`).
- Calls: explicit arity (`E0502`), type argument in const position and const argument in type position (`E0901`), invalid/nonconstant/range explicit expression (`E0901`), boolean result used directly as const argument `Buf<(N > 0)>` (`E0901`), missing inference on unused/return-only param (`E0902`), non-invertible pattern without explicit args (`E0902`), conflicting inferred values (`E0903`), stored-binding explicit mismatch (`E0310`), stored-binding inferred mismatch (`E0310`).
- Instantiation/runtime-adjacent: concrete array length zero/negative derived from a const param (`E0700`), growing const recursion (`E0506`), invalid const parameter kind/bounds (`E0900`).

Unit coverage in `interface_tests.cpp` and `generic_method_tests.cpp` must inspect deferred signature `Type` nodes and pending flags, alpha-equivalent and mismatching contract expressions, stored `genericOverrideBindings` entries (`Type::constInt`), explicit/inferred behavior, instantiated clone signatures/bodies and `K` link names/cache identity, same-value recursion reuse and growing recursion `E0506`, unused-specialization absence/reachability, and unchanged layout/ABI classifications.

## Verification commands

```sh
cmake --build build --parallel 8
ctest --test-dir build -R 'interface_unit|generic_method_unit|generics_unit|const_eval_unit|struct_layout|struct_abi_unit' --output-on-failure
python3 tests/run_tests.py --nifec build/nifec --filter interface_const --require-windows
python3 tests/run_tests.py --nifec build/nifec --filter interface --require-windows
python3 tests/run_tests.py --nifec build/nifec --filter impl --require-windows
python3 tests/run_tests.py --nifec build/nifec --filter generic_method --require-windows
python3 tests/run_tests.py --nifec build/nifec --filter const_generic --require-windows
python3 tests/run_tests.py --nifec build/nifec --filter generic --require-windows
rg -n "E0508|const own.*(reject|unsupported|not supported)|const generic methods are not supported" src tests README.md lib/README.md src/README.md tests/README.md CHANGELOG.md plans/README.md plans/diagnostics-catalog.md
```

Run the full default CTest suite (`ctest --test-dir build --output-on-failure`) before merge if the conductor's time budget allows; report native Windows as unverified beyond Wine.

## Review follow-up

Review fixes `42b6444` and regression tests `1983a27` refine the implemented slice without changing its scope:

- Concrete generic struct field and enum payload resolution clears saved `symbolicTypeParams_`/`symbolicConstParams_` while resolving template fields/payloads, then restores them; global/namespace constants sharing an interface/impl own const parameter name resolve numerically (for example `Holder<T>`/`Payload<T>` fields and payloads using global `K`/`M`).
- Parenthesized direct const parameters `(N)` are normalized/treated as `ConstParam`: `resolveConcreteTypeArgs` canonicalizes a direct parenthesized own const parameter for signatures, `unifyGenericPattern` binds direct-var patterns for inference/pattern matching (`Buf<(N)>`, `[i32; (N)]`), and the alpha-aware contract comparator matches `Buf<N>` with `Buf<(M)>` while non-direct forms such as `Buf<(M + 1)>` remain `E0229`. This supersedes the original design note that all symbolic `ConstExpr` arguments are preserved.
- Explicit raw-identifier const arguments honor `allowLocalConstants` through `findLocal`: the nearest visible lexical local binding shadows a same-named global/imported constant. A `const i32` local supplies its value; a non-`i32` local `const` or a nonconstant local variable/parameter/view reports `E0901` instead of falling back to the global. Qualified names skip local shadowing and use global lookup, unshadowed simple names fall back to accessible globals/imports, nested local `const i32` and qualified globals resolve under a nonconstant shadow, and declaration-time template field/signature expressions still resolve only in the declaration namespace/usings with declaration globals and no caller locals (`2b011d3`/`719907c` supersede the earlier local-constant-only wording).
- Template substitution/cloning lexically shadows own const parameters in value positions: function/method/impl/closure value parameters shadow their body, block locals/views/const declarations shadow following statements in that block, `for` initializer declarations shadow the loop condition/step/body, and match bindings shadow guards and arm bodies; inner scopes/loop/arm bindings do not leak and sibling match arms are independent. Type positions still substitute the const parameter, so `[i32; N]`/`Buf<N>` signatures remain parameter-driven while a shadowing value `N` stays a value reference. This supersedes the original "concrete instantiation is unchanged" note for the struct/enum field/payload context clearing above.
- Tests add `interface_const_local_shadow_kind.nife` (`E0901`), `interface_const_local_nonconstant_shadow.nife` (`E0901`), and `interface_const_parenthesized_contract_mismatch.nife` (`E0229`) for 28 new `interface_const_*` fixtures total (143 `interface_*` + 21 `impl_*` current); both positive cases and `interface_unit`/`generic_method_unit` extend coverage for local const/nonconstant shadow handling, nested local const/qualified global link lookup under nonconstant shadow (K5/L4 present, K2 absent), parenthesized direct params, and concrete field/payload global-constant resolution.

## Actual results

Observed on `feat/interface-const-method-params` after review fixes `42b6444`, regression tests `1983a27`, final fixes `2b011d3`, and regression tests `719907c`:

- `cmake --build build --parallel 8` succeeded.
- `interface_unit` and `generic_method_unit` passed.
- `python3 tests/run_tests.py --nifec build/nifec --filter interface_const --require-windows`: 83 passed, 0 failed, `windows_runtime=yes`.
- Direct runs of `tests/cases/interface_const_methods.nife` and `tests/cases/interface_const_method_exprs.nife` exited 42 on Linux and Wine.
- Positive cases were extended (including nested local const/qualified globals under nonconstant shadow), and 28 new `interface_const_*` compile-fail fixtures were added in total (including `interface_const_local_shadow_kind.nife`, `interface_const_local_nonconstant_shadow.nife`, and `interface_const_parenthesized_contract_mismatch.nife`); old `interface_generic_const_param.nife` and `impl_generic_const_param.nife` were removed; current fixtures total 143 `interface_*` and 21 `impl_*`.
- `python3 tests/run_tests.py --nifec build/nifec --require-windows` (full suite on the final branch tree, including direct positive runs and Windows/Wine checks): 2163 passed, 0 failures, `windows_runtime=yes`.
- Full default CTest was not run after these fixes; native Windows execution remains unverified beyond Wine.

## Acceptance criteria

- Interface required/default methods and impl methods accept own `const N: i32` parameters and analyze, monomorphize, and execute across dot, UFCS, bound, default-self, and generic-impl override dispatch. No path emits `E0508`.
- Unused params, `[T; N]` arrays, nested generic type arguments, and symbolic const expressions work in all interface/impl signature positions, default/override bodies, and return types. Concrete arrays and generic instances retain existing layout, ABI, ownership, mode, and codegen behavior.
- Generic-over-generic overrides match alpha-equivalent const expressions and reject mismatches with `E0229`. Non-generic overrides map direct interface const params from concrete parameter/return patterns, reject unmapped/non-invertible/invalid mappings with `E0229`, and enforce stored bindings on explicit and inferred calls with the existing `E0310`/`E0502`/`E0901`/`E0902`/`E0903` split.
- Explicit turbofish and value-argument inference rules, lazy defaults, `E0506` recursion, `E0230` bounds skipping, `K`-encoded cache/link identity, reachability-only emission, and non-generic interface behavior are preserved.
- Tests and active docs contain no stale `E0508` or const-own-parameter-unsupported claims. Verification reports exact commands and outcomes.

## Assumptions and explicit limits

- Const parameters remain `i32`-only with no bounds, defaults, or variadic lists. Generic interfaces and generic impl headers remain `E0234`; interface qualifier/type arguments keep existing `E0502`/`E0503` behavior.
- Boolean/float intermediates remain allowed only inside const expressions; every const parameter and final const argument is `i32`. Thus `Buf<(N > 0)>` alone remains `E0901`; use an `i32`-valued conditional such as `Buf<((N > 0) ? N + 1 : 0)>`.
- Contract equivalence is structural modulo own-parameter alpha-renaming. No algebraic simplification, commutativity, or global-constant-path canonicalization is added; closed expressions compare by evaluated value.
- Non-generic override unification only binds direct const parameter occurrences (`N`, nested type arguments containing `N`, direct `[T; N]` lengths). Non-invertible patterns require a generic override or an explicitly chosen concrete contract shape; they report `E0229` here and `E0902` when used as inference patterns.
- Inference remains value-argument-only, source-order, and conservative. Non-invertible patterns need explicit arguments unless an earlier argument already bound every const parameter; there is no return/assignment inference and no inference from untyped array literals.
- `E0508` is retired rather than repurposed. Existing `E0900`–`E0903`, `E0700`, `E0701`, `E0502`, `E0506`, `E0229`, `E0310`, and `E0230` meanings stay unchanged.
- No emitters in `src/codegen`, ABI classifiers, ownership analysis, parser, or generics helpers are planned to change. Native Windows execution is not available; Wine coverage is the maximum verification claimed.

## Risks and mitigations

- **Symbolic constants leaking into concrete layout/codegen.** Deferred arrays/expressions are created only while `symbolicConstParams_` is active during interface/impl declaration checks, and every specialization goes through substitution plus `resolveInstanceSignature` before being appended. Add unit assertions that concrete clones contain only `ConstInt`/numeric array lengths and compile-fail tests for invalid concrete lengths.
- **Pointer equality producing false contract mismatches.** Never compare symbolic const expressions through `Type::operator==` or shared expression pointers. Route all contract checks through the explicit alpha-aware comparator and keep closed-value comparison by evaluation.
- **Over-eager or under-eager evaluation.** Closed expressions must still resolve at declaration with declaration namespaces/usings and no caller locals; symbolic expressions must resolve in the instantiated clone with substitution performed first. Test caller-local shadowing and cross-namespace constants.
- **Ambiguous override diagnostics.** Non-invertible const patterns could otherwise produce both a type-mismatch and an unmapped-parameter `E0229`. Track non-invertible parameter names in unification and emit one specific diagnostic; preserve existing single-diagnostic behavior for ordinary type/arity/mode mismatches.
- **Overstating expression equivalence.** Treating expressions as algebraically equal would be unsound for wrapping arithmetic. Document and test the conservative structural rule, including `N + 1` versus `1 + N` rejection, and require explicit concrete generic overrides for different shapes.
- **Stale rejection coverage.** The two old `E0508` fixtures and four unit assertions will fail once support lands. Remove/repurpose them in WP2 and run the stale-claim search as part of verification.
