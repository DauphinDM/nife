# Delegates and non-capturing closures (M6 implementation record)

The contract and diagnostics are in `plans/language-expressiveness.md` under M6.

## Implementation

- `Type::Kind::Delegate` carries a nominal delegate id (`delegateId`) and is a
  16-byte, align-8 Copy aggregate with no owner/drop. Internal ABI uses
  memory-class staging on System V and by-reference/sret on Windows; C ABI
  boundaries reject delegates and delegate-containing structs with `E0704`
  alongside existing `E0385`/`E0391`/`E0393` diagnostics.
- Top-level contextual `delegate ReturnType Name(params);` declarations parse
  without a new keyword; `Program::delegates` is merged by the driver and
  namespaces/usings are resolved through the M5 import pass. Parameters/modes,
  duplicate/conflicting names, modifiers, generic declarations, unsupported
  types, and bodies report `E0700` or `E0704` as applicable.
- Function references resolve to non-generic, non-method, non-extern accessible
  free functions with exact by-value parameter/return signatures. Each target
  gets one cached internal thunk with a hidden first `u64` environment parameter;
  thunk bodies are synthesized and checked through the normal sema path.
  Literals synthesize an internal function with the same hidden parameter, are
  checked in a capture-detecting sema context (`E0705` for outer locals,
  parameters, `this`, implicit fields, or nested captures), and lower through
  the normal aggregate/argument/return paths.
- Delegate calls (`f(args)`, implicit method fields, and `s.Field(args)`) insert
  the hidden zero environment argument, check the delegate signature, and lower
  via `Assembler::callReg(Reg)` after argument setup. Methods keep precedence
  over fields; non-callable locals/fields report `E0703`.
- Codegen materializes `{code pointer, 0}` with `leaSymbol`, routes indirect
  calls through the existing aggregate call staging, and relies on `leaSymbol`
  fixups for reachability so only reachable thunks, literals, and targets emit.
  Unused thunks/targets are omitted; shared libraries export only explicit
  wrappers.
- Added `delegate_unit`, positive `delegate_*` cases, 25 `delegate_*`
  compile-fail fixtures, and `callReg` byte encoding/shared-export/reachability
  assertions.

## Verification

- `ctest -R delegate_unit`: passed.
- `run_tests.py --filter delegate --require-windows`: 83 passed / 0 failures.
- Regression filters `--require-windows`: `generic` 323/0, `method` 255/0,
  `memory_view` 129/0.
- Full Linux `run_tests.py --no-windows`: 1392 passed / 0 failures (135 Windows
  executions skipped).
- All 24 unit binaries passed; `struct_abi.py --require-windows` PASS Linux+Wine.
- `applications.py --require-windows`: PASS (application checks passed on
  Linux and Windows/Wine).
- `libraries.py --require-windows`: PASS (47 libraries, 10 groups on both
  Linux and Windows/Wine).
- Native Windows execution remains unverified (Wine coverage only).
