# Read-only rvalue method receivers

## Goal

Allow calling read-only methods on Copy rvalue receivers for structs, scalar/payload/generic enums, generic methods, and interface impl dot calls, while keeping `mut` methods, owned rvalue receivers, and type-qualified calls rejected.

## Design

- `Expr::rvalueReceiver` marks a forwarded method Call whose receiver argument is a Copy rvalue temporary; generic `cloneExpr` copies it.
- Sema `checkMethodCall` no longer rejects non-place receivers up front. Enum value receivers (`Color.Red.Code()`, `Result.Ok(1).Code()`) are detected with `lookupEnumValueExpr` and skip the type-qualified receiver special-case block; type-name receivers (`Color.Code()`, `Option::<i32>.UnwrapOr(0)`) keep their existing `E0406`.
- `prepareMethodReceiver` allows a missing place root when the receiver is a concrete Copy nominal (`Struct`/`Enum`/`PayloadEnum`, `!program_.isMove`, valid type argument) and the method does not mutate its receiver: it sets `Mode::In`, `rvalueReceiver = true`, `rootSlot = -1`. `mut` methods on rvalues report `E0406` ("mut method ... requires an lvalue receiver"); owned/Move rvalues and non-nominal receivers keep `E0406`. Interface/impl methods share this path (interface-qualified UFCS calls still require an lvalue).
- Ownership call analysis already treats non-place `in` arguments as non-borrowing evaluated expressions; Copy receiver temporaries have no drop obligations.
- Codegen routes `rvalueReceiver` calls through `emitAggregateCall` (works for scalar and aggregate returns). It reserves a receiver temporary sized for the receiver (8-byte-granular slots) below the staged argument block, evaluates the receiver expression exactly once, copies aggregate values (struct/payload enum) or stores scalar enums into the temporary, puts its address in the staged pointer slot, and then loads it into the target ABI's receiver register. Nested calls/method chains reuse the existing expression temp-slot reset.

## Verification

- Positive `tests/cases/rvalue_method_receivers.nife` (Linux + Wine exit 42): function-result/constructor/chained struct methods, generic explicit/inferred method, interface impl dot call, field receiver chain, enum constant/payload/constructor/function-result methods, generic enum methods and constructors, payload enum with `str` payload, receiver side-effect count (evaluated once before explicit args), match-expression receivers, loop calls.
- Compile-fail fixtures updated to mut-method/owned/type-qualified E0406 cases: `method_receiver_rvalue_mut`, `enum_method_rvalue_mut`, `interface_rvalue_receiver_mut`, `generic_method_rvalue_receiver`, `generic_enum_method_rvalue_receiver`; type-qualified fixtures remain.
- Unit tests updated in `method_tests`, `enum_method_tests`, `generic_method_tests`, `interface_tests`, `ownership_tests`.
