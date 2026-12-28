# Language expressiveness plan

Status: M1 (`Option`/`Result` libraries), M2 (rich patterns), M3 (error propagation), M4 (compile-time constants), M5 (module imports/aliases), M6 (delegates/non-capturing closures), M7 (user-defined operators and explicit conversions), and M8 (capturing closures) are integrated.

## Goal

Add the remaining language ergonomics beyond traits, generics, arrays, and classes that native applications need day to day, in small independently verifiable milestones: standard `Option`/`Result` library types, richer pattern matching, error propagation, compile-time constants, module imports, delegates/closures, and user-defined operators/conversions.

Every milestone must reuse existing generic enums, enum methods, value structs, pattern/match lowering, buffer ownership, and x86-64 code generation where possible. No milestone introduces an IR, GC, allocator, exception unwinder, new runtime library, or C ABI extension. Internal layout, symbols, ownership, and existing diagnostics remain stable unless explicitly stated.

## Current findings and anchors

- `plans/language-completeness.md` lists the remaining limits: byte slices, returned/generic views, owned fields, arrays/const generics, interface/impl methods with their own type parameters (`E0508`), generic containers, classes, limited namespaces/modules, general pattern matching beyond enum variants, limited error handling and destructors/RAII. Traits/interfaces landed (`plans/traits-interfaces.md`), standard `Option`/`Result` types landed as opt-in library modules in M1 (no implicit prelude), and own-parameter generic methods on structs/enums landed in issue #7 (merged `4171474`; `plans/generic-methods.md`).
- **Option/Result (M1 landed):** generic payload enums, generic enum methods, match guards, and conservative memory-class payload layout support the bundled modules `lib/Option.nife` (`namespace Option;` with `public enum Option<T> { None, Some(T) }`) and `lib/Result.nife` (`namespace Result;` with `public enum Result<T, E> { Ok(T), Err(E) }`) in the new `core` catalog group. They load through the existing namespace/library mechanism (`using Option;`/`using Result;`; no implicit prelude); a local user `Option`/`Result` declaration shadows the unqualified module while qualified `Option.Option`/`Result.Result` paths remain available, so no single-module `Core.nife` fallback was needed. The bundled M1 public methods use only owner type parameters (own-parameter generic methods on structs/enums later landed in issue #7 and do not change these modules): `Option.IsSome()`, `Option.IsNone()`, `Option.UnwrapOr(T fallback)`; `Result.IsOk()`, `Result.IsErr()`, `Result.UnwrapOr(T fallback)`, `Result.ErrOr(E fallback)`. No compiler source, codegen, layout, runtime, diagnostics, or C ABI changes were required, and generic/enum C ABI restrictions remain (`E0507`/`E0391`/`E0393`/`E0385`). `lib/catalog.json` now holds 46 modules in 9 groups; `tests/libraries.py` hard-codes 46 modules, 9 groups, and the nine group source files including `tests/libraries/core.nife` (`tests/libraries.py:21,64-65`).
- **Patterns:** `Pattern` is a flat enum-path plus positional bindings (`src/frontend/ast.h:105-118`). `Parser::parsePattern` (`src/frontend/parser.cpp:910-1030`) accepts only a dotted path with plain identifier bindings and rejects `_`, nested patterns, and modified bindings with `E0431`. `Sema::checkMatchArmPatterns` (`src/frontend/sema.cpp:3882`) resolves enum variants only; structs/scalars cannot be scrutinees. Codegen matches flatly via tag compares in `emitPatternTest`/`emitMatchArmTests` and payload copies in `emitPatternBindings` (`src/codegen/codegen.cpp:736-857`). Guards and match expressions already exist and must keep their semantics. Generic cloning copies patterns in `clonePattern` (`src/frontend/generics.cpp:13`).
- **Error handling:** there is no propagation operator or exception mechanism. `?` is already the ternary token, so a postfix `?` would conflict with existing ternary syntax. `Stmt::Kind::Return` stages results and drops owners (`src/codegen/codegen.cpp:6224-6257`, `dropOwners` at `:4482`), which any early-return propagation must reuse.
- **Constants/modules:** there is no `const` declaration or keyword. Each file may declare one namespace (`Program.namespaceName`); `using` imports a whole namespace as `std::vector<std::string> usings` copied onto functions, structs, enums, and templates (`src/frontend/ast.h:293-352`). Qualified types, functions, enum paths, and library loading all assume that representation. There are no selective imports, aliases, or multiple namespace blocks per file.
- **Delegates:** `Type::Kind` has no function/delegate type (`src/frontend/ast.h:13-15`), expressions have no function literal, and calls always resolve to a function symbol or builtin (`emitCallInstruction`, `src/codegen/codegen.cpp:2534-2546`). `Assembler::leaSymbol` already emits a RIP-relative symbol address using the existing call fixup list (`src/codegen/x64.cpp:267-275`); there is no indirect `call r/m64` helper yet. The pure inliner only handles direct calls/single-return expressions and must be audited for new callable expression kinds.
- **Operators/conversions:** built-in operators and `as` casts are checked directly in sema; there is no overload declaration or dispatch table. Struct/payload-enum equality, ordering, arithmetic, and casts are rejected by existing diagnostics (`E0311`/`E0313`/`E0315`), and `+=`-style operators are lowered directly in codegen.
- **Sibling plans:** `plans/traits-interfaces.md` covers static interface dispatch and explicitly excludes operators, conversions, callbacks, and interface values. Generic methods with their own type parameters landed in issue #7 (merged `4171474`; `plans/generic-methods.md`; `E0508` remains only for interface/impl methods). Arrays/classes are separate plans. This plan must not duplicate them. Coordinate additions to `Type`, `Expr`, `Pattern`, and `usings`/`UsingDecl` if those plans land first; M1-M5 below do not require them.

No failing evidence exists on this branch. M1 has verified Linux and Windows/Wine results recorded below with no source bugs found in integrated review; native Windows execution and full default CTest were not claimed for M1. Previous plans record focused suites green and full default CTest pending at `321aab1`; each remaining milestone below includes its own focused Linux and Windows/Wine verification.

## Shared rules for all milestones

- Preserve existing syntax, diagnostics, symbol names, layout, ownership, and ABI unless a milestone explicitly changes them. New diagnostics use the reserved blocks `E0440-E0449`, `E0450-E0459`, `E0460-E0469`, `E0470-E0479`, `E0480-E0489`, `E0700-E0709`, and `E0710-E0719`; existing codes are reused where the condition is unchanged.
- No new runtime helpers, heap ownership, GC, exception handling, or C ABI surface. All new functions/symbols are internal Nife symbols excluded from `Main`, exports, shared libraries, and C ABI signatures unless stated.
- Linux and Windows/Wine target tests are required for every milestone. Native Windows execution remains unverified unless CI provides it; follow the repository convention of reporting Linux pass and Windows/Wine pass separately.
- A work package has one specialist role and owns its listed files exclusively for that wave. A package may not edit another package's files. Packages that would need the same file are serialized by the dependency waves.
- Work is integrated only after the focused unit, positive-case, compile-fail, library/application, and ABI checks for that milestone pass. Documentation is updated after verification so it describes observed behavior, not intentions.
- Baseline build/test commands used below:

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release -DBUILD_TESTING=ON
cmake --build build --parallel
ctest --test-dir build --output-on-failure -R '<unit>'
python3 tests/run_tests.py --nifec build/nifec --filter <tag> --require-windows
python3 tests/run_tests.py --nifec build/nifec --filter <tag> --no-windows
python3 tests/libraries.py --nifec build/nifec --require-windows
python3 tests/applications.py --nifec build/nifec --require-windows
python3 tests/struct_abi.py --nifec build/nifec --require-windows
```

Use `--no-windows` for a quick Linux-only loop; run `--require-windows` when Wine is available and record the result. `ctest` names for new C++ unit targets follow the existing `nife_<name>_tests`/CTest naming convention in `CMakeLists.txt:232-250`.

## Milestone sequence

| Milestone | Value | Depends on | Size |
| --- | --- | --- | --- |
| M1 Standard `Option`/`Result` library (verified/documented) | Immediate ergonomics; zero compiler risk | none | S |
| M2 Richer pattern matching | Wildcards, nested/or/struct/typed patterns | none (tests may use M1) | L |
| M3 Error propagation `try` | Ergonomic early return from `Option`/`Result` | M1; serialize after M2 | M |
| M4 Compile-time constants | Configuration limits and constant folding | none; serialize after M3 | M |
| M5 Module imports | Selective `using` and namespace aliases | M4 (const lookup); serialize after M4 | M/L |
| M6 Delegates | Non-capturing function values and callbacks | M5; serialize after M5 | L |
| M7 User-defined operators/conversions | Vector/math/value ergonomics | M5; serialize after M6 | M |
| M8 Capturing closures (gated) | Synchronous capturing callbacks | M6 plus ownership/classes decision | L |

M1 and M2 can run in parallel (disjoint files). M3-M7 share `parser.cpp`, `sema.cpp`, or `codegen.cpp` and are deliberately sequenced. M8 is gated and may be deferred without blocking M1-M7.

---

## M1 - Standard `Option` and `Result` library types

### Goal and syntax

Ship the conventional types as bundled library modules, not hardcoded compiler types or an implicit prelude. Users opt in with `using Option;` / `using Result;`, matching every other library and avoiding collisions with existing user-declared `Option`/`Result` enums.

```nife
using Option;
using Result;

Option<i32> Find(bool found) {
    if (found) { return Option.Some(7); }
    return Option::<i32>.None;
}

i32 Score(Result<i32, str> r) => r.UnwrapOr(0);
```

- `lib/Option.nife`: `namespace Option;` with `public enum Option<T> { None, Some(T), ... }`.
- `lib/Result.nife`: `namespace Result;` with `public enum Result<T, E> { Ok(T), Err(E), ... }`.
- Initial methods use only owner type parameters (own-parameter generic methods on structs/enums now exist via issue #7, so this is a bundled-M1 scope choice rather than an `E0508` limit): `Option.IsSome()`, `Option.IsNone()`, `Option.UnwrapOr(T fallback)`; `Result.IsOk()`, `Result.IsErr()`, `Result.UnwrapOr(T fallback)`, `Result.ErrOr(E fallback)`. Bodies use existing `match (this)` with binding patterns.
- `Map`, `AndThen`, and callback-based helpers remain out of M1 scope and are not declared; own-parameter generic methods now exist (#7) and do not block them. No placeholder declarations are emitted.
- Existing generic restrictions stay unchanged: payloads/type arguments cannot be `void`/`buffer` (`E0503`), C ABI rejects generic/enum types (`E0507`/`E0391`/`E0393`/`E0385`), and enum layout/ABI is identical to a user-declared payload enum.

### Diagnostics, codegen, and ABI

No new diagnostics, codegen, layout, runtime, or ABI changes. Library APIs reuse `E0501`-`E0508`, enum/method diagnostics, and existing visibility errors. If namespace/type lookup for `Option.Option` conflicts during implementation, stop and use a single `lib/Core.nife` exporting both types (`namespace Core;`) rather than changing lookup rules; record that fallback as a plan update. Outcome: no conflict occurred; `Option.Option`/`Result.Result` qualified lookup and local enum shadowing work with the two modules, so the `Core.nife` fallback was not needed. The methods are public on public enums and use only owner type parameters; `Map`/`AndThen` are absent because they are out of M1 scope, not blocked by `E0508` (own-parameter generic methods now exist via issue #7).

### Tests and work packages

| Package | Specialist role | Owns files | Depends on | Deliverable |
| --- | --- | --- | --- | --- |
| M1-WP1 | `orchestra-implementer` (library) | `lib/Option.nife`, `lib/Result.nife`, `lib/catalog.json` | none | Two public modules and two catalog entries in a new `core` group |
| M1-WP2 | `orchestra-implementer` (tests) | `tests/libraries/core.nife`, `tests/libraries.py`, `tests/cases/option_result_lib.nife` | none (contract above) | Group test, update catalog counts/groups to 46/9, positive runtime case |
| M1-WP3 | `orchestra-verifier` | none (read-only) | M1-WP1, M1-WP2 | Run Linux and Windows/Wine library/case checks and report exact commands/results |
| M1-WP4 | `orchestra-reviewer` | none (read-only) | M1-WP3 | Review library API, catalog, namespace/type lookup, tests, no ABI/diagnostic drift |
| M1-WP5 | `orchestra-scribe` | `README.md`, `lib/README.md`, `src/README.md`, `tests/README.md`, `plans/README.md`, `plans/language-completeness.md`, `plans/language-expressiveness.md`, `CHANGELOG.md` [Unreleased] | M1-WP4 | Document Option/Result usage, counts, verification limits, and mark the milestone verified |

Wave 1: WP1 and WP2 in parallel. Wave 2: WP3. Wave 3: WP4, then WP5.

Delivery status: M1-WP1/WP2 landed in `6ef7620` (`Option`/`Result` modules, `core` catalog group, `core.nife` group test, `option_result_lib.nife`, 46/9 catalog counts); M1-WP3 verification and M1-WP4 integrated review are complete; M1-WP5 docs are this follow-up commit.

Verification (WP3, Linux and Windows/Wine unless noted): full build 57/57; `ctest --test-dir build --output-on-failure -R 'libraries|library_driver'` 2/2 passed; `python3 tests/libraries.py --nifec build/nifec --require-windows` passed 46 libraries/9 groups; `python3 tests/run_tests.py --nifec build/nifec --filter option_result --require-windows` passed 25 checks/0 failures; regression filters `--filter generic --no-windows` 213/0 and `--filter enum --no-windows` 301/0; the installed/staged `share/nife/lib` layout ran on Linux and Windows/Wine with exit 0. The local-shadowing positive case `tests/cases/option_result_lib.nife` exits 42, confirming user `Option`/`Result` declarations shadow the unqualified import while `Option.Option`/`Result.Result` remain usable without changing existing tests. Integrated review found no Option/Result source bugs. Native Windows execution was not verified and full default CTest was not claimed for M1; the later `1d0608d` full CTest passed 26/26 (1236.49 s, including `libraries.py` 46 libraries/9 groups). The Windows installer catalog cap was removed in `1a99cfc` (packaging issue #18).

Acceptance (met): both modules load from the installed/staged `share/nife/lib` layout; catalog/source/group tests pass on Linux and Windows/Wine; positive cases cover explicit and inferred construction, matching, all methods, nested `Option<Result<...>>`, cross-namespace use, and public visibility; no compiler source changes are required.

Risks and non-goals: namespace/type same-name resolution was resolved by qualified `Option.Option`/`Result.Result` paths (no `Core.nife` fallback); catalog count/group assumptions in `tests/libraries.py` were updated to 46/9, while the Windows installer picker now renders groups dynamically with no fixed cap (issue #18, `1a99cfc`). Non-goals: implicit prelude imports, `Map`/`AndThen`, error traits, `?`/`try` propagation (M3), buffer/owned payloads, `Option`/`Result` C ABI.

---

## M2 - Richer pattern matching

### Syntax and semantics

Extend both statement `match` and match-expression patterns while preserving existing guard, multi-pattern, and `else` behavior.

```nife
i32 Score(Option<Option<i32>> nested) => match (nested) {
    Option.Some(Option.Some(v)) => v,
    Option.Some(_) | Option.None => 0,
};

i32 X(Point p) => match (p) {
    Point { X: x, Y: _ } if x > 0 => x,
    Point { X, Y: y } => X + y,
};

i32 Typed(Option<i32> value) => match (value) {
    Option.Some(v: i32) => v,
    _ => 0,
};
```

- **Wildcard `_`:** valid in any pattern position and top-level; matches without binding. A top-level `_` is an irrefutable catch-all like `else`, must be last, and cannot coexist with an earlier/ later unreachable catch-all (`E0422`).
- **Binding patterns:** a plain identifier where a pattern is expected binds the whole value at that position (`x`, `x: Type`). Bindings are immutable by-value copies with existing shadowing and arm-scope rules. Nested bindings inside payloads/fields allocate immutable arm locals; `mut`/`in`/`ref` binding forms remain unsupported (`E0431`).
- **Nested patterns:** enum payload positions and struct fields accept recursive patterns. Enum shape and binding count/type checks use existing `E0429`/`E0310`; nested aggregate bindings copy by value.
- **Or-patterns:** `|` combines alternatives at any nesting level. Comma-separated top-level patterns remain implicit alternatives; the old `E0430` single-binding-pattern restriction is lifted. Every alternative in an or-pattern must bind the same names with the same types and each name at most once per alternative (`E0441`); bindings from the matching alternative are written into the arm slots. Guards apply once to the whole arm after bindings are established.
- **Struct patterns:** `StructPath { Field: pattern, Field2, ... }` accepts a subset of fields; shorthand `Field` binds that field, `Field: _` ignores it, and omitted fields are ignored. Fields must exist, be accessible at the pattern site, and appear at most once (`E0442`); field pattern types use `E0310`. Empty `Struct {}` matches any value of that struct type. Struct patterns support concrete generic struct instances (`Box { Value: x }` against `Box<i32>`); generic substitution resolves field types through existing concrete struct instances.
- **Typed patterns:** type ascription is supported on binding and wildcard patterns (`name: Type`, `_: Type`) and must exactly match the expected subpattern type (`E0443`); no implicit conversion or runtime type test exists. Type ascription on other pattern forms is not in M2.
- **Scrutinee types:** enums (scalar and payload) and structs are matchable. Struct scrutinees are accepted now; scalar/numeric/bool/str/array/buffer scrutinees remain `E0420`/`E0421` because literal patterns are not in scope. Match expressions keep existing result-type rules (`E0432`/`E0433`).
- **Exhaustiveness and coverage:** conservative and monotone. An arm alternative counts toward enum-variant coverage only when its outer variant matches and its nested pattern is irrefutable for that variant (wildcard, binding, typed binding, or struct pattern whose listed subpatterns are all irrefutable; `|` alternatives each count). Nested enum patterns are refutable and do not by themselves prove coverage; users add `_`, `else`, or an unguarded irrefutable arm. This avoids rejecting valid programs at the cost of requiring explicit catch-alls for deeply nested matches. Guarded patterns still never establish coverage (`E0423`), and duplicate/unreachable coverage uses `E0422` under the same conservative rule.
- **No literal/range patterns:** integer/bool/str literals, ranges, and `..` rest patterns are deferred. Struct patterns ignore omitted fields without `..`.

### Diagnostics

New codes and reused codes:

| Code | Condition |
| --- | --- |
| `E0440` | Malformed pattern form after M2 (missing typed-pattern type, invalid struct field syntax, unsupported literal/range/rest syntax, or malformed or-pattern) |
| `E0441` | Or-pattern/comma alternatives bind different names or types, or a name is bound twice within one alternative |
| `E0442` | Struct pattern target is not a struct, or a listed field is unknown, duplicated, or inaccessible/private |
| `E0443` | Typed binding/wildcard type does not exactly match the expected subpattern type, or uses `void`/unsupported type |
| Reused | `E0200`/`E0202`/`E0420`/`E0421`/`E0422`/`E0423`/`E0429`/`E0430` (duplicate binding names now), `E0431` (modified binding forms only), `E0432`/`E0433`/`E0434`, `E0310`, `E0205`, `E0413`, `E0332` |

Existing compile-fail fixtures that expect `E0431` for `_`, nested, or typed patterns must be repurposed to positive cases or updated to the new valid/invalid rule; fixtures for `mut`/`in`/`ref` bindings remain `E0431`. Unknown nested enum variants and wrong payload/struct shapes use the closest existing diagnostic plus the new code where no existing code fits.

### Codegen and ABI

- Preserve the existing flat tag-dispatch path for guard-free matches whose arms are only plain scalar-enum unit patterns (and `else`), so existing match benchmarks and code shape do not regress.
- Add a general ordered recursive matcher for extended patterns. It stages the whole scrutinee once using `stageMatchScrutinee` (already handles aggregate payload enums/structs), compares enum tags at computed offsets, reads nested struct/payload fields by layout offsets, emits no runtime helpers, and copies matched bindings via existing `loadField`/`storeSlotTyped`/`emitCopyBytes` paths.
- For or-patterns, test alternatives in source order, copy bindings on the matching alternative into shared arm slots, and jump to the arm's guard/body; guard failure continues to the next arm. Bindings are allocated once per distinct name per arm. Typed patterns emit no runtime code after sema checking.
- Struct and payload-enum layout, alignment, discriminants, copy semantics, ownership, views, and ABI classification are unchanged. No buffer/owned fields occur in patterns; bindings are non-owning immutable copies. Update arm slot/loop-use/proof scans and inliner eligibility so patterns/guards containing new forms are not treated as pure leaves.
- Scalar-enum fast path remains 32-bit tag compares; aggregate results retain existing match-expression result temporaries and early-return rules.

### Tests and work packages

| Package | Specialist role | Owns files | Depends on | Deliverable |
| --- | --- | --- | --- | --- |
| M2-WP1 | `orchestra-implementer` (frontend parser) | `src/frontend/ast.h`, `src/frontend/parser.h`, `src/frontend/parser.cpp`, `src/frontend/generics.cpp` | none | Recursive `Pattern` AST, grammar/recovery, generic pattern cloning |
| M2-WP2 | `orchestra-implementer` (sema) | `src/frontend/sema.h`, `src/frontend/sema.cpp`, `src/frontend/ownership.cpp` (only if flow traversal needs it) | M2-WP1 | Pattern resolution, typed/nested checks, arm binding slots, conservative coverage |
| M2-WP3 | `orchestra-implementer` (codegen) | `src/codegen/codegen.cpp` | M2-WP2 | General recursive matcher, preserved fast path, guard/binding integration |
| M2-WP4 | `orchestra-implementer` (tests) | `tests/unit/pattern_match_tests.cpp` (new), `CMakeLists.txt`, `tests/cases/pattern_*.nife`, `tests/compile_fail/pattern_*.nife`, affected existing `tests/compile_fail/match_*.nife` | M2-WP1 contract; final run after WP3 | Unit target, positive/compile-fail fixtures, update old `E0431` fixtures |
| M2-WP5 | `orchestra-verifier` | none (read-only) | WP1-WP4 | Run focused and regression checks on Linux and Windows/Wine |
| M2-WP6 | `orchestra-reviewer` | none (read-only) | M2-WP5 | Review matcher correctness, coverage conservatism, codegen safety, and test gaps |
| M2-WP7 | `orchestra-scribe` | `README.md`, `lib/README.md`, `src/README.md`, `plans/language-completeness.md` | M2-WP6 | Document accepted forms, coverage rule, diagnostics, and verified status |

Wave 1: WP1. Wave 2: WP2 and WP4 (drafting tests) in parallel. Wave 3: WP3 and completion of WP4 test updates (disjoint files). Wave 4: WP5, then WP6, then WP7.

Tests must cover wildcard top-level/nested, binding top-level/nested, nested `Option`/`Result`/struct/enum combinations, or-patterns with matching bindings and mismatch failures, comma alternatives with bindings, struct pattern shorthand/subset/nested/generic fields, typed bindings success/mismatch, guards over nested bindings, struct scrutinee statement/expression matches, match expressions returning aggregates, generic enum/struct clones, and unchanged guard behavior. Unit tests cover recursive AST/cloning, coverage decisions, binding-slot uniqueness, fast-path selection, and no symbol/layout drift.

Verification: `ctest -R pattern_match_unit`, `run_tests.py --filter pattern --require-windows`, regression filters `match`, `enum`, `payload`, `match_guard`, `generic`, and `memory_view`; full `run_tests.py --filter match --require-windows` should remain green. Acceptance: all new fixtures pass on Linux and Windows/Wine; existing match codegen is unchanged on the fast path; no ABI/layout change; docs state the conservative coverage rule.

Risks and non-goals: parser ambiguity around `|`, struct braces, and typed colons; binding-slot/or-alternative codegen bugs; guard fallthrough with nested bindings; conservative coverage may require explicit `else`/`_` in valid programs; generic pattern cloning recursion. Non-goals: literal/range patterns, full exhaustiveness matrix, modified (`mut`/`in`/`ref`) bindings, match on scalars/str/bool, rest `..`, `let` destructuring, pattern macros, runtime type tests.

---

## M3 - Error propagation (`try`)

Compatibility: `try(x)` remains a call; `try (x)` propagates. Empty and multi-argument calls remain calls with either spacing. Review found that a failed later argument could strand an earlier moved buffer. Both call paths now retain staged owners until the call starts. The aggregate fixture covers these paths and read-only `(try input).Field` access.

### Goal and syntax

Let functions returning standard `Option` or `Result` propagate failure early without nested matches. Because `?` is already ternary, use a prefix contextual keyword `try` with high precedence; it is recognized only in prefix-expression position when followed by an expression start, preserving identifiers named `try` elsewhere.

```nife
Result<i32, str> Sum(str a, str b) {
    i32 x = try Parse(a);
    i32 y = try Parse(b);
    return Result.Ok(x + y);
}

i32 Main() {
    return match (Sum("2", "3")) {
        Result.Ok(n) => n,
        Result.Err(_) => 0,
    };
}
```

- **Grammar:** `try` binds to the following postfix expression (`try f(x).Field` propagates the result of `f(x).Field`; use `(try f()).Field` to propagate `f()` before member access). `try` is also valid in loop conditions/bodies, ternary branches, match arm bodies/results, and method bodies.
- **Operand:** must have a concrete standard library `Option<T>` or `Result<T, E>` type, identified by canonical template definition (`namespace/name` `Option`/`Option`, `Result`/`Result`, and variant shape) so user enums with other names are unaffected (`E0450`).
- **Enclosing return type:** for `Option<T>` operand, current function/method return type must be standard `Option<U>` for some `U`; success yields `T`, failure returns `Option::<U>.None`. For `Result<T, E>`, current return type must be standard `Result<U, E>` with the exact same concrete error type `E`; success yields `T`, failure returns `Result::<U, E>.Err(e)` preserving `e` by value. Mismatch or non-Option/Result return type is `E0451`. No implicit error conversion, `From`, or wrapping; callers convert explicitly.
- **Disallowed contexts:** `try` in a match guard reports `E0452`; in a constant initializer M4 reports non-constant `E0461`. `try` in `Main` usually fails `E0451` because `Main` returns `i32`/`void`; no special `Main` handling is added.
- **Evaluation and ownership:** the operand is evaluated and staged exactly once; its failure branch constructs the failure value and returns from the enclosing function, executing all normal return cleanup (dropping live owned buffers in reverse order, including loop/nested-scope owners). The success branch yields the extracted payload copy. Standard Option/Result payloads cannot own buffers because generic type arguments reject `buffer`; still, surrounding owned locals must drop correctly on the failure path. `try` may appear inside expressions with live views/borrows; exiting via return follows existing return/drop rules, and codegen must not treat the failure path as a normal expression completion.
- **Generics/methods:** `try` is allowed in methods and in generic functions/methods whose post-substitution return/operand types satisfy the rules; clones copy `try` nodes and re-check them per concrete instantiation. `try` is excluded from pure/inlined single-return functions.

### Diagnostics

| Code | Condition |
| --- | --- |
| `E0450` | `try` operand is not standard library `Option<T>`/`Result<T, E>` (including malformed or unresolved operand types) |
| `E0451` | Enclosing function/method return type is not a compatible standard `Option`/`Result`, or `Result` error type does not exactly match |
| `E0452` | `try` used in a match guard (and any reserved propagation context rejected by the feature) |
| Reused | `E0201` missing expression after `try`, `E0310` payload/type mismatches, `E0503` invalid generic payloads, existing ABI/value diagnostics |

### Codegen and ABI

- Add `Expr::Kind::Try` with resolved standard-template kind, result type, and payload/error types. Refactor the non-aggregate and aggregate return paths into shared helpers (`emitReturnValue`-style staging, owner drops, epilogue/register-restore handling) used by both `Stmt::Kind::Return` and `Try`.
- Lower `Try` by staging the operand, testing its tag, copying the success payload into the expression result slot/register, and on failure constructing the error/none result into the return location, dropping all live owners, and jumping to the epilogue. This emits jumps/compares only, no runtime helper, no unwinding table, no new symbol.
- Ensure `clearChecks`/proof state, temporary slot allocation, registers across drop calls, and `Try` inside nested expressions/guards (guards rejected) are safe. Add `Try` to expression scans for slot/loop/proof and mark enclosing functions non-inlinable.
- No change to Option/Result-tag layout, payload offsets, internal aggregate ABI, views, or C ABI. `try` never appears in exported signatures; exported wrappers returning `i32` cannot use it directly (E0451).

### Tests and work packages

| Package | Specialist role | Owns files | Depends on | Deliverable |
| --- | --- | --- | --- | --- |
| M3-WP1 | `orchestra-implementer` (frontend parser) | `src/frontend/ast.h`, `src/frontend/parser.h`, `src/frontend/parser.cpp`, `src/frontend/generics.cpp` | M2 complete | `try` expression parsing/precedence, AST fields, clone support |
| M3-WP2 | `orchestra-implementer` (sema) | `src/frontend/sema.h`, `src/frontend/sema.cpp`, `src/frontend/ownership.cpp` | M3-WP1 | Canonical Option/Result checks, return compatibility, guard restriction, flow joins |
| M3-WP3 | `orchestra-implementer` (codegen) | `src/codegen/codegen.cpp` | M3-WP2 | Try lowering and shared return/drop cleanup helpers |
| M3-WP4 | `orchestra-implementer` (tests) | `tests/unit/error_try_tests.cpp` (new), `CMakeLists.txt`, `tests/cases/try_*.nife`, `tests/compile_fail/try_*.nife` | M3-WP1 contract; final run after WP3 | Unit and positive/compile-fail fixtures |
| M3-WP5 | `orchestra-verifier` | none (read-only) | WP1-WP4 | Linux and Windows/Wine focused + regression runs |
| M3-WP6 | `orchestra-reviewer` | none (read-only) | M3-WP5 | Audit early-return cleanup, drop ordering, operand staging, expression contexts |
| M3-WP7 | `orchestra-scribe` | `README.md`, `lib/README.md`, `src/README.md`, `plans/language-completeness.md` | M3-WP6 | Document `try`, canonical identity, diagnostics, verified status |

Wave 1: WP1. Wave 2: WP2 and WP4 drafting in parallel. Wave 3: WP3 and test completion. Wave 4: WP5, WP6, WP7.

Tests must cover Result `Ok`/`Err` propagation, Option `None` propagation with different success type `U`, error-type mismatch, wrong operand/return type, `try` in method and generic clones, nested control flow (loop body/condition, ternary branch, match expression arm value), owner-buffer drops on failure and success paths, calls with pending borrows around `try`, and Linux/Windows runtime outputs. Compile-fail covers `E0450`, `E0451`, `E0452`, `try` in `Main`, `try` in a match guard, `try` in constant initializer (cross-check with M4), and generic instantiation failures.

Verification: `ctest -R error_try_unit`, `run_tests.py --filter try --require-windows`, regressions `--filter enum`, `--filter payload`, `--filter match_guard`, `--filter memory_view`, `--filter generic`; `libraries.py --require-windows` (Option/Result library); `applications.py --require-windows`.

Acceptance: positive/compile-fail fixtures pass Linux and Windows/Wine; failure-path owner drops execute with no leaks/double drops in observable allocation tests; no runtime/ABI/layout changes; `try` rejected outside compatible Option/Result contexts with exact diagnostics; generic clones and methods behave per concrete instantiation; existing match/return codegen unchanged when `try` is absent.

Risks: early return inside expression lowering is the highest-risk codegen change (live owners, staging, register churn, stack-slot overlap); canonical template detection must handle generic clones and qualified imports; parser ambiguity for identifiers named `try`; interaction with match guards and proof/inliner scans. Non-goals: exceptions/stack unwinding, `catch`, implicit error conversion/`From`, `?` postfix syntax, propagation in `Main`, error traits, buffer-owned payloads, `try` in guards.

---

## M4 - Compile-time constants

### Goal and syntax

Top-level typed constants that evaluate at compile time and disappear before codegen; they provide configuration values and a reusable evaluator for future const generics/array lengths.

```nife
public const i32 MaxUsers = 64;
public const f64 Tau = 6.283185307179586;
public const str AppName = "Nife";
private const bool Verbose = false;

public i32 Limit() => Config.MaxUsers;
```

- **Declarations:** top-level only, after optional `public`/`private` (default private as with other declarations) and contextual keyword `const`, then a supported type, identifier, `=`, constant expression, and `;`. `export`, `extern`, `static`, `unsafe`, `mut`, duplicate/missing type/initializer, or constants inside structs/enums/functions are rejected (`E0460`). Constants share namespace symbol visibility with functions/types; duplicate names/conflicts are `E0464`, unknown/inaccessible references `E0465`.
- **Types:** `i32`, `i64`, `u32`, `u64`, `f32`, `f64`, `bool`, and `str` only. `void`, `buffer`, structs, enums, delegates, and unresolved type parameters are `E0463`. Literals follow existing expected-type adaptation; integer literal overflow/range uses existing literal rules.
- **Constant expressions:** literals; references to other constants in the current or imported namespaces (including public qualified paths); unary `+ - ! ~`; binary arithmetic, bitwise, shift, comparison, equality, and `&&`/`||`; ternary; and built-in numeric casts via `as`. `str` supports literals, references, and `==`/`!=` content comparisons. Calls/builtins/methods, member/index access, match, assignment, `try`, function literals/delegates, buffer operations, and non-constant identifiers are `E0461`. Unknown/ambiguous names use new/existing lookup diagnostics. Division/modulo by zero and `INT_MIN / -1` report `E0462`; shifts match runtime width/masking behavior and are not diagnosed as errors unless runtime semantics would trap. Integer arithmetic wraps/masks exactly like runtime `i32`/`i64`/`u32`/`u64`; float arithmetic follows IEEE `f32`/`f64` values used by runtime literals/codegen.
- **Evaluation:** collect all top-level constants across compiled files before checking bodies; resolve and evaluate by DFS in declaration dependency order, detecting cycles (`E0466`). Replace each constant reference with a typed literal AST node (using the existing literal representation, including float bit patterns) during sema; constants have no storage, no initializer symbol, no runtime initialization, and cannot be assigned, borrowed as `in`/`ref`, `take`n, or used as a place (`E0467`). Forward references within the same compilation are allowed; cross-file references require visibility and imports.
- **Interactions:** constants are usable anywhere an expression is expected, including generic templates/clones, match guards, and library code. They do not extend enum discriminants (which remain literal-only), match pattern literals (M2 defers literals), or array lengths/const generics in this milestone; expose the evaluator as a reusable frontend API for those plans.

### Diagnostics

| Code | Condition |
| --- | --- |
| `E0460` | Invalid constant declaration (modifiers, missing type/initializer/name, non-top-level placement, malformed syntax) |
| `E0461` | Initializer/reference is not a constant expression (call, builtin, method, side effect, match, try, non-const name, unsupported form) |
| `E0462` | Constant arithmetic error (division/modulo by zero, `INT_MIN / -1`, invalid shift/operation where runtime undefined) |
| `E0463` | Unsupported constant type `void`/`buffer`/struct/enum/delegate/type parameter |
| `E0464` | Duplicate constant name or conflict with a visible symbol in the same namespace |
| `E0465` | Unknown constant or inaccessible/private constant reference |
| `E0466` | Cyclic constant dependency |
| `E0467` | Constant used where a mutable/storage place is required (assignment target, `in`/`ref` borrow, `take`, destructor/drop context) |
| Reused | `E0310` constant initializer type mismatch, `E0332` ambiguity, `E0205` unknown type, existing literal/cast diagnostics |

### Codegen and ABI

No new codegen, runtime, symbols, layout, ABI, or registry. Constants lower to existing literal nodes in sema; float constants use the exact bit-pattern representation already consumed by codegen, and `str` constants use the existing string literal pool. Codegen audits confirm no constant tables or static storage are emitted; exported functions using constants remain plain exported functions; C ABI is unchanged.

### Tests and work packages

| Package | Specialist role | Owns files | Depends on | Deliverable |
| --- | --- | --- | --- | --- |
| M4-WP1 | `orchestra-implementer` (frontend parser/evaluator) | `src/frontend/ast.h`, `src/frontend/parser.h`, `src/frontend/parser.cpp`, `src/frontend/const_eval.h` (new), `src/frontend/const_eval.cpp` (new), `src/frontend/generics.cpp` (only if AST cloning needs it) | M3 complete | `const` declaration parsing, constant storage in `Program`, typed evaluator API |
| M4-WP2 | `orchestra-implementer` (sema) | `src/frontend/sema.h`, `src/frontend/sema.cpp`, `src/frontend/ownership.cpp` (only if place diagnostics need it) | M4-WP1 | Collection/order/cycles, name/type checking, literal substitution, E0460-E0467 |
| M4-WP3 | `orchestra-implementer` (tests) | `tests/unit/const_eval_tests.cpp` (new), `CMakeLists.txt`, `tests/cases/const_*.nife`, `tests/compile_fail/const_*.nife` | M4-WP1 contract; final run after WP2 | Unit and positive/compile-fail fixtures |
| M4-WP4 | `orchestra-verifier` | none (read-only) | WP1-WP3 | Linux/Windows focused, regression, codegen/ABI audit |
| M4-WP5 | `orchestra-reviewer` | none (read-only) | M4-WP4 | Review evaluator/runtime semantic equivalence, lookup/cycles, diagnostics |
| M4-WP6 | `orchestra-scribe` | `README.md`, `lib/README.md`, `src/README.md`, `plans/language-completeness.md` | M4-WP5 | Document constants, supported expressions, diagnostics, verified status |

Wave 1: WP1. Wave 2: WP2 and WP3 drafting in parallel. Wave 3: WP3 completion. Wave 4: WP4, then WP5 and WP6.

Tests cover every scalar type, forward/cross-namespace references, visibility, qualified paths, arithmetic/bitwise/logical/ternary folds including wrapping and signed/unsigned edges, float constants/NaN-free values and casts, string equality, generic function/method clones using constants, match guards using constants, and compiler unit tests for evaluator results/diagnostics. Compile-fail covers every new code plus unsupported constant type/modifier, non-constant calls, cycles, private/unknown references, and assignment/borrow of a constant; a codegen audit checks generated symbols and that constant expressions produce the same code as their literal equivalents. `const` remains usable as an ordinary identifier where no declaration follows.

Verification: `ctest -R 'const_eval_unit|enum_method_unit|generics_unit'`, `run_tests.py --filter const --require-windows`, regression filters `enum`, `generic`, `match_guard`, `memory_view`; `applications.py --require-windows` and `libraries.py --require-windows` (library sources unaffected). Acceptance: constant programs produce identical results to literal equivalents on Linux and Windows/Wine; no runtime/symbol/ABI changes; all new diagnostics exact; docs updated.

Risks: compile-time evaluator divergence from runtime integer/float/cast semantics; cross-file resolution/cycle ordering; contextual `const` vs identifiers named `const`; generic clone checks if constants appear in template bodies; exposing evaluator cleanly without prematurely implementing const generics/arrays. Non-goals: mutable globals/statics, local `const` declarations, constant structs/enums/strings concatenation, const discriminants/array lengths/const generics, compile-time function evaluation, constant expressions in patterns.

M4 delivery: `src/frontend/const_eval.h`/`const_eval.cpp` implement `ConstValue`/`ConstEvaluator`, cross-file registration, public/private/using lookup, DFS dependency evaluation with `E0466` cycle detection, and typed scalar/bool/str expression evaluation; parser/AST add contextual top-level `const` parsing and reject nested/unsupported shapes (`E0460`), driver carries `Program::constants`, and sema substitutes typed literal AST nodes in `checkExpr`/Member while reporting `E0461`–`E0467` and preserving existing `E0321` behavior elsewhere. Runtime integer masking/signed division/shifts, IEEE float operations, float-to-int saturation/NaN-to-zero, and string equality match codegen. Tests: `const_eval_unit`, `tests/cases/const_values.nife`, `const_casts.nife`, `const_operators.nife`, `const_identifiers.nife`, `const_floats.nife`, and 18 `const_*` compile-fail fixtures; focused `run_tests.py --filter const --require-windows` 87/0, regression `enum` 329/`generic` 315/`match_guard` 55/`memory_view` 129, full Linux `run_tests.py --no-windows` 1310/0 (129 Windows executions skipped), `applications.py --require-windows` Linux+Windows pass, `libraries.py --require-windows` 47 libraries/10 groups both targets, and all 22 unit binaries passing. Native Windows execution remains unverified; no runtime/symbol/ABI layout changes.

---

## M5 - Module imports (selective `using` and namespace aliases)

### Goal and syntax

Improve name management without changing the one-namespace-per-file model or package layout. Existing `using Namespace;` behavior is preserved; add selective symbol imports and namespace aliases, and make library loading work through them.

```nife
using Path.IsAbsolute;        // selective public function import
using Math as M;              // namespace alias, no unqualified import
using Option.Option;          // selective public type import (namespace Option)

i32 Main() {
    bool abs = IsAbsolute("a/b");
    f64 root = M.Sqrt(4.0);
    Option<i32> v = Option.Some(7);
    return match (v) {
        Option.Some(_) => root > 0.0 && abs ? 1 : 0,
        Option.None => 0,
    };
}
```

Existing `using Namespace;` whole-namespace imports keep their current behavior.

- **AST/representation:** introduce `UsingDecl { std::string path; std::string alias; }` (path may be qualified; alias empty unless `using Ns as Alias;`). Replace copied `std::vector<std::string> usings` metadata on `Program`/`Function`/`StructDef`/`EnumDef` with `std::vector<UsingDecl>` (or add a parallel declaration list with one canonical accessor) and update generic cloning. Existing whole-namespace imports become `UsingDecl{path, ""}` with identical behavior.
- **Grammar:** top-level `using QualifiedName [as Identifier] ;` using the existing `As` token. `using A.B;` is a whole-namespace import if `A.B` resolves to a declared namespace path after modules load; otherwise `A` must be a namespace/module and `B` a public symbol (function, concrete/generic type, enum, constant), imported unqualified. `using A.B;` where neither applies is `E0470`; importing a private symbol is `E0471`. `using Ns as Alias;` binds `Alias` for qualified lookups (`Alias.Name` in type, expression, enum-path, constant, and call positions), does not import symbols unqualified, and does not shadow a current-namespace declaration. Alias/name conflicts or duplicate aliases are `E0473`; alias chaining (`using Alias.X`), selective imports through aliases, and using an alias as an unqualified value/type are `E0474`. Alias names may not be keywords/builtin `std` or duplicate a visible declaration in the file's namespace (`E0473`).
- **Resolution order:** current-namespace declarations first; then whole-namespace imports; then selective imports; aliases only participate in explicit qualified paths. Two imports providing the same simple name are ambiguous (`E0472`, or existing `E0332` where type/call cross-kind ambiguity already applies); selective import wins over nothing and loses to an explicit current-namespace declaration. Private-symbol rules remain as today, including same-namespace cross-file access.
- **Libraries/driver:** any `using` path's first segment is the module/library root; driver queues/loads `Root.nife` if not `std`/already provided, then records transitive imports declared inside that library. Whole-namespace imports retain current `using Name;` semantics. Selective imports from libraries (`using Path.Join;`, `using Option.Option;`) work without changing library files. `--lib` and `--lib-dir` behavior and cycle deduplication remain. Driver diagnostics for missing library files or namespace mismatch stay unchanged.
- **Generic clones/methods/constants:** cloned functions, structs, enums, templates, and methods copy both selective imports and aliases; name resolution during clone checking uses the clone's file metadata. Constants (M4) and operators (M7)/delegates (M6) use the same lookup helpers.

### Diagnostics

| Code | Condition |
| --- | --- |
| `E0470` | Unknown/invalid `using` target, malformed import path, or selective symbol not found in the namespace/module |
| `E0471` | Selective import names a private/non-public symbol |
| `E0472` | Ambiguous selective/whole import for a simple name (when not already `E0332`) |
| `E0473` | Invalid, duplicate, reserved, or conflicting namespace alias |
| `E0474` | Alias used as unqualified name, alias-to-alias/selective import through an alias, or alias used outside its allowed qualified path |
| Reused | `E0200`/`E0202` malformed syntax, `E0205` unknown type, `E0330`/`E0332` call/type lookup, `E0333`/`E0404` existing privacy access rules, `E0207` namespace declaration rules |

### Codegen and ABI

No codegen, symbol-name, layout, runtime, or ABI change: imports only affect sema name resolution. Library functions keep their fully qualified internal link names (`Namespace.Function`), exports are unchanged, and aliases never appear in emitted symbols or error paths.

### Tests and work packages

| Package | Specialist role | Owns files | Depends on | Deliverable |
| --- | --- | --- | --- | --- |
| M5-WP1 | `orchestra-implementer` (frontend/driver) | `src/frontend/ast.h`, `src/frontend/parser.h`, `src/frontend/parser.cpp`, `src/driver/driver.cpp`, `src/driver/driver.h` (only if needed) | M4 complete | `UsingDecl`, import/alias grammar, module-root library loading, cross-file merge |
| M5-WP2 | `orchestra-implementer` (sema) | `src/frontend/sema.h`, `src/frontend/sema.cpp`, `src/frontend/generics.h`/`.cpp`, `src/frontend/ownership.cpp` (only if lookup metadata changes require it) | M5-WP1 | Resolution helpers for whole/selective imports and aliases across types, calls, enum paths, templates, constants |
| M5-WP3 | `orchestra-implementer` (tests) | `tests/unit/imports_tests.cpp` (new), `CMakeLists.txt`, `tests/cases/import_*.nife`, `tests/compile_fail/import_*.nife`, `tests/applications.py` (only if a multi-file app case is added), `tests/libraries.py` (only if selective library cases are added) | M5-WP1 contract; final run after WP2 | Unit tests, positive/compile-fail fixtures, multi-file/library import cases |
| M5-WP4 | `orchestra-verifier` | none (read-only) | WP1-WP3 | Linux/Windows focused, library driver, libraries, applications, regressions |
| M5-WP5 | `orchestra-reviewer` | none (read-only) | M5-WP4 | Audit resolution ambiguity/visibility, driver loading, generic metadata, test coverage |
| M5-WP6 | `orchestra-scribe` | `README.md`, `src/README.md`, `lib/README.md`, `plans/language-completeness.md` | M5-WP5 | Document imports/aliases, library loading, diagnostics, verified status |

Wave 1: WP1. Wave 2: WP2 and WP3 drafting in parallel. Wave 3: WP3 completion. Wave 4: WP4, then WP5 and WP6.

Tests cover existing whole-namespace imports unchanged; selective imports of functions/types/enums/generic templates/constants; selective import ambiguity/private/unknown; namespace aliases in types, expressions, calls, enum construction/matching, generic type arguments, and constant references; alias conflicts and chained/selective alias rejection; library-root loading for selective/alias imports, transitive imports, `--lib`/`--lib-dir`; cross-namespace private access still rejected; generic clones and methods using imported symbols; parser recovery; identifier regressions for `using`/`as`; multi-file application behavior. Unit tests can build multiple `Program` files and inspect driver/library loading behavior.

Verification: `ctest -R imports_unit`, `run_tests.py --filter import --require-windows`, `libraries.py --require-windows`, `library_driver.py`, `applications.py --require-windows`, regression filters `generic`, `const`, `enum`; full `library_driver` CTest target. Acceptance: all import forms compile/run on Linux and Windows/Wine; existing library and application suites pass; no emitted symbol/ABI changes; new diagnostics exact; docs updated.

Risks: this is a broad refactor because `usings` is threaded through all name resolution and generic cloning; ambiguity/visibility order must preserve current behavior; driver loading module roots for dotted paths can mis-handle user-provided files/cycles; library namespace matching must stay strict. Non-goals: multiple namespace blocks per file, nested namespace syntax changes, renaming/re-exporting symbols, glob imports, package manifests/versioned dependencies, import aliases for symbols, namespace-private modules beyond existing `public`/`private`, conditional visibility.

M5 delivery: `UsingDecl`/`UsingKind` metadata replaces string usings on all declarations; `Parser::parse` parses `using QualifiedName [as Identifier];`; `Sema::resolveImports` resolves and annotates unique file import lists once after symbol/template registration, validates `E0470`–`E0474`, and enforces whole-before-selective precedence and eager selective ambiguity. `ConstEvaluator` and all sema lookup helpers consume resolved imports/aliases; driver queues the first import segment as the library root (skipping alias roots and already-provided namespace prefixes). Added `imports_unit`, positive `import_selective_lib.nife`/`import_alias_lib.nife`, 13 `import_*` compile-fail fixtures, and multi-file `imports_app`; verification: `run_tests.py --filter import --require-windows` 53/0, regression filters `generic` 315/0, `enum` 329/0, `const` 87/0, `library_driver.py` passed, `applications.py --no-windows` passed Linux+compile, `libraries.py --no-windows` 47 libraries/10 groups; `applications.py --require-windows` passed Linux and Windows/Wine checks, `libraries.py --require-windows` passed 47 libraries/10 groups on both targets, and all 23 unit binaries passed. Native Windows execution remains unverified.

---

## M6 - Delegates and non-capturing closures

### Goal and syntax

First-class function values for callbacks without heap allocation: nominal `delegate` types, references to top-level functions, and non-capturing function literals. Capturing closures are a separate gated milestone (M8).

```nife
public delegate i32 Transform(i32 value);

private i32 Double(i32 x) => x * 2;

public i32 Apply(Transform f, i32 value) => f(value);

public struct Button {
    public Transform OnClick;
}

public i32 Main() {
    Transform twice = (i32 x) => x + x;
    Button b = Button(Double);
    return Apply(twice, b.OnClick(21)); // 84
}
```

- **Delegate declaration:** top-level contextual `delegate`, optional `public`/`private` (default private), return type, name, parameter list, and `;` (no body). Parameter modes must be by-value (no `in`/`ref`/`mut`), no `void` parameters, no `buffer`; return `void` or a concrete value type is allowed. Delegate types are nominal, non-generic, non-owning, copyable value types. Generic delegate declarations, modifiers (`export`/`extern`/`static`/`unsafe`), missing `;`, duplicate names/conflicts, and unsupported parameter/return types report `E0700`.
- **Representation:** `Type::Kind::Delegate` with a delegate id. Layout is a 16-byte aggregate `{u64 code; u64 env}` (alignment 8), value-copy semantics, no owner/drop. `isAggregate` classification is extended where needed so internal by-value/`in`/return paths use existing aggregate staging/ABI codegen; C ABI classification rejects delegate types and containing structs (`E0704` plus existing `E0385`/`E0391`/`E0393` as appropriate). Allowed positions: locals, by-value/`in` parameters, returns, struct fields, concrete fields inside generic struct templates, and delegate calls. Rejected in M6: generic type arguments (`E0503`/`E0704`), payload-enum payload fields (`E0704`), `buffer`/views, `export`/`extern`/shared signatures/bodies crossing C ABI (`E0704`), and constants/patterns.
- **Function references:** a visible, non-generic, non-method, non-extern Nife function whose by-value parameter and return types exactly match the expected delegate type converts implicitly (`Transform f = Double;` or as an argument/field initializer). Wrong signature, generic/method/extern/builtin target, private/inaccessible target, or missing target reports `E0701`. Each referenced target gets a shared generated internal thunk with an extra hidden first `u64` environment parameter that ignores it and calls the target with the original arguments; no direct `Call` node is required at the reference site.
- **Function literals:** `(i32 x) => expr` and `(i32 x) => { ... }` require an expected delegate type from an initializer, parameter, return? (no return-type inference: call/assignment/struct field/argument context only), or explicit variable annotation; no expected type or ambiguous context reports `E0702`. The literal is checked as an ordinary Nife function with its parameters and expected return type; it may call any visible function/builtin and use its parameters/locals, but referencing outer locals, parameters, `this`, or declaring `mut` captures reports `E0705` (capturing is M8). Non-capturing literals compile to synthesized internal functions with the same hidden environment parameter, distinct deterministic symbols, and normal internal ABI.
- **Invocation:** `f(args...)` where `f` is a delegate-typed local/parameter; `s.Handler(args...)` where `Handler` is a delegate-typed struct field and no method of that name exists (methods retain precedence and collisions follow existing rules). Argument arity/type checks reuse `E0331`/`E0310`; calling a non-callable value or missing callable field reports `E0703`. The hidden environment argument is passed as the first internal argument (zero in M6); the code pointer is called indirectly with the ordinary internal calling convention for the synthesized signature. Arguments evaluate left-to-right, delegate values copy, and no null/nil delegate literal exists; definite initialization and constructors ensure every delegate value has a non-null code pointer. Mutating a mutable delegate local is allowed (`f = Other;`); capturing delegates for escape is M8.
- **No captures, bound methods, variance, or runtime:** delegate values have no environment payload until M8; no heap allocation, reference counting, closure object, or null check. Bound method values (`obj.Method` with receiver) and generic delegate declarations are deferred.

### Diagnostics

| Code | Condition |
| --- | --- |
| `E0700` | Invalid delegate declaration (modifiers, generic parameters, parameter modes, unsupported types, duplicate/conflicting name, malformed `;`) |
| `E0701` | Invalid function reference/target for a delegate (signature mismatch, generic/method/extern/builtin target, unresolved/private target) |
| `E0702` | Function literal lacks expected delegate type or is used in an unsupported literal context |
| `E0703` | Delegate call target is not callable/delegate-typed, or field call has no callable delegate field |
| `E0704` | Delegate used in an unsupported position (generic type argument, payload-enum field, C ABI export/extern/shared signature, constant, other disallowed position) |
| `E0705` | Non-capturing literal references an outer local/parameter/`this` or attempts a capture-like construct (M8 replaces this for allowed captures) |
| Reused | `E0310`/`E0331`/`E0332` argument and overload-style checks, `E0404` private access, `E0412`/`E0205` name/type lookup, `E0318`/`E0320` place rules |

### Codegen and ABI

- Extend `Type::Kind` handling, layout/size/alignment, struct fields, aggregate staging, member access, `emitStructValue`, and ABI classification for the 16-byte delegate aggregate. It is internal Nife ABI only; the C ABI classifier rejects delegates and aggregates containing them.
- Sema synthesizes internal functions for thunks and function literals with the hidden `u64` environment parameter first and records each delegate value's target symbol. Codegen emits their addresses with `Assembler::leaSymbol` (existing RIP-relative fixup path) and stores `{code, 0}`. Reachability scheduling must include every function referenced by a delegate (thunk and target), even without a direct call site, while still excluding them from `Main`/exports/shared exports.
- Add `Assembler::callReg(Reg)` (`FF /2` with REX.B) in `x64.h/.cpp`. Lower delegate calls through the existing argument/return staging code: place all arguments as for an ordinary internal call (including hidden env as argument zero), load the code pointer from the delegate value into a scratch register after argument setup, and issue the indirect call. Preserve SysV and Windows x64 register/stack argument placement and struct/aggregate return staging; exclude indirect call functions from the current pure single-return inliner.
- Delegate copies use existing aggregate copy paths; structs containing delegates remain internal; no runtime helper, allocator, or ELF/PE emitter changes are expected (`leaSymbol` reuses call fixups). Verify fixup patching and relocation on Linux and Windows/Wine.

### Tests and work packages

| Package | Specialist role | Owns files | Depends on | Deliverable |
| --- | --- | --- | --- | --- |
| M6-WP1 | `orchestra-implementer` (frontend parser/AST) | `src/frontend/ast.h`, `src/frontend/parser.h`, `src/frontend/parser.cpp`, `src/frontend/generics.cpp` | M5 complete | Delegate declarations, function literal AST, type/expression plumbing |
| M6-WP2 | `orchestra-implementer` (sema) | `src/frontend/sema.h`, `src/frontend/sema.cpp`, `src/frontend/ownership.cpp` (only if flow scans need new expression kinds) | M6-WP1 | Delegate type resolution/position checks, references/thunks/literals, call resolution, diagnostics |
| M6-WP3 | `orchestra-implementer` (codegen/x64) | `src/codegen/codegen.cpp`, `src/codegen/x64.h`, `src/codegen/x64.cpp`, `src/codegen/abi.h` (only if classification needs it) | M6-WP2 | Delegate layout/copies, reachability, indirect calls, x64 indirect-call encoding |
| M6-WP4 | `orchestra-implementer` (tests) | `tests/unit/delegate_tests.cpp` (new), `CMakeLists.txt`, `tests/cases/delegate_*.nife`, `tests/compile_fail/delegate_*.nife`, `tests/apps/delegate_app.nife` (if useful) | M6-WP1 contract; final run after WP3 | Unit tests, positive/compile-fail fixtures, app case |
| M6-WP5 | `orchestra-verifier` | none (read-only) | WP1-WP4 | Linux/Windows focused, struct ABI, application, regression runs |
| M6-WP6 | `orchestra-reviewer` | none (read-only) | M6-WP5 | Review call ABI, reachability/fixups, symbol uniqueness, C ABI exclusion, test gaps |
| M6-WP7 | `orchestra-scribe` | `README.md`, `lib/README.md`, `src/README.md`, `plans/language-completeness.md` | M6-WP6 | Document delegate syntax/semantics, limits, diagnostics, verified status |

Wave 1: WP1. Wave 2: WP2 and WP4 drafting in parallel. Wave 3: WP3 and test completion. Wave 4: WP5, WP6, WP7.

Tests must cover named-function references and literals assigned/initialized/passed/returned/stored in struct fields; void returns; all scalar and aggregate parameter/return types (including structs) under Linux and Windows ABI; direct and field invocation; mutable delegate reassignment; delegate-typed generic function parameters/returns (not generic type arguments); `in` delegate parameters; recursion/mutual calls through delegates; multiple literals/thunks and deterministic unique symbols; reachability (unused thunks not emitted, used targets emitted); C ABI rejection; invalid declarations/references/calls; non-capturing literal referencing outer locals (`E0705`). Unit tests cover parser/AST, parser recovery, layout/alignment 16/8, symbol mangling/uniqueness, reachability edges, and `Assembler::callReg` bytes/relocations.

Verification: `ctest -R delegate_unit`, `run_tests.py --filter delegate --require-windows`, `struct_abi.py --require-windows`, `applications.py --require-windows`, regressions `--filter generic`, `--filter method`, `--filter memory_view`; full `ctest -R 'struct_abi|binary_emitters|elf_imports|pe_imports'` where relevant. Acceptance: positive and compile-fail cases pass Linux and Windows/Wine; indirect-call ABI matches direct-call ABI for all tested signatures; no runtime/C ABI changes; no symbol collisions; docs updated.

Risks: indirect-call register clobbering and Windows shadow-space/stack argument placement; hidden env arg shifting existing ABI locations; reachability of non-called delegate targets and fixup emission; symbol collisions across generic clones; function literal expected-type contexts; struct-containing-delegate layout/ABI leakage; keeping delegates out of C ABI. Non-goals: capturing closures (M8), bound method values/receivers, delegate variance/casts, null delegates/optional nullability, generic/variadic delegates, delegates as generic type arguments or payload fields, callbacks through C ABI/native extern, heap allocation.

M6 delivery: `Type::Kind::Delegate` (id + 16-byte align-8 Copy aggregate), `Program::delegates`, parser contextual `delegate` declarations and `FunctionLit` expressions, `resolveDelegates`, function-reference thunk synthesis with hidden `u64` env, capture-detecting literal checks (`E0705`), implicit/field delegate calls, and diagnostics `E0700`–`E0705` are implemented. Codegen materializes `{code,0}` via `leaSymbol`, lowers calls through existing aggregate staging with `Assembler::callReg`, and keeps thunk/literal symbols internal/reachable-only. Added `delegate_unit`, five positive `delegate_*` cases, and 25 `delegate_*` compile-fail fixtures; verification: `--filter delegate --require-windows` 83/0, regressions `generic` 323/0, `method` 255/0, `memory_view` 129/0, full Linux run_tests 1392/0, all 24 unit binaries pass, `struct_abi.py --require-windows` PASS; native Windows unverified.

---

## M7 - User-defined operators and explicit conversions

### Goal and syntax

Allow applications to define readable value arithmetic, comparison, and explicit casts as ordinary internal Nife functions, without waiting for a trait/operator-trait design.

```nife
public struct Vec { public f64 X; public f64 Y; }

public Vec operator +(Vec a, Vec b) => Vec(a.X + b.X, a.Y + b.Y);
public bool operator ==(Vec a, Vec b) => a.X == b.X && a.Y == b.Y;
public f64 operator as(Vec v) => v.X;

public f64 Sum(Vec a, Vec b) => (a + b) as f64;
```

- **Declarations:** top-level contextual `operator` after optional `public`/`private` (default private), followed by a return type, operator selector, parameter list, and body (`=> expr;` or block). Selectors: binary `+ - * / % == != < <= > >= & | ^ << >>`, unary `- ! ~` (arity distinguishes unary from binary), and conversion `as` with exactly one by-value parameter. Parameters are by-value only (no `in`/`ref`/`mut`, no `void`/`buffer`/delegate/type-parameter params in M7). Operators cannot be generic, `export`/`extern`/`static`/`unsafe`, named methods, or declared in nested scopes. Invalid shape/modifiers/arity/parameter modes are `E0480`. Duplicate exact declarations in a scope or conflicting declarations for the same selector/operand types are `E0482`.
- **Eligibility:** at least one operand type must be a user-defined nominal value type (struct, scalar enum, or payload enum); operators over only builtins/`str`/`buffer` are `E0481`. Operators are resolved only from the current namespace, whole/selective imports, and qualified current-scope declarations, with visibility rules like functions. Exact operand type matching is required; there are no implicit conversions, implicit numeric promotion, or chained operator overloads. `&&`/`||` remain short-circuit boolean operators and cannot be overloaded; assignment `=` and index `[]` are not overloadable.
- **Resolution:** built-in operator semantics are consulted first for built-in operand combinations, so existing numeric/string/enum behavior cannot be shadowed. When a builtin operation is not defined or operands are user nominal types, sema looks up an exact operator declaration; missing matches keep existing operator-mismatch diagnostics (`E0311`/`E0313`, with clearer wording), and multiple matches from different imports report `E0482`. A matching operator rewrites the expression to an ordinary internal `Call` with a deterministic operator symbol (for example `Namespace.$op$Add$<operand types>`), keeping evaluation order left-to-right. `==`/`!=`: if a matching `==` exists and `!=` is not declared, `!=` lowers to the negation of `==`; if both exist, each is used directly. Ordering operators are independent. Unary `!` on a bool stays builtin; user `!`/`~`/unary `-` require exact nominal operand.
- **Compound assignment:** `a += b`, `-=`, `*=`, `/=`, `%=` where the builtin operation is not applicable and the corresponding user binary operator resolves: desugar to one evaluation of the lvalue address/value, call the operator with the current value and RHS, then assign the result using existing assignability/type checks. The lvalue must be assignable under existing rules (`E0320`/`E0362` etc.); result type must match the lvalue type (`E0310`/`E0481` wording). No new codegen evaluation duplication; if a receiver chain contains only fields/root-locals/params/`this` existing assignment lowering is reused, otherwise the compound form is rejected rather than double-evaluating.
- **Explicit conversions:** `T operator as(Source v) => ...;` defines an explicit cast `value as T`; source and target must be concrete value types with at least one user nominal type (`E0481`), no `buffer`/`void`/delegate endpoints, and exact matching. Built-in numeric/bool casts always take precedence where valid. User conversion lookup is only for combinations without a builtin cast; missing conversion keeps existing cast diagnostics, multiple matches or ambiguity reports `E0483`. No implicit conversion, no conversion chaining, no conversion in constants, and no conversion affecting generic type argument matching. `as` declarations are ordinary internal functions with deterministic symbols and no C ABI exposure.
- **Codegen/symbols:** operators and conversions are internal functions, excluded from `Main`, exports, shared exports, and C ABI signatures; they may be called from reachable code via rewritten `Call` nodes and participate in normal reachability. Existing pure inliner may inline them when eligible; otherwise existing call lowering applies. No operator-specific codegen or runtime helper.

### Diagnostics

| Code | Condition |
| --- | --- |
| `E0480` | Invalid operator declaration (selector, shape/arity, modifiers, generic/extern/export/static, parameter modes, unsupported parameter/return types, missing body) |
| `E0481` | Operator/conversion has no user-defined nominal operand or target, or uses a disallowed type/position; compound assignment non-assignable/non-matching result where no existing code fits |
| `E0482` | Ambiguous or duplicate operator declaration/resolution for operand types |
| `E0483` | Invalid or ambiguous explicit `as` conversion (missing conversion, multiple matches, disallowed endpoint, unsupported context) |
| Reused | `E0310` type mismatch, `E0311`/`E0313`/`E0315` builtin operator/cast mismatches, `E0320` immutable assignment, `E0331` arity, `E0360`-`E0363` value modes/borrows, `E0404` privacy, `E0205`/`E0332` name resolution |

### Codegen and ABI

No layout, ABI, runtime, or x64 emitter changes. Sema rewrites valid operator/compound-assignment/conversion expressions into ordinary `Call`/`Assign` AST shapes; operator symbols are collision-free internal link names, deterministic across namespaces/operand types, excluded from entry/export selection like methods. Compound assignment reuses existing lvalue/assign lowering with a staged RHS and single lvalue evaluation; verify no double evaluation or changed evaluation order. No new diagnostics leak into existing builtin operator fast paths/constant folding, and generic clones re-check rewritten calls per concrete instantiation (operator declarations are checked once against concrete types).

### Tests and work packages

| Package | Specialist role | Owns files | Depends on | Deliverable |
| --- | --- | --- | --- | --- |
| M7-WP1 | `orchestra-implementer` (frontend parser/AST) | `src/frontend/ast.h`, `src/frontend/parser.h`, `src/frontend/parser.cpp`, `src/frontend/generics.cpp` | M6 complete | Operator/conversion declaration AST and parser, clone handling |
| M7-WP2 | `orchestra-implementer` (sema) | `src/frontend/sema.h`, `src/frontend/sema.cpp`, `src/frontend/ownership.cpp` (only if compound-assign/flow traversal needs it) | M7-WP1 | Registration/resolution, rewrites, diagnostics, visibility/ambiguity |
| M7-WP3 | `orchestra-implementer` (tests) | `tests/unit/operator_tests.cpp` (new), `CMakeLists.txt`, `tests/cases/operator_*.nife`, `tests/compile_fail/operator_*.nife` | M7-WP1 contract; final run after WP2 | Unit, positive, compile-fail coverage |
| M7-WP4 | `orchestra-verifier` | none (read-only) | WP1-WP3 | Linux/Windows focused, regressions, struct ABI checks |
| M7-WP5 | `orchestra-reviewer` | none (read-only) | M7-WP4 | Review resolution/coherence, evaluation order, compound assignment, ABI/symbol rules |
| M7-WP6 | `orchestra-scribe` | `README.md`, `lib/README.md`, `src/README.md`, `plans/language-completeness.md` | M7-WP5 | Document operators/conversions, precedence, diagnostics, verified status |

Wave 1: WP1. Wave 2: WP2 and WP3 drafting in parallel. Wave 3: WP3 completion. Wave 4: WP4, WP5, WP6.

Tests cover every binary/unary selector, equality/inequality derivation and explicit overrides, ordering, conversions, compound assignment single-evaluation of receiver expressions, operator visibility/ambiguity, builtin behavior unchanged (including numeric/string/enum fast paths and constant folding), operators in generic/concrete methods and imported namespaces, operator functions using buffers/ownership/views correctly, symbol reachability/exclusion, and compile-fail cases for `E0480`-`E0483` plus reused codes. Unit tests cover parser shape, operator table keys, rewritten AST/calls, deterministic symbols, and evaluation-order assertions.

Verification: `ctest -R operator_unit`, `run_tests.py --filter operator --require-windows`, `struct_abi.py --require-windows`, `applications.py --require-windows`, regression filters `generic`, `const`, `enum`, `payload`, `method`, `memory_view`; no changes to existing operator semantics on builtin types. Acceptance: all positive/compile-fail cases pass Linux and Windows/Wine; builtin operations and constant folding match prior results; no C ABI/layout/runtime change; no double evaluation; docs updated.

Risks: lookup/coherence ambiguity across imports, builtin precedence accidentally broken, parser ambiguity for contextual `operator`/`as` selector, compound assignment double evaluation/ordering, rewriting expressions into calls interacting with inliner/generic clones/constants, ensuring user `==` does not silently change payload-enum match or union rules beyond expression equality. Non-goals: operator traits/interface-based overloading, implicit conversions, conversion chains, custom precedence/assignment/index/deref operators, generic operator declarations, operators on builtins/str/buffer, C ABI operators, compile-time operator evaluation in constants (constants stay literal/numeric-only in M4).

M7 delivery: top-level `OperatorDef`/`Program.operators` declarations parse contextual `operator` selectors (binary/unary/`as`) with modifier/generic/nested recovery and preserve ordinary identifiers/functions named `operator`; `resolveOperators` validates concrete by-value signatures, nominal eligibility, duplicate/conflict rules, deterministic internal `$op$` symbols, and visibility through current-namespace/whole-import lookup while leaving selective imports/types/aliases intact. Sema rewrites operator/conversion expressions to ordinary internal `Call` nodes, derives missing `!=` as `!(==)`, keeps built-in numeric/string/bool/scalar-enum behavior first, desugars Copy nominal local/pure-field compound assignment to a single operator call plus assignment, and keeps missing conversions on existing `E0315`/`E0703` paths. Added `operator_unit`, seven positive `operator_*` cases, and 36 `operator_*` compile-fail fixtures; verification: `--filter operator --require-windows` 111/0, regressions `generic` 327/0, `const` 89/0, `enum` 333/0, `payload` 111/0, `method` 257/0, `memory_view` 129/0, `delegate` 85/0, full Linux run_tests 1472/0 (143 Windows executions skipped), all 25 unit binaries pass, `struct_abi.py --require-windows` PASS, `library_driver.py` PASS, `applications.py --require-windows` PASS on Linux+Wine and `libraries.py --require-windows` PASS (47 libraries/10 groups on both targets); native Windows unverified.

---

## M8 - Capturing closures (gated)

### Gate and goal

Do not start M8 until M6 delegates are verified and a short design review confirms the environment/escape rules below against the landed ownership/classes state. If classes/owned-handle plans provide a better store for escaping closures, defer M8 and revisit it; M1-M7 are independently useful. M8 adds synchronous, non-escaping capturing closures using stack environments and the existing 16-byte delegate representation; it does not add heap allocation.

```nife
i32 ApplyNow(in Transform f, i32 x) => f(x);

i32 CaptureDemo() {
    i32 base = 10;
    i32 local = 5;
    Transform add = (i32 x) => x + base;
    Transform inc = (i32 x) => x + local;
    return add(1) + ApplyNow(in inc, 7); // 23; neither closure can escape
}
```

### Syntax and semantics

- **Literals with captures:** reuse `(params) => expr/block` syntax and expected delegate types. Free variables that resolve to enclosing locals/parameters/fields are captured by value at literal evaluation; captures are immutable snapshots read-only inside the closure. Capture types must be copyable and transitively free of `str`, `buffer`, views, delegates, classes/owned handles, and type parameters (`E0710`); `this` capture, capturing by `in`/`ref`, and mutable/by-reference captures are rejected (`E0710`/`E0712`). Captures are evaluated in lexical declaration order of the captured bindings at literal creation (no side effects because no buffer/owned types are captured); the environment contains copies only.
- **Environment and lifetime:** each capturing literal allocates an anonymous environment object in the creating function's frame at function scope (slots retained to epilogue, not reused by block scopes). The delegate value carries `{closure code, env pointer}`. The synthesized closure function has the existing hidden `u64` environment argument plus normal parameters; sema rewrites captured-variable reads in its body to internal environment-load expressions at fixed offsets. The closure is valid only while the creating function activation is live.
- **Delegate provenance and escape rules:** track a delegate local's provenance as `plain` or `frameEnv` through assignments and control-flow joins conservatively (any path assigning a capturing closure makes the slot `frameEnv`, clearing only on unconditional overwrite). `frameEnv` values may be invoked locally and passed to `in delegate` parameters or assigned to other locals in the same function; they may not be returned, stored in structs/fields/payloads/arrays, assigned to outer-scope/captured slots, passed by value to ordinary delegate parameters, captured by another closure, or used where a value escapes the creating activation (`E0711`). Passing by reference to an `in delegate` parameter is allowed; inside the callee a delegate `in` parameter is callable but cannot be copied out, returned, stored, or passed by value (`E0713`). Owned/non-capturing delegate values may be passed to `in delegate` parameters as today's by-address aggregates. Branch joins that could contain a `frameEnv` remain `frameEnv` until overwritten; no runtime tracking.
- **Calls/lifetimes:** calling a capturing closure executes the synthesized function with its environment pointer; local captures are read from the environment, and mutable locals/parameters inside the closure use normal Nife rules. No reference to creating locals after return is possible under the escape rules; recursive calls/mutual recursion through a local capturing closure are allowed when the delegate slots are in scope. Closures inside generic functions/methods clone and re-check under substitution; capturing locals in loops captures the value at each literal evaluation. Capturing a `str`/buffer/view/owned value is rejected rather than risking dangling backing storage; later owned/escaping closures require a separate allocator/ownership design.
- **No new type syntax:** no `Fn`/`FnMut`/`move` keywords, no mutable closure semantics, no closure trait. `in delegate` is the only non-escaping parameter form; ordinary delegate parameters remain by-value and accept only plain delegates.

### Diagnostics

| Code | Condition |
| --- | --- |
| `E0710` | Unsupported capture type or target (`str`, `buffer`, view, delegate, class/owned, type parameter, `this`, by-reference capture) |
| `E0711` | Capturing closure (`frameEnv` delegate) escapes: returned, stored in a struct/field/payload/outer slot, passed by value, captured again, or used after its creating activation |
| `E0712` | Mutation/by-reference capture attempt or capture of an unresolved/non-local name |
| `E0713` | Invalid use of an `in delegate` parameter as a copyable/escaping value, or pass of a capturing delegate to a by-value delegate parameter |
| Reused | `E0700`-`E0705` declaration/literal/call checks, `E0310`/`E0331`, `E0320`, ownership/view diagnostics (`E0360`-`E0363`, `E0603`-`E0611`) where captures interact with owners |

### Codegen and ABI

- Reuse M6 delegate layout (16 bytes), hidden env arg, indirect call, and reachability. No runtime allocation, GC, reference counting, or C ABI change.
- Frame layout gets dedicated per-literal environment slots (sized/aligned for captured fields) retained to function exit; closure creation copies captures into those slots with existing aggregate/scalar copies and materializes `{leaSymbol(closureFn), lea env}`. Semantics checks prevent escaping, so no lifetime counters are needed.
- Synthesized closure functions receive the env pointer in the hidden argument; internal `EnvLoad` expressions copy/load capture fields via existing field-offset and load/store helpers. Sema records capture layouts and closure symbols deterministically (including generic clone context); no new assembler opcode or binary fixup type is expected beyond M6. Exclude environment-loading functions from the pure inliner and handle `frameEnv` provenance in expression/statement scans conservatively.

### Tests and work packages

| Package | Specialist role | Owns files | Depends on | Deliverable |
| --- | --- | --- | --- | --- |
| M8-WP1 | `orchestra-implementer` (frontend/closures) | `src/frontend/ast.h`, `src/frontend/parser.h`, `src/frontend/parser.cpp`, `src/frontend/generics.cpp` | M6 verified + gate review | Capture-capable literal AST, internal env-load expression, clone support |
| M8-WP2 | `orchestra-implementer` (sema/ownership) | `src/frontend/sema.h`, `src/frontend/sema.cpp`, `src/frontend/ownership.cpp` | M8-WP1 | Capture collection/layout checks, provenance/escape flow, in-delegate rules, diagnostics |
| M8-WP3 | `orchestra-implementer` (codegen) | `src/codegen/codegen.cpp`, `src/codegen/x64.h`/`.cpp` (only if M6 indirect call needs adjustment) | M8-WP2 | Env frame slots/creation, EnvLoad lowering, synthesized closure functions |
| M8-WP4 | `orchestra-implementer` (tests) | `tests/unit/closure_tests.cpp` (new), `CMakeLists.txt`, `tests/cases/closure_*.nife`, `tests/compile_fail/closure_*.nife` | M8-WP1 contract; final run after WP3 | Unit and positive/compile-fail fixtures |
| M8-WP5 | `orchestra-verifier` | none (read-only) | WP1-WP4 | Linux/Windows focused, applications, ownership/view regressions |
| M8-WP6 | `orchestra-reviewer` | none (read-only) | M8-WP5 | Review escape-analysis soundness, frame lifetime, ABI, test gaps |
| M8-WP7 | `orchestra-scribe` | `README.md`, `lib/README.md`, `src/README.md`, `plans/language-completeness.md` | M8-WP6 | Document capturing closure limits, diagnostics, verified status or gated deferral |

Wave 1: WP1. Wave 2: WP2 and WP4 drafting in parallel. Wave 3: WP3 and test completion. Wave 4: WP5, WP6, WP7.

Tests cover capturing numeric/bool/scalar-enum/numeric-struct snapshots, multiple captures/literals, loops evaluating literals per iteration, invocation through local delegate values and `in delegate` params, nested calls, generic function/method clones, recursion through a local closure, source order/shadowing, and compile-fail cases for every unsupported capture type, escape path, mutation/by-ref capture, in-param copy/return/store, and mixed plain/frameEnv branch joins. Unit tests cover capture layout offsets, provenance joins, synthesized symbols, and environment slot retention.

Verification: `ctest -R closure_unit`, `run_tests.py --filter closure --require-windows`, `applications.py --require-windows`, regressions `--filter try`, `--filter memory_view`, `--filter generic`, `--filter delegate`; full `ctest -R 'ownership|view|delegate'`. Acceptance: synchronous closures run on Linux and Windows/Wine; all escape/type cases rejected with exact diagnostics; no heap/runtime/C ABI changes; no unsound use-after-return in tests; docs updated and M8 marked gated/verified or deferred.

Risks: soundness of provenance/escape joins across branches/loops/assignments, frame-slot lifetime and reuse, generic clones, `in delegate` copying rules, interaction with owner drops/views, Windows ABI with env argument. Non-goals: heap-allocated or escaping closures, closures stored in structs/events, capturing `str`/buffer/views/owned/class values, mutable/`FnMut` captures, nested closure environment composition, concurrency/thread-safety, callbacks across C ABI, closure traits.

M8 delivery (gate review recorded in `plans/closures.md`; no classes/owned-handle plan landed, so synchronous stack-environment closures proceed): capture-capable `FunctionLit` checking with active closure contexts, copy-eligibility walking, lexical-slot-ordered environment layout, source-slot pinning, `EnvLoad` rewriting/lowering, persistent function-frame env slots, `DelegateCall` receiver env-pointer staging, branch/loop/match `frameEnv` joins with unconditional-overwrite clearing, `in delegate` forwarding/escape rules, and synchronous recursive mutable delegate-slot calls; `E0710`–`E0713` replace capture `E0705` (retired). Added `closure_unit`, six positive `closure_*` cases, and 33 `closure_*` compile-fail fixtures; M6 `delegate_capture_local.nife` retired and `delegate_capture_this.nife` moved to `E0710`. Verification: `--filter closure --require-windows` 101/0, regressions `try` 43/0, `memory_view` 129/0, `generic` 329/0, `delegate` 87/0, `ownership` 67/0, `operator` 111/0, `enum` 333/0, `payload` 113/0, `method` 259/0, `const` 91/0, full Linux run_tests 1542/0 (149 Windows executions skipped), all 26 unit binaries pass, `struct_abi.py --require-windows` PASS, `library_driver.py` PASS; `applications.py --require-windows` PASS on Linux+Wine and `libraries.py --require-windows` PASS (47 libraries/10 groups on both targets); native Windows unverified.

---

## Dependency waves and final integration

- Wave A: M1 (library + tests) and M2 (frontend/parser → sema → codegen → tests) can run concurrently; they share no files. M1 documentation waits for M1 verification; M2 documentation waits for M2 review.
- Wave B: M3 after M1 and M2; M4 after M3; M5 after M4; M6 after M5; M7 after M6. Each hands off parser/AST changes before sema, then codegen, then tests. Do not start a later milestone's parser/sema/codegen package while an earlier milestone owns the same file.
- Wave C: M8 only after M6 is verified and gate review passes; it does not block release of M1-M7.
- Each milestone has its own acceptance gate and commit series. The final integrated gate after M7 (and M8 if taken) runs a clean Release configure/build, default CTest on Linux, focused `--require-windows` suites for all new features, `libraries.py --require-windows`, `applications.py --require-windows`, `struct_abi.py --require-windows`, `library_driver.py`, and reports native Windows execution as unverified unless separately available.

```sh
cmake -S . -B build-integrated -DCMAKE_BUILD_TYPE=Release -DBUILD_TESTING=ON
cmake --build build-integrated --parallel
ctest --test-dir build-integrated --output-on-failure
python3 tests/run_tests.py --nifec build-integrated/nifec --filter 'pattern_|try_|const_|import_|delegate_|operator_|closure_' --require-windows
python3 tests/libraries.py --nifec build-integrated/nifec --require-windows
python3 tests/applications.py --nifec build-integrated/nifec --require-windows
python3 tests/struct_abi.py --nifec build-integrated/nifec --require-windows
python3 tests/library_driver.py --nifec build-integrated/nifec --build-dir build-integrated --cmake cmake
```

## Assumptions and autonomous defaults

- `Option`/`Result` ship as opt-in library modules loaded with `using Option;`/`using Result;`; no implicit prelude is added, preserving user-declared types and existing tests. A `core` catalog group is added and counted by `tests/libraries.py`.
- Error propagation uses prefix contextual `try`, because `?` is already ternary; `try` is not a reserved word for existing identifier uses that are not followed by an expression.
- Typed patterns are static type ascriptions on bindings/wildcards; Nife has no subtyping or runtime type tags beyond enum discriminants, so rejecting runtime type-test expectations is explicit.
- Pattern coverage stays conservative rather than implementing a full matrix algorithm; valid programs needing deep nested coverage use `_`/`else` in this milestone.
- Constants are top-level, scalar-only (plus `str` literals), and disappear during sema; local constants, const generics (issue #19), array lengths, and pattern literals are deferred to other plans.
- Module work keeps one namespace per file; selective imports and namespace aliases extend the existing library model rather than adding a new module/package system.
- Delegate values are nominal, 16-byte internal aggregates with a hidden environment argument from the start so M8 does not change layout/ABI; no C ABI or null delegate support is added.
- Operators/conversions are standalone free declarations, not interface/trait members; explicit conversions only, no implicit conversion or precedence changes.
- M8 is gated and may be recorded as deferred if its design review or the classes/ownership plan finds a better escaping-closure model; M1-M7 remain complete without it.
- Verification assumes x86-64 Linux and Windows/Wine tooling already used by the repository; no new test framework or external dependency is introduced.

## Cross-cutting risks

1. Shared frontend files (`ast.h`, `parser.cpp`, `sema.cpp`, `codegen.cpp`) are the main merge bottleneck; milestones must stay sequenced for those files and use disjoint test/doc ownership.
2. Pattern/matcher changes risk regressing existing guard/codegen performance; preserve the fast unit-enum path and benchmark existing match workloads before/after M2.
3. `try` early-return lowering can corrupt owner drops, stack slots, or return staging inside expressions; require focused ownership tests and code review.
4. Constant evaluation can diverge from runtime wrapping/casts/floats; tests must compare constants with literal-equivalent code on both targets.
5. Import refactoring touches every name-resolution path and generic clone; errors would silently change visibility or symbol lookup, so library/application regressions are mandatory.
6. Delegate indirect calls and function addresses affect reachability and both target ABIs; test aggregate signatures and fixups carefully and keep C ABI barriers explicit.
7. Operator resolution and compound-assignment rewrites can double-evaluate lvalues or shadow builtins; exact-match lookup and builtin precedence are non-negotiable.
8. Capturing closures depend on escape soundness; do not ship them without the gate review and negative tests for every escape path.
9. Integration with sibling traits/generic-methods/arrays/classes plans may require mechanical updates to `Type::Kind`, `Expr::Kind`, `UsingDecl`, and shared helper signatures; coordinate before merging whichever lands first and never duplicate their features.
