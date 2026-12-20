# Structs M3.3: payload enums, binding patterns, and match expressions

## Goal

Implement the next language milestone after M3.2 in `plans/structs-m3.md:108-115` without changing M3.2 payload-free enum behavior, existing struct layout/copy semantics, or the numeric-only C ABI contract:

- `enum` variants may carry a parenthesized, positional tuple of payload field types: `enum Result { Ok(i32, str), Err(i32), None }`.
- A payload-free enum remains an M3.2 4-byte scalar. An enum with at least one payload variant is an aggregate with a 4-byte `i32` tag at offset 0, a naturally aligned payload union, and zeroed padding.
- Payload variants are constructed positionally with `Enum.Variant(args...)`; unit variants remain values (`Enum.Variant`). A payload enum unit variant evaluates to an aggregate whose payload bytes are zero.
- Statement `match` patterns gain by-value binding patterns: `Enum.Variant(binding, ...)`. Bindings are immutable locals that copy payload fields into the arm scope. Existing unit-variant patterns, comma-separated multi-pattern arms, `else`, exhaustive checking, arm scopes/drops, and `alwaysReturns` remain.
- `match` becomes usable as an expression: `let x = match (r) { Result.Ok(v) => v, else => 0 };`. All arms must produce one common non-`void`, non-`buffer` value type; coverage is exhaustive; arm bodies are expressions, not statement blocks, so `return`, `break`, and `continue` cannot occur inside a match expression arm.
- Payload enums cross internal function/method boundaries as memory-class aggregates only: System V memory/stack/sret and Windows by-reference/sret. Any struct containing a payload enum is conservative in the same way. Payload enums remain rejected at the C ABI boundary, methods on enums remain deferred, and payload-enum equality, ordering, casts, and ternary remain rejected.
- Match guards are deferred in this milestone and receive an explicit diagnostic; the plan records the conservative binding/arm and ABI rules below as assumptions so the work is implementable without further clarification.

## Findings and current anchors

### Frontend

- `Type` has only `Struct` and scalar `Enum` kinds (`src/frontend/ast.h:13-55`), with `isAggregate()` true only for structs (`ast.h:49`) and `isEnum()` true for scalar enums (`ast.h:50`). `Expr` has `EnumValue`, `MethodCall`, `Member`, and `Call` but no aggregate constructor or expression-level match (`ast.h:102-126`). `MatchArm::patterns` is a vector of `Expr` (`ast.h:128-134`), and `EnumVariant`/`EnumDef` contain only names, discriminants, and identifiers (`ast.h:181-196`). `Program.enums` is already transferred by the driver (`src/driver/driver.cpp:243-245`), so no driver edit is planned.
- `parseType` parses named types as unresolved `Type::structType(-1, name)` placeholders (`src/frontend/parser.cpp:112-142`). `parseEnum` currently skips a parenthesized payload with `E0425` (`parser.cpp:189-264`, especially `:211-225`); it already parses optional `= [-]i32` discriminants. `parseMatch` parses patterns as expressions until `,`/`=>`, with `else` and statement bodies (`parser.cpp:451-488`). `parseStatement` dispatches `match` only as a statement (`parser.cpp:490-570`), and `parsePrimary` has no `match` expression path (`parser.cpp:728-782`). Expression postfix parsing turns `Enum.Variant(args...)` into `MethodCall` with a member-path receiver (`parser.cpp:653-700`), which sema currently uses to recognize enum construction paths.
- `Sema::resolveType` resolves named struct/enum placeholders and returns scalar `Type::enumType` (`src/frontend/sema.cpp:111-174`). It starts with `if (!type.isAggregate()) return type;`, which must be audited once a payload enum is aggregate. Struct layout is recursive over structs only (`computeLayout`, `sema.cpp:176-252`); enum validation checks names/discriminants only (`validateEnums`, `sema.cpp:537-571`); both enums and structs need a shared recursive layout pass for cross-cycle rejection.
- `checkNumericStructFields` and `checkNumericStruct` reject any `isEnum()` field/type at the C ABI boundary (`sema.cpp:254-316`). Export/extern parameter and return checks reject enums with `E0391`/`E0393`/`E0385` (`sema.cpp:1610-1733`). These rules must remain true for payload enums and structs containing them.
- Enum constant resolution and construction special-casing live in `lookupEnumValueExpr`, `applyEnumValue`, `lookupCall`, `checkCall`, and `checkMethodCall` (`sema.cpp:448-535`, `:673-848`, `:875-1037`). `checkMethodCall` currently emits `E0425` for any enum-qualified call (`sema.cpp:894-901`). Statement match checking is `checkMatch` (`sema.cpp:1393-1498`), with arm scopes and `alwaysReturns` in `checkStmt`/`alwaysReturns` (`sema.cpp:1500-1608`). Local/parameter frame slot counts for aggregate values are computed from `StructDef::size` (`sema.cpp:1523-1531`, `:1713-1718`) and must also cover payload-enum layout.

### Codegen and ABI

- `FunctionEmitter` sizes locals with `sizeOf` (`src/codegen/codegen.cpp:196-215`), computes aggregate base slots with `structBaseDisp` (`:187-190`), and uses `isAggregate()` throughout aggregate construction/copy/call/return paths (`:335-405`, `:1519-1599`, `:1803-2033`, `:4897-5023`). Existing frame/temp management assumes `genExpr` restores `nextSlot_` to its entry value; aggregate values are instead produced by `emitStructValue` and copied before the caller restores `nextSlot_`. Payload enums must follow that contract strictly.
- `emitConstruct` zeroes the complete object and stores fields at computed offsets (`codegen.cpp:335-374`); aggregate fields are copied with `emitStructValue`/`emitCopyBytes` (`:376-405`). `emitCopyBytes`, `emitZeroBytes`, and exact-width helpers already preserve whole-object padding (`:247-333`). `emitAggregateCall` stages aggregate arguments and results, handles hidden sret and Windows by-reference temporaries, and calls `emitCallInstruction` (`:1933-2033`). `needsHiddenSret` currently checks Windows direct size from `windowsDirectAggregateSize(sizeOf(type))` (`:174-180`); that must change to consume the new classifier so payload-enum-containing structs are not misclassified.
- Aggregate arguments are classified through `abi.h`: System V field marking and chunk counts (`src/codegen/abi.h:113-193`), SysV aggregate classification (`:197-238`), and Windows direct-size classification (`:240-268`). `markSysVFields` currently understands only struct nesting and scalar fields; it will treat payload-enum fields as unsupported/MEMORY. Windows currently classifies solely by total size, which would wrongly pass an 8-byte struct containing a payload enum directly.
- Loop register placement, effect checks, mutation scans, and inlining use expression/statenode switches (`codegen.cpp:407-438`, `:741-905`, `:1612-1705`, `:2100-2150`, `:3207-3269`, `:3454-3465`). New `EnumConstruct` and `Match` expression nodes need conservative traversal; pattern binding slots must be excluded from register placement and proof state. Statement `match` lowering is at `codegen.cpp:5213-5256`: it evaluates the scrutinee once into a slot, compares scalar discriminants, scopes each arm with `genScope`, and clears proof state. Payload enums require aggregate scrutinee staging and binding extraction copies; match expressions add a result temp.

