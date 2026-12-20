# Structs M2: by-value structs, aggregate ABI, and C interop

## Goal

Extend value structs from M1 to full by-value use in Nife functions, with a platform-correct aggregate calling convention on both Linux x86-64 (System V AMD64) and Windows x64:

- **M2a:** by-value struct parameters and returns for internal, methods-free Nife functions, including nested structs, copy isolation, left-to-right evaluation, recursion, `str` fields, and existing ownership/buffer rules.
- **M2b:** C-ABI interop for a strict numeric-only struct allowlist: exported shared-library functions taking/returning structs by value, and `extern` C functions with struct by-value parameters/returns (plus pointer-style `in`/`ref` struct parameters for `extern` only). ELF/PE symbol and relocation layout must remain unchanged; aggregate ABI is entirely register/stack-level codegen plus frontend validation. No third-party dependency is added; host GCC/MinGW/Wine are test-only prerequisites.

No methods, arrays, generics, enums, constructors with named arguments, struct equality/ternary/casts, packing, or owned fields are introduced.

## Findings and current anchors

### Frontend, AST, and layout

- `Type` is a value descriptor with `Kind::Struct`, `structId`, and `name`; `isAggregate()` exists (`src/frontend/ast.h:13-46`). `Mode` is `Value`/`In`/`Ref` (`ast.h:60`), `Param` carries type, mode, name, and one `slot` (`ast.h:129-135`), and `StructDef` already stores fields, size, alignment, namespace, and visibility (`ast.h:137-155`).
- The parser already parses struct/local/parameter types and modes, constructor calls, field postfix expressions, `return` expressions, `export`, and `extern` declarations. No lexer, token, parser, or AST change is required for M2 by-value syntax (`src/frontend/parser.cpp:112-143`, `:189-297`, `:327-339`, `:514-533`). The implementation should keep parser changes out of scope unless an unexpected grammar gap appears.
- Layout is computed before function body checking: offsets are aligned, final size rounded to max field alignment, fields may be bool/i32/u32/f32/i64/u64/f64/str or nested structs, max alignment is 8, and sizes above `0x7FFFFFFF` are rejected (`src/frontend/sema.cpp:140-244`; `ast.h:137-155`).
- Function signatures resolve struct types through `resolveType` and `resolveFunctionSignatures` (`sema.cpp:97-138`, `:246-254`). Calls already resolve constructors and functions through one shared namespace/usings lookup (`sema.cpp:356-465`), and constructors are checked positionally by value (`sema.cpp:467-489`). Name resolution needs no new pass.
- M1's blockers are narrow: `checkFunction` rejects aggregate returns with `E0346` (`sema.cpp:860-863`), rejects by-value aggregate parameters with `E0345` (`sema.cpp:903-905`), and allocates every parameter exactly one frame slot (`sema.cpp:899-924`). By-value struct parameters need `ceil(size/8)` slots, like struct locals (`sema.cpp:763-785`). `Mode::Ref` parameters are mutable; all other parameter modes are immutable (`sema.cpp:923`), which already gives the desired by-value parameter immutability.
- `in`/`ref` parameters are pointers with existing borrow rules (`LocalInfo.mode`, `Expr.indirect`; `sema.cpp:585-595`, `:301-310`, `:418-432`). `checkOwner` applies only to buffers (`sema.cpp:312-325`), so structs have no owner/drop entries and copying a struct cannot move a buffer.
- Existing M1 diagnostics remain useful for M2: `E0320` immutable assignment, `E0336` discard struct, `E0337` ternary struct, `E0313` struct equality, `E0328` rvalue member access, `E0319` illegal/buffer fields, `E0360` argument mode mismatch, `E0361` borrow requires variable, `E0362` ref of immutable variable, `E0363` conflicting borrows, `E0340` missing return. `E0345` and `E0346` should be removed when their M1 tests are replaced.
- Cross-ABI restrictions in M1 are explicit: exports allow only numeric scalars (`sema.cpp:879-897`), native declarations reject all struct types with `E0385` (`sema.cpp:865-878`, `:912-914`), and struct fields already reject `buffer`/`void` (`sema.cpp:228-237`).
- `str` is represented as an 8-byte, non-owning, immutable, NUL-terminated pointer (`ast.h:57`, `sema.cpp:181-184`, `codegen.cpp:104-121`). Struct copies and field assignments already copy the pointer value; no drop or ownership action exists for `str`. M1 constructor zeroing covers struct bytes, including padding (`codegen.cpp:190-229`). There is no string builder returning a stack-backed `str`; current `str` sources are literals, `Args.Get`, and parameters/fields copied from them.

### Codegen and calling convention

- `FunctionEmitter::emit` computes frame bytes as `roundUp(maxSlots_*8 + maxOutgoing_, 16)`, adds Windows probes at 4096-byte steps for bytes above 4096, and inserts the prologue after body emission (`src/codegen/codegen.cpp:27-59`). Any new hidden return-pointer slot, temporary struct slots, outgoing struct copies, and stack arguments must be included in `maxSlots_`/`maxOutgoing_` before that calculation.
- `ArgLocation`/`ArgLayout` currently supports only scalars and pointer-mode parameters (`codegen.cpp:68-98`): System V uses separate GPR (`RDI..R9`, six) and XMM (`0..7`, eight) counters; Windows uses four positional GPR slots (`RCX,RDX,R8,R9`) for every value parameter, with XMM registers used only for floating values at the matching slot, and stack offset starting at the 32-byte shadow space. Pointer modes (`Mode::In`/`Ref`) are coerced to `U64` (`codegen.cpp:80-89`).
- Parameter setup assumes one slot per parameter and scalar loads (`codegen.cpp:1040-1074`). Local structs use `ceil(size/8)` cells with base address `RBP - 8*(slot + slots)` via `structBaseDisp` (`codegen.cpp:94-98`, `:2228-2291`). Struct copy/zero helpers use 8/4/1-byte moves (`codegen.cpp:154-188`), and nested constructor fields already copy through `emitStructValue` (`codegen.cpp:190-229`).
- `emitStructValue` currently accepts only lvalue `Var`/`Member`, `Construct`, and `Assign` (`codegen.cpp:231-256`). It needs a `Call` case (and aggregate call lowering must leave an address to a temporary in `RAX`). Field access on non-variable rvalues is rejected in sema (`sema.cpp:537-581`); keeping that restriction means `Make().X` remains `E0328` and callers bind a temporary.
- Call lowering currently has a leaf fast path and a staged spill path, places arguments left to right into scalar locations, and uses `invalidateForCall()` afterward (`codegen.cpp:2015-2159`, `:1177-1189`). Scalar result handling only moves floating results from XMM0 (`codegen.cpp:2154`). New aggregate calls need a dedicated staged path that evaluates every argument left-to-right into stable temporary slots before copying to the ABI destinations; leaf placement must not overwrite previously prepared Windows by-reference temporaries.
- Return lowering currently evaluates an expression, spills across buffer-owner drops, restores floating XMM0, and jumps to the epilogue (`codegen.cpp:2295-2307`; owner drops `codegen.cpp:2186-2196`). Aggregate returns need the same owner-drop-safe staging before placing ABI return registers or copying through a hidden return pointer.
- Existing deliberate exclusions already help: `isLeaf`, `isPure`, `countLoopUses`, and `emitInlineCall` exclude aggregates or aggregate-returning functions (`codegen.cpp:258-290`, `:1087-1136`, `:1716-1751`). Mutation/proof scans treat `Member`/`Construct` and generic calls conservatively (`codegen.cpp:367-393`, `:477-498`, `:514-554`, `:2343-2461`). New code must preserve these exclusions and invalidate bounds/proof state on aggregate calls/assignments.
- `toXmm`/`fromXmm` already encode raw 64-bit GPR↔XMM moves using `Type::F64` and 32-bit `movd` for `F32` (`src/codegen/float.cpp:91-104`). Existing x64 load/store encoders are 1-byte, 32-bit, and 64-bit (`src/codegen/x64.h:54-65`); exact chunk moves for odd sizes (2, 3, 5, 6, 7 bytes) can be composed in codegen or supported by small 16-bit encoder additions if needed. No assembler feature beyond these is needed.
- Runtime routines are scalar-only and use `argReg`/`enterFrame` from `src/codegen/runtime.h:15-31`; no runtime routine takes or returns a struct. They should remain unchanged and continue to use the scalar ABI layout.

