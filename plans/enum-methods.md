# Enum Methods (GitHub Issue #5)

Status: implemented and verified on `dev/enum-methods` (WP1 `c2d8d25`, WP2 `91dd11c`, WP3 audit no changes, WP4 `ddf5537`, WP5 `95d0226`, review fixes `5bd9eac`); full CTest passed 24/24 at `95d0226`, and post-fix focused 8 units plus `enum_method` 97/0 (`--require-windows`) pass; ready for merge into `development`.

## Goal

Add instance methods to scalar enums, payload enums, and generic enum templates while preserving existing struct methods, enum layout/ABI, match guards, ownership, and generics behavior.

Methods are declared inside the enum body and use the owning enum's type parameters. They support explicit and implicit `this`, read-only and `mut` receivers, visibility, block and expression bodies, recursive/mutual calls, payload inspection through `match`, guards, and internal by-value/in/ref parameters and returns. Generic enum methods using the enum's type parameters are instantiated lazily per concrete enum type; methods that declare their own independent type parameters remain rejected with `E0508`.

No new code generation path, IR, runtime dependency, enum layout, or C ABI enum support is added. Enum methods are internal Nife functions with a hidden receiver parameter, like struct methods. Existing enum C ABI rejection remains unchanged.

## Current Findings and Anchors

### Syntax, AST, and parser

- `StructDef` retains method templates in `std::vector<std::unique_ptr<Function>> methods` (`src/frontend/ast.h:245-260`), while `EnumDef` has no method storage (`ast.h:272-290`). Non-generic struct methods are moved directly into `Program.functions` by the parser (`src/frontend/parser.cpp:530-565`); only generic struct methods stay on the template (`parser.cpp:561-562`).
- `parseEnum` (`parser.cpp:353-467`) parses only comma-separated variants, optional payload types, and discriminants. It has no member-modifier, visibility, `mut`, return-type, parameter-list, or method-body parsing. `parseStruct` already contains the method grammar and hidden-receiver setup (`parser.cpp:469-582`), including the optional own-type-parameter list and `E0508`-compatible metadata.
- `Function` has `isMethod`, `mutatesReceiver`, `ownerName`, `ownerId`, and `ownerTemplateIndex` (`ast.h:292-314`), and `linkName()` emits `Namespace.Owner$Method` for methods (`ast.h:323-334`). There is no marker distinguishing enum owners from struct owners. Every current owner-id use assumes `Program.structs`.
- The parser's post-pass assigns namespace/usings to struct/function/enum templates (`parser.cpp:1459-1476`) but only assigns `ownerTemplateIndex` to struct-template methods (`parser.cpp:1463-1467`). The driver does the same offset adjustment for struct-template methods when merging files (`src/driver/driver.cpp:466-471`); enum-template methods would otherwise carry template indices relative to the wrong file.
- `Expr::Kind::MethodCall` and postfix `.Name(...)` parsing already exist (`src/frontend/ast.h:156-184`, `parser.cpp:1243-1293`). No new token or expression node is required. `this` is already a keyword parsed as `Expr::Kind::Var` named `"this"` (`parser.cpp:1342-1347`).

### Sema

- Non-generic method registration looks up owners only in `structs_` and rejects methods without a struct owner (`src/frontend/sema.cpp:4411-4441`). Concrete receiver validation compares against `concreteStructType(owner.id)` (`sema.cpp:4466-4474`), and `checkFunction` uses struct-owner assumptions for parameter slots and implicit fields.
- `checkMethodCall` (`sema.cpp:2939-3172`) resolves qualified enum variant construction first, then rejects any enum receiver with `E0412` (`sema.cpp:3087-3100`), and only then resolves struct methods. The receiver root/borrow/mode/argument logic after that point is otherwise owner-agnostic and can be shared with enum methods.
- Struct-only owner-id assumptions that would corrupt enum methods if `ownerId` indexed `program_.enums` instead of `program_.structs`:
  - `rewriteImplicitField` (`sema.cpp:2914-2937`),
  - `enumPathRootIsValue` implicit struct-field detection (`sema.cpp:1885-1902`),
  - `checkMethodCall` implicit-field value-root detection (`sema.cpp:3054-3071`), and the receiver validation/owner lookups in `analyze`/`validateMethodClone` (`sema.cpp:1527-1535`, `sema.cpp:4466-4474`).
- Struct-template method validation/registration is in `validateStructTemplate` (`sema.cpp:1028-1048`); `E0508` is emitted for any method with its own type parameters (`sema.cpp:1033-1036`). `validateEnumTemplate` (`sema.cpp:1071-1112`) validates only variants and template-name conflicts.
- Generic struct method support already provides the pattern to mirror: `instantiateMethodTemplate` (`sema.cpp:1555-1620`), generic chain identity/display (`sema.cpp:1179-1198`), template method maps (`sema.h:220-238`), and pending-clone checking (`sema.cpp:1206-1215`, `sema.cpp:1513-1528`). `methods_`, `methodInstances_`, and `structTemplateMethods_` use raw numeric owner/template ids, so enum methods need separate maps or kind-prefixed keys to avoid struct/enum id collisions.
- `checkMatchArmPatterns` already resolves generic enum patterns against a concrete scrutinee enum (`sema.cpp:3696-3884`). Match guards are checked in arm scope before bodies, bindings are immutable copies, and guarded patterns do not establish coverage (`plans/match-guards.md`). Enum method bodies can reuse this unchanged once cloned and type-checked against a concrete enum.
- Assignment to `this` already supports whole-receiver assignment in `mut` methods (`sema.cpp:3552-3650`); read-only receiver assignment reports `E0407`, and `mut` calls on immutable roots report `E0405`. These paths are owner-kind independent once implicit struct-field rewriting is disabled for enum methods.

