#pragma once

#include "codegen/target.h"
#include "frontend/ast.h"

#include <algorithm>
#include <cstdint>
#include <utility>
#include <vector>

namespace nife::abi {

// System V AMD64 aggregate classification for the Nife field subset
// (naturally aligned bool/i32/u32/f32/i64/u64/f64/str and nested structs,
// maximum alignment 8, no arrays/unions/vectors/long double/complex).
inline constexpr std::uint32_t kSysVMaxRegisterAggregateSize = 16;
inline constexpr unsigned kSysVGprCount = 6;
inline constexpr unsigned kSysVXmmCount = 8;
inline constexpr unsigned kWindowsPositionalSlotCount = 4;
inline constexpr std::uint32_t kWindowsShadowSpace = 32;

enum class SysVClass : std::uint8_t {
    NoClass = 0,
    Integer = 1,
    Sse = 2,
    Memory = 3,
    NO_CLASS = NoClass,
    INTEGER = Integer,
    SSE = Sse,
    MEMORY = Memory,
};

struct SysVClassification {
    std::uint32_t size = 0;
    bool memory = false;
    std::vector<SysVClass> chunks;
    unsigned integerCount = 0;
    unsigned sseCount = 0;

    bool inMemory() const { return memory; }
    bool inRegisters() const { return !memory; }
};

struct WindowsClassification {
    std::uint32_t size = 0;
    bool direct = false;
    bool byReference = false;
    bool sret = false;
};

inline bool windowsDirectAggregateSize(std::uint32_t size) {
    return size == 1 || size == 2 || size == 4 || size == 8;
}

inline bool isWindowsDirectSize(std::uint32_t size) { return windowsDirectAggregateSize(size); }
inline bool windowsDirectSize(std::uint32_t size) { return windowsDirectAggregateSize(size); }

inline bool windowsParamByReference(std::uint32_t size) { return !windowsDirectAggregateSize(size); }
inline bool windowsReturnBySret(std::uint32_t size) { return !windowsDirectAggregateSize(size); }

inline std::uint32_t roundUpTo8(std::uint32_t size) { return (size + 7u) & ~7u; }

struct SysVRegisterState {
    unsigned gpr = 0;
    unsigned xmm = 0;

