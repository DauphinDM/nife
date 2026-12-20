#include "codegen/abi.h"
#include "frontend/lexer.h"
#include "frontend/parser.h"
#include "frontend/sema.h"
#include "support/diagnostics.h"

#include <cstdint>
#include <initializer_list>
#include <iostream>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

using namespace nife;

namespace {

int failures = 0;

void check(bool condition, const std::string& what) {
    if (!condition) {
        std::cerr << "FAIL: " << what << '\n';
        ++failures;
    }
}

void checkEq(std::uint64_t actual, std::uint64_t expected, const std::string& what) {
    if (actual != expected) {
        std::cerr << "FAIL: " << what << " (got " << actual << ", expected " << expected << ")\n";
        ++failures;
    }
}

Program analyze(const std::string& source, Diagnostics& diags) {
    Lexer lexer(source, diags);
    auto tokens = lexer.lex();
    Parser parser(std::move(tokens), diags);
    Program program = parser.parse();
    if (!diags.hasErrors()) {
        Sema sema(program, diags, false);
        sema.analyze();
    }
    return program;
}

int structIndex(const Program& program, std::string_view name) {
    for (std::size_t i = 0; i < program.structs.size(); ++i) {
        if (program.structs[i] && program.structs[i]->name == name) return static_cast<int>(i);
    }
    return -1;
}

const StructDef* structNamed(const Program& program, std::string_view name) {
    const int index = structIndex(program, name);
    return index < 0 ? nullptr : program.structs[static_cast<std::size_t>(index)].get();
}

int enumIndex(const Program& program, std::string_view name) {
    for (std::size_t i = 0; i < program.enums.size(); ++i) {
        if (program.enums[i] && program.enums[i]->name == name) return static_cast<int>(i);
    }
    return -1;
}

const EnumDef* enumNamed(const Program& program, std::string_view name) {
    const int index = enumIndex(program, name);
    return index < 0 ? nullptr : program.enums[static_cast<std::size_t>(index)].get();
}

std::string className(abi::SysVClass cls) {
    switch (cls) {
        case abi::SysVClass::NoClass: return "NoClass";
        case abi::SysVClass::Integer: return "Integer";
        case abi::SysVClass::Sse: return "Sse";
        case abi::SysVClass::Memory: return "Memory";
    }
    return "Unknown";
}

void checkSysV(const abi::SysVClassification& actual, std::string_view name, std::uint32_t size,
               bool memory, std::initializer_list<abi::SysVClass> chunks, unsigned integerCount,
               unsigned sseCount, const std::string& which) {
    const std::string label = std::string(name) + " (" + which + ")";
    checkEq(actual.size, size, label + " size");
    check(actual.memory == memory, label + " memory flag");
    check(actual.inMemory() == memory, label + " inMemory()");
    check(actual.inRegisters() == !memory, label + " inRegisters()");
    checkEq(actual.chunks.size(), chunks.size(), label + " chunk count");
    std::size_t index = 0;
    for (abi::SysVClass expected : chunks) {
        if (index >= actual.chunks.size()) break;
        if (actual.chunks[index] != expected) {
            check(false, label + " chunk " + std::to_string(index) + " expected " +
                             className(expected) + ", got " + className(actual.chunks[index]));
        }
        ++index;
    }
    checkEq(actual.integerCount, integerCount, label + " integerCount");
    checkEq(actual.sseCount, sseCount, label + " sseCount");
}

void expectSysV(const Program& program, std::string_view name, std::uint32_t size, bool memory,
                std::initializer_list<abi::SysVClass> chunks, unsigned integerCount,
                unsigned sseCount) {
    const StructDef* def = structNamed(program, name);
    check(def != nullptr, std::string(name) + ": struct missing from analyzed program");
    if (!def) return;
    checkEq(def->size, size, std::string(name) + " declared size");
    checkSysV(abi::classifySysVAggregate(*def, program), name, size, memory, chunks,
              integerCount, sseCount, "classifySysVAggregate(struct)");
    checkSysV(abi::classifySysV(*def, program), name, size, memory, chunks, integerCount,
              sseCount, "classifySysV(struct)");
    const int index = structIndex(program, name);
    if (index >= 0) {
        const Type type = Type::structType(index, std::string(name));
        check(type.isAggregate(), std::string(name) + " type is aggregate");
        checkSysV(abi::classifySysVAggregate(type, program), name, size, memory, chunks,
                  integerCount, sseCount, "classifySysVAggregate(Type)");
        checkSysV(abi::classifySysV(type, program), name, size, memory, chunks, integerCount,
                  sseCount, "classifySysV(Type)");
    }
}

void checkWindows(const abi::WindowsClassification& actual, std::string_view name,
                  std::uint32_t size, const std::string& which) {
    const bool direct = abi::windowsDirectAggregateSize(size);
    const std::string label = std::string(name) + " (" + which + ")";
    checkEq(actual.size, size, label + " size");
    check(actual.direct == direct, label + " direct predicate");
    check(actual.byReference == !direct, label + " byReference predicate");
    check(actual.sret == !direct, label + " sret predicate");
}

void expectWindows(const Program& program, std::string_view name, std::uint32_t size) {
    const StructDef* def = structNamed(program, name);
    check(def != nullptr, std::string(name) + ": struct missing for Windows classification");
    if (!def) return;
    checkEq(def->size, size, std::string(name) + " declared Windows size");
    checkWindows(abi::classifyWindowsAggregate(*def, program), name, size,
                 "classifyWindowsAggregate(struct)");
    checkWindows(abi::classifyWindows(*def, program), name, size, "classifyWindows(struct)");
    const int index = structIndex(program, name);
    if (index >= 0) {
        const Type type = Type::structType(index, std::string(name));
        checkWindows(abi::classifyWindowsAggregate(type, program), name, size,
                     "classifyWindowsAggregate(Type)");
        checkWindows(abi::classifyWindows(type, program), name, size, "classifyWindows(Type)");
    }
}

void checkWindowsForcedNonDirect(const abi::WindowsClassification& actual, std::string_view name,
                                 std::uint32_t size, const std::string& which) {
    const std::string label = std::string(name) + " (" + which + ")";
    checkEq(actual.size, size, label + " size");
    check(!actual.direct, label + " direct must be false even at a direct size");
    check(actual.byReference, label + " byReference");
    check(actual.sret, label + " sret");
}

void expectWindowsForcedNonDirect(const Program& program, std::string_view name,
                                  std::uint32_t size) {
    const StructDef* def = structNamed(program, name);
    check(def != nullptr, std::string(name) + ": struct missing for non-direct Windows classification");
    if (!def) return;
    checkEq(def->size, size, std::string(name) + " declared Windows size");
    checkWindowsForcedNonDirect(abi::classifyWindowsAggregate(*def, program), name, size,
                                "classifyWindowsAggregate(struct)");
    checkWindowsForcedNonDirect(abi::classifyWindows(*def, program), name, size,
                                "classifyWindows(struct)");
    const int index = structIndex(program, name);
    if (index >= 0) {
        const Type type = Type::structType(index, std::string(name));
        checkWindowsForcedNonDirect(abi::classifyWindowsAggregate(type, program), name, size,
                                    "classifyWindowsAggregate(Type)");
        checkWindowsForcedNonDirect(abi::classifyWindows(type, program), name, size,
                                    "classifyWindows(Type)");
    }
}

void expectPayloadEnumLayout(const Program& program, std::string_view name, std::uint32_t size,
                             std::uint32_t align) {
    const EnumDef* def = enumNamed(program, name);
    check(def != nullptr, std::string(name) + ": payload enum missing");
    if (!def) return;
    check(def->hasPayload, std::string(name) + " has payload");
    checkEq(def->size, size, std::string(name) + " declared size");
    checkEq(def->align, align, std::string(name) + " declared align");
    const int index = enumIndex(program, name);
    const Type type = Type::payloadEnumType(index, std::string(name));
    check(type.isAggregate() && type.isEnum() && type.isPayloadEnum(),
          std::string(name) + " Type payload enum predicates");
    checkSysV(abi::classifySysVAggregate(type, program), name, size, true, {}, 0, 0,
              "classifySysVAggregate(payload enum Type)");
    checkSysV(abi::classifySysV(type, program), name, size, true, {}, 0, 0,
              "classifySysV(payload enum Type)");
    checkWindowsForcedNonDirect(abi::classifyWindowsAggregate(type, program), name, size,
                                "Windows payload enum Type");
    checkWindowsForcedNonDirect(abi::classifyWindows(type, program), name, size,
                                "Windows payload enum Type");
}

void expectState(const abi::SysVRegisterState& state, unsigned gpr, unsigned xmm,
                 const std::string& label) {
    checkEq(state.gpr, gpr, label + " gpr");
    checkEq(state.xmm, xmm, label + " xmm");
}

void expectRemaining(const abi::SysVRegisterState& state, unsigned gpr, unsigned xmm,
                     const std::string& label) {
    checkEq(state.gprRemaining(), gpr, label + " gprRemaining");
    checkEq(state.xmmRemaining(), xmm, label + " xmmRemaining");
}

void expectPlacement(const abi::SysVPlacement& placement, bool registers,
                     std::initializer_list<abi::SysVClass> classes,
                     std::initializer_list<unsigned> regs, const std::string& label) {
    check(placement.registers == registers, label + " registers");
    checkEq(placement.chunkClasses.size(), classes.size(), label + " chunkClasses size");
    checkEq(placement.chunkRegisters.size(), regs.size(), label + " chunkRegisters size");
    std::size_t index = 0;
    for (abi::SysVClass expected : classes) {
        if (index < placement.chunkClasses.size()) {
            check(placement.chunkClasses[index] == expected, label + " chunkClass");
        }
        ++index;
    }
    index = 0;
    for (unsigned expected : regs) {
        if (index < placement.chunkRegisters.size()) {
            checkEq(placement.chunkRegisters[index], expected, label + " chunkRegister");
        }
        ++index;
    }
}

} // namespace