### Tests and documentation

- Existing positive enum coverage is `tests/cases/enums_values.nife` and `tests/cases/enums_match_abi.nife` (M3.2 scalar enums, fields, methods, statement matches, and enum-field ABI). `tests/unit/enum_match_tests.cpp` asserts enum metadata, match AST shape, diagnostics, and multi-file lookup; its pattern helpers expect `Expr` patterns (`enum_match_tests.cpp:480-500`) and its deferred payload diagnostics expect `E0425` (`:800-807`). `tests/unit/struct_abi_tests.cpp` has an enum-field classifier matrix (`:296-365`) and cycle/depth checks (`:580-640`) that must retain scalar-enum behavior while adding payload-enum checks.
- `tests/compile_fail/enum_unsupported.nife` and `tests/compile_fail/match_payload_pattern.nife` currently expect `E0425` for syntax that becomes valid in M3.3; they must be repurposed rather than left stale. Existing `enum_*`/`match_*` negative cases must keep their current codes (for example `match_nonvariant_pattern.nife` stays `E0421`).
- Documentation still describes payload enums/bindings as deferred and `E0425` as active: `lib/README.md:90`, `src/README.md:32` and `:61`, `tests/README.md:17-28`, `:40`, `:44`, `:50`, `README.md:269`, `:289`, `:295-297`, `plans/language-completeness.md:9` and `:18`, `plans/rust-parity.md:9` and `:50`, and `plans/README.md:19`.

## Scope and concrete language rules

### Payload enum declarations and construction

1. **Declaration grammar.** Extend an enum variant to:
   `Variant '(' Type (',' Type)* ')' ( '=' '-'? IntegerLiteral )?`
   or existing payload-free `Variant ('=' '-'? IntegerLiteral)?`. Payload types use the existing type parser and struct field type rules. An empty payload list `Variant()` is invalid (`E0426`). Explicit discriminants remain optional and are parsed after the payload list; defaults still increment by 1 from the previous variant. Duplicate variant names, duplicate discriminants, non-i32/overflowing discriminants, empty enums, and enum name conflicts keep `E0411`/`E0414`/`E0410`.
2. **Allowed payload field types.** By value: all numeric types (`i32`, `u32`, `i64`, `u64`, `f32`, `f64`), `bool`, `str`, payload-free enums, structs (including structs containing scalar enums and payload enums provided layout is acyclic), and other payload enums. `void` and `buffer` are rejected with `E0426`; unknown named types continue to report `E0205`; there are no array types in the grammar. Payload fields are non-owning and inline; no heap indirection is introduced.
3. **Nominal types.** An enum with no payload variants keeps M3.2 `Type::Kind::Enum` behavior (4-byte scalar, equality/inequality, scalar ternaries, struct field as 4-byte `INTEGER`). An enum with at least one payload variant is a distinct aggregate type (`Type::Kind::PayloadEnum` in the proposed design) with nominal identity; it is not implicitly convertible to or from another enum or integer.
4. **Construction.** `Enum.Variant(args...)` constructs a payload variant positionally by value. Argument count must equal the payload field count (`E0429`), each argument is checked against the corresponding payload field type (`E0310`), and `in`/`ref` argument modifiers are rejected with existing `E0360` because payload construction is by value. `Enum.Variant` without parentheses is only valid for a unit variant; a payload variant used without arguments is `E0429`. Calling a unit variant with parentheses (`Enum.Unit()`) is `E0429`. A direct call to the enum type itself (`Enum(0)`) remains `E0416`. For a payload enum, a unit variant value is represented as an aggregate value with zeroed payload bytes and its tag at offset 0.
5. **Unsupported payload-enum operations.** Same-type `==`/`!=` on payload enums is rejected with `E0313`; ordering/arithmetic with `E0311`; casts with `E0315`; ternary with `E0337` (it is an aggregate). Fields/methods on enum values remain rejected with `E0412` (methods on enums are deferred). Passing/returning payload enums to/from internal functions and methods is allowed; C ABI export/extern signatures and structs containing them remain rejected with `E0391`/`E0393`/`E0385`.

### Runtime layout and cycle rules

- A payload-free enum keeps `size = 4`, `align = 4`, and its existing representation.
- For a payload enum, compute layout in these exact steps:
  1. Tag: `i32` at offset `0`, size 4, alignment 4.
  2. For each variant, lay its payload fields out relative to the start of the payload union (`offset` starts at 0), aligning each field to its natural alignment: `bool` 1/1; `i32`/`u32`/`f32`/scalar enum 4/4; `i64`/`u64`/`f64`/`str` 8/8; struct or nested payload enum uses its computed `size`/`align`. Record each field's relative offset in `EnumVariant::payloadOffsets`.
  3. `payloadAlign` is the maximum alignment among all payload fields of all variants (at least 1). `payloadOffset = alignUp(4, payloadAlign)`. `unionEnd` is the maximum relative end offset across all variants (0 for a unit variant).
  4. `align = max(4, payloadAlign)`. `size = alignUp(payloadOffset + unionEnd, align)`. All bytes not occupied by the tag or a selected variant's payload are padding and must be zero when a value is created.
