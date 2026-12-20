# Generics and monomorphization for Nife

## Goal and staging

Add compile-time generic declarations for functions and value structs, with explicit type arguments and conservative argument/field inference, by monomorphizing every reachable concrete instantiation before code generation. The monomorphized output must be ordinary concrete Nife structs, enums, and functions, so layout, copies, aggregate ABI, bounds proofs, register placement, vectorization, inlining, reachability, and ELF/PE emission keep using their existing concrete paths rather than a parallel generic path.

The milestone is staged:

1. **G1 (generic functions, value structs, and methods on generic structs) — landed with tests.** This stage did not depend on M3.3. It adds generic declarations, type substitution, inference, instantiation caching, collision-free internal names, cycle and non-termination diagnostics, generic-owner method instantiation, and C ABI rejection (`E0501`–`E0508`). Commits: `6814c0f`, `ef62ae5`, `6324667`, `87e36de`, `5738222`, `4d6b672`, `44306ae`.
2. **G2 (generic enums).** G2 was gated on M3.3 payload enums and binding patterns landing first. It extends the same template store, substitution, inference, cache, and cycle checks to payload-carrying enums such as `Option<T>` and `Result<T, E>`, reusing M3.3's concrete enum layout and match lowering. Status: **G2 landed and tested.** G2a landed at `58c724b` (generic payload-enum templates, substitution, explicit/inferred construction, scrutinee-driven `match` binding resolution, and removal of the interim generic-enum guard); **WP-G2b codegen/ABI audit complete with no codegen changes**; **WP-G2c tests landed at `b419d66`**; G2c verification passed targeted `--require-windows` runs and the integrated Release check, with the final frontend review still pending.
3. **Documentation and example — landed and synced.** Add one example using `Box<T>`, `Pair<A, B>`, generic functions, and methods on generic structs; `examples/generics.nife` and its CMake target/check are in place, and this documentation sync updates README, library/source/test/example references, roadmap plans, this plan, and the Unreleased changelog. Do not pretend a general `Stack<T>` exists yet: a reusable stack needs owned buffer fields, arrays or slices, and drop/ownership rules, none of which exist in the current language.

No third-party dependency and no IR are introduced. The generic implementation is a frontend pass plus small AST/parser/sema changes. G1 codegen only needed the generic-`Main` entry-point exclusion in `87e36de`; WP-G2b's audit found no G2-specific codegen/ABI changes needed because all concrete clones use existing concrete paths.

## Pre-implementation findings and anchors (historical)

### Syntax and frontend constraints

- `TokenKind` has `Lt`, `Le`, `Gt`, `Ge`, `LtLt`, `GtGt`, and `Colon`, but no `::` and no dedicated angle-bracket pair (`src/frontend/token.h:57-70`). The lexer folds `>>` into `GtGt` before the single-character switch (`src/frontend/lexer.cpp:256-270`, `:272-295`). Therefore a type parser cannot assume each closing `>` is a separate `Gt`; nested types such as `Box<Box<i32>>` will see `GtGt` for the final two closers. Conversely, changing the lexer to stop producing `GtGt` would break the shift expression path, so `GtGt` must stay a lexer token and be split only by the type-argument parser when it is consuming closing angle brackets.
- `parseType` handles builtin names and qualified dotted names, then always returns a placeholder `structType(-1, name)` (`src/frontend/parser.cpp:112-142`). It has no type-argument syntax and no distinction between a type parameter name and a named type. A generic type parameter `T` inside `struct Box<T>` must be resolved in a declaration-local parameter scope before global type lookup.
- Structs, enums, and functions have no type parameters in the AST (`src/frontend/ast.h:169-179`, `:188-196`, `:198-233`). Methods are currently created while parsing a struct body and pushed directly into the file's `Program.functions` (`src/frontend/parser.cpp:320-345`). A method inside a generic struct must instead belong to that struct template and be instantiated with the owner's concrete type arguments; putting it in the concrete function vector before instantiation would make it look like a non-generic method and would emit unchecked template code.
- The parser already parses a function declaration as `returnType name(params) body` (`src/frontend/parser.cpp:397-422`) and expression calls through `Name(...)` and postfix `.Name(...)` (`src/frontend/parser.cpp:653-700`, `:703-725`, `:728-761`). It currently flattens qualified paths in sema (`checkMethodCall`), so explicit type arguments must survive parsing on calls, constructors, and enum paths without changing existing member/method resolution.
- A colon-prefixed type-argument form is not currently possible because `:` is used by ternaries and match arms and `::` is lexed as two `Colon` tokens. Adding longest-match `TokenKind::ColonColon` before the single-character switch is backward compatible: `::` has no existing valid use, while ternary `:` and match `:` behavior remain unchanged.
- The driver copies only the concrete `structs`, `enums`, and `functions` vectors from each parsed file into the combined program (`src/driver/driver.cpp:221-249`, especially `:243-245`). Generic templates need an explicit transfer path; otherwise library and multi-file generic declarations disappear before sema.

### Sema and type-checking constraints

