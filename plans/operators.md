# User-defined operators and explicit conversions (M7 implementation record)

The contract and diagnostics are in `plans/language-expressiveness.md` under M7.

## Scope and assumptions

- Top-level contextual `operator` declarations use
  `[public|private] ReturnType operator <selector>(params) body` and
  `[public|private] Target operator as(Source value) body` (`==> expr;` or a
  block). `public`/`private` are the only valid modifiers; default visibility is
  private. `operator` remains usable as an ordinary function or local name when
  no selector follows (for example `i32 operator(i32 x)`).
- Binary selectors are `+ - * / % == != < <= > >= & | ^ << >>` (two params),
  unary selectors are `- ! ~` (one param; arity distinguishes unary `-` from
  binary `-`), and `as` takes one param. Parameters are by value only. Concrete
  value types exclude `void`, `buffer`, delegates, arrays, and type parameters;
  comparison/equality operators must return `bool`; conversion endpoints must
  both be concrete value types and at least one must be nominal; regular
  operators need at least one nominal struct/scalar-enum/payload-enum operand.
  Operators cannot be generic, `export`/`extern`/`static`/`unsafe`, methods, or
  nested declarations. Shape/arity/modifier/generic/mode/type failures are
  `E0480`; no-nominal/disallowed-endpoint failures are `E0481`; duplicate
  same-namespace declarations or conflicting return types for the same selector
  and operand types are `E0482`; ambiguous imported operator/conversion lookup is
  `E0482`/`E0483`; privacy uses `E0404`. Missing conversions keep existing
  `E0315`/`E0703`.
- Lookup is exact on resolved operand types with no implicit numeric promotion or
  chaining; untyped numeric literals use default `i32`/`f64`. Current-namespace
  declarations take precedence; otherwise public declarations from
  whole-namespace `using Ns;` imports are visible. Selective imports continue to
  import named symbols/types and aliases continue to qualify names, but have no
  selector syntax and therefore do not import operators. Multiple imported
  matches are ambiguous; hidden private imports report `E0404`.
- Built-in semantics are consulted first for defined numeric/string/bool and
  scalar-enum operations, so these cannot be shadowed; scalar-enum operations
  built-ins reject (ordering/arithmetic) and struct/payload-enum operations can
  be declared. `&&`/`||` stay fixed short-circuit operators.
- `==`/`!=` use explicit `!=` directly when present and otherwise lower `!=` to
  `!(a == b)` from a matching `==`. Compound `+= -= *= /= %=` on a Copy nominal
  local or pure field chain rooted at a local/parameter/`this` lowers to one
  operator call plus one assignment; Move compound targets and impure receiver
  chains report `E0481`, result mismatches `E0310`, and existing built-in
  compound rules are unchanged.
- Explicit `as` keeps built-in numeric casts first. Otherwise exact
  `(source, target)` conversion lookup applies when both endpoints are concrete
  value types with at least one nominal; no implicit conversion, chaining,
  constant, or generic-inference effect is introduced.
- Operator declarations lower to deterministic internal synthetic functions
  (`Namespace.$op$<Kind>$<operand manglings>`, conversions
  `$op$As$<targetMangle>$<sourceMangle>`) registered like ordinary functions.
  They are excluded from entry points, exports, shared exports, and C ABI
  surfaces, participate in normal reachability/inlining/generic clones, and
  introduce no layout, ABI, ownership model, runtime, or codegen changes.

## Implementation

- `src/frontend/ast.h`: `OperatorDef` (return type, selector token, params,
  body, visibility, namespace/usings, parsed type-parameter list for `E0480`)
  and `Program::operators`.
- `src/frontend/parser.h/.cpp`: contextual top-level operator/conversion
  declaration detection after return-type lookahead, modifier recovery, selector
  and parameter/body parsing, namespace/usings assignment, and nested
  struct/enum/block `E0480` detection with declaration recovery.
- `src/driver/driver.cpp`: merges `Program::operators` across files.
- `src/frontend/sema.h/.cpp`: `resolveOperators` registration/validation,
  deterministic symbols, exact-type registry and current-namespace/whole-import
  lookup; expression rewrites for binary/unary/equality/derived-`!=`/conversion
  calls preserving built-in diagnostics when no operator declarations exist;
  conversion target resolution and lookup; Copy nominal compound-assignment
  desugaring with pure-field-chain check and single operator call; import
  processing for operator namespaces/usings; `checkArgument` reuse for
  already-checked operand expressions.
- `tests/unit/operator_tests.cpp` + `CMakeLists.txt` (`operator_unit`), seven
  positive `tests/cases/operator_*.nife` cases, and 36
  `tests/compile_fail/operator_*.nife` fixtures (`E0480`–`E0483`, `E0310`,
  `E0315`).

## Verification

- `ctest -R 'operator_unit|delegate_unit|imports_unit|const_eval_unit'`: 4/4
  passed.
- `run_tests.py --filter operator --require-windows`: 111 passed / 0 failures
  (`windows_runtime=yes`).
- Regression filters `--require-windows`: `generic` 327/0, `const` 89/0, `enum`
  333/0, `payload` 111/0, `method` 257/0, `memory_view` 129/0, `delegate` 85/0.
- Full Linux `run_tests.py --no-windows`: 1472 passed / 0 failures (143 Windows
  executions skipped).
- All 25 unit binaries passed (including `nife_elf_imports` and
  `nife_pe_imports`).
- `struct_abi.py --require-windows`: PASS (Linux + Wine).
- `library_driver.py`: passed.
- `libraries.py --require-windows`: PASS (47 libraries, 10 groups on Linux
  and Wine).
- `applications.py --require-windows`: PASS (application checks passed on
  Linux and Windows/Wine).
- Native Windows execution remains unverified (Wine coverage only).