- Examples used by unit tests:
  - `Result { Ok(i32, str), Err(i32) }`: `payloadAlign = 8`, `payloadOffset = 8`; `Ok` fields at 8 and 16, `Err` at 8; `unionEnd = 16`; `size = 24`, `align = 8`.
  - `Small { A(bool), B(i32) }`: `payloadAlign = 4`, `payloadOffset = 4`; payload end 4; `size = 8`, `align = 4`.
  - `Wide { A(i64), B(f32, bool) }`: `payloadAlign = 8`, `payloadOffset = 8`; `unionEnd = 8`; `size = 16`, `align = 8`.
  - `Single { A(f32) }`: `payloadAlign = 4`, `payloadOffset = 4`, `size = 8`, `align = 4`.
  - A payload enum unit variant has the same full `size` as the enum with all payload bytes zero.
- Layout computation is recursive across structs and payload enums in declaration-order-independent fashion. A cycle involving a payload enum (`enum E { A(E) }`, or `enum E { A(S) } struct S { E e; }`) is rejected with `E0428`; a struct-only cycle keeps the existing `E0317`. Overflow of a payload layout beyond `0x7FFFFFFF` is `E0427` (struct layout overflow keeps `E0319`).
- Construction zeroes the entire object before writing the tag and selected variant fields; whole-object copies copy all `size` bytes, so padding remains deterministic. Pattern binding copies of aggregate payload fields copy the full field size.

### Binding patterns

- **Pattern grammar.** In both statement and expression `match`, a non-`else` pattern is either a qualified enum variant path (`Result.Ok`, `Ns.Result.Ok`, or a `using`-imported path) or that path followed by `(` identifier (`,` identifier)* `)`. The parenthesized form is a binding pattern. `Result.Ok()` has an empty binding list and is rejected for a unit variant (`E0429`).
- **Shape validation.** A payload variant requires a parenthesized binding pattern with exactly as many bindings as payload fields (`E0429` otherwise). A unit variant requires the bare form; a bare payload variant in a pattern is `E0429`, and parenthesized unit variant patterns are `E0429`. Bindings are immutable by-value copies; modifiers (`mut`/`in`/`ref`), wildcard `_`, nested patterns, typed patterns, and non-identifier bindings are unsupported and report `E0431`. Nested/match patterns beyond one level and borrow bindings are explicitly deferred.
- **Arm binding rule (conservative default).** An arm may either contain one or more bare unit-variant patterns, or exactly one binding pattern. A binding pattern cannot be combined with any other pattern in the same arm; doing so reports `E0430`. This avoids cross-variant payload type/name unification and keeps extraction code simple. Duplicate binding names within the one binding pattern report `E0430`. This rule may be relaxed later if same-name/type binding unification is added.
- **Binding scope and semantics.** Each arm gets a fresh scope. Bindings are added before checking the arm body, shadowing outer locals, parameters, and implicit `this` fields inside that arm. A binding is immutable (`LocalInfo::isMutable = false`): assignment reports existing `E0320`, and `ref` borrowing reports `E0362`, while `in` borrowing and by-value reads work like an immutable local. A binding's payload type is the corresponding variant field type. Payload fields cannot be buffers, so bindings never own buffers and need no owner drops. At runtime the selected arm copies each payload field from the staged scrutinee into the binding's frame slot before executing the arm body; aggregate bindings copy full bytes.
- **Coverage and existing match rules.** A variant counts as covered when a syntactically valid-looking pattern names a variant of the scrutinee enum, including a binding pattern with an arity error (marking it covered avoids a redundant `E0423`). Duplicate patterns, patterns after `else`, duplicate/non-last `else`, foreign/non-variant patterns, privacy/ambiguity, and non-exhaustive coverage keep `E0422`, `E0424`, `E0421`, `E0413`, `E0332`, and `E0423`. Unit-variant multi-pattern arms, no fallthrough, arm-local drops, and `return`/`break`/`continue` behavior in statement matches are unchanged.

### Match expressions

- **Syntax.** In expression position (for example after `=`, `return`, an argument, or another `match` scrutinee), parse:
  ```
  match (scrutinee) {
      Pattern (, Pattern)* => Expr,
      ...
      else => Expr,
  }
  ```
  Arms require a comma separator; a trailing comma before `}` is allowed. `else` remains optional, unique, and last. An expression arm body is a single expression; block bodies (`{ ... }`), `return`, `break`, and `continue` at arm-body start are rejected with `E0433`. Statement-position `match` at the start of a statement keeps the M3.2 statement grammar and arm-body statement rules.
- **Types and value restriction.** All arms (including `else`) must have one common type. Scalar numeric/bool/`str`, payload-free enums, `struct` values, and payload-enum values are allowed results. `void` and `buffer` results are rejected with `E0432`. Aggregate results are supported by the match-expression result-temp lowering; ternary still rejects aggregates with `E0337`. Type mismatches between arms use `E0310`; the outer expression does not emit a duplicate type-mismatch diagnostic.
- **Exhaustiveness and semantics.** Expression matches use the same variant coverage, duplicate/after-`else` checks, and `E0423`/`E0424` diagnostics as statement matches. The scrutinee is evaluated exactly once. The first matching arm executes; there is no fallthrough. Because arms are value expressions, no arm can execute early `return`/`break`/`continue`; a match expression always produces its result when it completes. Nested match expressions are allowed in the scrutinee and in arm bodies.
- **Guards (deferred).** An `if` between a pattern list and `=>` in either match form is rejected with `E0434` ("match guards are not supported in this milestone"). The parser skips the guard expression to the arm's `=>` for recovery. A future guard design must treat guarded patterns as non-covering for exhaustiveness and evaluate the guard after bindings; that is not part of M3.3.

### ABI rule for payload enums

- Payload enums are **always** memory-class internal aggregates: System V `MEMORY` (never split into GPR/XMM chunks; by-value arguments use the existing SysV stack aggregate path; returns use hidden sret), and Windows x64 non-direct (`byReference` for arguments, hidden `sret` for returns). No union payload is ever classified field-by-field.
- Any struct that directly or transitively contains a payload-enum field is also conservative: System V `MEMORY` and Windows non-direct/by-reference/sret, regardless of total size (including the otherwise direct 8-byte size). Structs with only scalar fields, including M3.2 scalar enum fields, keep the existing byte-identical layout and ABI classification.
- `abi.h` exposes this through the existing `classifySysVAggregate` and `classifyWindowsAggregate` overloads: `Type::PayloadEnum` returns a MEMORY/non-direct classification with the enum's `size`; `StructDef` classification recursively detects payload-enum fields. `windowsDirectAggregateSize` remains the direct-size predicate for ordinary structs, but `FunctionEmitter::needsHiddenSret` on Windows must call the classifier rather than reimplementing the size check.
- `sizeOf`, aggregate slot counts, `structBaseDisp`, parameter setup, staged aggregate calls, return/sret capture, and local/parameter frame reservation all use the enum's computed `size`. `in`/`ref` payload-enum parameters still pass a pointer using the existing indirect scalar path.
- No payload-enum type is added to the C ABI allowlist. C ABI checks run before aggregate codegen and retain `E0385`/`E0391`/`E0393` for payload enums and structs containing them.

