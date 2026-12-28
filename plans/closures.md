# Capturing closures (M8 implementation record)

The contract and diagnostics are in `plans/language-expressiveness.md` under M8.

## Gate review

- M6 delegates are landed and verified on `development`; M7 operators/conversions
  are landed before this branch.
- No classes or owned-handle plan has landed; the existing stack-frame ownership
  and local-view model still makes synchronous, non-escaping stack-environment
  closures the right M8 store. Escaping/heap closures remain deferred.

## Scope and assumptions

- Reuse M6 `(params) => expr/block` literals and expected delegate types. Free
  reads of enclosing locals/parameters are captured by value into a stack
  environment at literal creation; snapshots are read-only inside the closure.
- Capturable types are Copy concrete values transitively free of `str`, `buffer`,
  views, delegates, owned fields, type parameters, and unsupported nominal forms:
  numeric/bool scalars, scalar and payload enums with allowed fields, arrays of
  allowed elements, and concrete structs with allowed fields. Unsupported types,
  `this`/implicit field capture, views/`in`/`ref` bindings, and capture of an
  outer closure's captured variable report `E0710`; assigning or borrowing a
  captured variable reports `E0712`.
- Each capturing literal reserves stable environment slots in the creating
  function's frame at function scope (never reused by block scopes), laid out in
  lexical source-slot order with natural field alignment. The delegate value
  stores `{closure code, env pointer}`; the synthesized closure function keeps
  M6's hidden first `u64 __env` argument and reads captures through internal
  `EnvLoad` expressions. M6 `DelegateCall` passes the receiver's environment
  pointer in the hidden argument instead of zero.
- Delegate provenance is tracked as `plain` or `frameEnv` through assignments and
  conservative branch/loop/match joins; unconditional plain overwrite clears it.
  `frameEnv` values may be invoked locally, assigned to local delegate slots in
  the same function, and passed to `in delegate` parameters. Returning, storing
  in structs/fields/payloads/arrays, capturing again, or assigning to a captured
  slot reports `E0711`; passing by value to an ordinary delegate parameter
  reports `E0713`.
- `in delegate` parameters are callable by reference and may receive plain or
  capturing delegates; inside the callee their value cannot be returned, copied
  to a local, stored, or passed by value (`E0713`). Capturing an `in delegate`
  parameter also reports `E0713`.
- No new type syntax, heap allocation, GC, reference counting, runtime helper,
  C ABI change, or new binary fixup type. Environment slots are ordinary frame
  storage; capturing source locals are pinned out of register allocation so
  environment materialization copies current values.

## Implementation

- `src/frontend/ast.h`: `ClosureCapture` descriptors, `Expr::Kind::EnvLoad`,
  literal/`DelegateValue` capture layout fields (`envOffset`, `captures`,
  `envSlot`, `envSize`, `envIndirect`), delegate provenance annotations,
  `Function::isClosure`, and `Function::pinnedSlots`.
- `src/frontend/generics.cpp` / `const_eval.cpp`: clone/reset new fields and
  reject `EnvLoad` as non-constant.
- `src/frontend/sema.h/.cpp`: recursive capture-type eligibility (Copy values
  free of `str`/`buffer`/delegates/owned/type-parameter/view forms, including
  arrays and payload enums of allowed fields), capture alignment/offset layout
  sorted by source slot, active closure context collection, `EnvLoad` rewriting
  and offset patching, persistent env-slot allocation in the creating function,
  source-slot pinning, branch/loop/match `frameEnv` joins with unconditional
  plain-overwrite clearing, escape checks for returns/constructors/fields/arrays,
  `in delegate` call/copy/return/forward/capture rules (`E0713`), mutation/borrow
  `E0712`, unresolved capture-name `E0712`, and synchronous mutable local
  delegate-slot recursion (slot-pointer capture only in assignment-to-mutable-
  delegate context, preserving `E0710`/`E0711` for ordinary delegate captures).
  `E0705` is retired for captures; M6 `delegate_capture_local.nife` is retired
  and `delegate_capture_this.nife` now expects `E0710`.
- `src/codegen/codegen.cpp`: `emitDelegateValue` copies scalar/aggregate capture
  fields (or stores slot pointers for recursive delegate captures) into reserved
  env slots and materializes `{closure, env}`; `emitEnvLoad` loads env-relative
  scalars/aggregates and supports indirect slot pointers; `DelegateCall` stages
  the receiver environment pointer as hidden argument 0 instead of zero;
  captured source slots are excluded from loop/non-loop register allocation;
  closure functions are excluded from pure inlining.
- `tests/unit/closure_tests.cpp` + `CMakeLists.txt` (`closure_unit`), six
  positive `tests/cases/closure_*.nife` cases, and 33
  `tests/compile_fail/closure_*.nife` fixtures (`E0710`–`E0713`).

## Verification

- `ctest -R 'closure_unit|delegate_unit|operator_unit|ownership_unit|view_unit'`:
  5/5 passed.
- `run_tests.py --filter closure --require-windows`: 101 passed / 0 failures
  (`windows_runtime=yes`).
- Regression filters `--require-windows`: `try` 43/0, `memory_view` 129/0,
  `generic` 329/0, `delegate` 87/0, `ownership` 67/0, `operator` 111/0, `enum`
  333/0, `payload` 113/0, `method` 259/0, `const` 91/0.
- Full Linux `run_tests.py --no-windows`: 1542 passed / 0 failures (149 Windows
  executions skipped).
- All 26 unit binaries passed (including `nife_elf_imports` and
  `nife_pe_imports`).
- `struct_abi.py --require-windows`: PASS (Linux + Wine).
- `library_driver.py`: passed.
- `libraries.py --require-windows`: PASS (47 libraries, 10 groups on Linux and
  Wine).
- `applications.py --require-windows`: PASS (application checks passed on
  Linux and Windows/Wine).
- Native Windows execution remains unverified (Wine coverage only).