### Driver, binary emitters, tests, and docs

- `driver.cpp` already transfers parsed `StructDef`s and functions into one `Program` and runs sema then codegen (`src/driver/driver.cpp:221-248`, `:286-325`); no driver change is required.
- ELF/PE emitters handle imports through call fixups/IAT entries (`callSymbol`/`callIat`), exports through plain names and function offsets, and shared-library export/import tables (`src/binary/elf_emitter.cpp`, `src/binary/pe_emitter.cpp`). Hidden sret pointers and aggregate register classes are ordinary runtime arguments, not new relocations, so no ELF/PE format change is expected. Existing shared-library tests (`tests/engine.py`) exercise plain scalar exports/imports and remain useful regression baselines.
- Existing M1 tests: positive cases `tests/cases/structs_{values,layout_types,refs,loops_scopes}.nife`; multi-file app `tests/apps/structs_multi.nife` + `tests/apps/helpers.nife`; layout/diagnostic unit tests `tests/unit/struct_layout_tests.cpp:95-250`; negative cases under `tests/compile_fail/struct_*`, including M1 rejection tests `struct_param_by_value.nife` (`E0345`), `struct_return_by_value.nife` (`E0346`), `struct_export_param.nife` (`E0393`), `struct_export_return.nife` (`E0391`), and `struct_extern*.nife` (`E0385`).
- `tests/run_tests.py` auto-discovers `tests/cases/*.nife` and `tests/compile_fail/*.nife` and compiles/runs both targets, using Wine when available (`tests/run_tests.py:1795`, `:1835`). `tests/engine.py` establishes the existing pattern for native C/Wine loader probes and skip behavior; `tests/applications.py` keeps explicit application entries (`tests/applications.py:196-222`). CMake test registration is in `CMakeLists.txt:130-168`.
- Documentation currently states the M1 limitations and must be updated after M2: `lib/README.md:88-90`, `:271-320` (shared exports/native calls), `README.md:263-293`, `src/README.md:32-61`, `tests/README.md:17-29`, `plans/language-completeness.md:7-27`, `plans/rust-parity.md:34-38`, and `plans/README.md` (roadmap link).

## Scope and semantics

### M2a: internal by-value structs

Supported for all non-extern internal Nife functions, including recursive functions, nested structs, `str` fields, and calls across files/namespaces under existing public/private visibility rules:

```nife
public struct Point { public i32 X; public i32 Y; }
public struct Rect { public Point Min; public Point Max; public i64 Tag; }

private Point Make(i32 x, i32 y) => Point(x, y);
private i32 Sum(Point p) => p.X + p.Y;
private Point Bounce(Point p, i32 depth) {
    if (depth == 0) { return p; }
    return Bounce(Point(p.Y, p.X), depth - 1);
}
```

Rules:

- A by-value struct argument is evaluated once, left-to-right with all other arguments, and copied into a caller temporary/copy slot at that point. The callee receives an independent copy; mutations to caller locals after the call, or by a callee through other paths, cannot affect each other. A callee cannot assign fields or whole value of a by-value parameter (`E0320`); `ref` of a by-value parameter is rejected (`E0362`). `in`/`ref` parameters keep M1 pointer and borrow semantics.
- Struct arguments may be variables, nested fields (`in`/`ref` still require a variable root), constructor expressions, assignment expressions, or calls returning a struct. M1's rvalue member restriction remains: `Make().X` is still `E0328`; bind the result to a local or pass the whole value.
- Return expressions may be variables, fields, constructors, assignments, or calls returning the same struct type. All paths must return (`E0340` unchanged). Recursive and mutually recursive functions with by-value struct params/returns must work at arbitrary supported depths; frame-local copies are per invocation.
- `str` fields copy by pointer value exactly as in M1: `str` is an immutable NUL-terminated pointer, not an owned object. Pass/return/copy aliases the pointer, preserves content and pointer identity for the pointer value, and performs no NUL rewrite or drop. Mutating the source field later to another `str` does not change the copied struct's field. Constructors still zero all bytes of the constructed object before storing fields, so padding is deterministic for Nife-created objects; padding of values received from a C caller is unspecified and must not be observed by Nife semantics.
- Buffers remain disallowed as struct fields (`E0319`). A struct value is not an owner and has no drop entry; moving/returning a struct cannot move or drop a buffer local. Existing buffer ownership, borrow conflict, discard, and bounds rules are unchanged. Aggregate calls/expressions must not bypass existing proof invalidation: generic calls clear bounds/codegen state, `Member`/`Construct` remain conservative, and loops containing those effects suspend proofs.
- Existing exclusions remain: struct-returning/non-scalar functions are not pure-inlined, aggregate expressions are not leaves/pure operands, and aggregate locals/parameters are excluded from loop register placement (`countLoopUses` must keep marking aggregate uses `-1`). Hidden sret slots and temporary struct slots are codegen-only and never register-allocated.
- Evaluation order is preserved for side-effecting expressions in constructor fields and function arguments. In particular, by-value copies happen after evaluating the copied expression and before later arguments; staging must keep argument temporaries distinct across nested calls.

### System V AMD64 aggregate ABI (Linux)

All current Nife fields are naturally aligned scalars with maximum struct alignment 8, so the complete applicable System V classification is:

