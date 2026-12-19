# Pass 69: branch relaxation and faster compiler launch

## Goal

Cut emitted binary size broadly via iterative rel32->rel8 branch relaxation and zero-immediate peepholes, and cut `nifec` compile wall time by statically linking the compiler's C++ runtime on Linux where available. Keep all assembler fixups/emitters/shared libraries/binary tests exact.

## Work packages

1. **Branch relaxation in `Assembler`** (`src/codegen/x64.{h,cpp}`, tests/unit/binary_tests.cpp):
   - Add iterative relaxation before finalization: shrink internal `jmpLabel`/`jccLabel` (and hand-emitted rel32 jumps where safe) from rel32 to rel8 when final signed displacement fits [-128,127]; remove jumps to the immediately following instruction; repeat until stable.
   - Update all internal label offsets plus `calls`/`iatFixups`/`dataFixups` displacement offsets, and any symbol/label bookkeeping so ELF/PE emitters, shared exports, imports, data fixups and bounds stubs stay exact. Provide opt-out if needed for fixed-size probes.
   - Verify with unit byte tests around boundary displacements 127/128/-128/-129, forward/backward branches, shared exports/imports/data fixups, and full integration/application/library/engine tests. Benchmark binary bytes across 55 fixtures vs pass68; expect ~7-10% reduction; runtime neutral or slight improvement. Do not sacrifice hot-loop alignment carelessly.
2. **Zero-immediate loads**: where flags are dead and encoder supports, emit compact `xor reg,reg` for integer zero immediates in leaf/literal setup/ALU sites; must never alter live condition flags (validate carefully or skip if unsafe). Add byte/behavior tests; measure size/runtime.
3. **Static-link compiler runtime (Linux)** in `CMakeLists.txt`: test `-static-libstdc++ -static-libgcc` (preferred over full `-static` for Nix/container compatibility) for `nifec` on GNU/Clang Linux; keep Windows/MSVC unchanged. Verify normal build, unit tests, benchmark compile median improvement vs baseline; test Nix/docker builds if feasible (or report). Ensure compiler binary remains functional and packaging not broken.
4. Record rejected/unsafe variants honestly; conductor runs full CTest/packaging and updates docs.

## Assumptions

- No changes to source language semantics, ABI, exports, or generated program behavior; only encoding/size and compiler build linking.
- All outputs/artifact hashes identical across benchmark suite; binary bytes shrink broadly.
