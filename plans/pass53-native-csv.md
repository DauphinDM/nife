# Pass 53: native CSV count and field scanning

## Goal

Move `Csv.CountBytes` and `Csv.FieldBytes` row scanning into native x64 runtime helpers so the hot 200k-iteration CSV workload avoids per-byte inline buffer bounds checks and the extra `FieldBytes -> Parse` Nife call, while preserving exact parsing, validation, partial-copy and capacity behavior for both Linux and Windows targets.

## Findings

- `lib/Csv.nife:4-63` (`Parse`) and `:65-110` (`CountBytes`) duplicate the same state machine with inline `Buffer.Read32`/`row[i]` bounds checks; `:112-115` calls `Parse` from `FieldBytes`.
- `tests/bench/csv.nife` runs 200k rounds of `Csv.CountBytes` + `Csv.FieldBytes(index=2)` on a 56-byte row (~22 ms in pass 51).
- `tests/libraries/formats.nife:64-121` covers quoted commas/newlines, doubled quotes, empty/trailing fields, malformed quotes/newlines, raw binary bytes, partial destination fills, negative/oversized indices and exact capacity behavior.
- Existing runtime helper dispatch lives in `src/codegen/runtime_memory.cpp` (`emitMemory`) and builtins table in `src/frontend/builtins.h`.

## Scope and file ownership

One implementer owns:

- `src/frontend/builtins.h`
- `src/codegen/runtime_memory.cpp`
- `lib/Csv.nife`
- `tests/libraries/formats.nife`
- `tests/cases/csv_oracle.nife` (new, auto-discovered)
- `tests/run_tests.py`

### Builtin contracts

- `Buffer.CsvCount(in buffer row) -> i32` returns the field count, or `-1` on malformed row or field-count overflow.
- `Buffer.CsvField(in buffer row, i32 index, ref buffer dest) -> i32` returns bytes written for selected field, `-1` for negative index, malformed row, missing selected field, or insufficient destination capacity; writes bytes progressively as existing `Parse` does (invalid/missing later field still returns `-1` after any earlier writes).

Both validate lengths with signed-extended header values before pointer work; pair word loads only when `n - i >= 4`; scalar loads only `i < n`; destination writes only after checking `written < capacity`.

### Exact state machine to mirror

For both helpers:

1. Loop with `i=0`, `field=0`.
2. Pair skip while `n - i >= 4`: read little-endian 32-bit `pair`; break unless `(pair & 0xFF00FF00) == 0x2C002C00`, `(pair & 255) > 44`, and `((pair >> 16) & 255) > 44`; for field helper also break when `index == field || index == field + 1`; otherwise `i += 4; field += 2`.
3. If `i == n`: if `field == 2147483647` return `-1`; increment field once and finish.
4. Read `c = row[i]`. If `c == 34` (quote):
   - `i += 1`; loop: if `i == n` return `-1`; `c = row[i]`; if `c == 34`, `i += 1`, and if `i == n || row[i] != 34` break (doubled quote falls through and is copied once).
   - For field helper, if `field == index`: if `written == capacity` return `-1`; write `c`, `written += 1`.
   - `i += 1`; continue quote loop.
   - After closing quote: if `i != n && row[i] != 44` return `-1`.
5. Else unquoted:
   - Loop: if `c == 44` break; if `c == 34 || c == 10 || c == 13` return `-1`; copy `c` if selected; `i += 1`; if `i == n` break; `c = row[i]`.
6. After field: if `field == 2147483647` return `-1`; `field += 1`; if `i == n` break; `i += 1`; continue outer loop.
7. Count returns `field`. Field returns `index < field ? written : -1`.

Use only volatile GPRs, no stack frame/calls required, preserve SysV and Windows x64 argument registers; Count and Field may share one C++ emitter parameterized at codegen time.

### Library rewrite

- `Csv.CountBytes(in row)` becomes `return Buffer.CsvCount(in row);`.
- `Csv.FieldBytes` becomes `return Buffer.CsvField(in row, index, ref dest);` (negative index handled natively).
- Remove now-unused private `Parse`; keep string wrappers `Count(str)`/`Field(str,...)` unchanged.

### Tests

- Extend `tests/libraries/formats.nife` with rows >4/16/64 bytes, quoted commas/CR/LF/doubled quotes at first/middle/last fields, embedded NUL and bytes >127 in quoted/unquoted fields, leading/trailing/empty fields, malformed quote/newline after selected field, index past end/negative, exact capacity and capacity failures, and partial writes.
- Add `tests/cases/csv_oracle.nife` (`// expect-exit: 0`) with a deterministic LCG-based naive reference comparing `Csv.CountBytes`/`Csv.FieldBytes` over generated rows with characters from NUL, quote, comma, CR, LF, letters, digits and high bytes, varying buffer lengths and all indices including invalid, plus destination sentinel/capacity checks.
- Add a Linux page-guard probe in `tests/run_tests.py` following existing guard probe patterns: row ending exactly at `PROT_NONE` for lengths around scalar/pair boundaries and quotes at the end; destination buffer ending at page end with exact capacity and overflow rejection.
- Keep `tests/bench/csv.nife` output `25200000` unchanged.

## Verification

- Build Release, run focused case/library tests including Windows under Wine, then full non-GPU CTest 10/10.
- Controlled full 53-fixture benchmark vs `/tmp/opencode/nife-loop-p53-base/nifec` with staged libraries, forward and reverse; verify deterministic outputs and record `csv` delta plus aggregate/bytes.
- Update READMEs, plans, packaging; integrated review; rebuild Linux/Nix/Windows packages + refreshed AUR checksum + smoke tests; commit/push both branches. Keep `v0.5.0` and `v0.6.0` releases untouched; release again later when meaningful.

## Assumptions

- Preserve exact current Csv behavior, including pair fast path and partial output before a later error; malformed rows still return `-1`.
- Builtin byte arguments/index are signed `i32`; lengths are nonnegative buffer headers.

## Results

- Implemented and verified: `Buffer.CsvCount`/`Buffer.CsvField` parameterized native scanner mirrors pair skip, quotes/doubled quotes, malformed rejection, field overflow guard, progressive capacity-checked writes and negative index handling with volatile GPRs only and both ABIs.
- Tests: extended `formats.nife`, added deterministic `csv_oracle.nife`, added Linux PROT_NONE row/destination guard probes; Linux and Windows library suites and full non-GPU CTest passed 10/10.
- Benchmarks: `csv` 22.088 -> 12.338 ms (-44.1%), executable -784 B; full aggregate 632.801 -> 617.561 ms (-2.4%), total bytes -784 B.