- **Memory class:** `size > 16` bytes. There are no unaligned fields, unions, arrays, x87 `long double`, complex, or vector fields in M2; any future field that cannot be classified into the rules below must make the aggregate memory class.
- **Register class:** for `size <= 16`, split the object into one or two eightbytes (bytes `[8i, min(8i+8, size))`). Recursively traverse fields with their absolute offsets:
  - `bool`, `i32`, `u32`, `i64`, `u64`, and `str` contribute `INTEGER` to the eightbyte containing the field.
  - `f32` and `f64` contribute `SSE` to the eightbyte containing the field.
  - `padding` contributes `NO_CLASS`.
  - Merge each eightbyte: `NO_CLASS` if no field; `SSE` if only SSE fields; `INTEGER` if any INTEGER field is present (INTEGER dominates a mixed INTEGER+SSE eightbyte such as `{f32,i32}` or `{i32,f32}`; separate eightbytes keep their own classes, e.g. `{f64,i64}` is SSE in chunk 0 and INTEGER in chunk 1). Nested structs are classified by recursing with their field offsets.
- **Parameters:** maintain independent counters for GPRs (`RDI, RSI, RDX, RCX, R8, R9`) and XMMs (`XMM0..XMM7`). Plain scalar args use the next register of their class or an 8-byte stack slot when that class is exhausted.
  - A `MEMORY` aggregate is passed by value on the caller's stack: copy `size` bytes into a stack slot of `roundUp(size, 8)` bytes; stack alignment is 8 (the maximum Nife alignment). The slot advances the outgoing stack offset by the rounded size.
  - A register-class aggregate counts its `INTEGER` and `SSE` eightbytes before consuming anything. If enough GPR and XMM registers remain, place each eightbyte in order into the next register of its class. If **either** count is unavailable, place the **entire** aggregate on the stack (rounded size) and consume **no** registers; later arguments may still use those registers. Never split one aggregate between registers and stack.
  - An aggregate register chunk is moved as an eightbyte-sized raw value; only valid object bytes need be defined. Use exact-width memory reads/writes for object ends so no load crosses beyond the struct into an unmapped page. `SSE` chunks transfer raw bits through XMM registers (via the existing GPR↔XMM bridge), independent of the field names within that eightbyte.
  - Hidden return pointer: when the return type is `MEMORY`, the caller passes the destination address in the first GPR (`RDI`) before explicit arguments. Explicit INTEGER/pointer arguments therefore start at `RSI`; SSE arguments still start at `XMM0`. The callee saves the hidden pointer locally, writes the returned object there, and returns that pointer in `RAX`.
- **Returns:** `MEMORY` returns use the hidden `sret` pointer above. For register-class returns, process chunks in order with independent return sequences: `INTEGER` chunks use `RAX` then `RDX`; `SSE` chunks use `XMM0` then `XMM1`. Thus `{i64,i64}` uses `RAX,RDX`; `{f64,f64}` uses `XMM0,XMM1`; `{i64,f64}` uses `RAX,XMM0`; `{f64,i64}` uses `XMM0,RAX`; a single `{f32,i32}` eightbyte uses `RAX` because INTEGER dominates. Callers capture all return registers into a temporary before performing any other operation.
- **Stack layout:** caller RSP is 16-byte aligned at `call`; outgoing stack arguments begin at `RSP+0` and are 8-byte aligned and padded to 8. Callee reads the first stack argument at `RBP+16+offset` after the standard prologue. Frame size remains rounded to 16 bytes.

### Windows x64 aggregate ABI (Windows)

Use the exact Windows x64 rule for all supported Nife layouts; do not substitute System V classification:

- **Positional slots:** every parameter occupies one positional slot; the first four use `RCX, RDX, R8, R9`, with floating scalars in the matching `XMM0..XMM3` of that slot. Integer, bool, str, and pointer values use the GPR. Slots after the fourth use 8-byte stack slots starting at `RSP+32` (the 32-byte shadow space is `RSP+0..31`), and the callee reads the first stack slot at `RBP+48` (`RBP+16+32`). A hidden `sret` pointer, when required, occupies the first slot (`RCX`) and shifts all explicit parameters by one positional slot.
- **Direct aggregate parameters:** only aggregates whose size is exactly **1, 2, 4, or 8 bytes** are passed in a single positional GPR slot (never an XMM register, even when all fields are `f32`/`f64`). When placed in a stack slot, the low 1/2/4/8 bytes hold the value; upper bytes are unspecified. Sizes 3, 5, 6, 7, 9, 12, 16, 24, etc. are **not** direct.
- **By-reference aggregate parameters:** every aggregate whose size is not exactly 1, 2, 4, or 8 bytes is passed by reference. The caller allocates a temporary copy in its outgoing area (at least 8-byte aligned; natural alignment max 8), copies the exact bytes, and passes the pointer in the positional GPR or stack slot. The callee copies from that pointer into its own local frame slots, preserving by-value isolation. Caller temporaries must be placed only after all argument expressions are evaluated so nested calls cannot clobber them.
- **Returns:** only aggregates of size exactly 1, 2, 4, or 8 bytes are returned directly in `RAX` low bytes. All other sizes use a hidden caller-allocated destination pointer in the first positional slot (`RCX`); the callee copies the result there and returns that same pointer in `RAX`. Explicit parameters shift one slot. A 16-byte struct is therefore by-reference/sret on Windows, not `RAX:RDX`.
- **Frames, shadow space, and probes:** every Windows call reserves 32 bytes of shadow space even with no stack arguments. Outgoing stack arguments start at `RSP+32`; by-reference copies occupy additional non-overlapping 8-byte-aligned outgoing space, and all outgoing space is included in `maxOutgoing_`. Incoming stack slot offsets continue to use the shadow-space-adjusted accounting. Frame size stays 16-byte aligned. The Windows prologue probe loop (`for page = 4096; page <= totalBytes; page += 4096`) must cover the final total including hidden sret slot, large struct locals, outgoing stack arguments, and by-reference copies. Test a >4 KB struct through a by-value call/return.

### M2b C interop allowlist and diagnostics

To keep the boundary safe and reviewable, M2b allows only structs whose transitive fields are numeric scalars:

- Allowed fields, recursively through nested structs: `i32`, `u32`, `i64`, `u64`, `f32`, `f64`. Nested structs composed only of allowed fields are allowed. The struct must be non-empty and pass existing layout/cycle rules.
- Rejected across the C boundary: fields of type `bool`, `str`, `buffer` (already rejected as fields), `void`, or nested structs containing any rejected field. Rejecting `bool` is consistent with existing scalar export/native rules (`E0391`/`E0384`); rejecting `str`/pointer fields avoids borrowed-lifetime and ownership ambiguity. Internal M2a by-value structs still allow `bool` and `str`.
- **Exports (`export`):**
  - Parameters must use `Mode::Value` (existing `E0392`) and be either an allowed numeric scalar or an allowed numeric-only struct. Invalid struct fields report `E0393` with the offending field path/reason. `in`/`ref` struct export parameters remain rejected by `E0392`.
  - Return type must be `void`, an allowed numeric scalar, or an allowed numeric-only struct. Invalid struct fields report `E0391` with the field path/reason.
  - `export` of an `extern` declaration remains `E0390`; duplicate names remain `E0394`; no-export shared libraries remain `E0396`.