## Diagnostics

`E0425` is removed from the compiler and fixtures. Existing diagnostics remain unchanged for unrelated behavior. New codes use the unused `E04xx` range:

| Code | Condition |
| --- | --- |
| `E0426` | Invalid payload declaration/type: empty `()`, `void`, `buffer`, or another disallowed payload field type. |
| `E0427` | Payload enum layout overflows the supported `0x7FFFFFFF` size limit. |
| `E0428` | Recursive/cyclic layout involving a payload enum (self, enum-to-enum, or enum-to-struct-to-enum). |
| `E0429` | Payload variant construction/shape or pattern-binding mismatch: wrong constructor argument count, payload variant used without arguments, unit variant called/parenthesized, or binding count does not match payload field count. |
| `E0430` | Binding rule violation: duplicate binding name in one pattern, or a binding pattern combined with another pattern in the same arm. |
| `E0431` | Unsupported pattern form: nested, wildcard, typed, modified (`mut`/`in`/`ref`), or otherwise non-identifier binding pattern. |
| `E0432` | Match expression result type is invalid (`void` or `buffer`). |
| `E0433` | Match expression arm is not a value expression (block body, `return`, `break`, or `continue`). |
| `E0434` | Match guards are not supported in M3.3. |

Existing codes continue to cover payload argument/pattern type mismatch (`E0310`), argument mode (`E0360`), immutable binding assignment (`E0320`), `ref` binding ( `E0362`), enum member/method access (`E0412`), direct enum type calls/values (`E0416`), payload-enum equality (`E0313`), ordering/arithmetic (`E0311`), casts (`E0315`), ternary (`E0337`), and C ABI rejection (`E0385`/`E0391`/`E0393`). Non-identifier/literal top-level patterns keep `E0421` to preserve M3.2 `match_nonvariant_pattern.nife` behavior; the parser reports malformed non-identifier patterns through the pattern AST and sema/parser emits `E0421` once.

## Technical design

### AST and parser

- Add `Type::Kind::PayloadEnum`, a `Type::payloadEnumType(int id, std::string name)` constructor, `isPayloadEnum()`, and helpers. `isEnum()` is true for both `Enum` and `PayloadEnum` so nominal enum checks and C ABI rejection cover both; `isAggregate()` is true for `Struct` and `PayloadEnum`; scalar enums remain non-aggregate. Update `typeName`, equality, and switches that inspect `Type::Kind`. Add `EnumDef::hasPayload` and layout fields (`size`, `align`, `payloadOffset`, `payloadAlign`, `payloadSize`), plus per-variant `payloadTypes`, `payloadOffsets`, and a marker that the payload list was present. `EnumDef::hasPayload` is true only when at least one variant has a non-empty payload.
- Add dedicated pattern structures instead of overloading expressions:
  - `PatternBinding { std::string name; SourceLoc loc; Type type; int slot = -1; }`.
  - `Pattern { SourceLoc loc; std::string path; int enumId = -1; int variant = -1; std::int32_t discriminant = 0; bool hasBindingList = false; bool malformed = false; std::vector<PatternBinding> bindings; }`.
  - Change `MatchArm::patterns` to `std::vector<Pattern>`.
  - Add `MatchExprArm { std::vector<Pattern> patterns; std::unique_ptr<Expr> body; bool isElse = false; SourceLoc loc; }`.
- Add `Expr::Kind::EnumConstruct` (reusing `enumId`, `variant`, `discriminant`, `args`) for payload-enum aggregate construction and for unit variants of payload enums; keep `EnumValue` as the M3.2 scalar enum constant. Add `Expr::Kind::Match` (scrutinee in `a`, expression arms in a new `matchArms` vector, `exhaustive` flag). `Expr` aggregate types use the existing `isAggregate()` paths.
- Parser changes (`src/frontend/parser.cpp` and `parser.h`):
  - In `parseEnum`, after the variant name accept `( Type, ... )` with at least one type; record `hasBindingList`/payload types; reject empty `()` with `E0426`; continue parsing optional `= [-]i32`. On malformed payload tokens, recover to `,`/`}` without consuming the next variant. Do not retain the `E0425` skip path.
  - Add `parsePattern` and a shared pattern-list parser for statement and expression matches. A pattern starts with a qualified identifier path; optional `(` reads one or more identifier bindings separated by commas. Non-identifier top-level starts produce a malformed pattern recovered to the arm delimiter and eventually `E0421`. Binding modifiers, `_`, nested path/parenthesized bindings, or literals inside the binding list produce `E0431`. Detect `if` after the pattern list and report `E0434` while skipping to `=>`.
  - Replace `parseMatch`'s expression-pattern loop with the shared parser; keep statement arm body parsing (`parseStatement`) and no-comma arm termination.
  - Add `parseMatchExpr` reachable from `parseStatement` when `match` appears at statement start and from `parsePrimary` in expression position. Expression arms parse `parseExpr()` after `=>`, require `,` between arms, permit a trailing comma before `}`, and reject block/return/break/continue starts with `E0433`. `else` handling matches statement rules.
  - Keep `parseType`, `parseStruct`, and method parsing unchanged except for using the new `Type::PayloadEnum` resolution downstream. No lexer or token changes are required; `if`, `match`, `else`, `(` and `)` already exist.

### Sema, layout, and resolution

