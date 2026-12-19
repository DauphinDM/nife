# Pass 52: zero-copy reverse string scans for Path

## Goal

Remove the three per-operation `Str.ToBuffer` allocations, zero-fills, and copies in `Path.FileNameStart`, `Path.DirectoryLength`, and `Path.ExtensionStart` while preserving exact byte offsets, path edge cases, no-write/no-fail contracts, and bounds safety on both Linux and Windows.

## Findings

- `lib/Path.nife:36-62` converts `path` with `Str.ToBuffer` in each of `FileNameStart`, `DirectoryLength`, and `ExtensionStart`, then scans the buffer backward. `tests/bench/path.nife` calls all three plus `IsAbsolute`/`HasDrive` 100k times on a ~95-byte path.
- `IsAbsolute` calls `Str.Length(path)` and then `HasDrive(path)`, which rescans `Str.Length`.
- Existing runtime has page-safe SSE2 `Str.Length`/`Str.ByteAt` and `Buffer.Find` but no reverse range scan over a `str`.
- Existing 5-argument builtins (`Buffer.Copy`) show Linux SysV and Windows x64 argument handling; Windows fifth argument sits at `[rsp+40]`.

## Scope and file ownership

One implementer owns:

- `src/frontend/builtins.h`
- `src/codegen/x64.h`
- `src/codegen/x64.cpp`
- `src/codegen/runtime_memory.cpp`
- `lib/Path.nife`
- `tests/libraries/text.nife`
- `tests/cases/reverse_scan.nife` (new, auto-discovered)
- `tests/run_tests.py`

### Builtin contract

Add two public builtins:

- `Str.LastByte(str text, i32 start, i32 end, i32 byteA, i32 byteB) -> i32`
- `Str.LastNotByte(str text, i32 start, i32 end, i32 byteA, i32 byteB) -> i32`

Both return the largest byte index `i` in `[start, end)` where the byte equals either low-8-bit `byteA`/`byteB` (`LastByte`) or differs from both (`LastNotByte`), or `-1` when empty/no match. Validate `0 <= start <= end <= Str.Length(text)` using the page-safe `Str.Length` runtime helper; invalid/reversed/out-of-range bounds return `-1` without reading. Never read outside `[0, length)`.

Runtime emitter details:

- Save the five arguments in stack locals; call `$Str.Length` with the string argument preserved; restore/validate signed bounds; check `end <= length`.
- For nonempty ranges, scan backward in 16-byte blocks only while `remaining >= 16` using unaligned `movdquXmmLoad`, broadcast low-byte patterns (dword multiply `0x01010101` or equivalent), `pcmpeqb`/`pmovmskb`/`por`, complement low 16 mask for `LastNotByte`, `bsr` highest set bit, then scalar backward tail under 16 bytes.
- Add a minimal `bsrRr` encoder (`0F BD /r`) using the existing REX/modrm style.
- Use only volatile GPRs (RAX, RCX, RDX, R8-R11) and XMM0-3; keep 16-byte stack alignment and Windows 32-byte shadow space around `$Str.Length`; preserve the Windows fifth-argument stack offset. No callee-saved register or XMM6-15 clobber.

### Path rewrites

- Inline drive detection/root calculation in each function from one `Str.Length(path)` plus direct `path[0]`/`path[1]`/`path[start]` byte access (no duplicated length scans in `IsAbsolute`).
- `FileNameStart(str)`: last separator (`/`, `\`) in `[driveStart, length)` via `Str.LastByte`; return separator+1 or `driveStart`.
- `DirectoryLength(str)`: compute drive/root as existing; find last separator to get file-name start; return `LastNotByte(root, fileNameStart, '/', '\\') + 1` when nonnegative else `root`.
- `ExtensionStart(str)`: find file-name start; preserve `length == start || last byte == '.'` rejection; find last `.` in `[start + 1, length - 1)` via `Str.LastByte` (or `-1`).
- Keep all public signatures and `IsSeparator`, `HasDrive`, `IsAbsolute` semantics. Preserve handling of empty strings, `"C:"`, `"C:/"`, `"/"`, `"///"`, `"x//y"`, `"dir/"`, `"a."`, `".env"`, `"a.b/.env"`, UNC-like `"\\\\host\\share"`.

### Tests

- Extend `tests/libraries/text.nife` with exact `FileNameStart`/`DirectoryLength`/`ExtensionStart` checks for the edge paths above and mixed `/`/`\` cases.
- Add `tests/cases/reverse_scan.nife` (`// expect-exit: 0`) oracle comparing `Str.LastByte`/`Str.LastNotByte` against naive loops for empty/small/long strings, all valid/invalid/reversed/negative/oversized ranges, boundary bytes, NUL-adjacent bytes and non-ASCII UTF-8 bytes; both polarity helpers and same-byte A/B.
- Add a Linux page-guard probe in `tests/run_tests.py` with strings ending at page offsets near `PROT_NONE`, valid/invalid ranges ending at `Str.Length`, and multi-block reverse scans, covering both helpers.
- Keep `tests/bench/path.nife` expected output `24100000` unchanged.

## Verification

- Build Release, run focused `tests/run_tests.py` filters and full non-GPU CTest 10/10.
- Benchmark full 53-fixture suite against `/tmp/opencode/nife-loop-p52-base/nifec` with staged libraries, forward and reverse order, deterministic outputs and executable sizes. Keep only repeatable wins; record rejected experiments.
- Update READMEs, `plans/performance.md`, `plans/massive-improvements.md`, integrate review, rebuild Linux/Nix/Windows packages with refreshed AUR checksum, smoke test, commit and push both branches preserving `v0.5.0` tag/assets and README lockups.

## Assumptions

- New builtins follow existing `Str.*` builtin style and are accessible publicly; low-8-bit byte arguments are masked.
- No new codegen syntax; `lib/Path.nife` public behavior must be byte-for-byte identical.

## Results

- Implemented and verified: `Str.LastByte`/`Str.LastNotByte` bounded backward SSE2 scans with `bsrRr` encoder; `Path` public functions now avoid `Str.ToBuffer` allocations/copies and share one read of length plus direct indexed bytes.
- Tests: library text edge cases, exhaustive `reverse_scan.nife` range oracle, Linux guard-page probe for both helpers; full non-GPU CTest passed 10/10.
- Benchmarks: `path` 20.310 -> 18.338 ms (-9.7%) in the full 7-run suite; focused 15-run recheck 20.253 -> 17.992 ms (-11.2%); binary 4,128 -> 3,504 B (-624 B); full aggregate 631.918 -> 626.477 ms; all outputs matched.
- Release procedure prepared in `RELEASE_GUIDE.md` for tagging `v0.6.0` after publishing this pass.
