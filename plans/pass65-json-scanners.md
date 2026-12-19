# Pass 65: JSON delimiter and key scanning wins

## Goal

Speed up `jsonstr`, `jsonlookup`, `json`, `jsonlit` with bounded scanning while preserving strict validation order and output.

## Work packages

1. Library SWAR in `lib/Json.nife`:
   - `NumberEnd`: 4-byte guarded digit words in integer 1-9 branch (never after leading `0`), fraction and exponent loops; preserve single-digit fast paths, `-0`, `01` rejection, `.`/`e` digit requirements.
   - `FindKey`: single-pass key end+match and scalar value inline; keep full validation of nonmatching keys (malformed key returns false), surrogate/UTF-8 decoded matching, first-match and offset/length-on-success only.
2. Native SSE2 `Buffer.JsonStringEnd(in text, start, n) -> i32` in `src/frontend/builtins.h` + `src/codegen/runtime_memory.cpp`:
   - Validate `0 <= start < n <= Buffer.Length`; scan 16-byte blocks only when `n - i >= 16`; mask quote/backslash/control/signed-high; scalar tail; reuse exact UTF-8/escape rules from existing StringEnd; return -1 on unterminated/invalid bounds. Guard-page test for 4080 boundary.
   - Delegate `StringEnd` or call sites; compare against combined library key scan before keeping both.
3. Tests: boundary lengths 15/16/17/31/32/33, controls/escapes/UTF-8 crossing 16-byte blocks, number grammar edges, key lengths/mismatch/escapes/malformed nonmatching keys, guard page, existing formats/json_compact oracles; Linux + Windows/Wine.
4. Benchmark paired vs previous pass baseline: all four JSON fixtures; keep reproducible wins, no `json`/`jsonlit` regression; record rejected variants.

## Assumptions

- No ABI change for shared libraries; helper uses volatile regs only, no mutable state.
- Keep exact JSON validation and existing API names.