- Add a `Sema::enumTypeFor(int enumId)` helper returning `Type::payloadEnumType` or `Type::enumType` based on `EnumDef::hasPayload`; use it everywhere enum types are constructed (`resolveType`, `applyEnumValue`, `checkExpr`, `checkConstruct`, slot/return calculations, C ABI checks).
- Fix `resolveType` so an already-resolved `PayloadEnum` (aggregate with `enumId >= 0`, `structId == -1`) returns immediately rather than being re-resolved as a named placeholder. Resolve enum payload type lists in each enum's namespace/usings after enum IDs are registered. Reject `void`/`buffer` payload fields with `E0426`; let unknown named types report `E0205` once.
- Extend layout to a shared DFS over structs and payload enums (`computeStructLayout`/`computeEnumLayout` with separate state arrays or a tagged node state). Resolve all payload/struct field types first, then compute sizes on demand. Preserve `E0317` for pure struct cycles, use `E0428` for cycles involving a payload enum, and `E0427` for payload layout overflow. Store variant field offsets relative to `payloadOffset`; ensure a payload enum used by a struct and a struct used as payload can resolve in either declaration order and across files.
- Keep `validateEnums` discriminant checks unchanged over unit and payload variants. Extend `resolveStructsAndLayout` to reject disallowed payload fields and to accept payload-enum struct fields; existing scalar field rules remain. Struct layout with a payload-enum field calls enum layout and uses the enum's `size`/`align`.
- Update aggregate slot accounting for payload enums (`ceil(size/8)` slots for by-value locals/parameters; `in`/`ref` aggregate parameters still reserve one pointer slot and set `indirect`). Ensure `checkNumericStructFields`/`checkNumericStruct` continue to reject payload enums and payload-enum-containing structs before aggregate classification, preserving `E0385`/`E0391`/`E0393`.
- Construction and enum value resolution:
  - Generalize enum variant path lookup so both `Member` expressions and `Pattern` paths use the same namespace/usings/visibility/ambiguity rules. Pattern lookup resolves against enum types directly (patterns are not value expressions) and reports `E0412`/`E0413`/`E0332`/`E0421` as appropriate.
  - For `Enum.Variant` without parentheses: scalar enum unit variant becomes `Expr::Kind::EnumValue` as today; payload-enum unit variant becomes `Expr::Kind::EnumConstruct` with zero args and the aggregate enum type; payload variant without arguments reports `E0429`.
  - For `Enum.Variant(args...)` detected in `checkMethodCall` (after preserving free-function/constructor/builtin path precedence and the value-root guard): resolve the enum/variant; reject unknown/private/ambiguous as today; reject unit variants with parentheses (`E0429`); reject payload argument count mismatch (`E0429`); check each argument with `Mode::Value` (`E0360` for `in`/`ref`), check types with `checkExpr(arg, payloadType)` (`E0310`), and produce `Expr::Kind::EnumConstruct` with the payload-enum type, `enumId`, `variant`, and `discriminant`.
  - Treat any enum receiver in `checkMethodCall` as enum member access before the struct-method table (`E0412`) so payload-enum methods remain deferred; `Expr::Kind::Member` on a payload-enum base already reports `E0412`.
- Pattern and match checking:
  - Refactor common shape/coverage logic out of `checkMatch` for statement and expression matches. For each pattern: resolve path against the scrutinee enum; check privacy/ambiguity/foreign; enforce binding shape (`E0429`, `E0430`, `E0431`); allocate binding slots using payload field types and `currentLocalCount_`; add immutable `LocalInfo` entries to the fresh arm scope before checking the arm body. Create a fresh scope for each arm even when it has no bindings. Keep duplicate/after-`else`, `else` ordering, coverage, and diagnostics `E0422`/`E0423`/`E0424`/`E0420`/`E0421`.
  - Statement match: bindings visible in `arm.body`; body checked with `checkStmt`; `alwaysReturns` and arm drops unchanged. Expression match: check scrutinee, validate patterns/coverage, then check arm expressions with the common result type inference rule (use expected type when supplied; otherwise infer from the first non-error arm and check remaining arms against it, emitting one `E0310` per mismatch); reject `void`/`buffer` results with `E0432`; set `e.exhaustive` and `e.type` without duplicate outer mismatch diagnostics. Nested expression matches are handled by normal recursive `checkExpr`.
  - Update `checkExpr` cases: `Expr::Kind::EnumConstruct` returns the payload enum type; `Expr::Kind::Match` calls `checkMatchExpr`; equality rejects payload enums with `E0313` while preserving scalar enum equality; ordering/arithmetic (`E0311`), casts (`E0315`), and ternary aggregate (`E0337`) reject payload enums; `Var`/`Member` aggregate handling accepts payload enums; non-aggregate/error paths are unchanged. Expression statements continue to reject discarding any aggregate (`E0336`).
- Update sema methods in `sema.h` (`checkMatchExpr`, layout helpers, enum type helper, pattern helpers) and keep declarations clean.

### Codegen lowering

- **Type/ABI helpers.** Add `enumDefOf(const Type&)` and make `sizeOf` return `EnumDef::size` for `PayloadEnum`; `structBaseDisp`/slot calculations automatically use it. Keep scalar enum `sizeOf` at 4. Update `abi.h`: identify `PayloadEnum` as memory/non-direct with its enum size, make `markSysVFields` mark any payload-enum field (directly or through nested structs) unsupported so the whole struct is `MEMORY`, add a cycle-safe recursive payload-enum presence check for Windows structs, and return `byReference/sret` for payload enums and containing structs. Update `needsHiddenSret` so Windows uses `classifyWindowsAggregate(type, program_).direct` and SysV uses the classifier memory flag. Verify scalar enum struct classification and all existing struct ABI tests remain unchanged.
- **Aggregate value protocol.** Extend `emitStructValue` with:
  - `Expr::Kind::EnumConstruct`: allocate a zeroed temp of `enumDef.size`, store the i32 tag at offset 0, evaluate arguments left to right resetting temp allocation to the temp end between arguments, store scalars with `storeField` or copy aggregate arguments with `emitStructValue` + `emitCopyBytes` into `payloadOffset + variantOffsets[i]`, then return the temp address in `RAX` with `nextSlot_` parked at the temp end. Unit variants have no arguments and retain a fully zero payload. This mirrors `emitConstruct`'s slot discipline.
  - `Expr::Kind::Match` with aggregate result: allocate a result temp and aggregate scrutinee temp, emit dispatch/bindings per arm, evaluate each arm with `emitStructValue`, copy the arm result into the result temp, jump to the common end label, and return the result address in `RAX` with `nextSlot_` at the result-temp end.
  - `Expr::Kind::Call` aggregate results and `Var`/`Member`/`Assign` continue through existing aggregate paths; payload-enum struct fields and local/parameter copies work once `sizeOf`/`isAggregate` are updated. Guard `genExpr`/`emitRawLeaf` against aggregate `EnumConstruct` and aggregate `Match` so an accidental `genExpr` call fails loudly instead of returning a temp invalidated by `genExpr`'s `nextSlot_` reset. Scalar `Match` is emitted in `genExpr` (result temp/arm dispatch, load scalar result to `RAX`, restore `nextSlot_`).