- `Type` compares `kind`, `structId`, `enumId`, and `name` (`src/frontend/ast.h:13-56`). It has no type-parameter identity or type-argument list. `typeName` is also the source of most diagnostics (`ast.h:76-99`). Adding type parameters and parsed generic applications requires updating equality, display names, and the static `Type` initializers, while keeping concrete `Struct`/`Enum` types in the existing id-based shape for codegen.
- `resolveType` starts with `if (!type.isAggregate()) return type;` and then resolves named aggregates through `structs_`/`enums_` (`src/frontend/sema.cpp:111-174`). It must gain template-scope resolution and instantiation requests, and must stop treating a type parameter as an unknown named struct. `resolveStructsAndLayout` and `computeLayout` assume every entry in `program_.structs` is a concrete layout candidate with resolved fields (`sema.cpp:176-217`, `:318-346`); templates must not enter those loops.
- Function signatures are resolved in a separate prepass (`sema.cpp:348-356`). Generic function bodies and signatures cannot be fully type-checked until their type parameters are substituted. The clean fit is to keep templates out of the concrete arrays, instantiate a concrete clone on demand, and let existing sema check the clone as an ordinary function.
- Call lookup currently resolves struct constructors, enum names, free functions, and builtins through `structs_`, `enums_`, and `functions_` (`sema.cpp:673-727`). `checkCall` checks arity and argument modes and returns the function type (`:729-824`), while `checkConstruct` checks positional fields (`:826-848`). Generic calls, constructors, and inference need template lookup paths and concrete instantiation before the existing argument/mode/borrow checks run.
- Method calls resolve a receiver type, look up `(ownerId, methodName)` in `methods_`, validate receiver mutability, rewrite the receiver into argument zero, and turn the node into an ordinary `Call` (`sema.cpp:875-1037`). For a concrete instance such as `Box<i32>`, this mechanism can stay intact if the owner instance exposes its concrete fields and the method template is instantiated per owner instance before lookup. A concrete method clone needs a link name that includes the owner's type arguments; the current `Function::linkName` only emits `Namespace.Owner$Method` (`src/frontend/ast.h:218-228`).
- Concrete struct layout currently rejects `void`/`buffer` fields and computes natural alignment with nested structs and cycle detection (`sema.cpp:176-217`, field validation at `:318-346`). Generic struct instantiation can feed substituted concrete fields through this same layout logic, including `Box<Box<i32>>` (finite) and repeated/mutual layout cycles (must be rejected before unbounded cloning).
- M3.3 payload enums, binding patterns, and match expressions landed (`b1eb11a`, `ec49501`, `33736ed`), replacing the earlier payload-free placeholders and `E0425` behavior; G2a at `58c724b` now reuses those concrete enum layout, construction, match, and internal ABI paths for generic payload-enum clones.
- C ABI checks already reject enums and non-numeric struct fields in exports/native declarations and use `checkNumericStruct` (`sema.cpp:254-316`, `:1610-1730`). Generic declarations and generic-derived types need an earlier, explicit boundary rejection so no generic instance is accidentally treated as a numeric-only C struct.
- Existing analysis order and entry-point selection live in `Sema::analyze` (`sema.cpp:1735-1877`), and `checkFunction` performs body checks, C boundary checks, and local slot accounting (`sema.cpp:1610-1733`). Templates must be excluded from normal layout/signature/body loops, exports, shared-library export counts, and `Main` selection; only concrete clones should pass through them.
- Diagnostics are plain `code`/`message` pairs with source location (`src/support/diagnostics.h:10-46`), so an instantiation trace should be carried as message context or metadata on the clone; no new diagnostic note channel is required.

### Code generation, ABI, and optimization constraints

- `Codegen::generate` builds its function table from `program_.functions`, discovers `Main` and exports, then schedules only functions reachable from those roots (`src/codegen/codegen.cpp:5293-5335`). If monomorphization appends only concrete clones to the existing concrete vectors and never templates, codegen can use unchanged reachability and emission. This is also the main guarantee against unused-instantiation bloat: unused generic declarations are never clones, and unreachable concrete clones are filtered by the existing scheduling walk.
- Codegen obtains layouts and definitions by concrete `structId` (`defOf` and `sizeOf`, `src/codegen/codegen.cpp:192-218`), constructs concrete structs from `StructDef` fields (`:335-374`), copies concrete values for assignments/calls (`:374-403`), and emits aggregate calls using concrete argument/return types (`:1933-2030`). A monomorphized struct is an ordinary `StructDef` with concrete field types and layout; no generic type can reach these functions.
- Calls are emitted by `Function::linkName()` and native names (`src/codegen/codegen.cpp:1811-1825`), while external/import symbols do not include internal generic names. Monomorphized generic functions and generic-owner methods must use collision-free internal names and must never be exported.
- The aggregate ABI helpers remain keyed by concrete `StructDef` and field sizes (`src/codegen/abi.h:113-180`, `:197-270`); System V INTEGER/SSE/MEMORY classification and Windows direct-size/by-reference/sret behavior require no generic concept once the concrete instance exists.
- Inlining explicitly inspects concrete function/parameter types and rejects methods/external/unsafe/export/aggregate-return/buffer-return cases (`src/codegen/codegen.cpp:3207-3256`). Monomorphized concrete functions should flow through this unchanged, so a scalar generic instance may inline when eligible and an aggregate/indirect instance will not.
- Loop register allocation, bounds proofs, vectorization, and mutation/effect scans are member-type driven (`countLoopUses` at `src/codegen/codegen.cpp:405-437`; proof/call invalidation paths around `:2559-2798` and `:5293-5335`). Concrete clones preserve existing conservative rules. Tests must exercise generic scalar loops, generic aggregate locals/returns, and generic calls inside bounds-checked loops to catch accidental assumptions.

### Tests, libraries, and documentation constraints

- Unit targets are registered explicitly in `CMakeLists.txt`, with `method_unit`, `enum_match_unit`, and `generics_unit` as the closest patterns. New positive cases are auto-discovered from `tests/cases/*.nife` by `tests/run_tests.py`, compile-fail cases from `tests/compile_fail/*.nife`, and both targets are compiled/run by default (`tests/README.md` documents the layout). CTest now registers 21 default targets (11 C++ unit targets including `generics_unit`, and 10 Python-driven targets).
- Application harness behavior is multi-file and shared-library aware (`tests/applications.py:316-402`, `:480-496`), and library/example checks compile and run selected examples (`tests/libraries.py:89-130`). These are the right places for multi-file generic lookup, shared wrapper symbol checks, and the example smoke run.
- The language reference, README, source/test/example guides, language-completeness/rust-parity roadmaps, and Unreleased changelog now document G1 and G2, the G2c coverage, and the remaining ownership/container limits as updated by WP-D1.
- The reusable libraries store collections in `buffer` allocations and manipulate them with offsets (`lib/IntList.nife:1-55`, `lib/Queue.nife:1-60`). A generic value container such as `Stack<T>` cannot safely own storage until owned buffer fields, arrays/slices, and drop rules exist; adding one now would be a fake or buffer-leaking API. G1/G2a therefore add an example and tests, not a new library module.

## Scope and concrete language rules

### G1 declarations and type syntax

