# Pass 61: SIB indexed buffer access and multiply strength reduction

## Goal

Eliminate the `add R11, buffer` address step in every inline buffer access via proper SIB indexed loads/stores, fix/generalize the SIB byte-load encoder added in pass 56, and strength-reduce integer constant multiplication into shifts/xor/neg while preserving exact semantics and failure behavior.

## Scope and file ownership

One implementer owns:

- `src/codegen/x64.h`
- `src/codegen/x64.cpp`
- `src/codegen/codegen.cpp`
- `tests/cases/sib_registers.nife` (new, auto-discovered)
- `tests/cases/multiply_immediates.nife` (new, auto-discovered)
- `tests/unit/binary_tests.cpp` (optional encoder byte assertions if linking exposes x64)

Do not edit runtime_memory/builtins/libs/tests run_tests in this pass.

## Part 1: SIB indexed encoders

Current `movLoadIndexed8` from pass 56 must remain callable with its existing signature `(Reg dst, Reg base, int32_t disp, Reg index)`, and its encoding must be correct for all bases/indices/low-byte registers.

Add shared private helper in x64.cpp emitting ModRM+SIB+disp for base+index*scale+disp (scale 1/2/4/8 supported or 1 plus overload):
- `modrm`: mod<<6 | (regField&7)<<3 | 4 (SIB).
- SIB: scaleBits<<6 | (index&7)<<3 | (base&7).
- mod: `disp == 0 && (base & 7) != 5` -> 0; else if disp in [-128,127] -> 1 + disp8; else 2 + little-endian disp32. This forces disp8 0 for base RBP/R13 (`rm=5`) at disp 0. Base RSP/R12 (`rm=4`) with mod=0 is valid when SIB is present.
- Reject index RSP (`index==RSP`, low3=4 with REX.X=0); allow index R12 (low3=4 with REX.X=1). Never reject by low3 alone.
- REX: W=is64 for 32/64 load/store, 0 for byte; R=regField&8; X=index&8; B=base&8. For byte ops with regField 4..7 and no high REX bits, force a REX prefix (0x40 minimum) so SPL/BPL/SIL/DIL are selected instead of AH/CH/DH/BH.
- Public methods:
  - existing `movLoadIndexed8(Reg dst, Reg base, int32_t disp, Reg index)` (byte `0F B6 /r`) as wrapper over shared indexed path;
  - `movLoadIndexed(Reg dst, Reg base, Reg index, int32_t disp, bool is64)` (`8B /r`);
  - `movStoreIndexed(Reg src, Reg base, Reg index, int32_t disp, bool is64)` (`89 /r`);
  - `movLoad8Indexed(Reg dst, Reg base, Reg index, int32_t disp)` (`0F B6 /r`);
  - `movStore8Indexed(Reg src, Reg base, Reg index, int32_t disp)` (`88 /r`).
- Verify existing runtime `movLoadIndexed8` callers in runtime_memory.cpp still encode identically/compile. Examples of expected bytes: `[r12+r11]` base R12 mod0 SIB `04 1c`; `[rbp+r11+0]` `44 1d 00`; `[rbx+r12]` REX.X SIB `04 23`; byte low reg forces REX.

Use in `emitInlineBufferAccess` (`src/codegen/codegen.cpp`):
- Remove `addRr(R11, buffer, true)` before load/store.
- Replace access with indexed load/store using `buffer` base, `R11` index, disp0, matching width (`movLoadIndexed`/`movStoreIndexed` word, `movLoad8Indexed`/`movStore8Indexed` byte).
- R11 remains zero-extended i32 index from existing index evaluation; bounds checks/known-length/duplicate logic unchanged and still precede the access; failure order unchanged. Base may be register-allocated buffer local or R10 fallback.
- Confirm no later code assumes R11 was advanced to pointer.

## Part 2: Immediate integer multiply strength reduction

In `emitBinaryImmediate` (and compound `*=` which routes there), for integer `Star` with exact immediate32:
- 0 -> `xor reg,reg` at matching width (zero-extend 32, zero 64);
- 1 -> no instruction (value already in RAX);
- -1 (sign-extended 32-bit) -> `neg` matching width;
- positive power of two within immediate bits -> `shiftImm Shl, log2` matching width;
- otherwise existing `imulImm`.
Keep exact 32-bit zero-extension/64-bit wraparound, signed/unsigned same bit behavior, no flag dependence assumptions; verify 32-bit immediate 0x80000000 (shift 31) and 64-bit positive/negative limits. Do not alter division/modulo handling.

## Tests

- `multiply_immediates.nife` (`// expect-exit: 0`): signed/unsigned i32/i64 wraparound across constants 0,1,-1,2,4,8,1<<30,0x80000000 as applicable, -2/-4,3,large, compound `*=`, loops/early return.
- `sib_registers.nife`: exercise byte/word read/write through buffer bases fitted into multiple allocated registers (RBX/R12/R13/R14) and R10 fallback, offsets 0/+4, multiple buffers; compare values and exit 0. Unit byte assertions in binary_tests.cpp for R12/RSP/RBP/R13 bases, R12 index vs RSP reject, disp boundaries 0/±1/-128/127/-129, low-byte regs, W/R/X/B combos if practical.
- Existing loop_registers/known_bounds/bounds apps and full CTest must pass on Linux and Windows/Wine.

## Verification

- Conductor builds, runs full non-GPU CTest 10/10, controlled 53-fixture benchmark vs current baseline, records wins/regressions and binary size, updates docs/packaging, commits/pushes.

## Results

- Implemented shared SIB indexed encoders, replaced inline-buffer address add with indexed access, and added multiply immediate strength reduction.
- Encoder byte tests + runtime SIB/multiply cases passed Linux/Windows/Wine; selected fixtures improved (buffer -6.1%, image -5.6%, endian -1.6%) with smaller code on non-console fixtures.
- Full integrated CTest 10/10 (with passes 59/60/62) passed.
