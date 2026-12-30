# Option and Result lazy fallbacks

Status: implemented on `feat/option-result-lazy` from `development` (`262c947`).
Scope: library-only additions to bundled `lib/Option.nife` and `lib/Result.nife`,
plus focused tests and docs. No compiler, parser, layout, ABI, codegen, runtime,
or diagnostic changes.

## Problem

`Option` and `Result` expose eager by-value fallbacks (`UnwrapOr`, `ErrOr`, `Or`)
and callback helpers (`Map`, `MapErr`, `AndThen`, `IsSomeAnd`, `Filter`,
`IsOkAnd`, `IsErrAnd`), but callers cannot defer constructing a fallback value or
recovering enum until the missing/failure branch is actually taken.

## Probe

Zero-arg generic delegate templates were probed before editing the libraries:
a scratch declaration `public delegate T Provider<T>();` instantiates and works
as a concrete 16-byte delegate type in locals, parameters, returns, function
references (`Provider<i32> p = Get;`), non-capturing closures
(`Provider<i32> lit = () => 4;`), generic helpers (`With::<i32>(p)`), and
generic enum methods using `match (this)` with a `Provider<T>` parameter.
No compiler source change was needed.

## API

Both modules add `public delegate T Provider<T>();` next to the existing
`Mapper`/`Predicate` templates.

`Option<T>`:

- `UnwrapOrElse(Provider<T> provider) -> T`: returns the `Some(v)` payload;
  `None` calls `provider()`.
- `OrElse(Provider<Option<T>> provider) -> Option<T>`: returns an existing
  `Some(v)` unchanged; `None` calls `provider()`.

`Result<T, E>`:

- `UnwrapOrElse(Provider<T> provider) -> T`: returns the `Ok(v)` payload;
  `Err(e)` calls `provider()`.
- `ErrOrElse(Provider<E> provider) -> E`: returns the `Err(e)` error; `Ok(v)`
  calls `provider()`.
- `OrElse(Provider<Result<T, E>> provider) -> Result<T, E>`: returns an existing
  `Ok(v)` unchanged; `Err(e)` calls `provider()`.

All methods are public, use `match (this)` bodies, and keep the existing method
naming/comment style. Existing methods, signatures, and eager behavior are
unchanged.

## Compatibility and resolution

- Providers are by-value delegate parameters. Plain function references, typed
  `Option.Provider<T>`/`Result.Provider<T>` variables, non-capturing function
  literals, and generic helpers with explicit type arguments work. Capturing
  closures keep the existing `E0713` by-value rule (verified: passing `() => x`
  to `UnwrapOrElse` reports `capturing closure cannot be passed by value to
  'UnwrapOrElse'`).
- `Option.Provider<T>` and `Result.Provider<T>` are separate module templates;
  qualified types should be used when both modules are imported, matching
  `Mapper`/`Predicate`.
- The provider is invoked only on each method's fallback branch: `None` for
  `Option.UnwrapOrElse`/`Option.OrElse`, `Err` for
  `Result.UnwrapOrElse`/`Result.OrElse`, and `Ok` for `Result.ErrOrElse`. It
  is skipped on `Some`, on `Ok` for `Result.UnwrapOrElse`/`Result.OrElse`, and
  on `Err` for `Result.ErrOrElse`. Existing eager `UnwrapOr`/`ErrOr`/`Or`
  arguments keep their prior by-value evaluation behavior.
- No compiler changes, dependencies, layout/ABI changes, or new diagnostics.

## Tests and docs

- Extend `tests/cases/option_result_lib.nife` (exit 42) and
  `tests/libraries/core.nife` (exit 0) for every new method on
  `Some`/`None`/`Ok`/`Err`, function references, typed
  `Option.Provider<T>`/`Result.Provider<T>` variables, non-capturing closures,
  generic helpers with explicit type arguments, `i32`/`i64`/`str`/`bool`/error
  payloads, and chained uses. Skipped branches pass trap providers that would
  exit 101 (`array index out of bounds`) if invoked, making laziness observable
  without mutating captured state. Existing eager side-effect tests remain
  unchanged.
- Update `lib/README.md` Option/Result API tables and example/rules,
  `tests/README.md` coverage notes, `CHANGELOG.md` Unreleased Added, and
  `plans/README.md`. Inventory remains 183 positive cases and 977 compile-fail
  fixtures.

## Verification

Run on Linux in the worktree:

- `cmake -S . -B build -DCMAKE_BUILD_TYPE=Release` and
  `cmake --build build --parallel 8`: succeeded.
- Direct Linux compile/run `tests/cases/option_result_lib.nife`: exit 42.
- Direct Linux compile/run `tests/libraries/core.nife`: exit 0.
- Direct Windows compile under Wine: `option_result_lib.exe` exit 42,
  `core.exe` exit 0.
- `python3 tests/run_tests.py --nifec build/nifec --filter option_result --require-windows`:
  passed 27, failures 0, `windows_runtime=yes`.
- `python3 tests/libraries.py --nifec build/nifec --require-windows`:
  `linux-x64` and `windows-x64` each 48 libraries, 10 groups, Str.ToBuffer and
  examples passed.
- `ctest --test-dir build --output-on-failure -R '^(delegate_unit|generics_unit)$'`:
  2/2 passed.

Full `run_tests.py`, full default CTest, and native Windows execution remain
for the conductor; native Windows execution remains unverified beyond Wine.

## Risks and non-goals

- Capturing closures passed by value remain rejected with `E0713`; providers
  are non-capturing closures or function references for now.
- `Provider` values cannot carry captures or be stored in restricted contexts
  that reject delegates (arrays, enum payloads, `ref` parameters, C ABI), and
  delegate method values/overloading remain unsupported.
- No lazy predicates/callbacks beyond these fallback providers, no
  `UnwrapOrElse` default capture syntax, and no compiler-level prelude changes.
