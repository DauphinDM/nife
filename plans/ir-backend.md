# Optimizing IR and allocation-quality x64 backend

## Status and goal

This plan adds a small, typed SSA intermediate representation and an optimizing x64 backend to Nife. It targets the remaining `rustc -O` runtime gap in ordinary scalar code, loops, branches, calls such as recursive Fibonacci, buffer access, and data movement. The gains must come from general compiler mechanisms: promotion of locals to SSA values, elimination of redundant computation and checks, loop optimization, ABI-aware allocation, less frame traffic, and cheaper early-return paths.

The frontend and language semantics remain the input contract. The existing AST-directed emitter remains available during migration and is removed only after the new path covers every accepted construct. There is no third-party compiler library, no target-specific shortcut tied to a fixture name or size, and no closed-form replacement of a loop by its answer.

The hard constraints are:

- Exact output, artifact, exit-status, and diagnostic parity. Bounds failures keep status `101`, the existing message, and existing evaluation/failure order.
- Linux x64 SysV and Windows x64 ABI compatibility, including shared libraries, C hosts, structs, hidden sret pointers, shadow space, stack probes, and nonvolatile registers.
- Full-suite compile-time overhead at most 10% against a fresh paired baseline. Optional work has deterministic budgets and can be skipped.
- Bounded generated-code growth, and a compiler that does not retain two complete backends in release builds after migration.
- Deterministic output and deterministic compiler behavior: no iteration over unordered containers when the result affects code layout or allocation.

## What the current compiler does

`src/frontend/ast.h` is already typed and resolved enough to lower without a parser or semantic-analysis rewrite. Expressions carry `Type`, modes, `indirect`/`take`, resolved symbols and fields, builtin names, and match arms. Statements distinguish declarations, expressions, returns, `if`, `while`, `break`, `continue`, blocks, and `match`. Functions retain `localCount`, parameters with slots, ABI export/extern flags, and linked names.

`src/codegen/codegen.cpp` is a direct AST emitter. `FunctionEmitter::emit()` allocates selected loop slots, emits the body, prepends a prologue whose size is known only after emission, and then appends an epilogue and a local bounds-failure block (`src/codegen/codegen.cpp:29-67`). Locals otherwise live in fixed RBP-relative slots. Register placement is an overlay on those slots: loop allocation, non-loop placement into unused callee-saved registers, and spills. Calls, aggregate returns, owner drops, bounds checks, div/mod pairing, constant magic sequences, and SSE2 vectorization are all intertwined with expression and statement emission. `FlowState` and its save/restore points (`codegen.cpp:1323` onward) have already needed fixes for state leaking out of short-circuit expressions and for stale bounds proofs after side-effecting indices.

The current strengths must not regress. Passes 70-72 already reduced loop, condition, division, string-length, and bounds overhead and made non-loop register placement worthwhile. The canonical SSE2 vectorizer and buffer vectorizer in `codegen.cpp` produce the current loop, condition, division, and byte-buffer numbers. The 4x16-byte runtime copy/move and hand-written memory helpers produce the copy gains. The pass-72 callee-saved temporary spill experiment regressed recursive-call latency and is recorded as rejected. That is evidence against blindly moving more values through high registers across calls, not against reducing frame traffic and saves.

The assembler in `src/codegen/x64.{h,cpp}` is a useful stable boundary. It owns machine encodings and iterative rel32-to-rel8 branch relaxation (`x64.cpp:90`), already handles label/fixup compaction, and produces text plus call, IAT, and data fixups. `MachineModule` in `src/machine/module.h` is the final output contract. The new backend should continue to emit through this assembler, not calculate branch displacements itself.

Both ABIs need central treatment. `src/codegen/abi.h` classifies aggregates, while argument placement, hidden sret, outgoing stack area, Windows shadow space, and return staging are currently spread through `FunctionEmitter`. Register preservation differs more than the integer argument lists suggest: Windows treats RDI, RSI, and XMM6-XMM15 as nonvolatile, and both aggregate return forms and by-reference aggregates must match the existing C harness.

## Architecture

### One function at a time, typed and explicit

Add a target-independent IR under `src/ir/`. Each reachable Nife function is lowered into a reducible control-flow graph of basic blocks. Edge values are represented by block parameters rather than phi instructions. Scalar constants, arguments, arithmetic results, addresses, and validated addresses are values. Aggregate locals and objects whose address is taken remain explicit stack objects; ordinary scalar cells are promoted to SSA values by a memory-to-register pass. The structured origin of `if`, `while`, scope, `break`, and `continue` is recorded while lowering, but analyses use the CFG and natural loops, not stale syntax metadata.

Lowering is a direct translation of typed AST operations. It does not call the current emitter or reuse `FlowState`. Every operation is one of:

- A typed, wrap-defined arithmetic, comparison, conversion, or bit operation. Signed overflow never invokes host C++ undefined behavior. Floating-point operations preserve Nife's exact IEEE/SSE behavior; there is no fast-math assumption, contraction, reassociation, or folding of operations whose result or exception behavior is not exactly defined by the language.
- A load or store in a named memory region, with width and alignment. Stack objects, buffer headers, buffer bytes, string data, and escaped or external memory are distinct region kinds. Raw external pointers are escaped memory.
- A call with a typed ABI signature, target, intrinsic ID when known, and an effect summary. Internal calls, external calls, runtime calls, and direct intrinsics are kept distinct so that inlining cannot accidentally inline an ABI or runtime boundary.
- Explicit intake/ownership operations, a drop, a bounds check, allocation, and failure. A call can terminate or fail, so it is never treated as pure merely because its result is unused.
- Control flow: jump, conditional branch, block-parameter edges, and return. `match` and ternary lower to branches and joins; short-circuit `&&` and `||` retain branch order. A ternary can become a select only for already pure, non-trapping arms with identical evaluation of no effects.