- **Native declarations (`extern`):**
  - Allow allowed numeric scalars and allowed numeric-only structs as return types (`void` included); existing `str`/`buffer` return rejection (`E0382`) and `bool` return rejection (`E0384`) remain.
  - Allow allowed numeric-only structs as by-value `Mode::Value` params (platform aggregate ABI), and as pointer-style `Mode::In`/`Mode::Ref` params (C `const S*`/`S*`; existing Nife borrow rules at call sites; no copy). Invalid struct fields report `E0385` with the field path/reason. Existing `bool` rejection (`E0384`) and `ref str` rejection (`E0383`) remain.
  - Native structs are not type-checked against the C library's real declaration, same as scalar externs; docs must warn users to match layout/signature.
- **No new ABI-specific diagnostics are required beyond updating messages:** reuse `E0385`, `E0391`, and `E0393` with detailed field paths. M2a removes only `E0345`/`E0346`; existing M2b tests expecting blanket struct rejection must be repurposed to invalid-field structs so their expected codes stay meaningful.
- **No emitter/linker changes expected:** exported symbols remain plain function names at `.text` offsets; imported calls remain ordinary `callIat`/IAT fixups. Hidden sret pointers and ABI chunk registers are call/prologue/return codegen only. Verify this explicitly with a shared Nife library that both exports a struct function and imports a C struct function on Linux and Windows/Wine.

## Work packages and dependency waves

Each wave assigns one accountable specialist role and disjoint file ownership. A file has one writer at a time; later M2b packages may edit files only after the M2a wave is integrated. Read-only review/verification packages own no source files.

### Wave 1 — M2a internal by-value structs

**WP-A1: Frontend by-value semantics** — specialist: `orchestra-implementer` (frontend).

Owned files: `src/frontend/sema.h`, `src/frontend/sema.cpp` only.

- Remove `E0345` by-value parameter rejection and `E0346` aggregate return rejection for internal functions, while leaving export/extern restrictions in place for M2b.
- Allocate `max(1, ceil(size/8))` frame slots for by-value aggregate parameters in `checkFunction`, mirroring struct locals, and record their first slot in `Param::slot`/`LocalInfo`. Keep `Mode::In`/`Mode::Ref` params at one pointer slot and keep by-value params immutable (`isMutable = mode == Mode::Ref`).
- Verify body checking works with aggregate returns, nested field returns, constructors/calls as arguments, recursive signatures, `alwaysReturns`, discard/ternary/equality diagnostics, and mutability (`E0320`, `E0362`, `E0360`, `E0361`). Keep `E0319` buffer-field rejection, `E0328` rvalue-member restriction, and buffer ownership/borrow behavior unchanged.
- Do not touch parser, AST, driver, export allowlist, or native allowlist in this package.

**WP-A2: Codegen aggregate ABI and internal lowering** — specialist: `orchestra-implementer` (codegen/ABI).

Owned files: `src/codegen/abi.h` (new), `src/codegen/codegen.cpp`, plus `src/codegen/x64.h` / `src/codegen/x64.cpp` only if exact-width encoder additions are needed. Do not modify runtime, float, driver, binary emitters, or frontend files.

- Add a dependency-free header-only ABI classifier in `src/codegen/abi.h` implementing the System V and Windows rules above (size, chunks, merged classes, integer/SSE counts, MEMORY flag, Windows direct-size/by-reference/sret predicates) from `Program`/`Type`/`StructDef`/`Target`. It must handle nested fields, padding, and sizes 1..N without overreading beyond object bounds in generated memory operations.
- Replace the scalar-only `ArgLayout`/`ArgLocation` path or extend it with aggregate-aware locations:
  - Track independent SysV GPR/XMM counters and atomic rollback for aggregates; track SysV MEMORY stack slots rounded to 8.
  - Track Windows positional slots, 32-byte shadow space, by-reference copy regions after stack slots, and hidden sret reservation of the first GPR/slot on both targets.
  - Preserve existing scalar/pointer/runtime-call allocation exactly when no aggregate/sret is involved.
- Implement exact-width load/store/copy helpers (1/2/3/4/5/6/7/8 bytes as needed) and raw XMM⇄GPR chunk moves using existing encoders or minimal new encoders. Ensure no memory access crosses a struct's declared size or an unmapped page.
- Prologue/parameter setup: save hidden sret pointer to a reserved codegen slot; copy incoming register chunks, SysV stack aggregates, and Windows by-reference aggregate pointees into multi-slot local frame storage; preserve existing scalar/pointer parameter paths.
- Call lowering: add a staged path for calls with by-value aggregate arguments, aggregate returns, or hidden sret: evaluate every argument strictly left-to-right into stable temporary slots (aggregate source address copied to dedicated `ceil(size/8)` slots; scalar/pointer in slots), then place ABI register chunks/stack slots/Windows by-ref copies and hidden sret destination. Keep scalar all-leaves fast path behavior unchanged where no aggregates/sret are involved. Capture register aggregate returns into a result temporary immediately after `call`, preserving earlier return registers; expose the temporary address in `RAX`.
- Return lowering: stage aggregate return through temporary slots before `dropOwners`, then after owner drops place SysV chunks, Windows direct RAX, or copy to hidden sret destination and set `RAX` to the destination pointer. Keep scalar return and epilogue/register-restore behavior intact.
- `emitStructValue` must handle `Expr::Kind::Call` aggregate values (address in `RAX`), and `genExpr` must route aggregate `Call`/`Return`/`VarDecl`/`Assign`/`Construct` coherently. Ensure `invalidateForCall()` and clear state occur after aggregate calls and aggregate assignments; preserve conservative loop-proof behavior.
- Audit and document exclusions: inliner, `isLeaf`, `isPure`, loop register allocation, mutation scans, bounds proofs, hidden codegen slots outside `fn.localCount`, and Windows frame probes. Add code comments only where the invariant is non-obvious; do not add third-party dependencies.

**WP-A3: M2a tests, ABI unit oracle, and registration** — specialist: `orchestra-implementer` (tests).

Owned files: `tests/unit/struct_abi_tests.cpp` (new), `CMakeLists.txt`, new `tests/cases/structs_by_value*.nife`, new `tests/apps/struct_values_app.nife`, `tests/applications.py`, and M2a-specific `tests/compile_fail/struct_*` changes listed below (plus `tests/apps/structs_multi.nife` only if extending the multi-file app). Do not modify source files or docs.