- **Statement match and binding extraction.** In `genStmt`'s `Match` case (`codegen.cpp:5213-5256`), stage the scrutinee once: scalar enums keep one slot; payload enums allocate `ceil(size/8)` slots, call `emitStructValue`, and copy the full enum into the staged slot. Dispatch by loading the i32 tag from the staged address (offset 0) and comparing each arm's pattern discriminants. For a binding-pattern arm, at the arm label and before the body, copy each payload field from `stagedBase + enum.payloadOffset + variant.payloadOffsets[i]` into its `PatternBinding::slot` (scalar load/store with `loadField`/`storeSlotTyped`; aggregate full-byte copy with `emitCopyBytes`), then emit the arm body with `genScope` as today. Keep arm-local owner drops and `return`/`break`/`continue` loop targets intact. Clear proof state before/after arms and restore `nextSlot_` at match end.
- **Match expressions.** Add a shared dispatch path for expression arms with scalar/aggregate result temps. Allocate result and scrutinee temps before arm labels; for each arm, reset `nextSlot_` to the arm baseline, extract bindings, evaluate the arm expression (using `genExpr` for scalar/str and `emitStructValue` for aggregate), store into the result temp, and jump to end. For `else`, omit tag tests and jump to its arm label; exhaustive matches without `else` emit the same end fallback as statement matches (unreachable after sema). Scalar results load from the result slot into `RAX`; aggregate results leave the result address in `RAX`. Calls inside arm expressions may invalidate proofs but result temps are frame slots and survive calls. No statement control flow exists inside expression arms.
- **Proofs, loops, and scans.** Add `EnumConstruct` and `Match` handling to `mayMutateState`, `exprHasLoopEffect`, `stmtHasLoopEffect`, mutation scans, `exprAssignsSlot`, `exprClobbersRcx`, `samePureExpr`, `countLoopUses` (traverse match scrutinee and expression-arm bodies; pattern bindings do not appear as separate expression nodes), and any switch over `Expr::Kind`. `EnumConstruct` and `Match` are conservatively effectful/non-pure/non-mutating-leaf. Exclude all pattern binding slots from loop register placement and value/constant bound propagation; they are initialized only at arm entry and scoped to the arm. Match arms clear codegen state and are not vectorized/inlined. `emitInlineCall` already excludes aggregate return/params and `isPure` rejects the new nodes; keep that behavior.
- **Calls and methods.** `emitAggregateCall`/`emitAggregateParamSetup`/`emitCaptureAggregateResult` already stage aggregates and hidden sret; ensure classification and `sizeOf` updates make payload-enum free functions and struct methods work without new call mechanisms. Methods on enums remain rejected in sema. C ABI exports/externs remain rejected by sema before codegen.

## Work packages and dependency waves

Each package has one accountable specialist and disjoint file ownership. Work in the same wave may run concurrently only when files do not overlap. The conductor owns shared-contract review, integration, and final verification; no package edits another package's files.

### Wave 1 — frontend contract: AST, parser, sema

**WP-F1: Frontend payload enums, patterns, and match expressions** — specialist: `orchestra-implementer` (frontend).

Owned files: `src/frontend/ast.h`, `src/frontend/parser.h`, `src/frontend/parser.cpp`, `src/frontend/sema.h`, `src/frontend/sema.cpp`. Do not edit lexer, driver, codegen, `abi.h`, tests, CMake, or docs.

Tasks:

- Add `PayloadEnum` type support, enum payload/layout metadata, `Pattern`/`PatternBinding`, `MatchExprArm`, `Expr::EnumConstruct`, and `Expr::Match` as specified above. Preserve scalar enum APIs used by M3.2 tests.
- Implement payload declaration parsing, pattern parsing, expression-match parsing, and deferred guard diagnostic (`E0434`); remove the `E0425` parser path.
- Implement payload type resolution, shared struct/enum recursive layout with cycle/overflow diagnostics, construction resolution, pattern binding resolution/slots/scopes, statement and expression match checking, `alwaysReturns` integration, payload-enum aggregate restrictions, and C ABI rejection.
- Keep existing method/`this` behavior and M3.2 scalar enum behavior intact. Do not change `driver.cpp` (enum transfer already exists).
- Report exact files changed, diagnostics implemented, and any parser/sema edge cases not covered.

### Wave 2 — codegen/ABI and tests (parallel, disjoint files)

**WP-C1: Codegen and ABI for payload enums, binding patterns, and match expressions** — specialist: `orchestra-implementer` (codegen).

Owned files: `src/codegen/codegen.cpp`, `src/codegen/abi.h`. Do not edit frontend, tests, CMake, or docs.

Tasks:

- Implement payload-enum size/field helpers and conservative ABI classification (MEMORY SysV; by-reference/sret Windows; structs containing payload enums memory/non-direct), update `needsHiddenSret` and any direct-size predicates consistently, and preserve scalar enum and existing struct classification.
- Implement `EnumConstruct` aggregate construction/zeroing/copying, aggregate `Match` values, scalar/aggregate match expression result temps, statement match aggregate scrutinee staging, pattern binding extraction and immutable binding slots, arm scopes/proof clearing, and loop/mutation/inlining scans. Ensure `genExpr` cannot invalidate aggregate temps and that pattern binding slots are excluded from register placement.
- Stage internally if useful: (C1a) layout/size/ABI + `EnumConstruct` + statement match bindings, then focused checks; (C1b) match expressions and nested/aggregate result lowering. Same owner serializes both stages.
- Report exact files changed, classifier changes, and any unverified paths.

**WP-T1: Tests and fixtures** — specialist: `orchestra-implementer` (tests).

Owned files: new `tests/cases/payload_enums.nife`, new `tests/cases/payload_enums_abi.nife`, new `tests/apps/payload_enums_app.nife`, new `tests/unit/payload_enum_tests.cpp`, modified `tests/unit/enum_match_tests.cpp`, modified `tests/unit/struct_abi_tests.cpp`, new `tests/compile_fail/*` payload/enum/match cases, repurposed `tests/compile_fail/enum_unsupported.nife` and `match_payload_pattern.nife`, `tests/applications.py`, and `CMakeLists.txt` only for the new `payload_enum_unit` target registration. Do not edit source or docs.

