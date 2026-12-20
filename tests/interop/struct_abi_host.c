#include "struct_abi.h"

#include <stdio.h>
#include <string.h>

#if defined(_WIN32)
#include <windows.h>
typedef HMODULE LibHandle;
#else
#include <dlfcn.h>
typedef void* LibHandle;
#endif

static LibHandle open_library(const char* path) {
#if defined(_WIN32)
    return LoadLibraryA(path);
#else
    return dlopen(path, RTLD_NOW | RTLD_LOCAL);
#endif
}

static void close_library(LibHandle lib) {
#if defined(_WIN32)
    FreeLibrary(lib);
#else
    dlclose(lib);
#endif
}

static void* find_symbol(LibHandle lib, const char* name) {
#if defined(_WIN32)
    FARPROC proc = GetProcAddress(lib, name);
    void* raw = NULL;
    memcpy(&raw, &proc, sizeof(raw) < sizeof(proc) ? sizeof(raw) : sizeof(proc));
    return raw;
#else
    return dlsym(lib, name);
#endif
}

#define LOAD_REQUIRED(var, lib, name)                                                     \
    do {                                                                                  \
        void* raw_ = find_symbol((lib), (name));                                          \
        if (raw_ == NULL) {                                                               \
            fprintf(stderr, "struct_abi_host: missing export %s\n", (name));              \
            return 2;                                                                     \
        }                                                                                 \
        memcpy(&(var), &raw_, sizeof(var));                                               \
    } while (0)

static int failures = 0;

static void check_i32(const char* label, int32_t actual, int32_t expected) {
    if (actual != expected) {
        printf("FAIL %s: got %d expected %d\n", label, (int)actual, (int)expected);
        ++failures;
    }
}

static void check_i64(const char* label, int64_t actual, int64_t expected) {
    if (actual != expected) {
        printf("FAIL %s: got %lld expected %lld\n", label, (long long)actual, (long long)expected);
        ++failures;
    }
}

static void check_u64(const char* label, uint64_t actual, uint64_t expected) {
    if (actual != expected) {
        printf("FAIL %s: got %llu expected %llu\n", label, (unsigned long long)actual,
               (unsigned long long)expected);
        ++failures;
    }
}

static void check_f32(const char* label, float actual, float expected) {
    if (!(actual == expected)) {
        printf("FAIL %s: got %.9g expected %.9g\n", label, (double)actual, (double)expected);
        ++failures;
    }
}

static void check_f64(const char* label, double actual, double expected) {
    if (!(actual == expected)) {
        printf("FAIL %s: got %.17g expected %.17g\n", label, actual, expected);
        ++failures;
    }
}

static void check_i32_box(const char* label, I32Box actual, I32Box expected) {
    if (actual.v != expected.v) {
        printf("FAIL %s: got {%d} expected {%d}\n", label, (int)actual.v, (int)expected.v);
        ++failures;
    }
}

static void check_pair_u32(const char* label, PairU32 actual, PairU32 expected) {
    if (actual.a != expected.a || actual.b != expected.b) {
        printf("FAIL %s: got {%u,%u} expected {%u,%u}\n", label, actual.a, actual.b,
               expected.a, expected.b);
        ++failures;
    }
}

static void check_pair_u64(const char* label, PairU64 actual, PairU64 expected) {
    if (actual.a != expected.a || actual.b != expected.b) {
        printf("FAIL %s: got {%llu,%llu} expected {%llu,%llu}\n", label,
               (unsigned long long)actual.a, (unsigned long long)actual.b,
               (unsigned long long)expected.a, (unsigned long long)expected.b);
        ++failures;
    }
}

static void check_pair_i32(const char* label, PairI32 actual, PairI32 expected) {
    if (actual.a != expected.a || actual.b != expected.b) {
        printf("FAIL %s: got {%d,%d} expected {%d,%d}\n", label, (int)actual.a, (int)actual.b,
               (int)expected.a, (int)expected.b);
        ++failures;
    }
}