- Struct declarations: `struct Box<T> { public T Value; ... }`, `struct Pair<A, B> { public A First; public B Second; }`. Type parameters are a non-empty comma-separated list of identifiers after the struct name. No bounds, constraints, defaults, variance annotations, or const parameters are accepted.
- Function declarations: `T Identity<T>(T value)`, `Pair<A, B> MakePair<A, B>(A first, B second)`. Type parameters follow the function name and precede the parameter list. Generic `Main` is never an entry point.
- Methods declared inside a generic struct use the owning struct's type parameters; they do not declare their own angle-bracket list in G1. `Box<T>.Get`, `Set`, implicit field access, `this`, `mut` receivers, recursion, visibility, and nested-field receivers follow M3.1 after the owner is substituted. A method with its own type parameters (for example `T Convert<U>(U value)`) is rejected with the deferred-generic-methods diagnostic.
- Type positions accept named type arguments: `Box<i32>`, `Pair<i32, str>`, `Box<Box<i32>>`, and qualified names such as `Helpers.Pair<Box<i64>, str>`. Type arguments are parsed only by the type parser; nested `>>` tokens are split into two closing angle brackets there without changing expression shifts.
- Explicit type arguments on expressions use a turbofish form: `Identity::<i32>(42)`, `Box::<i32>(41)`, `Helpers.Box::<i32>(41)`, and for G2a generic enums `Option::<i32>.Some(41)` / `Option::<i32>.None`. A plain `<...>` after an expression name is never accepted as type arguments; it stays comparison syntax. This is the concrete choice that avoids breaking expressions such as `a < b`, `a >> 1`, and chained comparisons. `::<...>` is the only new expression syntax and requires the new `ColonColon` token.
- Type-parameter names must be identifiers that are distinct within a declaration, are not builtin type names (`i32`, `i64`, `u32`, `u64`, `f32`, `f64`, `bool`, `void`, `str`, `buffer`, `string`, including aliases `isize`/`usize`), and do not conflict with the declaration's own name. A template body sees its own type parameters before namespace/using lookup; type-parameter shadowing of an unrelated namespace type is allowed only inside that declaration and must be diagnosed if duplicated.
- Generic declarations may be `public` or `private` with the existing namespace visibility rules. `using` directives captured on the template are used when instantiating its types and body. `export` or `extern` on a generic declaration is parsed but rejected by sema as described below. `impl`/`interface` remain on their existing `E0210` path.

### Value type arguments and substitution rules

- Allowed concrete type arguments are `i32`, `u32`, `i64`, `u64`, `f32`, `f64`, `bool`, `str`, concrete struct instances (including nested generic instances), and, in G2a, concrete enum/payload-enum instances. `void` and `buffer` are rejected with the invalid-type-argument diagnostic. Generic functions are not first-class values, so a generic function or uninstantiated template cannot be a type argument.
- `str` is allowed because current struct fields already permit non-owning `str` and copy its pointer value without a drop. No generic type argument or generic struct field may be `buffer` in this milestone. This deliberately keeps generic substitutions free of moves, drops, and ownership transfer; generic functions may still take ordinary `in`/`ref buffer` parameters alongside their type parameters because those use the existing buffer rules unchanged.
- Type parameters are invariant and nominal. `Box<i32>` and `Box<i64>` are distinct struct types with distinct layouts and symbols even if their field layouts happen to have equal sizes. There are no implicit conversions between different instantiations, no structural equivalence, and no implicit generic-to-concrete conversion.
- After substitution, generic struct fields follow existing field rules: scalar, `str`, enum, or nested concrete struct, with `void`/`buffer` rejected by the same concrete field validation. Concrete instances use existing natural alignment, maximum alignment 8, zeroed padding, value copies, and aggregate ABI rules. `Box<Box<i32>>` is finite and valid.
- Generic function and method bodies are type-checked after substitution, once per concrete instantiation. There are no declared trait bounds; an operation is legal for an instantiation exactly when the existing language rules accept it for that concrete type (for example `==` works when the substituted value is numeric, bool, enum, or `str`, and fails with the existing operator diagnostic when it is a struct). Diagnostics point at the template source location and include the instantiation context; failed instantiations do not suppress other instantiations. This is intentionally per-instantiation checking, not overload resolution, specialization, or SFINAE.

### Inference rules

- Explicit type arguments must cover the complete type-parameter list, or be omitted entirely. Partial explicit lists are rejected with the type-argument arity diagnostic. Explicit arguments are checked for arity, kind, and concrete resolution before checking call arguments.
- Without explicit arguments, infer all type parameters from value arguments for functions and from positional field values for struct constructors (and payload variant values in G2). Inference operates by structural unification of parameter/field type patterns against the concrete argument types. Nested patterns such as a parameter of type `Box<T>` unify with an argument type `Box<i32>` or a constructor expression whose inferred type is `Box<i32>`, binding `T = i32`; `Pair<T, U>` unifies both fields independently and reports conflicting bindings for repeated parameters.
- Argument expressions used for inference are checked in the ordinary way. A parameter position whose type is already concrete after explicit substitution or contains no type parameters is checked with that expected type so existing literal adaptation (for example an integer literal passed to an `i64` parameter) is preserved. A position whose type contains unresolved type parameters is checked without an expected type; untyped integer/float literals therefore keep their existing default rules (`i32`/`f64`) unless explicit arguments or a concrete parameter type supplies context. This is conservative and avoids bidirectional/expected-return inference.
- Inferred bindings must be complete and consistent. A type parameter that remains unbound (return-only parameters, empty generic argument lists, a payloadless generic enum variant without explicit arguments) reports an inference-failure diagnostic requiring explicit `::<...>`. Conflicting bindings for one parameter report an inference-conflict diagnostic. There is no inference from the expected variable/return type, no inference from an enclosing comparison, and no default type argument.
- For an inferred call or constructor, after the concrete instance is chosen, every argument is checked for type compatibility against the substituted parameter/field type, argument mode, and borrow conflicts. Arguments already checked with a concrete expected type are not re-diagnosed; arguments checked without context are validated against the concrete type once.

### Template instantiation, caches, and mangling

