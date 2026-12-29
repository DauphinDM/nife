# Interface-qualified UFCS on Copy rvalue receivers

## Goal

Extend the read-only rvalue method receiver support to explicit interface UFCS calls (`Interface.Method(receiver, args...)`) so `Named.Score(MakeP(1))` works for Copy receivers while `mut` methods and owned rvalue receivers keep `E0406`.

## Design

- Remove the upfront `placeRoot` rejection in `Sema::checkInterfaceQualifiedCall`; the existing `resolveMethodTarget` -> `prepareMethodReceiver` path already validates the receiver: it accepts a missing place root only for concrete Copy nominal receivers (`Struct`/`Enum`/`PayloadEnum`, not Move) with read-only methods, setting `Expr::rvalueReceiver` and `Mode::In`; `mut` methods report `E0406` ("mut method ... requires an lvalue receiver") and non-Copy/receiver-type failures keep their existing `E0406`/`E0233` behavior.
- Codegen needs no new path: UFCS calls are forwarded to the same `MethodCall` receiver layout and `emitAggregateCall` stages the receiver temporary once, copies/stores it, and passes its pointer as hidden `this`.

## Verification

- Extended `tests/cases/rvalue_method_receivers.nife`: `Score.Score(MakeP(2))`, `Score.Score(P(3, 4))`, and side-effect count ensuring the receiver temporary is evaluated once (`MakeCounted(ref calls, 4)`), Linux + Wine exit 42.
- New compile-fail fixtures `interface_qualified_rvalue_mut.nife` and `interface_qualified_owned_rvalue.nife` (E0406).
- Unit tests in `interface_tests.cpp`: read-only UFCS on rvalue analyzes cleanly; mut and owned UFCS on rvalues report E0406.
