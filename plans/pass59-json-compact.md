# Pass 59: compact JSON delimiter fast paths

## Goal

Avoid repeated native `Buffer.SkipJsonSpace` calls in dense JSON by fast-pathing already-visible delimiters/next tokens in `lib/Json.nife`, preserving exact whitespace rules, malformed rejection, recursion depth, lookup offsets and outputs, and only keeping the change if benchmarks improve `json`/`jsonlit`/`jsonlookup`.

## Scope and file ownership

One implementer owns:

- `lib/Json.nife`
- `tests/cases/json_compact.nife` (new, auto-discovered, `// expect-exit: 0`)
- `tests/libraries/formats.nife`

Do not edit runtime/codegen/builtins or other tests. Use isolated baseline compiler `/tmp/opencode/nife-loop-p56-58-cand/nifec` with its staged share for before/after timing and tests; do not run repo CMake/build/packaging.

## Findings

- `lib/Json.nife` calls `Buffer.SkipJsonSpace` at container boundaries, colons and commas (~6 calls per compact key/element in `FindKey`, ~2 per compact array/object element in `Value`).
- Current native helper validates bounds + branches per byte; dense JSON has no whitespace so calls mostly return unchanged. `json` ~15 ms, `jsonlit` ~14.6 ms, `jsonlookup` ~9.4 ms.
- Old `Space` call-site guard prototype regressed because Space was a Nife function; this only peeks and falls back to the existing native helper, must be measured.

## Change

In `Json.nife` `Value` container loop and `FindKey`:

- After parsing an element/value at index `i` with `i < n`, inspect `text[i]` once:
  - if `text[i] == close` return/continue success;
  - if `text[i] == 44` (comma): `i += 1`; if `i == n` reject as before; if next byte is JSON whitespace (`9/10/13/32`) call `SkipJsonSpace`, otherwise continue loop directly;
  - if `text[i]` is JSON whitespace: call `SkipJsonSpace` once then perform existing close/comma checks;
  - otherwise return `-1`.
- For object key/colon/value-start sites and array/object opening whitespace: skip `SkipJsonSpace` when next byte is already the required non-whitespace token (`{`, `"`, `:`, value-start byte, `}`, `]`, comma); call helper only when whitespace or at end. Preserve empty containers and end-of-input rejection.
- Keep exact JSON whitespace set (space, tab, LF, CR only; not VT/FF), depth limit 64, `true`/`false`/`null`/number/string semantics, escaped/UTF-8 keys, `TryGet` validation and unchanged outputs on failure.
- Keep code simple/no duplicated large blocks; retain `Buffer.SkipJsonSpace` as native whitespace scanner rather than reintroducing Nife `Space`.

## Tests

- Add `json_compact.nife` oracle covering compact and spaced arrays/objects, whitespace around every comma/colon including tabs/CR/LF, empty containers, deep nesting 64/65, malformed trailing comma/missing value/trailing junk, escaped/UTF-8 keys, and `TryGet`/`TryGetBytes`/`TryGetValidBytes` offsets and unchanged failures.
- Extend `formats.nife` with compact/spaced variants and sentinel unchanged lookup checks if not already covered.
- Preserve fixture outputs `json`/`jsonlit`/`jsonstr` true and `jsonlookup` 20000.

## Verification

- Benchmark before/after on isolated staged compiler for `json,jsonlit,jsonlookup,jsonstr` (11 runs warmup2); keep only if repeatable wins, report regressions. Compile/run case tests on Linux + Windows/Wine if practical.
- Conductor integrates docs/full CTest/bench/packaging/publish.

## Results

- Landed compact lookahead fast paths in `Json.Value`/`FindKey` with native `Buffer.SkipJsonSpace` fallback only on exact whitespace; unchanged whitespace set, depth, validation and lookup semantics.
- Tests: `json_compact.nife`, `formats.nife` compact/spaced/whitespace/VT/FF/depth/malformed/UTF-8/lookup sentinels; Linux + Windows/Wine passed.
- Benchmarks (paired 11-run staged): `json` -20.4%, `jsonlit` -36.0%, `jsonlookup` -9.8%, `jsonstr` -1.2% noise; repeat confirmed wins; binaries +624 to +1,424 B.
