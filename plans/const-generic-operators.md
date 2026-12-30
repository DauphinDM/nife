# Expanded const generic operator expressions

## Goal

Extend inline const generic argument expressions beyond integer literals,
identifiers/constants/const parameters, parentheses, unary `+ - ~`, and binary
`+ - * / % & | ^ <<` with:

- unary `!` and boolean (`true`/`false`) / float literals,
- comparisons and equality `== != < <= > >=`,
- short-circuit logical `&& ||`,
- right-associative ternary `cond ? a : b` (including nested ternaries),
- chained numeric casts `expr as Type` for numeric scalar targets
  (`i32`/`i64`/`u32`/`u64`/`f32`/`f64`, plus existing `isize`/`usize` aliases),
- right shift `>>` (arithmetic for signed, logical for unsigned).

Const parameters remain `i32`-only and the final argument result must be `i32`;
boolean intermediates are allowed as conditions. Existing top-level
arithmetic/bitwise/left-shift/unary syntax and nested generic closing are
preserved.

## Grammar and parser design

- Parser `parseConstArgExpression` has two modes. Top-level generic-argument
  position keeps the restricted precedence set (`| ^ & << + - * / %` and
  unary `+ - ~ !`). Parenthesized expressions (`parseConstArgPrimary` on `(`)
  parse the full extended grammar: assignment-free precedence with ternary
  lowest and right-associative, then `||`, `&&`, `|`, `^`, `&`, equality,
  comparisons, shifts (`<<`/`>>`), additive, multiplicative, unary
  (`+ - ~ !`), primary literals/identifiers/members, and postfix `as` casts.
- Cast targets are parsed explicitly through primitive numeric type names and
  reject `void`/`buffer`/`bool`/`str`/unknown/aggregate targets with `E0901`.
  Casts bind like runtime postfix casts (`X as i64 as i32` chains; unary
  operators apply to the cast result).
- Parentheses are required for extended operators/casts in type-argument
  position (`Add::<((X > 2) ? X + 1 : 0)>()`,
  `Buf<((N >> 1) + 1)>`, `Add::<(X as i64 as i32)>()`); top-level `>>` remains
  nested-generic closing, so top-level right shift is intentionally not parsed
  as a shift. Top-level casts without parentheses are rejected with `E0901` for
  a clear rule and diagnostics.
- Unparenthesized extended forms (`< <= > >= == != && || ? : as`, plus `>>`
  detected at the expression-turbofish boundary) report `E0901` and recover to
  the argument terminator instead of cascading parser errors. Malformed
  parenthesized expressions also report `E0901`.
- Lookahead scanners mirror both modes: `scanConstUnaryLookahead` accepts
  `!`, boolean/float literals, parenthesized full expressions, and postfix
  casts inside parentheses; `scanConstExprTailLookahead` uses the extended
  precedence and ternary handling inside parentheses while keeping the
  restricted top-level set. `scanTypeArgumentListLookahead` accepts the new
  starts (`!`, `true`, `false`, floats) so declarations/fields such as
  `Fixed<((X > 2) ? N : 2)> value;` are recognized while nested closing
  `Wrapper<Buf<1>, 2>` and `GtGt` splitting are unchanged.

## Evaluation, AST, and sema

- The existing `ConstEvaluator` (`src/frontend/const_eval.cpp`) already
  supports BoolLit, unary `!`, comparisons/equality, short-circuit-aware
  `&&`/`||`, ternary type checking/lazy trap selection, numeric casts, and
  arithmetic/logical right shift; no evaluator change was required. Invalid
  operands/types (bool arithmetic, float logical/shift, invalid cast
  source/target, divide-by-zero, overflow, comparison result used directly as
  `i32`) fail quietly through the evaluator and surface as existing `E0901`
  const-argument diagnostics.
- New AST nodes use existing `Expr::Kind::Ternary`, `Cast`, `BoolLit`,
  `Unary`, `Binary`, `FloatLit`; `exprHasVarMatching`/`exprUsesActiveConstParam`
  traverse `a`/`b`/`c` so pending const-parameter tracking works. `cloneExpr`
  and `substituteTypeParams` copy/substitute these nodes unchanged, so template
  bodies and pattern types containing `N` evaluate correctly after
  instantiation.
- `resolveConcreteTypeArgs` and `unifyGenericPattern` need no code changes:
  concrete expressions evaluate through `evaluateConstant` (E0901 on failure),
  non-invertible patterns with unbound const parameters keep `E0902`,
  constant-only expression patterns compare with E0903/E0310 as before.

