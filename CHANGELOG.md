# Changelog

All notable changes to Nife are documented in this file. Each published
release uses the matching section below as its GitHub release changelog,
extracted by `packaging/release_notes.py`.

## [Unreleased]

### Added

- `Option`/`Result` lazy fallback methods: `lib/Option.nife` and
  `lib/Result.nife` export `public delegate T Provider<T>();` and add
  `Option<T>.UnwrapOrElse(Provider<T> provider) -> T`,
  `Option<T>.OrElse(Provider<Option<T>> provider) -> Option<T>`,
  `Result<T, E>.UnwrapOrElse(Provider<T> provider) -> T`,
  `Result<T, E>.ErrOrElse(Provider<E> provider) -> E`, and
  `Result<T, E>.OrElse(Provider<Result<T, E>> provider) -> Result<T, E>`.
  Providers run only on each method's fallback branch: `None` for
  `Option.UnwrapOrElse`/`Option.OrElse`, `Err` for
  `Result.UnwrapOrElse`/`Result.OrElse`, and `Ok` for `Result.ErrOrElse`; they
  are skipped on `Some`, on `Ok` for the `Result` unwrap/or-else methods, and
  on `Err` for `Result.ErrOrElse`. Existing eager
  `UnwrapOr`/`ErrOr`/`Or` behavior is unchanged. Function references, typed
  `Option.Provider<T>`/`Result.Provider<T>` variables, non-capturing closures,
  and explicit generic helpers work; capturing closures keep the existing
  `E0713` by-value rule. These are ordinary owner-parameter `match (this)`
  methods with no compiler source, layout, ABI, codegen, or diagnostic changes.
  Extends `tests/cases/option_result_lib.nife` (exit 42) and
  `tests/libraries/core.nife` with trap-provider laziness checks on skipped
  branches, and updates `lib/README.md`, `tests/README.md`,
  `plans/option-result-lazy.md`, and `plans/README.md`. Verified:
  `cmake -S . -B build -DCMAKE_BUILD_TYPE=Release` and
  `cmake --build build --parallel 8` succeeded; direct Linux and Wine runs of
  `tests/cases/option_result_lib.nife` exited 42 and
  `tests/libraries/core.nife` exited 0;
  `python3 tests/run_tests.py --nifec build/nifec --filter option_result --require-windows`
  passed 27/0 with `windows_runtime=yes`;
  `python3 tests/libraries.py --nifec build/nifec --require-windows` passed
  48 libraries/10 groups on both targets;
  `ctest --test-dir build --output-on-failure -R '^(delegate_unit|generics_unit)$'`
  passed 2/2. Full `run_tests.py` and full default CTest remain for the
  conductor; inventory remains 183 positive cases and 977 compile-fail fixtures.
- Bounded integer scalar partition in nested match exhaustiveness: the
  `checkMatchArms` pattern-matrix fallback now proves nested matches over an
  integer column with remaining columns by splitting the column's full ordered
  key domain (`i32`/`i64`/`u32`/`u64`, including signed/unsigned min/max,
  literal/range/open/inclusive/exclusive/adjacent bounds, and pre-expanded `Or`
  alternatives) at every interval boundary into at most 256 representative
  cells and requiring every matching row combination to be exhaustive. Valid
  empty open-start exclusive-min ranges (`u32 ..0`, `i32 ..-2147483648`) are
  treated as non-matching rows: ignored for coverage/partition/shallow overlap
  with no partition cell or witness contribution, so matches with other
  exhaustive rows are accepted and empty-only coverage remains `E0423`. It is
  conservative: unsupported/malformed/overflowing scalar patterns,
  non-integer scalar columns (`str`/floating), row/depth/work overflow, or the
  cell cap return `Unknown` and preserve the old `E0423` diagnostic; missing
  partition cells produce concrete scalar witnesses while existing
  wildcard-placeholder/cap witness text and `E0422`/Or reachability diagnostics
  are unchanged. Guarded/`else` arms stay excluded and no
  parser/AST/codegen/ownership/layout/ABI changes are made. A signed `i32`
  partition of `0..=5`/`6..` remains non-exhaustive because negative values are
  uncovered (matching existing top-level scalar coverage); exhaustive signed
  partitions such as `..=5`/`6..` are accepted. Extends `pattern_match_unit`
  and `tests/cases/nested_match_exhaustiveness.nife` (exit 42) with no new
  cases/fixtures (183 positive cases, 977 compile-fail fixtures). Verified:
  Release configure/build succeeded; focused units
  `pattern_match_unit`/`payload_enum_unit`/`enum_match_unit`/`match_guard_unit`
  passed 4/4; `tests/run_tests.py --nifec build/nifec --filter pattern
  --require-windows` passed 149/0 (`windows_runtime=yes`),
  `--filter nested_match_exhaustiveness --require-windows` passed 25/0,
  `--filter payload --no-windows` passed 110/0, and `--filter match_guard
  --no-windows` passed 53/0. Follow-up review fix treats `u32 ..0` and
  `i32 ..-2147483648` as valid empty non-matching rows (ignored for coverage
  and witness contribution, safe shallow overlap) with added unit/positive
  regressions. Full suite and native Windows execution remain for the
  conductor.
- `Option`/`Result` predicate and fallback methods: `lib/Option.nife` exports
  `public delegate bool Predicate<T>(T value);` and adds
  `IsSomeAnd(Predicate<T> predicate) -> bool`,
  `Filter(Predicate<T> predicate) -> Option<T>`, and
  `Or(Option<T> fallback) -> Option<T>`; `lib/Result.nife` exports the matching
  `Predicate<T>` template and adds `IsOkAnd(Predicate<T> predicate) -> bool`,
  `IsErrAnd(Predicate<E> predicate) -> bool`, and
  `Or(Result<T, E> fallback) -> Result<T, E>`. `IsSomeAnd`/`IsOkAnd`/`IsErrAnd`
  test only the matching `Some`/`Ok`/`Err` payload and are false for other
  variants; `Filter` keeps matching `Some` payloads and turns failed or `None`
  values into `None`; `Or` returns an existing `Some`/`Ok` value unchanged and
  otherwise returns the by-value fallback. Predicates are by-value and invoke
  once for the matching payload (skipped for `None`/nonmatching variants), while
  `Or` fallback arguments evaluate once before the call even when the receiver
  is already `Some`/`Ok`. Function references, typed `Option.Predicate<T>`/
  `Result.Predicate<T>` variables, non-capturing closures, and generic helpers
  work; capturing closures retain the existing `E0713` by-value rule. These are
  ordinary owner-parameter methods using `match (this)` with no compiler source,
  layout, ABI, codegen, or diagnostic changes; `Or` resolves as a method without
  conflicting with `Or` patterns or existing lookup. Extends
  `tests/cases/option_result_lib.nife` (exit 42) and `tests/libraries/core.nife`,
  and updates `lib/README.md`, `tests/README.md`, and
  `plans/option-result-extras.md`. Verified on Linux:
  `tests/cases/option_result_lib.nife` exited 42; `tests/libraries/core.nife`
  exited 0; `python3 tests/run_tests.py --nifec build/nifec --filter
  option_result --no-windows` passed 25/0; `python3 tests/libraries.py --nifec
  build/nifec --no-windows` passed 48 libraries/10 groups; and
  `ctest --test-dir build --output-on-failure -R 'delegate_unit|generics_unit'`
  passed 2/2. Windows/Wine and full default CTest remain for the conductor;
  inventory remains 183 positive cases and 977 compile-fail fixtures.
- Nested exhaustiveness witnesses: `checkMatchArms` now turns its bounded
  finite-constructor matrix fallback into a three-state solver
  (`Exhaustive`/`Missing`/`Unknown`) and, on `Missing`, appends
  ` (for example <witness>)` to `E0423` diagnostics while preserving the
  existing enum `missing ...` variant list and all message prefixes/substrings.
  Witnesses use resolved enum/struct names with nested payload/field patterns
  (`Paint.Solid(Color.Blue)`, `Spec { C: Color.Green, B: true }`), always
  fully namespace-qualifying non-root nominal names (including current-namespace
  definitions) while leaving root-namespace names unqualified, and formatting
  generic/array/delegate type arguments recursively with the same qualifier so
  imported/aliased/shadowed names and same-namespace generic type-argument
  shadowing stay valid; exceeding display depth/length returns Unknown, and
  formatting also fails to Unknown (omitting the suffix) when a root nominal
  matches active/original generic type or const parameters, when a root nominal
  would be emitted from a named namespace, or when a qualified path's first
  namespace segment matches a namespace alias. Parameter scopes are collected
  per function from actual current/original templates, owners, concrete
  method-template maps, and exact interface/impl methods, inherited by
  closures, and never from unrelated same-name global methods/templates;
  omitting cross-namespace private struct fields,
  rendering bool literals and unit variants without parentheses, and using
  `<type>` placeholders only for integer/`str` scalar leaves. Full-domain and
  union integer range columns (including binding/wildcard `Or` alternatives) are
  proven total; non-wildcard scalar columns not proven total and unsupported
  Error/Void/array/delegate/type-parameter columns return `Unknown` and omit
  the witness, and top-level scalar placeholders are suppressed from `E0423`.
  The existing depth/row/Or-pass/global work caps and malformed/arity rules are
  unchanged; cap exhaustion returns `Unknown` and keeps the old message without
  a witness. Guarded and `else` arms remain excluded, and no
  parser/AST/codegen/ownership/layout/ABI changes are made. Adds exact-message
  witness coverage to `pattern_match_unit` (nested enum/Or/struct/bool/scalar/
  generic/unit cases, scalar range full/union/partial cases, unsupported
  columns, cross-namespace qualification/private-field omission, imported/
  alias/local/type-parameter shadowing, same-namespace generic type-argument
  shadowing, struct/enum/impl/interface generic method templates, array
  type-argument names, root generic-shadow/alias-shadowed omission, closure
  generic-param inheritance, unrelated same-name interface-method non-suppression,
  deep nested depth-cap fallback, scalar `Or` wildcard alternatives,
  top-level scalar suppression, guarded exclusion, depth/row/work/Or-pass cap
  fallbacks, malformed safety) with no new cases/fixtures. Verified: build succeeded;
  `pattern_match_unit`/`payload_enum_unit`/`enum_match_unit`/
  `match_guard_unit` passed 4/4; focused Linux `--no-windows` filters `pattern`
  139/0, `payload` 110/0, and `match_guard` 53/0. Full `run_tests.py`, default
  CTest, and Windows runtime checks were not run here (conductor verifies).
  Inventory: 183 positive cases and 977 compile-fail fixtures. Native Windows
  execution remains unverified beyond Wine.
