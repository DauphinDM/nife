#include "struct_abi.h"

#if defined(_WIN32)
#define STRUCT_ABI_EXPORT __declspec(dllexport)
#else
#define STRUCT_ABI_EXPORT
#endif

STRUCT_ABI_EXPORT I32Box c_add_i32_box(I32Box a, I32Box b) {
    I32Box r = { a.v + b.v };
    return r;
}

STRUCT_ABI_EXPORT int32_t c_sum_i32_box(I32Box v, int32_t k) {
    return v.v + k;
}

STRUCT_ABI_EXPORT PairU32 c_add_pair_u32(PairU32 a, PairU32 b) {
    PairU32 r = { a.a + b.a, a.b + b.b };
    return r;
}

STRUCT_ABI_EXPORT PairU64 c_add_pair_u64(PairU64 a, PairU64 b) {
    PairU64 r = { a.a + b.a, a.b + b.b };
    return r;
}

STRUCT_ABI_EXPORT PairI32 c_add_pair_i32(PairI32 a, PairI32 b) {
    PairI32 r = { a.a + b.a, a.b + b.b };
    return r;
}

STRUCT_ABI_EXPORT int32_t c_sum_pair_i32(PairI32 p) {
    return p.a + p.b;
}

STRUCT_ABI_EXPORT PairI32 c_mutate_param_copy(PairI32 p) {
    p.a += 100;
    p.b += 200;
    return p;
}

STRUCT_ABI_EXPORT PairF32 c_swap_pair_f32(PairF32 p) {
    PairF32 r = { p.b, p.a };
    return r;
}

STRUCT_ABI_EXPORT PairF32 c_add_pair_f32(PairF32 a, PairF32 b) {
    PairF32 r = { a.a + b.a, a.b + b.b };
    return r;
}

STRUCT_ABI_EXPORT float c_sum_pair_f32(PairF32 p) {
    return p.a + p.b;
}

STRUCT_ABI_EXPORT MixedF32I32 c_adjust_mixed(MixedF32I32 v, int32_t delta) {
    MixedF32I32 r = { v.f + (float)delta, v.i + delta };
    return r;
}

STRUCT_ABI_EXPORT float c_mix_weight(MixedF32I32 v) {
    return v.f + v.f + (float)v.i;
}

STRUCT_ABI_EXPORT ThreeI32 c_touch_three(ThreeI32 v, int32_t delta) {
    ThreeI32 r = { v.a + delta, v.b + delta, v.c + delta };
    return r;
}

STRUCT_ABI_EXPORT int64_t c_sum_three(ThreeI32 v) {
    return (int64_t)v.a + (int64_t)v.b + (int64_t)v.c;
}

STRUCT_ABI_EXPORT PairI64 c_add_pair_i64(PairI64 a, PairI64 b) {
    PairI64 r = { a.a + b.a, a.b + b.b };
    return r;
}

STRUCT_ABI_EXPORT PairI64 c_scale_pair_i64(PairI64 p, int64_t k) {
    PairI64 r = { p.a * k, p.b * k };
    return r;
}

STRUCT_ABI_EXPORT PairI64 c_mutate_pair_i64_param(PairI64 p) {
    p.a += 1000;
    p.b -= 2000;
    return p;
}

STRUCT_ABI_EXPORT int64_t c_sum_pair_i64(PairI64 p) {
    return p.a + p.b;
}

STRUCT_ABI_EXPORT int64_t c_read_pair_i64_ptr(const PairI64* p) {
    return p->a * 2 + p->b;
}

STRUCT_ABI_EXPORT void c_add_pair_i64_ptr(PairI64* p, int64_t delta) {
    p->a += delta;
    p->b += delta * 2;
}

STRUCT_ABI_EXPORT PairI64 c_copy_pair_i64_ptr(const PairI64* p) {
    return *p;
}

STRUCT_ABI_EXPORT int64_t c_pointer_mix(int32_t tag, const PairI64* p, PairI64 by_val,
                                        int32_t tail) {
    return (int64_t)tag + p->a + p->b + by_val.a + by_val.b + (int64_t)tail;
}

STRUCT_ABI_EXPORT PairF64 c_swap_pair_f64(PairF64 p) {
    PairF64 r = { p.b, p.a };
    return r;
}

STRUCT_ABI_EXPORT PairF64 c_add_pair_f64(PairF64 a, PairF64 b) {
    PairF64 r = { a.a + b.a, a.b + b.b };
    return r;
}

STRUCT_ABI_EXPORT double c_sum_pair_f64(PairF64 p) {
    return p.a + p.b;
}

STRUCT_ABI_EXPORT PairF64I64 c_make_f64_i64(double f, int64_t i) {
    PairF64I64 r = { f, i };
    return r;
}

STRUCT_ABI_EXPORT double c_mix_f64_i64(PairF64I64 v) {
    return v.f + (double)v.i * 0.25;
}