int main() {
    const std::string source = R"(
namespace Abi;
using std;

public struct B1 { public bool A; }
public struct B2 { public bool A; public bool B; }
public struct B3 { public bool A; public bool B; public bool C; }
public struct B4 { public bool A; public bool B; public bool C; public bool D; }
public struct B5 { public bool A; public bool B; public bool C; public bool D; public bool E; }
public struct B6 { public bool A; public bool B; public bool C; public bool D; public bool E; public bool F; }
public struct B7 { public bool A; public bool B; public bool C; public bool D; public bool E; public bool F; public bool G; }
public struct B8 {
    public bool A; public bool B; public bool C; public bool D;
    public bool E; public bool F; public bool G; public bool H;
}
public struct I32Only { public i32 V; }
public struct U32Only { public u32 V; }
public struct F32Only { public f32 V; }
public struct I64Only { public i64 V; }
public struct U64Only { public u64 V; }
public struct F64Only { public f64 V; }
public struct StrOnly { public str V; }
public struct PairI32 { public i32 A; public i32 B; }
public struct PairF32 { public f32 A; public f32 B; }
public struct PairF32I32 { public f32 F; public i32 I; }
public struct PairI32F32 { public i32 I; public f32 F; }
public struct Pad8 { public bool B; public i32 I; }
public struct Pad8Float { public f32 F; public bool B; }
public struct Pad12 { public bool B; public i32 I; public bool C; }
public struct PairI64 { public i64 A; public i64 B; }
public struct PairF64 { public f64 A; public f64 B; }
public struct QuadF32 { public f32 A; public f32 B; public f32 C; public f32 D; }
public struct PairF64I64 { public f64 F; public i64 I; }
public struct PairI64F64 { public i64 I; public f64 F; }
public struct BoolF64 { public bool B; public f64 F; }
public struct F64Bool { public f64 F; public bool B; }
public struct NestedF32Pair { public PairF32 Lo; public PairF32 Hi; }
public struct NestedI32Pair { public PairI32 Lo; public PairI32 Hi; }
public struct Bool17 { public B8 Low; public B8 Mid; public bool High; }
public struct Mem24 { public PairI64 P; public i64 T; }
public struct PadMem24 { public bool B; public i64 X; public bool C; }
public struct Mem32 { public PairI64 A; public PairI64 B; }

public enum Kind { A = 1, B = -2, C }
public enum Flag { Off, On }
public struct EnumOnly { public Kind A; public Kind B; }
public struct EnumPad8 { public bool B; public Kind K; }
public struct EnumI32Mix { public Kind K; public i32 N; }
public struct EnumFloatMix { public Kind K; public f32 F; }
public struct FloatEnumMix { public f32 F; public Kind K; }
public struct Enum12 { public Kind A; public i32 B; public Kind C; }
public struct EnumBox16 { public Kind A; public Kind B; public f64 F; }
public struct EnumQuad16 { public Kind A; public Kind B; public Flag C; public Flag D; }
public struct Enum20 { public Kind K; public i32 A; public i32 B; public i32 C; public bool Flag; }
public struct Enum24 { public Kind K; public i64 X; public i64 Y; }
public struct EnumNested { public EnumOnly E; public i32 N; }
public struct EnumPadNested { public bool B; public EnumOnly E; }

public enum PayloadSmall { A(bool), B(i32) }
public enum PayloadWide { A(i64), B(f32, bool) }
public enum PayloadResult { Ok(i32, str), Err(i32), None }
public struct Payload8 { public PayloadSmall S; }
public struct Payload16 { public PayloadWide W; }
public struct Payload24 { public PayloadResult R; }
public struct Payload16Pair { public PayloadSmall A; public PayloadSmall B; }
public struct Payload24Mixed { public PayloadWide W; public i32 N; }
public struct PayloadNested { public Payload16 W; public i32 N; }

public i32 Main() => 0;
)";

    Diagnostics diags;
    Program program = analyze(source, diags);
    check(!diags.hasErrors(), "ABI matrix source should analyze cleanly");
    if (diags.hasErrors()) {
        for (const auto& d : diags.items()) std::cerr << d.code << ": " << d.message << '\n';
        return 1;
    }

    // System V register classification: odd/bool-only sizes and scalar fields.
    expectSysV(program, "B1", 1, false, {abi::SysVClass::Integer}, 1, 0);
    expectSysV(program, "B2", 2, false, {abi::SysVClass::Integer}, 1, 0);
    expectSysV(program, "B3", 3, false, {abi::SysVClass::Integer}, 1, 0);
    expectSysV(program, "B4", 4, false, {abi::SysVClass::Integer}, 1, 0);
    expectSysV(program, "B5", 5, false, {abi::SysVClass::Integer}, 1, 0);
    expectSysV(program, "B6", 6, false, {abi::SysVClass::Integer}, 1, 0);
    expectSysV(program, "B7", 7, false, {abi::SysVClass::Integer}, 1, 0);
    expectSysV(program, "B8", 8, false, {abi::SysVClass::Integer}, 1, 0);
    expectSysV(program, "I32Only", 4, false, {abi::SysVClass::Integer}, 1, 0);
    expectSysV(program, "U32Only", 4, false, {abi::SysVClass::Integer}, 1, 0);
    expectSysV(program, "F32Only", 4, false, {abi::SysVClass::Sse}, 0, 1);
    expectSysV(program, "I64Only", 8, false, {abi::SysVClass::Integer}, 1, 0);
    expectSysV(program, "U64Only", 8, false, {abi::SysVClass::Integer}, 1, 0);
    expectSysV(program, "F64Only", 8, false, {abi::SysVClass::Sse}, 0, 1);
    expectSysV(program, "StrOnly", 8, false, {abi::SysVClass::Integer}, 1, 0);
    expectSysV(program, "PairI32", 8, false, {abi::SysVClass::Integer}, 1, 0);
    expectSysV(program, "PairF32", 8, false, {abi::SysVClass::Sse}, 0, 1);
    expectSysV(program, "PairF32I32", 8, false, {abi::SysVClass::Integer}, 1, 0);
    expectSysV(program, "PairI32F32", 8, false, {abi::SysVClass::Integer}, 1, 0);
    expectSysV(program, "Pad8", 8, false, {abi::SysVClass::Integer}, 1, 0);
    expectSysV(program, "Pad8Float", 8, false, {abi::SysVClass::Integer}, 1, 0);

    // 12-byte and 16-byte aggregates: chunk merging, independent class counts.
    expectSysV(program, "Pad12", 12, false,
               {abi::SysVClass::Integer, abi::SysVClass::Integer}, 2, 0);
    expectSysV(program, "PairI64", 16, false,
               {abi::SysVClass::Integer, abi::SysVClass::Integer}, 2, 0);
    expectSysV(program, "PairF64", 16, false, {abi::SysVClass::Sse, abi::SysVClass::Sse}, 0, 2);
    expectSysV(program, "QuadF32", 16, false, {abi::SysVClass::Sse, abi::SysVClass::Sse}, 0, 2);
    expectSysV(program, "PairF64I64", 16, false,
               {abi::SysVClass::Sse, abi::SysVClass::Integer}, 1, 1);
    expectSysV(program, "PairI64F64", 16, false,
               {abi::SysVClass::Integer, abi::SysVClass::Sse}, 1, 1);
    expectSysV(program, "BoolF64", 16, false,
               {abi::SysVClass::Integer, abi::SysVClass::Sse}, 1, 1);
    expectSysV(program, "F64Bool", 16, false,
               {abi::SysVClass::Sse, abi::SysVClass::Integer}, 1, 1);
    expectSysV(program, "NestedF32Pair", 16, false,
               {abi::SysVClass::Sse, abi::SysVClass::Sse}, 0, 2);
    expectSysV(program, "NestedI32Pair", 16, false,
               {abi::SysVClass::Integer, abi::SysVClass::Integer}, 2, 0);

    // >16 bytes: MEMORY, regardless of field contents.
    expectSysV(program, "Bool17", 17, true, {}, 0, 0);
    expectSysV(program, "Mem24", 24, true, {}, 0, 0);
    expectSysV(program, "PadMem24", 24, true, {}, 0, 0);
    expectSysV(program, "Mem32", 32, true, {}, 0, 0);

    // Enum fields are 4-byte INTEGER scalars for System V classification.
    expectSysV(program, "EnumOnly", 8, false, {abi::SysVClass::Integer}, 1, 0);
    expectSysV(program, "EnumPad8", 8, false, {abi::SysVClass::Integer}, 1, 0);
    expectSysV(program, "EnumI32Mix", 8, false, {abi::SysVClass::Integer}, 1, 0);
    expectSysV(program, "EnumFloatMix", 8, false, {abi::SysVClass::Integer}, 1, 0);
    expectSysV(program, "FloatEnumMix", 8, false, {abi::SysVClass::Integer}, 1, 0);
    expectSysV(program, "Enum12", 12, false,
               {abi::SysVClass::Integer, abi::SysVClass::Integer}, 2, 0);
    expectSysV(program, "EnumBox16", 16, false,
               {abi::SysVClass::Integer, abi::SysVClass::Sse}, 1, 1);
    expectSysV(program, "EnumQuad16", 16, false,
               {abi::SysVClass::Integer, abi::SysVClass::Integer}, 2, 0);
    expectSysV(program, "Enum20", 20, true, {}, 0, 0);
    expectSysV(program, "Enum24", 24, true, {}, 0, 0);
    expectSysV(program, "EnumNested", 12, false,
               {abi::SysVClass::Integer, abi::SysVClass::Integer}, 2, 0);
    expectSysV(program, "EnumPadNested", 12, false,
               {abi::SysVClass::Integer, abi::SysVClass::Integer}, 2, 0);

    // Payload enums and structs containing them are always MEMORY-class on
    // System V, never split into register chunks, regardless of size.
    expectSysV(program, "Payload8", 8, true, {}, 0, 0);
    expectSysV(program, "Payload16", 16, true, {}, 0, 0);
    expectSysV(program, "Payload24", 24, true, {}, 0, 0);
    expectSysV(program, "Payload16Pair", 16, true, {}, 0, 0);
    expectSysV(program, "Payload24Mixed", 24, true, {}, 0, 0);
    expectSysV(program, "PayloadNested", 24, true, {}, 0, 0);
    expectPayloadEnumLayout(program, "PayloadSmall", 8, 4);
    expectPayloadEnumLayout(program, "PayloadWide", 16, 8);
    expectPayloadEnumLayout(program, "PayloadResult", 24, 8);

    const StructDef* enumOnlyDef = structNamed(program, "EnumOnly");
    check(enumOnlyDef != nullptr, "EnumOnly struct present");
    if (enumOnlyDef) {
        checkEq(enumOnlyDef->fields.size(), 2, "EnumOnly field count");
        for (const StructField& field : enumOnlyDef->fields) {
            check(field.type.isEnum(), "EnumOnly field resolves to enum type");
            check(!field.type.isAggregate(), "enum field is not an aggregate");
        }
    }

    // Defensive classifier cases: unsupported field kind and non-aggregate type.
    {
        StructDef raw;
        raw.name = "RawBuffer";
        raw.size = 8;
        raw.align = 8;
        StructField field;
        field.name = "Data";
        field.type = Type::Buffer;
        field.offset = 0;
        raw.fields.push_back(field);
        const auto cls = abi::classifySysVAggregate(raw, program);
        checkSysV(cls, "RawBuffer", 8, true, {}, 0, 0, "manual unsupported field");

        StructDef rawEnum;
        rawEnum.name = "RawEnum";
        rawEnum.size = 4;
        rawEnum.align = 4;
        StructField enumField;
        enumField.name = "Value";
        enumField.type = Type::enumType(0, "Kind");
        enumField.offset = 0;
        rawEnum.fields.push_back(enumField);
        const auto enumCls = abi::classifySysVAggregate(rawEnum, program);
        checkSysV(enumCls, "RawEnum", 4, false, {abi::SysVClass::Integer}, 1, 0,
                  "manual enum field");
        const auto enumWin = abi::classifyWindowsAggregate(rawEnum, program);
        checkWindows(enumWin, "RawEnum", 4, "manual enum field");

        const auto enumScalar = abi::classifySysVAggregate(Type::enumType(0, "Kind"), program);
        checkSysV(enumScalar, "Kind", 0, true, {}, 0, 0, "enum type is not aggregate");
        const auto enumScalarWin =
            abi::classifyWindowsAggregate(Type::enumType(0, "Kind"), program);
        checkWindows(enumScalarWin, "Kind", 0, "enum type is not aggregate");

        StructDef rawPayload;
        rawPayload.name = "RawPayload";
        rawPayload.size = 8;
        rawPayload.align = 4;
        const int payloadSmallId = enumIndex(program, "PayloadSmall");
        StructField payloadField;
        payloadField.name = "P";
        payloadField.type = Type::payloadEnumType(payloadSmallId, "PayloadSmall");
        payloadField.offset = 0;
        rawPayload.fields.push_back(payloadField);
        const auto rawPayloadCls = abi::classifySysVAggregate(rawPayload, program);
        checkSysV(rawPayloadCls, "RawPayload", 8, true, {}, 0, 0,
                  "manual payload enum field");
        const auto rawPayloadWin = abi::classifyWindowsAggregate(rawPayload, program);
        checkWindowsForcedNonDirect(rawPayloadWin, "RawPayload", 8,
                                    "manual payload enum field");
        const auto rawPayloadTypeCls =
            abi::classifySysVAggregate(payloadField.type, program);
        checkSysV(rawPayloadTypeCls, "PayloadSmall", 8, true, {}, 0, 0,
                  "manual payload enum Type");
        const auto rawPayloadTypeWin =
            abi::classifyWindowsAggregate(payloadField.type, program);
        checkWindowsForcedNonDirect(rawPayloadTypeWin, "PayloadSmall", 8,
                                    "manual payload enum Type");

        const auto nonAggregate = abi::classifySysVAggregate(Type::I32, program);
        checkSysV(nonAggregate, "I32", 0, true, {}, 0, 0, "non-aggregate type");
        const auto badId = abi::classifySysVAggregate(Type::structType(999), program);
        checkSysV(badId, "bad struct id", 0, true, {}, 0, 0, "invalid struct id");
    }

    // Windows x64 classification depends only on exact size 1/2/4/8 direct.
    expectWindows(program, "B1", 1);
    expectWindows(program, "B2", 2);
    expectWindows(program, "B3", 3);
    expectWindows(program, "B4", 4);
    expectWindows(program, "B5", 5);
    expectWindows(program, "B6", 6);
    expectWindows(program, "B7", 7);
    expectWindows(program, "B8", 8);
    expectWindows(program, "I32Only", 4);
    expectWindows(program, "U32Only", 4);
    expectWindows(program, "F32Only", 4);
    expectWindows(program, "I64Only", 8);
    expectWindows(program, "U64Only", 8);
    expectWindows(program, "F64Only", 8);
    expectWindows(program, "StrOnly", 8);
    expectWindows(program, "PairI32", 8);
    expectWindows(program, "PairF32", 8);
    expectWindows(program, "PairF32I32", 8);
    expectWindows(program, "PairI32F32", 8);
    expectWindows(program, "Pad8", 8);
    expectWindows(program, "Pad8Float", 8);
    expectWindows(program, "Pad12", 12);
    expectWindows(program, "PairI64", 16);
    expectWindows(program, "PairF64", 16);
    expectWindows(program, "QuadF32", 16);
    expectWindows(program, "PairF64I64", 16);
    expectWindows(program, "PairI64F64", 16);
    expectWindows(program, "BoolF64", 16);
    expectWindows(program, "F64Bool", 16);
    expectWindows(program, "NestedF32Pair", 16);
    expectWindows(program, "NestedI32Pair", 16);
    expectWindows(program, "Bool17", 17);
    expectWindows(program, "Mem24", 24);
    expectWindows(program, "PadMem24", 24);
    expectWindows(program, "Mem32", 32);
    expectWindows(program, "EnumOnly", 8);
    expectWindows(program, "EnumPad8", 8);
    expectWindows(program, "EnumI32Mix", 8);
    expectWindows(program, "EnumFloatMix", 8);
    expectWindows(program, "FloatEnumMix", 8);
    expectWindows(program, "Enum12", 12);
    expectWindows(program, "EnumBox16", 16);
    expectWindows(program, "EnumQuad16", 16);
    expectWindows(program, "Enum20", 20);
    expectWindows(program, "Enum24", 24);
    expectWindows(program, "EnumNested", 12);
    expectWindows(program, "EnumPadNested", 12);

    // Payload enums and containing structs stay non-direct/by-reference/sret
    // on Windows even for otherwise direct sizes 8, 16, or 24.
    expectWindowsForcedNonDirect(program, "Payload8", 8);
    expectWindowsForcedNonDirect(program, "Payload16", 16);
    expectWindowsForcedNonDirect(program, "Payload24", 24);
    expectWindowsForcedNonDirect(program, "Payload16Pair", 16);
    expectWindowsForcedNonDirect(program, "Payload24Mixed", 24);
    expectWindowsForcedNonDirect(program, "PayloadNested", 24);

    for (std::uint32_t size = 0; size <= 33; ++size) {
        const bool direct = size == 1 || size == 2 || size == 4 || size == 8;
        const std::string label = "size " + std::to_string(size);
        check(abi::windowsDirectAggregateSize(size) == direct, label + " windowsDirectAggregateSize");
        check(abi::isWindowsDirectSize(size) == direct, label + " isWindowsDirectSize");
        check(abi::windowsDirectSize(size) == direct, label + " windowsDirectSize");
        check(abi::windowsParamByReference(size) == !direct, label + " windowsParamByReference");
        check(abi::windowsReturnBySret(size) == !direct, label + " windowsReturnBySret");
        const std::uint32_t rounded = (size + 7u) & ~7u;
        checkEq(abi::roundUpTo8(size), rounded, label + " roundUpTo8");
    }
    checkEq(abi::kSysVMaxRegisterAggregateSize, 16, "SysV max register aggregate size");
    checkEq(abi::kSysVGprCount, 6, "SysV GPR count");
    checkEq(abi::kSysVXmmCount, 8, "SysV XMM count");
    checkEq(abi::kWindowsPositionalSlotCount, 4, "Windows positional slot count");
    checkEq(abi::kWindowsShadowSpace, 32, "Windows shadow space");
    check(abi::SysVClass::NO_CLASS == abi::SysVClass::NoClass, "NO_CLASS alias");
    check(abi::SysVClass::INTEGER == abi::SysVClass::Integer, "INTEGER alias");
    check(abi::SysVClass::SSE == abi::SysVClass::Sse, "SSE alias");
    check(abi::SysVClass::MEMORY == abi::SysVClass::Memory, "MEMORY alias");

    // Register state helpers.
    {
        abi::SysVRegisterState state{4, 7};
        expectState(state, 4, 7, "state");
        expectRemaining(state, 2, 1, "state");
        state.gpr = 6;
        state.xmm = 8;
        expectRemaining(state, 0, 0, "exhausted state");
        state.gpr = 99;
        state.xmm = 99;
        expectRemaining(state, 0, 0, "over-exhausted state");
    }

    const StructDef& pairI64 = *structNamed(program, "PairI64");
    const StructDef& pairF64 = *structNamed(program, "PairF64");
    const StructDef& pairF64I64 = *structNamed(program, "PairF64I64");
    const StructDef& pairI64F64 = *structNamed(program, "PairI64F64");
    const StructDef& bool17 = *structNamed(program, "Bool17");
    const auto clsPairI64 = abi::classifySysV(pairI64, program);
    const auto clsPairF64 = abi::classifySysV(pairF64, program);
    const auto clsPairF64I64 = abi::classifySysV(pairF64I64, program);
    const auto clsPairI64F64 = abi::classifySysV(pairI64F64, program);
    const auto clsBool17 = abi::classifySysV(bool17, program);

    {
        abi::SysVRegisterState state{0, 0};
        abi::SysVPlacement placement;
        check(abi::sysVCanFitInRegisters(clsPairI64, state), "pairI64 fits at start");
        check(abi::sysVPlaceAggregate(clsPairI64, state, &placement), "pairI64 placement");
        expectState(state, 2, 0, "after pairI64");
        expectPlacement(placement, true,
                        {abi::SysVClass::Integer, abi::SysVClass::Integer}, {0, 1},
                        "pairI64 placement");
        check(!abi::sysVPlaceAggregate(clsBool17, state, nullptr), "MEMORY never registers");
        expectState(state, 2, 0, "after rejected memory aggregate");
    }

    {
        // Two GPRs needed but only one remains: atomic rollback, state untouched.
        abi::SysVRegisterState state{5, 0};
        abi::SysVPlacement placement;
        placement.chunkClasses.push_back(abi::SysVClass::Sse);
        check(!abi::sysVCanFitInRegisters(clsPairI64, state), "pairI64 does not fit with one GPR");
        check(!abi::sysVPlaceAggregate(clsPairI64, state, &placement),
              "pairI64 placement rejected");
        expectState(state, 5, 0, "GPR rollback state");
        expectPlacement(placement, false, {abi::SysVClass::Sse}, {}, "untouched placement");
        check(abi::sysVCanFitInRegisters(clsPairF64, state),
              "SSE-only aggregate still fits when GPR exhausted");
    }

    {
        // Two XMMs needed but only one remains: rollback leaves both counters untouched.
        abi::SysVRegisterState state{0, 7};
        abi::SysVPlacement placement;
        check(!abi::sysVPlaceAggregate(clsPairF64, state, &placement),
              "pairF64 rejected with one XMM");
        expectState(state, 0, 7, "XMM rollback state");
        expectPlacement(placement, false, {}, {}, "untouched XMM placement");
        check(abi::sysVCanFitInRegisters(clsPairI64, state),
              "integer aggregate still fits when XMM exhausted");
    }

    {
        // Mixed aggregate fails on XMM availability and must not consume the free GPR.
        abi::SysVRegisterState state{4, 8};
        abi::SysVPlacement placement;
        check(!abi::sysVPlaceAggregate(clsPairI64F64, state, &placement),
              "pairI64F64 rejected when XMM full");
        expectState(state, 4, 8, "mixed rollback GPR preserved");
        check(abi::sysVCanFitInRegisters(clsPairI64, state),
              "pairI64 still fits after mixed rollback");
        check(abi::sysVPlaceAggregate(clsPairI64, state, &placement),
              "pairI64 placement after mixed rollback");
        expectState(state, 6, 8, "state after pairI64 following rollback");
        expectPlacement(placement, true,
                        {abi::SysVClass::Integer, abi::SysVClass::Integer}, {4, 5},
                        "pairI64 post-rollback registers");
    }

    {
        // Independent GPR/XMM counters and per-class register sequences.
        abi::SysVRegisterState state{2, 3};
        abi::SysVPlacement placement;
        check(abi::sysVPlaceAggregate(clsPairF64I64, state, &placement),
              "mixed SSE/INTEGER placement");
        expectState(state, 3, 4, "after mixed placement");
        expectPlacement(placement, true,
                        {abi::SysVClass::Sse, abi::SysVClass::Integer}, {3, 2},
                        "mixed SSE/INTEGER placement");
    }

    {
        abi::SysVRegisterState state{2, 3};
        abi::SysVPlacement placement;
        check(abi::sysVPlaceAggregate(clsPairF64, state, &placement), "pairF64 placement");
        expectState(state, 2, 5, "after pairF64");
        expectPlacement(placement, true, {abi::SysVClass::Sse, abi::SysVClass::Sse}, {3, 4},
                        "pairF64 placement");
    }

    {
        abi::SysVRegisterState state{2, 3};
        abi::SysVPlacement placement;
        check(abi::sysVPlaceAggregate(clsPairI64, state, &placement), "pairI64 offset placement");
        expectState(state, 4, 3, "after offset pairI64");
        expectPlacement(placement, true,
                        {abi::SysVClass::Integer, abi::SysVClass::Integer}, {2, 3},
                        "pairI64 offset placement");
    }

    {
        abi::SysVRegisterState state{6, 8};
        abi::SysVPlacement placement;
        check(!abi::sysVPlaceAggregate(clsPairI64, state, &placement),
              "pairI64 rejected with both full");
        expectState(state, 6, 8, "full rollback state");
        check(!abi::sysVPlaceAggregate(clsBool17, state, nullptr),
              "MEMORY rejected at full state");
        expectState(state, 6, 8, "memory rollback state");
    }

    {
        // Counters may have overflowed past their limits after scalar spills;
        // the other register class must still be independently available.
        abi::SysVRegisterState state{7, 0};
        abi::SysVPlacement placement;
        check(abi::sysVCanFitInRegisters(clsPairF64, state),
              "SSE-only aggregate fits after GPR scalar spill");
        check(abi::sysVPlaceAggregate(clsPairF64, state, &placement),
              "SSE-only aggregate placement after GPR scalar spill");
        expectState(state, 7, 2, "state after SSE aggregate with spilled GPR");
        expectPlacement(placement, true, {abi::SysVClass::Sse, abi::SysVClass::Sse},
                        {0, 1}, "SSE aggregate after spilled GPR");
    }

    {
        abi::SysVRegisterState state{0, 9};
        abi::SysVPlacement placement;
        check(abi::sysVCanFitInRegisters(clsPairI64, state),
              "integer aggregate fits after XMM scalar spill");
        check(abi::sysVPlaceAggregate(clsPairI64, state, &placement),
              "integer aggregate placement after XMM scalar spill");
        expectState(state, 2, 9, "state after integer aggregate with spilled XMM");
        expectPlacement(placement, true,
                        {abi::SysVClass::Integer, abi::SysVClass::Integer}, {0, 1},
                        "integer aggregate after spilled XMM");
    }

    {
        // Deep acyclic nesting must not hit an arbitrary depth cutoff.
        std::string deepSource =
            "namespace Deep;\npublic void Main() {}\n"
            "public struct S0 { public i64 V; }\n";
        for (int i = 1; i <= 72; ++i) {
            deepSource += "public struct S" + std::to_string(i) + " { public S" +
                          std::to_string(i - 1) + " V; }\n";
        }
        Diagnostics deepDiags;
        Program deepProgram = analyze(deepSource, deepDiags);
        check(!deepDiags.hasErrors(), "deep acyclic struct chain should analyze cleanly");
        const StructDef* top = structNamed(deepProgram, "S72");
        check(top != nullptr, "deep chain top struct present");
        if (top) {
            const auto cls = abi::classifySysVAggregate(*top, deepProgram);
            check(!cls.memory, "72-deep acyclic struct stays in register class");
            checkEq(cls.size, 8, "72-deep struct size");
            checkEq(cls.integerCount, 1, "72-deep struct integer count");
            checkEq(cls.sseCount, 0, "72-deep struct sse count");
            check(cls.chunks.size() == 1 && cls.chunks[0] == abi::SysVClass::Integer,
                  "72-deep struct chunk class");
        }

        Diagnostics cycleDiags;
        Program cycleProgram = analyze(R"(
namespace Cycle;
public void Main() {}
public struct Node { public i64 V; public Node Next; }
)",
                                       cycleDiags);
        const StructDef* node = structNamed(cycleProgram, "Node");
        check(node != nullptr, "cyclic struct present for classifier safety check");
        if (node) {
            const auto cls = abi::classifySysVAggregate(*node, cycleProgram);
            check(cls.memory, "cyclic struct falls back to MEMORY without recursing forever");
        }
    }

    {
        // Shared nested struct DAGs in export/extern allowlist checks must be
        // memoized; a 28-level diamond DAG would otherwise take exponential time.
        std::string dagSource =
            "namespace Dag;\npublic void Main() {}\n"
            "public struct S0 { public i32 V; }\n";
        for (int i = 1; i <= 28; ++i) {
            dagSource += "public struct S" + std::to_string(i) + " { public S" +
                         std::to_string(i - 1) + " A; public S" + std::to_string(i - 1) +
                         " B; }\n";
        }
        dagSource += "extern(\"libdag.so\", \"dag.dll\") S28 ExtDag(S28 v);\n";
        Diagnostics dagDiags;
        analyze(dagSource, dagDiags);
        check(!dagDiags.hasErrors(), "28-level numeric struct DAG allowlist should analyze quickly");
    }

    return failures == 0 ? 0 : 1;
}
