# Const generics: i32 const parameters for fixed-array lengths (issue #19 first slice)

## Goal

Allow `const N: i32` parameters on generic functions, structs, enums, and struct/enum methods, mixed with type parameters. Const values are substituted as `i32` literals into array type lengths/repeat counts, local types, constant expressions, and runtime expressions, with explicit arguments, conservative `[T; N]` inference, kind-tagged cache keys/mangling, and recursion/C-ABI checks.

## Design

- AST/Type: `TypeParam` gains `isConst` and raw `constType`; `Type` gains `ConstInt` (concrete `i32` value in `constValue`) and `ConstParam` kinds plus parser-only `arrayLengthHasConstParam`. `typeName`/`Type::operator==`/`typeContainsTypeParam` understand both kinds. `Type` constant aggregates keep default initializers.
- Parser: `parseTypeParameterList` accepts contextual `const Name: i32` (missing/wrong kind reported later as `E0900`); parser type-parameter scopes track `(name, isConst)` pairs so active const parameters parse as `ConstParam` in type positions/type arguments. `parseTypeArgumentList` accepts integer and negative integer literals as `ConstInt`. `parseType` marks array lengths referencing active const parameters. `applyTypeParams` rewrites pre-parsed return-type references (`N` -> `ConstParam`, marks array lengths). Type-position lookahead (`scanTypeLookahead`/`scanTypeArgumentListLookahead`) accepts literal const arguments so `Window<3> w = ...` parses as a declaration. Enum/struct method receiver owner types use `ConstParam` for const owner parameters.
- Generics: `substituteTypeParams` substitutes `ConstParam` via bindings and clones `arrayLengthExpr`; `cloneExpr` replaces `Var` references bound to `ConstInt` with `IntLit`/unary-minus literals and clones `arrayCountExpr`. This makes concrete clones self-contained: array lengths, repeat counts, local types, and runtime expressions no longer reference const parameter names when sema checks the clone. `encodeConcreteTypeMangle` encodes `ConstInt` as `K<32-bit bits>:` (`K4:`, `K4294967295:` for `-1`), giving collision-free `genericArgsKey`/link names (`$g1$K4:`) and distinct method/owner+method cache keys. `genericTemplateDisplayName` renders `const N: i32`; `provenanceForTemplateType`/`templateProvenanceContext`/`constructedProvenance` skip const params.
- Sema declarations: `validateTypeParams` reports `E0900` for non-`i32` const kind or const bounds; bounds resolution/obligation checks skip const params. `resolveConcreteTypeArgs` takes template parameters and validates per-position: const positions accept `ConstInt`, `ConstParam` (unresolved error), or identifier/qualified constant lookups through `ConstEval` (must be an accessible `i32`; range checked) -> `Type::constInt`, else `E0901`; type positions reject const args (`E0901`) and resolve types as before. `resolveType` rejects `ConstParam`/`ConstInt` in type position, resolves array lengths (clearing `arrayLengthHasConstParam`), and passes template params to arg resolution.
- Sema inference: `unifyGenericPattern` handles `ConstParam` vs `ConstInt` and array patterns. If a pattern length expression is a direct `Var` naming a const parameter, bind it to actual array length; constant expressions without const params evaluate and must match; non-invertible const-parameter expressions report `E0902`. `finalizeInferredGenericArgs` used by generic function/construct/enum-variant/method inference fills const values (`E0901` range check), reports unbound const params as `E0902`, keeps type inference `E0504`/`E0503`, and conflicts report `E0903`. Method inference substitutes owner const bindings before unifying own const patterns, enabling `Infer` from `[T; N]` params/fields/payloads.
- Cloning/instantiation needs no active const environment: cloned expressions/types carry literal values. `instantiate*` cache keys/link names include `K` encodings; recursion `GenericIdentity::argsKey` includes const tuples so different const values report `E0506`, same-value recursion reuses clones. Generic/derived C ABI rejection and export generic-function rejection remain unchanged.
- No layout/ABI/codegen changes for concrete values: arrays resolve to ordinary fixed arrays with numeric lengths; generic clones remain internal symbols; unused specializations emit no code.

## Diagnostics

| Code | Meaning |
| --- | --- |
| `E0900` | Invalid const parameter declaration: missing/non-`i32` kind or bounds. |
| `E0901` | Invalid explicit/inferred const argument: unknown/non-constant/wrong type/wrong kind/out of `i32` range. |
| `E0902` | Cannot infer const parameter (unbound, or non-invertible array length expression). |
| `E0903` | Conflicting const values inferred for one parameter. |

Existing `E0501` duplicate/shadowing names, `E0502` arity, `E0700`/`E0701` concrete invalid lengths/counts, `E0506` recursion, `E0310` argument type mismatches, and `E0507` generic export/C ABI boundaries apply unchanged.

## Verification

- Positive `tests/cases/const_generics.nife` (Linux + Wine exit 42): functions/structs/enums/methods with const parameters; explicit literal/negative/named-constant arguments; inference from arrays, struct fields, enum payloads, nested arrays, and method arguments; owner+method const params; dependent lengths (`N * 2 + 1`), repeat counts, local array types; runtime expressions and loops; same-key recursion/mutual recursion; interface bound with mixed const param; enum match payloads; distinct specializations.
- Compile-fail fixtures: `const_generic_kind`, `const_generic_missing_type` (`E0900`); `const_generic_arg_range`, `_nonconst`, `_wrong_constant_type`, `_type_for_const`, `_const_for_type` (`E0901`); `const_generic_uninferred`, `const_generic_method_uninferred` (`E0902`); `const_generic_conflict` (`E0903`); `const_generic_bad_array_length`, `const_generic_negative_length` (`E0700`); `const_generic_recursion` (`E0506`); `const_generic_export` (`E0507`).
- Unit `generics_tests.cpp` (`testConstGenerics`): clean analysis of const generic functions/structs/enums/methods and inference; diagnostic codes; `ConstInt` equality/display/mangling/key distinctness; mixed type/const encoding; substitution replacing const parameter in array length expressions.
- Full build/unit/filtered `const_generic`/`generic` integration plus full `run_tests.py --require-windows` before merge.

## Limits

- Only `i32` const kind; no bool/other integer kind, bounds, defaults, or variadic lists.
- Explicit const arguments accept literals, unary-negative literals, named `i32` constants, and const parameter references; inline arithmetic expressions in type-argument positions are not parsed yet.
- Inference only from `[T; N]` direct identifier patterns and nested type arguments; derived length expressions need explicit arguments; no inference from untyped array literals or return/type context.
- No const generics on interface/impl declarations or their methods (existing `E0508`/interface limits); no const generic defaults.