An operation declares whether it is pure, reads or writes regions, allocates, transfers ownership, may trap, may call user code, or may exit. A pure operation is deterministic and trap-free. Division, checked access, allocation, drops, and the failure path are not pure in this sense, even when they have no memory operand. Calls default to clobbering all escaped memory; summaries only narrow that after the effects analysis proves the callee's behavior.

### Bounds, memory, and ownership are dependencies, not backend conventions

A checked buffer access lowers to an explicit check that produces a validated address value of a specific width. The following load or store consumes that validated value, and the failure edge goes to a cold block that calls the existing `$Buffer.BoundsFail` runtime entry and exits. The optimizer may replace a later check with an earlier dominating validated address only when the same buffer identity, unchanged header version, and index range prove that the earlier check covers the later access. It may not hoist the check, speculate a load, reverse the order of two failures, or remove an earlier check because a later one happens to cover it.

Buffer headers and buffer bytes are separate regions. A known data write does not clobber an immutably established header length, subject to escape rules. An unknown call can clobber both for any escaped buffer; a direct take/drop ends the allocation's lifetime. Distinct direct stack objects are distinct, but parameters, borrowed buffers, raw pointers, and allocations that escape to a call may alias. Parameter modes such as `in` do not imply `noalias`. A fresh local buffer can be treated as a distinct allocation only until its address or handle escapes in a way the IR cannot track. Unsafe code uses the same conservative memory model unless an operation itself carries a defined contract.

Ownership is explicit and linear. A local or returned buffer has an ownership token separate from its pointer-sized handle. Scope exit, `break`, `continue`, and every return place `drop` operations in the same order as today; `take` consumes the token and transfers it. Drops are effectful and cannot be duplicated, removed, or moved across calls. A terminating failure edge may end without running the drops that the process will not reach, matching today's exit-101 behavior. The verifier rejects a path that uses a token after consumption or reaches an ordinary return with a live owned token.

These representations make correctness local. A pass cannot delete a check while leaving an access because the access consumes the check's result. It cannot delete an ownership transfer because the token is used. A pass cannot reorder a load across an effect it has not proven independent.

### Lowering without changing the frontend

The lowering table is keyed by AST kind, resolved builtin/intrinsic, type, and mode. Builtins with language-defined behavior lower to intrinsics; library and runtime helpers remain calls with exact names and signatures. The old compiler's optimized magic-division sequences and proof bookkeeping are *not* copied into lowering. Lowering emits the semantic operation, and later passes and instruction selection decide how to compute it. This avoids inheriting embedded assumptions from `FlowState`.

Every builtin entry that can reach code generation must have either an intrinsic lowering or a call summary. A coverage test enumerates entries and fails when one is missing, so a newly added frontend builtin cannot silently disappear in translation. A construct the lowering table does not yet support returns an explicit unsupported status before optimization. During migration this selects the legacy emitter. After legacy removal it is an internal compiler error with the source location, never a partial function emitted by two backends.

The lowering pass also records source locations on effectful and trapping operations for internal diagnostics and optional developer dumps. Those locations do not add lines to runtime bounds diagnostics.

### Shared ABI planning

Extract a pure ABI location planner used by instruction selection and frame construction. Given target, function signature, argument modes/types, return type, and the existing aggregate classifier, it returns register assignments, stack offsets, hidden sret location, return staging, required outgoing bytes, and the register set that must survive a call. It does not allocate registers or layout local variables.

This planner must reproduce the current SysV and Windows behavior, including register exhaustion, stack alignment, right-to-left stack arguments, Windows shadow space and by-reference aggregates, small aggregate returns, and sret. Unit tests enumerate scalar, float, enum, small/large/unaligned aggregate, mixed, method-receiver, hidden-sret, and stack-overflow cases for both targets. The existing C and shared-library ABI suites remain the authority for end-to-end behavior.

## Optimizer design and order

The optimizer is demand-driven and runs only on IR selected for the new backend. Dataflow and dominance results are cached and invalidated by the pass manager. Passes are deterministic, count their work, and do not allocate debug strings in release builds.

The initial intra-procedural pipeline is:

1. **Lowering and SSA construction.** Promote non-address-taken scalar stack cells to SSA values using dominance frontiers and block parameters. Keep aggregate and escaped objects in memory. Perform trivial copy elimination at block parameters and remove dead cell stores. This alone removes much of the fixed-slot traffic.
2. **Scalar simplification.** Fold operations with exact wrapped semantics, propagate constants including through branches, simplify constant branch conditions, remove unreachable blocks, propagate copies, simplify block parameters and trivial joins, and eliminate dead pure values. Trapping operations are never folded into an unsafe value; folding a division is allowed only when the exact trap behavior is preserved or that result is proven unreachable.
3. **CFG cleanup and GVN.** Jump-thread and merge blocks, simplify empty edges, and run dominator-based global value numbering for pure operations. Effect-aware load and header reuse is a separate memory pass. Do not turn a reducible loop into an irreducible one; decline a threading that would.
4. **Loop canonicalization and optimization.** Find natural loops with loop depth. Add preheaders and single-latch forms when needed, rotate loops without duplicating side effects or admitting a zero-trip execution, and canonicalize integer induction values. Hoist pure, non-trapping, invariant address arithmetic and computations into preheaders. Do not hoist divisions, checks, allocations, drops, or calls. Strength-reduce general constant multiplications and repeated induction-derived expressions, and share quotient/remainder computation where both are used. Preserve exact wrapping, signed comparison, shift, trap, and overflow behavior.
5. **Range facts and memory optimization.** Derive ranges only from exact types and dominating conditions. Use them to remove redundant bounds checks, prove non-wrapping address arithmetic, fold repeated loads or header reads when no intervening effect clobbers that region and address, and forward simple stores when alias analysis proves they cannot be observed by an intervening effect. A store-to-load forwarding or load hoist must be a read the source program definitely performs; the optimizer never introduces a read that could fault or be torn.
6. **Cleanup and DCE.** Re-run scalar simplification, block-parameter cleanup, and dead-code elimination after loop and memory changes. Avoid an unbounded fixed-point loop: use a small deterministic iteration cap, leaving correctness-neutral omissions for the next stage rather than spending compile time indefinitely.
7. **Target preparation.** Recognize constant divisors and quotient/remainder pairs only as target lowering of a typed division operation. Lower checked buffer indexing to address arithmetic after all check elimination. Keep `drop`, calls, and failure edges ordered.

Inlining is planned at module level after initial lowering and scalar cleanup, before the heavier per-function passes. Only internal, non-external callees with IR are candidates; recursive cycles, indirect or mismatched ABI boundaries, and functions carrying unsupported tokens are not. Returns become branches to a continuation with block parameters, and argument evaluation order is the source call order. Start with a small body-op budget and a module inline-growth budget, give a preference to calls in loops, and never ignore the budget for a named function. Suggested initial limits are 24 IR operations at a single call site, 12 when there are multiple sites, and at most 10% module IR growth; these are measured starting points, not semantic rules.

A restricted self-tail-call pass can follow inlining. It turns a direct self-call in exact return position into a jump to the entry block with parameter copies only when there are no ownership tokens, stack-address escapes, drops, or ABI differences on that path. It must preserve argument evaluation before overwriting any incoming argument. General sibling-call elimination and reassociation of `f(n-1) + f(n-2)` are out of scope: reassociation can change which recursive failure occurs first and is not needed for correctness of ordinary tail recursion.

The optimizer does not perform loop closed-form evaluation, unrolling without a code-size budget, float reassociation, or branch decisions based on fixture identity. Loop unrolling is deferred until register allocation and code layout show a measured need.

## Machine backend

### Target machine IR and instruction selection

After the high-level passes, instruction selection produces a target machine IR with virtual registers, explicit instruction operands, fixed-register constraints, calls with ABI plans, and stack objects. The selection is a small handwritten tree matcher over typed operations and constants, not a generated instruction-set description.

Compare-and-branch and test-and-branch are single machine operations that consume flags immediately. Flags are not allocatable values and cannot live across another instruction, which avoids accidental flag-clobber bugs in zero-materialization and peephole rules. Values are assigned to a GPR or XMM class; width and signedness remain instruction attributes rather than separate register files. x64-specific operations include two-address arithmetic with tied input/output operands, three-operand `lea`, immediate forms, indexed base-plus-index loads and stores, shifts that require CL, multiply/divide sequences with implicit registers, and SSE2 scalar operations.

Integer constant division and quotient/remainder remain one semantic operation until selection. Selection chooses existing exact x64 algorithms for power-of-two and magic-number cases, sharing one quotient when both results are needed. Selection must not reinterpret signed input as unsigned without the exact correction sequence. Floating scalar code uses baseline SSE2, with exact NaN, signed-zero, conversion, and rounding behavior. No AVX requirement or host feature detection is introduced.

Scalar ABI arguments and returns are represented as constrained copies to or from registers chosen by the ABI planner. Aggregate arguments and returns use the planner's stack, chunk, sret, and staging contracts. Buffer accesses consume validated address values and become indexed loads/stores; bounds failure remains a branch to an out-of-line cold block. During migration, failure blocks stay per function behind a shared assembler symbol; later support can merge identical no-return failure blocks into one module thunk if it reduces size without changing behavior.

### Register allocation

Use a Chaitin-Briggs-style graph-coloring allocator with move coalescing, not linear scan. The quality target is dominated by values live across branches, recursive calls, block-parameter moves, tied x64 operands, and save/restore choices. Linear scan's simpler split behavior is less suited to those overlapping constraints. Compile cost is controlled inside one allocator rather than by adding a second implementation.

SSA block parameters are lowered to explicit parallel copies at the isel boundary, splitting a critical edge when copies apply to only one successor. This gives conventional machine instructions to the allocator, where spill rewriting is well understood, while coalescing still recovers the copies. The machine IR keeps use/def operands explicit, including tied operands and implicit fixed-register uses and defs.

