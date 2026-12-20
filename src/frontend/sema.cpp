#include "frontend/sema.h"
#include "frontend/builtins.h"

#include <algorithm>
#include <bit>
#include <charconv>
#include <cmath>

namespace nife {

namespace {

bool isOutput(std::string_view name) {
    return name == "Console.Write" || name == "Console.WriteLine";
}

bool isBuiltin(std::string_view name) {
    return name.starts_with("std.") && (isOutput(name.substr(4)) || findBuiltin(name.substr(4)));
}

bool validLibrary(std::string_view name) {
    return !name.empty() && name.front() != '.' && name.back() != '.' &&
           name.find("..") == std::string_view::npos &&
           name.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_-.+") == std::string_view::npos;
}

template<typename Float, typename Bits>
bool parseFloat(Expr& e) {
    Float value;
    const char* end = e.name.data() + e.name.size();
    const auto result = std::from_chars(e.name.data(), end, value);
    if (result.ec != std::errc{} || result.ptr != end || !std::isfinite(value)) return false;
    e.intValue = std::bit_cast<Bits>(value);
    return true;
}

bool isUntypedNumericExpr(const Expr& e) {
    if (e.kind == Expr::Kind::IntLit || e.kind == Expr::Kind::FloatLit) return true;
    if (e.kind == Expr::Kind::Unary && (e.op == TokenKind::Minus || e.op == TokenKind::Plus || e.op == TokenKind::Tilde) && e.a) {
        return isUntypedNumericExpr(*e.a);
    }
    if (e.kind == Expr::Kind::Ternary && e.b && e.c) {
        return isUntypedNumericExpr(*e.b) && isUntypedNumericExpr(*e.c);
    }
    if (e.kind == Expr::Kind::Binary && e.a && e.b) {
        switch (e.op) {
            case TokenKind::Plus:
            case TokenKind::Minus:
            case TokenKind::Star:
            case TokenKind::Slash:
            case TokenKind::Percent:
            case TokenKind::Amp:
            case TokenKind::Pipe:
            case TokenKind::Caret:
            case TokenKind::LtLt:
            case TokenKind::GtGt:
                return isUntypedNumericExpr(*e.a) && isUntypedNumericExpr(*e.b);
            default:
                return false;
        }
    }
    return false;
}

std::string qualifyName(const std::string& ns, const std::string& name) {
    return ns.empty() ? name : ns + "." + name;
}

std::string methodKey(int ownerId, const std::string& name) {
    return std::to_string(ownerId) + "$" + name;
}

std::string qualifiedPath(const Expr& expr) {
    if (expr.kind == Expr::Kind::Var) return expr.name;
    if (expr.kind == Expr::Kind::Member && expr.a && !expr.name.empty()) {
        std::string base = qualifiedPath(*expr.a);
        if (base.empty()) return {};
        return base + "." + expr.name;
    }
    return {};
}

const char* opSpelling(TokenKind k) {
    switch (k) {
        case TokenKind::Plus: return "+";
        case TokenKind::Minus: return "-";
        case TokenKind::Tilde: return "~";
        case TokenKind::Star: return "*";
        case TokenKind::Slash: return "/";
        case TokenKind::Percent: return "%";
        case TokenKind::Amp: return "&";
        case TokenKind::Pipe: return "|";
        case TokenKind::Caret: return "^";
        case TokenKind::LtLt: return "<<";
        case TokenKind::GtGt: return ">>";
        case TokenKind::EqEq: return "==";
        case TokenKind::BangEq: return "!=";
        case TokenKind::Lt: return "<";
        case TokenKind::Le: return "<=";
        case TokenKind::Gt: return ">";
        case TokenKind::Ge: return ">=";
        default: return "?";
    }
}

}

Sema::Sema(Program& program, Diagnostics& diagnostics, bool shared)
    : program_(program), diags_(diagnostics), shared_(shared) {}

Type Sema::enumTypeFor(int enumId) const {
    if (enumId < 0 || static_cast<std::size_t>(enumId) >= program_.enums.size()) return Type::Error;
    const EnumDef& def = *program_.enums[static_cast<std::size_t>(enumId)];
    return def.hasPayload ? Type::payloadEnumType(enumId, def.name)
                          : Type::enumType(enumId, def.name);
}

Type Sema::resolveType(Type type, const std::string& namespaceName,
                       const std::vector<std::string>& usings, SourceLoc loc) {
    if (!type.isAggregate()) return type;
    if (type.structId >= 0 || type.enumId >= 0) return type;
    const std::string& name = type.name;
    int foundKind = -1;
    int foundId = -1;
    bool ambiguous = false;
    bool privateStruct = false;
    bool privateEnum = false;
    const auto consider = [&](const std::string& key) {
        const auto check = [&](int kind, int id, bool isPublic, const std::string& ns) {
            if (!isPublic && ns != namespaceName) {
                if (kind == 0) privateStruct = true;
                else privateEnum = true;
                return;
            }
            if (foundId < 0) {
                foundKind = kind;
                foundId = id;
            } else if (foundKind != kind || foundId != id) {
                ambiguous = true;
            }
        };
        const auto sit = structs_.find(key);
        if (sit != structs_.end()) {
            const StructDef& def = *program_.structs[static_cast<std::size_t>(sit->second)];
            check(0, sit->second, def.isPublic, def.namespaceName);
        }
        const auto eit = enums_.find(key);
        if (eit != enums_.end()) {
            const EnumDef& def = *program_.enums[static_cast<std::size_t>(eit->second)];
            check(1, eit->second, def.isPublic, def.namespaceName);
        }
    };
    if (name.find('.') != std::string::npos) {
        consider(name);
    } else {
        consider(qualifyName(namespaceName, name));
        if (foundId < 0) {
            for (const auto& ns : usings) consider(qualifyName(ns, name));
        }
    }
    if (ambiguous) {
        diags_.error(loc, "E0332", "ambiguous type '" + name + "'");
        return Type::Error;
    }
    if (foundKind == 0) {
        const StructDef& def = *program_.structs[static_cast<std::size_t>(foundId)];
        return Type::structType(foundId, def.name);
    }
    if (foundKind == 1) {
        return enumTypeFor(foundId);
    }
    if (privateEnum) {
        diags_.error(loc, "E0413", "enum '" + name + "' is private");
    } else if (privateStruct) {
        diags_.error(loc, "E0318", "struct '" + name + "' is private");
    } else {
        diags_.error(loc, "E0205", "unknown type '" + name + "'");
    }
    return Type::Error;
}

bool Sema::cycleInvolvesEnum(const std::pair<bool, int>& target,
                             const std::vector<std::pair<bool, int>>& active) const {
    bool started = false;
    for (const auto& node : active) {
        if (!started) {
            if (!(node == target)) continue;
            started = true;
        }
        if (node.first) return true;
    }
    return false;
}

bool Sema::computeStructLayout(StructDef& def, std::vector<int>& state,
                               std::vector<std::pair<bool, int>>& active) {
    const int id = def.id;
    if (id < 0 || static_cast<std::size_t>(id) >= program_.structs.size()) return false;
    if (state[static_cast<std::size_t>(id)] == 2) return true;
    if (state[static_cast<std::size_t>(id)] == 3) return false;
    if (state[static_cast<std::size_t>(id)] == 1) return false;
    state[static_cast<std::size_t>(id)] = 1;
    active.push_back({false, id});
    const std::uint32_t structCount = static_cast<std::uint32_t>(program_.structs.size());
    std::uint64_t offset = 0;
    std::uint32_t maxAlign = 1;
    bool ok = true;
    for (auto& field : def.fields) {
        if (field.type == Type::Error) {
            ok = false;
            continue;
        }
        std::uint64_t size = 0;
        std::uint32_t align = 1;
        if (field.type.kind == Type::Kind::Struct) {
            const int nestedId = field.type.structId;
            if (nestedId < 0 || static_cast<std::size_t>(nestedId) >= program_.structs.size()) {
                ok = false;
                continue;
            }
            StructDef& nested = *program_.structs[static_cast<std::size_t>(nestedId)];
            if (state[static_cast<std::size_t>(nestedId)] == 1) {
                if (cycleInvolvesEnum({false, nestedId}, active)) {
                    diags_.error(field.loc, "E0428",
                                 "struct '" + def.name + "' has a recursive layout involving a payload enum through field '" +
                                     field.name + "'");
                } else {
                    diags_.error(field.loc, "E0317", "struct '" + def.name +
                                                          "' has a recursive layout through field '" + field.name + "'");
                }
                ok = false;
                continue;
            }
            if (state[static_cast<std::size_t>(nestedId)] == 3) {
                ok = false;
                continue;
            }
            if (!computeStructLayout(nested, state, active)) {
                ok = false;
                continue;
            }
            size = nested.size;
            align = nested.align;
        } else if (field.type.kind == Type::Kind::PayloadEnum) {
            const int enumId = field.type.enumId;
            if (enumId < 0 || static_cast<std::size_t>(enumId) >= program_.enums.size()) {
                ok = false;
                continue;
            }
            EnumDef& nested = *program_.enums[static_cast<std::size_t>(enumId)];
            const int node = static_cast<int>(structCount) + enumId;
            if (state[static_cast<std::size_t>(node)] == 1) {
                diags_.error(field.loc, "E0428",
                             "struct '" + def.name + "' has a recursive layout involving payload enum '" +
                                 nested.name + "' through field '" + field.name + "'");
                ok = false;
                continue;
            }
            if (state[static_cast<std::size_t>(node)] == 3) {
                ok = false;
                continue;
            }
            if (!computeEnumLayout(nested, state, active)) {
                ok = false;
                continue;
            }
            size = nested.size;
            align = nested.align;
        } else if (field.type == Type::Bool) {
            size = 1;
            align = 1;
        } else if (field.type == Type::I32 || field.type == Type::U32 || field.type == Type::F32 ||
                   field.type.kind == Type::Kind::Enum) {
            size = 4;
            align = 4;
        } else if (field.type == Type::I64 || field.type == Type::U64 ||
                   field.type == Type::F64 || field.type == Type::Str) {
            size = 8;
            align = 8;
        } else {
            ok = false;
            continue;
        }
        if (align == 0) {
            ok = false;
            continue;
        }
        offset = (offset + align - 1) & ~(static_cast<std::uint64_t>(align) - 1);
        if (offset + size > 0x7FFFFFFFULL) {
            diags_.error(field.loc, "E0319", "struct field '" + field.name + "' overflows the supported layout size");
            ok = false;
            continue;
        }
        field.offset = static_cast<std::uint32_t>(offset);
        offset += size;
        if (align > maxAlign) maxAlign = align;
    }
    if (ok) {
        const std::uint64_t total = (offset + maxAlign - 1) & ~(static_cast<std::uint64_t>(maxAlign) - 1);
        if (total > 0x7FFFFFFFULL) {
            diags_.error(def.loc, "E0319", "struct '" + def.name + "' overflows the supported layout size");
            ok = false;
        } else {
            def.align = maxAlign;
            def.size = static_cast<std::uint32_t>(total);
        }
    }
    if (!ok) {
        def.align = maxAlign;
        def.size = 0;
    }
    active.pop_back();
    state[static_cast<std::size_t>(id)] = ok ? 2 : 3;
    return ok;
}

bool Sema::computeEnumLayout(EnumDef& def, std::vector<int>& state,
                             std::vector<std::pair<bool, int>>& active) {
    const int enumId = def.id;
    if (enumId < 0 || static_cast<std::size_t>(enumId) >= program_.enums.size()) return false;
    const int node = static_cast<int>(program_.structs.size()) + enumId;
    if (static_cast<std::size_t>(node) >= state.size()) return false;
    if (state[static_cast<std::size_t>(node)] == 2) return true;
    if (state[static_cast<std::size_t>(node)] == 3) return false;
    if (state[static_cast<std::size_t>(node)] == 1) return false;
    if (!def.hasPayload) {
        if (def.size == 0) {
            def.size = 4;
            def.align = 4;
        }
        state[static_cast<std::size_t>(node)] = 2;
        return true;
    }
    state[static_cast<std::size_t>(node)] = 1;
    active.push_back({true, enumId});
    const std::uint32_t structCount = static_cast<std::uint32_t>(program_.structs.size());
    std::uint32_t payloadAlign = 1;
    std::uint64_t unionEnd = 0;
    bool ok = true;
    for (auto& variant : def.variants) {
        variant.payloadOffsets.assign(variant.payloadTypes.size(), 0);
        std::uint64_t relative = 0;
        for (std::size_t i = 0; i < variant.payloadTypes.size(); ++i) {
            Type& payloadType = variant.payloadTypes[i];
            std::uint64_t size = 0;
            std::uint32_t align = 1;
            if (payloadType == Type::Error) {
                ok = false;
                continue;
            }
            if (payloadType.kind == Type::Kind::Struct) {
                const int fieldStructId = payloadType.structId;
                if (fieldStructId < 0 || static_cast<std::size_t>(fieldStructId) >= program_.structs.size()) {
                    ok = false;
                    continue;
                }
                StructDef& nested = *program_.structs[static_cast<std::size_t>(fieldStructId)];
                if (state[static_cast<std::size_t>(fieldStructId)] == 1) {
                    if (cycleInvolvesEnum({false, fieldStructId}, active)) {
                        diags_.error(variant.loc, "E0428",
                                     "payload variant '" + def.name + "." + variant.name +
                                         "' has a recursive layout involving a payload enum");
                    } else {
                        diags_.error(variant.loc, "E0428",
                                     "payload variant '" + def.name + "." + variant.name +
                                         "' has a recursive layout");
                    }
                    ok = false;
                    continue;
                }
                if (state[static_cast<std::size_t>(fieldStructId)] == 3) {
                    ok = false;
                    continue;
                }
                if (!computeStructLayout(nested, state, active)) {
                    ok = false;
                    continue;
                }
                size = nested.size;
                align = nested.align;
            } else if (payloadType.kind == Type::Kind::PayloadEnum) {
                const int fieldEnumId = payloadType.enumId;
                if (fieldEnumId < 0 || static_cast<std::size_t>(fieldEnumId) >= program_.enums.size()) {
                    ok = false;
                    continue;
                }
                EnumDef& nested = *program_.enums[static_cast<std::size_t>(fieldEnumId)];
                const int fieldNode = static_cast<int>(structCount) + fieldEnumId;
                if (state[static_cast<std::size_t>(fieldNode)] == 1) {
                    diags_.error(variant.loc, "E0428",
                                 "payload variant '" + def.name + "." + variant.name +
                                     "' has a recursive layout involving payload enum '" + nested.name + "'");
                    ok = false;
                    continue;
                }
                if (state[static_cast<std::size_t>(fieldNode)] == 3) {
                    ok = false;
                    continue;
                }
                if (!computeEnumLayout(nested, state, active)) {
                    ok = false;
                    continue;
                }
                size = nested.size;
                align = nested.align;
            } else if (payloadType == Type::Bool) {
                size = 1;
                align = 1;
            } else if (payloadType == Type::I32 || payloadType == Type::U32 ||
                       payloadType == Type::F32 || payloadType.kind == Type::Kind::Enum) {
                size = 4;
                align = 4;
            } else if (payloadType == Type::I64 || payloadType == Type::U64 ||
                       payloadType == Type::F64 || payloadType == Type::Str) {
                size = 8;
                align = 8;
            } else {
                ok = false;
                continue;
            }
            if (align == 0) {
                ok = false;
                continue;
            }
            relative = (relative + align - 1) & ~(static_cast<std::uint64_t>(align) - 1);
            if (relative + size > 0x7FFFFFFFULL) {
                diags_.error(variant.loc, "E0427",
                             "payload variant '" + def.name + "." + variant.name +
                                 "' overflows the supported layout size");
                ok = false;
                continue;
            }
            variant.payloadOffsets[i] = static_cast<std::uint32_t>(relative);
            relative += size;
            if (align > payloadAlign) payloadAlign = align;
            if (relative > unionEnd) unionEnd = relative;
        }
    }
    if (ok) {
        const std::uint64_t payloadOffset =
            (4 + static_cast<std::uint64_t>(payloadAlign) - 1) &
            ~(static_cast<std::uint64_t>(payloadAlign) - 1);
        const std::uint32_t align = std::max<std::uint32_t>(4, payloadAlign);
        const std::uint64_t end = payloadOffset + unionEnd;
        const std::uint64_t total =
            (end + static_cast<std::uint64_t>(align) - 1) & ~(static_cast<std::uint64_t>(align) - 1);
        if (end > 0x7FFFFFFFULL || total > 0x7FFFFFFFULL) {
            diags_.error(def.loc, "E0427", "payload enum '" + def.name + "' overflows the supported layout size");
            ok = false;
        } else {
            def.payloadAlign = payloadAlign;
            def.payloadOffset = static_cast<std::uint32_t>(payloadOffset);
            def.payloadSize = static_cast<std::uint32_t>(unionEnd);
            def.align = align;
            def.size = static_cast<std::uint32_t>(total);
        }
    }
    if (!ok) {
        def.payloadAlign = payloadAlign;
        def.payloadOffset = 0;
        def.payloadSize = 0;
        def.align = std::max<std::uint32_t>(4, payloadAlign);
        def.size = 0;
    }
    active.pop_back();
    state[static_cast<std::size_t>(node)] = ok ? 2 : 3;
    return ok;
}

bool Sema::checkNumericStructFields(int structId, const std::string& prefix,
                                    std::vector<int>& active, std::vector<char>& valid,
                                    std::string& reason) const {
    if (structId < 0 || static_cast<std::size_t>(structId) >= program_.structs.size()) {
        reason = "invalid struct type";
        return false;
    }
    if (std::find(active.begin(), active.end(), structId) != active.end()) {
        reason = "recursive struct field path '" + (prefix.empty() ? std::string("<root>") : prefix) + "'";
        return false;
    }
    if (valid[static_cast<std::size_t>(structId)]) return true;
    const StructDef& def = *program_.structs[static_cast<std::size_t>(structId)];
    if (def.fields.empty()) {
        reason = "struct '" + def.name + "' must have at least one field";
        return false;
    }
    active.push_back(structId);
    for (const auto& field : def.fields) {
        const std::string path = prefix.empty() ? field.name : prefix + "." + field.name;
        if (field.type == Type::Error) {
            reason = "field '" + path + "' has an unknown or invalid type";
            active.pop_back();
            return false;
        }
        if (isNumeric(field.type)) continue;
        if (field.type.isEnum()) {
            reason = "field '" + path + "' has enum type '" + typeName(field.type) +
                     "'; enums are not supported in the C ABI";
            active.pop_back();
            return false;
        }
        if (field.type.isAggregate()) {
            if (!checkNumericStructFields(field.type.structId, path, active, valid, reason)) {
                active.pop_back();
                return false;
            }
            continue;
        }
        reason = "field '" + path + "' has type '" + typeName(field.type) +
                 "'; only i32, u32, i64, u64, f32, and f64 fields are allowed";
        active.pop_back();
        return false;
    }
    active.pop_back();
    valid[static_cast<std::size_t>(structId)] = 1;
    return true;
}

bool Sema::checkNumericStruct(const Type& type, std::string& reason) const {
    if (isNumeric(type)) return true;
    if (type.isEnum()) {
        reason = "enum type '" + typeName(type) + "' is not supported in the C ABI";
        return false;
    }
    if (!type.isAggregate()) {
        reason = "type '" + typeName(type) + "' is not an allowed C ABI type";
        return false;
    }
    std::vector<int> active;
    std::vector<char> valid(program_.structs.size(), 0);
    return checkNumericStructFields(type.structId, "", active, valid, reason);
}

void Sema::resolveEnumPayloads() {
    for (auto& up : program_.enums) {
        EnumDef& def = *up;
        def.hasPayload = false;
        for (const auto& variant : def.variants) {
            if (!variant.payloadTypes.empty()) {
                def.hasPayload = true;
                break;
            }
        }
        if (!def.hasPayload) {
            def.size = 4;
            def.align = 4;
            def.payloadOffset = 0;
            def.payloadAlign = 1;
            def.payloadSize = 0;
        }
    }
    for (auto& up : program_.enums) {
        EnumDef& def = *up;
        for (auto& variant : def.variants) {
            if (variant.hasPayloadList && variant.payloadTypes.empty()) {
                diags_.error(variant.loc, "E0426", "payload variant '" + def.name + "." + variant.name +
                                                       "' must declare at least one payload type");
                continue;
            }
            for (auto& payloadType : variant.payloadTypes) {
                payloadType = resolveType(payloadType, def.namespaceName, def.usings, variant.loc);
                if (payloadType == Type::Error) continue;
                if (payloadType == Type::Void || payloadType == Type::Buffer) {
                    diags_.error(variant.loc, "E0426", "enum variant '" + def.name + "." + variant.name +
                                                           "' payload field cannot have type '" +
                                                           typeName(payloadType) + "'");
                } else if (!payloadType.isAggregate() && !payloadType.isEnum() &&
                           !(isNumeric(payloadType) || payloadType == Type::Bool || payloadType == Type::Str)) {
                    diags_.error(variant.loc, "E0426", "enum variant '" + def.name + "." + variant.name +
                                                           "' has disallowed payload type '" +
                                                           typeName(payloadType) + "'");
                }
            }
        }
    }
}

void Sema::resolveStructsAndLayout() {
    for (auto& up : program_.structs) {
        StructDef& def = *up;
        if (def.fields.empty()) {
            diags_.error(def.loc, "E0326", "struct '" + def.name + "' must have at least one field");
        }
        std::unordered_map<std::string, int> fieldNames;
        for (auto& field : def.fields) {
            if (!fieldNames.emplace(field.name, 1).second) {
                diags_.error(field.loc, "E0316", "duplicate field '" + field.name + "' in struct '" + def.name + "'");
            }
            field.type = resolveType(field.type, def.namespaceName, def.usings, field.loc);
            if (field.type == Type::Error) continue;
            if (field.type == Type::Void || field.type == Type::Buffer) {
                diags_.error(field.loc, "E0319", "struct field '" + field.name + "' cannot have type '" +
                                                  typeName(field.type) + "'");
            } else if (!field.type.isAggregate() &&
                       !(isNumeric(field.type) || field.type == Type::Bool || field.type == Type::Str ||
                         field.type.isEnum())) {
                diags_.error(field.loc, "E0319", "struct field '" + field.name +
                                                  "' must be a scalar or nested struct");
            }
        }
    }
    std::vector<int> state(program_.structs.size() + program_.enums.size(), 0);
    std::vector<std::pair<bool, int>> active;
    for (auto& up : program_.structs) {
        if (up->id >= 0 && state[static_cast<std::size_t>(up->id)] == 0) {
            computeStructLayout(*up, state, active);
        }
    }
    for (auto& up : program_.enums) {
        if (up->id < 0) continue;
        const std::size_t node = program_.structs.size() + static_cast<std::size_t>(up->id);
        if (node < state.size() && state[node] == 0) computeEnumLayout(*up, state, active);
    }
}

void Sema::resolveFunctionSignatures() {
    for (auto& up : program_.functions) {
        Function& fn = *up;
        fn.returnType = resolveType(fn.returnType, fn.namespaceName, fn.usings, fn.loc);
        for (auto& p : fn.params) {
            p.type = resolveType(p.type, fn.namespaceName, fn.usings, p.loc);
        }
    }
}

Sema::EnumLookup Sema::lookupEnumName(const std::string& name, const std::string& namespaceName,
                                      const std::vector<std::string>& usings) const {
    EnumLookup result;
    int found = -1;
    bool privateFound = false;
    bool ambiguous = false;
    bool sawEnum = false;
    bool sawOther = false;
    const auto visibleStruct = [&](const std::string& key) {
        const auto it = structs_.find(key);
        if (it == structs_.end()) return false;
        const StructDef& def = *program_.structs[static_cast<std::size_t>(it->second)];
        return def.isPublic || def.namespaceName == namespaceName;
    };
    const auto visibleFunction = [&](const std::string& key) {
        const auto it = functions_.find(key);
        if (it == functions_.end()) return isBuiltin(key);
        const Function& fn = *program_.functions[static_cast<std::size_t>(it->second)];
        return fn.isPublic || fn.namespaceName == namespaceName;
    };
    const auto hasVisibleCandidate = [&](const std::string& key) {
        const auto eit = enums_.find(key);
        if (eit != enums_.end()) {
            const EnumDef& def = *program_.enums[static_cast<std::size_t>(eit->second)];
            if (def.isPublic || def.namespaceName == namespaceName) return true;
        }
        return visibleStruct(key) || visibleFunction(key);
    };
    const auto consider = [&](const std::string& key) {
        bool keyEnum = false;
        const auto eit = enums_.find(key);
        if (eit != enums_.end()) {
            const EnumDef& def = *program_.enums[static_cast<std::size_t>(eit->second)];
            if (!def.isPublic && def.namespaceName != namespaceName) {
                privateFound = true;
            } else {
                keyEnum = true;
                if (found >= 0 && found != eit->second) ambiguous = true;
                found = eit->second;
                sawEnum = true;
            }
        }
        const bool keyOther = visibleStruct(key) || visibleFunction(key);
        if (keyOther) {
            sawOther = true;
            if (keyEnum) ambiguous = true;
        }
        if (keyEnum && sawOther) ambiguous = true;
        if (keyOther && sawEnum) ambiguous = true;
    };
    if (name.find('.') != std::string::npos) {
        consider(name);
    } else {
        const std::string currentKey = qualifyName(namespaceName, name);
        if (hasVisibleCandidate(currentKey)) {
            consider(currentKey);
        } else {
            for (const auto& ns : usings) consider(qualifyName(ns, name));
        }
    }
    if (ambiguous) {
        result.status = EnumLookup::Status::Ambiguous;
    } else if (found >= 0) {
        result.status = EnumLookup::Status::Found;
        result.enumId = found;
    } else if (privateFound) {
        result.status = EnumLookup::Status::Private;
    }
    return result;
}

bool Sema::enumPathRootIsValue(const Expr& expr) const {
    const Expr* root = &expr;
    while (root->kind == Expr::Kind::Member) {
        if (!root->a) return true;
        root = root->a.get();
    }
    if (root->kind != Expr::Kind::Var) return true;
    if (root->name == "this" || findLocal(root->name) != nullptr) return true;
    if (currentFunction_ && currentFunction_->isMethod && currentFunction_->ownerId >= 0 &&
        static_cast<std::size_t>(currentFunction_->ownerId) < program_.structs.size()) {
        const StructDef& owner =
            *program_.structs[static_cast<std::size_t>(currentFunction_->ownerId)];
        for (const auto& field : owner.fields) {
            if (field.name == root->name) return true;
        }
    }
    return false;
}

Sema::EnumValueLookup Sema::lookupEnumValueExpr(const Expr& expr) const {
    EnumValueLookup result;
    if (!currentFunction_) return result;
    const std::string path = qualifiedPath(expr);
    if (path.empty() || enumPathRootIsValue(expr)) return result;
    return lookupEnumPath(path, currentFunction_->namespaceName, currentFunction_->usings);
}

Sema::EnumValueLookup Sema::lookupEnumPath(const std::string& path, const std::string& namespaceName,
                                           const std::vector<std::string>& usings) const {
    EnumValueLookup result;
    if (path.empty()) return result;
    const std::size_t dot = path.rfind('.');
    if (dot != std::string::npos) {
        const std::string prefix = path.substr(0, dot);
        const std::string last = path.substr(dot + 1);
        const EnumLookup el = lookupEnumName(prefix, namespaceName, usings);
        if (el.status == EnumLookup::Status::Found) {
            const EnumDef& def = *program_.enums[static_cast<std::size_t>(el.enumId)];
            result.enumId = el.enumId;
            result.enumName = def.name;
            result.variantName = last;
            for (std::size_t i = 0; i < def.variants.size(); ++i) {
                if (def.variants[i].name == last) {
                    result.status = EnumValueLookup::Status::Found;
                    result.variant = static_cast<int>(i);
                    result.discriminant = def.variants[i].value;
                    return result;
                }
            }
            result.status = EnumValueLookup::Status::UnknownVariant;
            return result;
        }
        if (el.status == EnumLookup::Status::Private) {
            result.status = EnumValueLookup::Status::Private;
            result.enumName = prefix;
            return result;
        }
        if (el.status == EnumLookup::Status::Ambiguous) {
            result.status = EnumValueLookup::Status::Ambiguous;
            result.enumName = prefix;
            return result;
        }
        const EnumLookup whole = lookupEnumName(path, namespaceName, usings);
        if (whole.status == EnumLookup::Status::Found) {
            result.status = EnumValueLookup::Status::EnumType;
            result.enumId = whole.enumId;
            result.enumName = program_.enums[static_cast<std::size_t>(whole.enumId)]->name;
        } else if (whole.status == EnumLookup::Status::Private) {
            result.status = EnumValueLookup::Status::Private;
            result.enumName = path;
        } else if (whole.status == EnumLookup::Status::Ambiguous) {
            result.status = EnumValueLookup::Status::Ambiguous;
            result.enumName = path;
        }
        return result;
    }
    const EnumLookup el = lookupEnumName(path, namespaceName, usings);
    if (el.status == EnumLookup::Status::Found) {
        result.status = EnumValueLookup::Status::EnumType;
        result.enumId = el.enumId;
        result.enumName = program_.enums[static_cast<std::size_t>(el.enumId)]->name;
    } else if (el.status == EnumLookup::Status::Private) {
        result.status = EnumValueLookup::Status::Private;
        result.enumName = path;
    } else if (el.status == EnumLookup::Status::Ambiguous) {
        result.status = EnumValueLookup::Status::Ambiguous;
        result.enumName = path;
    }
    return result;
}

void Sema::applyEnumValue(Expr& expr, int enumId, int variant) const {
    const EnumDef& def = *program_.enums[static_cast<std::size_t>(enumId)];
    const EnumVariant& value = def.variants[static_cast<std::size_t>(variant)];
    expr.kind = Expr::Kind::EnumValue;
    expr.name = value.name;
    expr.enumId = enumId;
    expr.variant = variant;
    expr.discriminant = value.value;
    expr.type = enumTypeFor(enumId);
    expr.builtin.clear();
    expr.a.reset();
    expr.b.reset();
    expr.c.reset();
    expr.args.clear();
    expr.symbol = -1;
    expr.field = -1;
    expr.mode = Mode::Value;
    expr.indirect = false;
    expr.take = false;
}

void Sema::validateEnums() {
    for (auto& up : program_.enums) {
        EnumDef& def = *up;
        if (def.variants.empty()) {
            diags_.error(def.loc, "E0414", "enum '" + def.name + "' must declare at least one variant");
            continue;
        }
        std::unordered_map<std::string, int> names;
        for (const auto& variant : def.variants) {
            if (!names.emplace(variant.name, 1).second) {
                diags_.error(variant.loc, "E0411", "duplicate enum variant '" + variant.name +
                                                        "' in enum '" + def.name + "'");
            }
        }
        std::unordered_map<std::int32_t, int> discriminants;
        std::int64_t next = 0;
        for (auto& variant : def.variants) {
            if (!variant.hasExplicitValue) {
                if (next > 0x7FFFFFFFLL) {
                    diags_.error(variant.loc, "E0414", "enum variant '" + variant.name +
                                                            "' overflows the i32 discriminant range");
                    variant.value = 0x7FFFFFFF;
                } else {
                    variant.value = static_cast<std::int32_t>(next);
                }
            }
            next = static_cast<std::int64_t>(variant.value) + 1;
            if (!discriminants.emplace(variant.value, 1).second) {
                diags_.error(variant.loc, "E0414", "duplicate discriminant value " +
                                                        std::to_string(variant.value) + " in enum '" +
                                                        def.name + "'");
            }
        }
    }
}

const Sema::LocalInfo* Sema::findLocal(const std::string& name) const {
    for (auto it = scopes_.rbegin(); it != scopes_.rend(); ++it) {
        const auto found = it->find(name);
        if (found != it->end()) return &found->second;
    }
    return nullptr;
}

bool Sema::checkIntLiteralRange(const Expr& expr, Type target, bool negated) {
    if (expr.intOverflow) return false;
    const std::uint64_t v = expr.intValue;
    switch (target.kind) {
        case Type::Kind::I32: return v <= (negated ? 0x80000000ULL : 0x7FFFFFFFULL);
        case Type::Kind::I64: return v <= (negated ? 0x8000000000000000ULL : 0x7FFFFFFFFFFFFFFFULL);
        case Type::Kind::U32: return v <= 0xFFFFFFFFULL;
        case Type::Kind::U64: return true;
        default: return false;
    }
}

Type Sema::finishType(Expr& expr, Type actual, Type expected, SourceLoc loc) {
    expr.type = actual;
    if (expected != Type::Error && actual != Type::Error && expected != actual) {
        diags_.error(loc, "E0310", std::string("type mismatch: expected '") + typeName(expected) +
                                     "', found '" + typeName(actual) + "'");
    }
    return actual;
}

Type Sema::checkPair(Expr& a, Expr& b, Type expected) {
    if (expected != Type::Error) {
        checkExpr(a, expected);
        checkExpr(b, expected);
        return expected;
    }
    if (isUntypedNumericExpr(a)) {
        const Type t = checkExpr(b, Type::Error);
        checkExpr(a, t);
        return t;
    }
    const Type t = checkExpr(a, Type::Error);
    checkExpr(b, t);
    return t;
}

void Sema::checkBorrow(const Expr& arg) {
    if (arg.kind != Expr::Kind::Var) {
        diags_.error(arg.loc, "E0361", "borrow requires a variable");
    } else if (arg.mode == Mode::Ref) {
        const auto* local = findLocal(arg.name);
        if (local && !local->isMutable) {
            diags_.error(arg.loc, "E0362", "cannot borrow immutable variable '" + arg.name + "' as 'ref'");
        }
    }
}

void Sema::checkOwner(Expr& e, bool returning) {
    if (checkExpr(e, Type::Buffer) != Type::Buffer || e.kind == Expr::Kind::Call) return;
    if (e.kind != Expr::Kind::Var || findLocal(e.name)->mode != Mode::Value) {
        diags_.error(e.loc, "E0371", "cannot transfer ownership of a borrowed buffer or an ambiguous expression");
        return;
    }
    auto it = scopes_.back().find(e.name);
    if (!returning && it == scopes_.back().end()) {
        diags_.error(e.loc, "E0372", "cannot move a buffer from an outer scope into a nested declaration");
        return;
    }
    e.take = true;
    if (it != scopes_.back().end()) it->second.moved = true;
}

Type Sema::checkIndex(Expr& e) {
    const bool write = e.kind == Expr::Kind::Assign;
    Expr& index = write ? *e.a : e;
    Expr& base = *index.a;
    const Type type = checkExpr(base, Type::Error);
    if (type == Type::Buffer) {
        base.mode = write ? Mode::Ref : Mode::In;
        checkBorrow(base);
        e.builtin = write ? "$Buffer.WriteByte" : "$Buffer.ReadByte";
    } else if (type == Type::Str && !write) {
        e.builtin = "$Str.ByteAt";
    } else {
        diags_.error(e.loc, "E0324", write ? "indexed assignment requires a mutable buffer" :
                                          "indexing requires a buffer or str");
        return Type::Error;
    }
    checkExpr(*index.b, Type::I32);
    e.args.push_back(std::move(index.a));
    e.args.push_back(std::move(index.b));
    if (write) {
        if (e.op != TokenKind::Eq) diags_.error(e.loc, "E0325", "compound indexed assignment is not supported");
        checkExpr(*e.b, Type::I32);
        e.args.push_back(std::move(e.b));
        e.a.reset();
    }
    e.kind = Expr::Kind::Call;
    return write ? Type::Void : Type::I32;
}

Sema::CallLookup Sema::lookupCall(const std::string& name, const Function& caller) const {
    CallLookup result;
    const auto consider = [&](const std::string& key) {
        const auto sit = structs_.find(key);
        if (sit != structs_.end()) {
            const StructDef& def = *program_.structs[static_cast<std::size_t>(sit->second)];
            if (!def.isPublic && def.namespaceName != caller.namespaceName) {
                result.ctorPrivate = true;
            } else {
                if ((result.ctorId >= 0 && result.ctorId != sit->second) || !result.target.empty() ||
                    result.enumId >= 0) {
                    result.ambiguous = true;
                }
                result.ctorId = sit->second;
            }
        }
        const auto eit = enums_.find(key);
        if (eit != enums_.end()) {
            const EnumDef& def = *program_.enums[static_cast<std::size_t>(eit->second)];
            if (!def.isPublic && def.namespaceName != caller.namespaceName) {
                result.enumPrivate = true;
            } else {
                if ((result.enumId >= 0 && result.enumId != eit->second) ||
                    result.ctorId >= 0 || !result.target.empty()) {
                    result.ambiguous = true;
                }
                result.enumId = eit->second;
            }
        }
        const auto fit = functions_.find(key);
        if (fit != functions_.end()) {
            const auto& fn = *program_.functions[static_cast<std::size_t>(fit->second)];
            if (!fn.isPublic && fn.namespaceName != caller.namespaceName) {
                result.inaccessible = true;
                return;
            }
        } else if (!isBuiltin(key)) {
            return;
        }
        if ((!result.target.empty() && result.target != key) || result.ctorId >= 0 ||
            result.enumId >= 0) {
            result.ambiguous = true;
        }
        result.target = key;
    };
    if (name.find('.') != std::string::npos) {
        consider(name);
    } else {
        consider(qualifyName(caller.namespaceName, name));
    }
    if (result.ctorId < 0 && result.enumId < 0 && result.target.empty()) {
        for (const auto& ns : caller.usings) consider(qualifyName(ns, name));
    }
    return result;
}

Type Sema::checkCall(Expr& e) {
    const Function& caller = *currentFunction_;
    const CallLookup lookup = lookupCall(e.name, caller);
    if (lookup.ambiguous) {
        diags_.error(e.loc, "E0332", "ambiguous call to '" + e.name + "'");
        for (auto& arg : e.args) checkExpr(*arg, Type::Error);
        return Type::Error;
    }
    if (lookup.ctorId >= 0) {
        e.kind = Expr::Kind::Construct;
        e.symbol = lookup.ctorId;
        return checkConstruct(e);
    }
    if (lookup.enumId >= 0) {
        diags_.error(e.loc, "E0416", "enum type '" + e.name + "' cannot be called as a constructor");
        for (auto& arg : e.args) checkExpr(*arg, Type::Error);
        return Type::Error;
    }
    if (lookup.target.empty()) {
        const EnumLookup el = lookupEnumName(e.name, caller.namespaceName, caller.usings);
        if (el.status == EnumLookup::Status::Found) {
            diags_.error(e.loc, "E0416", "enum type '" + e.name + "' cannot be called as a constructor");
            for (auto& arg : e.args) checkExpr(*arg, Type::Error);
            return Type::Error;
        }
        if (el.status == EnumLookup::Status::Private) {
            diags_.error(e.loc, "E0413", "enum '" + e.name + "' is private");
            for (auto& arg : e.args) checkExpr(*arg, Type::Error);
            return Type::Error;
        }
        if (el.status == EnumLookup::Status::Ambiguous) {
            diags_.error(e.loc, "E0332", "ambiguous enum type '" + e.name + "'");
            for (auto& arg : e.args) checkExpr(*arg, Type::Error);
            return Type::Error;
        }
        if (lookup.ctorPrivate) diags_.error(e.loc, "E0318", "struct '" + e.name + "' is private");
        else if (lookup.inaccessible) diags_.error(e.loc, "E0333", "function '" + e.name + "' is private");
        else diags_.error(e.loc, "E0330", "call to unknown function '" + e.name + "'");
        for (auto& arg : e.args) checkExpr(*arg, Type::Error);
        return Type::Error;
    }
    const std::string& target = lookup.target;

    auto checkArgs = [&](const auto& params) {
        if (e.args.size() != params.size()) {
            diags_.error(e.loc, "E0331", "function '" + e.name + "' expects " + std::to_string(params.size()) +
                                               " argument(s), got " + std::to_string(e.args.size()));
        }
        std::unordered_map<int, Mode> borrows;
        for (std::size_t i = 0; i < e.args.size(); ++i) {
            Expr& arg = *e.args[i];
            checkExpr(arg, i < params.size() ? params[i].type : Type::Error);
            if (i < params.size() && arg.mode != params[i].mode) {
                diags_.error(arg.loc, "E0360", "argument mode does not match parameter of '" + e.name + "'");
            }
            if (arg.mode == Mode::Value) continue;
            checkBorrow(arg);
            if (arg.kind != Expr::Kind::Var || arg.symbol < 0) continue;
            const auto [it, inserted] = borrows.emplace(arg.symbol, arg.mode);
            if (!inserted && (arg.mode == Mode::Ref || it->second == Mode::Ref)) {
                diags_.error(arg.loc, "E0363", "conflicting borrows of '" + arg.name + "' in one call");
            }
        }
    };
    auto it = functions_.find(target);
    if (it != functions_.end()) {
        e.symbol = it->second;
        const auto& fn = *program_.functions[static_cast<std::size_t>(e.symbol)];
        if ((fn.isExternal() || fn.isUnsafe) && !unsafeDepth_ && !caller.isUnsafe) {
            diags_.error(e.loc, "E0380", "call to '" + e.name + "' requires an unsafe block or function");
        }
        checkArgs(fn.params);
        return fn.returnType;
    }
    const std::string name = target.substr(4);
    if (shared_ && name.starts_with("Args.")) {
        diags_.error(e.loc, "E0397", "Args built-ins are not available in shared libraries");
    }
    e.builtin = "$" + name;
    if (isOutput(name)) {
        if (name == "Console.WriteLine" && e.args.empty()) return Type::Bool;
        checkArgs(std::vector<BuiltinParam>{{Type::Error}});
        if (!e.args.empty()) {
            const Type t = e.args.front()->type;
            if (isInteger(t) || t == Type::Bool || t == Type::Str) e.builtin += std::string(".") + typeName(t);
            else if (t != Type::Error) diags_.error(e.loc, "E0334", "console output requires an integer, bool or str");
        }
        return Type::Bool;
    }
    const auto& builtin = *findBuiltin(name);
    if (builtin.requiresUnsafe && !unsafeDepth_ && !caller.isUnsafe) {
        diags_.error(e.loc, "E0380", "call to '" + e.name + "' requires an unsafe block or function");
    }
    checkArgs(builtin.params);
    return builtin.result;
}

Type Sema::checkConstruct(Expr& e) {
    if (e.symbol < 0 || static_cast<std::size_t>(e.symbol) >= program_.structs.size()) {
        for (auto& arg : e.args) checkExpr(*arg, Type::Error);
        return Type::Error;
    }
    const StructDef& def = *program_.structs[static_cast<std::size_t>(e.symbol)];
    const Type result = Type::structType(e.symbol, def.name);
    if (e.args.size() != def.fields.size()) {
        diags_.error(e.loc, "E0335", "constructor for struct '" + def.name + "' expects " +
                                             std::to_string(def.fields.size()) + " field argument(s), got " +
                                             std::to_string(e.args.size()));
    }
    for (std::size_t i = 0; i < e.args.size(); ++i) {
        Expr& arg = *e.args[i];
        if (arg.mode != Mode::Value) {
            diags_.error(arg.loc, "E0360", "constructor arguments must be passed by value");
        }
        if (i < def.fields.size()) checkExpr(arg, def.fields[i].type);
        else checkExpr(arg, Type::Error);
    }
    e.type = result;
    return result;
}

bool Sema::rewriteImplicitField(Expr& expr) {
    if (expr.kind != Expr::Kind::Var) return false;
    if (!currentFunction_ || !currentFunction_->isMethod) return false;
    if (expr.name == "this") return false;
    if (findLocal(expr.name) != nullptr) return false;
    const int ownerId = currentFunction_->ownerId;
    if (ownerId < 0 || static_cast<std::size_t>(ownerId) >= program_.structs.size()) return false;
    const StructDef& owner = *program_.structs[static_cast<std::size_t>(ownerId)];
    bool hasField = false;
    for (const auto& field : owner.fields) {
        if (field.name == expr.name) {
            hasField = true;
            break;
        }
    }
    if (!hasField) return false;
    auto receiver = std::make_unique<Expr>();
    receiver->kind = Expr::Kind::Var;
    receiver->loc = expr.loc;
    receiver->name = "this";
    expr.kind = Expr::Kind::Member;
    expr.a = std::move(receiver);
    return true;
}

Type Sema::checkMethodCall(Expr& e) {
    auto finishWithError = [&]() {
        for (auto& arg : e.args) {
            if (arg) checkExpr(*arg, Type::Error);
        }
        return Type::Error;
    };
    if (!e.a) return finishWithError();
    const std::string receiverPath = qualifiedPath(*e.a);
    if (!receiverPath.empty() && currentFunction_) {
        const std::string fullName = receiverPath + "." + e.name;
        const CallLookup probe = lookupCall(fullName, *currentFunction_);
        if (probe.ctorId >= 0 || probe.enumId >= 0 || !probe.target.empty() || probe.ambiguous ||
            probe.inaccessible || probe.ctorPrivate || probe.enumPrivate) {
            e.kind = Expr::Kind::Call;
            e.name = fullName;
            e.a.reset();
            return checkCall(e);
        }
        if (!enumPathRootIsValue(*e.a)) {
            const EnumLookup enumReceiver = lookupEnumName(
                receiverPath, currentFunction_->namespaceName, currentFunction_->usings);
            if (enumReceiver.status == EnumLookup::Status::Found) {
                const EnumDef& def = *program_.enums[static_cast<std::size_t>(enumReceiver.enumId)];
                int variantIndex = -1;
                for (std::size_t i = 0; i < def.variants.size(); ++i) {
                    if (def.variants[i].name == e.name) {
                        variantIndex = static_cast<int>(i);
                        break;
                    }
                }
                if (variantIndex < 0) {
                    diags_.error(e.loc, "E0412", "enum '" + def.name +
                                                     "' has no variant '" + e.name + "'");
                    return finishWithError();
                }
                const EnumVariant& variant = def.variants[static_cast<std::size_t>(variantIndex)];
                if (variant.payloadTypes.empty()) {
                    diags_.error(e.loc, "E0429", "unit variant '" + def.name + "." + variant.name +
                                                     "' cannot be called with arguments");
                    return finishWithError();
                }
                if (e.args.size() != variant.payloadTypes.size()) {
                    diags_.error(e.loc, "E0429", "variant '" + def.name + "." + variant.name + "' expects " +
                                                     std::to_string(variant.payloadTypes.size()) +
                                                     " argument(s), got " + std::to_string(e.args.size()));
                }
                for (std::size_t i = 0; i < e.args.size(); ++i) {
                    Expr& arg = *e.args[i];
                    if (arg.mode != Mode::Value) {
                        diags_.error(arg.loc, "E0360", "payload constructor arguments must be passed by value");
                    }
                    if (i < variant.payloadTypes.size()) checkExpr(arg, variant.payloadTypes[i]);
                    else checkExpr(arg, Type::Error);
                }
                e.kind = Expr::Kind::EnumConstruct;
                e.name = variant.name;
                e.enumId = enumReceiver.enumId;
                e.variant = variantIndex;
                e.discriminant = variant.value;
                e.a.reset();
                e.b.reset();
                e.c.reset();
                e.builtin.clear();
                e.symbol = -1;
                e.field = -1;
                e.mode = Mode::Value;
                e.indirect = false;
                e.take = false;
                const Type result = enumTypeFor(enumReceiver.enumId);
                e.type = result;
                return result;
            }
            if (enumReceiver.status == EnumLookup::Status::Private) {
                diags_.error(e.loc, "E0413", "enum '" + receiverPath + "' is private");
                return Type::Error;
            }
            if (enumReceiver.status == EnumLookup::Status::Ambiguous) {
                diags_.error(e.loc, "E0332", "ambiguous enum type '" + receiverPath + "'");
                return Type::Error;
            }
            const EnumLookup enumFull = lookupEnumName(
                fullName, currentFunction_->namespaceName, currentFunction_->usings);
            if (enumFull.status == EnumLookup::Status::Found) {
                diags_.error(e.loc, "E0416", "enum type '" + fullName +
                                                 "' cannot be called as a constructor");
                return Type::Error;
            }
            if (enumFull.status == EnumLookup::Status::Private) {
                diags_.error(e.loc, "E0413", "enum '" + fullName + "' is private");
                return Type::Error;
            }
            if (enumFull.status == EnumLookup::Status::Ambiguous) {
                diags_.error(e.loc, "E0332", "ambiguous enum type '" + fullName + "'");
                return Type::Error;
            }
            const EnumValueLookup receiverValue = lookupEnumValueExpr(*e.a);
            if (receiverValue.status == EnumValueLookup::Status::Found) {
                diags_.error(e.loc, "E0412", "enum '" + receiverValue.enumName +
                                                 "' has no member '" + e.name + "'");
                return Type::Error;
            }
        }
        bool valueRoot = false;
        const Expr* base = e.a.get();
        while (base && base->kind == Expr::Kind::Member) base = base->a.get();
        if (base && base->kind == Expr::Kind::Var) {
            if (base->name == "this" || findLocal(base->name) != nullptr) {
                valueRoot = true;
            } else if (currentFunction_->isMethod && currentFunction_->ownerId >= 0 &&
                       static_cast<std::size_t>(currentFunction_->ownerId) < program_.structs.size()) {
                const StructDef& owner =
                    *program_.structs[static_cast<std::size_t>(currentFunction_->ownerId)];
                for (const auto& field : owner.fields) {
                    if (field.name == base->name) {
                        valueRoot = true;
                        break;
                    }
                }
            }
        }
        if (!valueRoot) {
            e.kind = Expr::Kind::Call;
            e.name = fullName;
            e.a.reset();
            return checkCall(e);
        }
    }
    const Expr* chain = e.a.get();
    while (chain && chain->kind == Expr::Kind::Member) chain = chain->a.get();
    if (!chain || chain->kind != Expr::Kind::Var) {
        diags_.error(e.loc, "E0406", "method receiver must be an lvalue rooted in a local, parameter, or 'this'");
        return finishWithError();
    }
    const Type receiverType = checkExpr(*e.a, Type::Error);
    if (receiverType == Type::Error) return finishWithError();
    if (receiverType.isEnum()) {
        diags_.error(e.loc, "E0412", "enum '" + typeName(receiverType) +
                                         "' has no member '" + e.name + "'");
        return finishWithError();
    }
    if (!receiverType.isAggregate()) {
        if (receiverType.isEnum()) {
            diags_.error(e.loc, "E0412", "enum '" + typeName(receiverType) +
                                             "' has no member '" + e.name + "'");
        } else {
            diags_.error(e.loc, "E0403", "type '" + typeName(receiverType) +
                                             "' has no method '" + e.name + "'");
        }
        return finishWithError();
    }
    if (receiverType.structId < 0 ||
        static_cast<std::size_t>(receiverType.structId) >= program_.structs.size()) {
        return finishWithError();
    }
    const StructDef& def = *program_.structs[static_cast<std::size_t>(receiverType.structId)];
    const auto methodIt = methods_.find(methodKey(def.id, e.name));
    if (methodIt == methods_.end()) {
        diags_.error(e.loc, "E0403", "struct '" + def.name + "' has no method '" + e.name + "'");
        return finishWithError();
    }
    const int methodIndex = methodIt->second;
    const Function& method = *program_.functions[static_cast<std::size_t>(methodIndex)];
    if (!method.isPublic && currentFunction_ &&
        currentFunction_->namespaceName != def.namespaceName) {
        diags_.error(e.loc, "E0404", "method '" + e.name + "' of struct '" + def.name + "' is private");
    }
    const Expr* root = e.a.get();
    while (root && root->kind == Expr::Kind::Member) root = root->a.get();
    const LocalInfo* rootInfo =
        (root && root->kind == Expr::Kind::Var) ? findLocal(root->name) : nullptr;
    if (!root || !rootInfo) {
        diags_.error(e.loc, "E0406", "method receiver must be an lvalue rooted in a local, parameter, or 'this'");
        return finishWithError();
    }
    if (method.mutatesReceiver && !rootInfo->isMutable) {
        diags_.error(e.loc, "E0405", "cannot call mut method '" + e.name +
                                         "' on immutable receiver '" + root->name + "'");
    }
    const Mode receiverMode = method.mutatesReceiver ? Mode::Ref : Mode::In;
    e.a->mode = receiverMode;
    const std::size_t explicitParams = method.params.empty() ? 0 : method.params.size() - 1;
    if (e.args.size() != explicitParams) {
        diags_.error(e.loc, "E0331", "method '" + e.name + "' expects " + std::to_string(explicitParams) +
                                         " argument(s), got " + std::to_string(e.args.size()));
    }
    std::unordered_map<int, Mode> borrows;
    const int rootSlot = root->symbol >= 0 ? root->symbol : rootInfo->slot;
    if (rootSlot >= 0) borrows.emplace(rootSlot, receiverMode);
    for (std::size_t i = 0; i < e.args.size(); ++i) {
        Expr& arg = *e.args[i];
        const std::size_t paramIndex = i + 1;
        const bool hasParam = paramIndex < method.params.size();
        checkExpr(arg, hasParam ? method.params[paramIndex].type : Type::Error);
        if (hasParam && arg.mode != method.params[paramIndex].mode) {
            diags_.error(arg.loc, "E0360", "argument mode does not match parameter of '" + e.name + "'");
        }
        if (arg.mode == Mode::Value) continue;
        checkBorrow(arg);
        if (arg.kind != Expr::Kind::Var || arg.symbol < 0) continue;
        const auto [it, inserted] = borrows.emplace(arg.symbol, arg.mode);
        if (!inserted && (arg.mode == Mode::Ref || it->second == Mode::Ref)) {
            diags_.error(arg.loc, "E0363", "conflicting borrows of '" + arg.name + "' in one call");
        }
    }
    std::vector<std::unique_ptr<Expr>> forwarded;
    forwarded.reserve(e.args.size() + 1);
    forwarded.push_back(std::move(e.a));
    for (auto& arg : e.args) forwarded.push_back(std::move(arg));
    e.args = std::move(forwarded);
    e.kind = Expr::Kind::Call;
    e.symbol = methodIndex;
    return method.returnType;
}

Type Sema::checkExpr(Expr& e, Type expected) {
    Type actual = Type::Error;
    switch (e.kind) {
        case Expr::Kind::IntLit: {
            if (e.intOverflow) {
                diags_.error(e.loc, "E0301", "integer literal does not fit in 64 bits");
                return finishType(e, Type::Error, expected, e.loc);
            }
            const Type target = isInteger(expected) ? expected : Type::I32;
            if (!checkIntLiteralRange(e, target, false)) {
                diags_.error(e.loc, "E0302", std::string("integer literal out of range for '") + typeName(target) + "'");
                return finishType(e, Type::Error, expected, e.loc);
            }
            actual = target;
            break;
        }
        case Expr::Kind::FloatLit: {
            const Type target = isFloat(expected) ? expected : Type::F64;
            const bool valid = target == Type::F32 ? parseFloat<float, std::uint32_t>(e)
                                                   : parseFloat<double, std::uint64_t>(e);
            if (!valid) {
                diags_.error(e.loc, "E0308", std::string("invalid or out-of-range floating literal for '") + typeName(target) + "'");
            } else {
                actual = target;
            }
            break;
        }
        case Expr::Kind::BoolLit:
            actual = Type::Bool;
            break;
        case Expr::Kind::StringLit:
            if (e.name.find('\0') != std::string::npos) diags_.error(e.loc, "E0307", "str cannot contain NUL bytes");
            actual = Type::Str;
            break;
        case Expr::Kind::Cast: {
            const Type source = checkExpr(*e.a, Type::Error);
            if (!isNumeric(source) || !isNumeric(e.castType)) {
                diags_.error(e.loc, "E0315", "casts require numeric source and target types");
            } else {
                actual = e.castType;
            }
            break;
        }
        case Expr::Kind::Index:
            actual = checkIndex(e);
            break;
        case Expr::Kind::Member: {
            if (!e.a) {
                actual = Type::Error;
                break;
            }
            const EnumValueLookup enumPath = lookupEnumValueExpr(e);
            if (enumPath.status != EnumValueLookup::Status::NotEnumPath) {
                switch (enumPath.status) {
                    case EnumValueLookup::Status::Found: {
                        const EnumDef& def = *program_.enums[static_cast<std::size_t>(enumPath.enumId)];
                        const EnumVariant& variant = def.variants[static_cast<std::size_t>(enumPath.variant)];
                        if (def.hasPayload) {
                            if (!variant.payloadTypes.empty()) {
                                diags_.error(e.loc, "E0429", "payload variant '" + def.name + "." +
                                                                 variant.name + "' requires arguments");
                                actual = Type::Error;
                            } else {
                                e.kind = Expr::Kind::EnumConstruct;
                                e.name = variant.name;
                                e.enumId = enumPath.enumId;
                                e.variant = enumPath.variant;
                                e.discriminant = variant.value;
                                e.builtin.clear();
                                e.a.reset();
                                e.b.reset();
                                e.c.reset();
                                e.args.clear();
                                e.symbol = -1;
                                e.field = -1;
                                e.mode = Mode::Value;
                                e.indirect = false;
                                e.take = false;
                                e.type = enumTypeFor(enumPath.enumId);
                                actual = e.type;
                            }
                        } else {
                            applyEnumValue(e, enumPath.enumId, enumPath.variant);
                            actual = e.type;
                        }
                        break;
                    }
                    case EnumValueLookup::Status::UnknownVariant:
                        diags_.error(e.loc, "E0412", "enum '" + enumPath.enumName +
                                                         "' has no variant '" + enumPath.variantName + "'");
                        actual = Type::Error;
                        break;
                    case EnumValueLookup::Status::Private:
                        diags_.error(e.loc, "E0413", "enum '" + enumPath.enumName + "' is private");
                        actual = Type::Error;
                        break;
                    case EnumValueLookup::Status::Ambiguous:
                        diags_.error(e.loc, "E0332", "ambiguous enum type '" + enumPath.enumName + "'");
                        actual = Type::Error;
                        break;
                    case EnumValueLookup::Status::EnumType:
                        diags_.error(e.loc, "E0416", "enum type '" + enumPath.enumName +
                                                         "' is not a value");
                        actual = Type::Error;
                        break;
                    case EnumValueLookup::Status::NotEnumPath:
                        break;
                }
                break;
            }
            const bool lvalueBase = e.a->kind == Expr::Kind::Var || e.a->kind == Expr::Kind::Member;
            const Type baseType = checkExpr(*e.a, Type::Error);
            if (baseType == Type::Error) {
                actual = Type::Error;
                break;
            }
            if (baseType.isEnum()) {
                diags_.error(e.loc, "E0412", "enum '" + typeName(baseType) +
                                                 "' has no member '" + e.name + "'");
                actual = Type::Error;
                break;
            }
            if (!baseType.isAggregate() || !lvalueBase) {
                diags_.error(e.loc, "E0328", !baseType.isAggregate()
                                                ? "member access requires a struct"
                                                : "cannot access a field of an rvalue");
                actual = Type::Error;
                break;
            }
            if (baseType.structId < 0 ||
                static_cast<std::size_t>(baseType.structId) >= program_.structs.size()) {
                actual = Type::Error;
                break;
            }
            const StructDef& def = *program_.structs[static_cast<std::size_t>(baseType.structId)];
            int fieldIndex = -1;
            for (std::size_t i = 0; i < def.fields.size(); ++i) {
                if (def.fields[i].name == e.name) {
                    fieldIndex = static_cast<int>(i);
                    break;
                }
            }
            if (fieldIndex < 0) {
                diags_.error(e.loc, "E0327", "struct '" + def.name + "' has no field '" + e.name + "'");
                actual = Type::Error;
                break;
            }
            const StructField& field = def.fields[static_cast<std::size_t>(fieldIndex)];
            if (!field.isPublic && currentFunction_ &&
                currentFunction_->namespaceName != def.namespaceName) {
                diags_.error(e.loc, "E0329", "field '" + e.name + "' of struct '" + def.name + "' is private");
            }
            e.field = fieldIndex;
            actual = field.type;
            break;
        }
        case Expr::Kind::Construct:
            actual = checkConstruct(e);
            break;
        case Expr::Kind::EnumValue:
            if (e.enumId >= 0 && static_cast<std::size_t>(e.enumId) < program_.enums.size()) {
                actual = enumTypeFor(e.enumId);
            } else {
                actual = Type::Error;
            }
            break;
        case Expr::Kind::EnumConstruct:
            if (e.enumId >= 0 && static_cast<std::size_t>(e.enumId) < program_.enums.size()) {
                actual = enumTypeFor(e.enumId);
            } else {
                actual = Type::Error;
            }
            break;
        case Expr::Kind::Match:
            actual = checkMatchExpr(e, expected);
            break;
        case Expr::Kind::Var: {
            if (e.name == "this" && !(currentFunction_ && currentFunction_->isMethod)) {
                diags_.error(e.loc, "E0401", "'this' is only valid inside a method");
                break;
            }
            const auto* local = findLocal(e.name);
            if (!local) {
                if (rewriteImplicitField(e)) return checkExpr(e, expected);
                if (currentFunction_) {
                    const EnumLookup enumName = lookupEnumName(
                        e.name, currentFunction_->namespaceName, currentFunction_->usings);
                    if (enumName.status == EnumLookup::Status::Found) {
                        diags_.error(e.loc, "E0416", "enum type '" + e.name + "' is not a value");
                        break;
                    }
                    if (enumName.status == EnumLookup::Status::Private) {
                        diags_.error(e.loc, "E0413", "enum '" + e.name + "' is private");
                        break;
                    }
                    if (enumName.status == EnumLookup::Status::Ambiguous) {
                        diags_.error(e.loc, "E0332", "ambiguous enum type '" + e.name + "'");
                        break;
                    }
                }
                diags_.error(e.loc, "E0321", "use of undeclared identifier '" + e.name + "'");
            } else {
                actual = local->type;
                e.symbol = local->slot;
                e.indirect = local->mode != Mode::Value && actual != Type::Buffer;
                if (local->moved) diags_.error(e.loc, "E0373", "use of moved buffer '" + e.name + "'");
            }
            break;
        }
        case Expr::Kind::Unary: {
            if (!e.a) {
                actual = Type::Error;
                break;
            }
            if (e.op == TokenKind::Minus && e.a->kind == Expr::Kind::IntLit) {
                const Type target = isInteger(expected) ? expected : Type::I32;
                if (e.a->intOverflow || !checkIntLiteralRange(*e.a, target, true)) {
                    diags_.error(e.loc, "E0302", std::string("integer literal out of range for '") + typeName(target) + "'");
                    actual = Type::Error;
                } else {
                    e.a->type = target;
                    actual = target;
                }
                break;
            }
            if (e.op == TokenKind::Bang) {
                checkExpr(*e.a, Type::Bool);
                actual = Type::Bool;
                break;
            }
            const Type t = checkExpr(*e.a, isNumeric(expected) ? expected : Type::Error);
            if (t != Type::Error && !(e.op == TokenKind::Tilde ? isInteger(t) : isNumeric(t))) {
                const bool enumOperand = t.isPayloadEnum();
                std::string message = enumOperand ? "operator '" : "unary operator '";
                message += opSpelling(e.op);
                if (enumOperand) message += "' cannot be applied to enum operands";
                else message += "' cannot be applied to '" + typeName(t) + "'";
                diags_.error(e.loc, enumOperand ? "E0311" : "E0312", message);
                actual = Type::Error;
            } else {
                actual = t;
            }
            break;
        }
        case Expr::Kind::Binary: {
            if (!e.a || !e.b) {
                actual = Type::Error;
                break;
            }
            if (e.op == TokenKind::AmpAmp || e.op == TokenKind::PipePipe) {
                checkExpr(*e.a, Type::Bool);
                checkExpr(*e.b, Type::Bool);
                actual = Type::Bool;
                break;
            }
            if (e.op == TokenKind::EqEq || e.op == TokenKind::BangEq) {
                const Type t = checkPair(*e.a, *e.b, Type::Error);
                if (t == Type::Str) {
                    e.kind = Expr::Kind::Call;
                    e.builtin = e.op == TokenKind::EqEq ? "$Str.Equal" : "$Str.NotEqual";
                    e.args.push_back(std::move(e.a));
                    e.args.push_back(std::move(e.b));
                } else if (t != Type::Error &&
                           (t.isPayloadEnum() || (!isNumeric(t) && t != Type::Bool && !t.isEnum()))) {
                    diags_.error(e.loc, "E0313", "equality operators require numeric, bool, scalar enum or str operands of the same type");
                }
                actual = Type::Bool;
                break;
            }
            const bool comparison = e.op == TokenKind::Lt || e.op == TokenKind::Le ||
                                    e.op == TokenKind::Gt || e.op == TokenKind::Ge;
            const bool numeric = comparison || e.op == TokenKind::Plus || e.op == TokenKind::Minus ||
                                 e.op == TokenKind::Star || e.op == TokenKind::Slash;
            const Type t = checkPair(*e.a, *e.b, !comparison && isNumeric(expected) ? expected : Type::Error);
            const bool enumOperand = (e.a && e.a->type.isEnum()) || (e.b && e.b->type.isEnum());
            if (t != Type::Error && enumOperand) {
                diags_.error(e.loc, "E0311", std::string("operator '") + opSpelling(e.op) +
                                                      "' cannot be applied to enum operands");
            } else if (t != Type::Error && !(numeric ? isNumeric(t) : isInteger(t))) {
                diags_.error(e.loc, "E0311", std::string("operator '") + opSpelling(e.op) +
                             (numeric ? "' requires numeric operands" : "' requires integer operands"));
            } else {
                actual = comparison ? Type::Bool : t;
            }
            break;
        }
        case Expr::Kind::Assign: {
            if (e.a && e.a->kind == Expr::Kind::Var && e.a->name == "this" &&
                !(currentFunction_ && currentFunction_->isMethod)) {
                diags_.error(e.a->loc, "E0401", "'this' is only valid inside a method");
                if (e.b) checkExpr(*e.b, Type::Error);
                actual = Type::Error;
                break;
            }
            if (e.a && e.a->kind == Expr::Kind::Var) {
                rewriteImplicitField(*e.a);
            }
            if (e.a && e.a->kind == Expr::Kind::Index) {
                actual = checkIndex(e);
                break;
            }
            if (e.a && e.a->kind == Expr::Kind::Member) {
                const Type lhsType = checkExpr(*e.a, Type::Error);
                Expr* root = e.a->a.get();
                while (root && root->kind == Expr::Kind::Member) root = root->a.get();
                const LocalInfo* info = (root && root->kind == Expr::Kind::Var) ? findLocal(root->name) : nullptr;
                if (!info) {
                    if (lhsType != Type::Error) {
                        diags_.error(e.loc, "E0322", "left side of assignment must be a variable");
                    }
                    if (e.b) checkExpr(*e.b, Type::Error);
                    actual = Type::Error;
                    break;
                }
                if (!info->isMutable) {
                    if (root->kind == Expr::Kind::Var && root->name == "this" &&
                        currentFunction_ && currentFunction_->isMethod) {
                        diags_.error(e.loc, "E0407", "cannot assign to a field of the read-only receiver in method '" +
                                                        currentFunction_->name + "'");
                    } else {
                        diags_.error(e.loc, "E0320", "cannot assign to immutable variable '" + root->name +
                                                        "'; declare it 'mut'");
                    }
                }
                if (e.op != TokenKind::Eq) {
                    diags_.error(e.loc, "E0323", "compound assignment is not supported on fields");
                }
                if (e.b) checkExpr(*e.b, lhsType == Type::Error ? Type::Error : lhsType);
                actual = lhsType;
                break;
            }
            if (!e.a || e.a->kind != Expr::Kind::Var) {
                diags_.error(e.loc, "E0322", "left side of assignment must be a variable");
                if (e.b) checkExpr(*e.b, Type::Error);
                actual = Type::Error;
                break;
            }
            const LocalInfo* found = findLocal(e.a->name);
            if (!found) {
                diags_.error(e.a->loc, "E0321", "use of undeclared identifier '" + e.a->name + "'");
                if (e.b) checkExpr(*e.b, Type::Error);
                actual = Type::Error;
                break;
            }
            const LocalInfo info = *found;
            e.a->symbol = info.slot;
            e.a->type = info.type;
            e.a->indirect = info.mode != Mode::Value && info.type != Type::Buffer;
            if (info.type == Type::Buffer) diags_.error(e.loc, "E0374", "cannot reassign a buffer");
            if (!info.isMutable) {
                if (e.a->name == "this" && currentFunction_ && currentFunction_->isMethod) {
                    diags_.error(e.loc, "E0407", "cannot assign to the receiver in read-only method '" +
                                                    currentFunction_->name + "'");
                } else {
                    diags_.error(e.loc, "E0320", "cannot assign to immutable variable '" + e.a->name +
                                                    "'; declare it 'mut'");
                }
            }
            if (e.op != TokenKind::Eq && info.type != Type::Error &&
                (!isNumeric(info.type) || (e.op == TokenKind::PercentEq && isFloat(info.type)))) {
                diags_.error(e.loc, "E0323", e.op == TokenKind::PercentEq ? "'%=' requires an integer variable" :
                                                                          "compound assignment requires a numeric variable");
            }
            if (e.b) checkExpr(*e.b, info.type);
            actual = info.type;
            break;
        }
        case Expr::Kind::Call:
            actual = checkCall(e);
            break;
        case Expr::Kind::MethodCall:
            actual = checkMethodCall(e);
            break;
        case Expr::Kind::Ternary: {
            if (!e.a || !e.b || !e.c) {
                actual = Type::Error;
                break;
            }
            checkExpr(*e.a, Type::Bool);
            const Type t = checkPair(*e.b, *e.c, expected);
            if (t == Type::Buffer) {
                diags_.error(e.loc, "E0375", "conditional expressions cannot produce a buffer");
                actual = Type::Error;
            } else if (t == Type::Void) {
                diags_.error(e.loc, "E0314", "conditional expression branches must produce a value");
                actual = Type::Error;
            } else if (t.isAggregate()) {
                diags_.error(e.loc, "E0337", "conditional expressions cannot produce a struct");
                actual = Type::Error;
            } else {
                actual = t;
            }
            break;
        }
    }
    return finishType(e, actual, expected, e.loc);
}

void Sema::checkMatchArmPatterns(std::vector<Pattern>& patterns, const EnumDef* def,
                                 const Type& scrutineeType, std::vector<char>& covered,
                                 bool seenElse) {
    if (patterns.size() > 1) {
        for (const auto& pattern : patterns) {
            if (pattern.hasBindingList) {
                diags_.error(pattern.loc, "E0430",
                             "a binding pattern cannot be combined with other patterns in one match arm");
            }
        }
    }
    for (auto& pattern : patterns) {
        if (seenElse) {
            diags_.error(pattern.loc, "E0422", "match pattern after 'else' is unreachable");
        }
        if (pattern.malformed || pattern.path.empty()) {
            if (def) {
                diags_.error(pattern.loc, "E0421",
                             "match pattern must be a variant constant of enum '" + def->name + "'");
            } else {
                diags_.error(pattern.loc, "E0421", "match pattern must be a variant constant");
            }
            continue;
        }
        if (!def || !currentFunction_) continue;
        const EnumValueLookup value = lookupEnumPath(pattern.path, currentFunction_->namespaceName,
                                                     currentFunction_->usings);
        switch (value.status) {
            case EnumValueLookup::Status::Found: {
                if (value.enumId != scrutineeType.enumId) {
                    diags_.error(pattern.loc, "E0421",
                                 "match pattern is not a variant of enum '" + def->name + "'");
                    break;
                }
                pattern.enumId = value.enumId;
                pattern.variant = value.variant;
                pattern.discriminant = value.discriminant;
                if (!seenElse) {
                    if (covered[static_cast<std::size_t>(value.variant)]) {
                        diags_.error(pattern.loc, "E0422",
                                     "duplicate match pattern variant '" + value.variantName + "'");
                    }
                    covered[static_cast<std::size_t>(value.variant)] = 1;
                }
                const EnumVariant& variant = def->variants[static_cast<std::size_t>(value.variant)];
                const bool payloadVariant = !variant.payloadTypes.empty();
                if (payloadVariant) {
                    if (!pattern.hasBindingList) {
                        diags_.error(pattern.loc, "E0429",
                                     "payload variant '" + def->name + "." + variant.name +
                                         "' requires " + std::to_string(variant.payloadTypes.size()) +
                                         " binding(s)");
                    } else if (pattern.bindings.size() != variant.payloadTypes.size()) {
                        diags_.error(pattern.loc, "E0429",
                                     "variant '" + def->name + "." + variant.name + "' expects " +
                                         std::to_string(variant.payloadTypes.size()) + " binding(s), got " +
                                         std::to_string(pattern.bindings.size()));
                    }
                } else if (pattern.hasBindingList) {
                    diags_.error(pattern.loc, "E0429",
                                 "unit variant '" + def->name + "." + variant.name +
                                     "' cannot have binding patterns");
                }
                std::unordered_map<std::string, int> bindingNames;
                for (std::size_t i = 0; i < pattern.bindings.size(); ++i) {
                    PatternBinding& binding = pattern.bindings[i];
                    if (binding.name.empty() || binding.name == "_") {
                        diags_.error(binding.loc, "E0431", "unsupported match pattern binding");
                    } else if (!bindingNames.emplace(binding.name, 1).second) {
                        diags_.error(binding.loc, "E0430",
                                     "duplicate binding '" + binding.name + "' in match pattern");
                    }
                    Type bindingType = Type::Error;
                    if (payloadVariant && i < variant.payloadTypes.size()) {
                        bindingType = variant.payloadTypes[i];
                    }
                    binding.type = bindingType;
                    const int slots = valueSlots(bindingType);
                    const int slot = currentLocalCount_;
                    currentLocalCount_ += slots;
                    binding.slot = slot;
                    if (!binding.name.empty() && binding.name != "_") {
                        scopes_.back()[binding.name] = LocalInfo{bindingType, false, slot, Mode::Value};
                    }
                }
                break;
            }
            case EnumValueLookup::Status::UnknownVariant:
                diags_.error(pattern.loc, "E0412", "enum '" + value.enumName +
                                                         "' has no variant '" + value.variantName + "'");
                diags_.error(pattern.loc, "E0421",
                             "match pattern must be a variant constant of enum '" + def->name + "'");
                break;
            case EnumValueLookup::Status::Private:
                diags_.error(pattern.loc, "E0413", "enum '" + value.enumName + "' is private");
                break;
            case EnumValueLookup::Status::Ambiguous:
                diags_.error(pattern.loc, "E0332", "ambiguous enum type '" + value.enumName + "'");
                break;
            case EnumValueLookup::Status::EnumType:
            case EnumValueLookup::Status::NotEnumPath:
                diags_.error(pattern.loc, "E0421",
                             "match pattern must be a variant constant of enum '" + def->name + "'");
                break;
        }
    }
}

void Sema::checkMatch(Stmt& s, Function& fn) {
    const Type scrutineeType = s.expr ? checkExpr(*s.expr, Type::Error) : Type::Error;
    const EnumDef* def = nullptr;
    if (scrutineeType != Type::Error) {
        if (scrutineeType.isEnum() && scrutineeType.enumId >= 0 &&
            static_cast<std::size_t>(scrutineeType.enumId) < program_.enums.size()) {
            def = program_.enums[static_cast<std::size_t>(scrutineeType.enumId)].get();
        } else {
            diags_.error(s.expr ? s.expr->loc : s.loc, "E0420", "match scrutinee must be an enum type");
        }
    }
    std::vector<char> covered(def ? def->variants.size() : 0, 0);
    bool seenElse = false;
    bool anyElse = false;
    for (std::size_t i = 0; i < s.arms.size(); ++i) {
        MatchArm& arm = s.arms[i];
        if (arm.isElse) {
            anyElse = true;
            if (seenElse) {
                diags_.error(arm.loc, "E0424", "duplicate 'else' arm in match");
            }
            if (i + 1 < s.arms.size()) {
                diags_.error(arm.loc, "E0424", "'else' arm must be the last match arm");
            }
            seenElse = true;
        } else if (seenElse && arm.patterns.empty()) {
            diags_.error(arm.loc, "E0422", "unreachable match arm after 'else'");
        }
        scopes_.emplace_back();
        if (!arm.isElse) {
            checkMatchArmPatterns(arm.patterns, def, scrutineeType, covered, seenElse);
        }
        if (arm.body) checkStmt(*arm.body, fn);
        scopes_.pop_back();
    }
    bool allCovered = def != nullptr;
    if (def) {
        for (char value : covered) {
            if (!value) allCovered = false;
        }
    }
    s.exhaustive = (def == nullptr) ? true : (anyElse || allCovered);
    if (def && !anyElse && !allCovered) {
        std::string missing;
        for (std::size_t i = 0; i < def->variants.size(); ++i) {
            if (covered[i]) continue;
            if (!missing.empty()) missing += ", ";
            missing += def->variants[i].name;
        }
        diags_.error(s.loc, "E0423", "non-exhaustive match on enum '" + def->name + "'" +
                                         (missing.empty() ? std::string() : "; missing " + missing));
    }
}

Type Sema::checkMatchExpr(Expr& e, Type expected) {
    const Type scrutineeType = e.a ? checkExpr(*e.a, Type::Error) : Type::Error;
    const EnumDef* def = nullptr;
    if (scrutineeType != Type::Error) {
        if (scrutineeType.isEnum() && scrutineeType.enumId >= 0 &&
            static_cast<std::size_t>(scrutineeType.enumId) < program_.enums.size()) {
            def = program_.enums[static_cast<std::size_t>(scrutineeType.enumId)].get();
        } else {
            diags_.error(e.a ? e.a->loc : e.loc, "E0420", "match scrutinee must be an enum type");
        }
    }
    std::vector<char> covered(def ? def->variants.size() : 0, 0);
    bool seenElse = false;
    bool anyElse = false;
    bool invalidResult = false;
    const bool expectedSupplied = expected != Type::Error;
    Type common = Type::Error;
    bool haveCommon = false;
    for (std::size_t i = 0; i < e.matchArms.size(); ++i) {
        MatchExprArm& arm = e.matchArms[i];
        if (arm.isElse) {
            anyElse = true;
            if (seenElse) {
                diags_.error(arm.loc, "E0424", "duplicate 'else' arm in match");
            }
            if (i + 1 < e.matchArms.size()) {
                diags_.error(arm.loc, "E0424", "'else' arm must be the last match arm");
            }
            seenElse = true;
        } else if (seenElse && arm.patterns.empty()) {
            diags_.error(arm.loc, "E0422", "unreachable match arm after 'else'");
        }
        scopes_.emplace_back();
        if (!arm.isElse) {
            checkMatchArmPatterns(arm.patterns, def, scrutineeType, covered, seenElse);
        }
        if (arm.body) {
            Type armExpected = expectedSupplied ? expected : (haveCommon ? common : Type::Error);
            const Type actual = checkExpr(*arm.body, armExpected);
            if (actual == Type::Void || actual == Type::Buffer) invalidResult = true;
            if (!expectedSupplied && !haveCommon && actual != Type::Error) {
                common = actual;
                haveCommon = true;
            }
        }
        scopes_.pop_back();
    }
    bool allCovered = def != nullptr;
    if (def) {
        for (char value : covered) {
            if (!value) allCovered = false;
        }
    }
    e.exhaustive = (def == nullptr) ? true : (anyElse || allCovered);
    if (def && !anyElse && !allCovered) {
        std::string missing;
        for (std::size_t i = 0; i < def->variants.size(); ++i) {
            if (covered[i]) continue;
            if (!missing.empty()) missing += ", ";
            missing += def->variants[i].name;
        }
        diags_.error(e.loc, "E0423", "non-exhaustive match on enum '" + def->name + "'" +
                                         (missing.empty() ? std::string() : "; missing " + missing));
    }
    Type result = expectedSupplied ? expected : (haveCommon ? common : Type::Error);
    if (result == Type::Void || result == Type::Buffer) invalidResult = true;
    if (invalidResult) {
        diags_.error(e.loc, "E0432", "match expression result type must not be 'void' or 'buffer'");
        result = Type::Error;
    }
    return result;
}

void Sema::checkStmt(Stmt& s, Function& fn) {
    switch (s.kind) {
        case Stmt::Kind::Block:
            if (s.unsafeBlock) ++unsafeDepth_;
            scopes_.emplace_back();
            for (auto& child : s.stmts) {
                if (child) checkStmt(*child, fn);
            }
            scopes_.pop_back();
            if (s.unsafeBlock) --unsafeDepth_;
            break;
        case Stmt::Kind::VarDecl: {
            s.declaredType = resolveType(s.declaredType, fn.namespaceName, fn.usings, s.loc);
            if (s.declaredType == Type::Void) {
                diags_.error(s.loc, "E0303", "variable '" + s.name + "' cannot have type 'void'");
            }
            if (findLocal(s.name) != nullptr) {
                diags_.error(s.loc, "E0304", "redefinition of '" + s.name + "'");
            }
            if (s.expr) {
                if (s.declaredType == Type::Buffer) checkOwner(*s.expr, false);
                else checkExpr(*s.expr, s.declaredType);
            }
            const int slots = valueSlots(s.declaredType);
            const int slot = currentLocalCount_;
            currentLocalCount_ += slots;
            s.localSlot = slot;
            scopes_.back()[s.name] = LocalInfo{s.declaredType, s.isMut, slot};
            break;
        }
        case Stmt::Kind::ExprStmt: {
            const Type type = s.expr ? checkExpr(*s.expr, Type::Error) : Type::Error;
            if (type == Type::Buffer) {
                diags_.error(s.loc, "E0376", "cannot discard a buffer");
            } else if (type.isAggregate() && (!s.expr || s.expr->kind != Expr::Kind::Assign)) {
                diags_.error(s.loc, "E0336", "cannot discard a struct");
            }
            break;
        }
        case Stmt::Kind::Return: {
            if (fn.returnType == Type::Void) {
                if (s.expr) {
                    diags_.error(s.loc, "E0341", "void function '" + fn.name + "' cannot return a value");
                    checkExpr(*s.expr, Type::Error);
                }
            } else if (!s.expr) {
                diags_.error(s.loc, "E0342", "function '" + fn.name + "' must return a value of type '" +
                                                 typeName(fn.returnType) + "'");
            } else if (fn.returnType == Type::Buffer) {
                checkOwner(*s.expr, true);
            } else {
                checkExpr(*s.expr, fn.returnType);
            }
            break;
        }
        case Stmt::Kind::If:
            if (s.expr) checkExpr(*s.expr, Type::Bool);
            scopes_.emplace_back();
            if (s.thenBranch) checkStmt(*s.thenBranch, fn);
            scopes_.pop_back();
            scopes_.emplace_back();
            if (s.elseBranch) checkStmt(*s.elseBranch, fn);
            scopes_.pop_back();
            break;
        case Stmt::Kind::While:
            if (s.expr) checkExpr(*s.expr, Type::Bool);
            ++loopDepth_;
            scopes_.emplace_back();
            if (s.thenBranch) checkStmt(*s.thenBranch, fn);
            scopes_.pop_back();
            --loopDepth_;
            break;
        case Stmt::Kind::Break:
            if (loopDepth_ == 0) diags_.error(s.loc, "E0343", "'break' outside of a loop");
            break;
        case Stmt::Kind::Continue:
            if (loopDepth_ == 0) diags_.error(s.loc, "E0344", "'continue' outside of a loop");
            break;
        case Stmt::Kind::Match:
            checkMatch(s, fn);
            break;
    }
}

bool Sema::alwaysReturns(const Stmt& s) const {
    switch (s.kind) {
        case Stmt::Kind::Return: return true;
        case Stmt::Kind::Block:
            for (const auto& child : s.stmts) {
                if (child && alwaysReturns(*child)) return true;
            }
            return false;
        case Stmt::Kind::If:
            return s.thenBranch && s.elseBranch && alwaysReturns(*s.thenBranch) && alwaysReturns(*s.elseBranch);
        case Stmt::Kind::Match:
            if (!s.exhaustive || s.arms.empty()) return false;
            for (const auto& arm : s.arms) {
                if (!arm.body || !alwaysReturns(*arm.body)) return false;
            }
            return true;
        default:
            return false;
    }
}

std::uint32_t Sema::valueSize(const Type& type) const {
    if (type.kind == Type::Kind::Struct && type.structId >= 0 &&
        static_cast<std::size_t>(type.structId) < program_.structs.size()) {
        return program_.structs[static_cast<std::size_t>(type.structId)]->size;
    }
    if (type.kind == Type::Kind::PayloadEnum && type.enumId >= 0 &&
        static_cast<std::size_t>(type.enumId) < program_.enums.size()) {
        return program_.enums[static_cast<std::size_t>(type.enumId)]->size;
    }
    return 0;
}

int Sema::valueSlots(const Type& type) const {
    const std::uint32_t size = valueSize(type);
    if (size == 0) return 1;
    return std::max(1, static_cast<int>((size + 7u) / 8u));
}

void Sema::checkFunction(Function& fn) {
    currentFunction_ = &fn;
    scopes_.clear();
    scopes_.emplace_back();
    loopDepth_ = 0;
    currentLocalCount_ = 0;

    if (!fn.body || fn.isExternal()) {
        if (!validLibrary(fn.linuxLibrary) || !validLibrary(fn.windowsLibrary)) {
            diags_.error(fn.loc, "E0381", "invalid native library name; use a bare library filename");
        }
        if (fn.returnType == Type::Str || fn.returnType == Type::Buffer) {
            diags_.error(fn.loc, "E0382", "native functions cannot return str or buffer");
        }
        if (fn.returnType == Type::Bool) {
            diags_.error(fn.loc, "E0384", "native functions cannot return bool; use an explicit integer width");
        }
        if (fn.returnType.isEnum()) {
            diags_.error(fn.loc, "E0385", "native function cannot return enum '" + typeName(fn.returnType) +
                                              "': enums are not supported in the C ABI");
        }
        if (fn.returnType.isAggregate() && !fn.returnType.isEnum()) {
            std::string reason;
            if (!checkNumericStruct(fn.returnType, reason)) {
                diags_.error(fn.loc, "E0385", "native function cannot return struct '" +
                                              typeName(fn.returnType) + "': " + reason);
            }
        }
    }
    if (fn.isExport && !fn.isMethod) {
        if (fn.isExternal()) {
            diags_.error(fn.loc, "E0390", "exported function '" + fn.name + "' cannot be declared extern");
        }
        if (fn.returnType != Type::Void && fn.returnType != Type::Error) {
            if (isNumeric(fn.returnType)) {
                // allowed
            } else if (fn.returnType.isEnum()) {
                diags_.error(fn.loc, "E0391", "exported function '" + fn.name + "' cannot return enum '" +
                                                  typeName(fn.returnType) +
                                                  "': enums are not supported in the C ABI");
            } else if (fn.returnType.isAggregate()) {
                std::string reason;
                if (!checkNumericStruct(fn.returnType, reason)) {
                    diags_.error(fn.loc, "E0391", "exported function '" + fn.name + "' cannot return struct '" +
                                                  typeName(fn.returnType) + "': " + reason);
                }
            } else {
                diags_.error(fn.loc, "E0391", "exported function '" + fn.name +
                                              "' must return void, a numeric scalar type, or a numeric-only struct");
            }
        }
        for (const auto& p : fn.params) {
            if (p.mode != Mode::Value) {
                diags_.error(p.loc, "E0392", "exported parameter '" + p.name + "' must be passed by value");
            }
            if (p.type == Type::Error) continue;
            if (isNumeric(p.type)) continue;
            if (p.type.isEnum()) {
                diags_.error(p.loc, "E0393", "exported parameter '" + p.name + "' cannot use enum '" +
                                                  typeName(p.type) +
                                                  "': enums are not supported in the C ABI");
                continue;
            }
            if (p.type.isAggregate()) {
                std::string reason;
                if (!checkNumericStruct(p.type, reason)) {
                    diags_.error(p.loc, "E0393", "exported parameter '" + p.name + "' cannot use struct '" +
                                                  typeName(p.type) + "': " + reason);
                }
                continue;
            }
            diags_.error(p.loc, "E0393", "exported parameter '" + p.name +
                                          "' must use i32, i64, u32, u64, f32, f64, or a numeric-only struct");
        }
    }

    for (auto& p : fn.params) {
        if (p.type == Type::Void) {
            diags_.error(p.loc, "E0305", "parameter '" + p.name + "' cannot have type 'void'");
        }
        if (scopes_.back().count(p.name) != 0) {
            diags_.error(p.loc, "E0304", "redefinition of '" + p.name + "'");
        }
        if (p.type == Type::Buffer && p.mode == Mode::Value) {
            diags_.error(p.loc, "E0370", "buffer parameters require 'in' or 'ref'");
        }
        if (fn.isExternal() && p.type.isEnum()) {
            diags_.error(p.loc, "E0385", "native function parameter '" + p.name + "' cannot use enum '" +
                                              typeName(p.type) + "': enums are not supported in the C ABI");
        }
        if (fn.isExternal() && p.type.isAggregate() && !p.type.isEnum()) {
            std::string reason;
            if (!checkNumericStruct(p.type, reason)) {
                diags_.error(p.loc, "E0385", "native function parameter '" + p.name + "' cannot use struct '" +
                                              typeName(p.type) + "': " + reason);
            }
        }
        if (fn.isExternal() && p.type == Type::Str && p.mode == Mode::Ref) {
            diags_.error(p.loc, "E0383", "native functions cannot take 'ref str'");
        }
        if (fn.isExternal() && p.type == Type::Bool) {
            diags_.error(p.loc, "E0384", "native functions cannot take bool; use an explicit integer width");
        }
        int slots = 1;
        if (p.type.isAggregate() && p.mode == Mode::Value) {
            slots = valueSlots(p.type);
        }
        const int slot = currentLocalCount_;
        currentLocalCount_ += slots;
        p.slot = slot;
        scopes_.back()[p.name] = LocalInfo{p.type, p.mode == Mode::Ref, slot, p.mode};
    }

    if (fn.body) checkStmt(*fn.body, fn);
    fn.localCount = currentLocalCount_;

    if (!fn.isExternal() && fn.returnType != Type::Void && fn.returnType != Type::Error) {
        if (!fn.body || !alwaysReturns(*fn.body)) {
            diags_.error(fn.loc, "E0340", "not all control paths return a value in '" + fn.name + "'");
        }
    }
}

bool Sema::analyze() {
    structs_.clear();
    enums_.clear();
    functions_.clear();
    methods_.clear();
    mainIndex_ = -1;

    for (std::size_t i = 0; i < program_.structs.size(); ++i) {
        StructDef& def = *program_.structs[i];
        def.id = static_cast<int>(i);
        const std::string key = qualifyName(def.namespaceName, def.name);
        if (!structs_.emplace(key, static_cast<int>(i)).second) {
            diags_.error(def.loc, "E0316", "duplicate struct '" + key + "'");
        }
    }

    for (std::size_t i = 0; i < program_.enums.size(); ++i) {
        EnumDef& def = *program_.enums[i];
        def.id = static_cast<int>(i);
        const std::string key = qualifyName(def.namespaceName, def.name);
        if (structs_.contains(key) || isBuiltin(key)) {
            diags_.error(def.loc, "E0410", "enum '" + def.name +
                                              "' conflicts with a struct, function, or builtin '" + key + "'");
        }
        if (!enums_.emplace(key, static_cast<int>(i)).second) {
            diags_.error(def.loc, "E0410", "duplicate enum or type name '" + key + "'");
        }
    }

    std::unordered_map<std::string, SourceLoc> exportNames;
    for (std::size_t i = 0; i < program_.functions.size(); ++i) {
        Function& fn = *program_.functions[i];
        if (fn.isMethod) continue;
        const std::string key = fn.linkName();
        if (isBuiltin(key) || !functions_.emplace(key, static_cast<int>(i)).second) {
            diags_.error(fn.loc, "E0306", "duplicate function '" + key + "'");
            continue;
        }
        if (fn.isExport) {
            if (!exportNames.emplace(fn.name, fn.loc).second) {
                diags_.error(fn.loc, "E0394", "duplicate exported function '" + fn.name + "'");
            }
        }
        if (!shared_ && fn.name == "Main") {
            if (mainIndex_ >= 0) diags_.error(fn.loc, "E0306", "duplicate entry point 'Main'");
            else mainIndex_ = static_cast<int>(i);
        }
    }

    for (std::size_t i = 0; i < program_.functions.size(); ++i) {
        Function& fn = *program_.functions[i];
        if (!fn.isMethod) continue;
        const auto ownerIt = structs_.find(qualifyName(fn.namespaceName, fn.ownerName));
        if (ownerIt == structs_.end()) {
            diags_.error(fn.loc, "E0408", "method '" + fn.name + "' has no owner struct");
            continue;
        }
        const int ownerId = ownerIt->second;
        fn.ownerId = ownerId;
        const StructDef& owner = *program_.structs[static_cast<std::size_t>(ownerId)];
        bool collidesField = false;
        for (const auto& field : owner.fields) {
            if (field.name == fn.name) {
                collidesField = true;
                break;
            }
        }
        if (collidesField) {
            diags_.error(fn.loc, "E0402", "method '" + fn.name + "' collides with a field in struct '" + owner.name + "'");
        }
        if (!methods_.emplace(methodKey(ownerId, fn.name), static_cast<int>(i)).second) {
            diags_.error(fn.loc, "E0402", "duplicate method '" + fn.name + "' in struct '" + owner.name + "'");
        }
    }

    for (const auto& up : program_.structs) {
        const StructDef& def = *up;
        const std::string key = qualifyName(def.namespaceName, def.name);
        if (isBuiltin(key) || functions_.contains(key)) {
            diags_.error(def.loc, "E0316", "struct '" + def.name + "' conflicts with function or builtin '" + key + "'");
        }
    }
    for (const auto& up : program_.enums) {
        const EnumDef& def = *up;
        const std::string key = qualifyName(def.namespaceName, def.name);
        if (functions_.contains(key)) {
            diags_.error(def.loc, "E0410", "enum '" + def.name +
                                              "' conflicts with a struct, function, or builtin '" + key + "'");
        }
    }

    validateEnums();
    resolveEnumPayloads();
    resolveStructsAndLayout();
    resolveFunctionSignatures();

    for (auto& up : program_.functions) {
        Function& fn = *up;
        if (!fn.isMethod || fn.ownerId < 0) continue;
        const StructDef& owner = *program_.structs[static_cast<std::size_t>(fn.ownerId)];
        if (fn.params.empty() || fn.params.front().name != "this" ||
            fn.params.front().type != Type::structType(fn.ownerId, owner.name) ||
            fn.params.front().mode != (fn.mutatesReceiver ? Mode::Ref : Mode::In)) {
            diags_.error(fn.loc, "E0408", "method '" + fn.name + "' has an invalid receiver");
        }
    }

    if (shared_) {
        bool anyExport = false;
        for (const auto& fn : program_.functions) {
            if (fn->isExport && !fn->isMethod) {
                anyExport = true;
                break;
            }
        }
        if (!anyExport) {
            diags_.error(SourceLoc{}, "E0396", "shared library has no exported functions");
        }
    } else if (mainIndex_ < 0) {
        diags_.error(SourceLoc{}, "E0350", "program has no public 'i32 Main()' or 'void Main()' entry point");
    } else {
        Function& mainFn = *program_.functions[static_cast<std::size_t>(mainIndex_)];
        if (!mainFn.isPublic) {
            diags_.error(mainFn.loc, "E0351", "entry point 'Main' must be public");
        }
        if (mainFn.isExternal()) {
            diags_.error(mainFn.loc, "E0354", "entry point 'Main' cannot be native");
        }
        if (!mainFn.params.empty()) {
            diags_.error(mainFn.loc, "E0352", "entry point 'Main' must not take parameters");
        }
        if (mainFn.returnType != Type::I32 && mainFn.returnType != Type::Void && mainFn.returnType != Type::Error) {
            diags_.error(mainFn.loc, "E0353", "entry point 'Main' must return 'i32' or 'void'");
        }
    }

    for (auto& fn : program_.functions) {
        checkFunction(*fn);
    }

    return !diags_.hasErrors();
}

}