Tasks:

- Add positive coverage for: payload-free enums unchanged; payload variants with numeric/bool/`str`/struct/nested payload-enum fields; explicit/negative/auto discriminants; unit variants of payload enums; construction and evaluation order; statement match bindings (copy semantics, shadowing, nested block access), aggregate and unit patterns, multi-unit patterns, `else`, exhaustiveness, arm-local buffer drops/returns/`break`/`continue`; match expressions returning scalars, `str`, structs, and payload enums; nested match expressions and match expressions as outer scrutinees; single scrutinee evaluation; structs containing payload enums; ABI calls/methods with 8/16/24-byte mixed payload enums and nested aggregate payloads; `in`/`ref`/by-value enum parameters and returns.
- Add negative coverage for every new diagnostic: empty/void/buffer payload (`E0426`), payload layout overflow/cycle (`E0427`/`E0428`), constructor/pattern arity and shape (`E0429`), binding rules (`E0430`), nested/wildcard/modified patterns (`E0431`), match-expression void/buffer (`E0432`), statement/control arm body (`E0433`), guards (`E0434`), payload equality/order/cast/ternary/method (`E0313`/`E0311`/`E0315`/`E0337`/`E0412`), binding immutability/`ref` (`E0320`/`E0362`), match-expression type mismatch/non-exhaustive/`else` (`E0310`/`E0423`/`E0424`), and C ABI rejection for payload enums and containing structs (`E0385`/`E0391`/`E0393`).
- Repurpose `enum_unsupported.nife` to an unsupported payload field (`buffer`, expect `E0426`) and `match_payload_pattern.nife` to a payload pattern shape error (for example wrong binding arity, expect `E0429`), because both old `E0425` programs are now supported. Update `tests/unit/enum_match_tests.cpp:800-807` and its pattern-shape helpers for the new `Pattern` AST; keep `match_nonvariant_pattern.nife` at `E0421`.
- Extend `struct_abi_tests.cpp` with payload-enum memory/non-direct assertions and structs containing payload enums at 8/16/24 bytes, while retaining scalar enum expectations (`:296-365`) and cycle/depth tests (`:580-640`). Register `payload_enum_tests.cpp` in the CMake unit list and add `add_test(NAME payload_enum_unit ...)`.
- Extend `tests/applications.py` only as needed to build/run the payload app with multi-file namespace/using coverage, generated privacy/using failure coverage, and arm-drop/ownership behavior. Run both targets once WP-C1 is integrated.

### Wave 3 — documentation

**WP-D1: Documentation and roadmap status** — specialist: `orchestra-scribe`.

Owned files: `README.md`, `lib/README.md`, `tests/README.md`, `src/README.md`, `plans/language-completeness.md`, `plans/rust-parity.md`, `plans/README.md`, and (only after verification) a Results/status update in `plans/structs-m3.md`. Do not edit this plan file, source, or tests.

Tasks:

- Document payload enum syntax, allowed/forbidden payload types, exact layout/padding, construction forms, unit variants of payload enums, binding pattern rules (immutable, by-value, single binding pattern per arm, no nested/wildcard/borrow forms), match expression grammar/result restrictions/no-control-flow rule, deferred guards, new diagnostics, and ABI/internal C rejection limits.
- Update test tables/counts and CTest target registration information from the actual verified run; do not claim native Windows execution where only Wine was tested. Update roadmap statements that currently call payload enums/bindings/match expressions deferred, and remove all stale `E0425` claims. Keep `impl`/`interface` `E0210`, methods-on-enums deferred, and enum C interop rejected documented.

### Wave 4 — integrated review and verification

**WP-R1: Integrated review** — specialist: `orchestra-reviewer`, no file ownership. Review the full diff for payload-layout/offset/zero-padding errors, struct/enum cycle misses, ABI classifier mismatches (especially Windows direct-size and `needsHiddenSret`), invalid aggregate `genExpr` routes, match-expression temp/slot bugs, binding immutability/shadowing/borrow holes, proof/register-placement interference, C ABI rejection holes, scalar-enum regressions, and stale `E0425` references. Findings return to the owning package; reviewer does not edit source.

**WP-V1: Final verification** — specialist: `orchestra-verifier`, no file ownership. Run the commands below on the integrated tree, require Linux and Windows/Wine where requested, and report exact commands, pass/fail counts, and any missing-tool skips. Do not edit source or tests.

## Staged checkpoints

The implementation can be reviewed in three checkpoints without changing ownership:

1. **M3.3a — frontend semantics:** WP-F1 lands the AST/parser/sema contract; `payload_enum_unit` (or a temporary subset) builds once WP-C1 has enough type helpers, and existing `struct_layout`, `struct_abi_unit`, `enum_match_unit`, and method tests still pass.
2. **M3.3b — payload values and statement bindings:** WP-C1 completes layout/ABI classification, `EnumConstruct`, statement match staging, and binding extraction; WP-T1's positive payload/ABI cases and negative layout/arity/binding/C-ABI cases pass on Linux and Wine.
3. **M3.3c — match expressions:** WP-C1 completes scalar/aggregate match-expression result temps, nested matches, and proof/scan coverage; WP-T1's match-expression positive/negative cases pass; then docs and integrated CTest.

## Verification commands