- Add `tests/unit/struct_abi_tests.cpp` including `codegen/abi.h`: parse/analyze struct sources with existing `Lexer`/`Parser`/`Sema`, assert exact System V classification table (chunk classes, MEMORY, integer/SSE counts) for mixed/nested/padded/odd-size/16-byte/17+-byte structs, and Windows predicates (direct only sizes 1/2/4/8; 3/5/6/7/16/24 by-reference/sret). If the classifier exposes placement helpers, assert atomic rollback and register counts. Keep existing `tests/unit/struct_layout_tests.cpp` passing.
- Register `nife_struct_abi_tests` / CTest `struct_abi_unit` in `CMakeLists.txt` alongside `struct_layout`.
- Add positive cases under `tests/cases/` using `// expect-exit: 42`, auto-discovered by `run_tests.py` for both targets:
  - `structs_by_value.nife`: simple by-value params/returns, constructors/literals, nested structs, `str` fields (copy alias, content, pointer/source mutation), expression-bodied and block-bodied returns, `=>` bodies, nested field returns, whole/field assignments, `p = p`, same variable passed twice by value.
  - `structs_by_value_recursion.nife`: recursive and mutually recursive by-value struct functions with nested returns, depth > 16, including a `MEMORY`-sized struct to exercise sret recursion.
  - `structs_by_value_ownership.nife`: buffer locals in caller/callee, returning struct while local buffers are dropped, buffer valid after calls, unchanged ownership/drop behavior, returning struct from a function that owns buffers, and no `str`/struct drop side effects.
  - `structs_by_value_eval_order.nife`: side-effecting `ref` counters inside constructor fields and mixed scalar/struct arguments, including nested calls and `f(expr, p)` cases, asserting strict left-to-right copies.
  - `structs_by_value_abi_internal.nife`: large internal call/return matrix on both targets: 1/2/3/4/5/6/7/8-byte structs, 16-byte all-integer/all-float/mixed-class structs, 17+/24-byte memory/sret structs, GPR exhaustion rollback, XMM exhaustion rollback, sret + shifted explicit args, deep nested struct params, large >4KB nested struct passed/returned (Windows frame probe), and `in`/`ref` pointer mode regressions. Use values that detect each byte rather than only round numbers.
  - Keep existing `structs_*.nife` passing unchanged; add a multi-file by-value call/return in `tests/apps/structs_multi.nife` or a new app if needed.
- Add `tests/apps/struct_values_app.nife` and wire it in `tests/applications.py`: check normal execution on Linux and Wine, buffer ownership/scope drops, and bounds-failure paths inside functions taking/returning structs (exit `101` and exact stderr `buffer index out of bounds\n` where observable).
- M2a compile-fail changes: delete/replace `tests/compile_fail/struct_param_by_value.nife` and `struct_return_by_value.nife` (no longer errors). Add concrete cases such as `struct_by_value_param_mutate.nife` (`E0320` field assignment), `struct_by_value_param_reassign.nife` (`E0320` whole assignment), `struct_by_value_ref_param.nife` (`E0362` ref of immutable by-value param), `struct_call_mode_mismatch.nife` (`E0360` value/borrow mode mismatch in both directions), `struct_borrow_temp_return.nife` (`E0361` `in Make()` temporary), and `struct_by_value_missing_return.nife` (`E0340`), while retaining existing `E0319`/`E0328`/`E0336`/`E0337`/`E0313`/`E0320`/`E0361` cases. Do not remove export/extern M1 negatives here; WP-B3 owns those.
- Do not edit docs; report exact test names and observed counts for the docs package.

**Wave 1 exit criteria:** `cmake --build build -j`; unit layout+ABI tests pass; `run_tests.py --filter struct --require-windows` and full relevant integration/app tests pass Linux+Wine. WP-A1/A2 can be authored in parallel against this contract; no merge until A3 tests exist and both source packages are integrated.

### Wave 2 — M2b exports and extern C interop

**WP-B1: Export/native allowlist and diagnostics** — specialist: `orchestra-implementer` (frontend).

Owned files: `src/frontend/sema.h`, `src/frontend/sema.cpp` only.

- Add a recursive numeric-only struct allowlist helper (allowing `i32/u32/i64/u64/f32/f64` fields and nested structs thereof; rejecting `bool`, `str`, `buffer`, other/error fields) with path-qualified reason text. Guard against error types and cycles (cycles already reported; avoid infinite traversals on error graphs).
- Update export return/parameter checks: accept allowed numeric-only structs; keep `E0392` for non-value modes, keep `E0391`/`E0393` for disallowed scalar/struct fields with detailed reasons, and preserve `E0390`/`E0394`/`E0396`/`E0397` and no-export rules.
- Update native `extern` checks: allow allowed numeric-only struct by-value params/returns and `in`/`ref` struct pointer params; replace blanket `E0385` for allowed structs; use updated `E0385` message for invalid struct fields; preserve `E0381`/`E0382`/`E0383`/`E0384` and unsafe-call requirements.
- Ensure internal M2a behavior is unchanged for bool/str-containing structs.

**WP-B2: Codegen native interop audit/fixes** — specialist: `orchestra-implementer` (codegen).

Owned files: `src/codegen/codegen.cpp`, `src/codegen/abi.h` (only if ABI/plumbing fixes are required). Do not modify frontend or emitters unless a concrete emitter bug is found; if so, report it to the conductor for a separate owner package covering `src/binary/elf_emitter.cpp` / `pe_emitter.cpp`.

- Ensure external call lowering (`callIat` path) uses the same aggregate argument/return lowering as internal calls, including hidden sret destination, Windows by-reference caller copies, SysV stack aggregates, and return capture. External functions have no body, so no prologue emission is needed for them.
- Ensure exported functions are emitted with normal prologue/return aggregate handling and their export offsets remain unchanged; verify `Codegen::generate` reachability includes exported functions and symbol offsets remain correct.
- Verify shared mode native imports resolve through `GOT`/IAT with aggregate signatures, and that no new ELF/PE fixup type is required. Fix any codegen guard accidentally excluding `isExternal` or `isExport` from aggregate lowering (inliner must still exclude extern/export).
- Preserve scalar-only runtime calls and existing export tests.

**WP-B3: M2b C interop harness and compile-fail tests** — specialist: `orchestra-implementer` (interop tests).

Owned files: `tests/struct_abi.py` (new), `tests/interop/struct_abi.h`, `tests/interop/struct_abi_lib.c`, `tests/interop/struct_abi_host.c` (new), M2b-specific `tests/compile_fail/struct_export_*.nife` and `struct_extern_*.nife`, and `CMakeLists.txt` (add `struct_interop` CTest after Wave 1’s CMake edits are integrated). Do not modify source files or docs.