## Tests and docs

- Positive `tests/cases/const_generic_operators.nife` (Linux+Wine exit 42):
  all operators, precedence, parenthesized nesting, nested/right-associative
  ternary, boolean/`!`/float literals, signed/unsigned comparisons and right
  shift, short-circuit logical and lazy ternary trap avoidance, casts across
  numeric types/negative/truncation, generic function/struct/enum/method
  arguments, template body substitution, concrete-expression and
  substituted patterns, local/field/param/declaration forms, and nested
  `>>` generic closing.
- Extended `tests/unit/generics_tests.cpp`: clean sema forms, E0901/E0902/
  E0903/E0310 errors, AST shapes for Ternary/Cast/BoolLit/Unary/Binary,
  pending-param flags, and substitution inside ternary/cast nodes.
- 39 `tests/compile_fail/const_generic_op_*` fixtures for bool arithmetic,
  float logical/shift, divide-by-zero, overflow, invalid cast target/source,
  comparison result, unparenthesized compare/`>`/`>>`/cast/ternary,
  unparenthesized identifier/`<`/dotted/local declaration forms, invalid
  constant-only pattern expressions, declaration-time/local shadowing pattern
  mismatches, non-invertible inference, argument mismatch E0310, and pattern
  conflict E0903; existing `const_generic_expr_*` fixtures unchanged.
- Updated `README.md`, `lib/README.md`, `src/README.md`, `tests/README.md`,
  `CHANGELOG.md`, `plans/README.md`, and this plan.

## Follow-up fixes

- Declaration-time cloned template field/signature/array-length expressions
  evaluate without caller `visibleLocalConstants()` (explicit call-site type
  arguments keep caller locals), so caller locals cannot shadow globals in
  instantiated declarations. Pattern `ConstExpr` and array-length expressions
  in `unifyGenericPattern` substitute current inference bindings, evaluate
  without caller locals, report `E0902` only for unbound const parameters, and
  report `E0901` for constant-only invalid expressions.
- Identifier-`<` comparisons (`F::<X < 2>()`, dotted forms, local declarations)
  and unparenthesized `>`/`>>` with unary or parenthesized RHS starts are
  diagnosed as `E0901` across turbofish and local-declaration lookahead paths;
  parenthesized right-associativity tests now discriminate a `true ? 1 : false
  ? 2 : 3` chain.
- Follow-up parser hardening skips contiguous enclosing `Gt`/`GtGt` closers in
  malformed `>` recovery (preserving separated/triple nested closers in local
  and for-init declarations) and stops identifier-`<` recovery before field,
  parameter, return, and local declaration names; unparenthesized `>`/`>>` in
  field/parameter/return/local declaration types report `E0901` once, using the
  shared declaration-name follower set (`= ; , ) ( { } <`).
- Malformed local/for-init fallback now still runs when the normal scan consumes
  an early `>` before identifier-leading RHS content (`Buf<1 > X> b`,
  `Buf<1 > X + 1> b`) while preserving valid declarator/expression cases, and
  validates `<...>` contents against type/const-expression tokens (rejecting
  call/index/cast expression statements such as `a < Make() > c;`,
  `a < arr[0] > c;`, and `a < 1 as i32 > c;`). Scanned-prefix fallback requires
  an `=` after the candidate declaration name so overloaded comparison chains
  (`a < 1 > b > c;`) remain expressions; no-initializer malformed locals are
  already invalid declarations and follow expression/missing-`=` diagnostics.

## Limits and decisions

- Top-level casts without parentheses are rejected (`E0901`) rather than
  supported; casts require parentheses in generic-argument position.
- Top-level `>>` is never treated as a shift because it closes nested generic
  lists (`Wrapper<Buf<1>, 2>`); parenthesize `((N >> 1) + 1)`.
- Top-level `>` cannot be distinguished from a generic closing delimiter; a
  parenthesized comparison is required, and the expression-turbofish path
  diagnoses an expected RHS after `>` as `E0901`.
- Const parameters and final arguments stay `i32`; string literals/calls remain
  outside the const-argument expression subset.

## Verification

- `cmake --build build --parallel 8`
- `ctest --test-dir build -R 'generics_unit|const_eval_unit' --output-on-failure`
- `tests/run_tests.py --filter const_generic --require-windows`
- `tests/run_tests.py --filter generic --require-windows`
- Direct Linux and Wine execution of `const_generic_operators.nife`.
