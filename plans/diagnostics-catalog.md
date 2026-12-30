# Diagnostic code catalog and allocation plan

Status: proposed. Scouted on `dev/diagnostics-catalog` at `321aab1`; this plan changes no compiler source. It establishes a small active-code registry and a documented allocation ledger so upcoming language work can add diagnostics without collisions or behavior drift. Issue #6 supplies `E0222`–`E0234`, issue #7 keeps `E0501`–`E0507`, `E0508` (previously narrowed by `plans/interface-generic-methods.md` to const own parameters on interface/impl methods) is retired with no emitters after [Interface and impl const generic method parameters](interface-const-method-params.md) and is not repurposed, issue #8 owns arrays (`E0700`–`E0704`), and issue #9 owns classes (`E0800`–`E0810`).

## Goal

Give Nife one lightweight, compiler-internal catalog of active diagnostic codes and metadata, migrate every emitter to typed catalog IDs, and document reserved code ranges for planned language features. Existing diagnostic codes, message text, diagnostic ordering, stderr formatting, exit status, and runtime bounds behavior (status `101` with exact stderr) must remain unchanged.

The intended result is a source of truth that answers three questions without adding tooling or dependencies:

1. What active code represents this error, and which subsystem owns it?
2. Which codes are retired or reserved and must not be reused?
3. Which range may an upcoming feature use without colliding with current or planned work?

## Current findings and evidence

- `src/support/diagnostics.h` is 52 lines. `Diagnostic` stores `SourceLoc`, `std::string code`, and `std::string message` and prints exactly `path:line:col: error[<code>]: <message>\n` (`src/support/diagnostics.h:18-26`). `Diagnostics` accumulates diagnostics in order, counts errors, exposes `items()`, and has single-path and multi-path print overloads (`:28-50`). There is no code table, lookup, or validation.
- At `321aab1`, source contains 138 unique four-digit codes across 422 string literals in `src/`: lexer 11 sites/8 codes, parser 65/18, sema 321/111, ownership 19/5, and codegen 6/3 (`E9001`–`E9003`). Codes are scattered and some layers emit codes whose meaning belongs to another subsystem; for example the parser emits `E0408`, `E0414`, `E0426`, `E0431`, `E0433`, `E0434`, `E0501`, and `E0611`.
- Current active code families are:
  - `E01xx`: lexical errors, `E0100`–`E0107` (8).
  - `E02xx`: syntax/declarations, `E0200`–`E0205`, `E0207`, `E0210`, `E0212`, `E0220`–`E0221` (11). `E0210` currently covers unsupported `interface`/`impl` items and nested declarations; #6 retires it.
  - `E03xx`: names, types, calls, entry points, call-mode/borrow checks, and C ABI/native boundaries (68). `E0372` and `E0374` are retired. `E0360`–`E0363` and `E0370`–`E0376` overlap source ownership/borrow concepts even though they are emitted by sema.
  - `E04xx`: structs/enums/methods/patterns/matches, `E0401`–`E0408`, `E0410`–`E0414`, `E0416`, `E0420`–`E0424`, `E0426`–`E0434` (28). `E0425` is retired; `E0434` was repurposed for `else` guards.
  - `E05xx`: generics, `E0501`–`E0507` (7) current; `E0508` was the eighth code at `321aab1` and is now retired, never emitted or reused.
  - `E06xx`: ownership/view flow, `E0600`–`E0611` (12).
  - `E90xx`: internal codegen errors, `E9001`–`E9003` (3).