### Generics

- `EnumDef` cloning (`src/frontend/generics.cpp:254-289`) substitutes payload types and clears layout metadata, but there is no `methods` vector to clear. `cloneFunctionTemplateForInstance` (`generics.cpp:291-328`) substitutes signature/body types and copies `isMethod`, `mutatesReceiver`, owner name/id/index, and link name; it does not yet copy an enum-owner marker.
- `genericMethodLinkName` is typed to `StructDef` (`src/frontend/generics.h:21-22`, `generics.cpp:196-201`) and emits `qualifiedOwner$g<count>$<encodedArgs>$<method>`. Generic enum methods need the same collision-free form for enum owners (for example `N.Option$g1$I$UnwrapOr`). Struct and enum names share one type namespace and cannot collide within a namespace; `$` cannot appear in user identifiers.
- `checkGenericChain` currently formats diagnostics using `structTemplates` for both `Function` and `Method` identities (`sema.cpp:1183-1192`). An enum-method identity needs to format from `enumTemplates` and remain distinct from a struct method with the same numeric template index.
- Generic enum construction and match lowering already work through concrete enum instances appended to `program_.enums` (`plans/generics.md`). Generic enum methods can follow the same concrete-clone invariant.

### Codegen, ABI, ownership, and tests

- Methods are lowered as ordinary internal functions with a hidden first parameter. Read-only receivers are `Mode::In`, `mut` receivers `Mode::Ref`; codegen passes non-value modes as a `U64` pointer (`src/codegen/codegen.cpp:127-157`) and stages aggregate values through existing `emitStructValue`/`emitLvalueAddress` paths (`codegen.cpp:990-1028`). Scalar enum receivers use existing 4-byte indirect loads/stores; payload-enum receivers use that same pointer receiver plus existing aggregate staging for `this` matching, copies, and assignment, while by-value payload-enum parameters and returns use existing memory/sret/by-reference lowering.
- Method calls are rewritten to ordinary `Call` nodes before codegen, and method symbols are already excluded from entry-point selection, exports, and inlining (`codegen.cpp:300`, `codegen.cpp:3943`, `codegen.cpp:5065`, `codegen.cpp:6598-6604`). Reachability is link-name based (`codegen.cpp:6617-6645`), so no codegen change is expected if enum methods produce valid concrete functions and collision-free link names.
- Match lowering stages `this` like any scrutinee, copies bindings, reloads guarded tags, and uses existing aggregate/sret result handling (`codegen.cpp:736-990`). No enum-owner concept appears in `abi.h` or the matcher.
- `OwnershipFlow` is type/slot based and has no struct-owner assumptions; payload enums are non-owning, and local views currently allow only `buffer` and non-generic concrete structs (`sema.cpp:2149-2237`), not enums. Enum methods still use existing receiver/argument borrow maps, arm drops, guard flow, and buffer ownership.
- Existing tests assume enum methods are unsupported: `tests/compile_fail/enum_member_method.nife` and `enum_payload_method.nife` expect `E0412`; `generic_enum_method_unsupported.nife` expects `E0412`; `tests/unit/enum_match_tests.cpp:582-588`, `tests/unit/payload_enum_tests.cpp:1407-1411`, and `tests/unit/generics_tests.cpp:2339-2341` assert the old rejection. These must be repurposed. `tests/compile_fail/enum_member_access.nife` and `enum_payload_member.nife` (`c.X`) remain valid `E0412` field-access negatives.
- Existing method, enum, payload, generics, guard, ownership, and view infrastructure is the template for new tests: `tests/unit/method_tests.cpp`, `tests/unit/enum_match_tests.cpp`, `tests/unit/payload_enum_tests.cpp`, `tests/unit/generics_tests.cpp`, `tests/cases/enums_values.nife`, `tests/cases/payload_enums*.nife`, `tests/cases/generics_enums.nife`, `tests/applications.py`, and CTest registration in `CMakeLists.txt:236-248`.

## Language Rules

### Declaration syntax

Methods are declared inside an enum body alongside variants, with the struct method syntax:

```nife
public enum Color {
    Red, Green, Blue,
    public i32 Code() => match (this) { Color.Red => 0, else => 1, };
    public mut void Set(Color c) { this = c; }
}

public enum Result {
    Ok(i32, str), Err(i32), None,
    public bool IsOk() => match (this) { Result.Ok(v, text) => true, else => false, };
}

public enum Option<T> {
    None, Some(T),
    public T UnwrapOr(T fallback) => match (this) {
        Option.None => fallback,
        Option.Some(v) => v,
    };
    public mut void Clear() { this = Option::<T>.None; }
}
```

- **Grammar.** Extend the enum body member grammar to:
  - variant member: existing `Identifier [ '(' Type (',' Type)* ')' ] [ '=' '-'? IntegerLiteral ]`,
  - method member: optional `public`/`private` (default private), optional `mut`, return type (`void` allowed), method name, optional own `<TypeParams>` list (parsed only to diagnose `E0508`), explicit parameter list, and either a block body or `=> Expression ;`.