static void check_pair_f32(const char* label, PairF32 actual, PairF32 expected) {
    if (!(actual.a == expected.a) || !(actual.b == expected.b)) {
        printf("FAIL %s: got {%.9g,%.9g} expected {%.9g,%.9g}\n", label, (double)actual.a,
               (double)actual.b, (double)expected.a, (double)expected.b);
        ++failures;
    }
}

static void check_mixed(const char* label, MixedF32I32 actual, MixedF32I32 expected) {
    if (!(actual.f == expected.f) || actual.i != expected.i) {
        printf("FAIL %s: got {%.9g,%d} expected {%.9g,%d}\n", label, (double)actual.f, (int)actual.i,
               (double)expected.f, (int)expected.i);
        ++failures;
    }
}

static void check_three_i32(const char* label, ThreeI32 actual, ThreeI32 expected) {
    if (actual.a != expected.a || actual.b != expected.b || actual.c != expected.c) {
        printf("FAIL %s: got {%d,%d,%d} expected {%d,%d,%d}\n", label, (int)actual.a,
               (int)actual.b, (int)actual.c, (int)expected.a, (int)expected.b, (int)expected.c);
        ++failures;
    }
}

static void check_pair_i64(const char* label, PairI64 actual, PairI64 expected) {
    if (actual.a != expected.a || actual.b != expected.b) {
        printf("FAIL %s: got {%lld,%lld} expected {%lld,%lld}\n", label, (long long)actual.a,
               (long long)actual.b, (long long)expected.a, (long long)expected.b);
        ++failures;
    }
}

static void check_pair_f64(const char* label, PairF64 actual, PairF64 expected) {
    if (!(actual.a == expected.a) || !(actual.b == expected.b)) {
        printf("FAIL %s: got {%.17g,%.17g} expected {%.17g,%.17g}\n", label, actual.a, actual.b,
               expected.a, expected.b);
        ++failures;
    }
}

static void check_f64_i64(const char* label, PairF64I64 actual, PairF64I64 expected) {
    if (!(actual.f == expected.f) || actual.i != expected.i) {
        printf("FAIL %s: got {%.17g,%lld} expected {%.17g,%lld}\n", label, actual.f,
               (long long)actual.i, expected.f, (long long)expected.i);
        ++failures;
    }
}

static void check_i64_f64(const char* label, PairI64F64 actual, PairI64F64 expected) {
    if (actual.i != expected.i || !(actual.f == expected.f)) {
        printf("FAIL %s: got {%lld,%.17g} expected {%lld,%.17g}\n", label, (long long)actual.i,
               actual.f, (long long)expected.i, expected.f);
        ++failures;
    }
}

static void check_nested_mixed(const char* label, NestedMixed actual, NestedMixed expected) {
    if (actual.p.a != expected.p.a || actual.p.b != expected.p.b || !(actual.d == expected.d)) {
        printf("FAIL %s: got {{%d,%d},%.17g} expected {{%d,%d},%.17g}\n", label,
               (int)actual.p.a, (int)actual.p.b, actual.d, (int)expected.p.a, (int)expected.p.b,
               expected.d);
        ++failures;
    }
}

static void check_nested_f32(const char* label, NestedF32 actual, NestedF32 expected) {
    if (!(actual.lo.a == expected.lo.a) || !(actual.lo.b == expected.lo.b) ||
        !(actual.hi.a == expected.hi.a) || !(actual.hi.b == expected.hi.b)) {
        printf("FAIL %s: got {{%.9g,%.9g},{%.9g,%.9g}} expected {{%.9g,%.9g},{%.9g,%.9g}}\n",
               label, (double)actual.lo.a, (double)actual.lo.b, (double)actual.hi.a,
               (double)actual.hi.b, (double)expected.lo.a, (double)expected.lo.b,
               (double)expected.hi.a, (double)expected.hi.b);
        ++failures;
    }
}