- Parsed generic declarations are stored separately from concrete declarations. Add template records (or an equivalent template-only AST structure) and separate `Program` template vectors for structs, enums, and functions. A generic struct template retains its method templates rather than inserting them into the concrete function vector. Non-generic declarations keep their existing vectors and paths byte-for-byte.
- During `Sema::analyze`, register template names alongside concrete struct/enum/function names with the existing namespace, visibility, ambiguity, and builtin-conflict rules. Validate declaration-level structure (type-parameter list, duplicate fields, duplicate methods, field/method name collisions, empty struct/enum rules) without type-checking template bodies. Templates are excluded from concrete layout, signature resolution, body checking, entry-point selection, export collection, shared-export counts, and C ABI allowlist walks.
- Instantiate on demand from concrete roots (`Main`, exports, and non-generic concrete functions check their bodies) and recursively from concrete clones. A fresh concrete `StructDef`, `EnumDef` (G2), or `Function` clone is created, deep-cloned from the template, with every type parameter replaced by its concrete type argument in field types, parameters, return types, local declared types, casts, generic paths, and enum payload/binding types as applicable. Sema-resolved ids/symbols are cleared on the clone and recomputed by normal checking. Concrete instances are appended to the existing `program_.structs`/`program_.enums`/`program_.functions` vectors so codegen sees ordinary concrete nodes.
- A cache keyed by `(template identity, canonical concrete type-argument list)` guarantees one concrete clone per template and argument tuple. Instantiation state is tracked as in-progress, complete, or failed; the cache entry is inserted before checking the clone's body so ordinary recursion (`Sum<T>` calling `Sum<T>`) resolves to the same instance and is checked once. Different instantiations of the same template are separate clones and separate cache entries.
- Ordinary recursive generic functions and finite nested types are allowed. An instantiation chain that re-enters the same template with a different type-argument key while that template is already active is rejected as non-terminating polymorphic recursion, even if the new key is larger (for example `Loop<T>` requiring `Loop<Box<T>>`). Direct or mutual layout recursion that depends on its own size (`Node<T>` containing `Node<T>` or mutually recursive concrete layouts) is rejected with the recursive-instantiation diagnostic before layout can recurse indefinitely. Existing concrete layout cycle handling remains a defensive backstop.
- Mangling is deterministic, structural, and collision-free, using `$`, which user identifiers cannot contain. Encode concrete types as: `B` bool, `I` i32, `U` u32, `L` i64, `Q` u64, `F` f32, `D` f64, `S` str; a struct instance as `T<length>:<qualifiedTemplateName><argCount>:<encodedArgs...>`; an enum instance as `E<length>:<qualifiedTemplateName><argCount>:<encodedArgs...>`. Length and count prefixes make concatenation unambiguous. A generic function link name is `qualifiedName$g<argCount>$<encodedArgs...>`; an instantiated method on a generic owner is `qualifiedOwner$g<argCount>$<encodedArgs...>$<methodName>`. Non-generic function and method link names remain exactly as today. Example: `Box<Pair<i32, str>>` encodes as `T3:Box1:T4:Pair2:IS`. These names are internal only and are never emitted as export names.
- Concrete instances carry their template origin and concrete type arguments as metadata for diagnostics, cache lookup, and mangling. They are not exposed as user-visible type declarations for lookup; lookup maps continue to point to templates. `Type.name` for concrete instances renders display names such as `Box<i32>` so diagnostics distinguish instantiations.
- Runtime and codegen behavior are inherited from the concrete clone. A generic struct instance is a normal value struct: copy by value, zeroed padding, no automatic struct equality/ternary/cast, existing `in`/`ref`/by-value rules. A generic function instance is a normal function: existing argument evaluation order, borrow checking, aggregate ABI, bounds proof invalidation, register placement, vector eligibility, and inliner eligibility. No automatic drop hooks exist because no owned type can be a type argument; buffers in generic functions remain explicit parameters with existing ownership rules.

### Methods on generic structs

- Methods declared inside a generic struct template are instantiated per concrete owner type. Instantiate a method lazily on first reference, cache it by `(concrete owner instance id, method template/name)`, and rewrite valid calls to the existing `Call` form with the hidden concrete receiver (`Mode::In` or `Mode::Ref`) as argument zero. Recursive and mutually recursive calls within a method clone resolve through the same cache; uninstantiated methods produce no clone, no body check, and no codegen.
- Concrete receiver type checking, implicit fields, `this`, visibility, field/method collision rules, `mut` receiver checks, borrow conflicts, and rvalue receiver rejection remain owned by the existing M3.1 logic after owner substitution. `ownerId` on a method clone points at the concrete owner instance, so field lookup and implicit field rewriting see concrete fields.
- Methods on generic structs do not have their own type-parameter list in G1. Generic methods with independent type parameters remain deferred.

### Generic enums (G2a, on M3.3)

- With M3.3 payload enums and binding patterns integrated, enum declarations accept the same type-parameter list: `enum Option<T> { None, Some(T) }`, `enum Result<T, E> { Ok(T), Err(E) }`. Payload types and discriminants follow M3.3 rules; payload fields may use the enum's type parameters and nested generic types. Buffer payloads remain rejected by the existing field rules and the G1 type-argument restriction.
- A concrete enum instance is created by substituting the enum template's type parameters into its payload variants, tag/discriminant metadata, and layout. It is appended to `program_.enums` as an ordinary concrete payload enum and reuses M3.3 layout, internal aggregate/return ABI, copying, and match lowering. No generic-specific codegen branch is added.
- Explicit generic enum variant construction uses `Enum::<T>.Variant(args)` (qualified forms allowed). A template variant with payload args may omit explicit arguments when all type parameters can be inferred from the payload values. A payloadless variant such as `Option.None` requires explicit arguments (`Option::<i32>.None`), because there is no expected-type inference; only match patterns get their concrete enum type from a scrutinee. Qualified and `using`-resolved enum lookup follows existing rules.
- Match patterns use the scrutinee's concrete enum instance to resolve the enum template and substitute binding types; `Option.Some(x)` against an `Option<i32>` scrutinee binds `x` as `i32`. Exhaustiveness, arm scopes, `alwaysReturns`, bindings, and pattern diagnostics stay M3.3's. Generic enum methods remain deferred with enum methods generally.
- Generic enum payload layout cycles and growing polymorphic instantiations use the same recursive-instantiation diagnostic (`E0506`) as G1. G2a removes the interim generic-enum guard; no test expects an interim rejection anymore.
- Generic enums remain rejected at export/extern/shared C boundaries under the same rule as generic struct instances. They are usable internally by exported wrappers, with only the wrapper's plain name exported.

### Export, extern, and shared-library boundaries

- A generic function or method cannot be `export` or `extern`; reject at declaration with the generic C ABI boundary diagnostic. A non-generic `export`/`extern` function whose parameter or return type is any concrete instance derived from a generic struct or generic enum is also rejected with that diagnostic, even when its fields would otherwise be numeric-only. This includes a non-generic struct whose fields transitively contain a generic instance. This conservative rule avoids inventing a C naming/layout contract for generic types before one is designed.
- Exported non-generic wrappers may instantiate and call generic functions/structs internally. Their concrete clones are scheduled only through the existing reachability graph and remain internal symbols; no generic mangled name appears in ELF `.dynsym` or PE `.edata`.
- Generic `Main` declarations are excluded from entry-point lookup. A program with no non-generic `public i32 Main()`/`public void Main()` continues to report the existing missing/duplicate entry-point diagnostics; shared builds still require at least one non-generic export.