- **Disambiguation.** After leading member modifiers, a member is a method when a type (builtin, named, qualified, or generic named type) is followed by an identifier; otherwise it is a variant (identifier followed by `(`, `=`, `,`, or `}`). A helper lookahead must scan type syntax without emitting diagnostics and must treat a `GtGt` token as two closing `>` only inside type arguments, as `parseTypeArgumentList` already does. A method has a second identifier after its return type; a variant has only its own identifier before payload/discriminant punctuation. Empty payload lists and payload type errors retain `E0426`.
- **Separators.** Variant comma rules are unchanged: commas separate consecutive variants, a trailing comma before `}` remains allowed, and a variant followed by a method must end with `,` like any non-final variant. Method bodies are self-delimiting (`}` or `;`), so no comma is required after a method; the next member may begin immediately.
- **Modifiers and invalid members.** `export`, `extern`, `static`, and `unsafe` on an enum method, duplicate `mut`, and field-shaped declarations without a method parameter list are rejected with `E0408`, matching struct member handling. `mut` on a variant is invalid (`E0408`). An enum with no variants still reports `E0414`, even if it declares methods.
- **Empty enum body.** Existing empty-enum validation remains `E0414`; methods alone do not make an enum non-empty.

### Receiver and `this` semantics

- Methods always have a hidden first `this` parameter, never a source receiver parameter. A read-only method uses internal `Mode::In`; a `mut` method uses `Mode::Ref`. Both pass a pointer, matching M3.1 struct methods and M3.3 `in`/`ref` enum parameters. There is no by-value receiver declaration and no implicit receiver copy.
- Inside an enum method, `this` is the hidden receiver local. It may be read, passed by value or by `in`/`ref`, returned, matched, and used as a method-call receiver (`this.Helper()`). Whole-receiver assignment (`this = ...`) is allowed only in a `mut` method and copies the complete enum value, including tag and zeroed payload for a unit variant.
- Payload enum methods have no named fields. Payload inspection and extraction use `match (this)` (statement or expression) with existing binding patterns and guards. Pattern bindings are immutable by-value copies; mutating payload data requires assigning a new whole enum value to `this`. `this.X` or `c.X` on an enum value is always `E0412`, even if `X` names a method.
- Calls require an lvalue receiver rooted in a local, parameter, or `this` (including a struct field chain rooted there, such as `s.Mode.UnwrapOr(0)` and implicit struct fields inside struct methods where existing rules apply). Rvalues, enum constants, constructor results, and type-qualified names are rejected with `E0406`.
- Receiver borrowing follows struct methods: a read-only call borrows the root as `in`, a `mut` call borrows it as `ref`, and the receiver borrow is recorded before explicit arguments. `mut` on an immutable local, `in` parameter, immutable pattern binding, or read-only `this` reports `E0405`; conflicting receiver/argument borrows use existing `E0363`. Explicit `ref`/`in` arguments to enum methods retain existing borrow diagnostics.
- No implicit enum fields or implicit method calls are added: bare identifiers resolve only to locals/parameters (and struct fields inside struct methods), never to variants or `this`; calls inside enum methods use `this.Method()` or another value receiver. `this` outside any method remains `E0401`.

### Visibility, names, collisions, and symbols

- Enum methods follow function/struct-method visibility: default private, `public` callable from other namespaces, private callable within the declaring namespace (including across files in that namespace). A private cross-namespace call reports `E0404`.
- Method names are unique within an enum and may not collide with variant names (`E0402`), just as struct methods may not collide with fields or other methods. No overloading, static methods, method values, traits, or `impl` blocks are added.
- An unknown method call on an enum value reports `E0403`. `E0412` remains for non-call member access (`c.X`, `this.X`), unknown variants on enum type paths (`Color.Missing`), and unknown names in `Enum.Name(...)` when `Name` is neither a variant nor a declared method.
- A type-qualified call to a declared instance method (`Color.Code()`, `Option::<i32>.UnwrapOr(0)`) is not a static call and reports `E0406`; type-qualified variant construction/unit values keep their existing behavior and diagnostics. Explicit method call type arguments (`c.Code::<i32>()`) report `E0502`.
- Non-generic enum methods use the existing internal link name `Namespace.Enum$Method`, shared with struct-method formatting but collision-free because structs and enums share one type namespace and user identifiers cannot contain `$`.
- Generic enum methods use a new `genericEnumMethodLinkName` helper with the existing generic method encoding: `qualifiedOwner$g<argCount>$<encodedArgs...>$<methodName>` (for example `N.Option$g1$I$UnwrapOr` and `N.Result$g2$IS$OrElse`). Different concrete enum arguments, namespaces, owners, and method names produce distinct internal symbols. Methods remain excluded from free-function lookup, entry points, exports, shared exports, and inlining.

### Generic enum methods

- A method declared in a generic enum template may use the enum's type parameters in its receiver, parameters, return type, body, local declarations, match patterns, guards, and enum construction (`Option::<T>.None`, `Option::<T>.Some(value)`). It cannot declare independent type parameters; doing so is `E0508` for both non-generic and generic enum owners. This keeps "generic enum methods" supported (methods on generic enums) while "generic methods with their own type parameters" remain unsupported.
- A concrete enum instance is produced by existing G2 substitution and layout. A concrete method clone is produced lazily on first call, after owner substitution, with the receiver type resolved to the concrete enum type (`Option<i32>`). Method bodies, local types, nested generic paths, patterns, binding types, and guards are re-checked against the concrete enum.
- One clone exists per `(concrete enum id, method name)`. Ordinary recursion and mutual recursion through `this` reuse the in-progress cache entry. Re-entering the same enum method template with different owner type arguments (for example an `Option<T>` method that calls the same method on an `Option<Box<T>>` value) reports `E0506`. Different concrete enum instances have independent clones and link names.
- Method instantiation is demand-driven: unused template methods and unused concrete instances create no clones, are not body-checked, and emit no codegen symbols. A method called only from an unreachable concrete function may be checked (as other concrete functions are), but codegen reachability still omits it.
- Per-instantiation checking matches G1/G2: an operation or guard valid for `Option<i32>` but invalid for `Option<str>` is diagnosed only when the invalid instantiation is requested.