STRUCT_ABI_EXPORT PairI64F64 c_make_i64_f64(int64_t i, double f) {
    PairI64F64 r = { i, f };
    return r;
}

STRUCT_ABI_EXPORT double c_mix_i64_f64(PairI64F64 v) {
    return (double)v.i + v.f * 2.0;
}

STRUCT_ABI_EXPORT NestedMixed c_adjust_nested(NestedMixed v, int64_t delta) {
    NestedMixed r;
    r.p.a = v.p.a + (int32_t)delta;
    r.p.b = v.p.b - (int32_t)delta;
    r.d = v.d + (double)delta * 0.5;
    return r;
}

STRUCT_ABI_EXPORT double c_nested_value(NestedMixed v) {
    return (double)(v.p.a + v.p.b) + v.d;
}

STRUCT_ABI_EXPORT NestedF32 c_make_nested_f32(float a, float b, float c, float d) {
    NestedF32 r;
    r.lo.a = a;
    r.lo.b = b;
    r.hi.a = c;
    r.hi.b = d;
    return r;
}

STRUCT_ABI_EXPORT NestedF32 c_swap_nested_f32(NestedF32 v) {
    NestedF32 r;
    r.lo = v.hi;
    r.hi = v.lo;
    return r;
}

STRUCT_ABI_EXPORT NestedF32 c_mutate_nested_f32_param(NestedF32 v) {
    v.lo.a += 1.0f;
    v.hi.b -= 2.0f;
    return v;
}

STRUCT_ABI_EXPORT NestedI32 c_make_nested_i32(int32_t a, int32_t b, int32_t c, int32_t d) {
    NestedI32 r;
    r.lo.a = a;
    r.lo.b = b;
    r.hi.a = c;
    r.hi.b = d;
    return r;
}

STRUCT_ABI_EXPORT int32_t c_sum_nested_i32(NestedI32 v) {
    return v.lo.a + v.lo.b + v.hi.a + v.hi.b;
}

STRUCT_ABI_EXPORT TripleI32 c_make_triple(int32_t a, int64_t b, int32_t c) {
    TripleI32 r = { a, b, c };
    return r;
}

STRUCT_ABI_EXPORT TripleI32 c_echo_triple(TripleI32 v) {
    return v;
}

STRUCT_ABI_EXPORT int64_t c_sum_triple(TripleI32 v) {
    return (int64_t)v.a + v.b + (int64_t)v.c;
}

STRUCT_ABI_EXPORT TripleI32 c_sret_shift(int32_t tag, PairI64 p, double f, int32_t tail) {
    int64_t scaled = (int64_t)(f * 4.0);
    TripleI32 r = { tag, p.a + p.b + scaled, tail };
    return r;
}

STRUCT_ABI_EXPORT int64_t c_sum_triple_ptr(const TripleI32* p) {
    return (int64_t)p->a + p->b + (int64_t)p->c;
}

STRUCT_ABI_EXPORT void c_bump_triple_ref(TripleI32* p) {
    p->a += 1;
    p->b += 2;
    p->c += 3;
}

STRUCT_ABI_EXPORT int64_t c_gpr_rollback(int32_t a, int32_t b, int32_t c, int32_t d, int32_t e,
                                         PairI64 p, int32_t tail) {
    return (int64_t)a + (int64_t)b * 10 + (int64_t)c * 100 + (int64_t)d * 1000 +
           (int64_t)e * 10000 + p.a * 100000 + p.b * 1000000 + (int64_t)tail * 10000000;
}

STRUCT_ABI_EXPORT double c_xmm_rollback(double a, double b, double c, double d, double e,
                                        double f, double g, PairF64 p, double tail) {
    return a + b * 2.0 + c * 3.0 + d * 4.0 + e * 5.0 + f * 6.0 + g * 7.0 +
           p.a * 8.0 + p.b * 9.0 + tail * 10.0;
}

STRUCT_ABI_EXPORT double c_gpr_fail_mixed(int32_t a0, int32_t a1, int32_t a2, int32_t a3,
                                          int32_t a4, int32_t a5, PairI64F64 m, double tail) {
    int32_t sum = a0 + a1 * 2 + a2 * 3 + a3 * 4 + a4 * 5 + a5 * 6;
    return (double)sum + (double)m.i + m.f * 10.0 + tail * 100.0;
}

STRUCT_ABI_EXPORT double c_xmm_fail_mixed(double x0, double x1, double x2, double x3, double x4,
                                          double x5, double x6, double x7, PairI64F64 m,
                                          int32_t tail) {
    return x0 + x1 * 2.0 + x2 * 3.0 + x3 * 4.0 + x4 * 5.0 + x5 * 6.0 + x6 * 7.0 +
           x7 * 8.0 + (double)m.i + m.f + (double)tail * 100.0;
}
