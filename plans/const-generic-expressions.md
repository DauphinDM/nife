# Inline constant-expression arguments for const generics

## Goal

Allow const generic arguments to be inline constant expressions such as `F::<2 + 3>()`, `Buf<Base * 2 + 1>`, `Add::<N + 1>()`, `(2 + 3) * 4`, and unary `+ - ~`, including named/local constants, const parameters in generic template bodies, method calls, enum/struct type arguments, and type-declaration lookahead.

## Design

- AST/Type: `Type::Kind::ConstExpr` with `std::shared_ptr<Expr> constArgExpr` and parser-only `constArgHasConstParam`; equality/display/substitution/provenance/type-arg validation understand it. `substituteTypeParams` clones the expression through `cloneExpr`, which already substitutes const-parameter `Var` references with literal expressions.
- Parser expression subset: `parseConstArgExpression` / `parseConstArgExpressionFrom` / `parseConstArgUnary` / `parseConstArgPrimary` parse parenthesized expressions, integer literals, dotted constant paths, unary `+ - ~`, and left-associative binary `+ - * / % & | ^ <<` with precedence `| < ^ < & < << < + - < * / %`. Simple literal/unary-minus literals canonicalize to `ConstInt`; complex expressions become `ConstExpr` with `constArgHasConstParam` set via `exprUsesActiveConstParam`. Identifier-leading expressions are detected by parsing the leading type/path and converting it to an expression (`ConstParam` -> Var, simple/dotted name -> Var/Member chain) when a binary const operator follows; other identifiers remain types. Inline comparisons/ternaries/casts/right shift/calls are outside the subset (`>>` conflicts with nested generic closing).
- Lookahead: `scanConstExpressionLookahead` mirrors the expression grammar for type-declaration detection (`Buf<Base * 2> x`, `Vec<1 + 2>`); type-argument scanning accepts leading `Integer`/`-`/`+`/`~`/`(` expressions and expression tails after type-like paths.
- Sema: `resolveConcreteTypeArgs` evaluates `ConstExpr` with `ConstEvaluator::evaluateConstant` expected `i32`, passing `visibleLocalConstants()`, and checks the i32 range; failures report `E0901`. Type positions reject `ConstExpr` (`E0503`) and type-parameter positions reject it (`E0901`). `unifyGenericPattern` evaluates constant-expression patterns: non-invertible expressions containing unbound const parameters report `E0902`; constant-only results compare against actual `ConstInt` (`E0903` on mismatch). Concrete expression arguments resolve to `ConstInt` before instantiation, so layout/codegen/link names/diagnostics remain unchanged.
- No codegen, layout, ABI, ownership, or runtime changes.

## Verification

- Positive `tests/cases/const_generic_expressions.nife` (Linux + Wine exit 42): arithmetic precedence/parentheses, unary/bitwise/shift operators, top-level/qualified/local constants, generic template body `Add::<N + 1>()`, nested generic structs/enums (`Buf<1 + 2>`, `Buf<Base * 2>`, `Vec<1 + 2>`), method own const argument expression, concrete-expression pattern `Buf<1 + 2>`, explicit-arg inferred-template call.
- Compile-fail fixtures: `const_generic_expr_nonconstant`, `const_generic_expr_divide_zero`, `const_generic_expr_wrong_type`, `const_generic_expr_overflow`, `const_generic_expr_invalid_operand` (`E0901`); `const_generic_expr_uninferred` (`E0902`); `const_generic_expr_mismatch` (`E0310`).
- Extended `generics_tests.cpp` (`testConstGenerics`): clean inline expressions in functions/structs/methods/generic bodies/local constants; E0901/E0902/E0310 diagnostics; `ConstExpr` pending-param flag and substitution replacing `N` with literal in expression AST.
- Targeted unit/filtered `const_generic` checks and full `run_tests.py --require-windows` before merge.
