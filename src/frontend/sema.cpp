#include "frontend/sema.h"
#include "frontend/builtins.h"
#include "frontend/generics.h"
#include "frontend/imports.h"

#include <algorithm>
#include <bit>
#include <charconv>
#include <cmath>
#include <functional>
#include <limits>

namespace nife {

namespace {

bool isArrayLiteral(const Expr& expr) {
    return expr.kind == Expr::Kind::ArrayLit || expr.kind == Expr::Kind::ArrayRepeat;
}

const Type& arrayLeaf(const Type& type) {
    return type.isArray() ? arrayLeaf(type.arrayElement()) : type;
}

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

std::string templateMethodKey(int templateIndex, const std::string& name) {
    return std::to_string(templateIndex) + "$" + name;
}

std::string methodTemplateDisplay(const std::string& ownerName,
                                  const std::vector<TypeParam>& ownerParams,
                                  const std::string& methodName,
                                  const std::vector<TypeParam>& methodParams) {
    const std::string ownerDisplay = ownerParams.empty()
                                         ? ownerName
                                         : genericTemplateDisplayName(ownerName, ownerParams);
    if (methodParams.empty()) return ownerDisplay;
    return ownerDisplay + "." + genericTemplateDisplayName(methodName, methodParams);
}

std::string methodInstanceCacheKey(bool ownerIsEnum, int ownerId, int ownerTemplateIndex,
                                   int concreteMethodTemplateIndex,
                                   const std::string& methodName, const std::string& argsKey) {
    return std::string(ownerIsEnum ? "e|" : "s|") + std::to_string(ownerId) + "|" +
           std::to_string(ownerTemplateIndex) + "|" +
           std::to_string(concreteMethodTemplateIndex) + "|" + methodName + "|" + argsKey;
}

bool isBuiltinTypeName(std::string_view name) {
    return name == "i32" || name == "i64" || name == "u32" || name == "u64" ||
           name == "f32" || name == "f64" || name == "bool" || name == "void" ||
           name == "str" || name == "buffer" || name == "string" ||
           name == "isize" || name == "usize";
}

const std::vector<Type>* genericDelegateArgs(const Type& type, const Program& program) {
    if (type.kind != Type::Kind::Delegate) return nullptr;
    if (type.delegateId >= 0 &&
        static_cast<std::size_t>(type.delegateId) < program.delegates.size()) {
        const DelegateDef& def = *program.delegates[static_cast<std::size_t>(type.delegateId)];
        if (def.templateOrigin < 0) return nullptr;
        return &def.typeArgs;
    }
    if (type.delegateId < 0 && !type.name.empty()) return &type.typeArgs;
    return nullptr;
}

bool exprReferencesSymbolicConstParam(const Expr& expr,
                                      const std::unordered_set<std::string>* symbolicConsts) {
    if (!symbolicConsts) return false;
    if (expr.kind == Expr::Kind::Var && symbolicConsts->contains(expr.name)) return true;
    if (expr.a && exprReferencesSymbolicConstParam(*expr.a, symbolicConsts)) return true;
    if (expr.b && exprReferencesSymbolicConstParam(*expr.b, symbolicConsts)) return true;
    if (expr.c && exprReferencesSymbolicConstParam(*expr.c, symbolicConsts)) return true;
    if (expr.arrayCountExpr &&
        exprReferencesSymbolicConstParam(*expr.arrayCountExpr, symbolicConsts)) {
        return true;
    }
    for (const auto& arg : expr.args) {
        if (arg && exprReferencesSymbolicConstParam(*arg, symbolicConsts)) return true;
    }
    for (const auto& arm : expr.matchArms) {
        if (arm.guard && exprReferencesSymbolicConstParam(*arm.guard, symbolicConsts)) return true;
        if (arm.body && exprReferencesSymbolicConstParam(*arm.body, symbolicConsts)) return true;
    }
    return false;
}

bool containsSymbolicParams(const Type& type,
                            const std::unordered_set<std::string>* symbolicTypes,
                            const std::unordered_set<std::string>* symbolicConsts) {
    if (type.isTypeParam()) {
        return symbolicTypes && symbolicTypes->contains(type.name);
    }
    if (type.isConstParam()) {
        return symbolicConsts && symbolicConsts->contains(type.name);
    }
    if (type.isConstExpr()) {
        return type.constArgExpr &&
               exprReferencesSymbolicConstParam(*type.constArgExpr, symbolicConsts);
    }
    if (type.isArray()) {
        if (type.arrayLengthExpr &&
            exprReferencesSymbolicConstParam(*type.arrayLengthExpr, symbolicConsts)) {
            return true;
        }
        return containsSymbolicParams(type.arrayElement(), symbolicTypes, symbolicConsts);
    }
    for (const auto& arg : type.typeArgs) {
        if (containsSymbolicParams(arg, symbolicTypes, symbolicConsts)) return true;
    }
    return false;
}

std::string canonicalContractName(const std::string& name,
                                  const std::unordered_map<std::string, std::string>& alpha) {
    const auto it = alpha.find(name);
    return it == alpha.end() ? name : it->second;
}

bool contractExprEqual(const Expr* a, const Expr* b,
                       const std::unordered_map<std::string, std::string>& aAlpha,
                       const std::unordered_map<std::string, std::string>& bAlpha);

bool contractTypeEqual(const Type& a, const Type& b,
                       const std::unordered_map<std::string, std::string>& aAlpha,
                       const std::unordered_map<std::string, std::string>& bAlpha) {
    const auto directParamName = [](const Type& type,
                                    const std::unordered_map<std::string, std::string>& alpha,
                                    std::string& name) {
        if (type.isConstParam()) {
            name = type.name;
            return true;
        }
        if (type.isConstExpr() && type.constArgExpr &&
            type.constArgExpr->kind == Expr::Kind::Var &&
            alpha.contains(type.constArgExpr->name)) {
            name = type.constArgExpr->name;
            return true;
        }
        return false;
    };
    std::string aDirect;
    std::string bDirect;
    const bool aIsDirect = directParamName(a, aAlpha, aDirect);
    const bool bIsDirect = directParamName(b, bAlpha, bDirect);
    if (aIsDirect && bIsDirect) {
        return canonicalContractName(aDirect, aAlpha) ==
               canonicalContractName(bDirect, bAlpha);
    }
    if (a.kind != b.kind) return false;
    switch (a.kind) {
        case Type::Kind::TypeParam:
        case Type::Kind::ConstParam:
            return canonicalContractName(a.name, aAlpha) ==
                   canonicalContractName(b.name, bAlpha);
        case Type::Kind::ConstInt:
            return a.constValue == b.constValue;
        case Type::Kind::ConstExpr:
            if (!a.constArgExpr || !b.constArgExpr) return !a.constArgExpr && !b.constArgExpr;
            return contractExprEqual(a.constArgExpr.get(), b.constArgExpr.get(), aAlpha, bAlpha);
        case Type::Kind::Array:
            if (a.typeArgs.size() != b.typeArgs.size()) return false;
            for (std::size_t i = 0; i < a.typeArgs.size(); ++i) {
                if (!contractTypeEqual(a.typeArgs[i], b.typeArgs[i], aAlpha, bAlpha)) return false;
            }
            if (a.arrayLengthExpr || b.arrayLengthExpr) {
                if (!a.arrayLengthExpr || !b.arrayLengthExpr) return false;
                return contractExprEqual(a.arrayLengthExpr.get(), b.arrayLengthExpr.get(), aAlpha,
                                         bAlpha);
            }
            return a.arrayLength == b.arrayLength;
        case Type::Kind::Struct:
            if (a.structId >= 0 || b.structId >= 0) {
                if (a.structId != b.structId) return false;
            } else if (a.name != b.name) {
                return false;
            }
            break;
        case Type::Kind::Enum:
        case Type::Kind::PayloadEnum:
            if (a.enumId >= 0 || b.enumId >= 0) {
                if (a.enumId != b.enumId) return false;
            } else if (a.name != b.name) {
                return false;
            }
            break;
        case Type::Kind::Delegate:
            if (a.delegateId != b.delegateId || a.name != b.name) return false;
            break;
        default:
            break;
    }
    if (a.typeArgs.size() != b.typeArgs.size()) return false;
    for (std::size_t i = 0; i < a.typeArgs.size(); ++i) {
        if (!contractTypeEqual(a.typeArgs[i], b.typeArgs[i], aAlpha, bAlpha)) return false;
    }
    return true;
}

bool contractExprEqual(const Expr* a, const Expr* b,
                       const std::unordered_map<std::string, std::string>& aAlpha,
                       const std::unordered_map<std::string, std::string>& bAlpha) {
    if (!a || !b) return a == b;
    if (a->kind != b->kind) return false;
    switch (a->kind) {
        case Expr::Kind::Var:
            return canonicalContractName(a->name, aAlpha) ==
                   canonicalContractName(b->name, bAlpha);
        case Expr::Kind::Member:
            return a->name == b->name &&
                   contractExprEqual(a->a.get(), b->a.get(), aAlpha, bAlpha);
        case Expr::Kind::IntLit:
            return a->intValue == b->intValue && a->intOverflow == b->intOverflow;
        case Expr::Kind::BoolLit:
            return a->boolValue == b->boolValue;
        case Expr::Kind::FloatLit:
        case Expr::Kind::StringLit:
            return a->name == b->name;
        case Expr::Kind::Unary:
            return a->op == b->op &&
                   contractExprEqual(a->a.get(), b->a.get(), aAlpha, bAlpha);
        case Expr::Kind::Binary:
            return a->op == b->op &&
                   contractExprEqual(a->a.get(), b->a.get(), aAlpha, bAlpha) &&
                   contractExprEqual(a->b.get(), b->b.get(), aAlpha, bAlpha);
        case Expr::Kind::Ternary:
            return contractExprEqual(a->a.get(), b->a.get(), aAlpha, bAlpha) &&
                   contractExprEqual(a->b.get(), b->b.get(), aAlpha, bAlpha) &&
                   contractExprEqual(a->c.get(), b->c.get(), aAlpha, bAlpha);
        case Expr::Kind::Cast:
            return contractTypeEqual(a->castType, b->castType, aAlpha, bAlpha) &&
                   contractExprEqual(a->a.get(), b->a.get(), aAlpha, bAlpha);
        default:
            return false;
    }
}

enum class ContractUnifyResult { Match, Mismatch, NonInvertible };

void collectExprConstParamNames(const Expr& expr,
                                const std::unordered_set<std::string>& constParams,
                                std::vector<std::string>& out) {
    if (expr.kind == Expr::Kind::Var && constParams.contains(expr.name) &&
        std::find(out.begin(), out.end(), expr.name) == out.end()) {
        out.push_back(expr.name);
    }
    if (expr.a) collectExprConstParamNames(*expr.a, constParams, out);
    if (expr.b) collectExprConstParamNames(*expr.b, constParams, out);
    if (expr.c) collectExprConstParamNames(*expr.c, constParams, out);
    if (expr.arrayCountExpr) collectExprConstParamNames(*expr.arrayCountExpr, constParams, out);
    for (const auto& arg : expr.args) {
        if (arg) collectExprConstParamNames(*arg, constParams, out);
    }
    for (const auto& arm : expr.matchArms) {
        if (arm.guard) collectExprConstParamNames(*arm.guard, constParams, out);
        if (arm.body) collectExprConstParamNames(*arm.body, constParams, out);
    }
}

bool directConstParamVar(const Expr* expr,
                         const std::unordered_set<std::string>& constParams,
                         std::string& name) {
    if (expr && expr->kind == Expr::Kind::Var && constParams.contains(expr->name)) {
        name = expr->name;
        return true;
    }
    return false;
}

bool bindContractConst(const std::string& name, std::int64_t value,
                       std::unordered_map<std::string, Type>& bindings) {
    const Type arg = Type::constInt(value);
    const auto it = bindings.find(name);
    if (it == bindings.end()) {
        bindings[name] = arg;
        return true;
    }
    return it->second.isConstInt() && it->second.constValue == value;
}

ContractUnifyResult unifyContractType(
    const Type& iface, const Type& impl,
    const std::unordered_set<std::string>& ifaceTypeParams,
    const std::unordered_set<std::string>& ifaceConstParams,
    std::unordered_map<std::string, Type>& bindings,
    std::vector<std::string>& nonInvertible, const Program& program) {
    if (iface.isTypeParam() && ifaceTypeParams.contains(iface.name)) {
        const auto it = bindings.find(iface.name);
        if (it == bindings.end()) {
            bindings[iface.name] = impl;
            return ContractUnifyResult::Match;
        }
        return it->second == impl ? ContractUnifyResult::Match
                                  : ContractUnifyResult::Mismatch;
    }
    if (iface.isConstParam() && ifaceConstParams.contains(iface.name)) {
        if (!impl.isConstInt()) return ContractUnifyResult::Mismatch;
        return bindContractConst(iface.name, impl.constValue, bindings)
                   ? ContractUnifyResult::Match
                   : ContractUnifyResult::Mismatch;
    }
    if (iface.isConstExpr()) {
        if (!impl.isConstInt()) return ContractUnifyResult::Mismatch;
        std::string directName;
        if (directConstParamVar(iface.constArgExpr.get(), ifaceConstParams, directName)) {
            return bindContractConst(directName, impl.constValue, bindings)
                       ? ContractUnifyResult::Match
                       : ContractUnifyResult::Mismatch;
        }
        std::vector<std::string> refs;
        if (iface.constArgExpr) {
            collectExprConstParamNames(*iface.constArgExpr, ifaceConstParams, refs);
        }
        if (!refs.empty()) {
            for (const auto& ref : refs) {
                if (std::find(nonInvertible.begin(), nonInvertible.end(), ref) ==
                    nonInvertible.end()) {
                    nonInvertible.push_back(ref);
                }
            }
            return ContractUnifyResult::NonInvertible;
        }
        return ContractUnifyResult::Mismatch;
    }
    if (iface.isArray()) {
        if (!impl.isArray()) return ContractUnifyResult::Mismatch;
        if (iface.arrayLengthExpr) {
            if (impl.arrayLengthExpr) return ContractUnifyResult::Mismatch;
            std::string directName;
            if (directConstParamVar(iface.arrayLengthExpr.get(), ifaceConstParams, directName)) {
                if (impl.arrayLength == 0) return ContractUnifyResult::Mismatch;
                if (!bindContractConst(directName, static_cast<std::int64_t>(impl.arrayLength),
                                       bindings)) {
                    return ContractUnifyResult::Mismatch;
                }
            } else {
                std::vector<std::string> refs;
                collectExprConstParamNames(*iface.arrayLengthExpr, ifaceConstParams, refs);
                if (!refs.empty()) {
                    for (const auto& ref : refs) {
                        if (std::find(nonInvertible.begin(), nonInvertible.end(), ref) ==
                            nonInvertible.end()) {
                            nonInvertible.push_back(ref);
                        }
                    }
                    return ContractUnifyResult::NonInvertible;
                }
                return ContractUnifyResult::Mismatch;
            }
        } else {
            if (impl.arrayLengthExpr) return ContractUnifyResult::Mismatch;
            if (iface.arrayLength != impl.arrayLength) return ContractUnifyResult::Mismatch;
        }
        return unifyContractType(iface.arrayElement(), impl.arrayElement(), ifaceTypeParams,
                                 ifaceConstParams, bindings, nonInvertible, program);
    }
    if (iface.kind == Type::Kind::Delegate && iface.delegateId < 0 && !iface.name.empty()) {
        const std::string ifaceTemplate = genericDelegateTemplateName(iface, program);
        const std::string implTemplate = genericDelegateTemplateName(impl, program);
        const std::vector<Type>* implArgs = genericDelegateArgs(impl, program);
        if (ifaceTemplate.empty() || implTemplate.empty() || implTemplate != ifaceTemplate ||
            !implArgs || implArgs->size() != iface.typeArgs.size()) {
            return ContractUnifyResult::Mismatch;
        }
        for (std::size_t i = 0; i < iface.typeArgs.size(); ++i) {
            const ContractUnifyResult result =
                unifyContractType(iface.typeArgs[i], (*implArgs)[i], ifaceTypeParams,
                                  ifaceConstParams, bindings, nonInvertible, program);
            if (result != ContractUnifyResult::Match) return result;
        }
        return ContractUnifyResult::Match;
    }
    if (iface.kind == Type::Kind::Struct && iface.structId < 0 && !iface.name.empty() &&
        !iface.typeArgs.empty()) {
        std::string implKey;
        const std::vector<Type>* implArgs = nullptr;
        if (impl.kind == Type::Kind::Struct && impl.structId >= 0 &&
            static_cast<std::size_t>(impl.structId) < program.structs.size()) {
            const StructDef& def = *program.structs[static_cast<std::size_t>(impl.structId)];
            implKey = def.namespaceName.empty() ? def.name : def.namespaceName + "." + def.name;
            implArgs = &def.typeArgs;
        } else if (impl.isEnum() && impl.enumId >= 0 &&
                   static_cast<std::size_t>(impl.enumId) < program.enums.size()) {
            const EnumDef& def = *program.enums[static_cast<std::size_t>(impl.enumId)];
            implKey = def.namespaceName.empty() ? def.name : def.namespaceName + "." + def.name;
            implArgs = &def.typeArgs;
        } else if (impl.kind == Type::Kind::Struct && impl.structId < 0 && !impl.name.empty()) {
            implKey = impl.name;
            implArgs = &impl.typeArgs;
        }
        if (implKey.empty() || implKey != iface.name || !implArgs ||
            implArgs->size() != iface.typeArgs.size()) {
            return ContractUnifyResult::Mismatch;
        }
        for (std::size_t i = 0; i < iface.typeArgs.size(); ++i) {
            const ContractUnifyResult result =
                unifyContractType(iface.typeArgs[i], (*implArgs)[i], ifaceTypeParams,
                                  ifaceConstParams, bindings, nonInvertible, program);
            if (result != ContractUnifyResult::Match) return result;
        }
        return ContractUnifyResult::Match;
    }
    if (iface.kind != impl.kind) return ContractUnifyResult::Mismatch;
    if (iface.kind == Type::Kind::Struct && iface.structId >= 0) {
        if (iface.structId != impl.structId) return ContractUnifyResult::Mismatch;
    } else if (iface.isEnum() && iface.enumId >= 0) {
        if (iface.enumId != impl.enumId) return ContractUnifyResult::Mismatch;
    } else if (iface.isConstInt()) {
        return iface.constValue == impl.constValue ? ContractUnifyResult::Match
                                                   : ContractUnifyResult::Mismatch;
    } else if (iface.kind == Type::Kind::Delegate && iface.delegateId >= 0) {
        if (iface.delegateId != impl.delegateId) return ContractUnifyResult::Mismatch;
    } else if (iface.name != impl.name) {
        return ContractUnifyResult::Mismatch;
    }
    if (iface.typeArgs.size() != impl.typeArgs.size()) return ContractUnifyResult::Mismatch;
    for (std::size_t i = 0; i < iface.typeArgs.size(); ++i) {
        const ContractUnifyResult result =
            unifyContractType(iface.typeArgs[i], impl.typeArgs[i], ifaceTypeParams,
                              ifaceConstParams, bindings, nonInvertible, program);
        if (result != ContractUnifyResult::Match) return result;
    }
    return ContractUnifyResult::Match;
}

std::string canonicalOwnParamName(std::size_t index) {
    return "$m" + std::to_string(index);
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

bool exprChainHasExplicitTypeArgs(const Expr* expr) {
    const Expr* cur = expr;
    while (cur) {
        if (cur->hasExplicitTypeArgs) return true;
        if (cur->kind == Expr::Kind::Member || cur->kind == Expr::Kind::MethodCall) {
            cur = cur->a.get();
        } else {
            break;
        }
    }
    return false;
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
        case TokenKind::PlusEq: return "+=";
        case TokenKind::MinusEq: return "-=";
        case TokenKind::StarEq: return "*=";
        case TokenKind::SlashEq: return "/=";
        case TokenKind::PercentEq: return "%=";
        case TokenKind::AmpEq: return "&=";
        case TokenKind::PipeEq: return "|=";
        case TokenKind::CaretEq: return "^=";
        case TokenKind::LtLtEq: return "<<=";
        case TokenKind::GtGtEq: return ">>=";
        case TokenKind::Bang: return "!";
        case TokenKind::As: return "as";
        default: return "?";
    }
}

using ProvenanceContext = std::unordered_map<std::string, BoundProvenance>;

bool provenanceHasInfo(const BoundProvenance& provenance) {
    if (provenance.hasOrigin || !provenance.interfaces.empty()) return true;
    for (const auto& child : provenance.typeArgs) {
        if (provenanceHasInfo(child)) return true;
    }
    return false;
}

void mergeProvenance(BoundProvenance& into, const BoundProvenance& add) {
    if (add.hasOrigin || !add.interfaces.empty()) into.hasOrigin = true;
    for (const int id : add.interfaces) {
        if (std::find(into.interfaces.begin(), into.interfaces.end(), id) == into.interfaces.end()) {
            into.interfaces.push_back(id);
        }
    }
    if (add.typeArgs.size() > into.typeArgs.size()) into.typeArgs.resize(add.typeArgs.size());
    for (std::size_t i = 0; i < add.typeArgs.size(); ++i) {
        mergeProvenance(into.typeArgs[i], add.typeArgs[i]);
    }
}

BoundProvenance directProvenanceFromBounds(const std::vector<TypeBound>& bounds) {
    BoundProvenance origin;
    for (const auto& bound : bounds) {
        if (bound.interfaceId < 0) continue;
        if (std::find(origin.interfaces.begin(), origin.interfaces.end(), bound.interfaceId) ==
            origin.interfaces.end()) {
            origin.interfaces.push_back(bound.interfaceId);
        }
    }
    if (!origin.interfaces.empty()) origin.hasOrigin = true;
    return origin;
}

ProvenanceContext templateProvenanceContext(const std::vector<TypeParam>& params,
                                             const BoundProvenance* receiver) {
    ProvenanceContext context;
    for (std::size_t i = 0; i < params.size(); ++i) {
        if (params[i].isConst) continue;
        BoundProvenance origin = directProvenanceFromBounds(params[i].bounds);
        if (receiver && i < receiver->typeArgs.size()) {
            mergeProvenance(origin, receiver->typeArgs[i]);
        }
        context[params[i].name] = std::move(origin);
    }
    return context;
}

BoundProvenance provenanceForTemplateType(const Type& type, const ProvenanceContext& context) {
    if (type.isConstParam() || type.isConstInt() || type.isConstExpr()) return BoundProvenance{};
    if (type.isTypeParam()) {
        const auto it = context.find(type.name);
        if (it == context.end()) return BoundProvenance{};
        return it->second;
    }
    BoundProvenance provenance;
    if (type.typeArgs.empty()) return provenance;
    provenance.typeArgs.resize(type.typeArgs.size());
    bool any = false;
    for (std::size_t i = 0; i < type.typeArgs.size(); ++i) {
        provenance.typeArgs[i] = provenanceForTemplateType(type.typeArgs[i], context);
        if (provenanceHasInfo(provenance.typeArgs[i])) any = true;
    }
    if (!any) provenance.typeArgs.clear();
    return provenance;
}

void collectPatternProvenance(const Type& pattern, const BoundProvenance& value,
                              ProvenanceContext& context) {
    if (pattern.isTypeParam()) {
        mergeProvenance(context[pattern.name], value);
        return;
    }
    for (std::size_t i = 0; i < pattern.typeArgs.size() && i < value.typeArgs.size(); ++i) {
        collectPatternProvenance(pattern.typeArgs[i], value.typeArgs[i], context);
    }
}

BoundProvenance constructedProvenance(const std::vector<TypeParam>& params,
                                      const std::vector<Type>& patterns,
                                      const std::vector<std::unique_ptr<Expr>>& args) {
    ProvenanceContext context;
    for (std::size_t i = 0; i < patterns.size() && i < args.size(); ++i) {
        if (!args[i]) continue;
        collectPatternProvenance(patterns[i], args[i]->provenance, context);
    }
    BoundProvenance out;
    out.typeArgs.resize(params.size());
    bool any = false;
    for (std::size_t i = 0; i < params.size(); ++i) {
        if (params[i].isConst) continue;
        const auto it = context.find(params[i].name);
        if (it != context.end()) {
            out.typeArgs[i] = it->second;
            if (provenanceHasInfo(out.typeArgs[i])) any = true;
        }
    }
    if (!any) out.typeArgs.clear();
    return out;
}

bool irrefutablePattern(const Pattern& pattern) {
    switch (pattern.kind) {
        case Pattern::Kind::Binding:
        case Pattern::Kind::Wildcard:
            return true;
        case Pattern::Kind::Struct:
            return std::all_of(pattern.fields.begin(), pattern.fields.end(),
                               [](const auto& field) { return irrefutablePattern(*field.pattern); });
        case Pattern::Kind::Or:
            return std::any_of(pattern.alternatives.begin(), pattern.alternatives.end(),
                               [](const auto& alt) { return irrefutablePattern(*alt); });
        case Pattern::Kind::Path:
        case Pattern::Kind::Literal:
            return false;
    }
    return false;
}

struct ViewRootChainInfo {
    bool member = false;
    bool containsIndex = false;
    const Expr* rootVar = nullptr;
};

ViewRootChainInfo viewRootChain(const Expr& expr) {
    ViewRootChainInfo info;
    const Expr* current = &expr;
    while (current && (current->kind == Expr::Kind::Member ||
                       current->kind == Expr::Kind::Index)) {
        if (current->kind == Expr::Kind::Member) {
            info.member = true;
        } else {
            info.containsIndex = true;
        }
        current = current->a.get();
    }
    if (current && current->kind == Expr::Kind::Var) info.rootVar = current;
    return info;
}

}

Sema::Sema(Program& program, Diagnostics& diagnostics, bool shared)
    : program_(program), diags_(diagnostics), shared_(shared) {}

void Sema::reportError(SourceLoc loc, std::string code, std::string message) {
    if (!instantiationContext_.empty()) {
        message += " (in generic instantiation '" + instantiationContext_ + "')";
    }
    diags_.error(loc, std::move(code), std::move(message));
}

Type Sema::concreteStructType(int structId) const {
    if (structId < 0 || static_cast<std::size_t>(structId) >= program_.structs.size()) {
        return Type::Error;
    }
    const StructDef& def = *program_.structs[static_cast<std::size_t>(structId)];
    Type type = Type::structType(structId, def.name);
    type.typeArgs = def.typeArgs;
    type.hasExplicitTypeArgs = false;
    return type;
}

Type Sema::enumTypeFor(int enumId) const {
    if (enumId < 0 || static_cast<std::size_t>(enumId) >= program_.enums.size()) return Type::Error;
    const EnumDef& def = *program_.enums[static_cast<std::size_t>(enumId)];
    Type type = def.hasPayload ? Type::payloadEnumType(enumId, def.name)
                               : Type::enumType(enumId, def.name);
    type.typeArgs = def.typeArgs;
    type.hasExplicitTypeArgs = false;
    return type;
}

bool Sema::isValidTypeArgument(const Type& type) const {
    if (type.isArray()) return isValidTypeArgument(type.arrayElement());
    if (type == Type::Error || type == Type::Void || program_.isMove(type) ||
        type.isTypeParam() || type.isConstParam() || type.isConstInt() || type.isConstExpr()) {
        return false;
    }
    if (isNumeric(type) || type == Type::Bool || type == Type::Str) return true;
    if (type.kind == Type::Kind::Struct && type.structId >= 0 &&
        static_cast<std::size_t>(type.structId) < program_.structs.size()) {
        return true;
    }
    if (type.isEnum() && type.enumId >= 0 &&
        static_cast<std::size_t>(type.enumId) < program_.enums.size()) {
        return true;
    }
    return false;
}

bool Sema::resolveConcreteTypeArgs(const std::vector<Type>& rawArgs,
                                   const std::vector<TypeParam>& params,
                                   const std::string& targetName, const std::string& targetKind,
                                   const std::string& namespaceName,
                                   const std::vector<UsingDecl>& usings, SourceLoc loc,
                                   std::vector<Type>& resolved, bool allowLocalConstants) {
    resolved.clear();
    resolved.reserve(rawArgs.size());
    bool ok = true;
    if (rawArgs.size() != params.size()) return false;
    for (std::size_t i = 0; i < rawArgs.size(); ++i) {
        const Type& raw = rawArgs[i];
        const TypeParam& param = params[i];
        if (param.isConst) {
            std::int64_t value = 0;
            bool valid = true;
            if (raw.isConstInt()) {
                value = raw.constValue;
            } else if (raw.isConstParam()) {
                if (symbolicConstParams_ && symbolicConstParams_->contains(raw.name)) {
                    resolved.push_back(raw);
                    continue;
                }
                reportError(loc, "E0901", "const parameter '" + raw.name +
                                              "' cannot be resolved in this context");
                valid = false;
            } else if (raw.isConstExpr()) {
                if (raw.constArgExpr && raw.constArgExpr->kind == Expr::Kind::Var &&
                    symbolicConstParams_ &&
                    symbolicConstParams_->contains(raw.constArgExpr->name)) {
                    resolved.push_back(Type::constParam(raw.constArgExpr->name));
                    continue;
                }
                if (raw.constArgExpr &&
                    exprReferencesSymbolicConstParam(*raw.constArgExpr, symbolicConstParams_)) {
                    Type preserved = raw;
                    preserved.constArgHasConstParam = true;
                    resolved.push_back(std::move(preserved));
                    continue;
                }
                ConstValue cv;
                const auto localConstants =
                    allowLocalConstants ? visibleLocalConstants()
                                        : std::unordered_map<std::string, ConstValue>{};
                const auto* visibleLocals = allowLocalConstants ? &localConstants : nullptr;
                if (!constEval_ || !raw.constArgExpr ||
                    !constEval_->evaluateConstant(*raw.constArgExpr, Type::I32, namespaceName,
                                                  usings, cv, visibleLocals)) {
                    reportError(loc, "E0901", "const generic argument expression for '" +
                                                  param.name + "' of " + targetKind + " '" +
                                                  targetName +
                                                  "' must be an i32 constant expression");
                    valid = false;
                } else {
                    value = static_cast<std::int32_t>(static_cast<std::uint32_t>(cv.bits));
                }
            } else if (raw.kind == Type::Kind::Struct && raw.structId < 0 &&
                       raw.typeArgs.empty() && !raw.hasExplicitTypeArgs && !raw.name.empty()) {
                if (symbolicConstParams_ && symbolicConstParams_->contains(raw.name)) {
                    resolved.push_back(Type::constParam(raw.name));
                    continue;
                }
                bool localHandled = false;
                if (allowLocalConstants && raw.name.find('.') == std::string::npos) {
                    if (const LocalInfo* local = findLocal(raw.name)) {
                        localHandled = true;
                        if (local->kind == LocalKind::Const) {
                            if (local->type == Type::I32) {
                                value = static_cast<std::int32_t>(
                                    static_cast<std::uint32_t>(local->constantValue.bits));
                            } else {
                                reportError(loc, "E0901", "const generic argument '" + raw.name +
                                                              "' for " + targetKind + " '" +
                                                              targetName + "' must have type 'i32'");
                                valid = false;
                            }
                        } else {
                            reportError(loc, "E0901", "const generic argument '" + raw.name +
                                                          "' for " + targetKind + " '" + targetName +
                                                          "' cannot use nonconstant local binding '" +
                                                          raw.name + "'");
                            valid = false;
                        }
                    }
                }
                if (localHandled) {
                    // Local bindings shadow global constants of the same simple name.
                } else {
                    const ConstLookup found =
                        constEval_ ? constEval_->lookup(raw.name, namespaceName, usings)
                                   : ConstLookup{};
                    if (found.status == ConstLookup::Status::Found && found.index >= 0) {
                        const ConstValue& cv = constEval_->value(found.index);
                        if (cv.type == Type::I32) {
                            value = static_cast<std::int32_t>(static_cast<std::uint32_t>(cv.bits));
                        } else {
                            reportError(loc, "E0901", "const generic argument '" + raw.name +
                                                          "' for " + targetKind + " '" + targetName +
                                                          "' must have type 'i32'");
                            valid = false;
                        }
                    } else {
                        reportError(loc, "E0901", "const generic argument '" + raw.name +
                                                      "' for " + targetKind + " '" + targetName +
                                                      "' must be an accessible i32 constant");
                        valid = false;
                    }
                }
            } else {
                reportError(loc, "E0901", "const parameter '" + param.name + "' of " +
                                              targetKind + " '" + targetName +
                                              "' requires an i32 constant argument");
                valid = false;
            }
            if (valid && (value < static_cast<std::int64_t>(std::numeric_limits<std::int32_t>::min()) ||
                          value > static_cast<std::int64_t>(std::numeric_limits<std::int32_t>::max()))) {
                reportError(loc, "E0901", "const generic argument for '" + param.name +
                                              "' is out of range for 'i32'");
                valid = false;
            }
            if (!valid) ok = false;
            resolved.push_back(valid ? Type::constInt(value) : Type::Error);
            continue;
        }
        if (raw.isConstInt() || raw.isConstParam() || raw.isConstExpr()) {
            reportError(loc, "E0901", "const argument cannot be used for type parameter '" +
                                          param.name + "' of " + targetKind + " '" + targetName + "'");
            ok = false;
            resolved.push_back(Type::Error);
            continue;
        }
        Type arg = resolveType(raw, namespaceName, usings, loc, true, allowLocalConstants);
        if (arg == Type::Error) {
            ok = false;
            resolved.push_back(Type::Error);
            continue;
        }
        if (containsSymbolicParams(arg, symbolicTypeParams_, symbolicConstParams_)) {
            resolved.push_back(std::move(arg));
            continue;
        }
        if (!isValidTypeArgument(arg)) {
            if (arg.kind == Type::Kind::Delegate) {
                reportError(loc, "E0704", "delegate type '" + typeName(arg) +
                                              "' is not allowed as a generic type argument");
            }
            reportError(loc, "E0503", "invalid type argument '" + typeName(arg) + "' for " +
                                          targetKind + " '" + targetName + "'");
            ok = false;
            resolved.push_back(Type::Error);
            continue;
        }
        if (arrayLeaf(arg).kind == Type::Kind::Struct && valueSize(arg) == 0) {
            pendingCopyArgs_.emplace_back(arg, loc);
        }
        resolved.push_back(std::move(arg));
    }
    return ok;
}

Sema::InterfaceLookup Sema::lookupInterface(const std::string& name,
                                           const std::string& namespaceName,
                                           const std::vector<UsingDecl>& usings) const {
    InterfaceLookup result;
    const std::string resolvedName =
        name.find('.') != std::string::npos ? rewriteUsingAlias(name, usings) : name;
    int foundId = -1;
    std::string foundKey;
    bool privateFound = false;
    auto consider = [&](const std::string& key) {
        const auto it = interfaces_.find(key);
        if (it == interfaces_.end()) return;
        const InterfaceDef& def = *program_.interfaces[static_cast<std::size_t>(it->second)];
        if (!def.isPublic && def.namespaceName != namespaceName) {
            privateFound = true;
            return;
        }
        if (foundId < 0) {
            foundId = it->second;
            foundKey = key;
        } else if (foundId != it->second) {
            result.status = InterfaceLookup::Status::Ambiguous;
        }
    };
    const auto hasOtherSymbol = [&](const std::string& key) {
        return structs_.contains(key) || enums_.contains(key) || delegates_.contains(key) ||
               structTemplateIndices_.contains(key) || enumTemplateIndices_.contains(key) ||
               functionTemplateIndices_.contains(key) || delegateTemplateIndices_.contains(key) ||
               functions_.contains(key) || isBuiltin(key);
    };
    if (resolvedName.find('.') != std::string::npos) {
        consider(resolvedName);
    } else {
        const std::string localKey = qualifyName(namespaceName, resolvedName);
        consider(localKey);
        if (foundId < 0 && !privateFound && result.status != InterfaceLookup::Status::Ambiguous &&
            !hasOtherSymbol(localKey) && !isUnqualifiedAlias(resolvedName, usings)) {
            for (const auto& key : simpleImportTargets(resolvedName, usings)) consider(key);
        }
    }
    if (result.status == InterfaceLookup::Status::Ambiguous) {
        result.interfaceId = -1;
        result.qualifiedName.clear();
        return result;
    }
    if (foundId >= 0) {
        result.status = InterfaceLookup::Status::Found;
        result.interfaceId = foundId;
        result.qualifiedName = foundKey;
        return result;
    }
    if (privateFound) {
        result.status = InterfaceLookup::Status::Private;
        result.qualifiedName = resolvedName.find('.') != std::string::npos
                                   ? resolvedName
                                   : qualifyName(namespaceName, resolvedName);
    }
    return result;
}

bool Sema::isNonInterfaceSymbol(const std::string& name, const std::string& namespaceName,
                                const std::vector<UsingDecl>& usings) const {
    const auto known = [&](const std::string& key) {
        return structs_.contains(key) || enums_.contains(key) || delegates_.contains(key) ||
               structTemplateIndices_.contains(key) || enumTemplateIndices_.contains(key) ||
               functionTemplateIndices_.contains(key) || delegateTemplateIndices_.contains(key) ||
               functions_.contains(key) || isBuiltin(key);
    };
    if (name.find('.') != std::string::npos) return known(rewriteUsingAlias(name, usings));
    if (known(qualifyName(namespaceName, name))) return true;
    for (const auto& key : simpleImportTargets(name, usings)) {
        if (known(key)) return true;
    }
    return false;
}

bool Sema::isKnownNamespaceName(const std::string& name) const {
    if (name.empty()) return false;
    if (program_.namespaceName == name) return true;
    const auto match = [&](const std::string& ns) { return ns == name; };
    for (const auto& up : program_.structs) {
        if (up && match(up->namespaceName)) return true;
    }
    for (const auto& up : program_.enums) {
        if (up && match(up->namespaceName)) return true;
    }
    for (const auto& up : program_.interfaces) {
        if (up && match(up->namespaceName)) return true;
    }
    for (const auto& up : program_.impls) {
        if (up && match(up->namespaceName)) return true;
    }
    for (const auto& up : program_.functions) {
        if (up && match(up->namespaceName)) return true;
    }
    for (const auto& up : program_.structTemplates) {
        if (up && match(up->namespaceName)) return true;
    }
    for (const auto& up : program_.enumTemplates) {
        if (up && match(up->namespaceName)) return true;
    }
    for (const auto& up : program_.functionTemplates) {
        if (up && match(up->namespaceName)) return true;
    }
    for (const auto& up : program_.delegateTemplates) {
        if (up && match(up->namespaceName)) return true;
    }
    for (const auto& up : program_.constants) {
        if (up && match(up->namespaceName)) return true;
    }
    for (const auto& up : program_.delegates) {
        if (up && match(up->namespaceName)) return true;
    }
    for (const auto& up : program_.operators) {
        if (up && match(up->namespaceName)) return true;
    }
    return false;
}

std::string Sema::interfaceQualifiedName(int interfaceId) const {
    if (interfaceId < 0 || static_cast<std::size_t>(interfaceId) >= program_.interfaces.size()) {
        return {};
    }
    const InterfaceDef& def = *program_.interfaces[static_cast<std::size_t>(interfaceId)];
    return qualifyName(def.namespaceName, def.name);
}

bool Sema::isInterfaceAccessible(const InterfaceDef& def, const std::string& namespaceName) const {
    return def.isPublic || def.namespaceName == namespaceName;
}

bool Sema::isInterfaceInScope(const InterfaceDef& def, const Function& caller) const {
    if (caller.namespaceName == def.namespaceName) return true;
    const std::string key = qualifyName(def.namespaceName, def.name);
    for (const auto& u : caller.usings) {
        if (u.kind == UsingKind::Namespace && u.target == def.namespaceName) return true;
        if (u.kind == UsingKind::Selective && u.target == key) return true;
    }
    return false;
}

bool Sema::isNominalType(const Type& type) const {
    if (type == Type::Error) return false;
    if (type.kind == Type::Kind::Struct && type.structId >= 0 &&
        static_cast<std::size_t>(type.structId) < program_.structs.size()) {
        return true;
    }
    if (type.isEnum() && type.enumId >= 0 &&
        static_cast<std::size_t>(type.enumId) < program_.enums.size()) {
        return true;
    }
    return false;
}

bool Sema::isTargetTypeAccessible(const Type& type, const std::string& namespaceName) const {
    if (type.kind == Type::Kind::Struct && type.structId >= 0 &&
        static_cast<std::size_t>(type.structId) < program_.structs.size()) {
        const StructDef& def = *program_.structs[static_cast<std::size_t>(type.structId)];
        return def.isPublic || def.namespaceName == namespaceName;
    }
    if (type.isEnum() && type.enumId >= 0 &&
        static_cast<std::size_t>(type.enumId) < program_.enums.size()) {
        const EnumDef& def = *program_.enums[static_cast<std::size_t>(type.enumId)];
        return def.isPublic || def.namespaceName == namespaceName;
    }
    return false;
}

const Expr* Sema::placeRoot(const Expr* expr) {
    while (expr && (expr->kind == Expr::Kind::Member || expr->kind == Expr::Kind::Index)) {
        expr = expr->a.get();
    }
    return expr && expr->kind == Expr::Kind::Var ? expr : nullptr;
}

bool Sema::exprRootedAtThis(const Expr* expr) const {
    const Expr* root = placeRoot(expr);
    return root && root->name == "this";
}

std::string Sema::implCanonicalKey(int interfaceId, const Type& self) const {
    return std::to_string(interfaceId) + "#" + encodeConcreteTypeMangle(self, program_);
}

const Sema::ImplInfo* Sema::findImpl(int interfaceId, const Type& self) const {
    const std::string key = implCanonicalKey(interfaceId, self);
    const auto it = implByKey_.find(key);
    if (it == implByKey_.end()) return nullptr;
    if (it->second < 0 || static_cast<std::size_t>(it->second) >= implInfos_.size()) return nullptr;
    const ImplInfo& info = implInfos_[static_cast<std::size_t>(it->second)];
    if (!info.registered) return nullptr;
    return &info;
}

void Sema::registerInterfaces() {
    interfaceInfos_.assign(program_.interfaces.size(), InterfaceInfo{});
    for (std::size_t i = 0; i < program_.interfaces.size(); ++i) {
        InterfaceDef& def = *program_.interfaces[i];
        def.id = static_cast<int>(i);
        def.resolvedName = qualifyName(def.namespaceName, def.name);
        InterfaceInfo& info = interfaceInfos_[i];
        const std::string& key = def.resolvedName;
        if (interfaces_.contains(key) || structs_.contains(key) || enums_.contains(key) ||
            functions_.contains(key) || isBuiltin(key)) {
            reportError(def.loc, "E0224",
                        "interface '" + key + "' conflicts with an existing type, function, or builtin");
            info.invalid = true;
            continue;
        }
        interfaces_.emplace(key, static_cast<int>(i));
        info.registered = true;
    }
}

bool Sema::resolveInterfaceConstraint(TypeBound& bound, const std::string& namespaceName,
                                      const std::vector<UsingDecl>& usings,
                                      const std::string& context) {
    if (bound.type == Type::Error) return false;
    const std::string name = !bound.type.name.empty() ? bound.type.name : bound.rawName;
    if (isUnqualifiedAlias(name, usings)) {
        reportError(bound.loc, "E0474",
                    "namespace alias '" + name + "' cannot be used as an unqualified interface name");
        return false;
    }
    if (name.empty() || bound.type == Type::Void || bound.type == Type::I32 ||
        bound.type == Type::I64 || bound.type == Type::U32 || bound.type == Type::U64 ||
        bound.type == Type::F32 || bound.type == Type::F64 || bound.type == Type::Bool ||
        bound.type == Type::Str || bound.type == Type::Buffer || bound.type.isTypeParam()) {
        reportError(bound.loc, "E0226",
                    "'" + (name.empty() ? typeName(bound.type) : name) +
                        "' is not an interface in " + context);
        return false;
    }
    const InterfaceLookup found = lookupInterface(name, namespaceName, usings);
    if (found.status == InterfaceLookup::Status::Ambiguous) {
        reportError(bound.loc, "E0225", "ambiguous interface '" + name + "' in " + context);
        return false;
    }
    if (found.status == InterfaceLookup::Status::Private) {
        reportError(bound.loc, "E0404", "interface '" + name + "' is private");
        return false;
    }
    if (found.status == InterfaceLookup::Status::NotFound) {
        if (isNonInterfaceSymbol(name, namespaceName, usings)) {
            reportError(bound.loc, "E0226", "'" + name + "' is not an interface in " + context);
        } else {
            reportError(bound.loc, "E0225", "unknown interface '" + name + "' in " + context);
        }
        return false;
    }
    if (bound.type.hasTypeArgs()) {
        reportError(bound.loc, "E0226",
                    "interface '" + name + "' does not take type arguments in " + context);
        return false;
    }
    bound.interfaceId = found.interfaceId;
    bound.resolvedName = found.qualifiedName;
    return true;
}

void Sema::resolveInterfaces() {
    for (std::size_t i = 0; i < program_.interfaces.size(); ++i) {
        InterfaceDef& def = *program_.interfaces[i];
        InterfaceInfo& info = interfaceInfos_[i];
        if (!info.registered) {
            info.invalid = true;
            continue;
        }
        if (!def.typeParams.empty()) {
            reportError(def.loc, "E0234",
                        "generic interface '" + def.name + "' is not supported in this milestone");
            info.invalid = true;
            continue;
        }
        std::unordered_set<int> seenSupertraits;
        for (auto& bound : def.supertraits) {
            if (!resolveInterfaceConstraint(bound, def.namespaceName, def.usings,
                                            "supertrait list of interface '" + def.name + "'")) {
                continue;
            }
            if (!seenSupertraits.insert(bound.interfaceId).second) {
                reportError(bound.loc, "E0226",
                            "duplicate supertrait '" + bound.resolvedName +
                                "' on interface '" + def.name + "'");
                continue;
            }
            info.supertraits.push_back(bound.interfaceId);
        }
        std::unordered_set<std::string> seenNames;
        for (std::size_t m = 0; m < def.methods.size(); ++m) {
            Function& method = *def.methods[m];
            method.isMethod = true;
            method.isExport = false;
            method.interfaceId = static_cast<int>(i);
            method.interfaceName = def.name;
            method.resolvedInterfaceName = def.resolvedName;
            method.ownerName = def.name;
            if (!seenNames.insert(method.name).second) {
                reportError(method.loc, "E0402",
                            "duplicate method '" + method.name + "' in interface '" + def.name + "'");
                continue;
            }
            if (!method.typeParams.empty()) {
                const bool paramsOk = validateMethodTypeParams(method, {}, "interface", def.name);
                if (!paramsOk) {
                    info.invalidMethods.insert(method.name);
                    continue;
                }
                resolveBoundsForParams(method.typeParams, def.namespaceName, def.usings,
                                       "method '" + method.name + "' of interface '" + def.name + "'");
            }
            if (method.params.empty() || method.params.front().name != "this" ||
                method.params.front().type != Type::typeParam("Self") ||
                method.params.front().mode != (method.mutatesReceiver ? Mode::Ref : Mode::In)) {
                reportError(method.loc, "E0408",
                            "interface method '" + method.name + "' has an invalid receiver");
                info.invalidMethods.insert(method.name);
                continue;
            }
            if (method.methodKind != MethodKind::InterfaceRequired &&
                method.methodKind != MethodKind::InterfaceDefault) {
                method.methodKind = method.body ? MethodKind::InterfaceDefault
                                                : MethodKind::InterfaceRequired;
            }
            std::unordered_set<std::string> symbolicTypes;
            std::unordered_set<std::string> symbolicConsts;
            for (const auto& param : method.typeParams) {
                if (param.isConst) symbolicConsts.insert(param.name);
                else symbolicTypes.insert(param.name);
            }
            const auto* savedSymbolicTypes = symbolicTypeParams_;
            const auto* savedSymbolicConsts = symbolicConstParams_;
            symbolicTypeParams_ = &symbolicTypes;
            symbolicConstParams_ = &symbolicConsts;
            method.returnType = resolveType(method.returnType, def.namespaceName, def.usings,
                                            method.loc, false, false);
            std::unordered_set<std::string> paramNames;
            paramNames.insert("this");
            for (std::size_t p = 1; p < method.params.size(); ++p) {
                Param& param = method.params[p];
                param.type = resolveType(param.type, def.namespaceName, def.usings, param.loc,
                                          false, false);
                if (param.type == Type::Void) {
                    reportError(param.loc, "E0305",
                                "parameter '" + param.name + "' cannot have type 'void'");
                }
                if (param.name == "this" || !paramNames.insert(param.name).second) {
                    reportError(param.loc, "E0304", "redefinition of '" + param.name + "'");
                }
            }
            symbolicTypeParams_ = savedSymbolicTypes;
            symbolicConstParams_ = savedSymbolicConsts;
            method.params.front().type = Type::typeParam("Self");
            method.params.front().mode = method.mutatesReceiver ? Mode::Ref : Mode::In;
            info.methods[method.name] = static_cast<int>(m);
            info.methodOrder.push_back(static_cast<int>(m));
        }
        info.resolved = true;
    }
    computeInterfaceClosures();
}

void Sema::computeInterfaceClosures() {
    const std::size_t count = program_.interfaces.size();
    std::vector<int> color(count, 0);
    std::vector<int> stack;
    std::function<void(int)> visit = [&](int u) {
        color[static_cast<std::size_t>(u)] = 1;
        stack.push_back(u);
        InterfaceInfo& info = interfaceInfos_[static_cast<std::size_t>(u)];
        for (const int v : info.supertraits) {
            if (v < 0 || static_cast<std::size_t>(v) >= count) continue;
            InterfaceInfo& child = interfaceInfos_[static_cast<std::size_t>(v)];
            if (!child.registered) continue;
            if (color[static_cast<std::size_t>(v)] == 0) {
                visit(v);
            } else if (color[static_cast<std::size_t>(v)] == 1) {
                const InterfaceDef& def = *program_.interfaces[static_cast<std::size_t>(u)];
                reportError(def.loc, "E0226",
                            "cyclic supertrait graph involving interface '" + def.name + "'");
                bool marking = false;
                for (const int node : stack) {
                    if (node == v) marking = true;
                    if (marking && node >= 0 && static_cast<std::size_t>(node) < count) {
                        interfaceInfos_[static_cast<std::size_t>(node)].cyclic = true;
                        interfaceInfos_[static_cast<std::size_t>(node)].invalid = true;
                    }
                }
                info.cyclic = true;
                info.invalid = true;
            }
        }
        stack.pop_back();
        color[static_cast<std::size_t>(u)] = 2;
    };
    for (std::size_t i = 0; i < count; ++i) {
        if (interfaceInfos_[i].registered && color[i] == 0) visit(static_cast<int>(i));
    }
    for (std::size_t i = 0; i < count; ++i) {
        InterfaceInfo& info = interfaceInfos_[i];
        info.closure.clear();
        if (!info.registered) continue;
        std::vector<char> seen(count, 0);
        std::function<void(int)> collect = [&](int u) {
            if (u < 0 || static_cast<std::size_t>(u) >= count || seen[static_cast<std::size_t>(u)]) {
                return;
            }
            seen[static_cast<std::size_t>(u)] = 1;
            info.closure.push_back(u);
            for (const int v : interfaceInfos_[static_cast<std::size_t>(u)].supertraits) {
                collect(v);
            }
        };
        collect(static_cast<int>(i));
    }
}

bool Sema::resolveBoundsForParams(std::vector<TypeParam>& params, const std::string& namespaceName,
                                  const std::vector<UsingDecl>& usings,
                                  const std::string& declName,
                                  const std::vector<TypeParam>* outerParams) {
    std::unordered_set<std::string> paramNames;
    for (const auto& param : params) paramNames.insert(param.name);
    if (outerParams) {
        for (const auto& param : *outerParams) paramNames.insert(param.name);
    }
    bool ok = true;
    for (auto& param : params) {
        if (param.isConst) continue;
        std::unordered_set<int> seen;
        for (auto& bound : param.bounds) {
            const std::string boundName =
                !bound.type.name.empty() ? bound.type.name : bound.rawName;
            if (paramNames.contains(boundName)) {
                reportError(bound.loc, "E0226",
                            "'" + boundName + "' is a type parameter, not an interface, in bounds of type parameter '" +
                                param.name + "' on " + declName);
                ok = false;
                continue;
            }
            if (!resolveInterfaceConstraint(bound, namespaceName, usings,
                                            "bounds of type parameter '" + param.name +
                                                "' on " + declName)) {
                ok = false;
                continue;
            }
            if (!seen.insert(bound.interfaceId).second) {
                reportError(bound.loc, "E0226",
                            "duplicate interface bound '" + bound.resolvedName +
                                "' on type parameter '" + param.name + "'");
                ok = false;
            }
        }
    }
    return ok;
}

void Sema::resolveTemplateBounds() {
    for (std::size_t t = 0; t < program_.structTemplates.size(); ++t) {
        auto& up = program_.structTemplates[t];
        if (!up) continue;
        resolveBoundsForParams(up->typeParams, up->namespaceName, up->usings,
                               "struct '" + up->name + "'");
        for (std::size_t m = 0; m < up->methods.size(); ++m) {
            Function& method = *up->methods[m];
            if (method.typeParams.empty()) continue;
            if (invalidStructTemplateMethods_.contains(
                    templateMethodKey(static_cast<int>(t), method.name))) {
                continue;
            }
            resolveBoundsForParams(method.typeParams, method.namespaceName, method.usings,
                                   "method '" + method.name + "' of struct '" + up->name + "'",
                                   &up->typeParams);
        }
    }
    for (std::size_t t = 0; t < program_.enumTemplates.size(); ++t) {
        auto& up = program_.enumTemplates[t];
        if (!up) continue;
        resolveBoundsForParams(up->typeParams, up->namespaceName, up->usings,
                               "enum '" + up->name + "'");
        for (std::size_t m = 0; m < up->methods.size(); ++m) {
            Function& method = *up->methods[m];
            if (method.typeParams.empty()) continue;
            if (invalidEnumTemplateMethods_.contains(
                    templateMethodKey(static_cast<int>(t), method.name))) {
                continue;
            }
            resolveBoundsForParams(method.typeParams, method.namespaceName, method.usings,
                                   "method '" + method.name + "' of enum '" + up->name + "'",
                                   &up->typeParams);
        }
    }
    for (auto& up : program_.functionTemplates) {
        if (!up) continue;
        resolveBoundsForParams(up->typeParams, up->namespaceName, up->usings,
                               "function '" + up->name + "'");
    }
    for (const auto& up : program_.functions) {
        if (!up || !up->isMethod || up->typeParams.empty()) continue;
        if (up->ownerId >= 0 &&
            (up->ownerIsEnum ? invalidEnumMethods_.contains(methodKey(up->ownerId, up->name))
                             : invalidStructMethods_.contains(methodKey(up->ownerId, up->name)))) {
            continue;
        }
        resolveBoundsForParams(up->typeParams, up->namespaceName, up->usings,
                               "method '" + up->name + "'");
    }
}

void Sema::recordBoundObligation(const std::vector<TypeParam>& params,
                                 const std::vector<Type>& args, SourceLoc loc,
                                 const std::string& templateDisplay,
                                 const std::string& display, int functionIndex) {
    if (params.size() != args.size()) return;
    bool anyBound = false;
    for (const auto& param : params) {
        if (!param.isConst && !param.bounds.empty()) {
            anyBound = true;
            break;
        }
    }
    if (!anyBound) return;
    PendingBoundObligation obligation;
    obligation.loc = loc;
    obligation.display = display;
    obligation.templateDisplay = templateDisplay;
    obligation.params = &params;
    obligation.args = args;
    obligation.functionIndex = functionIndex;
    if (!boundsReady_) {
        pendingBoundObligations_.push_back(std::move(obligation));
        return;
    }
    if (checkBoundObligation(obligation)) {
        reportedBoundFailure_ = true;
        if (functionIndex >= 0) boundFailedFunctions_.insert(functionIndex);
    }
}

bool Sema::checkBoundObligation(const PendingBoundObligation& obligation) {
    if (!obligation.params || obligation.params->size() != obligation.args.size()) return false;
    bool missing = false;
    for (std::size_t i = 0; i < obligation.args.size(); ++i) {
        const Type& arg = obligation.args[i];
        if (arg == Type::Error) continue;
        const TypeParam& param = (*obligation.params)[i];
        if (param.isConst) continue;
        std::unordered_set<int> reportedForParam;
        for (const TypeBound& bound : param.bounds) {
            if (bound.interfaceId < 0 ||
                static_cast<std::size_t>(bound.interfaceId) >= program_.interfaces.size()) {
                continue;
            }
            const InterfaceInfo& boundInfo =
                interfaceInfos_[static_cast<std::size_t>(bound.interfaceId)];
            if (!boundInfo.registered || boundInfo.invalid) continue;
            std::vector<int> required = boundInfo.closure;
            if (required.empty()) required.push_back(bound.interfaceId);
            for (const int cid : required) {
                if (cid < 0 || static_cast<std::size_t>(cid) >= program_.interfaces.size()) {
                    continue;
                }
                const InterfaceInfo& cInfo = interfaceInfos_[static_cast<std::size_t>(cid)];
                if (!cInfo.registered || cInfo.invalid) continue;
                if (!reportedForParam.insert(cid).second) continue;
                if (findImpl(cid, arg) != nullptr) continue;
                missing = true;
                const std::string dedupeKey =
                    std::to_string(reinterpret_cast<std::uintptr_t>(obligation.params)) + "|" +
                    std::to_string(i) + "|" + encodeConcreteTypeMangle(arg, program_) + "|" +
                    std::to_string(cid);
                if (!reportedBoundDiagnostics_.insert(dedupeKey).second) continue;
                const std::string ifaceName = interfaceQualifiedName(cid);
                reportError(obligation.loc, "E0230",
                            "type argument '" + typeName(arg) + "' for type parameter '" +
                                param.name + "' of '" + obligation.templateDisplay +
                                "' does not satisfy bound interface '" + ifaceName +
                                "' (instantiation '" + obligation.display + "')");
            }
        }
    }
    return missing;
}

void Sema::resolvePendingBoundObligations() {
    boundsReady_ = true;
    std::vector<PendingBoundObligation> pending = std::move(pendingBoundObligations_);
    pendingBoundObligations_.clear();
    for (const auto& obligation : pending) {
        if (!checkBoundObligation(obligation)) continue;
        reportedBoundFailure_ = true;
        if (obligation.functionIndex >= 0) {
            boundFailedFunctions_.insert(obligation.functionIndex);
        }
    }
}

bool Sema::resolveImplTarget(ImplDef& def, ImplInfo&, Type& resolvedTarget) {
    resolvedTarget = Type::Error;
    const Type& raw = def.targetType;
    const SourceLoc loc = def.targetLoc;
    if (raw == Type::Error) return false;
    if (raw.isTypeParam()) {
        reportError(loc, "E0227", "impl target cannot be a type parameter");
        return false;
    }
    if (raw.kind == Type::Kind::Struct && raw.structId >= 0) {
        resolvedTarget = raw;
        return true;
    }
    if (raw.kind != Type::Kind::Struct) {
        reportError(loc, "E0227",
                    "impl target '" + typeName(raw) + "' must be a nominal struct or enum");
        return false;
    }
    if (!raw.name.empty()) {
        const InterfaceLookup il = lookupInterface(raw.name, def.namespaceName, def.usings);
        if (il.status != InterfaceLookup::Status::NotFound) {
            reportError(loc, "E0227",
                        "impl target '" + raw.name + "' must be a nominal struct or enum, not an interface");
            return false;
        }
    }
    const Type resolved = resolveType(raw, def.namespaceName, def.usings, loc, false, false);
    if (resolved == Type::Error) return false;
    if (!isNominalType(resolved)) {
        reportError(loc, "E0227",
                    "impl target '" + typeName(resolved) + "' must be a nominal struct or enum");
        return false;
    }
    resolvedTarget = resolved;
    return true;
}

void Sema::registerImpls() {
    implInfos_.assign(program_.impls.size(), ImplInfo{});
    implByKey_.clear();
    for (std::size_t i = 0; i < program_.impls.size(); ++i) {
        ImplDef& def = *program_.impls[i];
        def.id = static_cast<int>(i);
        ImplInfo& info = implInfos_[i];
        info.implId = static_cast<int>(i);
        if (!def.typeParams.empty()) {
            reportError(def.loc, "E0234",
                        "generic impl headers are not supported in this milestone");
            continue;
        }
        if (def.interfaceType.hasTypeArgs()) {
            reportError(def.interfaceLoc, "E0234",
                        "generic interface arguments are not supported in impl headers");
            continue;
        }
        if (def.interfaceName.empty() || def.interfaceName == "<error>") continue;
        const InterfaceLookup il = lookupInterface(def.interfaceName, def.namespaceName,
                                                   def.usings);
        if (il.status == InterfaceLookup::Status::Ambiguous) {
            reportError(def.interfaceLoc, "E0225",
                        "ambiguous interface '" + def.interfaceName + "' in impl header");
            continue;
        }
        if (il.status == InterfaceLookup::Status::Private) {
            reportError(def.interfaceLoc, "E0404",
                        "interface '" + def.interfaceName + "' is private");
            continue;
        }
        if (il.status == InterfaceLookup::Status::NotFound) {
            if (isNonInterfaceSymbol(def.interfaceName, def.namespaceName, def.usings)) {
                reportError(def.interfaceLoc, "E0225",
                            "'" + def.interfaceName + "' is not an interface in impl header");
            } else {
                reportError(def.interfaceLoc, "E0225",
                            "unknown interface '" + def.interfaceName + "' in impl header");
            }
            continue;
        }
        InterfaceDef& iface = *program_.interfaces[static_cast<std::size_t>(il.interfaceId)];
        InterfaceInfo& iinfo = interfaceInfos_[static_cast<std::size_t>(il.interfaceId)];
        def.interfaceId = il.interfaceId;
        def.resolvedInterfaceName = il.qualifiedName;
        if (!iinfo.registered || iinfo.invalid) continue;
        Type target;
        if (!resolveImplTarget(def, info, target)) continue;
        if (target.kind == Type::Kind::Struct && target.structId >= 0 &&
            static_cast<std::size_t>(target.structId) < program_.structs.size()) {
            const StructDef& sdef = *program_.structs[static_cast<std::size_t>(target.structId)];
            target = concreteStructType(target.structId);
            info.ownerIsEnum = false;
            info.ownerId = sdef.id;
            info.ownerName = sdef.name;
            info.ownerNamespace = sdef.namespaceName;
        } else if (target.isEnum() && target.enumId >= 0 &&
                   static_cast<std::size_t>(target.enumId) < program_.enums.size()) {
            const EnumDef& edef = *program_.enums[static_cast<std::size_t>(target.enumId)];
            target = enumTypeFor(target.enumId);
            info.ownerIsEnum = true;
            info.ownerId = edef.id;
            info.ownerName = edef.name;
            info.ownerNamespace = edef.namespaceName;
        } else {
            reportError(def.targetLoc, "E0227",
                        "impl target '" + def.targetName + "' must be a nominal struct or enum");
            continue;
        }
        if (def.namespaceName != iface.namespaceName &&
            def.namespaceName != info.ownerNamespace) {
            reportError(def.loc, "E0227",
                        "implementation of interface '" + iface.name + "' for '" +
                            info.ownerName + "' must be declared in namespace '" +
                            iface.namespaceName + "' or '" + info.ownerNamespace + "'");
            continue;
        }
        info.interfaceId = il.interfaceId;
        info.self = target;
        info.selfMangle = encodeConcreteTypeMangle(target, program_);
        info.canonicalKey = implCanonicalKey(il.interfaceId, target);
        def.resolvedTargetType = target;
        def.resolvedTargetName = qualifyName(info.ownerNamespace, info.ownerName);
        if (!implByKey_.emplace(info.canonicalKey, static_cast<int>(i)).second) {
            reportError(def.loc, "E0228",
                        "duplicate implementation of interface '" + iface.name + "' for type '" +
                            typeName(target) + "'");
            continue;
        }
        info.registered = true;
        info.valid = true;
    }
}

void Sema::appendImplFunctions(ImplDef& def, ImplInfo& info, const InterfaceDef& iface,
                               const InterfaceInfo& interfaceInfo) {
    const std::string qualifiedIface = interfaceQualifiedName(info.interfaceId);
    std::unordered_set<std::string> seenImplNames;
    for (std::size_t m = 0; m < def.methods.size(); ++m) {
        Function& src = *def.methods[m];
        if (!seenImplNames.insert(src.name).second) continue;
        if (!interfaceInfo.methods.contains(src.name)) continue;
        if (!src.typeParams.empty()) {
            if (!info.invalidMethods.contains(src.name)) {
                info.genericMethods[src.name] = static_cast<int>(m);
            }
            continue;
        }
        if (src.params.empty() || src.params.front().name != "this") continue;
        const std::string link =
            interfaceImplLinkName(info.self, qualifiedIface, src.name, program_);
        auto clone = cloneFunctionTemplateForInstance(src, {}, -1, {}, link, info.ownerId);
        clone->namespaceName = def.namespaceName;
        clone->usings = def.usings;
        clone->isMethod = true;
        clone->isExport = false;
        clone->ownerIsEnum = info.ownerIsEnum;
        clone->ownerId = info.ownerId;
        clone->ownerName = info.ownerName;
        clone->mutatesReceiver = src.mutatesReceiver;
        clone->methodKind = MethodKind::InterfaceImpl;
        clone->interfaceName = iface.name;
        clone->resolvedInterfaceName = qualifiedIface;
        clone->interfaceId = info.interfaceId;
        clone->implId = static_cast<int>(def.id);
        clone->implKey = info.canonicalKey;
        clone->setLinkName(link);
        if (clone->params.empty()) continue;
        clone->params.front().type = info.self;
        clone->params.front().mode = clone->mutatesReceiver ? Mode::Ref : Mode::In;
        const int index = static_cast<int>(program_.functions.size());
        program_.functions.push_back(std::move(clone));
        info.methods[src.name] = index;
    }
    for (const int methodIndex : interfaceInfo.methodOrder) {
        if (methodIndex < 0 || static_cast<std::size_t>(methodIndex) >= iface.methods.size()) {
            continue;
        }
        const Function& im = *iface.methods[static_cast<std::size_t>(methodIndex)];
        if (info.methods.contains(im.name) || info.genericMethods.contains(im.name)) continue;
        if (im.methodKind != MethodKind::InterfaceDefault) continue;
        if (!im.body) continue;
        if (info.ownerIsEnum && info.ownerId >= 0 &&
            static_cast<std::size_t>(info.ownerId) < program_.enums.size()) {
            const EnumDef& owner = *program_.enums[static_cast<std::size_t>(info.ownerId)];
            for (const auto& variant : owner.variants) {
                if (variant.name == im.name) {
                    reportError(im.loc, "E0402",
                                "method '" + im.name +
                                    "' collides with a variant in enum '" + owner.name + "'");
                }
            }
        } else if (!info.ownerIsEnum && info.ownerId >= 0 &&
                   static_cast<std::size_t>(info.ownerId) < program_.structs.size()) {
            const StructDef& owner = *program_.structs[static_cast<std::size_t>(info.ownerId)];
            for (const auto& field : owner.fields) {
                if (field.name == im.name) {
                    reportError(im.loc, "E0402",
                                "method '" + im.name +
                                    "' collides with a field in struct '" + owner.name + "'");
                }
            }
        }
        if (!im.typeParams.empty()) continue;
        const std::string link =
            interfaceImplLinkName(info.self, qualifiedIface, im.name, program_);
        auto clone = cloneFunctionTemplateForInstance(im, {}, -1, {}, link, info.ownerId);
        clone->namespaceName = iface.namespaceName;
        clone->usings = iface.usings;
        clone->isMethod = true;
        clone->isExport = false;
        clone->ownerIsEnum = info.ownerIsEnum;
        clone->ownerId = info.ownerId;
        clone->ownerName = info.ownerName;
        clone->mutatesReceiver = im.mutatesReceiver;
        clone->methodKind = MethodKind::SynthesizedDefault;
        clone->interfaceName = iface.name;
        clone->resolvedInterfaceName = qualifiedIface;
        clone->interfaceId = info.interfaceId;
        clone->implId = static_cast<int>(def.id);
        clone->implKey = info.canonicalKey;
        clone->setLinkName(link);
        if (clone->params.empty()) continue;
        clone->params.front().type = info.self;
        clone->params.front().mode = clone->mutatesReceiver ? Mode::Ref : Mode::In;
        const int index = static_cast<int>(program_.functions.size());
        program_.functions.push_back(std::move(clone));
        info.methods[im.name] = index;
    }
}

void Sema::checkImplContracts() {
    for (std::size_t implIndex = 0; implIndex < program_.impls.size(); ++implIndex) {
        ImplDef& def = *program_.impls[implIndex];
        ImplInfo& info = implInfos_[implIndex];
        if (!info.registered || info.interfaceId < 0 ||
            static_cast<std::size_t>(info.interfaceId) >= program_.interfaces.size()) {
            continue;
        }
        InterfaceDef& iface = *program_.interfaces[static_cast<std::size_t>(info.interfaceId)];
        InterfaceInfo& iinfo = interfaceInfos_[static_cast<std::size_t>(info.interfaceId)];
        if (!iinfo.registered || iinfo.invalid) {
            info.valid = false;
            continue;
        }
        std::unordered_set<std::string> seenNames;
        std::unordered_set<std::string> declaredNames;
        std::unordered_map<std::string, int> methodByName;
        for (std::size_t m = 0; m < def.methods.size(); ++m) {
            Function& method = *def.methods[m];
            method.isMethod = true;
            method.isExport = false;
            method.methodKind = MethodKind::InterfaceImpl;
            method.interfaceName = iface.name;
            method.resolvedInterfaceName = interfaceQualifiedName(info.interfaceId);
            method.interfaceId = info.interfaceId;
            method.implId = static_cast<int>(implIndex);
            method.implKey = info.canonicalKey;
            method.ownerIsEnum = info.ownerIsEnum;
            method.ownerId = info.ownerId;
            method.ownerName = info.ownerName;
            declaredNames.insert(method.name);
            if (!seenNames.insert(method.name).second) {
                reportError(method.loc, "E0402",
                            "duplicate method '" + method.name + "' in impl of interface '" +
                                iface.name + "'");
                continue;
            }
            if (!method.typeParams.empty()) {
                bool paramsOk = validateMethodTypeParams(
                    method, {}, info.ownerIsEnum ? "enum" : "struct", info.ownerName);
                for (const auto& param : method.typeParams) {
                    if (!param.name.empty() && param.name == iface.name) {
                        reportError(param.loc, "E0501",
                                    "type parameter '" + param.name + "' of method '" +
                                        method.name + "' cannot shadow interface '" + iface.name +
                                        "'");
                        paramsOk = false;
                    }
                }
                if (!paramsOk) {
                    info.invalidMethods.insert(method.name);
                    continue;
                }
                resolveBoundsForParams(method.typeParams, def.namespaceName, def.usings,
                                       "method '" + method.name + "' of impl of interface '" +
                                           iface.name + "'");
            }
            if (method.params.empty() || method.params.front().name != "this") {
                reportError(method.loc, "E0408",
                            "impl method '" + method.name + "' has an invalid receiver");
                info.invalidMethods.insert(method.name);
                continue;
            }
            method.params.front().type = info.self;
            method.params.front().mode = method.mutatesReceiver ? Mode::Ref : Mode::In;
            std::unordered_set<std::string> symbolicTypes;
            std::unordered_set<std::string> symbolicConsts;
            for (const auto& param : method.typeParams) {
                if (param.isConst) symbolicConsts.insert(param.name);
                else symbolicTypes.insert(param.name);
            }
            const auto* savedSymbolicTypes = symbolicTypeParams_;
            const auto* savedSymbolicConsts = symbolicConstParams_;
            symbolicTypeParams_ = &symbolicTypes;
            symbolicConstParams_ = &symbolicConsts;
            method.returnType = resolveType(method.returnType, def.namespaceName, def.usings,
                                            method.loc, false, false);
            for (std::size_t p = 1; p < method.params.size(); ++p) {
                Param& param = method.params[p];
                param.type = resolveType(param.type, def.namespaceName, def.usings, param.loc,
                                          false, false);
            }
            symbolicTypeParams_ = savedSymbolicTypes;
            symbolicConstParams_ = savedSymbolicConsts;
            methodByName[method.name] = static_cast<int>(m);
            if (info.ownerIsEnum && info.ownerId >= 0 &&
                static_cast<std::size_t>(info.ownerId) < program_.enums.size()) {
                const EnumDef& owner = *program_.enums[static_cast<std::size_t>(info.ownerId)];
                for (const auto& variant : owner.variants) {
                    if (variant.name == method.name) {
                        reportError(method.loc, "E0402",
                                    "method '" + method.name +
                                        "' collides with a variant in enum '" + owner.name + "'");
                    }
                }
            } else if (!info.ownerIsEnum && info.ownerId >= 0 &&
                       static_cast<std::size_t>(info.ownerId) < program_.structs.size()) {
                const StructDef& owner = *program_.structs[static_cast<std::size_t>(info.ownerId)];
                for (const auto& field : owner.fields) {
                    if (field.name == method.name) {
                        reportError(method.loc, "E0402",
                                    "method '" + method.name +
                                        "' collides with a field in struct '" + owner.name + "'");
                    }
                }
            }
        }
        auto implBoundsAllowed = [&](const TypeParam& ifaceParam,
                                     const TypeParam& implParam) {
            for (const auto& implBound : implParam.bounds) {
                if (implBound.interfaceId < 0) continue;
                bool covered = false;
                for (const auto& ifaceBound : ifaceParam.bounds) {
                    if (ifaceBound.interfaceId < 0) continue;
                    if (ifaceBound.interfaceId == implBound.interfaceId) {
                        covered = true;
                        break;
                    }
                    if (ifaceBound.interfaceId >= 0 &&
                        static_cast<std::size_t>(ifaceBound.interfaceId) < interfaceInfos_.size()) {
                        const InterfaceInfo& boundInfo =
                            interfaceInfos_[static_cast<std::size_t>(ifaceBound.interfaceId)];
                        for (const int cid : boundInfo.closure) {
                            if (cid == implBound.interfaceId) {
                                covered = true;
                                break;
                            }
                        }
                    }
                    if (covered) break;
                }
                if (!covered) return false;
            }
            return true;
        };
        auto mappedTypeSatisfiesBounds = [&](const TypeParam& ifaceParam,
                                             const Type& mapped) {
            for (const auto& bound : ifaceParam.bounds) {
                if (bound.interfaceId < 0 ||
                    static_cast<std::size_t>(bound.interfaceId) >= interfaceInfos_.size()) {
                    continue;
                }
                const InterfaceInfo& boundInfo =
                    interfaceInfos_[static_cast<std::size_t>(bound.interfaceId)];
                if (!boundInfo.registered || boundInfo.invalid) continue;
                std::vector<int> required = boundInfo.closure;
                if (required.empty()) required.push_back(bound.interfaceId);
                for (const int cid : required) {
                    if (cid < 0 || static_cast<std::size_t>(cid) >= interfaceInfos_.size()) continue;
                    const InterfaceInfo& cInfo = interfaceInfos_[static_cast<std::size_t>(cid)];
                    if (!cInfo.registered || cInfo.invalid) continue;
                    if (findImpl(cid, mapped) == nullptr) return false;
                }
            }
            return true;
        };
        for (const auto& [name, mIndex] : methodByName) {
            Function& method = *def.methods[static_cast<std::size_t>(mIndex)];
            const auto ifIt = iinfo.methods.find(name);
            if (ifIt == iinfo.methods.end()) {
                if (iinfo.invalidMethods.contains(name) || info.invalidMethods.contains(name)) {
                    continue;
                }
                reportError(method.loc, "E0229",
                            "method '" + name + "' is not declared by interface '" + iface.name + "'");
                continue;
            }
            const Function& im = *iface.methods[static_cast<std::size_t>(ifIt->second)];
            if (method.mutatesReceiver != im.mutatesReceiver) {
                reportError(method.loc, "E0229",
                            "method '" + name + "' receiver mutability does not match interface '" +
                                iface.name + "'");
            }
            const std::size_t implCount =
                method.params.empty() ? 0 : method.params.size() - 1;
            const std::size_t ifaceCount = im.params.empty() ? 0 : im.params.size() - 1;
            const bool ownParamsMatch =
                method.typeParams.size() == im.typeParams.size();
            const bool nonGenericDefaultOverride =
                method.typeParams.empty() && !im.typeParams.empty() &&
                im.methodKind == MethodKind::InterfaceDefault && im.body != nullptr;
            if (!ownParamsMatch && !nonGenericDefaultOverride) {
                reportError(method.loc, "E0229",
                            "method '" + name + "' type parameter count does not match interface '" +
                                iface.name + "'");
            }
            std::unordered_map<std::string, std::string> implAlpha;
            std::unordered_map<std::string, std::string> ifaceAlpha;
            if (ownParamsMatch && !nonGenericDefaultOverride) {
                bool kindMatch = true;
                bool boundsMatch = true;
                for (std::size_t i = 0; i < method.typeParams.size(); ++i) {
                    if (method.typeParams[i].isConst != im.typeParams[i].isConst) {
                        kindMatch = false;
                    }
                    implAlpha[method.typeParams[i].name] = canonicalOwnParamName(i);
                    ifaceAlpha[im.typeParams[i].name] = canonicalOwnParamName(i);
                    if (!implBoundsAllowed(im.typeParams[i], method.typeParams[i])) {
                        boundsMatch = false;
                    }
                }
                if (!kindMatch) {
                    reportError(method.loc, "E0229",
                                "method '" + name + "' type parameter kind does not match interface '" +
                                    iface.name + "'");
                }
                if (!boundsMatch) {
                    reportError(method.loc, "E0229",
                                "method '" + name + "' type parameter bounds do not match interface '" +
                                    iface.name + "'");
                }
            }
            if (nonGenericDefaultOverride && !ownParamsMatch) {
                std::unordered_set<std::string> ifaceTypeParams;
                std::unordered_set<std::string> ifaceConstParams;
                for (const auto& param : im.typeParams) {
                    if (param.isConst) ifaceConstParams.insert(param.name);
                    else ifaceTypeParams.insert(param.name);
                }
                std::unordered_map<std::string, Type> bindings;
                std::vector<std::string> nonInvertible;
                std::unordered_set<std::string> reportedNonInvertible;
                bool unificationFailed = false;
                const auto reportNonInvertible = [&](SourceLoc atLoc) {
                    for (const auto& paramName : nonInvertible) {
                        if (!reportedNonInvertible.insert(paramName).second) continue;
                        reportError(atLoc, "E0229",
                                    "method '" + name +
                                        "' cannot override generic default of interface '" +
                                        iface.name + "': const parameter '" + paramName +
                                        "' cannot be determined (not invertible in the non-generic override)");
                    }
                };
                if (implCount != ifaceCount) {
                    unificationFailed = true;
                    reportError(method.loc, "E0229",
                                "method '" + name + "' parameter count does not match interface '" +
                                    iface.name + "'");
                } else {
                    for (std::size_t p = 0; p < implCount; ++p) {
                        const Param& implParam = method.params[p + 1];
                        const Param& ifaceParam = im.params[p + 1];
                        if (implParam.mode != ifaceParam.mode) {
                            reportError(implParam.loc, "E0229",
                                        "method '" + name +
                                            "' parameter mode does not match interface '" +
                                            iface.name + "'");
                        }
                        const ContractUnifyResult result =
                            unifyContractType(ifaceParam.type, implParam.type, ifaceTypeParams,
                                              ifaceConstParams, bindings, nonInvertible, program_);
                        if (result == ContractUnifyResult::NonInvertible) {
                            unificationFailed = true;
                            reportNonInvertible(implParam.loc);
                        } else if (result == ContractUnifyResult::Mismatch) {
                            unificationFailed = true;
                            reportError(implParam.loc, "E0229",
                                        "method '" + name +
                                            "' parameter type does not match interface '" +
                                            iface.name + "'");
                        }
                    }
                }
                const ContractUnifyResult returnResult =
                    unifyContractType(im.returnType, method.returnType, ifaceTypeParams,
                                      ifaceConstParams, bindings, nonInvertible, program_);
                if (returnResult == ContractUnifyResult::NonInvertible) {
                    unificationFailed = true;
                    reportNonInvertible(method.loc);
                } else if (returnResult == ContractUnifyResult::Mismatch) {
                    unificationFailed = true;
                    reportError(method.loc, "E0229",
                                "method '" + name + "' return type does not match interface '" +
                                    iface.name + "'");
                }
                bool validMapping = true;
                for (const auto& param : im.typeParams) {
                    const auto binding = bindings.find(param.name);
                    if (binding == bindings.end()) {
                        if (reportedNonInvertible.contains(param.name)) {
                            validMapping = false;
                            continue;
                        }
                        if (param.isConst) {
                            reportError(method.loc, "E0229",
                                        "method '" + name +
                                            "' cannot override generic default of interface '" +
                                            iface.name + "': const parameter '" + param.name +
                                            "' is not determined by the non-generic override");
                        } else {
                            reportError(method.loc, "E0229",
                                        "method '" + name +
                                            "' cannot override generic default of interface '" +
                                            iface.name + "': type parameter '" + param.name +
                                            "' is not determined by the non-generic override");
                        }
                        validMapping = false;
                        continue;
                    }
                    const Type& mapped = binding->second;
                    if (param.isConst) {
                        if (!mapped.isConstInt()) {
                            reportError(method.loc, "E0229",
                                        "method '" + name + "' const parameter '" + param.name +
                                            "' substitution is not a valid i32 constant for interface '" +
                                            iface.name + "'");
                            validMapping = false;
                            continue;
                        }
                        if (mapped.constValue <
                                static_cast<std::int64_t>(std::numeric_limits<std::int32_t>::min()) ||
                            mapped.constValue >
                                static_cast<std::int64_t>(std::numeric_limits<std::int32_t>::max())) {
                            reportError(method.loc, "E0229",
                                        "method '" + name + "' const parameter '" + param.name +
                                            "' substitution is out of range for 'i32' for interface '" +
                                            iface.name + "'");
                            validMapping = false;
                        }
                        continue;
                    }
                    if (!isValidTypeArgument(mapped)) {
                        reportError(method.loc, "E0229",
                                    "method '" + name + "' type parameter '" + param.name +
                                        "' substitution is not a valid type argument for interface '" +
                                        iface.name + "'");
                        validMapping = false;
                        continue;
                    }
                    if (!mappedTypeSatisfiesBounds(param, mapped)) {
                        reportError(method.loc, "E0229",
                                    "method '" + name +
                                        "' type parameter bounds do not match interface '" +
                                        iface.name + "'");
                        validMapping = false;
                    }
                }
                if (validMapping && !unificationFailed) {
                    info.genericOverrideBindings[name] = std::move(bindings);
                }
            } else {
                const bool compareTypes = ownParamsMatch;
                auto contractTypesMatch = [&](const Type& ifaceType, const Type& implType) {
                    return contractTypeEqual(ifaceType, implType, ifaceAlpha, implAlpha);
                };
                if (implCount != ifaceCount) {
                    reportError(method.loc, "E0229",
                                "method '" + name + "' parameter count does not match interface '" +
                                    iface.name + "'");
                } else {
                    for (std::size_t p = 0; p < implCount; ++p) {
                        const Param& implParam = method.params[p + 1];
                        const Param& ifaceParam = im.params[p + 1];
                        if (implParam.mode != ifaceParam.mode) {
                            reportError(implParam.loc, "E0229",
                                        "method '" + name +
                                            "' parameter mode does not match interface '" +
                                            iface.name + "'");
                        }
                        if (compareTypes &&
                            !contractTypesMatch(ifaceParam.type, implParam.type)) {
                            reportError(implParam.loc, "E0229",
                                        "method '" + name +
                                            "' parameter type does not match interface '" +
                                            iface.name + "'");
                        }
                    }
                }
                if (compareTypes && !contractTypesMatch(im.returnType, method.returnType)) {
                    reportError(method.loc, "E0229",
                                "method '" + name + "' return type does not match interface '" +
                                    iface.name + "'");
                }
            }
        }
        for (const int fIndex : iinfo.methodOrder) {
            const Function& im = *iface.methods[static_cast<std::size_t>(fIndex)];
            if (im.methodKind == MethodKind::InterfaceRequired &&
                !methodByName.contains(im.name) && !info.invalidMethods.contains(im.name)) {
                reportError(def.loc, "E0229",
                            "implementation of interface '" + iface.name + "' for type '" +
                                typeName(info.self) + "' is missing required method '" + im.name + "'");
            }
        }
        for (const int supId : iinfo.closure) {
            if (supId == info.interfaceId) continue;
            if (supId < 0 || static_cast<std::size_t>(supId) >= program_.interfaces.size()) continue;
            const InterfaceDef& sup = *program_.interfaces[static_cast<std::size_t>(supId)];
            const InterfaceInfo& supInfo = interfaceInfos_[static_cast<std::size_t>(supId)];
            if (!supInfo.registered || supInfo.invalid) continue;
            if (findImpl(supId, info.self) == nullptr) {
                reportError(def.loc, "E0229",
                            "implementation of interface '" + iface.name + "' for type '" +
                                typeName(info.self) + "' is missing supertrait implementation of '" +
                                sup.name + "'");
            }
        }
        appendImplFunctions(def, info, iface, iinfo);
    }
}

Type Sema::resolveType(Type type, const std::string& namespaceName,
                       const std::vector<UsingDecl>& usings, SourceLoc loc, bool typeArgument,
                       bool allowLocalConstants) {
    if (type.isArray()) {
        bool symbolicLength = false;
        if (type.arrayLengthExpr) {
            if (exprReferencesSymbolicConstParam(*type.arrayLengthExpr, symbolicConstParams_)) {
                type.arrayLength = 0;
                type.arrayLengthHasConstParam = true;
                symbolicLength = true;
            } else {
                if (!constEval_) {
                    reportError(loc, "E0700", "array length constant cannot be resolved here");
                    return Type::Error;
                }
                ConstValue length;
                const auto localConstants =
                    allowLocalConstants ? visibleLocalConstants()
                                        : std::unordered_map<std::string, ConstValue>{};
                const auto* visibleLocals = allowLocalConstants ? &localConstants : nullptr;
                if (!constEval_->evaluateConstant(*type.arrayLengthExpr, Type::I32, namespaceName,
                                                  usings, length, visibleLocals)) {
                    reportError(loc, "E0700", "array length must be an i32 constant expression");
                    return Type::Error;
                }
                const std::int32_t resolved =
                    static_cast<std::int32_t>(static_cast<std::uint32_t>(length.bits));
                type.arrayLengthExpr.reset();
                type.arrayLengthHasConstParam = false;
                if (resolved <= 0) {
                    reportError(loc, "E0700", "array length must be a positive i32 constant");
                    return Type::Error;
                }
                type.arrayLength = static_cast<std::uint32_t>(resolved);
            }
        }
        Type& element = type.arrayElement();
        element = resolveType(element, namespaceName, usings, loc, typeArgument, allowLocalConstants);
        if (element == Type::Error) return Type::Error;
        if (element.kind == Type::Kind::Delegate) {
            reportError(loc, "E0704", "delegate type '" + typeName(element) +
                                          "' is not supported as an array element");
            return Type::Error;
        }
        if (element == Type::Void ||
            (typeArgument && !isValidTypeArgument(element) &&
             !containsSymbolicParams(element, symbolicTypeParams_, symbolicConstParams_))) {
            reportError(loc, typeArgument ? "E0503" : "E0703",
                        "array element '" + typeName(element) + "' must be a Copy value type");
            return Type::Error;
        }
        if (symbolicLength ||
            containsSymbolicParams(type, symbolicTypeParams_, symbolicConstParams_)) {
            if (!symbolicLength &&
                (type.arrayLength == 0 || type.arrayLength > 0x7FFFFFFFu)) {
                reportError(loc, "E0700", "array length or size exceeds the supported layout range");
                return Type::Error;
            }
            return type;
        }
        const auto size = valueSize(type);
        if (type.arrayLength == 0 || type.arrayLength > 0x7FFFFFFFu || size > 0x7FFFFFFFu) {
            reportError(loc, "E0700", "array length or size exceeds the supported layout range");
            return Type::Error;
        }
        if (size == 0) pendingArraySizes_.emplace_back(type, loc);
        return type;
    }
    if (type.isTypeParam()) {
        if (symbolicTypeParams_ && symbolicTypeParams_->contains(type.name)) return type;
        reportError(loc, "E0503", "type parameter '" + type.name +
                                      "' cannot be used as a concrete type");
        return Type::Error;
    }
    if (type.isConstParam()) {
        reportError(loc, "E0503", "const parameter '" + type.name +
                                      "' cannot be used as a type");
        return Type::Error;
    }
    if (type.isConstInt()) {
        reportError(loc, "E0503", "const argument '" + typeName(type) +
                                      "' cannot be used as a type");
        return Type::Error;
    }
    if (type.isConstExpr()) {
        reportError(loc, "E0503", "const expression cannot be used as a type");
        return Type::Error;
    }
    if (type.kind == Type::Kind::Struct && type.structId >= 0) return type;
    if (type.kind == Type::Kind::Delegate && type.delegateId >= 0) return type;
    if ((type.kind == Type::Kind::Enum || type.kind == Type::Kind::PayloadEnum) && type.enumId >= 0) {
        return type;
    }
    if (type.kind == Type::Kind::Struct && type.structId < 0 && !type.name.empty()) {
        if (isUnqualifiedAlias(type.name, usings)) {
            reportError(loc, "E0474",
                        "namespace alias '" + type.name + "' cannot be used as an unqualified type");
            return Type::Error;
        }
        if (type.name.find('.') != std::string::npos) {
            type.name = rewriteUsingAlias(type.name, usings);
        }
    }
    if (type.kind == Type::Kind::Struct && type.structId < 0 && !type.name.empty()) {
        const InterfaceLookup iface = lookupInterface(type.name, namespaceName, usings);
        if (iface.status == InterfaceLookup::Status::Found ||
            iface.status == InterfaceLookup::Status::Ambiguous) {
            reportError(loc, "E0234",
                        "interface '" + (iface.qualifiedName.empty() ? type.name : iface.qualifiedName) +
                            "' cannot be used as a type or value in this milestone");
            return Type::Error;
        }
        if (iface.status == InterfaceLookup::Status::Private) {
            reportError(loc, "E0404", "interface '" + type.name + "' is private");
            return Type::Error;
        }
    }
    if (!type.isAggregate()) return type;
    if (type.structId >= 0 || type.enumId >= 0) return type;
    const std::string& name = type.name;
    int foundKind = -1;
    int foundId = -1;
    bool ambiguous = false;
    bool privateStruct = false;
    bool privateEnum = false;
    bool privateDelegate = false;
    const auto consider = [&](const std::string& key) {
        const auto check = [&](int kind, int id, bool isPublic, const std::string& ns) {
            if (!isPublic && ns != namespaceName) {
                if (kind == 0 || kind == 2) privateStruct = true;
                else if (kind == 4 || kind == 5) privateDelegate = true;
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
        const auto st = structTemplateIndices_.find(key);
        if (st != structTemplateIndices_.end()) {
            const StructDef& def =
                *program_.structTemplates[static_cast<std::size_t>(st->second)];
            check(2, st->second, def.isPublic, def.namespaceName);
        }
        const auto et = enumTemplateIndices_.find(key);
        if (et != enumTemplateIndices_.end()) {
            const EnumDef& def = *program_.enumTemplates[static_cast<std::size_t>(et->second)];
            check(3, et->second, def.isPublic, def.namespaceName);
        }
        const auto dt = delegates_.find(key);
        if (dt != delegates_.end()) {
            const DelegateDef& def = *program_.delegates[static_cast<std::size_t>(dt->second)];
            check(4, dt->second, def.isPublic, def.namespaceName);
        }
        const auto dtt = delegateTemplateIndices_.find(key);
        if (dtt != delegateTemplateIndices_.end()) {
            const DelegateDef& def =
                *program_.delegateTemplates[static_cast<std::size_t>(dtt->second)];
            check(5, dtt->second, def.isPublic, def.namespaceName);
        }
    };
    if (name.find('.') != std::string::npos) {
        consider(name);
    } else {
        consider(qualifyName(namespaceName, name));
        if (foundId < 0) {
            for (const auto& key : simpleImportTargets(name, usings)) consider(key);
        }
    }
    if (ambiguous) {
        reportError(loc, "E0332", "ambiguous type '" + name + "'");
        return Type::Error;
    }
    if (foundKind == 0) {
        if (type.hasTypeArgs()) {
            reportError(loc, "E0502", "struct '" + name + "' is not generic and does not take type arguments");
            return Type::Error;
        }
        return concreteStructType(foundId);
    }
    if (foundKind == 1) {
        if (type.hasTypeArgs()) {
            reportError(loc, "E0502", "enum '" + name + "' is not generic and does not take type arguments");
            return Type::Error;
        }
        return enumTypeFor(foundId);
    }
    if (foundKind == 2) {
        const StructDef& tmpl = *program_.structTemplates[static_cast<std::size_t>(foundId)];
        if (!type.hasTypeArgs()) {
            reportError(loc, "E0502", "generic struct '" + name + "' requires " +
                                          std::to_string(tmpl.typeParams.size()) +
                                          " type argument(s); supply them with '<...>'");
            return Type::Error;
        }
        if (type.typeArgs.size() != tmpl.typeParams.size()) {
            reportError(loc, "E0502", "generic struct '" + name + "' expects " +
                                          std::to_string(tmpl.typeParams.size()) +
                                          " type argument(s), got " +
                                          std::to_string(type.typeArgs.size()));
            return Type::Error;
        }
        std::vector<Type> args;
        if (!resolveConcreteTypeArgs(type.typeArgs, tmpl.typeParams, tmpl.name, "struct",
                                     namespaceName, usings, loc, args, allowLocalConstants)) {
            return Type::Error;
        }
        bool unresolved = false;
        for (const auto& arg : args) {
            if (containsSymbolicParams(arg, symbolicTypeParams_, symbolicConstParams_)) {
                unresolved = true;
                break;
            }
        }
        if (unresolved) {
            Type placeholder = type;
            placeholder.kind = Type::Kind::Struct;
            placeholder.structId = -1;
            placeholder.enumId = -1;
            placeholder.name = qualifyName(tmpl.namespaceName, tmpl.name);
            placeholder.typeArgs = std::move(args);
            placeholder.hasExplicitTypeArgs = true;
            return placeholder;
        }
        const int id = instantiateStructTemplate(foundId, args, loc);
        if (id < 0) return Type::Error;
        return concreteStructType(id);
    }
    if (foundKind == 4) {
        if (type.hasTypeArgs()) {
            reportError(loc, "E0502", "delegate '" + name + "' is not generic and does not take type arguments");
            return Type::Error;
        }
        return delegateTypeFor(foundId);
    }
    if (foundKind == 5) {
        if (invalidDelegateTemplates_.contains(foundId)) return Type::Error;
        const DelegateDef& tmpl = *program_.delegateTemplates[static_cast<std::size_t>(foundId)];
        if (!type.hasTypeArgs()) {
            reportError(loc, "E0502", "generic delegate '" + name + "' requires " +
                                          std::to_string(tmpl.typeParams.size()) +
                                          " type argument(s); supply them with '<...>'");
            return Type::Error;
        }
        if (type.typeArgs.size() != tmpl.typeParams.size()) {
            reportError(loc, "E0502", "generic delegate '" + name + "' expects " +
                                          std::to_string(tmpl.typeParams.size()) +
                                          " type argument(s), got " +
                                          std::to_string(type.typeArgs.size()));
            return Type::Error;
        }
        std::vector<Type> args;
        if (!resolveConcreteTypeArgs(type.typeArgs, tmpl.typeParams, tmpl.name, "delegate",
                                     namespaceName, usings, loc, args, allowLocalConstants)) {
            return Type::Error;
        }
        bool unresolved = false;
        for (const auto& arg : args) {
            if (containsSymbolicParams(arg, symbolicTypeParams_, symbolicConstParams_)) {
                unresolved = true;
                break;
            }
        }
        if (unresolved) {
            Type placeholder = type;
            placeholder.kind = Type::Kind::Delegate;
            placeholder.structId = -1;
            placeholder.enumId = -1;
            placeholder.delegateId = -1;
            placeholder.name = qualifyName(tmpl.namespaceName, tmpl.name);
            placeholder.typeArgs = std::move(args);
            placeholder.hasExplicitTypeArgs = true;
            return placeholder;
        }
        const int id = instantiateDelegateTemplate(foundId, args, loc);
        if (id < 0) return Type::Error;
        return delegateTypeFor(id);
    }
    if (foundKind == 3) {
        const EnumDef& tmpl = *program_.enumTemplates[static_cast<std::size_t>(foundId)];
        if (!type.hasTypeArgs()) {
            reportError(loc, "E0502", "generic enum '" + name + "' requires " +
                                          std::to_string(tmpl.typeParams.size()) +
                                          " type argument(s); supply them with '<...>'");
            return Type::Error;
        }
        if (type.typeArgs.size() != tmpl.typeParams.size()) {
            reportError(loc, "E0502", "generic enum '" + name + "' expects " +
                                          std::to_string(tmpl.typeParams.size()) +
                                          " type argument(s), got " +
                                          std::to_string(type.typeArgs.size()));
            return Type::Error;
        }
        std::vector<Type> args;
        if (!resolveConcreteTypeArgs(type.typeArgs, tmpl.typeParams, tmpl.name, "enum",
                                     namespaceName, usings, loc, args, allowLocalConstants)) {
            return Type::Error;
        }
        bool unresolved = false;
        for (const auto& arg : args) {
            if (containsSymbolicParams(arg, symbolicTypeParams_, symbolicConstParams_)) {
                unresolved = true;
                break;
            }
        }
        if (unresolved) {
            Type placeholder = type;
            placeholder.kind = Type::Kind::Struct;
            placeholder.structId = -1;
            placeholder.enumId = -1;
            placeholder.name = qualifyName(tmpl.namespaceName, tmpl.name);
            placeholder.typeArgs = std::move(args);
            placeholder.hasExplicitTypeArgs = true;
            return placeholder;
        }
        const int id = instantiateEnumTemplate(foundId, args, loc);
        if (id < 0) return Type::Error;
        return enumTypeFor(id);
    }
    if (privateDelegate) {
        reportError(loc, "E0404", "delegate '" + name + "' is private");
    } else if (privateEnum) {
        reportError(loc, "E0413", "enum '" + name + "' is private");
    } else if (privateStruct) {
        reportError(loc, "E0318", "struct '" + name + "' is private");
    } else {
        reportError(loc, "E0205", "unknown type '" + name + "'");
    }
    return Type::Error;
}

bool Sema::cycleInvolvesEnum(const std::pair<bool, int>& target) const {
    bool started = false;
    for (const auto& node : layoutActive_) {
        if (!started) {
            if (!(node == target)) continue;
            started = true;
        }
        if (node.first) return true;
    }
    return false;
}

void Sema::ensureLayoutStates() {
    if (structLayoutState_.size() < program_.structs.size()) {
        structLayoutState_.resize(program_.structs.size(), 0);
    }
    if (enumLayoutState_.size() < program_.enums.size()) {
        enumLayoutState_.resize(program_.enums.size(), 0);
    }
}

bool Sema::completePendingGenericLayouts(bool focusIsEnum, int focusId) {
    if (deferGenericLayout_ || !activeStructTemplates_.empty() ||
        !activeEnumTemplates_.empty()) {
        return true;
    }
    ensureLayoutStates();
    const auto displayFor = [&](int origin, const std::vector<Type>& args,
                                bool enumKind) -> std::string {
        if (origin < 0) return {};
        if (enumKind) {
            if (static_cast<std::size_t>(origin) >= program_.enumTemplates.size()) return {};
            const EnumDef& tmpl = *program_.enumTemplates[static_cast<std::size_t>(origin)];
            return genericInstanceDisplayName(tmpl.name, args);
        }
        if (static_cast<std::size_t>(origin) >= program_.structTemplates.size()) return {};
        const StructDef& tmpl = *program_.structTemplates[static_cast<std::size_t>(origin)];
        return genericInstanceDisplayName(tmpl.name, args);
    };
    for (std::size_t index = 0; index < program_.structs.size(); ++index) {
        ensureLayoutStates();
        StructDef& candidate = *program_.structs[index];
        if (candidate.templateOrigin < 0 || candidate.id < 0 ||
            static_cast<std::size_t>(candidate.id) >= structLayoutState_.size() ||
            structLayoutState_[static_cast<std::size_t>(candidate.id)] != 0) {
            continue;
        }
        const std::string saved = instantiationContext_;
        const std::string display =
            displayFor(candidate.templateOrigin, candidate.typeArgs, false);
        instantiationContext_ =
            display.empty() ? saved : (saved.empty() ? display : saved + " -> " + display);
        computeStructLayout(candidate);
        instantiationContext_ = saved;
    }
    for (std::size_t index = 0; index < program_.enums.size(); ++index) {
        ensureLayoutStates();
        EnumDef& candidate = *program_.enums[index];
        if (candidate.templateOrigin < 0 || candidate.id < 0 ||
            static_cast<std::size_t>(candidate.id) >= enumLayoutState_.size() ||
            enumLayoutState_[static_cast<std::size_t>(candidate.id)] != 0) {
            continue;
        }
        const std::string saved = instantiationContext_;
        const std::string display =
            displayFor(candidate.templateOrigin, candidate.typeArgs, true);
        instantiationContext_ =
            display.empty() ? saved : (saved.empty() ? display : saved + " -> " + display);
        computeEnumLayout(candidate);
        instantiationContext_ = saved;
    }
    if (focusId < 0) return true;
    ensureLayoutStates();
    if (focusIsEnum) {
        return static_cast<std::size_t>(focusId) < program_.enums.size() &&
               static_cast<std::size_t>(focusId) < enumLayoutState_.size() &&
               enumLayoutState_[static_cast<std::size_t>(focusId)] == 2;
    }
    return static_cast<std::size_t>(focusId) < program_.structs.size() &&
           static_cast<std::size_t>(focusId) < structLayoutState_.size() &&
           structLayoutState_[static_cast<std::size_t>(focusId)] == 2;
}

bool Sema::computeStructLayout(StructDef& def) {
    const int id = def.id;
    ensureLayoutStates();
    if (id < 0 || static_cast<std::size_t>(id) >= program_.structs.size()) return false;
    if (structLayoutState_[static_cast<std::size_t>(id)] == 2) return true;
    if (structLayoutState_[static_cast<std::size_t>(id)] == 3) return false;
    if (structLayoutState_[static_cast<std::size_t>(id)] == 1) return false;
    structLayoutState_[static_cast<std::size_t>(id)] = 1;
    layoutActive_.push_back({false, id});
    def.ownedFields.clear();
    std::uint64_t offset = 0;
    std::uint32_t maxAlign = 1;
    bool ok = true;
    for (auto& field : def.fields) {
        if (field.type == Type::Error) {
            ok = false;
            continue;
        }
        std::uint32_t align = 1;
        const Type& leaf = arrayLeaf(field.type);
        if (leaf.kind == Type::Kind::Struct) {
            const int nestedId = leaf.structId;
            ensureLayoutStates();
            if (nestedId < 0 || static_cast<std::size_t>(nestedId) >= program_.structs.size()) {
                ok = false;
                continue;
            }
            StructDef& nested = *program_.structs[static_cast<std::size_t>(nestedId)];
            const int nestedState = structLayoutState_[static_cast<std::size_t>(nestedId)];
            if (nestedState == 1) {
                if (def.templateOrigin >= 0 || nested.templateOrigin >= 0) {
                    reportError(field.loc, "E0506",
                                "recursive generic instantiation of '" +
                                    typeName(concreteStructType(id)) + "' through field '" +
                                    field.name + "'");
                } else if (cycleInvolvesEnum({false, nestedId})) {
                    reportError(field.loc, "E0428",
                                "struct '" + def.name + "' has a recursive layout involving a payload enum through field '" +
                                    field.name + "'");
                } else {
                    reportError(field.loc, "E0317", "struct '" + def.name +
                                                          "' has a recursive layout through field '" + field.name + "'");
                }
                ok = false;
                continue;
            }
            if (nestedState == 3) {
                ok = false;
                continue;
            }
            if (!computeStructLayout(nested)) {
                ok = false;
                continue;
            }
            align = nested.align;
        } else if (leaf.kind == Type::Kind::PayloadEnum) {
            const int enumId = leaf.enumId;
            ensureLayoutStates();
            if (enumId < 0 || static_cast<std::size_t>(enumId) >= program_.enums.size()) {
                ok = false;
                continue;
            }
            EnumDef& nested = *program_.enums[static_cast<std::size_t>(enumId)];
            const int nestedState = enumLayoutState_[static_cast<std::size_t>(enumId)];
            if (nestedState == 1) {
                if (def.templateOrigin >= 0 || nested.templateOrigin >= 0) {
                    reportError(field.loc, "E0506",
                                "recursive generic instantiation of '" +
                                    typeName(concreteStructType(id)) + "' through field '" +
                                    field.name + "'");
                } else {
                    reportError(field.loc, "E0428",
                                "struct '" + def.name + "' has a recursive layout involving payload enum '" +
                                    nested.name + "' through field '" + field.name + "'");
                }
                ok = false;
                continue;
            }
            if (nestedState == 3) {
                ok = false;
                continue;
            }
            if (!computeEnumLayout(nested)) {
                ok = false;
                continue;
            }
            align = nested.align;
        } else if (leaf.kind == Type::Kind::Delegate) {
            align = 8;
        } else {
            align = valueSize(leaf);
        }
        const auto size = valueSize(field.type);
        if (align == 0 || size > 0x7FFFFFFFu) {
            ok = false;
            continue;
        }
        offset = (offset + align - 1) & ~(static_cast<std::uint64_t>(align) - 1);
        if (offset + size > 0x7FFFFFFFULL) {
            reportError(field.loc, "E0319", "struct field '" + field.name + "' overflows the supported layout size");
            ok = false;
            continue;
        }
        field.offset = static_cast<std::uint32_t>(offset);
        if (program_.isMove(field.type)) def.ownedFields.push_back(&field - def.fields.data());
        offset += size;
        if (align > maxAlign) maxAlign = align;
    }
    if (ok) {
        const std::uint64_t total = (offset + maxAlign - 1) & ~(static_cast<std::uint64_t>(maxAlign) - 1);
        if (total > 0x7FFFFFFFULL) {
            reportError(def.loc, "E0319", "struct '" + def.name + "' overflows the supported layout size");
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
    layoutActive_.pop_back();
    structLayoutState_[static_cast<std::size_t>(id)] = ok ? 2 : 3;
    if (!ok && def.templateOrigin >= 0) {
        for (auto& entry : structInstances_) {
            if (entry.second.structId == id) {
                entry.second.state = InstanceState::Failed;
                break;
            }
        }
    }
    return ok;
}

bool Sema::computeEnumLayout(EnumDef& def) {
    const int enumId = def.id;
    ensureLayoutStates();
    if (enumId < 0 || static_cast<std::size_t>(enumId) >= program_.enums.size()) return false;
    if (enumLayoutState_[static_cast<std::size_t>(enumId)] == 2) return true;
    if (enumLayoutState_[static_cast<std::size_t>(enumId)] == 3) return false;
    if (enumLayoutState_[static_cast<std::size_t>(enumId)] == 1) return false;
    if (!def.hasPayload) {
        if (def.size == 0) {
            def.size = 4;
            def.align = 4;
        }
        enumLayoutState_[static_cast<std::size_t>(enumId)] = 2;
        return true;
    }
    enumLayoutState_[static_cast<std::size_t>(enumId)] = 1;
    layoutActive_.push_back({true, enumId});
    std::uint32_t payloadAlign = 1;
    std::uint64_t unionEnd = 0;
    bool ok = true;
    for (auto& variant : def.variants) {
        variant.payloadOffsets.assign(variant.payloadTypes.size(), 0);
        std::uint64_t relative = 0;
        for (std::size_t i = 0; i < variant.payloadTypes.size(); ++i) {
            Type& payloadType = variant.payloadTypes[i];
            std::uint32_t align = 1;
            if (payloadType == Type::Error) {
                ok = false;
                continue;
            }
            const Type& leaf = arrayLeaf(payloadType);
            if (leaf.kind == Type::Kind::Struct) {
                const int fieldStructId = leaf.structId;
                ensureLayoutStates();
                if (fieldStructId < 0 || static_cast<std::size_t>(fieldStructId) >= program_.structs.size()) {
                    ok = false;
                    continue;
                }
                StructDef& nested = *program_.structs[static_cast<std::size_t>(fieldStructId)];
                const int nestedState = structLayoutState_[static_cast<std::size_t>(fieldStructId)];
                if (nestedState == 1) {
                    if (def.templateOrigin >= 0 || nested.templateOrigin >= 0) {
                        reportError(variant.loc, "E0506",
                                    "recursive generic instantiation involving payload enum '" +
                                        def.name + "'");
                    } else if (cycleInvolvesEnum({false, fieldStructId})) {
                        reportError(variant.loc, "E0428",
                                    "payload variant '" + def.name + "." + variant.name +
                                        "' has a recursive layout involving a payload enum");
                    } else {
                        reportError(variant.loc, "E0428",
                                    "payload variant '" + def.name + "." + variant.name +
                                        "' has a recursive layout");
                    }
                    ok = false;
                    continue;
                }
                if (nestedState == 3) {
                    ok = false;
                    continue;
                }
                if (!computeStructLayout(nested)) {
                    ok = false;
                    continue;
                }
                align = nested.align;
            } else if (leaf.kind == Type::Kind::PayloadEnum) {
                const int fieldEnumId = leaf.enumId;
                ensureLayoutStates();
                if (fieldEnumId < 0 || static_cast<std::size_t>(fieldEnumId) >= program_.enums.size()) {
                    ok = false;
                    continue;
                }
                EnumDef& nested = *program_.enums[static_cast<std::size_t>(fieldEnumId)];
                const int nestedState = enumLayoutState_[static_cast<std::size_t>(fieldEnumId)];
                if (nestedState == 1) {
                    if (def.templateOrigin >= 0 || nested.templateOrigin >= 0) {
                        reportError(variant.loc, "E0506",
                                    "recursive generic instantiation involving payload enum '" +
                                        def.name + "'");
                    } else {
                        reportError(variant.loc, "E0428",
                                    "payload variant '" + def.name + "." + variant.name +
                                        "' has a recursive layout involving payload enum '" + nested.name + "'");
                    }
                    ok = false;
                    continue;
                }
                if (nestedState == 3) {
                    ok = false;
                    continue;
                }
                if (!computeEnumLayout(nested)) {
                    ok = false;
                    continue;
                }
                align = nested.align;
            } else {
                align = valueSize(leaf);
            }
            if (payloadType != Type::Buffer && program_.isMove(payloadType)) {
                reportError(variant.loc, "E0426", "enum payload fields must be Copy values");
                ok = false;
                continue;
            }
            const auto size = valueSize(payloadType);
            if (align == 0 || size > 0x7FFFFFFFu) {
                ok = false;
                continue;
            }
            relative = (relative + align - 1) & ~(static_cast<std::uint64_t>(align) - 1);
            if (relative + size > 0x7FFFFFFFULL) {
                reportError(variant.loc, "E0427",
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
            reportError(def.loc, "E0427", "payload enum '" + def.name + "' overflows the supported layout size");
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
    layoutActive_.pop_back();
    enumLayoutState_[static_cast<std::size_t>(enumId)] = ok ? 2 : 3;
    if (!ok && def.templateOrigin >= 0) {
        for (auto& entry : enumInstances_) {
            if (entry.second.enumId == enumId) {
                entry.second.state = InstanceState::Failed;
                break;
            }
        }
    }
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
        if (field.type.kind == Type::Kind::Struct) {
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
    if (type.kind != Type::Kind::Struct) {
        reason = "type '" + typeName(type) + "' is not an allowed C ABI type";
        return false;
    }
    std::vector<int> active;
    std::vector<char> valid(program_.structs.size(), 0);
    return checkNumericStructFields(type.structId, "", active, valid, reason);
}

bool Sema::typeContainsDelegate(const Type& type, std::vector<int>& active) const {
    if (type.kind == Type::Kind::Delegate) return true;
    if (type.isArray()) return typeContainsDelegate(type.arrayElement(), active);
    if (type.kind != Type::Kind::Struct || type.structId < 0 ||
        static_cast<std::size_t>(type.structId) >= program_.structs.size()) {
        return false;
    }
    if (std::find(active.begin(), active.end(), type.structId) != active.end()) return false;
    active.push_back(type.structId);
    const StructDef& def = *program_.structs[static_cast<std::size_t>(type.structId)];
    bool found = false;
    for (const auto& field : def.fields) {
        if (typeContainsDelegate(field.type, active)) {
            found = true;
            break;
        }
    }
    active.pop_back();
    return found;
}

void Sema::resolveEnumPayloads() {
    const std::size_t originalEnumCount = program_.enums.size();
    for (std::size_t i = 0; i < originalEnumCount; ++i) {
        EnumDef& def = *program_.enums[i];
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
    for (std::size_t i = 0; i < originalEnumCount; ++i) {
        EnumDef& def = *program_.enums[i];
        for (auto& variant : def.variants) {
            if (variant.hasPayloadList && variant.payloadTypes.empty()) {
                reportError(variant.loc, "E0426", "payload variant '" + def.name + "." + variant.name +
                                                       "' must declare at least one payload type");
                continue;
            }
            for (auto& payloadType : variant.payloadTypes) {
                payloadType = resolveType(payloadType, def.namespaceName, def.usings, variant.loc,
                                          false, false);
                if (payloadType == Type::Error) continue;
                if (payloadType == Type::Void || payloadType == Type::Buffer) {
                    reportError(variant.loc, "E0426", "enum variant '" + def.name + "." + variant.name +
                                                           "' payload field cannot have type '" +
                                                           typeName(payloadType) + "'");
                } else if (payloadType.kind == Type::Kind::Delegate) {
                    reportError(variant.loc, "E0704",
                                "delegate type '" + typeName(payloadType) +
                                    "' is not supported in enum payload fields");
                    payloadType = Type::Error;
                } else if (!payloadType.isAggregate() && !payloadType.isEnum() &&
                           !(isNumeric(payloadType) || payloadType == Type::Bool || payloadType == Type::Str)) {
                    reportError(variant.loc, "E0426", "enum variant '" + def.name + "." + variant.name +
                                                           "' has disallowed payload type '" +
                                                           typeName(payloadType) + "'");
                }
            }
        }
    }
}

Type Sema::delegateTypeFor(int id) const {
    if (id < 0 || static_cast<std::size_t>(id) >= program_.delegates.size()) return Type::Error;
    const DelegateDef& def = *program_.delegates[static_cast<std::size_t>(id)];
    Type type = Type::delegateType(id, def.name);
    type.typeArgs = def.typeArgs;
    type.hasExplicitTypeArgs = false;
    return type;
}

bool Sema::validDelegateValueType(const Type& type, bool allowVoid) const {
    if (type == Type::Error) return false;
    if (type == Type::Void) return allowVoid;
    if (type == Type::Buffer) return false;
    if (type.isArray() || type.isTypeParam()) return false;
    if (type.kind == Type::Kind::Delegate) return type.delegateId >= 0 &&
        static_cast<std::size_t>(type.delegateId) < program_.delegates.size();
    if (isNumeric(type) || type == Type::Bool || type == Type::Str) return true;
    if (type.kind == Type::Kind::Struct && type.structId >= 0 &&
        static_cast<std::size_t>(type.structId) < program_.structs.size()) return true;
    if (type.isEnum() && type.enumId >= 0 &&
        static_cast<std::size_t>(type.enumId) < program_.enums.size()) return true;
    return false;
}

bool Sema::resolveDelegateSignature(DelegateDef& def) {
    bool ok = true;
    def.returnType = resolveType(def.returnType, def.namespaceName, def.usings, def.loc,
                                 false, false);
    if (def.returnType == Type::Error) {
        ok = false;
    } else if (!validDelegateValueType(def.returnType, true)) {
        reportError(def.loc, "E0700",
                    "delegate '" + def.name + "' has unsupported return type '" +
                        typeName(def.returnType) + "'");
        ok = false;
    }
    std::unordered_set<std::string> names;
    for (auto& param : def.params) {
        param.type = resolveType(param.type, def.namespaceName, def.usings, param.loc, false,
                                 false);
        if (param.mode != Mode::Value || param.isMut) {
            reportError(param.loc, "E0700",
                        "delegate parameter '" + param.name + "' must be passed by value");
            ok = false;
        }
        if (param.type == Type::Error) {
            ok = false;
        } else if (!validDelegateValueType(param.type, false)) {
            reportError(param.loc, "E0700",
                        "delegate parameter '" + param.name + "' has unsupported type '" +
                            typeName(param.type) + "'");
            ok = false;
        }
        if (param.name.empty() || !names.insert(param.name).second) {
            reportError(param.loc, "E0700",
                        "delegate '" + def.name + "' has a missing or duplicate parameter name");
            ok = false;
        }
    }
    return ok;
}

void Sema::resolveDelegates() {
    const std::size_t originalCount = program_.delegates.size();
    for (std::size_t i = 0; i < originalCount; ++i) {
        DelegateDef& def = *program_.delegates[i];
        def.id = static_cast<int>(i);
        const std::string key = qualifyName(def.namespaceName, def.name);
        if (const auto it = delegates_.find(key); it == delegates_.end() || it->second != def.id) {
            continue;
        }
        bool invalid = false;
        if (structs_.contains(key) || enums_.contains(key) || interfaces_.contains(key) ||
            functions_.contains(key) || structTemplateIndices_.contains(key) ||
            enumTemplateIndices_.contains(key) || functionTemplateIndices_.contains(key) ||
            delegateTemplateIndices_.contains(key) || isBuiltin(key) ||
            isBuiltinTypeName(def.name)) {
            reportError(def.loc, "E0700",
                        "delegate '" + def.name + "' conflicts with an existing symbol");
            invalid = true;
        }
        for (const auto& c : program_.constants) {
            if (c && qualifyName(c->namespaceName, c->name) == key) {
                reportError(def.loc, "E0700",
                            "delegate '" + def.name + "' conflicts with a constant");
                invalid = true;
                break;
            }
        }
        if (!resolveDelegateSignature(def)) invalid = true;
        (void)invalid;
    }
}

std::string Sema::operatorDisplayName(TokenKind op) const {
    return opSpelling(op);
}

std::string Sema::operatorKindName(TokenKind op, std::size_t arity) const {
    switch (op) {
        case TokenKind::Plus:
            return arity == 2 ? "Add" : "";
        case TokenKind::Minus:
            return arity == 1 ? "Neg" : (arity == 2 ? "Sub" : "");
        case TokenKind::Star:
            return arity == 2 ? "Mul" : "";
        case TokenKind::Slash:
            return arity == 2 ? "Div" : "";
        case TokenKind::Percent:
            return arity == 2 ? "Mod" : "";
        case TokenKind::EqEq:
            return arity == 2 ? "Eq" : "";
        case TokenKind::BangEq:
            return arity == 2 ? "Ne" : "";
        case TokenKind::Lt:
            return arity == 2 ? "Lt" : "";
        case TokenKind::Le:
            return arity == 2 ? "Le" : "";
        case TokenKind::Gt:
            return arity == 2 ? "Gt" : "";
        case TokenKind::Ge:
            return arity == 2 ? "Ge" : "";
        case TokenKind::Amp:
            return arity == 2 ? "BitAnd" : "";
        case TokenKind::Pipe:
            return arity == 2 ? "BitOr" : "";
        case TokenKind::Caret:
            return arity == 2 ? "BitXor" : "";
        case TokenKind::LtLt:
            return arity == 2 ? "Shl" : "";
        case TokenKind::GtGt:
            return arity == 2 ? "Shr" : "";
        case TokenKind::Bang:
            return arity == 1 ? "Not" : "";
        case TokenKind::Tilde:
            return arity == 1 ? "BitNot" : "";
        case TokenKind::As:
            return arity == 1 ? "As" : "";
        default:
            return "";
    }
}

std::string Sema::operatorSignatureKey(const std::string& kind,
                                       const std::vector<Type>& operands,
                                       const Type* target) const {
    std::string key = kind;
    for (const Type& operand : operands) {
        key += "|";
        key += encodeConcreteTypeMangle(operand, program_);
    }
    if (target) {
        key += "|as|";
        key += encodeConcreteTypeMangle(*target, program_);
    }
    return key;
}

bool Sema::isOperatorValueType(const Type& type) const {
    if (type == Type::Error || type == Type::Void || type == Type::Buffer ||
        type.kind == Type::Kind::Delegate || type.isTypeParam() || type.isArray()) {
        return false;
    }
    if (isNumeric(type) || type == Type::Bool || type == Type::Str) return true;
    if (type.kind == Type::Kind::Struct && type.structId >= 0 &&
        static_cast<std::size_t>(type.structId) < program_.structs.size()) {
        return true;
    }
    if (type.isEnum() && type.enumId >= 0 &&
        static_cast<std::size_t>(type.enumId) < program_.enums.size()) {
        return true;
    }
    return false;
}

bool Sema::isConversionEndpointType(const Type& type) const {
    return isOperatorValueType(type);
}

bool Sema::resolveEquality(Expr& e, const Type& type, bool inequality) {
    e.equalityBindings.clear();
    auto addBinding = [&](const Type& nominal, int functionIndex, bool negated) {
        for (auto& binding : e.equalityBindings) {
            if (binding.type == nominal) {
                binding.functionIndex = functionIndex;
                binding.negated = negated;
                return;
            }
        }
        EqualityOpBinding binding;
        binding.type = nominal;
        binding.functionIndex = functionIndex;
        binding.negated = negated;
        e.equalityBindings.push_back(std::move(binding));
    };
    std::vector<int> activeStructs;
    std::vector<int> activeEnums;
    std::function<bool(const Type&)> resolve = [&](const Type& t) -> bool {
        if (t == Type::Error) return true;
        if (t.isArray()) return resolve(t.arrayElement());
        if (t == Type::Str || t == Type::Bool || isNumeric(t) ||
            t.kind == Type::Kind::Enum) {
            return true;
        }
        if (t.kind == Type::Kind::Struct || t.isPayloadEnum()) {
            if (currentFunction_) {
                if (inequality) {
                    const OperatorLookup ne =
                        lookupOperator("Ne", {t, t}, nullptr, *currentFunction_);
                    if (ne.status == OperatorLookup::Status::Found) {
                        addBinding(t, ne.functionIndex, true);
                        return true;
                    }
                    if (ne.status == OperatorLookup::Status::Ambiguous) {
                        reportError(e.loc, "E0482",
                                    "ambiguous operator '!=' for operands '" + typeName(t) +
                                        "', '" + typeName(t) + "'");
                        return false;
                    }
                    if (ne.status == OperatorLookup::Status::Private) {
                        reportError(e.loc, "E0404", "operator '!=' is private");
                        return false;
                    }
                }
                const OperatorLookup eq =
                    lookupOperator("Eq", {t, t}, nullptr, *currentFunction_);
                if (eq.status == OperatorLookup::Status::Found) {
                    addBinding(t, eq.functionIndex, false);
                    return true;
                }
                if (eq.status == OperatorLookup::Status::Ambiguous) {
                    reportError(e.loc, "E0482",
                                "ambiguous operator '==' for operands '" + typeName(t) +
                                    "', '" + typeName(t) + "'");
                    return false;
                }
                if (eq.status == OperatorLookup::Status::Private) {
                    reportError(e.loc, "E0404", "operator '==' is private");
                    return false;
                }
            }
            if (t.kind == Type::Kind::Struct) {
                if (t.structId < 0 ||
                    static_cast<std::size_t>(t.structId) >= program_.structs.size()) {
                    reportError(e.loc, "E0313",
                                "structural equality does not support values of type '" +
                                    typeName(t) + "'");
                    return false;
                }
                const StructDef& def =
                    *program_.structs[static_cast<std::size_t>(t.structId)];
                if (std::find(activeStructs.begin(), activeStructs.end(), t.structId) !=
                    activeStructs.end()) {
                    // Layout validation already reported E0317/E0428/E0506; stop
                    // recursing instead of adding a misleading equality error.
                    return true;
                }
                activeStructs.push_back(t.structId);
                for (const auto& field : def.fields) {
                    if (!resolve(field.type)) {
                        activeStructs.pop_back();
                        return false;
                    }
                }
                activeStructs.pop_back();
                return true;
            }
            if (t.enumId < 0 ||
                static_cast<std::size_t>(t.enumId) >= program_.enums.size()) {
                reportError(e.loc, "E0313",
                            "structural equality does not support values of type '" +
                                typeName(t) + "'");
                return false;
            }
            const EnumDef& def = *program_.enums[static_cast<std::size_t>(t.enumId)];
            if (std::find(activeEnums.begin(), activeEnums.end(), t.enumId) !=
                activeEnums.end()) {
                return true;
            }
            activeEnums.push_back(t.enumId);
            for (const auto& variant : def.variants) {
                for (const Type& payload : variant.payloadTypes) {
                    if (!resolve(payload)) {
                        activeEnums.pop_back();
                        return false;
                    }
                }
            }
            activeEnums.pop_back();
            return true;
        }
        reportError(e.loc, "E0313",
                    "structural equality does not support values of type '" + typeName(t) +
                        "'");
        return false;
    };
    return resolve(type);
}

void Sema::resolveOperators() {
    for (auto& up : program_.operators) {
        if (!up) continue;
        OperatorDef& def = *up;
        if (!def.body) continue;
        const std::string display = def.op == TokenKind::As ? "as" : opSpelling(def.op);
        if (!def.typeParams.empty()) {
            reportError(def.loc, "E0480", "operator '" + display + "' cannot be generic");
            continue;
        }
        def.returnType = resolveType(def.returnType, def.namespaceName, def.usings, def.loc,
                                     false, false);
        for (auto& param : def.params) {
            param.type = resolveType(param.type, def.namespaceName, def.usings, param.loc, false,
                                     false);
        }
        const std::string kind = operatorKindName(def.op, def.params.size());
        if (kind.empty()) {
            reportError(def.loc, "E0480", "invalid operator selector or parameter count for '" +
                                               display + "'");
            continue;
        }
        bool ok = true;
        for (const auto& param : def.params) {
            if (param.mode != Mode::Value || param.isMut) {
                reportError(param.loc, "E0480",
                            "operator '" + display + "' parameters must be passed by value");
                ok = false;
            }
            if (param.type == Type::Error) {
                ok = false;
            } else if (!isOperatorValueType(param.type)) {
                if (kind == "As") {
                    reportError(param.loc, "E0481",
                                "conversion operator 'as' has unsupported source type '" +
                                    typeName(param.type) + "'");
                } else {
                    reportError(param.loc, "E0480",
                                "operator '" + display + "' has unsupported parameter type '" +
                                    typeName(param.type) + "'");
                }
                ok = false;
            }
        }
        if (def.returnType == Type::Error) {
            ok = false;
        } else if (kind == "As") {
            if (!isConversionEndpointType(def.returnType)) {
                reportError(def.loc, "E0481",
                            "conversion operator 'as' has unsupported target type '" +
                                typeName(def.returnType) + "'");
                ok = false;
            }
        } else if (!isOperatorValueType(def.returnType)) {
            reportError(def.loc, "E0480",
                        "operator '" + display + "' has unsupported return type '" +
                            typeName(def.returnType) + "'");
            ok = false;
        }
        const bool comparison = kind == "Eq" || kind == "Ne" || kind == "Lt" ||
                                kind == "Le" || kind == "Gt" || kind == "Ge";
        if (comparison && def.returnType != Type::Error && def.returnType != Type::Bool) {
            reportError(def.loc, "E0480", "comparison operator '" + display +
                                               "' must return 'bool'");
            ok = false;
        }
        if (ok) {
            if (kind == "As") {
                const Type& source = def.params[0].type;
                if (!isConversionEndpointType(source)) {
                    reportError(def.loc, "E0481",
                                "conversion operator 'as' has unsupported source type '" +
                                    typeName(source) + "'");
                    ok = false;
                } else if (!isNominalType(source) && !isNominalType(def.returnType)) {
                    reportError(def.loc, "E0481",
                                "conversion operator 'as' requires a user-defined nominal source or target");
                    ok = false;
                }
            } else {
                bool hasNominal = false;
                for (const auto& param : def.params) {
                    if (isNominalType(param.type)) hasNominal = true;
                }
                if (!hasNominal) {
                    reportError(def.loc, "E0481",
                                "operator '" + display +
                                    "' requires at least one user-defined nominal operand");
                    ok = false;
                }
            }
        }
        if (!ok) continue;
        std::vector<Type> operandTypes;
        for (const auto& param : def.params) operandTypes.push_back(param.type);
        const Type* target = kind == "As" ? &def.returnType : nullptr;
        const std::string sigKey = operatorSignatureKey(kind, operandTypes, target);
        bool duplicate = false;
        for (const auto& existing : operators_) {
            if (existing.sigKey == sigKey && existing.namespaceName == def.namespaceName) {
                reportError(def.loc, "E0482",
                            "duplicate operator '" + display + "' for the same operand types");
                duplicate = true;
                break;
            }
        }
        if (duplicate) continue;
        std::string name = "$op$" + kind;
        if (kind == "As") {
            name += "$" + encodeConcreteTypeMangle(def.returnType, program_);
        }
        for (const auto& operand : operandTypes) {
            name += "$" + encodeConcreteTypeMangle(operand, program_);
        }
        const std::string key = qualifyName(def.namespaceName, name);
        if (functions_.contains(key)) {
            reportError(def.loc, "E0482", "operator symbol '" + key + "' conflicts");
            continue;
        }
        auto fn = std::make_unique<Function>();
        fn->name = name;
        fn->namespaceName = def.namespaceName;
        fn->usings = def.usings;
        fn->isPublic = def.isPublic;
        fn->returnType = def.returnType;
        fn->params = std::move(def.params);
        fn->body = std::move(def.body);
        fn->loc = def.loc;
        const int functionIndex = static_cast<int>(program_.functions.size());
        program_.functions.push_back(std::move(fn));
        functions_[key] = functionIndex;
        OperatorInfo info;
        info.functionIndex = functionIndex;
        info.namespaceName = def.namespaceName;
        info.kind = kind;
        info.spelling = display;
        info.sigKey = sigKey;
        info.qualifiedName = key;
        info.isPublic = def.isPublic;
        info.isConversion = kind == "As";
        const int infoIndex = static_cast<int>(operators_.size());
        operators_.push_back(std::move(info));
        operatorsBySig_[sigKey].push_back(infoIndex);
    }
}

bool Sema::hasOperatorKind(const std::string& kind) const {
    for (const auto& info : operators_) {
        if (info.kind == kind) return true;
    }
    return false;
}

Sema::OperatorLookup Sema::lookupOperator(const std::string& kind,
                                         const std::vector<Type>& operands,
                                         const Type* target,
                                         const Function& caller) const {
    OperatorLookup result;
    const std::string sigKey = operatorSignatureKey(kind, operands, target);
    const auto it = operatorsBySig_.find(sigKey);
    if (it == operatorsBySig_.end()) return result;
    std::vector<int> current;
    std::vector<int> imported;
    std::vector<int> hiddenPrivate;
    for (const int entryIndex : it->second) {
        if (entryIndex < 0 || static_cast<std::size_t>(entryIndex) >= operators_.size()) continue;
        const OperatorInfo& info = operators_[static_cast<std::size_t>(entryIndex)];
        if (info.namespaceName == caller.namespaceName) {
            current.push_back(info.functionIndex);
            continue;
        }
        bool importedNamespace = false;
        for (const auto& u : caller.usings) {
            if (u.kind == UsingKind::Namespace && u.target == info.namespaceName) {
                importedNamespace = true;
                break;
            }
        }
        if (!importedNamespace) continue;
        if (info.isPublic) imported.push_back(info.functionIndex);
        else hiddenPrivate.push_back(info.functionIndex);
    }
    if (current.size() > 1) {
        result.status = OperatorLookup::Status::Ambiguous;
        return result;
    }
    if (current.size() == 1) {
        result.status = OperatorLookup::Status::Found;
        result.functionIndex = current.front();
        return result;
    }
    if (imported.size() > 1) {
        result.status = OperatorLookup::Status::Ambiguous;
        return result;
    }
    if (imported.size() == 1) {
        result.status = OperatorLookup::Status::Found;
        result.functionIndex = imported.front();
        return result;
    }
    if (!hiddenPrivate.empty()) {
        result.status = OperatorLookup::Status::Private;
        return result;
    }
    return result;
}

Type Sema::finishOperatorCall(Expr& out, int functionIndex,
                              std::vector<std::unique_ptr<Expr>> operands,
                              const std::string& display, SourceLoc loc,
                              bool operandsChecked) {
    if (functionIndex < 0 ||
        static_cast<std::size_t>(functionIndex) >= program_.functions.size()) {
        return Type::Error;
    }
    const Function& fn = *program_.functions[static_cast<std::size_t>(functionIndex)];
    Expr call;
    call.kind = Expr::Kind::Call;
    call.loc = loc;
    call.name = fn.name;
    call.symbol = functionIndex;
    call.type = fn.returnType;
    call.args = std::move(operands);
    std::unordered_map<int, Mode> borrows;
    for (std::size_t i = 0; i < call.args.size(); ++i) {
        const bool hasParam = i < fn.params.size();
        checkArgument(*call.args[i], hasParam, hasParam ? fn.params[i].type : Type::Error,
                      hasParam ? fn.params[i].mode : Mode::Value, display, borrows, false,
                      operandsChecked);
    }
    out = std::move(call);
    return fn.returnType;
}

Type Sema::checkUnaryWithOperators(Expr& e, Type expected) {
    if (!e.a) return Type::Error;
    if (e.op == TokenKind::Minus && e.a->kind == Expr::Kind::IntLit) {
        const Type target = isInteger(expected) ? expected : Type::I32;
        if (e.a->intOverflow || !checkIntLiteralRange(*e.a, target, true)) {
            reportError(e.loc, "E0302",
                        std::string("integer literal out of range for '") + typeName(target) + "'");
            return Type::Error;
        }
        e.a->type = target;
        return target;
    }
    const TokenKind op = e.op;
    Type t = checkExpr(*e.a, Type::Error);
    const bool nominal = isNominalType(t);
    if (nominal) {
        const std::string kind = operatorKindName(op, 1);
        if (!kind.empty()) {
            const OperatorLookup lookup = lookupOperator(kind, {t}, nullptr, *currentFunction_);
            if (lookup.status == OperatorLookup::Status::Found) {
                std::vector<std::unique_ptr<Expr>> operands;
                operands.push_back(std::move(e.a));
                return finishOperatorCall(e, lookup.functionIndex, std::move(operands),
                                          operatorDisplayName(op), e.loc, true);
            }
            if (lookup.status == OperatorLookup::Status::Ambiguous) {
                reportError(e.loc, "E0482",
                            "ambiguous unary operator '" + operatorDisplayName(op) +
                                "' for operand type '" + typeName(t) + "'");
                return Type::Error;
            }
            if (lookup.status == OperatorLookup::Status::Private) {
                reportError(e.loc, "E0404",
                            "unary operator '" + operatorDisplayName(op) + "' is private");
                return Type::Error;
            }
        }
    }
    if (op == TokenKind::Bang) {
        if (t != Type::Bool && t != Type::Error) {
            reportError(e.a->loc, "E0310",
                        std::string("type mismatch: expected 'bool', found '") +
                            typeName(t) + "'");
        }
        return Type::Bool;
    }
    Type resultType = t;
    if (t != Type::Error && isNumeric(expected) && t != expected) {
        if (isUntypedNumericExpr(*e.a)) {
            resultType = checkExpr(*e.a, expected);
        } else {
            reportError(e.a->loc, "E0310",
                        std::string("type mismatch: expected '") + typeName(expected) +
                            "', found '" + typeName(t) + "'");
        }
    }
    if (resultType != Type::Error &&
        !(op == TokenKind::Tilde ? isInteger(resultType) : isNumeric(resultType))) {
        const bool enumOperand = resultType.isPayloadEnum();
        std::string message = enumOperand ? "operator '" : "unary operator '";
        message += opSpelling(op);
        if (enumOperand) message += "' cannot be applied to enum operands";
        else message += "' cannot be applied to '" + typeName(resultType) + "'";
        reportError(e.loc, enumOperand ? "E0311" : "E0312", message);
        return Type::Error;
    }
    return resultType;
}

Type Sema::checkBinaryWithOperators(Expr& e, Type expected) {
    if (!e.a || !e.b) return Type::Error;
    const TokenKind op = e.op;
    const bool equality = op == TokenKind::EqEq || op == TokenKind::BangEq;
    const bool comparison = op == TokenKind::Lt || op == TokenKind::Le ||
                            op == TokenKind::Gt || op == TokenKind::Ge;
    const bool numericOp = comparison || op == TokenKind::Plus || op == TokenKind::Minus ||
                           op == TokenKind::Star || op == TokenKind::Slash;
    const std::string spelling = opSpelling(op);
    Type lhs = Type::Error;
    Type rhs = Type::Error;
    if (equality && isArrayLiteral(*e.a) && !isArrayLiteral(*e.b)) {
        rhs = checkExpr(*e.b, Type::Error);
        lhs = checkExpr(*e.a, rhs.isArray() ? rhs : Type::Error);
    } else if (equality && isArrayLiteral(*e.b) && !isArrayLiteral(*e.a)) {
        lhs = checkExpr(*e.a, Type::Error);
        rhs = checkExpr(*e.b, lhs.isArray() ? lhs : Type::Error);
    } else {
        lhs = checkExpr(*e.a, Type::Error);
        rhs = checkExpr(*e.b, Type::Error);
    }
    if (lhs == Type::Error || rhs == Type::Error) {
        return (equality || comparison) ? Type::Bool : Type::Error;
    }
    const bool anyNominal = isNominalType(lhs) || isNominalType(rhs);
    const bool bothSameScalarEnum = lhs.isEnum() && !lhs.isPayloadEnum() && lhs == rhs;

    auto adaptOperand = [&](Expr& operand, Type current, Type target) {
        if (current == Type::Error || current == target) return;
        if (isUntypedNumericExpr(operand)) {
            checkExpr(operand, target);
        } else {
            reportError(operand.loc, "E0310",
                        std::string("type mismatch: expected '") + typeName(target) +
                            "', found '" + typeName(current) + "'");
        }
    };

    if (equality) {
        if (anyNominal && !bothSameScalarEnum) {
            std::vector<std::unique_ptr<Expr>> operands;
            const std::string kind = op == TokenKind::EqEq ? "Eq" : "Ne";
            const OperatorLookup direct =
                lookupOperator(kind, {lhs, rhs}, nullptr, *currentFunction_);
            if (direct.status == OperatorLookup::Status::Found) {
                operands.push_back(std::move(e.a));
                operands.push_back(std::move(e.b));
                return finishOperatorCall(e, direct.functionIndex, std::move(operands),
                                          spelling, e.loc, true);
            }
            if (direct.status == OperatorLookup::Status::Ambiguous) {
                reportError(e.loc, "E0482",
                            "ambiguous operator '" + spelling + "' for operands '" +
                                typeName(lhs) + "', '" + typeName(rhs) + "'");
                return Type::Error;
            }
            if (direct.status == OperatorLookup::Status::Private) {
                reportError(e.loc, "E0404", "operator '" + spelling + "' is private");
                return Type::Error;
            }
            if (op == TokenKind::BangEq) {
                const OperatorLookup derived =
                    lookupOperator("Eq", {lhs, rhs}, nullptr, *currentFunction_);
                if (derived.status == OperatorLookup::Status::Found) {
                    Expr inner;
                    inner.loc = e.loc;
                    std::vector<std::unique_ptr<Expr>> operands;
                    operands.push_back(std::move(e.a));
                    operands.push_back(std::move(e.b));
                    finishOperatorCall(inner, derived.functionIndex, std::move(operands),
                                       "==", e.loc, true);
                    Expr outer;
                    outer.kind = Expr::Kind::Unary;
                    outer.loc = e.loc;
                    outer.op = TokenKind::Bang;
                    outer.type = Type::Bool;
                    outer.a = std::make_unique<Expr>(std::move(inner));
                    e = std::move(outer);
                    return Type::Bool;
                }
                if (derived.status == OperatorLookup::Status::Ambiguous) {
                    reportError(e.loc, "E0482",
                                "ambiguous operator '==' for operands '" + typeName(lhs) +
                                    "', '" + typeName(rhs) + "'");
                    return Type::Error;
                }
                if (derived.status == OperatorLookup::Status::Private) {
                    reportError(e.loc, "E0404", "operator '==' is private");
                    return Type::Error;
                }
            }
            Type target = lhs;
            if (lhs != rhs) {
                if (isUntypedNumericExpr(*e.a)) {
                    target = rhs;
                    adaptOperand(*e.a, lhs, rhs);
                } else {
                    adaptOperand(*e.b, rhs, lhs);
                }
            }
            if (target.isAggregate() && program_.isMove(target)) {
                reportError(e.loc, "E0703", "equality requires Copy values");
            } else if (target != Type::Error) {
                resolveEquality(e, target, op == TokenKind::BangEq);
            }
            return Type::Bool;
        }
        Type target = lhs;
        if (isUntypedNumericExpr(*e.a)) {
            target = rhs;
            adaptOperand(*e.a, lhs, rhs);
        } else {
            adaptOperand(*e.b, rhs, lhs);
        }
        if (target.isAggregate() && program_.isMove(target)) {
            reportError(e.loc, "E0703", "equality requires Copy values");
        } else if (target == Type::Str) {
            e.kind = Expr::Kind::Call;
            e.builtin = op == TokenKind::EqEq ? "$Str.Equal" : "$Str.NotEqual";
            e.args.push_back(std::move(e.a));
            e.args.push_back(std::move(e.b));
        } else if (target != Type::Error) {
            resolveEquality(e, target, op == TokenKind::BangEq);
        }
        return Type::Bool;
    }

    if (anyNominal) {
        const std::string kind = operatorKindName(op, 2);
        if (!kind.empty()) {
            const OperatorLookup lookup =
                lookupOperator(kind, {lhs, rhs}, nullptr, *currentFunction_);
            if (lookup.status == OperatorLookup::Status::Found) {
                std::vector<std::unique_ptr<Expr>> operands;
                operands.push_back(std::move(e.a));
                operands.push_back(std::move(e.b));
                return finishOperatorCall(e, lookup.functionIndex, std::move(operands),
                                          spelling, e.loc, true);
            }
            if (lookup.status == OperatorLookup::Status::Ambiguous) {
                reportError(e.loc, "E0482",
                            "ambiguous operator '" + spelling + "' for operands '" +
                                typeName(lhs) + "', '" + typeName(rhs) + "'");
                return Type::Error;
            }
            if (lookup.status == OperatorLookup::Status::Private) {
                reportError(e.loc, "E0404", "operator '" + spelling + "' is private");
                return Type::Error;
            }
        }
        const bool enumOperand = lhs.isEnum() || rhs.isEnum();
        if (enumOperand) {
            reportError(e.loc, "E0311", std::string("operator '") + spelling +
                                                "' cannot be applied to enum operands");
        } else {
            reportError(e.loc, "E0311", std::string("operator '") + spelling +
                                                (numericOp ? "' requires numeric operands"
                                                           : "' requires integer operands"));
        }
        return Type::Error;
    }

    Type target = lhs;
    if (!comparison && isNumeric(expected)) {
        target = expected;
        adaptOperand(*e.a, lhs, target);
        adaptOperand(*e.b, rhs, target);
    } else if (isUntypedNumericExpr(*e.a)) {
        target = rhs;
        adaptOperand(*e.a, lhs, rhs);
    } else {
        adaptOperand(*e.b, rhs, lhs);
    }
    const bool enumOperand = e.a->type.isEnum() || e.b->type.isEnum();
    if (target != Type::Error && enumOperand) {
        reportError(e.loc, "E0311", std::string("operator '") + spelling +
                                            "' cannot be applied to enum operands");
        return Type::Error;
    }
    if (target != Type::Error && !(numericOp ? isNumeric(target) : isInteger(target))) {
        reportError(e.loc, "E0311", std::string("operator '") + spelling +
                                            (numericOp ? "' requires numeric operands"
                                                       : "' requires integer operands"));
        return Type::Error;
    }
    return comparison ? Type::Bool : target;
}

bool Sema::isPureFieldChain(const Expr* expr) const {
    if (!expr) return false;
    if (expr->kind == Expr::Kind::Var) return true;
    if (expr->kind == Expr::Kind::Member) return isPureFieldChain(expr->a.get());
    return false;
}

bool Sema::clonePlaceExpr(const Expr& src, std::unique_ptr<Expr>& out) const {
    if (src.kind == Expr::Kind::Var) {
        auto e = std::make_unique<Expr>();
        e->kind = Expr::Kind::Var;
        e->loc = src.loc;
        e->name = src.name;
        out = std::move(e);
        return true;
    }
    if (src.kind == Expr::Kind::Member) {
        if (!src.a) return false;
        std::unique_ptr<Expr> base;
        if (!clonePlaceExpr(*src.a, base)) return false;
        auto e = std::make_unique<Expr>();
        e->kind = Expr::Kind::Member;
        e->loc = src.loc;
        e->name = src.name;
        e->a = std::move(base);
        out = std::move(e);
        return true;
    }
    return false;
}

bool Sema::tryUserCompoundAssign(Expr& e, const Type& lhsType, bool fieldTarget,
                                 Type& actualOut) {
    if (e.op == TokenKind::Eq || lhsType == Type::Error || !isNominalType(lhsType)) {
        return false;
    }
    std::string kind;
    std::string spelling;
    switch (e.op) {
        case TokenKind::PlusEq: kind = "Add"; spelling = "+"; break;
        case TokenKind::MinusEq: kind = "Sub"; spelling = "-"; break;
        case TokenKind::StarEq: kind = "Mul"; spelling = "*"; break;
        case TokenKind::SlashEq: kind = "Div"; spelling = "/"; break;
        case TokenKind::PercentEq: kind = "Mod"; spelling = "%"; break;
        case TokenKind::AmpEq: kind = "BitAnd"; spelling = "&"; break;
        case TokenKind::PipeEq: kind = "BitOr"; spelling = "|"; break;
        case TokenKind::CaretEq: kind = "BitXor"; spelling = "^"; break;
        case TokenKind::LtLtEq: kind = "Shl"; spelling = "<<"; break;
        case TokenKind::GtGtEq: kind = "Shr"; spelling = ">>"; break;
        default: return false;
    }
    if (program_.isMove(lhsType)) {
        reportError(e.loc, "E0481", "compound assignment requires a Copy value");
        if (e.b) checkExpr(*e.b, Type::Error);
        actualOut = Type::Error;
        return true;
    }
    if (fieldTarget && !isPureFieldChain(e.a.get())) {
        reportError(e.loc, "E0481",
                    "compound assignment requires a pure field path rooted at a local, parameter, or 'this'");
        if (e.b) checkExpr(*e.b, Type::Error);
        actualOut = Type::Error;
        return true;
    }
    if (!e.b) {
        actualOut = Type::Error;
        return true;
    }
    const Type rhsType = checkExpr(*e.b, Type::Error);
    if (rhsType == Type::Error) {
        actualOut = Type::Error;
        return true;
    }
    const OperatorLookup lookup = lookupOperator(kind, {lhsType, rhsType}, nullptr, *currentFunction_);
    if (lookup.status == OperatorLookup::Status::Found) {
        if (lookup.functionIndex < 0 ||
            static_cast<std::size_t>(lookup.functionIndex) >= program_.functions.size()) {
            actualOut = Type::Error;
            return true;
        }
        const Function& fn = *program_.functions[static_cast<std::size_t>(lookup.functionIndex)];
        if (fn.returnType != lhsType) {
            reportError(e.loc, "E0310",
                        std::string("type mismatch: expected '") + typeName(lhsType) +
                            "', found '" + typeName(fn.returnType) + "'");
            actualOut = Type::Error;
            return true;
        }
        std::unique_ptr<Expr> read;
        if (!clonePlaceExpr(*e.a, read)) {
            reportError(e.loc, "E0481", "compound assignment requires a pure field path");
            actualOut = Type::Error;
            return true;
        }
        checkExpr(*read, Type::Error);
        if (read->type != lhsType) {
            actualOut = Type::Error;
            return true;
        }
        Expr call;
        std::vector<std::unique_ptr<Expr>> operands;
        operands.push_back(std::move(read));
        operands.push_back(std::move(e.b));
        finishOperatorCall(call, lookup.functionIndex, std::move(operands), spelling, e.loc, true);
        e.b = std::make_unique<Expr>(std::move(call));
        e.op = TokenKind::Eq;
        actualOut = lhsType;
        return true;
    }
    if (lookup.status == OperatorLookup::Status::Ambiguous) {
        reportError(e.loc, "E0482",
                    "ambiguous operator '" + spelling + "' for operands '" + typeName(lhsType) +
                        "', '" + typeName(rhsType) + "'");
        actualOut = Type::Error;
        return true;
    }
    if (lookup.status == OperatorLookup::Status::Private) {
        reportError(e.loc, "E0404", "operator '" + spelling + "' is private");
        actualOut = Type::Error;
        return true;
    }
    const bool integerOnly = e.op == TokenKind::PercentEq || e.op == TokenKind::AmpEq ||
                             e.op == TokenKind::PipeEq || e.op == TokenKind::CaretEq ||
                             e.op == TokenKind::LtLtEq || e.op == TokenKind::GtGtEq;
    if (fieldTarget) {
        reportError(e.loc, "E0323", "compound assignment is not supported on fields");
    } else if (integerOnly) {
        reportError(e.loc, "E0323", std::string("'") + opSpelling(e.op) +
                                        "' requires an integer variable");
    } else {
        reportError(e.loc, "E0323", "compound assignment requires a numeric variable");
    }
    if (rhsType != lhsType) {
        reportError(e.b->loc, "E0310",
                    std::string("type mismatch: expected '") + typeName(lhsType) +
                        "', found '" + typeName(rhsType) + "'");
    }
    actualOut = lhsType;
    return true;
}

Type Sema::checkCastWithOperators(Expr& e) {
    const Type source = e.a ? checkExpr(*e.a, Type::Error) : Type::Error;
    if (currentFunction_ && e.castType.kind == Type::Kind::Struct &&
        e.castType.structId < 0 && !e.castType.name.empty()) {
        if (isUnqualifiedAlias(e.castType.name, currentFunction_->usings)) {
            reportError(e.loc, "E0474",
                        "namespace alias '" + e.castType.name +
                            "' cannot be used as an unqualified type");
            return Type::Error;
        }
        const InterfaceLookup iface = lookupInterface(
            e.castType.name, currentFunction_->namespaceName, currentFunction_->usings);
        if (iface.status == InterfaceLookup::Status::Found ||
            iface.status == InterfaceLookup::Status::Ambiguous) {
            reportError(e.loc, "E0234",
                        "interface '" + e.castType.name +
                            "' cannot be used as a cast target in this milestone");
            return Type::Error;
        }
        if (iface.status == InterfaceLookup::Status::Private) {
            reportError(e.loc, "E0404", "interface '" + e.castType.name + "' is private");
            return Type::Error;
        }
    }
    Type target = e.castType;
    if (currentFunction_ && target.kind == Type::Kind::Struct && target.structId < 0) {
        target = resolveType(target, currentFunction_->namespaceName,
                             currentFunction_->usings, e.loc);
    }
    if (source != Type::Error && target != Type::Error && isNumeric(source) &&
        isNumeric(target)) {
        e.castType = target;
        return target;
    }
    if (currentFunction_ && source != Type::Error && target != Type::Error &&
        isConversionEndpointType(source) && isConversionEndpointType(target) &&
        (isNominalType(source) || isNominalType(target))) {
        const OperatorLookup lookup =
            lookupOperator("As", {source}, &target, *currentFunction_);
        if (lookup.status == OperatorLookup::Status::Found) {
            std::vector<std::unique_ptr<Expr>> operands;
            operands.push_back(std::move(e.a));
            return finishOperatorCall(e, lookup.functionIndex, std::move(operands), "as",
                                      e.loc, true);
        }
        if (lookup.status == OperatorLookup::Status::Ambiguous) {
            reportError(e.loc, "E0483",
                        "ambiguous explicit conversion from '" + typeName(source) + "' to '" +
                            typeName(target) + "'");
            return Type::Error;
        }
        if (lookup.status == OperatorLookup::Status::Private) {
            reportError(e.loc, "E0404", "conversion operator 'as' is private");
            return Type::Error;
        }
    }
    if (source.isAggregate() && program_.isMove(source)) {
        reportError(e.loc, "E0703", "casts require Copy values");
        return Type::Error;
    }
    if (!isNumeric(source) || !isNumeric(target)) {
        reportError(e.loc, "E0315", "casts require numeric source and target types");
        return Type::Error;
    }
    e.castType = target;
    return target;
}

void Sema::resolveImports() {
    std::unordered_map<std::string, std::vector<std::pair<UsingKind, std::string>>> resolvedLists;
    const auto keyForList = [](const std::vector<UsingDecl>& usings, const std::string& ns) {
        std::string key = ns;
        key += '\x1d';
        for (const auto& u : usings) {
            key += u.path;
            key += '\x1f';
            key += u.alias;
            key += '\x1f';
            key += std::to_string(u.loc.fileIndex);
            key += ':';
            key += std::to_string(u.loc.offset);
            key += '\x1e';
        }
        return key;
    };
    const auto localSymbolExists = [&](const std::string& ns, const std::string& name) {
        const std::string key = qualifyName(ns, name);
        if (structs_.contains(key) || enums_.contains(key) || delegates_.contains(key) ||
            interfaces_.contains(key) || functions_.contains(key) ||
            structTemplateIndices_.contains(key) || enumTemplateIndices_.contains(key) ||
            functionTemplateIndices_.contains(key) || delegateTemplateIndices_.contains(key) ||
            isBuiltin(key)) {
            return true;
        }
        for (const auto& c : program_.constants) {
            if (c && qualifyName(c->namespaceName, c->name) == key) return true;
        }
        return false;
    };
    const auto namespaceExists = [&](const std::string& path) {
        return path == "std" || isKnownNamespaceName(path);
    };
    enum class SymbolVisibility { NotFound, Public, Private };
    const auto symbolVisibility = [&](const std::string& ns, const std::string& name) {
        const std::string key = qualifyName(ns, name);
        SymbolVisibility result = SymbolVisibility::NotFound;
        const auto see = [&](bool isPublic) {
            if (isPublic) result = SymbolVisibility::Public;
            else if (result == SymbolVisibility::NotFound) result = SymbolVisibility::Private;
        };
        if (const auto it = structs_.find(key); it != structs_.end()) {
            see(program_.structs[static_cast<std::size_t>(it->second)]->isPublic);
        }
        if (const auto it = enums_.find(key); it != enums_.end()) {
            see(program_.enums[static_cast<std::size_t>(it->second)]->isPublic);
        }
        if (const auto it = delegates_.find(key); it != delegates_.end()) {
            see(program_.delegates[static_cast<std::size_t>(it->second)]->isPublic);
        }
        if (const auto it = interfaces_.find(key); it != interfaces_.end()) {
            see(program_.interfaces[static_cast<std::size_t>(it->second)]->isPublic);
        }
        if (const auto it = functions_.find(key); it != functions_.end()) {
            see(program_.functions[static_cast<std::size_t>(it->second)]->isPublic);
        }
        if (const auto it = structTemplateIndices_.find(key); it != structTemplateIndices_.end()) {
            see(program_.structTemplates[static_cast<std::size_t>(it->second)]->isPublic);
        }
        if (const auto it = enumTemplateIndices_.find(key); it != enumTemplateIndices_.end()) {
            see(program_.enumTemplates[static_cast<std::size_t>(it->second)]->isPublic);
        }
        if (const auto it = functionTemplateIndices_.find(key); it != functionTemplateIndices_.end()) {
            see(program_.functionTemplates[static_cast<std::size_t>(it->second)]->isPublic);
        }
        if (const auto it = delegateTemplateIndices_.find(key); it != delegateTemplateIndices_.end()) {
            see(program_.delegateTemplates[static_cast<std::size_t>(it->second)]->isPublic);
        }
        for (const auto& c : program_.constants) {
            if (c && qualifyName(c->namespaceName, c->name) == key) see(c->isPublic);
        }
        return result;
    };
    const auto symbolExistsInNamespace = [&](const std::string& ns, const std::string& name) {
        return symbolVisibility(ns, name) == SymbolVisibility::Public;
    };
    const auto processList = [&](std::vector<UsingDecl>& usings, const std::string& fileNamespace) {
        if (usings.empty()) return;
        const std::string listKey = keyForList(usings, fileNamespace);
        if (const auto cached = resolvedLists.find(listKey); cached != resolvedLists.end()) {
            for (std::size_t i = 0; i < usings.size() && i < cached->second.size(); ++i) {
                usings[i].kind = cached->second[i].first;
                usings[i].target = cached->second[i].second;
            }
            return;
        }
        std::unordered_set<std::string> aliasNames;
        for (const auto& u : usings) {
            if (!u.alias.empty()) aliasNames.insert(u.alias);
        }
        std::unordered_map<std::string, int> aliasCounts;
        std::vector<std::pair<UsingKind, std::string>> results(usings.size(),
                                                               {UsingKind::Invalid, {}});
        for (std::size_t i = 0; i < usings.size(); ++i) {
            UsingDecl& u = usings[i];
            if (!u.alias.empty()) {
                bool valid = true;
                if (u.alias == "std" || isBuiltinTypeName(u.alias) ||
                    aliasCounts.contains(u.alias)) {
                    reportError(u.loc, "E0473",
                                "invalid, reserved, or duplicate namespace alias '" + u.alias + "'");
                    valid = false;
                }
                aliasCounts[u.alias] = static_cast<int>(i);
                const std::string first = usingFirstSegment(u.path);
                if (aliasNames.contains(first)) {
                    reportError(u.loc, "E0474", "an alias cannot target another alias");
                    valid = false;
                } else if (!namespaceExists(u.path)) {
                    reportError(u.loc, "E0470", "unknown namespace alias target '" + u.path + "'");
                    valid = false;
                } else {
                    if (localSymbolExists(fileNamespace, u.alias)) {
                        reportError(u.loc, "E0473",
                                    "alias '" + u.alias +
                                        "' conflicts with a declaration in the current namespace");
                        valid = false;
                    }
                    for (const auto& other : usings) {
                        if (&other == &u || !other.alias.empty()) continue;
                        const bool wholePathCollision = other.path == u.alias;
                        const bool selectiveNameCollision =
                            other.path.find('.') != std::string::npos &&
                            !namespaceExists(other.path) &&
                            usingLastSegment(other.path) == u.alias;
                        if (wholePathCollision || selectiveNameCollision) {
                            reportError(u.loc, "E0473",
                                        "alias '" + u.alias +
                                            "' conflicts with an imported name");
                            valid = false;
                            break;
                        }
                    }
                }
                results[i] = {valid ? UsingKind::Alias : UsingKind::Invalid,
                              valid ? u.path : std::string{}};
                continue;
            }
            if (u.path.empty()) {
                reportError(u.loc, "E0470", "invalid empty import path");
                continue;
            }
            const std::string first = usingFirstSegment(u.path);
            if (aliasNames.contains(first)) {
                reportError(u.loc, "E0474", "imports cannot go through a namespace alias");
                continue;
            }
            if (namespaceExists(u.path)) {
                results[i] = {UsingKind::Namespace, u.path};
                continue;
            }
            const std::size_t dot = u.path.rfind('.');
            if (dot == std::string::npos) {
                reportError(u.loc, "E0470", "unknown import target '" + u.path + "'");
                continue;
            }
            const std::string prefix = u.path.substr(0, dot);
            const std::string symbol = u.path.substr(dot + 1);
            if (!namespaceExists(prefix)) {
                reportError(u.loc, "E0470", "unknown import target '" + u.path + "'");
                continue;
            }
            const SymbolVisibility visibility = symbolVisibility(prefix, symbol);
            if (visibility == SymbolVisibility::NotFound) {
                reportError(u.loc, "E0470",
                            "symbol '" + symbol + "' was not found in namespace '" + prefix + "'");
                continue;
            }
            if (visibility == SymbolVisibility::Private) {
                reportError(u.loc, "E0471",
                            "selective import '" + u.path + "' names a private symbol");
                continue;
            }
            results[i] = {UsingKind::Selective, qualifyName(prefix, symbol)};
        }
        for (std::size_t i = 0; i < usings.size(); ++i) {
            for (std::size_t j = i + 1; j < usings.size(); ++j) {
                if (results[i].first != UsingKind::Selective ||
                    results[j].first != UsingKind::Selective) {
                    continue;
                }
                const std::string nameI = usingLastSegment(usings[i].path);
                const std::string nameJ = usingLastSegment(usings[j].path);
                if (nameI == nameJ && results[i].second != results[j].second) {
                    reportError(usings[j].loc, "E0472",
                                "ambiguous selective imports for '" + nameJ + "'");
                }
            }
        }
        for (std::size_t i = 0; i < usings.size(); ++i) {
            if (results[i].first != UsingKind::Selective) continue;
            const std::string simple = usingLastSegment(usings[i].path);
            if (localSymbolExists(fileNamespace, simple)) continue;
            bool ambiguous = false;
            for (std::size_t j = 0; j < usings.size() && !ambiguous; ++j) {
                if (results[j].first != UsingKind::Namespace) continue;
                const std::string wholeKey = qualifyName(results[j].second, simple);
                if (wholeKey == results[i].second) continue;
                if (symbolExistsInNamespace(results[j].second, simple)) {
                    reportError(usings[i].loc, "E0472",
                                "ambiguous imports provide '" + simple + "'");
                    ambiguous = true;
                }
            }
        }
        resolvedLists.emplace(listKey, results);
        for (std::size_t i = 0; i < usings.size(); ++i) {
            usings[i].kind = results[i].first;
            usings[i].target = results[i].second;
        }
    };
    const auto visitFunctionList = [&](Function& fn) {
        processList(fn.usings, fn.namespaceName);
    };
    for (auto& def : program_.structTemplates) {
        if (!def) continue;
        processList(def->usings, def->namespaceName);
        for (auto& method : def->methods) {
            if (method) visitFunctionList(*method);
        }
    }
    for (auto& def : program_.structs) {
        if (!def) continue;
        processList(def->usings, def->namespaceName);
    }
    for (auto& def : program_.enumTemplates) {
        if (!def) continue;
        processList(def->usings, def->namespaceName);
        for (auto& method : def->methods) {
            if (method) visitFunctionList(*method);
        }
    }
    for (auto& def : program_.enums) {
        if (!def) continue;
        processList(def->usings, def->namespaceName);
    }
    for (auto& def : program_.interfaces) {
        if (!def) continue;
        processList(def->usings, def->namespaceName);
        for (auto& method : def->methods) {
            if (method) visitFunctionList(*method);
        }
    }
    for (auto& def : program_.impls) {
        if (!def) continue;
        processList(def->usings, def->namespaceName);
        for (auto& method : def->methods) {
            if (method) visitFunctionList(*method);
        }
    }
    for (auto& def : program_.delegateTemplates) {
        if (def) processList(def->usings, def->namespaceName);
    }
    for (auto& def : program_.delegates) {
        if (def) processList(def->usings, def->namespaceName);
    }
    for (auto& def : program_.operators) {
        if (def) processList(def->usings, def->namespaceName);
    }
    for (auto& fn : program_.functions) {
        if (fn) visitFunctionList(*fn);
    }
    for (auto& fn : program_.functionTemplates) {
        if (fn) visitFunctionList(*fn);
    }
    for (auto& c : program_.constants) {
        if (c) processList(c->usings, c->namespaceName);
    }
    processList(program_.usings, program_.namespaceName);
}

void Sema::resolveStructsAndLayout() {
    std::vector<int> originalStructs;
    originalStructs.reserve(program_.structs.size());
    for (std::size_t i = 0; i < program_.structs.size(); ++i) {
        if (program_.structs[i]->templateOrigin < 0) originalStructs.push_back(static_cast<int>(i));
    }
    deferGenericLayout_ = true;
    for (const int index : originalStructs) {
        StructDef& def = *program_.structs[static_cast<std::size_t>(index)];
        if (def.fields.empty()) {
            reportError(def.loc, "E0326", "struct '" + def.name + "' must have at least one field");
        }
        std::unordered_map<std::string, int> fieldNames;
        for (auto& field : def.fields) {
            if (!fieldNames.emplace(field.name, 1).second) {
                reportError(field.loc, "E0316", "duplicate field '" + field.name + "' in struct '" + def.name + "'");
            }
            field.type = resolveType(field.type, def.namespaceName, def.usings, field.loc, false,
                                     false);
            if (field.type == Type::Error) continue;
            if (field.type == Type::Void) {
                reportError(field.loc, "E0319", "struct field '" + field.name + "' cannot have type '" +
                                                  typeName(field.type) + "'");
            } else if (!field.type.isAggregate() && field.type != Type::Buffer &&
                       !(isNumeric(field.type) || field.type == Type::Bool || field.type == Type::Str ||
                         field.type.isEnum())) {
                reportError(field.loc, "E0319", "struct field '" + field.name +
                                                  "' must be a scalar or nested struct");
            }
        }
    }
    deferGenericLayout_ = false;
    const auto resetLayoutStates = [](std::vector<int>& states, std::size_t size) {
        std::vector<std::size_t> failed;
        for (std::size_t i = 0; i < states.size() && i < size; ++i) {
            if (states[i] == 3) failed.push_back(i);
        }
        states.assign(size, 0);
        for (const std::size_t index : failed) states[index] = 3;
    };
    resetLayoutStates(structLayoutState_, program_.structs.size());
    resetLayoutStates(enumLayoutState_, program_.enums.size());
    layoutActive_.clear();
    for (std::size_t i = 0; i < program_.structs.size(); ++i) {
        ensureLayoutStates();
        StructDef& def = *program_.structs[i];
        if (def.id >= 0 && structLayoutState_[static_cast<std::size_t>(def.id)] == 0) {
            computeStructLayout(def);
        }
    }
    for (std::size_t i = 0; i < program_.enums.size(); ++i) {
        ensureLayoutStates();
        EnumDef& def = *program_.enums[i];
        if (def.id >= 0 && enumLayoutState_[static_cast<std::size_t>(def.id)] == 0) {
            computeEnumLayout(def);
        }
    }
}

void Sema::resolveFunctionSignatures() {
    for (auto& up : program_.functions) {
        Function& fn = *up;
        if (isGenericMethodTemplate(fn)) continue;
        fn.returnType = resolveType(fn.returnType, fn.namespaceName, fn.usings, fn.loc, false,
                                    false);
        for (auto& p : fn.params) {
            p.type = resolveType(p.type, fn.namespaceName, fn.usings, p.loc, false, false);
        }
    }
}

void Sema::resolveInstanceSignature(Function& clone, const Function& tmpl) {
    clone.returnType = resolveType(clone.returnType, clone.namespaceName, clone.usings, clone.loc,
                                   false, false);
    for (std::size_t i = 0; i < clone.params.size(); ++i) {
        auto& param = clone.params[i];
        param.isMut = tmpl.params[i].isMut;
        param.type = resolveType(param.type, clone.namespaceName, clone.usings, param.loc, false,
                                 false);
    }
}

bool Sema::isGenericMethodTemplate(const Function& fn) const {
    return fn.isMethod && !fn.typeParams.empty();
}

bool Sema::validateTypeParams(const std::vector<TypeParam>& params, const std::string& declName) {
    bool ok = true;
    std::unordered_map<std::string, int> names;
    for (const auto& param : params) {
        if (!names.emplace(param.name, 1).second) {
            reportError(param.loc, "E0501", "duplicate type parameter '" + param.name +
                                                "' in '" + declName + "'");
            ok = false;
        }
        if (isBuiltinTypeName(param.name)) {
            reportError(param.loc, "E0501", "type parameter '" + param.name +
                                                "' conflicts with a builtin type name");
            ok = false;
        }
        if (param.name == declName) {
            reportError(param.loc, "E0501", "type parameter '" + param.name +
                                                "' cannot shadow declaration '" + declName + "'");
            ok = false;
        }
        if (param.isConst) {
            if (param.constType == Type::Error) {
                ok = false;
            } else if (param.constType != Type::I32) {
                reportError(param.loc, "E0900", "const parameter '" + param.name +
                                                    "' must have type 'i32'");
                ok = false;
            }
            if (!param.bounds.empty()) {
                reportError(param.loc, "E0900", "const parameter '" + param.name +
                                                    "' cannot declare interface bounds");
                ok = false;
            }
        }
    }
    return ok;
}

bool Sema::validateMethodTypeParams(const Function& method,
                                    const std::vector<TypeParam>& ownerParams,
                                    const std::string& ownerKind,
                                    const std::string& ownerName) {
    bool ok = validateTypeParams(method.typeParams, method.name);
    if (method.typeParams.empty()) return ok;
    std::unordered_set<std::string> ownerNames;
    for (const auto& param : ownerParams) ownerNames.insert(param.name);
    for (const auto& param : method.typeParams) {
        if (param.name == "Self") {
            reportError(param.loc, "E0501",
                        "type parameter '" + param.name + "' of method '" + method.name +
                            "' cannot shadow the receiver type");
            ok = false;
            continue;
        }
        if (!ownerName.empty() && param.name == ownerName) {
            reportError(param.loc, "E0501",
                        "type parameter '" + param.name + "' of method '" + method.name +
                            "' cannot shadow " + ownerKind + " '" + ownerName + "'");
            ok = false;
            continue;
        }
        if (!ownerNames.contains(param.name)) continue;
        reportError(param.loc, "E0501",
                    "type parameter '" + param.name + "' of method '" + method.name +
                        "' cannot shadow type parameter '" + param.name + "' of " + ownerKind +
                        " '" + ownerName + "'");
        ok = false;
    }
    return ok;
}

bool Sema::validateEnumDeclaration(EnumDef& def) {
    if (def.variants.empty()) {
        reportError(def.loc, "E0414", "enum '" + def.name + "' must declare at least one variant");
        return false;
    }
    bool ok = true;
    std::unordered_map<std::string, int> names;
    for (const auto& variant : def.variants) {
        if (!names.emplace(variant.name, 1).second) {
            reportError(variant.loc, "E0411", "duplicate enum variant '" + variant.name +
                                                    "' in enum '" + def.name + "'");
            ok = false;
        }
    }
    return ok;
}

bool Sema::resolveEnumDiscriminants(EnumDef& def) {
    if (def.variants.empty()) return false;
    bool ok = true;
    std::unordered_map<std::int32_t, int> discriminants;
    std::int64_t next = 0;
    for (auto& variant : def.variants) {
        bool resolved = true;
        if (variant.hasExplicitValue) {
            std::int32_t value = 0;
            if (!variant.explicitValueExpr || !constEval_ ||
                !constEval_->evaluateDiscriminant(*variant.explicitValueExpr, def.namespaceName,
                                                  def.usings, value)) {
                reportError(variant.explicitValueExpr ? variant.explicitValueExpr->loc : variant.loc,
                            "E0414", "enum variant '" + variant.name +
                                         "' discriminant must be an i32 constant expression");
                variant.value = 0;
                resolved = false;
                ok = false;
            } else {
                variant.value = value;
            }
        } else if (next > 0x7FFFFFFFLL) {
            reportError(variant.loc, "E0414", "enum variant '" + variant.name +
                                                    "' overflows the i32 discriminant range");
            variant.value = 0x7FFFFFFF;
            ok = false;
        } else {
            variant.value = static_cast<std::int32_t>(next);
        }
        next = static_cast<std::int64_t>(variant.value) + 1;
        if (resolved && !discriminants.emplace(variant.value, 1).second) {
            reportError(variant.loc, "E0414", "duplicate discriminant value " +
                                                    std::to_string(variant.value) + " in enum '" +
                                                    def.name + "'");
            ok = false;
        }
    }
    return ok;
}

void Sema::validateAndRegisterTemplates() {
    for (std::size_t i = 0; i < program_.structTemplates.size(); ++i) {
        validateStructTemplate(static_cast<int>(i));
    }
    for (std::size_t i = 0; i < program_.enumTemplates.size(); ++i) {
        validateEnumTemplate(static_cast<int>(i));
    }
    for (std::size_t i = 0; i < program_.functionTemplates.size(); ++i) {
        validateFunctionTemplate(static_cast<int>(i));
    }
    for (std::size_t i = 0; i < program_.delegateTemplates.size(); ++i) {
        validateDelegateTemplate(static_cast<int>(i));
    }
}

void Sema::validateStructTemplate(int index) {
    StructDef& tmpl = *program_.structTemplates[static_cast<std::size_t>(index)];
    bool invalid = !validateTypeParams(tmpl.typeParams, tmpl.name);
    if (tmpl.fields.empty()) {
        reportError(tmpl.loc, "E0326", "struct '" + tmpl.name + "' must have at least one field");
        invalid = true;
    }
    std::unordered_map<std::string, int> fieldNames;
    for (const auto& field : tmpl.fields) {
        if (!fieldNames.emplace(field.name, 1).second) {
            reportError(field.loc, "E0316", "duplicate field '" + field.name + "' in struct '" + tmpl.name + "'");
            invalid = true;
        }
        if (field.type == Type::Void) {
            reportError(field.loc, "E0319", "struct field '" + field.name + "' cannot have type '" +
                                                typeName(field.type) + "'");
            invalid = true;
        } else if (field.type == Type::Error) {
            invalid = true;
        }
    }
    std::unordered_map<std::string, int> methodNames;
    for (std::size_t m = 0; m < tmpl.methods.size(); ++m) {
        Function& method = *tmpl.methods[m];
        method.ownerTemplateIndex = index;
        if (method.ownerName.empty()) method.ownerName = tmpl.name;
        if (!validateMethodTypeParams(method, tmpl.typeParams, "struct", tmpl.name)) {
            invalidStructTemplateMethods_.insert(templateMethodKey(index, method.name));
            continue;
        }
        if (fieldNames.contains(method.name)) {
            reportError(method.loc, "E0402", "method '" + method.name +
                                                "' collides with a field in struct '" + tmpl.name + "'");
        }
        if (!methodNames.emplace(method.name, 1).second) {
            reportError(method.loc, "E0402", "duplicate method '" + method.name +
                                                "' in struct '" + tmpl.name + "'");
            continue;
        }
        structTemplateMethods_[templateMethodKey(index, method.name)] = static_cast<int>(m);
    }
    if (invalid) invalidStructTemplates_.insert(index);
    const std::string key = qualifyName(tmpl.namespaceName, tmpl.name);
    bool conflict = false;
    if (interfaces_.contains(key)) {
        reportError(tmpl.loc, "E0224",
                    "struct '" + tmpl.name + "' conflicts with interface '" + key + "'");
        conflict = true;
    } else if (structs_.contains(key) || structTemplateIndices_.contains(key)) {
        reportError(tmpl.loc, "E0316", "duplicate struct '" + key + "'");
        conflict = true;
    } else if (enums_.contains(key) || enumTemplateIndices_.contains(key)) {
        reportError(tmpl.loc, "E0316", "struct '" + tmpl.name +
                                           "' conflicts with a struct, enum, function, or builtin '" + key + "'");
        conflict = true;
    } else if (functions_.contains(key) || functionTemplateIndices_.contains(key) || isBuiltin(key)) {
        reportError(tmpl.loc, "E0316", "struct '" + tmpl.name +
                                           "' conflicts with function or builtin '" + key + "'");
        conflict = true;
    }
    if (conflict) {
        invalidStructTemplates_.insert(index);
    } else {
        structTemplateIndices_.emplace(key, index);
    }
}

void Sema::validateEnumTemplate(int index) {
    EnumDef& tmpl = *program_.enumTemplates[static_cast<std::size_t>(index)];
    bool invalid = !validateTypeParams(tmpl.typeParams, tmpl.name);
    if (!validateEnumDeclaration(tmpl)) invalid = true;
    tmpl.hasPayload = false;
    for (auto& variant : tmpl.variants) {
        if (variant.hasPayloadList && variant.payloadTypes.empty()) {
            reportError(variant.loc, "E0426", "payload variant '" + tmpl.name + "." + variant.name +
                                                   "' must declare at least one payload type");
            invalid = true;
            continue;
        }
        for (const auto& payloadType : variant.payloadTypes) {
            if (!variant.payloadTypes.empty()) tmpl.hasPayload = true;
            if (payloadType == Type::Error) {
                invalid = true;
            } else if (payloadType == Type::Void || payloadType == Type::Buffer) {
                reportError(variant.loc, "E0426", "enum variant '" + tmpl.name + "." + variant.name +
                                                       "' payload field cannot have type '" +
                                                       typeName(payloadType) + "'");
                invalid = true;
            }
        }
    }
    std::unordered_map<std::string, int> variantNames;
    for (const auto& variant : tmpl.variants) variantNames.emplace(variant.name, 1);
    std::unordered_map<std::string, int> methodNames;
    for (std::size_t m = 0; m < tmpl.methods.size(); ++m) {
        Function& method = *tmpl.methods[m];
        method.ownerTemplateIndex = index;
        method.ownerIsEnum = true;
        method.isMethod = true;
        if (method.ownerName.empty()) method.ownerName = tmpl.name;
        if (!validateMethodTypeParams(method, tmpl.typeParams, "enum", tmpl.name)) {
            invalidEnumTemplateMethods_.insert(templateMethodKey(index, method.name));
            continue;
        }
        if (variantNames.contains(method.name)) {
            reportError(method.loc, "E0402", "method '" + method.name +
                                                "' collides with a variant in enum '" + tmpl.name + "'");
        }
        if (!methodNames.emplace(method.name, 1).second) {
            reportError(method.loc, "E0402", "duplicate method '" + method.name +
                                                "' in enum '" + tmpl.name + "'");
            continue;
        }
        enumTemplateMethods_[templateMethodKey(index, method.name)] = static_cast<int>(m);
    }
    const std::string key = qualifyName(tmpl.namespaceName, tmpl.name);
    bool conflict = false;
    if (interfaces_.contains(key)) {
        reportError(tmpl.loc, "E0224",
                    "enum '" + tmpl.name + "' conflicts with interface '" + key + "'");
        conflict = true;
    } else if (enums_.contains(key) || enumTemplateIndices_.contains(key)) {
        reportError(tmpl.loc, "E0410", "duplicate enum or type name '" + key + "'");
        conflict = true;
    } else if (structs_.contains(key) || structTemplateIndices_.contains(key) ||
               functions_.contains(key) || functionTemplateIndices_.contains(key) || isBuiltin(key)) {
        reportError(tmpl.loc, "E0410", "enum '" + tmpl.name +
                                           "' conflicts with a struct, function, or builtin '" + key + "'");
        conflict = true;
    }
    if (conflict) {
        invalidEnumTemplates_.insert(index);
        return;
    }
    if (invalid) invalidEnumTemplates_.insert(index);
    enumTemplateIndices_.emplace(key, index);
}

void Sema::validateFunctionTemplate(int index) {
    Function& tmpl = *program_.functionTemplates[static_cast<std::size_t>(index)];
    bool invalid = !validateTypeParams(tmpl.typeParams, tmpl.name);
    if (tmpl.isExport || tmpl.isExternal()) {
        reportError(tmpl.loc, "E0507", "generic function '" + tmpl.name +
                                           "' cannot be exported or declared extern");
        invalid = true;
    }
    const std::string key = qualifyName(tmpl.namespaceName, tmpl.name);
    bool conflict = false;
    if (interfaces_.contains(key)) {
        reportError(tmpl.loc, "E0224",
                    "function '" + key + "' conflicts with interface '" + key + "'");
        conflict = true;
    } else if (isBuiltin(key) || functions_.contains(key) || functionTemplateIndices_.contains(key)) {
        reportError(tmpl.loc, "E0306", "duplicate function '" + key + "'");
        conflict = true;
    } else if (structs_.contains(key) || structTemplateIndices_.contains(key)) {
        reportError(tmpl.loc, "E0316", "struct '" + key +
                                           "' conflicts with function or builtin '" + key + "'");
        conflict = true;
    } else if (enums_.contains(key) || enumTemplateIndices_.contains(key)) {
        reportError(tmpl.loc, "E0410", "enum '" + key +
                                           "' conflicts with a struct, function, or builtin '" + key + "'");
        conflict = true;
    }
    if (invalid) invalidFunctionTemplates_.insert(index);
    if (conflict) return;
    functionTemplateIndices_.emplace(key, index);
}

void Sema::validateDelegateTemplate(int index) {
    DelegateDef& tmpl = *program_.delegateTemplates[static_cast<std::size_t>(index)];
    bool invalid = !validateTypeParams(tmpl.typeParams, tmpl.name);
    for (const auto& param : tmpl.typeParams) {
        if (param.isConst) {
            reportError(param.loc, "E0700",
                        "delegate '" + tmpl.name + "' cannot declare const type parameters");
            invalid = true;
        }
        if (!param.bounds.empty()) {
            reportError(param.loc, "E0700",
                        "delegate '" + tmpl.name + "' type parameters cannot have interface bounds");
            invalid = true;
        }
    }
    std::unordered_set<std::string> paramNames;
    for (const auto& param : tmpl.params) {
        if (param.mode != Mode::Value || param.isMut) {
            reportError(param.loc, "E0700",
                        "delegate parameter '" + param.name + "' must be passed by value");
            invalid = true;
        }
        if (param.name.empty() || !paramNames.insert(param.name).second) {
            reportError(param.loc, "E0700",
                        "delegate '" + tmpl.name + "' has a missing or duplicate parameter name");
            invalid = true;
        }
    }
    const std::string key = qualifyName(tmpl.namespaceName, tmpl.name);
    bool conflict = false;
    if (delegateTemplateIndices_.contains(key)) {
        reportError(tmpl.loc, "E0700", "duplicate delegate '" + key + "'");
        conflict = true;
    } else if (structs_.contains(key) || enums_.contains(key) || interfaces_.contains(key) ||
               functions_.contains(key) || structTemplateIndices_.contains(key) ||
               enumTemplateIndices_.contains(key) || functionTemplateIndices_.contains(key) ||
               delegates_.contains(key) || isBuiltin(key) || isBuiltinTypeName(tmpl.name)) {
        reportError(tmpl.loc, "E0700",
                    "delegate '" + tmpl.name + "' conflicts with an existing symbol");
        conflict = true;
    }
    for (const auto& c : program_.constants) {
        if (c && qualifyName(c->namespaceName, c->name) == key) {
            reportError(tmpl.loc, "E0700",
                        "delegate '" + tmpl.name + "' conflicts with a constant");
            conflict = true;
            break;
        }
    }
    if (conflict) {
        invalidDelegateTemplates_.insert(index);
        return;
    }
    if (invalid) invalidDelegateTemplates_.insert(index);
    delegateTemplateIndices_.emplace(key, index);
}

int Sema::findStructTemplateIndex(const std::string& name, const std::string& namespaceName,
                                  const std::vector<UsingDecl>& usings) const {
    const auto find = [&](const std::string& key) -> int {
        const auto it = structTemplateIndices_.find(key);
        if (it == structTemplateIndices_.end()) return -1;
        const StructDef& def = *program_.structTemplates[static_cast<std::size_t>(it->second)];
        if (!def.isPublic && def.namespaceName != namespaceName) return -1;
        return it->second;
    };
    const std::string resolvedName =
        name.find('.') != std::string::npos ? rewriteUsingAlias(name, usings) : name;
    if (resolvedName.find('.') != std::string::npos) return find(resolvedName);
    const int local = find(qualifyName(namespaceName, resolvedName));
    if (local >= 0) return local;
    for (const auto& key : simpleImportTargets(resolvedName, usings)) {
        const int found = find(key);
        if (found >= 0) return found;
    }
    return -1;
}

int Sema::findEnumTemplateIndex(const std::string& name, const std::string& namespaceName,
                                const std::vector<UsingDecl>& usings) const {
    const auto find = [&](const std::string& key) -> int {
        const auto it = enumTemplateIndices_.find(key);
        if (it == enumTemplateIndices_.end()) return -1;
        const EnumDef& def = *program_.enumTemplates[static_cast<std::size_t>(it->second)];
        if (!def.isPublic && def.namespaceName != namespaceName) return -1;
        return it->second;
    };
    const std::string resolvedName =
        name.find('.') != std::string::npos ? rewriteUsingAlias(name, usings) : name;
    if (resolvedName.find('.') != std::string::npos) return find(resolvedName);
    const int local = find(qualifyName(namespaceName, resolvedName));
    if (local >= 0) return local;
    for (const auto& key : simpleImportTargets(resolvedName, usings)) {
        const int found = find(key);
        if (found >= 0) return found;
    }
    return -1;
}

int Sema::findDelegateTemplateIndex(const std::string& name, const std::string& namespaceName,
                                    const std::vector<UsingDecl>& usings) const {
    const auto find = [&](const std::string& key) -> int {
        const auto it = delegateTemplateIndices_.find(key);
        if (it == delegateTemplateIndices_.end()) return -1;
        const DelegateDef& def =
            *program_.delegateTemplates[static_cast<std::size_t>(it->second)];
        if (!def.isPublic && def.namespaceName != namespaceName) return -1;
        return it->second;
    };
    const std::string resolvedName =
        name.find('.') != std::string::npos ? rewriteUsingAlias(name, usings) : name;
    if (resolvedName.find('.') != std::string::npos) return find(resolvedName);
    const int local = find(qualifyName(namespaceName, resolvedName));
    if (local >= 0) return local;
    for (const auto& key : simpleImportTargets(resolvedName, usings)) {
        const int found = find(key);
        if (found >= 0) return found;
    }
    return -1;
}

bool Sema::checkGenericChain(const GenericIdentity& identity, SourceLoc loc) {
    for (const auto& active : currentChain_) {
        if (!active.sameTemplate(identity)) continue;
        if (active.argsKey == identity.argsKey) continue;
        std::string templateDisplay = identity.templateDisplay;
        if (templateDisplay.empty()) {
            if (identity.kind == GenericIdentity::Kind::Function) {
                const Function& tmpl =
                    *program_.functionTemplates[static_cast<std::size_t>(identity.templateIndex)];
                templateDisplay = genericTemplateDisplayName(tmpl.name, tmpl.typeParams);
            } else if (identity.kind == GenericIdentity::Kind::Method) {
                const StructDef& tmpl =
                    *program_.structTemplates[static_cast<std::size_t>(identity.templateIndex)];
                templateDisplay = genericTemplateDisplayName(tmpl.name, tmpl.typeParams);
            } else {
                const EnumDef& tmpl =
                    *program_.enumTemplates[static_cast<std::size_t>(identity.templateIndex)];
                templateDisplay = genericTemplateDisplayName(tmpl.name, tmpl.typeParams);
            }
        }
        reportError(loc, "E0506", "recursive generic instantiation of '" + templateDisplay +
                                      "' with different type arguments");
        return false;
    }
    return true;
}

std::vector<Sema::GenericIdentity> Sema::extendChain(const GenericIdentity& identity) const {
    std::vector<GenericIdentity> chain = currentChain_;
    chain.push_back(identity);
    return chain;
}

void Sema::finishPendingInstance(const PendingFunctionCheck& entry, bool hadErrors) {
    const InstanceState state = hadErrors ? InstanceState::Failed : InstanceState::Complete;
    if (entry.isInterfaceMethod) {
        const auto it = interfaceMethodInstances_.find(entry.instanceKey);
        if (it != interfaceMethodInstances_.end()) it->second.state = state;
    } else if (entry.isEnumMethod) {
        const auto it = enumMethodInstances_.find(entry.instanceKey);
        if (it != enumMethodInstances_.end()) it->second.state = state;
    } else if (entry.isMethod) {
        const auto it = methodInstances_.find(entry.instanceKey);
        if (it != methodInstances_.end()) it->second.state = state;
    } else {
        const auto it = functionInstances_.find(entry.instanceKey);
        if (it != functionInstances_.end()) it->second.state = state;
    }
}

int Sema::instantiateStructTemplate(int templateIndex, const std::vector<Type>& args, SourceLoc loc) {
    if (templateIndex < 0 ||
        static_cast<std::size_t>(templateIndex) >= program_.structTemplates.size()) {
        return -1;
    }
    if (invalidStructTemplates_.contains(templateIndex)) return -1;
    const StructDef& tmpl = *program_.structTemplates[static_cast<std::size_t>(templateIndex)];
    if (tmpl.typeParams.size() != args.size()) {
        reportError(loc, "E0502", "generic struct '" + tmpl.name + "' expects " +
                                      std::to_string(tmpl.typeParams.size()) +
                                      " type argument(s), got " + std::to_string(args.size()));
        return -1;
    }
    const std::string templateDisplay = genericTemplateDisplayName(tmpl.name, tmpl.typeParams);
    const std::string display = genericInstanceDisplayName(tmpl.name, args);
    const std::string argsKey = genericArgsKey(args, program_);
    const std::string cacheKey = std::to_string(templateIndex) + "#" + argsKey;
    const auto cached = structInstances_.find(cacheKey);
    if (cached != structInstances_.end()) {
        if ((cached->second.state == InstanceState::Complete ||
             cached->second.state == InstanceState::InProgress) &&
            cached->second.structId >= 0) {
            const int id = cached->second.structId;
            if (!deferGenericLayout_ && activeStructTemplates_.empty() &&
                activeEnumTemplates_.empty() &&
                static_cast<std::size_t>(id) < program_.structs.size()) {
                if (!completePendingGenericLayouts(false, id)) {
                    const auto it = structInstances_.find(cacheKey);
                    if (it != structInstances_.end()) {
                        it->second.state = InstanceState::Failed;
                    }
                    return -1;
                }
            }
            return id;
        }
        if (cached->second.state == InstanceState::InProgress) {
            reportError(loc, "E0506", "recursive generic instantiation of '" + templateDisplay +
                                          "' with type arguments '" + display + "'");
        }
        return -1;
    }
    const auto activeIt = activeStructTemplates_.find(templateIndex);
    if (activeIt != activeStructTemplates_.end()) {
        reportError(loc, "E0506", "recursive generic instantiation of '" + templateDisplay +
                                      "' with different type arguments");
        return -1;
    }

    std::unordered_map<std::string, Type> bindings;
    for (std::size_t i = 0; i < tmpl.typeParams.size(); ++i) {
        bindings[tmpl.typeParams[i].name] = args[i];
    }
    auto clone = cloneStructTemplateForInstance(tmpl, bindings, templateIndex, args);
    const int id = static_cast<int>(program_.structs.size());
    clone->id = id;
    StructDef* clonePtr = clone.get();
    program_.structs.push_back(std::move(clone));
    ensureLayoutStates();
    structInstances_[cacheKey] = StructInstance{InstanceState::InProgress, id};
    activeStructTemplates_[templateIndex] = argsKey;
    recordBoundObligation(tmpl.typeParams, args, loc, templateDisplay, display, -1);

    const std::string savedContext = instantiationContext_;
    instantiationContext_ = savedContext.empty() ? display : savedContext + " -> " + display;
    const auto* savedSymbolicTypes = symbolicTypeParams_;
    const auto* savedSymbolicConsts = symbolicConstParams_;
    symbolicTypeParams_ = nullptr;
    symbolicConstParams_ = nullptr;
    bool fieldsOk = true;
    for (auto& field : clonePtr->fields) {
        field.type = resolveType(field.type, clonePtr->namespaceName, clonePtr->usings, field.loc,
                                 false, false);
        if (field.type == Type::Error) {
            fieldsOk = false;
            continue;
        }
        if (field.type == Type::Void) {
            reportError(field.loc, "E0319", "struct field '" + field.name + "' cannot have type '" +
                                                typeName(field.type) + "'");
            fieldsOk = false;
        } else if (!field.type.isAggregate() && field.type != Type::Buffer &&
                   !(isNumeric(field.type) || field.type == Type::Bool || field.type == Type::Str ||
                     field.type.isEnum())) {
            reportError(field.loc, "E0319", "struct field '" + field.name +
                                                "' must be a scalar or nested struct");
            fieldsOk = false;
        }
    }
    instantiationContext_ = savedContext;
    symbolicTypeParams_ = savedSymbolicTypes;
    symbolicConstParams_ = savedSymbolicConsts;
    if (!fieldsOk) {
        const auto it = structInstances_.find(cacheKey);
        if (it != structInstances_.end()) it->second.state = InstanceState::Failed;
        ensureLayoutStates();
        if (id >= 0 && static_cast<std::size_t>(id) < structLayoutState_.size()) {
            structLayoutState_[static_cast<std::size_t>(id)] = 3;
        }
        activeStructTemplates_.erase(templateIndex);
        return -1;
    }
    {
        const auto it = structInstances_.find(cacheKey);
        if (it != structInstances_.end()) {
            it->second.structId = id;
            it->second.state = InstanceState::Complete;
        }
    }
    activeStructTemplates_.erase(templateIndex);
    if (!completePendingGenericLayouts(false, id)) {
        const auto it = structInstances_.find(cacheKey);
        if (it != structInstances_.end()) it->second.state = InstanceState::Failed;
        return -1;
    }
    return id;
}

int Sema::instantiateEnumTemplate(int templateIndex, const std::vector<Type>& args, SourceLoc loc) {
    if (templateIndex < 0 ||
        static_cast<std::size_t>(templateIndex) >= program_.enumTemplates.size()) {
        return -1;
    }
    if (invalidEnumTemplates_.contains(templateIndex)) return -1;
    const EnumDef& tmpl = *program_.enumTemplates[static_cast<std::size_t>(templateIndex)];
    if (tmpl.typeParams.size() != args.size()) {
        reportError(loc, "E0502", "generic enum '" + tmpl.name + "' expects " +
                                      std::to_string(tmpl.typeParams.size()) +
                                      " type argument(s), got " + std::to_string(args.size()));
        return -1;
    }
    const std::string templateDisplay = genericTemplateDisplayName(tmpl.name, tmpl.typeParams);
    const std::string display = genericInstanceDisplayName(tmpl.name, args);
    const std::string argsKey = genericArgsKey(args, program_);
    const std::string cacheKey = std::to_string(templateIndex) + "#" + argsKey;
    const auto cached = enumInstances_.find(cacheKey);
    if (cached != enumInstances_.end()) {
        if ((cached->second.state == InstanceState::Complete ||
             cached->second.state == InstanceState::InProgress) &&
            cached->second.enumId >= 0) {
            const int id = cached->second.enumId;
            if (!deferGenericLayout_ && activeEnumTemplates_.empty() &&
                activeStructTemplates_.empty() &&
                static_cast<std::size_t>(id) < program_.enums.size()) {
                if (!completePendingGenericLayouts(true, id)) {
                    const auto it = enumInstances_.find(cacheKey);
                    if (it != enumInstances_.end()) {
                        it->second.state = InstanceState::Failed;
                    }
                    return -1;
                }
            }
            return id;
        }
        if (cached->second.state == InstanceState::InProgress) {
            reportError(loc, "E0506", "recursive generic instantiation of '" + templateDisplay +
                                          "' with type arguments '" + display + "'");
        }
        return -1;
    }
    const auto activeIt = activeEnumTemplates_.find(templateIndex);
    if (activeIt != activeEnumTemplates_.end()) {
        reportError(loc, "E0506", "recursive generic instantiation of '" + templateDisplay +
                                      "' with different type arguments");
        return -1;
    }

    std::unordered_map<std::string, Type> bindings;
    for (std::size_t i = 0; i < tmpl.typeParams.size(); ++i) {
        bindings[tmpl.typeParams[i].name] = args[i];
    }
    auto clone = cloneEnumTemplateForInstance(tmpl, bindings, templateIndex, args);
    const int id = static_cast<int>(program_.enums.size());
    clone->id = id;
    EnumDef* clonePtr = clone.get();
    program_.enums.push_back(std::move(clone));
    ensureLayoutStates();
    enumInstances_[cacheKey] = EnumInstance{InstanceState::InProgress, id};
    activeEnumTemplates_[templateIndex] = argsKey;
    recordBoundObligation(tmpl.typeParams, args, loc, templateDisplay, display, -1);

    const std::string savedContext = instantiationContext_;
    instantiationContext_ = savedContext.empty() ? display : savedContext + " -> " + display;
    const auto* savedSymbolicTypes = symbolicTypeParams_;
    const auto* savedSymbolicConsts = symbolicConstParams_;
    symbolicTypeParams_ = nullptr;
    symbolicConstParams_ = nullptr;
    bool payloadOk = true;
    clonePtr->hasPayload = false;
    for (const auto& variant : clonePtr->variants) {
        if (!variant.payloadTypes.empty()) {
            clonePtr->hasPayload = true;
            break;
        }
    }
    for (auto& variant : clonePtr->variants) {
        if (variant.hasPayloadList && variant.payloadTypes.empty()) {
            reportError(variant.loc, "E0426", "payload variant '" + clonePtr->name + "." + variant.name +
                                                   "' must declare at least one payload type");
            payloadOk = false;
            continue;
        }
        for (auto& payloadType : variant.payloadTypes) {
            payloadType = resolveType(payloadType, clonePtr->namespaceName, clonePtr->usings,
                                      variant.loc, false, false);
            if (payloadType == Type::Error) {
                payloadOk = false;
                continue;
            }
            if (payloadType == Type::Void || payloadType == Type::Buffer) {
                reportError(variant.loc, "E0426", "enum variant '" + clonePtr->name + "." + variant.name +
                                                       "' payload field cannot have type '" +
                                                       typeName(payloadType) + "'");
                payloadOk = false;
            } else if (payloadType.kind == Type::Kind::Delegate) {
                reportError(variant.loc, "E0704",
                            "delegate type '" + typeName(payloadType) +
                                "' is not supported in enum payload fields");
                payloadOk = false;
            } else if (!payloadType.isAggregate() && !payloadType.isEnum() &&
                       !(isNumeric(payloadType) || payloadType == Type::Bool ||
                         payloadType == Type::Str)) {
                reportError(variant.loc, "E0426", "enum variant '" + clonePtr->name + "." + variant.name +
                                                       "' has disallowed payload type '" +
                                                       typeName(payloadType) + "'");
                payloadOk = false;
            }
        }
    }
    instantiationContext_ = savedContext;
    symbolicTypeParams_ = savedSymbolicTypes;
    symbolicConstParams_ = savedSymbolicConsts;
    if (!payloadOk) {
        const auto it = enumInstances_.find(cacheKey);
        if (it != enumInstances_.end()) it->second.state = InstanceState::Failed;
        ensureLayoutStates();
        if (id >= 0 && static_cast<std::size_t>(id) < enumLayoutState_.size()) {
            enumLayoutState_[static_cast<std::size_t>(id)] = 3;
        }
        activeEnumTemplates_.erase(templateIndex);
        return -1;
    }
    {
        const auto it = enumInstances_.find(cacheKey);
        if (it != enumInstances_.end()) {
            it->second.enumId = id;
            it->second.state = InstanceState::Complete;
        }
    }
    activeEnumTemplates_.erase(templateIndex);
    if (!completePendingGenericLayouts(true, id)) {
        const auto it = enumInstances_.find(cacheKey);
        if (it != enumInstances_.end()) it->second.state = InstanceState::Failed;
        return -1;
    }
    return id;
}

int Sema::instantiateDelegateTemplate(int templateIndex, const std::vector<Type>& args,
                                      SourceLoc loc) {
    if (templateIndex < 0 ||
        static_cast<std::size_t>(templateIndex) >= program_.delegateTemplates.size()) {
        return -1;
    }
    if (invalidDelegateTemplates_.contains(templateIndex)) return -1;
    const DelegateDef& tmpl = *program_.delegateTemplates[static_cast<std::size_t>(templateIndex)];
    if (tmpl.typeParams.size() != args.size()) {
        reportError(loc, "E0502", "generic delegate '" + tmpl.name + "' expects " +
                                      std::to_string(tmpl.typeParams.size()) +
                                      " type argument(s), got " + std::to_string(args.size()));
        return -1;
    }
    const std::string templateDisplay = genericTemplateDisplayName(tmpl.name, tmpl.typeParams);
    const std::string display = genericInstanceDisplayName(tmpl.name, args);
    const std::string argsKey = genericArgsKey(args, program_);
    const std::string cacheKey = std::to_string(templateIndex) + "#" + argsKey;
    const auto cached = delegateInstances_.find(cacheKey);
    if (cached != delegateInstances_.end()) {
        if ((cached->second.state == InstanceState::Complete ||
             cached->second.state == InstanceState::InProgress) &&
            cached->second.delegateId >= 0) {
            return cached->second.delegateId;
        }
        if (cached->second.state == InstanceState::InProgress) {
            reportError(loc, "E0506", "recursive generic instantiation of '" + templateDisplay +
                                          "' with type arguments '" + display + "'");
        }
        return -1;
    }
    const auto activeIt = activeDelegateTemplates_.find(templateIndex);
    if (activeIt != activeDelegateTemplates_.end()) {
        reportError(loc, "E0506", "recursive generic instantiation of '" + templateDisplay +
                                      "' with different type arguments");
        return -1;
    }

    std::unordered_map<std::string, Type> bindings;
    for (std::size_t i = 0; i < tmpl.typeParams.size(); ++i) {
        bindings[tmpl.typeParams[i].name] = args[i];
    }
    auto clone = cloneDelegateTemplateForInstance(tmpl, bindings, templateIndex, args);
    const int id = static_cast<int>(program_.delegates.size());
    clone->id = id;
    DelegateDef* clonePtr = clone.get();
    program_.delegates.push_back(std::move(clone));
    delegateInstances_[cacheKey] = DelegateInstance{InstanceState::InProgress, id};
    activeDelegateTemplates_[templateIndex] = argsKey;

    const std::string savedContext = instantiationContext_;
    instantiationContext_ = savedContext.empty() ? display : savedContext + " -> " + display;
    const auto* savedSymbolicTypes = symbolicTypeParams_;
    const auto* savedSymbolicConsts = symbolicConstParams_;
    symbolicTypeParams_ = nullptr;
    symbolicConstParams_ = nullptr;
    const bool ok = resolveDelegateSignature(*clonePtr);
    instantiationContext_ = savedContext;
    symbolicTypeParams_ = savedSymbolicTypes;
    symbolicConstParams_ = savedSymbolicConsts;
    const auto active = activeDelegateTemplates_.find(templateIndex);
    if (active != activeDelegateTemplates_.end() && active->second == argsKey) {
        activeDelegateTemplates_.erase(active);
    }
    if (!ok) {
        const auto it = delegateInstances_.find(cacheKey);
        if (it != delegateInstances_.end()) it->second.state = InstanceState::Failed;
        return -1;
    }
    const auto it = delegateInstances_.find(cacheKey);
    if (it != delegateInstances_.end()) {
        it->second.delegateId = id;
        it->second.state = InstanceState::Complete;
    }
    return id;
}

int Sema::instantiateEnumFromExprArgs(int templateIndex, const std::vector<Type>& rawArgs, SourceLoc loc) {
    if (templateIndex < 0 ||
        static_cast<std::size_t>(templateIndex) >= program_.enumTemplates.size()) {
        return -1;
    }
    const EnumDef& tmpl = *program_.enumTemplates[static_cast<std::size_t>(templateIndex)];
    if (rawArgs.size() != tmpl.typeParams.size()) {
        reportError(loc, "E0502", "generic enum '" + tmpl.name + "' expects " +
                                      std::to_string(tmpl.typeParams.size()) +
                                      " type argument(s), got " + std::to_string(rawArgs.size()));
        return -1;
    }
    if (!currentFunction_) return -1;
    std::vector<Type> args;
    if (!resolveConcreteTypeArgs(rawArgs, tmpl.typeParams, tmpl.name, "enum",
                                 currentFunction_->namespaceName, currentFunction_->usings,
                                 loc, args)) {
        return -1;
    }
    return instantiateEnumTemplate(templateIndex, args, loc);
}

int Sema::instantiateFunctionTemplate(int templateIndex, const std::vector<Type>& args, SourceLoc loc) {
    if (templateIndex < 0 ||
        static_cast<std::size_t>(templateIndex) >= program_.functionTemplates.size()) {
        return -1;
    }
    if (invalidFunctionTemplates_.contains(templateIndex)) return -1;
    const Function& tmpl = *program_.functionTemplates[static_cast<std::size_t>(templateIndex)];
    if (tmpl.typeParams.size() != args.size()) {
        reportError(loc, "E0502", "generic function '" + tmpl.name + "' expects " +
                                      std::to_string(tmpl.typeParams.size()) +
                                      " type argument(s), got " + std::to_string(args.size()));
        return -1;
    }
    const std::string argsKey = genericArgsKey(args, program_);
    GenericIdentity identity;
    identity.kind = GenericIdentity::Kind::Function;
    identity.templateIndex = templateIndex;
    identity.argsKey = argsKey;
    identity.display = genericInstanceDisplayName(tmpl.name, args);
    if (!checkGenericChain(identity, loc)) return -1;
    const std::string cacheKey = std::to_string(templateIndex) + "#" + argsKey;
    const auto cached = functionInstances_.find(cacheKey);
    if (cached != functionInstances_.end()) {
        return cached->second.functionIndex;
    }
    std::unordered_map<std::string, Type> bindings;
    for (std::size_t i = 0; i < tmpl.typeParams.size(); ++i) {
        bindings[tmpl.typeParams[i].name] = args[i];
    }
    const std::string linkName = genericFunctionLinkName(tmpl, args, program_);
    auto clone = cloneFunctionTemplateForInstance(tmpl, bindings, templateIndex, args, linkName, -1);
    const std::string savedContext = instantiationContext_;
    instantiationContext_ = savedContext.empty() ? identity.display : savedContext + " -> " + identity.display;
    resolveInstanceSignature(*clone, tmpl);
    instantiationContext_ = savedContext;
    const int index = static_cast<int>(program_.functions.size());
    program_.functions.push_back(std::move(clone));
    recordBoundObligation(tmpl.typeParams, args, loc,
                          genericTemplateDisplayName(tmpl.name, tmpl.typeParams),
                          identity.display, index);
    FunctionInstance instance;
    instance.state = InstanceState::InProgress;
    instance.functionIndex = index;
    functionInstances_[cacheKey] = instance;
    PendingFunctionCheck pending;
    pending.functionIndex = index;
    pending.chain = extendChain(identity);
    pending.display = identity.display;
    pending.isMethod = false;
    pending.instanceKey = cacheKey;
    pendingChecks_.push_back(std::move(pending));
    return index;
}

bool Sema::validateMethodClone(Function& clone, const StructDef& owner) {
    if (clone.params.empty() || clone.params.front().name != "this" ||
        clone.params.front().type != concreteStructType(owner.id) ||
        clone.params.front().mode != (clone.mutatesReceiver ? Mode::Ref : Mode::In)) {
        reportError(clone.loc, "E0408", "method '" + clone.name + "' has an invalid receiver");
        return false;
    }
    return true;
}

bool Sema::checkMethodGenericChain(const StructDef& owner, const std::string& methodName,
                                   SourceLoc loc) {
    if (owner.templateOrigin < 0 ||
        static_cast<std::size_t>(owner.templateOrigin) >= program_.structTemplates.size()) {
        return true;
    }
    const StructDef& ownerTmpl =
        *program_.structTemplates[static_cast<std::size_t>(owner.templateOrigin)];
    GenericIdentity identity;
    identity.kind = GenericIdentity::Kind::Method;
    identity.templateIndex = owner.templateOrigin;
    identity.ownerId = owner.id;
    identity.methodName = methodName;
    identity.argsKey = genericMethodArgsKey(owner.typeArgs, {}, program_);
    identity.display =
        genericMethodDisplayName(ownerTmpl.name, owner.typeArgs, methodName, {});
    identity.templateDisplay =
        methodTemplateDisplay(ownerTmpl.name, ownerTmpl.typeParams, methodName, {});
    return checkGenericChain(identity, loc);
}

int Sema::instantiateMethodTemplate(int ownerStructId, const std::string& methodName,
                                    const std::vector<Type>& methodArgs, SourceLoc loc) {
    if (ownerStructId < 0 ||
        static_cast<std::size_t>(ownerStructId) >= program_.structs.size()) {
        return -1;
    }
    StructDef& owner = *program_.structs[static_cast<std::size_t>(ownerStructId)];
    const bool genericOwner =
        owner.templateOrigin >= 0 &&
        static_cast<std::size_t>(owner.templateOrigin) < program_.structTemplates.size();
    const StructDef* ownerTmplPtr = nullptr;
    const Function* methodTmplPtr = nullptr;
    int concreteMethodTemplateIndex = -1;
    if (genericOwner) {
        ownerTmplPtr = program_.structTemplates[static_cast<std::size_t>(owner.templateOrigin)].get();
        const auto methodIt =
            structTemplateMethods_.find(templateMethodKey(owner.templateOrigin, methodName));
        if (methodIt == structTemplateMethods_.end()) return -1;
        if (methodIt->second < 0 ||
            static_cast<std::size_t>(methodIt->second) >= ownerTmplPtr->methods.size()) {
            return -1;
        }
        methodTmplPtr = ownerTmplPtr->methods[static_cast<std::size_t>(methodIt->second)].get();
    } else {
        const auto methodIt = concreteStructMethodTemplates_.find(methodKey(ownerStructId, methodName));
        if (methodIt == concreteStructMethodTemplates_.end()) return -1;
        concreteMethodTemplateIndex = methodIt->second;
        if (concreteMethodTemplateIndex < 0 ||
            static_cast<std::size_t>(concreteMethodTemplateIndex) >= program_.functions.size()) {
            return -1;
        }
        methodTmplPtr = program_.functions[static_cast<std::size_t>(concreteMethodTemplateIndex)].get();
    }
    if (!methodTmplPtr) return -1;
    const Function& methodTmpl = *methodTmplPtr;
    if (methodTmpl.typeParams.size() != methodArgs.size()) {
        reportError(loc, "E0502", "method '" + methodName + "' expects " +
                                      std::to_string(methodTmpl.typeParams.size()) +
                                      " type argument(s), got " +
                                      std::to_string(methodArgs.size()));
        return -1;
    }
    static const std::vector<TypeParam> noOwnerParams;
    static const std::vector<Type> noOwnerArgs;
    const std::vector<TypeParam>& ownerTypeParams =
        genericOwner ? ownerTmplPtr->typeParams : noOwnerParams;
    const std::vector<Type>& ownerArgs = genericOwner ? owner.typeArgs : noOwnerArgs;
    if (genericOwner && ownerTmplPtr->typeParams.size() != ownerArgs.size()) return -1;
    const std::string ownerName = genericOwner ? ownerTmplPtr->name : owner.name;
    const std::string argsKey = genericMethodArgsKey(ownerArgs, methodArgs, program_);
    GenericIdentity identity;
    identity.kind = GenericIdentity::Kind::Method;
    identity.templateIndex = genericOwner ? owner.templateOrigin : -1;
    identity.methodTemplateIndex = genericOwner ? -1 : concreteMethodTemplateIndex;
    identity.ownerId = ownerStructId;
    identity.methodName = methodName;
    identity.argsKey = argsKey;
    identity.display = genericMethodDisplayName(ownerName, ownerArgs, methodName, methodArgs);
    identity.templateDisplay =
        methodTemplateDisplay(ownerName, ownerTypeParams, methodName, methodTmpl.typeParams);
    if (!checkGenericChain(identity, loc)) return -1;
    const std::string cacheKey =
        methodInstanceCacheKey(false, ownerStructId, identity.templateIndex,
                               identity.methodTemplateIndex, methodName, argsKey);
    const auto cached = methodInstances_.find(cacheKey);
    if (cached != methodInstances_.end()) return cached->second.functionIndex;
    const StructDef& linkOwner = genericOwner ? *ownerTmplPtr : owner;
    const std::string linkName =
        genericMethodLinkName(linkOwner, ownerArgs, methodName, methodArgs, program_);
    auto clone = cloneMethodTemplateForInstance(
        methodTmpl, ownerTypeParams, ownerArgs, methodArgs,
        genericOwner ? owner.templateOrigin : -1, linkName, ownerStructId);
    clone->isMethod = true;
    clone->isExport = false;
    clone->ownerIsEnum = false;
    clone->ownerId = ownerStructId;
    clone->ownerName = ownerName;
    clone->ownerTemplateIndex = genericOwner ? owner.templateOrigin : -1;
    clone->mutatesReceiver = methodTmpl.mutatesReceiver;
    clone->isPublic = methodTmpl.isPublic;
    const std::string savedContext = instantiationContext_;
    instantiationContext_ = savedContext.empty() ? identity.display : savedContext + " -> " + identity.display;
    resolveInstanceSignature(*clone, methodTmpl);
    validateMethodClone(*clone, owner);
    instantiationContext_ = savedContext;
    const int index = static_cast<int>(program_.functions.size());
    program_.functions.push_back(std::move(clone));
    if (genericOwner) {
        recordBoundObligation(ownerTmplPtr->typeParams, ownerArgs, loc,
                              genericTemplateDisplayName(ownerTmplPtr->name, ownerTmplPtr->typeParams),
                              identity.display, index);
    }
    if (!methodTmpl.typeParams.empty()) {
        recordBoundObligation(methodTmpl.typeParams, methodArgs, loc,
                              identity.templateDisplay, identity.display, index);
    }
    MethodInstance instance;
    instance.state = InstanceState::InProgress;
    instance.functionIndex = index;
    methodInstances_[cacheKey] = instance;
    if (genericOwner && methodTmpl.typeParams.empty()) {
        methods_[methodKey(ownerStructId, methodName)] = index;
    }
    PendingFunctionCheck pending;
    pending.functionIndex = index;
    pending.chain = extendChain(identity);
    pending.display = identity.display;
    pending.isMethod = true;
    pending.instanceKey = cacheKey;
    pendingChecks_.push_back(std::move(pending));
    return index;
}

bool Sema::validateEnumMethodClone(Function& clone, const EnumDef& owner) {
    if (clone.params.empty() || clone.params.front().name != "this" ||
        clone.params.front().type != enumTypeFor(owner.id) ||
        clone.params.front().mode != (clone.mutatesReceiver ? Mode::Ref : Mode::In)) {
        reportError(clone.loc, "E0408", "method '" + clone.name + "' has an invalid receiver");
        return false;
    }
    return true;
}

bool Sema::checkEnumMethodGenericChain(const EnumDef& owner, const std::string& methodName,
                                       SourceLoc loc) {
    if (owner.templateOrigin < 0 ||
        static_cast<std::size_t>(owner.templateOrigin) >= program_.enumTemplates.size()) {
        return true;
    }
    const EnumDef& ownerTmpl =
        *program_.enumTemplates[static_cast<std::size_t>(owner.templateOrigin)];
    GenericIdentity identity;
    identity.kind = GenericIdentity::Kind::EnumMethod;
    identity.templateIndex = owner.templateOrigin;
    identity.ownerId = owner.id;
    identity.methodName = methodName;
    identity.argsKey = genericMethodArgsKey(owner.typeArgs, {}, program_);
    identity.display =
        genericMethodDisplayName(ownerTmpl.name, owner.typeArgs, methodName, {});
    identity.templateDisplay =
        methodTemplateDisplay(ownerTmpl.name, ownerTmpl.typeParams, methodName, {});
    return checkGenericChain(identity, loc);
}

int Sema::instantiateEnumMethodTemplate(int ownerEnumId, const std::string& methodName,
                                        const std::vector<Type>& methodArgs, SourceLoc loc) {
    if (ownerEnumId < 0 ||
        static_cast<std::size_t>(ownerEnumId) >= program_.enums.size()) {
        return -1;
    }
    EnumDef& owner = *program_.enums[static_cast<std::size_t>(ownerEnumId)];
    const bool genericOwner =
        owner.templateOrigin >= 0 &&
        static_cast<std::size_t>(owner.templateOrigin) < program_.enumTemplates.size();
    const EnumDef* ownerTmplPtr = nullptr;
    const Function* methodTmplPtr = nullptr;
    int concreteMethodTemplateIndex = -1;
    if (genericOwner) {
        ownerTmplPtr = program_.enumTemplates[static_cast<std::size_t>(owner.templateOrigin)].get();
        const auto methodIt =
            enumTemplateMethods_.find(templateMethodKey(owner.templateOrigin, methodName));
        if (methodIt == enumTemplateMethods_.end()) return -1;
        if (methodIt->second < 0 ||
            static_cast<std::size_t>(methodIt->second) >= ownerTmplPtr->methods.size()) {
            return -1;
        }
        methodTmplPtr = ownerTmplPtr->methods[static_cast<std::size_t>(methodIt->second)].get();
    } else {
        const auto methodIt = concreteEnumMethodTemplates_.find(methodKey(ownerEnumId, methodName));
        if (methodIt == concreteEnumMethodTemplates_.end()) return -1;
        concreteMethodTemplateIndex = methodIt->second;
        if (concreteMethodTemplateIndex < 0 ||
            static_cast<std::size_t>(concreteMethodTemplateIndex) >= program_.functions.size()) {
            return -1;
        }
        methodTmplPtr = program_.functions[static_cast<std::size_t>(concreteMethodTemplateIndex)].get();
    }
    if (!methodTmplPtr) return -1;
    const Function& methodTmpl = *methodTmplPtr;
    if (methodTmpl.typeParams.size() != methodArgs.size()) {
        reportError(loc, "E0502", "method '" + methodName + "' expects " +
                                      std::to_string(methodTmpl.typeParams.size()) +
                                      " type argument(s), got " +
                                      std::to_string(methodArgs.size()));
        return -1;
    }
    static const std::vector<TypeParam> noOwnerParams;
    static const std::vector<Type> noOwnerArgs;
    const std::vector<TypeParam>& ownerTypeParams =
        genericOwner ? ownerTmplPtr->typeParams : noOwnerParams;
    const std::vector<Type>& ownerArgs = genericOwner ? owner.typeArgs : noOwnerArgs;
    if (genericOwner && ownerTmplPtr->typeParams.size() != ownerArgs.size()) return -1;
    const std::string ownerName = genericOwner ? ownerTmplPtr->name : owner.name;
    const std::string argsKey = genericMethodArgsKey(ownerArgs, methodArgs, program_);
    GenericIdentity identity;
    identity.kind = GenericIdentity::Kind::EnumMethod;
    identity.templateIndex = genericOwner ? owner.templateOrigin : -1;
    identity.methodTemplateIndex = genericOwner ? -1 : concreteMethodTemplateIndex;
    identity.ownerId = ownerEnumId;
    identity.methodName = methodName;
    identity.argsKey = argsKey;
    identity.display = genericMethodDisplayName(ownerName, ownerArgs, methodName, methodArgs);
    identity.templateDisplay =
        methodTemplateDisplay(ownerName, ownerTypeParams, methodName, methodTmpl.typeParams);
    if (!checkGenericChain(identity, loc)) return -1;
    const std::string cacheKey =
        methodInstanceCacheKey(true, ownerEnumId, identity.templateIndex,
                               identity.methodTemplateIndex, methodName, argsKey);
    const auto cached = enumMethodInstances_.find(cacheKey);
    if (cached != enumMethodInstances_.end()) return cached->second.functionIndex;
    const EnumDef& linkOwner = genericOwner ? *ownerTmplPtr : owner;
    const std::string linkName =
        genericEnumMethodLinkName(linkOwner, ownerArgs, methodName, methodArgs, program_);
    auto clone = cloneMethodTemplateForInstance(
        methodTmpl, ownerTypeParams, ownerArgs, methodArgs,
        genericOwner ? owner.templateOrigin : -1, linkName, ownerEnumId);
    clone->isMethod = true;
    clone->isExport = false;
    clone->ownerIsEnum = true;
    clone->ownerId = ownerEnumId;
    clone->ownerName = ownerName;
    clone->ownerTemplateIndex = genericOwner ? owner.templateOrigin : -1;
    clone->mutatesReceiver = methodTmpl.mutatesReceiver;
    clone->isPublic = methodTmpl.isPublic;
    const std::string savedContext = instantiationContext_;
    instantiationContext_ = savedContext.empty() ? identity.display : savedContext + " -> " + identity.display;
    resolveInstanceSignature(*clone, methodTmpl);
    validateEnumMethodClone(*clone, owner);
    instantiationContext_ = savedContext;
    const int index = static_cast<int>(program_.functions.size());
    program_.functions.push_back(std::move(clone));
    if (genericOwner) {
        recordBoundObligation(ownerTmplPtr->typeParams, ownerArgs, loc,
                              genericTemplateDisplayName(ownerTmplPtr->name, ownerTmplPtr->typeParams),
                              identity.display, index);
    }
    if (!methodTmpl.typeParams.empty()) {
        recordBoundObligation(methodTmpl.typeParams, methodArgs, loc,
                              identity.templateDisplay, identity.display, index);
    }
    MethodInstance instance;
    instance.state = InstanceState::InProgress;
    instance.functionIndex = index;
    enumMethodInstances_[cacheKey] = instance;
    if (genericOwner && methodTmpl.typeParams.empty()) {
        enumMethods_[methodKey(ownerEnumId, methodName)] = index;
    }
    PendingFunctionCheck pending;
    pending.functionIndex = index;
    pending.chain = extendChain(identity);
    pending.display = identity.display;
    pending.isMethod = true;
    pending.isEnumMethod = true;
    pending.instanceKey = cacheKey;
    pendingChecks_.push_back(std::move(pending));
    return index;
}

bool Sema::containsGenericDerived(const Type& type, std::vector<int>& active) const {
    if (type.isArray()) return containsGenericDerived(type.arrayElement(), active);
    if (type == Type::Error || isNumeric(type) || type == Type::Bool || type == Type::Str) {
        return false;
    }
    if (type.kind == Type::Kind::Struct && type.structId >= 0 &&
        static_cast<std::size_t>(type.structId) < program_.structs.size()) {
        const StructDef& def = *program_.structs[static_cast<std::size_t>(type.structId)];
        if (def.templateOrigin >= 0 || !def.typeArgs.empty()) return true;
        if (std::find(active.begin(), active.end(), type.structId) != active.end()) return false;
        active.push_back(type.structId);
        for (const auto& field : def.fields) {
            if (containsGenericDerived(field.type, active)) {
                active.pop_back();
                return true;
            }
        }
        active.pop_back();
        return false;
    }
    if (type.isEnum() && type.enumId >= 0 &&
        static_cast<std::size_t>(type.enumId) < program_.enums.size()) {
        const EnumDef& def = *program_.enums[static_cast<std::size_t>(type.enumId)];
        if (def.templateOrigin >= 0 || !def.typeArgs.empty()) return true;
        const int key = -2 - type.enumId;
        if (std::find(active.begin(), active.end(), key) != active.end()) return false;
        active.push_back(key);
        for (const auto& variant : def.variants) {
            for (const auto& payloadType : variant.payloadTypes) {
                if (containsGenericDerived(payloadType, active)) {
                    active.pop_back();
                    return true;
                }
            }
        }
        active.pop_back();
    }
    return false;
}

void Sema::checkGenericABIBoundary(Function& fn) {
    if (!(fn.isExport || fn.isExternal())) return;
    const char* kind = fn.isExternal() ? "native function" : "exported function";
    std::vector<int> active;
    if (fn.returnType != Type::Error && containsGenericDerived(fn.returnType, active)) {
        reportError(fn.loc, "E0507", std::string(kind) + " '" + fn.name +
                                       "' cannot return generic-derived type '" +
                                       typeName(fn.returnType) + "' in the C ABI");
    }
    for (const auto& param : fn.params) {
        active.clear();
        if (param.type != Type::Error && containsGenericDerived(param.type, active)) {
            reportError(param.loc, "E0507", std::string(kind) + " '" + fn.name +
                                               "' parameter '" + param.name +
                                               "' cannot use generic-derived type '" +
                                               typeName(param.type) + "' in the C ABI");
        }
    }
}

bool Sema::unifyGenericPattern(const Type& pattern, const Type& actual,
                               const std::string& namespaceName,
                               const std::vector<UsingDecl>& usings, SourceLoc loc,
                               std::unordered_map<std::string, Type>& bindings, bool& conflict,
                               const std::vector<TypeParam>* params) {
    if (actual == Type::Error) return true;
    const auto isConstParamName = [&](const std::string& name) {
        if (!params) return false;
        for (const auto& param : *params) {
            if (param.isConst && param.name == name) return true;
        }
        return false;
    };
    const auto bindConst = [&](const std::string& name, std::uint32_t value) {
        const Type arg = Type::constInt(static_cast<std::int64_t>(value));
        const auto it = bindings.find(name);
        if (it == bindings.end()) {
            bindings[name] = arg;
            return true;
        }
        if (!(it->second == arg)) {
            if (!conflict) {
                reportError(loc, "E0903",
                            "cannot infer const parameter '" + name + "': conflicting values '" +
                                typeName(it->second) + "' and '" + typeName(arg) + "'");
            }
            conflict = true;
            return false;
        }
        return true;
    };
    const auto referencesConstParam = [&](const Expr& expr) {
        std::function<bool(const Expr&)> visit = [&](const Expr& current) {
            if (current.kind == Expr::Kind::Var && isConstParamName(current.name)) return true;
            if (current.a && visit(*current.a)) return true;
            if (current.b && visit(*current.b)) return true;
            if (current.c && visit(*current.c)) return true;
            if (current.arrayCountExpr && visit(*current.arrayCountExpr)) return true;
            for (const auto& arg : current.args) {
                if (arg && visit(*arg)) return true;
            }
            for (const auto& arm : current.matchArms) {
                if (arm.guard && visit(*arm.guard)) return true;
                if (arm.body && visit(*arm.body)) return true;
            }
            return false;
        };
        return visit(expr);
    };
    const auto substitutePatternExpr = [&](const std::shared_ptr<Expr>& expr) {
        if (!expr) return std::shared_ptr<Expr>{};
        const Type wrapped = Type::constExpr(expr, false);
        const Type substituted = substituteTypeParams(wrapped, bindings);
        return substituted.constArgExpr;
    };
    const bool directConstVar =
        pattern.isConstExpr() && pattern.constArgExpr &&
        pattern.constArgExpr->kind == Expr::Kind::Var &&
        isConstParamName(pattern.constArgExpr->name);
    if (pattern.isConstParam() || directConstVar) {
        const std::string name =
            pattern.isConstParam() ? pattern.name : pattern.constArgExpr->name;
        if (!actual.isConstInt()) {
            if (!conflict) {
                reportError(loc, "E0903", "const parameter '" + name +
                                              "' requires an i32 const argument");
            }
            conflict = true;
            return false;
        }
        const std::int64_t value = actual.constValue;
        const Type arg = Type::constInt(value);
        const auto it = bindings.find(name);
        if (it == bindings.end()) {
            bindings[name] = arg;
            return true;
        }
        if (!(it->second == arg)) {
            if (!conflict) {
                reportError(loc, "E0903",
                            "cannot infer const parameter '" + name +
                                "': conflicting values '" + typeName(it->second) + "' and '" +
                                typeName(arg) + "'");
            }
            conflict = true;
            return false;
        }
        return true;
    }
    if (pattern.isConstExpr()) {
        const auto expression = substitutePatternExpr(pattern.constArgExpr);
        if (expression && referencesConstParam(*expression)) {
            if (!conflict) {
                reportError(loc, "E0902",
                            "cannot infer const parameter from constant expression; supply explicit arguments with '::<...>'");
            }
            conflict = true;
            return false;
        }
        ConstValue cv;
        if (!expression || !constEval_ ||
            !constEval_->evaluateConstant(*expression, Type::I32, namespaceName, usings, cv,
                                          nullptr)) {
            if (!conflict) {
                reportError(loc, "E0901",
                            "const generic argument expression in pattern must be an i32 constant expression");
            }
            conflict = true;
            return false;
        }
        const std::int64_t value =
            static_cast<std::int32_t>(static_cast<std::uint32_t>(cv.bits));
        if (!actual.isConstInt()) {
            if (!conflict) {
                reportError(loc, "E0903", "const argument expression requires an i32 const argument");
            }
            conflict = true;
            return false;
        }
        if (actual.constValue != value) {
            if (!conflict) {
                reportError(loc, "E0903", "const argument expression evaluates to '" +
                                              std::to_string(value) + "' but argument is '" +
                                              std::to_string(actual.constValue) + "'");
            }
            conflict = true;
            return false;
        }
        return true;
    }
    if (pattern.isTypeParam()) {
        const auto it = bindings.find(pattern.name);
        if (it == bindings.end()) {
            bindings[pattern.name] = actual;
            return true;
        }
        if (!(it->second == actual)) {
            if (!conflict) {
                reportError(loc, "E0505",
                            "cannot infer type parameter '" + pattern.name +
                                "': conflicting argument types '" + typeName(it->second) +
                                "' and '" + typeName(actual) + "'");
            }
            conflict = true;
            return false;
        }
        return true;
    }
    if (!typeContainsTypeParam(pattern)) return true;
    const auto unifyDelegateInstance = [&](int templateIndex, const std::vector<Type>& patternArgs,
                                           const Type& actualType) -> bool {
        const auto fail = [&]() {
            if (!conflict) {
                reportError(loc, "E0505",
                            "cannot infer type parameters from argument of type '" +
                                typeName(actualType) + "' for parameter type '" +
                                typeName(pattern) + "'");
            }
            conflict = true;
            return false;
        };
        if (templateIndex < 0 || actualType.kind != Type::Kind::Delegate ||
            actualType.delegateId < 0 ||
            static_cast<std::size_t>(actualType.delegateId) >= program_.delegates.size()) {
            return fail();
        }
        const DelegateDef& actualDef =
            *program_.delegates[static_cast<std::size_t>(actualType.delegateId)];
        const std::vector<Type>* actualArgs = genericDelegateArgs(actualType, program_);
        if (actualDef.templateOrigin != templateIndex || !actualArgs ||
            actualArgs->size() != patternArgs.size()) {
            return fail();
        }
        bool ok = true;
        for (std::size_t i = 0; i < patternArgs.size(); ++i) {
            if (!unifyGenericPattern(patternArgs[i], (*actualArgs)[i], namespaceName, usings, loc,
                                     bindings, conflict, params)) {
                ok = false;
            }
        }
        return ok;
    };
    if (pattern.kind == Type::Kind::Delegate) {
        int templateIndex = -1;
        if (const auto it = delegateTemplateIndices_.find(pattern.name);
            it != delegateTemplateIndices_.end()) {
            templateIndex = it->second;
        }
        if (templateIndex < 0) {
            templateIndex = findDelegateTemplateIndex(pattern.name, namespaceName, usings);
        }
        return unifyDelegateInstance(templateIndex, pattern.typeArgs, actual);
    }
    if (pattern.isArray()) {
        if (!actual.isArray()) {
            if (!conflict) {
                reportError(loc, "E0505",
                            "cannot infer type parameters from argument of type '" +
                                typeName(actual) + "' for parameter type '" + typeName(pattern) + "'");
            }
            conflict = true;
            return false;
        }
        if (pattern.arrayLengthExpr) {
            if (pattern.arrayLengthExpr->kind == Expr::Kind::Var &&
                isConstParamName(pattern.arrayLengthExpr->name)) {
                if (!bindConst(pattern.arrayLengthExpr->name, actual.arrayLength)) return false;
            } else {
                const auto lengthExpression = substitutePatternExpr(pattern.arrayLengthExpr);
                if (!lengthExpression || referencesConstParam(*lengthExpression)) {
                    if (!conflict) {
                        reportError(loc, "E0902",
                                    "cannot infer const parameter from array length expression; supply explicit arguments with '::<...>'");
                    }
                    conflict = true;
                    return false;
                }
                ConstValue length;
                if (!constEval_ ||
                    !constEval_->evaluateConstant(*lengthExpression, Type::I32,
                                                  namespaceName, usings, length, nullptr)) {
                    if (!conflict) {
                        reportError(loc, "E0700", "array length must be an i32 constant expression");
                    }
                    conflict = true;
                    return false;
                }
                const std::int32_t resolved =
                    static_cast<std::int32_t>(static_cast<std::uint32_t>(length.bits));
                if (resolved <= 0 || static_cast<std::uint32_t>(resolved) != actual.arrayLength) {
                    if (!conflict) {
                        reportError(loc, "E0505",
                                    "cannot infer type parameters: array length " +
                                        std::to_string(resolved) + " does not match '" +
                                        typeName(actual) + "'");
                    }
                    conflict = true;
                    return false;
                }
            }
        } else if (pattern.arrayLength != actual.arrayLength) {
            if (!conflict) {
                reportError(loc, "E0505",
                            "cannot infer type parameters: array length " +
                                std::to_string(pattern.arrayLength) + " does not match '" +
                                typeName(actual) + "'");
            }
            conflict = true;
            return false;
        }
        return unifyGenericPattern(pattern.arrayElement(), actual.arrayElement(), namespaceName,
                                   usings, loc, bindings, conflict, params);
    }
    if (pattern.kind == Type::Kind::Struct) {
        if (actual.kind == Type::Kind::Struct && actual.structId >= 0 &&
            static_cast<std::size_t>(actual.structId) < program_.structs.size()) {
            const int templateIndex = findStructTemplateIndex(pattern.name, namespaceName, usings);
            const StructDef& actualDef = *program_.structs[static_cast<std::size_t>(actual.structId)];
            if (templateIndex < 0 || actualDef.templateOrigin != templateIndex ||
                actualDef.typeArgs.size() != pattern.typeArgs.size()) {
                if (!conflict) {
                    reportError(loc, "E0505",
                                "cannot infer type parameters from argument of type '" +
                                    typeName(actual) + "' for parameter type '" + typeName(pattern) + "'");
                }
                conflict = true;
                return false;
            }
            bool ok = true;
            for (std::size_t i = 0; i < pattern.typeArgs.size(); ++i) {
                if (!unifyGenericPattern(pattern.typeArgs[i], actualDef.typeArgs[i], namespaceName,
                                         usings, loc, bindings, conflict, params)) {
                    ok = false;
                }
            }
            return ok;
        }
        if (actual.isEnum() && actual.enumId >= 0 &&
            static_cast<std::size_t>(actual.enumId) < program_.enums.size()) {
            const int templateIndex = findEnumTemplateIndex(pattern.name, namespaceName, usings);
            const EnumDef& actualDef = *program_.enums[static_cast<std::size_t>(actual.enumId)];
            if (templateIndex < 0 || actualDef.templateOrigin != templateIndex ||
                actualDef.typeArgs.size() != pattern.typeArgs.size()) {
                if (!conflict) {
                    reportError(loc, "E0505",
                                "cannot infer type parameters from argument of type '" +
                                    typeName(actual) + "' for parameter type '" + typeName(pattern) + "'");
                }
                conflict = true;
                return false;
            }
            bool ok = true;
            for (std::size_t i = 0; i < pattern.typeArgs.size(); ++i) {
                if (!unifyGenericPattern(pattern.typeArgs[i], actualDef.typeArgs[i], namespaceName,
                                         usings, loc, bindings, conflict, params)) {
                    ok = false;
                }
            }
            return ok;
        }
        if (actual.kind == Type::Kind::Delegate) {
            const int templateIndex = findDelegateTemplateIndex(pattern.name, namespaceName, usings);
            return unifyDelegateInstance(templateIndex, pattern.typeArgs, actual);
        }
        if (!conflict) {
            reportError(loc, "E0505",
                        "cannot infer type parameters from argument of type '" +
                            typeName(actual) + "' for parameter type '" + typeName(pattern) + "'");
        }
        conflict = true;
        return false;
    }
    if (!conflict) {
        reportError(loc, "E0505",
                    "cannot infer type parameters from parameter type '" + typeName(pattern) + "'");
    }
    conflict = true;
    return false;
}

bool Sema::finalizeInferredGenericArgs(const std::vector<TypeParam>& params,
                                     const std::unordered_map<std::string, Type>& bindings,
                                     bool argError, SourceLoc loc,
                                     std::vector<Type>& concreteArgs) {
    concreteArgs.clear();
    bool failed = false;
    for (const auto& param : params) {
        const auto it = bindings.find(param.name);
        if (it == bindings.end() || it->second == Type::Error) {
            if (!argError) {
                if (param.isConst) {
                    reportError(loc, "E0902", "cannot infer const parameter '" + param.name +
                                                  "'; supply explicit arguments with '::<...>'");
                } else {
                    reportError(loc, "E0504", "cannot infer type parameter '" + param.name +
                                                  "'; supply explicit type arguments with '::<...>'");
                }
            }
            failed = true;
            continue;
        }
        if (param.isConst) {
            if (!it->second.isConstInt()) {
                reportError(loc, "E0901", "invalid inferred const argument for '" + param.name + "'");
                failed = true;
                continue;
            }
            const std::int64_t value = it->second.constValue;
            if (value < static_cast<std::int64_t>(std::numeric_limits<std::int32_t>::min()) ||
                value > static_cast<std::int64_t>(std::numeric_limits<std::int32_t>::max())) {
                reportError(loc, "E0901", "inferred const argument for '" + param.name +
                                              "' is out of range for 'i32'");
                failed = true;
                continue;
            }
            concreteArgs.push_back(Type::constInt(value));
            continue;
        }
        concreteArgs.push_back(it->second);
        if (!isValidTypeArgument(it->second)) {
            if (it->second.kind == Type::Kind::Delegate) {
                reportError(loc, "E0704", "delegate type '" + typeName(it->second) +
                                              "' is not allowed as a generic type argument");
            }
            reportError(loc, "E0503", "invalid inferred type argument for '" + param.name +
                                            "': type '" + typeName(it->second) + "' is not allowed");
            failed = true;
        }
    }
    return !failed && concreteArgs.size() == params.size();
}

Sema::EnumLookup Sema::lookupEnumName(const std::string& name, const std::string& namespaceName,
                                      const std::vector<UsingDecl>& usings) const {
    EnumLookup result;
    const std::string resolvedName =
        name.find('.') != std::string::npos ? rewriteUsingAlias(name, usings) : name;
    int found = -1;
    int foundTemplate = -1;
    bool privateFound = false;
    bool ambiguous = false;
    bool sawEnum = false;
    bool sawOther = false;
    const auto visibleStruct = [&](const std::string& key) {
        const auto it = structs_.find(key);
        if (it != structs_.end()) {
            const StructDef& def = *program_.structs[static_cast<std::size_t>(it->second)];
            return def.isPublic || def.namespaceName == namespaceName;
        }
        const auto tmpl = structTemplateIndices_.find(key);
        if (tmpl != structTemplateIndices_.end()) {
            const StructDef& def =
                *program_.structTemplates[static_cast<std::size_t>(tmpl->second)];
            return def.isPublic || def.namespaceName == namespaceName;
        }
        return false;
    };
    const auto visibleFunction = [&](const std::string& key) {
        const auto it = functions_.find(key);
        if (it != functions_.end()) {
            const Function& fn = *program_.functions[static_cast<std::size_t>(it->second)];
            return fn.isPublic || fn.namespaceName == namespaceName;
        }
        const auto tmpl = functionTemplateIndices_.find(key);
        if (tmpl != functionTemplateIndices_.end()) {
            const Function& fn =
                *program_.functionTemplates[static_cast<std::size_t>(tmpl->second)];
            return fn.isPublic || fn.namespaceName == namespaceName;
        }
        return isBuiltin(key);
    };
    const auto visibleEnum = [&](const std::string& key) {
        const auto eit = enums_.find(key);
        if (eit != enums_.end()) {
            const EnumDef& def = *program_.enums[static_cast<std::size_t>(eit->second)];
            if (def.isPublic || def.namespaceName == namespaceName) return true;
        }
        const auto etit = enumTemplateIndices_.find(key);
        if (etit != enumTemplateIndices_.end()) {
            const EnumDef& def =
                *program_.enumTemplates[static_cast<std::size_t>(etit->second)];
            if (def.isPublic || def.namespaceName == namespaceName) return true;
        }
        return false;
    };
    const auto visibleDelegateTemplate = [&](const std::string& key) {
        const auto dit = delegateTemplateIndices_.find(key);
        if (dit != delegateTemplateIndices_.end()) {
            const DelegateDef& def =
                *program_.delegateTemplates[static_cast<std::size_t>(dit->second)];
            if (def.isPublic || def.namespaceName == namespaceName) return true;
        }
        return false;
    };
    const auto hasVisibleCandidate = [&](const std::string& key) {
        return visibleEnum(key) || visibleStruct(key) || visibleFunction(key) ||
               visibleDelegateTemplate(key);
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
                if ((found >= 0 && found != eit->second) || foundTemplate >= 0) {
                    ambiguous = true;
                }
                found = eit->second;
                sawEnum = true;
            }
        }
        const auto etit = enumTemplateIndices_.find(key);
        if (etit != enumTemplateIndices_.end()) {
            const EnumDef& def =
                *program_.enumTemplates[static_cast<std::size_t>(etit->second)];
            if (!def.isPublic && def.namespaceName != namespaceName) {
                privateFound = true;
            } else {
                keyEnum = true;
                if (found >= 0 || (foundTemplate >= 0 && foundTemplate != etit->second)) {
                    ambiguous = true;
                }
                foundTemplate = etit->second;
                sawEnum = true;
            }
        }
        const bool keyOther = visibleStruct(key) || visibleFunction(key) ||
                              visibleDelegateTemplate(key);
        if (keyOther) {
            sawOther = true;
            if (keyEnum) ambiguous = true;
        }
        if (keyEnum && sawOther) ambiguous = true;
        if (keyOther && sawEnum) ambiguous = true;
    };
    if (resolvedName.find('.') != std::string::npos) {
        consider(resolvedName);
    } else {
        const std::string currentKey = qualifyName(namespaceName, resolvedName);
        if (hasVisibleCandidate(currentKey)) {
            consider(currentKey);
        } else {
            for (const auto& key : simpleImportTargets(resolvedName, usings)) consider(key);
        }
    }
    if (ambiguous) {
        result.status = EnumLookup::Status::Ambiguous;
    } else if (found >= 0) {
        result.status = EnumLookup::Status::Found;
        result.enumId = found;
    } else if (foundTemplate >= 0) {
        result.status = EnumLookup::Status::TemplateFound;
        result.templateId = foundTemplate;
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
    if (currentFunction_ && currentFunction_->isMethod && !currentFunction_->ownerIsEnum &&
        currentFunction_->methodKind != MethodKind::SynthesizedDefault &&
        currentFunction_->ownerId >= 0 &&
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
                                           const std::vector<UsingDecl>& usings) const {
    EnumValueLookup result;
    if (path.empty()) return result;
    const std::string resolvedPath =
        path.find('.') != std::string::npos ? rewriteUsingAlias(path, usings) : path;
    const std::size_t dot = resolvedPath.rfind('.');
    if (dot != std::string::npos) {
        const std::string prefix = resolvedPath.substr(0, dot);
        const std::string last = resolvedPath.substr(dot + 1);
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
        if (el.status == EnumLookup::Status::TemplateFound) {
            const EnumDef& tmpl =
                *program_.enumTemplates[static_cast<std::size_t>(el.templateId)];
            result.enumName = tmpl.name;
            result.variantName = last;
            result.templateId = el.templateId;
            for (std::size_t i = 0; i < tmpl.variants.size(); ++i) {
                if (tmpl.variants[i].name == last) {
                    result.status = EnumValueLookup::Status::TemplateFound;
                    result.variant = static_cast<int>(i);
                    result.discriminant = tmpl.variants[i].value;
                    return result;
                }
            }
            result.status = EnumValueLookup::Status::TemplateUnknownVariant;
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
        const EnumLookup whole = lookupEnumName(resolvedPath, namespaceName, usings);
        if (whole.status == EnumLookup::Status::Found) {
            result.status = EnumValueLookup::Status::EnumType;
            result.enumId = whole.enumId;
            result.enumName = program_.enums[static_cast<std::size_t>(whole.enumId)]->name;
        } else if (whole.status == EnumLookup::Status::TemplateFound) {
            result.status = EnumValueLookup::Status::EnumType;
            result.templateId = whole.templateId;
            result.enumName = program_.enumTemplates[static_cast<std::size_t>(whole.templateId)]->name;
        } else if (whole.status == EnumLookup::Status::Private) {
            result.status = EnumValueLookup::Status::Private;
            result.enumName = resolvedPath;
        } else if (whole.status == EnumLookup::Status::Ambiguous) {
            result.status = EnumValueLookup::Status::Ambiguous;
            result.enumName = resolvedPath;
        }
        return result;
    }
    const EnumLookup el = lookupEnumName(resolvedPath, namespaceName, usings);
    if (el.status == EnumLookup::Status::Found) {
        result.status = EnumValueLookup::Status::EnumType;
        result.enumId = el.enumId;
        result.enumName = program_.enums[static_cast<std::size_t>(el.enumId)]->name;
    } else if (el.status == EnumLookup::Status::TemplateFound) {
        result.status = EnumValueLookup::Status::EnumType;
        result.templateId = el.templateId;
        result.enumName = program_.enumTemplates[static_cast<std::size_t>(el.templateId)]->name;
    } else if (el.status == EnumLookup::Status::Private) {
        result.status = EnumValueLookup::Status::Private;
        result.enumName = resolvedPath;
    } else if (el.status == EnumLookup::Status::Ambiguous) {
        result.status = EnumValueLookup::Status::Ambiguous;
        result.enumName = resolvedPath;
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
    expr.typeArgs.clear();
    expr.hasExplicitTypeArgs = false;
}

void Sema::validateEnums() {
    for (auto& up : program_.enums) validateEnumDeclaration(*up);
}

const Sema::LocalInfo* Sema::findLocal(const std::string& name) const {
    for (auto it = scopes_.rbegin(); it != scopes_.rend(); ++it) {
        const auto found = it->find(name);
        if (found != it->end()) return &found->second;
    }
    return nullptr;
}

std::unordered_map<std::string, ConstValue> Sema::visibleLocalConstants() const {
    std::unordered_map<std::string, ConstValue> out;
    std::unordered_set<std::string> seen;
    for (auto it = scopes_.rbegin(); it != scopes_.rend(); ++it) {
        for (const auto& entry : *it) {
            if (!seen.insert(entry.first).second) continue;
            if (entry.second.kind == LocalKind::Const) {
                out.emplace(entry.first, entry.second.constantValue);
            }
        }
    }
    return out;
}

const Sema::LocalInfo* Sema::directView(const Expr& expr) const {
    if (expr.kind != Expr::Kind::Var) return nullptr;
    const LocalInfo* local = findLocal(expr.name);
    if (!local || local->kind != LocalKind::View) return nullptr;
    return local;
}

bool Sema::hasLocalNonConstantSymbol(const std::string& name) const {
    if (!currentFunction_) return false;
    const std::string key = qualifyName(currentFunction_->namespaceName, name);
    return structs_.contains(key) || enums_.contains(key) || interfaces_.contains(key) ||
           functions_.contains(key) || structTemplateIndices_.contains(key) ||
           enumTemplateIndices_.contains(key) || functionTemplateIndices_.contains(key) ||
           delegateTemplateIndices_.contains(key) || isBuiltin(key);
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
        reportError(loc, "E0310", std::string("type mismatch: expected '") + typeName(expected) +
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
    if (isArrayLiteral(a) && !isArrayLiteral(b)) {
        const Type t = checkExpr(b, Type::Error);
        checkExpr(a, t.isArray() ? t : Type::Error);
        return t;
    }
    if (isArrayLiteral(b) && !isArrayLiteral(a)) {
        const Type t = checkExpr(a, Type::Error);
        checkExpr(b, t.isArray() ? t : Type::Error);
        return t;
    }
    const Type t = checkExpr(a, Type::Error);
    checkExpr(b, t);
    return t;
}

void Sema::checkBorrow(const Expr& arg) {
    if (arg.kind == Expr::Kind::EnvLoad) {
        reportError(arg.loc, "E0712", "cannot borrow captured variable '" + arg.name + "'");
        return;
    }
    if (arg.constant) return;
    const Expr* root = placeRoot(&arg);
    if (!root) {
        reportError(arg.loc, "E0361", "borrow requires a variable");
    } else if (arg.mode == Mode::Ref) {
        const auto* local = findLocal(root->name);
        if (local && !local->isMutable) {
            reportError(arg.loc, "E0362", "cannot borrow immutable variable '" + root->name + "' as 'ref'");
        }
    }
}

void Sema::validateArgumentMode(Expr& arg, bool hasParam, Mode paramMode,
                                const std::string& callee,
                                std::unordered_map<int, Mode>& borrows) {
    bool modeMismatch = false;
    if (hasParam) {
        if (arg.mode == Mode::Value && paramMode != Mode::Value) {
            arg.mode = paramMode;
        } else if (arg.mode != paramMode) {
            reportError(arg.loc, "E0360", "argument mode does not match parameter of '" + callee + "'");
            modeMismatch = true;
        }
    }
    if (arg.constant && arg.mode != Mode::Value) {
        if (!modeMismatch) {
            reportError(arg.loc, "E0467", "a constant cannot be borrowed as a place");
        }
        return;
    }
    if (arg.mode == Mode::Value) {
        if (hasParam) consumeOwner(arg);
        return;
    }
    checkBorrow(arg);
    const Expr* root = placeRoot(&arg);
    if (!root || root->symbol < 0) return;
    const auto [it, inserted] = borrows.emplace(root->symbol, arg.mode);
    if (!inserted && (arg.mode == Mode::Ref || it->second == Mode::Ref)) {
        reportError(arg.loc, "E0363", "conflicting borrows of '" + root->name + "' in one call");
    }
}

void Sema::checkArgument(Expr& arg, bool hasParam, Type paramType, Mode paramMode,
                         const std::string& callee,
                         std::unordered_map<int, Mode>& borrows, bool nativeBoundary,
                         bool alreadyChecked) {
    const LocalInfo* viewArg = directView(arg);
    const bool ownedParam = hasParam && paramMode == Mode::Value &&
                            (paramType == Type::Buffer || paramType.kind == Type::Kind::Struct || paramType.isArray());
    if (viewArg && (ownedParam || nativeBoundary)) {
        reportError(arg.loc, "E0608",
                    "view '" + arg.name + "' cannot be used where an owned value is required");
    }
    if (!alreadyChecked) checkExpr(arg, hasParam ? paramType : Type::Error);
    if (hasParam && paramType.kind == Type::Kind::Delegate && paramMode == Mode::Value &&
        arg.type.kind == Type::Kind::Delegate) {
        if (arg.delegateInParam) {
            reportError(arg.loc, "E0713",
                        "'in delegate' parameter cannot be passed by value to '" + callee + "'");
        } else if (arg.delegateFrameEnv) {
            reportError(arg.loc, "E0713",
                        "capturing closure cannot be passed by value to '" + callee + "'");
        }
    }
    validateArgumentMode(arg, hasParam, paramMode, callee, borrows);
}

void Sema::checkValue(Expr& e, const Type& expected) {
    checkExpr(e, expected);
    consumeOwner(e);
}

void Sema::consumeOwner(Expr& e, bool dropping) {
    if (e.type == Type::Error || (!dropping && !program_.isMove(e.type))) return;
    if (e.kind == Expr::Kind::Member || e.kind == Expr::Kind::Index) {
        reportError(e.loc, dropping ? "E0704" : "E0702",
                    dropping ? "cannot drop a field or element" : "cannot move a field or element");
        return;
    }
    if (!dropping && (e.kind == Expr::Kind::Call || e.kind == Expr::Kind::Construct ||
                      e.kind == Expr::Kind::ArrayLit)) return;
    const auto* local = e.kind == Expr::Kind::Var ? findLocal(e.name) : nullptr;
    if (!program_.isMove(e.type) || !local || local->mode != Mode::Value) {
        if (dropping) {
            reportError(e.loc, "E0601", "only a whole owning value can be dropped");
        } else if (!local || local->kind != LocalKind::View) {
            reportError(e.loc, "E0371", "cannot transfer ownership of a borrowed value or an ambiguous expression");
        }
        return;
    }
    e.take = true;
}

void Sema::checkViewDecl(Stmt& s, Function& fn) {
    Mode viewMode = s.mode;
    if (viewMode == Mode::Value) viewMode = s.isMut ? Mode::Ref : Mode::In;
    s.mode = viewMode;
    const bool declaredTypeParam = s.declaredType.isTypeParam();
    Type declaredType = declaredTypeParam
                            ? Type::Error
                            : resolveType(s.declaredType, fn.namespaceName, fn.usings, s.loc);
    s.declaredType = declaredType;
    bool ok = viewMode == Mode::In || viewMode == Mode::Ref;
    if (findLocal(s.name) != nullptr) {
        reportError(s.loc, "E0304", "redefinition of '" + s.name + "'");
        ok = false;
    }
    Expr* init = s.expr.get();
    const bool initWasVar = init && init->kind == Expr::Kind::Var;
    const ViewRootChainInfo preChain = init ? viewRootChain(*init) : ViewRootChainInfo{};
    bool captureRoot = false;
    if (preChain.rootVar) {
        const LocalInfo* captured = findLocal(preChain.rootVar->name);
        if (captured && captured->kind == LocalKind::Capture) {
            reportError(init->loc, "E0712",
                        "cannot borrow captured variable '" + preChain.rootVar->name + "'");
            captureRoot = true;
        }
    }
    if (init) checkExpr(*init, Type::Error);
    const bool initNowVar = init && init->kind == Expr::Kind::Var;
    const ViewRootChainInfo postChain = init ? viewRootChain(*init) : ViewRootChainInfo{};
    const bool initIsChain = postChain.member || postChain.containsIndex;
    const bool initByteIndex = init && preChain.containsIndex &&
                               init->kind == Expr::Kind::Call &&
                               (init->builtin == "$Buffer.ReadByte" ||
                                init->builtin == "$Str.ByteAt");
    const bool declaredStr = declaredType == Type::Str;
    const bool deferred = declaredStr || initByteIndex;
    const bool declaredError = declaredType == Type::Error && !declaredTypeParam;
    const bool declaredSupported = declaredType == Type::Buffer || declaredType.isArray() ||
                                   (declaredType.kind == Type::Kind::Struct &&
                                    declaredType.structId >= 0);
    const bool declaredUnsupported = declaredTypeParam || (!declaredSupported && !declaredError);
    const Expr* chainRootExpr = postChain.rootVar;
    if (!chainRootExpr && initIsChain && captureRoot) chainRootExpr = preChain.rootVar;
    const LocalInfo* chainRoot = chainRootExpr ? findLocal(chainRootExpr->name) : nullptr;
    const bool chainRootIsPlace = chainRoot && chainRoot->kind != LocalKind::Const;
    const LocalInfo* owner = initNowVar ? findLocal(init->name) : nullptr;
    const LocalInfo* rootLocal = nullptr;
    if (initIsChain) {
        rootLocal = chainRoot;
    } else if (initNowVar) {
        rootLocal = owner;
    }
    const bool sourceIsView = rootLocal && rootLocal->kind == LocalKind::View &&
                              (initIsChain || initNowVar);
    bool sourceViewValid = false;
    int sourceOwnerSlot = -1;
    if (sourceIsView) {
        auto vit = viewSlots_.find(rootLocal->slot);
        if (vit != viewSlots_.end() && vit->second.valid && vit->second.ownerSlot >= 0) {
            sourceViewValid = true;
            sourceOwnerSlot = vit->second.ownerSlot;
        }
    }
    if (deferred) {
        reportError(s.loc, "E0609", "this view form is deferred");
        ok = false;
    } else if (declaredType.kind == Type::Kind::Delegate ||
               (declaredType.kind == Type::Kind::Array &&
                declaredType.arrayElement().kind == Type::Kind::Delegate)) {
        reportError(s.loc, "E0704", "delegate types cannot be used in views");
        ok = false;
    } else if (declaredUnsupported) {
        reportError(s.loc, "E0606",
                    "view type must be 'buffer', a concrete struct or a concrete array");
        ok = false;
    } else if (declaredError) {
        ok = false;
    } else if (init && init->type == Type::Error) {
        ok = false;
    } else if (initIsChain) {
        if (!chainRootIsPlace) {
            if (!captureRoot) {
                reportError(s.loc, "E0607", "a view must be initialized from a named owner place");
            }
            ok = false;
        } else {
            if (captureRoot) ok = false;
            if (declaredType != init->type) {
                reportError(init->loc, "E0310", std::string("type mismatch: expected '") +
                                                     typeName(declaredType) + "', found '" +
                                                     typeName(init->type) + "'");
                ok = false;
            } else if (viewMode == Mode::Ref && !chainRoot->isMutable) {
                reportError(s.loc, "E0362",
                            "cannot create a 'ref' view from immutable owner '" +
                                chainRootExpr->name + "'");
                ok = false;
            }
        }
    } else if (initNowVar) {
        if (!owner) {
            ok = false;
        } else if (owner->type != declaredType) {
            reportError(init->loc, "E0310", std::string("type mismatch: expected '") +
                                                 typeName(declaredType) + "', found '" +
                                                 typeName(owner->type) + "'");
            ok = false;
        } else if (viewMode == Mode::Ref && !owner->isMutable) {
            reportError(s.loc, "E0362", "cannot create a 'ref' view from immutable owner '" + init->name + "'");
            ok = false;
        }
    } else if (init && !initWasVar) {
        reportError(s.loc, "E0607", "a view must be initialized from a named owner place");
        ok = false;
    } else {
        ok = false;
    }
    if (sourceIsView && !sourceViewValid) ok = false;
    const int slot = allocateLocalSlots(1, s.loc);
    s.localSlot = slot;
    int ownerSlot = -1;
    if (sourceIsView) {
        if (sourceViewValid) ownerSlot = sourceOwnerSlot;
    } else if (rootLocal) {
        ownerSlot = rootLocal->slot;
    }
    LocalInfo info;
    info.type = declaredType;
    info.isMutable = viewMode == Mode::Ref;
    info.slot = slot;
    info.mode = viewMode;
    info.kind = LocalKind::View;
    info.ownerSlot = ownerSlot;
    info.provenance = s.provenance;
    if (rootLocal) mergeProvenance(info.provenance, rootLocal->provenance);
    scopes_.back()[s.name] = info;
    ViewInfo view;
    view.slot = slot;
    view.ownerSlot = ownerSlot;
    view.mode = viewMode;
    view.type = declaredType;
    view.valid = ok;
    viewSlots_[slot] = view;
}

Type Sema::checkIndex(Expr& e) {
    const bool write = e.kind == Expr::Kind::Assign;
    Expr& index = write ? *e.a : e;
    Expr& base = *index.a;
    const Type type = checkExpr(base, Type::Error);
    if (type.isArray()) {
        if (program_.isMove(type) && !placeRoot(&base)) {
            reportError(base.loc, "E0702", "indexing a Move array requires an owning place");
        }
        checkExpr(*index.b, Type::I32);
        if (!base.provenance.typeArgs.empty()) index.provenance = base.provenance.typeArgs.front();
        index.type = type.arrayElement();
        return index.type;
    }
    if (type == Type::Buffer) {
        base.mode = write ? Mode::Ref : Mode::In;
        checkBorrow(base);
        e.builtin = write ? "$Buffer.WriteByte" : "$Buffer.ReadByte";
    } else if (type == Type::Str && !write) {
        e.builtin = "$Str.ByteAt";
    } else {
        reportError(e.loc, "E0324", write ? "indexed assignment requires a mutable buffer or array" :
                                          "indexing requires a buffer, array or str");
        return Type::Error;
    }
    checkExpr(*index.b, Type::I32);
    e.args.push_back(std::move(index.a));
    e.args.push_back(std::move(index.b));
    if (write) {
        if (e.op != TokenKind::Eq) reportError(e.loc, "E0325", "compound assignment on buffers is not supported");
        checkExpr(*e.b, Type::I32);
        e.args.push_back(std::move(e.b));
        e.a.reset();
    }
    e.kind = Expr::Kind::Call;
    return write ? Type::Void : Type::I32;
}

Sema::CallLookup Sema::lookupCall(const std::string& name, const Function& caller) const {
    CallLookup result;
    const std::string resolvedName =
        name.find('.') != std::string::npos ? rewriteUsingAlias(name, caller.usings) : name;
    const auto consider = [&](const std::string& key) {
        const auto site = structTemplateIndices_.find(key);
        if (site != structTemplateIndices_.end()) {
            const StructDef& def =
                *program_.structTemplates[static_cast<std::size_t>(site->second)];
            if (!def.isPublic && def.namespaceName != caller.namespaceName) {
                result.ctorPrivate = true;
            } else {
                if (result.ctorId >= 0 || result.enumId >= 0 || !result.target.empty() ||
                    result.structTemplateId >= 0 || result.enumTemplateId >= 0 ||
                    result.functionTemplateId >= 0) {
                    result.ambiguous = true;
                }
                result.structTemplateId = site->second;
            }
        }
        const auto sit = structs_.find(key);
        if (sit != structs_.end()) {
            const StructDef& def = *program_.structs[static_cast<std::size_t>(sit->second)];
            if (!def.isPublic && def.namespaceName != caller.namespaceName) {
                result.ctorPrivate = true;
            } else {
                if ((result.ctorId >= 0 && result.ctorId != sit->second) || !result.target.empty() ||
                    result.enumId >= 0 || result.structTemplateId >= 0 ||
                    result.enumTemplateId >= 0 || result.functionTemplateId >= 0) {
                    result.ambiguous = true;
                }
                result.ctorId = sit->second;
            }
        }
        const auto eite = enumTemplateIndices_.find(key);
        if (eite != enumTemplateIndices_.end()) {
            const EnumDef& def =
                *program_.enumTemplates[static_cast<std::size_t>(eite->second)];
            if (!def.isPublic && def.namespaceName != caller.namespaceName) {
                result.enumPrivate = true;
            } else {
                if (result.enumId >= 0 || result.ctorId >= 0 || !result.target.empty() ||
                    result.structTemplateId >= 0 || result.enumTemplateId >= 0 ||
                    result.functionTemplateId >= 0) {
                    result.ambiguous = true;
                }
                result.enumTemplateId = eite->second;
            }
        }
        const auto eit = enums_.find(key);
        if (eit != enums_.end()) {
            const EnumDef& def = *program_.enums[static_cast<std::size_t>(eit->second)];
            if (!def.isPublic && def.namespaceName != caller.namespaceName) {
                result.enumPrivate = true;
            } else {
                if ((result.enumId >= 0 && result.enumId != eit->second) ||
                    result.ctorId >= 0 || !result.target.empty() ||
                    result.structTemplateId >= 0 || result.enumTemplateId >= 0 ||
                    result.functionTemplateId >= 0) {
                    result.ambiguous = true;
                }
                result.enumId = eit->second;
            }
        }
        const auto fit = functions_.find(key);
        const auto ftit = functionTemplateIndices_.find(key);
        if (fit != functions_.end()) {
            const auto& fn = *program_.functions[static_cast<std::size_t>(fit->second)];
            if (!fn.isPublic && fn.namespaceName != caller.namespaceName) {
                result.inaccessible = true;
                return;
            }
        } else if (ftit != functionTemplateIndices_.end()) {
            const auto& fn =
                *program_.functionTemplates[static_cast<std::size_t>(ftit->second)];
            if (!fn.isPublic && fn.namespaceName != caller.namespaceName) {
                result.inaccessible = true;
                return;
            }
        } else if (!isBuiltin(key)) {
            return;
        }
        if ((!result.target.empty() && result.target != key) || result.ctorId >= 0 ||
            result.enumId >= 0 || result.structTemplateId >= 0 || result.enumTemplateId >= 0 ||
            (fit != functions_.end() && ftit != functionTemplateIndices_.end())) {
            result.ambiguous = true;
        }
        result.target = key;
        if (ftit != functionTemplateIndices_.end()) result.functionTemplateId = ftit->second;
    };
    if (resolvedName.find('.') != std::string::npos) {
        consider(resolvedName);
    } else {
        consider(qualifyName(caller.namespaceName, resolvedName));
    }
    if (result.ctorId < 0 && result.enumId < 0 && result.structTemplateId < 0 &&
        result.enumTemplateId < 0 && result.functionTemplateId < 0 && result.target.empty()) {
        for (const auto& key : simpleImportTargets(resolvedName, caller.usings)) consider(key);
    }
    return result;
}

Type Sema::checkGenericFunctionCall(Expr& e, int templateIndex) {
    const Function& caller = *currentFunction_;
    const Function& tmpl = *program_.functionTemplates[static_cast<std::size_t>(templateIndex)];
    auto checkArgsUnchecked = [&]() {
        for (auto& arg : e.args) {
            if (arg) checkExpr(*arg, Type::Error);
        }
    };
    std::vector<Type> concreteArgs;
    if (e.hasExplicitTypeArgs) {
        if (e.typeArgs.size() != tmpl.typeParams.size()) {
            reportError(e.loc, "E0502", "generic function '" + tmpl.name + "' expects " +
                                           std::to_string(tmpl.typeParams.size()) +
                                           " type argument(s), got " +
                                           std::to_string(e.typeArgs.size()));
            checkArgsUnchecked();
            return Type::Error;
        }
        if (!resolveConcreteTypeArgs(e.typeArgs, tmpl.typeParams, tmpl.name, "function",
                                     caller.namespaceName, caller.usings, e.loc, concreteArgs)) {
            checkArgsUnchecked();
            return Type::Error;
        }
        const int functionIndex = instantiateFunctionTemplate(templateIndex, concreteArgs, e.loc);
        if (functionIndex < 0) {
            checkArgsUnchecked();
            return Type::Error;
        }
        const Function& fn = *program_.functions[static_cast<std::size_t>(functionIndex)];
        e.symbol = functionIndex;
        if ((fn.isExternal() || fn.isUnsafe) && !unsafeDepth_ && !caller.isUnsafe) {
            reportError(e.loc, "E0380", "call to '" + e.name + "' requires an unsafe block or function");
        }
        if (e.args.size() != fn.params.size()) {
            reportError(e.loc, "E0331", "function '" + e.name + "' expects " +
                                           std::to_string(fn.params.size()) +
                                           " argument(s), got " + std::to_string(e.args.size()));
        }
        std::unordered_map<int, Mode> borrows;
        for (std::size_t i = 0; i < e.args.size(); ++i) {
            Expr& arg = *e.args[i];
            const bool hasParam = i < fn.params.size();
            checkArgument(arg, hasParam, hasParam ? fn.params[i].type : Type::Error,
                          hasParam ? fn.params[i].mode : Mode::Value, e.name, borrows,
                          fn.isExternal());
        }
        return fn.returnType;
    }

    if (e.args.size() != tmpl.params.size()) {
        reportError(e.loc, "E0331", "function '" + e.name + "' expects " +
                                       std::to_string(tmpl.params.size()) +
                                       " argument(s), got " + std::to_string(e.args.size()));
    }
    std::unordered_map<std::string, Type> bindings;
    bool conflict = false;
    bool argError = false;
    std::unordered_map<int, Mode> borrows;
    std::vector<char> hadExpected(e.args.size(), 0);
    for (std::size_t i = 0; i < e.args.size(); ++i) {
        Expr& arg = *e.args[i];
        const bool hasParam = i < tmpl.params.size();
        if (hasParam && !typeContainsTypeParam(tmpl.params[i].type)) {
            Type expected = resolveType(tmpl.params[i].type, tmpl.namespaceName, tmpl.usings,
                                        tmpl.params[i].loc, false, false);
            checkArgument(arg, true, expected, tmpl.params[i].mode, e.name, borrows);
            hadExpected[i] = 1;
            if (arg.type == Type::Error) argError = true;
        } else {
            if (hasParam && isArrayLiteral(arg)) continue;
            checkExpr(arg, Type::Error);
            if (arg.type == Type::Error) argError = true;
            if (hasParam) {
                if (directView(arg) && tmpl.params[i].mode == Mode::Value) {
                    reportError(arg.loc, "E0608",
                                "view '" + arg.name + "' cannot be used where an owned value is required");
                }
                unifyGenericPattern(tmpl.params[i].type, arg.type, tmpl.namespaceName,
                                    tmpl.usings, arg.loc, bindings, conflict, &tmpl.typeParams);
                validateArgumentMode(arg, true, tmpl.params[i].mode, e.name, borrows);
            } else {
                validateArgumentMode(arg, false, Mode::Value, e.name, borrows);
            }
        }
    }
    if (conflict) return Type::Error;
    if (!finalizeInferredGenericArgs(tmpl.typeParams, bindings, argError, e.loc, concreteArgs)) {
        return Type::Error;
    }
    const int functionIndex = instantiateFunctionTemplate(templateIndex, concreteArgs, e.loc);
    if (functionIndex < 0) return Type::Error;
    const Function& fn = *program_.functions[static_cast<std::size_t>(functionIndex)];
    e.symbol = functionIndex;
    if ((fn.isExternal() || fn.isUnsafe) && !unsafeDepth_ && !caller.isUnsafe) {
        reportError(e.loc, "E0380", "call to '" + e.name + "' requires an unsafe block or function");
    }
    for (std::size_t i = 0; i < e.args.size() && i < fn.params.size(); ++i) {
        if (hadExpected[i]) continue;
        Expr& arg = *e.args[i];
        if (isArrayLiteral(arg)) {
            checkArgument(arg, true, fn.params[i].type, fn.params[i].mode, e.name, borrows);
            continue;
        }
        if (arg.type == Type::Error || arg.type == fn.params[i].type) continue;
        reportError(arg.loc, "E0310", "type mismatch: expected '" + typeName(fn.params[i].type) +
                                          "', found '" + typeName(arg.type) + "'");
    }
    return fn.returnType;
}

Type Sema::checkGenericConstruct(Expr& e, int templateIndex) {
    const Function& caller = *currentFunction_;
    const StructDef& tmpl = *program_.structTemplates[static_cast<std::size_t>(templateIndex)];
    if (caller.namespaceName != tmpl.namespaceName) {
        for (const auto& field : tmpl.fields) {
            if (!field.isPublic) {
                reportError(e.loc, "E0329", "cannot initialize private field '" + field.name + "'");
                return Type::Error;
            }
        }
    }
    auto composeProvenance = [&]() {
        std::vector<Type> patterns;
        patterns.reserve(tmpl.fields.size());
        for (const auto& field : tmpl.fields) patterns.push_back(field.type);
        return constructedProvenance(tmpl.typeParams, patterns, e.args);
    };
    auto checkArgsUnchecked = [&]() {
        for (auto& arg : e.args) {
            if (arg) checkExpr(*arg, Type::Error);
        }
    };
    std::vector<Type> concreteArgs;
    if (e.hasExplicitTypeArgs) {
        if (e.typeArgs.size() != tmpl.typeParams.size()) {
            reportError(e.loc, "E0502", "generic struct '" + tmpl.name + "' expects " +
                                           std::to_string(tmpl.typeParams.size()) +
                                           " type argument(s), got " +
                                           std::to_string(e.typeArgs.size()));
            checkArgsUnchecked();
            return Type::Error;
        }
        if (!resolveConcreteTypeArgs(e.typeArgs, tmpl.typeParams, tmpl.name, "struct",
                                     caller.namespaceName, caller.usings, e.loc, concreteArgs)) {
            checkArgsUnchecked();
            return Type::Error;
        }
        const int id = instantiateStructTemplate(templateIndex, concreteArgs, e.loc);
        if (id < 0) {
            checkArgsUnchecked();
            return Type::Error;
        }
        e.kind = Expr::Kind::Construct;
        e.symbol = id;
        const Type result = checkConstruct(e);
        e.provenance = composeProvenance();
        return result;
    }

    if (e.args.size() != tmpl.fields.size()) {
        reportError(e.loc, "E0335", "constructor for struct '" + tmpl.name + "' expects " +
                                       std::to_string(tmpl.fields.size()) +
                                       " field argument(s), got " + std::to_string(e.args.size()));
    }
    std::unordered_map<std::string, Type> bindings;
    bool conflict = false;
    bool argError = false;
    std::vector<char> hadExpected(e.args.size(), 0);
    for (std::size_t i = 0; i < e.args.size(); ++i) {
        Expr& arg = *e.args[i];
        if (arg.mode != Mode::Value) {
            reportError(arg.loc, "E0360", "constructor arguments must be passed by value");
        }
        if (directView(arg)) {
            reportError(arg.loc, "E0608",
                        "view '" + arg.name + "' cannot be used where an owned value is required");
        }
        if (i < tmpl.fields.size()) {
            const Type& pattern = tmpl.fields[i].type;
            if (!typeContainsTypeParam(pattern)) {
                Type expected = resolveType(pattern, tmpl.namespaceName, tmpl.usings,
                                            tmpl.fields[i].loc, false, false);
                checkValue(arg, expected);
                hadExpected[i] = 1;
            } else {
                if (isArrayLiteral(arg)) continue;
                checkValue(arg, Type::Error);
                if (arg.type != Type::Error) {
                    unifyGenericPattern(pattern, arg.type, tmpl.namespaceName, tmpl.usings,
                                        arg.loc, bindings, conflict, &tmpl.typeParams);
                }
            }
        } else {
            checkExpr(arg, Type::Error);
        }
        if (arg.type == Type::Error) argError = true;
    }
    if (conflict) return Type::Error;
    if (!finalizeInferredGenericArgs(tmpl.typeParams, bindings, argError, e.loc, concreteArgs)) {
        return Type::Error;
    }
    const int id = instantiateStructTemplate(templateIndex, concreteArgs, e.loc);
    if (id < 0) return Type::Error;
    const StructDef& def = *program_.structs[static_cast<std::size_t>(id)];
    for (std::size_t i = 0; i < e.args.size() && i < def.fields.size(); ++i) {
        if (hadExpected[i]) continue;
        Expr& arg = *e.args[i];
        if (isArrayLiteral(arg)) {
            checkValue(arg, def.fields[i].type);
            continue;
        }
        if (arg.type == Type::Error || arg.type == def.fields[i].type) continue;
        reportError(arg.loc, "E0310", "type mismatch: expected '" + typeName(def.fields[i].type) +
                                          "', found '" + typeName(arg.type) + "'");
    }
    e.kind = Expr::Kind::Construct;
    e.symbol = id;
    e.type = concreteStructType(id);
    e.provenance = composeProvenance();
    return e.type;
}

Type Sema::checkGenericEnumVariantCall(Expr& e, int templateIndex) {
    auto finishWithError = [&]() {
        for (auto& arg : e.args) {
            if (arg) checkExpr(*arg, Type::Error);
        }
        return Type::Error;
    };
    if (templateIndex < 0 ||
        static_cast<std::size_t>(templateIndex) >= program_.enumTemplates.size()) {
        return finishWithError();
    }
    const EnumDef& tmpl = *program_.enumTemplates[static_cast<std::size_t>(templateIndex)];
    const Expr* carrier = e.a.get();
    const Expr* carrierPrefix = carrier ? carrier->a.get() : nullptr;
    if (e.hasExplicitTypeArgs) {
        reportError(e.loc, "E0502", "enum variant '" + tmpl.name + "." + e.name +
                                        "' does not take type arguments");
        return finishWithError();
    }
    if (exprChainHasExplicitTypeArgs(carrierPrefix)) {
        reportError(carrierPrefix->loc, "E0502",
                    "enum path qualifier does not take type arguments");
        return finishWithError();
    }
    int variantIndex = -1;
    for (std::size_t i = 0; i < tmpl.variants.size(); ++i) {
        if (tmpl.variants[i].name == e.name) {
            variantIndex = static_cast<int>(i);
            break;
        }
    }
    if (variantIndex < 0) {
        for (const auto& method : tmpl.methods) {
            if (method && method->name == e.name) {
                reportError(e.loc, "E0406",
                            "method receiver must be an lvalue rooted in a local, parameter, or 'this'");
                return finishWithError();
            }
        }
        reportError(e.loc, "E0412", "enum '" + tmpl.name + "' has no variant '" + e.name + "'");
        return finishWithError();
    }
    const EnumVariant& tmplVariant = tmpl.variants[static_cast<std::size_t>(variantIndex)];
    if (carrier && carrier->hasExplicitTypeArgs) {
        const int enumId = instantiateEnumFromExprArgs(templateIndex, carrier->typeArgs, e.loc);
        if (enumId < 0) return finishWithError();
        const EnumDef& def = *program_.enums[static_cast<std::size_t>(enumId)];
        const EnumVariant& variant = def.variants[static_cast<std::size_t>(variantIndex)];
        const std::string concreteName = typeName(enumTypeFor(enumId));
        if (variant.payloadTypes.empty()) {
            reportError(e.loc, "E0429", "unit variant '" + concreteName + "." + variant.name +
                                             "' cannot be called with arguments");
            return finishWithError();
        }
        if (e.args.size() != variant.payloadTypes.size()) {
            reportError(e.loc, "E0429", "variant '" + concreteName + "." + variant.name + "' expects " +
                                             std::to_string(variant.payloadTypes.size()) +
                                             " argument(s), got " + std::to_string(e.args.size()));
        }
        for (std::size_t i = 0; i < e.args.size(); ++i) {
            Expr& arg = *e.args[i];
            if (arg.mode != Mode::Value) {
                reportError(arg.loc, "E0360", "payload constructor arguments must be passed by value");
            }
            if (directView(arg)) {
                reportError(arg.loc, "E0608",
                            "view '" + arg.name + "' cannot be used where an owned value is required");
            }
            if (i < variant.payloadTypes.size()) checkExpr(arg, variant.payloadTypes[i]);
            else checkExpr(arg, Type::Error);
        }
        e.kind = Expr::Kind::EnumConstruct;
        e.name = variant.name;
        e.enumId = enumId;
        e.variant = variantIndex;
        e.discriminant = variant.value;
        e.a.reset();
        e.b.reset();
        e.c.reset();
        e.builtin.clear();
        e.typeArgs.clear();
        e.hasExplicitTypeArgs = false;
        e.symbol = -1;
        e.field = -1;
        e.mode = Mode::Value;
        e.indirect = false;
        e.take = false;
        e.type = enumTypeFor(enumId);
        e.provenance = constructedProvenance(tmpl.typeParams, tmplVariant.payloadTypes, e.args);
        return e.type;
    }

    if (e.args.size() != tmplVariant.payloadTypes.size()) {
        reportError(e.loc, "E0429", "variant '" + tmpl.name + "." + tmplVariant.name + "' expects " +
                                         std::to_string(tmplVariant.payloadTypes.size()) +
                                         " argument(s), got " + std::to_string(e.args.size()));
    }
    std::unordered_map<std::string, Type> bindings;
    bool conflict = false;
    bool argError = false;
    std::vector<char> hadExpected(e.args.size(), 0);
    for (std::size_t i = 0; i < e.args.size(); ++i) {
        Expr& arg = *e.args[i];
        if (arg.mode != Mode::Value) {
            reportError(arg.loc, "E0360", "payload constructor arguments must be passed by value");
        }
        if (directView(arg)) {
            reportError(arg.loc, "E0608",
                        "view '" + arg.name + "' cannot be used where an owned value is required");
        }
        if (i >= tmplVariant.payloadTypes.size()) {
            checkExpr(arg, Type::Error);
            if (arg.type == Type::Error) argError = true;
            continue;
        }
        const Type& pattern = tmplVariant.payloadTypes[i];
        if (!typeContainsTypeParam(pattern)) {
            Type expected = resolveType(pattern, tmpl.namespaceName, tmpl.usings, arg.loc, false,
                                        false);
            checkExpr(arg, expected == Type::Error ? Type::Error : expected);
            hadExpected[i] = 1;
        } else {
            if (isArrayLiteral(arg)) continue;
            checkExpr(arg, Type::Error);
            if (arg.type != Type::Error) {
                unifyGenericPattern(pattern, arg.type, tmpl.namespaceName, tmpl.usings,
                                    arg.loc, bindings, conflict, &tmpl.typeParams);
            }
        }
        if (arg.type == Type::Error) argError = true;
    }
    if (conflict) return Type::Error;
    std::vector<Type> concreteArgs;
    if (!finalizeInferredGenericArgs(tmpl.typeParams, bindings, argError, e.loc, concreteArgs)) {
        return Type::Error;
    }
    const int enumId = instantiateEnumTemplate(templateIndex, concreteArgs, e.loc);
    if (enumId < 0) return Type::Error;
    const EnumDef& def = *program_.enums[static_cast<std::size_t>(enumId)];
    const EnumVariant& variant = def.variants[static_cast<std::size_t>(variantIndex)];
    for (std::size_t i = 0; i < e.args.size() && i < variant.payloadTypes.size(); ++i) {
        if (hadExpected[i]) continue;
        Expr& arg = *e.args[i];
        if (isArrayLiteral(arg)) {
            checkExpr(arg, variant.payloadTypes[i]);
            continue;
        }
        if (arg.type == Type::Error || arg.type == variant.payloadTypes[i]) continue;
        reportError(arg.loc, "E0310", "type mismatch: expected '" + typeName(variant.payloadTypes[i]) +
                                          "', found '" + typeName(arg.type) + "'");
    }
    e.kind = Expr::Kind::EnumConstruct;
    e.name = variant.name;
    e.enumId = enumId;
    e.variant = variantIndex;
    e.discriminant = variant.value;
    e.a.reset();
    e.b.reset();
    e.c.reset();
    e.builtin.clear();
    e.typeArgs.clear();
    e.hasExplicitTypeArgs = false;
    e.symbol = -1;
    e.field = -1;
    e.mode = Mode::Value;
    e.indirect = false;
    e.take = false;
    e.type = enumTypeFor(enumId);
    e.provenance = constructedProvenance(tmpl.typeParams, tmplVariant.payloadTypes, e.args);
    return e.type;
}

Type Sema::checkCall(Expr& e) {
    const Function& caller = *currentFunction_;
    if (const LocalInfo* local = findLocal(e.name)) {
        if (local->kind == LocalKind::Capture) {
            const bool recursiveSlot =
                local->type.kind == Type::Kind::Delegate && local->isMutable &&
                local->capturedKind != LocalKind::Capture &&
                local->mode == Mode::Value &&
                local->type.delegateId >= 0 &&
                static_cast<std::size_t>(local->type.delegateId) < program_.delegates.size() &&
                !closureContexts_.empty() && allowRecursiveDelegateCapture_;
            if (recursiveSlot) {
                ActiveClosure& context = closureContexts_.back();
                const std::string key = "&" + e.name;
                int captureId = -1;
                const auto foundCapture = context.byName.find(key);
                if (foundCapture == context.byName.end()) {
                    captureId = static_cast<int>(context.captures.size());
                    ClosureCapture capture;
                    capture.name = e.name;
                    capture.type = local->type;
                    capture.sourceSlot = local->slot;
                    capture.envOffset = 0;
                    capture.indirect = true;
                    context.captures.push_back(std::move(capture));
                    context.envLoads.emplace_back();
                    context.byName.emplace(key, captureId);
                } else {
                    captureId = foundCapture->second;
                }
                auto callee = std::make_unique<Expr>();
                callee->kind = Expr::Kind::EnvLoad;
                callee->loc = e.loc;
                callee->name = e.name;
                callee->type = local->type;
                callee->envOffset = static_cast<std::uint32_t>(captureId);
                callee->envIndirect = true;
                context.envLoads[static_cast<std::size_t>(captureId)].push_back(callee.get());
                e.a = std::move(callee);
                return finishDelegateCall(
                    e, *program_.delegates[static_cast<std::size_t>(local->type.delegateId)], {});
            }
            if (local->type.kind == Type::Kind::Delegate) {
                if (local->frameEnv) {
                    reportError(e.loc, "E0711",
                                "capturing closure delegate '" + e.name + "' cannot be captured");
                } else if (local->mode == Mode::In &&
                           local->capturedKind == LocalKind::BorrowedParam) {
                    reportError(e.loc, "E0713",
                                "'in delegate' parameter '" + e.name + "' cannot be captured");
                } else {
                    reportError(e.loc, "E0710",
                                "cannot capture delegate value '" + e.name + "'");
                }
            } else {
                reportError(e.loc, "E0703", "value '" + e.name + "' of type '" +
                                                typeName(local->type) + "' is not callable");
            }
            for (auto& arg : e.args) {
                if (arg) checkExpr(*arg, Type::Error);
            }
            return Type::Error;
        }
        if (local->type.kind != Type::Kind::Delegate) {
            const CallLookup probe = lookupCall(e.name, caller);
            const bool hasCallableSymbol =
                probe.ctorId >= 0 || probe.enumId >= 0 || probe.structTemplateId >= 0 ||
                probe.enumTemplateId >= 0 || probe.functionTemplateId >= 0 ||
                !probe.target.empty();
            if (!hasCallableSymbol) {
                reportError(e.loc, "E0703",
                            "value '" + e.name + "' of type '" + typeName(local->type) +
                                "' is not callable");
                for (auto& arg : e.args) {
                    if (arg) checkExpr(*arg, Type::Error);
                }
                return Type::Error;
            }
        } else {
        if (local->type.kind == Type::Kind::Delegate) {
            const int delegateId = local->type.delegateId;
            if (delegateId < 0 || static_cast<std::size_t>(delegateId) >= program_.delegates.size()) {
                for (auto& arg : e.args) {
                    if (arg) checkExpr(*arg, Type::Error);
                }
                return Type::Error;
            }
            auto callee = std::make_unique<Expr>();
            callee->kind = Expr::Kind::Var;
            callee->loc = e.loc;
            callee->name = e.name;
            callee->type = local->type;
            callee->symbol = local->slot;
            callee->mode = Mode::Value;
            callee->indirect = local->mode != Mode::Value && local->type != Type::Buffer;
            callee->provenance = local->provenance;
            e.a = std::move(callee);
            return finishDelegateCall(
                e, *program_.delegates[static_cast<std::size_t>(delegateId)], {});
        }
        }
    }
    if (captureActive_ && e.name.find('.') == std::string::npos &&
        captureFieldNames_.contains(e.name)) {
        reportError(e.loc, "E0710",
                    "cannot capture outer field '" + e.name + "'");
        for (auto& arg : e.args) {
            if (arg) checkExpr(*arg, Type::Error);
        }
        return Type::Error;
    }
    if (e.name.find('.') == std::string::npos && currentFunction_ &&
        currentFunction_->isMethod && !currentFunction_->ownerIsEnum &&
        currentFunction_->methodKind != MethodKind::SynthesizedDefault &&
        currentFunction_->ownerId >= 0 &&
        static_cast<std::size_t>(currentFunction_->ownerId) < program_.structs.size()) {
        const StructDef& owner =
            *program_.structs[static_cast<std::size_t>(currentFunction_->ownerId)];
        int fieldIndex = -1;
        for (std::size_t fi = 0; fi < owner.fields.size(); ++fi) {
            if (owner.fields[fi].name == e.name) {
                fieldIndex = static_cast<int>(fi);
                break;
            }
        }
        if (fieldIndex >= 0) {
            const StructField& field = owner.fields[static_cast<std::size_t>(fieldIndex)];
            if (field.type.kind != Type::Kind::Delegate || field.type.delegateId < 0 ||
                static_cast<std::size_t>(field.type.delegateId) >= program_.delegates.size()) {
                reportError(e.loc, "E0703",
                            "field '" + e.name + "' of struct '" + owner.name +
                                "' is not a callable delegate");
                for (auto& arg : e.args) {
                    if (arg) checkExpr(*arg, Type::Error);
                }
                return Type::Error;
            }
            auto receiver = std::make_unique<Expr>();
            receiver->kind = Expr::Kind::Var;
            receiver->loc = e.loc;
            receiver->name = "this";
            auto member = std::make_unique<Expr>();
            member->kind = Expr::Kind::Member;
            member->loc = e.loc;
            member->name = e.name;
            member->a = std::move(receiver);
            const Type memberType = checkExpr(*member, Type::Error);
            if (memberType == Type::Error) {
                for (auto& arg : e.args) {
                    if (arg) checkExpr(*arg, Type::Error);
                }
                return Type::Error;
            }
            e.a = std::move(member);
            return finishDelegateCall(
                e, *program_.delegates[static_cast<std::size_t>(field.type.delegateId)], {});
        }
    }
    if (e.name.find('.') != std::string::npos) {
        e.name = rewriteUsingAlias(e.name, caller.usings);
    }
    if (isUnqualifiedAlias(e.name, caller.usings)) {
        reportError(e.loc, "E0474",
                    "namespace alias '" + e.name + "' cannot be used as an unqualified call target");
        for (auto& arg : e.args) {
            if (arg) checkExpr(*arg, Type::Error);
        }
        return Type::Error;
    }
    const CallLookup lookup = lookupCall(e.name, caller);
    if (lookup.ambiguous) {
        reportError(e.loc, "E0332", "ambiguous call to '" + e.name + "'");
        for (auto& arg : e.args) checkExpr(*arg, Type::Error);
        return Type::Error;
    }
    if (lookup.enumTemplateId >= 0) {
        const EnumDef& tmpl = *program_.enumTemplates[static_cast<std::size_t>(lookup.enumTemplateId)];
        reportError(e.loc, "E0416", "enum type '" + tmpl.name +
                                        "' cannot be called as a constructor");
        for (auto& arg : e.args) checkExpr(*arg, Type::Error);
        return Type::Error;
    }
    if (lookup.structTemplateId >= 0) {
        return checkGenericConstruct(e, lookup.structTemplateId);
    }
    if (lookup.functionTemplateId >= 0) {
        return checkGenericFunctionCall(e, lookup.functionTemplateId);
    }
    if (lookup.ctorId >= 0) {
        if (e.hasExplicitTypeArgs) {
            reportError(e.loc, "E0502", "struct '" + e.name + "' does not take type arguments");
        }
        e.kind = Expr::Kind::Construct;
        e.symbol = lookup.ctorId;
        return checkConstruct(e);
    }
    if (lookup.enumId >= 0) {
        if (e.hasExplicitTypeArgs) {
            reportError(e.loc, "E0502", "enum '" + e.name + "' does not take type arguments");
        }
        reportError(e.loc, "E0416", "enum type '" + e.name + "' cannot be called as a constructor");
        for (auto& arg : e.args) checkExpr(*arg, Type::Error);
        return Type::Error;
    }
    if (lookup.target.empty()) {
        const EnumLookup el = lookupEnumName(e.name, caller.namespaceName, caller.usings);
        if (el.status == EnumLookup::Status::Found ||
            el.status == EnumLookup::Status::TemplateFound) {
            reportError(e.loc, "E0416", "enum type '" + e.name + "' cannot be called as a constructor");
            for (auto& arg : e.args) checkExpr(*arg, Type::Error);
            return Type::Error;
        }
        if (el.status == EnumLookup::Status::Private) {
            reportError(e.loc, "E0413", "enum '" + e.name + "' is private");
            for (auto& arg : e.args) checkExpr(*arg, Type::Error);
            return Type::Error;
        }
        if (el.status == EnumLookup::Status::Ambiguous) {
            reportError(e.loc, "E0332", "ambiguous enum type '" + e.name + "'");
            for (auto& arg : e.args) checkExpr(*arg, Type::Error);
            return Type::Error;
        }
        const InterfaceLookup ifaceName = lookupInterface(e.name, caller.namespaceName,
                                                          caller.usings);
        if (ifaceName.status == InterfaceLookup::Status::Found ||
            ifaceName.status == InterfaceLookup::Status::Ambiguous) {
            reportError(e.loc, "E0234",
                        "interface '" + e.name + "' cannot be used as a value or constructor");
            for (auto& arg : e.args) checkExpr(*arg, Type::Error);
            return Type::Error;
        }
        if (ifaceName.status == InterfaceLookup::Status::Private) {
            reportError(e.loc, "E0404", "interface '" + e.name + "' is private");
            for (auto& arg : e.args) checkExpr(*arg, Type::Error);
            return Type::Error;
        }
        if (lookup.ctorPrivate) reportError(e.loc, "E0318", "struct '" + e.name + "' is private");
        else if (lookup.inaccessible) reportError(e.loc, "E0333", "function '" + e.name + "' is private");
        else reportError(e.loc, "E0330", "call to unknown function '" + e.name + "'");
        for (auto& arg : e.args) checkExpr(*arg, Type::Error);
        return Type::Error;
    }
    const std::string& target = lookup.target;

    auto checkArgs = [&](const auto& params, bool nativeBoundary) {
        if (e.args.size() != params.size()) {
            reportError(e.loc, "E0331", "function '" + e.name + "' expects " + std::to_string(params.size()) +
                                               " argument(s), got " + std::to_string(e.args.size()));
        }
        std::unordered_map<int, Mode> borrows;
        for (std::size_t i = 0; i < e.args.size(); ++i) {
            Expr& arg = *e.args[i];
            const bool hasParam = i < params.size();
            checkArgument(arg, hasParam, hasParam ? params[i].type : Type::Error,
                          hasParam ? params[i].mode : Mode::Value, e.name, borrows, nativeBoundary);
        }
    };
    auto it = functions_.find(target);
    if (it != functions_.end()) {
        if (e.hasExplicitTypeArgs) {
            reportError(e.loc, "E0502", "function '" + e.name + "' does not take type arguments");
        }
        e.symbol = it->second;
        const auto& fn = *program_.functions[static_cast<std::size_t>(e.symbol)];
        if ((fn.isExternal() || fn.isUnsafe) && !unsafeDepth_ && !caller.isUnsafe) {
            reportError(e.loc, "E0380", "call to '" + e.name + "' requires an unsafe block or function");
        }
        checkArgs(fn.params, fn.isExternal());
        return fn.returnType;
    }
    const std::string name = target.substr(4);
    const bool layout = name == "Buffer.SizeOf" || name == "Buffer.AlignOf";
    const bool storage = name == "Buffer.Load" || name == "Buffer.Store";
    if (layout || storage) {
        if (e.typeArgs.size() != 1) {
            reportError(e.loc, "E0502", "'" + e.name + "' requires one explicit type argument");
            return Type::Error;
        }
        Type& t = e.typeArgs.front();
        t = resolveType(t, caller.namespaceName, caller.usings, e.loc);
        if (t == Type::Error) return Type::Error;
        if (t == Type::Void || !valueSize(t)) {
            reportError(e.loc, "E0503", "'" + e.name + "' requires a sized type");
            return Type::Error;
        }
        if (storage && program_.isMove(t)) {
            reportError(e.loc, "E0703", "'" + e.name + "' requires a Copy type");
            return Type::Error;
        }
    } else if (e.hasExplicitTypeArgs) {
        reportError(e.loc, "E0502", "function '" + e.name + "' does not take type arguments");
    }
    if (shared_ && name.starts_with("Args.")) {
        reportError(e.loc, "E0397", "Args built-ins are not available in shared libraries");
    }
    e.builtin = "$" + name;
    if (isOutput(name)) {
        if (name == "Console.WriteLine" && e.args.empty()) return Type::Bool;
        checkArgs(std::vector<BuiltinParam>{{Type::Error}}, false);
        if (!e.args.empty()) {
            const Type t = e.args.front()->type;
            if (isInteger(t) || t == Type::Bool || t == Type::Str) e.builtin += std::string(".") + typeName(t);
            else if (t != Type::Error) reportError(e.loc, "E0334", "console output requires an integer, bool or str");
        }
        return Type::Bool;
    }
    const auto& builtin = *findBuiltin(name);
    if (builtin.requiresUnsafe && !unsafeDepth_ && !caller.isUnsafe) {
        reportError(e.loc, "E0380", "call to '" + e.name + "' requires an unsafe block or function");
    }
    if (storage) {
        auto params = builtin.params;
        if (name == "Buffer.Store") params.back().type = e.typeArgs.front();
        checkArgs(params, false);
        return name == "Buffer.Load" ? e.typeArgs.front() : Type::Void;
    }
    checkArgs(builtin.params, false);
    if (layout) {
        const Type& t = e.typeArgs.front();
        const Type& leaf = arrayLeaf(t);
        e.kind = Expr::Kind::IntLit;
        e.builtin.clear();
        if (name == "Buffer.SizeOf") e.intValue = valueSize(t);
        else if (leaf.kind == Type::Kind::Struct) e.intValue = program_.structs[leaf.structId]->align;
        else if (leaf.kind == Type::Kind::PayloadEnum) e.intValue = program_.enums[leaf.enumId]->align;
        else e.intValue = valueSize(leaf);
    }
    return builtin.result;
}

Type Sema::checkConstruct(Expr& e) {
    if (e.symbol < 0 || static_cast<std::size_t>(e.symbol) >= program_.structs.size()) {
        for (auto& arg : e.args) checkExpr(*arg, Type::Error);
        return Type::Error;
    }
    const StructDef& def = *program_.structs[static_cast<std::size_t>(e.symbol)];
    if (currentFunction_ && currentFunction_->namespaceName != def.namespaceName) {
        for (const auto& field : def.fields) {
            if (!field.isPublic) {
                reportError(e.loc, "E0329", "cannot initialize private field '" + field.name + "'");
                return Type::Error;
            }
        }
    }
    const Type result = concreteStructType(e.symbol);
    if (e.args.size() != def.fields.size()) {
        reportError(e.loc, "E0335", "constructor for struct '" + def.name + "' expects " +
                                             std::to_string(def.fields.size()) + " field argument(s), got " +
                                             std::to_string(e.args.size()));
    }
    for (std::size_t i = 0; i < e.args.size(); ++i) {
        Expr& arg = *e.args[i];
        if (arg.mode != Mode::Value) {
            reportError(arg.loc, "E0360", "constructor arguments must be passed by value");
        }
        if (directView(arg)) {
            reportError(arg.loc, "E0608",
                        "view '" + arg.name + "' cannot be used where an owned value is required");
        }
        if (i < def.fields.size()) {
            checkValue(arg, def.fields[i].type);
            if (def.fields[i].type.kind == Type::Kind::Delegate &&
                arg.type.kind == Type::Kind::Delegate) {
                if (arg.delegateInParam) {
                    reportError(arg.loc, "E0713",
                                "'in delegate' parameter cannot be stored in a struct field");
                } else if (arg.delegateFrameEnv) {
                    reportError(arg.loc, "E0711",
                                "capturing closure cannot be stored in a struct field");
                }
            }
        } else {
            checkExpr(arg, Type::Error);
        }
    }
    e.type = result;
    return result;
}

bool Sema::rewriteImplicitField(Expr& expr) {
    if (expr.kind != Expr::Kind::Var) return false;
    if (!currentFunction_ || !currentFunction_->isMethod || currentFunction_->ownerIsEnum) return false;
    if (currentFunction_->methodKind == MethodKind::SynthesizedDefault) return false;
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

Type Sema::failMethodCall(Expr& e) {
    for (auto& arg : e.args) {
        if (arg) checkExpr(*arg, Type::Error);
    }
    return Type::Error;
}

bool Sema::prepareMethodReceiver(Expr& e, const Function& method, const std::string& ownerKind,
                                 const std::string& ownerName, const std::string& ownerNamespace,
                                 int& rootSlot, Mode& receiverMode) {
    if (!method.isInterfaceMethod() && !method.isPublic && currentFunction_ &&
        currentFunction_->namespaceName != ownerNamespace) {
        reportError(e.loc, "E0404", "method '" + e.name + "' of " + ownerKind + " '" +
                                         ownerName + "' is private");
    }
    const Expr* envRoot = e.a.get();
    while (envRoot && envRoot->kind == Expr::Kind::Member) envRoot = envRoot->a.get();
    if (envRoot && envRoot->kind == Expr::Kind::EnvLoad) {
        if (method.mutatesReceiver) {
            reportError(e.loc, "E0712",
                        "cannot call mut method '" + e.name + "' on a captured value");
            return false;
        }
        receiverMode = Mode::In;
        if (e.a && e.a->mode != Mode::Value && e.a->mode != receiverMode) {
            reportError(e.a->loc, "E0360",
                        "receiver mode does not match method '" + e.name + "'");
        }
        if (e.a) e.a->mode = receiverMode;
        rootSlot = -1;
        return true;
    }
    const Expr* root = placeRoot(e.a.get());
    const LocalInfo* rootInfo = root ? findLocal(root->name) : nullptr;
    if (!root || !rootInfo) {
        const Type receiverType = e.a ? e.a->type : Type::Error;
        const bool copyNominal =
            (receiverType.kind == Type::Kind::Struct || receiverType.kind == Type::Kind::Enum ||
             receiverType.kind == Type::Kind::PayloadEnum) &&
            !program_.isMove(receiverType) && isValidTypeArgument(receiverType);
        if (method.mutatesReceiver) {
            reportError(e.loc, "E0406",
                        "mut method '" + e.name + "' requires an lvalue receiver");
            return false;
        }
        if (!copyNominal) {
            reportError(e.loc, "E0406",
                        "method receiver must be an lvalue rooted in a local, parameter, or 'this'");
            return false;
        }
        receiverMode = Mode::In;
        if (e.a && e.a->mode != Mode::Value && e.a->mode != receiverMode) {
            reportError(e.a->loc, "E0360",
                        "receiver mode does not match method '" + e.name + "'");
        }
        if (e.a) e.a->mode = receiverMode;
        e.rvalueReceiver = true;
        rootSlot = -1;
        return true;
    }
    if (method.mutatesReceiver && !rootInfo->isMutable) {
        reportError(e.loc, "E0405", "cannot call mut method '" + e.name +
                                         "' on immutable receiver '" + root->name + "'");
    }
    receiverMode = method.mutatesReceiver ? Mode::Ref : Mode::In;
    if (e.a->mode != Mode::Value && e.a->mode != receiverMode) {
        reportError(e.a->loc, "E0360",
                    "receiver mode does not match method '" + e.name + "'");
    }
    e.a->mode = receiverMode;
    rootSlot = root->symbol >= 0 ? root->symbol : rootInfo->slot;
    return true;
}

void Sema::forwardMethodCall(Expr& e, int methodIndex) {
    std::vector<std::unique_ptr<Expr>> forwarded;
    forwarded.reserve(e.args.size() + 1);
    forwarded.push_back(std::move(e.a));
    for (auto& arg : e.args) forwarded.push_back(std::move(arg));
    e.args = std::move(forwarded);
    e.kind = Expr::Kind::Call;
    e.symbol = methodIndex;
}

Type Sema::resolveMethodTarget(Expr& e, int methodIndex, const std::string& ownerKind,
                               const std::string& ownerName, const std::string& ownerNamespace) {
    const Function& method = *program_.functions[static_cast<std::size_t>(methodIndex)];
    int rootSlot = -1;
    Mode receiverMode = Mode::In;
    if (!prepareMethodReceiver(e, method, ownerKind, ownerName, ownerNamespace, rootSlot,
                               receiverMode)) {
        return failMethodCall(e);
    }
    const std::size_t paramCount = method.params.size();
    const std::size_t explicitParams = paramCount == 0 ? 0 : paramCount - 1;
    if (e.args.size() != explicitParams) {
        reportError(e.loc, "E0331", "method '" + e.name + "' expects " +
                                         std::to_string(explicitParams) +
                                         " argument(s), got " + std::to_string(e.args.size()));
    }
    std::unordered_map<int, Mode> borrows;
    if (rootSlot >= 0) borrows.emplace(rootSlot, receiverMode);
    for (std::size_t i = 0; i < e.args.size(); ++i) {
        Expr& arg = *e.args[i];
        const std::size_t paramIndex = i + 1;
        const bool hasParam = paramIndex < method.params.size();
        checkArgument(arg, hasParam,
                      hasParam ? method.params[paramIndex].type : Type::Error,
                      hasParam ? method.params[paramIndex].mode : Mode::Value, e.name, borrows);
    }
    forwardMethodCall(e, methodIndex);
    return method.returnType;
}

Type Sema::resolveGenericMethodCall(Expr& e, const Function& methodTmpl,
                                    const std::vector<TypeParam>& ownerTypeParams,
                                    const std::vector<Type>& ownerArgs, bool ownerIsEnum,
                                    int ownerId, const std::string& ownerName,
                                    const std::string& ownerNamespace) {
    const std::string ownerKind = ownerIsEnum ? "enum" : "struct";
    if (e.hasExplicitTypeArgs) {
        if (e.typeArgs.size() != methodTmpl.typeParams.size()) {
            reportError(e.loc, "E0502",
                        "method '" + e.name + "' expects " +
                            std::to_string(methodTmpl.typeParams.size()) +
                            " type argument(s), got " + std::to_string(e.typeArgs.size()));
            return failMethodCall(e);
        }
        if (!currentFunction_) return failMethodCall(e);
        std::vector<Type> methodArgs;
        if (!resolveConcreteTypeArgs(e.typeArgs, methodTmpl.typeParams, methodTmpl.name, "method",
                                     currentFunction_->namespaceName, currentFunction_->usings,
                                     e.loc, methodArgs)) {
            return failMethodCall(e);
        }
        const int methodIndex =
            ownerIsEnum
                ? instantiateEnumMethodTemplate(ownerId, methodTmpl.name, methodArgs, e.loc)
                : instantiateMethodTemplate(ownerId, methodTmpl.name, methodArgs, e.loc);
        if (methodIndex < 0) return failMethodCall(e);
        return resolveMethodTarget(e, methodIndex, ownerKind, ownerName, ownerNamespace);
    }
    int rootSlot = -1;
    Mode receiverMode = Mode::In;
    if (!prepareMethodReceiver(e, methodTmpl, ownerKind, ownerName, ownerNamespace, rootSlot,
                               receiverMode)) {
        return failMethodCall(e);
    }
    const std::size_t explicitParams =
        methodTmpl.params.empty() ? 0 : methodTmpl.params.size() - 1;
    if (e.args.size() != explicitParams) {
        reportError(e.loc, "E0331", "method '" + e.name + "' expects " +
                                         std::to_string(explicitParams) +
                                         " argument(s), got " + std::to_string(e.args.size()));
    }
    std::unordered_map<std::string, Type> ownerBindings;
    for (std::size_t i = 0; i < ownerTypeParams.size() && i < ownerArgs.size(); ++i) {
        ownerBindings[ownerTypeParams[i].name] = ownerArgs[i];
    }
    std::unordered_map<std::string, Type> bindings;
    bool conflict = false;
    bool argError = false;
    std::unordered_map<int, Mode> borrows;
    if (rootSlot >= 0) borrows.emplace(rootSlot, receiverMode);
    std::vector<char> hadExpected(e.args.size(), 0);
    for (std::size_t i = 0; i < e.args.size(); ++i) {
        Expr& arg = *e.args[i];
        const bool hasParam = i < explicitParams;
        if (!hasParam) {
            checkExpr(arg, Type::Error);
            if (arg.type == Type::Error) argError = true;
            validateArgumentMode(arg, false, Mode::Value, e.name, borrows);
            continue;
        }
        const Param& param = methodTmpl.params[i + 1];
        const Type pattern = substituteTypeParams(param.type, ownerBindings);
        if (!typeContainsTypeParam(pattern)) {
            const Type expected =
                resolveType(pattern, methodTmpl.namespaceName, methodTmpl.usings, param.loc, false,
                            false);
            checkArgument(arg, true, expected == Type::Error ? Type::Error : expected,
                          param.mode, e.name, borrows);
            hadExpected[i] = 1;
            if (arg.type == Type::Error) argError = true;
        } else {
            if (isArrayLiteral(arg)) continue;
            checkExpr(arg, Type::Error);
            if (arg.type == Type::Error) argError = true;
            if (directView(arg) && param.mode == Mode::Value) {
                reportError(arg.loc, "E0608",
                            "view '" + arg.name + "' cannot be used where an owned value is required");
            }
            if (arg.type != Type::Error) {
                unifyGenericPattern(pattern, arg.type, methodTmpl.namespaceName,
                                    methodTmpl.usings, arg.loc, bindings, conflict,
                                    &methodTmpl.typeParams);
            }
            validateArgumentMode(arg, true, param.mode, e.name, borrows);
        }
    }
    if (conflict) return Type::Error;
    std::vector<Type> concreteArgs;
    if (!finalizeInferredGenericArgs(methodTmpl.typeParams, bindings, argError, e.loc,
                                     concreteArgs)) {
        return Type::Error;
    }
    const int methodIndex =
        ownerIsEnum
            ? instantiateEnumMethodTemplate(ownerId, methodTmpl.name, concreteArgs, e.loc)
            : instantiateMethodTemplate(ownerId, methodTmpl.name, concreteArgs, e.loc);
    if (methodIndex < 0) return Type::Error;
    const Function& fn = *program_.functions[static_cast<std::size_t>(methodIndex)];
    for (std::size_t i = 0; i < e.args.size() && i + 1 < fn.params.size(); ++i) {
        if (hadExpected[i]) continue;
        Expr& arg = *e.args[i];
        if (isArrayLiteral(arg)) {
            const Param& param = fn.params[i + 1];
            checkArgument(arg, true, param.type, param.mode, e.name, borrows);
            continue;
        }
        if (arg.type == Type::Error || arg.type == fn.params[i + 1].type) continue;
        reportError(arg.loc, "E0310", "type mismatch: expected '" +
                                           typeName(fn.params[i + 1].type) + "', found '" +
                                           typeName(arg.type) + "'");
    }
    forwardMethodCall(e, methodIndex);
    return fn.returnType;
}

Type Sema::dispatchInterfaceDotCall(Expr& e, const Type& receiverType, bool& handled) {
    handled = false;
    if (!currentFunction_ || !isNominalType(receiverType)) return Type::Error;
    std::vector<int> eligible;
    std::vector<int> outOfScope;
    std::vector<int> privateCandidates;
    for (std::size_t i = 0; i < program_.interfaces.size(); ++i) {
        const InterfaceDef& iface = *program_.interfaces[i];
        const InterfaceInfo& iinfo = interfaceInfos_[i];
        if (!iinfo.registered || iinfo.invalid) continue;
        if (!iinfo.methods.contains(e.name)) continue;
        const ImplInfo* impl = findImpl(static_cast<int>(i), receiverType);
        if (!impl || !interfaceImplProvidesMethod(iface, iinfo, *impl, e.name)) continue;
        const bool ifaceAccessible =
            isInterfaceAccessible(iface, currentFunction_->namespaceName);
        const bool targetAccessible =
            isTargetTypeAccessible(receiverType, currentFunction_->namespaceName);
        const bool inScope = isInterfaceInScope(iface, *currentFunction_);
        if (ifaceAccessible && targetAccessible) {
            if (inScope) eligible.push_back(static_cast<int>(i));
            else outOfScope.push_back(static_cast<int>(i));
        } else {
            privateCandidates.push_back(static_cast<int>(i));
        }
    }
    if (eligible.size() == 1) {
        handled = true;
        const int ifaceId = eligible.front();
        e.interfaceId = ifaceId;
        const InterfaceDef& iface = *program_.interfaces[static_cast<std::size_t>(ifaceId)];
        const InterfaceInfo& iinfo = interfaceInfos_[static_cast<std::size_t>(ifaceId)];
        const ImplInfo* impl = findImpl(ifaceId, receiverType);
        if (!impl) return failMethodCall(e);
        e.interfaceId = ifaceId;
        return dispatchSelectedInterfaceMethod(e, iface, iinfo, *impl);
    }
    if (eligible.size() > 1) {
        handled = true;
        std::string names;
        for (const int id : eligible) {
            if (!names.empty()) names += ", ";
            names += program_.interfaces[static_cast<std::size_t>(id)]->name;
        }
        reportError(e.loc, "E0231",
                    "ambiguous interface method '" + e.name + "' on type '" +
                        typeName(receiverType) + "'; candidates: " + names +
                        "; use 'Interface." + e.name + "(receiver, ...)'");
        return failMethodCall(e);
    }
    if (!outOfScope.empty()) {
        handled = true;
        const InterfaceDef& iface =
            *program_.interfaces[static_cast<std::size_t>(outOfScope.front())];
        reportError(e.loc, "E0232",
                    "interface method '" + e.name + "' of interface '" + iface.name +
                        "' is not in scope for type '" + typeName(receiverType) + "'; add 'using " +
                        iface.namespaceName + "' or call '" + iface.name + "." + e.name +
                        "(receiver, ...)'");
        return failMethodCall(e);
    }
    if (!privateCandidates.empty()) {
        handled = true;
        const InterfaceDef& iface =
            *program_.interfaces[static_cast<std::size_t>(privateCandidates.front())];
        reportError(e.loc, "E0404",
                    "method '" + e.name + "' of interface '" + iface.name + "' is private");
        return failMethodCall(e);
    }
    return Type::Error;
}

bool Sema::interfaceImplProvidesMethod(const InterfaceDef& iface, const InterfaceInfo& info,
                                       const ImplInfo& impl, const std::string& methodName) const {
    const auto mit = info.methods.find(methodName);
    if (mit == info.methods.end()) return false;
    if (impl.methods.contains(methodName) || impl.genericMethods.contains(methodName)) return true;
    if (mit->second < 0 || static_cast<std::size_t>(mit->second) >= iface.methods.size()) {
        return false;
    }
    const Function& im = *iface.methods[static_cast<std::size_t>(mit->second)];
    return im.methodKind == MethodKind::InterfaceDefault && im.body != nullptr;
}

Type Sema::dispatchSelectedInterfaceMethod(Expr& e, const InterfaceDef& iface,
                                           const InterfaceInfo& info, const ImplInfo& impl) {
    const auto mit = info.methods.find(e.name);
    if (mit == info.methods.end() || mit->second < 0 ||
        static_cast<std::size_t>(mit->second) >= iface.methods.size()) {
        return failMethodCall(e);
    }
    const Function& im = *iface.methods[static_cast<std::size_t>(mit->second)];
    e.interfaceId = iface.id;
    if (im.typeParams.empty()) {
        if (e.hasExplicitTypeArgs) {
            reportError(e.loc, "E0502", "method '" + e.name + "' does not take type arguments");
            return failMethodCall(e);
        }
        const auto fit = impl.methods.find(e.name);
        if (fit == impl.methods.end()) return failMethodCall(e);
        return resolveMethodTarget(e, fit->second, "interface", iface.name, iface.namespaceName);
    }
    const auto nonGenericOverride = impl.methods.find(e.name);
    if (nonGenericOverride != impl.methods.end()) {
        const auto bindingIt = impl.genericOverrideBindings.find(e.name);
        if (bindingIt == impl.genericOverrideBindings.end()) return failMethodCall(e);
        return resolveInterfaceNonGenericOverrideCall(e, im, iface, impl, nonGenericOverride->second,
                                                      bindingIt->second);
    }
    return resolveInterfaceGenericMethodCall(e, im, iface, info, impl);
}

Type Sema::resolveInterfaceNonGenericOverrideCall(
    Expr& e, const Function& ifaceMethod, const InterfaceDef& iface, const ImplInfo& impl,
    int overrideIndex, const std::unordered_map<std::string, Type>& binding) {
    std::vector<Type> expectedArgs;
    expectedArgs.reserve(ifaceMethod.typeParams.size());
    for (const auto& param : ifaceMethod.typeParams) {
        const auto it = binding.find(param.name);
        if (it == binding.end()) return failMethodCall(e);
        expectedArgs.push_back(it->second);
    }
    const std::string templateDisplay =
        qualifyName(iface.namespaceName, iface.name) + "." +
        genericTemplateDisplayName(ifaceMethod.name, ifaceMethod.typeParams);
    if (e.hasExplicitTypeArgs) {
        if (e.typeArgs.size() != ifaceMethod.typeParams.size()) {
            reportError(e.loc, "E0502",
                        "method '" + e.name + "' expects " +
                            std::to_string(ifaceMethod.typeParams.size()) +
                            " type argument(s), got " + std::to_string(e.typeArgs.size()));
            return failMethodCall(e);
        }
        if (!currentFunction_) return failMethodCall(e);
        std::vector<Type> methodArgs;
        if (!resolveConcreteTypeArgs(e.typeArgs, ifaceMethod.typeParams, ifaceMethod.name,
                                     "method", currentFunction_->namespaceName,
                                     currentFunction_->usings, e.loc, methodArgs)) {
            return failMethodCall(e);
        }
        for (std::size_t i = 0; i < methodArgs.size() && i < expectedArgs.size(); ++i) {
            if (methodArgs[i] == expectedArgs[i]) continue;
            reportError(e.loc, "E0310",
                        "type argument mismatch for method '" + e.name + "': expected '" +
                            typeName(expectedArgs[i]) + "', found '" + typeName(methodArgs[i]) + "'");
            return failMethodCall(e);
        }
        const std::string display =
            typeName(impl.self) + "." + genericInstanceDisplayName(ifaceMethod.name, methodArgs);
        recordBoundObligation(ifaceMethod.typeParams, methodArgs, e.loc, templateDisplay, display,
                              overrideIndex);
        return resolveMethodTarget(e, overrideIndex, "interface", iface.name, iface.namespaceName);
    }
    int rootSlot = -1;
    Mode receiverMode = Mode::In;
    if (!prepareMethodReceiver(e, ifaceMethod, "interface", iface.name, iface.namespaceName,
                               rootSlot, receiverMode)) {
        return failMethodCall(e);
    }
    const std::size_t explicitParams =
        ifaceMethod.params.empty() ? 0 : ifaceMethod.params.size() - 1;
    if (e.args.size() != explicitParams) {
        reportError(e.loc, "E0331", "method '" + e.name + "' expects " +
                                         std::to_string(explicitParams) +
                                         " argument(s), got " + std::to_string(e.args.size()));
    }
    std::unordered_map<std::string, Type> bindings;
    bool conflict = false;
    bool argError = false;
    std::unordered_map<int, Mode> borrows;
    if (rootSlot >= 0) borrows.emplace(rootSlot, receiverMode);
    std::vector<char> hadExpected(e.args.size(), 0);
    for (std::size_t i = 0; i < e.args.size(); ++i) {
        Expr& arg = *e.args[i];
        const bool hasParam = i < explicitParams;
        if (!hasParam) {
            checkExpr(arg, Type::Error);
            if (arg.type == Type::Error) argError = true;
            validateArgumentMode(arg, false, Mode::Value, e.name, borrows);
            continue;
        }
        const Param& param = ifaceMethod.params[i + 1];
        const Type& pattern = param.type;
        if (!typeContainsTypeParam(pattern)) {
            checkArgument(arg, true, pattern, param.mode, e.name, borrows);
            hadExpected[i] = 1;
            if (arg.type == Type::Error) argError = true;
        } else {
            const Type substituted = substituteTypeParams(pattern, binding);
            if (!typeContainsTypeParam(substituted)) {
                const Type concretePattern =
                    resolveType(substituted, ifaceMethod.namespaceName, ifaceMethod.usings,
                                ifaceMethod.loc, false, false);
                checkArgument(arg, true, concretePattern, param.mode, e.name, borrows);
                hadExpected[i] = 1;
                if (arg.type == Type::Error) argError = true;
                continue;
            }
            if (isArrayLiteral(arg)) continue;
            checkExpr(arg, Type::Error);
            if (arg.type == Type::Error) argError = true;
            if (directView(arg) && param.mode == Mode::Value) {
                reportError(arg.loc, "E0608",
                            "view '" + arg.name + "' cannot be used where an owned value is required");
            }
            if (arg.type != Type::Error) {
                unifyGenericPattern(pattern, arg.type, ifaceMethod.namespaceName,
                                    ifaceMethod.usings, arg.loc, bindings, conflict,
                                    &ifaceMethod.typeParams);
            }
            validateArgumentMode(arg, true, param.mode, e.name, borrows);
        }
    }
    for (const auto& param : ifaceMethod.typeParams) {
        if (bindings.contains(param.name)) continue;
        const auto bound = binding.find(param.name);
        if (bound != binding.end()) bindings[param.name] = bound->second;
    }
    if (conflict) return Type::Error;
    std::vector<Type> inferredArgs;
    if (!finalizeInferredGenericArgs(ifaceMethod.typeParams, bindings, argError, e.loc,
                                     inferredArgs)) {
        return Type::Error;
    }
    for (std::size_t i = 0; i < inferredArgs.size() && i < expectedArgs.size(); ++i) {
        if (inferredArgs[i] == expectedArgs[i]) continue;
        reportError(e.loc, "E0310",
                    "type argument mismatch for method '" + e.name + "': expected '" +
                        typeName(expectedArgs[i]) + "', found '" + typeName(inferredArgs[i]) + "'");
        return Type::Error;
    }
    const std::string display =
        typeName(impl.self) + "." + genericInstanceDisplayName(ifaceMethod.name, inferredArgs);
    recordBoundObligation(ifaceMethod.typeParams, inferredArgs, e.loc, templateDisplay, display,
                          overrideIndex);
    const Function& fn = *program_.functions[static_cast<std::size_t>(overrideIndex)];
    for (std::size_t i = 0; i < e.args.size() && i + 1 < fn.params.size(); ++i) {
        if (hadExpected[i]) continue;
        Expr& arg = *e.args[i];
        if (isArrayLiteral(arg)) {
            const Param& param = fn.params[i + 1];
            checkArgument(arg, true, param.type, param.mode, e.name, borrows);
            continue;
        }
        if (arg.type == Type::Error || arg.type == fn.params[i + 1].type) continue;
        reportError(arg.loc, "E0310", "type mismatch: expected '" +
                                           typeName(fn.params[i + 1].type) + "', found '" +
                                           typeName(arg.type) + "'");
    }
    forwardMethodCall(e, overrideIndex);
    return fn.returnType;
}

Type Sema::resolveInterfaceGenericMethodCall(Expr& e, const Function& ifaceMethod,
                                             const InterfaceDef& iface, const InterfaceInfo& info,
                                             const ImplInfo& impl) {
    if (e.hasExplicitTypeArgs) {
        if (e.typeArgs.size() != ifaceMethod.typeParams.size()) {
            reportError(e.loc, "E0502",
                        "method '" + e.name + "' expects " +
                            std::to_string(ifaceMethod.typeParams.size()) +
                            " type argument(s), got " + std::to_string(e.typeArgs.size()));
            return failMethodCall(e);
        }
        if (!currentFunction_) return failMethodCall(e);
        std::vector<Type> methodArgs;
        if (!resolveConcreteTypeArgs(e.typeArgs, ifaceMethod.typeParams, ifaceMethod.name,
                                     "method", currentFunction_->namespaceName,
                                     currentFunction_->usings, e.loc, methodArgs)) {
            return failMethodCall(e);
        }
        bool usedDefault = false;
        const int methodIndex = instantiateInterfaceMethod(iface, info, impl, ifaceMethod,
                                                           methodArgs, e.loc, usedDefault);
        if (methodIndex < 0) return failMethodCall(e);
        return resolveMethodTarget(e, methodIndex, "interface", iface.name, iface.namespaceName);
    }
    int rootSlot = -1;
    Mode receiverMode = Mode::In;
    if (!prepareMethodReceiver(e, ifaceMethod, "interface", iface.name, iface.namespaceName,
                               rootSlot, receiverMode)) {
        return failMethodCall(e);
    }
    const std::size_t explicitParams =
        ifaceMethod.params.empty() ? 0 : ifaceMethod.params.size() - 1;
    if (e.args.size() != explicitParams) {
        reportError(e.loc, "E0331", "method '" + e.name + "' expects " +
                                         std::to_string(explicitParams) +
                                         " argument(s), got " + std::to_string(e.args.size()));
    }
    std::unordered_map<std::string, Type> bindings;
    bool conflict = false;
    bool argError = false;
    std::unordered_map<int, Mode> borrows;
    if (rootSlot >= 0) borrows.emplace(rootSlot, receiverMode);
    std::vector<char> hadExpected(e.args.size(), 0);
    for (std::size_t i = 0; i < e.args.size(); ++i) {
        Expr& arg = *e.args[i];
        const bool hasParam = i < explicitParams;
        if (!hasParam) {
            checkExpr(arg, Type::Error);
            if (arg.type == Type::Error) argError = true;
            validateArgumentMode(arg, false, Mode::Value, e.name, borrows);
            continue;
        }
        const Param& param = ifaceMethod.params[i + 1];
        const Type& pattern = param.type;
        if (!typeContainsTypeParam(pattern)) {
            checkArgument(arg, true, pattern, param.mode, e.name, borrows);
            hadExpected[i] = 1;
            if (arg.type == Type::Error) argError = true;
        } else {
            if (isArrayLiteral(arg)) continue;
            checkExpr(arg, Type::Error);
            if (arg.type == Type::Error) argError = true;
            if (directView(arg) && param.mode == Mode::Value) {
                reportError(arg.loc, "E0608",
                            "view '" + arg.name + "' cannot be used where an owned value is required");
            }
            if (arg.type != Type::Error) {
                unifyGenericPattern(pattern, arg.type, ifaceMethod.namespaceName,
                                    ifaceMethod.usings, arg.loc, bindings, conflict,
                                    &ifaceMethod.typeParams);
            }
            validateArgumentMode(arg, true, param.mode, e.name, borrows);
        }
    }
    if (conflict) return Type::Error;
    std::vector<Type> concreteArgs;
    if (!finalizeInferredGenericArgs(ifaceMethod.typeParams, bindings, argError, e.loc,
                                     concreteArgs)) {
        return Type::Error;
    }
    bool usedDefault = false;
    const int methodIndex = instantiateInterfaceMethod(iface, info, impl, ifaceMethod,
                                                       concreteArgs, e.loc, usedDefault);
    if (methodIndex < 0) return Type::Error;
    const Function& fn = *program_.functions[static_cast<std::size_t>(methodIndex)];
    for (std::size_t i = 0; i < e.args.size() && i + 1 < fn.params.size(); ++i) {
        if (hadExpected[i]) continue;
        Expr& arg = *e.args[i];
        if (isArrayLiteral(arg)) {
            const Param& param = fn.params[i + 1];
            checkArgument(arg, true, param.type, param.mode, e.name, borrows);
            continue;
        }
        if (arg.type == Type::Error || arg.type == fn.params[i + 1].type) continue;
        reportError(arg.loc, "E0310", "type mismatch: expected '" +
                                           typeName(fn.params[i + 1].type) + "', found '" +
                                           typeName(arg.type) + "'");
    }
    forwardMethodCall(e, methodIndex);
    return fn.returnType;
}

int Sema::instantiateInterfaceMethod(const InterfaceDef& iface, const InterfaceInfo& info,
                                     const ImplInfo& impl, const Function& ifaceMethod,
                                     const std::vector<Type>& methodArgs, SourceLoc loc,
                                     bool& usedDefault) {
    usedDefault = false;
    if (impl.implId < 0 ||
        static_cast<std::size_t>(impl.implId) >= program_.impls.size()) {
        return -1;
    }
    ImplDef& implDef = *program_.impls[static_cast<std::size_t>(impl.implId)];
    const Function* tmpl = nullptr;
    int templateIndex = -1;
    bool isDefault = false;
    const auto git = impl.genericMethods.find(ifaceMethod.name);
    if (git != impl.genericMethods.end() && git->second >= 0 &&
        static_cast<std::size_t>(git->second) < implDef.methods.size()) {
        tmpl = implDef.methods[static_cast<std::size_t>(git->second)].get();
        templateIndex = git->second;
    } else if (ifaceMethod.methodKind == MethodKind::InterfaceDefault && ifaceMethod.body) {
        const auto mit = info.methods.find(ifaceMethod.name);
        if (mit != info.methods.end() && mit->second >= 0 &&
            static_cast<std::size_t>(mit->second) < iface.methods.size()) {
            tmpl = &ifaceMethod;
            templateIndex = mit->second;
            isDefault = true;
        }
    }
    if (!tmpl || tmpl->typeParams.size() != methodArgs.size()) return -1;
    const std::string selfMangle =
        impl.selfMangle.empty() ? encodeConcreteTypeMangle(impl.self, program_) : impl.selfMangle;
    const std::string argsKey = selfMangle + "|" + genericArgsKey(methodArgs, program_);
    const std::string qualifiedIface = interfaceQualifiedName(impl.interfaceId);
    GenericIdentity identity;
    identity.kind = GenericIdentity::Kind::InterfaceMethod;
    identity.interfaceId = impl.interfaceId;
    identity.implId = isDefault ? -1 : impl.implId;
    identity.interfaceDefault = isDefault;
    identity.methodTemplateIndex = templateIndex;
    identity.methodName = ifaceMethod.name;
    identity.argsKey = argsKey;
    identity.display =
        typeName(impl.self) + "." + genericInstanceDisplayName(ifaceMethod.name, methodArgs);
    identity.templateDisplay =
        qualifiedIface + "." + genericTemplateDisplayName(ifaceMethod.name, ifaceMethod.typeParams);
    if (!checkGenericChain(identity, loc)) return -1;
    const std::string cacheKey =
        std::string(isDefault ? "d|" : "i|") + std::to_string(impl.interfaceId) + "|" +
        std::to_string(impl.implId) + "|" + std::to_string(templateIndex) + "|" + selfMangle +
        "|" + ifaceMethod.name + "|" + argsKey;
    const auto cached = interfaceMethodInstances_.find(cacheKey);
    if (cached != interfaceMethodInstances_.end()) return cached->second.functionIndex;
    const std::string linkName =
        interfaceImplLinkName(impl.self, qualifiedIface, ifaceMethod.name, methodArgs, program_);
    static const std::vector<TypeParam> noOwnerParams;
    auto clone = cloneMethodTemplateForInstance(*tmpl, noOwnerParams, {}, methodArgs, -1,
                                                linkName, impl.ownerId);
    clone->isMethod = true;
    clone->isExport = false;
    clone->ownerIsEnum = impl.ownerIsEnum;
    clone->ownerId = impl.ownerId;
    clone->ownerName = impl.ownerName;
    clone->mutatesReceiver = tmpl->mutatesReceiver;
    clone->methodKind = isDefault ? MethodKind::SynthesizedDefault : MethodKind::InterfaceImpl;
    clone->interfaceName = iface.name;
    clone->resolvedInterfaceName = qualifiedIface;
    clone->interfaceId = impl.interfaceId;
    clone->implId = impl.implId;
    clone->implKey = impl.canonicalKey;
    clone->namespaceName = isDefault ? iface.namespaceName : implDef.namespaceName;
    clone->usings = isDefault ? iface.usings : implDef.usings;
    if (!clone->params.empty()) {
        clone->params.front().type = impl.self;
        clone->params.front().mode = clone->mutatesReceiver ? Mode::Ref : Mode::In;
    }
    const std::string savedContext = instantiationContext_;
    instantiationContext_ =
        savedContext.empty() ? identity.display : savedContext + " -> " + identity.display;
    resolveInstanceSignature(*clone, *tmpl);
    instantiationContext_ = savedContext;
    const int index = static_cast<int>(program_.functions.size());
    program_.functions.push_back(std::move(clone));
    if (!ifaceMethod.typeParams.empty()) {
        recordBoundObligation(ifaceMethod.typeParams, methodArgs, loc, identity.templateDisplay,
                              identity.display, index);
    }
    MethodInstance instance;
    instance.state = InstanceState::InProgress;
    instance.functionIndex = index;
    interfaceMethodInstances_[cacheKey] = instance;
    PendingFunctionCheck pending;
    pending.functionIndex = index;
    pending.chain = extendChain(identity);
    pending.display = identity.display;
    pending.isMethod = true;
    pending.isInterfaceMethod = true;
    pending.instanceKey = cacheKey;
    pendingChecks_.push_back(std::move(pending));
    usedDefault = isDefault;
    return index;
}

std::vector<int> Sema::expandBoundClosure(const BoundProvenance& provenance) const {
    std::vector<int> out;
    std::unordered_set<int> seen;
    for (const int id : provenance.interfaces) {
        if (id < 0 || static_cast<std::size_t>(id) >= interfaceInfos_.size()) continue;
        const InterfaceInfo& info = interfaceInfos_[static_cast<std::size_t>(id)];
        if (!info.registered || info.invalid) continue;
        std::vector<int> closure = info.closure;
        if (closure.empty()) closure.push_back(id);
        for (const int cid : closure) {
            if (cid < 0 || static_cast<std::size_t>(cid) >= interfaceInfos_.size()) continue;
            const InterfaceInfo& cInfo = interfaceInfos_[static_cast<std::size_t>(cid)];
            if (!cInfo.registered || cInfo.invalid) continue;
            if (seen.insert(cid).second) out.push_back(cid);
        }
    }
    return out;
}

Type Sema::dispatchBoundInterfaceCall(Expr& e, const Type& receiverType,
                                      const std::vector<int>& closureInterfaces,
                                      bool defaultSelf, bool& handled) {
    handled = true;
    std::vector<int> candidates;
    std::unordered_set<int> seen;
    for (const int cid : closureInterfaces) {
        if (cid < 0 || static_cast<std::size_t>(cid) >= interfaceInfos_.size()) continue;
        const InterfaceInfo& cinfo = interfaceInfos_[static_cast<std::size_t>(cid)];
        if (!cinfo.registered || cinfo.invalid) continue;
        if (!cinfo.methods.contains(e.name)) continue;
        if (seen.insert(cid).second) candidates.push_back(cid);
    }
    if (candidates.empty()) {
        if (defaultSelf) {
            reportError(e.loc, "E0403",
                        "method '" + e.name +
                            "' is not available through the interface or its supertraits on 'this' in a default interface method");
        } else {
            reportError(e.loc, "E0403",
                        "method '" + e.name +
                            "' is not available through the declared bounds of a bounded type parameter");
        }
        return failMethodCall(e);
    }
    if (candidates.size() > 1) {
        std::string names;
        for (const int id : candidates) {
            if (!names.empty()) names += ", ";
            names += program_.interfaces[static_cast<std::size_t>(id)]->name;
        }
        if (defaultSelf) {
            reportError(e.loc, "E0231",
                        "ambiguous interface method '" + e.name +
                            "' on 'this' in a default interface method");
        } else {
            reportError(e.loc, "E0231",
                        "ambiguous interface method '" + e.name +
                            "' on a bounded type parameter; candidates: " + names +
                            "; use 'Interface." + e.name + "(receiver, ...)'");
        }
        return failMethodCall(e);
    }
    const int ifaceId = candidates.front();
    e.interfaceId = ifaceId;
    const InterfaceDef& iface = *program_.interfaces[static_cast<std::size_t>(ifaceId)];
    if (!isNominalType(receiverType)) {
        if (!reportedBoundFailure_ && !defaultSelf) {
            reportError(e.loc, "E0403",
                        "method '" + e.name + "' through interface '" + iface.name +
                            "' requires a concrete nominal receiver type, found '" +
                            typeName(receiverType) + "'");
        }
        return failMethodCall(e);
    }
    const InterfaceInfo& cinfo = interfaceInfos_[static_cast<std::size_t>(ifaceId)];
    const ImplInfo* impl = findImpl(ifaceId, receiverType);
    if (!impl || !interfaceImplProvidesMethod(iface, cinfo, *impl, e.name)) {
        if (!reportedBoundFailure_ && !defaultSelf) {
            reportError(e.loc, "E0403",
                        "no implementation of interface '" + iface.name +
                            "' provides method '" + e.name + "' for type '" +
                            typeName(receiverType) + "'");
        }
        return failMethodCall(e);
    }
    return dispatchSelectedInterfaceMethod(e, iface, cinfo, *impl);
}

Type Sema::dispatchDefaultSelfCall(Expr& e, bool& handled) {
    handled = true;
    if (!currentFunction_) return failMethodCall(e);
    const int implId = currentFunction_->implId;
    const int ifaceId = currentFunction_->interfaceId;
    if (implId < 0 || static_cast<std::size_t>(implId) >= implInfos_.size() ||
        ifaceId < 0 || static_cast<std::size_t>(ifaceId) >= interfaceInfos_.size()) {
        reportError(e.loc, "E0403",
                    "method '" + e.name + "' is not available in a default interface method");
        return failMethodCall(e);
    }
    const ImplInfo& selfImpl = implInfos_[static_cast<std::size_t>(implId)];
    const InterfaceInfo& selfInterface = interfaceInfos_[static_cast<std::size_t>(ifaceId)];
    return dispatchBoundInterfaceCall(e, selfImpl.self, selfInterface.closure, true, handled);
}

Type Sema::checkInterfaceQualifiedCall(Expr& e, const InterfaceDef& iface,
                                       const InterfaceInfo& info) {
    if (!currentFunction_) return failMethodCall(e);
    const bool savedThis = allowSyntheticThisValue_;
    if (e.a && exprChainHasExplicitTypeArgs(e.a.get())) {
        reportError(e.a->loc, "E0502",
                    "interface '" + iface.name + "' does not take type arguments");
    }
    if (e.args.empty()) {
        reportError(e.loc, "E0233",
                    "interface-qualified call '" + iface.name + "." + e.name +
                        "' requires a receiver argument");
        return failMethodCall(e);
    }
    e.a = std::move(e.args.front());
    e.args.erase(e.args.begin());
    if (!e.a) return failMethodCall(e);
    if (currentFunction_->methodKind == MethodKind::SynthesizedDefault &&
        exprRootedAtThis(e.a.get())) {
        const int curIface = currentFunction_->interfaceId;
        bool inClosure = false;
        if (curIface >= 0 && static_cast<std::size_t>(curIface) < interfaceInfos_.size()) {
            for (const int cid : interfaceInfos_[static_cast<std::size_t>(curIface)].closure) {
                if (cid == iface.id) {
                    inClosure = true;
                    break;
                }
            }
        }
        if (!inClosure) {
            reportError(e.loc, "E0403",
                        "interface '" + iface.name +
                            "' is not in the Self bound of a default interface method");
            return failMethodCall(e);
        }
    }
    if (currentFunction_->methodKind == MethodKind::SynthesizedDefault &&
        e.a->kind == Expr::Kind::Var && e.a->name == "this") {
        allowSyntheticThisValue_ = true;
    }
    const Type receiverType = checkExpr(*e.a, Type::Error);
    allowSyntheticThisValue_ = savedThis;
    if (receiverType == Type::Error) return failMethodCall(e);
    if (e.a && e.a->provenance.hasOrigin) {
        bool inBounds = false;
        for (const int cid : expandBoundClosure(e.a->provenance)) {
            if (cid == iface.id) {
                inBounds = true;
                break;
            }
        }
        if (!inBounds) {
            reportError(e.loc, "E0403",
                        "interface '" + iface.name +
                            "' is not a declared bound for this generic receiver; add it to the type parameter bounds");
            return failMethodCall(e);
        }
    }
    const auto mit = info.methods.find(e.name);
    if (mit == info.methods.end()) {
        if (!info.invalidMethods.contains(e.name)) {
            reportError(e.loc, "E0403",
                        "interface '" + iface.name + "' has no method '" + e.name + "'");
        }
        return failMethodCall(e);
    }
    e.interfaceId = iface.id;
    if (!isNominalType(receiverType)) {
        reportError(e.loc, "E0233",
                    "interface method '" + iface.name + "." + e.name +
                        "' cannot be called on receiver of type '" + typeName(receiverType) + "'");
        return failMethodCall(e);
    }
    const bool verifiedSelf =
        currentFunction_->methodKind == MethodKind::SynthesizedDefault &&
        exprRootedAtThis(e.a.get());
    if (!verifiedSelf && !isTargetTypeAccessible(receiverType, currentFunction_->namespaceName)) {
        reportError(e.loc, "E0404", "type '" + typeName(receiverType) + "' is private");
        return failMethodCall(e);
    }
    const ImplInfo* impl = findImpl(iface.id, receiverType);
    if (!impl) {
        reportError(e.loc, "E0233",
                    "no implementation of interface '" + iface.name + "' for type '" +
                        typeName(receiverType) + "'");
        return failMethodCall(e);
    }
    if (!interfaceImplProvidesMethod(iface, info, *impl, e.name)) {
        reportError(e.loc, "E0233",
                    "implementation of interface '" + iface.name + "' for type '" +
                        typeName(receiverType) + "' has no callable method '" + e.name + "'");
        return failMethodCall(e);
    }
    return dispatchSelectedInterfaceMethod(e, iface, info, *impl);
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
        bool valueRoot = false;
        bool implicitOwnerField = false;
        const Expr* base = e.a.get();
        while (base && base->kind == Expr::Kind::Member) base = base->a.get();
        if (base && base->kind == Expr::Kind::Var) {
            if (base->name == "this" || findLocal(base->name) != nullptr) {
                valueRoot = true;
            } else if (currentFunction_->isMethod && !currentFunction_->ownerIsEnum &&
                       currentFunction_->ownerId >= 0 &&
                       static_cast<std::size_t>(currentFunction_->ownerId) < program_.structs.size()) {
                const StructDef& owner =
                    *program_.structs[static_cast<std::size_t>(currentFunction_->ownerId)];
                for (const auto& field : owner.fields) {
                    if (field.name == base->name) {
                        implicitOwnerField = true;
                        if (currentFunction_->methodKind != MethodKind::SynthesizedDefault) {
                            valueRoot = true;
                        }
                        break;
                    }
                }
            }
        }
        const EnumValueLookup receiverEnumValue = lookupEnumValueExpr(*e.a);
        const bool enumValueReceiver =
            receiverEnumValue.status == EnumValueLookup::Status::Found ||
            receiverEnumValue.status == EnumValueLookup::Status::TemplateFound;
        if (!valueRoot && !enumValueReceiver) {
            const InterfaceLookup ufcs = lookupInterface(receiverPath,
                                                          currentFunction_->namespaceName,
                                                          currentFunction_->usings);
            if (ufcs.status == InterfaceLookup::Status::Ambiguous) {
                reportError(e.loc, "E0225", "ambiguous interface '" + receiverPath +
                                                "' in interface-qualified call");
                return failMethodCall(e);
            }
            if (ufcs.status == InterfaceLookup::Status::Private) {
                reportError(e.loc, "E0404", "interface '" + receiverPath + "' is private");
                return failMethodCall(e);
            }
            if (ufcs.status == InterfaceLookup::Status::Found) {
                const InterfaceDef& iface =
                    *program_.interfaces[static_cast<std::size_t>(ufcs.interfaceId)];
                const InterfaceInfo& iinfo =
                    interfaceInfos_[static_cast<std::size_t>(ufcs.interfaceId)];
                if (!iinfo.registered || iinfo.invalid) return failMethodCall(e);
                return checkInterfaceQualifiedCall(e, iface, iinfo);
            }
            const CallLookup probe = lookupCall(fullName, *currentFunction_);
            if (probe.ctorId >= 0 || probe.enumId >= 0 || probe.structTemplateId >= 0 ||
                probe.enumTemplateId >= 0 || probe.functionTemplateId >= 0 || !probe.target.empty() ||
                probe.ambiguous || probe.inaccessible || probe.ctorPrivate || probe.enumPrivate) {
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
                    if (e.hasExplicitTypeArgs || exprChainHasExplicitTypeArgs(e.a.get())) {
                        reportError(e.loc, "E0502", "enum '" + def.name + "' does not take type arguments");
                    }
                    int variantIndex = -1;
                    for (std::size_t i = 0; i < def.variants.size(); ++i) {
                        if (def.variants[i].name == e.name) {
                            variantIndex = static_cast<int>(i);
                            break;
                        }
                    }
                    if (variantIndex < 0) {
                        const std::string key = methodKey(def.id, e.name);
                        if (enumMethods_.contains(key) || invalidEnumMethods_.contains(key) ||
                            concreteEnumMethodTemplates_.contains(key)) {
                            reportError(e.loc, "E0406",
                                        "method receiver must be an lvalue rooted in a local, parameter, or 'this'");
                        } else {
                            reportError(e.loc, "E0412", "enum '" + def.name +
                                                             "' has no variant '" + e.name + "'");
                        }
                        return finishWithError();
                    }
                    const EnumVariant& variant = def.variants[static_cast<std::size_t>(variantIndex)];
                    if (variant.payloadTypes.empty()) {
                        reportError(e.loc, "E0429", "unit variant '" + def.name + "." + variant.name +
                                                         "' cannot be called with arguments");
                        return finishWithError();
                    }
                    if (e.args.size() != variant.payloadTypes.size()) {
                        reportError(e.loc, "E0429", "variant '" + def.name + "." + variant.name + "' expects " +
                                                         std::to_string(variant.payloadTypes.size()) +
                                                         " argument(s), got " + std::to_string(e.args.size()));
                    }
                    for (std::size_t i = 0; i < e.args.size(); ++i) {
                        Expr& arg = *e.args[i];
                        if (arg.mode != Mode::Value) {
                            reportError(arg.loc, "E0360", "payload constructor arguments must be passed by value");
                        }
                        if (directView(arg)) {
                            reportError(arg.loc, "E0608",
                                        "view '" + arg.name + "' cannot be used where an owned value is required");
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
                if (enumReceiver.status == EnumLookup::Status::TemplateFound) {
                    return checkGenericEnumVariantCall(e, enumReceiver.templateId);
                }
                if (enumReceiver.status == EnumLookup::Status::Private) {
                    reportError(e.loc, "E0413", "enum '" + receiverPath + "' is private");
                    return Type::Error;
                }
                if (enumReceiver.status == EnumLookup::Status::Ambiguous) {
                    reportError(e.loc, "E0332", "ambiguous enum type '" + receiverPath + "'");
                    return Type::Error;
                }
                const EnumLookup enumFull = lookupEnumName(
                    fullName, currentFunction_->namespaceName, currentFunction_->usings);
                if (enumFull.status == EnumLookup::Status::Found) {
                    reportError(e.loc, "E0416", "enum type '" + fullName +
                                                     "' cannot be called as a constructor");
                    return Type::Error;
                }
                if (enumFull.status == EnumLookup::Status::Private) {
                    reportError(e.loc, "E0413", "enum '" + fullName + "' is private");
                    return Type::Error;
                }
                if (enumFull.status == EnumLookup::Status::Ambiguous) {
                    reportError(e.loc, "E0332", "ambiguous enum type '" + fullName + "'");
                    return Type::Error;
                }
                const EnumValueLookup receiverValue = lookupEnumValueExpr(*e.a);
                if (receiverValue.status == EnumValueLookup::Status::Found ||
                    receiverValue.status == EnumValueLookup::Status::TemplateFound) {
                    reportError(e.loc, "E0406",
                                "method receiver must be an lvalue rooted in a local, parameter, or 'this'");
                    return finishWithError();
                }
            }
            const bool defaultFieldFallthrough =
                implicitOwnerField &&
                currentFunction_->methodKind == MethodKind::SynthesizedDefault;
            if (!defaultFieldFallthrough) {
                if (!isKnownNamespaceName(receiverPath) &&
                    !isNonInterfaceSymbol(receiverPath, currentFunction_->namespaceName,
                                          currentFunction_->usings)) {
                    reportError(e.loc, "E0225",
                                "unknown interface '" + receiverPath +
                                    "' in interface-qualified call");
                    return failMethodCall(e);
                }
                e.kind = Expr::Kind::Call;
                e.name = fullName;
                e.a.reset();
                return checkCall(e);
            }
        }
    }
    const bool allowDefaultThis =
        currentFunction_ && currentFunction_->methodKind == MethodKind::SynthesizedDefault &&
        e.a && e.a->kind == Expr::Kind::Var && e.a->name == "this";
    const bool savedAllowThis = allowSyntheticThisValue_;
    if (allowDefaultThis) allowSyntheticThisValue_ = true;
    const Type receiverType = checkExpr(*e.a, Type::Error);
    allowSyntheticThisValue_ = savedAllowThis;
    if (receiverType == Type::Error) return finishWithError();
    if (currentFunction_ && currentFunction_->methodKind == MethodKind::SynthesizedDefault &&
        exprRootedAtThis(e.a.get())) {
        bool handled = false;
        return dispatchDefaultSelfCall(e, handled);
    }
    if (e.a && e.a->provenance.hasOrigin) {
        const std::vector<int> closure = expandBoundClosure(e.a->provenance);
        bool handled = false;
        return dispatchBoundInterfaceCall(e, receiverType, closure, false, handled);
    }
    if (receiverType.isEnum()) {
        const int enumId = receiverType.enumId;
        if (enumId < 0 || static_cast<std::size_t>(enumId) >= program_.enums.size()) {
            return finishWithError();
        }
        const EnumDef& def = *program_.enums[static_cast<std::size_t>(enumId)];
        const int enumDefId = def.id;
        const int templateOrigin = def.templateOrigin;
        const std::string enumName = def.name;
        const std::string enumNamespace = def.namespaceName;
        const Function* methodTmpl = nullptr;
        const std::vector<TypeParam>* ownerTypeParams = nullptr;
        const std::vector<Type>* ownerArgs = nullptr;
        if (templateOrigin >= 0 &&
            static_cast<std::size_t>(templateOrigin) < program_.enumTemplates.size()) {
            const EnumDef& ownerTmpl =
                *program_.enumTemplates[static_cast<std::size_t>(templateOrigin)];
            ownerTypeParams = &ownerTmpl.typeParams;
            ownerArgs = &def.typeArgs;
            const auto tmplMethod = enumTemplateMethods_.find(templateMethodKey(templateOrigin, e.name));
            if (tmplMethod != enumTemplateMethods_.end() && tmplMethod->second >= 0 &&
                static_cast<std::size_t>(tmplMethod->second) < ownerTmpl.methods.size()) {
                methodTmpl = ownerTmpl.methods[static_cast<std::size_t>(tmplMethod->second)].get();
            }
        } else {
            const auto tmplMethod = concreteEnumMethodTemplates_.find(methodKey(enumDefId, e.name));
            if (tmplMethod != concreteEnumMethodTemplates_.end() && tmplMethod->second >= 0 &&
                static_cast<std::size_t>(tmplMethod->second) < program_.functions.size()) {
                methodTmpl = program_.functions[static_cast<std::size_t>(tmplMethod->second)].get();
            }
        }
        if (methodTmpl && !methodTmpl->typeParams.empty()) {
            static const std::vector<TypeParam> noOwnerParams;
            static const std::vector<Type> noOwnerArgs;
            return resolveGenericMethodCall(
                e, *methodTmpl, ownerTypeParams ? *ownerTypeParams : noOwnerParams,
                ownerArgs ? *ownerArgs : noOwnerArgs, true, enumDefId, enumName, enumNamespace);
        }
        int methodIndex = -1;
        const auto methodIt = enumMethods_.find(methodKey(enumDefId, e.name));
        if (methodIt != enumMethods_.end()) {
            if (templateOrigin >= 0 && !checkEnumMethodGenericChain(def, e.name, e.loc)) {
                return finishWithError();
            }
            if (e.hasExplicitTypeArgs) {
                reportError(e.loc, "E0502", "method '" + e.name + "' does not take type arguments");
            }
            methodIndex = methodIt->second;
        } else if (templateOrigin >= 0 && methodTmpl) {
            if (e.hasExplicitTypeArgs) {
                reportError(e.loc, "E0502", "method '" + e.name + "' does not take type arguments");
            }
            methodIndex = instantiateEnumMethodTemplate(enumDefId, e.name, {}, e.loc);
            if (methodIndex < 0) return finishWithError();
        }
        if (methodIndex < 0) {
            const bool invalidDeclared =
                invalidEnumMethods_.contains(methodKey(enumDefId, e.name)) ||
                (templateOrigin >= 0 &&
                 invalidEnumTemplateMethods_.contains(templateMethodKey(templateOrigin, e.name)));
            if (!invalidDeclared) {
                bool handled = false;
                const Type result = dispatchInterfaceDotCall(e, receiverType, handled);
                if (handled) return result;
            }
            if (e.hasExplicitTypeArgs) {
                reportError(e.loc, "E0502", "method '" + e.name + "' does not take type arguments");
            }
            if (!invalidDeclared) {
                reportError(e.loc, "E0403", "enum '" + enumName + "' has no method '" + e.name + "'");
            }
            return finishWithError();
        }
        return resolveMethodTarget(e, methodIndex, "enum", enumName, enumNamespace);
    }
    if (receiverType.kind != Type::Kind::Struct) {
        if (e.hasExplicitTypeArgs) {
            reportError(e.loc, "E0502", "method '" + e.name + "' does not take type arguments");
        }
        reportError(e.loc, "E0403", "type '" + typeName(receiverType) +
                                         "' has no method '" + e.name + "'");
        return finishWithError();
    }
    if (receiverType.structId < 0 ||
        static_cast<std::size_t>(receiverType.structId) >= program_.structs.size()) {
        return finishWithError();
    }
    const StructDef& def = *program_.structs[static_cast<std::size_t>(receiverType.structId)];
    const Function* methodTmpl = nullptr;
    const std::vector<TypeParam>* ownerTypeParams = nullptr;
    const std::vector<Type>* ownerArgs = nullptr;
    if (def.templateOrigin >= 0 &&
        static_cast<std::size_t>(def.templateOrigin) < program_.structTemplates.size()) {
        const StructDef& ownerTmpl =
            *program_.structTemplates[static_cast<std::size_t>(def.templateOrigin)];
        ownerTypeParams = &ownerTmpl.typeParams;
        ownerArgs = &def.typeArgs;
        const auto tmplMethod = structTemplateMethods_.find(templateMethodKey(def.templateOrigin, e.name));
        if (tmplMethod != structTemplateMethods_.end() && tmplMethod->second >= 0 &&
            static_cast<std::size_t>(tmplMethod->second) < ownerTmpl.methods.size()) {
            methodTmpl = ownerTmpl.methods[static_cast<std::size_t>(tmplMethod->second)].get();
        }
    } else {
        const auto tmplMethod = concreteStructMethodTemplates_.find(methodKey(def.id, e.name));
        if (tmplMethod != concreteStructMethodTemplates_.end() && tmplMethod->second >= 0 &&
            static_cast<std::size_t>(tmplMethod->second) < program_.functions.size()) {
            methodTmpl = program_.functions[static_cast<std::size_t>(tmplMethod->second)].get();
        }
    }
    if (methodTmpl && !methodTmpl->typeParams.empty()) {
        static const std::vector<TypeParam> noOwnerParams;
        static const std::vector<Type> noOwnerArgs;
        return resolveGenericMethodCall(
            e, *methodTmpl, ownerTypeParams ? *ownerTypeParams : noOwnerParams,
            ownerArgs ? *ownerArgs : noOwnerArgs, false, def.id, def.name, def.namespaceName);
    }
    int methodIndex = -1;
    const auto methodIt = methods_.find(methodKey(def.id, e.name));
    if (methodIt != methods_.end()) {
        if (def.templateOrigin >= 0 &&
            !checkMethodGenericChain(def, e.name, e.loc)) {
            return finishWithError();
        }
        if (e.hasExplicitTypeArgs) {
            reportError(e.loc, "E0502", "method '" + e.name + "' does not take type arguments");
        }
        methodIndex = methodIt->second;
    } else if (def.templateOrigin >= 0 && methodTmpl) {
        if (e.hasExplicitTypeArgs) {
            reportError(e.loc, "E0502", "method '" + e.name + "' does not take type arguments");
        }
        methodIndex = instantiateMethodTemplate(def.id, e.name, {}, e.loc);
        if (methodIndex < 0) return finishWithError();
    }
    if (methodIndex < 0) {
        const bool invalidDeclared =
            invalidStructMethods_.contains(methodKey(def.id, e.name)) ||
            (def.templateOrigin >= 0 &&
             invalidStructTemplateMethods_.contains(templateMethodKey(def.templateOrigin, e.name)));
        if (!invalidDeclared) {
            bool handled = false;
            const Type result = dispatchInterfaceDotCall(e, receiverType, handled);
            if (handled) return result;
        }
        if (e.hasExplicitTypeArgs) {
            reportError(e.loc, "E0502", "method '" + e.name + "' does not take type arguments");
        }
        if (!invalidDeclared) {
            int delegateField = -1;
            for (std::size_t fi = 0; fi < def.fields.size(); ++fi) {
                if (def.fields[fi].name == e.name) {
                    delegateField = static_cast<int>(fi);
                    break;
                }
            }
            if (delegateField >= 0) {
                const StructField& field = def.fields[static_cast<std::size_t>(delegateField)];
                if (!field.isPublic && currentFunction_ &&
                    currentFunction_->namespaceName != def.namespaceName) {
                    reportError(e.loc, "E0329",
                                "field '" + e.name + "' of struct '" + def.name + "' is private");
                    return finishWithError();
                }
                if (field.type.kind != Type::Kind::Delegate ||
                    field.type.delegateId < 0 ||
                    static_cast<std::size_t>(field.type.delegateId) >= program_.delegates.size()) {
                    reportError(e.loc, "E0703",
                                "field '" + e.name + "' of struct '" + def.name +
                                    "' is not a callable delegate");
                    return finishWithError();
                }
                if (e.hasExplicitTypeArgs) {
                    reportError(e.loc, "E0502", "delegate field call does not take type arguments");
                }
                auto member = std::make_unique<Expr>();
                member->kind = Expr::Kind::Member;
                member->loc = e.loc;
                member->name = e.name;
                member->a = std::move(e.a);
                member->field = delegateField;
                member->type = field.type;
                member->mode = Mode::Value;
                e.a = std::move(member);
                return finishDelegateCall(
                    e, *program_.delegates[static_cast<std::size_t>(field.type.delegateId)], {});
            }
            reportError(e.loc, "E0403", "struct '" + def.name + "' has no method '" + e.name + "'");
        }
        return finishWithError();
    }
    return resolveMethodTarget(e, methodIndex, "struct", def.name, def.namespaceName);
}

static void setDelegateValueExpr(Expr& e, const Type& type, int symbol) {
    e.kind = Expr::Kind::DelegateValue;
    e.type = type;
    e.symbol = symbol;
    e.name.clear();
    e.builtin.clear();
    e.a.reset();
    e.b.reset();
    e.c.reset();
    e.args.clear();
    e.typeArgs.clear();
    e.matchArms.clear();
    e.params.clear();
    e.fnBody.reset();
    e.castType = Type::Error;
    e.mode = Mode::Value;
    e.indirect = false;
    e.take = false;
    e.constant = false;
    e.intValue = 0;
    e.intOverflow = false;
    e.boolValue = false;
    e.op = TokenKind::End;
    e.field = -1;
    e.enumId = -1;
    e.variant = -1;
    e.discriminant = 0;
    e.tryIsResult = false;
    e.interfaceId = -1;
    e.hasExplicitTypeArgs = false;
    e.provenance = BoundProvenance{};
    e.exhaustive = false;
    e.envOffset = 0;
    e.captures.clear();
    e.envSlot = -1;
    e.envSize = 0;
    e.delegateFrameEnv = false;
    e.delegateInParam = false;
    e.envIndirect = false;
}

bool Sema::isCaptureTypeAllowed(const Type& type, std::vector<int>& activeStructs,
                                std::vector<int>& activeEnums) const {
    if (type == Type::Error || type == Type::Void || type == Type::Str ||
        type == Type::Buffer || type.kind == Type::Kind::Delegate || type.isTypeParam()) {
        return false;
    }
    if (isNumeric(type) || type == Type::Bool) return true;
    if (type.kind == Type::Kind::Enum) {
        return type.enumId >= 0 &&
               static_cast<std::size_t>(type.enumId) < program_.enums.size();
    }
    if (type.isArray()) {
        return isCaptureTypeAllowed(type.arrayElement(), activeStructs, activeEnums);
    }
    if (type.kind == Type::Kind::Struct) {
        if (type.structId < 0 ||
            static_cast<std::size_t>(type.structId) >= program_.structs.size()) {
            return false;
        }
        if (program_.isMove(type)) return false;
        if (std::find(activeStructs.begin(), activeStructs.end(), type.structId) !=
            activeStructs.end()) {
            return true;
        }
        activeStructs.push_back(type.structId);
        const StructDef& def = *program_.structs[static_cast<std::size_t>(type.structId)];
        bool ok = true;
        for (const auto& field : def.fields) {
            if (!isCaptureTypeAllowed(field.type, activeStructs, activeEnums)) {
                ok = false;
                break;
            }
        }
        activeStructs.pop_back();
        return ok;
    }
    if (type.kind == Type::Kind::PayloadEnum) {
        if (type.enumId < 0 ||
            static_cast<std::size_t>(type.enumId) >= program_.enums.size()) {
            return false;
        }
        if (program_.isMove(type)) return false;
        if (std::find(activeEnums.begin(), activeEnums.end(), type.enumId) !=
            activeEnums.end()) {
            return true;
        }
        activeEnums.push_back(type.enumId);
        const EnumDef& def = *program_.enums[static_cast<std::size_t>(type.enumId)];
        bool ok = true;
        for (const auto& variant : def.variants) {
            for (const Type& payload : variant.payloadTypes) {
                if (!isCaptureTypeAllowed(payload, activeStructs, activeEnums)) {
                    ok = false;
                    break;
                }
            }
            if (!ok) break;
        }
        activeEnums.pop_back();
        return ok;
    }
    return false;
}

bool Sema::isCaptureTypeAllowed(const Type& type) const {
    std::vector<int> activeStructs;
    std::vector<int> activeEnums;
    return isCaptureTypeAllowed(type, activeStructs, activeEnums);
}

std::uint32_t Sema::captureAlignment(const Type& type) const {
    if (type == Type::Bool) return 1;
    if (type.isArray()) return captureAlignment(type.arrayElement());
    if (type.kind == Type::Kind::Struct && type.structId >= 0 &&
        static_cast<std::size_t>(type.structId) < program_.structs.size()) {
        return std::max<std::uint32_t>(
            1, program_.structs[static_cast<std::size_t>(type.structId)]->align);
    }
    if (type.kind == Type::Kind::PayloadEnum && type.enumId >= 0 &&
        static_cast<std::size_t>(type.enumId) < program_.enums.size()) {
        return std::max<std::uint32_t>(
            1, program_.enums[static_cast<std::size_t>(type.enumId)]->align);
    }
    return std::max<std::uint32_t>(1, valueSize(type));
}

Type Sema::lowerCaptureRead(Expr& expr, const LocalInfo& local) {
    if (closureContexts_.empty()) {
        reportError(expr.loc, "E0710", "capture resolution is not active");
        return Type::Error;
    }
    ActiveClosure& context = closureContexts_.back();
    if (local.capturedKind == LocalKind::Capture) {
        reportError(expr.loc, "E0710",
                    "cannot capture '" + expr.name + "' from an enclosing closure");
        context.invalid = true;
        return Type::Error;
    }
    if (local.type == Type::Error) return Type::Error;
    if (local.type.kind == Type::Kind::Delegate) {
        if (local.frameEnv) {
            reportError(expr.loc, "E0711",
                        "capturing closure delegate '" + expr.name + "' cannot be captured");
        } else if (local.mode == Mode::In && local.capturedKind == LocalKind::BorrowedParam) {
            reportError(expr.loc, "E0713",
                        "'in delegate' parameter '" + expr.name + "' cannot be captured");
        } else {
            reportError(expr.loc, "E0710",
                        "cannot capture delegate value '" + expr.name + "'");
        }
        context.invalid = true;
        return Type::Error;
    }
    if (local.mode != Mode::Value || local.capturedKind == LocalKind::View ||
        local.capturedKind == LocalKind::BorrowedParam) {
        reportError(expr.loc, "E0710",
                    "cannot capture by-reference binding '" + expr.name + "' of type '" +
                        typeName(local.type) + "'");
        context.invalid = true;
        return Type::Error;
    }
    if (!isCaptureTypeAllowed(local.type)) {
        reportError(expr.loc, "E0710",
                    "cannot capture '" + expr.name + "' of unsupported type '" +
                        typeName(local.type) + "'");
        context.invalid = true;
        return Type::Error;
    }
    if (local.slot < 0) {
        reportError(expr.loc, "E0710", "captured binding '" + expr.name + "' has no storage");
        context.invalid = true;
        return Type::Error;
    }
    int captureId = -1;
    const auto found = context.byName.find(expr.name);
    if (found == context.byName.end()) {
        captureId = static_cast<int>(context.captures.size());
        ClosureCapture capture;
        capture.name = expr.name;
        capture.type = local.type;
        capture.sourceSlot = local.slot;
        capture.envOffset = 0;
        context.captures.push_back(std::move(capture));
        context.envLoads.emplace_back();
        context.byName.emplace(expr.name, captureId);
    } else {
        captureId = found->second;
    }
    expr.kind = Expr::Kind::EnvLoad;
    expr.envOffset = static_cast<std::uint32_t>(captureId);
    expr.symbol = -1;
    expr.mode = Mode::Value;
    expr.indirect = false;
    expr.take = false;
    expr.type = local.type;
    expr.delegateFrameEnv = false;
    expr.delegateInParam = false;
    context.envLoads[static_cast<std::size_t>(captureId)].push_back(&expr);
    return local.type;
}

bool Sema::checkDelegateEscape(const Expr& expr, const std::string& context,
                               bool allowFrameEnv) {
    if (expr.type.kind != Type::Kind::Delegate) return true;
    if (expr.delegateInParam) {
        reportError(expr.loc, "E0713",
                    "'in delegate' parameter cannot be " + context);
        return false;
    }
    if (!allowFrameEnv && expr.delegateFrameEnv) {
        reportError(expr.loc, "E0711",
                    "capturing closure cannot be " + context);
        return false;
    }
    return true;
}

Sema::FrameEnvState Sema::snapshotFrameEnv() const {
    FrameEnvState state;
    for (const auto& scope : scopes_) {
        for (const auto& entry : scope) {
            if (entry.second.kind == LocalKind::Capture) continue;
            state[entry.first] = entry.second.frameEnv;
        }
    }
    return state;
}

void Sema::restoreFrameEnv(const FrameEnvState& state) {
    for (auto& scope : scopes_) {
        for (auto& entry : scope) {
            if (entry.second.kind == LocalKind::Capture) continue;
            const auto found = state.find(entry.first);
            if (found != state.end()) entry.second.frameEnv = found->second;
        }
    }
}

void Sema::applyFrameEnv(const FrameEnvState& state) {
    restoreFrameEnv(state);
}

Sema::LocalInfo* Sema::findLocalMutable(const std::string& name) {
    for (auto it = scopes_.rbegin(); it != scopes_.rend(); ++it) {
        const auto found = it->find(name);
        if (found != it->end()) return &found->second;
    }
    return nullptr;
}

void Sema::checkDelegateFunction(Function& fn, bool literal) {
    const Function* savedFunction = currentFunction_;
    auto savedScopes = scopes_;
    const int savedLocalCount = currentLocalCount_;
    auto savedMoveSlots = moveSlots_;
    auto savedOwnerPlaces = ownerPlaces_;
    auto savedViewSlots = viewSlots_;
    const int savedLoop = loopDepth_;
    const int savedUnsafe = unsafeDepth_;
    const bool savedInGuard = inMatchGuard_;
    const bool savedAllow = allowSyntheticThisValue_;
    const bool savedCaptureActive = captureActive_;
    const bool savedCaptureThis = captureHasThis_;
    auto savedCaptureFields = captureFieldNames_;
    auto savedCaptureScopes = captureScopes_;
    const auto* savedPendingCapture = pendingCaptureScopes_;

    if (literal) {
        captureActive_ = true;
        captureScopes_.clear();
        for (const auto& scope : savedScopes) {
            std::unordered_map<std::string, LocalInfo> captured;
            for (const auto& entry : scope) {
                LocalInfo info = entry.second;
                info.capturedKind = entry.second.kind == LocalKind::Capture
                                        ? LocalKind::Capture
                                        : entry.second.kind;
                info.kind = LocalKind::Capture;
                captured.emplace(entry.first, std::move(info));
            }
            captureScopes_.push_back(std::move(captured));
        }
        captureHasThis_ = savedFunction && savedFunction->isMethod;
        captureFieldNames_.clear();
        if (savedFunction && savedFunction->isMethod && !savedFunction->ownerIsEnum &&
            savedFunction->ownerId >= 0 &&
            static_cast<std::size_t>(savedFunction->ownerId) < program_.structs.size()) {
            for (const auto& field :
                 program_.structs[static_cast<std::size_t>(savedFunction->ownerId)]->fields) {
                captureFieldNames_.insert(field.name);
            }
        }
        pendingCaptureScopes_ = &captureScopes_;
        closureContexts_.emplace_back();
    } else {
        captureActive_ = false;
        captureHasThis_ = false;
        captureFieldNames_.clear();
        captureScopes_.clear();
        pendingCaptureScopes_ = nullptr;
    }
    inMatchGuard_ = false;
    unsafeDepth_ = 0;
    currentLocalCount_ = 0;
    checkFunction(fn);
    if (literal && !closureContexts_.empty()) {
        ActiveClosure completed = std::move(closureContexts_.back());
        closureContexts_.pop_back();
        lastClosureCaptures_ = std::move(completed.captures);
        lastClosureEnvLoads_ = std::move(completed.envLoads);
        lastClosureInvalid_ = completed.invalid;
    }

    currentFunction_ = savedFunction;
    scopes_ = std::move(savedScopes);
    currentLocalCount_ = savedLocalCount;
    moveSlots_ = std::move(savedMoveSlots);
    ownerPlaces_ = std::move(savedOwnerPlaces);
    viewSlots_ = std::move(savedViewSlots);
    loopDepth_ = savedLoop;
    unsafeDepth_ = savedUnsafe;
    inMatchGuard_ = savedInGuard;
    allowSyntheticThisValue_ = savedAllow;
    captureActive_ = savedCaptureActive;
    captureHasThis_ = savedCaptureThis;
    captureFieldNames_ = std::move(savedCaptureFields);
    captureScopes_ = std::move(savedCaptureScopes);
    pendingCaptureScopes_ = savedPendingCapture;
}

int Sema::functionIndexForDelegateReference(const std::string& path, const DelegateDef& delegate,
                                            SourceLoc, bool& foundSymbol) {
    (void)delegate;
    foundSymbol = false;
    if (!currentFunction_ || path.empty()) return -1;
    const Function& caller = *currentFunction_;
    const std::string resolved =
        path.find('.') != std::string::npos ? rewriteUsingAlias(path, caller.usings) : path;
    std::vector<std::string> keys;
    if (resolved.find('.') != std::string::npos) {
        keys.push_back(resolved);
    } else {
        keys.push_back(qualifyName(caller.namespaceName, resolved));
        for (const auto& key : simpleImportTargets(resolved, caller.usings)) keys.push_back(key);
    }
    int found = -1;
    for (const auto& key : keys) {
        const auto fit = functions_.find(key);
        if (fit != functions_.end()) {
            foundSymbol = true;
            if (found < 0) found = fit->second;
            else if (found != fit->second) return -2;
        } else if (functionTemplateIndices_.contains(key)) {
            foundSymbol = true;
        }
    }
    return found;
}

int Sema::ensureDelegateThunk(int targetIndex, const DelegateDef& delegate, SourceLoc loc) {
    if (delegate.id < 0) return -1;
    const std::string cacheKey =
        std::to_string(targetIndex) + "#" + std::to_string(delegate.id);
    if (const auto it = delegateThunks_.find(cacheKey); it != delegateThunks_.end()) {
        return it->second;
    }
    if (targetIndex < 0 || static_cast<std::size_t>(targetIndex) >= program_.functions.size()) {
        return -1;
    }
    const Function& target = *program_.functions[static_cast<std::size_t>(targetIndex)];
    auto thunk = std::make_unique<Function>();
    thunk->name = "__delegate_thunk";
    thunk->namespaceName = target.namespaceName;
    thunk->usings = target.usings;
    thunk->isPublic = false;
    thunk->isUnsafe = target.isUnsafe;
    thunk->loc = loc;
    thunk->returnType = delegate.returnType;
    thunk->explicitLinkName = "$delegate$thunk$" +
                              encodeConcreteTypeMangle(delegateTypeFor(delegate.id), program_) +
                              "$" + target.linkName();
    Param env;
    env.type = Type::U64;
    env.mode = Mode::Value;
    env.name = "__env";
    env.loc = loc;
    thunk->params.push_back(std::move(env));
    for (std::size_t i = 0; i < delegate.params.size(); ++i) {
        Param p;
        p.type = delegate.params[i].type;
        p.mode = Mode::Value;
        p.name = "__arg" + std::to_string(i);
        p.loc = loc;
        thunk->params.push_back(std::move(p));
    }
    auto call = std::make_unique<Expr>();
    call->kind = Expr::Kind::Call;
    call->loc = loc;
    call->name = target.name;
    for (std::size_t i = 0; i < delegate.params.size(); ++i) {
        auto arg = std::make_unique<Expr>();
        arg->kind = Expr::Kind::Var;
        arg->loc = loc;
        arg->name = "__arg" + std::to_string(i);
        call->args.push_back(std::move(arg));
    }
    auto body = std::make_unique<Stmt>();
    body->kind = Stmt::Kind::Block;
    body->loc = loc;
    if (delegate.returnType == Type::Void) {
        auto stmt = std::make_unique<Stmt>();
        stmt->kind = Stmt::Kind::ExprStmt;
        stmt->loc = loc;
        stmt->expr = std::move(call);
        body->stmts.push_back(std::move(stmt));
    } else {
        auto stmt = std::make_unique<Stmt>();
        stmt->kind = Stmt::Kind::Return;
        stmt->loc = loc;
        stmt->expr = std::move(call);
        body->stmts.push_back(std::move(stmt));
    }
    thunk->body = std::move(body);
    const int index = static_cast<int>(program_.functions.size());
    program_.functions.push_back(std::move(thunk));
    delegateThunks_[cacheKey] = index;
    checkDelegateFunction(*program_.functions[static_cast<std::size_t>(index)], false);
    return index;
}

Type Sema::checkDelegateFunctionReference(Expr& expr, const std::string& path,
                                          const Type& expected) {
    if (expected.kind != Type::Kind::Delegate || expected.delegateId < 0 ||
        static_cast<std::size_t>(expected.delegateId) >= program_.delegates.size() ||
        !currentFunction_) {
        reportError(expr.loc, "E0701", "invalid delegate reference target '" + path + "'");
        return Type::Error;
    }
    if (expr.hasExplicitTypeArgs || !expr.typeArgs.empty()) {
        reportError(expr.loc, "E0701", "function reference does not take type arguments");
        return Type::Error;
    }
    const DelegateDef& def = *program_.delegates[static_cast<std::size_t>(expected.delegateId)];
    bool foundSymbol = false;
    const int targetIndex = functionIndexForDelegateReference(path, def, expr.loc, foundSymbol);
    if (targetIndex == -2) {
        reportError(expr.loc, "E0332", "ambiguous function reference '" + path + "'");
        return Type::Error;
    }
    if (targetIndex < 0) {
        reportError(expr.loc, "E0701",
                    "delegate '" + typeName(expected) + "' cannot reference '" + path + "'");
        return Type::Error;
    }
    const Function& target = *program_.functions[static_cast<std::size_t>(targetIndex)];
    bool valid = !target.isExternal() && !target.isMethod && !target.isGeneric() &&
                 target.templateOrigin < 0;
    if (valid && !target.isPublic && target.namespaceName != currentFunction_->namespaceName) {
        valid = false;
    }
    if (valid) {
        if (target.returnType != def.returnType || target.params.size() != def.params.size()) {
            valid = false;
        } else {
            for (std::size_t i = 0; i < def.params.size(); ++i) {
                if (target.params[i].mode != Mode::Value ||
                    target.params[i].type != def.params[i].type) {
                    valid = false;
                    break;
                }
            }
        }
    }
    if (!valid) {
        reportError(expr.loc, "E0701",
                    "function '" + path + "' does not match delegate '" + typeName(expected) + "'");
        return Type::Error;
    }
    const int thunkIndex = ensureDelegateThunk(targetIndex, def, expr.loc);
    if (thunkIndex < 0) {
        reportError(expr.loc, "E0701", "cannot synthesize delegate thunk for '" + path + "'");
        return Type::Error;
    }
    setDelegateValueExpr(expr, expected, thunkIndex);
    return expected;
}

Type Sema::checkDelegateFunctionLiteral(Expr& expr, const Type& expected) {
    if (expected.kind != Type::Kind::Delegate || expected.delegateId < 0 ||
        static_cast<std::size_t>(expected.delegateId) >= program_.delegates.size() ||
        !currentFunction_) {
        reportError(expr.loc, "E0702",
                    "function literal requires an expected delegate type");
        return Type::Error;
    }
    if (!expr.fnBody) {
        reportError(expr.loc, "E0702", "function literal has no body");
        return Type::Error;
    }
    const DelegateDef& def = *program_.delegates[static_cast<std::size_t>(expected.delegateId)];
    auto lit = std::make_unique<Function>();
    lit->name = "__delegate_literal";
    lit->namespaceName = currentFunction_->namespaceName;
    lit->usings = currentFunction_->usings;
    lit->isPublic = false;
    lit->isUnsafe = currentFunction_->isUnsafe || unsafeDepth_ > 0;
    lit->isClosure = true;
    lit->loc = expr.loc;
    lit->returnType = def.returnType;
    lit->explicitLinkName = "$delegate$lit$" + std::to_string(nextDelegateLiteral_++);
    Param env;
    env.type = Type::U64;
    env.mode = Mode::Value;
    env.name = "__env";
    env.loc = expr.loc;
    lit->params.push_back(std::move(env));
    bool invalid = expr.params.size() != def.params.size();
    if (invalid) {
        reportError(expr.loc, "E0331",
                    "function literal expects " + std::to_string(def.params.size()) +
                        " parameter(s), got " + std::to_string(expr.params.size()));
    }
    std::unordered_set<std::string> seenNames;
    for (std::size_t i = 0; i < expr.params.size(); ++i) {
        Param p = expr.params[i];
        if (p.mode != Mode::Value) {
            reportError(p.loc, "E0702", "function literal parameters must be passed by value");
            invalid = true;
        }
        p.mode = Mode::Value;
        p.type = resolveType(p.type, currentFunction_->namespaceName, currentFunction_->usings,
                             p.loc);
        p.slot = -1;
        p.provenance = BoundProvenance{};
        if (p.type == Type::Error) invalid = true;
        if (i < def.params.size() && p.type != def.params[i].type) {
            reportError(p.loc, "E0310",
                        "type mismatch: expected '" + typeName(def.params[i].type) +
                            "', found '" + typeName(p.type) + "'");
            invalid = true;
        }
        if (!seenNames.insert(p.name).second) {
            reportError(p.loc, "E0304", "redefinition of '" + p.name + "'");
            invalid = true;
        }
        lit->params.push_back(std::move(p));
    }
    if (invalid) return Type::Error;
    if (def.returnType == Type::Void && expr.fnBody->kind == Stmt::Kind::Block &&
        expr.fnBody->stmts.size() == 1 && expr.fnBody->stmts.front() &&
        expr.fnBody->stmts.front()->kind == Stmt::Kind::Return &&
        expr.fnBody->stmts.front()->expr) {
        Stmt& ret = *expr.fnBody->stmts.front();
        ret.kind = Stmt::Kind::ExprStmt;
    }
    lit->body = std::move(expr.fnBody);
    const int index = static_cast<int>(program_.functions.size());
    program_.functions.push_back(std::move(lit));
    checkDelegateFunction(*program_.functions[static_cast<std::size_t>(index)], true);
    if (lastClosureInvalid_) return Type::Error;
    std::vector<int> order(lastClosureCaptures_.size());
    for (std::size_t i = 0; i < order.size(); ++i) order[i] = static_cast<int>(i);
    std::stable_sort(order.begin(), order.end(), [&](int left, int right) {
        return lastClosureCaptures_[static_cast<std::size_t>(left)].sourceSlot <
               lastClosureCaptures_[static_cast<std::size_t>(right)].sourceSlot;
    });
    std::vector<std::uint32_t> offsets(lastClosureCaptures_.size(), 0);
    std::uint32_t envSize = 0;
    std::vector<ClosureCapture> sortedCaptures;
    sortedCaptures.reserve(lastClosureCaptures_.size());
    for (const int originalIndex : order) {
        ClosureCapture capture = lastClosureCaptures_[static_cast<std::size_t>(originalIndex)];
        const std::uint32_t align = capture.indirect ? 8u : captureAlignment(capture.type);
        envSize = (envSize + align - 1u) & ~(align - 1u);
        offsets[static_cast<std::size_t>(originalIndex)] = envSize;
        capture.envOffset = envSize;
        envSize += capture.indirect ? 8u : valueSize(capture.type);
        sortedCaptures.push_back(std::move(capture));
    }
    int envSlot = -1;
    if (!sortedCaptures.empty()) {
        const int envSlots = std::max(1, static_cast<int>((envSize + 7u) / 8u));
        envSlot = allocateLocalSlots(envSlots, expr.loc);
        if (currentFunction_) {
            auto& pinned = const_cast<Function*>(currentFunction_)->pinnedSlots;
            for (const auto& capture : sortedCaptures) {
                if (std::find(pinned.begin(), pinned.end(), capture.sourceSlot) == pinned.end()) {
                    pinned.push_back(capture.sourceSlot);
                }
            }
        }
        for (std::size_t i = 0; i < lastClosureEnvLoads_.size(); ++i) {
            const std::uint32_t offset = offsets[i];
            for (Expr* node : lastClosureEnvLoads_[i]) {
                if (node) node->envOffset = offset;
            }
        }
    }
    setDelegateValueExpr(expr, expected, index);
    expr.captures = std::move(sortedCaptures);
    expr.envSlot = envSlot;
    expr.envSize = envSize;
    expr.delegateFrameEnv = !expr.captures.empty();
    return expected;
}

Type Sema::finishDelegateCall(Expr& e, const DelegateDef& def,
                              const std::vector<Type>& paramTypes) {
    (void)paramTypes;
    const std::string display = e.name.empty() ? std::string("delegate") : e.name;
    if (e.args.size() != def.params.size()) {
        reportError(e.loc, "E0331",
                    "delegate call expects " + std::to_string(def.params.size()) +
                        " argument(s), got " + std::to_string(e.args.size()));
    }
    std::unordered_map<int, Mode> borrows;
    for (std::size_t i = 0; i < e.args.size(); ++i) {
        if (!e.args[i]) continue;
        const bool hasParam = i < def.params.size();
        Expr& arg = *e.args[i];
        checkArgument(arg, hasParam, hasParam ? def.params[i].type : Type::Error, Mode::Value,
                      display, borrows);
    }
    auto env = std::make_unique<Expr>();
    env->kind = Expr::Kind::IntLit;
    env->loc = e.loc;
    env->type = Type::U64;
    env->intValue = 0;
    e.args.insert(e.args.begin(), std::move(env));
    e.kind = Expr::Kind::DelegateCall;
    e.type = def.returnType;
    e.builtin.clear();
    e.symbol = -1;
    e.field = -1;
    e.enumId = -1;
    e.variant = -1;
    e.discriminant = 0;
    e.mode = Mode::Value;
    e.indirect = false;
    e.take = false;
    e.constant = false;
    e.tryIsResult = false;
    e.interfaceId = -1;
    e.provenance = BoundProvenance{};
    e.matchArms.clear();
    e.typeArgs.clear();
    e.hasExplicitTypeArgs = false;
    return def.returnType;
}

Type Sema::checkExpr(Expr& e, Type expected) {
    Type actual = Type::Error;
    switch (e.kind) {
        case Expr::Kind::IntLit: {
            if (e.intOverflow) {
                reportError(e.loc, "E0301", "integer literal does not fit in 64 bits");
                return finishType(e, Type::Error, expected, e.loc);
            }
            const Type target = isInteger(expected) ? expected : Type::I32;
            if (!checkIntLiteralRange(e, target, false)) {
                reportError(e.loc, "E0302", std::string("integer literal out of range for '") + typeName(target) + "'");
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
                reportError(e.loc, "E0308", std::string("invalid or out-of-range floating literal for '") + typeName(target) + "'");
            } else {
                actual = target;
            }
            break;
        }
        case Expr::Kind::BoolLit:
            actual = Type::Bool;
            break;
        case Expr::Kind::StringLit:
            if (e.name.find('\0') != std::string::npos) reportError(e.loc, "E0307", "str cannot contain NUL bytes");
            actual = Type::Str;
            break;
        case Expr::Kind::Cast: {
            if (!e.a) {
                actual = Type::Error;
                break;
            }
            if (hasOperatorKind("As")) {
                actual = checkCastWithOperators(e);
                break;
            }
            const Type source = checkExpr(*e.a, Type::Error);
            if (currentFunction_ && e.castType.kind == Type::Kind::Struct &&
                e.castType.structId < 0 && !e.castType.name.empty()) {
                if (isUnqualifiedAlias(e.castType.name, currentFunction_->usings)) {
                    reportError(e.loc, "E0474",
                                "namespace alias '" + e.castType.name +
                                    "' cannot be used as an unqualified type");
                    break;
                }
                const InterfaceLookup iface = lookupInterface(
                    e.castType.name, currentFunction_->namespaceName, currentFunction_->usings);
                if (iface.status == InterfaceLookup::Status::Found ||
                    iface.status == InterfaceLookup::Status::Ambiguous) {
                    reportError(e.loc, "E0234",
                                "interface '" + e.castType.name +
                                    "' cannot be used as a cast target in this milestone");
                    break;
                }
                if (iface.status == InterfaceLookup::Status::Private) {
                    reportError(e.loc, "E0404", "interface '" + e.castType.name + "' is private");
                    break;
                }
            }
            if (source.isAggregate() && program_.isMove(source)) {
                reportError(e.loc, "E0703", "casts require Copy values");
            } else if (!isNumeric(source) || !isNumeric(e.castType)) {
                reportError(e.loc, "E0315", "casts require numeric source and target types");
            } else {
                actual = e.castType;
            }
            break;
        }
        case Expr::Kind::ArrayLit:
        case Expr::Kind::ArrayRepeat: {
            if (e.kind == Expr::Kind::ArrayRepeat && e.arrayCountExpr) {
                if (!constEval_ || !currentFunction_) {
                    reportError(e.loc, "E0700", "array repeat count cannot be resolved here");
                    break;
                }
                ConstValue repeatCount;
                const auto localConstants = visibleLocalConstants();
                if (!constEval_->evaluateConstant(*e.arrayCountExpr, Type::I32,
                                                  currentFunction_->namespaceName,
                                                  currentFunction_->usings, repeatCount,
                                                  &localConstants)) {
                    reportError(e.loc, "E0701", "array repeat count must be an i32 constant expression");
                    break;
                }
                const std::int32_t resolved =
                    static_cast<std::int32_t>(static_cast<std::uint32_t>(repeatCount.bits));
                if (resolved <= 0) {
                    reportError(e.loc, "E0701", "array repeat count must be a positive i32 constant");
                    break;
                }
                e.intValue = static_cast<std::uint64_t>(resolved);
            }
            const auto count = e.kind == Expr::Kind::ArrayRepeat ? e.intValue : e.args.size();
            if (!expected.isArray() || count != expected.arrayLength) {
                reportError(e.loc, "E0701", expected.isArray()
                                ? "array literal length does not match '" + typeName(expected) + "'"
                                : "array literal requires an expected array type");
                break;
            }
            if (e.kind == Expr::Kind::ArrayRepeat && program_.isMove(expected)) {
                reportError(e.loc, "E0703", "array repetition requires a Copy element");
                break;
            }
            const auto checkElement = [&](Expr& item) {
                if (directView(item)) {
                    reportError(item.loc, "E0604", "view '" + item.name + "' cannot escape into an array");
                }
                checkValue(item, expected.arrayElement());
                if (provenanceHasInfo(item.provenance)) {
                    e.provenance.typeArgs.resize(1);
                    mergeProvenance(e.provenance.typeArgs.front(), item.provenance);
                }
            };
            if (e.kind == Expr::Kind::ArrayRepeat) checkElement(*e.a);
            else for (auto& item : e.args) checkElement(*item);
            actual = expected;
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
            if (currentFunction_ && currentFunction_->methodKind == MethodKind::SynthesizedDefault &&
                exprRootedAtThis(e.a.get())) {
                reportError(e.loc, "E0403",
                            "field access on 'this' is not allowed in a default interface method");
                actual = Type::Error;
                break;
            }
            const Expr* baseRoot = e.a.get();
            while (baseRoot && baseRoot->kind == Expr::Kind::Member) baseRoot = baseRoot->a.get();
            if (currentFunction_) {
                const bool baseValueRoot =
                    baseRoot && baseRoot->kind == Expr::Kind::Var &&
                    (baseRoot->name == "this" || findLocal(baseRoot->name) != nullptr);
                if (!baseValueRoot) {
                    const std::string fullPath = qualifiedPath(e);
                    if (!fullPath.empty()) {
                        const InterfaceLookup ifacePath =
                            lookupInterface(fullPath, currentFunction_->namespaceName,
                                            currentFunction_->usings);
                        if (ifacePath.status == InterfaceLookup::Status::Found ||
                            ifacePath.status == InterfaceLookup::Status::Ambiguous) {
                            reportError(e.loc, "E0234",
                                        "interface '" + fullPath + "' cannot be used as a value");
                            actual = Type::Error;
                            break;
                        }
                        if (ifacePath.status == InterfaceLookup::Status::Private) {
                            reportError(e.loc, "E0404", "interface '" + fullPath + "' is private");
                            actual = Type::Error;
                            break;
                        }
                    }
                }
            }
            const EnumValueLookup enumPath = lookupEnumValueExpr(e);
            if (enumPath.status != EnumValueLookup::Status::NotEnumPath) {
                switch (enumPath.status) {
                    case EnumValueLookup::Status::Found: {
                        const EnumDef& def = *program_.enums[static_cast<std::size_t>(enumPath.enumId)];
                        if (e.hasExplicitTypeArgs || exprChainHasExplicitTypeArgs(e.a.get())) {
                            reportError(e.loc, "E0502", "enum '" + def.name + "' does not take type arguments");
                        }
                        const EnumVariant& variant = def.variants[static_cast<std::size_t>(enumPath.variant)];
                        if (def.hasPayload) {
                            if (!variant.payloadTypes.empty()) {
                                reportError(e.loc, "E0429", "payload variant '" + def.name + "." +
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
                    case EnumValueLookup::Status::TemplateFound: {
                        const EnumDef& tmpl = *program_.enumTemplates[static_cast<std::size_t>(enumPath.templateId)];
                        if (!currentFunction_) {
                            actual = Type::Error;
                            break;
                        }
                        const Expr* carrier = e.a.get();
                        const Expr* carrierPrefix = carrier ? carrier->a.get() : nullptr;
                        if (e.hasExplicitTypeArgs) {
                            reportError(e.loc, "E0502", "enum variant '" + tmpl.name + "." +
                                                             enumPath.variantName +
                                                             "' does not take type arguments");
                            actual = Type::Error;
                            break;
                        }
                        if (exprChainHasExplicitTypeArgs(carrierPrefix)) {
                            reportError(carrierPrefix->loc, "E0502",
                                        "enum path qualifier does not take type arguments");
                            actual = Type::Error;
                            break;
                        }
                        if (!carrier || !carrier->hasExplicitTypeArgs) {
                            for (const auto& param : tmpl.typeParams) {
                                reportError(e.loc, "E0504", "cannot infer type parameter '" + param.name +
                                                                "'; supply explicit type arguments with '::<...>'");
                            }
                            actual = Type::Error;
                            break;
                        }
                        const int enumId = instantiateEnumFromExprArgs(enumPath.templateId,
                                                                       carrier->typeArgs, e.loc);
                        if (enumId < 0) {
                            actual = Type::Error;
                            break;
                        }
                        const EnumDef& def = *program_.enums[static_cast<std::size_t>(enumId)];
                        const int variantIndex = enumPath.variant;
                        if (variantIndex < 0 ||
                            static_cast<std::size_t>(variantIndex) >= def.variants.size()) {
                            actual = Type::Error;
                            break;
                        }
                        const EnumVariant& variant = def.variants[static_cast<std::size_t>(variantIndex)];
                        if (!variant.payloadTypes.empty()) {
                            reportError(e.loc, "E0429", "payload variant '" +
                                                             typeName(enumTypeFor(enumId)) + "." +
                                                             variant.name + "' requires arguments");
                            actual = Type::Error;
                            break;
                        }
                        if (def.hasPayload) {
                            e.kind = Expr::Kind::EnumConstruct;
                            e.name = variant.name;
                            e.enumId = enumId;
                            e.variant = variantIndex;
                            e.discriminant = variant.value;
                            e.builtin.clear();
                            e.a.reset();
                            e.b.reset();
                            e.c.reset();
                            e.args.clear();
                            e.typeArgs.clear();
                            e.hasExplicitTypeArgs = false;
                            e.symbol = -1;
                            e.field = -1;
                            e.mode = Mode::Value;
                            e.indirect = false;
                            e.take = false;
                            e.type = enumTypeFor(enumId);
                            actual = e.type;
                        } else {
                            applyEnumValue(e, enumId, variantIndex);
                            actual = e.type;
                        }
                        break;
                    }
                    case EnumValueLookup::Status::TemplateUnknownVariant:
                        reportError(e.loc, "E0412", "enum '" + enumPath.enumName +
                                                         "' has no variant '" + enumPath.variantName + "'");
                        actual = Type::Error;
                        break;
                    case EnumValueLookup::Status::UnknownVariant:
                        reportError(e.loc, "E0412", "enum '" + enumPath.enumName +
                                                         "' has no variant '" + enumPath.variantName + "'");
                        actual = Type::Error;
                        break;
                    case EnumValueLookup::Status::Private:
                        reportError(e.loc, "E0413", "enum '" + enumPath.enumName + "' is private");
                        actual = Type::Error;
                        break;
                    case EnumValueLookup::Status::Ambiguous:
                        reportError(e.loc, "E0332", "ambiguous enum type '" + enumPath.enumName + "'");
                        actual = Type::Error;
                        break;
                    case EnumValueLookup::Status::EnumType:
                        reportError(e.loc, "E0416", "enum type '" + enumPath.enumName +
                                                         "' is not a value");
                        actual = Type::Error;
                        break;
                    case EnumValueLookup::Status::NotEnumPath:
                        break;
                }
                break;
            }
            if (expected.kind == Type::Kind::Delegate && currentFunction_) {
                const std::string path = qualifiedPath(e);
                const Expr* root = e.a.get();
                while (root && root->kind == Expr::Kind::Member) root = root->a.get();
                const bool valueRoot = root && root->kind == Expr::Kind::Var &&
                                       (root->name == "this" || findLocal(root->name) != nullptr);
                if (!path.empty() && root && root->kind == Expr::Kind::Var && !valueRoot &&
                    !hasLocalNonConstantSymbol(root->name)) {
                    actual = checkDelegateFunctionReference(e, path, expected);
                    break;
                }
            }
            if (constEval_ && currentFunction_) {
                const std::string path = qualifiedPath(e);
                const Expr* root = e.a.get();
                while (root && root->kind == Expr::Kind::Member) root = root->a.get();
                const bool valueRoot = root && root->kind == Expr::Kind::Var &&
                                       (root->name == "this" || findLocal(root->name) != nullptr);
                if (!path.empty() && root && root->kind == Expr::Kind::Var && !valueRoot &&
                    !hasLocalNonConstantSymbol(root->name)) {
                    const ConstLookup found = constEval_->lookup(
                        path, currentFunction_->namespaceName, currentFunction_->usings);
                    if (found.status == ConstLookup::Status::Found) {
                        if (exprChainHasExplicitTypeArgs(&e)) {
                            reportError(e.loc, "E0502",
                                        "constant '" + path + "' does not take type arguments");
                            actual = Type::Error;
                            break;
                        }
                        const ConstValue& value = constEval_->value(found.index);
                        if (value.type == Type::Error) {
                            actual = Type::Error;
                            break;
                        }
                        materializeConstant(e, value);
                        actual = value.type;
                        break;
                    }
                    if (found.status == ConstLookup::Status::Private ||
                        found.status == ConstLookup::Status::UnknownQualified) {
                        reportError(e.loc, "E0465", "constant '" + path + "' is not accessible");
                        actual = Type::Error;
                        break;
                    }
                    if (found.status == ConstLookup::Status::Ambiguous) {
                        reportError(e.loc, "E0332", "ambiguous constant '" + path + "'");
                        actual = Type::Error;
                        break;
                    }
                }
            }
            const bool readableBase =
                baseRoot && (baseRoot->kind == Expr::Kind::Try ||
                             baseRoot->kind == Expr::Kind::EnvLoad || placeRoot(baseRoot));
            const Type baseType = checkExpr(*e.a, Type::Error);
            if (baseType == Type::Error) {
                actual = Type::Error;
                break;
            }
            if (baseType.isEnum()) {
                reportError(e.loc, "E0412", "enum '" + typeName(baseType) +
                                                 "' has no member '" + e.name + "'");
                actual = Type::Error;
                break;
            }
            if (baseType.kind != Type::Kind::Struct) {
                reportError(e.loc, "E0328", "member access requires a struct");
                actual = Type::Error;
                break;
            }
            if (!readableBase && program_.isMove(baseType)) {
                reportError(e.loc, "E0328",
                            "cannot access a field of an rvalue owning struct");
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
                const bool hasMethod =
                    methods_.contains(methodKey(def.id, e.name)) ||
                    concreteStructMethodTemplates_.contains(methodKey(def.id, e.name)) ||
                    (def.templateOrigin >= 0 &&
                     structTemplateMethods_.contains(templateMethodKey(def.templateOrigin, e.name)));
                if (expected.kind == Type::Kind::Delegate && hasMethod) {
                    reportError(e.loc, "E0701",
                                "method '" + e.name +
                                    "' cannot be used as a delegate value without a receiver");
                } else {
                    reportError(e.loc, "E0327",
                                "struct '" + def.name + "' has no field '" + e.name + "'");
                }
                actual = Type::Error;
                break;
            }
            const StructField& field = def.fields[static_cast<std::size_t>(fieldIndex)];
            if (!field.isPublic && currentFunction_ &&
                currentFunction_->namespaceName != def.namespaceName) {
                reportError(e.loc, "E0329", "field '" + e.name + "' of struct '" + def.name + "' is private");
            }
            e.field = fieldIndex;
            actual = field.type;
            e.provenance = field.provenance;
            if (def.templateOrigin >= 0 &&
                static_cast<std::size_t>(def.templateOrigin) < program_.structTemplates.size()) {
                const StructDef& tmpl =
                    *program_.structTemplates[static_cast<std::size_t>(def.templateOrigin)];
                if (static_cast<std::size_t>(fieldIndex) < tmpl.fields.size()) {
                    const ProvenanceContext context = templateProvenanceContext(
                        tmpl.typeParams, e.a ? &e.a->provenance : nullptr);
                    BoundProvenance composed = provenanceForTemplateType(
                        tmpl.fields[static_cast<std::size_t>(fieldIndex)].type, context);
                    mergeProvenance(composed, field.provenance);
                    e.provenance = std::move(composed);
                }
            }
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
        case Expr::Kind::FunctionLit: {
            actual = checkDelegateFunctionLiteral(e, expected);
            break;
        }
        case Expr::Kind::DelegateCall: {
            for (auto& arg : e.args) {
                if (arg) checkExpr(*arg, Type::Error);
            }
            actual = e.type;
            break;
        }
        case Expr::Kind::Try: {
            if (inMatchGuard_) {
                reportError(e.loc, "E0452", "'try' is not allowed in a match guard");
                break;
            }
            const Type operand = checkExpr(*e.a, Type::Error);
            if (operand == Type::Error) break;
            const EnumDef* def = operand.isPayloadEnum() && operand.enumId >= 0
                ? program_.enums[static_cast<std::size_t>(operand.enumId)].get() : nullptr;
            const EnumDef* tmpl = def && def->templateOrigin >= 0
                ? program_.enumTemplates[static_cast<std::size_t>(def->templateOrigin)].get() : nullptr;
            const bool result = tmpl && tmpl->name == "Result";
            const auto payload = [&](std::size_t variant, std::size_t param) {
                const auto& types = tmpl->variants[variant].payloadTypes;
                return types.size() == 1 && types.front() == Type::typeParam(tmpl->typeParams[param].name);
            };
            if (!tmpl || tmpl->namespaceName != tmpl->name || !tmpl->isPublic ||
                tmpl->variants.size() != 2 || tmpl->typeParams.size() != (result ? 2u : 1u) ||
                (result ? tmpl->variants[0].name != "Ok" || !payload(0, 0) ||
                          tmpl->variants[1].name != "Err" || !payload(1, 1)
                        : tmpl->name != "Option" || tmpl->variants[0].name != "None" ||
                          !tmpl->variants[0].payloadTypes.empty() ||
                          tmpl->variants[1].name != "Some" || !payload(1, 0))) {
                reportError(e.loc, "E0450", "'try' requires a standard Option<T> or Result<T, E> operand");
                break;
            }
            const Type& ret = currentFunction_->returnType;
            const EnumDef* target = ret.isPayloadEnum() && ret.enumId >= 0
                ? program_.enums[static_cast<std::size_t>(ret.enumId)].get() : nullptr;
            if (!target || target->templateOrigin != def->templateOrigin ||
                (result && target->typeArgs[1] != def->typeArgs[1])) {
                reportError(e.loc, "E0451", result
                    ? "'try' requires a Result return type with the same error type"
                    : "'try' requires an Option return type");
                break;
            }
            e.tryIsResult = result;
            actual = def->typeArgs.front();
            if (!e.a->provenance.typeArgs.empty()) e.provenance = e.a->provenance.typeArgs.front();
            break;
        }
        case Expr::Kind::Match:
            actual = checkMatchExpr(e, expected);
            break;
        case Expr::Kind::Var: {
            if (e.name == "this" && captureActive_ && captureHasThis_) {
                reportError(e.loc, "E0710", "cannot capture 'this' in a closure literal");
                actual = Type::Error;
                break;
            }
            if (e.name == "this" && !(currentFunction_ && currentFunction_->isMethod)) {
                reportError(e.loc, "E0401", "'this' is only valid inside a method");
                break;
            }
            if (e.name == "this" && currentFunction_ &&
                currentFunction_->methodKind == MethodKind::SynthesizedDefault &&
                !allowSyntheticThisValue_) {
                reportError(e.loc, "E0403",
                            "concrete receiver 'this' cannot be used as a value in a default interface method");
                break;
            }
            const auto* local = findLocal(e.name);
            if (local && local->kind == LocalKind::Const) {
                if (e.hasExplicitTypeArgs) {
                    reportError(e.loc, "E0502", "constant '" + e.name + "' does not take type arguments");
                    actual = Type::Error;
                    break;
                }
                const Type type = local->type;
                materializeConstant(e, local->constantValue);
                actual = type;
                break;
            }
            if (local && local->kind == LocalKind::Capture) {
                actual = lowerCaptureRead(e, *local);
                break;
            }
            if (!local) {
                if (captureActive_ && captureFieldNames_.contains(e.name)) {
                    reportError(e.loc, "E0710", "cannot capture outer field '" + e.name + "'");
                    actual = Type::Error;
                    break;
                }
                if (rewriteImplicitField(e)) return checkExpr(e, expected);
                if (currentFunction_) {
                    bool defaultFieldLeak = false;
                    if (currentFunction_->methodKind == MethodKind::SynthesizedDefault &&
                        !currentFunction_->ownerIsEnum && currentFunction_->ownerId >= 0 &&
                        static_cast<std::size_t>(currentFunction_->ownerId) <
                            program_.structs.size()) {
                        const StructDef& owner =
                            *program_.structs[static_cast<std::size_t>(currentFunction_->ownerId)];
                        for (const auto& field : owner.fields) {
                            if (field.name == e.name) {
                                defaultFieldLeak = true;
                                break;
                            }
                        }
                    }
                    if (defaultFieldLeak) {
                        reportError(e.loc, "E0403",
                                    "field access on 'this' is not allowed in a default interface method");
                        break;
                    }
                    if (isUnqualifiedAlias(e.name, currentFunction_->usings)) {
                        reportError(e.loc, "E0474",
                                    "namespace alias '" + e.name +
                                        "' cannot be used as an unqualified value");
                        actual = Type::Error;
                        break;
                    }
                    if (expected.kind == Type::Kind::Delegate) {
                        actual = checkDelegateFunctionReference(e, e.name, expected);
                        break;
                    }
                    if (constEval_ && !hasLocalNonConstantSymbol(e.name)) {
                        const ConstLookup found = constEval_->lookup(
                            e.name, currentFunction_->namespaceName, currentFunction_->usings);
                        if (found.status == ConstLookup::Status::Found) {
                            if (e.hasExplicitTypeArgs) {
                                reportError(e.loc, "E0502",
                                            "constant '" + e.name + "' does not take type arguments");
                                actual = Type::Error;
                                break;
                            }
                            const ConstValue& value = constEval_->value(found.index);
                            if (value.type == Type::Error) {
                                actual = Type::Error;
                                break;
                            }
                            materializeConstant(e, value);
                            actual = value.type;
                            break;
                        }
                        if (found.status == ConstLookup::Status::Private ||
                            found.status == ConstLookup::Status::UnknownQualified) {
                            reportError(e.loc, "E0465", "constant '" + e.name + "' is not accessible");
                            actual = Type::Error;
                            break;
                        }
                        if (found.status == ConstLookup::Status::Ambiguous) {
                            reportError(e.loc, "E0332", "ambiguous constant '" + e.name + "'");
                            actual = Type::Error;
                            break;
                        }
                    }
                    const InterfaceLookup ifaceName = lookupInterface(
                        e.name, currentFunction_->namespaceName, currentFunction_->usings);
                    if (ifaceName.status == InterfaceLookup::Status::Found ||
                        ifaceName.status == InterfaceLookup::Status::Ambiguous) {
                        reportError(e.loc, "E0234",
                                    "interface '" + e.name + "' cannot be used as a value");
                        break;
                    }
                    if (ifaceName.status == InterfaceLookup::Status::Private) {
                        reportError(e.loc, "E0404", "interface '" + e.name + "' is private");
                        break;
                    }
                    const EnumLookup enumName = lookupEnumName(
                        e.name, currentFunction_->namespaceName, currentFunction_->usings);
                    if (enumName.status == EnumLookup::Status::Found) {
                        if (e.hasExplicitTypeArgs) {
                            reportError(e.loc, "E0502", "enum '" + e.name + "' does not take type arguments");
                        }
                        reportError(e.loc, "E0416", "enum type '" + e.name + "' is not a value");
                        break;
                    }
                    if (enumName.status == EnumLookup::Status::TemplateFound) {
                        reportError(e.loc, "E0416", "enum type '" + e.name + "' is not a value");
                        break;
                    }
                    if (enumName.status == EnumLookup::Status::Private) {
                        reportError(e.loc, "E0413", "enum '" + e.name + "' is private");
                        break;
                    }
                    if (enumName.status == EnumLookup::Status::Ambiguous) {
                        reportError(e.loc, "E0332", "ambiguous enum type '" + e.name + "'");
                        break;
                    }
                }
                if (captureActive_ && e.name.find('.') == std::string::npos) {
                    reportError(e.loc, "E0712",
                                "cannot capture unresolved or non-local name '" + e.name + "'");
                } else {
                    reportError(e.loc, "E0321", "use of undeclared identifier '" + e.name + "'");
                }
            } else {
                actual = local->type;
                e.symbol = local->slot;
                e.indirect = local->mode != Mode::Value && actual != Type::Buffer;
                e.provenance = local->provenance;
                e.delegateFrameEnv =
                    actual.kind == Type::Kind::Delegate && local->frameEnv;
                e.delegateInParam =
                    actual.kind == Type::Kind::Delegate && local->mode == Mode::In &&
                    local->kind == LocalKind::BorrowedParam;
            }
            break;
        }
        case Expr::Kind::EnvLoad: {
            actual = e.type;
            e.delegateFrameEnv = false;
            e.delegateInParam = false;
            break;
        }
        case Expr::Kind::DelegateValue:
            actual = e.type;
            break;
        case Expr::Kind::Unary: {
            if (!e.a) {
                actual = Type::Error;
                break;
            }
            const bool customUnary =
                (e.op == TokenKind::Minus && hasOperatorKind("Neg")) ||
                (e.op == TokenKind::Bang && hasOperatorKind("Not")) ||
                (e.op == TokenKind::Tilde && hasOperatorKind("BitNot"));
            if (customUnary) {
                actual = checkUnaryWithOperators(e, expected);
                break;
            }
            if (e.op == TokenKind::Minus && e.a->kind == Expr::Kind::IntLit) {
                const Type target = isInteger(expected) ? expected : Type::I32;
                if (e.a->intOverflow || !checkIntLiteralRange(*e.a, target, true)) {
                    reportError(e.loc, "E0302", std::string("integer literal out of range for '") + typeName(target) + "'");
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
                reportError(e.loc, enumOperand ? "E0311" : "E0312", message);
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
            bool customBinary = false;
            if (e.op == TokenKind::EqEq || e.op == TokenKind::BangEq) {
                customBinary = hasOperatorKind("Eq") || hasOperatorKind("Ne");
            } else {
                const std::string kind = operatorKindName(e.op, 2);
                customBinary = !kind.empty() && hasOperatorKind(kind);
            }
            if (customBinary) {
                actual = checkBinaryWithOperators(e, expected);
                break;
            }
            if (e.op == TokenKind::EqEq || e.op == TokenKind::BangEq) {
                const Type t = checkPair(*e.a, *e.b, Type::Error);
                if (t.isAggregate() && program_.isMove(t)) {
                    reportError(e.loc, "E0703", "equality requires Copy values");
                } else if (t == Type::Str) {
                    e.kind = Expr::Kind::Call;
                    e.builtin = e.op == TokenKind::EqEq ? "$Str.Equal" : "$Str.NotEqual";
                    e.args.push_back(std::move(e.a));
                    e.args.push_back(std::move(e.b));
                } else if (t != Type::Error) {
                    resolveEquality(e, t, e.op == TokenKind::BangEq);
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
                reportError(e.loc, "E0311", std::string("operator '") + opSpelling(e.op) +
                                                      "' cannot be applied to enum operands");
            } else if (t != Type::Error && !(numeric ? isNumeric(t) : isInteger(t))) {
                reportError(e.loc, "E0311", std::string("operator '") + opSpelling(e.op) +
                             (numeric ? "' requires numeric operands" : "' requires integer operands"));
            } else {
                actual = comparison ? Type::Bool : t;
            }
            break;
        }
        case Expr::Kind::Assign: {
            if (e.a && e.a->kind == Expr::Kind::Var && e.a->name == "this" &&
                !(currentFunction_ && currentFunction_->isMethod)) {
                reportError(e.a->loc, "E0401", "'this' is only valid inside a method");
                if (e.b) checkExpr(*e.b, Type::Error);
                actual = Type::Error;
                break;
            }
            if (e.a && e.a->kind == Expr::Kind::Var) {
                rewriteImplicitField(*e.a);
            }
            if (e.a && e.a->kind == Expr::Kind::Var && e.a->name == "this" &&
                currentFunction_ && currentFunction_->methodKind == MethodKind::SynthesizedDefault) {
                reportError(e.loc, "E0403",
                            "cannot assign to the concrete receiver 'this' in a default interface method");
                if (e.b) checkExpr(*e.b, Type::Error);
                actual = Type::Error;
                break;
            }
            if (e.a && (e.a->kind == Expr::Kind::Member || e.a->kind == Expr::Kind::Index)) {
                if (captureActive_) {
                    const Expr* root = placeRoot(e.a.get());
                    if (root && findLocal(root->name) && findLocal(root->name)->kind == LocalKind::Capture) {
                        reportError(e.a->loc, "E0712",
                                    "cannot mutate captured variable '" + root->name + "'");
                        if (e.b) checkExpr(*e.b, Type::Error);
                        actual = Type::Error;
                        break;
                    }
                }
                if (constEval_ && currentFunction_) {
                    const Expr* constantRoot = placeRoot(e.a.get());
                    if (constantRoot && constantRoot->kind == Expr::Kind::Var &&
                        constantRoot->name != "this" && findLocal(constantRoot->name) == nullptr &&
                        !hasLocalNonConstantSymbol(constantRoot->name)) {
                        const ConstLookup found = constEval_->lookup(
                            constantRoot->name, currentFunction_->namespaceName,
                            currentFunction_->usings);
                        if (found.status == ConstLookup::Status::Found) {
                            reportError(e.a->loc, "E0467",
                                        "cannot assign to constant '" + constantRoot->name + "'");
                            if (e.b) checkExpr(*e.b, Type::Error);
                            actual = Type::Error;
                            break;
                        }
                        if (found.status == ConstLookup::Status::Private ||
                            found.status == ConstLookup::Status::UnknownQualified) {
                            reportError(e.a->loc, "E0465",
                                        "constant '" + constantRoot->name + "' is not accessible");
                            if (e.b) checkExpr(*e.b, Type::Error);
                            actual = Type::Error;
                            break;
                        }
                        if (found.status == ConstLookup::Status::Ambiguous) {
                            reportError(e.a->loc, "E0332",
                                        "ambiguous constant '" + constantRoot->name + "'");
                            if (e.b) checkExpr(*e.b, Type::Error);
                            actual = Type::Error;
                            break;
                        }
                    }
                }
                const bool indexed = e.a->kind == Expr::Kind::Index;
                const Type lhsType = indexed ? checkIndex(e) : checkExpr(*e.a, Type::Error);
                if (indexed && (e.kind == Expr::Kind::Call || lhsType == Type::Error)) {
                    actual = lhsType;
                    break;
                }
                const Expr* root = placeRoot(e.a.get());
                const LocalInfo* info = root ? findLocal(root->name) : nullptr;
                if (!info) {
                    if (lhsType != Type::Error) {
                        reportError(e.loc, "E0322", "left side of assignment must be a variable");
                    }
                    if (e.b) checkExpr(*e.b, Type::Error);
                    actual = Type::Error;
                    break;
                }
                if (info->kind == LocalKind::Const) {
                    reportError(e.a->loc, "E0467", "cannot assign to constant '" + root->name + "'");
                    if (e.b) checkExpr(*e.b, Type::Error);
                    actual = Type::Error;
                    break;
                }
                if (!info->isMutable) {
                    if (root->kind == Expr::Kind::Var && root->name == "this" &&
                        currentFunction_ && currentFunction_->isMethod) {
                        reportError(e.loc, "E0407", "cannot assign to a field of the read-only receiver in method '" +
                                                        currentFunction_->name + "'");
                    } else {
                        reportError(e.loc, "E0320", "cannot assign to immutable variable '" + root->name +
                                                        "'; declare it 'mut'");
                    }
                }
                if (e.op != TokenKind::Eq && lhsType != Type::Error) {
                    const bool integerOnly = e.op == TokenKind::PercentEq ||
                                             e.op == TokenKind::AmpEq || e.op == TokenKind::PipeEq ||
                                             e.op == TokenKind::CaretEq || e.op == TokenKind::LtLtEq ||
                                             e.op == TokenKind::GtGtEq;
                    const bool builtinNumeric =
                        isNumeric(lhsType) && !(integerOnly && isFloat(lhsType));
                    if (builtinNumeric) {
                        // Codegen lowers built-in compound ops on fields/array elements
                        // with a single place evaluation.
                    } else if (!indexed && isNominalType(lhsType)) {
                        Type compoundActual = Type::Error;
                        if (tryUserCompoundAssign(e, lhsType, true, compoundActual)) {
                            actual = compoundActual;
                            break;
                        }
                        reportError(e.loc, "E0323",
                                    "compound assignment is not supported on fields");
                    } else if (indexed) {
                        reportError(e.loc, "E0323",
                                    integerOnly
                                        ? std::string("'") + opSpelling(e.op) +
                                              "' requires an integer array element"
                                        : "compound assignment requires a numeric array element");
                    } else {
                        reportError(e.loc, "E0323",
                                    integerOnly
                                        ? std::string("'") + opSpelling(e.op) +
                                              "' requires an integer field"
                                        : "compound assignment requires a numeric field");
                    }
                }
                if (e.b) {
                    if (directView(*e.b)) {
                        reportError(e.b->loc, "E0604",
                                    "view '" + e.b->name + "' cannot escape into an owned field");
                        checkExpr(*e.b, Type::Error);
                    } else {
                        checkValue(*e.b, lhsType);
                    }
                    if (lhsType.kind == Type::Kind::Delegate &&
                        e.b->type.kind == Type::Kind::Delegate) {
                        if (e.b->delegateInParam) {
                            reportError(e.b->loc, "E0713",
                                        "'in delegate' parameter cannot be stored in a field or element");
                        } else if (e.b->delegateFrameEnv) {
                            reportError(e.b->loc, "E0711",
                                        "capturing closure cannot be stored in a field or element");
                        }
                    }
                }
                actual = indexed ? Type::Void : lhsType;
                break;
            }
            if (!e.a || e.a->kind != Expr::Kind::Var) {
                reportError(e.loc, "E0322", "left side of assignment must be a variable");
                if (e.b) checkExpr(*e.b, Type::Error);
                actual = Type::Error;
                break;
            }
            const LocalInfo* found = findLocal(e.a->name);
            if (!found) {
                bool defaultFieldLeak = false;
                if (currentFunction_ &&
                    currentFunction_->methodKind == MethodKind::SynthesizedDefault &&
                    !currentFunction_->ownerIsEnum && currentFunction_->ownerId >= 0 &&
                    static_cast<std::size_t>(currentFunction_->ownerId) < program_.structs.size()) {
                    const StructDef& owner =
                        *program_.structs[static_cast<std::size_t>(currentFunction_->ownerId)];
                    for (const auto& field : owner.fields) {
                        if (field.name == e.a->name) {
                            defaultFieldLeak = true;
                            break;
                        }
                    }
                }
                if (defaultFieldLeak) {
                    reportError(e.a->loc, "E0403",
                                "field access on 'this' is not allowed in a default interface method");
                } else {
                    bool constantDiagnosed = false;
                    if (constEval_ && currentFunction_ && !hasLocalNonConstantSymbol(e.a->name)) {
                        const ConstLookup found = constEval_->lookup(
                            e.a->name, currentFunction_->namespaceName, currentFunction_->usings);
                        if (found.status == ConstLookup::Status::Found) {
                            reportError(e.a->loc, "E0467",
                                        "cannot assign to constant '" + e.a->name + "'");
                            constantDiagnosed = true;
                        } else if (found.status == ConstLookup::Status::Private ||
                                   found.status == ConstLookup::Status::UnknownQualified) {
                            reportError(e.a->loc, "E0465",
                                        "constant '" + e.a->name + "' is not accessible");
                            constantDiagnosed = true;
                        } else if (found.status == ConstLookup::Status::Ambiguous) {
                            reportError(e.a->loc, "E0332", "ambiguous constant '" + e.a->name + "'");
                            constantDiagnosed = true;
                        }
                    }
                    if (!constantDiagnosed) {
                        reportError(e.a->loc, "E0321", "use of undeclared identifier '" + e.a->name + "'");
                    }
                }
                if (e.b) checkExpr(*e.b, Type::Error);
                actual = Type::Error;
                break;
            }
            if (found->kind == LocalKind::Capture) {
                reportError(e.a->loc, "E0712",
                            "cannot mutate captured variable '" + e.a->name + "'");
                if (e.b) checkExpr(*e.b, Type::Error);
                actual = Type::Error;
                break;
            }
            if (found->kind == LocalKind::Const) {
                reportError(e.a->loc, "E0467", "cannot assign to constant '" + e.a->name + "'");
                if (e.b) checkExpr(*e.b, Type::Error);
                actual = Type::Error;
                break;
            }
            const LocalInfo info = *found;
            e.a->symbol = info.slot;
            e.a->type = info.type;
            e.a->indirect = info.mode != Mode::Value && info.type != Type::Buffer;
            if (info.kind == LocalKind::View) {
                reportError(e.loc, "E0602", "cannot reassign view '" + e.a->name + "'");
                if (e.b) checkExpr(*e.b, Type::Error);
                actual = info.type;
                break;
            }
            if (info.type.kind == Type::Kind::Delegate && info.mode == Mode::In &&
                info.kind == LocalKind::BorrowedParam) {
                reportError(e.a->loc, "E0713",
                            "'in delegate' parameter '" + e.a->name + "' cannot be reassigned");
            }
            if (program_.isMove(info.type) && e.a->name == "this") {
                reportError(e.loc, "E0702", "cannot replace a Move receiver");
            } else if (program_.isMove(info.type) && info.mode != Mode::Value) {
                reportError(e.loc, "E0602", "cannot reassign borrowed owner '" + e.a->name + "'");
            } else if (!info.isMutable) {
                if (e.a->name == "this" && currentFunction_ && currentFunction_->isMethod) {
                    reportError(e.loc, "E0407", "cannot assign to the receiver in read-only method '" +
                                                    currentFunction_->name + "'");
                } else {
                    reportError(e.loc, "E0320", "cannot assign to immutable variable '" + e.a->name +
                                                    "'; declare it 'mut'");
                }
            }
            if (e.op != TokenKind::Eq) {
                Type compoundActual = Type::Error;
                if (tryUserCompoundAssign(e, info.type, false, compoundActual)) {
                    actual = compoundActual;
                    break;
                }
            }
            const bool integerOnly = e.op == TokenKind::PercentEq || e.op == TokenKind::AmpEq ||
                                     e.op == TokenKind::PipeEq || e.op == TokenKind::CaretEq ||
                                     e.op == TokenKind::LtLtEq || e.op == TokenKind::GtGtEq;
            if (e.op != TokenKind::Eq && info.type != Type::Error &&
                (!isNumeric(info.type) || (integerOnly && isFloat(info.type)))) {
                reportError(e.loc, "E0323",
                            integerOnly ? std::string("'") + opSpelling(e.op) + "' requires an integer variable"
                                        : "compound assignment requires a numeric variable");
            }
            const bool savedRecursiveCapture = allowRecursiveDelegateCapture_;
            if (info.type.kind == Type::Kind::Delegate && info.isMutable &&
                e.op == TokenKind::Eq) {
                allowRecursiveDelegateCapture_ = true;
            }
            if (e.b && program_.isMove(info.type) && info.mode == Mode::Value &&
                info.isMutable && e.op == TokenKind::Eq) {
                if (e.b->kind == Expr::Kind::Var && e.b->name == e.a->name) {
                    reportError(e.loc, "E0610", "cannot assign owner '" + e.a->name + "' to itself");
                } else if (directView(*e.b)) {
                    reportError(e.b->loc, "E0604",
                                "view '" + e.b->name + "' cannot escape into an owned value");
                    checkExpr(*e.b, Type::Error);
                } else {
                    checkValue(*e.b, info.type);
                }
            } else if (e.b) {
                if (directView(*e.b)) {
                    reportError(e.b->loc, "E0604",
                                "view '" + e.b->name + "' cannot escape into an owned value");
                    checkExpr(*e.b, Type::Error);
                } else {
                    checkExpr(*e.b, info.type);
                }
            }
            allowRecursiveDelegateCapture_ = savedRecursiveCapture;
            if (info.type.kind == Type::Kind::Delegate && e.b) {
                if (e.b->delegateInParam) {
                    reportError(e.b->loc, "E0713",
                                "'in delegate' parameter cannot be copied into a local variable");
                }
                if (LocalInfo* target = findLocalMutable(e.a->name)) {
                    target->frameEnv = e.b->type.kind == Type::Kind::Delegate &&
                                       e.b->delegateFrameEnv;
                }
                e.delegateFrameEnv = e.b->type.kind == Type::Kind::Delegate &&
                                     e.b->delegateFrameEnv;
            }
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
                reportError(e.loc, "E0375", "conditional expressions cannot produce a buffer");
                actual = Type::Error;
            } else if (program_.isMove(t)) {
                reportError(e.loc, "E0703", "conditional expressions require Copy values");
                actual = Type::Error;
            } else if (t == Type::Void) {
                reportError(e.loc, "E0314", "conditional expression branches must produce a value");
                actual = Type::Error;
            } else {
                actual = t;
                if (t.kind == Type::Kind::Delegate) {
                    e.delegateFrameEnv = (e.b && e.b->delegateFrameEnv) ||
                                         (e.c && e.c->delegateFrameEnv);
                    e.delegateInParam = (e.b && e.b->delegateInParam) ||
                                        (e.c && e.c->delegateInParam);
                }
            }
            break;
        }
    }
    return finishType(e, actual, expected, e.loc);
}

void Sema::joinPatternOrigins(BoundProvenance& into, const BoundProvenance& other) const {
    if (into.hasOrigin && other.hasOrigin) {
        into.interfaces = expandBoundClosure(into);
        const auto bounds = expandBoundClosure(other);
        std::erase_if(into.interfaces, [&](int id) {
            return std::find(bounds.begin(), bounds.end(), id) == bounds.end();
        });
    } else if (other.hasOrigin) {
        into.hasOrigin = true;
        into.interfaces = other.interfaces;
    }
    if (other.typeArgs.size() > into.typeArgs.size()) into.typeArgs.resize(other.typeArgs.size());
    for (std::size_t i = 0; i < other.typeArgs.size(); ++i) {
        joinPatternOrigins(into.typeArgs[i], other.typeArgs[i]);
    }
}

void Sema::checkPattern(Pattern& pattern, const Type& expected, const BoundProvenance& provenance,
                        PatternNames& names) {
    pattern.resolvedType = expected;
    mergeProvenance(pattern.provenance, provenance);
    if (pattern.malformed) return;
    const auto& ns = currentFunction_->namespaceName;
    const auto& usings = currentFunction_->usings;
    const auto addName = [&](const std::string& name) {
        if (!names.insert(name).second) {
            reportError(pattern.loc, "E0430", "duplicate binding '" + name + "' in match pattern");
            return false;
        }
        return true;
    };
    if (pattern.kind == Pattern::Kind::Or) {
        PatternNames first;
        for (const auto& alt : pattern.alternatives) {
            PatternNames bound;
            checkPattern(*alt, expected, pattern.provenance, bound);
            if (alt == pattern.alternatives.front()) {
                first = std::move(bound);
            } else if (first != bound) {
                reportError(alt->loc, "E0441", "match alternatives must bind the same names");
            }
        }
        for (const auto& name : first) addName(name);
        return;
    }
    if (pattern.kind == Pattern::Kind::Literal) {
        if (expected.isEnum() || expected.kind == Type::Kind::Struct) {
            reportError(pattern.loc, "E0440", "literal pattern cannot match type '" + typeName(expected) + "'");
            return;
        }
        if (pattern.literalIsBool) {
            if (expected != Type::Bool) {
                reportError(pattern.loc, "E0310", "expected '" + typeName(expected) + "', got bool literal pattern");
                return;
            }
            pattern.literalBits = pattern.literalValue ? 1 : 0;
            return;
        }
        if (pattern.literalIsString) {
            if (expected != Type::Str) {
                reportError(pattern.loc, "E0310", "expected '" + typeName(expected) +
                                                     "', got string literal pattern");
            }
            return;
        }
        if (!isInteger(expected)) {
            reportError(pattern.loc, "E0310",
                        pattern.literalIsRange
                            ? "integer range pattern cannot match type '" + typeName(expected) + "'"
                            : "integer literal pattern cannot match type '" + typeName(expected) + "'");
            return;
        }
        const bool wide = is64Bit(expected);
        const auto resolveBound = [&](std::uint64_t value, bool negated, bool overflow,
                                      bool isEnd, std::uint64_t& bitsOut) {
            if (overflow) {
                reportError(pattern.loc, "E0302", "integer literal does not fit in 64 bits");
                return false;
            }
            if (isSigned(expected)) {
                const std::uint64_t limit = negated
                    ? (wide ? 0x8000000000000000ULL : 0x80000000ULL)
                    : (wide ? 0x7FFFFFFFFFFFFFFFULL : 0x7FFFFFFFULL);
                if (value > limit) {
                    reportError(pattern.loc, "E0302",
                                std::string(isEnd ? "range end" : "range start") +
                                    " literal out of range for '" + typeName(expected) + "'");
                    return false;
                }
                std::uint64_t bits = negated ? (std::uint64_t{0} - value) : value;
                if (!wide) bits &= 0xFFFFFFFFULL;
                bitsOut = bits;
                return true;
            }
            if (negated) {
                reportError(pattern.loc, "E0310",
                            "negative literal pattern cannot match unsigned type '" + typeName(expected) + "'");
                return false;
            }
            if (wide ? value > 0xFFFFFFFFFFFFFFFFULL : value > 0xFFFFFFFFULL) {
                reportError(pattern.loc, "E0302",
                            std::string(isEnd ? "range end" : "range start") +
                                " literal out of range for '" + typeName(expected) + "'");
                return false;
            }
            bitsOut = value;
            return true;
        };
        const auto resolveEndpointConstant = [&](const std::string& path, std::uint64_t& bitsOut) {
            if (path.find('.') == std::string::npos) {
                const auto locals = visibleLocalConstants();
                const auto lit = locals.find(path);
                if (lit != locals.end()) {
                    if (lit->second.type != expected) {
                        reportError(pattern.loc, "E0310",
                                    "range endpoint constant '" + path + "' has type '" +
                                        typeName(lit->second.type) + "', expected '" +
                                        typeName(expected) + "'");
                        return false;
                    }
                    bitsOut = lit->second.bits;
                    return true;
                }
            }
            const ConstLookup found = constEval_ ? constEval_->lookup(path, ns, usings)
                                                 : ConstLookup{};
            if (found.status == ConstLookup::Status::Found && found.index >= 0) {
                const ConstValue& cv = constEval_->value(found.index);
                if (cv.type == Type::Error) return false;
                if (cv.type != expected) {
                    reportError(pattern.loc, "E0310",
                                "range endpoint constant '" + path + "' has type '" +
                                    typeName(cv.type) + "', expected '" + typeName(expected) + "'");
                    return false;
                }
                bitsOut = cv.bits;
                return true;
            }
            if (found.status == ConstLookup::Status::Private ||
                found.status == ConstLookup::Status::UnknownQualified) {
                reportError(pattern.loc, "E0465", "constant '" + path + "' is not accessible");
            } else if (found.status == ConstLookup::Status::Ambiguous) {
                reportError(pattern.loc, "E0332", "ambiguous constant '" + path + "'");
            } else {
                reportError(pattern.loc, "E0465",
                            "unknown constant '" + path + "' in range pattern endpoint");
            }
            return false;
        };
        if (!pattern.literalIsRange) {
            if (!resolveBound(pattern.literalValue, pattern.literalNegated,
                              pattern.literalOverflow, false, pattern.literalBits)) {
                return;
            }
            return;
        }
        if (!pattern.rangeOpenStart) {
            if (!pattern.rangeStartPath.empty()) {
                if (!resolveEndpointConstant(pattern.rangeStartPath, pattern.literalBits)) return;
            } else if (!resolveBound(pattern.literalValue, pattern.literalNegated,
                                     pattern.literalOverflow, false, pattern.literalBits)) {
                return;
            }
        } else {
            pattern.literalBits = 0;
        }
        if (!pattern.rangeOpenEnd) {
            if (!pattern.rangeEndPath.empty()) {
                if (!resolveEndpointConstant(pattern.rangeEndPath, pattern.rangeEndBits)) return;
            } else if (!resolveBound(pattern.rangeEndValue, pattern.rangeEndNegated,
                                     pattern.rangeEndOverflow, true, pattern.rangeEndBits)) {
                return;
            }
        } else {
            pattern.rangeEndBits = 0;
        }
        if (pattern.rangeOpenStart || pattern.rangeOpenEnd) return;
        const auto orderKey = [&](std::uint64_t bits) -> std::uint64_t {
            if (!isSigned(expected)) return bits & (wide ? ~std::uint64_t{0} : 0xFFFFFFFFULL);
            if (wide) return bits ^ 0x8000000000000000ULL;
            return (bits & 0xFFFFFFFFULL) ^ 0x80000000ULL;
        };
        const std::uint64_t startKey = orderKey(pattern.literalBits);
        const std::uint64_t endKey = orderKey(pattern.rangeEndBits);
        if (pattern.rangeInclusive ? startKey > endKey : startKey >= endKey) {
            reportError(pattern.loc, "E0440", "range pattern is empty");
        }
        return;
    }
    if (pattern.kind == Pattern::Kind::Binding || pattern.kind == Pattern::Kind::Wildcard) {
        if (pattern.hasTypeAscription) {
            pattern.ascriptionType = resolveType(pattern.ascriptionType, ns, usings, pattern.ascriptionLoc);
            if (pattern.ascriptionType != expected || !isValidTypeArgument(pattern.ascriptionType)) {
                reportError(pattern.ascriptionLoc, "E0443", "pattern type must exactly match '" +
                                                               typeName(expected) + "'");
            }
        }
        if (pattern.kind == Pattern::Kind::Wildcard) return;
        const bool unique = addName(pattern.name);
        auto [it, inserted] = scopes_.back().try_emplace(pattern.name);
        LocalInfo& info = it->second;
        if (inserted) {
            info.type = expected;
            info.isMutable = pattern.isMutable;
            info.slot = allocateLocalSlots(valueSlots(expected), pattern.loc);
            info.kind = LocalKind::Binding;
            ownerPlaces_[info.slot] = {expected, pattern.isMutable, LocalKind::Binding, Mode::Value};
        } else if (unique) {
            if (info.type != expected) {
                reportError(pattern.loc, "E0441", "match alternatives bind '" + pattern.name +
                                                     "' with different types");
            } else if (info.isMutable != pattern.isMutable) {
                reportError(pattern.loc, "E0441", "match alternatives bind '" + pattern.name +
                                                     "' with different mutability");
            }
        }
        joinPatternOrigins(info.provenance, pattern.provenance);
        pattern.bindingSlot = info.slot;
        return;
    }
    for (auto& arg : pattern.typeArgs) arg = resolveType(arg, ns, usings, pattern.loc);
    if (pattern.kind == Pattern::Kind::Struct) {
        Type target = Type::structType(-1, pattern.path);
        target.typeArgs = pattern.hasExplicitTypeArgs ? pattern.typeArgs : expected.typeArgs;
        target.hasExplicitTypeArgs = pattern.hasExplicitTypeArgs;
        target = resolveType(target, ns, usings, pattern.loc);
        if (target.kind != Type::Kind::Struct) {
            reportError(pattern.loc, "E0442", "pattern target '" + pattern.path + "' is not a struct");
            return;
        }
        if (target != expected) {
            reportError(pattern.loc, "E0310", "expected '" + typeName(expected) +
                                                 "', got struct pattern '" + typeName(target) + "'");
            return;
        }
        pattern.structId = target.structId;
        const StructDef& def = *program_.structs[static_cast<std::size_t>(target.structId)];
        const StructDef* tmpl = def.templateOrigin < 0 ? nullptr :
            program_.structTemplates[static_cast<std::size_t>(def.templateOrigin)].get();
        ProvenanceContext context;
        if (tmpl) context = templateProvenanceContext(tmpl->typeParams, &pattern.provenance);
        PatternNames seen;
        for (auto& field : pattern.fields) {
            const auto found = std::find_if(def.fields.begin(), def.fields.end(),
                                            [&](const auto& f) { return f.name == field.name; });
            if (found == def.fields.end() || (!found->isPublic && ns != def.namespaceName) ||
                !seen.insert(field.name).second) {
                reportError(field.loc, "E0442", "unknown, private or duplicate field '" + field.name +
                                                   "' in pattern for '" + pattern.path + "'");
                continue;
            }
            const auto index = static_cast<std::size_t>(found - def.fields.begin());
            field.fieldIndex = static_cast<int>(index);
            BoundProvenance origin = found->provenance;
            if (tmpl) mergeProvenance(origin, provenanceForTemplateType(tmpl->fields[index].type, context));
            checkPattern(*field.pattern, found->type, origin, names);
        }
        return;
    }
    if (!expected.isEnum() && (isInteger(expected) || expected == Type::Bool || expected == Type::Str)) {
        // Scalar patterns reach Path only for dotted/qualified names; resolve constants
        // first, but keep enum-variant shaped paths on the enum diagnostic path.
        const ConstLookup found = constEval_ ? constEval_->lookup(pattern.path, ns, usings)
                                             : ConstLookup{};
        if (found.status == ConstLookup::Status::Found) {
            if (pattern.hasBindingList || !pattern.subpatterns.empty() || pattern.hasExplicitTypeArgs) {
                reportError(pattern.loc, "E0440", "invalid scalar constant pattern '" + pattern.path + "'");
                return;
            }
            const ConstValue& value = constEval_->value(found.index);
            if (value.type == Type::Error) { pattern.malformed = true; return; }
            if (value.type != expected) {
                reportError(pattern.loc, "E0310", "constant pattern '" + pattern.path + "' has type '" +
                                                     typeName(value.type) + "', expected '" +
                                                     typeName(expected) + "'");
                return;
            }
            pattern.kind = Pattern::Kind::Literal;
            if (expected == Type::Str) {
                pattern.literalIsString = true;
                pattern.literalText = value.text;
                pattern.literalBits = 0;
            } else {
                pattern.literalBits = value.bits;
            }
            return;
        }
        const EnumValueLookup asEnum = lookupEnumPath(pattern.path, ns, usings);
        const bool enumShaped = asEnum.status == EnumValueLookup::Status::Found ||
                                asEnum.status == EnumValueLookup::Status::TemplateFound ||
                                asEnum.status == EnumValueLookup::Status::Private ||
                                asEnum.status == EnumValueLookup::Status::Ambiguous ||
                                asEnum.status == EnumValueLookup::Status::UnknownVariant ||
                                asEnum.status == EnumValueLookup::Status::TemplateUnknownVariant ||
                                asEnum.status == EnumValueLookup::Status::EnumType;
        if (!enumShaped) {
            if (found.status == ConstLookup::Status::Private) {
                reportError(pattern.loc, "E0465", "constant '" + pattern.path + "' is private");
            } else if (found.status == ConstLookup::Status::Ambiguous) {
                reportError(pattern.loc, "E0332", "ambiguous constant '" + pattern.path + "'");
            } else {
                reportError(pattern.loc, "E0465", "unknown constant '" + pattern.path + "' in match pattern");
            }
            return;
        }
    }
    const auto value = lookupEnumPath(pattern.path, ns, usings);
    using Status = EnumValueLookup::Status;
    if (value.status == Status::Private) {
        reportError(pattern.loc, "E0413", "enum '" + value.enumName + "' is private");
        return;
    }
    if (value.status == Status::Ambiguous) {
        reportError(pattern.loc, "E0332", "ambiguous enum type '" + value.enumName + "'");
        return;
    }
    if (value.status == Status::UnknownVariant || value.status == Status::TemplateUnknownVariant) {
        reportError(pattern.loc, "E0412", "enum '" + value.enumName + "' has no variant '" +
                                             value.variantName + "'");
    }
    if (!expected.isEnum() || !isValidTypeArgument(expected)) {
        reportError(pattern.loc, "E0310", "expected '" + typeName(expected) +
                                             "', got enum pattern '" + pattern.path + "'");
        return;
    }
    const EnumDef* def = program_.enums[static_cast<std::size_t>(expected.enumId)].get();
    const bool sameEnum = value.status == Status::Found && value.enumId == expected.enumId;
    const bool sameTemplate = value.status == Status::TemplateFound && value.templateId == def->templateOrigin;
    if (!sameEnum && !sameTemplate) {
        reportError(pattern.loc, "E0421", "match pattern is not a variant of '" + typeName(expected) + "'");
        return;
    }
    if (pattern.hasExplicitTypeArgs && (def->templateOrigin < 0 || pattern.typeArgs != def->typeArgs)) {
        reportError(pattern.loc, "E0310", "pattern type arguments do not match '" + typeName(expected) + "'");
    }
    const auto index = static_cast<std::size_t>(value.variant);
    const EnumVariant& variant = def->variants[index];
    pattern.enumId = expected.enumId;
    pattern.variant = value.variant;
    pattern.discriminant = variant.value;
    if (variant.payloadTypes.empty() && pattern.hasBindingList) {
        reportError(pattern.loc, "E0429", "unit variant '" + pattern.path + "' cannot have binding patterns");
    } else if (pattern.subpatterns.size() != variant.payloadTypes.size()) {
        reportError(pattern.loc, "E0429", "variant '" + pattern.path + "' expects " +
                                             std::to_string(variant.payloadTypes.size()) +
                                             " binding(s), got " + std::to_string(pattern.subpatterns.size()));
    }
    const EnumDef* tmpl = def->templateOrigin < 0 ? nullptr :
        program_.enumTemplates[static_cast<std::size_t>(def->templateOrigin)].get();
    ProvenanceContext context;
    if (tmpl) context = templateProvenanceContext(tmpl->typeParams, &pattern.provenance);
    for (std::size_t i = 0; i < pattern.subpatterns.size() && i < variant.payloadTypes.size(); ++i) {
        Pattern& child = *pattern.subpatterns[i];
        BoundProvenance origin;
        if (i < variant.payloadProvenance.size()) origin = variant.payloadProvenance[i];
        if (tmpl) mergeProvenance(origin, provenanceForTemplateType(tmpl->variants[index].payloadTypes[i], context));
        checkPattern(child, variant.payloadTypes[i], origin, names);
        if (i < pattern.bindings.size()) {
            PatternBinding& binding = pattern.bindings[i];
            binding.type = child.resolvedType;
            binding.slot = child.bindingSlot;
            binding.isMutable = child.isMutable;
            binding.provenance = child.provenance;
            binding.ascriptionType = child.ascriptionType;
        }
    }
}

template <typename Arm, typename CheckBody>
bool Sema::checkMatchArms(Expr* scrutinee, SourceLoc loc, std::vector<Arm>& arms, CheckBody checkBody) {
    const bool defaultThis = currentFunction_->methodKind == MethodKind::SynthesizedDefault &&
                             scrutinee && exprRootedAtThis(scrutinee);
    const bool savedAllowThis = allowSyntheticThisValue_;
    if (defaultThis && scrutinee->kind == Expr::Kind::Var && scrutinee->name == "this") {
        allowSyntheticThisValue_ = true;
    }
    const Type type = scrutinee ? checkExpr(*scrutinee, Type::Error) : Type::Error;
    allowSyntheticThisValue_ = savedAllowThis;
    const bool scalarMatch = isInteger(type) || type == Type::Bool || type == Type::Str;
    const bool valid = !defaultThis && (type.isEnum() || type.kind == Type::Kind::Struct || scalarMatch) &&
                       isValidTypeArgument(type);
    if (defaultThis) {
        reportError(scrutinee->loc, "E0403", "match on 'this' is not allowed in a default interface method");
    } else if (type.isAggregate() && program_.isMove(type)) {
        reportError(scrutinee->loc, "E0703", "matching requires a Copy value");
    } else if (!valid && type != Type::Error) {
        reportError(scrutinee->loc, "E0420",
                    "match scrutinee must be an enum, struct, integer, bool, or str type");
    }
    const EnumDef* def = valid && type.isEnum() ? program_.enums[static_cast<std::size_t>(type.enumId)].get()
                                                : nullptr;
    std::vector<char> covered(def ? def->variants.size() : 1, 0);
    const std::uint64_t literalMask = is64Bit(type) ? ~std::uint64_t{0} : 0xFFFFFFFFULL;
    std::unordered_set<std::uint64_t> seenLiterals;
    std::unordered_set<std::string> seenStrings;
    struct NumericRange { std::uint64_t lo; std::uint64_t hi; };
    std::vector<NumericRange> seenRanges;
    bool seenTrue = false;
    bool seenFalse = false;
    bool seenElse = false;
    bool catchAll = false;
    // Type-aware totality check. It recognizes semantically irrefutable
    // patterns such as bool `true | false`, finite enum Or-coverage with
    // total payloads, and fully-total struct patterns, so the matrix does
    // not branch over independently covered products.
    std::function<bool(const Pattern*, const Type&, int)> patternTotal;
    std::function<void(const Pattern*, bool&, bool&, int)> markBoolCoverage;
    std::function<void(const Pattern*, const Type&, std::vector<char>&, int)> markEnumCoverage;
    markBoolCoverage = [&](const Pattern* pattern, bool& seenTrue, bool& seenFalse, int depth) {
        if (!pattern || depth > 256) return;
        if (pattern->kind == Pattern::Kind::Binding || pattern->kind == Pattern::Kind::Wildcard) {
            seenTrue = seenFalse = true;
            return;
        }
        if (pattern->kind == Pattern::Kind::Or) {
            for (const auto& alt : pattern->alternatives) {
                markBoolCoverage(alt.get(), seenTrue, seenFalse, depth + 1);
            }
            return;
        }
        if (pattern->kind == Pattern::Kind::Literal && !pattern->literalIsString &&
            !pattern->literalIsRange) {
            if (pattern->literalBits & 1ULL) seenTrue = true;
            else seenFalse = true;
        }
    };
    markEnumCoverage = [&](const Pattern* pattern, const Type& enumType,
                           std::vector<char>& covered, int depth) {
        if (!pattern || depth > 256 || enumType.enumId < 0 ||
            static_cast<std::size_t>(enumType.enumId) >= program_.enums.size()) {
            return;
        }
        if (pattern->kind == Pattern::Kind::Binding || pattern->kind == Pattern::Kind::Wildcard) {
            std::fill(covered.begin(), covered.end(), 1);
            return;
        }
        if (pattern->kind == Pattern::Kind::Or) {
            for (const auto& alt : pattern->alternatives) {
                markEnumCoverage(alt.get(), enumType, covered, depth + 1);
            }
            return;
        }
        if (pattern->kind != Pattern::Kind::Path || pattern->enumId != enumType.enumId ||
            pattern->variant < 0) {
            return;
        }
        const EnumDef& def = *program_.enums[static_cast<std::size_t>(enumType.enumId)];
        if (static_cast<std::size_t>(pattern->variant) >= def.variants.size() ||
            static_cast<std::size_t>(pattern->variant) >= covered.size()) {
            return;
        }
        const auto& payloadTypes = def.variants[static_cast<std::size_t>(pattern->variant)].payloadTypes;
        if (pattern->subpatterns.size() != payloadTypes.size()) return;
        for (std::size_t i = 0; i < payloadTypes.size(); ++i) {
            if (!patternTotal(pattern->subpatterns[i].get(), payloadTypes[i], depth + 1)) return;
        }
        covered[static_cast<std::size_t>(pattern->variant)] = 1;
    };
    const auto scalarOrderKey = [](const Type& scalarType, std::uint64_t bits) -> std::uint64_t {
        const bool wide = is64Bit(scalarType);
        if (!isSigned(scalarType)) return bits & (wide ? ~std::uint64_t{0} : 0xFFFFFFFFULL);
        if (wide) return bits ^ 0x8000000000000000ULL;
        return (bits & 0xFFFFFFFFULL) ^ 0x80000000ULL;
    };
    enum class ScalarIntervalKind { Valid, Empty, Unsupported };
    const auto scalarIntervalFor = [&](const Pattern* pattern, const Type& scalarType,
                                       std::uint64_t& lo, std::uint64_t& hi)
        -> ScalarIntervalKind {
        if (!pattern || !isInteger(scalarType) || pattern->kind != Pattern::Kind::Literal ||
            pattern->literalIsString || pattern->literalIsBool || pattern->literalOverflow) {
            return ScalarIntervalKind::Unsupported;
        }
        if (!isSigned(scalarType) &&
            (pattern->literalNegated ||
             (pattern->literalIsRange && pattern->rangeEndNegated))) {
            return ScalarIntervalKind::Unsupported;
        }
        if (pattern->literalIsRange && pattern->rangeEndOverflow) {
            return ScalarIntervalKind::Unsupported;
        }
        const std::uint64_t mask = is64Bit(scalarType) ? ~std::uint64_t{0} : 0xFFFFFFFFULL;
        const std::uint64_t domainMax = mask;
        lo = pattern->literalIsRange && pattern->rangeOpenStart
                 ? 0
                 : scalarOrderKey(scalarType, pattern->literalBits & mask);
        if (!pattern->literalIsRange) {
            hi = lo;
            return ScalarIntervalKind::Valid;
        }
        if (pattern->rangeOpenEnd) {
            hi = domainMax;
        } else {
            const std::uint64_t endKey =
                scalarOrderKey(scalarType, pattern->rangeEndBits & mask);
            if (!pattern->rangeInclusive) {
                if (endKey == 0) {
                    // An open-start exclusive range ending at the domain minimum
                    // (`..0` for unsigned, `..MIN` for signed) is valid but
                    // matches no values. Closed empty ranges already report E0440.
                    if (pattern->rangeOpenStart) return ScalarIntervalKind::Empty;
                    return ScalarIntervalKind::Unsupported;
                }
                hi = endKey - 1;
            } else {
                hi = endKey;
            }
        }
        if (lo > hi) return ScalarIntervalKind::Unsupported;
        return ScalarIntervalKind::Valid;
    };
    const auto scalarIntervalsCoverDomain =
        [](const Type& scalarType,
           const std::vector<std::pair<std::uint64_t, std::uint64_t>>& intervals) -> bool {
        if (!isInteger(scalarType) || intervals.empty()) return false;
        std::vector<std::pair<std::uint64_t, std::uint64_t>> sorted = intervals;
        std::sort(sorted.begin(), sorted.end());
        const std::uint64_t domainMax = is64Bit(scalarType) ? ~std::uint64_t{0} : 0xFFFFFFFFULL;
        std::uint64_t next = 0;
        for (const auto& interval : sorted) {
            if (interval.second < next) continue;
            if (interval.first > next) return false;
            if (interval.second == domainMax) return true;
            next = interval.second + 1;
        }
        return false;
    };
    const auto rangeUnionCovers =
        [](const std::vector<NumericRange>& ranges, std::uint64_t lo,
           std::uint64_t hi) -> bool {
        if (lo > hi) return false;
        std::vector<NumericRange> sorted = ranges;
        std::sort(sorted.begin(), sorted.end(),
                  [](const NumericRange& a, const NumericRange& b) {
                      return a.lo < b.lo || (a.lo == b.lo && a.hi < b.hi);
                  });
        std::uint64_t next = lo;
        for (const auto& range : sorted) {
            if (range.hi < next) continue;
            if (range.lo > next) return false;
            if (range.hi >= hi) return true;
            next = range.hi + 1;
        }
        return false;
    };
    std::function<bool(const Pattern*, const Type&,
                       std::vector<std::pair<std::uint64_t, std::uint64_t>>&, int)>
        collectScalarIntervals;
    collectScalarIntervals = [&](const Pattern* pattern, const Type& scalarType,
                                 std::vector<std::pair<std::uint64_t, std::uint64_t>>& intervals,
                                 int depth) -> bool {
        if (!pattern || depth > 256 || !isInteger(scalarType)) return false;
        if (pattern->kind == Pattern::Kind::Binding || pattern->kind == Pattern::Kind::Wildcard) {
            const std::uint64_t domainMax =
                is64Bit(scalarType) ? ~std::uint64_t{0} : 0xFFFFFFFFULL;
            intervals.emplace_back(0, domainMax);
            return true;
        }
        if (pattern->kind == Pattern::Kind::Or) {
            if (pattern->alternatives.empty()) return false;
            for (const auto& alt : pattern->alternatives) {
                if (!collectScalarIntervals(alt.get(), scalarType, intervals, depth + 1)) {
                    return false;
                }
            }
            return true;
        }
        std::uint64_t lo = 0;
        std::uint64_t hi = 0;
        const ScalarIntervalKind kind = scalarIntervalFor(pattern, scalarType, lo, hi);
        if (kind == ScalarIntervalKind::Unsupported) return false;
        if (kind == ScalarIntervalKind::Valid) intervals.emplace_back(lo, hi);
        return true;
    };
    patternTotal = [&](const Pattern* pattern, const Type& expected, int depth) -> bool {
        if (!pattern) return depth <= 256;
        if (depth > 256) return false;
        if (pattern->kind == Pattern::Kind::Binding || pattern->kind == Pattern::Kind::Wildcard) {
            return true;
        }
        if (expected == Type::Bool) {
            bool seenTrue = false;
            bool seenFalse = false;
            markBoolCoverage(pattern, seenTrue, seenFalse, depth + 1);
            return seenTrue && seenFalse;
        }
        if ((expected.kind == Type::Kind::Enum || expected.kind == Type::Kind::PayloadEnum) &&
            expected.enumId >= 0) {
            const EnumDef& def = *program_.enums[static_cast<std::size_t>(expected.enumId)];
            std::vector<char> covered(def.variants.size(), 0);
            markEnumCoverage(pattern, expected, covered, depth + 1);
            return std::all_of(covered.begin(), covered.end(), [](char c) { return c; });
        }
        if (expected.kind == Type::Kind::Struct && expected.structId >= 0 &&
            static_cast<std::size_t>(expected.structId) < program_.structs.size()) {
            if (pattern->kind != Pattern::Kind::Struct || pattern->structId != expected.structId) {
                return false;
            }
            const StructDef& def = *program_.structs[static_cast<std::size_t>(expected.structId)];
            for (std::size_t i = 0; i < def.fields.size(); ++i) {
                const Pattern* fieldPattern = nullptr;
                for (const auto& field : pattern->fields) {
                    if (field.fieldIndex == static_cast<int>(i)) {
                        fieldPattern = field.pattern.get();
                        break;
                    }
                }
                if (!patternTotal(fieldPattern, def.fields[i].type, depth + 1)) return false;
            }
            return true;
        }
        if (isInteger(expected)) {
            std::vector<std::pair<std::uint64_t, std::uint64_t>> intervals;
            if (!collectScalarIntervals(pattern, expected, intervals, depth + 1)) return false;
            return scalarIntervalsCoverDomain(expected, intervals);
        }
        if (pattern->kind == Pattern::Kind::Or) {
            for (const auto& alt : pattern->alternatives) {
                if (patternTotal(alt.get(), expected, depth + 1)) return true;
            }
        }
        return false;
    };

    using PatternOverride = std::pair<const Pattern*, const Pattern*>;
    const std::vector<PatternOverride> noPatternOverrides;
    std::vector<const Pattern*> priorRows;
    const auto isPatternUsefulWithOverrides =
        [&](const std::vector<const Pattern*>& prior, const Pattern& queryPattern,
            const Type& matchedType,
            const std::vector<PatternOverride>& overrides) -> bool {
        if (matchedType == Type::Error) return true;
        if (prior.size() > 4096) return true;
        std::size_t work = 0;
        constexpr std::size_t kUsefulWorkLimit = 200000;
        const auto isWild = [](const Pattern* pattern) {
            return pattern == nullptr || pattern->kind == Pattern::Kind::Binding ||
                   pattern->kind == Pattern::Kind::Wildcard;
        };
        std::function<bool(const std::vector<Type>&, const std::vector<std::vector<const Pattern*>>&,
                           const std::vector<const Pattern*>&, const std::vector<PatternOverride>&,
                           int)> useful;
        useful = [&](const std::vector<Type>& columns,
                     const std::vector<std::vector<const Pattern*>>& rows,
                     const std::vector<const Pattern*>& query,
                     const std::vector<PatternOverride>& overrides, int depth) -> bool {
            if (columns.empty()) return rows.empty();
            if (depth > 128 || rows.size() > 4096) return true;
            work += rows.size() + query.size() + 1;
            if (work > kUsefulWorkLimit) return true;
            const Type head = columns.front();
            std::vector<const Pattern*> q = query;
            if (!q.empty() && q.front()) {
                for (const auto& overrideEntry : overrides) {
                    if (overrideEntry.first == q.front()) {
                        q.front() = overrideEntry.second;
                        break;
                    }
                }
            }
            if (!q.empty() && q.front() && !isWild(q.front()) && overrides.empty() &&
                !isInteger(head) && patternTotal(q.front(), head, 0)) {
                q.front() = nullptr;
            }
            if (!q.empty() && q.front() && q.front()->kind == Pattern::Kind::Or) {
                for (const auto& alt : q.front()->alternatives) {
                    auto altQuery = q;
                    altQuery.front() = alt.get();
                    if (useful(columns, rows, altQuery, overrides, depth + 1)) return true;
                }
                return false;
            }
            bool hasIntegerQuery = false;
            std::uint64_t integerQueryLo = 0;
            std::uint64_t integerQueryHi = 0;
            if (isInteger(head)) {
                const Pattern* queryHead = q.empty() ? nullptr : q.front();
                if (isWild(queryHead)) {
                    integerQueryHi = is64Bit(head) ? ~std::uint64_t{0} : 0xFFFFFFFFULL;
                } else if (queryHead && queryHead->kind == Pattern::Kind::Literal &&
                           !queryHead->malformed &&
                           !(queryHead->literalIsRange && queryHead->rangeOpenStart &&
                             queryHead->rangeOpenEnd)) {
                    const ScalarIntervalKind kind =
                        scalarIntervalFor(queryHead, head, integerQueryLo, integerQueryHi);
                    if (kind != ScalarIntervalKind::Valid) return true;
                } else {
                    return true;
                }
                hasIntegerQuery = true;
            }
            std::vector<std::vector<const Pattern*>> expanded = rows;
            for (int pass = 0; pass < 64; ++pass) {
                bool any = false;
                std::vector<std::vector<const Pattern*>> next;
                next.reserve(expanded.size());
                for (const auto& row : expanded) {
                    if (row.empty()) continue;
                    work += 1;
                    if (work > kUsefulWorkLimit) return true;
                    const Pattern* pattern = row.front();
                    if (pattern && !isWild(pattern) && patternTotal(pattern, head, 0)) {
                        any = true;
                        auto copy = row;
                        copy.front() = nullptr;
                        next.push_back(std::move(copy));
                    } else if (pattern && pattern->kind == Pattern::Kind::Or) {
                        any = true;
                        for (const auto& alt : pattern->alternatives) {
                            auto copy = row;
                            copy.front() = alt.get();
                            next.push_back(std::move(copy));
                            if (next.size() > 4096) return true;
                        }
                    } else {
                        next.push_back(row);
                    }
                }
                expanded = std::move(next);
                if (!any) break;
                if (pass == 63) return true;
            }
            if (expanded.empty()) return true;
            for (const auto& row : expanded) {
                bool allTotal = row.size() == columns.size();
                if (allTotal) {
                    for (std::size_t i = 0; i < columns.size(); ++i) {
                        if (!patternTotal(row[i], columns[i], 0)) {
                            allTotal = false;
                            break;
                        }
                    }
                }
                if (allTotal) return false;
            }
            std::vector<Type> restColumns(columns.begin() + 1, columns.end());
            std::vector<const Pattern*> qRest(q.begin() + 1, q.end());
            const auto makeRestRow = [](const std::vector<const Pattern*>& prefix,
                                        const std::vector<const Pattern*>& row) {
                std::vector<const Pattern*> out = prefix;
                out.insert(out.end(), row.begin() + 1, row.end());
                return out;
            };
            const Pattern* qFront = q.empty() ? nullptr : q.front();
            if (isInteger(head) && hasIntegerQuery) {
                const std::uint64_t scalarDomainMax =
                    is64Bit(head) ? ~std::uint64_t{0} : 0xFFFFFFFFULL;
                const std::uint64_t queryLo = integerQueryLo;
                const std::uint64_t queryHi = integerQueryHi;
                struct UsefulScalarRow {
                    std::size_t rowIndex = 0;
                    std::uint64_t lo = 0;
                    std::uint64_t hi = 0;
                };
                std::vector<UsefulScalarRow> scalarRows;
                scalarRows.reserve(expanded.size());
                for (std::size_t rowIndex = 0; rowIndex < expanded.size(); ++rowIndex) {
                    const auto& row = expanded[rowIndex];
                    if (row.size() != columns.size()) return true;
                    work += 1;
                    if (work > kUsefulWorkLimit) return true;
                    const Pattern* p = row.front();
                    if (isWild(p)) {
                        scalarRows.push_back({rowIndex, 0, scalarDomainMax});
                        continue;
                    }
                    if (!p || p->kind != Pattern::Kind::Literal || p->malformed ||
                        (p->literalIsRange && p->rangeOpenStart && p->rangeOpenEnd)) {
                        return true;
                    }
                    std::uint64_t lo = 0;
                    std::uint64_t hi = 0;
                    const ScalarIntervalKind kind = scalarIntervalFor(p, head, lo, hi);
                    if (kind == ScalarIntervalKind::Valid) {
                        scalarRows.push_back({rowIndex, lo, hi});
                    } else if (kind == ScalarIntervalKind::Unsupported) {
                        return true;
                    }
                    // Empty open-start ranges match no values and add no coverage.
                }
                std::vector<std::uint64_t> boundaries;
                boundaries.reserve(1 + scalarRows.size() * 2);
                boundaries.push_back(queryLo);
                for (const auto& entry : scalarRows) {
                    if (entry.hi < queryLo || entry.lo > queryHi) continue;
                    boundaries.push_back(std::max(entry.lo, queryLo));
                    const std::uint64_t clippedHi = std::min(entry.hi, queryHi);
                    if (clippedHi < queryHi) boundaries.push_back(clippedHi + 1);
                }
                std::sort(boundaries.begin(), boundaries.end());
                boundaries.erase(std::unique(boundaries.begin(), boundaries.end()),
                                 boundaries.end());
                constexpr std::size_t kScalarCellLimit = 256;
                if (boundaries.size() > kScalarCellLimit) return true;
                work += boundaries.size() + scalarRows.size() + 1;
                if (work > kUsefulWorkLimit) return true;
                for (std::size_t cell = 0; cell < boundaries.size(); ++cell) {
                    const std::uint64_t cellStart = boundaries[cell];
                    const std::uint64_t cellEnd =
                        cell + 1 < boundaries.size() ? boundaries[cell + 1] - 1 : queryHi;
                    if (cellEnd < cellStart) return true;
                    work += scalarRows.size();
                    if (work > kUsefulWorkLimit) return true;
                    std::vector<std::vector<const Pattern*>> spec;
                    for (const auto& entry : scalarRows) {
                        if (entry.lo <= cellStart && cellStart <= entry.hi) {
                            if (entry.hi < cellEnd) return true;
                            const auto& row = expanded[entry.rowIndex];
                            spec.emplace_back(row.begin() + 1, row.end());
                        }
                    }
                    work += spec.size() + 2;
                    if (work > kUsefulWorkLimit) return true;
                    if (useful(restColumns, spec, qRest, overrides, depth + 1)) return true;
                }
                return false;
            }
            if (isWild(qFront)) {
                if (head == Type::Bool) {
                    for (bool value : {false, true}) {
                        std::vector<std::vector<const Pattern*>> spec;
                        for (const auto& row : expanded) {
                            const Pattern* p = row.front();
                            if (isWild(p) ||
                                (p->kind == Pattern::Kind::Literal && !p->literalIsString &&
                                 !p->literalIsRange &&
                                 ((p->literalBits & 1ULL) != 0) == value)) {
                                spec.push_back(std::vector<const Pattern*>(row.begin() + 1, row.end()));
                            }
                        }
                        if (useful(restColumns, spec, qRest, overrides, depth + 1)) return true;
                    }
                    return false;
                }
                if ((head.kind == Type::Kind::Enum || head.kind == Type::Kind::PayloadEnum) &&
                    head.enumId >= 0 &&
                    static_cast<std::size_t>(head.enumId) < program_.enums.size()) {
                    const EnumDef& def = *program_.enums[static_cast<std::size_t>(head.enumId)];
                    for (std::size_t variant = 0; variant < def.variants.size(); ++variant) {
                        const auto& payloadTypes = def.variants[variant].payloadTypes;
                        std::vector<std::vector<const Pattern*>> spec;
                        for (const auto& row : expanded) {
                            const Pattern* p = row.front();
                            if (isWild(p)) {
                                spec.push_back(makeRestRow(
                                    std::vector<const Pattern*>(payloadTypes.size(), nullptr), row));
                                continue;
                            }
                            if (p->kind != Pattern::Kind::Path || p->enumId != head.enumId ||
                                p->variant != static_cast<int>(variant)) {
                                continue;
                            }
                            std::vector<const Pattern*> fields(payloadTypes.size(), nullptr);
                            if (p->subpatterns.size() == payloadTypes.size()) {
                                for (std::size_t i = 0; i < payloadTypes.size(); ++i) {
                                    fields[i] = p->subpatterns[i].get();
                                }
                            }
                            spec.push_back(makeRestRow(fields, row));
                        }
                        std::vector<Type> nextColumns = payloadTypes;
                        nextColumns.insert(nextColumns.end(), restColumns.begin(), restColumns.end());
                        std::vector<const Pattern*> nextQuery(payloadTypes.size(), nullptr);
                        nextQuery.insert(nextQuery.end(), qRest.begin(), qRest.end());
                        if (useful(nextColumns, spec, nextQuery, overrides, depth + 1)) return true;
                    }
                    return false;
                }
                if (head.kind == Type::Kind::Struct && head.structId >= 0 &&
                    static_cast<std::size_t>(head.structId) < program_.structs.size()) {
                    const StructDef& def = *program_.structs[static_cast<std::size_t>(head.structId)];
                    std::vector<Type> fieldTypes;
                    fieldTypes.reserve(def.fields.size());
                    for (const auto& field : def.fields) fieldTypes.push_back(field.type);
                    std::vector<std::vector<const Pattern*>> spec;
                    for (const auto& row : expanded) {
                        const Pattern* p = row.front();
                        if (isWild(p)) {
                            spec.push_back(makeRestRow(
                                std::vector<const Pattern*>(fieldTypes.size(), nullptr), row));
                            continue;
                        }
                        if (p->kind != Pattern::Kind::Struct || p->structId != head.structId) continue;
                        std::vector<const Pattern*> fields(fieldTypes.size(), nullptr);
                        for (const auto& field : p->fields) {
                            if (field.fieldIndex >= 0 && field.pattern &&
                                static_cast<std::size_t>(field.fieldIndex) < fields.size()) {
                                fields[static_cast<std::size_t>(field.fieldIndex)] = field.pattern.get();
                            }
                        }
                        spec.push_back(makeRestRow(fields, row));
                    }
                    std::vector<Type> nextColumns = fieldTypes;
                    nextColumns.insert(nextColumns.end(), restColumns.begin(), restColumns.end());
                    std::vector<const Pattern*> nextQuery(fieldTypes.size(), nullptr);
                    nextQuery.insert(nextQuery.end(), qRest.begin(), qRest.end());
                    return useful(nextColumns, spec, nextQuery, overrides, depth + 1);
                }
                std::vector<std::vector<const Pattern*>> defaultRows;
                for (const auto& row : expanded) {
                    if (isWild(row.front())) {
                        defaultRows.push_back(std::vector<const Pattern*>(row.begin() + 1, row.end()));
                    }
                }
                if (defaultRows.empty()) return true;
                return useful(restColumns, defaultRows, qRest, overrides, depth + 1);
            }
            if (qFront->kind == Pattern::Kind::Path &&
                (head.kind == Type::Kind::Enum || head.kind == Type::Kind::PayloadEnum) &&
                head.enumId >= 0 &&
                static_cast<std::size_t>(head.enumId) < program_.enums.size()) {
                const EnumDef& def = *program_.enums[static_cast<std::size_t>(head.enumId)];
                if (qFront->enumId != head.enumId || qFront->variant < 0 ||
                    static_cast<std::size_t>(qFront->variant) >= def.variants.size()) {
                    return true;
                }
                const auto& payloadTypes = def.variants[static_cast<std::size_t>(qFront->variant)].payloadTypes;
                if (qFront->subpatterns.size() != payloadTypes.size()) return true;
                std::vector<std::vector<const Pattern*>> spec;
                for (const auto& row : expanded) {
                    const Pattern* p = row.front();
                    if (isWild(p)) {
                        spec.push_back(makeRestRow(
                            std::vector<const Pattern*>(payloadTypes.size(), nullptr), row));
                        continue;
                    }
                    if (p->kind != Pattern::Kind::Path || p->enumId != head.enumId ||
                        p->variant != qFront->variant) {
                        continue;
                    }
                    std::vector<const Pattern*> fields(payloadTypes.size(), nullptr);
                    if (p->subpatterns.size() == payloadTypes.size()) {
                        for (std::size_t i = 0; i < payloadTypes.size(); ++i) {
                            fields[i] = p->subpatterns[i].get();
                        }
                    }
                    spec.push_back(makeRestRow(fields, row));
                }
                std::vector<Type> nextColumns = payloadTypes;
                nextColumns.insert(nextColumns.end(), restColumns.begin(), restColumns.end());
                std::vector<const Pattern*> nextQuery;
                nextQuery.reserve(payloadTypes.size() + qRest.size());
                for (const auto& child : qFront->subpatterns) nextQuery.push_back(child.get());
                nextQuery.insert(nextQuery.end(), qRest.begin(), qRest.end());
                return useful(nextColumns, spec, nextQuery, overrides, depth + 1);
            }
            if (qFront->kind == Pattern::Kind::Struct && head.kind == Type::Kind::Struct &&
                head.structId >= 0 &&
                static_cast<std::size_t>(head.structId) < program_.structs.size()) {
                if (qFront->structId != head.structId) return true;
                const StructDef& def = *program_.structs[static_cast<std::size_t>(head.structId)];
                std::vector<Type> fieldTypes;
                fieldTypes.reserve(def.fields.size());
                for (const auto& field : def.fields) fieldTypes.push_back(field.type);
                std::vector<std::vector<const Pattern*>> spec;
                for (const auto& row : expanded) {
                    const Pattern* p = row.front();
                    if (isWild(p)) {
                        spec.push_back(makeRestRow(
                            std::vector<const Pattern*>(fieldTypes.size(), nullptr), row));
                        continue;
                    }
                    if (p->kind != Pattern::Kind::Struct || p->structId != head.structId) continue;
                    std::vector<const Pattern*> fields(fieldTypes.size(), nullptr);
                    for (const auto& field : p->fields) {
                        if (field.fieldIndex >= 0 && field.pattern &&
                            static_cast<std::size_t>(field.fieldIndex) < fields.size()) {
                            fields[static_cast<std::size_t>(field.fieldIndex)] = field.pattern.get();
                        }
                    }
                    spec.push_back(makeRestRow(fields, row));
                }
                std::vector<const Pattern*> nextFields(fieldTypes.size(), nullptr);
                for (const auto& field : qFront->fields) {
                    if (field.fieldIndex >= 0 &&
                        static_cast<std::size_t>(field.fieldIndex) < nextFields.size()) {
                        nextFields[static_cast<std::size_t>(field.fieldIndex)] = field.pattern.get();
                    }
                }
                std::vector<Type> nextColumns = fieldTypes;
                nextColumns.insert(nextColumns.end(), restColumns.begin(), restColumns.end());
                std::vector<const Pattern*> nextQuery = nextFields;
                nextQuery.insert(nextQuery.end(), qRest.begin(), qRest.end());
                return useful(nextColumns, spec, nextQuery, overrides, depth + 1);
            }
            if (qFront->kind == Pattern::Kind::Literal && head == Type::Bool) {
                std::vector<std::vector<const Pattern*>> spec;
                for (const auto& row : expanded) {
                    const Pattern* p = row.front();
                    if (isWild(p) || (p->kind == Pattern::Kind::Literal && !p->literalIsString &&
                                      !p->literalIsRange &&
                                      ((p->literalBits & 1ULL) == (qFront->literalBits & 1ULL)))) {
                        spec.push_back(std::vector<const Pattern*>(row.begin() + 1, row.end()));
                    }
                }
                return useful(restColumns, spec, qRest, overrides, depth + 1);
            }
            if (qFront->kind == Pattern::Kind::Literal && head == Type::Str) {
                if (qFront->literalIsRange || qFront->literalOverflow) return true;
                std::vector<std::vector<const Pattern*>> spec;
                for (const auto& row : expanded) {
                    const Pattern* p = row.front();
                    if (p->kind == Pattern::Kind::Literal && p->literalIsRange) return true;
                    if (!isWild(p) && p->kind != Pattern::Kind::Literal) continue;
                    const bool matches =
                        isWild(p) ||
                        (p->literalIsString && qFront->literalIsString &&
                         p->literalText == qFront->literalText);
                    if (matches) {
                        spec.push_back(std::vector<const Pattern*>(row.begin() + 1, row.end()));
                    }
                }
                return useful(restColumns, spec, qRest, overrides, depth + 1);
            }
            return true;
        };
        std::vector<std::vector<const Pattern*>> rows;
        rows.reserve(prior.size());
        for (const Pattern* pattern : prior) rows.push_back({pattern});
        return useful({matchedType}, rows, {&queryPattern}, overrides, 0);
    };
    const auto isPatternUseful = [&](const std::vector<const Pattern*>& prior,
                                     const Pattern& queryPattern,
                                     const Type& matchedType) -> bool {
        return isPatternUsefulWithOverrides(prior, queryPattern, matchedType, noPatternOverrides);
    };

    const FrameEnvState preMatch = snapshotFrameEnv();
    FrameEnvState mergedFrameEnv = preMatch;
    for (auto& arm : arms) {
        restoreFrameEnv(preMatch);
        scopes_.emplace_back();
        if (arm.isElse) {
            if (arm.guard) reportError(arm.guard->loc, "E0434", "an 'else' arm cannot have a guard");
            if (seenElse) reportError(arm.loc, "E0424", "duplicate 'else' arm in match");
            if (&arm != &arms.back()) reportError(arm.loc, "E0424", "'else' arm must be the last match arm");
            if (catchAll) reportError(arm.loc, "E0422", "unreachable 'else' after catch-all pattern");
            seenElse = true;
        } else if (valid) {
            auto armCovered = covered;
            auto armLiterals = seenLiterals;
            auto armStrings = seenStrings;
            auto armRanges = seenRanges;
            bool armTrue = seenTrue;
            bool armFalse = seenFalse;
            bool armCatchAll = catchAll;
            auto armPriorRows = priorRows;
            const auto cover = [&](const Pattern& pattern) {
                if (pattern.kind == Pattern::Kind::Path) {
                    if (pattern.variant < 0) return;
                    auto& hit = armCovered[static_cast<std::size_t>(pattern.variant)];
                    if (hit || seenElse) {
                        reportError(pattern.loc, "E0422", "unreachable match pattern '" + pattern.path + "'");
                    }
                    if (std::all_of(pattern.subpatterns.begin(), pattern.subpatterns.end(),
                                    [](const auto& child) { return irrefutablePattern(*child); })) hit = 1;
                } else if (pattern.kind == Pattern::Kind::Literal) {
                    if (seenElse || std::all_of(armCovered.begin(), armCovered.end(), [](char c) { return c; })) {
                        reportError(pattern.loc, "E0422", "unreachable match pattern");
                        return;
                    }
                    if (type == Type::Str) {
                        if (!armStrings.insert(pattern.literalText).second) {
                            reportError(pattern.loc, "E0422", "unreachable match pattern");
                        }
                    } else if (isInteger(type)) {
                        const std::uint64_t domainMax =
                            is64Bit(type) ? ~std::uint64_t{0} : 0xFFFFFFFFULL;
                        std::uint64_t lo = 0;
                        std::uint64_t hi = 0;
                        const ScalarIntervalKind kind =
                            scalarIntervalFor(&pattern, type, lo, hi);
                        if (kind == ScalarIntervalKind::Valid) {
                            if (rangeUnionCovers(armRanges, lo, hi)) {
                                reportError(pattern.loc, "E0422",
                                            "unreachable match pattern");
                            } else {
                                armRanges.push_back({lo, hi});
                                if (rangeUnionCovers(armRanges, 0, domainMax)) {
                                    armCatchAll = true;
                                    std::fill(armCovered.begin(), armCovered.end(), 1);
                                }
                            }
                        }
                    } else if (scalarMatch && !armLiterals.insert(pattern.literalBits & literalMask).second) {
                        reportError(pattern.loc, "E0422", "unreachable match pattern");
                    }
                    if (type == Type::Bool) {
                        if (pattern.literalBits & 1ULL) armTrue = true;
                        else armFalse = true;
                        if (armTrue && armFalse) armCovered[0] = 1;
                    }
                } else {
                    if (seenElse || std::all_of(armCovered.begin(), armCovered.end(), [](char c) { return c; })) {
                        reportError(pattern.loc, "E0422", "unreachable match pattern");
                    }
                    if (irrefutablePattern(pattern)) {
                        armCatchAll = true;
                        std::fill(armCovered.begin(), armCovered.end(), 1);
                    }
                }
            };
            const auto hasUnreachableAt = [&](const SourceLoc& loc) {
                for (const auto& diagnostic : diags_.items()) {
                    if (diagnostic.code == "E0422" &&
                        diagnostic.loc.fileIndex == loc.fileIndex &&
                        diagnostic.loc.offset == loc.offset) {
                        return true;
                    }
                }
                return false;
            };
            const auto reportUnreachable = [&](const Pattern& pattern) {
                if (hasUnreachableAt(pattern.loc)) return;
                if (pattern.kind == Pattern::Kind::Path && !pattern.path.empty()) {
                    reportError(pattern.loc, "E0422",
                                "unreachable match pattern '" + pattern.path + "'");
                } else {
                    reportError(pattern.loc, "E0422", "unreachable match pattern");
                }
            };
            const auto checkNestedReachability = [&](auto&& self, const Pattern& pattern,
                                                     bool checkAlternatives) -> void {
                if (pattern.kind == Pattern::Kind::Or) {
                    bool coveredByIrrefutable = false;
                    for (const auto& alt : pattern.alternatives) {
                        if (!alt) continue;
                        if (checkAlternatives) {
                            if (coveredByIrrefutable) {
                                if (alt->kind != Pattern::Kind::Path || alt->variant >= 0) {
                                    reportUnreachable(*alt);
                                }
                            } else if (irrefutablePattern(*alt)) {
                                coveredByIrrefutable = true;
                            }
                        }
                        self(self, *alt, true);
                    }
                    return;
                }
                for (const auto& child : pattern.subpatterns) {
                    if (child) self(self, *child, true);
                }
                for (const auto& field : pattern.fields) {
                    if (field.pattern) self(self, *field.pattern, true);
                }
            };
            const auto checkOrAlternativeReachability =
                [&](auto&& self, const Pattern& node, const Pattern* queryRoot,
                    const Type& rootType, const std::vector<const Pattern*>& contextRows,
                    const std::vector<PatternOverride>& overrides) -> void {
                if (node.kind == Pattern::Kind::Or) {
                    if (node.resolvedType == Type::Error) return;
                    if (queryRoot == &node) {
                        std::vector<const Pattern*> altContext = contextRows;
                        for (const auto& alt : node.alternatives) {
                            if (!alt) continue;
                            if (!isPatternUseful(altContext, *alt, rootType)) {
                                reportUnreachable(*alt);
                                altContext.push_back(alt.get());
                                continue;
                            }
                            self(self, *alt, alt.get(), rootType, altContext, overrides);
                            altContext.push_back(alt.get());
                        }
                        return;
                    }
                    std::vector<const Pattern*> localEarlier;
                    for (const auto& alt : node.alternatives) {
                        if (!alt) continue;
                        std::vector<PatternOverride> altOverrides = overrides;
                        altOverrides.emplace_back(&node, alt.get());
                        const bool usefulInContext = isPatternUsefulWithOverrides(
                            contextRows, *queryRoot, rootType, altOverrides);
                        const bool usefulAmongSiblings =
                            isPatternUseful(localEarlier, *alt, node.resolvedType);
                        if (!usefulInContext || !usefulAmongSiblings) {
                            reportUnreachable(*alt);
                            localEarlier.push_back(alt.get());
                            continue;
                        }
                        localEarlier.push_back(alt.get());
                        self(self, *alt, queryRoot, rootType, contextRows, altOverrides);
                    }
                    return;
                }
                for (const auto& child : node.subpatterns) {
                    if (child) self(self, *child, queryRoot, rootType, contextRows, overrides);
                }
                for (const auto& field : node.fields) {
                    if (field.pattern) {
                        self(self, *field.pattern, queryRoot, rootType, contextRows, overrides);
                    }
                }
            };
            PatternNames first;
            for (auto& pattern : arm.patterns) {
                const int errorsBefore = diags_.errorCount();
                PatternNames bound;
                checkPattern(pattern, type, scrutinee->provenance, bound);
                const int errorsAfterCheck = diags_.errorCount();
                if (&pattern == &arm.patterns.front()) {
                    first = std::move(bound);
                } else if (bound != first) {
                    reportError(pattern.loc, "E0441", "match alternatives must bind the same names");
                }
                // Top-level or-pattern alternatives are checked by cover(); recurse
                // into nested patterns without promoting nested variants to coverage.
                checkNestedReachability(checkNestedReachability, pattern,
                                        pattern.kind != Pattern::Kind::Or);
                if (pattern.kind == Pattern::Kind::Or) {
                    for (const auto& alt : pattern.alternatives) cover(*alt);
                } else {
                    cover(pattern);
                }
                if (!seenElse && errorsAfterCheck == errorsBefore) {
                    if (!isPatternUseful(armPriorRows, pattern, type)) {
                        reportUnreachable(pattern);
                    } else if (pattern.kind == Pattern::Kind::Or ||
                               !hasUnreachableAt(pattern.loc)) {
                        checkOrAlternativeReachability(checkOrAlternativeReachability, pattern,
                                                       &pattern, type, armPriorRows,
                                                       noPatternOverrides);
                    }
                }
                if (errorsAfterCheck == errorsBefore) armPriorRows.push_back(&pattern);
            }
            if (arm.guard) {
                const bool outerGuard = inMatchGuard_;
                inMatchGuard_ = true;
                checkExpr(*arm.guard, Type::Bool);
                inMatchGuard_ = outerGuard;
            } else {
                covered = std::move(armCovered);
                catchAll = armCatchAll;
                seenLiterals = std::move(armLiterals);
                seenStrings = std::move(armStrings);
                seenRanges = std::move(armRanges);
                seenTrue = armTrue;
                seenFalse = armFalse;
                priorRows = std::move(armPriorRows);
                if (type == Type::Bool && seenTrue && seenFalse) covered[0] = 1;
            }
        }
        if (arm.body) checkBody(*arm.body);
        scopes_.pop_back();
        const FrameEnvState afterArm = snapshotFrameEnv();
        for (auto& entry : mergedFrameEnv) {
            const auto afterIt = afterArm.find(entry.first);
            if (afterIt != afterArm.end() && afterIt->second) entry.second = true;
        }
    }
    applyFrameEnv(mergedFrameEnv);
    if (!valid || seenElse || std::all_of(covered.begin(), covered.end(), [](char c) { return c; })) return true;

    // Conservative pattern-matrix fallback for nested finite constructors (enums,
    // structs, bool). The shallow coverage pass above is kept as the fast path and
    // still owns duplicate/unreachable diagnostics; this only proves additional
    // exhaustive nested matches without weakening any existing diagnostic.
    std::size_t nestedWork = 0;
    constexpr std::size_t kNestedWorkLimit = 200000;
    std::string nestedMissingWitness;
    const auto nestedPatternsExhaustive = [&]() -> bool {
        if (type == Type::Error) return false;
        enum class SolveKind { Exhaustive, Missing, Unknown };
        struct SolveResult {
            SolveKind kind = SolveKind::Unknown;
            std::vector<std::string> values;
        };
        constexpr std::size_t kWitnessLimit = 4096;
        const auto makeExhaustive = []() -> SolveResult {
            SolveResult result;
            result.kind = SolveKind::Exhaustive;
            return result;
        };
        const auto makeUnknown = []() -> SolveResult {
            SolveResult result;
            result.kind = SolveKind::Unknown;
            return result;
        };
        const auto makeMissing = [](std::vector<std::string> values) -> SolveResult {
            SolveResult result;
            result.kind = SolveKind::Missing;
            result.values = std::move(values);
            return result;
        };
        const auto scalarPlaceholder = [](const Type& scalarType) {
            return "<" + typeName(scalarType) + ">";
        };
        const auto scalarOrderValueLiteral = [](const Type& scalarType,
                                                std::uint64_t key) -> std::string {
            if (!isSigned(scalarType)) return std::to_string(key);
            const bool wide = is64Bit(scalarType);
            const std::uint64_t bits =
                wide ? (key ^ 0x8000000000000000ULL)
                     : ((key & 0xFFFFFFFFULL) ^ 0x80000000ULL);
            if (wide) {
                if ((bits & 0x8000000000000000ULL) == 0) return std::to_string(bits);
                return "-" + std::to_string(std::uint64_t{0} - bits);
            }
            const std::uint32_t narrow = static_cast<std::uint32_t>(bits);
            if ((narrow & 0x80000000U) == 0) return std::to_string(narrow);
            return "-" + std::to_string(0x100000000ULL - static_cast<std::uint64_t>(narrow));
        };
        std::unordered_set<std::string> forbiddenTypeParams;
        std::unordered_set<std::string> forbiddenAliases;
        if (symbolicTypeParams_) {
            for (const auto& name : *symbolicTypeParams_) forbiddenTypeParams.insert(name);
        }
        if (symbolicConstParams_) {
            for (const auto& name : *symbolicConstParams_) forbiddenTypeParams.insert(name);
        }
        for (const auto& scope : witnessTypeParamScopes_) {
            forbiddenTypeParams.insert(scope.begin(), scope.end());
        }
        if (currentFunction_) {
            if (witnessTypeParamScopes_.empty()) {
                collectWitnessTypeParams(*currentFunction_, forbiddenTypeParams);
            }
            for (const auto& usingDecl : currentFunction_->usings) {
                if (!usingDecl.alias.empty()) forbiddenAliases.insert(usingDecl.alias);
            }
        }
        const auto witnessNominalName = [&](const std::string& namespaceName,
                                            const std::string& simpleName,
                                            std::string& out) -> bool {
            std::string base;
            if (namespaceName.empty()) {
                if (forbiddenTypeParams.contains(simpleName) ||
                    forbiddenAliases.contains(simpleName)) {
                    return false;
                }
                if (currentFunction_ && !currentFunction_->namespaceName.empty()) {
                    return false;
                }
                base = simpleName;
            } else {
                const std::size_t dot = namespaceName.find('.');
                const std::string first =
                    dot == std::string::npos ? namespaceName : namespaceName.substr(0, dot);
                if (forbiddenAliases.contains(first)) return false;
                base = qualifyName(namespaceName, simpleName);
            }
            if (base.size() > kWitnessLimit) return false;
            out = std::move(base);
            return true;
        };
        std::function<bool(const Type&, int, std::string&)> witnessTypeDisplay;
        witnessTypeDisplay = [&](const Type& namedType, int depth, std::string& out) -> bool {
            if (depth > 64) return false;
            const auto appendTypeArgs = [&](std::string base, std::string& result) -> bool {
                if (namedType.typeArgs.empty()) {
                    if (base.size() > kWitnessLimit) return false;
                    result = std::move(base);
                    return true;
                }
                base += "<";
                for (std::size_t i = 0; i < namedType.typeArgs.size(); ++i) {
                    if (i != 0) base += ", ";
                    std::string arg;
                    if (!witnessTypeDisplay(namedType.typeArgs[i], depth + 1, arg)) return false;
                    if (base.size() + arg.size() + 2 > kWitnessLimit) return false;
                    base += arg;
                }
                base += ">";
                if (base.size() > kWitnessLimit) return false;
                result = std::move(base);
                return true;
            };
            if (namedType.kind == Type::Kind::Array) {
                std::string element;
                if (!witnessTypeDisplay(namedType.arrayElement(), depth + 1, element)) return false;
                const std::string length =
                    namedType.arrayLengthExpr && namedType.arrayLength == 0
                        ? "..."
                        : std::to_string(namedType.arrayLength);
                std::string value = "[" + element + "; " + length + "]";
                if (value.size() > kWitnessLimit) return false;
                out = std::move(value);
                return true;
            }
            if (namedType.kind == Type::Kind::Struct && namedType.structId >= 0 &&
                static_cast<std::size_t>(namedType.structId) < program_.structs.size()) {
                const StructDef& def =
                    *program_.structs[static_cast<std::size_t>(namedType.structId)];
                std::string base;
                if (!witnessNominalName(def.namespaceName, def.name, base)) return false;
                return appendTypeArgs(std::move(base), out);
            }
            if ((namedType.kind == Type::Kind::Enum ||
                 namedType.kind == Type::Kind::PayloadEnum) &&
                namedType.enumId >= 0 &&
                static_cast<std::size_t>(namedType.enumId) < program_.enums.size()) {
                const EnumDef& def =
                    *program_.enums[static_cast<std::size_t>(namedType.enumId)];
                std::string base;
                if (!witnessNominalName(def.namespaceName, def.name, base)) return false;
                return appendTypeArgs(std::move(base), out);
            }
            if (namedType.kind == Type::Kind::Delegate) {
                if (namedType.delegateId >= 0 &&
                    static_cast<std::size_t>(namedType.delegateId) < program_.delegates.size()) {
                    const DelegateDef& def =
                        *program_.delegates[static_cast<std::size_t>(namedType.delegateId)];
                    std::string base;
                    if (!witnessNominalName(def.namespaceName, def.name, base)) return false;
                    return appendTypeArgs(std::move(base), out);
                }
                return appendTypeArgs(typeName(namedType), out);
            }
            out = typeName(namedType);
            return out.size() <= kWitnessLimit;
        };
        const auto structFieldVisible = [&](const StructDef& def,
                                            const StructField& field) -> bool {
            return field.isPublic || !currentFunction_ ||
                   currentFunction_->namespaceName == def.namespaceName;
        };
        std::function<bool(const Type&, int, std::string&)> defaultWitness;
        defaultWitness = [&](const Type& expected, int depth, std::string& out) -> bool {
            if (depth > 128) return false;
            if (expected == Type::Bool) {
                out = "false";
                return true;
            }
            if ((expected.kind == Type::Kind::Enum || expected.kind == Type::Kind::PayloadEnum) &&
                expected.enumId >= 0 &&
                static_cast<std::size_t>(expected.enumId) < program_.enums.size()) {
                const EnumDef& enumDef = *program_.enums[static_cast<std::size_t>(expected.enumId)];
                if (enumDef.variants.empty()) return false;
                const EnumVariant& variant = enumDef.variants.front();
                std::string display;
                if (!witnessTypeDisplay(expected, depth, display)) return false;
                std::string value = display + "." + variant.name;
                if (!variant.payloadTypes.empty()) {
                    value += "(";
                    for (std::size_t i = 0; i < variant.payloadTypes.size(); ++i) {
                        if (i != 0) value += ", ";
                        std::string child;
                        if (!defaultWitness(variant.payloadTypes[i], depth + 1, child)) return false;
                        if (value.size() + child.size() + 1 > kWitnessLimit) return false;
                        value += child;
                    }
                    value += ")";
                }
                if (value.size() > kWitnessLimit) return false;
                out = std::move(value);
                return true;
            }
            if (expected.kind == Type::Kind::Struct && expected.structId >= 0 &&
                static_cast<std::size_t>(expected.structId) < program_.structs.size()) {
                const StructDef& structDef = *program_.structs[static_cast<std::size_t>(expected.structId)];
                std::string value;
                if (!witnessTypeDisplay(expected, depth, value)) return false;
                std::size_t visibleCount = 0;
                for (const auto& field : structDef.fields) {
                    if (structFieldVisible(structDef, field)) ++visibleCount;
                }
                if (structDef.fields.empty()) {
                    value += " {}";
                } else if (visibleCount == 0) {
                    return false;
                } else {
                    value += " { ";
                    bool first = true;
                    for (std::size_t i = 0; i < structDef.fields.size(); ++i) {
                        if (!structFieldVisible(structDef, structDef.fields[i])) continue;
                        if (!first) value += ", ";
                        first = false;
                        value += structDef.fields[i].name;
                        value += ": ";
                        std::string child;
                        if (!defaultWitness(structDef.fields[i].type, depth + 1, child)) return false;
                        if (value.size() + child.size() + 2 > kWitnessLimit) return false;
                        value += child;
                    }
                    value += " }";
                }
                if (value.size() > kWitnessLimit) return false;
                out = std::move(value);
                return true;
            }
            if (!isInteger(expected) && expected != Type::Str) return false;
            out = scalarPlaceholder(expected);
            return out.size() <= kWitnessLimit;
        };
        const auto defaultValues = [&](const std::vector<Type>& columns, int depth,
                                       std::vector<std::string>& out) -> bool {
            out.clear();
            out.reserve(columns.size());
            for (const auto& column : columns) {
                std::string value;
                if (!defaultWitness(column, depth, value)) return false;
                out.push_back(std::move(value));
            }
            return true;
        };
        std::vector<std::vector<const Pattern*>> initialRows;
        for (const auto& arm : arms) {
            if (arm.isElse || arm.guard) continue;
            for (const auto& pattern : arm.patterns) initialRows.push_back({&pattern});
        }
        if (initialRows.empty()) {
            std::vector<std::string> values;
            if (defaultValues({type}, 0, values) && values.size() == 1) {
                nestedMissingWitness = std::move(values.front());
            }
            return false;
        }

        std::function<SolveResult(const std::vector<Type>&,
                                  const std::vector<std::vector<const Pattern*>>&, int)> solve;
        solve = [&](const std::vector<Type>& columns,
                    const std::vector<std::vector<const Pattern*>>& rows, int depth) -> SolveResult {
            if (columns.empty()) {
                if (!rows.empty()) return makeExhaustive();
                return makeMissing({});
            }
            if (depth > 128 || rows.size() > 4096) return makeUnknown();
            if (rows.empty()) {
                std::vector<std::string> values;
                if (!defaultValues(columns, depth, values)) return makeUnknown();
                return makeMissing(std::move(values));
            }
            nestedWork += rows.size() + 1;
            if (nestedWork > kNestedWorkLimit) return makeUnknown();
            const Type head = columns.front();
            std::vector<std::vector<const Pattern*>> expanded = rows;
            for (int pass = 0; pass < 64; ++pass) {
                bool any = false;
                std::vector<std::vector<const Pattern*>> next;
                next.reserve(expanded.size());
                for (const auto& row : expanded) {
                    if (row.empty()) continue;
                    nestedWork += 1;
                    if (nestedWork > kNestedWorkLimit) return makeUnknown();
                    const Pattern* pattern = row.front();
                    if (pattern && pattern->kind != Pattern::Kind::Binding &&
                        pattern->kind != Pattern::Kind::Wildcard && patternTotal(pattern, head, 0)) {
                        any = true;
                        auto copy = row;
                        copy.front() = nullptr;
                        next.push_back(std::move(copy));
                    } else if (pattern && pattern->kind == Pattern::Kind::Or) {
                        any = true;
                        for (const auto& alt : pattern->alternatives) {
                            auto copy = row;
                            copy.front() = alt.get();
                            next.push_back(std::move(copy));
                            if (next.size() > 4096) return makeUnknown();
                        }
                    } else {
                        next.push_back(row);
                    }
                }
                expanded = std::move(next);
                if (!any) break;
                if (pass == 63) return makeUnknown();
            }
            if (expanded.empty()) {
                std::vector<std::string> values;
                if (!defaultValues(columns, depth, values)) return makeUnknown();
                return makeMissing(std::move(values));
            }
            for (const auto& row : expanded) {
                bool allTotal = row.size() == columns.size();
                if (allTotal) {
                    for (std::size_t i = 0; i < columns.size(); ++i) {
                        if (!patternTotal(row[i], columns[i], 0)) {
                            allTotal = false;
                            break;
                        }
                    }
                }
                if (allTotal) return makeExhaustive();
            }
            const auto isWildcard = [](const Pattern* pattern) {
                return pattern == nullptr || pattern->kind == Pattern::Kind::Binding ||
                       pattern->kind == Pattern::Kind::Wildcard;
            };
            const std::vector<Type> restColumns(columns.begin() + 1, columns.end());
            const auto makeRow = [](std::vector<const Pattern*> fields,
                                    const std::vector<const Pattern*>& row) {
                fields.insert(fields.end(), row.begin() + 1, row.end());
                return fields;
            };
            if ((head.kind == Type::Kind::Enum || head.kind == Type::Kind::PayloadEnum) && head.enumId >= 0 &&
                static_cast<std::size_t>(head.enumId) < program_.enums.size()) {
                const EnumDef& def = *program_.enums[static_cast<std::size_t>(head.enumId)];
                std::string enumName;
                if (!witnessTypeDisplay(head, 0, enumName)) return makeUnknown();
                for (std::size_t variant = 0; variant < def.variants.size(); ++variant) {
                    const auto& payloadTypes = def.variants[variant].payloadTypes;
                    std::vector<std::vector<const Pattern*>> fieldRows;
                    for (const auto& row : expanded) {
                        const Pattern* pattern = row.front();
                        if (isWildcard(pattern)) {
                            fieldRows.push_back(makeRow(std::vector<const Pattern*>(payloadTypes.size(), nullptr), row));
                            continue;
                        }
                        if (pattern->kind != Pattern::Kind::Path || pattern->enumId != head.enumId ||
                            pattern->variant != static_cast<int>(variant)) {
                            continue;
                        }
                        std::vector<const Pattern*> fields(payloadTypes.size(), nullptr);
                        if (pattern->subpatterns.size() == payloadTypes.size()) {
                            for (std::size_t i = 0; i < payloadTypes.size(); ++i) {
                                fields[i] = pattern->subpatterns[i].get();
                            }
                        }
                        fieldRows.push_back(makeRow(std::move(fields), row));
                    }
                    std::vector<Type> nextColumns = payloadTypes;
                    nextColumns.insert(nextColumns.end(), restColumns.begin(), restColumns.end());
                    SolveResult child;
                    if (fieldRows.empty()) {
                        std::vector<std::string> values;
                        if (!defaultValues(nextColumns, depth + 1, values)) return makeUnknown();
                        child = makeMissing(std::move(values));
                    } else {
                        child = solve(nextColumns, fieldRows, depth + 1);
                    }
                    if (child.kind == SolveKind::Unknown) return makeUnknown();
                    if (child.kind == SolveKind::Exhaustive) continue;
                    if (child.values.size() != payloadTypes.size() + restColumns.size()) return makeUnknown();
                    std::string enumValue = enumName + "." + def.variants[variant].name;
                    if (!payloadTypes.empty()) {
                        enumValue += "(";
                        for (std::size_t i = 0; i < payloadTypes.size(); ++i) {
                            if (i != 0) enumValue += ", ";
                            if (enumValue.size() + child.values[i].size() + 1 > kWitnessLimit) return makeUnknown();
                            enumValue += child.values[i];
                        }
                        enumValue += ")";
                    }
                    if (enumValue.size() > kWitnessLimit) return makeUnknown();
                    std::vector<std::string> values;
                    values.reserve(1 + restColumns.size());
                    values.push_back(std::move(enumValue));
                    for (std::size_t i = payloadTypes.size(); i < child.values.size(); ++i) {
                        values.push_back(std::move(child.values[i]));
                    }
                    return makeMissing(std::move(values));
                }
                return makeExhaustive();
            }
            if (head.kind == Type::Kind::Struct && head.structId >= 0 &&
                static_cast<std::size_t>(head.structId) < program_.structs.size()) {
                const StructDef& def = *program_.structs[static_cast<std::size_t>(head.structId)];
                std::vector<Type> fieldTypes;
                fieldTypes.reserve(def.fields.size());
                for (const auto& field : def.fields) fieldTypes.push_back(field.type);
                std::vector<std::vector<const Pattern*>> fieldRows;
                for (const auto& row : expanded) {
                    const Pattern* pattern = row.front();
                    if (isWildcard(pattern)) {
                        fieldRows.push_back(makeRow(std::vector<const Pattern*>(fieldTypes.size(), nullptr), row));
                        continue;
                    }
                    if (pattern->kind != Pattern::Kind::Struct || pattern->structId != head.structId) continue;
                    std::vector<const Pattern*> fields(fieldTypes.size(), nullptr);
                    for (const auto& field : pattern->fields) {
                        if (field.fieldIndex >= 0 && field.pattern &&
                            static_cast<std::size_t>(field.fieldIndex) < fields.size()) {
                            fields[static_cast<std::size_t>(field.fieldIndex)] = field.pattern.get();
                        }
                    }
                    fieldRows.push_back(makeRow(std::move(fields), row));
                }
                std::vector<Type> nextColumns = fieldTypes;
                nextColumns.insert(nextColumns.end(), restColumns.begin(), restColumns.end());
                SolveResult child;
                if (fieldRows.empty()) {
                    std::vector<std::string> values;
                    if (!defaultValues(nextColumns, depth + 1, values)) return makeUnknown();
                    child = makeMissing(std::move(values));
                } else {
                    child = solve(nextColumns, fieldRows, depth + 1);
                }
                if (child.kind == SolveKind::Unknown) return makeUnknown();
                if (child.kind == SolveKind::Exhaustive) return makeExhaustive();
                if (child.values.size() != fieldTypes.size() + restColumns.size()) return makeUnknown();
                std::string structValue;
                if (!witnessTypeDisplay(head, 0, structValue)) return makeUnknown();
                if (fieldTypes.empty()) {
                    structValue += " {}";
                } else {
                    bool anyVisible = false;
                    for (std::size_t i = 0; i < fieldTypes.size(); ++i) {
                        if (structFieldVisible(def, def.fields[i])) {
                            anyVisible = true;
                            break;
                        }
                    }
                    if (!anyVisible) return makeUnknown();
                    structValue += " { ";
                    bool first = true;
                    for (std::size_t i = 0; i < fieldTypes.size(); ++i) {
                        if (!structFieldVisible(def, def.fields[i])) continue;
                        if (!first) structValue += ", ";
                        first = false;
                        structValue += def.fields[i].name;
                        structValue += ": ";
                        if (structValue.size() + child.values[i].size() + 3 > kWitnessLimit) return makeUnknown();
                        structValue += child.values[i];
                    }
                    structValue += " }";
                }
                if (structValue.size() > kWitnessLimit) return makeUnknown();
                std::vector<std::string> values;
                values.reserve(1 + restColumns.size());
                values.push_back(std::move(structValue));
                for (std::size_t i = fieldTypes.size(); i < child.values.size(); ++i) {
                    values.push_back(std::move(child.values[i]));
                }
                return makeMissing(std::move(values));
            }
            if (head == Type::Bool) {
                for (bool value : {false, true}) {
                    std::vector<std::vector<const Pattern*>> fieldRows;
                    for (const auto& row : expanded) {
                        const Pattern* pattern = row.front();
                        if (isWildcard(pattern) ||
                            (pattern->kind == Pattern::Kind::Literal && !pattern->literalIsString &&
                             !pattern->literalIsRange &&
                             ((pattern->literalBits & 1ULL) != 0) == value)) {
                            fieldRows.push_back(makeRow({}, row));
                        }
                    }
                    const std::string literal = value ? "true" : "false";
                    SolveResult child;
                    if (fieldRows.empty()) {
                        std::vector<std::string> values;
                        if (!defaultValues(restColumns, depth + 1, values)) return makeUnknown();
                        child = makeMissing(std::move(values));
                    } else {
                        child = solve(restColumns, fieldRows, depth + 1);
                    }
                    if (child.kind == SolveKind::Unknown) return makeUnknown();
                    if (child.kind == SolveKind::Exhaustive) continue;
                    if (child.values.size() != restColumns.size()) return makeUnknown();
                    std::vector<std::string> values;
                    values.reserve(1 + child.values.size());
                    values.push_back(literal);
                    for (auto& rest : child.values) values.push_back(std::move(rest));
                    return makeMissing(std::move(values));
                }
                return makeExhaustive();
            }
            // Scalar columns: integer ranges can cover the full ordered domain
            // (a full open/closed range or a union of ranges). With remaining
            // columns, partition the ordered integer domain at every interval
            // boundary and require every resulting cell to be covered. Other
            // non-wildcard scalar rows are handled conservatively without
            // fabricating a placeholder witness that might name a covered value.
            std::vector<std::vector<const Pattern*>> wildcardRows;
            std::vector<std::pair<std::uint64_t, std::uint64_t>> intervals;
            struct ScalarRowRange {
                std::size_t rowIndex = 0;
                std::uint64_t lo = 0;
                std::uint64_t hi = 0;
            };
            std::vector<ScalarRowRange> partitionRows;
            bool hasNonWildcard = false;
            bool intervalUnknown = false;
            const std::uint64_t scalarDomainMax =
                is64Bit(head) ? ~std::uint64_t{0} : 0xFFFFFFFFULL;
            for (std::size_t rowIndex = 0; rowIndex < expanded.size(); ++rowIndex) {
                const auto& row = expanded[rowIndex];
                const Pattern* pattern = row.front();
                if (isWildcard(pattern)) {
                    wildcardRows.push_back(std::vector<const Pattern*>(row.begin() + 1, row.end()));
                    if (isInteger(head)) partitionRows.push_back({rowIndex, 0, scalarDomainMax});
                    continue;
                }
                hasNonWildcard = true;
                if (isInteger(head)) {
                    std::uint64_t lo = 0;
                    std::uint64_t hi = 0;
                    const ScalarIntervalKind kind = scalarIntervalFor(pattern, head, lo, hi);
                    if (kind == ScalarIntervalKind::Valid) {
                        intervals.emplace_back(lo, hi);
                        partitionRows.push_back({rowIndex, lo, hi});
                    } else if (kind == ScalarIntervalKind::Unsupported) {
                        intervalUnknown = true;
                    }
                } else {
                    intervalUnknown = true;
                }
            }
            const auto solveIntegerPartition = [&](bool allowMissingWitness) -> SolveResult {
                if (partitionRows.empty()) return makeUnknown();
                std::vector<std::uint64_t> boundaries;
                boundaries.reserve(1 + partitionRows.size() * 2);
                boundaries.push_back(0);
                for (const auto& entry : partitionRows) {
                    boundaries.push_back(entry.lo);
                    if (entry.hi < scalarDomainMax) boundaries.push_back(entry.hi + 1);
                }
                std::sort(boundaries.begin(), boundaries.end());
                boundaries.erase(std::unique(boundaries.begin(), boundaries.end()),
                                 boundaries.end());
                constexpr std::size_t kScalarCellLimit = 256;
                if (boundaries.size() > kScalarCellLimit) return makeUnknown();
                nestedWork += boundaries.size() + 1;
                if (nestedWork > kNestedWorkLimit) return makeUnknown();
                for (std::size_t cell = 0; cell < boundaries.size(); ++cell) {
                    const std::uint64_t cellStart = boundaries[cell];
                    const std::uint64_t cellEnd =
                        cell + 1 < boundaries.size() ? boundaries[cell + 1] - 1
                                                     : scalarDomainMax;
                    if (cellEnd < cellStart) return makeUnknown();
                    std::vector<std::vector<const Pattern*>> cellRows;
                    for (const auto& entry : partitionRows) {
                        if (entry.lo <= cellStart && cellStart <= entry.hi) {
                            if (entry.hi < cellEnd) return makeUnknown();
                            const auto& row = expanded[entry.rowIndex];
                            cellRows.emplace_back(row.begin() + 1, row.end());
                        }
                    }
                    nestedWork += cellRows.size() + partitionRows.size() + 1;
                    if (nestedWork > kNestedWorkLimit) return makeUnknown();
                    SolveResult child = solve(restColumns, cellRows, depth + 1);
                    if (child.kind == SolveKind::Unknown) return makeUnknown();
                    if (child.kind == SolveKind::Exhaustive) continue;
                    if (!allowMissingWitness || child.values.size() != restColumns.size()) {
                        return makeUnknown();
                    }
                    std::vector<std::string> values;
                    values.reserve(1 + child.values.size());
                    values.push_back(scalarOrderValueLiteral(head, cellStart));
                    for (auto& rest : child.values) values.push_back(std::move(rest));
                    return makeMissing(std::move(values));
                }
                return makeExhaustive();
            };
            if (!wildcardRows.empty()) {
                SolveResult child = solve(restColumns, wildcardRows, depth + 1);
                if (child.kind == SolveKind::Unknown) return makeUnknown();
                if (child.kind == SolveKind::Exhaustive) return makeExhaustive();
                if (child.values.size() != restColumns.size()) return makeUnknown();
                if (hasNonWildcard) {
                    if (isInteger(head) && !intervalUnknown && !restColumns.empty()) {
                        SolveResult partitioned = solveIntegerPartition(false);
                        if (partitioned.kind == SolveKind::Exhaustive) return makeExhaustive();
                    }
                    return makeUnknown();
                }
                if (!isInteger(head) && head != Type::Str) return makeUnknown();
                std::vector<std::string> values;
                values.reserve(1 + child.values.size());
                values.push_back(scalarPlaceholder(head));
                for (auto& rest : child.values) values.push_back(std::move(rest));
                return makeMissing(std::move(values));
            }
            if (isInteger(head) && !intervalUnknown) {
                if (restColumns.empty()) {
                    if (scalarIntervalsCoverDomain(head, intervals)) return makeExhaustive();
                } else {
                    return solveIntegerPartition(true);
                }
            }
            return makeUnknown();
        };
        SolveResult result = solve({type}, initialRows, 0);
        if (result.kind == SolveKind::Exhaustive) return true;
        if (result.kind == SolveKind::Missing && result.values.size() == 1) {
            nestedMissingWitness = std::move(result.values.front());
        }
        return false;
    };
    if (nestedPatternsExhaustive()) return true;
    const auto witnessSuffix = [&]() {
        if (nestedMissingWitness.empty()) return std::string();
        if (!def && type.kind != Type::Kind::Struct &&
            nestedMissingWitness.front() == '<') {
            return std::string();
        }
        return " (for example " + nestedMissingWitness + ")";
    };

    if (def) {
        std::string missing;
        for (std::size_t i = 0; i < def->variants.size(); ++i) {
            if (covered[i]) continue;
            if (!missing.empty()) missing += ", ";
            missing += def->variants[i].name;
        }
        reportError(loc, "E0423", "non-exhaustive match on enum '" + def->name + "'; missing " + missing +
                                      witnessSuffix());
    } else if (type.kind == Type::Kind::Struct) {
        reportError(loc, "E0423", "non-exhaustive match on struct '" + typeName(type) + "'" +
                                      witnessSuffix());
    } else {
        reportError(loc, "E0423", "non-exhaustive match on '" + typeName(type) +
                                      "'; add a wildcard, binding, or else arm" + witnessSuffix());
    }
    return false;
}

void Sema::checkMatch(Stmt& s, Function& fn) {
    s.exhaustive = checkMatchArms(s.expr.get(), s.loc, s.arms, [&](Stmt& body) { checkStmt(body, fn); });
}

Type Sema::checkMatchExpr(Expr& e, Type expected) {
    bool invalidResult = false;
    bool directViewArm = false;
    const bool expectedSupplied = expected != Type::Error;
    Type common = Type::Error;
    bool haveCommon = false;
    bool armFrameEnv = false;
    bool armInParam = false;
    e.exhaustive = checkMatchArms(e.a.get(), e.loc, e.matchArms, [&](Expr& body) {
        const bool viewArm = directView(body) != nullptr;
        if (viewArm) {
            reportError(body.loc, "E0608", "view '" + body.name +
                                              "' cannot be used where an owned value is required");
            directViewArm = true;
        }
        Type armExpected = expectedSupplied ? expected : (haveCommon ? common : Type::Error);
        const Type actual = checkExpr(body, armExpected);
        if (actual.kind == Type::Kind::Delegate) {
            if (body.delegateFrameEnv) armFrameEnv = true;
            if (body.delegateInParam) armInParam = true;
        }
        if (actual == Type::Void || (program_.isMove(actual) && !viewArm)) invalidResult = true;
        if (!expectedSupplied && !haveCommon && actual != Type::Error) {
            common = actual;
            haveCommon = true;
        }
    });
    Type result = expectedSupplied ? expected : (haveCommon ? common : Type::Error);
    if (result == Type::Void || (program_.isMove(result) && !directViewArm)) invalidResult = true;
    if (invalidResult) {
        reportError(e.loc, "E0432", "match expression result must be a Copy value");
        result = Type::Error;
    } else if (program_.isMove(result) && directViewArm) {
        result = Type::Error;
    }
    if (result.kind == Type::Kind::Delegate) {
        e.delegateFrameEnv = armFrameEnv;
        e.delegateInParam = armInParam;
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
        case Stmt::Kind::ConstDecl: {
            s.declaredType = resolveType(s.declaredType, fn.namespaceName, fn.usings, s.loc);
            if (s.declaredType == Type::Error) break;
            if (!constEval_ || !constEval_->isConstantType(s.declaredType)) {
                reportError(s.loc, "E0463", "local constant '" + s.name +
                                               "' has unsupported type '" +
                                               typeName(s.declaredType) + "'");
                if (s.expr) checkExpr(*s.expr, Type::Error);
                break;
            }
            if (findLocal(s.name) != nullptr) {
                reportError(s.loc, "E0304", "redefinition of '" + s.name + "'");
                if (s.expr) checkExpr(*s.expr, Type::Error);
                break;
            }
            if (!s.expr) break;
            ConstValue value;
            const auto localConstants = visibleLocalConstants();
            if (!constEval_->evaluateConstant(*s.expr, s.declaredType, fn.namespaceName,
                                              fn.usings, value, &localConstants)) {
                reportError(s.expr->loc, "E0461",
                            "local constant '" + s.name +
                                "' initializer must be a constant expression of type '" +
                                typeName(s.declaredType) + "'");
                checkExpr(*s.expr, Type::Error);
                break;
            }
            LocalInfo info;
            info.type = s.declaredType;
            info.isMutable = false;
            info.slot = -1;
            info.mode = Mode::Value;
            info.kind = LocalKind::Const;
            info.constantValue = value;
            info.provenance = s.provenance;
            scopes_.back()[s.name] = info;
            break;
        }
        case Stmt::Kind::VarDecl: {
            s.declaredType = resolveType(s.declaredType, fn.namespaceName, fn.usings, s.loc);
            if (s.declaredType == Type::Void) {
                reportError(s.loc, "E0303", "variable '" + s.name + "' cannot have type 'void'");
            }
            if (findLocal(s.name) != nullptr) {
                reportError(s.loc, "E0304", "redefinition of '" + s.name + "'");
            }
            bool initFrameEnv = false;
            if (s.expr) {
                if (directView(*s.expr)) {
                    reportError(s.expr->loc, "E0608",
                                "view '" + s.expr->name + "' cannot be used as an owned initializer");
                    checkExpr(*s.expr, Type::Error);
                } else {
                    checkValue(*s.expr, s.declaredType);
                }
                if (s.declaredType.kind == Type::Kind::Delegate &&
                    s.expr->type.kind == Type::Kind::Delegate) {
                    if (s.expr->delegateInParam) {
                        reportError(s.expr->loc, "E0713",
                                    "'in delegate' parameter cannot be copied into a local variable");
                    }
                    initFrameEnv = s.expr->delegateFrameEnv;
                }
            }
            const int slot = allocateLocalSlots(valueSlots(s.declaredType), s.loc);
            s.localSlot = slot;
            LocalInfo info;
            info.type = s.declaredType;
            info.isMutable = s.isMut;
            info.slot = slot;
            info.mode = Mode::Value;
            info.kind = LocalKind::Value;
            info.frameEnv = initFrameEnv;
            info.provenance = s.provenance;
            scopes_.back()[s.name] = info;
            PlaceInfo place;
            place.type = s.declaredType;
            place.isMutable = s.isMut;
            place.kind = LocalKind::Value;
            place.mode = Mode::Value;
            ownerPlaces_[slot] = place;
            if (program_.isMove(s.declaredType)) moveSlots_.insert(slot);
            break;
        }
        case Stmt::Kind::ViewDecl:
            checkViewDecl(s, fn);
            break;
        case Stmt::Kind::Drop:
            if (s.expr && s.expr->kind == Expr::Kind::Var) {
                const LocalInfo* local = findLocal(s.expr->name);
                if (local && local->kind == LocalKind::Const) {
                    reportError(s.expr->loc, "E0467", "a constant cannot be dropped");
                    break;
                }
            }
            if (s.expr && (s.expr->kind == Expr::Kind::Var ||
                           s.expr->kind == Expr::Kind::Member) && constEval_ && currentFunction_) {
                const std::string path = qualifiedPath(*s.expr);
                const Expr* root = s.expr.get();
                while (root && root->kind == Expr::Kind::Member) root = root->a.get();
                const bool valueRoot = root && root->kind == Expr::Kind::Var &&
                                       (root->name == "this" || findLocal(root->name) != nullptr);
                if (!path.empty() && root && root->kind == Expr::Kind::Var && !valueRoot &&
                    !hasLocalNonConstantSymbol(root->name)) {
                    const ConstLookup found = constEval_->lookup(
                        path, currentFunction_->namespaceName, currentFunction_->usings);
                    if (found.status == ConstLookup::Status::Found) {
                        reportError(s.expr->loc, "E0467", "a constant cannot be dropped");
                        break;
                    }
                    if (found.status == ConstLookup::Status::Private ||
                        found.status == ConstLookup::Status::UnknownQualified) {
                        reportError(s.expr->loc, "E0465",
                                    "constant '" + path + "' is not accessible");
                        break;
                    }
                    if (found.status == ConstLookup::Status::Ambiguous) {
                        reportError(s.expr->loc, "E0332", "ambiguous constant '" + path + "'");
                        break;
                    }
                }
            }
            if (s.expr->kind == Expr::Kind::Member || s.expr->kind == Expr::Kind::Index) {
                reportError(s.loc, "E0704", "cannot drop a field or element");
            } else {
                checkExpr(*s.expr, Type::Error);
                consumeOwner(*s.expr, true);
            }
            break;
        case Stmt::Kind::ExprStmt: {
            const Type type = s.expr ? checkExpr(*s.expr, Type::Error) : Type::Error;
            if (program_.isMove(type) &&
                (s.expr->kind == Expr::Kind::Member || s.expr->kind == Expr::Kind::Index)) {
                reportError(s.loc, "E0702", "cannot move a field or element");
            } else if (type == Type::Buffer && s.expr->kind != Expr::Kind::Assign) {
                reportError(s.loc, "E0376", "cannot discard a buffer");
            } else if (type.isAggregate() && (!s.expr || s.expr->kind != Expr::Kind::Assign)) {
                reportError(s.loc, "E0336", type.isArray() ? "cannot discard an array" : "cannot discard a struct");
            }
            break;
        }
        case Stmt::Kind::Return: {
            if (fn.returnType == Type::Void) {
                if (s.expr) {
                    reportError(s.loc, "E0341", "void function '" + fn.name + "' cannot return a value");
                    checkExpr(*s.expr, Type::Error);
                }
            } else if (!s.expr) {
                reportError(s.loc, "E0342", "function '" + fn.name + "' must return a value of type '" +
                                                 typeName(fn.returnType) + "'");
            } else if (directView(*s.expr)) {
                reportError(s.expr->loc, "E0604",
                            "view '" + s.expr->name + "' cannot escape its scope");
                checkExpr(*s.expr, Type::Error);
            } else {
                checkValue(*s.expr, fn.returnType);
                checkDelegateEscape(*s.expr, "returned", false);
            }
            break;
        }
        case Stmt::Kind::If: {
            if (s.expr) checkExpr(*s.expr, Type::Bool);
            const FrameEnvState pre = snapshotFrameEnv();
            scopes_.emplace_back();
            if (s.thenBranch) checkStmt(*s.thenBranch, fn);
            scopes_.pop_back();
            const FrameEnvState afterThen = snapshotFrameEnv();
            restoreFrameEnv(pre);
            scopes_.emplace_back();
            if (s.elseBranch) checkStmt(*s.elseBranch, fn);
            scopes_.pop_back();
            const FrameEnvState afterElse = snapshotFrameEnv();
            FrameEnvState merged = pre;
            for (auto& entry : merged) {
                const auto thenIt = afterThen.find(entry.first);
                const auto elseIt = afterElse.find(entry.first);
                const bool thenValue = thenIt != afterThen.end() ? thenIt->second : entry.second;
                const bool elseValue = elseIt != afterElse.end() ? elseIt->second : entry.second;
                entry.second = thenValue || elseValue;
            }
            applyFrameEnv(merged);
            break;
        }
        case Stmt::Kind::While: {
            if (s.expr) checkExpr(*s.expr, Type::Bool);
            const FrameEnvState pre = snapshotFrameEnv();
            ++loopDepth_;
            scopes_.emplace_back();
            if (s.thenBranch) checkStmt(*s.thenBranch, fn);
            scopes_.pop_back();
            --loopDepth_;
            const FrameEnvState after = snapshotFrameEnv();
            FrameEnvState merged = pre;
            for (auto& entry : merged) {
                const auto afterIt = after.find(entry.first);
                if (afterIt != after.end() && afterIt->second) entry.second = true;
            }
            applyFrameEnv(merged);
            break;
        }
        case Stmt::Kind::For: {
            // The initializer lives in a scope that encloses the condition, body, and step.
            scopes_.emplace_back();
            if (s.forInit) checkStmt(*s.forInit, fn);
            if (s.expr) checkExpr(*s.expr, Type::Bool);
            const FrameEnvState pre = snapshotFrameEnv();
            ++loopDepth_;
            scopes_.emplace_back();
            if (s.thenBranch) checkStmt(*s.thenBranch, fn);
            scopes_.pop_back();
            const FrameEnvState afterBody = snapshotFrameEnv();
            restoreFrameEnv(pre);
            if (s.forStep) checkStmt(*s.forStep, fn);
            const FrameEnvState afterStep = snapshotFrameEnv();
            --loopDepth_;
            scopes_.pop_back();
            FrameEnvState merged = pre;
            for (auto& entry : merged) {
                const auto bodyIt = afterBody.find(entry.first);
                const auto stepIt = afterStep.find(entry.first);
                const bool bodyValue = bodyIt != afterBody.end() ? bodyIt->second : entry.second;
                const bool stepValue = stepIt != afterStep.end() ? stepIt->second : entry.second;
                entry.second = bodyValue || stepValue;
            }
            applyFrameEnv(merged);
            break;
        }
        case Stmt::Kind::DoWhile: {
            const FrameEnvState pre = snapshotFrameEnv();
            ++loopDepth_;
            scopes_.emplace_back();
            if (s.thenBranch) checkStmt(*s.thenBranch, fn);
            scopes_.pop_back();
            const FrameEnvState afterBody = snapshotFrameEnv();
            restoreFrameEnv(pre);
            if (s.expr) checkExpr(*s.expr, Type::Bool);
            const FrameEnvState afterCond = snapshotFrameEnv();
            --loopDepth_;
            FrameEnvState merged = pre;
            for (auto& entry : merged) {
                const auto bodyIt = afterBody.find(entry.first);
                const auto condIt = afterCond.find(entry.first);
                const bool bodyValue = bodyIt != afterBody.end() ? bodyIt->second : entry.second;
                const bool condValue = condIt != afterCond.end() ? condIt->second : entry.second;
                entry.second = bodyValue || condValue;
            }
            applyFrameEnv(merged);
            break;
        }
        case Stmt::Kind::Break:
            if (loopDepth_ == 0) reportError(s.loc, "E0343", "'break' outside of a loop");
            break;
        case Stmt::Kind::Continue:
            if (loopDepth_ == 0) reportError(s.loc, "E0344", "'continue' outside of a loop");
            break;
        case Stmt::Kind::Match:
            checkMatch(s, fn);
            break;
    }
}

namespace {

struct ReturnFlow {
    bool fallthrough = false;
    bool returns = false;
    bool breaks = false;
    bool continues = false;
};

ReturnFlow mergeReturnFlow(const ReturnFlow& a, const ReturnFlow& b) {
    return {a.fallthrough || b.fallthrough, a.returns || b.returns,
            a.breaks || b.breaks, a.continues || b.continues};
}

ReturnFlow analyzeReturnFlow(const Stmt& s) {
    switch (s.kind) {
        case Stmt::Kind::Return:
            return {false, true, false, false};
        case Stmt::Kind::Break:
            return {false, false, true, false};
        case Stmt::Kind::Continue:
            return {false, false, false, true};
        case Stmt::Kind::Block: {
            ReturnFlow flow{true, false, false, false};
            for (const auto& child : s.stmts) {
                if (!flow.fallthrough) break;
                if (!child) continue;
                ReturnFlow next = analyzeReturnFlow(*child);
                next.returns = next.returns || flow.returns;
                next.breaks = next.breaks || flow.breaks;
                next.continues = next.continues || flow.continues;
                flow = next;
            }
            return flow;
        }
        case Stmt::Kind::If: {
            const ReturnFlow thenFlow = s.thenBranch ? analyzeReturnFlow(*s.thenBranch)
                                                     : ReturnFlow{true, false, false, false};
            const ReturnFlow elseFlow = s.elseBranch ? analyzeReturnFlow(*s.elseBranch)
                                                     : ReturnFlow{true, false, false, false};
            return mergeReturnFlow(thenFlow, elseFlow);
        }
        case Stmt::Kind::Match: {
            ReturnFlow flow;
            bool anyArm = false;
            for (const auto& arm : s.arms) {
                if (!arm.body) {
                    flow.fallthrough = true;
                    continue;
                }
                flow = mergeReturnFlow(flow, analyzeReturnFlow(*arm.body));
                anyArm = true;
            }
            if (!s.exhaustive || !anyArm) flow.fallthrough = true;
            return flow;
        }
        case Stmt::Kind::While: {
            const ReturnFlow body = s.thenBranch ? analyzeReturnFlow(*s.thenBranch) : ReturnFlow{};
            return {true, body.returns, false, false};
        }
        case Stmt::Kind::For: {
            const ReturnFlow init = s.forInit ? analyzeReturnFlow(*s.forInit) : ReturnFlow{};
            const ReturnFlow body = s.thenBranch ? analyzeReturnFlow(*s.thenBranch) : ReturnFlow{};
            const ReturnFlow step = s.forStep ? analyzeReturnFlow(*s.forStep) : ReturnFlow{};
            return {true, init.returns || body.returns || step.returns, false, false};
        }
        case Stmt::Kind::DoWhile: {
            if (!s.thenBranch) return {true, false, false, false};
            const ReturnFlow body = analyzeReturnFlow(*s.thenBranch);
            return {body.fallthrough || body.breaks || body.continues, body.returns, false, false};
        }
        default:
            return {true, false, false, false};
    }
}

}

bool Sema::alwaysReturns(const Stmt& s) const {
    const ReturnFlow flow = analyzeReturnFlow(s);
    return flow.returns && !flow.fallthrough && !flow.breaks && !flow.continues;
}

std::uint32_t Sema::valueSize(const Type& type) const {
    if (type.kind == Type::Kind::Delegate) return 16;
    if (type.isArray()) {
        const std::uint64_t stride = valueSize(type.arrayElement());
        return static_cast<std::uint32_t>(std::min<std::uint64_t>(stride * type.arrayLength, 0x80000000u));
    }
    if (type == Type::Bool) return 1;
    if (type == Type::Buffer) return 8;
    if (type.kind == Type::Kind::Enum) return 4;
    if (isNumeric(type) || type == Type::Str) return is64Bit(type) ? 8 : 4;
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

int Sema::allocateLocalSlots(int slots, SourceLoc loc) {
    const int slot = currentLocalCount_;
    if (slots > 0x7FFFFFFF / 8 - slot) {
        reportError(loc, "E0700", "local storage exceeds the supported layout range");
        return slot;
    }
    currentLocalCount_ += slots;
    return slot;
}

void Sema::collectWitnessTypeParams(const Function& fn,
                                    std::unordered_set<std::string>& out) const {
    const auto add = [&](const std::vector<TypeParam>& params) {
        for (const auto& param : params) {
            if (!param.name.empty()) out.insert(param.name);
        }
    };
    add(fn.typeParams);
    if (!fn.isMethod) {
        if (fn.templateOrigin >= 0 &&
            static_cast<std::size_t>(fn.templateOrigin) < program_.functionTemplates.size()) {
            add(program_.functionTemplates[static_cast<std::size_t>(fn.templateOrigin)]->typeParams);
        }
        return;
    }
    if (fn.ownerIsEnum) {
        if (fn.ownerId >= 0 &&
            static_cast<std::size_t>(fn.ownerId) < program_.enums.size()) {
            const EnumDef& owner = *program_.enums[static_cast<std::size_t>(fn.ownerId)];
            add(owner.typeParams);
            for (const auto& method : owner.methods) {
                if (method && method->name == fn.name) add(method->typeParams);
            }
        }
        if (fn.ownerTemplateIndex >= 0 &&
            static_cast<std::size_t>(fn.ownerTemplateIndex) < program_.enumTemplates.size()) {
            const EnumDef& owner = *program_.enumTemplates[static_cast<std::size_t>(
                fn.ownerTemplateIndex)];
            add(owner.typeParams);
            for (const auto& method : owner.methods) {
                if (method && method->name == fn.name) add(method->typeParams);
            }
        }
    } else {
        if (fn.ownerId >= 0 &&
            static_cast<std::size_t>(fn.ownerId) < program_.structs.size()) {
            const StructDef& owner = *program_.structs[static_cast<std::size_t>(fn.ownerId)];
            add(owner.typeParams);
            for (const auto& method : owner.methods) {
                if (method && method->name == fn.name) add(method->typeParams);
            }
        }
        if (fn.ownerTemplateIndex >= 0 &&
            static_cast<std::size_t>(fn.ownerTemplateIndex) < program_.structTemplates.size()) {
            const StructDef& owner = *program_.structTemplates[static_cast<std::size_t>(
                fn.ownerTemplateIndex)];
            add(owner.typeParams);
            for (const auto& method : owner.methods) {
                if (method && method->name == fn.name) add(method->typeParams);
            }
        }
    }
    if (fn.ownerId >= 0) {
        const std::string key = methodKey(fn.ownerId, fn.name);
        const auto& templates = fn.ownerIsEnum ? concreteEnumMethodTemplates_
                                               : concreteStructMethodTemplates_;
        const auto templateIt = templates.find(key);
        if (templateIt != templates.end() && templateIt->second >= 0 &&
            static_cast<std::size_t>(templateIt->second) < program_.functions.size()) {
            add(program_.functions[static_cast<std::size_t>(templateIt->second)]->typeParams);
        }
    }
    if (fn.interfaceId >= 0 &&
        static_cast<std::size_t>(fn.interfaceId) < program_.interfaces.size()) {
        const InterfaceDef& iface =
            *program_.interfaces[static_cast<std::size_t>(fn.interfaceId)];
        for (const auto& method : iface.methods) {
            if (method && method->name == fn.name) add(method->typeParams);
        }
    }
    if (fn.implId >= 0 &&
        static_cast<std::size_t>(fn.implId) < program_.impls.size()) {
        const ImplDef& impl = *program_.impls[static_cast<std::size_t>(fn.implId)];
        for (const auto& method : impl.methods) {
            if (method && method->name == fn.name) add(method->typeParams);
        }
    }
}

void Sema::checkFunction(Function& fn) {
    currentFunction_ = &fn;
    witnessTypeParamScopes_.emplace_back();
    collectWitnessTypeParams(fn, witnessTypeParamScopes_.back());
    allowSyntheticThisValue_ = false;
    if (pendingCaptureScopes_) {
        scopes_ = *pendingCaptureScopes_;
        pendingCaptureScopes_ = nullptr;
    } else {
        scopes_.clear();
    }
    scopes_.emplace_back();
    moveSlots_.clear();
    ownerPlaces_.clear();
    viewSlots_.clear();
    loopDepth_ = 0;
    currentLocalCount_ = 0;

    checkGenericABIBoundary(fn);
    if (fn.isExternal() || (fn.isExport && !fn.isMethod)) {
        std::vector<int> active;
        bool returnHasDelegate = typeContainsDelegate(fn.returnType, active);
        if (returnHasDelegate) {
            reportError(fn.loc, "E0704",
                        "delegate type '" + typeName(fn.returnType) +
                            "' cannot cross the C ABI boundary");
        }
        for (const auto& p : fn.params) {
            active.clear();
            if (typeContainsDelegate(p.type, active)) {
                reportError(p.loc, "E0704",
                            "delegate-typed parameter '" + p.name +
                                "' cannot cross the C ABI boundary");
            }
        }
    }

    if (!fn.body || fn.isExternal()) {
        if (!validLibrary(fn.linuxLibrary) || !validLibrary(fn.windowsLibrary)) {
            reportError(fn.loc, "E0381", "invalid native library name; use a bare library filename");
        }
        if (fn.returnType == Type::Str || fn.returnType == Type::Buffer) {
            reportError(fn.loc, "E0382", "native functions cannot return str or buffer");
        }
        if (fn.returnType == Type::Bool) {
            reportError(fn.loc, "E0384", "native functions cannot return bool; use an explicit integer width");
        }
        if (fn.returnType.isEnum()) {
            reportError(fn.loc, "E0385", "native function cannot return enum '" + typeName(fn.returnType) +
                                              "': enums are not supported in the C ABI");
        }
        if (fn.returnType.isAggregate() && !fn.returnType.isEnum()) {
            std::string reason;
            if (!checkNumericStruct(fn.returnType, reason)) {
                reportError(fn.loc, "E0385", "native function cannot return struct '" +
                                              typeName(fn.returnType) + "': " + reason);
            }
        }
    }
    if (fn.isExport && !fn.isMethod) {
        if (fn.isExternal()) {
            reportError(fn.loc, "E0390", "exported function '" + fn.name + "' cannot be declared extern");
        }
        if (fn.returnType != Type::Void && fn.returnType != Type::Error) {
            if (isNumeric(fn.returnType)) {
                // allowed
            } else if (fn.returnType.isEnum()) {
                reportError(fn.loc, "E0391", "exported function '" + fn.name + "' cannot return enum '" +
                                                  typeName(fn.returnType) +
                                                  "': enums are not supported in the C ABI");
            } else if (fn.returnType.isAggregate()) {
                std::string reason;
                if (!checkNumericStruct(fn.returnType, reason)) {
                    reportError(fn.loc, "E0391", "exported function '" + fn.name + "' cannot return struct '" +
                                                  typeName(fn.returnType) + "': " + reason);
                }
            } else {
                reportError(fn.loc, "E0391", "exported function '" + fn.name +
                                              "' must return void, a numeric scalar type, or a numeric-only struct");
            }
        }
        for (const auto& p : fn.params) {
            if (p.mode != Mode::Value) {
                reportError(p.loc, "E0392", "exported parameter '" + p.name + "' must be passed by value");
            }
            if (p.type == Type::Error) continue;
            if (isNumeric(p.type)) continue;
            if (p.type.isEnum()) {
                reportError(p.loc, "E0393", "exported parameter '" + p.name + "' cannot use enum '" +
                                                  typeName(p.type) +
                                                  "': enums are not supported in the C ABI");
                continue;
            }
            if (p.type.isAggregate()) {
                std::string reason;
                if (!checkNumericStruct(p.type, reason)) {
                    reportError(p.loc, "E0393", "exported parameter '" + p.name + "' cannot use struct '" +
                                                  typeName(p.type) + "': " + reason);
                }
                continue;
            }
            reportError(p.loc, "E0393", "exported parameter '" + p.name +
                                          "' must use i32, i64, u32, u64, f32, f64, or a numeric-only struct");
        }
    }

    for (auto& p : fn.params) {
        if (p.type == Type::Void) {
            reportError(p.loc, "E0305", "parameter '" + p.name + "' cannot have type 'void'");
        }
        if (p.type.kind == Type::Kind::Delegate && p.mode == Mode::Ref) {
            reportError(p.loc, "E0704", "delegate parameter '" + p.name + "' cannot be 'ref'");
        }
        if (scopes_.back().count(p.name) != 0) {
            reportError(p.loc, "E0304", "redefinition of '" + p.name + "'");
        }
        if (fn.isExternal() && p.type == Type::Buffer && p.mode == Mode::Value) {
            reportError(p.loc, "E0370", "native buffer parameters require 'in' or 'ref'");
        }
        if (fn.isExternal() && p.type.isEnum()) {
            reportError(p.loc, "E0385", "native function parameter '" + p.name + "' cannot use enum '" +
                                              typeName(p.type) + "': enums are not supported in the C ABI");
        }
        if (fn.isExternal() && p.type.isAggregate() && !p.type.isEnum()) {
            std::string reason;
            if (!checkNumericStruct(p.type, reason)) {
                reportError(p.loc, "E0385", "native function parameter '" + p.name + "' cannot use struct '" +
                                              typeName(p.type) + "': " + reason);
            }
        }
        if (fn.isExternal() && p.type == Type::Str && p.mode == Mode::Ref) {
            reportError(p.loc, "E0383", "native functions cannot take 'ref str'");
        }
        if (fn.isExternal() && p.type == Type::Bool) {
            reportError(p.loc, "E0384", "native functions cannot take bool; use an explicit integer width");
        }
        int slots = 1;
        if (p.type.isAggregate() && p.mode == Mode::Value) {
            slots = valueSlots(p.type);
        }
        const int slot = allocateLocalSlots(slots, p.loc);
        p.slot = slot;
        const bool mutableBinding = p.isMut || p.mode == Mode::Ref;
        const LocalKind kind = p.mode == Mode::Value ? LocalKind::OwnedParam : LocalKind::BorrowedParam;
        LocalInfo info;
        info.type = p.type;
        info.isMutable = mutableBinding;
        info.slot = slot;
        info.mode = p.mode;
        info.kind = kind;
        info.provenance = p.provenance;
        scopes_.back()[p.name] = info;
        PlaceInfo place;
        place.type = p.type;
        place.isMutable = mutableBinding;
        place.kind = kind;
        place.mode = p.mode;
        ownerPlaces_[slot] = place;
        if (program_.isMove(p.type)) moveSlots_.insert(slot);
    }

    if (fn.body) checkStmt(*fn.body, fn);
    fn.localCount = currentLocalCount_;
    if (!moveSlots_.empty() || !viewSlots_.empty()) checkOwnership(fn);

    if (!fn.isExternal() && fn.returnType != Type::Void && fn.returnType != Type::Error) {
        if (!fn.body || !alwaysReturns(*fn.body)) {
            reportError(fn.loc, "E0340", "not all control paths return a value in '" + fn.name + "'");
        }
    }
    if (!witnessTypeParamScopes_.empty()) witnessTypeParamScopes_.pop_back();
}

bool Sema::analyze() {
    pendingArraySizes_.clear();
    pendingCopyArgs_.clear();
    structs_.clear();
    enums_.clear();
    delegates_.clear();
    delegateThunks_.clear();
    nextDelegateLiteral_ = 0;
    closureContexts_.clear();
    lastClosureCaptures_.clear();
    lastClosureEnvLoads_.clear();
    lastClosureInvalid_ = false;
    operators_.clear();
    operatorsBySig_.clear();
    captureActive_ = false;
    allowRecursiveDelegateCapture_ = false;
    captureHasThis_ = false;
    captureFieldNames_.clear();
    captureScopes_.clear();
    pendingCaptureScopes_ = nullptr;
    interfaces_.clear();
    implByKey_.clear();
    interfaceInfos_.clear();
    implInfos_.clear();
    allowSyntheticThisValue_ = false;
    symbolicTypeParams_ = nullptr;
    symbolicConstParams_ = nullptr;
    functions_.clear();
    methods_.clear();
    enumMethods_.clear();
    structTemplateIndices_.clear();
    enumTemplateIndices_.clear();
    functionTemplateIndices_.clear();
    delegateTemplateIndices_.clear();
    structTemplateMethods_.clear();
    enumTemplateMethods_.clear();
    concreteStructMethodTemplates_.clear();
    concreteEnumMethodTemplates_.clear();
    invalidEnumMethods_.clear();
    invalidStructMethods_.clear();
    invalidEnumTemplateMethods_.clear();
    invalidStructTemplateMethods_.clear();
    invalidStructTemplates_.clear();
    invalidEnumTemplates_.clear();
    invalidFunctionTemplates_.clear();
    invalidDelegateTemplates_.clear();
    structInstances_.clear();
    enumInstances_.clear();
    delegateInstances_.clear();
    functionInstances_.clear();
    methodInstances_.clear();
    enumMethodInstances_.clear();
    interfaceMethodInstances_.clear();
    activeStructTemplates_.clear();
    activeEnumTemplates_.clear();
    activeDelegateTemplates_.clear();
    currentChain_.clear();
    pendingChecks_.clear();
    pendingBoundObligations_.clear();
    boundFailedFunctions_.clear();
    reportedBoundDiagnostics_.clear();
    boundsReady_ = false;
    reportedBoundFailure_ = false;
    deferGenericLayout_ = false;
    instantiationContext_.clear();
    structLayoutState_.clear();
    enumLayoutState_.clear();
    layoutActive_.clear();
    scopes_.clear();
    currentFunction_ = nullptr;
    witnessTypeParamScopes_.clear();
    mainIndex_ = -1;
    constEval_.reset();

    for (std::size_t i = 0; i < program_.structs.size(); ++i) {
        StructDef& def = *program_.structs[i];
        def.id = static_cast<int>(i);
        const std::string key = qualifyName(def.namespaceName, def.name);
        if (!structs_.emplace(key, static_cast<int>(i)).second) {
            reportError(def.loc, "E0316", "duplicate struct '" + key + "'");
        }
    }

    for (std::size_t i = 0; i < program_.enums.size(); ++i) {
        EnumDef& def = *program_.enums[i];
        def.id = static_cast<int>(i);
        const std::string key = qualifyName(def.namespaceName, def.name);
        if (structs_.contains(key) || isBuiltin(key)) {
            reportError(def.loc, "E0410", "enum '" + def.name +
                                              "' conflicts with a struct, function, or builtin '" + key + "'");
        }
        if (!enums_.emplace(key, static_cast<int>(i)).second) {
            reportError(def.loc, "E0410", "duplicate enum or type name '" + key + "'");
        }
    }

    for (std::size_t i = 0; i < program_.delegates.size(); ++i) {
        DelegateDef& def = *program_.delegates[i];
        def.id = static_cast<int>(i);
        const std::string key = qualifyName(def.namespaceName, def.name);
        if (!delegates_.emplace(key, static_cast<int>(i)).second) {
            reportError(def.loc, "E0700", "duplicate delegate '" + key + "'");
        }
    }

    registerInterfaces();

    std::unordered_map<std::string, SourceLoc> exportNames;
    for (std::size_t i = 0; i < program_.functions.size(); ++i) {
        Function& fn = *program_.functions[i];
        if (fn.isMethod) continue;
        const std::string key = fn.linkName();
        if (interfaces_.contains(key)) {
            reportError(fn.loc, "E0224",
                        "function '" + key + "' conflicts with an interface '" + key + "'");
            continue;
        }
        if (isBuiltin(key) || !functions_.emplace(key, static_cast<int>(i)).second) {
            reportError(fn.loc, "E0306", "duplicate function '" + key + "'");
            continue;
        }
        if (fn.isExport) {
            if (!exportNames.emplace(fn.name, fn.loc).second) {
                reportError(fn.loc, "E0394", "duplicate exported function '" + fn.name + "'");
            }
        }
        if (!shared_ && fn.name == "Main") {
            if (mainIndex_ >= 0) reportError(fn.loc, "E0306", "duplicate entry point 'Main'");
            else mainIndex_ = static_cast<int>(i);
        }
    }

    for (std::size_t i = 0; i < program_.functions.size(); ++i) {
        Function& fn = *program_.functions[i];
        if (!fn.isMethod) continue;
        if (fn.ownerIsEnum) {
            const auto ownerIt = enums_.find(qualifyName(fn.namespaceName, fn.ownerName));
            if (ownerIt == enums_.end()) {
                reportError(fn.loc, "E0408", "method '" + fn.name + "' has no owner enum");
                continue;
            }
            const int ownerId = ownerIt->second;
            fn.ownerId = ownerId;
            const EnumDef& owner = *program_.enums[static_cast<std::size_t>(ownerId)];
            bool collidesVariant = false;
            for (const auto& variant : owner.variants) {
                if (variant.name == fn.name) {
                    collidesVariant = true;
                    break;
                }
            }
            if (collidesVariant) {
                reportError(fn.loc, "E0402", "method '" + fn.name +
                                                 "' collides with a variant in enum '" + owner.name + "'");
            }
            const std::string methodNameKey = methodKey(ownerId, fn.name);
            if (!fn.typeParams.empty()) {
                if (!validateTypeParams(fn.typeParams, fn.name)) {
                    invalidEnumMethods_.insert(methodNameKey);
                    continue;
                }
                if (enumMethods_.contains(methodNameKey) ||
                    concreteEnumMethodTemplates_.contains(methodNameKey)) {
                    reportError(fn.loc, "E0402", "duplicate method '" + fn.name +
                                                     "' in enum '" + owner.name + "'");
                    continue;
                }
                concreteEnumMethodTemplates_[methodNameKey] = static_cast<int>(i);
                continue;
            }
            if (concreteEnumMethodTemplates_.contains(methodNameKey) ||
                !enumMethods_.emplace(methodNameKey, static_cast<int>(i)).second) {
                reportError(fn.loc, "E0402", "duplicate method '" + fn.name +
                                                 "' in enum '" + owner.name + "'");
            }
            continue;
        }
        const auto ownerIt = structs_.find(qualifyName(fn.namespaceName, fn.ownerName));
        if (ownerIt == structs_.end()) {
            reportError(fn.loc, "E0408", "method '" + fn.name + "' has no owner struct");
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
            reportError(fn.loc, "E0402", "method '" + fn.name + "' collides with a field in struct '" + owner.name + "'");
        }
        const std::string methodNameKey = methodKey(ownerId, fn.name);
        if (!fn.typeParams.empty()) {
            if (!validateTypeParams(fn.typeParams, fn.name)) {
                invalidStructMethods_.insert(methodNameKey);
                continue;
            }
            if (methods_.contains(methodNameKey) ||
                concreteStructMethodTemplates_.contains(methodNameKey)) {
                reportError(fn.loc, "E0402", "duplicate method '" + fn.name +
                                                 "' in struct '" + owner.name + "'");
                continue;
            }
            concreteStructMethodTemplates_[methodNameKey] = static_cast<int>(i);
            continue;
        }
        if (concreteStructMethodTemplates_.contains(methodNameKey) ||
            !methods_.emplace(methodNameKey, static_cast<int>(i)).second) {
            reportError(fn.loc, "E0402", "duplicate method '" + fn.name + "' in struct '" + owner.name + "'");
        }
    }

    for (const auto& up : program_.structs) {
        const StructDef& def = *up;
        const std::string key = qualifyName(def.namespaceName, def.name);
        if (isBuiltin(key) || functions_.contains(key)) {
            reportError(def.loc, "E0316", "struct '" + def.name + "' conflicts with function or builtin '" + key + "'");
        }
    }
    for (const auto& up : program_.enums) {
        const EnumDef& def = *up;
        const std::string key = qualifyName(def.namespaceName, def.name);
        if (functions_.contains(key)) {
            reportError(def.loc, "E0410", "enum '" + def.name +
                                              "' conflicts with a struct, function, or builtin '" + key + "'");
        }
    }

    validateAndRegisterTemplates();
    resolveImports();
    constEval_ = std::make_unique<ConstEvaluator>(
        program_, diags_,
        [this](Type type, const std::string& namespaceName,
               const std::vector<UsingDecl>& usings, SourceLoc loc) {
            return resolveType(type, namespaceName, usings, loc);
        });
    constEval_->prepare();
    for (const auto& up : program_.constants) {
        if (!up || up->name.empty() || up->name == "<error>") continue;
        const std::string key = qualifyName(up->namespaceName, up->name);
        if (structs_.contains(key) || enums_.contains(key) || interfaces_.contains(key) ||
            functions_.contains(key) || structTemplateIndices_.contains(key) ||
            enumTemplateIndices_.contains(key) || functionTemplateIndices_.contains(key) ||
            delegateTemplateIndices_.contains(key) || isBuiltin(key)) {
            reportError(up->loc, "E0464",
                        "constant '" + up->name + "' conflicts with an existing symbol");
        }
    }
    constEval_->evaluateAll();
    resolveDelegates();
    validateEnums();
    for (auto& up : program_.enums) resolveEnumDiscriminants(*up);
    for (auto& up : program_.enumTemplates) resolveEnumDiscriminants(*up);
    for (auto& up : program_.enums) {
        if (!up) continue;
        up->hasPayload = false;
        for (const auto& variant : up->variants) {
            if (!variant.payloadTypes.empty()) {
                up->hasPayload = true;
                break;
            }
        }
    }
    deferGenericLayout_ = true;
    resolveTemplateBounds();
    resolveInterfaces();
    registerImpls();
    checkImplContracts();
    resolvePendingBoundObligations();
    resolveEnumPayloads();
    resolveStructsAndLayout();
    resolveFunctionSignatures();
    resolveOperators();

    for (auto& up : program_.functions) {
        Function& fn = *up;
        if (!fn.isMethod || fn.ownerId < 0 || isGenericMethodTemplate(fn)) continue;
        if (fn.ownerIsEnum) {
            if (static_cast<std::size_t>(fn.ownerId) >= program_.enums.size()) continue;
            validateEnumMethodClone(fn, *program_.enums[static_cast<std::size_t>(fn.ownerId)]);
            continue;
        }
        if (fn.params.empty() || fn.params.front().name != "this" ||
            fn.params.front().type != concreteStructType(fn.ownerId) ||
            fn.params.front().mode != (fn.mutatesReceiver ? Mode::Ref : Mode::In)) {
            reportError(fn.loc, "E0408", "method '" + fn.name + "' has an invalid receiver");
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
            reportError(SourceLoc{}, "E0396", "shared library has no exported functions");
        }
    } else if (mainIndex_ < 0) {
        reportError(SourceLoc{}, "E0350", "program has no public 'i32 Main()' or 'void Main()' entry point");
    } else {
        Function& mainFn = *program_.functions[static_cast<std::size_t>(mainIndex_)];
        if (!mainFn.isPublic) {
            reportError(mainFn.loc, "E0351", "entry point 'Main' must be public");
        }
        if (mainFn.isExternal()) {
            reportError(mainFn.loc, "E0354", "entry point 'Main' cannot be native");
        }
        if (!mainFn.params.empty()) {
            reportError(mainFn.loc, "E0352", "entry point 'Main' must not take parameters");
        }
        if (mainFn.returnType != Type::I32 && mainFn.returnType != Type::Void && mainFn.returnType != Type::Error) {
            reportError(mainFn.loc, "E0353", "entry point 'Main' must return 'i32' or 'void'");
        }
    }

    currentChain_.clear();
    instantiationContext_.clear();
    const std::size_t originalFunctionCount = program_.functions.size();
    for (std::size_t i = 0; i < originalFunctionCount; ++i) {
        Function& fn = *program_.functions[i];
        if (isGenericMethodTemplate(fn)) continue;
        checkFunction(fn);
    }
    for (std::size_t head = 0; head < pendingChecks_.size(); ++head) {
        PendingFunctionCheck entry = pendingChecks_[head];
        if (entry.functionIndex < 0 ||
            static_cast<std::size_t>(entry.functionIndex) >= program_.functions.size()) {
            continue;
        }
        if (boundFailedFunctions_.contains(entry.functionIndex)) {
            finishPendingInstance(entry, true);
            continue;
        }
        Function& fn = *program_.functions[static_cast<std::size_t>(entry.functionIndex)];
        currentChain_ = entry.chain;
        const std::string savedContext = instantiationContext_;
        instantiationContext_ = entry.display;
        const int errorsBefore = diags_.errorCount();
        checkFunction(fn);
        finishPendingInstance(entry, diags_.errorCount() != errorsBefore);
        instantiationContext_ = savedContext;
        currentChain_.clear();
    }

    for (const auto& [type, loc] : pendingCopyArgs_) {
        if (program_.isMove(type)) {
            reportError(loc, "E0503", "invalid Move type argument '" + typeName(type) + "'");
        }
    }
    std::vector<SourceLoc> reportedArrayOverflows;
    for (const auto& [type, loc] : pendingArraySizes_) {
        if (valueSize(type) > 0x7FFFFFFFu) {
            const bool duplicate = std::any_of(
                reportedArrayOverflows.begin(), reportedArrayOverflows.end(),
                [&](const SourceLoc& seen) {
                    return seen.line == loc.line && seen.col == loc.col &&
                           seen.offset == loc.offset && seen.fileIndex == loc.fileIndex;
                });
            if (duplicate) continue;
            reportedArrayOverflows.push_back(loc);
            reportError(loc, "E0700", "array size exceeds the supported layout range");
        }
    }
    return !diags_.hasErrors();
}

}