### Diagnostics

Use new, unused `E05xx` codes; do not renumber existing diagnostics. Existing `E0310` type mismatches, `E0331` arity, `E0360`-`E0363` modes/borrows, `E0380`-`E0397` ABI/export rules, and `E0401`-`E0425` methods/enums remain unchanged.

| Code | Condition |
| --- | --- |
| `E0501` | Invalid type-parameter declaration: duplicate parameter name, builtin/type-name conflict, malformed/empty list, or type parameter shadowing the declaration itself. |
| `E0502` | Wrong number of type arguments, generic declaration used without required arguments, or explicit type arguments on a non-generic function/struct/enum. |
| `E0503` | Invalid type argument kind: `void`, `buffer`, or an unresolved/escaping type parameter used where a concrete value type is required. |
| `E0504` | Type-parameter inference is incomplete: one or more parameters remain unbound and explicit arguments are required. |
| `E0505` | Conflicting inferred bindings for the same type parameter, or an inferred argument list that cannot be made consistent. |
| `E0506` | Non-terminating or recursive generic instantiation: concrete layout cycle or polymorphic recursion that grows/re-enters a template with different type arguments. |
| `E0507` | Generic declaration or generic-derived concrete type used at an `export`, native `extern`, or shared C ABI boundary. |
| `E0508` | Method with its own type parameters requested before generic methods are supported. |

Message text should include the concrete instantiation or parameter name, for example `cannot infer type parameter 'T'; supply explicit type arguments with '::<...>'` or `recursive generic instantiation of 'Node<T>' with different type arguments`. Diagnostic locations stay on the template source location; append the instantiation context in the message rather than changing the diagnostic printing API. G2a removed the interim generic-enum guard, leaving `E0501`–`E0508` as the generic diagnostics.

## Work packages and dependency waves

Each package has one accountable specialist and disjoint file ownership within its wave. Waves run in order; packages in the same wave may run concurrently. The conductor owns integration, resolves cross-package interface questions, and runs final acceptance.

### Prerequisite gate (not a package in this plan)

M3.3 payload enums and binding patterns must be implemented and integrated before Wave 4 (G2). G1 Waves 1-3 must not modify M3.2/M3.3 enum payload diagnostics or existing `E0425` tests. If M3.3 is unavailable, stop after the G1 wave and report G2 as blocked rather than emulating payload enums in generic code.

### Wave 1 — G1 syntax and templates (landed)

**WP-G1a: G1 token, AST, parser, and template transfer — landed** — specialist: `orchestra-implementer` (frontend syntax).

Owned files: `src/frontend/token.h`, `src/frontend/lexer.cpp`, `src/frontend/ast.h`, `src/frontend/parser.h`, `src/frontend/parser.cpp`, `src/driver/driver.cpp`. Do not edit `sema*`, `generics*`, codegen, tests, CMake, or docs.

- Add `ColonColon` with longest-match lexing before single `:`; keep `Lt`/`Gt`/`GtGt` behavior unchanged.
- Extend `Type` for type-parameter references and parsed type-argument lists, update equality/display/static constants, add expression type-argument fields, declaration type-parameter/template metadata, template method ownership metadata, and explicit/mangled link-name support. Add separate `Program` template vectors and transfer them in the driver and parser's namespace/usings assignment.
- Parse type-parameter lists after struct/enum/function names; store generic declarations in templates; parse `::<TypeArgs>` in calls/constructors/qualified paths and generic enum variant paths without changing comparison parsing; split `GtGt` only inside type-argument closing; preserve existing method parsing for non-generic structs and attach methods to generic struct templates. Reject methods with their own type-parameter lists in the parser or leave them for sema's `E0508` diagnostic.
- Preserve existing syntax diagnostics and existing non-generic AST shapes/link names. Add structural `E0501`/syntax checks needed before sema.
- Report exact files changed, grammar edge cases, and whether any existing parser behavior changed.

### Wave 2 — G1 monomorphization and sema (landed)

**WP-G1b: G1 template engine and sema integration — landed** — specialist: `orchestra-implementer` (frontend types/monomorphization).

Owned files: new `src/frontend/generics.h`, new `src/frontend/generics.cpp`, `src/frontend/sema.h`, `src/frontend/sema.cpp`, `CMakeLists.txt` (only add `src/frontend/generics.cpp` to `nife_core`). Do not edit AST/parser/token/lexer, codegen, tests, or docs.

- Implement template registration/conflict checks, type substitution, type canonicalization and mangling, concrete instance caches, deep clone with sema-result reset, instantiate-in-progress state, recursive/polymorphic-recursion detection, and concrete layout invocation.
- Extend type resolution and call/constructor/method lookup with template scopes, explicit argument resolution, conservative value-argument/field inference, concrete compatibility checks, and method-on-generic-struct instantiation. Rewrite generic calls/constructors/method calls to concrete ids/symbols/link names. Keep concrete layout/ABI/body checking on existing paths.
- Exclude templates from concrete prepasses, entry points, exports, shared checks, and C ABI checks. Add generic declaration/instantiated-type rejection at export/extern boundaries, buffer/void type-argument rejection, and new diagnostics; G2a removes the interim generic-enum guard. Preserve existing enum/payload diagnostics.
- Confirm unused templates/instances do not get body-checked or materialized; report cache keys, generated instance counts, and any sema assumptions that needed adjustment.

### Wave 3 — G1 codegen audit and tests (landed)

These packages run in parallel; their owned files are disjoint.

**WP-G1c: G1 concrete-clone codegen and ABI audit — completed in `87e36de`** — specialist: `orchestra-implementer` (codegen/ABI).

Owned files: `src/codegen/codegen.cpp`, `src/codegen/abi.h`. Do not edit frontend, tests, CMake, or docs.

- Audit and, only where required, harden codegen for generic concrete clones: template vectors must not enter `Codegen::generate`; concrete clones must resolve by struct/function id and link name; reachability must schedule only concrete clones reachable from `Main`/exports; duplicate internal symbols must be impossible; aggregate size/classification/copy/return/argument paths must use concrete instance layouts unchanged.
- Verify inline eligibility, loop register exclusions, bounds/proof invalidation, vector eligibility, and method exclusions stay type-driven for scalar and aggregate generic instances. Do not add generic-name or generic-keyword special cases. Prefer no code change if the concrete-clone invariant holds; report exact commands and whether files changed.

