# Mutable match pattern bindings

Status: implemented on `feat/mutable-pattern-bindings` (source `5ec831a`, tests `eaea17f`/`96b427c`). Scope: allow `mut` on match pattern bindings without changing ownership, codegen, or ABI.

## Goal

Accept `mut` on pattern bindings in statement matches and match expressions:

```nife
private i32 Read(Result r) {
    match (r) {
        Result.Ok(mut x, s) => { x += 1; return x + Str.Length(s); }
        Result.Err(mut x: i32) => { x = x - 1; return x; }
        Result.None => { return -1; }
    }
}

private i32 Score(Result r) => match (r) {
    Result.Ok(mut x, s) => x + Str.Length(s),
    Result.Err(mut x) => x,
    Result.None => -1,
};

private i32 Bump(i32 n) => match (n) { mut x => x + 1, };
```

Struct patterns accept `Point { mut X, Y }` and `Point { X: mut x }`; bindings also work in nested patterns (`Variant(Inner(mut x))`) and guards (`Pattern if expr`).

## Semantics

- Bindings remain by-value arm-local copies of the scrutinee/payload. Mutating a binding never mutates the scrutinee or original value.
- Immutable bindings keep existing behavior: assignment reports `E0320`, `ref` borrowing reports `E0362`.
- Mutable bindings are mutable arm locals under normal mutability rules: assignment, compound assignment, `ref` borrows, and `ref` local view creation work.
- Guards and bodies see mutations made in the arm; bindings do not escape the arm.
- Duplicate binding names report `E0430`. Or-pattern and comma-separated alternatives must agree on binding names, types, and mutability (`E0441`).
- Limits: `in`/`ref` pattern bindings remain unsupported (`E0431`); `mut _`, `mut` before a non-binding path/struct pattern, and struct shorthand `mut` on `_` or a colon field report `E0431`.

## Implementation

- `src/frontend/ast.h`: `Pattern::isMutable` and `PatternBinding::isMutable`.
- `src/frontend/parser.cpp`: parse `mut` for scalar/typed bindings, payload/nested subpatterns, and struct shorthand bindings; reject unsupported placements with `E0431`; propagate mutability into flat payload bindings.
- `src/frontend/sema.cpp`: install mutable binding locals/owner places, compare alternative mutability (`E0441`), propagate metadata into `PatternBinding`.
- `src/frontend/generics.cpp`: clone both flags through generic pattern/guard clones.
- No ownership, target-layout, codegen, or ABI changes; AST changes are limited to the two `isMutable` flags.

## Tests

- Adds `tests/cases/mutable_pattern_bindings.nife` (exit 42): positional/nested/typed/scalar bindings, struct shorthand/colon, match-expression and guard mutations, `ref` borrows, `ref` struct views, generic clones, shadowing, and by-value source isolation.
- Extends `tests/unit/pattern_match_tests.cpp` and `tests/unit/payload_enum_tests.cpp`.
- Adds `tests/compile_fail/pattern_alternative_mut_mismatch.nife` (`E0441`) and `memory_view_e0605_mut_binding_owner_mutation.nife` (`E0605`); repurposes `tests/compile_fail/enum_pattern_modified.nife` to `mut _` (`E0431`).
- Inventory: 182 positive cases and 971 compile-fail fixtures (13 `pattern_*`, 83 `memory_view_*`).

## Verification

- Build succeeded.
- Focused units `enum_match_unit`, `payload_enum_unit`, `pattern_match_unit`, `generics_unit`, and `match_guard_unit` passed 5/5.
- Filters `pattern` 137/0, `enum_pattern` 33/0, and `mutable_pattern` 25/0 with `windows_runtime=yes`.
- Direct Linux and Wine runs of `mutable_pattern_bindings.nife` exited 42.
- Full `run_tests.py --require-windows` passed 2329/0 with `windows_runtime=yes`. Review follow-up tests `96b427c` cover same-scope scrutinee isolation and mutable-binding view conflicts (field mutation `E0605`, reassignment `E0603`, call borrow `E0605`). Full default CTest was not run, and native Windows execution remains unverified beyond Wine.
