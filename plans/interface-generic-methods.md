# Interface and Impl Generic Methods

Status: implemented on `dev/interface-generic-methods` from `4c7ecce` (v0.8.4). Focused verification (below) passed; the full 15-minute suite and native Windows hardware are left to the conductor/unverified.

## Goal

Allow non-const own type parameters with optional interface bounds on `interface` required/default methods and `impl` methods. Keep generic interface declarations, generic impl headers, generic interface arguments, and const own method parameters rejected. Reuse static monomorphized method dispatch with no layout, ABI, or codegen changes.

## Rules and scope

- Own parameters use existing `T`, `T: I`, `T: A + B` syntax and validation: `E0501` duplicates/builtins/shadowing owner, receiver `Self`, or method name; `E0225`/`E0226` unknown/non-interface/duplicate bounds; `E0900` const kind errors. Const own parameters on interface/impl methods report `E0508` with a const-specific message.
- `interface` and `impl` methods retain their template `Function` records. Interface/impl generic signatures resolve symbolically (first-class type params and qualified generic template placeholders) for validation and contract checks, then concretize in clones through existing `resolveInstanceSignature`.
- Contract matching: receiver mutability, explicit parameter arity/modes/alpha-normalized types, alpha-normalized return type, own parameter count/kind, and bounds compatibility (impl bounds must be satisfied by interface bounds/closure). Mismatches report `E0229`.
- Generic interface defaults get no eager clone. Per-call specializations synthesize a `SynthesizedDefault` clone using the interface namespace/usings, concrete receiver, concrete owner metadata, and default-self rules. Generic or non-generic impl overrides suppress default synthesis.
- Calls dispatch through dot, bound provenance, default-self, and interface-qualified UFCS. Explicit turbofish is accepted only for selected interface methods with own params; arity/kind use `E0502`/`E0503`; omitted args use existing value-argument inference (`E0504`/`E0505`, const diagnostics unchanged).
- Specializations cache by interface/impl identity, effective template, self type, method name, and method argument tuple using `GenericIdentity::Kind::InterfaceMethod` and `PendingFunctionCheck`. Same-key recursion reuses; different active tuple reports `E0506`. Own-param bounds record `E0230` obligations.
- Link names keep `interfaceImplLinkName` for no-own-arg methods and append `$mg<count>$<encodedArgs>` through the reused `methodTypeArgsMangle` for generic specializations. Clones are internal methods (`isMethod`, `isExport = false`), reachability-only.
- Contract edge rule: generic-over-generic overrides require equal own parameter count/kind and alpha-normalized signatures; impl bounds must be covered by interface bounds/closure. A non-generic impl method may override a generic interface default only when unifying interface params/return against the concrete override binds each interface own parameter to one concrete type (repeated and nested occurrences must agree; the mapped type must satisfy `isValidTypeArgument` and interface bounds/closure; undetermined own params are rejected), reporting `E0229` otherwise. The stored substitution is used for explicit/inferred calls: explicit arguments must match it (`E0310`), inferred arguments are checked/inferred then matched (`E0310`), matching arguments record bound obligations and dispatch the concrete override. Non-generic override of a generic required method and generic override of a non-generic default report `E0229`.
- Out of scope: generic interfaces (`E0234`), generic impl headers (`E0234`), interface method type arguments (`E0502` for qualifier/interface, `E0502`/`E0503` etc. for own method args), const own params (`E0508`), layout/ABI/codegen changes.

## Work package

Single implementer package owns frontend sema/generics changes, tests, fixtures, and docs:
- `src/frontend/generics.h`, `src/frontend/generics.cpp`: expose `methodTypeArgsMangle` and generic `interfaceImplLinkName` overload.
- `src/frontend/sema.h`, `src/frontend/sema.cpp`: symbolic template resolution, validation, contract matching, lazy interface generic method instantiation/cache/identity/pending checks, dispatch and UFCS, bound obligations/provenance.
- Tests: new `tests/cases/interface_generic_methods.nife`; unit extensions in `tests/unit/interface_tests.cpp` and `tests/unit/generic_method_tests.cpp`; replace E0508 own-type-param fixtures with const-param fixtures and add focused compile-fail fixtures.
- Docs: this plan, `plans/README.md`, `plans/diagnostics-catalog.md`, `README.md`, `lib/README.md`, `src/README.md`, `tests/README.md`, `CHANGELOG.md`.

## Verification

- `cmake --build build --parallel 8`
- Targeted CTest units: `interface_unit`, `generic_method_unit`, `generic_unit`, `method_unit` and related.
- `python3 tests/run_tests.py --nifec build/nifec --filter interface --require-windows`
- `python3 tests/run_tests.py --nifec build/nifec --filter generic_method --require-windows`
- `python3 tests/run_tests.py --nifec build/nifec --filter impl --require-windows`
- `python3 tests/run_tests.py --nifec build/nifec --filter generic --require-windows`
- Focused Linux+Wine positive run for `interface_generic_methods.nife`.
- Stale-claim search for old E0508 wording after updates.

## Verification observed

- `cmake --build build --parallel 8`: passed.
- `ctest --test-dir build -R 'interface_unit|generic_method_unit|generics_unit|method_unit|enum_method_unit|ownership_unit|view_unit' --output-on-failure`: 7/7 passed.
- `python3 tests/run_tests.py --nifec build/nifec --filter interface --require-windows`: passed=267 failures=0 windows_runtime=yes.
- `python3 tests/run_tests.py --nifec build/nifec --filter impl --require-windows`: passed=87 failures=0 windows_runtime=yes.
- `python3 tests/run_tests.py --nifec build/nifec --filter generic_method --require-windows`: passed=97 failures=0 windows_runtime=yes.
- `python3 tests/run_tests.py --nifec build/nifec --filter generic --require-windows`: passed=477 failures=0 windows_runtime=yes.
- Positive `tests/cases/interface_generic_methods.nife` exits 42 on Linux and Windows/Wine via the filtered harness; 50 new `interface_generic_*`/`impl_generic_*` compile-fail fixtures (including unifying non-generic override substitution and explicit/inferred mapping regressions) cover `E0501`/`E0225`/`E0226`/`E0229`/`E0502`/`E0503`/`E0504`/`E0505`/`E0506`/`E0230`/`E0231`/`E0233`/`E0403`/`E0405`/`E0310`/`E0331`/`E0360`/`E0363`/`E0508`; multi-file unit checks cover `E0232`/`E0404` and cross-namespace using.

## Assumptions and limits

- Const own interface/impl method params remain unsupported and are rejected as `E0508`; no const specialization is added.
- Non-generic override of a generic interface default uses the unifying single-substitution contract rule above, validates mapped type args/bounds (`E0229`), and enforces the stored substitution on explicit/inferred calls (`E0310`); non-generic required overrides and generic overrides of non-generic defaults report `E0229`.
- Full 15-minute suite is left to the conductor; native Windows execution is unverified beyond Wine.
