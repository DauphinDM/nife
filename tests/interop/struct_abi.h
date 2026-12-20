#ifndef NIFE_TEST_STRUCT_ABI_H
#define NIFE_TEST_STRUCT_ABI_H

#include <stddef.h>
#include <stdint.h>

/* Numeric-only structs shared by the C harness and the Nife interop probes.
 * Layouts intentionally use fixed-width stdint types so Windows long (32-bit)
 * cannot differ from Linux x86-64. */
typedef struct { int32_t v; } I32Box;
typedef struct { uint32_t a; uint32_t b; } PairU32;
typedef struct { uint64_t a; uint64_t b; } PairU64;
typedef struct { int32_t a; int32_t b; } PairI32;
typedef struct { float a; float b; } PairF32;
typedef struct { float f; int32_t i; } MixedF32I32;
typedef struct { int32_t a; int32_t b; int32_t c; } ThreeI32;
typedef struct { int64_t a; int64_t b; } PairI64;
typedef struct { double a; double b; } PairF64;
typedef struct { double f; int64_t i; } PairF64I64;
typedef struct { int64_t i; double f; } PairI64F64;
typedef struct { PairI32 p; double d; } NestedMixed;
typedef struct { PairF32 lo; PairF32 hi; } NestedF32;
typedef struct { PairI32 lo; PairI32 hi; } NestedI32;
typedef struct { int32_t a; int64_t b; int32_t c; } TripleI32;

_Static_assert(sizeof(I32Box) == 4, "I32Box size");
_Static_assert(offsetof(I32Box, v) == 0, "I32Box.v offset");

_Static_assert(sizeof(PairU32) == 8, "PairU32 size");
_Static_assert(offsetof(PairU32, a) == 0, "PairU32.a offset");
_Static_assert(offsetof(PairU32, b) == 4, "PairU32.b offset");

_Static_assert(sizeof(PairU64) == 16, "PairU64 size");
_Static_assert(offsetof(PairU64, a) == 0, "PairU64.a offset");
_Static_assert(offsetof(PairU64, b) == 8, "PairU64.b offset");

_Static_assert(sizeof(PairI32) == 8, "PairI32 size");
_Static_assert(offsetof(PairI32, a) == 0, "PairI32.a offset");
_Static_assert(offsetof(PairI32, b) == 4, "PairI32.b offset");

_Static_assert(sizeof(PairF32) == 8, "PairF32 size");
_Static_assert(offsetof(PairF32, a) == 0, "PairF32.a offset");
_Static_assert(offsetof(PairF32, b) == 4, "PairF32.b offset");

_Static_assert(sizeof(MixedF32I32) == 8, "MixedF32I32 size");
_Static_assert(offsetof(MixedF32I32, f) == 0, "MixedF32I32.f offset");
_Static_assert(offsetof(MixedF32I32, i) == 4, "MixedF32I32.i offset");

_Static_assert(sizeof(ThreeI32) == 12, "ThreeI32 size");
_Static_assert(offsetof(ThreeI32, a) == 0, "ThreeI32.a offset");
_Static_assert(offsetof(ThreeI32, b) == 4, "ThreeI32.b offset");
_Static_assert(offsetof(ThreeI32, c) == 8, "ThreeI32.c offset");

_Static_assert(sizeof(PairI64) == 16, "PairI64 size");
_Static_assert(offsetof(PairI64, a) == 0, "PairI64.a offset");
_Static_assert(offsetof(PairI64, b) == 8, "PairI64.b offset");

_Static_assert(sizeof(PairF64) == 16, "PairF64 size");
_Static_assert(offsetof(PairF64, a) == 0, "PairF64.a offset");
_Static_assert(offsetof(PairF64, b) == 8, "PairF64.b offset");

_Static_assert(sizeof(PairF64I64) == 16, "PairF64I64 size");
_Static_assert(offsetof(PairF64I64, f) == 0, "PairF64I64.f offset");
_Static_assert(offsetof(PairF64I64, i) == 8, "PairF64I64.i offset");

_Static_assert(sizeof(PairI64F64) == 16, "PairI64F64 size");
_Static_assert(offsetof(PairI64F64, i) == 0, "PairI64F64.i offset");
_Static_assert(offsetof(PairI64F64, f) == 8, "PairI64F64.f offset");

_Static_assert(sizeof(NestedMixed) == 16, "NestedMixed size");
_Static_assert(offsetof(NestedMixed, p) == 0, "NestedMixed.p offset");
_Static_assert(offsetof(NestedMixed, d) == 8, "NestedMixed.d offset");