- Parser diagnostics go through `Parser::errorAt`/`errorHere` (`src/frontend/parser.cpp:159-165`) and several direct `diags_.error` calls. Sema diagnostics go through `Sema::reportError` (`src/frontend/sema.cpp:136-141`), which appends `" (in generic instantiation '<context>')"` when an instantiation context is active. Ownership collects pending strings, sorts by `(seq, code string)`, filters duplicates against existing `Diagnostic::code` strings and earlier pending items, applies a move-diagnostic priority, and finally calls `sema.reportError` (`src/frontend/ownership.cpp:841-978`). Exact message text and ordering matter.
- The driver prints compiler diagnostics through `diags.print(std::cerr, opts.inputs)` and returns `1` on parse/sema/codegen errors (`src/driver/driver.cpp:548-563`). Runtime bounds failures are separate: `runtime_memory.cpp` emits exact messages such as `buffer index out of bounds\n`, `string index out of bounds\n`, `negative buffer length\n`, and `buffer allocation failed\n` and exits `101` (`src/codegen/runtime_memory.cpp:10-16`, `:185-187`, `:268`, `:294`, `:475`, `:2948`). `tests/applications.py:850-884` asserts status `101` and exact stderr for the bounds operations. These runtime messages are not compiler diagnostics and must not enter the catalog or change.
- Existing negative tests rely on code presence: `tests/run_tests.py:1966-1978` checks `expect-error` code appears in stderr; unit tests compare `Diagnostic::code` strings through helpers such as `hasCode`/`findDiagnostic`. Existing message behavior is also exercised by the full suite, and exact stderr is asserted by applications.
- The build is C++20 CMake with an explicit `nife_core` source list (`CMakeLists.txt:17-33`), no third-party dependencies, and 24 default CTest targets at `321aab1` (14 C++ unit targets plus 10 Python-driven targets; `CMakeLists.txt:231-275`).
- Planned diagnostics that the catalog must respect:
  - **#6 traits/interfaces/bounds** (`plans/traits-interfaces.md` on `dev/traits-interfaces`, plan commit `b29e1b9`): new `E0222`–`E0234`; retires `E0210`; existing codes are reused elsewhere.
  - **#7 generic methods** (`plans/generic-methods.md` on `dev/generic-methods-plan`, plan commit `3a03a97`): reuses `E0501`–`E0507`; `E0508` was the own-parameter rejection at `321aab1`, later narrowed by `plans/interface-generic-methods.md` to const own parameters on interface/impl methods (non-const own type parameters are supported on interface required/default and impl methods), and is now retired with no emitters after [Interface and impl const generic method parameters](interface-const-method-params.md). At `321aab1`, four struct/enum E0508 rejection sites exist in `src/frontend/sema.cpp:1033-1036`, `:1104-1108`, `:4607-4612`, and `:4642-4647`; #7 removed those struct/enum rejections and `interface-generic-methods.md` narrowed interface/impl use to const parameters; the const follow-up removed the last two emitters, so `E0508` is now retired and must not be reused. The class/RC plan's mention of `E0508` for class methods is stale under #7.
  - **#8 arrays**: reserves `E0700`–`E0704`.
  - **#9 classes**: reserves `E0800`–`E0810`. The existing `plans/classes-rc.md` on `dev/classes-rc-plan` still mentions `E0701`–`E0710`; that `E07xx` assignment is mistaken and is being corrected by #9. `E07xx` belongs to arrays, not classes.

## Scope and non-goals

In scope:

- A header-only active diagnostic catalog with typed IDs and minimal metadata.
- Typed `Diagnostics::error` plus migration of all compiler emission helpers and literal sites (`lexer`, `parser`, `sema`, `ownership`, and `codegen` internal errors).
- A durable Markdown block map, retired-code list, allocation rules, and reservation table in `src/README.md`.
- A new `diagnostic_catalog_unit` test target and verification of exact existing behavior, including compile-fail stderr and runtime bounds status `101`.

Out of scope:

- Rewording, shortening, or templating any diagnostic message; adding notes, help text, source excerpts, carets, warning severities, JSON diagnostics, or localization.
- Renumbering active codes, reusing retired codes, or changing existing test directives.
- Implementing #6, #7, #8, or #9, or adding their planned codes to the source registry before those features emit them.
- Changing parser/sema/generics/ownership behavior or error recovery.
- Changing runtime bounds messages, exit status `101`, runtime helpers, ABI, libraries, or applications.
- Adding third-party dependencies, a code generator, a documentation build step, or a new library translation unit.

## Design

### Active registry and metadata

Add `src/support/diagnostic_catalog.h`, a header-only C++20 file with no dependencies beyond the standard library and no link-time cost beyond its inline data. It defines:

- `DiagnosticId`, a scoped enum with one enumerator per active code, named exactly like the code (`E0100`, `E0310`, …), so call sites and reviews remain greppable.
- `DiagnosticArea`, a small subsystem classification used for metadata browsing and review grouping (lexical, syntax, names/types, aggregates, generics, ownership, internal; `interface` may be added by #6 when its codes land).
- `DiagnosticInfo { DiagnosticId id; std::string_view code; DiagnosticArea area; std::string_view note = {}; }` and `inline constexpr std::array<DiagnosticInfo, N> kDiagnosticCatalog`.
- `diagnosticText(DiagnosticId)` and `findDiagnosticInfo(std::string_view)` as simple constexpr linear lookups over the small table. No map, allocation, generated file, or message template is needed.
- Compile-time or unit-test checks that catalog codes are unique, well formed (`E` plus four digits), and that every `DiagnosticId` has exactly one entry.

The source registry contains **active emitter codes only**. Retired and reserved codes stay in the documentation ledger, not in `DiagnosticId`; therefore code cannot accidentally emit a retired or reserved code through the typed API. A short optional `note` records scope exceptions; `E0508` is now retired and never enters the registry or receives a scope note. Code metadata does not duplicate full diagnostic prose, which remains in the emitters and docs; this avoids a second message-maintenance surface.

### Diagnostics API

Modify `src/support/diagnostics.h` to add `Diagnostics::error(SourceLoc, DiagnosticId, std::string)`, storing `std::string(diagnosticText(id))` in the existing `Diagnostic::code` field. `Diagnostic`'s fields, `Diagnostic::print`, `Diagnostics::items()`, `errorCount()`, `hasErrors()`, and both print overloads remain source- and byte-compatible. Error count and insertion order remain unchanged; `Sema::reportError` remains the only place that appends the generic-instantiation suffix.

During migration only, keep the existing string-taking `Diagnostics::error` and `Sema::reportError` overloads so parallel packages can land without breaking un-migrated callers. The final cleanup package removes those temporary overloads; after cleanup the compiler cannot emit an unregistered string code.

### Emission-site migration

- **Parser/lexer:** change `Parser::errorAt`/`errorHere` to take `DiagnosticId`, and convert lexer direct calls, `expect` (`DiagnosticId::E0200`), and all other parser calls to `DiagnosticId` enumerators. Messages, locations, recovery, and `E0210` behavior stay identical.
- **Sema:** change `Sema::reportError` to take `DiagnosticId`, keep the generic instantiation suffix exactly as is, and convert all sema literals. Keep a temporary string overload solely until ownership migrates.
- **Ownership:** change `PendingDiag::code` and `addDiag` to `DiagnosticId`. Preserve pending order by sorting with `(seq, diagnosticText(code))`, preserve the priority rank (`E0373` > `E0600` > `E0603`), preserve duplicate keys against existing `Diagnostic::code` strings, and call the typed `sema.reportError`. Do not change pending diagnostic selection or text.
- **Codegen:** map the six internal `E9001`–`E9003` call sites to `DiagnosticId`; do not edit runtime files.

### Documentation ledger and allocation policy

Add a "Diagnostic catalog and code allocation" section to `src/README.md` (installed with the existing source documentation; no new docs hierarchy) and link it from `plans/README.md`. The section contains the active block map, retired list, allocation rules, and the reservation table below. The rule set is:

1. Active codes are never renumbered. Retired or repurposed codes are never reused for a different condition.
2. A reserved range is only a reservation. Do not add its codes to `DiagnosticId` or emit them until the owning feature lands; landing work adds catalog entries for the codes it actually emits.
3. New diagnostics for an existing feature use that feature's documented block/subrange or reuse a code only when the condition is identical. Unlisted gaps in old blocks (for example `E03xx` or `E04xx` gaps) are not automatically free; allocate them in the table first.
4. New feature families take a new disjoint block before `E9000`. `E9000`–`E9999` is internal compiler errors only and never language-feature space.
5. A change that adds, retires, or changes the scope of a code updates `diagnostic_catalog.h`, the ledger, affected tests/fixtures, and active docs together. Historical plan text stays historical.
6. `E0508` was active for struct/enum/interface method rejection at `321aab1`, became interface/impl const-own-parameter-only after #7 and `plans/interface-generic-methods.md`, and is retired after [Interface and impl const generic method parameters](interface-const-method-params.md) with no emitters; never emit or reuse it. Classes (#9) use `E0800`–`E0810`, never `E07xx` or `E0508`, and must follow #7's generic-method rules.
7. `E0210` is active at `321aab1` and retires in #6; after #6, #6 updates the catalog/ledger so `E0210` is not emitted and nested declarations use `E0222`.

Current active map at `321aab1` (138 codes; updated below for later `E0508` retirement):

| Block | Active codes | Notes |
| --- | --- | --- |
| `E01xx` | `E0100`–`E0107` | Lexer and literal diagnostics. |
| `E02xx` | `E0200`–`E0205`, `E0207`, `E0210`, `E0212`, `E0220`–`E0221` | Syntax, declarations, library filename, block braces. `E0210` retires in #6; `E0222`–`E0234` are reserved for #6. |
| `E03xx` | `E0301`–`E0308`, `E0310`–`E0336`, `E0340`–`E0344`, `E0350`–`E0354`, `E0360`–`E0363`, `E0370`–`E0371`, `E0373`, `E0375`–`E0376`, `E0380`–`E0385`, `E0390`–`E0394`, `E0396`–`E0397` | Names/types/calls/entry rules, call-mode/borrow checks, C ABI/native boundaries. `E0337`, `E0372`, and `E0374` are retired. |
| `E04xx` | `E0401`–`E0408`, `E0410`–`E0414`, `E0416`, `E0420`–`E0424`, `E0426`–`E0434` | Structs, enums, methods, patterns, matches. `E0425` is retired; `E0434` is `else`-guard rejection. |
| `E04xx` | `E0440`–`E0443`, `E0450`–`E0452` | Rich patterns and prefix `try` (operand, return compatibility, guard). |
| `E05xx` | `E0501`–`E0507` | Generics. #7 reuses `E0501`–`E0507`; `E0508` is retired (previously const own interface/impl parameters only) and is not repurposed. |
| `E06xx` | `E0600`–`E0611` | Ownership and local-view flow. |
| `E07xx`, `E08xx` | none active | Reserved below. |
| `E90xx` | `E9001`–`E9003` | Internal codegen errors; never feature codes. |

Planned and reserved allocations (no collisions with active codes or each other):

| Range | Feature / issue | Reservation details |
| --- | --- | --- |
| `E0210` | #6 retirement | Retired when #6 lands; do not reuse. |
| `E0222`–`E0234` | #6 traits, interfaces, bounds, impl dispatch | 13 codes reserved by #6; `E0213`–`E0219` and `E0235`–`E0299` remain unallocated. |
| `E0501`–`E0507` | #7 generic methods | No new codes: `E0501`–`E0507` are reused; `E0508` is retired after [Interface and impl const generic method parameters](interface-const-method-params.md) and never reused. `E0509`–`E0599` remain unallocated. |
| `E0700`–`E0799` | #8 arrays and slices | #8 reserves `E0700`–`E0704`; `E0705`–`E0799` stays reserved for arrays/slices follow-ons. This supersedes the mistaken class use of `E07xx`. |
| `E0800`–`E0899` | #9 classes and deterministic RC | #9 reserves `E0800`–`E0810`; `E0811`–`E0899` stays reserved for class/RC follow-ons. |
| `E0900`–`E0999` | Compile-time evaluation and const generics | Reserved for const expressions/constants, const evaluation, and const parameters. |
| `E1000`–`E1099` | Generic containers and iterators | Reserved for owned/generic collections, iterators, and container-specific checks. |
| `E1100`–`E1199` | General patterns and destructuring | Reserved for wildcard/nested/typed/or patterns and destructuring beyond current enum binding patterns. |
| `E1200`–`E1299` | Closures, delegates, and function values | Reserved for closure/delegate syntax, captures, and callable checks. |
| `E1300`–`E1399` | Future error conversions | Reserved for extensions beyond prefix `try`. |
| `E1400`–`E1499` | Modules, visibility, and package imports | Reserved for module declarations, import/export visibility, and package boundaries. |
| `E9000`–`E9999` | Internal compiler errors only | Existing `E9001`–`E9003`; never allocate user-language diagnostics here. |

## Work packages and dependency waves

Each package has one accountable specialist and disjoint write ownership. No package edits another package's files in the same wave.

### Wave 1 — catalog foundation

**WP1 — Diagnostic catalog core and unit target** (specialist: `orchestra-implementer`, diagnostics core).

Owned files: `src/support/diagnostic_catalog.h` (new), `src/support/diagnostics.h`, `tests/unit/diagnostic_catalog_tests.cpp` (new), `CMakeLists.txt` (only add `diagnostic_catalog_tests` to the unit target loop and `diagnostic_catalog_unit` to the CTest registrations).

- Add `DiagnosticId`, `DiagnosticArea`, `DiagnosticInfo`, the 138 active entries, constexpr lookups, and uniqueness/format checks. Include `E9001`–`E9003` in the registry with `Internal` area; exclude retired codes (`E0372`, `E0374`, `E0425`, `E0508`) and all reserved ranges.
- Add typed `Diagnostics::error(SourceLoc, DiagnosticId, std::string)`; keep `Diagnostic` fields and `print` formatting untouched. Keep the temporary legacy string overload for later migration waves.
- Add `diagnostic_catalog_unit` covering unique/well-formed IDs, one metadata entry per ID, `diagnosticText` round-trip, retired lookups absent, typed insertion order/count/`hasErrors()`, and exact `Diagnostic::print` bytes for single-path and multi-path printing. The new test uses only the permanent typed API so WP6's cleanup does not invalidate it.
- Build must remain green with all existing emitters still using the legacy overload.

### Wave 2 — parallel emitter migration (depends: WP1)

**WP2 — Lexer and parser migration** (specialist: `orchestra-implementer`, frontend syntax).

Owned files: `src/frontend/lexer.cpp`, `src/frontend/lexer.h` only if required, `src/frontend/parser.h`, `src/frontend/parser.cpp`.

- Replace the 11 lexer and 65 parser literal sites with `DiagnosticId` enumerators; change `Parser::errorAt`/`errorHere` to take `DiagnosticId`; route `expect` through `DiagnosticId::E0200`. Preserve messages, locations, recovery, `E0210` behavior, and parse output. Do not edit sema, ownership, codegen, tests, CMake, or docs.

**WP3 — Sema migration** (specialist: `orchestra-implementer`, frontend sema).

Owned files: `src/frontend/sema.h`, `src/frontend/sema.cpp`.

- Replace the 321 sema literal sites with `DiagnosticId` enumerators. Add typed `Sema::reportError(SourceLoc, DiagnosticId, std::string)` and preserve the exact generic-instantiation suffix. Keep the temporary string `reportError` overload for ownership until WP5. Do not alter diagnostic behavior (including retired codes such as E0508), message text, diagnostic order, or analysis logic. Do not edit parser, generics, ownership, codegen, tests, CMake, or docs.

**WP4 — Codegen internal diagnostics** (specialist: `orchestra-implementer`, codegen).

Owned files: `src/codegen/codegen.cpp` only.

- Replace the six `E9001`–`E9003` call sites with `DiagnosticId` values. Do not edit runtime helpers, emitters, ABI, tests, or docs; runtime messages and status `101` are untouched.

### Wave 3 — ownership flow migration (depends: WP3)

**WP5 — Ownership pending-diagnostic migration** (specialist: `orchestra-implementer`, frontend ownership).

Owned files: `src/frontend/ownership.cpp`.

- Replace the 19 ownership literals and `PendingDiag::code`/`addDiag` with `DiagnosticId`. Keep pending sorting by sequence then code text (using `diagnosticText`), keep duplicate filtering against existing `Diagnostic::code` strings, keep move priority ranking, and emit through typed `Sema::reportError`. Preserve exact pending order, dedup behavior, messages, and locations. Do not edit sema, parser, codegen, tests, CMake, or docs.

### Wave 4 — remove transitional APIs (depends: WP2, WP3, WP4, WP5)

**WP6 — Typed-only diagnostics cleanup** (specialist: `orchestra-implementer`, diagnostics core).

Owned files: `src/support/diagnostics.h`, `src/frontend/sema.h`.

- Remove the temporary string-taking `Diagnostics::error` and `Sema::reportError` overloads. Confirm only `DiagnosticId` entry points remain and no raw `"E####"` literals remain under `src/` except the catalog definition in `src/support/diagnostic_catalog.h`. Do not change formatting, messages, or other source files.

### Wave 5 — verification

**WP7 — Build, regression, and byte-compatibility verification** (specialist: `orchestra-verifier`, no source ownership).

- Build Release and run the catalog unit target, focused suites, full default CTest, required Windows/Wine checks, source-literal scan, and a baseline-vs-new stderr comparison for compile-fail fixtures. Report exact commands and results, including any skipped hardware checks. No file edits.

### Wave 6 — documentation and allocation ledger

**WP8 — Catalog docs and counts** (specialist: `orchestra-scribe`), depends on WP7.

Owned files: `src/README.md`, `tests/README.md`, `plans/README.md`.

- Add the "Diagnostic catalog and code allocation" section to `src/README.md` with the active block map, retired list, allocation rules, and reservation table (including #6 `E0222`–`E0234`, #7 `E0501`–`E0507` with `E0508` retired and not reused, #8 `E0700`–`E0704` plus `E0705`–`E0799`, #9 `E0800`–`E0810` plus `E0811`–`E0899`, and the later feature blocks).
- Link the section from `plans/README.md`, add the new plan to the design-notes index, update `tests/README.md` with the new `diagnostic_catalog_unit` row and observed CTest target counts (25 default targets after WP1), and state that runtime bounds messages/status `101` are outside the compiler diagnostic catalog. Do not edit source or tests; use only observed verification counts.

### Wave 7 — integrated review

**WP9 — Integrated review** (specialist: `orchestra-reviewer`, no file ownership), depends on WP8.

- Review the integrated diff for accidental message/order changes, remaining string-only paths, retired/reserved code leakage into the active registry, retired `E0508` and reservation-scope correctness, ownership ordering/dedup regressions, runtime/bounds changes, and stale or incorrect allocation tables. Findings return to the owning package or conductor; fix material findings and rerun affected checks.

## Verification

Run from the repository root after WP6 and again for final acceptance:

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
ctest --test-dir build -R diagnostic_catalog_unit --output-on-failure
ctest --test-dir build -R "integration|applications" --output-on-failure
python3 tests/run_tests.py --nifec build/nifec --require-windows
python3 tests/applications.py --nifec build/nifec --require-windows
ctest --test-dir build --output-on-failure
```

Static and behavior checks:

```sh
# Only the catalog definition may contain diagnostic code string literals in src/.
rg -n '"E[0-9]{4}"' src --glob '!src/support/diagnostic_catalog.h'

# Runtime bounds/status 101 implementation, libraries, and app test sources are unchanged.
git diff --name-only 321aab1 -- \
  src/codegen/runtime.h src/codegen/runtime_args.cpp src/codegen/runtime_io.cpp \
  src/codegen/runtime_math.cpp src/codegen/runtime_memory.cpp \
  lib tests/apps tests/applications.py
```

The `rg` command must produce no matches. The `git diff --name-only` command must produce no output. The verifier also builds the unmodified `321aab1` compiler in a temporary worktree and compares stderr byte-for-byte against the migrated compiler for every `tests/compile_fail/*.nife` fixture on both `linux-x64` and `windows-x64`; codes, messages, ordering, and generic-instantiation suffixes must match exactly. `tests/applications.py` continues to assert exact status `101` and exact stderr for every bounds operation (`buffer index out of bounds\n` and the existing string/index/allocation messages), proving the runtime contract is unchanged.

Acceptance criteria:

1. `src/support/diagnostic_catalog.h` defines unique active IDs/metadata with no third-party or generated dependencies; `Diagnostic`/`Diagnostics` retain exact `path:line:col: error[code]: message\n` output, counting, ordering, and print overloads.
2. After WP6, every compiler emission site uses `DiagnosticId`; no raw diagnostic code literals remain under `src/` outside `src/support/diagnostic_catalog.h`; the temporary string overloads are removed.
3. Every existing compile-fail fixture produces byte-identical stderr on both targets versus `321aab1`; all existing unit tests, `integration` (positive and compile-fail checks), and applications pass.
4. Runtime bounds failures remain status `101` with exact stderr; runtime source files, libraries, application fixtures, and `tests/applications.py` are unchanged.
5. Ownership pending diagnostics preserve sort order, duplicate suppression, move priority, messages, and locations; sema's generic instantiation suffix is unchanged.
6. `src/README.md` contains the active block map, retired list, allocation rules, and the non-overlapping reservation table covering #6 `E0222`–`E0234`, #7 `E0501`–`E0507` with `E0508` retired and never reused, #8 `E0700`–`E0704` plus remainder `E0705`–`E0799`, #9 `E0800`–`E0810` plus remainder `E0811`–`E0899`, and later feature blocks `E09xx`–`E14xx`; `E9000`–`E9999` remains internal-only.
7. Retired codes (`E0210` after #6, `E0372`, `E0374`, `E0425`, `E0508`) and planned ranges are absent from the active registry until their owning feature lands; planned work does not reuse another feature's range or resurrect a retired code.
8. The default CTest suite (25 targets: 15 C++ unit targets including `diagnostic_catalog_unit` plus 10 Python-driven targets), `tests/run_tests.py --require-windows`, `tests/applications.py --require-windows`, and the integrated review pass; documentation counts match observed results. Native Windows execution remains unverified unless run separately; Wine verification is reported explicitly.

## Assumptions and risks

- **Autonomous defaults:** the catalog is header-only in `src/support/diagnostic_catalog.h`; it lists active codes only with minimal metadata (ID, text, area, optional scope note); the durable table lives in `src/README.md`; no new dependency, generator, or runtime change is introduced.
- **Issue dependency:** #6 and #7 are planned on separate branches and are not part of `321aab1`. If either lands before this plan, rebase the catalog on the landed state: #6 removes `E0210` from active codes and adds `E0222`–`E0234`; #7 narrows `E0508` to interface/impl methods and `plans/interface-generic-methods.md` further narrows it to const own parameters there while removing struct/enum E0508 emitters/fixtures; [Interface and impl const generic method parameters](interface-const-method-params.md) removes the remaining interface/impl emitters, so `E0508` is retired and absent from active codes. This plan alone never changes #6/#7 semantics.
- **#8/#9 correction:** issue #8 owns arrays at `E0700`–`E0704`; issue #9 owns classes at `E0800`–`E0810`. The current `plans/classes-rc.md` on `dev/classes-rc-plan` still says `E07xx` (and stale, now retired `E0508` for class methods); that branch must be corrected by #9, and no catalog/ledger entry may assign classes to `E07xx` or reuse retired `E0508`.
- **Migration breakage risk:** changing helper signatures while ownership still passes strings could break intermediate builds. Mitigation: retain temporary legacy overloads in WP1/WP3, migrate ownership only after sema (WP5), and remove legacy overloads only in WP6 after all emitters compile.
- **Behavior drift risk:** message text, sorting, dedup, or generic context could change during mechanical migration. Mitigation: preserve all message arguments verbatim, compare `diagnosticText` for pending ordering, keep ownership dedup against existing strings, and require baseline byte-for-byte compile-fail stderr comparison plus exact status-101 applications checks.
- **Wrong code allocation risk:** future work may assume gaps in old blocks are free or repeat the mistaken class `E07xx` reservation. Mitigation: the single ledger table is authoritative, `E9000`+ is internal-only, reserved ranges are not added to the registry early, and WP9 review checks the table against active codes and `DiagnosticId`.
- **Metadata drift risk:** per-code prose duplicated in source would drift from messages/docs. Mitigation: keep source metadata to ID/text/area/optional scope note and keep descriptions in docs/tests; no message templates are introduced.
- **No assertion on runtime diagnostics:** runtime bounds strings remain hard-coded in `runtime_memory.cpp`; adding them to the compiler registry would create false coupling and risk changing status `101` behavior. They are protected by unchanged files and existing exact stderr tests instead.
