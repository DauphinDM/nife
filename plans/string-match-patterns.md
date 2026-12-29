# String match patterns

## Goal

Complete scalar `match` with `str` scrutinees and string literal / qualified string-constant patterns.

## Design

- `Pattern` literal fields gain `literalIsString` and `literalText` (decoded token bytes); generic clones copy both.
- Parser accepts `StringLiteral` in pattern position and stores its decoded text; float literal patterns still report `E0440`.
- Sema treats `str` as a scalar pattern scrutinee (`checkMatchArms`), validates string literals/constants against `str` (`E0310` on mismatch), and tracks decoded string values across reachable arms so duplicate literals (including escape-equivalent spellings) report `E0422`. Exhaustiveness follows other scalars: a wildcard, binding, irrefutable or-pattern, or `else` is required (`E0423`).
- Qualified constant paths with declared type `str` copy the constant's evaluated text into a literal pattern; type mismatches and unknown/ambiguous constants reuse `E0310`/`E0465`/`E0332`.
- Ownership scalar match flow includes `str` so arm dispatch, guards, and arm body moves/views flow through the same source-order CFG.
- Codegen stages the `str` pointer (64-bit scalar store), loads it for the pattern, passes it with the pooled literal pointer to the existing `$Str.Equal` runtime routine via the target ABI's first two argument registers, tests the boolean result, and branches to the failure label. Literal string subpatterns work inside payload/struct patterns through the same field-address path.

## Verification

- Positive `tests/cases/string_match_patterns.nife` (Linux + Wine exit 42): escaped strings, empty string, UTF-8 bytes, or-patterns, qualified string constants (including multi-line escapes), match expressions, nested literal string payload patterns, guards with fallthrough and side-effect ordering, binding/wildcard arms.
- Compile-fail fixtures: `str_match_non_exhaustive` (`E0423`), `str_match_duplicate_literal` (`E0422`), `str_match_escaped_duplicate` (`E0422`), `str_match_type_mismatch` (`E0310`), `str_match_constant_type` (`E0310`), `str_match_int_literal` (`E0310`).
