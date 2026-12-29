#include "frontend/const_eval.h"
#include "frontend/imports.h"

#include <bit>
#include <charconv>
#include <cmath>
#include <limits>

namespace nife {

namespace {

bool isUntypedNumericExpr(const Expr& e) {
    if (e.kind == Expr::Kind::IntLit || e.kind == Expr::Kind::FloatLit) return true;
    if (e.kind == Expr::Kind::Unary &&
        (e.op == TokenKind::Minus || e.op == TokenKind::Plus || e.op == TokenKind::Tilde) && e.a) {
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

std::string qualifiedPath(const Expr& expr) {
    if (expr.kind == Expr::Kind::Var) return expr.name;
    if (expr.kind == Expr::Kind::Member && expr.a && !expr.name.empty()) {
        std::string base = qualifiedPath(*expr.a);
        if (base.empty()) return {};
        return base + "." + expr.name;
    }
    return {};
}

bool chainHasExplicitTypeArgs(const Expr& expr) {
    if (expr.hasExplicitTypeArgs) return true;
    if (expr.kind == Expr::Kind::Member) {
        return expr.a && chainHasExplicitTypeArgs(*expr.a);
    }
    return false;
}

std::uint64_t maskInt(Type t, std::uint64_t value) {
    return is64Bit(t) ? value : (value & 0xFFFFFFFFULL);
}

std::int64_t signedBits(std::uint64_t bits, Type t) {
    const std::uint64_t masked = maskInt(t, bits);
    if (is64Bit(t)) return static_cast<std::int64_t>(masked);
    return static_cast<std::int64_t>(static_cast<std::int32_t>(static_cast<std::uint32_t>(masked)));
}

std::uint64_t unsignedBits(std::uint64_t bits, Type t) {
    return maskInt(t, bits);
}

bool intLiteralRange(const Expr& expr, Type target, bool negated) {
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

template <typename Float>
bool parseFloatText(const std::string& text, Float& value) {
    const char* end = text.data() + text.size();
    const auto result = std::from_chars(text.data(), end, value);
    return result.ec == std::errc{} && result.ptr == end && std::isfinite(value);
}

std::uint64_t floatBits(Type t, float f) {
    (void)t;
    return static_cast<std::uint64_t>(std::bit_cast<std::uint32_t>(f));
}

std::uint64_t floatBits(Type t, double d) {
    (void)t;
    return std::bit_cast<std::uint64_t>(d);
}

float floatValue32(std::uint64_t bits) {
    return std::bit_cast<float>(static_cast<std::uint32_t>(bits));
}

double floatValue64(std::uint64_t bits) {
    return std::bit_cast<double>(bits);
}

std::uint64_t castFloatToInt(Type source, Type target, std::uint64_t bits) {
    const bool wide = is64Bit(target);
    const bool sgn = isSigned(target);
    const bool f32 = source == Type::F32;
    const double value = f32 ? static_cast<double>(floatValue32(bits)) : floatValue64(bits);
    const double limit = std::ldexp(1.0, wide ? (sgn ? 63 : 64) : (sgn ? 31 : 32));
    if (std::isnan(value)) return 0;
    if (sgn) {
        const double min = -std::ldexp(1.0, wide ? 63 : 31);
        const double max = std::ldexp(1.0, wide ? 63 : 31);
        if (value <= min) return maskInt(target, wide ? 0x8000000000000000ULL : 0x80000000ULL);
        if (value >= max) return maskInt(target, wide ? 0x7FFFFFFFFFFFFFFFULL : 0x7FFFFFFFULL);
        const double truncated = std::trunc(value);
        return wide ? static_cast<std::uint64_t>(static_cast<std::int64_t>(truncated))
                    : static_cast<std::uint64_t>(static_cast<std::uint32_t>(
                          static_cast<std::int32_t>(truncated)));
    }
    if (value <= 0.0) return 0;
    if (value >= limit) return maskInt(target, wide ? 0xFFFFFFFFFFFFFFFFULL : 0xFFFFFFFFULL);
    const double truncated = std::trunc(value);
    return wide ? static_cast<std::uint64_t>(truncated)
                : static_cast<std::uint64_t>(static_cast<std::uint32_t>(truncated));
}

std::uint64_t castIntToInt(Type source, Type target, std::uint64_t bits) {
    const std::uint64_t masked = maskInt(source, bits);
    if (!is64Bit(target)) return masked & 0xFFFFFFFFULL;
    if (source == Type::I32) {
        return static_cast<std::uint64_t>(
            static_cast<std::int64_t>(static_cast<std::int32_t>(static_cast<std::uint32_t>(masked))));
    }
    if (source == Type::U32) return masked & 0xFFFFFFFFULL;
    return masked;
}

std::uint64_t castIntToFloat(Type source, Type target, std::uint64_t bits) {
    const bool targetF32 = target == Type::F32;
    const std::uint64_t masked = maskInt(source, bits);
    switch (source.kind) {
        case Type::Kind::I32: {
            const std::int32_t v = static_cast<std::int32_t>(static_cast<std::uint32_t>(masked));
            return targetF32 ? floatBits(target, static_cast<float>(v))
                             : floatBits(target, static_cast<double>(v));
        }
        case Type::Kind::U32: {
            const std::uint32_t v = static_cast<std::uint32_t>(masked);
            return targetF32 ? floatBits(target, static_cast<float>(v))
                             : floatBits(target, static_cast<double>(v));
        }
        case Type::Kind::I64: {
            const std::int64_t v = static_cast<std::int64_t>(masked);
            return targetF32 ? floatBits(target, static_cast<float>(v))
                             : floatBits(target, static_cast<double>(v));
        }
        case Type::Kind::U64: {
            const std::uint64_t v = masked;
            return targetF32 ? floatBits(target, static_cast<float>(v))
                             : floatBits(target, static_cast<double>(v));
        }
        default:
            return 0;
    }
}

std::uint64_t castFloatToFloat(Type source, Type target, std::uint64_t bits) {
    if (source == target) return bits;
    if (source == Type::F32 && target == Type::F64) {
        return floatBits(target, static_cast<double>(floatValue32(bits)));
    }
    if (source == Type::F64 && target == Type::F32) {
        return floatBits(target, static_cast<float>(floatValue64(bits)));
    }
    return bits;
}

std::uint64_t castConstant(Type source, Type target, std::uint64_t bits) {
    if (isInteger(source) && isInteger(target)) return castIntToInt(source, target, bits);
    if (isInteger(source) && isFloat(target)) return castIntToFloat(source, target, bits);
    if (isFloat(source) && isInteger(target)) return castFloatToInt(source, target, bits);
    if (isFloat(source) && isFloat(target)) return castFloatToFloat(source, target, bits);
    return bits;
}

enum class IntBinaryResult { Ok, Trap };

IntBinaryResult applyIntBinary(TokenKind op, Type t, std::uint64_t lhs, std::uint64_t rhs,
                               std::uint64_t& out) {
    lhs = maskInt(t, lhs);
    rhs = maskInt(t, rhs);
    const bool w64 = is64Bit(t);
    const bool sgn = isSigned(t);
    switch (op) {
        case TokenKind::Plus: out = maskInt(t, lhs + rhs); return IntBinaryResult::Ok;
        case TokenKind::Minus: out = maskInt(t, lhs - rhs); return IntBinaryResult::Ok;
        case TokenKind::Star: out = maskInt(t, lhs * rhs); return IntBinaryResult::Ok;
        case TokenKind::Amp: out = maskInt(t, lhs & rhs); return IntBinaryResult::Ok;
        case TokenKind::Pipe: out = maskInt(t, lhs | rhs); return IntBinaryResult::Ok;
        case TokenKind::Caret: out = maskInt(t, lhs ^ rhs); return IntBinaryResult::Ok;
        case TokenKind::LtLt: {
            const unsigned shift = static_cast<unsigned>(rhs & (w64 ? 63u : 31u));
            out = maskInt(t, lhs << shift);
            return IntBinaryResult::Ok;
        }
        case TokenKind::GtGt: {
            const unsigned shift = static_cast<unsigned>(rhs & (w64 ? 63u : 31u));
            if (!sgn) {
                out = maskInt(t, lhs >> shift);
                return IntBinaryResult::Ok;
            }
            const unsigned width = w64 ? 64u : 32u;
            const std::int64_t a = signedBits(lhs, t);
            if (shift == 0) {
                out = lhs;
            } else if (a >= 0) {
                out = maskInt(t, static_cast<std::uint64_t>(a) >> shift);
            } else {
                const std::uint64_t filled =
                    (static_cast<std::uint64_t>(a) >> shift) |
                    (~std::uint64_t{0} << (width - shift));
                out = maskInt(t, filled);
            }
            return IntBinaryResult::Ok;
        }
        case TokenKind::Slash:
        case TokenKind::Percent: {
            if (rhs == 0) {
                out = 0;
                return IntBinaryResult::Trap;
            }
            if (sgn) {
                const std::int64_t a = signedBits(lhs, t);
                const std::int64_t b = signedBits(rhs, t);
                const std::int64_t min = w64 ? std::numeric_limits<std::int64_t>::min()
                                             : static_cast<std::int64_t>(std::numeric_limits<std::int32_t>::min());
                if (a == min && b == -1) {
                    out = 0;
                    return IntBinaryResult::Trap;
                }
                const std::int64_t result = op == TokenKind::Slash ? a / b : a % b;
                out = maskInt(t, static_cast<std::uint64_t>(result));
            } else {
                out = maskInt(t, op == TokenKind::Slash ? lhs / rhs : lhs % rhs);
            }
            return IntBinaryResult::Ok;
        }
        default:
            out = 0;
            return IntBinaryResult::Ok;
    }
}

bool isConstSupported(Type t) {
    return isNumeric(t) || t == Type::Bool || t == Type::Str;
}

}

void materializeConstant(Expr& expr, const ConstValue& value) {
    const SourceLoc loc = expr.loc;
    const Mode originalMode = expr.mode;
    expr.a.reset();
    expr.b.reset();
    expr.c.reset();
    expr.args.clear();
    expr.typeArgs.clear();
    expr.hasExplicitTypeArgs = false;
    expr.matchArms.clear();
    expr.builtin.clear();
    expr.name.clear();
    expr.castType = Type::Error;
    expr.mode = originalMode;
    expr.indirect = false;
    expr.take = false;
    expr.constant = true;
    expr.intValue = 0;
    expr.intOverflow = false;
    expr.boolValue = false;
    expr.op = TokenKind::End;
    expr.symbol = -1;
    expr.field = -1;
    expr.enumId = -1;
    expr.variant = -1;
    expr.discriminant = 0;
    expr.tryIsResult = false;
    expr.interfaceId = -1;
    expr.provenance = BoundProvenance{};
    expr.exhaustive = false;
    expr.type = value.type;
    expr.loc = loc;
    if (value.type == Type::Bool) {
        expr.kind = Expr::Kind::BoolLit;
        expr.boolValue = value.bits != 0;
        return;
    }
    if (value.type == Type::Str) {
        expr.kind = Expr::Kind::StringLit;
        expr.name = value.text;
        return;
    }
    if (isFloat(value.type)) {
        expr.kind = Expr::Kind::FloatLit;
        expr.intValue = value.type == Type::F32 ? (value.bits & 0xFFFFFFFFULL) : value.bits;
        return;
    }
    if (isInteger(value.type)) {
        const std::uint64_t bits = maskInt(value.type, value.bits);
        const bool negative = isSigned(value.type) &&
                              ((bits >> (is64Bit(value.type) ? 63 : 31)) & 1ULL) != 0;
        if (negative) {
            expr.kind = Expr::Kind::Unary;
            expr.op = TokenKind::Minus;
            auto magnitude = std::make_unique<Expr>();
            magnitude->kind = Expr::Kind::IntLit;
            magnitude->loc = loc;
            magnitude->type = value.type;
            magnitude->intValue = maskInt(value.type, 0ULL - bits);
            magnitude->intOverflow = false;
            expr.a = std::move(magnitude);
            return;
        }
        expr.kind = Expr::Kind::IntLit;
        expr.intValue = bits;
        return;
    }
    expr.kind = Expr::Kind::IntLit;
    expr.type = Type::Error;
}

ConstEvaluator::ConstEvaluator(Program& program, Diagnostics& diagnostics, TypeResolver resolver)
    : program_(program), diagnostics_(diagnostics), resolver_(std::move(resolver)) {}

std::string ConstEvaluator::qualify(const std::string& ns, const std::string& name) {
    return qualifyName(ns, name);
}

void ConstEvaluator::addNamespace(const std::string& name) {
    if (name.empty()) return;
    std::string current;
    std::size_t start = 0;
    for (;;) {
        const std::size_t dot = name.find('.', start);
        if (dot == std::string::npos) {
            current = name;
            namespaces_.insert(current);
            break;
        }
        if (current.empty()) current = name.substr(0, dot);
        else current += "." + name.substr(start, dot - start);
        namespaces_.insert(current);
        start = dot + 1;
    }
}

bool ConstEvaluator::isConstantType(const Type& type) const {
    return isConstSupported(type);
}

void ConstEvaluator::prepare() {
    const std::size_t count = program_.constants.size();
    states_.assign(count, State{});
    values_.assign(count, ConstValue{});
    valid_.assign(count, 0);
    duplicate_.assign(count, 0);
    typeOk_.assign(count, 0);
    byName_.clear();
    namespaces_.clear();
    addNamespace(program_.namespaceName);
    const auto addDecl = [&](const auto& collection) {
        for (const auto& decl : collection) {
            if (decl) addNamespace(decl->namespaceName);
        }
    };
    addDecl(program_.structs);
    addDecl(program_.enums);
    addDecl(program_.functions);
    addDecl(program_.interfaces);
    addDecl(program_.impls);
    addDecl(program_.structTemplates);
    addDecl(program_.enumTemplates);
    addDecl(program_.functionTemplates);
    addDecl(program_.constants);

    for (std::size_t i = 0; i < count; ++i) {
        ConstDecl& decl = *program_.constants[i];
        decl.id = static_cast<int>(i);
        states_[i].kind = State::Failed;
        if (decl.name.empty() || decl.name == "<error>") continue;
        const std::string key = qualifyName(decl.namespaceName, decl.name);
        const auto [it, inserted] = byName_.emplace(key, static_cast<int>(i));
        if (!inserted) {
            duplicate_[i] = 1;
            diagnostics_.error(decl.loc, "E0464",
                               "duplicate constant '" + decl.name + "' in namespace" +
                                   (decl.namespaceName.empty() ? " <root>" : " '" + decl.namespaceName + "'"));
            continue;
        }
        states_[i].kind = State::Unresolved;
    }

    for (std::size_t i = 0; i < count; ++i) {
        if (duplicate_[i] || states_[i].kind == State::Failed) continue;
        ConstDecl& decl = *program_.constants[i];
        const Type raw = decl.declaredType;
        if (raw == Type::Error) continue;
        if (isConstantType(raw)) {
            typeOk_[i] = 1;
            continue;
        }
        if (raw == Type::Void || raw == Type::Buffer || raw.kind == Type::Kind::Array ||
            raw.isTypeParam()) {
            diagnostics_.error(decl.loc, "E0463",
                               "constant '" + decl.name + "' cannot have type '" + typeName(raw) + "'");
            continue;
        }
        if ((raw.kind == Type::Kind::Struct || raw.kind == Type::Kind::Enum ||
             raw.kind == Type::Kind::PayloadEnum) && resolver_) {
            const Type resolved = resolver_(raw, decl.namespaceName, decl.usings, decl.loc);
            if (resolved == Type::Error) continue;
            if (resolved.kind == Type::Kind::Delegate) {
                diagnostics_.error(decl.loc, "E0704",
                                   "delegate type '" + typeName(resolved) +
                                       "' is not supported for constants");
                continue;
            }
            if (isConstantType(resolved)) {
                decl.declaredType = resolved;
                typeOk_[i] = 1;
                continue;
            }
            diagnostics_.error(decl.loc, "E0463",
                               "constant '" + decl.name + "' cannot have type '" +
                                   typeName(resolved) + "'");
            continue;
        }
        if ((raw.kind == Type::Kind::Struct || raw.kind == Type::Kind::Enum ||
             raw.kind == Type::Kind::PayloadEnum) && !resolver_) {
            diagnostics_.error(decl.loc, "E0205", "unknown type '" + raw.name + "'");
            continue;
        }
        diagnostics_.error(decl.loc, "E0463",
                           "constant '" + decl.name + "' cannot have type '" + typeName(raw) + "'");
    }
}

void ConstEvaluator::evaluateAll() {
    for (std::size_t i = 0; i < program_.constants.size(); ++i) {
        if (states_[i].kind == State::Unresolved) evalDeclaration(static_cast<int>(i));
    }
}

bool ConstEvaluator::finishError(SourceLoc loc, const std::string& code, const std::string& message) {
    if (!quiet_) diagnostics_.error(loc, code, message);
    return false;
}

bool ConstEvaluator::evaluateConstant(const Expr& expr, Type expected, const std::string& namespaceName,
                                      const std::vector<UsingDecl>& usings, ConstValue& out) {
    return evaluateConstant(expr, expected, namespaceName, usings, out, nullptr);
}

bool ConstEvaluator::evaluateConstant(
    const Expr& expr, Type expected, const std::string& namespaceName,
    const std::vector<UsingDecl>& usings, ConstValue& out,
    const std::unordered_map<std::string, ConstValue>* localConstants) {
    const bool savedQuiet = quiet_;
    const auto* savedLocals = activeLocals_;
    quiet_ = true;
    activeLocals_ = localConstants;
    ConstDecl context;
    context.name = "<constant expression>";
    context.namespaceName = namespaceName;
    context.usings = usings;
    context.loc = expr.loc;
    ConstValue value;
    const bool ok = evalExpr(expr, expected, value, true, context);
    quiet_ = savedQuiet;
    activeLocals_ = savedLocals;
    if (!ok || value.type != expected) return false;
    out = std::move(value);
    return true;
}

bool ConstEvaluator::evaluateDiscriminant(const Expr& expr, const std::string& namespaceName,
                                          const std::vector<UsingDecl>& usings, std::int32_t& out) {
    ConstValue value;
    if (!evaluateConstant(expr, Type::I32, namespaceName, usings, value)) return false;
    out = static_cast<std::int32_t>(static_cast<std::uint32_t>(value.bits));
    return true;
}

bool ConstEvaluator::finish(ConstValue& out, Type expected, SourceLoc loc) {
    if (out.type == Type::Error) return false;
    if (expected != Type::Error && out.type != expected) {
        return finishError(loc, "E0310",
                           "type mismatch: expected '" + typeName(expected) + "', found '" +
                               typeName(out.type) + "'");
    }
    return true;
}

bool ConstEvaluator::namespaceKnown(const std::string& path) const {
    if (path.empty()) return false;
    std::size_t start = 0;
    while (true) {
        const std::size_t dot = path.find('.', start);
        if (dot == std::string::npos) break;
        if (namespaces_.contains(path.substr(0, dot))) return true;
        start = dot + 1;
    }
    return namespaces_.contains(path);
}

ConstLookup ConstEvaluator::lookup(const std::string& path, const std::string& namespaceName,
                                   const std::vector<UsingDecl>& usings) const {
    ConstLookup result;
    if (path.empty()) return result;
    const auto describe = [&](int index) {
        result.index = index;
        if (index >= 0 && static_cast<std::size_t>(index) < program_.constants.size()) {
            const ConstDecl& def = *program_.constants[static_cast<std::size_t>(index)];
            result.qualifiedName = qualifyName(def.namespaceName, def.name);
        }
    };
    const std::string resolvedPath =
        path.find('.') != std::string::npos ? rewriteUsingAlias(path, usings) : path;
    if (resolvedPath.find('.') != std::string::npos) {
        const auto it = byName_.find(resolvedPath);
        if (it != byName_.end()) {
            const int index = it->second;
            const ConstDecl& def = *program_.constants[static_cast<std::size_t>(index)];
            if (!def.isPublic && def.namespaceName != namespaceName) {
                result.status = ConstLookup::Status::Private;
                describe(index);
                return result;
            }
            result.status = ConstLookup::Status::Found;
            describe(index);
            return result;
        }
        if (namespaceKnown(resolvedPath)) result.status = ConstLookup::Status::UnknownQualified;
        return result;
    }
    const std::string localKey = qualifyName(namespaceName, path);
    const auto local = byName_.find(localKey);
    if (local != byName_.end()) {
        result.status = ConstLookup::Status::Found;
        describe(local->second);
        return result;
    }
    int found = -1;
    int privateIndex = -1;
    for (const auto& key : simpleImportTargets(path, usings)) {
        const auto it = byName_.find(key);
        if (it == byName_.end()) continue;
        const int index = it->second;
        const ConstDecl& def = *program_.constants[static_cast<std::size_t>(index)];
        if (!def.isPublic) {
            if (privateIndex < 0) privateIndex = index;
            continue;
        }
        if (found >= 0 && found != index) {
            result.status = ConstLookup::Status::Ambiguous;
            return result;
        }
        found = index;
    }
    if (found >= 0) {
        result.status = ConstLookup::Status::Found;
        describe(found);
    } else if (privateIndex >= 0) {
        result.status = ConstLookup::Status::Private;
        describe(privateIndex);
    }
    return result;
}

const ConstValue& ConstEvaluator::value(int index) const {
    static const ConstValue errorValue{};
    if (index < 0 || static_cast<std::size_t>(index) >= values_.size()) return errorValue;
    if (!valid_[static_cast<std::size_t>(index)]) return errorValue;
    return values_[static_cast<std::size_t>(index)];
}

bool ConstEvaluator::hasValue(int index) const {
    return index >= 0 && static_cast<std::size_t>(index) < valid_.size() &&
           valid_[static_cast<std::size_t>(index)] != 0;
}

bool ConstEvaluator::isNonConstantSymbol(const std::string& path, const std::string& namespaceName,
                                         const std::vector<UsingDecl>& usings) const {
    if (path == "this" || path.empty()) return true;
    const auto checkKey = [&](const std::string& key) {
        for (const auto& def : program_.structs) {
            if (def && qualifyName(def->namespaceName, def->name) == key &&
                (def->isPublic || def->namespaceName == namespaceName)) return true;
        }
        for (const auto& def : program_.enums) {
            if (def && qualifyName(def->namespaceName, def->name) == key &&
                (def->isPublic || def->namespaceName == namespaceName)) return true;
        }
        for (const auto& def : program_.interfaces) {
            if (def && qualifyName(def->namespaceName, def->name) == key &&
                (def->isPublic || def->namespaceName == namespaceName)) return true;
        }
        for (const auto& def : program_.structTemplates) {
            if (def && qualifyName(def->namespaceName, def->name) == key &&
                (def->isPublic || def->namespaceName == namespaceName)) return true;
        }
        for (const auto& def : program_.enumTemplates) {
            if (def && qualifyName(def->namespaceName, def->name) == key &&
                (def->isPublic || def->namespaceName == namespaceName)) return true;
        }
        for (const auto& fn : program_.functions) {
            if (fn && !fn->isMethod && qualifyName(fn->namespaceName, fn->name) == key &&
                (fn->isPublic || fn->namespaceName == namespaceName)) return true;
        }
        for (const auto& fn : program_.functionTemplates) {
            if (fn && !fn->isMethod && qualifyName(fn->namespaceName, fn->name) == key &&
                (fn->isPublic || fn->namespaceName == namespaceName)) return true;
        }
        return false;
    };
    if (path.find('.') != std::string::npos) {
        const std::string resolved = rewriteUsingAlias(path, usings);
        if (checkKey(resolved)) return true;
        return resolved.starts_with("std.");
    }
    if (checkKey(qualifyName(namespaceName, path))) return true;
    for (const auto& key : simpleImportTargets(path, usings)) {
        if (checkKey(key)) return true;
    }
    return false;
}

bool ConstEvaluator::evalDependency(int index, SourceLoc loc) {
    if (index < 0 || static_cast<std::size_t>(index) >= states_.size()) return false;
    const State::Kind state = states_[static_cast<std::size_t>(index)].kind;
    if (state == State::Visiting) {
        return finishError(loc, "E0466", "cyclic constant dependency");
    }
    if (state == State::Done) return true;
    if (state == State::Failed) return false;
    return evalDeclaration(index);
}

bool ConstEvaluator::evalDeclaration(int index) {
    const std::size_t i = static_cast<std::size_t>(index);
    if (i >= program_.constants.size()) return false;
    if (states_[i].kind == State::Done) return true;
    if (states_[i].kind != State::Unresolved) return false;
    ConstDecl& decl = *program_.constants[i];
    if (!typeOk_[i] || !decl.value) {
        states_[i].kind = State::Failed;
        return false;
    }
    states_[i].kind = State::Visiting;
    ConstValue out;
    const bool ok = evalExpr(*decl.value, decl.declaredType, out, true, decl);
    if (ok && out.type == decl.declaredType) {
        values_[i] = std::move(out);
        valid_[i] = 1;
        states_[i].kind = State::Done;
        return true;
    }
    states_[i].kind = State::Failed;
    return false;
}

bool ConstEvaluator::evalReference(const std::string& path, const Expr& expr, Type expected,
                                   ConstValue& out, bool traps, const ConstDecl& context,
                                   bool memberAccess) {
    (void)traps;
    if (chainHasExplicitTypeArgs(expr)) {
        return finishError(expr.loc, "E0502", "constant references do not take type arguments");
    }
    if (isUnqualifiedAlias(path, context.usings)) {
        return finishError(expr.loc, "E0474",
                           "namespace alias '" + path + "' cannot be used as an unqualified name");
    }
    const ConstLookup found = lookup(path, context.namespaceName, context.usings);
    switch (found.status) {
        case ConstLookup::Status::Found: {
            if (!evalDependency(found.index, expr.loc)) return false;
            out = value(found.index);
            if (out.type == Type::Error) return false;
            return finish(out, expected, expr.loc);
        }
        case ConstLookup::Status::Private:
            return finishError(expr.loc, "E0465", "constant '" + path + "' is private");
        case ConstLookup::Status::Ambiguous:
            return finishError(expr.loc, "E0332", "ambiguous constant '" + path + "'");
        case ConstLookup::Status::UnknownQualified:
            return finishError(expr.loc, "E0465", "unknown constant '" + path + "'");
        case ConstLookup::Status::NotFound:
            break;
    }
    if (memberAccess) {
        return finishError(expr.loc, "E0461",
                           "member access is not a constant expression");
    }
    if (path == "this" || isNonConstantSymbol(path, context.namespaceName, context.usings)) {
        return finishError(expr.loc, "E0461", "'" + path + "' is not a constant expression");
    }
    return finishError(expr.loc, "E0465", "unknown constant '" + path + "'");
}

bool ConstEvaluator::evalPair(const Expr& a, const Expr& b, Type expected, ConstValue& av,
                              ConstValue& bv, bool traps, const ConstDecl& context) {
    if (expected != Type::Error) {
        if (!evalExpr(a, expected, av, traps, context)) return false;
        if (!evalExpr(b, expected, bv, traps, context)) return false;
        return true;
    }
    if (isUntypedNumericExpr(a)) {
        if (!evalExpr(b, Type::Error, bv, traps, context)) return false;
        if (!evalExpr(a, bv.type, av, traps, context)) return false;
        return true;
    }
    if (!evalExpr(a, Type::Error, av, traps, context)) return false;
    if (!evalExpr(b, av.type, bv, traps, context)) return false;
    return true;
}

bool ConstEvaluator::evalExpr(const Expr& e, Type expected, ConstValue& out, bool traps,
                              const ConstDecl& context) {
    switch (e.kind) {
        case Expr::Kind::IntLit: {
            const Type target = isInteger(expected) ? expected : Type::I32;
            if (e.intOverflow) {
                return finishError(e.loc, "E0301", "integer literal does not fit in 64 bits");
            }
            if (!intLiteralRange(e, target, false)) {
                return finishError(e.loc, "E0302",
                                   "integer literal out of range for '" + typeName(target) + "'");
            }
            out.type = target;
            out.bits = maskInt(target, e.intValue);
            out.text.clear();
            return finish(out, expected, e.loc);
        }
        case Expr::Kind::FloatLit: {
            const Type target = isFloat(expected) ? expected : Type::F64;
            out.text.clear();
            if (target == Type::F32) {
                float value = 0.0f;
                if (!parseFloatText(e.name, value)) {
                    return finishError(e.loc, "E0308",
                                       "invalid or out-of-range floating literal for 'f32'");
                }
                out.bits = floatBits(target, value);
            } else {
                double value = 0.0;
                if (!parseFloatText(e.name, value)) {
                    return finishError(e.loc, "E0308",
                                       "invalid or out-of-range floating literal for 'f64'");
                }
                out.bits = floatBits(target, value);
            }
            out.type = target;
            return finish(out, expected, e.loc);
        }
        case Expr::Kind::BoolLit:
            out.type = Type::Bool;
            out.bits = e.boolValue ? 1 : 0;
            out.text.clear();
            return finish(out, expected, e.loc);
        case Expr::Kind::StringLit:
            if (e.name.find('\0') != std::string::npos) {
                return finishError(e.loc, "E0307", "str cannot contain NUL bytes");
            }
            out.type = Type::Str;
            out.bits = 0;
            out.text = e.name;
            return finish(out, expected, e.loc);
        case Expr::Kind::Var: {
            if (activeLocals_) {
                const auto found = activeLocals_->find(e.name);
                if (found != activeLocals_->end()) {
                    out = found->second;
                    if (out.type == Type::Error) return false;
                    return finish(out, expected, e.loc);
                }
            }
            return evalReference(e.name, e, expected, out, traps, context, false);
        }
        case Expr::Kind::Member: {
            const std::string path = qualifiedPath(e);
            if (path.empty()) {
                return finishError(e.loc, "E0461", "expression is not a constant expression");
            }
            return evalReference(path, e, expected, out, traps, context, true);
        }
        case Expr::Kind::Cast: {
            if (!e.a) return finishError(e.loc, "E0461", "incomplete cast in constant expression");
            ConstValue av;
            if (!evalExpr(*e.a, Type::Error, av, traps, context)) return false;
            const Type target = e.castType;
            if (!isNumeric(av.type) || !isNumeric(target)) {
                return finishError(e.loc, "E0315", "casts require numeric source and target types");
            }
            out.type = target;
            out.bits = castConstant(av.type, target, av.bits);
            out.text.clear();
            return finish(out, expected, e.loc);
        }
        case Expr::Kind::Unary: {
            if (!e.a) return finishError(e.loc, "E0461", "incomplete unary expression");
            if (e.op == TokenKind::Minus && e.a->kind == Expr::Kind::IntLit) {
                const Type target = isInteger(expected) ? expected : Type::I32;
                if (e.a->intOverflow || !intLiteralRange(*e.a, target, true)) {
                    return finishError(e.loc, "E0302",
                                       "integer literal out of range for '" + typeName(target) + "'");
                }
                out.type = target;
                out.bits = maskInt(target, 0ULL - e.a->intValue);
                out.text.clear();
                return finish(out, expected, e.loc);
            }
            if (e.op == TokenKind::Bang) {
                ConstValue av;
                if (!evalExpr(*e.a, Type::Bool, av, traps, context)) return false;
                out.type = Type::Bool;
                out.bits = av.bits == 0 ? 1 : 0;
                out.text.clear();
                return finish(out, expected, e.loc);
            }
            if (e.op != TokenKind::Plus && e.op != TokenKind::Minus && e.op != TokenKind::Tilde) {
                return finishError(e.loc, "E0461", "unsupported unary operator in constant expression");
            }
            ConstValue av;
            if (!evalExpr(*e.a, isNumeric(expected) ? expected : Type::Error, av, traps, context)) {
                return false;
            }
            if (av.type == Type::Error) return false;
            if (e.op == TokenKind::Tilde) {
                if (!isInteger(av.type)) {
                    return finishError(e.loc, "E0312",
                                       "unary operator '~' cannot be applied to '" +
                                           typeName(av.type) + "'");
                }
                out.type = av.type;
                out.bits = maskInt(av.type, ~av.bits);
            } else {
                if (!isNumeric(av.type)) {
                    return finishError(e.loc, "E0312",
                                       "unary operator '" + std::string(e.op == TokenKind::Minus ? "-" : "+") +
                                           "' cannot be applied to '" + typeName(av.type) + "'");
                }
                out.type = av.type;
                if (e.op == TokenKind::Plus) {
                    out.bits = av.type == Type::F32 ? (av.bits & 0xFFFFFFFFULL) : av.bits;
                } else if (isFloat(av.type)) {
                    const std::uint64_t sign = std::uint64_t{1} << (bitWidth(av.type) - 1);
                    out.bits = (av.bits ^ sign) & maskInt(av.type, ~std::uint64_t{0});
                } else {
                    out.bits = maskInt(av.type, 0ULL - av.bits);
                }
            }
            out.text.clear();
            return finish(out, expected, e.loc);
        }
        case Expr::Kind::Binary: {
            if (!e.a || !e.b) return finishError(e.loc, "E0461", "incomplete binary expression");
            if (e.op == TokenKind::AmpAmp || e.op == TokenKind::PipePipe) {
                ConstValue lhs;
                if (!evalExpr(*e.a, Type::Bool, lhs, traps, context)) return false;
                const bool left = lhs.bits != 0;
                const bool shortCircuit = (e.op == TokenKind::AmpAmp && !left) ||
                                          (e.op == TokenKind::PipePipe && left);
                ConstValue rhs;
                if (!evalExpr(*e.b, Type::Bool, rhs, shortCircuit ? false : traps, context)) {
                    return false;
                }
                out.type = Type::Bool;
                out.bits = e.op == TokenKind::AmpAmp ? ((left && (rhs.bits != 0)) ? 1 : 0)
                                                     : ((left || (rhs.bits != 0)) ? 1 : 0);
                out.text.clear();
                return finish(out, expected, e.loc);
            }
            if (e.op == TokenKind::EqEq || e.op == TokenKind::BangEq) {
                ConstValue av;
                ConstValue bv;
                if (!evalPair(*e.a, *e.b, Type::Error, av, bv, traps, context)) return false;
                if (av.type != bv.type) {
                    return finishError(e.loc, "E0310",
                                       "type mismatch: expected '" + typeName(av.type) + "', found '" +
                                           typeName(bv.type) + "'");
                }
                bool equal = false;
                if (av.type == Type::Str) {
                    equal = av.text == bv.text;
                } else if (isFloat(av.type)) {
                    equal = av.type == Type::F32
                                ? floatValue32(av.bits) == floatValue32(bv.bits)
                                : floatValue64(av.bits) == floatValue64(bv.bits);
                } else if (isInteger(av.type) || av.type == Type::Bool) {
                    equal = maskInt(av.type == Type::Bool ? Type::I32 : av.type, av.bits) ==
                            maskInt(av.type == Type::Bool ? Type::I32 : av.type, bv.bits);
                } else {
                    return finishError(e.loc, "E0313",
                                       "equality operators require numeric, bool, scalar enum or str operands of the same type");
                }
                out.type = Type::Bool;
                out.bits = (e.op == TokenKind::EqEq ? equal : !equal) ? 1 : 0;
                out.text.clear();
                return finish(out, expected, e.loc);
            }
            const bool comparison = e.op == TokenKind::Lt || e.op == TokenKind::Le ||
                                    e.op == TokenKind::Gt || e.op == TokenKind::Ge;
            ConstValue av;
            ConstValue bv;
            const Type pairExpected = !comparison && isNumeric(expected) ? expected : Type::Error;
            if (!evalPair(*e.a, *e.b, pairExpected, av, bv, traps, context)) return false;
            if (av.type != bv.type) {
                return finishError(e.loc, "E0310",
                                   "type mismatch: expected '" + typeName(av.type) + "', found '" +
                                       typeName(bv.type) + "'");
            }
            const Type t = av.type;
            if (t == Type::Error) return false;
            const bool numericOp = e.op == TokenKind::Plus || e.op == TokenKind::Minus ||
                                   e.op == TokenKind::Star || e.op == TokenKind::Slash;
            if (comparison) {
                if (!isNumeric(t)) {
                    return finishError(e.loc, "E0311",
                                       "operator requires numeric operands");
                }
            } else if (numericOp) {
                if (!isNumeric(t)) {
                    return finishError(e.loc, "E0311",
                                       "operator requires numeric operands");
                }
            } else if (!isInteger(t)) {
                return finishError(e.loc, "E0311", "operator requires integer operands");
            }
            if (comparison) {
                bool result = false;
                if (isInteger(t)) {
                    if (isSigned(t)) {
                        const std::int64_t a = signedBits(av.bits, t);
                        const std::int64_t b = signedBits(bv.bits, t);
                        if (e.op == TokenKind::Lt) result = a < b;
                        else if (e.op == TokenKind::Le) result = a <= b;
                        else if (e.op == TokenKind::Gt) result = a > b;
                        else result = a >= b;
                    } else {
                        const std::uint64_t a = unsignedBits(av.bits, t);
                        const std::uint64_t b = unsignedBits(bv.bits, t);
                        if (e.op == TokenKind::Lt) result = a < b;
                        else if (e.op == TokenKind::Le) result = a <= b;
                        else if (e.op == TokenKind::Gt) result = a > b;
                        else result = a >= b;
                    }
                } else if (t == Type::F32) {
                    const float a = floatValue32(av.bits);
                    const float b = floatValue32(bv.bits);
                    if (e.op == TokenKind::Lt) result = a < b;
                    else if (e.op == TokenKind::Le) result = a <= b;
                    else if (e.op == TokenKind::Gt) result = a > b;
                    else result = a >= b;
                } else {
                    const double a = floatValue64(av.bits);
                    const double b = floatValue64(bv.bits);
                    if (e.op == TokenKind::Lt) result = a < b;
                    else if (e.op == TokenKind::Le) result = a <= b;
                    else if (e.op == TokenKind::Gt) result = a > b;
                    else result = a >= b;
                }
                out.type = Type::Bool;
                out.bits = result ? 1 : 0;
                out.text.clear();
                return finish(out, expected, e.loc);
            }
            out.text.clear();
            out.type = t;
            if (isFloat(t)) {
                const float a = floatValue32(av.bits);
                const float b = floatValue32(bv.bits);
                const double ad = floatValue64(av.bits);
                const double bd = floatValue64(bv.bits);
                if (t == Type::F32) {
                    float result = 0.0f;
                    if (e.op == TokenKind::Plus) result = a + b;
                    else if (e.op == TokenKind::Minus) result = a - b;
                    else if (e.op == TokenKind::Star) result = a * b;
                    else if (e.op == TokenKind::Slash) result = a / b;
                    out.bits = floatBits(t, result);
                } else {
                    double result = 0.0;
                    if (e.op == TokenKind::Plus) result = ad + bd;
                    else if (e.op == TokenKind::Minus) result = ad - bd;
                    else if (e.op == TokenKind::Star) result = ad * bd;
                    else if (e.op == TokenKind::Slash) result = ad / bd;
                    out.bits = floatBits(t, result);
                }
                return finish(out, expected, e.loc);
            }
            std::uint64_t result = 0;
            const IntBinaryResult status =
                applyIntBinary(e.op, t, av.bits, bv.bits, result);
            if (status == IntBinaryResult::Trap) {
                if (!traps) {
                    out.bits = 0;
                    return finish(out, expected, e.loc);
                }
                return finishError(e.loc, "E0462", "constant arithmetic error");
            }
            out.bits = result;
            return finish(out, expected, e.loc);
        }
        case Expr::Kind::Ternary: {
            if (!e.a || !e.b || !e.c) {
                return finishError(e.loc, "E0461", "incomplete conditional expression");
            }
            ConstValue cond;
            if (!evalExpr(*e.a, Type::Bool, cond, traps, context)) return false;
            const bool chooseThen = cond.bits != 0;
            Type thenExpected = expected;
            Type elseExpected = expected;
            if (expected == Type::Error) {
                if (isUntypedNumericExpr(*e.b)) {
                    ConstValue cv;
                    if (!evalExpr(*e.c, Type::Error, cv, false, context)) return false;
                    thenExpected = cv.type;
                    elseExpected = Type::Error;
                } else {
                    ConstValue bv;
                    if (!evalExpr(*e.b, Type::Error, bv, false, context)) return false;
                    thenExpected = Type::Error;
                    elseExpected = bv.type;
                }
            }
            ConstValue thenValue;
            ConstValue elseValue;
            if (!evalExpr(*e.b, thenExpected, thenValue, false, context)) return false;
            if (!evalExpr(*e.c, elseExpected, elseValue, false, context)) return false;
            if (thenValue.type != elseValue.type) {
                return finishError(e.loc, "E0310",
                                   "type mismatch: expected '" + typeName(thenValue.type) +
                                       "', found '" + typeName(elseValue.type) + "'");
            }
            const Type branchExpected = thenExpected;
            if (chooseThen) {
                if (!evalExpr(*e.b, branchExpected, out, traps, context)) return false;
            } else {
                const Type elseBranchExpected = elseExpected;
                if (!evalExpr(*e.c, elseBranchExpected, out, traps, context)) return false;
            }
            return finish(out, expected, e.loc);
        }
        case Expr::Kind::Call:
        case Expr::Kind::MethodCall:
        case Expr::Kind::DelegateCall:
        case Expr::Kind::FunctionLit:
        case Expr::Kind::DelegateValue:
        case Expr::Kind::EnvLoad:
        case Expr::Kind::Assign:
        case Expr::Kind::Try:
        case Expr::Kind::Index:
        case Expr::Kind::Construct:
        case Expr::Kind::EnumValue:
        case Expr::Kind::EnumConstruct:
        case Expr::Kind::Match:
        case Expr::Kind::ArrayLit:
        case Expr::Kind::ArrayRepeat:
            return finishError(e.loc, "E0461", "expression is not a constant expression");
    }
    return finishError(e.loc, "E0461", "expression is not a constant expression");
}

}
