# Tests

The tests are split between C++ unit tests for the binary emitters, struct layout, aggregate ABI classification, struct method analysis, enum/`match` analysis, payload-enum/pattern/match-expression analysis, and generics, and Python scripts that drive `nifec` against both targets.

Build and run the default suite from the repository root:

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
ctest --test-dir build --output-on-failure
```

## CTest targets

CMake registers the Python-driven tests when Python 3 is found at configure time.

| Test | Entry point | Covers |
| --- | --- | --- |
| `binary_emitters` | `tests/unit/binary_tests.cpp` | ELF64 and PE32+ headers, program headers, sections, NOBITS `.bss` zero-data segments, import tables, fixups, branch relaxation boundary/fixup compaction tests, and exact SIB/BSWAP/BTC/BTR encoder byte assertions. |
| `elf_imports` | `tests/unit/elf_imports.cpp` | Dynamic ELF layout, `GLOB_DAT` relocations, import validation, and conflicting symbol rejection. |
| `pe_imports` | `tests/unit/pe_imports.cpp` | Multiple DLL import descriptors, table alignment, malformed imports, and deterministic output. |
| `shared_emitters` | `tests/unit/shared_tests.cpp` | Shared ELF `ET_DYN` segments, hashes, dynamic symbols, GLOB_DAT/GOT layout, PE32+ DLL flags, `.edata` export tables, base relocation blocks, and shared-emitter rejection paths. |
| `struct_layout` | `tests/unit/struct_layout_tests.cpp` | Value-struct layout offsets/sizes/alignment/padding, nested structs, recursive/duplicate/illegal-field diagnostics. |
| `struct_abi_unit` | `tests/unit/struct_abi_tests.cpp` | System V AMD64 struct classification (INTEGER/SSE/MEMORY chunks, nested/padded/odd sizes, GPR/XMM counts, atomic placement rollback, over-exhausted counter independence, deep nesting/cycle safety) and Windows x64 direct 1/2/4/8-byte versus by-reference/sret predicates, including the extended enum-field 4-byte `INTEGER` classification matrix for enum-only/padded/mixed/16/20/24-byte/nested structs, plus payload-enum layout assertions and memory/non-direct classification (System V `MEMORY`, Windows by-reference/sret at 8/16/24 bytes, including structs containing payload enums and a manually constructed aggregate) while preserving scalar-enum expectations. |
| `method_unit` | `tests/unit/method_tests.cpp` | Struct method metadata, hidden receiver mode (`in`/`ref`), internal link-name uniqueness, implicit field rewrite, and method/`this` diagnostics (`E0401`–`E0408`). |
| `enum_match_unit` | `tests/unit/enum_match_tests.cpp` | Enum/match metadata and `Pattern` AST shape, explicit/implicit/negative discriminant resolution, enum-containing struct fields, methods with enum parameters/returns, match arm/exhaustiveness flags, namespace/privacy/usings/shadowing/ambiguity diagnostics, multi-file lookup, and clean payload declaration/binding-pattern analysis replacing the old deferred payload cases. |
| `payload_enum_unit` | `tests/unit/payload_enum_tests.cpp` | Payload-enum metadata and exact layout offsets/sizes/alignment/padding (payload-free enums unchanged, explicit/negative/auto discriminants, nested payloads, struct fields, declaration-order and multi-file resolution), pattern/binding AST/slots/scopes/shadowing/immutable copy bindings, match-expression result typing/nesting/single-scrutinee rules, construction/operator/member diagnostics, binding assignment/borrow diagnostics (`E0320`/`E0362`), payload-enum equality/ordering/casts/ternary/member rejections (`E0313`/`E0311`/`E0315`/`E0337`/`E0412`), new diagnostics `E0426`–`E0434`, and enum/payload C ABI rejections (`E0385`/`E0391`/`E0393`). |
| `generics_unit` | `tests/unit/generics_tests.cpp` | G1 generic declarations and type-parameter metadata, nested type arguments and `GtGt` splitting, turbofish/qualified calls, comparison/shift non-regression; substitution, concrete cache/id distinctness, nested generic layouts, owner-method metadata and link names; explicit and inferred type arguments (`E0501`–`E0508`), mangling/collision resistance, concrete generic ABI classifier assertions, and codegen symbol/reachability checks (unused templates/instances absent, generic `Main` excluded). G2a generic-enum unit cases are pending WP-G2c. |
| `integration` | `tests/run_tests.py` | Positive programs in `tests/cases/` (including bounded pure-function inlining, side-effecting argument evaluation order, recursive and nested call paths in `inline_values.nife`, register-allocated loop locals with reference and nested-call cases in `loop_registers.nife`, non-loop and call-live callee-saved placement in `nonloop_registers.nife`/`call_live_registers.nife`, five-register R15 loop/call cases in `r15_loop.nife`, SSE2 vector loop edge/guard/div-mod/conditional cases in `vector_loops.nife` and byte-buffer fill/sum/tail cases in `vector_buffer.nife`, value structs copies/nesting/field checks in `structs_values.nife`/`structs_layout_types.nife`/`structs_refs.nife`/`structs_loops_scopes.nife`, internal by-value params/returns with nested/`str` fields, recursion, ownership, evaluation order, and platform ABI coverage in `structs_by_value.nife`/`structs_by_value_abi_internal.nife`/`structs_by_value_eval_order.nife`/`structs_by_value_ownership.nife`/`structs_by_value_recursion.nife`, M3.1 methods/`this` explicit/implicit fields, `mut` receivers, nested receivers, shadowing, privacy, recursion, by-value structs, `str` fields, ownership/buffers, and 8/12/16/24-byte ABI returns in `structs_methods.nife`/`structs_methods_abi.nife` (eleven positive struct cases), and M3.2 enum values/equality/ternary/fields/`in`+`ref` values, methods with enum fields/parameters/returns, exhaustive/multi-pattern/`else`/nested matches, arm drops/returns, and enum-only/padded/16/24-byte/mixed enum+float ABI returns from match arms in `enums_values.nife`/`enums_match_abi.nife` (two positive payload-free enum cases), M3.3 payload enums with numeric/bool/`str`/struct/nested payloads, explicit/negative/auto discriminants, zero-padded unit variants, shadowing/copy bindings, match expressions returning scalars/`str`/structs/payload enums with nesting and single scrutinee evaluation, arm drops/control flow, structs containing payload enums, and 8/16/24/32-byte payload/containing-struct ABI calls/returns/methods/`in`+`ref`/recursion in `payload_enums.nife`/`payload_enums_abi.nife` (four positive enum/payload cases total), scalar guard-oracle checks for `Buffer.AsciiEnd` in `ascii_end.nife`, constant-length/repeated/loop-call bounds checks in `known_bounds.nife`, canonical loop-induction and buffer-length-relative proofs in `loop_bounds.nife`, short-circuit state isolation in `short_circuit_state.nife`, negative-immediate checks in `neg_literals.nife`, float hardware/literal/division edge bits in `float_math.nife`, constant string length/byte folding in `str_constants.nife`, compact JSON delimiters in `json_compact.nife`, JSON string/number/key scanning boundaries in `json_scan.nife`, number-format boundaries in `number_format_oracle.nife`, SIB register cases in `sib_registers.nife`, multiply immediate cases in `multiply_immediates.nife`, `Buffer.NewUninitialized` write/move/zero-fill checks in `buffer_uninit.nife`, and two-slot best-fit/zero-fill/isolation checks in `buffer_alloc.nife`), expected failures in `tests/compile_fail/`, Linux page-guarded `Str.Equal`, `Str.LastByte`/`Str.LastNotByte`, `Buffer.AsciiEnd`, `Buffer.Adler32`, `Buffer.Variance32`, `Buffer.MinMax32`, `Buffer.Mean32`, `Buffer.SkipJsonSpace`, `Buffer.JsonStringEnd`, `Buffer.SkipSpace`/`Buffer.TrimEndSpace`, `Buffer.CsvCount`/`Buffer.CsvField`, `Buffer.Base64Encode`/`Base64Decode`/`HexEncode`/`HexDecode`, `Buffer.IsHex`, and `Buffer.IsBase64`, SSE2 `Str.Length`, `Str.EqualIgnoreCase`, `Str.StartsWith`/`Str.EndsWith`, and `Str.Find`/`Buffer.Find` boundary checks, deterministic 400-iteration Find, whitespace range (`skip_space.nife`), reverse-scan range (`reverse_scan.nife`), and 1000-iteration case-fold oracles, 55 `struct_*` compile-fail cases (including repurposed `struct_method.nife` E0402 and `struct_this.nife` E0401, M2a `struct_by_value_*`, `struct_call_mode_mismatch.nife`, and `struct_borrow_temp_return.nife`, plus M2b export/extern allowlist cases in 12 `struct_export*.nife` and 10 `struct_extern*.nife` files), 18 `method_*` compile-fail cases covering receiver mutability/lvalues, declaration modifiers, duplicates/collisions, unknown/private methods, arity, mode mismatch, and borrow conflicts, 86 `enum_*`/`match_*` compile-fail cases (66 `enum_*`, including repurposed `enum_unsupported.nife` expecting `E0426` for a `buffer` payload, plus 20 `match_*`, including repurposed `match_payload_pattern.nife` expecting `E0429` while `match_nonvariant_pattern.nife` remains `E0421`) covering payload-free and payload enum declaration/name/variant/discriminant/privacy/constructor/C-ABI errors, layout cycle/overflow (`E0427`/`E0428`), pattern/binding rules (`E0429`–`E0431`), match-expression result/control-flow errors (`E0432`/`E0433`), guards (`E0434`), and match scrutinee/pattern/duplicate/non-exhaustive/`else` diagnostics, 7 positive `generics_*.nife` cases covering generic structs/functions/nesting/loops/methods/ABI and payload-free enum type arguments, 48 `generic_*.nife` compile-fail cases covering `E0501`–`E0508` plus existing constructor/operator/mismatch/field/entry diagnostics, and CLI argument checks. |
| `applications` | `tests/applications.py` | Console and file I/O, UTF-8 arguments and paths, `Args.Count`/`Get` under five-loop-register pressure (`args_r15`), multi-file and by-value struct ownership/bounds checks in `structs_multi`/`struct_values_app` (including `bounds-param`/`bounds-return`/`bounds-loop` exiting `101` with exact stderr) and M3.1 method/`this` ownership, nested receivers, export calls, multi-file privacy lookups, shared `MethodApi` export client with only the export symbol in ELF `.dynsym`/PE `.edata`, and method bounds fallback ops (`bounds-method`, `bounds-method-param`, `bounds-loop-method`) in `structs_methods_app`, plus enum values/methods/matches, multi-file enum visibility/usings, generated private-enum E0413 rejection, and four bounds fallback ops (`bounds-read`, `bounds-write`, `bounds-match`, `bounds-loop`) in `enums_app`/`applications.py`, plus M3.3 payload enum values/methods/matches, multi-file payload visibility/usings, generated private payload-enum E0413 rejection, and five bounds fallback ops (`bounds-bind`, `bounds-expr`, `bounds-loop`, `bounds-method`, `bounds-loop-method`; status `101` and exact stderr) in `payload_enums_app.nife`/`applications.py`, multi-file `generics_lib`/`generics_app` generic lookup/privacy/ambiguity checks and a shared `GenericApi` wrapper with only the plain non-generic export in ELF `.dynsym`/PE `.edata`, ownership, exact numeric console formatting and 2 MiB bulk stdout parity with `/dev/full`/closed-pipe/empty-write behavior, bounds checks for byte and 32-bit accesses at ordinary, wide-loop, negative, maximum, constant-buffer, register-updated, ref-mutated, generic-call-loop, stale-known-length-after-index-call (`index-call`), canonical loop-guard mutation/weak-guard/alias/overflow cases (`loop-mutable-limit`, `loop-offset`, `loop-word`, `loop-negative-start`, `loop-mid-update`, `loop-alias-*`, `loop-overflow-plus`), vector fill/sum runtime-guard fallback ops (`vector-fill-negative-start`, `vector-fill-limit-over-length`, `vector-fill-mutated-alias`, `vector-fill-tail-crossing`, `vector-sum-limit-over-length`, `vector-sum-negative-start`) and unsafe-header-mutation offsets, `Buffer.NewUninitialized` E0380 rejection outside unsafe, BMP transforms, graphics tests, broken pipes, and native output flushing. |
| `library_driver` | `tests/library_driver.py` | `--list-libs`, `--lib`, `--lib-dir`, `--native-dir`, transitive imports, toolchain and PATH discovery, native helper staging/conflicts, library diagnostics and overwrite protection, plus selective and full CMake installs (including `nifeweb-pack` and native helper layout) when given `--build-dir`. |
| `libraries` | `tests/libraries.py` | Catalog consistency (44 modules, 8 groups, Graphics 5; `WebFrame` is compile-checked and exempt from group runtime tests), all 44 library modules and eight isolated group programs, `Str.ToBuffer` on a 64 KiB string, `--lib` standalone compiles, shared-library use of a module, the example programs (`codec`, `stats`, `terrain`, `tone`, and `generics`), and installed-toolchain execution. The binary suite covers SSE2 `Buffer.Compare`/`Copy`/`Move` across 0–65-byte lengths, unequal-length prefixes, exact-bound ranges, and overlap directions plus Base64/Hex roundtrips at sizes 0–130 and direct helper boundaries/padding/capacities/sentinels with LCG `codec_oracle.nife`, shared codec-prefix oracles, scalar Adler-32 pattern/boundary checks, `Str.ToBuffer` boundary lengths, CRC-32 table boundaries (1023–1031/4096), VarInt size thresholds, direct `U32.Bswap`/`U64.Bswap` bits and Endian exact-boundary/no-partial-write checks, and long/empty/Unicode `StartsWith`/`EndsWith` cases; the formats suite covers CSV short-field pair boundaries, native scanner oracle coverage over generated valid/malformed rows, capacities, embedded high/NUL bytes, partial writes and malformed rows, JSON leading/trailing whitespace runs around 15/16/17 spaces, 79-space tails, mixed whitespace, 4-byte plain-ASCII string boundaries with escapes/UTF-8/long numbers, valid/invalid scalar/string/number values inside containers, long-key mixed-escape lookups with exact offsets and short/long key misses, and CSV empty/trailing/quoted fields plus varied-line/CRLF INI lookups; the media suite covers multi-row `Image.Crop`, odd-width `Image.FlipHorizontal`, exact-step `Image.Resize` downscaling, diagonal-line checksum with clipped/offscreen and zero/negative endpoints, 0%/99%/100%/250% audio volume cases including min/max i16 samples, and odd-rate `Audio.Square`; the text suite checks `FormatI64` at every digit-length boundary from 0 through max/min i64, UTF-8 mixed ASCII-block runs and embedded NUL at 63–65 and 127–129 bytes, long-path component lengths, mixed 9–13/32 whitespace plus high/NUL/control bytes in `Text.Trim`, native `SkipSpace`/`TrimEndSpace` range oracles (`trim_space.nife`), and trim reference/copy-isolation checks; the math suite covers 4- and 5-element `Statistics` unrolled/tail cases plus bit-exact compensated variance oracles over 1–33 elements, high offsets and signed extrema, exact `2^-53` reciprocal bits and `Noise.Value2D`/`Random.Unit` bit checks, and the collections suite covers `Sort.Ascending` radix/insertion paths with full-range signed values and trailing-byte preservation, a multi-element `IntList.RemoveAt` tail shift, Arena alignment/checkpoint/zeroed-versus-dirty/overflow/malformed-slab/owner-drop cases, and rejection of short/malformed collection buffers. |
| `window` | `tests/window.py` | Builds and runs `preview --test` on Linux and Windows targets, checking three frames by RGB readback. |
| `engine` | `tests/engine.py` | Builds `engine/gameplay.nife` with `nifec --shared` for both targets, validates ELF/PE export tables, loads the plugin with `ctypes` on Linux and a native test loader under Wine, and runs the C# engine host `--test` plus default-path and error cases. |
| `struct_interop` | `tests/struct_abi.py` | Builds the C struct ABI library/host (`tests/interop/struct_abi_{lib,host}.c`, shared header) and Nife probes (`struct_abi_exports.nife`, `struct_abi_calls.nife`), calls Nife struct exports from a C host and C struct functions from a Nife executable in both directions, and checks a shared Nife library with both a struct export and a struct import (ELF `.dynsym`/GOT and PE `.edata`/IAT). Requires GCC for Linux and MinGW + Wine for Windows checks; CTest timeout 480 s, `RESOURCE_LOCK wine`, skip code 77. |
| `webframe_pack` | `tests/webframe.py --mode pack` | No-display pack/tool oracle: scaffold create, deterministic pack SHA-256 equality, `inspect --json` entries/sizes/CRC/payload bytes, manifest/path/MIME/cap/symlink and malformed-pack rejection, and pure-Nife event framing compiled for Linux and run on Linux and under Wine with no helper import. |
| `webframe_abi` | `tests/webframe.py --mode abi` | ABI/staging oracle: Linux 8-export `nm`/`readelf` check + ctypes calls, ELF `DT_RUNPATH` `$ORIGIN`, `--native-dir` staging plus missing/identical/conflict/symlink/`--shared` cases, Windows PE exports and staged `nifeweb.dll` import table, Win32 loader under Wine checking all 8 exports and clean unsupported returns, clean scaffold exit 4, and no bundled Chromium/Node files. |
| `webframe` | `tests/webframe.py --mode runtime` | Linux-only real-helper smoke on a private Xvfb display (never caller `DISPLAY`): scaffold `--test` exits 0 after `LOAD_FINISHED`, missing-pack exits 4, direct helper probe confirms event frame bytes, rejects traversal/manifest/absolute/missing paths, checks metrics (`asset_copies=0`, `events_dropped=0`), verifies no listening TCP socket in the helper process tree, and runs a Content-Type regression probe where JS checks computed CSS style and navigates to a local `ok.html` pack entry only when CSS/JS were actually applied. Missing Xvfb/WebKitGTK/real helper exits 77. |
| `opengl` | `tests/window.py --opengl` | Optional; builds and runs `crystal --test`, checking three frames by RGBA readback. |
| `vulkan` | `tests/vulkan.py` | Optional; builds and runs `vulkan_scene --test` on Linux and Windows targets, checking three offscreen frames by RGBA readback. |

## Test layout

- `tests/cases/*.nife` are positive programs. Each starts with `// expect-exit: <code>` and is compiled for both targets; eleven `structs_*.nife` cases cover M1 value structs, M2a internal by-value structs, and M3.1 methods/`this`; `enums_values.nife` and `enums_match_abi.nife` cover M3.2 enum values/match lowering/queries and enum-field ABI; `payload_enums.nife` and `payload_enums_abi.nife` cover M3.3 payload enums, bindings, match expressions, and payload/containing-struct ABI; `nonloop_registers.nife` and `call_live_registers.nife` cover Pass 72 non-loop and call-live callee-saved placement; `vector_loops.nife` and `vector_buffer.nife` cover SSE2 loop and byte-buffer vectorization edges; seven `generics_*.nife` cases cover generic structs, constructors, nesting, inference, ABI, functions, loops, methods, and payload-free enum type arguments.
- `tests/compile_fail/*.nife` are negative programs. Each starts with `// expect-error: <diagnostic code>` and must fail on both targets with that code; 55 `struct_*` cases cover struct layout, semantics, M2a by-value restrictions, and M2b export/extern allowlist diagnostics (12 `struct_export*.nife`, 10 `struct_extern*.nife`), 18 `method_*` cases cover M3.1 method declarations, modifiers, receiver mutability/lvalues, visibility, unknown/colliding methods, and arity/mode/borrow errors, and 86 `enum_*`/`match_*` cases cover M3.2 enum declaration/name/variant/discriminant/privacy/constructor/C-ABI diagnostics and match scrutinee/pattern/duplicate/non-exhaustive/`else` diagnostics plus M3.3 payload declaration/layout/cycle/arity/binding/operator/match-expression/guard diagnostics (66 `enum_*`, including repurposed `enum_unsupported.nife` expecting `E0426` for a `buffer` payload, plus 20 `match_*`, including repurposed `match_payload_pattern.nife` expecting `E0429` while `match_nonvariant_pattern.nife` remains `E0421`); 48 `generic_*` cases cover `E0501`–`E0508` (type-parameter declarations, arity/kind, inference completeness/conflicts, layout cycles and growing polymorphic recursion, generic-derived export/extern boundaries, and own-parameter methods) plus existing constructor/operator/assignment/field/entry/mismatch codes.
- `tests/apps/*.nife` are test applications compiled by `tests/applications.py`, including `structs_multi.nife`, `struct_values_app.nife`, `structs_methods_app.nife`, `enums_app.nife`, `payload_enums_app.nife`, and the multi-file `generics_lib.nife`/`generics_app.nife` pair.
- `tests/libraries/*.nife` are group test programs for the reusable libraries; `lib/catalog.json` lists every library and its dependencies.
  `formats.nife` checks both `DateTime` range endpoints, February in century years (1900, 2000 and 2400), and unchanged `ref` outputs on conversion failure.
- `tests/unit/*.cpp` are standalone C++ unit tests linked against the compiler library, including `method_tests.cpp` for M3.1 method metadata, receiver mode, link names, implicit field rewrite, and diagnostics, `enum_match_tests.cpp` for M3.2 enum/match metadata, `Pattern` AST shape, diagnostics, and multi-file lookup, and `payload_enum_tests.cpp` for M3.3 payload-enum layout/metadata, binding/pattern scopes, match-expression typing/nesting, new diagnostics, and payload-enum rejections; `generics_tests.cpp` covers G1 parser/substitution/layout/cache/inference/mangling/ABI/codegen-symbol behavior (G2a generic-enum cases pending); `struct_abi_tests.cpp` extends its classifier matrix to enum-containing structs and adds payload-enum/containing-struct memory and non-direct assertions.
- `tests/interop/` holds the M2b C interop harness: `struct_abi.h` (fixed-width C structs with `_Static_assert` size/offset checks), `struct_abi_lib.c` (C shared library including mutating by-value callees for 16-byte structs), `struct_abi_host.c` (C host that loads a Nife shared library), and `struct_abi_exports.nife`/`struct_abi_calls.nife`.
- `tests/run_tests.py`, `tests/applications.py`, `tests/library_driver.py`, `tests/libraries.py`, `tests/window.py`, `tests/engine.py`, `tests/struct_abi.py`, `tests/webframe.py`, and `tests/vulkan.py` are the Python test drivers.

The runners put build products in temporary directories. They do not modify source files. The default CTest set has 21 targets (11 C++ unit targets and ten Python-driven targets), plus the optional `opengl` and `vulkan` tests. The unit targets are `binary_emitters`, `elf_imports`, `pe_imports`, `shared_emitters`, `struct_layout`, `struct_abi_unit`, `method_unit`, `enum_match_unit`, `payload_enum_unit`, `ownership_unit`, and `generics_unit`; the Python-driven targets are `integration`, `applications`, `library_driver`, `libraries`, `window`, `engine`, `struct_interop`, `webframe_pack`, `webframe_abi`, and `webframe`.

Current generics status: `generics_unit` passes; `python3 tests/run_tests.py --nifec build/nifec --filter generic --require-windows` passed 133 checks with 0 failures (`windows_runtime=yes`); `tests/applications.py --nifec build/nifec --require-windows` and `tests/libraries.py --nifec build/nifec --require-windows` pass Linux and Windows/Wine (44 libraries, 8 groups, and examples including `generics`), and the generated `generics` example prints `generics: ok` on Linux and under Wine. G2a generic payload-enum support landed at `58c724b`; the G2b codegen/ABI audit found no changes needed, while WP-G2c generic-enum unit, positive, compile-fail, and match/ABI tests remain pending, so full G2 verification and the full 21-target CTest suite have not been re-run for G2a. M3.3 baseline before generics: the ten C++ unit targets passed; full `python3 tests/run_tests.py --nifec build/nifec --require-windows` passed 528 checks with 0 failures (`windows_runtime=yes`); `tests/applications.py --nifec build/nifec --require-windows` passed Linux and Windows/Wine, including `payload_enums_app` plus its five bounds fallback ops (`bounds-bind`, `bounds-expr`, `bounds-loop`, `bounds-method`, `bounds-loop-method`; status `101` and exact stderr) and generated multi-file payload usings/privacy/E0413 rejection checks; `tests/struct_abi.py --nifec build/nifec --require-windows` printed `struct_abi: PASS (linux and windows)`. Windows runtime checks use Wine on Linux; native Windows execution has not been verified.

## Benchmarks

`tests/bench.py` builds deterministic Nife fixtures from `tests/bench/` and the `landscape`, `terrain`, and `tone` examples with `--target linux-x64`, records compile time, then times warm runs:

```sh
python3 tests/bench.py --nifec build/nifec
python3 tests/bench.py --nifec build/nifec --filter loop,json --runs 9
python3 tests/bench.py --nifec build/nifec --filter datetime --runs 11 --warmup 3
python3 tests/bench.py --nifec build/nifec --no-examples --json build/bench/results.json
python3 tests/bench.py --list
```

`datetime` checks 50,000 date-to-epoch-day round trips and prints the checksum `55592270346`. `trim` trims three 1 MiB mixed-whitespace buffers 16 times each and prints `true`.

It is not part of the default CTest run. Each case verifies its deterministic output (or exit status for stdout-sink formatting runs); example cases verify the generated BMP/PPM/WAV artifact size and SHA-256 across every run. Process launch overhead is included in run medians. Fixtures cover loops (including vectorized canonical i32 loops), recursion, buffer access and allocation (including vectorized byte fill/sum), JSON syntax and word-wise literal validation, Base64 and Hex encode/decode, glob, string scans (SSE2 find/length/equality), long string comparisons, `Str.ToBuffer` copies, constant-string length/byte folding, SSE2 Text prefix/suffix compares and zero-copy find operations, ASCII case-insensitive comparisons, fixed-size Buffer/Bytes comparisons and copy/move loops, decimal integer parsing, small-input Base64 encode/decode, small Hex decodes, WAV encode/decode, large text replacement, CSV count/field parsing, branches, power-of-two and magic-number 32/64-bit constant div/mod, 64-bit integer formatting, hardware Math.Sqrt/Abs and float power-of-two/negative-literal workloads (`floatmath`/`floatops`), Adler-32, CRC-32, UTF-8 ASCII validation, PPM encode/decode, 800x600 `FillRect` spans, Image Crop/Flip/Resize workloads (including exact 2x downscaling), packed `Sort` radix sort and `Statistics` MinMax/Mean/Variance workloads, a collection workload (IntMap/Queue/Heap/IntList), mixed 16/32/64-bit Endian reads/writes, long Path component scans, string/number JSON validation, JSON key lookup, URL encode/decode, INI config lookups, VarInt write/read cycles, 48x `Text.Trim` over 1 MiB mixed-whitespace buffers, diagonal Graphics lines, Audio volume/mix, integer console formatting, and the example programs. `tests/rust_parity.py` compiles 15 Rust equivalents under `tests/bench/rust/` with `rustc -O` and reports compile/run/binary-size comparisons with exact output/artifact checks. Use the same machine and `--runs`/`--warmup` settings when comparing compiler revisions.

## Linux, Windows, and Wine

Linux target binaries run directly on a Linux host. Windows PE binaries run through Wine on Linux, or directly on Windows. If neither Wine nor Windows is available, Windows execution checks are skipped; the binaries are still compiled.

To require Windows execution instead of skipping it:

```sh
python3 tests/run_tests.py --nifec build/nifec --require-windows
python3 tests/applications.py --nifec build/nifec --require-windows
```

Both scripts also accept `--no-windows` to compile Windows targets without running them. `tests/window.py` uses `--require-both` to require both the Linux and Windows runtime checks. `tests/libraries.py` runs both targets by default and also accepts `--no-windows` or `--require-windows`:

```sh
python3 tests/library_driver.py --nifec build/nifec --build-dir build --cmake cmake
python3 tests/libraries.py --nifec build/nifec
python3 tests/libraries.py --nifec build/nifec --require-windows
```

`tests/library_driver.py --build-dir` installs the compiler and selected components (`lib-ppm`, `lib-json`, `lib-vector`, then a full install) into a temporary prefix and compiles with the installed compiler. In `ctest`, library checks run without forcing Wine when it is absent; installed compiler and example programs are also checked under Wine when available.

Linux execution and Wine checks have been run in development. Native Windows execution of the compiler and generated PE binaries has not been verified yet.

## Engine plugin check

`tests/engine.py` compiles `engine/gameplay.nife` with `nifec --shared` for `linux-x64` and `windows-x64` into a temporary directory. It parses the ELF and PE export tables, loads the Linux `.so` with `ctypes` to validate all eight exports, and runs the C# host's headless `--test` path:

```text
NifeEngine: loaded plugin with 12 entities; verified 120 simulated frames
```

The host is published with `dotnet publish --artifacts-path` into the temporary directory, so no `engine/obj` or `engine/bin` files are created. The test also checks source-level shared-library diagnostics (`E0390`-`E0394`, `E0396`, `E0397`), the host's default plugin lookup beside the executable, and its missing-plugin/bad-argument exit codes. It compiles and loads a small shared allocator probe for both targets that exercises interleaved-size non-head free-list reuse, concurrent `Buffer.New`/`Buffer.Drop` calls, and concurrent two-slot medium/large cached-buffer reuse, isolation, and deadlock timeouts.

Requirements: `nifec`, Python 3, and the .NET 10 SDK for the host check. To also execute the Windows DLL, the script needs x86_64 MinGW (`x86_64-w64-mingw32-gcc`) to compile a tiny native loader and Wine to run it; it checks that all eight exports are callable. If the .NET SDK is missing, the script exits with skip code `77`. If MinGW or Wine is missing, the Windows loader check is skipped unless `--require-windows` is passed:

```sh
python3 tests/engine.py --nifec build/nifec --require-windows
ctest --test-dir build -R engine --output-on-failure
```

The interactive SDL2 + OpenGL host was verified under an isolated Xvfb + Mesa software GL server; the automated engine test runs the headless path and does not open a window.

## Struct C interop check

`tests/struct_abi.py` covers the M2b numeric-only struct C ABI in both directions:

- Linux: `gcc -shared -fPIC` builds `libstruct_abi.so` from `tests/interop/struct_abi_lib.c`; `nifec` builds `libnife_struct_abi.so` from `struct_abi_exports.nife` and `struct_abi_calls` from `struct_abi_calls.nife`. The Nife executable calls C struct functions via `extern`, and the C host (`dlopen`) calls Nife struct exports. The shared Nife library is also inspected for `.dynsym`, `.dynstr`, `.hash`, `.dynamic`, `.rela.dyn`, `.got`, the struct export name, and the C import.
- Windows/Wine: `x86_64-w64-mingw32-gcc` builds `struct_abi.dll` and `struct_abi_host.exe`; `nifec --target windows-x64` builds `nife_struct_abi.dll` and `struct_abi_calls.exe`. Wine runs both directions with a temporary `WINEPREFIX` and `WINEDEBUG=-all`, checking PE `.edata` exports and IAT imports. Native Windows execution has not been verified.
- Coverage includes 4/8/12/16/24-byte structs, integer/float/mixed returns, nested numeric structs, System V GPR/XMM exhaustion rollback, hidden sret shifted arguments, Windows direct 1/2/4/8-byte versus by-reference/sret sizes, and mutating by-value C callees for `PairI64`/`NestedF32` that verify Nife caller locals stay unchanged.

```sh
python3 tests/struct_abi.py --nifec build/nifec --require-windows
ctest --test-dir build -R struct_interop --output-on-failure
```

The test prints `struct_abi: PASS (linux and windows)` after both targets pass. If `gcc` is missing it prints a skip message and exits `77` unless `--require-windows` is passed (then it fails). If MinGW or Wine is missing, the Windows half is skipped and the script exits `77` unless `--require-windows` is passed. A failed compile or runtime check exits `1` with captured output. CTest registers `struct_interop` with a 480 s timeout, `RESOURCE_LOCK wine`, and `SKIP_RETURN_CODE 77`. The observed M2b run took about 15.4 s.

## WebFrame checks

`tests/webframe.py` covers the phase 1 Nife.WebFrame stack without using the caller's `DISPLAY` or `WAYLAND_DISPLAY`:

```sh
python3 tests/webframe.py --nifec build/nifec --mode pack
python3 tests/webframe.py --nifec build/nifec --mode abi
python3 tests/webframe.py --nifec build/nifec --mode runtime
python3 tests/webframe.py --nifec build/nifec --require-pack
python3 tests/webframe.py --nifec build/nifec --bench
```

- `--mode pack` needs only `nifec` and `nifeweb-pack`; it verifies scaffold creation, byte-deterministic pack output, `inspect --json`, malformed manifest/path/MIME/cap/symlink rejection, malformed pack rejection, and pure-Nife event frame decoding compiled for Linux and Windows. The Windows event probe runs under Wine when available; missing Wine skips only that run unless `--require-windows` is passed.
- `--mode abi` verifies all eight Linux helper exports (`nm`/`readelf` + ctypes), `DT_RUNPATH=$ORIGIN`, `--native-dir` staging and conflict/symlink/`--shared` behavior, Windows PE stub exports and import table when the cross stub is present, and a Win32 loader under Wine checking all eight exports plus clean unsupported returns. Missing MinGW/Wine skips only the affected Windows checks unless `--require-windows` is passed.
- `--mode runtime` (registered as CTest `webframe`, timeout 300 s, resource lock `wine`, skip code `77`) requires a Linux WebKitGTK 4.1 + GTK 3 helper and an isolated Xvfb display. It searches `NIFE_XVFB`/`PATH` and the extracted test tools under `/tmp/opencode/tgr-verify/x/usr/bin`, creates a private display and Xauthority file, and runs the generated scaffold `--test`. It requires exit `0`/`LOAD_FINISHED`, checks missing-pack exit `4`, runs a ctypes helper probe for event frame bytes/reject paths/metrics, verifies no listening TCP socket exists in the helper process tree, and checks that a test page's CSS and JS actually apply (computed style probe navigates to local `ok.html` only when `Content-Type` headers let WebKitGTK apply both). Missing Xvfb/xauth, WebKitGTK runtime, or a real (non-stub) helper prints a clear reason and exits `77`; failures after prerequisites exist exit `1`.
- `--bench` emits stable-key-order JSON metrics to stdout (progress goes to stderr): host and hello binary sizes, Linux helper/Windows stub sizes, pack size/SHA-256, 11-run startup median under private Xvfb when available, and helper metrics. Unavailable runtime measurements are recorded as `unverified` with a reason, and Tauri/Electron/Rust/C# comparisons are recorded as `not measured here` rather than invented. `--bench` is optional and not part of the default CTest run.
- Windows phase 1 is a compile/export/unsupported stub verified under Wine; it does not run WebView2. Native Windows execution is unverified.

`nifeweb-pack` is built with the project and installed to `bin/nifeweb-pack` in the `compiler` component; the active helper installs to `share/nife/native/<target>/` and is staged in the build tree for tests. `tests/library_driver.py` checks `--native-dir` discovery/staging and installed compiler payloads; `tests/windows_installer.py` expects the latest `compiler` payload to contain `bin/nifeweb-pack.exe` and `share/nife/native/windows-x64/nifeweb.dll` while legacy releases remain unchanged.

## Distribution and installer checks

Linux package builds and the Windows component manager have dedicated scripts; they are not part of the default CTest run because they use containers and cross-compilation tools.

```sh
python3 packaging/build_linux.py --format all --update-aur-checksum
python3 packaging/build_linux.py --format nix --nix-build
python3 packaging/windows/build_installer.py
python3 tests/windows_installer.py --installer dist/windows/NifeInstaller.exe
```

`packaging/build_linux.py` produces `dist/linux`, `dist/src`, `dist/arch`, `dist/deb`, `dist/rpm`, and `dist/appimage` artifacts. The source tarball checksum is synced into `packaging/aur/nife/{PKGBUILD,.SRCINFO}` with `--update-aur-checksum`; rebuild it after any source change outside `packaging/aur`. See [`packaging/README.md`](../packaging/README.md) and [`packaging/linux/README.md`](../packaging/linux/README.md).

`tests/windows_installer.py` drives `NifeInstaller.exe` through Wine: it verifies the headless CLI lifecycle for eight releases (`0.8.1`, `0.8.0`, `0.7.0`, `0.6.2`, `0.6.1`, `0.6.0`, `0.5.0`, and `0.4.0`), checks every catalog module and its dependencies, default selection and `<root>\bin\nifec.exe`, `--list-libs`, compiling with installed libraries, repair, partial modify/uninstall, PATH handling, and legacy payloads. When `Xvfb`, `xdotool`, and ImageMagick `import` are available it drives the real Win32 picker and legacy release UI on a fresh private display, captures screenshots, verifies group/individual selection, and checks that Escape closes the window. It never uses the caller's display. Requirements: MinGW-w64, Wine, Python 3, .NET 10 (already needed for the build), and optionally `xvfb`, `xauth`, `xdotool`, and ImageMagick. Pass `--no-gui` to run only the CLI checks or `--require-gui` to fail if GUI tools are unavailable.

## SDL2 and OpenGL checks

`preview --test` uses SDL2 at runtime. Linux needs `libSDL2-2.0.so.0`. For Wine, point `NIFE_SDL2_DLL` at an x64 `SDL2.dll`:

```sh
NIFE_SDL2_DLL=/path/to/SDL2.dll WINEPREFIX=/path/to/prefix ctest --test-dir build -R window --output-on-failure
```

The OpenGL test is disabled by default. Enable it at configure time:

```sh
cmake -S . -B build -DNIFE_TEST_OPENGL=ON
ctest --test-dir build -R opengl --output-on-failure
```

On Linux this uses SDL's offscreen driver and an OpenGL context. For the Wine side, set `NIFE_TEST_DISPLAY` to the display name of an isolated X server with GLX support, for example `:99`. Without that variable Wine skips the OpenGL runtime check while still compiling the Windows binary.

If a required runtime is missing, `window.py` exits with the CTest skip code `77`.

## Vulkan check

The Vulkan test is also disabled by default. Enable it at configure time:

```sh
cmake -S . -B build -DNIFE_TEST_VULKAN=ON
NIFE_SDL2_DLL=/path/to/SDL2.dll ctest --test-dir build -R vulkan --output-on-failure
```

Linux needs `libvulkan.so.1` and SDL2 with a working graphics device. Wine uses its built-in `vulkan-1.dll` plus the x64 `SDL2.dll`; native Windows needs a Vulkan driver installed. The test runs `vulkan_scene --test` without a window or display, renders three offscreen frames, and checks the readback. Direct runs of `tests/vulkan.py` accept `--require-both` to require both Linux and Windows runtime checks. If no Vulkan runtime is available, the test exits with skip code `77`.