**WP-G1d: G1 tests, application checks, example, and CTest wiring — landed** — specialist: `orchestra-implementer` (tests).

Owned files: new `tests/unit/generics_tests.cpp`, new `tests/cases/generics_*.nife`, new `tests/apps/generics_*.nife` (and any new helper source for multi-file tests), new `tests/compile_fail/generic_*.nife`, `tests/unit/struct_abi_tests.cpp` (only if extending classifier assertions), `tests/applications.py`, `tests/libraries.py`, new `examples/generics.nife`, `CMakeLists.txt` (register `nife_generics_tests`/`generics_unit` and `nife_example(generics)` only). Do not edit frontend, codegen, or Markdown docs.

- Unit tests: parser/AST for type parameters, nested type arguments and `GtGt` splitting, turbofish calls, qualified constructors, and comparison/shift non-regression; sema substitution, concrete type distinctness, cache/one-instance behavior, unused template absence, nested `Box<Box<i32>>`, layout sizes/offsets/alignment, method clone metadata/link names, inference success/failure/conflict, recursive and polymorphic-recursion diagnostics, collision-resistant mangling (similar names, namespaces, nested args, methods), and ABI classifier assertions for concrete generic instances. Include a codegen-module assertion that unused templates/instances do not appear as emitted function symbols while reachable instances do.
- Positive cases on Linux and Windows/Wine: generic structs/constructors/inference/explicit args; nested generic structs/fields; copies, padding, `in`/`ref`, by-value parameter/return ABI including mixed integer/float, hidden sret, and Windows direct/by-ref sizes; generic functions with scalar/enum/str/struct type arguments, recursion, and explicit-vs-inferred calls; methods on generic structs including implicit fields, `mut` receivers, nested-field receivers, and recursion; generic loops/bounds interactions; multi-file public/private/using lookup; shared wrapper whose only exported symbol is the non-generic wrapper while internal generic instances are called.
- Compile-fail coverage for every final G1 diagnostic: duplicate/invalid type parameter (`E0501`), wrong/missing/unexpected type arguments (`E0502`), `void`/`buffer` type argument (`E0503`), incomplete inference (`E0504`), conflicting inference (`E0505`), layout cycle and growing polymorphic recursion (`E0506`), generic function `export`/`extern` and generic-derived export/extern signatures (`E0507`), generic method with own type parameters (`E0508`). Also cover generic constructor arity/type mismatch using existing `E0335`/`E0310` where appropriate, assigning `Box<i64>` to `Box<i32>` (`E0310`), a generic body operation that is invalid after a particular substitution (such as `T AddOne<T>(T x) => x + 1` instantiated with a struct, existing operator diagnostic), and a generic struct with a direct `buffer` field rejected by the existing field rule in addition to `Holder<buffer>` (`E0503`). No test expects an interim generic-enum rejection; G2a removes that guard.
- Add `examples/generics.nife` using `Box<T>`, `Pair<A, B>`, generic helpers, and methods on generic structs; wire it into `tests/libraries.py` compile/run checks and CMake's example target. Extend `tests/applications.py` for multi-file generic lookup and the shared-wrapper symbol check. Unit tests must also confirm that an instance referenced only from a non-generic function unreachable from `Main`/exports is not emitted as a codegen symbol. Keep `tests/README.md` for the documentation package.

### Wave 4 — G2 generic enums (G2a landed at `58c724b`)

**WP-G2a: G2 generic payload enums — landed at `58c724b`** — specialist: `orchestra-implementer` (frontend generics/enums).

Owned files: `src/frontend/ast.h`, `src/frontend/parser.h`, `src/frontend/parser.cpp`, `src/frontend/generics.h`, `src/frontend/generics.cpp`, `src/frontend/sema.h`, `src/frontend/sema.cpp`. Do not edit lexer/token (unless integration with M3.3 requires an existing token change; then coordinate through the conductor), codegen, tests, or docs.

- Rebase on the integrated M3.3 enum AST/layout/match/binding implementation. Enable enum type-parameter templates, substitute payload variant types and discriminants, instantiate concrete payload enums into `Program.enums`, and reuse M3.3 layout/ABI/match/exhaustiveness paths.
- Support `Enum::<T>.Variant(args)` explicit construction, payload-driven inference when all parameters bind, explicit-required failure for payloadless/unbound variants, and scrutinee-driven variant/binding resolution in `match`. Reject generic enum derived types at export/extern boundaries with `E0507`; reject recursive/growing instantiations with `E0506`; keep enum methods deferred.
- The interim generic-enum guard is removed. G2a landed at `58c724b` with concrete enum instances appended to `program_.enums`; substitution points are variant payload types and discriminants. No M3.3 assumptions required adjustment in G2c.

### Wave 5 — G2 codegen audit and tests (G2b and G2c complete)

These packages run in parallel; their owned files are disjoint.

**WP-G2b: G2 concrete payload-enum codegen/ABI audit — complete; no codegen changes** — specialist: `orchestra-implementer` (codegen/ABI).

Owned files: `src/codegen/codegen.cpp`, `src/codegen/abi.h`. Do not edit frontend, tests, CMake, or docs.

- Completed audit: no changes to `src/codegen/codegen.cpp` or `src/codegen/abi.h`; concrete generic enum clones use M3.3's payload tag/payload layout, internal memory/sret/reference passing, nested generic enum fields, and match lowering exactly like non-generic payload enums. No generic template reaches codegen and no export symbol is generated for generic enum instances; WP-G2c unit and runtime tests cover these invariants.

**WP-G2c: G2 generic enum tests — landed at `b419d66`** — specialist: `orchestra-implementer` (tests).

Owned files: new `tests/cases/generics_enums.nife`, new `tests/compile_fail/generic_enum_*.nife`, `tests/unit/generics_tests.cpp` (append G2 cases), and `tests/applications.py` only if a shared enum-wrapper runtime check is needed. Do not edit frontend/codegen/docs or G1-owned source files already in the repository unless adding only new test files.