static void check_nested_i32(const char* label, NestedI32 actual, NestedI32 expected) {
    if (actual.lo.a != expected.lo.a || actual.lo.b != expected.lo.b ||
        actual.hi.a != expected.hi.a || actual.hi.b != expected.hi.b) {
        printf("FAIL %s: got {{%d,%d},{%d,%d}} expected {{%d,%d},{%d,%d}}\n", label,
               (int)actual.lo.a, (int)actual.lo.b, (int)actual.hi.a, (int)actual.hi.b,
               (int)expected.lo.a, (int)expected.lo.b, (int)expected.hi.a, (int)expected.hi.b);
        ++failures;
    }
}

static void check_triple(const char* label, TripleI32 actual, TripleI32 expected) {
    if (actual.a != expected.a || actual.b != expected.b || actual.c != expected.c) {
        printf("FAIL %s: got {%d,%lld,%d} expected {%d,%lld,%d}\n", label, (int)actual.a,
               (long long)actual.b, (int)actual.c, (int)expected.a, (long long)expected.b,
               (int)expected.c);
        ++failures;
    }
}

typedef I32Box (*FnAddI32Box)(I32Box, I32Box);
typedef int32_t (*FnSumI32Box)(I32Box, int32_t);
typedef PairU32 (*FnAddPairU32)(PairU32, PairU32);
typedef PairU64 (*FnAddPairU64)(PairU64, PairU64);
typedef PairI32 (*FnAddPairI32)(PairI32, PairI32);
typedef int32_t (*FnSumPairI32)(PairI32);
typedef PairI32 (*FnMutateParamCopy)(PairI32);
typedef PairF32 (*FnSwapPairF32)(PairF32);
typedef PairF32 (*FnAddPairF32)(PairF32, PairF32);
typedef float (*FnSumPairF32)(PairF32);
typedef MixedF32I32 (*FnAdjustMixed)(MixedF32I32, int32_t);
typedef float (*FnMixWeight)(MixedF32I32);
typedef ThreeI32 (*FnTouchThree)(ThreeI32, int32_t);
typedef int64_t (*FnSumThree)(ThreeI32);
typedef PairI64 (*FnAddPairI64)(PairI64, PairI64);
typedef PairI64 (*FnScalePairI64)(PairI64, int64_t);
typedef int64_t (*FnSumPairI64)(PairI64);
typedef PairF64 (*FnSwapPairF64)(PairF64);
typedef PairF64 (*FnAddPairF64)(PairF64, PairF64);
typedef double (*FnSumPairF64)(PairF64);
typedef PairF64I64 (*FnMakeF64I64)(double, int64_t);
typedef double (*FnMixF64I64)(PairF64I64);
typedef PairI64F64 (*FnMakeI64F64)(int64_t, double);
typedef double (*FnMixI64F64)(PairI64F64);
typedef NestedMixed (*FnAdjustNested)(NestedMixed, int64_t);
typedef double (*FnNestedValue)(NestedMixed);
typedef NestedF32 (*FnMakeNestedF32)(float, float, float, float);
typedef NestedF32 (*FnSwapNestedF32)(NestedF32);
typedef NestedI32 (*FnMakeNestedI32)(int32_t, int32_t, int32_t, int32_t);
typedef int32_t (*FnSumNestedI32)(NestedI32);
typedef TripleI32 (*FnMakeTriple)(int32_t, int64_t, int32_t);
typedef TripleI32 (*FnEchoTriple)(TripleI32);
typedef int64_t (*FnSumTriple)(TripleI32);
typedef TripleI32 (*FnSretShift)(int32_t, PairI64, double, int32_t);
typedef int64_t (*FnGprRollback)(int32_t, int32_t, int32_t, int32_t, int32_t, PairI64, int32_t);
typedef double (*FnXmmRollback)(double, double, double, double, double, double, double, PairF64,
                                double);
typedef double (*FnGprFailMixed)(int32_t, int32_t, int32_t, int32_t, int32_t, int32_t,
                                 PairI64F64, double);
