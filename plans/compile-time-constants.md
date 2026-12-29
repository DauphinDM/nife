# Compile-time constants (M4 implementation record)

The language contract, diagnostics, work packages, and acceptance checks are
defined in `plans/language-expressiveness.md` under M4. This record captures the
concrete implementation decisions and verification evidence.

## Scope

- Top-level typed `const` declarations with optional `public`/`private`.
- Supported types: `i32`, `i64`, `u32`, `u64`, `f32`, `f64`, `bool`, `str`.
- Constant expressions: literals, constant references, unary arithmetic/bitwise/
  logical, binary arithmetic/bitwise/shift/comparison/logical, ternary, and
  numeric casts.
- Sema substitutes typed literal AST nodes; no runtime storage, symbols, ABI,
  layout, or initialization.
- No local/struct/enum constants, no const patterns/array lengths, and no const
  generics (issue #19). `i32` constant expressions in enum discriminants landed
  later; see [enum constant discriminants](enum-constant-discriminants.md).

## Current findings

- Parser dispatch is modifier-driven, with `const` currently available as a
  contextual identifier; a top-level declaration needs no new reserved keyword.
- Program merging in `src/driver/driver.cpp` must carry constant declarations
  alongside structs/enums/functions/interfaces/impls/templates.
- Generic templates keep raw bodies until cloning, so sema substitution in
  `checkExpr` automatically covers concrete and cloned generic bodies, match
  guards, and interface/default/impl method bodies.
- Existing literal AST nodes represent signed negative integers as
  `Unary(Minus, IntLit)` and floats as raw IEEE bits in `intValue`; substitution
  reuses these forms so codegen needs no new paths.
- `Expr` needs a substitution marker so auto-borrowed constants can report
  `E0467` instead of the generic `E0361` borrow-of-rvalue diagnostic.

## Implementation decisions

- `src/frontend/const_eval.{h,cpp}` owns `ConstValue`, constant registration,
  DFS evaluation/cycle detection, name lookup/visibility, and expression
  evaluation. Sema passes a `resolveType` resolver so unknown types retain
  existing `E0205` and declarations resolve against the full program.
- Constant references are typed explicitly: an `i64` constant used where `i32`
  is expected reports `E0310`; it is never re-adapted as a fresh literal.
- Evaluation mirrors runtime integer masking/signed division/shifts, IEEE float
  ops, literal float parsing, and float-to-int saturation/NaN-to-zero from
  `src/codegen/float.cpp`. Runtime-unreachable branches of `&&`, `||`, and
  ternary suppress `E0462` traps while still validating types/constant refs.
- Float division by zero follows IEEE runtime behavior; integer division or
  modulo by zero and signed `INT_MIN / -1`/`% -1` report `E0462`.
- The `ConstEvaluator` API is reusable for future const generics. Lookup returns `Found`/`Private`/`Ambiguous`/unknown-qualified or
  not-found so body references can distinguish constants from ordinary locals,
  enum variants, and fields without changing existing `E0321` behavior for
  undeclared variables.
- Qualified reference `Ns.Name` where `Ns` is a known namespace but `Name` is
  absent reports `E0465`; a known non-constant symbol in an initializer reports
  `E0461`; a private/inaccessible constant reports `E0465`; ambiguous imports
  report `E0332`.

## Work packages and fallback

- WP1 parser/AST/evaluator, WP2 sema, WP3 tests, WP4 verification, WP5 review,
  WP6 docs. Specialist subagents were unavailable in this environment (provider
  model access error), so the conductor performed the packages directly with
  the existing plan as the score.

## Verification commands and acceptance

- Build `build` (`cmake --build build -j4`): passed.
- `ctest --test-dir build -R 'const_eval_unit|enum_method_unit|generics_unit'`:
  3/3 passed.
- `python3 -B tests/run_tests.py --nifec build/nifec --filter const --require-windows`:
  87 passed / 0 failures (`windows_runtime=yes`).
- Regression filters `enum` 329/0, `generic` 315/0, `match_guard` 55/0,
  `memory_view` 129/0 with `--require-windows`; full Linux
  `run_tests.py --no-windows`: 1310 passed / 0 failures (129 Windows skipped).
- All 22 `build/nife_*_tests` unit binaries passed.
- `applications.py --require-windows`: Linux and Windows/Wine passed;
  `libraries.py --require-windows`: 47 libraries/10 groups on both targets.
- Codegen audit in `const_eval_unit`: constants emit no symbols, shared `Api`
  export surface is unchanged on Linux and Windows, and Linux/Windows codegen
  text/data match literal equivalents. Native Windows execution was not tested.

## Assumptions

- Existing keyword/contextual identifier rules are retained: `const` remains
  usable as a local/field/function identifier where no declaration follows.
- Unreachable short-circuit/ternary branches are still validated for syntax,
  types, and constant references, but do not report arithmetic traps.
- Native Windows execution remains unverified (Windows coverage is Wine).