- Build a C shared library (`struct_abi_lib.c`) exporting C functions with numeric struct by-value params/returns, pointer params, register-exhaustion signatures, mixed float/integer signatures, 16-byte by-reference checks on Windows, and >16-byte sret returns; use `int32_t`/`int64_t`/`float`/`double` and `_Static_assert` size/offset checks so Windows `long` differences cannot corrupt the test. Build with `gcc -shared -fPIC` for Linux and `x86_64-w64-mingw32-gcc -shared` for Windows.
- Build a C host executable (`struct_abi_host.c`) that loads the Nife shared library (`dlopen`/`LoadLibrary`, function-pointer typedefs) and calls exported Nife functions covering the same matrix, including single/dual-eightbyte integer/SSE/mixed returns, Windows direct 1/2/4/8 vs by-reference/sret sizes, stack arguments/rollback, nested numeric structs, and C-side verification that by-value caller locals are not modified. Link/run the Nife->C direction with a Nife executable using `extern("libstruct_abi.so", "struct_abi.dll")`; set `LD_LIBRARY_PATH`/DLL search path/Wine environment as needed.
- Add a shared Nife library probe that both exports a struct function and imports a C struct function, exercising ELF `.dynsym`/GOT and PE `.edata`/IAT paths; run via C host/Linux and Wine.
- `tests/struct_abi.py` CLI: accept `--nifec`, `--require-windows` (skip Windows portion or exit `77` if MinGW/Wine unavailable, matching `tests/engine.py`; fail clearly when required), require Linux C compiler for Linux checks or skip with `77` if absent; print explicit pass summaries. Add CTest `struct_interop` with Python driver, `RESOURCE_LOCK wine`, `SKIP_RETURN_CODE 77`, timeout matching existing engine/application tests (e.g. 480 s).
- Update/repurpose existing compile-fail cases: `struct_export_param.nife` and `struct_export_return.nife` must now fail because the struct contains a disallowed field (`str`/bool/nested) while retaining expected `E0393`/`E0391`; `struct_extern.nife` and `struct_extern_param.nife` likewise use disallowed fields and retain `E0385`. Add cases for bool field, str field, nested invalid field on both export and extern signatures, and valid struct signatures are covered positively in C interop. Keep export `in`/`ref` mode `E0392`, exported extern `E0390`, scalar bool/str existing diagnostics, and duplicate export tests intact.
- Do not add third-party dependencies to the compiler; host GCC/MinGW and Wine are test-only prerequisites.

**Wave 2 exit criteria:** build passes; `struct_interop` test passes Linux natively and Windows DLL/loader under Wine when tools are present; all compile-fail tests report exact expected codes; existing `tests/engine.py` scalar export/import checks still pass.

### Wave 3 — Documentation

**WP-C: Documentation and roadmap updates** — specialist: `orchestra-scribe`.

Owned files: `README.md`, `lib/README.md`, `src/README.md`, `tests/README.md`, `plans/language-completeness.md`, `plans/rust-parity.md`, `plans/README.md`. Do not modify source or tests; refer to the unit test CTest name `struct_abi_unit` and the C interop CTest name `struct_interop`.

- Update `README.md` status/limits/command-line text: internal by-value struct params/returns, copy semantics, `str` field pointer alias semantics, M2b numeric-only C ABI exports/native structs, platform ABI basics, and remaining limits (methods, arrays, owned fields, non-numeric C struct fields, rvalue member access, ternary/equality, native Windows not locally verified).
- Update `lib/README.md`: struct language rules (remove M1 by-value/export/native rejection claims), shared-library exports section (numeric scalar + numeric-only struct allowlist, by-value only, C ABI rules and examples), native calls section (extern struct by-value and pointer modes, layout/allowlist caveat), and the shared-library export example caveat (`bool`/`str`/buffer/pointer fields rejected; str fields internal only).
- Update `src/README.md` frontend/codegen/known-limits paragraphs with ABI classifier location, by-value/sret/Windows by-ref handling, frame/probe coverage, and updated export/native limits.
- Update `tests/README.md` CTest/test-layout table for `struct_abi_unit` target (source `tests/unit/struct_abi_tests.cpp`), new cases/apps/compile-fail coverage, `struct_interop` C interop script requirements (gcc/MinGW/Wine, `--require-windows`), and M2 test counts. Update `plans/language-completeness.md` and `plans/rust-parity.md` to mark M2 complete with evidence; add M2 link to `plans/README.md` while keeping M1 historical notes intact.
- Keep docs precise: do not claim C#/Unity struct marshalling support beyond what C ABI tests prove; do not claim native Windows execution where only Wine was tested.

### Wave 4 — Integrated review and verification

**WP-D1: Integrated review (no file ownership)** — specialist: `orchestra-reviewer`.

Review the full M2 diff for ABI correctness, atomic rollback, hidden sret/register mapping, evaluation-order/temp aliasing, Windows shadow/temp/frame-probe accounting, ownership/bounds regressions, diagnostic allowlist holes, and test gaps. Findings go back to the owning package; fixes require rerunning affected verification. No source edits by this role.

**WP-D2: Final verification (no file ownership)** — specialist: `orchestra-verifier`.

Run the commands below on the integrated tree, require both targets with Wine, and report exact outcomes and skipped-tool conditions. Do not modify source files.

## Results

### M2a (landed)

- `997d5d8` (A1, frontend): allow internal by-value struct parameters/returns; multi-cell parameter slots; by-value parameters immutable; export/extern restrictions retained.
- `fa4b719` (A2, codegen/ABI): new header-only `src/codegen/abi.h` implementing System V AMD64 and Windows x64 aggregate classification/placement; staged aggregate call/return lowering; hidden sret; Windows direct 1/2/4/8-byte versus by-reference temporaries; independent System V GPR/XMM counters with atomic rollback; exact-width 1..8-byte copies/zeroing; 16-bit `mov` load/store encoders; frame probes and outgoing accounting; inliner/loop/proof exclusions preserved.
- `9239730` (A3, tests): new `struct_abi_unit` CTest target from `tests/unit/struct_abi_tests.cpp`; five positive `structs_by_value*` cases plus `struct_values_app` bounds modes; cross-file by-value app; six new compile-fail negatives; `struct_param_by_value.nife` removed and `struct_return_by_value.nife` repurposed as `struct_by_value_param_mutate.nife`. Struct coverage: 9 positive struct cases, 37 struct compile-fail cases; `run_tests.py` struct filter 106 passed; full `run_tests.py` 262 passed.
- Scope: internal by-value parameters/returns including nested structs, `str` field pointer-copy semantics, recursion, ownership, evaluation order, and exact-width ABI placement. Not included at M2a: methods/`this`, arrays, owned fields, equality/ternary/casts, rvalue member access, and M2b numeric-only exports/extern C interop (landed below in `5ad2b22`, `e72398b`, `2d5bd78`).
- `3d0409a` (review fixes): SysV register exhaustion clamp and `sysVCanFitInRegisters` remaining-counter check so scalar GPR/XMM spills do not block aggregates of the other class; classifier cycle detection via active path replaces depth-64 cutoff; added over-exhausted oracle, deep 72-level nesting, cycle fallback, and post-spill aggregate integration tests. Also fixed pass70 short-circuit condition FlowState leak with regressions.
- Verification: unit layout/ABI 2/2; struct filter 106 passed Linux+Wine; full `run_tests.py` 262 passed Linux + Windows/Wine; applications Linux + Wine; full integrated CTest 12/12 passed after review fixes.