### C ABI and export boundaries

- Enum methods are internal Nife functions and cannot be `export` or `extern`; member modifiers are rejected at declaration with `E0408`. They never become `Main`, exported symbols, or shared-library exports.
- Existing C ABI rules are unchanged: exported/extern free functions with scalar or payload enum signatures or enum-containing structs remain rejected with `E0391`/`E0393`/`E0385`; generic-derived enum types remain `E0507`. A non-generic exported wrapper may call enum methods internally, but only the wrapper's plain name is exported.

### Diagnostics

No new diagnostic numbers are required. Existing codes cover the feature:

| Code | Condition |
| --- | --- |
| `E0401` | `this` used outside an instance method (enum or struct). |
| `E0402` | Duplicate method name in an enum, or an enum method name colliding with a variant. |
| `E0403` | Unknown method name called on an enum value receiver (generalized from struct receivers). |
| `E0404` | Private enum method called outside its declaring namespace. |
| `E0405` | `mut` enum method called on an immutable receiver root, `in` parameter, immutable binding, or read-only `this`. |
| `E0406` | Enum method receiver is not an lvalue rooted in a local/parameter/`this`, including rvalues and type-qualified instance-method calls. |
| `E0407` | Assignment to `this` in a read-only enum method. |
| `E0408` | Invalid enum method declaration/modifier, invalid `mut` placement, or field-shaped enum member. |
| `E0412` | Field/member access on an enum value (`c.X`), unknown variant/member on an enum type path, or non-call method name. |
| `E0502` | Explicit type arguments supplied on an enum method call, or wrong/missing enum type arguments. |
| `E0506` | Recursive enum-method instantiation with different owner type arguments. |
| `E0508` | Method declared with its own type parameters (concrete or generic enum). |

Existing `E0310` type mismatches, `E0331` arity, `E0360`/`E0362`/`E0363` modes/borrows, `E0420`–`E0434` match/binding/guard rules, and `E0385`/`E0391`/`E0393`/`E0507` C ABI rules remain unchanged. The old enum-method rejection fixtures that expect `E0412` for method calls must be updated to `E0403`, while field/member access fixtures stay `E0412`.

## Technical Design

### AST, parser, generics clone, and driver

- `src/frontend/ast.h`:
  - Add `std::vector<std::unique_ptr<Function>> methods` to `EnumDef`, mirroring `StructDef`. Only generic enum templates retain methods in this vector; non-generic enum methods live in `Program.functions`, and concrete enum clones always have an empty `methods` vector.
  - Add an owner discriminator to `Function` (for example `bool ownerIsEnum = false`) that is set for enum methods and copied by generic cloning. All existing struct methods default to false.
- `src/frontend/parser.h` / `parser.cpp`:
  - Change `parseEnum` to receive the file's `Program.functions` vector (as `parseStruct` does), or return concrete methods into it, so non-generic enum methods become ordinary method functions and generic enum methods are stored on `EnumDef::methods`.
  - Add enum member lookahead for method-versus-variant separation, including modifiers, qualified/generic return types, and `GtGt` closing tokens. Reuse `parseType`, `parseParameterList`, `parseFunctionBody`, type-parameter scope push/pop, and method metadata setup.
  - For each enum method set `isMethod = true`, `ownerIsEnum = true`, `ownerName = enum name`, `isPublic`, `mutatesReceiver`, `returnType`, `loc`, and `ownerName`; build the hidden `this` parameter with the enum owner type (including owner type-parameter arguments for generic templates) and mode `In`/`Ref`. Parse optional own type parameters to preserve `E0508` behavior, and reject unsupported modifiers/field-shaped members with `E0408`.
  - Parse enum bodies containing methods in any position among variants, preserving variant commas, trailing commas, and payload/discriminant parsing. Keep `E0200`/`E0202`/`E0426` recovery consistent with existing enum parsing.
  - In the parser post-pass, assign namespace/usings/`ownerTemplateIndex` to each generic enum template method (parallel to the existing struct-template loop). Non-generic enum methods are already in `program.functions` and receive namespace/usings there.
- `src/frontend/generics.h` / `generics.cpp`:
  - Add `genericEnumMethodLinkName(const EnumDef& ownerTemplate, const std::vector<Type>& args, const std::string& methodName, const Program&)` using the same encoding as `genericMethodLinkName`.
  - Clear `methods` in `cloneEnumTemplateForInstance`.
  - Copy `ownerIsEnum` (and existing owner metadata) in `cloneFunctionTemplateForInstance`. No new expression/statement clone logic is needed because enum methods reuse `Function` bodies, match guards, and `::<...>` type-argument substitution already cloned by `cloneExpr`/`cloneStmt`.
- `src/driver/driver.cpp`:
  - Apply the enum-template base offset to enum-template method `ownerTemplateIndex` values while merging files, mirroring `structTemplates` (`driver.cpp:466-471`). No other driver transfer change is needed; `enumTemplates` and enum methods in `file.functions` already flow through.

### Sema registration and resolution