Interference includes ordinary live ranges, fixed ABI registers, and all registers clobbered by a call while a value is live across that call. Allocation is separate for GPR and XMM classes. Every callee-saved register has an explicit save cost; caller-saved registers are preferred for leaf paths and short-lived values, while values live across calls may use a callee-saved register when the saved spill traffic is higher. This must be a cost model, not a rule to spill every live value into callee-saved registers across calls, given the pass-72 recursive-call regression. Volatile registers remain allocatable between calls.

Spill cost counts uses and defs weighted by natural-loop depth, with cheaper weights for copies and rematerializable defs. The cost model prefers rematerializing constants, broadcast constants, and symbol/address expressions at use over reloading them from a spill slot; it never rematerializes a load, call result, or checked address. Spill slots are packed by lifetime and width, with reuse only for non-overlapping live ranges. Each fixed-register instruction spills to a real location, never to a register it also defines unexpectedly. Edge-copy cycles use a reserved frame scratch slot selected on demand, so the allocator need not permanently sacrifice R11.

The allocator is deterministic and uses stable node ordering. Very large interference graphs still use the same correctness path: mark nodes for spill according to work limits rather than switching algorithms or failing compilation. An allocation verifier checks that no instruction defines two live values, fixed operands are satisfied, call clobbers are honored, and no edge copy overwrites a live source before it is read.

### Frames, Windows contracts, and early-return shrink-wrapping

Frame construction happens after allocation. It lays out RBP-relative stack objects, incoming stack arguments when needed, spill slots, alignment padding, outgoing call areas, Windows shadow space, and saves for nonvolatile registers. RSP/RBP remain reserved in the first implementation, and RBP stays the frame pointer to reuse the established displacement and probe model. Omitting the frame pointer is a later measured optimization, not a prerequisite.

The frame planner records the largest outgoing area across all calls, aligns RSP correctly before every call, and saves only nonvolatile registers actually used. On Windows it preserves RDI/RSI when allocated, preserves the required state of allocated XMM6-XMM15 with 16-byte saves, and emits page probes for every page the frame touches before first use, including when saves or outgoing space push the frame past page boundaries. Linux has no shadow space and does not add probes. Hidden sret pointers, aggregate staging slots, and call results remain in ABI-defined locations across epilogue register restores.

Shrink-wrapping begins with the general case that matters for small recursive and guard-heavy functions: an entry guard may branch to an early return path that needs no frame. Before allocation, blocks on such a fast path are marked frame-free if they can compute the guard and return using incoming argument registers, RSP-relative incoming stack arguments, caller-saved registers, and constants, with no calls, spills, local objects, ownership drops, callee-saved writes, or outgoing stack area. Allocation constrains values used only there to caller-saved registers; if it cannot, the fast path is abandoned. The frame planner then establishes the frame only on the slow path. The fast path cannot touch a spilled value. This covers ordinary guard clauses and base cases without fixture knowledge. General prologue sinking to multiple regions can be considered later, but it must not duplicate probes, drops, or argument side effects.

Every ordinary return still uses an epilogue that preserves the ABI result while restoring nonvolatile registers. A path that never established a frame returns directly. If allocation or frame layout invalidates a planned fast path, the function falls back to one shared prologue/epilogue; correctness does not depend on shrink-wrapping succeeding.

### Emit, fixups, and code size

Code emission uses symbolic labels and the existing `x64::Assembler`. Branch selection between short and near forms stays in `finalizeLabels`, after all edge copies and branch inversions have been emitted. New instructions are added as assembler methods with exact-byte unit tests for widths, REX effects on byte registers, RBP/R13 displacement cases, index restrictions, and SSE2 scalar operations. No pass emits raw bytes or computes a branch displacement.

Peepholes run on allocated machine instructions, where flags and clobbers are explicit: remove self-copies and dead pure defs, choose fallthrough for the common successor, invert a condition to avoid an unconditional jump, fold a reload into a legal consumer, and drop a copy made redundant by coalescing. Immediate-zero materialization is allowed only when flag liveness is explicit and the flags are dead; the old zero-immediate peephole was deferred for exactly that reason. Comparisons feeding branches, not independent flag values, remain the normal path. Peepholes must not change a code-size estimate after final block layout in a way that breaks relaxation; relaxation remains the final authority.

String literals continue through existing `$str:` data symbols and fixups. A module-level constant pool can deduplicate identical literal payloads and align 16-byte vector constants, but it must preserve string bytes/lengths, relocation kinds, and offset fixups. Prefer the existing data-fixup mechanism and leave `MachineModule` unchanged. If a new fixup kind is genuinely necessary, the integration owner updates ELF, PE, shared, and test helpers together.

## Vectorization and existing fast paths

The current AST SSE2 loop and buffer vectorizers stay in the legacy emitter until the new backend and allocator are stable. Functions recognized by the old vectorizer route wholly to legacy during the transition; a function is never partly emitted by the old vectorizer and partly by the new backend. This preserves current loop, condition, division, and buffer numbers while the scalar backend is proved.

The IR vectorizer is a separate later package. It consumes canonical natural loops, explicit induction values, effect summaries, and dominating validated-access ranges, not AST spellings. It may vectorize only when a whole vector iteration is proven side-effect-compatible and its accesses are covered for every lane, with scalar tails retaining original check order, failure order, and status. Integer wrapping and horizontal reduction must match scalar bit-for-bit; floating reductions are not reassociated. Existing vector tests, bounds-failure cases, and disassembly checks become parity tests. Only after the IR vectorizer matches the old breadth and measured code size is the legacy vectorizer removed.