### M2b (landed)

- `5ad2b22` (B1, frontend): numeric-only struct allowlist across the C ABI boundary. Allowed fields are recursively `i32`, `u32`, `i64`, `u64`, `f32`, `f64`, and nested numeric-only structs; `bool`, `str`, `buffer`, `void`, unknown/error fields, empty structs, and recursive paths are rejected with the offending field path. Exports accept numeric-only struct by-value parameters and returns; export `in`/`ref` stays `E0392`; invalid struct fields report `E0391` (return) or `E0393` (parameter) with the path/reason; `E0390`/`E0394`/`E0396`/`E0397` are preserved. Native `extern` accepts numeric-only structs by value for parameters/returns and as `in`/`ref` struct pointer parameters; invalid fields report `E0385` with the path; `E0381`/`E0382`/`E0383`/`E0384` and unsafe-call `E0380` are preserved. Internal M2a structs still allow `bool` and `str` fields.
- `e72398b` (B2 audit + B3 tests): B2 found the existing M2a aggregate lowering already handles native `extern` calls through the IAT/GOT call path and exported functions through the normal prologue/return path, so no codegen or ELF/PE emitter changes were needed. B3 added `tests/struct_abi.py`, `tests/interop/struct_abi.h`, `struct_abi_lib.c`, `struct_abi_host.c`, `struct_abi_exports.nife`, and `struct_abi_calls.nife`, plus CTest `struct_interop` (13 CTests total; `TIMEOUT 480`, `RESOURCE_LOCK wine`, `SKIP_RETURN_CODE 77`). The test requires GCC for Linux and MinGW + Wine for Windows; missing GCC, MinGW, or Wine skips with `77` unless `--require-windows` is passed, while compile or runtime failures exit `1`. Existing four M1 export/extern fixtures were repurposed to disallowed-field structs; 10 new export and 8 new extern compile-fail cases were added (12 `struct_export*.nife` and 10 `struct_extern*.nife`, 55 `struct_*` compile-fail files total).
- `2d5bd78` (review fixes): memoized validated struct IDs per allowlist walk so shared DAG struct signatures stay linear (28-level DAG unit regression added); added mutating by-value C callees for 16-byte `PairI64`/`NestedF32` so Windows by-reference temporary isolation is exercised and Nife caller locals are asserted unchanged.
- Verified behavior: Nife executable calls C shared library and Nife shared library is called by a C host in both directions on Linux (GCC) and Windows/Wine (MinGW + Wine), covering sret returns, Windows by-reference temporaries, GPR/XMM register-exhaustion rollback, ELF GOT/`.dynsym`, and PE `.edata`/IAT. Shared Nife probe exports a struct function and imports a C struct function. The >4 KB struct frame-probe case remains covered by the M2a `structs_by_value_abi_internal` integration case.
- Verification: full `run_tests.py` 300 passed Linux+Wine; focused filters `struct_export` 38 passed, `struct_extern` 34 passed, `struct_conflict` 16 passed; `tests/engine.py` shared checks passed; `struct_interop` CTest passed in 15.4 s; unit layout/ABI 2/2. Full CTest 13/13 (777.00 s) ran before the final review-fix commit `2d5bd78`; focused post-fix `struct_layout`, `struct_abi_unit`, and `struct_interop` passed. A full CTest rerun after `2d5bd78` is still needed to record the final total time.
- Notes: the numeric-only allowlist makes 3/5-byte structs unreachable across the C ABI because the smallest numeric field is 4 bytes; the ABI unit oracle still tests 1..17-byte classification including 3/5-byte structs. C ABI compatibility is verified on Linux natively and under Wine, not on native Windows. Methods/`this` and enums remain M3; struct equality/ternary/casts and rvalue member access remain rejected.

## Test matrix

### Unit layout/ABI oracle (`struct_abi_unit`, `tests/unit/struct_abi_tests.cpp`)

- System V classifier: size 1/2/3/4/5/6/7/8 bool-only; 4-byte `i32`/`f32`/`u32`; 8-byte `i64`/`u64`/`str`/`{f64}`/`{f32,f32}`/`{f32,i32}`/`{i32,f32}`/8×bool; 16-byte `{i64,i64}`, `{f64,f64}`, `{f32×4}`, `{f64,i64}`, `{i64,f64}`, `{bool,f64}`, `{f64,bool}`, nested two-`{f32,f32}`; 17/24/32-byte `MEMORY`. Verify chunk class merge, integer/SSE counts, and nested/padded offsets.
- Windows predicates: exactly sizes 1/2/4/8 are direct register params/returns (including float-only structs); 3/5/6/7/12/16/17/24/32 are by-reference params and sret returns. Verify no size 16 mistaken for direct.
- Existing `struct_layout_tests.cpp` layout, cycle, duplicate, visibility, and resolution tests remain green.

### Internal Linux + Windows/Wine cases (`tests/cases` + `tests/apps`)

- Positive behavior: construction, field read/write, nested structs, by-value parameters/returns, copies and isolation, source mutations after copy, nested field returns, `str` field pointer alias/content/source reassignment, expression-bodied and block-bodied returns, multi-file namespace calls, `in`/`ref` forwarding regressions.
- Recursion and evaluation order: recursion depth >16 including `MEMORY` returns; left-to-right side effects across constructor fields and mixed scalar/struct args; nested calls as arguments; same variable passed by value twice and alongside `ref`.
- ABI path coverage on both targets: 1/2/3/4/5/6/7/8/16/17/24/32-byte structs; all-integer, all-float, mixed-class; GPR exhaustion with rollback and later scalar using leftover register; XMM exhaustion with rollback; hidden sret shifting explicit args; Windows 4-slot/5-slot transitions, by-ref copies, shadow space, and >4 KB frame-probe case.
- Ownership/bounds app: buffer locals survive struct calls/returns; drop at scope exit and on return; struct-return value survives buffer drop; buffer index failure inside struct-taking/returning callee exits `101` with exact stderr; no proof miscount around struct calls in loops.
- Existing `structs_{values,layout_types,refs,loops_scopes}.nife` and `structs_multi` app unchanged or extended and still pass both targets.

### Compile-fail (`tests/compile_fail`)

