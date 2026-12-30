# Option and Result extras

Status: implemented on `feat/option-result-extras` from `development` (`ee9c3dd`).
Scope: library-only additions to bundled `lib/Option.nife` and `lib/Result.nife`,
plus focused tests and docs. No compiler, parser, layout, ABI, codegen, runtime,
or diagnostic changes.

## Problem

`Option` and `Result` already expose general `Map`/`MapErr`/`AndThen` helpers
using generic delegate templates, but lack small predicate and fallback helpers
for common checks (`IsSomeAnd`, `IsOkAnd`, `IsErrAnd`), filtering (`Filter`), and
fallback selection (`Or`).

## API

Both modules add `public delegate bool Predicate<T>(T value);` next to the
existing `Mapper` template.

`Option<T>`:

- `IsSomeAnd(Predicate<T> predicate) -> bool`: true only for `Some(v)` when
  `predicate(v)` is true; false for `None`.
- `Filter(Predicate<T> predicate) -> Option<T>`: returns `Some(v)` when
  `predicate(v)` is true, otherwise `None`; `None` stays `None`.
- `Or(Option<T> fallback) -> Option<T>`: returns an existing `Some(v)`
  unchanged; `None` returns `fallback`.

`Result<T, E>`:

- `IsOkAnd(Predicate<T> predicate) -> bool`: true only for `Ok(v)` when
  `predicate(v)` is true.
- `IsErrAnd(Predicate<E> predicate) -> bool`: true only for `Err(e)` when
  `predicate(e)` is true.
- `Or(Result<T, E> fallback) -> Result<T, E>`: returns an existing `Ok(v)`
  unchanged; `Err(e)` returns `fallback`.

All methods are public, use `match (this)` bodies, and keep the existing method
naming/comment style. Predicate and fallback parameters are by-value; predicates
run once for the matching payload and are skipped for `None` or the other
variant, while `Or` fallback expressions are evaluated once before the call even
when the receiver is already `Some`/`Ok`.

## Compatibility and resolution

- `Or` resolves cleanly as an ordinary method name on both enums. It does not
  collide with Or-pattern syntax (`|`) or existing namespace/type lookup; the
  focused positive case compiles with local `Option`/`Result` enum shadowing and
  qualified `Option.Predicate<T>`/`Result.Predicate<T>` type positions.
- `Predicate` is a generic delegate template requiring explicit concrete type
  arguments in type positions (`Option.Predicate<i32>`). Each module exports its
  own template; unqualified imports from both modules should use qualified
  types, matching `Mapper`.
- Function references, typed delegate variables, non-capturing closures on
  concrete method calls, and generic helpers with typed delegate variables work.
  Passing an untyped closure to a generic helper whose parameter type is
  `Option.Predicate<T>`/`Result.Predicate<T>` requires explicit generic type
  arguments (`Helper::<i32>(...)`), consistent with existing conservative
  expected-type inference for generic delegates; capturing closures keep the
  existing `E0713` by-value rule.
- Existing signatures and behavior are unchanged; no dependencies are added.

## Tests and docs

- Extend `tests/cases/option_result_lib.nife` (exit 42) for every new method on
  `Some`/`None`/`Ok`/`Err`, predicate true/false, function references, typed
  `Predicate` variables, non-capturing closures, explicit generic helper type
  arguments, generic helpers, `str`/`i64`/error payloads, chained usage, and
  eager by-value `Or` fallback side effects; keep existing return codes.
- Extend `tests/libraries/core.nife` (exit 0) with focused coverage of every new
  method and generic helper usage.
- Update `lib/README.md` Option/Result tables/example/rules, `tests/README.md`
  option-result coverage wording, and `CHANGELOG.md` Unreleased Added. Positive
  case (183) and compile-fail fixture (977) counts are unchanged.

## Verification

Run on Linux in the worktree:

- `cmake -S . -B build -DCMAKE_BUILD_TYPE=Release` and
  `cmake --build build --parallel 8`: succeeded.
- Direct compile/run `tests/cases/option_result_lib.nife`: exit 42.
- Direct compile/run `tests/libraries/core.nife`: exit 0.
- `python3 tests/run_tests.py --nifec build/nifec --filter option_result --no-windows`:
  passed 25, failures 0, `windows_runtime=no`.
- `python3 tests/libraries.py --nifec build/nifec --no-windows`:
  `linux-x64: 48 libraries, 10 groups, Str.ToBuffer and examples passed`.
- `ctest --test-dir build --output-on-failure -R 'delegate_unit|generics_unit'`:
  2/2 passed.

Windows/Wine execution, full `run_tests.py`, and full default CTest remain for
the conductor; native Windows execution remains unverified beyond Wine.

## Risks and non-goals

- `Or` fallbacks are eager because parameters are by-value (matching existing
  `UnwrapOr`); lazy fallback selection would require a delegate-based API and is
  out of scope.
- No `Predicate` method values, overloading, lazy `OrElse`, `Inspect`, or
  compiler-level prelude changes are added.
