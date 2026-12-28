# Module imports (M5 implementation record)

Contract and diagnostics are in `plans/language-expressiveness.md` under M5.

## Decisions

- AST uses `UsingDecl { path, alias, loc, kind, target }`; all pre-existing
  `usings` metadata becomes `std::vector<UsingDecl>` so parser copies, generic
  clones, and driver loading carry selective imports and aliases unchanged.
- Parser accepts `using QualifiedName [as Identifier];` without adding a new
  keyword (`as` already exists). Alias syntax errors report `E0473`; malformed
  import paths report `E0470`/`E0202`.
- Sema resolves every unique file import list after symbols/templates are
  registered and before layouts/bounds/body checks. Each entry is annotated as
  whole namespace, selective symbol (qualified key), namespace alias, or
  invalid. Whole imports keep the existing namespace ordering; selective
  imports follow whole imports; aliases participate only in explicit qualified
  paths. Duplicate simple names from selective imports/whole imports report
  `E0472` eagerly, while existing whole-vs-whole ambiguity diagnostics stay
  unchanged (`E0332`).
- Alias validation rejects duplicate aliases, keyword/builtin type names,
  `std`, and visible declarations in the file namespace (`E0473`). Using an
  alias as an import path target or unqualified type/expression reports
  `E0474`.
- Selective import checks public visibility for functions, structs, enums,
  templates, interfaces, and constants; missing symbols/prefixes report
  `E0470`, private symbols `E0471`.
- Driver queues the first path segment of every import as the library root
  (except `std` and namespaces already provided), preserving `--lib`,
  `--lib-dir`, cycle deduplication, and namespace matching.
- Constants and all sema lookups share `src/frontend/imports.h` helpers.

## Fallback/assumptions

- Specialist subagents were unavailable in this environment for the previous
  milestones; conductor implements and self-reviews. Native Windows execution
  remains Wine-only.

## Verification

- Build `build` (`cmake --build build -j4`): passed.
- `ctest --test-dir build -R 'imports_unit|const_eval_unit|enum_method_unit|generics_unit'`: 4/4 passed.
- `run_tests.py --nifec build/nifec --filter import --require-windows`: 53 passed / 0 failures (`windows_runtime=yes`).
- Regression filters `--require-windows`: `generic` 315/0, `enum` 329/0, `const` 87/0.
- Full Linux `run_tests.py --no-windows`: 1338 passed / 0 failures (131 Windows executions skipped).
- All 23 unit binaries passed; `library_driver.py` passed.
- `libraries.py --require-windows`: 47 libraries/10 groups on Linux and Windows/Wine.
- `applications.py --no-windows`: Linux checks and Windows compile passed.
- `applications.py --require-windows`: Linux and Windows/Wine application checks passed.