- M2a: remove by-value/return rejection cases; add mode mismatches (`E0360`), immutable by-value param field/whole assignment (`E0320`), `ref` of by-value param (`E0362`), borrow of temporary `in Make()` (`E0361`), missing return in struct-return function (`E0340`), and retain buffer field (`E0319`), rvalue member (`E0328`), discard (`E0336`), ternary (`E0337`), equality (`E0313`).
- M2b: export/extern numeric-only allowlist failures for bool field, str field, nested invalid field (`E0391`/`E0393` for export, `E0385` for extern), export `in`/`ref` struct (`E0392`), exported extern (`E0390`), existing scalar restriction cases, duplicate export names (`E0394`), no exports (`E0396`), `Args` in shared (`E0397`). Existing four M1 export/extern negatives are repurposed to disallowed-field structs so expected codes remain exercised.

### C interop harness (`tests/struct_abi.py`)

- Linux: GCC-built C host loads Nife `.so` and calls exports; Nife executable calls C `.so` via `extern("libstruct_abi.so", ...)`; both directions cover the representative matrix and check by-value isolation.
- Windows/Wine: MinGW-built C host loads Nife `.dll`; Nife `.exe` calls MinGW-built C `.dll`; run under Wine with clean `WINEPREFIX` and `WINEDEBUG=-all`, matching `tests/engine.py` cleanup (`wineserver -k` best effort).
- Matrix representatives: `{i32,i32}` (8 bytes), `{f32,f32}` (8), `{f32,i32}` mixed same-eightbyte (8), `{i64,i64}` (16), `{f64,f64}` (16), `{f64,i64}` / `{i64,f64}` mixed (16), `{i32,i64,i32}` memory/sret (24), nested numeric struct, plus signatures with 5+ integer/float args and exhaustion/rollback, hidden sret with shifted args, and Windows 3-byte/5-byte/16-byte by-reference + 1/2/4/8 direct cases. C structs use `_Static_assert(sizeof/offsetof)` and `int32_t`/`int64_t` types. Also exercise a shared Nife library with both an extern C struct call and an export struct call.
- Skip Windows toolchain/Wine with count `77` unless `--require-windows`; skip Linux only if no C compiler is available, clearly reporting skipped checks. Compiler itself remains dependency-free.

## Verification commands

Run from `/home/snobbledev/src/nife`:

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
./build/nife_struct_layout_tests
./build/nife_struct_abi_tests
ctest --test-dir build -R 'struct_layout|struct_abi_unit' --output-on-failure
python3 tests/run_tests.py --nifec build/nifec --filter struct --require-windows
python3 tests/run_tests.py --nifec build/nifec --require-windows
python3 tests/applications.py --nifec build/nifec --require-windows
python3 tests/struct_abi.py --nifec build/nifec --require-windows
ctest --test-dir build -R 'struct_interop|engine' --output-on-failure
ctest --test-dir build --output-on-failure
```

After M2b, also rerun existing shared/emitter suites (`ctest --test-dir build -R 'shared_emitters|elf_imports|pe_imports|binary_emitters' --output-on-failure`) and verify docs claims against actual test output. Exact C harness commands may be emitted by `tests/struct_abi.py` using `gcc`, `x86_64-w64-mingw32-gcc`, and `wine`; no compiler/build dependency is added to `nifec` itself.

## Acceptance criteria

1. Internal by-value struct params/returns work on Linux x64 and Windows x64/Wine for nested structs, `str` fields, copies, recursion, evaluation order, and existing `in`/`ref`/ownership/bounds behavior, with M1 regressions still green.
2. System V parameter/return classification and Windows positional/by-reference/sret rules match the exact matrix: register vs stack selection, atomic rollback when an aggregate cannot fit, independent GPR/XMM sequences, hidden sret shifts, shadow space, 16-byte stack alignment, and frame probes. Unit ABI oracle tests and Linux/Wine integration tests agree.
3. M2b numeric-only allowlist works for exports and extern calls in both directions, including direct C host calls and Nife->C calls, shared-library export/import paths, compile-fail diagnostics for every rejected shape, and no new ELF/PE emitter/relocation defects.
4. No third-party compiler dependencies; parser/driver/emitters remain unchanged unless a verified defect requires a separately owned follow-up.
5. Documentation accurately records supported behavior, rejected cross-ABI shapes, test commands/results, and remaining limits.

## Assumptions and risks

- **Assumption:** M2's field set remains bool/i32/u32/f32/i64/u64/f64/str/nested structs, with natural alignment <=8 and no arrays/unions/packing/vectors/long double/complex. The SysV subset above is then complete; revisit stack alignment, splitting, and MEMORY rules if future fields add alignment >8 or aggregate scalar fields spanning eightbytes.
- **Assumption:** `str` remains an immutable, non-owning NUL-terminated pointer with program/literal/args/parameter lifetime. M2a copies the pointer; M2b rejects `str` fields across C. Revisit if owned strings/pointers are added to the C ABI.
- **Assumption:** By-value parameters are immutable; no `mut` parameter syntax is added. Callers needing mutation use `ref` (or copy to a local). `Make().X` stays `E0328`; no struct equality/ternary/cast.
- **Risk:** Wrong atomic rollback or independent SysV register accounting is easy to get subtly wrong. Mitigate with unit classifier/placement tests, C host ABI checks, and dedicated exhaustion tests in both directions.
- **Risk:** Staging temporaries can alias across nested calls or clobber Windows by-reference copies if placement happens during argument evaluation. Mitigate by evaluating all args left-to-right into distinct frame slots, then placing/copying in one final phase; test nested calls and side-effecting args.
- **Risk:** Aggregate return capture can clobber mixed return registers (`RAX` + `XMM0`) or hidden sret pointers, especially across `dropOwners` calls. Stage return memory first, use scratch `R11` for XMM transfers, restore/place after owner drops, and test both register-class and sret returns with buffer-owning callees.
- **Risk:** Frame sizing/probes can miss hidden sret slots or outgoing by-reference copies on Windows. Include all temporary/outgoing/hidden slots in `maxSlots_`/`maxOutgoing_`, and test a >4 KB nested struct with a call under Wine.
- **Risk:** Exact-width loads of odd-sized structs could overread past an object/page. Use byte-composed or exact-width access for 1/2/3/5/6/7-byte chunks; never read a full 8 bytes beyond `size`.
- **Risk:** C test portability issues (`long` is 32-bit on Windows, DLL search paths, plain symbol names). Use `stdint.h` types, `_Static_assert`, existing `LoadLibrary`/`dlopen` patterns, and explicit warning/fallback if MinGW/Wine are absent. Native Windows execution is not available in the current Linux environment; report Wine verification honestly.
- **Risk:** Existing compile-fail tests assert M1 rejection codes for now-valid syntax; the plan explicitly removes/repurposes them with replacement diagnostics so test suites do not silently weaken coverage.
- **Rollback/scope control:** Keep changes in `plans/` only for this document; implementation packages must not modify compiler code until the plan is accepted. No unrelated language features or performance rewrites are included.
