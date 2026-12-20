# Generic enum review fixes

At `09c045e`, an unused parameter of type `Outer<i32>` containing
`Tag<Loop<i32>>` can hide a recursive enum because completion scans only
structs. The inverse also needs coverage. Imported template and concrete
enum IDs can coincide across separate tables, hiding ambiguity. A second
type argument list on a variant overrides the enum's arguments.

The frontend specialist owns `src/frontend/sema.cpp` and `sema.h`. Share
pending layout completion across both kinds when neither is active, preserve
failure states and finite phantom types, distinguish declaration kinds in
lookup, and validate explicit arguments on the enum segment only.

In parallel, the test specialist owns `tests/unit/generics_tests.cpp`.
Cover both cycle directions (`E0506`), both import orders (`E0332`), and
misplaced or duplicate arguments (`E0502`) with valid qualified controls.
Assume existing grammar and ABI remain unchanged. After integration run
`generics_unit`, generic, enum and payload filters, then full CTest.
