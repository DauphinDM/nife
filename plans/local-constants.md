# Block-scoped local constants

## Goal

Allow `const Type Name = expr;` declarations inside functions, methods, and nested blocks with compile-time evaluation, lexical scoping, and literal materialization (no runtime storage), reusing top-level constant types/evaluator and supporting runtime expressions, array lengths/repeat counts, and range endpoints.

## Design

- Parser: `parseStatement` turns `atNestedConst()` declarations into `Stmt::Kind::ConstDecl` (type, name, `=`, expression, `;`); missing type/`=`/initializer report `E0460` through `const` recovery. Struct/enum/interface/impl member contexts continue using `rejectNestedConst` (`E0460`). `const` remains contextual for ordinary identifiers.
- AST/ownership/codegen: `Stmt::Kind::ConstDecl` carries `declaredType`/`name`/`expr`; `cloneStmt` already substitutes types/expressions for generic clones. Ownership ignores ConstDecl (constant initializers have no runtime effects); codegen emits nothing for ConstDecl (no slot, owner, or symbol).
- ConstEvaluator: new `evaluateConstant(..., const std::unordered_map<std::string, ConstValue>* localConstants)` overload temporarily installs `activeLocals_`; `evalExpr(Var)` checks active local constants before top-level lookup so unqualified local names shadow globals while qualified constants still use normal lookup. Existing 5-argument overload delegates with `nullptr`; top-level evaluation is unchanged.
- Sema: `LocalKind::Const` + `LocalInfo::constantValue`; `visibleLocalConstants()` walks active scopes inner-to-outer, letting the innermost local symbol (constant or regular local/binding) decide whether a name resolves to a local constant. `Stmt::ConstDecl` resolves the declared type, rejects unsupported types via `ConstEvaluator::isConstantType` (`E0463`), checks local redefinition (`E0304`), evaluates the initializer with visible locals and expected type (`E0461` + ordinary `checkExpr` on failure), then records the scoped constant. `checkExpr(Var)` materializes the stored `ConstValue` with `materializeConstant` and rejects explicit type arguments (`E0502`). `Assign` rejects local constants (`E0467`) for scalar variable and member/index place roots; `Drop` rejects local constant operands (`E0467`); existing constant borrow/argument checks reject borrow places (`E0467`).
- Constant consumers pass `visibleLocalConstants()` into evaluation: `resolveType` array lengths, `ArrayRepeat` counts, generic array-pattern unification, and range pattern endpoint resolution (unqualified local constants can be range bounds). Scoped locals disappear with `scopes_` pop at block/function exit; generic body clones inherit their substituted initializer expressions and re-evaluate per specialization.
- No layout, ABI, codegen, or runtime change.

## Verification

- Positive `tests/cases/local_constants.nife` (Linux + Wine exit 42): numeric/bool/str/f64/i64 local constants, derived local constants (`M = N * 2 + G`), array lengths/repeat counts, compound updates on arrays sized by local constants, local constants in loops/guards/match/range endpoints, generic function with local constant derived from const-generic parameter, struct method and enum method local constants, top-level constant shadowing, nested block scope lifetime.
- Compile-fail fixtures: `const_local_assign`, `const_local_drop`, `const_local_borrow` (`E0467`); `const_local_nonconstant` (`E0461`); `const_local_type` (`E0463`); `const_local_duplicate` (`E0304`); `const_local_missing_initializer` (`E0460`); `const_nested_struct` remains `E0460`; retired `const_nested_function` (now valid).
- Unit `const_eval_tests.cpp`: valid local constants with array length/repeat count; local nonconstant initializer diagnostic.
- Targeted const/pattern/array/generic/method units and `--filter const --require-windows`, then full `run_tests.py --require-windows` before merge.