- Landed at `b419d66`: expanded `tests/cases/generics_enums.nife` covers `Option<T>`, `Result<T, E>`, `Tagged<T>`, `Unit<T>`, `Holder<T>`, `PairResult<A, B>`, `Wrap`, nested `Option<Option<i32>>`, `Box`/`Pair` payloads, payload substitution, explicit/inferred construction, payloadless explicit construction, exhaustive/payload-binding match, statement and expression match, and internal payload aggregate ABI through Linux and Windows/Wine runtime checks.
- Added 28 `generic_enum_*` compile-fail cases (76 generic compile-fail files total) covering generic enum arguments (`E0502`), payloads/type args (`E0426`/`E0503`), inference (`E0504`/`E0505`), layout/growing/mutual/wrapper cycles (`E0506`), export/extern/transitive boundaries (`E0507`), type parameters (`E0501`), direct calls (`E0416`), match binding arity/exhaustiveness (`E0429`/`E0423`), and unsupported enum method access (`E0412`). Preserved all existing M3.2/M3.3 tests and expectations, including `enum_unsupported.nife` and `match_payload_pattern.nife`. `tests/unit/generics_tests.cpp` adds G2 template/instance substitution, clone/cache/id/display-name, payload layout/alignment/discriminant/offset, match binding types, ABI classifier (System V `MEMORY` and Windows non-direct), shared-wrapper export, and codegen symbol checks; `tests/applications.py` shared `GenericApi` wrapper now builds and matches `Option`/`Result` enums.

### Wave 6 — documentation (G1/G2 finalized and synced)

**WP-D1: Generics documentation and status updates — synced for G1/G2** — specialist: `orchestra-scribe`.

Owned files: `README.md`, `lib/README.md`, `tests/README.md`, `src/README.md`, `examples/README.md`, `plans/language-completeness.md`, `plans/rust-parity.md`, `plans/README.md` (add/link the generics plan if that index is maintained). Do not edit source, tests, examples code, or CMake.

- Document syntax, explicit `::<...>` calls, inference rules and literal defaults, per-instantiation checking/no bounds, internal mangling, methods on generic structs, generic enum G2 behavior, C ABI restrictions, diagnostics `E0501`-`E0508`, and honest limits: no traits/bounds/interfaces, no generic methods with own parameters, no generic enum methods, no const generics, no buffer/owned generic arguments or fields, no `Stack<T>` yet, no generic C exports.
- Update test tables/counts and the example list only with observed results from the integrated run. Update language-completeness/rust-parity status to say generics G1 and G2 are supported only when the corresponding tests passed on both targets; leave future owning/generic-container work in the roadmap.
- Mention that existing user-visible struct/enum/function syntax and non-generic ABI remain unchanged.

### Wave 7 — verification and review (verification passed; final frontend review pending)

**WP-V1: Integrated verification — completed at `09c045e`** — specialist: `orchestra-verifier`; no file ownership.

Run the commands below after all code/tests/docs are integrated, record exact outputs and test counts, and report failures with the first failing command and artifact. Do not modify source.

**WP-R1: Integrated review** — specialist: `orchestra-reviewer`; no file ownership.

Review the full integrated diff for type-substitution bugs, cache/state leaks, recursive instantiation holes, template leakage into codegen/ABI/export paths, diagnostic/regression risks, and missing tests. Return findings with file/line evidence for the conductor to assign to the owning package. Re-run affected checks after fixes; only then close the milestone.

## Verification commands