- Distinct nightly build/version identity (issue #13): `NIFE_BUILD_VERSION`
  (CMake cache or environment) accepts `<base>` or
  `<base>-nightly.<YYYYMMDD>`, defaulting to root `VERSION`/`0.9.0` so
  stable builds, artifact names, stable tags, `release.yml`, and tracked
  stable package metadata remain unchanged. It threads the display version to
  `nifec --version` and `nifeweb-pack --version`, derives nightly Linux
  tarball/source/AppImage names and top-level directories, Debian
  `0.9.0~nightly.YYYYMMDD-1`, RPM `0.9.0~nightly.YYYYMMDD-1`, Arch
  `0.9.0nightly.YYYYMMDD-1` package names/metadata, and Windows portable
  ZIP/SHA256 names and Wine version assertions. Nightly builders render
  ephemeral Debian changelog/RPM spec/Arch PKGBUILD files instead of mutating
  tracked metadata and skip AUR checksum updates/publication. `driver.cpp`
  keeps `.default` markers with the base version resolving libraries/natives
  for nightly toolchains, and `.github/workflows/nightly.yml` sets the derived
  identity for all build/test/publish jobs, finds renamed assets, prunes stale
  assets, and reports both base and nightly versions. CMake validates real
  calendar dates (leap-year aware) and passes resolved `${NIFE_VERSION}` to
  integration/version_identity/webframe tests via `--expected-version` so
  cache-only nightly builds and conflicting `NIFE_BUILD_VERSION` environment
  values cannot change expected binary versions; tests cover a pure-Python
  pacman `vercmp` oracle with next-day calendar rollover/future-date ordering
  derived from `--display-date` or nightly `--expected-version` (valid
  `99991231` boundary accepted, skipping later-day assertion while retaining
  prior-date/stable ordering checks), mocked-run
  Windows `verify_staging --version` assertions, and nightly Arch
  `--update-aur-checksum` no-mutation snapshots with skip logging. Adds `packaging/version_identity.py`,
  `tests/version_identity.py` (CTest `version_identity`), and docs. Verified:
  default Release build and `nifec 0.9.0`/`nifeweb-pack 0.9.0`; override
  cache-only build `-DNIFE_BUILD_VERSION=0.9.0-nightly.20261230` reports
  `nifec 0.9.0-nightly.20261230` and
  `nifeweb-pack 0.9.0-nightly.20261230`; invalid dates rejected by CMake;
  `tests/version_identity.py` passes against both builds (including
  conflicting env); CTest `version_identity`/`webframe_pack` pass on both
  builds and with conflicting env; focused `tests/webframe.py --mode pack`,
  `run_tests.py --filter option_result --no-windows` (25/0), and Python
  `py_compile` pass; workflow YAML parses with PyYAML. Limits: `integration`
  CTest timed out at 600 s locally; containerized RPM/Arch/Nix and Windows
  cross-builds were not executed locally; builder tests use isolated fake
  packaging/staging commands.
- Or-pattern alternative reachability: `isPatternUseful` now takes an explicit
  matched type and a recursive alternative walk checks `Or` alternatives at
  the top level and inside nested enum/struct patterns with enclosing context
  overrides (`isPatternUsefulWithOverrides`) plus sibling checks. Duplicate
  top-level alternatives, duplicate nested payload/field alternatives, and
  alternatives subsumed by preceding unguarded rows or earlier outer
  alternatives are diagnosed as `E0422` (using `Pattern::resolvedType` for
  nested alternatives); query totality collapse is skipped while context
  overrides are active so total enclosing patterns cannot hide nested choices;
  exact-location dedupe lets independent nested diagnostics survive a
  shallow-reported sibling, and unreachable enclosing patterns do not cascade.
  Alternatives under a guarded
  prior arm remain reachable; ranges/budget conservatism and malformed-pattern
  gates are unchanged; no codegen/ownership/layout/ABI/`E0423` changes. Adds
  three `E0422` fixtures (`pattern_or_duplicate_alternative.nife`,
  `pattern_or_nested_duplicate.nife`, `pattern_or_prior_subsumed.nife`) and
  extends `pattern_match_unit`. Verified: build succeeded; `pattern_match_unit`
  passed; focused Linux filters `pattern` 139/0, `payload` 110/0,
  `enum_pattern` 33/0, `match_guard` 53/0; full `run_tests.py --require-windows`
  passed 2343/0 with `windows_runtime=yes`; integrated re-review clean.
  Inventory: 183 positive cases and 977 compile-fail fixtures. Full default
  CTest was not run and native Windows execution remains unverified beyond
  Wine.
- Nested match pattern reachability: `checkMatchArms` now runs a conservative
  usefulness-matrix fallback for `E0422` in addition to the shallow coverage
  pass, using the same type-aware totality rules as nested exhaustiveness.
  Nested duplicate enum payloads, nested `Or` rows subsuming later rows,
  total struct patterns subsuming narrower rows, catch-alls after exhaustive
  nested coverage, and nested bool/integer/string literal duplicates are
  diagnosed (nested integer literal comparison uses the nested column width,
  so `i64`/`u64` values sharing low 32 bits do not collide). Only unguarded arms commit prior rows for later arms; guarded
  arms still check duplicates within themselves/against prior unguarded rows
  without covering later patterns. Scalar ranges and budget/depth/row-cap
  exhaustion stay conservative (never emit a false `E0422`), and malformed
  patterns/erroring `checkPattern` paths skip the fallback. Codegen, ownership,
  layout, ABI, and `E0423` diagnostics are unchanged. Adds three `E0422`
  fixtures (`pattern_nested_unreachable.nife`, `pattern_nested_or_unreachable.nife`,
  `pattern_nested_struct_unreachable.nife`), extends `pattern_match_unit`
  reachability coverage, and removes now-unreachable redundant `_`/total arms
  from `pattern_generics.nife`, `pattern_option_result.nife`,
  `pattern_or_alternatives.nife`, and `pattern_struct_patterns.nife` (all still
  exit 42). Verified: build succeeded; `pattern_match_unit` passed; focused
  Linux filters `pattern` 133/0, `payload` 110/0, `enum_pattern` 33/0, and
  `match_guard` 53/0; full `run_tests.py --require-windows` passed 2337/0 with
  `windows_runtime=yes`; integrated re-review clean. Inventory: 183 positive
  cases and 974 compile-fail fixtures. Full default CTest was not run and
  native Windows execution remains unverified beyond Wine.
- Precise nested match exhaustiveness: `checkMatchArms` adds a conservative
  constructor-matrix fallback after the shallow coverage pass, proving nested
  enum, struct, and `bool` patterns (including payload columns, omitted struct
  fields, nested `Or` alternatives, and multi-column product patterns) without
  weakening existing diagnostics. Guarded/`else` arms still do not cover,
  scalar columns require wildcard/binding rows, malformed arity patterns keep
  covering their variant, type-aware total patterns (bool `true | false`,
  finite enum `Or` coverage with total payloads, total struct patterns) and
  all-total rows short-circuit before branching, and a global matrix work
  budget plus recursion/row caps fail conservatively (deep 24-level and wide
  16-bool/7-level product regressions in `pattern_match_unit`). Codegen,
  ownership, layout, ABI, and `E0422` reachability are unchanged. Adds
  `tests/cases/nested_match_exhaustiveness.nife` (exit 42), extends
  `pattern_match_unit` coverage, and updates
  `tests/compile_fail/pattern_nested_nonexhaustive.nife` with a missing
  `Color.Blue` variant so it remains genuinely non-exhaustive (fixture count
  unchanged). Verified: build succeeded; `pattern_match_unit` passed; focused
  `--require-windows` filter `nested_match_exhaustiveness` passed 25/0 with
  `windows_runtime=yes`; direct Linux/Wine runs exited 42; full
  `run_tests.py --require-windows` passed 2331/0 with `windows_runtime=yes`.
  Full default CTest was not run and native Windows execution remains
  unverified beyond Wine.
- Mutable match pattern bindings: bindings may be prefixed with `mut` in
  positional/nested/typed payload patterns (`Variant(mut x)`,
  `Variant(Inner(mut x))`, `Variant(mut x: i32)`), scalar bindings (`mut x`,
  `mut x: T`), struct shorthand (`Point { mut X, Y }`), and struct colon form
  (`Point { X: mut x }`). Bindings remain by-value arm-local copies of the
  scrutinee/payload, so mutating a binding never mutates the scrutinee or
  original; mutable bindings allow assignment, compound assignment, `ref`
  borrows, and `ref` view creation under normal mutability rules, guards and
  bodies see mutations, and bindings do not escape the arm. Or-pattern and
  comma alternatives must agree on binding names, types, and mutability
  (`E0441`); duplicates remain `E0430`, immutable bindings still reject
  assignment/`ref` (`E0320`/`E0362`), and `in`/`ref` bindings, `mut _`, and
  `mut` before non-binding paths/structs remain `E0431`. `Pattern` and
  `PatternBinding` carry `isMutable` metadata cloned through generic
  pattern/guard clones; ownership, target layout, codegen, and ABI are
  unchanged. Adds
  `tests/cases/mutable_pattern_bindings.nife` (exit 42), extends
  `pattern_match_unit` and `payload_enum_unit`, adds
  `tests/compile_fail/pattern_alternative_mut_mismatch.nife` (`E0441`),
  `tests/compile_fail/memory_view_e0605_mut_binding_owner_mutation.nife`
  (`E0605`) for view conflicts, and repurposes
  `tests/compile_fail/enum_pattern_modified.nife` to `mut _` `E0431`;
  182 positive cases and 971 compile-fail fixtures at that change (183 positive cases after nested exhaustiveness). Verified: build
  succeeded; focused units
  `enum_match_unit`/`payload_enum_unit`/`pattern_match_unit`/`generics_unit`/
  `match_guard_unit` passed 5/5; filters `pattern` 137/0, `enum_pattern`
  33/0, and `mutable_pattern` 25/0 with `windows_runtime=yes`; direct Linux
  and Wine runs exited 42; full `run_tests.py --require-windows` passed
  2329/0 with `windows_runtime=yes`. Full default CTest was not run, and
  native Windows execution remains unverified beyond Wine.
- Generic delegate declarations: `delegate` templates accept ordinary unbounded
  type parameters (`public delegate R Transform<T, R>(T value);`, void-returning
  `Visit<T>` forms) and concrete type positions instantiate them with explicit
  concrete arguments (`Transform<i32, str>`). Each used `(template, argument
  tuple)` clones lazily and caches into an ordinary 16-byte Copy concrete delegate
  (same instance reused; distinct tuples/templates distinct; unused templates and
  instances emit no clones or symbols), with no runtime, ABI, ownership, or codegen
  changes. Concrete instances work in locals/mutable slots/reassignment,
  by-value/`in` parameters, returns, struct fields (including generic structs),
  functions/methods (including generic owner+own and const-generic contexts),
  interface/impl signatures/clones/contracts, expected-type function
  references/literals/closures, nested concrete generic-delegate parameter/return
  types, calls, ternaries, and assignments. Symbolic delegate placeholders
  participate in generic/interface signatures with alpha-aware contract
  equality/unification, generic method own-parameter inference from concrete
  generic delegate arguments, concrete expected-type substitution for non-generic
  override inferred calls (bare function references/literals work; mismatched
  callback signatures `E0701`, other value mismatches `E0310`), same-tuple
  recursive instantiation reuse, and growing recursion `E0506`. Thunks are cached
  per `(target, concrete delegate id)` and internal link names include a
  collision-free delegate mangle (stable `Gg...` template+arguments, legacy
  `G<id>:` for non-generic delegates, defensive `Gp...` placeholders); literals
  remain unique and reachability-only, and shared exports expose only the plain
  wrapper. Limits: explicit arguments only and all-or-nothing (`E0502`), ordinary
  unbounded parameters only (const/bounds `E0700`), const arguments `E0901`,
  invalid arguments `E0503`/`E0704`, unknown arguments `E0205`; delegate values
  remain rejected as generic type arguments (`E0704`, including nested generic
  delegates), array elements, enum payloads, views, constants, `ref` parameters,
  and C ABI/export/extern signatures (`E0704`); instantiated signatures that
  substitute to an unsupported delegate value type (for example an array) report
  `E0700`. Delegate types have no methods, variadics, defaults, or overloads, no
  default type-argument inference in type positions, and delegate declarations
  cannot be exported or extern. Adds four exit-42 positive cases `generic_delegates.nife`,
  `generic_delegates_generics.nife`, `generic_delegates_interfaces.nife`, and
  `generic_delegates_closures.nife`; 42 `generic_delegate_*` compile-fail fixtures;
  removes now-valid `delegate_generic.nife` (keeping `delegate_generic_arg.nife` for
  `E0704`); and extends `delegate_unit`, `generics_unit`, `generic_method_unit`,
  and `interface_unit` coverage (parser/AST/cache/recursion, placeholders/contracts/
  inference, 16-byte Copy ABI and generic struct fields, Linux+Windows thunk/literal
  symbol uniqueness, shared-export isolation, and multi-file privacy/import/
  ambiguity). Verified so far: build succeeded, focused unit tests `delegate_unit`/
  `generics_unit`/`generic_method_unit`/`interface_unit`/`closure_unit` passed 5/5,
  filters `generic_delegate` 115/0, `delegate` 183/0, `generic` 645/0, `closure`
  105/0, and `interface` 329/0 all with `windows_runtime=yes`, and all four positive
  cases exited 42 on Linux and Wine. Full `run_tests.py --require-windows` passed
  2323/0 with `windows_runtime=yes`; the integrated review bug was fixed in
  `7bd6e88` with focused follow-up review clean. Full default CTest was not run,
  and native Windows execution remains unverified. Current inventory: 183
  positive cases and 977 compile-fail fixtures (42 `generic_delegate_*`).
- `Option` and `Result` callback methods: `lib/Option.nife` and `lib/Result.nife`
  export public generic delegate templates `Option.Mapper<T, U>` and
  `Result.Mapper<T, U>` (`public delegate U Mapper<T, U>(T value);`).
  `Option<T>` adds `Map<U>(Mapper<T, U> f) -> Option<U>` and
  `AndThen<U>(Mapper<T, Option<U>> f) -> Option<U>`; `Result<T, E>` adds
  `Map<U>(Mapper<T, U> f) -> Result<U, E>`,
  `MapErr<F>(Mapper<E, F> f) -> Result<T, F>`, and
  `AndThen<U>(Mapper<T, Result<U, E>> f) -> Result<U, E>`. Callbacks are
  by-value delegate parameters: plain function references and non-capturing
  literals work, capturing closures hit the existing `E0713` by-value rule, and
  the method's own type parameter is explicit with turbofish or inferred from a
  typed delegate variable. `Map`/`AndThen` invoke the callback once for
  `Some`/`Ok` and skip it for `None`/`Err`; `MapErr` invokes once for `Err` and
  skips `Ok`. Nested `Option`/`Result` payloads, qualified
  `Option.Option`/`Result.Result` paths, and local `Option`/`Result` shadowing
  are preserved. This is a library-only change on `feat/option-result-callbacks`
  (`54bb2af`): no compiler source, layout, ABI, codegen, runtime, or diagnostic
  changes beyond the generic delegates already landed. Updates
  `tests/cases/option_result_lib.nife` and `tests/libraries/core.nife`. Verified
  so far: build succeeded; the positive case exited 42 on Linux and under Wine
  for `windows-x64`; `python3 tests/run_tests.py --nifec build/nifec --filter
  option_result --require-windows` passed 27/0 with `windows_runtime=yes`;
  `python3 tests/libraries.py --nifec build/nifec --no-windows` passed 48
  libraries/10 groups; `libraries.py --require-windows` passed both Linux and
  Windows/Wine; and full `run_tests.py --require-windows` passed 2323/0 with
  `windows_runtime=yes`. Full default CTest was not run; native Windows
  execution remains unverified beyond Wine.

### Fixed

- Non-generic positional struct construction now enforces field privacy:
  constructing a struct with any private field from another namespace reports
  `E0329` (`cannot initialize private field '<name>'`) for the first private
  field in declaration order, matching the existing generic constructor path;
  same-namespace construction and foreign all-public structs remain valid.
  Privacy uses the existing exact namespace rule, returns before arity/argument
  checks without cascading diagnostics, and leaves generic construction,
  field access, layout, ABI, codegen, and ownership unchanged. Foreign
  `Helpers.Pair` construction in `tests/apps/structs_multi.nife` now uses the
  existing public `MakePair`/`Helpers.MakePair` helpers, the E0329 field-access
  application check obtains a value via `Helpers.MakePair`, and a separate
  constructor-only E0329 check covers `Helpers.Pair`. Extends
  `tests/unit/struct_layout_tests.cpp` with multi-file foreign private-field
  construction (E0329 exact message and single diagnostic), no-cascade arity
  case, same-namespace and all-public acceptance, and generic constructor
  parity; updates `plans/arrays-containers.md`, `README.md`, `lib/README.md`,
  `tests/README.md`, `plans/struct-constructor-privacy.md`, and
  `plans/README.md`. Inventory remains 184 positive cases and 986 compile-fail
  fixtures. Verified: Release configure/build succeeded;
  `ctest --test-dir build --output-on-failure -R '^(struct_layout|method_unit)$'`
  passed 2/2; `python3 tests/run_tests.py --nifec build/nifec --filter struct
  --require-windows` passed 253/0 (`windows_runtime=yes`);
  `python3 tests/run_tests.py --nifec build/nifec --filter private
  --require-windows` passed 27/0 (`windows_runtime=yes`); and
  `python3 tests/applications.py --nifec build/nifec --require-windows` passed
  Linux and Windows/Wine. Full suite and full default CTest remain for the
  conductor.
- `Collision` predicates now reject nonfinite inputs: `Circles`, `Boxes`,
  `CircleBox`, `RayBox`, and `SweepBox` guard every scalar argument with an
  exponent-bit `F32` finiteness check before any arithmetic, returning `false`
  for NaN and positive/negative infinity and leaving `ref time` unchanged on
  failure. Finite behavior, including negative sizes/radii and zero-length
  rays, is unchanged; overflow from finite inputs is not reclassified, and
  `SweepBox` routes already-guarded finite inputs through a private
  unchecked `RayBoxCore` so overflowing derived bounds keep prior behavior.
  Extends `tests/libraries/geometry.nife` with NaN and `±Inf` cases in every
  scalar position of all five predicates, sentinel checks for unchanged
  `RayBox`/`SweepBox` time, and a finite-overflow `SweepBox` regression, and
  updates `lib/README.md`, `tests/README.md`, `plans/collision-nonfinite.md`,
  and `plans/README.md`. Inventory remains 184 positive cases and 986
  compile-fail fixtures. Verified: Release configure and build succeeded;
  direct Linux and Wine runs of `tests/libraries/geometry.nife` exited 0;
  `python3 tests/libraries.py --nifec build/nifec --require-windows` passed 48
  libraries and 10 groups on Linux and Windows/Wine. Full `run_tests.py`, full
  default CTest, and native Windows execution remain for the conductor; Windows
  checks ran under Wine.
- `Math.Sin` now preserves signed zero: `Sin(+0.0)` returns `+0.0` and
  `Sin(-0.0)` returns `-0.0` by returning `radians` unchanged when
  `radians == 0.0` before the negative-angle branch; `NaN`, infinities, and
  other finite angles keep their existing paths. `Vulkan.Sin` inherits the
  fix through its `f64` delegation. Adds bit checks for both signs in
  `tests/libraries/math.nife` and `tests/cases/vulkan_math.nife`, and updates
  `lib/README.md`, `tests/README.md`, `plans/math-sin-signed-zero.md`, and
  `plans/README.md`. Inventory remains 184 positive cases and 986 compile-fail
  fixtures. Verified: Release configure/build succeeded;
  `python3 tests/libraries.py --nifec build/nifec --require-windows` passed 48
  libraries and 10 groups on Linux and Windows/Wine;
  `python3 tests/run_tests.py --nifec build/nifec --filter vulkan_math
  --require-windows` passed 25/0 with `windows_runtime=yes`; and `python3
  tests/run_tests.py --nifec build/nifec --filter math --require-windows`
  passed 27/0 with `windows_runtime=yes`. Full `run_tests.py`, full default
  CTest, and native Windows remain for the conductor; Windows checks ran under
  Wine.
- `Vulkan` scalar math helpers `Sqrt`, `Sin`, and `Cos` now delegate to
  `Math` (`f64` results cast to `f32`), and `Vulkan` declares its `Math`
  library dependency in `lib/catalog.json`. `Sqrt` now returns near-correct
  roots for tiny inputs (`1e-12`, `1e-30`), preserves `+Inf`, and returns NaN
  for negative/NaN inputs; `Sin`/`Cos` return NaN for nonfinite/NaN angles and
  handle huge finite angles without iterative range-reduction loops. Public
  signatures and `Radians` are unchanged; no compiler/codegen changes. Adds
  `tests/cases/vulkan_math.nife` (exit 42) using only `std` and `Vulkan`
  (verifying transitive `Math` loading) and updates `lib/README.md`,
  `tests/README.md`, `plans/vulkan-math-helpers.md`, and `plans/README.md`.
  Inventory: 184 positive cases and 986 compile-fail fixtures. Verified:
  Release configure/build succeeded; direct Linux and Wine runs of
  `tests/cases/vulkan_math.nife` exited 42;
  `python3 tests/run_tests.py --nifec build/nifec --filter vulkan_math
  --require-windows` passed 25/0 with `windows_runtime=yes`;
  `python3 tests/libraries.py --nifec build/nifec --require-windows` passed
  48 libraries and 10 groups on Linux and Windows/Wine; `python3
  tests/vulkan.py --help` passed and `examples/vulkan_scene.nife` compiled for
  both targets. Full `run_tests.py`, full default CTest, and live Vulkan
  runtime checks remain for the conductor; native Windows execution remains
  unverified beyond Wine.
- Non-void `do`-`while` return analysis now rejects bodies that can `break` or
  `continue` before a reachable `return` instead of accepting them and falling
  through with stale register data. `alwaysReturns` now computes reachable
  `fallthrough`/`returns`/`breaks`/`continues` outcomes: blocks stop after a
  reachable `return`/`break`/`continue`, nested loops consume their own
  `break`/`continue`, and `if`/exhaustive `match` arms join outcomes.
  `do`-`while` requires every body path to return without breaking or
  continuing; a trailing return after the loop still satisfies `E0340`.
  Conservative `while`/`for` behavior is unchanged (loops do not prove
  returning or termination). Parser, ownership, codegen, ABI, and the `E0340`
  message/location are unchanged. Adds
  `do_while_break_missing_return.nife`,
  `do_while_continue_missing_return.nife`, and
  `do_while_nested_break_missing_return.nife` (`E0340`), extends
  `tests/cases/do_while.nife` (exit 42) with generic/method returning bodies,
  and extends `enum_match_tests.cpp` with do-while/block/nested-loop/match/
  while/for/generic/method return-analysis cases. Updates `tests/README.md`,
  `lib/README.md`, and `plans/do-while-loops.md`. Inventory: 183 positive cases
  and 986 compile-fail fixtures (21 `pattern_*`, 7 `do_while_*`). Verified:
  Release configure/build succeeded; `enum_match_unit`/`payload_enum_unit`/
  `match_guard_unit` passed 3/3; `python3 tests/run_tests.py --nifec build/nifec
  --filter do_while --require-windows` passed 39/0 (`windows_runtime=yes`),
  `--filter return --require-windows` passed 127/0 (`windows_runtime=yes`), and
  `--filter pattern --no-windows` passed 143/0 (`windows_runtime=no`,
  `windows_skipped=10`). Full suite and native Windows execution remain for the
  conductor.
- Driver library-root loading no longer skips an existing `<Name>.nife` when an input
  declares only a subnamespace under that root (`namespace Foo.Client;` with `using Foo;`,
  including explicit `--lib Foo` without a `using` directive and multi-file inputs). The
  covered-by-provided-namespace skip now applies only when no matching library file exists
  in the resolved `--lib-dir` or default library directory, preserving whole-namespace
  imports without a library file (`namespace A.B;` with `using A.B;`), explicit covered
  roots with missing files, selective and alias forms, transitive/cyclic loading, exact
  provided-root precedence, and missing-library diagnostics. Extends
  `tests/library_driver.py` with temp-library regressions for auto-load, explicit `--lib`
  without `using`, explicit covered-namespace missing-file skip, multi-file, selective,
  alias, whole-namespace fallback, and Windows target compile coverage; updates
  `tests/README.md`, `README.md`, `lib/README.md`, and `plans/driver-library-prefix.md`.
  Verified: Release configure/build succeeded; `python3 tests/library_driver.py --nifec
  build/nifec` passed; `ctest --test-dir build -R imports_unit` passed 1/1;
  `python3 tests/run_tests.py --nifec build/nifec --filter import --no-windows` passed
  51/0 (`windows_skipped=2`); `python3 tests/applications.py --nifec build/nifec
  --no-windows` passed Linux and Windows compile checks. Full suite and native Windows
  execution remain for the conductor.
- `Path.ExtensionStart` no longer treats later leading dots in multi-dot
  filenames as extensions: a filename is extensionless when no non-dot byte
  precedes its final dot, so `..a`, `...a`, `dir/..a`, and `C:/dir/..a` return
  `-1`, matching `.env`. Existing behavior is preserved for `a.b`, `.a.b`
  (`2`), `..a.b` (`3`), trailing-dot paths, hidden directories, drive/root
  paths, and mixed `/`/`\` separators; no compiler or runtime changes. Extends
  `tests/libraries/text.nife` with leading-dot and `.library` regressions and
  documents the rule in `lib/README.md` and `tests/README.md`. Verified:
  Release configure/build succeeded; direct Linux and Wine runs of
  `tests/libraries/text.nife` exited 0; `python3 tests/libraries.py --nifec
  build/nifec --require-windows` passed 48 libraries/10 groups on both targets.
  Full test suite remains for the conductor.
- Compound assignment on non-numeric struct, payload-enum, and scalar-enum
  fields without a matching user operator now reports `E0323` instead of
  silently skipping codegen for aggregates or performing integer arithmetic on
  scalar-enum fields, and does so consistently whether or not unrelated user
  operators are declared. `tryUserCompoundAssign` now always performs
  Copy/pure-field-path validation and exact operator lookup before the field
  fallback diagnosis, preserving `E0481` for Move values/impure field chains
  and `E0310` for result mismatches while keeping valid numeric compound
  assignment and matching Copy user operators on locals/fields unchanged;
  defensive codegen guards reject unreachable aggregate/non-numeric compound
  places. Adds `compound_field_struct.nife`, `compound_field_enum.nife`,
  `compound_field_payload.nife`, and `compound_field_unrelated_operator.nife`
  (`E0323`), extends `operator_compound.nife` (exit 42) with scalar-enum and
  payload-enum field operator cases, and extends `operator_unit`/`array_unit`;
  updates `lib/README.md`, `README.md`, `tests/README.md`,
  `plans/compound-field-diagnostics.md`, and `plans/README.md`. Inventory:
  183 positive cases and 983 compile-fail fixtures. Verified:
  `cmake -S . -B build -DCMAKE_BUILD_TYPE=Release && cmake --build build --parallel 8`
  succeeded; `ctest --test-dir build --output-on-failure -R '^(operator_unit|array_unit)$'`
  passed 2/2; `python3 tests/run_tests.py --nifec build/nifec --filter operator --require-windows`
  passed 117/0 (`windows_runtime=yes`), `--filter array --require-windows`
  passed 121/0 (`windows_runtime=yes`), and `--filter compound --require-windows`
  passed 61/0 (`windows_runtime=yes`). Full suite/default CTest left to the
  conductor; native Windows execution remains unverified beyond Wine.
- Nested integer literal/range/`Or` patterns in payload enum fields, struct
  fields, multi-column payloads/fields, and remaining columns now use bounded
  interval-union product coverage in the nested reachability usefulness matrix.
  Reusing `scalarIntervalFor` signed/unsigned 32/64-bit ordering keys, the
  query interval is partitioned at clipped earlier-row boundaries into at most
  256 cells under the existing work cap, and each cell recurses over all
  remaining columns with the earlier unguarded rows covering that scalar cell.
  A nested query is `E0422` only when every cell/remaining-column combination
  is covered by the union of earlier reachable rows (for example
  `E.A(1..=5)` then `E.A(2)`/`E.A(2..=4)`, adjacent earlier ranges jointly
  covering a query, `Pair { X: 1..=5, Y: 1..=5 }` product coverage, or both
  bool cells of a mixed integer/bool product). Partial overlaps remain
  reachable, prior wildcard/binding/`Or` rows and nested `Or` query
  alternatives participate, guarded arms do not commit coverage, and existing
  messages/locations/order/dedupe are preserved. Query wildcard/binding
  integer fields also use full-domain interval coverage, so total nested
  full-domain range/grid queries after full partitions and total nested bool
  `Or` queries collapsed to wildcards by total-query pruning report one root
  `E0422` instead of staying conservative or emitting per-alternative bool `Or`
  errors. Each partition cell charges the full `scalarRows` scan to the
  usefulness work budget, so the work-cap fallback stays conservative on large
  row/cell products. Valid empty open-start exclusive-min ranges stay
  conservative/non-diagnosed (prior empty rows add no coverage; empty query
  ranges return useful, preserving positive empty-row semantics); malformed,
  both-open, overflow, unsupported, cell-cap, and work-cap cases fall back to
  useful without false `E0422`. The nested exhaustiveness solver/witness,
  parser/AST, codegen, ownership, layout, and ABI are unchanged. Extends
  `pattern_match_unit` (including total nested range/grid and bool-`Or` root
  regressions plus a work-cap fallback regression) and
  `tests/cases/nested_match_exhaustiveness.nife` (exit 42 runtime partial
  overlap/guard/product/`Or` precedence), adds
  `pattern_nested_range_unreachable.nife` and
  `pattern_nested_range_literal_unreachable.nife` (`E0422`), and updates
  inventory to 183 positive cases and 979 compile-fail fixtures (21
  `pattern_*`). Docs updated in `lib/README.md`, `README.md`,
  `tests/README.md`, `plans/range-pattern-reachability.md`,
  `plans/nested-pattern-reachability.md`, and `plans/README.md`. Verified:
  Release configure/build succeeded; focused units
  `pattern_match_unit`/`payload_enum_unit`/`enum_match_unit`/
  `match_guard_unit` passed 4/4; `run_tests.py --nifec build/nifec` filters
  `range_pattern --require-windows` passed 59/0 (`windows_runtime=yes`),
  `pattern --require-windows` passed 153/0 (`windows_runtime=yes`),
  `payload --no-windows` passed 110/0 (3 Windows skipped), `match_guard
  --no-windows` passed 53/0 (2 Windows skipped), and
  `nested_match_exhaustiveness --require-windows` passed 25/0
  (`windows_runtime=yes`). Full suite/default CTest left to the conductor.
- Top-level integer range-pattern reachability now uses interval-union
  coverage instead of treating any overlap as unreachable or only a single
  full-domain span as catch-all. A reachable range/literal fully covered by
  the union of earlier reachable ranges/literals (including multiple intervals
  and top-level `Or` alternatives) still reports `E0422`; a partially
  overlapping range is accepted and contributes its uncovered values
  (`..=5` followed by `3..`, `2` followed by `1..=3`, `0..=1 | 1..=2`).
  Signed/unsigned 32/64-bit ordering keys and open-ended/empty open-start
  exclusive-minimum range semantics (`u32 ..0`, `i32 ..MIN` match no values and
  contribute no coverage) match the scalar partition rules; guarded arms do
  not commit coverage; and a range union covering the full ordered domain
  (`..=5` plus `6..`, or `..=5 | 6..`) now acts as catch-all so later
  wildcard/binding patterns, `_`/`else` arms, and fully covered literals/ranges
  report `E0422` with existing messages/locations/order. Nested range
  reachability, bool/string scalar handling, codegen, ownership, layout, and
  ABI are unchanged. Repurposes `range_pattern_overlap_literal.nife` and
  `range_pattern_open_end_overlap.nife` to fully covered pairs, extends
  `tests/cases/range_patterns.nife` (partial-overlap precedence and
  full-split runtime paths) and `pattern_match_unit` (partial acceptance,
  full-coverage `E0422`, full-split catch-all, signed/unsigned min/max,
  empty/open rows, guards, Or/shared-arm state, exact messages/count/order,
  nested conservatism), and keeps inventory at 183 positive cases and 977
  compile-fail fixtures. Docs updated in `lib/README.md`, `README.md`,
  `tests/README.md`, `plans/range-pattern-reachability.md`, and
  `plans/README.md`. Verified: Release configure/build succeeded; focused
  units `pattern_match_unit`/`payload_enum_unit`/`enum_match_unit`/
  `match_guard_unit` passed 4/4; `run_tests.py --nifec build/nifec` filters
  `range_pattern --require-windows` passed 59/0 (`windows_runtime=yes`),
  `pattern --require-windows` passed 149/0, `payload --no-windows` passed
  110/0 (3 Windows skipped), and `match_guard --no-windows` passed 53/0
  (2 Windows skipped). Full suite/default CTest left to the conductor.

### Changed

- Windows release and nightly workflows no longer build, test, upload, or
  publish the legacy `NifeInstaller.exe`; they build the portable
  `nife-<VERSION>-windows-x64.zip` and `.sha256` directly from current worktree
  outputs with `packaging/windows/build_portable.py`. `NifeInstallationManager`
  in the separate `nife-installation-manager` repository handles interactive
  installs and component management. `packaging/windows/build_installer.py`,
  `packaging/windows/installer.cpp`, and `tests/windows_installer.py` remain as
  local legacy tooling for reproducing and migrating old release catalogs.
- Integer range-pattern reachability now follows interval-union semantics:
  overlapping reachable ranges/literals are accepted with source-order
  precedence instead of being rejected on any overlap, while exhaustive splits
  such as `..=5` plus `6..` are catch-all and make later `_`/binding/`else`
  arms unreachable. Language docs and fixtures reflect the new rule; nested
  range reachability was initially conservative and is now exact for nested
  integer literal/range/`Or` queries under the bounded product-coverage fix
  above.

## [0.9.0] - 2026-12-30

### Added

- Index-level local views: non-escaping `in`/`ref` view declarations now
  accept fixed-array element and mixed member/index chains rooted at named
  places (`in [i32; 2] row = rows[i];`, nested `grid[i]`, `rows[0].Inner`,
  `row.Items[0]`, `this.Grid[i]`, source-view bases `viewArray[i]`, concrete
  generic element arrays, and `[buffer; N]` element views such as
  `in buffer b = pair[i];`; buffer repetition literals remain `E0703`).
  Views still borrow the canonical root owner with flat root-scoped loans, so
  owner or sibling-element mutation and conflicting calls report `E0605`,
  owner move/drop/reassign reports `E0603`, and existing NLL, source
  reborrow, moved-state, escape, and owned-use rules apply unchanged. Sema
  adds a member/index chain root helper and ownership a matching helper:
  array elements and mixed chains are named-place lvalues with final-type `E0310`,
  immediate-root `ref` mutability `E0362`, temporary/rvalue root `E0607`,
  captured root `E0712`, and canonical source-view `ownerSlot`/invalid-source
  propagation; scalar array element views report `E0606`; buffer/string byte
  indexing (`data[0]`) and `str` views remain `E0609`; Move-array indexing
  keeps `E0702`. Index operands are checked once and analyzed left-to-right
  before the root `ViewUse`/`OwnerAccess` and `ViewDecl`; at declaration the
  index is evaluated once and bounds-checked once with the existing array
  oracle (status `101`, exact stderr `array index out of bounds\n`), and later
  index changes do not retarget the view. No codegen, runtime, allocator, or
  ABI change was required (the existing lvalue-index and non-`Var` buffer
  handle paths were audited with no diff). Adds
  `tests/cases/index_views.nife` (exit 42 on Linux and Wine), extends
  view/array unit coverage, adds 11 `memory_view_*` fixtures, and deletes the
  now-valid `array_view_element.nife` and
  `memory_view_e0609_field_index.nife`; 82 `memory_view_*`, 4 `array_view_*`,
  15 `owned_*`, and 177 positive cases current. Verified so far: build
  succeeded, `view_unit`/`ownership_unit`/`array_unit`/`owned_field_unit`/
  `generics_unit` passed, filters `index_views` 25/0, `memory_view` 199/0,
  `array_view` 33/0, `ownership` 67/0, `field_views` 25/0, and
  `generic_views` 25/0 all with `windows_runtime=yes`, direct Linux+Wine
  positive exit 42, and the declaration-time out-of-range probe exited 101
  with exact stderr `array index out of bounds\n` on both targets.
- Concrete generic-derived local views: non-escaping `in`/`ref` views now
  accept concrete generic-derived struct instances and arrays under the
  existing view rules, including `Box<i32>`/`Box<i64>`, non-generic wrappers
  containing generic instances, arrays of generic structs, const-generic
  struct instances and array fields, field views through concrete generic
  owners and generic fields, view aliases and field-of-alias chains, generic
  function clones instantiated with concrete generic arguments, `in`/`ref`
  `this` views in concrete generic and const-generic struct method clones, and
  generic Move structs with `buffer` fields. Canonical root-owner loans, NLL,
  modes/mutability, flat field loans, and existing diagnostics
  (`E0310`/`E0362`/`E0607`/`E0604`/`E0608`/`E0603`/`E0605`/`E0712`, etc.)
  apply unchanged; generic-derived layouts complete before body checking and
  checked bodies retain no symbolic type parameters, with no codegen,
  ownership, runtime, or ABI changes. Only the view-local
  `containsGenericDerived` gates were removed; the helper remains for C ABI
  `E0507`, which still rejects generic-derived export/extern/shared
  signatures. Generic enum views remain `E0606` (not `E0609`), `str` views
  remain `E0609`, scalar array element views remain `E0606`, and unresolved
  type parameters remain `E0606`; array-element and mixed index chains are
  now covered by the index-level local views entry above.
  Adds `tests/cases/generic_views.nife` (exit 42 on Linux and Wine), extends
  `view_unit`/`array_unit` coverage (including two `E0310` mismatch rewrites
  and a recursive layout `E0506` probe), and deletes the obsolete `E0609`
  fixtures `memory_view_e0609_generic_struct.nife`,
  `memory_view_e0609_field_generic_owner.nife`,
  `memory_view_e0609_field_generic_field.nife`, and `array_view_generic.nife`;
  72 `memory_view_*`, 5 `array_view_*`, and 15 `owned_*` fixtures current at
  that milestone.
  Verified so far: build succeeded, `view_unit`/`array_unit`/`generics_unit`
  passed, filters `generic_views` 25/0, `memory_view` 179/0, and `array_view`
  35/0 all with `windows_runtime=yes`, and direct Linux+Wine positive exit 42.
- Field-level local views: `in`/`ref` view declarations accept member-only
  field chains rooted at named places (locals, owned/borrowed parameters and
  `this`, match bindings, and source views), including nested chains
  (`holder.Inner.Deep`), `this.Inner`, and `holderView.Inner`. Supported field
  types are concrete structs (including concrete generic-derived structs),
  concrete fixed arrays, and `buffer` fields; buffer field views load the
  existing non-owning 8-byte handle from
  the field address and neither own nor extend the allocation, with mutation
  visibility both ways through `ref` views and the owner. Field views resolve
  to the canonical root owner slot (through source views) and use flat,
  conservative root-scoped loans: mutating any owner field or conflicting call
  borrow while a field view is live reports `E0605`, owner move/drop/reassign
  reports `E0603`, and existing moved-state (`E0373`/`E0600`), same-call
  (`E0363`), escape (`E0604`), owned-use (`E0608`), immutable-binding
  (`E0602`/`E0601`), and NLL/source-reborrow rules apply unchanged. At that
  milestone existing diagnostics were reused (`E0607` for temporary member
  roots, `E0606` for scalar/enum/void fields, `E0310` for mismatches,
  `E0362` for immutable `ref` roots, `E0712` for captured roots; `E0609`
  then covered `str` views and other still-unsupported forms). Array-element
  and mixed index chains are now covered by the index-level local views entry
  above, while buffer byte-index and `str` views remain `E0609` and scalar
  array element views report `E0606`. There are no runtime, allocator, ABI,
  parser, or diagnostic changes. Adds `tests/cases/field_views.nife` (exit 42
  on Linux and Wine), extends
  view/array unit coverage, adds 18 `memory_view_*` fixtures, and removes the
  old field-view rejection fixtures (`memory_view_e0609_field.nife`,
  `owned_field_view.nife`, `array_view_field.nife`); 72 `memory_view_*`,
  5 `array_view_*`, and 15 `owned_*` fixtures current at that milestone after
  the generic-derived view cleanup above. Verified at that milestone: build,
  `view_unit`/`ownership_unit`/`array_unit`/`owned_field_unit` 4/4, filters
  `field_views` 25/0, `memory_view` 185/0, `array_view` 37/0, `owned_field`
  23/0, `ownership` 67/0, and `view_aliases` 25/0 all `windows_runtime=yes`,
  and direct Linux+Wine positive exit 42.
- Copy delegate conditional expressions: `cond ? a : b` now selects between
  matching Copy delegate values (locals, top-level function references, and
  function literals), evaluating the condition once and only the selected
  branch. Capturing closure branches preserve frame-environment escape flags
  (`E0711` still rejects escaping closures). `E0337` is retired
  (`delegate_ternary.nife`, `closure_ternary_escape.nife` fixture,
  `delegate_tests.cpp`, docs/plan).
- Interface required/default methods and impl methods may declare their own
  type parameters with optional interface bounds (`U F<U: Named>`,
  `T Mix<U: A + B>`). Own parameters validate `E0501` duplicates/builtins/
  owner/receiver/method shadowing and `E0225`/`E0226`/`E0900` bounds/const
  kinds (generic interfaces/impl headers remain `E0234`, interface type
  arguments `E0502`). Interface/impl signatures resolve symbolically and
  contracts compare receiver mutability, arity, modes, alpha-normalized
  parameter/return types, own parameter count/kind, and bounds compatibility
  (impl bounds no stricter than interface; `E0229`), with a unifying
  per-own-param substitution rule for non-generic impl overrides of generic
  defaults (repeated/nested occurrences must agree, mapped type arguments
  must be valid and satisfy interface bounds, and explicit/inferred calls
  must match the stored substitution; `E0229`/`E0310`). Generic interface
  defaults synthesize lazily per call/argument tuple with interface
  namespace/usings, synthetic `Self`/default-self rules, concrete receiver
  metadata, and override suppression; calls work through dot, bound
  provenance, default-self, and `Interface.Method::<...>` UFCS with explicit
  or inferred arguments (`E0502`–`E0506`, `E0230`). Specializations use
  `InterfaceMethod` recursion/cache/pending identity and `$tr...$mg` internal
  link names, remain reachability-only internal methods, and add no
  layout/ABI/codegen changes (`tests/cases/interface_generic_methods.nife`,
  extended `interface_unit`/`generic_method_unit`, 50 new
  `interface_generic_*`/`impl_generic_*` fixtures, docs/plan).
- Interface required/default methods and impl methods accept own `const N: i32`
  parameters alongside own type parameters, unused or in signatures
  (`[i32; N]`, `Buf<N>`, nested/generic arguments, const expressions), bodies,
  defaults, and returns. Interface/impl const signatures defer symbolically at
  declaration (`ConstParam`/`ConstExpr`/`arrayLengthExpr` plus pending flags)
  and resolve after concrete substitution/instantiation before layout/codegen;
  closed expressions still evaluate eagerly in the declaration
  namespace/usings, and no layout/ABI/codegen paths change. Explicit
  `.Method::<...>` const arguments follow `E0502` arity and `E0901`
  kind/nonconstant/expression/range rules; value-argument inference reuses
  direct `[T; N]`/nested `Buf<N>` binding with `E0902`/`E0903`; const params
  remain `i32`-only with no bounds/defaults/variadic lists. Generic-over-generic
  contracts compare alpha-renamed own parameters and structural expression
  shape (closed arguments by value; no algebraic normalization or
  commutativity; mismatches `E0229`). Non-generic overrides of const-generic
  defaults map direct const parameters through const arguments or direct
  `[T; N]` array lengths in params/return, require repeated occurrences to
  agree and mapped values to be valid `i32`, and reject non-invertible,
  unmapped, conflicting, or invalid mappings with `E0229`; stored mappings
  validate explicit/inferred calls (`E0310`), while non-generic overrides of
  generic required methods and generic overrides of non-generic defaults
  remain `E0229`. Parenthesized direct const parameters `(N)` are treated as
  the direct parameter for inference/pattern binding and alpha-aware contract
  comparison (`Buf<N>` matches `Buf<(M)>`; non-direct forms still mismatch
  `E0229`); concrete generic struct fields and enum payloads clear enclosing
  symbolic method type/const context so same-named global/namespace constants
  resolve numerically; explicit raw-identifier const arguments resolve the
  nearest visible lexical local binding (a `const i32` local shadows a global
  and is used; a non-`i32` local `const` or a nonconstant local
  variable/parameter/view reports `E0901` rather than falling back to a
  global), while qualified names use global lookup and declaration-time
  template expressions keep declaration-only lookup; nested local `const i32`
  and qualified global names still resolve under a nonconstant shadow; and
  value bindings (parameters, locals/consts/views, loop initializers, match
  bindings, closure parameters) lexically shadow an own const parameter in
  cloned value expressions without leaking out of scope while type positions
  still substitute it. `E0508` is retired with no emitters or fixtures
  (`interface_const_methods.nife`, `interface_const_method_exprs.nife`, 28 new
  `interface_const_*` fixtures including
  `interface_const_local_shadow_kind.nife` `E0901`,
  `interface_const_local_nonconstant_shadow.nife` `E0901`, and
  `interface_const_parenthesized_contract_mismatch.nife` `E0229`, removal of
  `interface_generic_const_param.nife`/`impl_generic_const_param.nife`,
  extended `interface_unit`/`generic_method_unit`, docs/plan; review fixes
  `42b6444` and regression tests `1983a27`; final fixes `2b011d3` and
  regression tests `719907c`).
- Expanded inline const generic argument expressions: unary `!`, comparisons/
  equality (`== != < <= > >=`), short-circuit logical `&& ||`, right-associative
  ternary `cond ? a : b`, chained numeric `as` casts (`i32/i64/u32/u64/f32/
  f64`), right shift `>>` (arithmetic signed/logical unsigned), and boolean/
  float literals. Top-level expressions retain arithmetic/bitwise/left-shift/
  unary syntax; extended operators and casts require parentheses in
  generic-argument position (top-level `>>` remains nested-generic closing),
  and unparenthesized extended forms report `E0901`. Parser lookahead, AST
  cloning/substitution, declarations/fields/params/patterns, generic bodies,
  struct/enum/method arguments, and nested generic closings are covered;
  boolean intermediates work in conditions while const parameters and final
  values remain `i32`. Declaration-time template field/signature expressions
  resolve global constants without caller-local shadowing, pattern expressions
  substitute current const bindings before evaluation, and unparenthesized
  identifier/dotted/local/field/parameter/return forms report `E0901` while
  separated/nested generic closers stay valid (`const_generic_operators.nife`,
  39 `const_generic_op_*` fixtures, `generics_tests.cpp`, docs/plan).
- Local view declarations may alias another local view of the same type: `in`
  aliases from `in`/`ref` views, and `ref` aliases only from `ref` views (`ref`
  from `in` reports `E0362`). Alias bindings remain immutable
  (`E0602`/`E0601`), type mismatches report `E0310`, unsupported declared types
  remain `E0606`, and an invalid source view silently invalidates the alias
  with `ownerSlot = -1` without cascades. Alias chains collapse to the
  canonical root non-view owner, so buffer/struct/array aliases share that
  owner's loan and conflict checks while each view slot keeps its own NLL
  liveness. Alias declarations emit source `ViewUse` before alias `ViewDecl`;
  a source that dies after alias creation permits `in`/`ref` reborrow, a live
  incompatible source or owner mutation/call conflict reports `E0605`, owner
  move/drop/reassign while either view is live reports `E0603`, same-call
  aliases report `E0363`, escape/owned use remains `E0604`/`E0608`, and moved
  priority remains `E0373`/`E0600`. Source use at alias creation extends the
  source loan to the declaration; pointer-copy codegen is unchanged and no new
  diagnostic codes are added (`tests/cases/view_aliases.nife` exit 42, new
  alias fixtures with 58 `memory_view_*` and 7 `array_view_*` current, updated
  `view_unit`/`array_unit`, and removal of old `E0606` view-source fixtures
  `memory_view_e0606_view_of_view.nife` and `array_view_chain.nife`;
  docs/plan).

## [0.8.4] - 2026-12-30

### Added

- Copy aggregate conditional expressions: `cond ? a : b` now produces Copy
  structs, Copy payload enums, and Copy fixed arrays (including nested arrays
  and array-literal branches with expected/opposite-side types). The condition
  evaluates once, only the selected branch runs, branches copy into a stack
  result temporary, and fields/elements/methods work on the result. Move
  aggregates report `E0703`, buffers keep `E0375`, void branches `E0314`, and
  delegates remain `E0337` (`aggregate_ternary.nife`,
  `ternary_move_struct`/`ternary_move_array`/`delegate_ternary` fixtures,
  `array_tests.cpp`, `payload_enum_tests.cpp`, docs/plan; retired
  `struct_ternary`/`enum_payload_ternary` E0337 fixtures).
- Built-in structural `==`/`!=` for matching Copy structs and Copy payload
  enums (and arrays/nested combinations): recursive field and payload-field
  comparison in declaration/variant order ignoring padding, payload tag
  dispatch, IEEE float semantics, `bool`/scalar-enum/`str` built-ins, and
  accessible user-defined operator precedence at every nominal type (`!=`
  uses explicit `Ne` then `Eq`; top-level `!=` still derives `!Eq`). Operands
  evaluate once left-to-right; generic/const-generic Copy struct instances,
  ternaries, and array literals work. Move aggregates keep `E0703`, mismatched
  types `E0310`, unsupported leaves such as delegates `E0313` once, and
  private/ambiguous operators `E0404`/`E0482`
  (`structural_equality.nife`,
  `struct_delegate_equality`/`array_equality_delegate_field`/`struct_equality_move`
  fixtures; retired `struct_equality`/`enum_payload_equality`/
  `array_equality_struct`/`array_equality_payload_enum`/
  `array_equality_operator_missing`; unit/operator tests, docs/plan).
- Structural `==`/`!=` equality for matching Copy fixed arrays: numeric
  (including IEEE float NaN/±0 semantics), `bool`, scalar enum, `str` content
  equality, nested arrays, and array literals on either side of a comparison.
  Operands evaluate once left-to-right and elements compare in loops with
  early mismatch exit; Move arrays keep `E0703`, unsupported elements such as
  delegates `E0313`, and mismatched types/lengths `E0310` (`array_equality.nife`,
  `array_equality_move`/`array_equality_delegate_field`/`array_equality_mismatch`
  fixtures, `array_tests.cpp`, docs/plan; retired `array_equality.nife`
  rejection fixture).
- User-defined equality operators for Copy struct and payload-enum elements
  take precedence in array and structural equality: `==` resolves
  `operator ==`, `!=` uses explicit `operator !=` when present and otherwise
  `operator ==`, matching operator import/privacy/ambiguity lookup (`E0404`,
  `E0482`) with structural fallback when absent. Element operators run per
  compared element in nested arrays/structs and loops, and array-literal
  operands on either side work even when user-defined equality operators exist
  in the program (`array_equality_operators.nife`, `array_tests.cpp`,
  `operator_tests.cpp`, docs/plan; retired `array_equality_operator_missing`
  fixture).
- Inline constant-expression arguments in const generic positions:
  `F::<2 + 3>()`, `Buf<Base * 2 + 1>`, `Add::<N + 1>()`,
  `(2 + 3) * 4`, unary `+ - ~`, binary `+ - * / % & | ^ <<`,
  named/local/qualified constants, generic template bodies, method calls,
  enum/struct type arguments, and type lookahead for declarations. Expressions
  evaluate through the constant evaluator (E0901 on invalid/nonconstant/
  type/overflow errors); non-invertible expression patterns require explicit
  args (E0902) and concrete expression patterns are type-checked
  (`const_generic_expressions.nife`, 7 `const_generic_expr_*` fixtures,
  `generics_tests.cpp`, docs/plan).

## [0.8.3] - 2026-12-29

### Fixed

- Release and nightly Arch workflows install `gcc-libs` explicitly so
  `makepkg` dependency validation succeeds in the `archlinux:base-devel`
  container.
- Arch packaging builds clear host `CFLAGS`/`CXXFLAGS`/`CPPFLAGS`/`LDFLAGS` for
  the MinGW WebView2 cross-build, so `makepkg` linker flags no longer break the
  Windows helper configure step.
- The MinGW `neatui.dll` is stripped before staging, removing debug sections
  from every app and release that bundles the Neat helper.
- Native Neat rendering: layout follows window resizes and text updates, text is
  measured with real font metrics, `<divider>` and `<progress>` fills draw,
  disabled styling clears when a control is enabled, and `class`/`visible`
  commands no longer recreate controls (focus, caret, and scroll survive).
- Native Neat checkbox `change` events report the actual state instead of always
  `true`.
- Win32 Neat: `<scroll>` containers clip and scroll, controls follow the
  stylesheet, and fonts match CSS pixel sizes.

### Changed

- The Nife Installation Manager (`manager/`, `manager-native/`, `native/installer/`, `libnifeinstall`, manager packaging/tests) moved to the separate [DauphinDM/nife-installation-manager](https://github.com/DauphinDM/nife-installation-manager) repository. Nife releases no longer build or publish the Installation Manager AppImage or Windows manager/setup.

### Added

- Open-ended integer range patterns: `..=end` (inclusive upper), `..end`
  (exclusive upper), and `start..` (lower bound), with literal, named-constant,
  and local-constant endpoints, nested/or/guard support, signed/unsigned
  width comparisons, full-domain catch-all coverage, empty/`E0440` open-form
  validation, and interval overlap `E0422` detection. Retired the old
  `range_pattern_open_start` rejection fixture; added `range_pattern_open_both`/
  `_open_exclusive_missing_end`/`_open_overlap`/`_open_end_overlap`/
  `_open_negative_unsigned` fixtures and extended `range_patterns.nife` +
  `pattern_match_tests.cpp` (docs/plan).
- Block-scoped local constants (`const i32 N = 3;` inside functions,
  methods, and blocks): evaluated through the existing constant evaluator with
  earlier local/global constants in scope, materialized as typed literals in
  runtime expressions, match guards, range endpoints, array lengths, and
  repeat counts, with no storage/slot/symbol. Supports the same numeric/bool/
  str types and expressions as top-level constants, shadows top-level
  constants, reports `E0461`/`E0463`/`E0304`/`E0460` for invalid initializers/
  types/redefinition/missing initializers, and `E0467` for assigning/
  borrowing/dropping; `const` directly inside struct/enum bodies stays `E0460`
  (`tests/cases/local_constants.nife`, 7 `const_local_*` fixtures,
  `const_nested_function` retired, `const_eval_tests.cpp`, docs/plan).
- Named constant endpoints in integer range patterns (`Cfg.Lo..=Cfg.Hi`,
  mixed literal/constant bounds, in-scope constant names), type-checked
  exactly against the scrutinee (`E0310` wrong type, `E0465`/`E0332`
  unknown/private/ambiguous, `E0440` empty constant range, `E0422` constant/
  range overlap). Fixed exclusive-range overlap tracking so adjacent ranges
  like `0..2` and `2..4` are disjoint
  (`tests/cases/range_patterns.nife`, `range_pattern_unknown_constant`/
  `_wrong_constant_type`/`_constant_empty`/`_constant_overlap` fixtures,
  `pattern_match_tests.cpp`).
- Integer range patterns in `match`: inclusive `low..=high` and exclusive
  `low..high` over `i32`/`i64`/`u32`/`u64` literal endpoints (negative bounds
  on signed types), usable top-level, in or-patterns, match expressions, guards,
  and nested payload/struct subpatterns. Endpoints use literal signedness/
  width checks (`E0310`/`E0302`); empty ranges (`5..=4`, `5..5`), bool/string
  ranges, and open-ended forms report `E0440`; overlapping literals/ranges in
  reachable arms report `E0422`; full-width signed/unsigned comparisons emit
  at the scrutinee width (`tests/cases/range_patterns.nife`, 9
  `range_pattern_*` compile-fail fixtures, extended `pattern_match_tests.cpp`,
  docs/plan). Lexer emits `..`/`..=` without treating `1..=2` as a malformed
  float literal.
- Const generic parameters for fixed-array lengths (issue #19 first slice):
  `const N: i32` on generic functions, structs, enums, and struct/enum methods,
  including own method const parameters (`Size<const N: i32>`, `Pair<T,
  const N: i32>`, `Vec<const N: i32>`, `Repeat<const M: i32>`). Const values
  substitute as `i32` literals in array lengths/repeat counts, local types,
  constant expressions, and runtime expressions; explicit arguments accept
  integer/negative literals, named `i32` constants, and enclosing const
  parameter references (`F::<4>`, `F::<-2>`, `F::<K>`, `Buf<3>`,
  `Vec::<3>.Empty`, `Pair<str, 3>`), and `[T; N]` patterns infer `N` from
  concrete argument/field/payload array lengths. Kind-tagged `K<u32>:` mangling
  and specialization keys distinguish values (`K4:`, `K4294967295:`); new
  diagnostics `E0900` (bad declaration/kind/bounds), `E0901` (bad explicit/
  inferred argument), `E0902` (unbound/non-invertible inference), `E0903`
  (conflicting inference); recursion checks include const tuples (`E0506`) and
  C ABI generic rejection is unchanged (`E0507`)
  (`tests/cases/const_generics.nife`, 14 `const_generic_*` compile-fail
  fixtures, extended `generics_tests.cpp`, docs/plan).
- Built-in compound assignments on numeric struct fields and fixed-array
  elements (`p.X += 1`, nested members, `p.Arr[i] <<= 1`, `grid[r][c] *= 2`,
  `inners[1].V += 5`, `this.X += d`). The place base/index is evaluated once
  with one bounds check, the old value is read before the RHS, and the result
  is stored to the saved address; bitwise/shift forms stay integer-only and
  reject float/bool places with `E0323`. User-defined compound operators keep
  their pure-field/local rules, compound buffer indexing keeps `E0325`, and
  `opSpelling` now formats compound tokens (`tests/cases/compound_place_assignment.nife`,
  `compound_field_*`/`compound_index_*`/`buffer_compound` fixtures, updated
  `array_tests.cpp`).
- Interface-qualified UFCS calls accept Copy rvalue receivers for read-only
  interface methods (`Named.Score(MakeP(1))`, side-effecting receiver
  evaluated once), sharing the rvalue receiver temporary path. `mut` interface
  methods on rvalues and owned rvalue receivers keep `E0406`
  (`tests/compile_fail/interface_qualified_rvalue_mut.nife`,
  `interface_qualified_owned_rvalue.nife`; extended
  `tests/cases/rvalue_method_receivers.nife` and `interface_tests.cpp`).
- Read-only method receivers on Copy rvalues for structs, scalar/payload/generic
  enums, generic methods, and interface impl dot calls (`Make().Get()`,
  `P(5).Sum()`, `Color.Red.Code()`, `Result.Ok(1).Code()`,
  `Maybe::<i32>.Some(8).UnwrapOr(0)`, nested result chains). The receiver
  temporary is evaluated once and passed by read-only pointer; `mut` methods on
  rvalues, owned/Move rvalue receivers, and type-qualified calls keep `E0406`
  (`tests/cases/rvalue_method_receivers.nife`, updated
  `method_receiver_rvalue_mut`/`enum_method_rvalue_mut`/
  `interface_rvalue_receiver_mut`/generic fixtures and unit tests).
- Field reads on Copy struct rvalues (`Make().Y`, nested `MakeLine(1).B.X`,
  constructor/method/match results, generic constructors), evaluating the base
  once; owned/Move rvalue bases still report `E0328`, temporary field
  assignment/borrows keep `E0322`/`E0361`, and rvalue method receivers keep
  `E0406` (`tests/cases/rvalue_field_reads.nife`,
  `struct_member_rvalue_owned`/`_assign`/`_borrow` fixtures).
- Compile-time constant expressions in fixed-array type lengths (`[T; N]`,
  `[T; Base * 2 + 1]`, nested/generic/field/parameter arrays) and array repeat
  counts (`[value; N]`), resolved in declaration context with `E0700`/`E0701`
  on invalid or non-positive counts (`tests/cases/array_constant_lengths.nife`,
  new `array_length_*`/`array_repeat_*` fixtures; the old literal-only
  `array_length_expr` rejection fixture is removed).
- String literal and qualified string-constant patterns for `str` scalar
  `match` scrutinees, compared with `Str.Equal`; duplicate decoded strings and
  non-exhaustive `str` matches report `E0422`/`E0423`, and string literal
  patterns on non-`str` scalars report `E0310`
  (`tests/cases/string_match_patterns.nife`, six `str_match_*` fixtures).
- Scalar `match` patterns: `match` accepts `i32`, `i64`, `u32`, `u64`, and
  `bool` scrutinees with integer literals (including negatives), `true`/`false`,
  qualified constant patterns, or-patterns, guards, bindings, `_`, `else`, and
  literal subpatterns inside payload/struct patterns. `true` plus `false`
  covers `bool`; duplicate literals and non-exhaustive scalar matches report
  `E0422`/`E0423` (`tests/cases/scalar_match_patterns.nife`, eight
  `scalar_match_*`/`match_scrutinee_f64` fixtures).
- Post-tested `do { ... } while (cond);` loops: the block body runs at least
  once, `continue` jumps to the condition check, `break` exits without checking
  the condition, body locals stay out of the condition scope, and `do` remains
  a contextual identifier. Ownership flow covers the backedge, and
  `alwaysReturns` recognizes returning bodies (`tests/cases/do_while.nife`,
  four `tests/compile_fail/do_while_*.nife` fixtures).
- Enum variant discriminants accept any `i32` compile-time constant expression
  (named, qualified, and imported constants, arithmetic/shift/bitwise/ternary
  and numeric-cast expressions) instead of only integer literals. Duplicate
  values, non-i32/non-constant expressions, and overflow keep `E0414`;
  payload and generic enum templates resolve before instantiation
  (`tests/cases/enum_constants.nife`, seven `tests/compile_fail/enum_const_*.nife`).
- C-style `for` loops: `for (init; cond; step) body` with optional declaration
  or expression initializer, optional boolean condition (empty means true),
  optional step expression, loop-scoped initializer, `continue` running the
  step, and `break` leaving without it. Contextual `for` keeps `impl ... for`
  and identifiers intact; ownership flow, generic cloning, closures, guards,
  owned buffers, and both targets are covered (`tests/cases/for_loops.nife`,
  five `tests/compile_fail/for_*.nife` diagnostics).
- Native Neat: `detail` secondary text on buttons and checkboxes (attribute and
  `update` field), checkbox `label-width`, `text-align` on buttons,
  `accent-color`, `detail-color`, `align-self`, and transparent borders.
- Nife.WebFrame ABI v3 window controls and custom title bars: `nifeweb.h`
  bumps `NIFEWEB_ABI_VERSION` to `3` and adds seven `nifeweb_window_*` exports
  (`set_decorations`, `set_title`, `minimize`, `toggle_maximize`, `begin_move`,
  `request_close`, `begin_resize`) on Linux WebKitGTK/GTK 3 and Windows
  WebView2/Win32, with matching `lib/WebFrame.nife` wrappers (`SetDecorations`,
  `SetTitle`, `Minimize`, `ToggleMaximize`, `BeginMove`, `RequestClose`,
  `BeginResize`) and `Open` now requiring ABI 3 (`Close` remains destroy). Linux
  uses GTK window APIs and root-pointer move/resize drags; Windows preserves the
  resizable frame while removing the caption, handles `WM_NCCALCSIZE`, and uses
  native move/resize hit-test drags with WebView2 bounds kept in sync. Both
  helpers inject `window.nife.window` (`minimize`, `maximize`, `toggleMaximize`,
  `restore`, `close`, `drag`, `resize(edge)`) over reserved
  `__nife_window:<action>` messages intercepted before the host message queue.
  Tests cover ABI exports, invalid handles/args, Nife wrapper probes, reserved
  message interception, and isolated-Xvfb title/decorations/request-close/JS
  close behavior; see `plans/webframe-window-controls.md`.
- String byte/Unicode escapes: string literals now accept `\xNN` byte escapes and `\uNNNN` / `\u{H...}` Unicode scalar escapes encoded as UTF-8, rejecting malformed values, surrogates, out-of-range code points, and NUL with `E0105`/`E0106` (`plans/string-unicode-escapes.md`).
- Compound bitwise/shift assignments: `&=`, `|=`, `^=`, `<<=`, and `>>=` are now lexical tokens, parsed as right-associative assignments, accepted for integer variables (floats report `E0323`) and user-defined `BitAnd`/`BitOr`/`BitXor`/`Shl`/`Shr` operators on Copy nominal places, and lowered through the existing compound-assignment/bitwise codegen paths. Tests cover i32/u32/i64/u64/custom operators and float/mismatch diagnostics (`plans/compound-bitwise-assign.md`).
- Native Neat UI runtime: `Neat` is now an optional native XML/CSS UI toolkit with no Nife dependency on `WebFrame` and no `.nwap` packs. `lib/Neat.nife` binds the staged `libneatui.so`/`neatui.dll` helper directly (ABI prefix `neatui_`, event/message framing preserved); `Neat.Run`/`Open` take markup and stylesheet paths and helper parsing/rendering happens at runtime. Linux uses GTK 3 controls and the shared flex/grid/CSS engine; Windows uses Win32 controls/GDI. Optional `<webview>`/`<webframe>` markup embeds WebKitGTK on Linux or WebView2 on Windows without importing `WebFrame`; core layout/controls use no web engine. `lib/catalog.json` lists `Neat` with no requires; `cmake/Neat.cmake` builds/stages the helper; `nifec` stages `libneatui.so`/`neatui.dll` and WebView2 sidecars for `neatui.dll`. WebFrame XML sidecar resolution is reverted and WebFrame remains a separate library. `tests/neat.py`, `tests/neat_runtime.py`, and `library_driver.py` cover native helper staging/install and runtime commands/embedded views.
- Capturing closures (issue #16 M8, `plans/closures.md`): reuse delegate
  function literals and expected types with by-value stack-environment capture
  of Copy scalars/bools/enums/arrays/structs, lexical capture layout, persistent
  creating-frame environment slots, hidden-environment closure functions with
  internal `EnvLoad` reads, delegate-call environment pointer staging, and
  provenance/escape analysis through branches, loops, and matches. Capturing
  delegates may be invoked locally, copied between local delegate slots, and
  passed/forwarded through `in delegate` parameters, with synchronous recursion
  through mutable local delegate slots supported. Diagnostics `E0710`–`E0713`
  reject unsupported/this/field/by-reference captures (`E0710`), mutation or
  borrowing of captured snapshots and unresolved capture names (`E0712`), and
  escaping/captured-again/in-parameter copies (`E0711`/`E0713`); `E0705` is
  retired for captures. No heap allocation, GC, runtime, C ABI, layout, or new
  binary fixup changes; heap/escaping closures and mutable captures remain out
  of scope.
- User-defined operators and explicit conversions (issue #16 M7,
  `plans/operators.md`): top-level contextual `operator` declarations for binary
  and unary selectors plus `operator as` conversions, validated operand/return
  shapes and nominal eligibility, exact-type lookup across current namespace and
  whole-namespace imports with current-namespace precedence, built-in semantics
  preserved for numeric/string/bool/scalar-enum operations, deterministic
  internal `$op$` call symbols, `!=` derivation from `==`, single-evaluation
  compound assignment for Copy nominal locals and pure field chains, explicit
  conversion lookup with built-in numeric cast precedence, and diagnostics
  `E0480`–`E0483` plus reused `E0404`/`E0310`/`E0315`/`E0703`. Operators are
  internal-only (no entry-point/export/shared-export/C ABI surface), work in
  generic clones and normal reachability, and introduce no layout, ABI, runtime,
  or codegen changes; generic operators, operator traits, and implicit
  conversions remain unsupported.
- Delegates and non-capturing closures (issue #16 M6, `plans/delegates.md`):
  top-level nominal `delegate` declarations, 16-byte Copy delegate aggregates
  with hidden-environment thunks for function references, non-capturing
  function literals with expected delegate types, delegate locals/parameters/
  returns/struct fields/calls, indirect `callReg` lowering, reachability and
  shared-export isolation, and diagnostics `E0700`–`E0705`. Delegates are
  rejected in generic type arguments, enum payloads, arrays, constants, views,
  `ref` parameters, and C ABI boundaries; captures remain M8.
- Module imports (issue #16 M5, `plans/module-imports.md`): selective imports
  (`using Path.IsAbsolute;`, `using Option.Option;`) and namespace aliases
  (`using Math as M;`) alongside existing whole-namespace `using`; context-free
  file-local import resolution in sema with current-namespace-first precedence,
  whole-before-selective lookup, alias-qualified types/calls/enum paths/constants,
  cross-file private rules, and diagnostics `E0470`–`E0474`. Library loading
  now queues the first path segment as the module root and skips alias roots,
  preserving `--lib`/`--lib-dir` and transitive loading. Generic clones, methods,
  interfaces, impls, and constants copy resolved imports; emitted symbols,
  layout, ABI, and runtime are unchanged.
- Compile-time constants (issue #16 M4, `plans/compile-time-constants.md`):
  top-level `public`/`private` `const` declarations for numeric scalars, `bool`,
  and `str`; dependency-ordered evaluation with forward references across files,
  typed literal substitution with no runtime storage/symbols/ABI change,
  constant expressions with wrapping integer arithmetic, IEEE floats, runtime-
  matching numeric casts, and string equality. New diagnostics `E0460`–`E0467`
  cover declaration shape/modifiers, non-constant expressions, arithmetic traps,
  unsupported types, duplicate/conflicting names, unknown/private references,
  cycles, and storage/borrow/drop places. `const` remains a valid identifier
  elsewhere; enum discriminants, patterns, array lengths, and const generics
  remain unchanged.
- WebFrame completion (issue #11): native Windows WebView2 backend with a pinned
  SDK loader/license staged beside `nifeweb.dll` (system Evergreen runtime,
  no bundled browser), schema-generated typed JS↔Nife commands/events and
  binary payloads with explicit capability grants (`tools/webframe_bridge`),
  portable Linux/Windows app bundler (`packaging/webframe`), and matched Linux
  benchmarks against Tauri and Electron (`benchmarks/webframe`). Both manager
  UIs now share `manager/manager.nife`, `manager.nwap`, and the web assets;
  Windows setup deploys the Nife host plus worker, WebFrame, and WebView2
  loader/license sidecars in both installation scopes. Native Windows CI
  smoke-tests the WebView2 framework and shared manager; Linux AppImage
  click-through and full default CTest pass.
- Use `try` to extract `Some` or `Ok` and return early on `None` or `Err`, including inside generic functions and methods.
- Generic methods with independent own type parameters (issue #7,
  `plans/generic-methods.md`): methods on concrete and generic structs and on
  scalar, payload, and generic enums may declare their own type-parameter list
  (with #6 inline interface bounds `U: A + B`) alongside owner parameters; the
  hidden receiver/`this` stays owner-only and own parameters flow through
  return types, explicit parameters, bodies, locals, nested generic types,
  casts, constructors, enum constructions, patterns, bindings, and guards.
  Owner+method bindings substitute together in one clone with concrete owner
  metadata preserved. Calls resolve receiver-first: explicit
  `value.Method::<A, B>(...)` covers the full own list, while omitted arguments
  infer own parameters only from explicit value arguments via structural
  unification (no return/assignment inference), preserving literal adaptation
  for concrete expected positions. Reused diagnostics cover `E0501`
  own-parameter validation/shadowing, `E0502` wrong/partial/extra/unexpected
  method type arguments, `E0503` invalid `void`/`buffer`/unresolved arguments,
  `E0504`/`E0505` missing/conflicting inference, `E0506` growing recursion,
  `E0507` generic C ABI boundaries, and `E0230`/`E0231` bound
  obligations/ambiguity; `E0508` now applies only to interface/impl methods.
  Composite owner+method specialization caching lazily checks and emits only
  used clones, same-key recursion reuses the in-progress clone, and boundary
  provenance survives combined cloning so bounded owner/own calls dispatch
  through declared interfaces rather than same-named concrete methods. Link
  names stay unchanged for methods without own parameters and append
  `$mg<count>$<encodedArgs>` otherwise (`Player$Describe$mg1$L`,
  `Box$g1$I$Convert$mg1$L`, `N.Option$g1$I$Map$mg1$S`); every specialization
  is an internal method excluded from `Main`/exports/shared exports/inlining
  and emitted once only when reachable. No vtables, fat pointers, heap
  metadata, layout/discriminant/field-offset, ownership/view, or runtime ABI
  changes are added; concrete receiver/argument/aggregate/payload-enum ABI
  paths are reused unchanged on Linux and Windows. Const generics for arrays
  remain an explicit follow-on tracked separately in issue #19. Integrated
  review fixes for bound provenance through local views and constructed
  generic enum/struct values landed in `f111036`, adding the runtime regression
  `tests/cases/generic_methods_provenance.nife` (exit 42); issue #7 merged in
  `4171474`, with full merged verification on `1d0608d` (before those fixes)
  and post-fix targeted checks recorded under Tests.
- Opt-in `Option` and `Result` library modules (issue #16,
  `plans/language-expressiveness.md` M1): `lib/Option.nife` and
  `lib/Result.nife` in a new `core` catalog group (46 modules, 9 groups)
  provide public generic payload enums `Option<T> { None, Some(T) }` and
  `Result<T, E> { Ok(T), Err(E) }`. Public methods use only owner type
  parameters: `IsSome()`, `IsNone()`, `UnwrapOr(T fallback)`; `IsOk()`,
  `IsErr()`, `UnwrapOr(T fallback)`, `ErrOr(E fallback)`. Explicit `::<...>`
  and inferred construction, `match` binding, nested
  `Option<Result<...>>`, and cross-namespace use reuse existing generic
  enum/method and layout paths. No implicit prelude is added; a local
  `Option`/`Result` declaration shadows the imported module unqualified
  while `Option.Option`/`Result.Result` qualified paths stay reachable.
  `Map`/`AndThen` remain out of scope for issue #16 M1 and are not added;
  own-parameter generic methods now exist via issue #7 and do not block them,
  and `E0508` is no longer the reason they are absent. `void`/`buffer` type
  arguments (`E0503`) and generic/enum C ABI restrictions (`E0507`/`E0391`/
  `E0393`/`E0385`) are unchanged. No compiler source, codegen, layout, runtime,
  diagnostics, or ABI changes are added.
- Windows installer library picker groups (issue #18): the installer now
  renders catalog groups and module rows dynamically instead of the fixed 8×6
  picker grid, so the current 46-module/9-group catalog and future groups fit
  without a cap (merged `1a99cfc`, `112eb94`). The builder still rejects
  duplicate modules, unknown dependencies, cycles, and namespace mismatches;
  `tests/windows_installer.py` covers the current catalog plus synthetic
  nine-group/six-module and ten-group/seven-module catalogs. Legacy releases,
  their catalogs, and component IDs are unchanged.
- Interfaces, impls, and type-parameter bounds (issue #6,
  `plans/traits-interfaces.md`): top-level `interface` declarations with
  required/default instance methods, optional redundant `public`, optional
  `mut` (`Ref`) receivers, and supertraits; `impl Interface for Type` for
  scalar/payload enums, structs, and concrete generic instances with namespace
  visibility, target/orphan, canonical duplicate-coherence, contract, and
  explicit supertrait-impl checks (`E0227`–`E0229`); per-impl synthesized
  defaults checked with a synthetic `Self` bound (overrides/recursion resolve
  to concrete impls; no concrete field/inherent/enum-payload leakage); generic
  bounds `T: Interface` / `T: A + B` on functions/structs/enums/owner methods
  with concrete instantiation obligations including transitive supertraits
  (`E0230`), forward-order pending checks, and per-parameter/local/field/enum
  binding provenance preserved through cloning/substitution so bound dispatch
  follows interface identity; inherent-first concrete dot-call resolution,
  out-of-scope/ambiguity diagnostics, and `Interface.Method(receiver, ...)`
  UFCS; diagnostics `E0222`–`E0234` with `E0210` retired (nested declarations
  `E0222`, malformed interface/impl declarations `E0223`, duplicate/cross-kind
  name collisions `E0224`, unknown/ambiguous interfaces `E0225`,
  non-interface/duplicate/cyclic constraints `E0226`, invalid/orphan targets
  `E0227`, duplicate impls `E0228`, contract mismatches `E0229`, missing
  bounds `E0230`, ambiguous dot-calls/bounds `E0231`, out-of-scope interface
  methods `E0232`, invalid UFCS calls `E0233`, and gated generic
  interface/impl/interface-as-value uses `E0234`). Dispatch is static through
  monomorphization to internal impl/default functions with link names
  `encodeConcreteTypeMangle(self) + "$tr" + len(qualifiedInterface) + ":" +
  qualifiedInterface + "$" + methodName` (for example `T7:CG.Used0:$tr4:CG.I$F`
  or `T6:CG.Box1:I$tr4:CG.I$F`), emitted once only when reachable from `Main`
  or an export and never exported. There are no interface values, vtables, fat
  pointers, heap allocation, layout/C ABI changes, WebFrame/native-helper
  changes, or new codegen paths; receiver/borrow/ownership/view and C ABI
  rules reuse existing diagnostics, numeric-only structs with impls keep the
  same C ABI, unused impls/defaults emit no symbols, and interface/impl
  symbols never appear in ELF `.dynsym` or PE `.edata`. Generic interfaces,
  generic/blanket/conditional impls, impls for builtins/`str`/`buffer`/interfaces,
  static/associated items, operators/conversions, interface-typed values, and
  interface/impl methods with their own type parameters are rejected/deferred
  (`E0227`/`E0234`/`E0508`/`E0502`); bounds on struct/enum methods' own type
  parameters are supplied by issue #7, and dynamic trait objects remain gated M2.
- Memory-model WP1.1: call-site mode elision infers `in`/`ref` from parameter
  declarations for free functions, methods, and builtins while preserving
  explicit mismatch `E0360` and borrow diagnostics; new `ownership_unit` CTest
  target.
- Memory-model WP1.2: affine buffer ownership and flow-sensitive move
  analysis. Internal `buffer` and `mut buffer` parameters consume and drop
  owners; `drop x;` releases an owner early; mutable owners can be reassigned;
  moves from outer scopes into nested scopes are allowed; branches, loops,
  matches, ternaries, short-circuit expressions, and pending argument borrows
  join live/moved/maybe-moved states. Adds `E0600`, `E0601`, `E0602`, `E0610`,
  and `E0611`, retires `E0372` and `E0374`, and narrows `E0370` to native
  `extern` buffer parameters. Buffer representation, `Buffer.New` zero-fill,
  `Buffer.Drop`, and the internal ABI are unchanged.
- Memory-model WP2 local views: non-escaping local `in`/`ref` view
  declarations (`in|ref Type name = owner;`) for `buffer` and non-generic
  concrete value structs (`067389c`, `04e282f`). Views are local bindings, not
  a new runtime type: one pointer slot, never added to `owners_`, never
  dropped, with no allocator, runtime helper, ABI, or FFI change. Inferred
  non-lexical loans run from declaration to last use over branches, loops,
  matches, and scope exits; owner moves/drops/reassignments while live report
  `E0603`, conflicting view declarations, owner mutations, and separate
  call-borrow conflicts report `E0605`, escape versus owned-use checks report
  `E0604`/`E0608`, and same-call aliases keep `E0363` separate from `E0605`.
  Deferred field/index, `str`, and generic-derived forms report `E0609`;
  unsupported types/view-of-view report `E0606`; temporary initializers report
  `E0607`; existing `E0310`/`E0320`/`E0362`/`E0373`/`E0600`/`E0405`/`E0611`
  interactions are preserved. Byte slices (Gate 2B), returned views,
  field-level or generic-derived views, local view-of-view aliases, lifetime
  annotations, owned fields, and GC remain deferred.
- Match guards (issue #4): statement and expression `match` arms accept
  `Pattern if expr => ...`, including multi-pattern unit arms and payload
  binding arms. Guards run after the pattern matches and its immutable
  bindings are copied, must have type `bool` (`E0310`), and a false guard
  continues in source order to later arms without running the body or
  arm-local drops; the scrutinee is still evaluated once. Guarded patterns
  never establish exhaustiveness (`E0423`), while guarded patterns after
  unguarded coverage or duplicated within one guarded arm report `E0422`.
  Missing guard expressions report `E0201` and missing `=>` reports `E0200`;
  `E0434` is repurposed to reject `else if ...` guards. Ownership and local
  view analysis follows per-variant guard-failure paths, generic clones copy
  and re-check guards under substituted types, and guarded codegen reloads
  the staged tag per arm with bindings copied before guard evaluation;
  guard-free matches keep their existing lowering, and enum layout, internal
  ABI, and C ABI are unchanged.
- Enum methods (issue #5): methods may be declared inside scalar, payload, and
  generic enum bodies alongside variants (`public`/`private` default private,
  optional `mut`, block or `=> expression;` body). Methods receive a hidden
  first `this` pointer (`In` for read-only, `Ref` for `mut`) and may read,
  match, pass, return, or call other methods on it; whole-receiver assignment
  `this = value;` is allowed only in `mut` methods, and payload enums have no
  fields so payloads are inspected through `match (this)` with immutable
  bindings and existing guard rules. Calls require lvalue roots, borrow as
  `in`/`ref`, respect namespace visibility, and report `E0403` for unknown
  enum methods, `E0402` for duplicate names/variant collisions, `E0404` for
  private cross-namespace calls, `E0405`/`E0406`/`E0407` for receiver
  mutability, lvalue, and read-only assignment errors, `E0408` for invalid
  modifiers/field-shaped members, and `E0502`/`E0508` for method type
  arguments or own type parameters at that milestone (own-parameter
  struct/enum methods are now supported by issue #7 and `E0508` is
  interface/impl-only). Methods use internal
  `Namespace.Enum$Method` symbols (generic:
  `Namespace.Enum$g<argCount>$<encodedArgs>$Method`), are excluded from free
  lookup/entry/export/inlining, and add no enum layout, C ABI, ownership,
  view, or codegen changes. Generic enum methods use the owner enum's type
  parameters, instantiate lazily and cache one clone per concrete enum and
  method, substitute signatures/bodies/patterns/guards, reuse ordinary
  recursion, and report `E0506` for growing re-entrant instantiation; unused
  template methods and instances produce no clones or symbols. Enum C ABI
  rejection remains unchanged (`E0391`/`E0393`/`E0385`, generic-derived
  `E0507`).
- Nife.WebFrame phase 1 implementation plan (`plans/webframe-phase1.md`) and
  postponed macOS support plan (`plans/macos-support.md`; `macos-x64` first,
  native `macos-arm64` later).
- Nife.WebFrame phase 1: native helper ABI v1 with a Linux WebKitGTK 4.1 +
  GTK 3 backend (`share/nife/native/linux-x64/libnifeweb.so`), identical-symbol
  Windows unsupported stub (`share/nife/native/windows-x64/nifeweb.dll`), and
  deterministic NWPK v1 asset packs served read-only over `nife://app/` with a
  fixed CSP/navigation policy and MIME allowlist.
- `WebFrame` library wrapper (44-module catalog, 8 groups, Graphics 5) and the
  standalone `nifeweb-pack` scaffold/pack/inspect tool; Tauri vanilla example
  ported to phase 1 with local JavaScript only (no JS-to-Nife IPC yet).
- `nifec` discovers and atomically stages imported native helpers from
  `share/nife/native/<target>/` or `--native-dir DIR`, emits
  `DT_RUNPATH=$ORIGIN` on dynamic Linux executables, and leaves static and
  `--shared` output staging unchanged.
- Linux release packaging builds `nifeweb`/`nifeweb-pack` with
  `NIFE_WEBFRAME_REQUIRE_WEBKITGTK=ON`, rejects stub helpers, and declares
  system WebKitGTK 4.1/GTK 3 runtime dependencies in Debian, RPM, Arch, and
  Nix recipes; release CI installs WebKitGTK/GTK 3/Xvfb tooling. Latest Windows
  installer/portable `compiler` component includes `bin/nifeweb-pack.exe` and
  the `nifeweb.dll` stub; legacy releases, their catalogs, and component IDs
  stay unchanged.
- Recorded WebFrame phase 1 baseline in `plans/webframe-baseline.json` and the
  scoreboard/roadmap docs (`README.md`, `lib/README.md`, `src/README.md`,
  `plans/webframe.md`, `plans/best-language.md`,
  `plans/language-completeness.md`, `plans/README.md`).
- Generics G1: generic functions, value structs, payload-free enum type
  arguments, and methods on generic structs with explicit `::<...>` turbofish
  arguments, conservative value/field inference, on-demand cached
  monomorphization, collision-free internal `$` mangling, per-instantiation
  checking without bounds, `E0501`–`E0508` diagnostics, generic `Main`
  exclusion, and `E0507` rejection of generic/generic-derived types at
  export/extern boundaries; non-generic syntax and ABI remain unchanged.
- Generics G2: generic payload-enum templates (`Option<T>`, `Result<T, E>`),
  payload substitution, explicit `Enum::<...>.Variant` construction,
  payload-driven inference, explicit-required payloadless variants (`E0504`),
  scrutinee-driven `match` binding substitution, and reuse of M3.3 payload
  layout/match/internal ABI paths; the interim generic-enum guard is removed.
  Codegen and ABI handling required no generic-specific changes.
- `examples/generics.nife` (`example_generics` CMake target) demonstrates
  `Box<T>`, `Pair<A, B>`, generic helpers, explicit/inferred arguments, and
  methods on generic structs; it prints `generics: ok` on Linux and
  Windows/Wine. No generic container library (`Stack<T>`) is added; owned
  fields, arrays/slices, and drop rules remain deferred.
- Nightly release channel: `.github/workflows/nightly.yml` builds the Linux
  tarball/source/deb/AppImage, RPM, Arch package, and Windows installer/portable
  ZIP from one pinned `development` commit on a daily schedule or manual
  dispatch, runs the portable-toolchain library/WebFrame and Wine installer
  tests, and updates a rolling `nightly` GitHub prerelease that is never marked
  latest and never publishes AUR or updates package indexes. Docs describe the
  stable `v*` and nightly two-channel model.
- Fixed-size Copy arrays (issue #8, Wave 1): `[T; N]` types and list/repeat
  literals, generic substitution, nested field/index reads and writes, checked
  runtime indexing (status `101`, `array index out of bounds\n`), array ABI
  classification, local `in`/`ref` views, and C ABI rejection. Arrays remain
  Copy-only; owned fields, containers, and const generics remain separate work.
- Typed buffer storage and `Stack<T>` (issue #8, Wave 3): added safe
  `Buffer.SizeOf` and `Buffer.AlignOf` layout queries, unsafe bounds-checked
  `Buffer.Load` and `Buffer.Store`, and a growable stack for Copy elements in
  the new `containers` group. Generic positional constructors now enforce
  private field visibility across namespaces.
- Owned struct fields and Move aggregates (issue #8, Wave 2,
  `plans/arrays-containers.md`): concrete and generic structs may contain
  `buffer`, nested Move structs, and fixed arrays of Copy or Move values;
  payload enums stay Copy-only (`E0426`), generic type arguments stay Copy-only
  (`E0503`), and Move structs/arrays are always memory-class internally on
  System V and Windows (`MEMORY`/by-reference/sret). Move flow extends to
  whole locals, parameters, and `this` with partial move/drop rejection
  (`E0702`/`E0704`), ordered field/element drop-replace, self-assignment
  (`E0610`), and call-site field/element borrows with root-scoped loan
  conflicts and live-view blocking. Codegen emits lazily referenced internal
  drop helpers (reverse field/element order, reverse array loop, zeroed buffer
  leaves), zeroes moved sources and dropped owners, transfers by-value
  parameters/returns, cleans up staged and in-progress temporary aggregate
  values on early `try` returns, and leaves non-array Copy struct/enum/array
  ABI classification and numeric C interop unchanged. Export/extern/shared
  boundaries reject Move values; helpers stay out of exports. Retirement
  fixtures `struct_buffer_field.nife`, `generic_buffer_field.nife`, and
  `struct_borrow_member.nife` were replaced by owned-field and explicit
  field-borrow coverage; no allocator or GC changes and no version bump or
  published-asset changes.
- Nife Installation Manager (issue #20): Windows `NifeInstallationManagerSetup.exe`
  installs the persistent manager per-user or machine-wide, while Linux builds
  `NifeInstallationManager-<VERSION>-x86_64.AppImage` using Nife.WebFrame.
  WebFrame ABI v2 adds bounded UTF-8 JS↔Nife messages for the app. Managers list
  stable and nightly GitHub releases, verify release SHA-256,
  select components and dependency libraries, and manually install, repair,
  switch defaults, or uninstall versioned toolchains. Updates are never silent.
  CI workflows now build and test these artifacts; current published releases
  have not been changed.

### Performance

- Pass 74 WP-A vectorizer pure-expression view: pure single-return helper
  calls and constant `Str.Length`/`Str.ByteAt` are visible to vector analysis;
  `add` -80.5%, `strlen` -71.2%. Unused non-leaf helper arguments stay scalar
  so trap and evaluation behavior matches scalar lowering.
- Pass 74 WP-B: 32-byte SSE2 `Str.Equal`/`NotEqual` fast path with mask-based
  mismatch/NUL resolution and page-safe fallbacks; `strcompare` -19% to -22%
  with +352 B helper size.
- Memory-view benchmark: `mem_view_parse` (whole-buffer `in buffer` view)
  against `mem_view_copy` (copy baseline) both print checksum `4266347456`;
  compile 3.32 vs 3.42 ms, run 19.173 vs 21.669 ms (-11.5%), binary 12,712 vs
  13,304 B.

### Fixed

- Linux `nife://` scheme responses now send the pack-declared `Content-Type`
  header for HTML/CSS/JS/JSON/SVG/image assets, so WebKitGTK applies external
  stylesheets and scripts; the runtime Content-Type regression probe guards it.
- WebFrame build-tree helper and Windows stub staging now follows the compiler
  target directory (`<nifec-dir>/share/nife/native/<target>/`) in both single-
  and multi-config generators, and WebFrame CTest checks are registered only on
  Linux hosts.
- `WebFrame.Run` now loads the default `index.html` entry and closes the host
  with status `2` on immediate `Load` failure; custom entry paths use `Open`
  and `Load` directly.
- Array review fixes preserve NLL behavior for scalar struct fields while
  rejecting owner reads through arrays covered by exclusive struct views;
  generic contextual array literals use already-inferred type arguments; large
  array copies/zeroing use bounded loops, and oversized frames report `E0700`.

### Tests

- Generic-method coverage (issue #7, merged `4171474`): new
  `generic_method_unit` CTest target and 16 C++ unit targets total (26 default
  CTest targets: 16 unit plus 10
  Python-driven); four positive cases on `1d0608d`
  (`tests/cases/generic_methods_basic.nife`, `generic_methods_enums.nife`,
  `generic_methods_bounds.nife`, and `generic_methods_abi.nife`), with review
  fix `f111036` adding the fifth positive case
  `tests/cases/generic_methods_provenance.nife` (exit 42, view-local and
  constructed generic enum/struct bound provenance); 40 new compile-fail
  fixtures (29 new
  `generic_method_*`, 10 new `generic_enum_method_*`, and the reworked
  `generic_method_own_shadow_owner.nife`) with four old rejection fixtures
  removed (`enum_method_own_type_param.nife`,
  `generic_enum_method_own_type_param.nife`,
  `generic_method_own_concrete_owner.nife`, and the renamed
  `generic_method_own_generic_owner.nife`); generated multi-file
  namespace/private (`E0404`) and shared `GenericMethodApi` export-surface
  checks in `tests/applications.py`; generic-method ABI export/C-host probes
  in `tests/struct_abi.py`; and `examples/generics.nife` extended with
  `Box<T>.Zip<U>`. Unit coverage includes own-parameter retention/validation,
  `E0501` scope/shadowing and receiver exclusion, combined substitution/deep
  clones, explicit/inferred calls and argument diagnostics, composite
  cache/recursion/chain behavior, bounds/provenance dispatch, `$mg`
  mangling/identity collisions, reachability/export isolation, unchanged
  layout/ABI classifiers, and interface/impl `E0508` preservation. WP-GM3
  audit at `c1fe533` found no codegen, ABI, or ownership source changes
  needed; its composite-link, export/reachability, ABI/disassembly, and
  ownership/view/bound probes are recorded in `plans/generic-methods.md`.
  Full merged verification on code `1d0608d` (before review source fixes)
  observed full default CTest 26/26 passed (1236.49 s, Wine + isolated Xvfb,
  including `libraries.py` 46 libraries/9 groups),
  `integration` 1219 passed/0 failures with `windows_runtime=yes`, targeted
  `--require-windows` filters `generic_method` 91/0, `generic_enum_method`
  55/0, `generic` 305/0, `enum` 329/0, `method` 253/0, and `ownership` 63/0,
  and `applications.py`, `struct_abi.py`, and `libraries.py` passing
  Linux+Wine. Review fixes landed in `f111036` for view-local and constructed
  generic enum/struct bound provenance; post-fix targeted checks passed 11/11
  unit targets, `--require-windows` filters `generic_method` 93/0 (including
  the new `generic_methods_provenance.nife` case), `generic_enum_method` 55/0,
  `generic` 307/0, `enum` 329/0, `method` 255/0, and `ownership` 63/0,
  `memory_view --no-windows` 123/0, and `applications.py` plus `struct_abi.py`
  passing Linux+Wine. No post-fix full CTest is claimed,
  and native Windows execution remains unverified.
- Option/Result library coverage (issue #16): `tests/libraries/core.nife`
  group program and `tests/cases/option_result_lib.nife` positive case
  (explicit/inferred construction, matching, all methods, nested
  `Option<Result<...>>`, cross-namespace use, and local `Option`/`Result`
  shadowing with qualified `Option.Option`/`Result.Result`; exit 42);
  `tests/libraries.py` catalog/group checks updated to 46 modules and 9
  groups. Verified on Linux and Windows/Wine (native Windows unverified):
  full build 57/57; `tests/libraries.py --nifec build/nifec
  --require-windows` passed 46 libraries/9 groups;
  `tests/run_tests.py --nifec build/nifec --filter option_result
  --require-windows` 25 passed/0 failures; `--filter generic --no-windows`
  213/0 and `--filter enum --no-windows` 301/0; CTest
  `libraries|library_driver` 2/2; installed/staged `share/nife/lib` layout
  Linux and Windows/Wine exit 0. Integrated review found no Option/Result
  source bugs. Full default CTest was not claimed at that milestone; the later
  full merged CTest on `1d0608d` passed 26/26 (1236.49 s) and included the
  46-library/9-group catalog run. The Windows installer catalog cap was removed
  in `1a99cfc` (issue #18).
- Interface/impl/bound coverage (issue #6): new `interface_unit` CTest target
  and 15 C++ unit targets total (25 default CTest targets: 15 unit plus 10
  Python-driven); four positive cases (`tests/cases/interfaces_basic.nife`,
  `interfaces_generics.nife`, `interfaces_enums.nife`, `interfaces_abi.nife`);
  `tests/apps/interfaces_app.nife` plus generated multi-file
  namespace/using/orphan/out-of-scope/private/shared-wrapper checks in
  `tests/applications.py`; 88 new `interface_*`/`impl_*` compile-fail fixtures
  (69/19) covering `E0222`–`E0234` and reused diagnostics, with
  `impl_unsupported.nife`/`interface_unsupported.nife` removed and
  `struct_nested_decl.nife` changed to `E0222`; and
  `tests/interop/interface_abi_exports.nife`/`interface_abi_host.c` with
  `tests/struct_abi.py` checking the `InterfaceScore` export surface. Snapshot
  verification reported focused `interface` 167 passed/0 failures and `impl`
  75 passed/0 failures with `--no-windows`, applications Linux pass plus
  Windows compile, and the `InterfaceScore` export-surface check. Final
  verification on code `5d50172` (later docs/plan commits differ only in
  docs/plans) observed full default CTest 25/25 passed (1196.52 s),
  `integration` 1137 passed/0 failures with `windows_runtime=yes`, and
  targeted `tests/run_tests.py --nifec build/nifec --filter interface
  --require-windows` 171 passed/0 failures with `windows_runtime=yes` under
  Wine and isolated Xvfb; the Windows SDL2 runtime check was skipped because
  `NIFE_SDL2_DLL` was unset, and native Windows execution remains unverified.
  Integrated review source fixes were running separately; these counts cover
  code `5d50172` before those fixes, and no post-fix counts are claimed.
- Enum-method coverage (issue #5): new `enum_method_unit` CTest target and
  14 C++ unit targets total (24 default CTest targets: 14 unit plus 10
  Python-driven); four positive cases (`tests/cases/enum_methods.nife`,
  `enum_methods_abi.nife`, `generics_enum_methods.nife`,
  `generics_enum_methods_abi.nife`); `tests/apps/enum_methods_app.nife`
  with `bounds-method`/`bounds-loop-method`/`bounds-write-method` status-101
  exact-stderr operations; and multi-file namespace/private (`E0404`) and
  shared-wrapper export checks in `tests/applications.py`. Added 33
  compile-fail fixtures (26 `enum_method_*` and 7
  `generic_enum_method_*`) covering `E0402`, `E0403`, `E0405`, `E0406`,
  `E0407`, `E0408`, `E0412`, `E0414`, `E0502`, `E0508`, `E0506`, `E0310`,
  `E0311`, `E0331`, `E0360`, `E0361`, and `E0363`, repurposed
  `enum_member_method.nife`/`enum_payload_method.nife` to `E0403`, and
  removed `generic_enum_method_unsupported.nife`; private `E0404` is covered
  by multi-file unit/app tests because single-file compile-fail cases cannot
  declare two namespaces. Verified on Linux and Windows/Wine (native Windows
  execution remains unverified): focused eight C++ unit targets pass;
  `run_tests.py --filter enum_method --require-windows` 97 passed/0 failures
  (93 passed/0 with `--no-windows`); filtered `generic` 202, `payload` 103,
  `match_guard` 53, `memory_view` 123, `enum` 299 (`--require-windows`), and
  `method` 155 (`--require-windows`); `applications.py --require-windows`
  Linux+Windows pass; `struct_abi.py --require-windows` PASS
  Linux+Windows. That milestone left the full default CTest unclaimed; the
  full default CTest on `5d50172` later passed 25/25 (1196.52 s).
- Match-guard coverage (issue #4): new `match_guard_unit` CTest target and
  13 C++ unit targets total (23 default CTest targets: 13 unit plus 10
  Python-driven); three positive cases (`tests/cases/match_guards.nife`,
  `match_guards_abi.nife`, `memory_view_guards.nife`),
  `tests/apps/match_guards_app.nife` with its registered `bounds-guard`
  operation (status `101`, exact stderr), 16 guard compile-fail fixtures
  including repurposed `match_guard.nife` and `match_expr_guard.nife`
  (`E0310`), and expanded ownership/view/generics/payload-enum unit tests.
  Verified on Linux and Windows/Wine (native Windows execution remains
  unverified): focused six C++ unit targets pass;
  `run_tests.py --filter match_guard --require-windows` passed=55,
  failures=0, `windows_runtime=yes`;
  `run_tests.py --filter memory_view --require-windows` passed=129,
  failures=0; `--no-windows` filters reported enum 224, payload 103, and
  guard 58 with 0 failures;
  `applications.py --require-windows` Linux+Windows pass;
  `struct_abi.py --require-windows` PASS Linux+Windows.
- Local view coverage (`6859834`): new `view_unit` CTest target (then 22
  default targets: 12 C++ unit and 10 Python-driven; now 23 with
  `match_guard_unit`), five positive
  `memory_view_*` cases, 47 `memory_view_*` compile-fail fixtures, and
  `tests/apps/memory_views.nife` with `bounds-view-read`/`bounds-view-write`
  status-101 exact-stderr checks. Verified on Linux and Windows/Wine (native
  Windows execution remains unverified): 12/12 C++ unit targets, filtered
  `run_tests.py --filter memory_view` 122 checks with `--no-windows` and 127
  with `--require-windows` (`windows_runtime=yes`), `applications.py
  --require-windows` Linux+Windows pass, and `libraries.py --no-windows` all
  44 libraries pass.
- Added `webframe_pack`, `webframe_abi`, and `webframe` CTest targets on Linux
  hosts (21 default targets when added, now 23 with `view_unit` and
  `match_guard_unit`: 13 C++ unit targets and 10 Python-driven targets)
  covering deterministic
  scaffold/pack/inspect, event
  framing on Linux and Wine, helper ABI/staging and `DT_RUNPATH`,
  config-relative build-tree staging, Windows stub exports/imports under Wine,
  real WebKitGTK runtime under isolated Xvfb with skip `77` when unavailable,
  and optional `--bench` JSON metrics. The runtime check adds isolated security
  regressions: invalid `nife://` assets are rejected (`asset_rejects`), CSP
  blocks inline/remote scripts and network fetches, remote navigation and new
  windows are denied with zero loopback hits, and a local `ok.html` control
  loads.
- Extended Windows installer/portable checks for latest `compiler` payload
  `bin/nifeweb-pack.exe` + `share/nife/native/windows-x64/nifeweb.dll` and
  legacy-release absence, library-driver `--native-dir`/installed staging
  checks, ELF/PE import unit fixtures, and `tests/README.md`.
- Added `ownership_unit`, `vector_call_fold.nife`, `str_equal_masks.nife`, and
  `check_vector_call_fallback` opcode probes for vector fallback/trap parity
  and string-fact clearing.
- Ownership coverage for WP1.2: expanded `ownership_unit` and added
  `ownership_flow.nife`/`ownership_transfer.nife` plus 17 `ownership_*`
  compile-fail cases covering owned/`mut` parameters, `drop`, reassignment,
  nested-scope moves, branch/loop/match/short-circuit joins, pending argument
  borrows, and the updated diagnostics; `tests/apps/ownership.nife` adds
  `bounds-reassign`, `bounds-drop`, `bounds-alias`, and `bounds-loop` checks.
- Generics G1/G2 coverage (`b419d66` G2c): new `generics_unit` CTest target;
  7 positive `generics_*.nife` cases including expanded `generics_enums.nife`
  for `Option`/`Result`/tagged/unit/nested/container payload enums; 76
  `generic_*.nife` compile-fail cases (48 G1 plus 28 new `generic_enum_*`);
  generic clone/layout/match/ABI unit checks; multi-file
  `generics_lib`/`generics_app` privacy/ambiguity checks and shared
  `GenericApi` wrapper using generic `Option`/`Result` enums with only the
  plain export in ELF `.dynsym`/PE `.edata`; and `tests/libraries.py`
  compile/run of `examples/generics.nife`. Focused G2c `--require-windows`
  runs reported `generic` 189, `payload` 103, and `enum` 223 checks;
  applications and libraries passed Linux and Windows/Wine. Clean integrated
  Release at `09c045e` passed 20/21 default CTest targets with Wine disabled
  (`integration` 630 checks), and `struct_interop` passed separately with
  Wine.
- Fixed-array Wave 1 verification: fresh Release build completed; the 13
  `*_unit` CTest targets passed, array fixtures 87/0 with Linux + Wine,
  application checks passed on Linux, and the large repeat-array executable
  is 1000 bytes and returns the expected value. A 1 GiB stack-frame case
  reports `E0700`.
  Full integrated CTest passed 28/28 in 1318.78 seconds; native Windows is
  unverified.
- Owned-fields Wave 2 verification: new `owned_field_unit` CTest target
  (20 C++ / 32 default CTest targets registered) covers Move/ABI
  classification, array classification, lazy internal helper omission and
  shared export isolation; positive cases `owned_drop_order.nife`,
  `owned_transfer.nife`, `owned_try.nife`, and `owned_partial.nife` exercise
  reverse drop order, pointer reuse, field/element drop-replace, by-value
  transfer, early `try` cleanup, and partial array construction cleanup;
  `owned_fields_app` runs on Linux and Windows/Wine plus four bounds
  operations with status `101`/exact array stderr; 16 `owned_*` compile-fail
  fixtures cover `E0600`/`E0603`/`E0363`/`E0373`/`E0385`/`E0393`/`E0426`/
  `E0503`/`E0609`/`E0610`/`E0702`/`E0704` and field/element loan and
  drop cases. Verification on this branch: all 20 C++ unit binaries passed;
  `run_tests.py --require-windows` 1381 passed/0 failures
  (`windows_runtime=yes`), `applications.py --require-windows` Linux+Windows
  pass, `libraries.py --require-windows` 46 libraries/9 groups pass both,
  `struct_abi.py` PASS Linux+Windows, and the owned-buffer stress fixture
  passed 128 iterations on Linux. Copy-only baseline binaries are unchanged
  (40/52 exact hashes); the 12 buffer-bearing baseline fixtures differ
  intentionally because dropped/moved buffer slots are now zeroed/owned.
  Native Windows execution remains Wine-only.
- Installation Manager verification: Linux helper fixture suite passes;
  stable GitHub downloads installed compiler plus `Ppm` and dependency
  `Graphics` in an isolated root. Under private Xvfb, the Linux manager
  AppImage fetched releases/catalog through WebFrame IPC and installed a
  toolchain from a local fixture through its GUI. Windows manager/setup lifecycle
  tests passed under Wine, including per-user and machine-wide setup,
  checksum/path rejection, and uninstall preserving toolchains. A private-Xvfb
  click-through also installed
  a compiler from a local fixture release through the Windows GUI. Native
  Windows/UAC verification remains unclaimed. New manager assets have not been
  published; `v0.8.1` tags/assets remain unchanged.

## [0.8.1] - 2026-12-20

### Added

- Structs M3.3: payload enums with positional payload fields and deterministic
  tag/payload layout, immutable by-value binding patterns, and `match`
  expressions returning scalars, `str`, structs, or payload enums.
- Diagnostics `E0426`–`E0434` for payload declarations and layout, payload
  construction and pattern shape, binding rules, match-expression result and
  arm-body restrictions, and deferred match guards; `E0425` is retired.
- Internal System V `MEMORY` and Windows by-reference/sret lowering for payload
  enums and structs containing them; payload enums remain rejected at the C ABI
  boundary.
- `Arena` library: fixed-capacity checkpoint allocations over one owned buffer
  slab (`Create`, `Alloc`, `AllocZeroed`, `Mark`, `ResetTo`, `Reset`, `Used`,
  `Capacity`). It is an ergonomics library, not a measured performance win.
  The library catalog now holds 43 libraries in 8 groups.
- Language roadmap plans for the memory model, generics, an optimizing IR, and
  the best-language scoreboard, plus baseline memory benchmarks (`mem_moves`,
  `mem_view_copy`, `mem_slice_copy`, and the paired frame baseline/arena
  fixtures).
- `CHANGELOG.md` plus `packaging/release_notes.py`: each GitHub release now
  uses its curated changelog section instead of an empty auto-generated body.

### Performance

- Pass 73: loop-invariant vector constants are hoisted into spare XMM
  registers, vector block counts are precomputed in 64-bit GPRs, fused
  power-of-two div/mod accumulation is shortened, and simple scalar guard
  functions return before the prologue on their fast path.
- Full-suite runtime 383.823 -> 378.357 ms (-1.42%) against the pre-pass-73
  baseline with identical outputs and artifact hashes: `cond` -13.0%, `divpow`
  -12.1%, `fib` -24.0%, `loop` -4.0%.
- The Rust `bytescopy` oracle now keeps all 30 copy/move rounds with per-round
  `black_box`; the head-to-head result is Nife faster on runtime geomean
  (Rust/Nife 1.05x) with 7 Nife wins, 4 Rust wins, and 4 ties.

### Fixed

- Removed the transitional `Pattern` expression adapter; codegen and tests
  consume `Pattern` fields directly.

### Tests

- Added payload-enum, binding-pattern, and match-expression coverage across
  Linux and Windows/Wine: new unit target `payload_enum_unit`, positive cases,
  an application with bounds checks, and 52 new negative fixtures plus
  repurposed `enum_unsupported.nife`/`match_payload_pattern.nife`.
- Full `tests/run_tests.py --require-windows` 528 passed; applications and
  `struct_abi.py` passed on Linux and Windows/Wine; CTest now has 16 default
  targets (9 C++ unit, 7 Python-driven) plus optional OpenGL/Vulkan tests.
- Windows installer expanded to an 8-release catalog (0.8.1 latest plus
  granular 0.8.0/0.7.0/0.6.2/0.6.1/0.6.0 and bundles for 0.5.0/0.4.0).

### Notes

- Windows runtime testing is verified through Wine; native Windows hardware
  execution is still unverified.
- AUR publication remains on hold until credentials are configured.

## [0.8.0] - 2026-12-20

### Added

- Value-struct M2a internal by-value parameters and returns with platform
  aggregate ABI (System V and Windows), plus nested and `str` fields.
- Value-struct M2b numeric-only structs across the C ABI: export by-value
  signatures, native `extern` by-value/pointer calls, and the C interop test
  harness (`tests/struct_abi.py`).
- Struct methods and `this` (M3.1): read-only and `mut` receivers, implicit
  fields, nested-field lvalues, visibility, recursion, and methods excluded
  from exports and entry points.
- C-like enums and statement `match` (M3.2): nominal 4-byte discriminants,
  explicit/automatic values, enum equality/ternary/fields/methods,
  exhaustive multi-pattern `match` with optional `else`, arm scopes/drops,
  `alwaysReturns`, and enum C ABI rejection.
- Rust-gap phases 1-2: exact constant propagation, bounds/alias proofs and
  reseeding, fused div/mod and quotient cache, `test` mask compares, SSE2
  loop and byte-buffer vectorization, direct register updates, and 4x16-byte
  SSE2 buffer copy/move unrolling.

### Performance

- Pass 70-72 runtime work: 64-bit magic division, pure RHS scratch lowering,
  non-loop callee-saved register placement, direct register parameter setup,
  and `Sort` radix cleanup.
- Full-suite runtime 400.835 -> 387.077 ms (-3.43%) across the pass 71-72
  batch; `magicdiv64` -50.5%, `i64fmt` -26.3%, `sort` -16.4%,
  `resize` -13.6%, `wav` -10.9%, `collections` -10.2%.

### Fixed

- Revalidated bounds proofs after index evaluation so side-effecting index
  calls cannot reuse stale buffer-length facts.
- Unified enum/struct/function/builtin lookup, cross-kind ambiguity handling,
  private-type visibility, and enum test failure codes.
- Hardened the shared-library export table and `Main`-named method regressions.

### Tests

- CTest expanded to 15 targets with new `method_unit` and `enum_match_unit`
  targets; full non-GPU CTest 15/15 and `run_tests.py` Linux + Windows/Wine
  coverage.
- Windows installer expanded to a 7-release catalog (0.8.0 latest plus
  granular 0.7.0/0.6.2/0.6.1/0.6.0 and bundles for 0.5.0/0.4.0).

## [0.7.0] - 2026-12-20

### Added

- Value structs M1: declarations, aligned layout, positional construction,
  field access, local value copies/nesting, and `in`/`ref` parameters.
- Struct documentation and constructor/function lookup fix.

### Performance

- Pass 69: iterative rel32-to-rel8 branch relaxation with dead jump removal
  and fixup compaction, shrinking generated binaries by ~8.4% at equal
  outputs.
- Linux `nifec` packages statically link the C++ runtime on GCC/Clang builds.

### Tests

- CTest expanded to 11 targets; Windows installer expanded to a 6-release
  catalog including granular 0.6.2.

## [0.6.2] - 2026-12-19

### Added

- Two-slot medium/large buffer allocator cache, unsafe-gated
  `Buffer.NewUninitialized`, and a fifth loop register (R15).
- Head-to-head Nife vs Rust benchmark harness (`tests/rust_parity.py`) with
  15 equivalent fixtures.
- Native SSE2 JSON string scanning, SWAR JSON number/key scans, and exact
  string-literal length/byte folding.
- Hardware float math (`F64.Sqrt`/`F64.Abs`), negative float literal folding,
  and exact power-of-two float division lowering.
- Hardware `bswap` for `U32`/`U64` and inlined `Endian` bounds checks.
- CSV pair-loop single-word reads and a Win64 RDI/RSI preservation fix.

### Performance

- Passes 63-68: canonical loop-induction and relative buffer-length bounds
  proofs, native whitespace trim scans, JSON scanners, hardware math,
  `Endian` bswap, and CSV single-load pair scanning.
- Hardware math and string folding delivered `strlen` -86.5%, `floatmath`
  -84.0%, `floatops` -24.9%, and `endian` -40.2% against their pass baselines.

### Fixed

- Bounds proof epoch revalidation after side-effecting index expressions.
- Plus-guard offset overflow budgeting in loop bounds proofs.
- Preserved Win64 RDI/RSI in the CSV pair scanner.

### Tests

- CTest expanded to 10 targets with Rust parity, loop-bound, JSON scan, float,
  and CSV oracle coverage; full run Linux + Windows/Wine and libraries pass.

## [0.6.1] - 2026-12-19

### Added

- Native CSV count/field scanners, native SSE2 whitespace trim scanning, and
  compact JSON delimiter fast paths.
- SIB indexed buffer addressing, multiply-by-constant strength reduction, and
  compile-time bounds-check elision for provable loops/constants.
- Two-digit decimal formatting and lean stdout write fast paths for console
  output.
- Native codec helpers and Path/trim/example optimizations, including
  zero-copy `Str.Find`/`Buffer.Find`.

### Fixed

- Negative literal folding and column-width boundary handling in new codecs.

### Tests

- Pass 59-62 focused and full suites passed Linux + Windows/Wine; 10/10 CTest
  and libraries both targets.

## [0.6.0] - 2026-12-19

### Added

- Library catalog with `using` imports and granular Windows package
  components for every module.
- Small-buffer free-list allocator, shared-library cache spinlock, and
  zeroed `Buffer.New` reuse.
- Register allocation for up to five hot loop locals and bounded pure-function
  inlining.
- SSE2 string length, equality, case-fold compare, first-byte scanning, and
  buffer compare/copy/move paths.
- Native statistics MinMax/Mean/compensated Variance, JSON whitespace helpers,
  reverse string scans, zero-copy Path helpers, and constant-time civil-date
  conversions.
- Vulkan 3D renderer, engine plugins, software drawing/audio/image/JSON/codec
  libraries, and package index submissions.

### Performance

- Passes 40-52 focused on collection header/loop cleanup, graphics spans,
  codec/JSON/UTF-8/audio/CSV hot paths, 64-bit magic division, word buffer
  operations, SSE2 bulk helpers, and buffer reuse; all outputs verified on
  Linux and Windows/Wine.

## [0.5.0] - 2026-12-18

### Added

- Initial public Nife release: C++20 compiler emitting static x86-64 ELF64 and
  Windows PE32+ binaries without LLVM, external linker, or separate runtime
  for standalone programs.
- Built-in console/file I/O, owned buffers, UTF-8 strings, C ABI shared
  libraries and native `extern` calls, library documentation, examples, and
  engine host.
- Linux, Nix, Arch, Debian, AppImage, RPM, portable Windows, and Windows
  installer packaging, plus Homebrew/package index notes.

### Notes

- Windows runtime checks are performed under Wine in CI/local tests; AUR
  publication is on hold.

[Unreleased]: https://github.com/DauphinDM/nife/compare/v0.9.0...HEAD
[0.9.0]: https://github.com/DauphinDM/nife/compare/v0.8.4...v0.9.0
[0.8.4]: https://github.com/DauphinDM/nife/compare/v0.8.3...v0.8.4
[0.8.3]: https://github.com/DauphinDM/nife/compare/v0.8.1...v0.8.3
[0.8.1]: https://github.com/DauphinDM/nife/compare/v0.8.0...v0.8.1
[0.8.0]: https://github.com/DauphinDM/nife/compare/v0.7.0...v0.8.0
[0.7.0]: https://github.com/DauphinDM/nife/compare/v0.6.2...v0.7.0
[0.6.2]: https://github.com/DauphinDM/nife/compare/v0.6.1...v0.6.2
[0.6.1]: https://github.com/DauphinDM/nife/compare/v0.6.0...v0.6.1
[0.6.0]: https://github.com/DauphinDM/nife/compare/v0.5.0...v0.6.0
[0.5.0]: https://github.com/DauphinDM/nife/releases/tag/v0.5.0