Runtime helpers (`Buffer.Copy`, codecs, scans, allocator, I/O) remain hand-written assembler emitters and are not rewritten as IR. Calls to them still benefit from ABI-aware allocation and call placement. Any improved copy expansion must come from general inline/copy lowering with size and alignment guards, not from recognizing the benchmark.

## Migration and staging

Selection is per function. During migration, `auto` picks IR only when the function is fully supported and the milestone enables its operation set; otherwise it picks legacy. A temporary developer-only backend override exposes `legacy`, `ir`, and `auto` for differential tests and is compiled out when legacy is removed. The default release behavior changes only at a milestone gate. Production IR failures in a supported mode are internal errors, not silent fallback after partially emitting code; during migration an eligibility pre-scan happens before either backend runs.

The migration order is feature-oriented: straight-line scalar operations; branches and loops; direct and ABI calls with floats and frames; early-return shrink-wrapping; buffers, strings, intrinsics, ownership, and unsafe conservative paths; then interprocedural and vector work. Aggregates and ABI calls are required before claiming C interop support, not added as an afterthought.

When forced-IR coverage reaches every accepted language feature and the legacy fallback count is zero across the test corpus, the integration package deletes the old `FunctionEmitter`, its flow/proof state, and the AST vectorizer from `codegen.cpp`. Runtime emitters, target ABI classifiers, the assembler, and module construction stay. The release target then contains one backend. A development-only backend comparison build may exist for one release cycle, but is not part of the shipped compiler.

## Verification and measurements

All new unit tests link as separate executables as the existing tests do. Existing suites stay unchanged as comparators. CI runs both target modes; Wine remains the local Windows execution path.

The new verification has five layers:

- **IR and pass tests.** Verifier tests reject type mismatches, missing terminator edges, block-parameter arity errors, uses outside dominance, invalid token use, and side-effect reordering. Unit tests cover SSA construction over nested loops and breaks, exact wrapping and edge constants, SCCP with traps, CFG threading around loops, loop rotation with zero trips, LICM refusal on checks/divisions/calls, induction overflow, check redundancy, alias invalidation, drop placement, and inlining token rewriting. Pass tests assert semantic properties, not fragile whole-dump text.
- **Differential source oracle.** A deterministic generator emits closed Nife programs in a pure/buffer subset and an independent model computes expected results with exact Nife widths, wrapping, and bounds-failure conditions. Programs cover random structured loops, nested branches, calls, short-circuit expressions, buffer sizes around boundaries, negative and overflowing indices, and early returns. Compile and run the same source with `NIFE_BACKEND=legacy` and `NIFE_BACKEND=ir`; compare stdout, artifact bytes, exit status, and exact stderr. Seeds failures reproduce and shrink to a smaller source program.
- **Test-only IR interpreter.** A small interpreter for unoptimized verified IR executes pure integer/float/block-parameter/call functions without the optimizer or backend. Generated unit functions are run through the interpreter and through compiled native code. This isolates optimizer and selection bugs from lowering bugs; it is test-only and does not ship.
- **Bounds, ownership, and ABI contracts.** Existing negative bounds programs and page-guard scans remain mandatory. Add failure-order tests where an index-side-effect would be skipped by illegal check reordering, alias mutation between checks, loop-carried header invalidation, escaping buffers, drops on every return/break/continue path, and allocation failure during owned local setup. Run `tests/struct_abi.py`, shared-library tests, C hosts, and applications on both backends and both targets. Add long functions with many edge copies and many branches to force rel8/rel32 relaxation, plus frames over 4 KiB to exercise Windows probes.
- **Performance and budget gates.** Use paired legacy/new builds on the same host with no concurrent compilation, 2 warmups and 11 measured runs, and 11 compile runs. A regression over 3% is retried at 15-20 runs before it is accepted or diagnosed. Record runtime, median compile time, and binary totals with JSON under `/tmp/opencode`. The full fixture list and Rust sources are not edited to improve a result.