From repository root, after each stage and at final integration:

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
ctest --test-dir build -R generics_unit --output-on-failure
python3 tests/run_tests.py --nifec build/nifec --filter generic --require-windows
python3 tests/applications.py --nifec build/nifec --require-windows
python3 tests/libraries.py --nifec build/nifec --require-windows
python3 tests/struct_abi.py --nifec build/nifec --require-windows
cmake --build build --target example_generics
```

Run the generated Linux example directly and the Windows example through Wine as part of the example/library check. Final suite:

```sh
ctest --test-dir build --output-on-failure
```

WP-G2c verification passed with `--require-windows`: `run_tests.py --filter generic --require-windows` reported 189 checks, `--filter payload` 103, and `--filter enum` 223; `tests/applications.py --require-windows` and `tests/libraries.py --require-windows` passed Linux and Windows/Wine. The clean integrated Release build at `09c045e` passed 20/21 default CTest targets with Wine disabled (`integration` 630 checks), and `struct_interop` passed separately with Wine. The final frontend review remains pending. When Wine or MinGW is unavailable, use `--no-windows` only for local compile checks and record Windows/Wine execution as unverified; do not claim both-target completion.

## Acceptance criteria

1. **Syntax is unambiguous.** Generic declarations, nested type arguments including `Box<Box<i32>>`, qualified type arguments, explicit `::<...>` calls/constructors, and G2 enum paths parse. Existing comparisons, shifts (`>>`), ternaries with `:`, match `:`, and method/namespace paths keep their old parse and behavior; non-generic programs and symbols are unchanged.
2. **Substitution and checking are per concrete instance.** Two instantiations such as `Box<i32>` and `Box<i64>` are distinct types with independent layouts and symbols. Generic bodies, methods on generic structs, and G2 payload variants are checked after substitution. No type parameter or template node reaches codegen, layout prepasses, entry-point selection, or exports.
3. **Inference is conservative and deterministic.** Explicit arguments check arity/kind and substitute before argument checking. Value arguments/fields infer complete consistent bindings, nested generic patterns unify, conflicting bindings fail with `E0505`, and unbound parameters fail with `E0504` requiring explicit arguments. No expected-return inference or implicit conversions are introduced.
4. **Instantiation is cached and terminating.** One concrete clone exists per template and concrete argument tuple; ordinary recursion reuses the active cached instance; finite nesting is accepted; direct/mutual layout cycles and growing polymorphic recursion are rejected with `E0506`. Unused generic templates/instances produce no codegen symbols or emitted text; unit tests demonstrate this.
5. **Layout, copies, and ABI are inherited.** Concrete generic struct instances preserve C-like layout, zeroed padding, value copies, `in`/`ref` modes, and by-value parameter/return ABI on Linux and Windows/Wine, including nested generic structs and System V/Windows aggregate classification. Generic payload enum instances in G2 preserve M3.3 layout and internal ABI. Existing M2b/M3 tests still pass.
6. **Methods and optimization rules stay concrete.** Methods on generic structs work with `this`, implicit fields, mutability, borrows, recursion, visibility, and generic return types; methods with own type parameters are rejected with `E0508`. Generic scalar/aggregate instances obey existing inliner, loop-register, bounds/proof, vector, and mutation rules without generic special cases.
7. **C boundaries are safe.** Generic `export`/`extern` declarations and generic-derived values in export/extern signatures fail with `E0507`; generic instances remain internal to shared wrappers, with only explicit non-generic wrappers in ELF `.dynsym`/PE `.edata`. Generic `Main` is never selected. `--shared` behavior and imports remain intact.
8. **Tests cover both targets and all diagnostics.** Unit tests, 7 positive `generics_*` cases (including the expanded `generics_enums.nife`), 76 compile-fail `generic_*` cases (including 28 `generic_enum_*`), multi-file application checks (including the shared `Option`/`Result` wrapper), shared-wrapper symbol checks, and the example compile/run pass cover G1 and G2. Every code in the diagnostic table has a compile-fail or unit test; no test expects an interim generic-enum rejection.
9. **No unsupported claim.** Documentation states that generic buffers/owned fields and a real `Stack<T>` are deferred to the owned-fields/array/drop milestone, generic payload enums reuse M3.3 layout/match rules, and traits/bounds/interfaces are absent. The example uses only supported value types and compiles/runs on both targets.
10. **Regression gate.** The clean integrated Release run at `09c045e` passed 20/21 default CTest targets with Wine disabled (`integration` 630 checks; 11 C++ unit targets and 10 Python-driven targets; optional opengl/vulkan remain separate), and `struct_interop` passed separately with Wine. The focused Python suites pass with `--require-windows`, and the final frontend review remains pending before closing the milestone.

## Assumptions and risks

### Assumptions

- M3.3 payload enums landed before G2. G1 was intentionally independent and landed before M3.3 integration; G2a at `58c724b` rebased on the integrated M3.3 enum paths and removed the interim generic-enum guard.
- Turbofish `::<...>` is the safe default for explicit expression type arguments because it avoids every comparison ambiguity; adding `ColonColon` is backward compatible because `::` was not previously valid input.
- Type arguments exclude `buffer` and `void` until owned fields/arrays/drop semantics exist. `str` remains permitted because it is non-owning and its copy semantics already exist. A general `Stack<T>` is therefore out of scope, and the example demonstrates `Box`/`Pair` and generic helpers instead.
- Body checking per concrete instantiation is intentional in the absence of traits/bounds. This gives template-like flexibility with deterministic concrete diagnostics; it is not overload resolution or specialization. Structural declaration errors are diagnosed at declaration time, while type/body errors in a generic template are diagnosed only when that template is instantiated; an unused generic body with an invalid operation is therefore accepted until it is instantiated.
- No expected-type inference is added. Call/field arguments, not assignment/return context, drive inference. Untyped numeric literals keep the existing no-expected-type defaults unless a concrete parameter or explicit argument supplies context.
- Methods on generic structs are included in G1 as owner-parameter instantiation, while methods with independent type parameters and generic enum methods remain deferred.
- All generic-derived types are rejected at the C ABI boundary in this milestone, even if their concrete fields are numeric-only. Non-generic wrappers may call generic code internally.
- Codegen required no G2-specific changes: WP-G2b's audit found G2 needs no codegen/ABI changes because templates live outside concrete vectors and all clones are ordinary concrete AST nodes. G1's only codegen change was the generic-`Main` entry-point exclusion in `87e36de`. If later work disproves the invariant, changes must remain instance-agnostic and go through the owned codegen package.
- Existing naming, diagnostics, and non-generic ABI remain stable; new codes use `E0501`–`E0508`, and no existing test expectation was repurposed for the removed interim generic-enum guard.

### Risks and mitigations

- **Infinite instantiation or unbounded clone growth.** Cache by concrete key plus active-template tracking; reject same-template re-entry with a different key and layout cycles before recursion. Test both direct and mutual recursion and growing wrappers.
- **`GtGt`/shift parsing regression.** Keep the lexer's `GtGt` token and split it only in the type-argument closing helper. Add parser tests for `Box<Box<i32>>`, `a >> b`, `a < b`, `a < b > c`, and `Foo::<Bar<i32>>()`.
- **Template bodies leaking into existing passes.** Store templates separately, exclude them from every concrete prepass/loop, and assert no template/type-parameter node reaches `Program` concrete vectors or codegen. Unit tests check unused-template absence and concrete codegen symbols.
- **Vector reallocation while instantiating nested types.** Resolve and instantiate nested field/argument types before taking pointers/references into `Program` vectors or assigning layout; use indices and re-fetch after appends. Avoid holding references into `program_.structs`/`functions` across recursive instantiation.
- **Method link-name collisions and receiver bugs.** Give clones explicit mangled owner link names and concrete `ownerId`/receiver types; keep non-generic method names unchanged. Test `Box<i32>.Get` versus `Box<i64>.Get`, similar namespaces/names, recursive methods, and symbol uniqueness.
- **Inference changing existing literal behavior.** Only infer from argument/field types as specified; check already-concrete parameters with normal expected types, never infer from return context, and test `Identity(42)` versus `Identity::<i64>(42)` and conflicting bindings.
- **ABI regressions hidden by small tests.** Reuse concrete aggregate lowering, add mixed integer/float/16/24-byte/nested generic ABI cases, and rerun `struct_abi.py` and existing M2/M3 tests on Linux and Windows/Wine.
- **Optimization assumptions across substituted types.** Concrete clones are ordinary typed nodes, but add generic scalar loop/register/inliner cases and generic aggregate bounds/call invalidation cases. Do not add proof shortcuts based on template syntax.
- **Shared-library symbol leakage.** Reject generic export/extern signatures before codegen; use generated shared-wrapper tests that inspect `.dynsym`/`.edata` and confirm only the plain wrapper name is exported.
- **M3.3 interface drift.** G2a was rebased on the integrated M3.3 enum AST/layout/match code, and WP-G2c reran enum/payload coverage; no M3.3 assumptions required adjustment.
- **Diagnostic/reporting confusion from clones.** Preserve template source locations, avoid duplicate checking via the cache, include concrete instantiation context in messages, and ensure a failed instantiation does not leak a half-created clone into concrete vectors used by codegen.
- **Scope creep into traits, owned generics, or optimization work.** Keep G1/G2 limited to value types and existing concrete machinery; defer bounds/traits/interfaces, generic methods with own parameters, generic enum methods, generic buffers/arrays, and generic `Stack<T>` to later plans.