Run from `/home/snobbledev/src/nife` after integration (focused commands may be run at checkpoints once the named target exists):

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
ctest --test-dir build -R 'struct_layout|struct_abi_unit|method_unit|enum_match_unit|payload_enum_unit' --output-on-failure
python3 tests/run_tests.py --nifec build/nifec --filter payload --require-windows
python3 tests/run_tests.py --nifec build/nifec --filter enum --require-windows
python3 tests/run_tests.py --nifec build/nifec --filter match --require-windows
python3 tests/run_tests.py --nifec build/nifec --filter struct --require-windows
python3 tests/run_tests.py --nifec build/nifec --require-windows
python3 tests/applications.py --nifec build/nifec --require-windows
python3 tests/struct_abi.py --nifec build/nifec --require-windows
ctest --test-dir build -R 'struct_interop|engine|shared_emitters|elf_imports|pe_imports' --output-on-failure
ctest --test-dir build --output-on-failure
```

Also run `rg -n "E0425|payload enum variants and patterns are not supported|payload enums and binding patterns \(M3\.3 deferred\)" src tests lib README.md plans` before review; remaining matches must be only historical notes explicitly explaining the removal, not active diagnostics or unsupported claims. If Wine or another tool is unavailable, `--require-windows` must still report the limitation rather than claiming Windows runtime proof.

## Acceptance criteria

1. Payload-free enums keep M3.2 size 4/alignment 4, constants, equality, scalar fields, methods, statement match, and C ABI rejection behavior byte-for-byte. Structs without payload enums keep identical layout and ABI.
2. Payload enum declarations accept positional allowed payload types, reject invalid/empty/`void`/`buffer` payloads (`E0426`), compute the specified tag/payload alignment and zero padding, and reject recursive cycles (`E0428`) and layout overflow (`E0427`) across struct/enum graphs.
3. `Enum.Variant(args...)` constructs payload variants by value with correct arity/type/mode diagnostics; unit variants remain values; payload-enum unit variants have zeroed payload; payload-enum equality/order/cast/ternary and methods on enums remain rejected.
4. Statement matches support immutable by-value binding patterns with exact count/type/slot rules, shadowing and arm scopes, duplicate/multi-pattern binding diagnostics (`E0430`), unsupported pattern diagnostics (`E0431`), existing exhaustiveness/`else` rules, no fallthrough, and arm-local owner drops/control flow. Scrutinee evaluation remains single.
5. Match expressions support scalar/`str`/struct/payload-enum results with one common non-`void`/non-`buffer` type (`E0432`), exhaustive coverage, nested expressions, single scrutinee evaluation, and no arm control flow/block statements (`E0433`); guards are explicitly deferred (`E0434`).
6. Internal ABI lowering passes payload enums and payload-enum-containing structs as memory/sret/reference aggregates on System V and Windows/Wine, with 8/16/24-byte mixed payloads, nested payloads, calls, returns, methods, `in`/`ref`, and staged evaluation verified; C ABI boundary rejects all payload-enum forms with `E0385`/`E0391`/`E0393`.
7. Tests cover every new diagnostic and the positive edge matrix (nested payloads, mixed types, zero padding, layout offsets, cycle rejection, binding shadowing/immutability, arm drops, match-expression nesting, C ABI rejection, and exact compile-fail codes). `enum_unsupported.nife` and `match_payload_pattern.nife` no longer expect `E0425`; no stale `E0425` implementation remains.
8. Focused unit/runtime tests, full `run_tests.py` on Linux and Windows/Wine, `applications.py`, `struct_abi.py`, and full CTest pass; documentation/roadmap/test tables match verified results. No third-party dependency, new ELF/PE format, or C ABI payload support is added.

## Assumptions and risks

### Assumptions

- **Binding arms:** A binding pattern arm contains exactly one pattern; combining a binding pattern with other patterns is rejected (`E0430`) rather than attempting cross-variant name/type unification. Unit-only multi-pattern arms remain supported.
- **Pattern forms:** Bindings are identifier-only, immutable, by-value copies. Wildcard, nested, typed, `mut`/`in`/`ref` bindings and borrowed forms are deferred (`E0431`). Binding names may shadow outer locals/parameters/method fields inside the arm; duplicate names in one pattern are errors.
- **Match expressions:** Arms are value expressions separated by commas; block bodies and `return`/`break`/`continue` are rejected (`E0433`). Aggregate results are supported through a result temp; `buffer`/`void` results are rejected (`E0432`). Ternary remains aggregate-free.
- **Guards:** Deferred with explicit `E0434`; no guard syntax is accepted in M3.3. A later guard milestone must make guarded patterns non-covering and evaluate guards after bindings.
- **ABI conservatism:** Payload enums and any struct containing a payload enum are always memory-class on System V and by-reference/sret on Windows, even when a struct's total size would otherwise be a Windows direct size. This is safe because C ABI rejects both and avoids union field classification. Scalar enum fields keep M3.2 classification.
- **Payload types:** `str` is allowed as a non-owning 8-byte payload field; buffers/owned fields, arrays, and heap-boxed payloads are not added. Payload fields are inline recursive value layout.
- **Defaults:** Existing `E0210` for `impl`/`interface`, `E0416` for direct enum construction, and C ABI error codes remain unchanged. Match-expression aggregate results are allowed even though ternary aggregate results remain `E0337`.

### Risks and mitigations

- **Aggregate/type-switch misses:** `PayloadEnum` changes `isAggregate()` behavior across sema/codegen. Mitigate by explicit `Kind::PayloadEnum`, auditing all `isAggregate`/`isEnum` sites with `rg`, preserving scalar enum tests, and adding codegen assertions/tests for aggregate `genExpr` misuse.
- **Temp-slot lifetime bugs:** Match expressions, nested matches, aggregate arguments, and `genExpr`'s `nextSlot_` reset can invalidate aggregate temps. Mitigate by following the existing `emitStructValue` save/restore contract, keeping scrutinee/result temps in frame slots above the arm baseline, and testing nested match expressions with struct/payload results and calls.
- **Windows ABI mismatch:** Leaving `needsHiddenSret` on the old size predicate while changing `classifyWindowsAggregate` would make caller/callee disagree for 8-byte payload-enum structs. Mitigate by routing every classifier decision through `abi.h`, unit-testing both overloads, and running Linux+Wine ABI calls.
- **Layout cycle/resolution:** Structs and payload enums can mutually reference across files; declaration order must not matter. Mitigate with a shared DFS state machine, explicit `E0428` tests for self/mutual cycles, and multi-file unit coverage. Preserve `E0317` for struct-only cycles.
- **Binding slot/proof interference:** Binding slots are initialized only on selected arms and may be in loops. Exclude them from loop register placement and proof facts, clear/join state conservatively per arm, and test bindings inside loops and bounds-using arms.
- **Pattern/coverage regressions:** Replacing expression patterns with `Pattern` touches existing enum unit tests and statement match codegen. Update `enum_match_tests.cpp` helpers deliberately, preserve `E0421`/`E0422`/`E0423`/`E0424` behavior, and run full enum/match filters.
- **Fixture/documentation staleness:** Existing `E0425` fixtures and docs claim payload support is deferred. Repurpose both fixtures and add a search gate for `E0425` and stale deferred claims before the integrated review.
- **Scope creep:** Guards, enum methods, C ABI payload layouts, nested/wildcard patterns, and borrowed bindings are intentionally excluded. Record them as explicit future work in docs rather than partially accepting ambiguous syntax.