Representative commands after the build is configured:

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j"$(nproc)"
ctest --test-dir build --output-on-failure
./build/nife_binary_tests
python3 tests/run_tests.py --nifec build/nifec
NIFE_BACKEND=ir python3 tests/run_tests.py --nifec build/nifec
python3 tests/struct_abi.py --nifec build/nifec
python3 tests/ir_equivalence.py --nifec build/nifec --seeds 10000 --jobs 4
python3 tests/bench.py --nifec build/nifec --runs 11 --warmup 2 --compile-runs 11 --no-examples --json /tmp/opencode/bench-ir.json
python3 tests/rust_parity.py --nifec build/nifec --runs 11 --warmup 2 --compile-runs 11 --json /tmp/opencode/parity-ir.json
```

`NIFE_BACKEND` is the temporary development override described above, not a documented language feature. The release gate uses the default selection without the override and verifies that forced-IR and default outputs match.

## Gates and acceptance criteria

Historical pass-72 numbers are useful evidence but the current branch contains newer frontend work. Before implementation, the performance verifier records a fresh paired baseline for the full benchmark list, Rust parity, compile medians, generated binary totals, and the compiler executable. All percentage gates below are relative to that baseline unless stated otherwise.

| Milestone | Required behavior | Gate |
| --- | --- | --- |
| M0 Baseline | No compiler change. Fresh benchmark, parity, compile, binary, and test evidence. | Reproducible JSON reports, exact outputs, clean baseline commit. |
| M1 IR shadow | Eligible functions lower and verify; legacy still emits every function. | All lowering/verifier tests pass; unsupported constructs counted, never mislowered; no benchmark output change. Shadow lowering does not push compile median over the 10% budget. |
| M2 Scalar backend | Integer/float scalar functions, branches, loops, direct and ABI calls, frames, and the first shrink-wrapped early returns emit through IR when forced. | Differential oracle and IR interpreter agree; ABI unit matrix and C/Wine tests pass; full suite passes in forced mode; no target regression above 3% after retest; binary total within budget. |
| M3 Default scalar/float | `auto` selects IR for supported scalar and float functions, including recursive calls; vector-recognized loops still use legacy as whole functions. | Exact full-suite and hash parity on Linux and Wine; bounds failure status/message unchanged; `fib` improves by at least 15% over paired baseline, with no call-heavy regression; compile median at most 10% over baseline. |
| M4 Memory and ownership | Buffers, strings, checked accesses, intrinsics, drops, unsafe conservative paths, loop and alias passes, and inlining are enabled through IR. | Negative bounds, alias, failure-order, and drop tests pass; full applications and struct interop pass; aggregate runtime does not regress; check elimination confirmed by disassembly in the target loops. |
| M5 Vector parity and default | IR vectorizer matches canonical integer and buffer vector loops; `auto` uses IR for every accepted construct. | `vector_loops`, `vector_buffer`, and all six bounds fallbacks pass both targets; loop/condition/division/buffer performance within 2% of baseline; Rust parity run geomean at least 1.0; no benchmark-specific compiler rule found in review. |
| M6 Legacy removal | Delete the direct emitter and its AST vectorizer; ship one backend. | Zero IR fallback/unsupported counts over the corpus; full CTest including applications, interop, engine, and Wine passes; compiler binary within budget; repeated full suite and parity pass. |

The final quantitative acceptance is:

- **Correctness:** all existing CTest targets pass, exact stdout and artifact hashes match all fixtures, and Linux plus Windows/Wine application and ABI suites pass. Bounds failures exit `101` with the identical diagnostic. Native Windows execution remains a release blocker until run on Windows hardware; Wine alone is not reported as native verification.
- **`fib`:** paired median at least 15% faster than baseline. Target is within 1.3x of `rustc -O`; if it is not, report the measured cause and remaining gap rather than adding a recursive-specific shortcut. Do not reintroduce the rejected callee-saved temporary spill pattern.
- **`loop`, `cond`, `divpow`, `buffer`:** no regression above 2% from their current vectorized baselines, exact outputs, and Rust head-to-head near or ahead of baseline. Their existing packed-SSE2 disassembly must remain when those functions use the new vector path.
- **`stats`:** within 2% of baseline. It is near parity and memory bound, so frame tinkering must not trade away its code shape for no gain.
- **`bytescopy` and copy-like cases:** no regression above 2%; runtime helpers remain intact. A general copy-expansion improvement is accepted only if it wins paired medians on more than the copy fixture and stays within code-size limits.
- **Full runtime and head-to-head:** full benchmark aggregate runtime at least baseline, no unexplained non-target regression above 5%, and the Rust-parity run geomean (`rust_ms / nife_ms`) at least 1.0 across the selected suite. A single geomean win cannot excuse a large target regression.
- **Compile cost:** median compile overhead at most 10% on the full fixture set, using cold compile runs. A fixture may exceed 20% only for a measured reason and with the pass budget adjusted; the target is 5% or less after legacy removal.
- **Generated and compiler size:** total generated benchmark executables at most 102% of baseline and normally at or below baseline. Any single executable growing more than 5% needs a measured runtime or correctness justification and explicit acceptance; no generated target may grow more than 10%. The final shipped compiler binary, after legacy removal, must be no larger than 105% of the legacy baseline, with 110% a hard ceiling if source changes outside this plan add features concurrently.
- **Review:** one integrated review checks lowering contracts, token soundness, alias assumptions, ABI constraints, allocator edge cases, Windows register preservation, branch/fixup handling, and absence of fixture names, benchmark constants, or closed-form reductions in compiler code.

## Work packages and ownership

Each package has one accountable specialist role. File lists are exclusive; a package may read anything but edits only its own files plus its listed tests. The integration owner alone edits build registration and `codegen.cpp`. Header contracts are frozen in the preceding wave; a needed interface change is requested through the header's owner, not made by another package.

| ID | Specialist role | Deliverables and owned files | Depends on |
| --- | --- | --- | --- |
| P0 | Performance and ABI verifier | Read-only baseline, ABI inventory of current behavior, gate reports under `/tmp/opencode`; no source files owned. | None |
| P1 | IR core engineer | Typed IR, IDs, types, blocks, operations, effect descriptors, printer, verifier: `src/ir/ir.{h,cpp}`, `src/ir/verify.{h,cpp}`, `src/ir/print.{h,cpp}`, `tests/unit/ir_core_tests.cpp`. | Contract review from P0 |
| P2 | ABI planner engineer | Pure SysV/Windows location planner and exhaustive matrix tests: `src/codegen/abi_plan.{h,cpp}`, `tests/unit/abi_plan_tests.cpp`. Does not edit `abi.h`. | P0 ABI inventory |
| P3 | Frontend-to-IR lowering engineer | AST lowering, intrinsic contract table, explicit checks, tokens/drops, coverage guard: `src/ir/lower.{h,cpp}`, `src/ir/contracts.{h,cpp}`, `src/ir/intrinsics.{h,cpp}`, `tests/unit/ir_lowering_tests.cpp`. No frontend edits. | P1 |
| P4 | IR analysis engineer | CFG/dominators/natural loops/liveness and scalar SSA construction: `src/ir/cfg.{h,cpp}`, `src/ir/ssa.{h,cpp}`, `src/ir/analysis.{h,cpp}`, `tests/unit/ir_analysis_tests.cpp`. | P1 |
| P5 | Alias and effects engineer | Region alias rules, call summaries, header/data versions, exact integer range analysis used by checks and loops: `src/ir/alias.{h,cpp}`, `src/ir/effects.{h,cpp}`, `src/ir/range.{h,cpp}`, `tests/unit/ir_memory_tests.cpp`. | P1, P3, P4 |
| P6 | Scalar optimizer engineer | Exact folding/constant propagation, copy propagation, GVN, DCE, CFG simplification with deterministic budgets: `src/ir/pass_scalar.{h,cpp}`, `src/ir/pass_cfg.{h,cpp}`, `tests/unit/ir_opt_tests.cpp`. | P4 |
| P7 | Loop optimizer engineer | Canonicalization, rotation, invariant motion, induction simplification, strength reduction, q/r sharing: `src/ir/pass_loop.{h,cpp}`, `tests/unit/ir_loop_tests.cpp`. | P4, P5, P6 |
| P8 | Memory optimizer engineer | Redundant check removal, versioned load/header reuse, proven store forwarding, applied range facts: `src/ir/pass_memory.{h,cpp}`, `tests/unit/ir_memory_opt_tests.cpp`. | P5, P6 |
| P9 | Machine IR and allocator engineer | Machine instruction/operand model, fixed constraints, ABI clobber sets, graph-coloring register allocator, coalescing, spill/remat, edge copies, allocation verifier: `src/codegen/machir.{h,cpp}`, `src/codegen/regalloc.{h,cpp}`, `tests/unit/regalloc_tests.cpp`. | P2, P6 operation set |
| P10 | x64 instruction selection engineer | Tree selection for integer, compare/branch, address, calls, aggregates, SSE2 scalar operations, div/mod expansion; selected instructions conform to P9: `src/codegen/isel.{h,cpp}`, `tests/unit/isel_tests.cpp`. | P2, P9 |
| P11 | x64 assembler and emitter engineer | Missing scalar SSE2 and machine encoders, exact-byte tests, symbolic emission, fixup/branch-relaxation stress tests: `src/codegen/x64.{h,cpp}`, `src/codegen/emit_machine.{h,cpp}`, `tests/unit/machine_emit_tests.cpp`, `tests/unit/x64_emit_tests.cpp`. | Machine instruction contract from P9 |
| P12 | Frame and shrink-wrap engineer | Frame layout, save sets, outgoing/shadow space, aggregate staging slots, Windows probes, frame-free fast path constraints and planned prologue/epilogue placement: `src/codegen/frame.{h,cpp}`, `src/codegen/shrinkwrap.{h,cpp}`, `tests/unit/frame_tests.cpp`. | P2, P9, P10 |
| P13 | Interprocedural optimizer engineer | Bounded internal inliner with token/effect preservation and restricted self-tail-call elimination: `src/ir/inline.{h,cpp}`, `src/ir/tail.{h,cpp}`, `tests/unit/ir_interproc_tests.cpp`. | P5, P6 |
| P14 | IR vectorization engineer | Canonical-loop vector planner and packed integer/buffer emitter matching existing guards and scalar tails: `src/ir/vectorize.{h,cpp}`, `src/ir/vector_plan.{h,cpp}`, `tests/unit/ir_vector_tests.cpp`. | P7, P8, P10, P11 |
| P15 | Backend integrator | Build registration, function selection and temporary override, module/data/trap integration, default flips, legacy deletion; owns `CMakeLists.txt`, `src/codegen/codegen.{h,cpp}`, `src/codegen/backend_select.{h,cpp}` and no optimizer or allocator implementation files. | All packages, wave by wave |
| P16 | Equivalence and fuzz engineer | Source generator/oracle, deterministic shrinking, test-only IR interpreter, report tooling: `tests/ir_equivalence.py`, `tests/ir_oracle/**`, `tests/unit/ir_interpreter.cpp`, `tests/unit/ir_interpreter_tests.cpp`. Does not change existing suites or fixtures. | P3 lowering subset, then P15 backend modes |
| P17 | Final performance verifier and scribe | Independent gate runs, disassembly checks, compiler/generated size accounting, and final result update to `plans/performance.md`; no production source. Scribe phase starts only after P15 lands. | M2 onward |

Headers used across packages are owned as follows: P1 owns the IR value model, P2 owns call/return location plans, P3 owns lowering contracts, P5 owns analysis result types, and P9 owns machine instruction constraints. The integrator freezes the minimal interfaces before a wave and records any contract change; it does not let two packages edit a shared header concurrently.

### Dependency waves

1. **Wave 0:** P0 establishes the baseline, records current ABI behavior and pass-72 rejection constraints, and checks that the implementation branch is clean. No source changes.
2. **Wave 1:** P1, P2, P9's machine model, and the non-C++ parts of P16 can start together. P15 establishes build targets after P1 files exist. At the end, the IR shape, effect model, ABI plan, and machine constraint interfaces are frozen for the next wave.
3. **Wave 2:** P3, P4, P10 core selection, P11 encoders, and P16's generator/oracle proceed in parallel. P15 wires shadow lowering and temporary backend selection. P3 depends only on P1 and the contract table; P4 depends only on P1.
4. **Wave 3:** P5, P6, P10 calls/floats, P12's non-shrink frame, and P9 allocation are implemented and unit-tested. P15 completes the first end-to-end straight-line function path and enables it only under forced IR. P16 compares forced IR with legacy.
5. **Wave 4:** P7, P8, P12 shrink-wrapping, P9's call-heavy cost calibration, and P15 enable scalar calls, loops, buffers, ownership, and aggregates behind the M2-M4 gates. P13 starts after effects and CFG are stable. Regressions are sent back to the owning package.
6. **Wave 5:** P13 inlining/tail calls and P14 vectorization land independently once basic backend results are accepted. P15 flips `auto` to IR for supported functions while routing old vector-form functions wholly to legacy. P17 runs paired gates after each meaningfully sized accepted batch, not only at the end.
7. **Wave 6:** P15 removes the legacy emitter and build fallback after zero-fallback coverage and vector parity. P17 repeats full correctness, ABI, compile, binary, and Rust-parity gates; the scribe phase records accepted results and remaining gaps.

## Assumptions

- The current AST contains enough resolved type, slot, mode, take/indirect, symbol, field, enum, and builtin information for lowering. No parser or semantic change is part of this plan. If a missing fact is later proven necessary, it is added as small resolver metadata rather than by duplicating semantic analysis in lowering.
- x86-64 baseline including SSE2 is the only instruction-set requirement on both targets. No AVX, runtime CPU dispatcher, or floating-point fast-math contract is added.
- Runtime helper emitters remain hand-written and are not translated into IR. Calls into them and external C functions go through the ABI planner.
- RBP remains a reserved frame pointer initially. The existing lack of unwind tables and debug frame metadata means no CFI work is required now; future DWARF work must learn the new frame and shrink-wrapped paths.
- The working tree contains unrelated plan edits and untracked plans. Implementation starts from a clean development branch without including those files.
- Native Windows hardware is not available for local implementation testing. Wine plus cross-target emitter and ABI tests are the local gate, with native Windows CI or hardware required before claiming native Windows verification.
- The graph-coloring choice, strict CFG/SSA design, whole-function legacy routing, and temporary fallback are conservative defaults for autonomous implementation. Any later change to an allocator or IR shape needs measured evidence and review rather than an incremental second mechanism.

## Risks and mitigations

- **Semantic drift from the current emitter.** Bounds, drops, call evaluation, and failure ordering are embedded in direct code. Explicit validated-address and ownership-token dependencies, a contract table checked for builtin coverage, forced-legacy differential tests, and the independent oracle are the guards. Any construct without a reviewed lowering stays on fallback until implemented.
- **Unsound check or alias removal.** Header/data regions, escaped-memory defaults, versioning, and no speculative checks favor missed optimization over wrong code. The optimizer never moves a failing check later or an access earlier. Mutation-by-alias, overflow, loop-carried invalidation, and side-effecting-index tests are must-pass.
- **Register allocator errors around calls and joins.** Fixed registers, tied operands, call clobbers, Windows nonvolatile RDI/RSI and XMM6-XMM15, block-parameter copies, and edge cycles are the concentrated risk. Allocation verification, exact constraint tests, spill/edge fuzzing, and the ABI harness catch classes of errors that ordinary expression tests miss.
- **Windows frame and probe regressions.** Shadow space, aggregate passing, nonvolatile XMM state, and probe order can fail only on Windows execution. The ABI planner centralizes locations; frame tests enumerate page boundaries and save/outgoing combinations; Wine runs the C and shared-library harnesses. A frameless early path is used only when it has no calls, spills, or frame references.
- **Compile-time growth.** SSA, inlining, memory analysis, and coloring all add work. A single lowering per selected function, cached analyses, small fixed-point and inline budgets, no release printer/verifier overhead, and spill-by-preference at large graph sizes keep work bounded. The performance gate is part of acceptance, not a follow-up.
- **Code-size growth.** Better allocation can shrink moves, while inlining, copies, and larger encodings can grow code. Size-weighted lowering, caller-saved preferences, immediate/short forms, coalescing, cold failure layout, and explicit growth budgets bound it. No constant pool or deduplication change may break fixups or string lengths.
- **Vectorization regression while migrating.** Old and new vectorizers never operate on the same function. The old function shape remains selected until the IR planner passes the same edge cases, guard tests, packed-disassembly checks, and measured targets. This delays the final backend cleanup but protects a large part of the existing performance gain.
- **Interprocedural scope creep.** Full tail-call optimization, aggressive recursion reassociation, and large inlining can alter failure order or call latency. The inliner is budgeted and token-aware; tail work is restricted to exact return position and ABI-identical self calls. Benchmark-specific recursion rewrites are explicitly excluded.
- **Legacy removal exposing gaps.** Support coverage is measured before deletion. The builtin coverage test and forced-IR runs over applications, libraries, ABI suites, shared libraries, and negative diagnostics are prerequisites. A feature added concurrently to the frontend must either gain a lowerer or keep the legacy path until it does.