- `src/frontend/sema.h` / `sema.cpp`:
  - Add sibling maps for enum methods so raw struct/enum ids cannot collide: `enumMethods_` keyed `(enumId, methodName)`, `enumTemplateMethods_` keyed `(enum template index, methodName)`, and `enumMethodInstances_` keyed `(enumId, methodName)`. Clear them in `Sema::analyze()`.
  - In the concrete method registration loop (`sema.cpp:4411-4441`), branch on `ownerIsEnum`. Existing struct methods keep the struct lookup. Enum methods with own type parameters report `E0508` and do not register. Otherwise find the concrete enum by `qualifyName(fn.namespaceName, fn.ownerName)` in `enums_`, set `fn.ownerId`, report `E0402` for duplicate method or variant-name collision, and register the first valid entry in `enumMethods_`. Keep invalid receiver/metadata checks deterministic.
  - In `validateEnumTemplate`, iterate template methods: set owner metadata/owner kind defensively, report `E0508` for own type parameters, report duplicate names and collisions with template variant names (`E0402`), and register valid methods in `enumTemplateMethods_`. Treat invalid templates as existing validation does. Struct-template validation is unchanged.
  - After `resolveFunctionSignatures`, validate concrete method receivers by owner kind: struct methods keep `concreteStructType(ownerId)`; enum methods require `params[0].name == "this"`, receiver type `enumTypeFor(ownerId)`, and expected `In`/`Ref` mode, otherwise `E0408`. Add enum counterparts for generic clone validation (`validateEnumMethodClone` or a shared helper taking the expected receiver type).
  - Gate every struct-owner id use with `!ownerIsEnum`: `rewriteImplicitField`, `enumPathRootIsValue`'s implicit-field scan, and `checkMethodCall`'s implicit-field value-root scan. Enum methods get no implicit fields; generic enum clones must never index `program_.structs` with an enum id. `this` lookup continues through the normal local/parameter scope.
  - In `checkMethodCall`, after enum variant construction paths have had precedence and the receiver expression is checked as a value, route `receiverType.isEnum()` (scalar or payload) into a shared method-resolution path before struct aggregate handling:
    1. Resolve an existing concrete method in `enumMethods_`; for a concrete clone with `templateOrigin >= 0`, run the enum generic-chain check. If absent and the `EnumDef` has a template origin, look up `enumTemplateMethods_` and instantiate the method lazily. If the name is declared but invalid due to own type parameters, avoid a cascading unknown-method diagnostic.
    2. Report unknown methods as `E0403`, private methods as `E0404`; handle explicit method type args as `E0502`.
    3. Reuse the existing lvalue-root, receiver mutability, borrow-map, explicit arity/argument-mode, and receiver-forwarding logic. Borrow the root as `In`/`Ref`, validate receiver mutability (`E0405`) and lvalue root (`E0406`), check explicit arguments (excluding hidden receiver) with existing modes/borrows, then rewrite to `Call` with the receiver first and `symbol = methodIndex`.
  - For type-qualified enum calls (`Enum.Name(...)`), retain variant construction/unit semantics first. If `Name` is not a variant but a declared instance method exists, report `E0406` (instance receiver required; no static methods); otherwise retain `E0412`. Do not resolve enum methods as static/type-level calls.
  - Keep `checkExpr` member access on enum values as `E0412`, including `this.X` and payload field names. Keep `Expr::Kind::Assign` receiver assignment rules owner-agnostic: read-only `this = ...` is `E0407`; `mut` receiver assignment type-checks and copies the enum value. `checkFunction` parameter slot/indirect handling already works for scalar and aggregate receiver modes; no slot algorithm change is planned.
- Generic enum method instantiation (`sema.cpp`):
  - Add `EnumMethod` to `GenericIdentity::Kind`; update `checkGenericChain` display/template lookup to use `enumTemplates` for enum methods and `structTemplates` for struct methods. Keep `sameTemplate` including kind, template index, and method name.
  - Add `checkEnumMethodGenericChain` and `instantiateEnumMethodTemplate(int enumId, const std::string& methodName, SourceLoc loc)` mirroring the struct method helpers. Validate the concrete owner has `templateOrigin`, find the template method, reject own type parameters, bind the enum template's type parameters to `owner.typeArgs`, build the enum method link name, clone with `cloneFunctionTemplateForInstance`, set `isMethod`, `ownerIsEnum`, `ownerId` (enum id), `ownerName`, and `ownerTemplateIndex`, resolve the instance signature, validate the concrete enum receiver, append the clone to `program_.functions`, cache it as in-progress before queuing `PendingFunctionCheck`, and insert it in `enumMethods_` so recursion resolves to the same clone.
  - Extend `PendingFunctionCheck`/`finishPendingInstance` with an enum-method discriminator so completion/failure updates `enumMethodInstances_`. Reset enum-method maps and chains in `analyze()`.
  - Unused enum template methods never enter `program_.functions`; unused concrete enum instances/methods produce no codegen symbols. Generic enum layouts and match checks stay on existing concrete enum paths.

### Codegen, ABI, ownership, views, and guards

- No new codegen or ABI lowering is planned:
  - Scalar enum receivers use the existing indirect 4-byte scalar parameter path; payload enum receivers use the existing aggregate indirect/pointer path, while by-value enum parameters and returns use existing memory/sret/by-reference lowering.
  - `emitLvalueAddress`/`emitStructValue` already stage `this` for aggregate matching and assignment. Match inside a method uses existing statement/expression match lowering, binding copies, guarded dispatch, and result temporaries. Passing/returning `this` uses existing aggregate call/return paths.
  - `Function::linkName`/explicit generic link names keep method clones internal and unique; reachability follows `Call.symbol`/link names unchanged. Methods named `Main` are excluded by `isMethod`.