_Static_assert(sizeof(NestedF32) == 16, "NestedF32 size");
_Static_assert(offsetof(NestedF32, lo) == 0, "NestedF32.lo offset");
_Static_assert(offsetof(NestedF32, hi) == 8, "NestedF32.hi offset");

_Static_assert(sizeof(NestedI32) == 16, "NestedI32 size");
_Static_assert(offsetof(NestedI32, lo) == 0, "NestedI32.lo offset");
_Static_assert(offsetof(NestedI32, hi) == 8, "NestedI32.hi offset");

_Static_assert(sizeof(TripleI32) == 24, "TripleI32 size");
_Static_assert(offsetof(TripleI32, a) == 0, "TripleI32.a offset");
_Static_assert(offsetof(TripleI32, b) == 8, "TripleI32.b offset");
_Static_assert(offsetof(TripleI32, c) == 16, "TripleI32.c offset");

/* C shared-library functions called by the Nife executable. */
I32Box c_add_i32_box(I32Box a, I32Box b);
int32_t c_sum_i32_box(I32Box v, int32_t k);

PairU32 c_add_pair_u32(PairU32 a, PairU32 b);
PairU64 c_add_pair_u64(PairU64 a, PairU64 b);

PairI32 c_add_pair_i32(PairI32 a, PairI32 b);
int32_t c_sum_pair_i32(PairI32 p);
PairI32 c_mutate_param_copy(PairI32 p);

PairF32 c_swap_pair_f32(PairF32 p);
PairF32 c_add_pair_f32(PairF32 a, PairF32 b);
float c_sum_pair_f32(PairF32 p);

MixedF32I32 c_adjust_mixed(MixedF32I32 v, int32_t delta);
float c_mix_weight(MixedF32I32 v);

ThreeI32 c_touch_three(ThreeI32 v, int32_t delta);
int64_t c_sum_three(ThreeI32 v);

PairI64 c_add_pair_i64(PairI64 a, PairI64 b);
PairI64 c_scale_pair_i64(PairI64 p, int64_t k);
PairI64 c_mutate_pair_i64_param(PairI64 p);
int64_t c_sum_pair_i64(PairI64 p);
int64_t c_read_pair_i64_ptr(const PairI64* p);
void c_add_pair_i64_ptr(PairI64* p, int64_t delta);
PairI64 c_copy_pair_i64_ptr(const PairI64* p);
int64_t c_pointer_mix(int32_t tag, const PairI64* p, PairI64 by_val, int32_t tail);

PairF64 c_swap_pair_f64(PairF64 p);
PairF64 c_add_pair_f64(PairF64 a, PairF64 b);
double c_sum_pair_f64(PairF64 p);

PairF64I64 c_make_f64_i64(double f, int64_t i);
double c_mix_f64_i64(PairF64I64 v);

PairI64F64 c_make_i64_f64(int64_t i, double f);
double c_mix_i64_f64(PairI64F64 v);

NestedMixed c_adjust_nested(NestedMixed v, int64_t delta);
double c_nested_value(NestedMixed v);

NestedF32 c_make_nested_f32(float a, float b, float c, float d);
NestedF32 c_swap_nested_f32(NestedF32 v);
NestedF32 c_mutate_nested_f32_param(NestedF32 v);

NestedI32 c_make_nested_i32(int32_t a, int32_t b, int32_t c, int32_t d);
int32_t c_sum_nested_i32(NestedI32 v);

TripleI32 c_make_triple(int32_t a, int64_t b, int32_t c);
TripleI32 c_echo_triple(TripleI32 v);
int64_t c_sum_triple(TripleI32 v);
TripleI32 c_sret_shift(int32_t tag, PairI64 p, double f, int32_t tail);
int64_t c_sum_triple_ptr(const TripleI32* p);
void c_bump_triple_ref(TripleI32* p);

int64_t c_gpr_rollback(int32_t a, int32_t b, int32_t c, int32_t d, int32_t e,
                       PairI64 p, int32_t tail);
double c_xmm_rollback(double a, double b, double c, double d, double e, double f, double g,
                      PairF64 p, double tail);
double c_gpr_fail_mixed(int32_t a0, int32_t a1, int32_t a2, int32_t a3, int32_t a4,
                        int32_t a5, PairI64F64 m, double tail);
double c_xmm_fail_mixed(double x0, double x1, double x2, double x3, double x4, double x5,
                        double x6, double x7, PairI64F64 m, int32_t tail);

#endif