typedef double (*FnXmmFailMixed)(double, double, double, double, double, double, double, double,
                                 PairI64F64, int32_t);

static int run_checks(LibHandle lib) {
    FnAddI32Box p_AddI32Box = NULL;
    FnSumI32Box p_SumI32Box = NULL;
    FnAddPairU32 p_AddPairU32 = NULL;
    FnAddPairU64 p_AddPairU64 = NULL;
    FnAddPairI32 p_AddPairI32 = NULL;
    FnSumPairI32 p_SumPairI32 = NULL;
    FnMutateParamCopy p_MutateParamCopy = NULL;
    FnSwapPairF32 p_SwapPairF32 = NULL;
    FnAddPairF32 p_AddPairF32 = NULL;
    FnSumPairF32 p_SumPairF32 = NULL;
    FnAdjustMixed p_AdjustMixed = NULL;
    FnMixWeight p_MixWeight = NULL;
    FnTouchThree p_TouchThree = NULL;
    FnSumThree p_SumThree = NULL;
    FnAddPairI64 p_AddPairI64 = NULL;
    FnScalePairI64 p_ScalePairI64 = NULL;
    FnSumPairI64 p_SumPairI64 = NULL;
    FnAddPairI64 p_RoundTripPairI64 = NULL;
    FnSwapPairF64 p_SwapPairF64 = NULL;
    FnAddPairF64 p_AddPairF64 = NULL;
    FnSumPairF64 p_SumPairF64 = NULL;
    FnMakeF64I64 p_MakeF64I64 = NULL;
    FnMixF64I64 p_MixF64I64 = NULL;
    FnMakeI64F64 p_MakeI64F64 = NULL;
    FnMixI64F64 p_MixI64F64 = NULL;
    FnAdjustNested p_AdjustNested = NULL;
    FnNestedValue p_NestedValue = NULL;
    FnMakeNestedF32 p_MakeNestedF32 = NULL;
    FnSwapNestedF32 p_SwapNestedF32 = NULL;
    FnMakeNestedI32 p_MakeNestedI32 = NULL;
    FnSumNestedI32 p_SumNestedI32 = NULL;
    FnMakeTriple p_MakeTriple = NULL;
    FnEchoTriple p_EchoTriple = NULL;
    FnSumTriple p_SumTriple = NULL;
    FnSretShift p_SretShift = NULL;
    FnGprRollback p_GprRollback = NULL;
    FnXmmRollback p_XmmRollback = NULL;
    FnGprFailMixed p_GprFailMixed = NULL;
    FnXmmFailMixed p_XmmFailMixed = NULL;

    LOAD_REQUIRED(p_AddI32Box, lib, "AddI32Box");
    LOAD_REQUIRED(p_SumI32Box, lib, "SumI32Box");
    LOAD_REQUIRED(p_AddPairU32, lib, "AddPairU32");
    LOAD_REQUIRED(p_AddPairU64, lib, "AddPairU64");
    LOAD_REQUIRED(p_AddPairI32, lib, "AddPairI32");
    LOAD_REQUIRED(p_SumPairI32, lib, "SumPairI32");
    LOAD_REQUIRED(p_MutateParamCopy, lib, "MutateParamCopy");
    LOAD_REQUIRED(p_SwapPairF32, lib, "SwapPairF32");
    LOAD_REQUIRED(p_AddPairF32, lib, "AddPairF32");
    LOAD_REQUIRED(p_SumPairF32, lib, "SumPairF32");
    LOAD_REQUIRED(p_AdjustMixed, lib, "AdjustMixed");
    LOAD_REQUIRED(p_MixWeight, lib, "MixWeight");
    LOAD_REQUIRED(p_TouchThree, lib, "TouchThree");
    LOAD_REQUIRED(p_SumThree, lib, "SumThree");
    LOAD_REQUIRED(p_AddPairI64, lib, "AddPairI64");
    LOAD_REQUIRED(p_ScalePairI64, lib, "ScalePairI64");
    LOAD_REQUIRED(p_SumPairI64, lib, "SumPairI64");
    LOAD_REQUIRED(p_RoundTripPairI64, lib, "RoundTripPairI64");
    LOAD_REQUIRED(p_SwapPairF64, lib, "SwapPairF64");
    LOAD_REQUIRED(p_AddPairF64, lib, "AddPairF64");
    LOAD_REQUIRED(p_SumPairF64, lib, "SumPairF64");
    LOAD_REQUIRED(p_MakeF64I64, lib, "MakeF64I64");
    LOAD_REQUIRED(p_MixF64I64, lib, "MixF64I64");
    LOAD_REQUIRED(p_MakeI64F64, lib, "MakeI64F64");
    LOAD_REQUIRED(p_MixI64F64, lib, "MixI64F64");
    LOAD_REQUIRED(p_AdjustNested, lib, "AdjustNested");
    LOAD_REQUIRED(p_NestedValue, lib, "NestedValue");
    LOAD_REQUIRED(p_MakeNestedF32, lib, "MakeNestedF32");
    LOAD_REQUIRED(p_SwapNestedF32, lib, "SwapNestedF32");
    LOAD_REQUIRED(p_MakeNestedI32, lib, "MakeNestedI32");
    LOAD_REQUIRED(p_SumNestedI32, lib, "SumNestedI32");
    LOAD_REQUIRED(p_MakeTriple, lib, "MakeTriple");
    LOAD_REQUIRED(p_EchoTriple, lib, "EchoTriple");
    LOAD_REQUIRED(p_SumTriple, lib, "SumTriple");
    LOAD_REQUIRED(p_SretShift, lib, "SretShift");
    LOAD_REQUIRED(p_GprRollback, lib, "GprRollback");
    LOAD_REQUIRED(p_XmmRollback, lib, "XmmRollback");
    LOAD_REQUIRED(p_GprFailMixed, lib, "GprFailMixed");
    LOAD_REQUIRED(p_XmmFailMixed, lib, "XmmFailMixed");

    {
        I32Box a = { 11 }, b = { 31 };
        I32Box a0 = a, b0 = b;
        check_i32_box("AddI32Box", p_AddI32Box(a, b), (I32Box){ 42 });
        check_i32_box("AddI32Box input a", a, a0);
        check_i32_box("AddI32Box input b", b, b0);
        check_i32("SumI32Box", p_SumI32Box(a, 31), 42);
    }

    {
        PairU32 a = { 100u, 200u }, b = { 300u, 400u };
        PairU32 a0 = a, b0 = b;
        check_pair_u32("AddPairU32", p_AddPairU32(a, b), (PairU32){ 400u, 600u });
        check_pair_u32("AddPairU32 input a", a, a0);
        check_pair_u32("AddPairU32 input b", b, b0);

        PairU64 ua = { 0x100000000ULL, 7ULL }, ub = { 3ULL, 0x200000000ULL };
        PairU64 ua0 = ua, ub0 = ub;
        check_pair_u64("AddPairU64", p_AddPairU64(ua, ub),
                       (PairU64){ 0x100000003ULL, 0x200000007ULL });
        check_pair_u64("AddPairU64 input a", ua, ua0);
        check_pair_u64("AddPairU64 input b", ub, ub0);
    }

    {
        PairI32 p = { 3, 4 }, q = { 10, 20 };
        PairI32 p0 = p, q0 = q;
        check_pair_i32("AddPairI32", p_AddPairI32(p, q), (PairI32){ 13, 24 });
        check_pair_i32("AddPairI32 input a", p, p0);
        check_pair_i32("AddPairI32 input b", q, q0);
        check_i32("SumPairI32", p_SumPairI32(p), 7);
        PairI32 r = { 13, 24 };
        check_i32("SumPairI32 result", p_SumPairI32(r), 37);
        PairI32 neg = { -5, 2 };
        check_i32("SumPairI32 negative", p_SumPairI32(neg), -3);
        check_pair_i32("MutateParamCopy", p_MutateParamCopy(p), (PairI32){ 103, 204 });
        check_pair_i32("MutateParamCopy input", p, p0);
    }

    {
        PairF32 a = { 1.5f, -2.25f };
        PairF32 a0 = a;
        check_pair_f32("SwapPairF32", p_SwapPairF32(a), (PairF32){ -2.25f, 1.5f });
        check_pair_f32("SwapPairF32 input", a, a0);

        PairF32 x = { 1.5f, 2.5f }, y = { 0.25f, -0.5f };
        PairF32 x0 = x, y0 = y;
        PairF32 sum = p_AddPairF32(x, y);
        check_pair_f32("AddPairF32", sum, (PairF32){ 1.75f, 2.0f });
        check_pair_f32("AddPairF32 input x", x, x0);
        check_pair_f32("AddPairF32 input y", y, y0);
        check_f32("SumPairF32", p_SumPairF32(sum), 3.75f);
    }

    {
        MixedF32I32 v = { 1.5f, 10 };
        MixedF32I32 v0 = v;
        MixedF32I32 adjusted = p_AdjustMixed(v, 4);
        check_mixed("AdjustMixed", adjusted, (MixedF32I32){ 5.5f, 14 });
        check_mixed("AdjustMixed input", v, v0);
        check_f32("MixWeight", p_MixWeight(adjusted), 25.0f);
    }

    {
        ThreeI32 v = { 1, 2, 3 };
        ThreeI32 v0 = v;
        ThreeI32 touched = p_TouchThree(v, 10);
        check_three_i32("TouchThree", touched, (ThreeI32){ 11, 12, 13 });
        check_three_i32("TouchThree input", v, v0);
        check_i64("SumThree", p_SumThree(touched), 36);
    }

    {
        PairI64 a = { INT64_C(0x1122334455667788), -INT64_C(9000000000) };
        PairI64 b = { INT64_C(0x10), INT64_C(32) };
        PairI64 a0 = a, b0 = b;
        PairI64 sum = p_AddPairI64(a, b);
        check_pair_i64("AddPairI64", sum, (PairI64){ INT64_C(0x1122334455667798), -INT64_C(8999999968) });
        check_pair_i64("AddPairI64 input a", a, a0);
        check_pair_i64("AddPairI64 input b", b, b0);

        PairI64 probe = p_RoundTripPairI64(a, b);
        check_pair_i64("RoundTripPairI64", probe,
                       (PairI64){ INT64_C(0x1122334455667798), -INT64_C(8999999968) });
        check_pair_i64("RoundTripPairI64 input a", a, a0);
        check_pair_i64("RoundTripPairI64 input b", b, b0);

        PairI64 p = { INT64_C(10000000000), -INT64_C(20000000000) };
        PairI64 p0 = p;
        check_pair_i64("ScalePairI64", p_ScalePairI64(p, 3),
                       (PairI64){ INT64_C(30000000000), -INT64_C(60000000000) });
        check_pair_i64("ScalePairI64 input", p, p0);
        check_i64("SumPairI64", p_SumPairI64(p), -INT64_C(10000000000));
    }

    {
        PairF64 a = { 1.5, -2.25 };
        PairF64 a0 = a;
        check_pair_f64("SwapPairF64", p_SwapPairF64(a), (PairF64){ -2.25, 1.5 });
        check_pair_f64("SwapPairF64 input", a, a0);

        PairF64 x = { 1.5, 2.25 }, y = { 0.5, -0.75 };
        PairF64 x0 = x, y0 = y;
        PairF64 sum = p_AddPairF64(x, y);
        check_pair_f64("AddPairF64", sum, (PairF64){ 2.0, 1.5 });
        check_pair_f64("AddPairF64 input x", x, x0);
        check_pair_f64("AddPairF64 input y", y, y0);
        check_f64("SumPairF64", p_SumPairF64(sum), 3.5);
    }

    {
        PairF64I64 fi = p_MakeF64I64(2.5, INT64_C(10000000000));
        check_f64_i64("MakeF64I64", fi, (PairF64I64){ 2.5, INT64_C(10000000000) });
        check_f64("MixF64I64", p_MixF64I64(fi), 2500000002.5);

        PairI64F64 ifv = p_MakeI64F64(-7, 4.25);
        check_i64_f64("MakeI64F64", ifv, (PairI64F64){ -7, 4.25 });
        check_f64("MixI64F64", p_MixI64F64(ifv), 1.5);
    }

    {
        NestedMixed v = { { 10, 20 }, 3.5 };
        NestedMixed v0 = v;
        NestedMixed adjusted = p_AdjustNested(v, 4);
        check_nested_mixed("AdjustNested", adjusted, (NestedMixed){ { 14, 16 }, 5.5 });
        check_nested_mixed("AdjustNested input", v, v0);
        check_f64("NestedValue", p_NestedValue(adjusted), 35.5);
    }

    {
        NestedF32 nf = p_MakeNestedF32(0.25f, 0.5f, 0.75f, 1.0f);
        check_nested_f32("MakeNestedF32", nf, (NestedF32){ { 0.25f, 0.5f }, { 0.75f, 1.0f } });
        check_nested_f32("SwapNestedF32", p_SwapNestedF32(nf),
                         (NestedF32){ { 0.75f, 1.0f }, { 0.25f, 0.5f } });

        NestedI32 ni = p_MakeNestedI32(1, 2, 3, 4);
        check_nested_i32("MakeNestedI32", ni, (NestedI32){ { 1, 2 }, { 3, 4 } });
        check_i32("SumNestedI32", p_SumNestedI32(ni), 10);
    }

    {
        TripleI32 tri = p_MakeTriple(7, INT64_C(100000000000), -9);
        check_triple("MakeTriple", tri, (TripleI32){ 7, INT64_C(100000000000), -9 });
        check_triple("EchoTriple", p_EchoTriple(tri), tri);
        check_i64("SumTriple", p_SumTriple(tri), INT64_C(99999999998));

        PairI64 p = { 1000, 2000 };
        PairI64 p0 = p;
        TripleI32 shifted = p_SretShift(5, p, 2.25, 77);
        check_triple("SretShift", shifted, (TripleI32){ 5, 3009, 77 });
        check_pair_i64("SretShift input", p, p0);
    }

    {
        PairI64 p = { 6, 7 };
        int64_t gpr = p_GprRollback(1, 2, 3, 4, 5, p, 8);
        check_i64("GprRollback", gpr, INT64_C(87654321));

        PairF64 pf = { 16.25, -32.5 };
        double xmm = p_XmmRollback(1.5, 2.5, 3.5, 4.5, 5.5, 6.5, 7.5, pf, 64.75);
        check_f64("XmmRollback", xmm, 639.0);

        PairI64F64 mixed = { 1000, 9.75 };
        double gprFail = p_GprFailMixed(1, 2, 3, 4, 5, 6, mixed, 4.5);
        check_f64("GprFailMixed", gprFail, 1638.5);

        PairI64F64 mixed2 = { 2000, 11.25 };
        double xmmFail = p_XmmFailMixed(1.5, 2.5, 3.5, 4.5, 5.5, 6.5, 7.5, 8.5, mixed2, 7);
        check_f64("XmmFailMixed", xmmFail, 2933.25);
    }

    if (failures != 0) {
        printf("struct_abi_host: FAIL (%d failures)\n", failures);
        return 1;
    }
    printf("struct_abi_host: PASS\n");
    return 0;
}

int main(int argc, char** argv) {
    if (argc < 2) {
        fprintf(stderr, "usage: struct_abi_host <nife-shared-library>\n");
        return 2;
    }
    LibHandle lib = open_library(argv[1]);
    if (lib == NULL) {
        fprintf(stderr, "struct_abi_host: failed to load %s\n", argv[1]);
        return 2;
    }
    int code = run_checks(lib);
    close_library(lib);
    return code;
}
