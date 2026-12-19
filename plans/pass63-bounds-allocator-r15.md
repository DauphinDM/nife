# Pass 63: fix stale bounds proofs, allocator reuse, R15 fifth loop register

## Goal

Fix the stale known-length bounds proof after side-effecting index evaluation, expand medium/large buffer cache reuse with an unsafe-gated uninitialized allocation path for proven-overwrite library callers, and add R15 as the fifth callee-saved loop register after migrating process arguments to a runtime data slot. Keep public `Buffer.New` zero-initialization, bounds failure status `101`, ABI, outputs, and exact artifacts.

## Work packages

1. **Bounds proof epoch fix (conductor)**: `src/codegen/codegen.cpp` gate known-length/index-bound proof use on `checkEpoch_ == epoch` after index/value evaluation; regression in `tests/apps/bounds.nife` (`index-call`) + `tests/applications.py`.
2. **Allocator (specialist)**: `src/codegen/runtime_memory.cpp`, `src/frontend/builtins.h`, `src/frontend/sema.cpp`, proven-overwrite `lib/*.nife` switches, `tests/cases/buffer_alloc.nife`, new uninitialized tests, `tests/engine.py` shared allocator probe. Two slots per medium/large class with best-fit selection; `Buffer.NewUninitialized` requires unsafe context (`E0380`); private unsafe wrappers in libraries so safe hot loops keep proofs. Do not change `Graphics.Create` zero-fill contract.
3. **R15 loop register (specialist)**: `src/codegen/{runtime.h,runtime_args.cpp,codegen.cpp}` migrate `$Args` pointer to data offset (coordinate with allocator data layout: use offset 48 to avoid new slot clash), copy stub `dataFixups`, add R15 to loop pool; new `tests/cases/r15_loop.nife`, extend loop/sib tests and `tests/unit/binary_tests.cpp`; conductor adds Args app regression in `tests/applications.py`.
4. **Integration (conductor)**: full build, focused tests Linux+Wine, controlled 53-fixture benchmark vs `/tmp/opencode/nife-loop-p59-62-base`, accept only reproducible wins; docs/plans update; full non-GPU CTest 10/10; integrated review; packaging + commit/push both branches.

## Assumptions

- `Buffer.NewUninitialized` is a new unsafe-gated builtin; fresh pages still zero, cached bytes unspecified, callers must write every visible byte before return.
- `Buffer.New` remains fully zeroed for all callers.
- R15 may be used only after `$Args.Count`/`$Args.Get` read args from module data; all three entry stubs initialize it.
- No new release tag during pass 63; publish feature and `main` after verification.

## Results

- Bounds epoch fix `f63927f`: proof epoch revalidated after index/value evaluation; `index-call` regression old `0` -> new `101` with exact diagnostic.
- Allocator: two medium/large best-fit slots (data 16..47), unsafe-gated `Buffer.NewUninitialized`; kept runtime `$Str.ToBuffer` and `lib/Wav.nife` Encode/Decode switches; reverted Audio.Square, Ppm.Encode, Sort temp, Checksum table, Hex, Bytes.Slice, Base64 switches after isolated measurements; Ppm.Load rejected (not fully overwritten).
- R15: args pointer moved to data offset 48 on all entry stubs, stub data fixups transferred, R15 added to loop pool; `r15_loop`, `args_r15`, SIB unit tests passed Linux/Wine; R15 probes ~0-1% (capacity/headroom).
- Integrated 53-fixture benchmark (`p59-62-base` -> `p63`, 7 runs): all outputs matched; aggregate 549.497 -> 540.843 ms (-1.6%), binary 222,328 -> 230,496 B; wins `wav` -49.9%, `alloc` -13.8%, `ppm` -8.4%, `image` -9.9%, `bytescompare` -20.8%, `bytescopy` -8.1%, `strtobuf` -5.9%, `sort` -5.0%, `url` -5.1%, `line` -5.4%, `landscape` -6.2%. Noise.Fbm2D reciprocal prototype rejected (-0.5%, +48 B). 11-run recheck confirmed wins and resolved initial small noise swings.
- Shared allocator probe expanded to two-slot concurrent isolation on Linux/Wine; full non-GPU CTest 10/10 passed.