- Audit `src/frontend/ownership.cpp`, `src/codegen/codegen.cpp`, and `src/codegen/abi.h` only to prove no owner assumptions exist and to fix a concrete defect if tests reveal one. Expected ownership behavior:
  - The hidden `this` parameter is a borrowed `In`/`Ref` parameter with no owner drop; scalar and payload enums contain no owned buffers. Receiver borrows participate in existing borrow-conflict checks.
  - Pattern bindings in enum methods stay immutable by-value locals; guards are checked after bindings, guarded patterns do not establish coverage, and guard failures follow existing per-variant ownership/view paths. Guards may read `this`/bindings, call functions, and mutate mutable roots; they cannot mutate immutable bindings.
  - Explicit buffer/struct parameters of enum methods keep all existing ownership, moves, drops, and view rules. Local views remain limited to `buffer` and non-generic concrete structs (`E0606`/`E0609` stay unchanged); no enum view support is added.
- Multi-file behavior:
  - Non-generic enum methods are merged in `Program.functions`; generic enum methods remain on templates with namespace/usings and adjusted `ownerTemplateIndex`.
  - Public enum methods are callable across files/namespaces through values; private methods are callable only from the declaring namespace. Ambiguity/duplicate type diagnostics stay those of the enum declaration. Shared builds keep enum method clones internal.

## Work Packages and Dependency Waves

Each package has one accountable specialist and exclusive file ownership. Packages in the same wave have disjoint files. Later waves start only after earlier dependencies are integrated.

### Wave 1 — AST, parser, generics plumbing, driver

**WP1: Enum method syntax and template plumbing** — specialist: `orchestra-implementer` (frontend syntax/generics).

Owned files: `src/frontend/ast.h`, `src/frontend/parser.h`, `src/frontend/parser.cpp`, `src/frontend/generics.h`, `src/frontend/generics.cpp`, `src/driver/driver.cpp`. Do not edit sema, ownership, codegen, tests, or docs.

- Add `EnumDef::methods`, the Function enum-owner discriminator, enum method/variant lookahead and parsing, hidden receiver metadata, generic enum template method retention, post-parse namespace/usings/index assignment, driver index adjustment, generic enum method mangling helper, enum clone method clearing, and clone owner-kind copying.
- Preserve all existing enum, struct, generic, and driver syntax/behavior for programs without enum methods.
- Report files changed and parser edge cases covered (method before/after variants, trailing comma, qualified/generic return types, `GtGt` closers, invalid modifiers).

### Wave 2 — Sema integration and generic instantiation

**WP2: Enum method semantics, resolution, and monomorphization** — specialist: `orchestra-implementer` (frontend types/sema). Depends on WP1.

Owned files: `src/frontend/sema.h`, `src/frontend/sema.cpp`. Do not edit AST/parser/generics/driver, ownership, codegen, tests, or docs.

- Register concrete/template enum methods, validate receivers and collisions, gate struct-owner indexing, resolve instance methods on scalar/payload/generic enum values, diagnose unknown/private/mut/rvalue/type-qualified/type-parameter errors, and rewrite valid calls to ordinary `Call`.
- Implement generic enum method caching, chain/display support, pending-clone completion, substitution re-checking, unused-method behavior, and `E0506`/`E0508`/`E0502` handling.
- Preserve struct methods, enum variants/construction, guards, ownership checking entry points, and C ABI checks. Report files changed, diagnostic code mapping, and any edge not covered.

### Wave 3 — Runtime audit and tests (parallel, disjoint files)

**WP3: Ownership/views and codegen/ABI audit** — specialist: `orchestra-implementer` (runtime/ABI). Depends on WP2.

Owned files: `src/frontend/ownership.cpp`, `src/codegen/codegen.cpp`, `src/codegen/abi.h` (edit only if a concrete defect is found). Do not edit frontend files, tests, or docs.

- Audit hidden `In`/`Ref` enum receivers, `this` match staging/assignment, payload-enum aggregate returns/sret/Windows by-reference paths, scalar enum indirect parameters, borrow/guard flow, and method reachability/export exclusion.
- Verify generic enum method clones use ordinary concrete codegen paths and that unused templates/instances do not emit symbols. Prefer no code change if invariants hold; report exact findings and commands/checks used.

**WP4: Enum method tests, fixtures, apps, and CTest registration** — specialist: `orchestra-implementer` (tests). Depends on WP1/WP2 contract; final execution waits for WP3 integration.

Owned files:
- New unit: `tests/unit/enum_method_tests.cpp`.
- Modified unit: `tests/unit/enum_match_tests.cpp`, `tests/unit/payload_enum_tests.cpp`, `tests/unit/generics_tests.cpp` (repurpose old enum-method rejection assertions and add focused assertions).
- New positive cases: `tests/cases/enum_methods.nife`, `tests/cases/enum_methods_abi.nife`, `tests/cases/generics_enum_methods.nife`, `tests/cases/generics_enum_methods_abi.nife`.
- New app: `tests/apps/enum_methods_app.nife`; modified `tests/applications.py`.
- Repurposed/removed fixtures: `tests/compile_fail/enum_member_method.nife`, `tests/compile_fail/enum_payload_method.nife` (expect `E0403`), and remove/replace `tests/compile_fail/generic_enum_method_unsupported.nife` with real negative cases.
- New compile-fail fixtures covering every new/extended diagnostic path: duplicate method and variant-name collision (`E0402`), private method (`E0404`), mut on immutable/in/read-only receiver (`E0405`), rvalue and type-qualified receiver (`E0406`), read-only `this` assignment (`E0407`), invalid modifiers/field-shaped member (`E0408`), own type parameters on concrete/generic enum methods (`E0508`), method-call type arguments (`E0502`), growing/re-entrant generic enum method instantiation (`E0506`), arity/mode/borrow/type mismatch (`E0331`/`E0360`/`E0363`/`E0310`), field access on enum (`E0412`), and generic-instance invalid body/guard diagnostics. Suggested names: `enum_method_duplicate.nife`, `enum_method_variant_collision.nife`, `enum_method_private.nife`, `enum_method_mut_immutable.nife`, `enum_method_mut_in_param.nife`, `enum_method_readonly_this.nife`, `enum_method_rvalue.nife`, `enum_method_type_receiver.nife`, `enum_method_modifier_export.nife`, `enum_method_modifier_extern.nife`, `enum_method_modifier_static.nife`, `enum_method_field_member.nife`, `enum_method_own_type_param.nife`, `enum_method_type_args.nife`, `enum_method_arity.nife`, `enum_method_mode.nife`, `enum_method_borrow_conflict.nife`, `enum_method_field_access.nife`, `generic_enum_method_unknown.nife`, `generic_enum_method_own_type_param.nife`, `generic_enum_method_cycle_growing.nife`, `generic_enum_method_body_invalid_op.nife`.
- `CMakeLists.txt` only to register `nife_enum_method_tests` / `enum_method_unit` following the existing unit-target pattern (`CMakeLists.txt:236-248`).

