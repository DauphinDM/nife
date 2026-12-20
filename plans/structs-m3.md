# Structs M3: methods/`this` and C-like enums with `match`

## Goal

Extend the value-struct work from M1 and M2 without changing existing struct layout, copy, ownership, or calling-convention contracts:

- **M3.1 (methods and `this`):** instance methods declared inside a struct, explicit and implicit access to the receiver, read-only versus mutating receivers, method calls through lvalues and nested fields, method visibility, borrow checks, and method calls across functions, structs, and namespaces. Methods are internal Nife functions; they are not exported or callable from C.
- **M3.2 (C-like enums and `match`):** nominal enum declarations with fixed 32-bit discriminants, enum constants, equality, enum-typed values/parameters/fields, a statement-level `match` with variant patterns and an optional `else`, and compile-time exhaustiveness checking.
- **M3 deliverable is M3.1 plus M3.2, with M3.3 landed afterward.** Payload-carrying tagged unions, binding patterns, and match expressions were designed as the next staged sub-milestone ([`structs-m3.3.md`](structs-m3.3.md)) and are now implemented; see [Results (M3.3)](#results-m33). Match guards, methods on enums, and enum C ABI interop remain deferred.

No third-party dependency is added. Existing `impl` and `interface` declarations remain unsupported with `E0210`; existing struct semantics, `in`/`ref` borrow rules, buffer ownership, Linux/Windows ABI handling, and shared-library behavior remain intact.

## Findings and current anchors

### Frontend and syntax constraints

- `enum`, `impl`, `interface`, `this`, `mut`, and `match` are already lexer keywords (`src/frontend/token.h:25-33`, `src/frontend/lexer.cpp:68-83`). `=>` is already `TokenKind::Arrow`, and `=`/`:` exist. No lexer change is required for M3.
- `StructDef` currently contains only fields and layout metadata (`src/frontend/ast.h:145-155`), and `Function` has no owner or method marker (`ast.h:157-181`). `Program` contains structs and functions only (`ast.h:183-188`).
- The parser already recognizes a field followed by `(` inside a struct and currently rejects it as `E0210` while skipping its parameter/body (`src/frontend/parser.cpp:189-259`, especially `:207-250`). This is the natural attachment point for instance-method declarations; a top-level `impl` block is not required.
- `parseFunction` already parses `in`/`ref` parameter modes, block bodies, and `=>` expression bodies (`parser.cpp:261-309`). Method parsing should reuse those pieces.
- The parser currently treats any `identifier ('.' identifier)* '('` as a single qualified `Call` before postfix `.` handling (`parser.cpp:560-570`, `:485-510`, `:514-533`). That is sufficient for namespace-qualified free calls, constructors, and builtins, but it prevents distinguishing `p.GetX()` / `r.Min.GetX()` from `ns.Foo()` and blocks enum constants like `Color.Red` unless sema reinterprets strings. This needs one coherent postfix-call change, not an ad-hoc check for `this`.
- `this` currently emits `E0210` (`parser.cpp:555-559`). `enum`, `interface`, and `impl` are skipped at top level and in blocks (`parser.cpp:389-393`, `:623-626`).
- All named types are parsed as unresolved placeholder structs (`parseType` returns `Type::structType(-1, name)` at `parser.cpp:112-142`). Enum type names therefore need resolution in the same named-type pass as structs.
- Type equality and classification use `Kind`, `structId`, and `name` (`ast.h:13-46`); `isAggregate()` is true only for structs. There is no enum kind or enum declaration yet.
- Sema resolves struct fields and layout before function signatures (`src/frontend/sema.cpp:140-215`, `:267-304`). `resolveType` currently looks only in `structs_` (`:97-138`). Function signatures, locals, fields, and constructors all depend on this pass.
- Struct fields currently allow numeric/bool/str/nested structs and reject `void`/`buffer` (`sema.cpp:267-294`, `:140-215`). Enums need a scalar 4-byte field path here.
- Assignment/field/member checking walks lvalue roots through `Var`/`Member`, rejects immutable roots and rvalue member access (`sema.cpp:587-631`, `:715-773`), and `checkBorrow` accepts only a variable and checks mutability for `ref` (`:351-360`). Method receivers must follow these rules without changing existing explicit `ref p.X` rejection (`tests/compile_fail/struct_borrow_member.nife`, `E0361`).
- `checkCall` handles constructors and functions in one namespace/usings lookup (`sema.cpp:406-515`); constructor checking is positional (`:517-539`). Function bodies, locals, slot allocation, and return checking are in `checkFunction` (`:903-1008`). Entry-point selection and duplicate-function checks are in `analyze` (`:1010-1088`).
- M2b is landed in the base tree (`5ad2b22` sema numeric-struct allowlist, `e72398b` C interop harness and compile-fail coverage, `2d5bd78` memoized allowlist validation and mutating 16-byte C callee checks). M3 owns must preserve `checkNumericStruct*`, the M2b export/native diagnostics, `src/codegen/abi.h`, and the M2b tests.

### Codegen constraints

- `FunctionEmitter` allocates frame slots as `fn.localCount`, adds hidden sret slots, and emits prologue/probe/frame bytes from `maxSlots_` and `maxOutgoing_` (`src/codegen/codegen.cpp:23-66`). A method's hidden receiver is an ordinary first parameter in its `Function`, so it consumes one existing pointer/scalar slot and needs no new ABI mechanism.
- Scalar argument layout supports value/in/ref modes; pointer modes are coerced to `U64` (`codegen.cpp:94-171`). By-value aggregate calls already use a staged lowering with left-to-right argument evaluation and hidden sret handling (`:1775-1875`), and aggregate parameter setup copies into frame storage (`:1457-1528`).
- Aggregate values are already copied and addressed through `emitLvalueAddress` for `Var` and nested `Member` (`codegen.cpp:225-243`, `:245-267`, `:374-403`). A method desugared to a normal function with a hidden pointer receiver reuses this machinery.
- Calls are emitted from `e.symbol` / `Function::linkName` (`codegen.cpp:1653-1665`), and module reachability schedules call targets by name (`:3863-4050`). Methods must be present in the function lookup/scheduling set under collision-free internal names, but must not become entry points or exports.
- Inlining currently requires every parameter to be by-value and non-aggregate (`codegen.cpp:2946-2981`), so a hidden `in`/`ref` receiver already blocks inlining. An explicit `isMethod` exclusion is still required to make the rule independent of parameter encoding.
- Loop register allocation excludes aggregate and indirect variables (`codegen.cpp:405-437`). Method receivers are indirect and must remain excluded. `mayMutateState`, loop-effect scans, and mutation scans (`:695-890`) must remain conservative for method calls and must learn about `Match`.
- Struct construction and copying zero/initialize all bytes, including padding, and exact-width helpers cover 1–8-byte chunks (`codegen.cpp:245-372`). Adding enum fields must not perturb existing struct layout or copy behavior.
- The aggregate ABI classifier handles only `StructDef` fields and scalar sizes listed in `src/codegen/abi.h:113-180`. An enum-typed struct field must be classified as a 4-byte `INTEGER` scalar; C-like enums themselves are scalar values, not aggregates.

### Tests and docs

- Existing positive struct tests are `tests/cases/structs_*.nife` (nine files), with multi-file and ownership applications. `tests/run_tests.py` auto-discovers cases and compile-fail files and compiles both targets (`tests/README.md:34-42`).
- The current rejection tests `tests/compile_fail/struct_method.nife` and `struct_this.nife` expect `E0210`; `enum_unsupported.nife` expects `E0210`. Since M3 implements methods, `this` in methods, and C-like enums, those three must be repurposed or replaced with positive coverage and new negative cases. `impl_unsupported.nife` and `interface_unsupported.nife` must remain untouched and continue to expect `E0210`.
- Documentation currently claims methods/`this` and enums are rejected and describes only M1/M2 struct behavior (`lib/README.md:81-90`, `:271-320`; `tests/README.md:17-42`; `plans/language-completeness.md:7-22`).

## Scope and concrete language rules

### M3.1 methods and `this`

Methods are declared inside a struct next to fields. A member whose name is followed by `(` is a method; otherwise it is a field. This keeps declarations local to the type and leaves `impl` unsupported.

```nife
public struct Point {
    public i32 X;
    public i32 Y;

    public i32 Sum() => this.X + this.Y;        // read-only receiver
    public i32 SumImplicit() => X + Y;           // implicit receiver field access
    public mut void Shift(i32 dx) {
        this.X = this.X + dx;
        Y = Y + dx;
    }
    public mut Point Bump(Point other, i32 d) =>
        Point(X + other.X + d, Y + other.Y + d);
}
```

- **Declaration grammar:** optional `public|private` (default private), then optional `mut`, then return type, method name, explicit parameter list, and either a block body or `=> expression;`. `void` returns are allowed. There is no receiver parameter in the source signature. `export`, `extern`, `static`, and top-level method declarations are rejected; `impl` blocks remain `E0210`.
- **Receiver modes:** a normal method has an immutable receiver with internal mode `in`; a `mut` method has a mutable receiver with internal mode `ref`. Both are passed as a pointer, not copied. This matches existing `in`/`ref` struct semantics and has no observable copy difference because current structs have only non-owning fields. A mutating method may assign fields or the whole receiver; a read-only method may not.
- **Call receiver rules:** the receiver expression must be an lvalue rooted in a local, parameter, or `this` (`Var` or nested `Member` chain). Rvalues such as `Make().GetX()` are rejected; `Make().X` remains `E0328`. A `mut` method requires a mutable root (a `mut` local, a `ref` parameter, or `this` of a `mut` method); a read-only method works on immutable roots. Nested field receivers such as `r.Min.GetX()` work by taking the field address. Explicit `ref p.X`/`in p.X` call arguments keep their current `E0361` rejection; only implicit method receivers gain field-lvalue support.
- **Borrowing:** a mutating receiver borrows its root as `ref`; a read-only receiver borrows it as `in`. The receiver is recorded before explicit arguments so `p.Combine(ref p)` reports conflicting borrows, and no explicit argument may create an illegal alias with the receiver. The existing mode mismatch/borrow diagnostics remain in use.
- **`this` and implicit fields:** inside an instance method, `this` names the receiver and supports fields, whole-value use, passing to functions, and recursive method calls. A bare name that is not a local or parameter resolves to a field of the current struct (`X` means `this.X`, and field-rooted chains such as `Inner.X` or `Inner.GetX()` normalize through the implicit `this`). Locals/parameters shadow fields. `this` in a free function or outside a method is `E0401`. Bare implicit method calls (`Foo()` meaning `this.Foo()`) are not added; use `this.Foo()` or `p.Foo()`.
- **Visibility and identities:** methods have the same namespace visibility rule as fields: default private, public callable from other namespaces, private accessible within the declaring namespace. No overloading, static methods, traits, vtables, or method values exist. A method name may not collide with a field or another method in the same struct.
- **Lowering model:** parse a method into a `Function` marked `isMethod`, owned by its struct, with a hidden first parameter named `this` (type = owner struct, mode `In` or `Ref`) and an explicit-parameter list starting at index 1. Sema checks it as a function, resolves calls, and rewrites a valid method call into an ordinary `Call` whose first argument is the receiver address/value and whose `symbol` points at that internal function. The function's internal link name is mangled with a character that user identifiers cannot contain (for example `Namespace.Owner$Method`), so it cannot collide with a free function. Methods are excluded from entry-point selection, export names, duplicate free-function lookup, and inlining. This reuses existing `in`/`ref` pointer argument lowering, aggregate sret lowering, evaluation order, and reachability rather than adding another calling convention.
- **Evaluation order and ABI:** the receiver address is staged as the first argument, then explicit arguments are evaluated left-to-right exactly as for a free function whose first parameter is the receiver pointer. The hidden receiver shifts subsequent register/stack parameters normally; when a method returns a struct, the existing hidden sret pointer still takes precedence. This must be tested on System V Linux and Windows/Wine.
- **Methods inside shared libraries:** methods are ordinary internal functions and may be called by exported free functions, but they cannot themselves be marked `export` or `extern`. No new ELF/PE symbol form is introduced.

### M3.2 C-like enums and `match`

Start with payload-free, nominal enums. Payload variants, binding patterns, and match expressions required union layout, aggregate ABI rules, and binding local lifetimes; M3.2 deferred them to M3.3, which has since landed (see [Results (M3.3)](#results-m33)).

```nife
public enum Color { Red, Green = 5, Blue }
public enum ResultCode { Ok, Failed = -1 }

public i32 Classify(Color c) {
    match (c) {
        Color.Red => return 1;
        Color.Green, Color.Blue => {
            i32 n = 2;
            return n;
        }
        else => return 0;
    }
}
```

- **Declaration grammar:** `public|private? enum Name { Variant (, Variant)* ,? }`. Variants are identifiers. An optional `= integer-literal` (including a unary minus) sets an explicit i32 discriminant; otherwise values start at 0 and increment by 1. Empty enums, duplicate variant names, duplicate discriminant values, non-integer/overflowing values, and names that collide with a struct, function, builtin, or enum in the same type namespace are errors. Enums are nominal and distinct from `i32` and from each other.
- **Enum constants:** `Color.Red` (and qualified `Namespace.Color.Red` through a `using` or full name) is a compile-time value of type `Color`. No implicit integer/enum conversion, no casts, no arithmetic, no ordering, and no constructor call such as `Color(0)`. Same-type `==` and `!=` are allowed; ternary expressions of the same enum type remain valid scalar expressions. Access respects enum visibility and namespace/using ambiguity rules. A bare enum type name is not a value.
- **Representation and layout:** an enum value is a 32-bit integer tag/discriminant, size 4 and alignment 4, matching `i32` occupancy. A future payload enum keeps the tag at offset 0, so C-like values remain representation-compatible. As a struct field an enum is a 4-byte naturally aligned scalar; struct padding, zero initialization, copies, `in`/`ref` fields, and aggregate classification treat it like an integer scalar. Existing structs without enum fields have byte-identical layout and ABI.
- **C ABI:** C-like enums are Nife-only in M3.2. Export/extern parameters, returns, and struct fields containing enums remain rejected under existing boundary diagnostics (`E0391`, `E0393`, `E0385`) with a clear reason; they are not added to the numeric-only allowlist in this milestone.
- **Match syntax:** `match (scrutinee) { arms }` is a statement. Each arm is `Pattern (, Pattern)* => Statement` or `else => Statement`. A block body is written `=> { ... }`; a non-block body is a normal statement ending in `;`. `else` must be last and unique. There is no fallthrough; after an arm body runs, control leaves the match. `break`/`continue` inside an arm still target an enclosing `while` and drop arm-local owners as usual. A match statement does not create a loop. Empty arm patterns/arms are syntax errors.
- **Pattern rules:** a non-`else` pattern must be a compile-time variant constant of the scrutinee's enum type. Duplicate patterns and patterns after `else` are unreachable errors. Coverage is exhaustive: either an `else` is present or every variant of the scrutinee enum appears. Multiple patterns in one arm are allowed. No binding patterns, payload patterns, guards, or match expressions are added in M3.2.
- **Control flow:** each arm is checked in its own scope; arm-local buffers/owners drop at arm exit and on `return`/`break`/`continue`. `alwaysReturns` recognizes a match as returning only when coverage is exhaustive and every arm (including `else` when present) always returns. Match scrutinee type errors, non-variant patterns, duplicates, missing variants, and misplaced `else` get dedicated diagnostics.

### M3.3 design: payload enums, binding patterns, and match expressions (landed)

M3.3 was designed as the next staged sub-milestone so M3.2 did not block it; it has since landed (`b1eb11a`, `ec49501`, `33736ed`, `3842595`; see [Results (M3.3)](#results-m33) and [`structs-m3.3.md`](structs-m3.3.md)):

- Use the same `enum` syntax with payload variants: `Result { Ok(i32, str), Err(i32) }`. In M3.2, a parenthesized variant payload was rejected with `E0425` (not generic `E0210`) and `match` patterns such as `Result.Ok(x)` reported the same unsupported-payload diagnostic; M3.3 replaced that historical path, removed `E0425`, and reports `E0426` for invalid payload declarations/types.
- Runtime layout: tag `i32` at offset 0, payload union starting at the next offset aligned to the maximum payload field alignment, total size rounded to the maximum of 4 and payload alignment, padding zeroed. Payload field types follow struct field rules recursively (no buffer/owned fields yet); cyclic enum/struct payloads report `E0428` and overflow reports `E0427`. Payload enums are aggregates; to limit ABI risk, pass/return them internally as memory/sret/reference aggregates rather than splitting union payloads across registers. They remain rejected at the C ABI boundary.
- Construction uses `Enum.Variant(args...)`; match uses exhaustive `Enum.Variant(binding...)` patterns with immutable by-value bindings (borrow forms remain deferred and report `E0431`), unique single binding patterns per arm, `else`, and match expressions returning scalar/`str`/struct/payload-enum values. Methods on enums remain a separate follow-up, and match guards report `E0434`.

## Frontend design

### AST and parser

- Extend `Type` with an enum kind and `enumId`, updating equality, `typeName`, and the static constants; keep `isAggregate()` true only for structs so value-struct ABI paths are not accidentally reused for scalar enums. Add the enum kind to `is64Bit`/aggregate predicates only where the existing scalar rules require it (enum is 32-bit, non-aggregate).
- Add `EnumVariant` and `EnumDef` metadata (`name`, namespace/usings, visibility, source location, id, variants with i32 values), and `Program.enums`. Add `Function` method metadata (`isMethod`, declaration-time owner name, resolved owner id, `mutatesReceiver`) and extend `linkName()` to produce the collision-free internal method symbol.
- Extend `Expr` with `MethodCall` (receiver expression, method name, arguments) and `EnumValue` (enum id/variant/discriminant), or an equivalent representation that sema converts valid method calls to ordinary calls before codegen. Extend `Stmt` with `Match` and match-arm metadata; normal patterns can reuse expression nodes with `EnumValue` checking, with `else` represented explicitly.
- Parser changes:
  - Split struct-member parsing into field versus method after visibility/optional `mut`, parsing a shared parameter list and block/`=>` body; accumulate method `Function`s into the file's function list with owner metadata. Reject method modifiers that are not supported.
  - Replace the eager `identifier(.identifier)*(` special case with normal primary/postfix parsing: a direct `Name(...)` remains a call; `.Name(...)` becomes a `MethodCall`; `.Name` becomes a field/member access. Sema resolves pure qualified paths back into existing qualified function/constructor/builtin names so no existing call semantics are lost.
  - Parse `this` as a receiver expression (or a Var marked `this`) only legal inside methods; parse enum declarations with comma-separated variants and optional i32 `=` values; in M3.2, detect a payload variant `(` and emit the deferred-feature diagnostic (`E0425`, removed in M3.3).
  - Parse `match (expr) { ... }` in `parseStatement`, patterns as expressions quantified over by the parser until `,`/`=>`, `else` arms, and statement/block bodies. Keep `impl` and `interface` on the existing `E0210` path.
- Driver: add `file.enums` transfer alongside structs/functions in `src/driver/driver.cpp:243-244`. Methods already live in `Program.functions`, so no extra transfer path is needed for them.

### Sema namespaces, methods, and resolution

- Register enums alongside structs before layout/type resolution, detect duplicate type names/conflicts with functions and builtins, and resolve named type placeholders against enums as well as structs while preserving current namespace/usings ambiguity diagnostics. Resolve enum-typed fields before layout; enum layout is fixed at 4 bytes/alignment 4.
- In `resolveStructsAndLayout`, allow enum fields and compute them as 4/4 scalar slots; preserve current rejection of `void`, `buffer`, empty, and recursive struct layouts.
- Register methods after their owner structs are registered: map `(structId, methodName)` to function index, assign owner ids, require hidden receiver type ownership, and reject duplicate field/method names. Do not place methods in the free-function call table, entry-point selection, or export-name checks. Resolve method signatures with the owner namespace/usings and the existing visibility rules.
- Resolve `MethodCall`:
  - First probe whether the receiver path is a pure qualified name resolving to an existing free function, constructor, or builtin; if so, flatten to the existing `Call` behavior. This preserves `Console.WriteLine`, `Buffer.*`, `std.*`, `Namespace.Func`, and qualified constructors.
  - Otherwise resolve the receiver as an expression. Require an lvalue rooted in a local/parameter/`this` (including nested fields). Resolve the method on the receiver's struct type, checking existence, visibility, receiver mutability, and argument arity/modes with explicit arguments only.
  - Validate receiver and explicit argument borrows together, then rewrite the node into a normal `Call` whose `args` begin with the receiver and whose `symbol` names the internal method function. The receiver has synthetic mode `In` for read-only methods and `Ref` for `mut` methods. Evaluation order in codegen then matches the rewritten argument order.
  - Preserve existing explicit-call borrow diagnostics: extending implicit receiver lvalues does not change `checkBorrow` for user-written `in`/`ref` arguments, so `Bump(ref p.X)` remains `E0361`.
- Bind `this` as a local for method bodies through the hidden receiver parameter, and normalize implicit field-rooted expressions/assignment LHS to `this.<field>` before normal member checking. Locals/params shadow field names. Normal member checks continue to enforce field privacy and mutability; receiver assignment uses the method-specific diagnostic.
- Emit enum value nodes after checking that the base is an enum type and the variant exists/visible; reject bare enum types and calls. Update equality checking to allow same-enum `==`/`!=` only; leave arithmetic/cast/ordering diagnostics on their existing paths. Reject enum use at export/native boundaries explicitly, including return positions that previously only checked str/bool/struct.
- Check `match` scrutinee as an enum, verify each pattern is an `EnumValue` of that same enum, reject duplicates and patterns after `else`, compute coverage over all variants, check arm bodies in fresh scopes, and update `alwaysReturns` for exhaustive returning matches. In M3.2, unsupported payload patterns got the deferred diagnostic (`E0425`, removed in M3.3); M3.3 parses and checks binding patterns and match expressions with `E0429`–`E0434`.
- Add matching expression effects to loop/proof state: any method call is already a generic `Call` and therefore not a safe loop call; implicit fields normalize to `Member`, which is already conservative. `Match` must be traversed by loop-use counting and handled conservatively by loop-effect/mutation scans and `alwaysReturns`.

### Diagnostics

New codes use the unused `E04xx` range; existing diagnostics remain unchanged for unrelated behavior.

| Code | Condition |
| --- | --- |
| `E0401` | `this` used outside an instance method. |
| `E0402` | Duplicate method name or method colliding with a field in the same struct. |
| `E0403` | Unknown method on a struct receiver. |
| `E0404` | Private method accessed outside its namespace/type rules. |
| `E0405` | `mut` method called on an immutable receiver root. |
| `E0406` | Method receiver is not an lvalue rooted in a local, parameter, or `this` (for example a call result). |
| `E0407` | Assignment to a field or whole receiver in a non-`mut` method. |
| `E0408` | Invalid method declaration/modifier (for example `mut` on a field, or an unsupported method-only modifier). |
| `E0410` | Duplicate enum/type name or conflict with a struct, function, or builtin. |
| `E0411` | Duplicate enum variant name. |
| `E0412` | Unknown enum variant or non-member access on an enum. |
| `E0413` | Private enum accessed across namespaces. |
| `E0414` | Invalid enum declaration/discriminant (empty enum, non-i32/overflowing value, or duplicate discriminant value). |
| `E0416` | Enum type used as a value or called as a constructor. |
| `E0420` | `match` scrutinee is not an enum type. |
| `E0421` | Pattern is not a variant constant of the scrutinee enum. |
| `E0422` | Duplicate or unreachable pattern, or pattern after `else`. |
| `E0423` | Non-exhaustive `match` (missing variants without `else`). |
| `E0424` | `else` arm is duplicated or not last. |
| `E0425` | Removed in M3.3; historically used for payload enum variant/pattern syntax requested before M3.3 was implemented (M3.3 uses `E0426`–`E0434`). |

Existing codes remain responsible for arity (`E0331`), argument-mode mismatch (`E0360`), borrow failures (`E0361`/`E0362`/`E0363`), type mismatch (`E0310`), invalid operators/casts (`E0311`/`E0313`/`E0315`), missing returns (`E0340`), and C ABI allowlist failures (`E0385`/`E0391`/`E0393`).

## Codegen design without an IR

- **Methods:** because a valid method call is rewritten to a normal `Call` with the receiver as its first `in`/`ref` pointer argument, no new call lowering is needed. Add `isMethod` exclusions to entry-point selection, export collection, inlining, and any logic that treats a function name as a free function. Allow methods into the module's call-target map under their mangled link names so reachability schedules them. Do not change ELF/PE emitters. `this` and implicit fields are normalized by sema to ordinary `Var`/`Member` lvalue nodes, so `emitLvalueAddress`, aggregate copies, owner drops, and field loads/stores are reused.
- **Methods and loops/proofs:** the hidden receiver is indirect and is excluded from loop register placement by existing `countLoopUses` rules. Method calls are ordinary calls and trigger `invalidateForCall` / suspend loop proofs as existing calls do. `this` field access becomes `Member`, which already has conservative mutation/proof effects. Keep aggregate locals, by-value arguments, hidden sret slots, Windows by-ref temporaries, and frame probes unchanged.
- **Enums:** extend codegen type helpers with enum size 4/alignment 4 and 32-bit load/store behavior. `EnumValue` materializes its 32-bit discriminant in `RAX`; enum vars/fields use existing 32-bit slot/field paths. Enum `==`/`!=` lowers through the existing 32-bit integer comparison path or an explicit enum comparison branch, with no arithmetic/cast lowering. Struct fields of enum type are loaded/stored as 4-byte scalars by the existing `emitConstruct`/field helpers; zeroing and copy paths stay byte-based. Extend `abi.h` scalar size and System V field marking so enum fields contribute `INTEGER` to their eightbyte; Windows direct-size predicates continue to depend only on total struct size.
- **`match`:** add `Statement` lowering that evaluates the enum scrutinee once into a codegen-only temporary slot, then emits a compare/branch chain for each arm/pattern. Each arm body is emitted in its own `genScope` so owner drops and return/break/continue paths stay correct; arm execution jumps to a common end label with no fallthrough. If coverage is exhaustive without `else`, the comparisons cover every variant; an `else` is the default branch. Clear/join or conservatively clear proof state across arms; conservatively treat `Match` as a loop effect and include its scrutinee/arms in `countLoopUses`, mutation scans, and `stmtHasLoopEffect` so no bounds-proof or register-placement optimization can skip an arm.
- **ABI interactions:** C-like enum values are scalars, so scalar argument/return paths handle enum-typed parameters and returns. Structs containing enums remain aggregates and use M2 register/stack/sret rules unchanged except for the new 4-byte `INTEGER` field classification. No payload enum is emitted in M3.2; C ABI exports/externs continue to reject enum signatures and enum-containing structs. Existing runtime helpers remain unchanged.

## Work packages and dependency waves

Each wave has one writer per file. Packages in the same wave own disjoint files and may run concurrently; later waves start only after the previous wave is integrated and its focused checks pass.

### Wave 0 — prerequisite (complete)

M2b landed as the base for M3 at `2d5bd78` (`5ad2b22` sema allowlist, `e72398b` C interop harness/tests, `2d5bd78` review fixes). Wave 0 is complete: M3 owns must preserve `checkNumericStruct*`, the M2b export/native diagnostics, `src/codegen/abi.h`, and M2b tests.

### Wave 1 — M3.1 methods and `this` (complete)

Status: landed in `8d6d16f` (frontend), `8fc0158` (tests), `263fe05` (codegen fixes), and `f48edff` (test hardening); see [Results (M3.1)](#results-m31). `method_unit` passes, `run_tests.py` 340 passed on Linux and Windows/Wine, applications pass, and full integrated CTest 14/14 passed (849.76 s).

**WP-M1: Frontend methods/`this`** — specialist: `orchestra-implementer` (frontend).

Owned files: `src/frontend/ast.h`, `src/frontend/parser.h`, `src/frontend/parser.cpp`, `src/frontend/sema.h`, `src/frontend/sema.cpp`. Do not edit lexer, codegen, driver, tests, or docs.

- Implement method metadata, method-member parsing, hidden receiver parameters, postfix `MethodCall` parsing, `this` binding, implicit field normalization, method table/lookup, receiver mutability/borrow validation, method link names, and method exclusions from entry/export/free-function lookup.
- Keep `impl_unsupported.nife` and `interface_unsupported.nife` on `E0210`; do not change lexer keywords.
- Add method/this diagnostics and ensure `E0331`/`E0360` count explicit parameters (excluding the hidden receiver). Update `alwaysReturns` and body scopes as needed.
- Report exact files changed, diagnostics added, and any parser/sema edge cases not verified.

**WP-M2: Codegen methods** — specialist: `orchestra-implementer` (codegen).

Owned files: `src/codegen/codegen.cpp` only. Do not edit frontend, `abi.h`, tests, or docs.

- Audit and update method emission for entry-point/export selection, mangled call targets, reachability, and explicit inliner exclusion. Ensure hidden receiver pointer arguments use existing pointer paths and aggregate return lowering preserves sret and Windows by-ref behavior.
- Confirm `this`/implicit fields are already ordinary `Var`/`Member` after sema, and harden `countLoopUses`/proof/invalidation behavior for method calls without changing existing struct ABI or ownership lowering. Add code comments only where a non-obvious invariant is introduced.

**WP-M3: Methods tests** — specialist: `orchestra-implementer` (tests).

Owned files: new `tests/cases/structs_methods.nife`, new `tests/cases/structs_methods_abi.nife`, new `tests/apps/structs_methods_app.nife`, new `tests/unit/method_tests.cpp`, new `tests/compile_fail/method_*.nife`, repurposed `tests/compile_fail/struct_method.nife` and `struct_this.nife`, `tests/applications.py`, and `CMakeLists.txt` (register `method_unit`). Do not edit source or docs.

- Add positive coverage for block/`=>` methods, explicit and implicit fields, locals shadowing fields, `mut` methods and whole/field receiver mutation, read-only calls on immutable locals, methods through mutable/ref parameters, nested-field receivers, privacy/namespaces, method recursion, struct-by-value arguments/returns, `str` fields/copies, owner drops, and loop/proof interactions.
- Add ABI coverage for methods returning 16/24-byte structs, methods with mixed args, hidden receiver plus struct parameters, and Windows by-ref/sret paths; verify both targets.
- Repurpose `struct_method.nife` to a real method error (`E0402`) and `struct_this.nife` to `this` outside a method (`E0401`); add cases for all new method diagnostics and retain the existing `E0361` explicit-field-borrow test.
- Add a method unit test using the existing Lexer/Parser/Sema harness to assert method metadata, hidden receiver mode, link-name uniqueness, implicit field rewrite, and diagnostic codes.

### Wave 2 — M3.2 C-like enums and `match` (complete)

Status: landed in `6e34b39` (frontend), `dd4e621` (codegen/ABI), `e5f002d` (tests/oracle), and `a7dbfc7` (review fixes); see [Results (M3.2)](#results-m32). `enum_match_unit` passes, focused `enum`/`match`/`struct`/`method` filters, applications, and struct interop pass on Linux and Windows/Wine, and the full integrated CTest 15/15 passed (896.22 s).

**WP-E1: Frontend enums/`match`** — specialist: `orchestra-implementer` (frontend).

Owned files: `src/frontend/ast.h`, `src/frontend/parser.h`, `src/frontend/parser.cpp`, `src/frontend/sema.h`, `src/frontend/sema.cpp`, `src/driver/driver.cpp`. Do not edit lexer, codegen, `abi.h`, tests, or docs.

- Implement `EnumDef`/variants, enum type resolution and layout fields, enum constants/equality/C ABI rejection, match AST/parser/sema coverage checks, `alwaysReturns`, and the `Program.enums` driver transfer.
- Preserve Wave 1 method/this behavior and all M2b allowlist behavior. In M3.2, keep payload variants/patterns on the explicit deferred diagnostic (`E0425`, later removed in M3.3).
- Add all enum/match diagnostics and update proof-related traversals in sema as needed.

**WP-E2: Codegen enums/`match` and enum ABI** — specialist: `orchestra-implementer` (codegen).

Owned files: `src/codegen/codegen.cpp`, `src/codegen/abi.h`. Do not edit frontend, driver, tests, or docs.

- Add enum scalar size/load/store/constant/equality lowering, enum struct-field handling, and `match` statement lowering with single scrutinee evaluation, arm scopes, owner drops, and no fallthrough.
- Extend ABI scalar classification for enum fields as 4-byte `INTEGER` values; keep all existing struct classification, register rollback, sret, Windows by-ref, and frame/probe behavior intact. Keep enum signatures rejected at C ABI boundaries through frontend checks.
- Update `countLoopUses`, loop-effect/mutation scans, `mayMutateState`, `isLeaf`/`isPure`, and conditional/branch helpers for new scalar expression and match nodes. Do not add an IR or runtime dependency.

**WP-E3: Enums/`match` tests and ABI oracle** — specialist: `orchestra-implementer` (tests).

Owned files: new `tests/cases/enums_values.nife`, new `tests/cases/enums_match_abi.nife`, new `tests/apps/enums_app.nife`, new `tests/unit/enum_match_tests.cpp`, new `tests/compile_fail/enum_*.nife` and `match_*.nife`, repurposed/replaced `tests/compile_fail/enum_unsupported.nife` (payload-unsupported case), `tests/unit/struct_abi_tests.cpp` (extend enum-field classifier assertions), `tests/applications.py`, and `CMakeLists.txt` (register `enum_match_unit`). Do not edit source or docs.

- Add positive coverage for default/explicit/negative values, duplicate/variant errors, qualified and `using` references, equality/inequality, enum parameters/returns/ref fields, structs containing enum fields (layout, padding, copy, constructor, internal ABI), exhaustive and `else` matches, multi-pattern arms, nested matches, arms with returns/drops/buffers, match inside loops, and `alwaysReturns`.
- Add compile-fail coverage for every enum/match diagnostic and verify C ABI rejection of enum exports/externs and enum-containing structs. Replace `enum_unsupported.nife` with an explicit payload-unsupported negative rather than leaving an obsolete `E0210` test; M3.2 used `E0425` there (removed in M3.3, and the fixture now expects `E0426` for a `buffer` payload); leave `impl_unsupported.nife` and `interface_unsupported.nife` unchanged.
- Add enum/match unit assertions for enum sizes/values, field layout, System V integer classification and Windows direct-size behavior of enum-containing structs, resolution ambiguity/privacy, coverage logic, and `alwaysReturns`. Run both Linux and Windows/Wine test targets.

### Wave 3 — documentation

**WP-D1: M3 documentation** — specialist: `orchestra-scribe`.

Owned files: `README.md`, `lib/README.md`, `tests/README.md`, `src/README.md`, `plans/language-completeness.md`, `plans/rust-parity.md` (only if its limit list needs updating), `plans/README.md`. Do not edit source, tests, or `plans/structs-m3.md`.

- Document the exact method syntax/receiver mutability/implicit-field rules, enum declaration/value rules, match grammar/exhaustiveness/no-fallthrough behavior, diagnostics, and M3.2 remaining limits (`impl`/interfaces/traits, static/overloaded methods, payload enums, enum C ABI, match expressions/bindings); M3.3 later delivered payload enums, binding patterns, and match expressions, while guards and methods on enums remain deferred.
- Update test/CTest tables and commands with the new unit targets, case grouping, compile-fail counts, and observed Linux/Windows results.
- Update roadmap/status entries only to the extent proven by the integrated test run; do not claim payload enums or native Windows execution where only Wine was tested.

### Wave 4 — integrated review and verification

**WP-R1: Integrated review** — specialist: `orchestra-reviewer`, no file ownership.

Review the full M3 diff for receiver mutability/borrow holes, implicit-field shadowing, method link-name/entry-point/export leaks, enum nominal typing and layout/ABI mistakes, match exhaustiveness/fallthrough/owner-drop bugs, proof/inliner regressions, M2b allowlist regressions, and test gaps. Findings go back to the owning package; no source edits by this role.

**WP-V1: Final verification** — specialist: `orchestra-verifier`, no file ownership.

Run the commands below on the integrated tree, require Windows/Wine where requested, and report exact results and any skipped-tool reason. Do not edit source files.

## Verification commands

Run from `/home/snobbledev/src/nife` after each wave as applicable:

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
ctest --test-dir build -R 'struct_layout|struct_abi_unit|method_unit|enum_match_unit' --output-on-failure
python3 tests/run_tests.py --nifec build/nifec --filter method --require-windows
python3 tests/run_tests.py --nifec build/nifec --filter enum --require-windows
python3 tests/run_tests.py --nifec build/nifec --filter match --require-windows
python3 tests/run_tests.py --nifec build/nifec --filter struct --require-windows
python3 tests/run_tests.py --nifec build/nifec --require-windows
python3 tests/applications.py --nifec build/nifec --require-windows
ctest --test-dir build --output-on-failure
```

M2b is landed, so also rerun its interop/shared suites, including `python3 tests/struct_abi.py --nifec build/nifec --require-windows` and `ctest --test-dir build -R 'struct_interop|engine|shared_emitters|elf_imports|pe_imports' --output-on-failure`, to prove M3 did not regress M2b. If a unit target is not yet registered in a wave, run the wave's focused target or the corresponding `run_tests.py --filter` instead; do not report a target as passed before it exists.

## Acceptance criteria

1. Methods declared inside structs support block and expression bodies, explicit `this` and implicit field access, read-only and `mut` receivers, nested-field lvalue receivers, `public`/`private` visibility, recursion, struct/enum/scalar/buffer parameters and returns under existing mode/ownership rules, and correct receiver mutability/borrow diagnostics. Rvalue receivers remain rejected.
2. Method calls lower through ordinary internal functions with a hidden pointer receiver, preserve left-to-right evaluation and existing SysV/Windows aggregate ABI behavior (including sret and Windows by-reference parameters), do not become entry points/exports, do not inline, and keep loop proofs/owner drops intact.
3. C-like enums are nominal 32-bit values with comma-separated variants, optional explicit i32 discriminants, deterministic 4-byte/alignment-4 layout, struct-field support, same-type equality, namespace/usings visibility, and explicit rejection at the C ABI boundary. Existing struct layout/ABI is byte-for-byte unchanged when no enum fields are present.
4. `match` works as an exhaustive statement over enum variants with multiple patterns per arm, optional `else`, no fallthrough, arm-local scopes/owner drops, and `alwaysReturns` behavior. Duplicate/unreachable/non-exhaustive/misplaced patterns and payload syntax produce exact diagnostics.
5. `E0210` remains for `impl` and `interface`; `struct_method.nife`, `struct_this.nife`, and `enum_unsupported.nife` are replaced/repurposed so no obsolete rejection test claims a now-supported C-like feature is unsupported.
6. All new positive cases and apps run on Linux and Windows/Wine; every compile-fail case returns its expected diagnostic on both targets; method/enum unit tests and existing struct layout/ABI tests pass; full `run_tests.py`, applications, and integrated CTest pass; documentation matches verified behavior.
7. No third-party compiler/runtime dependency is added; no new ELF/PE formats or relocations are introduced; at M3.2 completion payload enums/bindings, match expressions, static/overloaded methods, traits/impl, and enum C interop remained documented as future work (M3.3 later delivered payload enums, binding patterns, and match expressions; guards, methods on enums, and enum C interop remain deferred).

## Results (M3.1)

M3.1 methods and `this` landed (M3.2 followed; see [Results (M3.2)](#results-m32)):

- `8d6d16f`: frontend parses instance methods inside structs next to fields (optional `public`/`private`, optional `mut`, block or `=>` body), adds method metadata plus a hidden first `this` parameter (`Mode::In` read-only, `Mode::Ref` mutable), resolves postfix `MethodCall` nodes on lvalue receivers rooted in a local/parameter/`this` (including nested fields), binds `this`, normalizes implicit fields to `this.<field>` with locals/parameters shadowing, checks visibility/mutability/borrows, emits `E0401`–`E0408` plus existing arity/mode/borrow diagnostics, and uses internal link names `Namespace.Owner$Method`. Methods are excluded from the free-function table, entry `Main`, exports, and shared symbols; recursion, mutual calls, by-value struct args/returns, `str` fields, ownership, and buffers work; explicit `ref p.X`/`in p.X` remains `E0361`.
- `8fc0158`: tests add CTest `method_unit` (`tests/unit/method_tests.cpp`; 14 CTests total), positive `structs_methods.nife`/`structs_methods_abi.nife` (8/12/16/24-byte returns, hidden receiver plus struct/float args, Windows by-reference/sret), app `structs_methods_app.nife` with bounds modes, generated multi-file/privacy and shared export-to-method client coverage in `applications.py`, repurposed `struct_method.nife` (`E0402`) and `struct_this.nife` (`E0401`), and 18 `method_*` compile-fail cases.
- `263fe05`: codegen excludes methods from the `Main` entry point/export/inliner, throws on an unlowered `MethodCall`, silences switch warnings, and adds a regression for a method named `Main`.
- `f48edff`: test hardening uses a unique failure code off 42 and asserts against the actual ELF `.dynsym` and PE export table that only `MethodApi` is exported.
- Review fixes landed: the failure-code 42 collision and the export-table assertion described above.
- Verification: `method_unit` passes; `run_tests.py` 340 passed Linux + Windows/Wine (`--filter method` 56, `--filter struct` 146); `applications.py` passes Linux + Wine. Full integrated CTest 14/14 passed (849.76 s).
- Remaining after M3.1: M3.2 C-like enums and `match` subsequently landed (see Results (M3.2) below), followed by M3.3 payload enums/bindings/match expressions (see Results (M3.3)); struct equality/ternary/casts and rvalue member access remain unsupported; generics/interfaces/classes remain roadmap items.

## Results (M3.2)

M3.2 C-like enums and statement `match` landed; payload enums, binding patterns, and match expressions subsequently landed in M3.3 (see [Results (M3.3)](#results-m33)).

- `6e34b39`: frontend adds C-like enum declarations and constants (`EnumDef`/`EnumVariant`, `Type::Kind::Enum` as a 4-byte scalar, `Program.enums`, `Expr::Kind::EnumValue`, `Stmt::Kind::Match`/`MatchArm`). `public|private? enum Name { Variant (, Variant)*,? }` variants accept an optional explicit `[-]i32` discriminant (default increments from 0); empty/duplicate/overlapping/non-integer/overflowing declarations report `E0410`–`E0414`. `Color.Red` plus qualified and `using` references respect visibility and ambiguity (`E0412`/`E0413`/`E0332`); values are nominal with same-type `==`/`!=` and ternary only (no ordering/arithmetic/casts/constructors; `E0416`), and a bare enum type is not a value. Statement `match (expr) { variant => stmt, multi-pattern, => block, else => ... }` checks enum scrutinee, variant patterns, duplicate and post-`else` patterns, exhaustiveness without `else` or a unique last `else`, arm scopes, and `alwaysReturns` (`E0420`–`E0424`; historically, M3.2 payload variants/patterns reported the deferred `E0425`, removed in M3.3). Enum-typed locals, parameters, returns, struct fields, and `in`/`ref` enum values work across methods, namespaces, and usings; enum signatures and enum-containing structs are rejected at the C ABI boundary (`E0385`/`E0391`/`E0393`), and `impl`/`interface` remain `E0210`.
- `dd4e621`: codegen/ABI lowers enums as 4-byte 32-bit scalars (`EnumValue` leaf; enum `==`/`!=` use 32-bit comparisons) and classifies enum struct fields as 4-byte `INTEGER` in `src/codegen/abi.h` (System V marking and Windows total-size predicates) without changing existing struct classification. `match` evaluates its single scrutinee once into a temporary slot, dispatches arms without fallthrough, emits each arm in its own `genScope` so owner drops and `return`/`break`/`continue` stay correct, conservatively clears/joins `FlowState`, and is covered by loop-use, effect, and mutation scans. No IR or runtime dependency is added.
- `e5f002d`: tests add CTest `enum_match_unit` (`tests/unit/enum_match_tests.cpp`; 15 CTests total), positive cases `enums_values.nife` and `enums_match_abi.nife` (enum-only/padded/16/24-byte and mixed enum+float ABI, returns from match arms, method interactions), app `enums_app.nife` with four bounds fallback ops (`bounds-read`, `bounds-write`, `bounds-match`, `bounds-loop`; status `101` and exact stderr), generated multi-file privacy/usings/E0413 rejection coverage in `applications.py`, repurposed `enum_unsupported.nife` for the then-deferred payload diagnostic (`E0425`, removed in M3.3; the fixture now expects `E0426`), and 34 `enum_*`/`match_*` compile-fail files (25 `enum_*` plus 9 `match_*`). `struct_abi_tests.cpp` extends the classifier matrix for enum fields; `enum_match_tests.cpp` covers metadata, AST shape, diagnostics, and multi-file lookup.
- `a7dbfc7`: review fixes unify lookup: `lookupCall` now includes enums with current-namespace shadowing and cross-kind ambiguity `E0332`, and `lookupEnumName` shares the enum/struct/function/builtin namespace with ambiguity handling; test failure codes were made unique.
- Verification: the five unit targets (`binary_emitters`, `struct_layout`, `struct_abi_unit`, `method_unit`, `enum_match_unit`) pass 5/5; focused `run_tests.py --filter` counts are 70 enum, 40 match, 158 struct, and 58 method (after the Pass 72 register cases), and the full `run_tests.py` passed 414 checks in the E3 worktree before those two cases were added; `applications.py` passes Linux and Wine; `struct_abi.py` prints `struct_abi: PASS (linux and windows)`. The full integrated CTest 15/15 passed (896.22 s).
- Remaining after M3.2: payload enums/bindings, match expressions, match guards, methods on enums, and enum values across the C ABI. M3.3 later delivered payload enums, binding patterns, and match expressions; match guards (`E0434`), methods on enums, and enum values across the C ABI remain unsupported; struct equality/ternary/casts and rvalue member access remain rejected; generics/interfaces/classes remain roadmap items.

## Results (M3.3)

M3.3 payload enums, binding patterns, and match expressions landed (plan: [`structs-m3.3.md`](structs-m3.3.md)).

- `b1eb11a`: frontend adds `Type::Kind::PayloadEnum` plus enum payload/layout metadata (`hasPayload`, `payloadOffset`, `payloadAlign`, `payloadSize`, per-variant `payloadTypes`/`payloadOffsets`), shared struct/enum recursive layout with cycle (`E0428`; struct-only cycles remain `E0317`) and overflow (`E0427`) diagnostics, payload field validation (`E0426` for empty lists, `void`, `buffer`, and other disallowed fields), positional payload-variant construction (`Expr::Kind::EnumConstruct`) with by-value arguments and zeroed unit variants, `Pattern`/`PatternBinding` and `MatchExprArm` AST nodes, immutable by-value bindings with arm scoping/shadowing (`E0429`–`E0431`), match expressions returning scalar/`str`/struct/payload-enum values with nested matches and single scrutinee evaluation (`E0432`/`E0433`), deferred guards (`E0434`), payload-enum equality/ordering/casts/ternary/member rejections, and C ABI rejection; `E0425` is removed.
- `ec49501`: codegen/ABI lowers payload-enum aggregate construction with zeroed temporaries, an `i32` tag at offset 0, and scalar/aggregate payload field copies; statement and expression matches stage scalar or aggregate scrutinees once, extract binding payload fields into immutable arm slots, allocate scalar/aggregate match-expression result temporaries, preserve arm scopes/drops and proof conservatism, and keep nested matches working. `abi.h` classifies payload enums and structs containing them as memory-class (System V `MEMORY`/stack/sret; Windows non-direct by-reference/sret even at otherwise direct 8-byte sizes), and `needsHiddenSret` consumes the classifier; payload-free enum layout and ABI are unchanged.
- `33736ed`: tests add `payload_enum_unit` (`tests/unit/payload_enum_tests.cpp`; default CTest now registers 16 targets: nine C++ unit targets and seven Python-driven targets), positive `payload_enums.nife`/`payload_enums_abi.nife`, app `payload_enums_app.nife` with five bounds fallback ops (`bounds-bind`, `bounds-expr`, `bounds-loop`, `bounds-method`, `bounds-loop-method`; status `101` and exact stderr), generated multi-file payload usings/privacy/E0413 rejection coverage in `applications.py`, 52 new compile-fail files, and repurposed `enum_unsupported.nife` (`E0426` buffer payload) and `match_payload_pattern.nife` (`E0429` binding arity; `match_nonvariant_pattern.nife` stays `E0421`) for 86 `enum_*`/`match_*` compile-fail cases (66 `enum_*` plus 20 `match_*`). `enum_match_tests.cpp` moves to `Pattern` AST helpers; `struct_abi_tests.cpp` adds payload-enum and containing-struct layout/memory/non-direct assertions.
- `3842595`: removes the transitional `Pattern` expression adapter from the frontend AST.
- Verification: full `python3 tests/run_tests.py --nifec build/nifec --require-windows` passed 528 checks with 0 failures and `windows_runtime=yes`; `tests/applications.py --nifec build/nifec --require-windows` passes Linux and Windows/Wine including `payload_enums_app` normal and five bounds ops plus generated multi-file payload privacy/usings/E0413 checks; `tests/struct_abi.py --nifec build/nifec --require-windows` prints `struct_abi: PASS (linux and windows)`; all nine C++ unit targets pass (`binary_emitters`, `elf_imports`, `pe_imports`, `shared_emitters`, `struct_layout`, `struct_abi_unit`, `method_unit`, `enum_match_unit`, `payload_enum_unit`). Windows runtime verification used Wine on Linux, not native Windows.
- Remaining: match guards (`E0434`), wildcard/nested/typed/modified binding forms (`E0431`), methods on enums, payload-enum equality/ordering/casts/ternary, and enum values across the C ABI remain unsupported; struct equality/ternary/casts and rvalue member access remain rejected; built-in/generic `Option`/`Result`, generics, interfaces, and classes remain roadmap items.

## Assumptions and risks

- **Assumption (scheduling):** M2b is landed as the base (`5ad2b22`, `e72398b`, `2d5bd78`), so the M3 waves preserve its sema allowlist, aggregate ABI, diagnostics, and interop tests rather than waiting on an external prerequisite.
- **Assumption (receiver ABI):** read-only methods use an `in` pointer receiver and `mut` methods use a `ref` pointer receiver; no by-value receiver copy is added. This preserves current non-owning struct semantics and avoids a second receiver ABI. Revisit if structs gain owned fields/destructors.
- **Assumption (receiver lvalues):** implicit method receivers may be nested field lvalues but not rvalues; explicit `in`/`ref` field borrows remain rejected. This preserves `E0328`/`E0361` tests while enabling common `r.Min.Get()` calls.
- **Assumption (enum ABI):** C-like enums are fixed i32 tags and are not added to the C ABI allowlist in M3. Payload enums, when implemented, are memory/sret/reference aggregates internally; this deliberately avoids defining a C union ABI until it can be tested separately.
- **Risk (parser qualification regression):** changing qualified call parsing can break `Console.*`, `Buffer.*`, `Args.*`, `std.*`, namespace functions, or qualified constructors. Mitigate with full existing `run_tests.py` and targeted parser tests that assert flattening to the same `Call` names before method/enum resolution.
- **Risk (implicit receiver ambiguity):** bare field names can collide with locals/parameters or shadow types; assignment normalization must not bypass mutability/borrow checks. Mitigate with local-first shadowing tests, explicit `this` tests, assignment/borrow compile-fail cases, and `alwaysReturns`/scope tests.
- **Risk (link names and reachability):** methods in `Program.functions` can accidentally affect `Main` selection, export duplicate checks, or scheduling. Mitigate by centralizing method identity in `Function`, filtering all entry/export checks, and testing a shared library whose exported function calls a method.
- **Risk (match control flow/ownership):** arms can drop buffers, return, break/continue loops, or mutate locals; a missing join/drop path can leak or use stale proof state. Mitigate with arm-local `genScope`, conservative proof invalidation/loop effects, ownership apps, and nested match/loop tests.
- **Risk (enum ABI hole):** forgetting enum fields in `abi.h` or codegen scalar-size switches can misclassify structs and silently corrupt calls. Mitigate with unit classifier assertions for enum-only, mixed numeric/enum, padded, 16-byte, and 17+-byte structs plus Linux/Wine call-return tests.