    unsigned gprRemaining() const { return gpr >= kSysVGprCount ? 0 : kSysVGprCount - gpr; }
    unsigned xmmRemaining() const { return xmm >= kSysVXmmCount ? 0 : kSysVXmmCount - xmm; }
};

struct SysVPlacement {
    bool registers = false;
    std::vector<SysVClass> chunkClasses;
    std::vector<unsigned> chunkRegisters;
};

inline bool sysVCanFitInRegisters(const SysVClassification& classification,
                                  const SysVRegisterState& state) {
    if (classification.memory) return false;
    if (classification.integerCount > state.gprRemaining()) return false;
    if (classification.sseCount > state.xmmRemaining()) return false;
    return true;
}

// Attempts to place an aggregate in SysV registers. On failure the state is
// left untouched (atomic rollback): the entire aggregate goes on the stack and
// later arguments may still use the remaining registers.
inline bool sysVPlaceAggregate(const SysVClassification& classification,
                               SysVRegisterState& state,
                               SysVPlacement* placement = nullptr) {
    if (!sysVCanFitInRegisters(classification, state)) return false;
    SysVRegisterState next = state;
    SysVPlacement result;
    result.registers = true;
    result.chunkClasses = classification.chunks;
    result.chunkRegisters.reserve(classification.chunks.size());
    for (SysVClass chunk : classification.chunks) {
        if (chunk == SysVClass::Integer) {
            result.chunkRegisters.push_back(next.gpr++);
        } else if (chunk == SysVClass::Sse) {
            result.chunkRegisters.push_back(next.xmm++);
        } else {
            result.chunkRegisters.push_back(0);
        }
    }
    state = next;
    if (placement) *placement = std::move(result);
    return true;
}

namespace detail {

inline std::uint32_t scalarSize(const Type& type) {
    switch (type.kind) {
        case Type::Kind::Bool: return 1;
        case Type::Kind::I32:
        case Type::Kind::U32:
        case Type::Kind::F32:
        case Type::Kind::Enum: return 4;
        case Type::Kind::I64:
        case Type::Kind::U64:
        case Type::Kind::F64:
        case Type::Kind::Str:
        case Type::Kind::Buffer: return 8;
        default: return 0;
    }
}

inline bool validStruct(const Program& program, int structId) {
    return structId >= 0 && static_cast<std::size_t>(structId) < program.structs.size() &&
           program.structs[static_cast<std::size_t>(structId)] != nullptr;
}

inline std::uint32_t payloadEnumSize(const Type& type, const Program& program) {
    if (type.kind != Type::Kind::PayloadEnum || type.enumId < 0 ||
        static_cast<std::size_t>(type.enumId) >= program.enums.size() ||
        program.enums[static_cast<std::size_t>(type.enumId)] == nullptr) {
        return 0;
    }
    return program.enums[static_cast<std::size_t>(type.enumId)]->size;
}

inline std::uint32_t valueSize(const Type& type, const Program& program) {
    if (type.kind == Type::Kind::Delegate) return 16;
    if (type.isArray()) return type.arrayLength * valueSize(type.arrayElement(), program);
    if (type.kind == Type::Kind::PayloadEnum) return payloadEnumSize(type, program);
    if (type.kind == Type::Kind::Struct && validStruct(program, type.structId)) {
        return program.structs[static_cast<std::size_t>(type.structId)]->size;
    }
    return scalarSize(type);
}

inline bool requiresMemory(const StructDef& def, const Program& program,
                           std::vector<const StructDef*>& active) {
    if (std::find(active.begin(), active.end(), &def) != active.end()) {
        // A recursive struct layout is unsupported in every ABI; be conservative.
        return true;
    }
    active.push_back(&def);
    bool contains = false;
    for (const StructField& field : def.fields) {
        switch (field.type.kind) {
            case Type::Kind::Array:
            case Type::Kind::PayloadEnum:
                contains = true;
                break;
            case Type::Kind::Struct:
                if (!validStruct(program, field.type.structId)) {
                    contains = true;
                    break;
                }
                contains = requiresMemory(
                    *program.structs[static_cast<std::size_t>(field.type.structId)],
                    program, active);
                break;
            case Type::Kind::Bool:
            case Type::Kind::I32:
            case Type::Kind::I64:
            case Type::Kind::U32:
            case Type::Kind::U64:
            case Type::Kind::F32:
            case Type::Kind::F64:
            case Type::Kind::Str:
            case Type::Kind::Enum:
                break;
            default:
                // Unsupported/unknown field kinds are never passed directly.
                contains = true;
                break;
        }
        if (contains) break;
    }
    active.pop_back();
    return contains;
}

inline void markSysVFields(const StructDef& def, const Program& program,
                           std::uint32_t baseOffset, std::uint32_t totalSize,
                           std::vector<SysVClass>& chunks,
                           std::vector<const StructDef*>& active,
                           bool& unsupported) {
    if (unsupported) return;
    if (std::find(active.begin(), active.end(), &def) != active.end()) {
        unsupported = true;
        return;
    }
    active.push_back(&def);
    const auto mark = [&](std::uint32_t start, std::uint32_t length, SysVClass cls) {
        const std::uint64_t fieldStart = start;
        const std::uint64_t fieldEnd = fieldStart + length;
        for (std::size_t i = 0; i < chunks.size(); ++i) {
            const std::uint64_t chunkStart = static_cast<std::uint64_t>(i) * 8u;
            const std::uint64_t chunkEnd =
                std::min<std::uint64_t>(chunkStart + 8u, totalSize);
            if (fieldStart < chunkEnd && fieldEnd > chunkStart) {
                if (cls == SysVClass::Integer) {
                    chunks[i] = SysVClass::Integer;
                } else if (cls == SysVClass::Sse && chunks[i] == SysVClass::NoClass) {
                    chunks[i] = SysVClass::Sse;
                }
            }
        }
    };
    for (const StructField& field : def.fields) {
        if (field.type.isArray() || field.type.kind == Type::Kind::PayloadEnum) {
            unsupported = true;
            break;
        }
        if (field.type.isAggregate()) {
            if (!validStruct(program, field.type.structId)) {
                unsupported = true;
                break;
            }
            const StructDef& nested = *program.structs[static_cast<std::size_t>(field.type.structId)];
            markSysVFields(nested, program, baseOffset + field.offset, totalSize, chunks,
                           active, unsupported);
            if (unsupported) break;
            continue;
        }
        const std::uint32_t size = scalarSize(field.type);
        if (size == 0) {
            // Unclassifiable field (buffer/void/error/future field kind):
            // force MEMORY class as required by the ABI contract.
            unsupported = true;
            break;
        }
        SysVClass cls = SysVClass::NoClass;
        if (field.type == Type::Bool || field.type == Type::I32 || field.type == Type::U32 ||
            field.type == Type::I64 || field.type == Type::U64 || field.type == Type::Str ||
            field.type.isEnum()) {
            cls = SysVClass::Integer;
        } else if (field.type == Type::F32 || field.type == Type::F64) {
            cls = SysVClass::Sse;
        } else {
            unsupported = true;
            break;
        }
        mark(baseOffset + field.offset, size, cls);
    }
    active.pop_back();
}

} // namespace detail

inline SysVClassification classifySysVAggregate(const StructDef& def, const Program& program) {
    SysVClassification result;
    result.size = def.size;
    if (!def.ownedFields.empty() || def.size == 0 ||
        def.size > kSysVMaxRegisterAggregateSize) {
        result.memory = true;
        return result;
    }
    const std::size_t chunkCount = def.size <= 8 ? 1u : 2u;
    result.chunks.assign(chunkCount, SysVClass::NoClass);
    bool unsupported = false;
    std::vector<const StructDef*> active;
    detail::markSysVFields(def, program, 0, def.size, result.chunks, active, unsupported);
    if (unsupported) {
        SysVClassification memoryResult;
        memoryResult.size = def.size;
        memoryResult.memory = true;
        return memoryResult;
    }
    for (SysVClass chunk : result.chunks) {
        if (chunk == SysVClass::Integer) ++result.integerCount;
        else if (chunk == SysVClass::Sse) ++result.sseCount;
    }
    return result;
}

inline SysVClassification classifySysVAggregate(const Type& type, const Program& program) {
    if (type.isArray() || type.kind == Type::Kind::PayloadEnum ||
        type.kind == Type::Kind::Delegate) {
        SysVClassification result;
        result.size = detail::valueSize(type, program);
        result.memory = true;
        return result;
    }
    if (!type.isAggregate() || !detail::validStruct(program, type.structId)) {
        SysVClassification result;
        result.size = 0;
        result.memory = true;
        return result;
    }
    return classifySysVAggregate(*program.structs[static_cast<std::size_t>(type.structId)], program);
}

inline SysVClassification classifySysV(const StructDef& def, const Program& program) {
    return classifySysVAggregate(def, program);
}

inline SysVClassification classifySysV(const Type& type, const Program& program) {
    return classifySysVAggregate(type, program);
}

inline WindowsClassification classifyWindowsAggregate(const StructDef& def, const Program& program) {
    WindowsClassification result;
    result.size = def.size;
    if (!def.ownedFields.empty()) {
        result.byReference = true;
        result.sret = true;
        return result;
    }
    std::vector<const StructDef*> active;
    result.direct = !detail::requiresMemory(def, program, active) && windowsDirectAggregateSize(def.size);
    result.byReference = !result.direct;
    result.sret = !result.direct;
    return result;
}

inline WindowsClassification classifyWindowsAggregate(const Type& type, const Program& program) {
    if (type.isArray() || type.kind == Type::Kind::PayloadEnum ||
        type.kind == Type::Kind::Delegate) {
        WindowsClassification result;
        result.size = detail::valueSize(type, program);
        result.direct = false;
        result.byReference = true;
        result.sret = true;
        return result;
    }
    if (!type.isAggregate() || !detail::validStruct(program, type.structId)) {
        WindowsClassification result;
        result.size = 0;
        result.direct = false;
        result.byReference = true;
        result.sret = true;
        return result;
    }
    return classifyWindowsAggregate(*program.structs[static_cast<std::size_t>(type.structId)],
                                    program);
}

inline WindowsClassification classifyWindows(const StructDef& def, const Program& program) {
    return classifyWindowsAggregate(def, program);
}

inline WindowsClassification classifyWindows(const Type& type, const Program& program) {
    return classifyWindowsAggregate(type, program);
}

} // namespace nife::abi