Test coverage requirements:
- Unit: parser/AST method metadata, scalar/payload/generic enum methods, hidden receiver `In`/`Ref`, enum owner marker, template method retention and concrete clone clearing; sema lookup/rewrite/borrow/mutability/visibility/collisions/type-qualified and rvalue diagnostics; `this`, no implicit fields (including a program where struct id 0 and enum id 0 coexist to catch owner-id confusion), match bindings/guards inside methods; generic substitution of signatures/bodies/patterns/guards, cache reuse, link-name collision checks (including struct vs enum methods), unused template/method absence, recursive same-instance reuse and growing-chain `E0506`; codegen symbol/reachability checks showing reachable enum method symbols and absent unused/unreachable instances; no `Main`/export leakage; existing guard/ownership/view assertions remain green.
- Positive runtime cases: scalar and payload methods with block/`=>` bodies, `this` and `match (this)` including expression matches, guarded arms, nested payload bindings, recursive/mutual calls, read-only and `mut` methods, whole-receiver assignment, visibility within namespace, struct fields of enum type and implicit struct field receivers, by-value/`in`/`ref` enum arguments and returns, aggregate payload sizes 8/16/24 bytes, nested payload/struct returns, method evaluation order, and internal ABI on Linux and Windows/Wine. Generic cases: `Option<T>`, `Result<T, E>`, owner-parameter signatures (`T UnwrapOr(T)`), generic return types, explicit/inferred construction inside methods, enum field methods, match substitutions, guards, recursion/mutual calls, and ABI returns. App cases: normal run plus multi-file namespace/`using` access, private-method rejection across namespaces, and shared-library wrapper exporting only its plain wrapper name while calling enum methods internally; include buffer/ownership interaction in a method if useful.
- Repurpose old rejection expectations (`E0412` for enum method calls becomes `E0403`) and verify `enum_member_access.nife`, `enum_payload_member.nife`, existing enum/payload/generic C ABI rejection cases, `struct_*`, `method_*`, `match_*`, `memory_view_*`, and guard tests still pass.

### Wave 4 — Documentation and final review/verification

**WP5: Documentation and roadmap sync** — specialist: `orchestra-scribe`. Depends on WP4 verification results.

Owned files: `README.md`, `lib/README.md`, `src/README.md`, `tests/README.md`, `plans/README.md`, `plans/language-completeness.md`, `plans/rust-parity.md`, `CHANGELOG.md`. Do not edit source, tests, or this plan.

- Document enum method syntax, receiver semantics, `this`/match payload access, visibility/collisions/link names, generic enum method rules (`E0508` for own type params), unchanged C ABI rejection, and the diagnostic mapping. Update test tables/counts only from observed verification results, mark methods-on-enums and generic enum methods as supported, and keep match guards/ownership/view limits accurate.
- Run a stale-claim search over active docs/source/tests for "methods on enums", "generic enum methods", "generic enum-method syntax", and old `E0412` method-call expectations; historical plan statements stay historical, active docs must no longer claim deferral.

**WP6: Integrated review** — specialist: `orchestra-reviewer`, no file ownership. Review the integrated diff for parser disambiguation/recovery, owner-kind/index-safety, receiver/borrow/mutability holes, type-parameter substitution and cache/chain bugs, traversal/guard/ownership gaps, link-name/export leaks, stale fixtures, and test gaps. Return findings to the owning package; do not edit files.

**WP7: Final verification** — specialist: `orchestra-verifier`, no file ownership. Run the commands below on the integrated tree, requiring Linux and Windows/Wine where requested, and report exact counts/results and any missing-tool limitation. Do not edit source or tests.

## Verification Commands

