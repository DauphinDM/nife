# Driver library prefix resolution

## Goal

Load a real library file `<Name>.nife` when an input only declares a
subnamespace under that library root (for example `namespace Top.Client;` with
`using Top;`), while keeping existing whole-namespace import behavior when no
matching library file exists.

## Findings

- `src/driver/driver.cpp` adds every input file namespace to `provided`, queues
  the first `using` path segment as a library root, and skips a root whenever a
  provided namespace starts with `<root>.`.
- The covered-namespace skip happens before resolving/checking
  `<root>.nife`, so `namespace Foo.Client; using Foo;` reports
  `E0470 unknown import target 'Foo'` even when `Foo.nife` exists in
  `--lib-dir` or the default library directory. Explicit `--lib Foo` fails the
  same way, and a separate input declaring `namespace Foo.Internal;` triggers
  the same skip.
- Existing behavior to preserve: exact provided root namespaces skip
  auto-loading, missing-library diagnostics for uncovered roots, selective and
  alias forms, transitive/cyclic loading, `namespace A.B;` + `using A.B;`
  without `A.nife`, and `namespace PathLib.PathNamed; using PathLib;`.

## Fix

In the driver library loop, resolve the library directory and check for
`<name>.nife` before applying the covered-by-provided-namespace skip. Skip only
when the root is covered by a provided subnamespace and no library file exists;
when the file exists, validate and load it as requested. Keep exact
`provided.contains(name)` skipping unchanged so explicit source files that
declare the root namespace still win.

## Scope and ownership

- Source: `src/driver/driver.cpp`.
- Tests: `tests/library_driver.py`.
- Docs: `tests/README.md`, `lib/README.md`, `README.md`, `CHANGELOG.md`,
  `plans/driver-library-prefix.md`, `plans/README.md`.
- Non-goals: frontend import resolution, multi-directory search, installer or
  library catalog changes.

## Acceptance checks

- Configure/build Release:
  `cmake -S . -B build -DCMAKE_BUILD_TYPE=Release && cmake --build build --parallel 8`.
- `python3 tests/library_driver.py --nifec build/nifec`.
- `ctest --test-dir build -R imports_unit`.
- Focused `tests/run_tests.py --nifec build/nifec --filter import --no-windows`
  and relevant `tests/applications.py` checks (or full `--no-windows` if
  practical).
- New `tests/library_driver.py` coverage: auto-load for `namespace Top.Client; using Top;`
  compile/run, explicit `--lib Top` for a `namespace Top.Client;` source without
  `using Top`, multi-file `namespace Top.Internal;` + `using Top;`, selective
  `using Top.Get;`, alias `using Top as T;`, whole-namespace
  `namespace A.B; using A.B;` regression with no `A.nife` plus explicit
  `--lib A` covered-namespace missing-file skip, and Windows target compile
  coverage.

## Assumptions and risks

- Library lookup remains the existing single resolved directory: explicit
  `--lib-dir` when given, otherwise the toolchain default directory.
- Explicit `--lib` uses the same covered-namespace skip when no library file
  exists; an existing file now loads instead of being skipped.
- Native Windows execution remains unverified beyond compile checks.