Run from the repository root after integration:

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
ctest --test-dir build -R 'enum_method_unit|method_unit|enum_match_unit|payload_enum_unit|generics_unit|ownership_unit|view_unit|match_guard_unit' --output-on-failure
python3 tests/run_tests.py --nifec build/nifec --filter enum_method --require-windows
python3 tests/run_tests.py --nifec build/nifec --filter enum --require-windows
python3 tests/run_tests.py --nifec build/nifec --filter generic --require-windows
python3 tests/run_tests.py --nifec build/nifec --filter payload --require-windows
python3 tests/run_tests.py --nifec build/nifec --filter match_guard --require-windows
python3 tests/run_tests.py --nifec build/nifec --filter method --require-windows
python3 tests/applications.py --nifec build/nifec --require-windows
python3 tests/struct_abi.py --nifec build/nifec --require-windows
python3 tests/libraries.py --nifec build/nifec --require-windows
python3 tests/run_tests.py --nifec build/nifec --require-windows
ctest --test-dir build --output-on-failure
```

Also run the stale-claim and fixture search:

```sh
rg -n "methods on enums|generic enum methods|generic enum-method|enum_member_method|enum_payload_method|generic_enum_method_unsupported" src tests lib README.md plans/README.md CHANGELOG.md
```

Remaining matches must be historical notes or updated expectations, not active deferral claims. If Wine or another required tool is unavailable, `--require-windows` must report the limitation rather than claim Windows proof.

## Acceptance Criteria

1. Scalar enums, payload enums, and generic enum templates accept methods with optional `public`/`private`, optional `mut`, block or `=> expr;` bodies, parameters, and visibility; existing variants/discriminants/layout and programs without enum methods remain unchanged.
2. Read-only enum methods use hidden `Mode::In` receivers and `mut` methods use hidden `Mode::Ref` receivers; calls require lvalue roots, enforce mutability and borrow conflicts, accept `this`/match/pass/return/recursion, and reject rvalues/type-qualified instance calls and read-only receiver assignment with the specified diagnostics.
3. Payload enum methods inspect payloads only through `match (this)`; bindings/guards/exhaustiveness behave as in M3.3/match-guards, no enum fields exist, and `mut` methods can replace the whole receiver value.
4. Enum methods have unique names within an enum, cannot collide with variants, respect namespace/using privacy, use collision-free internal link names (`Namespace.Enum$Method`, generic `Namespace.Enum$g...$Method`), and are never entry points/exports/shared exports/C ABI functions.
5. Generic enum methods use the owning enum's type parameters, are cloned lazily and cached per concrete enum type, substitute signatures/bodies/patterns/guards, reuse ordinary recursion, report `E0506` for growing/re-entrant instantiation, and leave unused methods/instances absent from codegen. Methods with their own type parameters remain `E0508`.
6. C ABI rejection for enums and generic-derived enum types remains exactly `E0391`/`E0393`/`E0385`/`E0507`; method declarations with `export`/`extern`/`static`/`unsafe` report `E0408`.
7. Existing ownership, guard, view, struct-method, enum, payload, generics, and ABI behavior stays green. Updated/repurposed fixtures no longer claim enum methods are unsupported; all new positive, compile-fail, application, and unit coverage passes on Linux and Windows/Wine where required.
8. Documentation and roadmap status match verified behavior, and the plan-only commit contains no implementation edits.

## Assumptions and Risks

### Assumptions

- **Receiver design:** Enum methods use the same hidden pointer receiver as struct methods (`In` for read-only, `Ref` for `mut`); there is no by-value receiver syntax and no static/type-qualified method syntax. This is the conservative, M3.1/M3.3-consistent default.
- **Generics scope:** Methods on generic enums use only the enum's type parameters. Independent method type parameters are rejected everywhere with existing `E0508`, including methods of generic enums; no method-level inference or overload resolution is added.
- **Payload mutation:** Payload enum methods cannot partially mutate payload fields; only whole-`this` assignment and reconstruction are supported. Pattern bindings remain immutable by-value copies.
- **Diagnostics:** Unknown method calls on enum values use `E0403`; `E0412` stays for field/member access and type-path unknown members. Existing enum method-call rejection tests/fixtures are repurposed accordingly. `E0412` is not retired.
- **Codegen reuse:** Concrete enum method clones are ordinary internal functions with existing scalar/aggregate calling conventions; no codegen, ABI, or linker change is expected unless WP3 finds a concrete defect.
- **Method visibility and collisions:** Default visibility is private; method-vs-variant collision is `E0402`; no implicit fields or bare variant names exist in enum methods.
- **Guard/ownership reuse:** Existing guard checking, coverage, ownership CFG, and local-view restrictions apply unchanged inside enum methods; no enum views are added.

### Risks and Mitigations

- **Parser ambiguity between variants and methods:** Named/builtin/generic return types could be mistaken for payload variants. Mitigate with a non-diagnosing lookahead over type tokens (including `GtGt` closers), explicit tests for methods before/after variants, qualified/generic return types, and variant payload/assignments.
- **Struct/enum numeric id collision:** Using `ownerId` with struct-only lookups (`rewriteImplicitField`, `enumPathRootIsValue`, `checkMethodCall`) could silently index an unrelated struct when enum id equals struct id. Mitigate with an explicit owner discriminator, gating every struct-owner lookup, and a unit test where struct and enum ids overlap.
- **Template index/cache collision:** Struct and enum template indices both start at 0; shared maps would alias methods. Mitigate with separate enum-method maps, a `GenericIdentity::Kind::EnumMethod`, and driver/parser `ownerTemplateIndex` offset tests across files.
- **Stale old diagnostics/fixtures:** Existing tests expect `E0412` for enum methods and a deferred generic-enum-method rejection. Mitigate by repurposing known fixtures/assertions and running the stale-claim search.
- **Generic cloning/re-check omissions:** Guards, bindings, nested `Option::<T>` paths, and substituted return/receiver types can be dropped or left with template metadata. Mitigate by cloning through existing `cloneExpr`/`cloneStmt` and re-checking concrete clones, with tests for guarded generic enum methods and nested/recursive instantiations.
- **Receiver ABI or match staging defects:** Scalar enum indirect receivers and payload-enum aggregate receivers use different existing codegen paths. Mitigate with focused Linux/Wine ABI cases (by-value/in/ref parameters/returns, aggregate method returns, `this` matching, hidden receiver plus mixed arguments, sret/by-reference).
- **Unreachable method bloat:** Eagerly materializing all template methods would emit unused symbols. Mitigate by demand-driven instantiation on call, cache-before-check recursion handling, and unit assertions that unused methods/instances have no codegen symbols.
